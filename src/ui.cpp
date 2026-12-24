// Delicious in Skyrim - Prisma UI bridge of the cooking menu.
// Controller layout of the user: no Y, no D-pad left/right, no shoulder buttons or triggers.
//   D-pad up/down, left stick: move | left stick left/right: column / value | right stick left/right: tabs,
//   up/down: scroll detail | A accept | B back | X auto-fill | LS click only-cookable | RS click sort | Back help
// Keyboard: arrows/WASD, Enter/Space, Insert = back, Esc = close, Q/E tabs, 1-5 stars, F auto-fill, +/- quantity,
//   C cook, H help. Mouse is handled by the page itself.
#include "ui.h"
#include "PrismaUI_API.h"
#include "uihost.h"
#include "config.h"
#include "cooking.h"
#include "ui_garden.h"
#include "ui_ledger.h"
#include "ui_story.h"
#include "util.h"

namespace DIS::UI
{
	namespace
	{
		PRISMA_UI_API::IVPrismaUI1* g_prisma = nullptr;
		PrismaView                  g_view = 0;
		std::atomic_bool            g_ready{ false };
		std::atomic_bool            g_open{ false };
		std::string                 g_station;  // game thread only
		std::string                 g_device = "kbm";

		constexpr const char* kViewPath = "DeliciousInSkyrim/cooking/index.html";

		void Send(const char* type, const json& payload)
		{
			if (!g_prisma || !g_view) return;
			std::string js;
			try {
				js = std::format("window.DIS && window.DIS.receive(\"{}\", {});", type, payload.dump(-1, ' ', true, json::error_handler_t::replace));
			} catch (const std::exception& e) {
				logger::error("ui: could not serialize {}: {}", type, e.what());
				return;
			}
			g_prisma->Invoke(g_view, js.c_str());
		}

		void SendInput(const char* action, bool pressed)
		{
			if (!g_prisma || !g_view) return;
			auto js = std::format("window.DIS && window.DIS.input(\"{}\", {}, \"{}\");", action, pressed ? "true" : "false", g_device);
			g_prisma->Invoke(g_view, js.c_str());
		}

		void QueueInput(const char* action, bool pressed, const char* device)
		{
			std::string a = action, d = device;
			SafeTask("cooking menu", [a, pressed, d] {
				if (g_open) {
					g_device = d;
					SendInput(a.c_str(), pressed);
				} else if (GardenUI::IsOpen()) {
					g_device = d;
					GardenUI::Input(a, pressed, d);  // the garden menu uses the same abstract actions
				} else if (StoryUI::TalkOpen()) {
					g_device = d;
					StoryUI::Input(a, pressed, d);  // talk window of Lumi / Thornvale (phase C1)
				}
			});
		}

		void DoClose()
		{
			if (!g_open.exchange(false)) return;
			if (g_prisma && g_view) {
				Send("dis.close", json::object());
				g_prisma->Unfocus(g_view);
				g_prisma->Hide(g_view);
			}
			GardenUI::UpdateHud();
			logger::info("cooking menu closed");
			AfterMenuClose("cooking", [] {
				if (!g_open && g_prisma && g_view && g_prisma->HasFocus(g_view)) {
					g_prisma->Unfocus(g_view);
					logger::warn("cooking menu: view still had focus after closing - released");
				}
			});
		}

