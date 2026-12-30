// Delicious in Skyrim - DeliciousCore (SKSE, CommonLibSSE-NG, one DLL for SE 1.5.97 and AE).
// Core of the restaurant mod: data catalog, stocks per star in the co-save, cooking, gathering skills,
// Prisma cooking menu, Papyrus API and a SKSE Menu Framework page.
#include "addons.h"
#include "area.h"
#include "carry.h"
#include "staff.h"
#include "swingdoor.h"
#include "config.h"
#include "cooking.h"
#include "dungeon.h"
#include "espindex.h"
#include "forest.h"
#include "forestprog.h"
#include "garden.h"
#include "seasons.h"
#include "menu.h"
#include "nodes.h"
#include "craft.h"
#include "processing.h"
#include "papyrus.h"
#include "restaurant.h"
#include "ui.h"
#include "ui_garden.h"
#include "ui_ledger.h"
#include "story.h"
#include "skills.h"
#include "stores.h"
#include "ui_skills.h"
#include "ui_story.h"
#include "toast.h"
#include "uisettings.h"
#include "util.h"

namespace
{
	bool g_dataOk = false;

	// Random Spawn Framework reports every finished generation as mod event "RSF_Done" ("profile|action|sub", count):
	// the Delicious profiles become system messages (shown only with "System messages" on; RSF's own test
	// notifications are switched off in RandomSpawnFramework.ini)
	class RsfSink : public RE::BSTEventSink<SKSE::ModCallbackEvent>
	{
	public:
		RE::BSEventNotifyControl ProcessEvent(const SKSE::ModCallbackEvent* e, RE::BSTEventSource<SKSE::ModCallbackEvent>*) override
		{
			if (!e || e->eventName != "RSF_Done") return RE::BSEventNotifyControl::kContinue;
			std::string a = e->strArg.c_str() ? e->strArg.c_str() : "";
			if (!a.starts_with("Delicious")) return RE::BSEventNotifyControl::kContinue;
			std::vector<std::string> p;
			for (std::size_t i = 0, j; i <= a.size(); i = j + 1) {
				j = a.find('|', i);
				if (j == std::string::npos) j = a.size();
				p.push_back(a.substr(i, j - i));
			}
			std::string prof = p.size() > 0 ? p[0] : a, act = p.size() > 1 ? p[1] : "", sub = p.size() > 2 ? p[2] : "";
			std::string what = act.find("Cleanup") != std::string::npos ? "cleared" : act == "Revalidate" ? "checked" :
			                   act == "RestoreOrGenerate" ? "restored / regenerated" : act == "ForceRegenerate" ? "regenerated" : "spawned";
			auto n = static_cast<int>(e->numArg);
			DIS::Game::NotifySystem(std::format("Spawns: {}{} {} ({})", prof, sub.empty() ? "" : "/" + sub, what, n));
			return RE::BSEventNotifyControl::kContinue;
		}
	} g_rsfSink;
	bool g_rsfRegistered = false;

