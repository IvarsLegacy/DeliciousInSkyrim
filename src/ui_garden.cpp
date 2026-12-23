// Delicious in Skyrim - garden menu and watering-can HUD (Prisma UI).
// JS -> C++: dis_garden_ready, dis_garden_action {op, ...}, dis_garden_sound, dis_garden_close, dis_garden_log
// C++ -> JS: DIS.receive("garden.init" | "garden.state" | "garden.result" | "garden.close", payload), DIS.input(action, pressed, device)
// HUD view: DIS.hud({visible, water, capacity})
#include "ui_garden.h"
#include "restaurant.h"
#include "PrismaUI_API.h"
#include "uihost.h"
#include "garden.h"
#include "water.h"
#include "husbandry.h"
#include "processing.h"
#include "craft.h"
#include "ui.h"
#include "uisettings.h"
#include "util.h"

namespace DIS::GardenUI
{
	namespace
	{
		PRISMA_UI_API::IVPrismaUI1* g_prisma = nullptr;
		PrismaView                  g_view = 0, g_hud = 0;
		std::atomic_bool            g_ready{ false }, g_hudReady{ false }, g_open{ false }, g_hudShown{ false };
		std::string                 g_device = "kbm";
		json                        g_focus = json::object();  // game thread only

		constexpr const char* kViewPath = "DeliciousInSkyrim/garden/index.html";
		constexpr const char* kHudPath = "DeliciousInSkyrim/gardenhud/index.html";

		void Invoke(PrismaView v, const std::string& js)
		{
			if (g_prisma && v) g_prisma->Invoke(v, js.c_str());
		}

		void Send(const char* type, const json& payload)
		{
			std::string js;
			try {
				js = std::format("window.DIS && window.DIS.receive(\"{}\", {});", type, payload.dump(-1, ' ', true, json::error_handler_t::replace));
			} catch (const std::exception& e) {
				logger::error("garden ui: could not serialize {}: {}", type, e.what());
				return;
			}
			Invoke(g_view, js);
		}

		json ParseArg(const char* arg)
		{
			if (!arg || !*arg) return json::object();
			try {
				auto j = json::parse(arg);
				return j.is_object() ? j : json::object();
			} catch (const std::exception& e) {
				logger::warn("garden ui: bad JSON from the page: {}", e.what());
				return json::object();
			}
		}

		// station panel (smelter / stonemason, phase A): the queue state rides along with the garden state
		void AddStation(json& s)
		{
			auto m = g_focus.value("panel", std::string());
			if (m == "station") s["station"] = Processing::BuildState(g_focus.value("mode", std::string()));
		}

		void SendInit()
		{
			auto s = Garden::BuildState();
			AddStation(s);
			s["input"] = { { "device", g_device } };
			s["focus"] = g_focus;
			Send("garden.init", s);
		}

		void DoClose()
		{
			if (!g_open.exchange(false)) return;
			if (g_prisma && g_view) {
				Send("garden.close", json::object());
				g_prisma->Unfocus(g_view);
				g_prisma->Hide(g_view);
			}
			Garden::QueueSync();
			UpdateHud();
			logger::info("garden menu closed");
			UI::AfterMenuClose("garden", [] {
				if (!g_open && g_prisma && g_view && g_prisma->HasFocus(g_view)) {
					g_prisma->Unfocus(g_view);
					logger::warn("garden menu: view still had focus after closing - released");
				}
			});
		}

		std::vector<int> Ints(const json& j, const char* k)
		{
			std::vector<int> v;
			if (auto it = j.find(k); it != j.end() && it->is_array())
				for (auto& x : *it)
					if (x.is_number()) v.push_back(x.get<int>());
			return v;
		}