		// ------------------------------------------------------------------------------------------- input
		class Input : public RE::BSTEventSink<RE::InputEvent*>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* ev, RE::BSTEventSource<RE::InputEvent*>*) override
			{
				if ((!g_open && !GardenUI::IsOpen() && !StoryUI::TalkOpen()) || !ev || MenuFrameworkOpen()) return RE::BSEventNotifyControl::kContinue;
				for (auto e = *ev; e; e = e->next) {
					if (auto t = e->AsThumbstickEvent()) {
						Stick(*t);
						continue;
					}
					auto b = e->AsButtonEvent();
					if (!b) continue;
					bool down = b->IsDown(), up = b->IsUp();
					if (!down && !up) continue;
					auto code = b->GetIDCode();
					const char* act = nullptr;
					bool repeatable = false;
					if (b->GetDevice() == RE::INPUT_DEVICE::kKeyboard) {
						switch (code) {
						case 200: case 17: act = "up"; repeatable = true; break;
						case 208: case 31: act = "down"; repeatable = true; break;
						case 203: case 30: act = "left"; repeatable = true; break;
						case 205: case 32: act = "right"; repeatable = true; break;
						case 28: case 156: case 57: act = "accept"; break;
						case 210: act = "back"; break;      // Insert (Delete / Backspace are used by other mods)
						case 1: act = "close"; break;       // Esc
						case 16: act = "tabPrev"; break;    // Q
						case 18: act = "tabNext"; break;    // E
						case 2: act = "star1"; break;
						case 3: act = "star2"; break;
						case 4: act = "star3"; break;
						case 5: act = "star4"; break;
						case 6: act = "star5"; break;
						case 33: act = "autofill"; break;   // F
						case 13: case 78: act = "plus"; repeatable = true; break;
						case 12: case 74: act = "minus"; repeatable = true; break;
						case 46: act = "cook"; break;       // C
						case 35: act = "help"; break;       // H
						case 19: act = "water"; break;      // R (garden: water all)
						case 201: act = "scrollUp"; repeatable = true; break;    // Page Up
						case 209: act = "scrollDown"; repeatable = true; break;  // Page Down
						default: break;
						}
						if (act && (down || repeatable)) QueueInput(act, down, "kbm");
					} else if (b->GetDevice() == RE::INPUT_DEVICE::kGamepad) {
						switch (code) {
						case 0x0001: act = "up"; repeatable = true; break;     // D-pad up
						case 0x0002: act = "down"; repeatable = true; break;   // D-pad down
						case 0x1000: act = "accept"; break;                    // A
						case 0x2000: act = "back"; break;                      // B
						case 0x4000: act = "autofill"; break;                  // X
						case 0x0040: act = "filter"; break;                    // left stick click
						case 0x0080: act = "sort"; break;                      // right stick click
						case 0x0020: act = "help"; break;                      // Back / View
						default: break;  // Y, D-pad left/right, shoulders, triggers stay free (user layout)
						}
						if (act && (down || repeatable)) QueueInput(act, down, "gamepad");
					}
				}
				return RE::BSEventNotifyControl::kContinue;
			}

		private:
			// thumbsticks: send a press when a direction is entered and a release when it is left (the page repeats)
			struct StickState
			{
				int x{ 0 }, y{ 0 };
			};
			StickState left_, right_;

			static int Axis(float v, int cur)
			{
				constexpr float on = 0.55f, off = 0.35f;
				if (cur > 0) return v > off ? 1 : (v < -on ? -1 : 0);
				if (cur < 0) return v < -off ? -1 : (v > on ? 1 : 0);
				return v > on ? 1 : (v < -on ? -1 : 0);
			}

			void Change(int oldV, int newV, const char* neg, const char* pos)
			{
				if (oldV == newV) return;
				if (oldV < 0) QueueInput(neg, false, "gamepad");
				if (oldV > 0) QueueInput(pos, false, "gamepad");
				if (newV < 0) QueueInput(neg, true, "gamepad");
				if (newV > 0) QueueInput(pos, true, "gamepad");
			}

