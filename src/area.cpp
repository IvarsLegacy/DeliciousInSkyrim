#include "area.h"
#include "garden.h"
#include "util.h"

#include <condition_variable>

namespace DIS::Area
{
	namespace
	{
		using Clock = std::chrono::steady_clock;
		constexpr auto kGrace = std::chrono::seconds(5);

		std::mutex                 g_m;
		std::condition_variable    g_cv;
		std::atomic_bool           g_home{ false }, g_ours{ false }, g_wake{ false }, g_dungeon{ false }, g_cellWake{ false };
		std::atomic<std::int64_t>  g_homeGrace{ 0 }, g_oursGrace{ 0 };   // steady clock ticks until which the flag still counts
		std::atomic<std::uint32_t> g_enter{ 0 };

		std::int64_t Ticks() { return Clock::now().time_since_epoch().count(); }

		bool OurInterior(RE::TESObjectCELL* cell)
		{
			auto f = cell->GetFile(0);
			return f && _stricmp(f->GetFilename().data(), "deliciousinskyrim.esp") == 0;
		}

		bool ForestWorld(RE::TESWorldSpace* ws)
		{
			if (!ws || !ws->GetFormEditorID()) return false;
			auto e = ws->GetFormEditorID();
			return _stricmp(e, "EE_ForestWorld") == 0 || _stricmp(e, "EE_ForestNightWorld") == 0;
		}

		class Sink : public RE::BSTEventSink<RE::BGSActorCellEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::BGSActorCellEvent* e, RE::BSTEventSource<RE::BGSActorCellEvent>*) override
			{
				if (e && e->flags.get() == RE::BGSActorCellEvent::CellFlag::kEnter) SafeTask("area cell", [] { Refresh(); });
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_sink;

		void Notify()
		{
			std::scoped_lock l(g_m);
			g_cv.notify_all();
		}
	}

	void Install()
	{
		static bool done = false;
		if (done) return;
		if (auto pc = RE::PlayerCharacter::GetSingleton()) {
			pc->AsBGSActorCellEventSource()->AddEventSink(&g_sink);
			done = true;
		}
	}

	void Refresh()
	{
		auto pc = RE::PlayerCharacter::GetSingleton();
		auto cell = pc ? pc->GetParentCell() : nullptr;
		bool home = false, ours = false;
		if (cell) {
			if (cell->IsInteriorCell()) home = OurInterior(cell);
			else {
				auto ws = cell->GetRuntimeData().worldSpace;
				home = Garden::IsGardenWorld(ws);
				ours = ForestWorld(ws);
			}
		}
		ours = ours || home || g_dungeon.load();
		auto grace = Ticks() + std::chrono::duration_cast<Clock::duration>(kGrace).count();
		bool wasHome = g_home.exchange(home), wasOurs = g_ours.exchange(ours);
		if (wasHome && !home) g_homeGrace = grace;
		if (wasOurs && !ours) g_oursGrace = grace;
		if (home != wasHome || ours != wasOurs) logger::info("area: home {} | delicious area {}", home, ours);
		if (home && !wasHome) g_enter.fetch_add(1);
		if (home || ours) Notify();
		if (g_cellWake.load()) Wake();   // 23.12.2026 start quest: the story ticker looks once (cheap) after each cell change
	}

	void SetCellWake(bool on) { g_cellWake = on; }

	void SetDungeon(bool run)
	{
		if (g_dungeon.exchange(run) == run) return;
		logger::info("area: food dungeon run {}", run ? "started" : "ended");
		if (run) {
			g_ours = true;
			Notify();
		} else
			SafeTask("area dungeon end", [] { Refresh(); });
	}

	bool Home() { return g_home.load() || Ticks() < g_homeGrace.load(); }
	bool Ours() { return g_ours.load() || g_dungeon.load() || Ticks() < g_oursGrace.load(); }

	void WaitHome()
	{
		if (Home()) return;
		std::unique_lock l(g_m);
		g_cv.wait(l, [] { return g_home.load(); });
	}

	void WaitOurs()
	{
		if (Ours()) return;
		std::unique_lock l(g_m);
		g_cv.wait(l, [] { return g_ours.load(); });
	}

	void WaitOursOrWake()
	{
		if (Ours()) return;
		std::unique_lock l(g_m);
		g_cv.wait(l, [] { return g_ours.load() || g_wake.load(); });
		g_wake = false;
	}

	void Wake()
	{
		g_wake = true;
		Notify();
	}

	std::uint32_t EnterCount() { return g_enter.load(); }
}