		json RunAction(const json& j)
		{
			std::string op = Lower(j.value("op", ""));
			std::string area = Lower(j.value("area", "bed"));
			int         index = j.value("index", -1);
			// garden block 2: beds plant per slot ("slot" >= 0) or every free slot (op plantall)
			if (op == "plant" && j.contains("slot"))
				return Garden::PlantSlot(area, index < 0 ? 0 : index, j.value("slot", -1), Lower(j.value("crop", "")), j.value("star", 1), Lower(j.value("fertiliser", "")));
			if (op == "plantall") return Garden::PlantSlot(area, index < 0 ? 0 : index, -1, Lower(j.value("crop", "")), j.value("star", 1), Lower(j.value("fertiliser", "")));
			if (op == "plant") return Garden::Plant(area, Ints(j, "plots"), Lower(j.value("crop", "")), j.value("star", 1), j.value("plants", 1), Lower(j.value("fertiliser", "")));
			if (op == "harvest") return Garden::Harvest(area, index < 0 ? 0 : index, j.value("slot", -1));
			if (op == "harvestall") return Garden::Harvest(area, -1);
			if (op == "water") return Garden::Water(area, index < 0 ? 0 : index);
			if (op == "waterall") return Garden::Water(area, -1);
			if (op == "cure") return Garden::Cure(area, index, Lower(j.value("problem", "")));
			if (op == "fertilise") return Garden::Fertilise(area, index, Lower(j.value("fertiliser", "")));
			if (op == "clear") return Garden::Clear(area, index, j.value("slot", -1));
			if (op == "seeds") return Garden::MakeSeeds(Lower(j.value("crop", "")), j.value("star", 1), j.value("batches", 1));
			if (op == "compost") return Garden::MakeCompost(Lower(j.value("source", "")), j.value("batches", 1));
			if (op == "build") return Garden::Build(area, index);
			if (op == "border") return Garden::SetBorder(area, index, Lower(j.value("border", "")));
			if (op == "upgrade") return Garden::BuyUpgrade(Lower(j.value("upgrade", "")));
			if (op == "terrace") return Garden::SetTerrace(Lower(j.value("stone", "")));
			if (op == "soil") return Garden::UpgradeSoil(area, index);
			if (op == "buyanimal") return Husbandry::Order(Lower(j.value("type", "")), Lower(j.value("sex", "f")));   // 11.12.: order board
			if (op == "order") return Husbandry::Order(Lower(j.value("type", "")), Lower(j.value("sex", "f")));
			if (op == "collect") return Husbandry::Collect(Lower(j.value("housing", j.value("uid", ""))));
			if (op == "filltrough") return Husbandry::FillTrough(Lower(j.value("housing", "")), Lower(j.value("mode", "cheap")));
			if (op == "treat") return Husbandry::Treat(Lower(j.value("housing", "")), Lower(j.value("item", "")));
			if (op == "rename") return Husbandry::Rename(j.value("uid", ""), j.value("name", ""));
			if (op == "breed") return Husbandry::Breed(j.value("uid", ""), j.value("partner", ""));
			if (op == "sellanimal") return Husbandry::Sell(j.value("uid", ""));
			if (op == "droverbuy") return Husbandry::DroverBuy(j.value("offer", -1));
			if (op == "ration") return Husbandry::SetRation(j.value("uid", ""), j.value("on", true));
			if (op == "slaughter") return Husbandry::Slaughter(j.value("uid", ""));
			if (op == "cureAnimal") return Husbandry::Cure(j.value("uid", ""));
			if (op == "buyfry") return Husbandry::BuyFry(Lower(j.value("species", "")));
			if (op == "stockfish") return Husbandry::StockFromCatch(Lower(j.value("species", "")));
			if (op == "harvestfish") return Husbandry::HarvestFish(j.value("uid", ""));
			if (op == "procadd") return Processing::AddOrder(Lower(j.value("station", "")), Lower(j.value("recipe", "")), j.value("qty", 1));
			if (op == "refine") return Craft::Refine(Lower(j.value("mat", "")));
			if (op == "forge") return Craft::Forge(Lower(j.value("kind", "")), Lower(j.value("ore", "")), Lower(j.value("wood", "")));
			if (op == "proccancel") return Processing::CancelOrder(Lower(j.value("station", "")), j.value("uid", -1));
			if (op == "procupgrade") return Processing::UpgradeStation(Lower(j.value("station", "")));
			return { { "ok", false }, { "messages", { "Unknown action." } }, { "minutes", 0 } };
		}

		// ------------------------------------------------------------------------------------------- listeners
		void OnDomReady(PrismaView v)
		{
			if (g_prisma) g_prisma->Hide(v);
			g_ready = true;
			logger::info("garden menu view ready");
		}

		void OnHudDomReady(PrismaView v)
		{
			if (g_prisma) g_prisma->Hide(v);
			g_hudReady = true;
			SafeTask("garden hud", [] { Invoke(g_hud, std::format("window.DIS && window.DIS.layout && window.DIS.layout({});", UISettings::SlotJson().dump())); });
			UpdateHud();
		}

