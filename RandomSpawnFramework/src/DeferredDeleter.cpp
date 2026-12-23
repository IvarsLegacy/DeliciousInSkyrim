#include "DeferredDeleter.h"
#include "CleanupManager.h"
#include "Serialization.h"
#include "Settings.h"

namespace RSF::DeferredDeleter
{
	namespace
	{
		constexpr std::int64_t kSettleMs = 1000;        // after queueing, before Disable
		constexpr std::int64_t kDeleteDelayMs = 3000;   // after Disable, before SetDelete
		constexpr std::int64_t kWaitLogMs = 60000;      // log once when an entry waits this long
		constexpr int          kOpsPerTick = 150;       // Disable/SetDelete calls per pump (frame hitches)
		constexpr auto         kTick = std::chrono::milliseconds(250);

		struct Entry
		{
			RE::FormID   ref{ 0 };
			RE::FormID   base{ 0 };
			std::int64_t queuedMs{ 0 };
			std::int64_t disabledMs{ 0 };   // 0 = not disabled by us yet
			bool         waitLogged{ false };
		};

		std::mutex         g_lock;
		std::vector<Entry> g_entries;
		std::atomic<bool>  g_pumpQueued{ false };
		std::atomic<bool>  g_started{ false };

		std::int64_t NowMs()
		{
			return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		// why an entry may not be deleted yet; nullptr = safe to SetDelete
		const char* BlockReason(RE::TESObjectREFR* a_ref)
		{
			if (a_ref->Is3DLoaded()) return "3D still loaded";
			if (auto actor = a_ref->As<RE::Actor>()) {
				auto proc = actor->GetActorRuntimeData().currentProcess;
				if (proc && proc->InHighProcess()) return "actor in high AI process";
				if (auto cell = a_ref->GetParentCell(); cell && cell->IsAttached()) return "actor cell still attached";
				if (actor->IsInCombat()) return "actor in combat";
			}
			return nullptr;
		}

		void Pump()
		{
			if (IsLoading()) return;
			auto player = RE::PlayerCharacter::GetSingleton();
			if (!player || !player->GetParentCell()) return;  // mid transition

			std::scoped_lock l(g_lock);
			if (g_entries.empty()) return;
			auto now = NowMs();
			int  ops = 0, disabled = 0, deleted = 0, dropped = 0;
			for (auto it = g_entries.begin(); it != g_entries.end() && ops < kOpsPerTick;) {
				auto& e = *it;
				auto  ref = CleanupManager::LookupOwn(e.ref, e.base);
				if (!ref || !ref->GetParentCell()) {
					// gone, deleted by someone else, recycled id or now in an inventory: nothing to do
					RSF_LOG(kCleanup, "deferred: {} gone or no longer a world object - dropped", Hex(e.ref));
					++dropped;
					it = g_entries.erase(it);
					continue;
				}
				if (now - e.queuedMs < kSettleMs) {
					++it;
					continue;
				}
				if (!e.disabledMs) {
					if (!ref->IsDisabled()) {
						ref->Disable();
						++ops;
						++disabled;
					}
					e.disabledMs = now;
					++it;
					continue;
				}
				if (now - e.disabledMs < kDeleteDelayMs) {
					++it;
					continue;
				}
				if (auto why = BlockReason(ref)) {
					if (!e.waitLogged && now - e.disabledMs > kWaitLogMs) {
						logger::info("deferred: {} still waiting for deletion ({}) - kept disabled", Hex(e.ref), why);
						e.waitLogged = true;
					}
					++it;
					continue;
				}
				ref->SetDelete(true);
				++ops;
				++deleted;
				it = g_entries.erase(it);
			}
			if (disabled || deleted || dropped)
				RSF_LOG(kCleanup, "deferred removal: {} disabled, {} deleted, {} dropped, {} pending", disabled, deleted, dropped, g_entries.size());
		}
	}

	bool IsLoading()
	{
		auto ui = RE::UI::GetSingleton();
		return ui && ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME);
	}

	void Start()
	{
		if (g_started.exchange(true)) return;
		std::thread([]() {
			for (;;) {
				std::this_thread::sleep_for(kTick);
				if (Pending() == 0 || g_pumpQueued.exchange(true)) continue;
				SKSE::GetTaskInterface()->AddTask([]() {
					Pump();
					g_pumpQueued = false;
				});
			}
		}).detach();
		logger::info("deferred deleter started");
	}

	void Enqueue(RE::FormID a_ref, RE::FormID a_base)
	{
		if (!a_ref) return;
		std::scoped_lock l(g_lock);
		for (auto& e : g_entries)
			if (e.ref == a_ref) return;
		g_entries.push_back({ a_ref, a_base, NowMs(), 0, false });
	}

	std::size_t Pending()
	{
		std::scoped_lock l(g_lock);
		return g_entries.size();
	}

	void Save(SKSE::SerializationInterface* a_i)
	{
		std::scoped_lock l(g_lock);
		if (!a_i->OpenRecord(Serialization::kRecordDeferred, 1)) return;
		a_i->WriteRecordData(static_cast<std::uint32_t>(g_entries.size()));
		for (auto& e : g_entries) {
			a_i->WriteRecordData(e.ref);
			a_i->WriteRecordData(e.base);
		}
		RSF_LOG(kSerialization, "co-save: {} pending deferred removal(s) written", g_entries.size());
	}

	void Load(SKSE::SerializationInterface* a_i, std::uint32_t a_version)
	{
		std::scoped_lock l(g_lock);
		g_entries.clear();
		if (a_version != 1) return;
		std::uint32_t n = 0;
		if (a_i->ReadRecordData(n) != sizeof(n)) return;
		auto now = NowMs();
		for (std::uint32_t i = 0; i < n; ++i) {
			RE::FormID ref = 0, base = 0;
			if (a_i->ReadRecordData(ref) != sizeof(ref) || a_i->ReadRecordData(base) != sizeof(base)) break;
			RE::FormID r = 0, b = 0;
			if (!a_i->ResolveFormID(ref, r) || !a_i->ResolveFormID(base, b)) continue;
			g_entries.push_back({ r, b, now, 0, false });
		}
		RSF_LOG(kSerialization, "co-save: {} pending deferred removal(s) read", g_entries.size());
	}

	void Revert()
	{
		std::scoped_lock l(g_lock);
		g_entries.clear();
	}
}