	void SetupLog()
	{
		auto path = SKSE::log::log_directory();
		if (!path) return;
		*path /= "DeliciousCore.log";
		auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path->string(), true);
		auto log = std::make_shared<spdlog::logger>("DeliciousCore", sink);
		log->set_pattern("[%H:%M:%S] [%l] %v");
		log->set_level(spdlog::level::info);
		log->flush_on(spdlog::level::info);
		spdlog::set_default_logger(log);
	}

	// after a load or a new game: free starting upgrades, display globals, finished aging
	void AfterGameLoaded()
	{
		auto  cat = DIS::Data::Get();
		auto& st = DIS::State::Get();
		{
			std::scoped_lock l(st.lock);
			DIS::Rules::EnsureStarted(*cat, st);
			DIS::Rules::SyncGlobals(*cat, st);
		}
		DIS::GardenUI::RegisterEvents();
		DIS::Forest::RegisterEvents();
		DIS::Craft::RegisterEvents();
		DIS::Nodes::RegisterEvents();  // forest plan phase A: rock / stump hit nodes
		DIS::Garden::OnGameLoaded();
		DIS::GardenUI::UpdateHud();
		if (!g_dataOk) DIS::Game::Notify("Delicious: data files missing or broken - see DeliciousCore.log.");
		else if (cat->errors > 0) DIS::Game::NotifySystem(std::format("Delicious: {} data problem(s) - see DeliciousCore.log.", cat->errors));
		else DIS::Game::NotifySystem("Delicious: loaded.");
		DIS::Toast::RegisterEvents();
		if (!g_rsfRegistered)
			if (auto src = SKSE::GetModCallbackEventSource()) {
				src->AddEventSink(&g_rsfSink);
				g_rsfRegistered = true;
			}
	}

	void OnMessage(SKSE::MessagingInterface::Message* m)
	{
		switch (m->type) {
		case SKSE::MessagingInterface::kDataLoaded:
			DIS::Addons::Scan();   // 27.12.2026 content add-ons (Data\SKSE\Plugins\Delicious\addons\*) - before any data file is read
			g_dataOk = DIS::Data::Load();
			DIS::Config::Resolve();
			DIS::Rules::ResolveGlobals();
			DIS::Menu::Register();
			DIS::UI::Init();
			DIS::EspIndex::Build();
			for (auto& a : DIS::Addons::List())
				if (!a.plugin.empty()) DIS::EspIndex::Add(a.plugin);
			DIS::Garden::ResolveWorld();
			DIS::Forest::Resolve();  // own forest items (EditorID -> data id)
			DIS::Nodes::Resolve();   // hit nodes, mine sounds, debris bursts (phase A)
			DIS::Craft::Resolve();   // tool effects, bows, custom tools
			DIS::Area::Install();      // 18.12.2026: home flag from the player's cell (gates the heartbeats)
			DIS::Processing::Start();  // smelter / stonemason queues tick in game time
			DIS::Seasons::Init();
			DIS::GardenUI::Init();
			DIS::Restaurant::OnDataLoaded();  // restaurant layout by EditorID conventions
			DIS::Staff::LoadData();           // 15.12.2026 hireable staff pool (data/staff.json)
			DIS::Staff::RegisterEvents();     //            hire/fire through dialogue infos
			DIS::LedgerUI::Init();
			DIS::Dungeon::OnDataLoaded();  // food dungeons (dungeon.cpp)
			DIS::StoryUI::Init();          // story phase C1: subtitles, tutorial card, talk window
			DIS::Toast::Init();            // own message toasts (10.12.2026)
			DIS::Story::OnDataLoaded();    // Lumi, tutorial, Thornvale (story.cpp)
			DIS::ForestProg::OnDataLoaded();  // phase C2a: corruption, dark stones, spirits, Thornvale's upgrades, zone gates
			DIS::SwingDoor::OnDataLoaded();   // 13.12.: kitchen swing door
			DIS::Stores::OnDataLoaded();      // 12.12.: storage models per upgrade and fill level
			DIS::Skills::Load();              // block 7: player skill tree
			DIS::SkillsUI::Init();
			break;
		case SKSE::MessagingInterface::kPreLoadGame:
			DIS::Carry::Reset();
			DIS::Story::OnPreLoad();
			break;
		case SKSE::MessagingInterface::kPostLoadGame:
		case SKSE::MessagingInterface::kNewGame:
			AfterGameLoaded();
			DIS::Area::Install();
			DIS::Area::Refresh();
			DIS::Nodes::RefreshOwned();   // 18.12.2026: owned tools once per load (then only on inventory changes)
			DIS::Restaurant::OnGameLoaded();
			DIS::Dungeon::OnGameLoaded();
			DIS::Story::OnGameLoaded();
			DIS::ForestProg::OnGameLoaded();
			DIS::Skills::OnGameLoaded();      // block 7: Keen Eye migration
			DIS::StoryUI::SetGameLoaded(true);
			DIS::Toast::SetGameLoaded(true);
			{
				auto  cat = DIS::Data::Get();
				auto& st = DIS::State::Get();
				std::scoped_lock l(st.lock);
				DIS::Rules::SyncGlobals(*cat, st);  // zone / corruption globals with the forest progress data loaded
			}
			break;
		default:
			break;
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* skse)
{
	SKSE::Init(skse);
	SetupLog();
	logger::info("DeliciousCore loaded (runtime {})", REL::Module::get().version().string());
	DIS::Config::Load();
	DIS::UISettings::Load();
	SKSE::GetMessagingInterface()->RegisterListener(OnMessage);
	SKSE::GetPapyrusInterface()->Register(DIS::Papyrus::Register);
	SKSE::GetPapyrusInterface()->Register(DIS::Restaurant::RegisterPapyrus);
	SKSE::GetPapyrusInterface()->Register(DIS::Dungeon::RegisterPapyrus);
	SKSE::GetPapyrusInterface()->Register(DIS::Story::RegisterPapyrus);
	SKSE::GetPapyrusInterface()->Register(DIS::ForestProg::RegisterPapyrus);
	auto s = SKSE::GetSerializationInterface();
	s->SetUniqueID('DLCS');
	s->SetSaveCallback([](SKSE::SerializationInterface* i) {
		DIS::State::Get().Save(i);
		DIS::Restaurant::Save(i);
		DIS::Dungeon::Save(i);
	});
	s->SetLoadCallback([](SKSE::SerializationInterface* i) {
		std::uint32_t type, version, length;
		bool          found = false;
		while (i->GetNextRecordInfo(type, version, length)) {
			if (type == DIS::kRecordState) {
				DIS::State::Get().Load(i, version, length);
				found = true;
			} else if (type == DIS::Restaurant::kRecord) {
				DIS::Restaurant::Load(i, version, length);
			} else if (type == DIS::Dungeon::kRecord) {
				DIS::Dungeon::Load(i, version, length);
			}
		}
		if (!found) logger::info("co-save: no Delicious data in this save (fresh start)");
	});
	s->SetRevertCallback([](SKSE::SerializationInterface*) {
		DIS::State::Get().Revert();
		DIS::Restaurant::Revert();
		DIS::Dungeon::Revert();
		DIS::Story::DropEvents();
	});
	return true;
}