		void OnReady(const char*)
		{
			SafeTask("garden menu", [] {
				if (g_open) SendInit();
			});
		}

		void OnAction(const char* arg)
		{
			auto j = ParseArg(arg);
			SafeTask("garden menu", [j] {
				if (!g_open) return;
				json res;
				try {
					res = RunAction(j);
				} catch (const std::exception& e) {
					logger::error("garden ui: action failed: {}", e.what());
					res = { { "ok", false }, { "messages", { "Something went wrong - see DeliciousCore.log." } }, { "minutes", 0 } };
				}
				Game::PlayUISound(res.value("ok", false) ? "UIMenuOK" : "UIMenuCancel");
				auto state = Garden::BuildState();
				AddStation(state);
				json out{ { "requestId", j.value("requestId", 0) }, { "op", j.value("op", "") }, { "result", res }, { "state", state } };
				Send("garden.result", out);
				Garden::QueueSync();
				UI::RefreshIfOpen();
			});
		}

		void OnSound(const char* arg)
		{
			auto        j = ParseArg(arg);
			std::string id = j.value("id", "select");
			std::string s = id == "back" || id == "error" ? "UIMenuCancel" : id == "ok" ? "UIMenuOK" : id == "tab" ? "UIMenuPrevNext" : "UIMenuFocus";
			SafeTask("garden menu", [s] { Game::PlayUISound(s.c_str()); });
		}

		void OnClose(const char*)
		{
			SafeTask("garden menu", [] { DoClose(); });
		}

		void OnLog(const char* arg)
		{
			if (arg) logger::info("[garden menu] {}", arg);
		}