			void Stick(const RE::ThumbstickEvent& t)
			{
				bool isLeft = t.idCode == RE::ThumbstickEvent::InputType::kLeftThumbstick;
				auto& s = isLeft ? left_ : right_;
				int nx = Axis(t.xValue, s.x), ny = Axis(t.yValue, s.y);
				// one direction at a time: the dominant axis wins
				if (nx != 0 && ny != 0) {
					if (std::abs(t.xValue) >= std::abs(t.yValue)) ny = 0;
					else nx = 0;
				}
				if (isLeft) {
					Change(s.x, nx, "left", "right");
					Change(s.y, ny, "down", "up");
				} else {
					Change(s.x, nx, "tabPrev", "tabNext");
					Change(s.y, ny, "scrollDown", "scrollUp");
				}
				s.x = nx;
				s.y = ny;
			}
		};

		// ------------------------------------------------------------------------------------------- listeners
		json ParseArg(const char* arg)
		{
			if (!arg || !*arg) return json::object();
			try {
				auto j = json::parse(arg);
				return j.is_object() ? j : json::object();
			} catch (const std::exception& e) {
				logger::warn("ui: bad JSON from the page: {}", e.what());
				return json::object();
			}
		}

		void OnDomReady(PrismaView v)
		{
			if (g_prisma) g_prisma->Hide(v);
			g_ready = true;
			logger::info("cooking menu view ready");
		}

		void OnReady(const char*)
		{
			SafeTask("cooking menu", [] {
				if (!g_open) return;
				Send("dis.init", Cooking::BuildInit(g_station, g_device));
			});
		}

		void OnPreview(const char* arg)
		{
			auto j = ParseArg(arg);
			SafeTask("cooking menu", [j] {
				if (!g_open) return;
				try {
					Send("dis.preview.result", Cooking::Preview(Cooking::ParseRequest(j), g_station));
				} catch (const std::exception& e) {
					logger::error("ui: preview failed: {}", e.what());
				}
			});
		}

		void OnCook(const char* arg)
		{
			auto j = ParseArg(arg);
			SafeTask("cooking menu", [j] {
				if (!g_open) return;
				try {
					auto req = Cooking::ParseRequest(j);
					bool ok = false;
					auto res = Cooking::Cook(req, g_station, ok);
					if (ok) {
						Game::PlayUISound("UIMenuOK");
						Send("dis.cook.result", res);
					} else {
						Game::PlayUISound("UIMenuCancel");
						Send("dis.error", res);
					}
					Send("dis.stock", Cooking::BuildStockUpdate(g_station));
				} catch (const std::exception& e) {
					logger::error("ui: cook failed: {}", e.what());
					Send("dis.error", { { "v", 1 }, { "requestId", 0 }, { "code", "INVALID_ALLOCATION" }, { "message", "Something went wrong - see DeliciousCore.log." } });
				}
			});
		}

		void OnCollectAging(const char* arg)
		{
			auto j = ParseArg(arg);
			int  index = j.contains("index") && j["index"].is_number() ? j["index"].get<int>() : -1;
			SafeTask("cooking menu", [index] {
				if (!g_open) return;
				std::vector<std::string> msgs;
				{
					auto  cat = Data::Get();
					auto& st = State::Get();
					std::scoped_lock l(st.lock);
					Cooking::CollectAging(*cat, st, index, &msgs, g_station.empty() ? "*" : g_station);
				}
				auto upd = Cooking::BuildStockUpdate(g_station);
				upd["messages"] = msgs;
				Send("dis.stock", upd);
			});
		}

		void OnSavePrefs(const char* arg)
		{
			auto j = ParseArg(arg);
			auto prefs = j.contains("prefs") && j["prefs"].is_object() ? j["prefs"] : json::object();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			for (auto& [k, v] : prefs.items())
				if (v.is_primitive()) st.prefs[k] = v;
		}

		void OnSound(const char* arg)
		{
			auto        j = ParseArg(arg);
			std::string id = j.contains("id") && j["id"].is_string() ? j["id"].get<std::string>() : "select";
			const char* snd = id == "back" ? "UIMenuCancel" : id == "cook" ? "UIMenuOK" : id == "error" ? "UIMenuCancel" : id == "tab" ? "UIMenuPrevNext" : "UIMenuFocus";
			std::string s = snd;
			SafeTask("cooking menu", [s] { Game::PlayUISound(s.c_str()); });
		}

		void OnClose(const char*)
		{
			SafeTask("cooking menu", [] { DoClose(); });
		}

		void OnCookPlan(const char*)   // 14.12.2026: cookbook at the pot stove -> the cook's plan page
		{
			SafeTask("cooking menu cook plan", [] { DoClose(); LedgerUI::Open("cookplan"); });
		}

		void OnLog(const char* arg)
		{
			if (arg) logger::info("[menu] {}", arg);
		}
	}

	void Init()
	{
		g_prisma = DIS::UIHost::Acquire();
		if (!g_prisma) {
			logger::warn("neither Prisma UI nor Magelight UI installed - the cooking menu is not available");
			return;
		}
		g_view = g_prisma->CreateView(kViewPath, OnDomReady);
		g_prisma->Hide(g_view);  // never visible before a station opens it (the page itself also starts hidden)
		g_prisma->RegisterJSListener(g_view, "dis_ready", OnReady);
		g_prisma->RegisterJSListener(g_view, "dis_preview", OnPreview);
		g_prisma->RegisterJSListener(g_view, "dis_cook", OnCook);
		g_prisma->RegisterJSListener(g_view, "dis_collectAging", OnCollectAging);
		g_prisma->RegisterJSListener(g_view, "dis_savePrefs", OnSavePrefs);
		g_prisma->RegisterJSListener(g_view, "dis_sound", OnSound);
		g_prisma->RegisterJSListener(g_view, "dis_close", OnClose);
		g_prisma->RegisterJSListener(g_view, "dis_log", OnLog);
		g_prisma->RegisterJSListener(g_view, "dis_cookplan", OnCookPlan);
		static Input input;
		if (auto mgr = RE::BSInputDeviceManager::GetSingleton()) mgr->AddEventSink(&input);
		logger::info("cooking menu view created ({})", kViewPath);
	}

	void AfterMenuClose(const char* who, std::function<void()> releaseOwn)
	{
		std::string w = who;
		std::thread([w, releaseOwn] {
			std::this_thread::sleep_for(std::chrono::milliseconds(120));
			SafeTask("menu close guard", [releaseOwn] {
				if (releaseOwn) releaseOwn();
			});
			std::this_thread::sleep_for(std::chrono::milliseconds(580));
			SafeTask("menu close check", [w] {
				auto ui = RE::UI::GetSingleton();
				auto cm = RE::ControlMap::GetSingleton();
				bool paused = ui && ui->GameIsPaused();
				bool move = !cm || cm->IsMovementControlsEnabled();
				bool focus = g_prisma && g_prisma->HasAnyActiveFocus();
				bool ours = g_open || GardenUI::IsOpen() || StoryUI::TalkOpen();
				if (ours || (!paused && move && !focus)) return;
				std::string menus;
				if (ui)
					for (auto& m : ui->menuStack)
						if (m) menus += std::format("{}{}", menus.empty() ? "" : ",", m->menuFlags.underlying());
				logger::warn("menu close check ({}): paused {} movement {} prisma focus {} - menu stack flags [{}]", w, paused, move, focus, menus);
				// our own views are all closed: a movement block left behind by us would be a bug - restore the control flags we may have
				if (cm && !move && !paused) {
#ifdef DIS_BUILD17
					cm->ToggleControls(RE::ControlMap::UEFlag::kMovement, true, false);   // the 1.7 library has the extra storeState flag
#else
					cm->ToggleControls(RE::ControlMap::UEFlag::kMovement, true);
#endif
					logger::warn("menu close check ({}): movement controls were off with no menu open - switched on again", w);
				}
			});
		}).detach();
	}

	bool Available() { return g_prisma && g_view && g_ready; }
	bool IsOpen() { return g_open; }

	bool Open(const std::string& station)
	{
		if (!Available()) return false;
		SafeTask("cooking menu", [station] {
			if (GardenUI::IsOpen()) GardenUI::CloseNow();   // runde 4 (P3): synchronously, BEFORE this view takes the focus
			std::vector<std::string> msgs;
			{
				auto  cat = Data::Get();
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				Rules::EnsureStarted(*cat, st);
				Cooking::CollectAging(*cat, st, -1, &msgs, station.empty() ? "*" : station);  // finished aging + this station's jobs
			}
			for (auto& m : msgs) Game::Notify(m);
			g_station = station;
			Send("dis.init", Cooking::BuildInit(g_station, g_device));
			g_prisma->Show(g_view);
			if (!g_prisma->HasFocus(g_view)) g_prisma->Focus(g_view, true);   // a second open (double activation) must not focus twice
			g_open = true;
			logger::info("cooking menu opened (station '{}')", station);
		});
		return true;
	}

	void Close()
	{
		SafeTask("cooking menu", [] { DoClose(); });
	}

	void CloseNow() { DoClose(); }

	void RefreshIfOpen()
	{
		if (!g_open) return;
		SafeTask("cooking menu", [] {
			if (g_open) Send("dis.stock", Cooking::BuildStockUpdate(g_station));
		});
	}

	namespace
	{
		std::atomic_bool g_mfOpen{ false };
	}
	void SetMenuFrameworkOpen(bool open)
	{
		if (g_mfOpen.exchange(open) != open) logger::info("SKSE Menu Framework window {} - Delicious input sinks {}", open ? "opened" : "closed", open ? "paused" : "active");
	}
	bool MenuFrameworkOpen() { return g_mfOpen.load(std::memory_order_relaxed); }
}
