#include "EventHandlers.h"
#include "ConfigLoader.h"
#include "Settings.h"
#include "SpawnManager.h"
#include "SpawnRegistry.h"

namespace RSF::Events
{
	namespace
	{
		void MarkConsumedHit(SpawnRegistry::Hit a_hit, const char* a_why)
		{
			if (!a_hit || a_hit.record->state == SpawnState::kConsumed) return;
			a_hit.record->state = SpawnState::kConsumed;
			RSF_LOG(kEvents, "[{}/{}] ref {} (marker {} #{}) consumed: {}", a_hit.profile->name, a_hit.record->sub, Hex(a_hit.record->ref), Hex(a_hit.record->marker),
				a_hit.record->index, a_why);
		}

		class DeathSink : public RE::BSTEventSink<RE::TESDeathEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESDeathEvent* a_e, RE::BSTEventSource<RE::TESDeathEvent>*) override
			{
				if (a_e && a_e->dead && a_e->actorDying) {
					auto&            reg = SpawnRegistry::Get();
					std::scoped_lock l(reg.lock);
					MarkConsumedHit(reg.FindByRef(a_e->actorDying->GetFormID()), "killed");
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		// an item reference taken from the world (oldContainer 0) into any inventory
		class ContainerSink : public RE::BSTEventSink<RE::TESContainerChangedEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESContainerChangedEvent* a_e, RE::BSTEventSource<RE::TESContainerChangedEvent>*) override
			{
				if (a_e && a_e->oldContainer == 0 && a_e->newContainer != 0 && a_e->reference) {
					auto&            reg = SpawnRegistry::Get();
					std::scoped_lock l(reg.lock);
					auto             hit = reg.FindByHandle(a_e->reference.native_handle());
					if (!hit) {
						if (auto ref = a_e->reference.get()) hit = reg.FindByRef(ref->GetFormID());
					}
					MarkConsumedHit(hit, "picked up");
				} else if (a_e && a_e->oldContainer != 0 && a_e->newContainer != 0 && a_e->oldContainer != a_e->newContainer) {
					// something taken out of a spawned container (treasure cache): the whole cache counts as looted,
					// otherwise a half-emptied cache would come back with a fresh leveled roll after leaving the area
					auto&            reg = SpawnRegistry::Get();
					std::scoped_lock l(reg.lock);
					MarkConsumedHit(reg.FindByRef(a_e->oldContainer), "looted (item taken from container)");
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		class CellSink : public RE::BSTEventSink<RE::BGSActorCellEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::BGSActorCellEvent* a_e, RE::BSTEventSource<RE::BGSActorCellEvent>*) override
			{
				// kEnter is the value 0 (not a bit), so compare the value instead of testing bits
				if (a_e && a_e->flags.get() == RE::BGSActorCellEvent::CellFlag::kEnter) {
					auto id = a_e->cellID;
					RSF_LOG(kEvents, "player entered cell {}", Hex(id));
					SKSE::GetTaskInterface()->AddTask([id]() { CheckArea(RE::TESForm::LookupByID<RE::TESObjectCELL>(id)); });
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		// door transitions always end with a loading screen; re-check there in case a cell event was missed
		class MenuSink : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_e, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				if (a_e && !a_e->opening && a_e->menuName == RE::LoadingMenu::MENU_NAME) {
					SKSE::GetTaskInterface()->AddTask([]() { CheckArea(nullptr); });
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		DeathSink     g_death;
		ContainerSink g_container;
		CellSink      g_cell;
		MenuSink      g_menu;
		bool          g_cellSinkInstalled = false;

		void InstallCellSink()
		{
			if (g_cellSinkInstalled) return;
			auto player = RE::PlayerCharacter::GetSingleton();
			if (!player) return;
			player->AsBGSActorCellEventSource()->AddEventSink(&g_cell);
			g_cellSinkInstalled = true;
			logger::info("events: player cell event sink installed");
		}
	}

	void Install()
	{
		if (auto src = RE::ScriptEventSourceHolder::GetSingleton()) {
			src->AddEventSink<RE::TESDeathEvent>(&g_death);
			src->AddEventSink<RE::TESContainerChangedEvent>(&g_container);
			logger::info("events: death and container sinks installed");
		}
		if (auto ui = RE::UI::GetSingleton()) {
			ui->AddEventSink<RE::MenuOpenCloseEvent>(&g_menu);
			logger::info("events: loading menu sink installed");
		}
		InstallCellSink();
	}

	void CheckArea(RE::TESObjectCELL* a_cell)
	{
		if (!Settings::Get().autoTriggers) return;
		auto player = RE::PlayerCharacter::GetSingleton();
		if (!player) return;
		auto cell = a_cell ? a_cell : player->GetParentCell();
		if (!cell) return;
		RE::TESWorldSpace* world = cell->IsInteriorCell() ? nullptr : cell->GetRuntimeData().worldSpace;
		if (!world && !cell->IsInteriorCell()) world = player->GetWorldspace();

		auto& reg = SpawnRegistry::Get();
		for (const auto& p : ConfigLoader::Get().All()) {
			if (!p->trigger.enabled || !p->valid) continue;
			bool inside = p->trigger.Matches(cell, world);
			std::scoped_lock l(reg.lock);
			auto&            st = reg.State(p->name);
			if (inside == st.insideArea) continue;
			st.insideArea = inside;
			auto ticket = ++st.enterTicket;  // invalidates a pending delayed enter in both directions
			RSF_LOG(kEvents, "[{}] auto trigger: player {} the area (cell {}, world {})", p->name, inside ? "entered" : "left", Hex(cell->GetFormID()),
				world ? Hex(world->GetFormID()) : "-");
			if (inside)
				SpawnManager::Queue(SpawnManager::Action::kRestoreOrGenerate, p->name, {}, p->trigger.enterDelayMs, ticket);
			else
				SpawnManager::Queue(SpawnManager::Action::kSnapshotAndCleanup, p->name);
		}
	}

	void OnGameLoaded()
	{
		InstallCellSink();
		// the saved "inside" state is the active flag: a profile saved inside the area is active
		{
			auto&            reg = SpawnRegistry::Get();
			std::scoped_lock l(reg.lock);
			for (auto st : reg.AllStates()) st->insideArea = st->active;
		}
		CheckArea(nullptr);
	}
}