		// ------------------------------------------------------------------------------------------- HUD events
		class Events : public RE::BSTEventSink<RE::BGSActorCellEvent>, public RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::BGSActorCellEvent*, RE::BSTEventSource<RE::BGSActorCellEvent>*) override
			{
				UpdateHud();
				return RE::BSEventNotifyControl::kContinue;
			}
			RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent*, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				UpdateHud();
				return RE::BSEventNotifyControl::kContinue;
			}
		};
		Events g_events;
		bool   g_eventsRegistered = false;

		void DoUpdateHud()
		{
			Garden::NoteWeather();  // rain waters the beds (sampled on menu / cell changes)
			static std::string lastHud;   // 11.12. perf 2: the same model is not pushed again (every menu open/close and cell change calls this)
			if (!g_prisma || !g_hud || !g_hudReady) {
				lastHud.clear();
				return;
			}
			auto ui = RE::UI::GetSingleton();
			bool garden = Garden::PlayerInGarden();
			auto carry = Restaurant::CarryText();  // order slip / carried plate (solo serving)
			if (carry.empty())
				if (auto f = Garden::CarriedFertiliser(); !f.empty())
					if (auto c = Data::Get()) carry = std::format("fert|bed|{}", c->ItemName(f));
			bool preview = UISettings::Preview();  // preview / move mode: sample content at the slot, also while menus are open
			bool bucket = Water::HasBucket();      // 14.12.2026 water bucket: shown in the garden and in the restaurant
			bool visible = preview || ((garden || !carry.empty() || bucket) && !g_open && !UI::IsOpen() && ui && !ui->GameIsPaused() && !ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME));
			if (preview && !(garden || !carry.empty() || bucket)) {
				if (!g_hudShown.exchange(true)) g_prisma->Show(g_hud);
			} else if (visible) {
				auto cat = Data::Get();
				json h{ { "visible", true }, { "garden", garden }, { "water", Garden::CanWater() }, { "capacity", cat->garden.canCapacity }, { "carry", carry } };
				if (garden) h["info"] = Garden::HudLines();   // block 7: Green Thumb / Weather Wise
				if (bucket || garden) h["bucket"] = Water::HudJson();
				auto js = std::format("window.DIS && window.DIS.hud({});", h.dump());
				if (js != lastHud || !g_hudShown) {
					Invoke(g_hud, js);
					lastHud = std::move(js);
				}
				if (!g_hudShown.exchange(true)) g_prisma->Show(g_hud);
			} else if (g_hudShown.exchange(false)) {
				g_prisma->Hide(g_hud);
				lastHud.clear();
			}
		}
	}

	void Init()
	{
		g_prisma = DIS::UIHost::Acquire();
		if (!g_prisma) {
			logger::warn("neither Prisma UI nor Magelight UI installed - the garden menu is not available");
			return;
		}
		g_view = g_prisma->CreateView(kViewPath, OnDomReady);
		g_prisma->Hide(g_view);
		g_prisma->RegisterJSListener(g_view, "dis_garden_ready", OnReady);
		g_prisma->RegisterJSListener(g_view, "dis_garden_action", OnAction);
		g_prisma->RegisterJSListener(g_view, "dis_garden_sound", OnSound);
		g_prisma->RegisterJSListener(g_view, "dis_garden_close", OnClose);
		g_prisma->RegisterJSListener(g_view, "dis_garden_log", OnLog);
		g_hud = g_prisma->CreateView(kHudPath, OnHudDomReady);
		g_prisma->Hide(g_hud);
		g_prisma->SetOrder(g_hud, 0);
		logger::info("garden views created ({}, {})", kViewPath, kHudPath);
	}

	void RegisterEvents()
	{
		if (g_eventsRegistered) return;
		auto pc = RE::PlayerCharacter::GetSingleton();
		auto ui = RE::UI::GetSingleton();
		if (!pc || !ui) return;
		pc->AsBGSActorCellEventSource()->AddEventSink<RE::BGSActorCellEvent>(&g_events);
		ui->AddEventSink<RE::MenuOpenCloseEvent>(&g_events);
		g_eventsRegistered = true;
	}

	bool IsOpen() { return g_open; }

	bool Open(const std::string& mode, const std::string& area, int index)
	{
		if (!g_prisma || !g_view || !g_ready) return false;
		SafeTask("garden menu", [mode, area, index] {
			if (UI::IsOpen()) UI::CloseNow();   // runde 4 (P3): synchronously, BEFORE this view takes the focus
			std::string m = mode.empty() ? "plots" : mode, upgrade;
			if (m.starts_with("build:")) {  // build site of a station upgrade ("build:seed_table")
				upgrade = m.substr(6);
				m = "build";
			}
			// panel = what the player sees (09.12.2026: one panel per station, no tab tour):
			//   "plot" (one bed / its build site), "site" (build site of one station upgrade), "seeds", "compost", "animals",
			//   "pond", "overview" (garden shed / generic: garden upgrades + all beds - the only place with tabs)
			std::string housing;
			if (m.starts_with("animals:")) {   // 11.12.: a station can name its stable ("animals:pigsty")
				housing = m.substr(8);
				m = "animals";
			} else if (m == "animals") housing = Husbandry::NearestHousing();   // the trough / apiary next to the player
			if (m == "drover") housing = "drover";
			std::string panel = index >= 0 ? "plot" : !upgrade.empty() ? "site" : (m == "seeds" || m == "compost" || m == "animals" || m == "pond" || m == "drover" || m == "terrace") ? (m == "drover" ? "animals" : m) :
			                    (m == "smelter" || m == "stonemason" || m == "toolbench") ? "station" : "overview";
			g_focus = { { "mode", m }, { "panel", panel }, { "area", area.empty() ? "bed" : area }, { "index", index }, { "upgrade", upgrade }, { "housing", housing } };
			SendInit();
			g_prisma->Show(g_view);
			if (!g_prisma->HasFocus(g_view)) g_prisma->Focus(g_view, true);   // a second open (double activation) must not focus twice
			g_open = true;
			DoUpdateHud();
			logger::info("garden menu opened ({} {} {})", mode, area, index);
		});
		return true;
	}

	void Close()
	{
		SafeTask("garden menu", [] { DoClose(); });
	}

	void CloseNow() { DoClose(); }

	void Input(const std::string& action, bool pressed, const std::string& device)
	{
		if (!g_open || !g_prisma || !g_view) return;
		g_device = device;
		Invoke(g_view, std::format("window.DIS && window.DIS.input(\"{}\", {}, \"{}\");", action, pressed ? "true" : "false", device));
	}

	void RefreshIfOpen()
	{
		if (!g_open) return;
		SafeTask("garden menu", [] {
			if (g_open) {
				auto s = Garden::BuildState();
				AddStation(s);
				Send("garden.state", s);
			}
		});
	}

	void UpdateHud()
	{
		SafeTask("garden menu", [] { DoUpdateHud(); });
	}

	void ApplyLayout(const json& layout)
	{
		Invoke(g_hud, std::format("window.DIS && window.DIS.layout && window.DIS.layout({});", layout.dump()));
		DoUpdateHud();
	}
}
