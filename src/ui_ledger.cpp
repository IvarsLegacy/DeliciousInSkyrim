// Delicious in Skyrim - Prisma "Restaurant Ledger" (orders / menu board / build / design / staff).
// JS -> C++: dis_ledger_ready, dis_ledger_action {op, ...}, dis_ledger_sound, dis_ledger_close, dis_ledger_log
// C++ -> JS: DIS.receive("ledger.init" | "ledger.state" | "ledger.result" | "ledger.close", payload), DIS.input(action, pressed, device)
// Controller layout of the user (same as the cooking menu): no Y, no D-pad left/right, no shoulder buttons or triggers.
//   D-pad up/down + left stick move | left stick left/right: column / value | right stick left/right: tabs, up/down scroll |
//   A accept | B back | X secondary action | View help.  Keyboard: arrows/WASD, Enter/Space, Insert = back, Esc = close,
//   Q/E tabs, F secondary, H help.  Mouse: handled by the page.
#include "ui_ledger.h"
#include "story.h"
#include "PrismaUI_API.h"
#include "uihost.h"
#include "restaurant.h"
#include "ui.h"
#include "ui_garden.h"
#include "util.h"

namespace DIS::LedgerUI
{
	namespace
	{
		PRISMA_UI_API::IVPrismaUI1* g_prisma = nullptr;
		PrismaView                  g_view = 0;
		std::atomic_bool            g_ready{ false }, g_open{ false };
		std::string                 g_device = "kbm";
		std::string                 g_tab = "orders";  // game thread only

		constexpr const char* kViewPath = "DeliciousInSkyrim/ledger/index.html";

		void Invoke(const std::string& js)
		{
			if (g_prisma && g_view) g_prisma->Invoke(g_view, js.c_str());
		}

		void Send(const char* type, const json& payload)
		{
			std::string js;
			try {
				js = std::format("window.DIS && window.DIS.receive(\"{}\", {});", type, payload.dump(-1, ' ', true, json::error_handler_t::replace));
			} catch (const std::exception& e) {
				logger::error("ledger ui: could not serialize {}: {}", type, e.what());
				return;
			}
			Invoke(js);
		}

		json ParseArg(const char* arg)
		{
			if (!arg || !*arg) return json::object();
			try {
				auto j = json::parse(arg);
				return j.is_object() ? j : json::object();
			} catch (const std::exception& e) {
				logger::warn("ledger ui: bad JSON from the page: {}", e.what());
				return json::object();
			}
		}

		void SendInit()
		{
			auto s = Restaurant::BuildLedgerState();
			s["input"] = { { "device", g_device } };
			s["focusTab"] = g_tab;
			// serving pass / menu board show only their own panel; the ledger book is the one overview with all tabs
			// 14.12.2026 user: every area opens at its own place, only its own page (ledger book = status + stock)
			s["panel"] = (g_tab == "orders" || g_tab == "menu" || g_tab == "architect" || g_tab == "plating" || g_tab == "design" || g_tab == "cellarbuild" || g_tab == "sink" || g_tab == "warm" || g_tab == "icecellar" || g_tab == "supplier" || g_tab == "cookplan") ? g_tab : std::string("all");
			Send("ledger.init", s);
		}

		void DoClose()
		{
			if (!g_open.exchange(false)) return;
			if (g_prisma && g_view) {
				Send("ledger.close", json::object());
				g_prisma->Unfocus(g_view);
				g_prisma->Hide(g_view);
			}
			Restaurant::QueueWorldSync();
			logger::info("ledger closed");
			UI::AfterMenuClose("ledger", [] {
				if (!g_open && g_prisma && g_view && g_prisma->HasFocus(g_view)) {
					g_prisma->Unfocus(g_view);
					logger::warn("ledger: view still had focus after closing - released");
				}
			});
		}

		void QueueInput(const char* action, bool pressed, const char* device)
		{
			std::string a = action, d = device;
			SafeTask("ledger input", [a, pressed, d] {
				if (!g_open) return;
				g_device = d;
				Invoke(std::format("window.DIS && window.DIS.input(\"{}\", {}, \"{}\");", a, pressed ? "true" : "false", d));
			});
		}

		// own input sink (the cooking-menu sink only forwards to the cooking and garden views)
		class Input : public RE::BSTEventSink<RE::InputEvent*>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* ev, RE::BSTEventSource<RE::InputEvent*>*) override
			{
				if (!g_open || !ev || UI::MenuFrameworkOpen()) return RE::BSEventNotifyControl::kContinue;   // 11.12.: nothing while the Menu Framework is open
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
						case 210: act = "back"; break;      // Insert
						case 1: act = "close"; break;       // Esc
						case 16: act = "tabPrev"; break;    // Q
						case 18: act = "tabNext"; break;    // E
						case 33: act = "autofill"; break;   // F = secondary action
						case 35: act = "help"; break;       // H
						case 201: act = "scrollUp"; repeatable = true; break;
						case 209: act = "scrollDown"; repeatable = true; break;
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
			void Change(int o, int n, const char* neg, const char* pos)
			{
				if (o == n) return;
				if (o < 0) QueueInput(neg, false, "gamepad");
				if (o > 0) QueueInput(pos, false, "gamepad");
				if (n < 0) QueueInput(neg, true, "gamepad");
				if (n > 0) QueueInput(pos, true, "gamepad");
			}
			void Stick(const RE::ThumbstickEvent& t)
			{
				bool isLeft = t.idCode == RE::ThumbstickEvent::InputType::kLeftThumbstick;
				auto& s = isLeft ? left_ : right_;
				int nx = Axis(t.xValue, s.x), ny = Axis(t.yValue, s.y);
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
		void OnDomReady(PrismaView v)
		{
			if (g_prisma) g_prisma->Hide(v);
			g_ready = true;
			logger::info("ledger view ready");
		}

		void OnReady(const char*)
		{
			SafeTask("ledger", [] {
				if (g_open) SendInit();
			});
		}

		void OnAction(const char* arg)
		{
			auto j = ParseArg(arg);
			SafeTask("ledger action", [j] {
				if (!g_open) return;
				json res;
				try {
					res = Restaurant::LedgerAction(j);
				} catch (const std::exception& e) {
					logger::error("ledger ui: action failed: {}", e.what());
					res = { { "ok", false }, { "messages", { "Something went wrong - see DeliciousCore.log." } }, { "fade", false } };
				}
				Game::PlayUISound(res.value("ok", false) ? "UIMenuOK" : "UIMenuCancel");
				Send("ledger.result", { { "requestId", j.value("requestId", 0) }, { "op", j.value("op", "") }, { "result", res }, { "state", Restaurant::BuildLedgerState() } });
				UI::RefreshIfOpen();
			});
		}

		void OnSound(const char* arg)
		{
			auto        j = ParseArg(arg);
			std::string id = j.value("id", "select");
			std::string s = id == "back" || id == "error" ? "UIMenuCancel" : id == "ok" ? "UIMenuOK" : id == "tab" ? "UIMenuPrevNext" : "UIMenuFocus";
			SafeTask("ledger sound", [s] { Game::PlayUISound(s.c_str()); });
		}

		void OnClose(const char*)
		{
			SafeTask("ledger", [] { DoClose(); });
		}

		void OnLog(const char* arg)
		{
			if (arg) logger::info("[ledger] {}", arg);
		}
	}

	void Init()
	{
		g_prisma = DIS::UIHost::Acquire();
		if (!g_prisma) {
			logger::warn("neither Prisma UI nor Magelight UI installed - the restaurant ledger is not available");
			return;
		}
		g_view = g_prisma->CreateView(kViewPath, OnDomReady);
		g_prisma->Hide(g_view);
		g_prisma->RegisterJSListener(g_view, "dis_ledger_ready", OnReady);
		g_prisma->RegisterJSListener(g_view, "dis_ledger_action", OnAction);
		g_prisma->RegisterJSListener(g_view, "dis_ledger_sound", OnSound);
		g_prisma->RegisterJSListener(g_view, "dis_ledger_close", OnClose);
		g_prisma->RegisterJSListener(g_view, "dis_ledger_log", OnLog);
		static Input input;
		if (auto mgr = RE::BSInputDeviceManager::GetSingleton()) mgr->AddEventSink(&input);
		logger::info("ledger view created ({})", kViewPath);
	}

	bool IsOpen() { return g_open; }

	bool Open(const std::string& tab)
	{
		if (!g_prisma || !g_view || !g_ready) {
			Game::Notify("Delicious: the restaurant ledger needs Prisma UI or Magelight UI.");
			return false;
		}
		SafeTask("ledger open", [tab] {
			if (UI::IsOpen()) UI::CloseNow();              // runde 4 (P3): synchronously, before the ledger takes the focus
			if (GardenUI::IsOpen()) GardenUI::CloseNow();
			g_tab = tab.empty() ? "orders" : tab;
			SendInit();
			if (!g_open) {
				g_prisma->Show(g_view);
				g_prisma->Focus(g_view, true);
				g_open = true;
			}
			logger::info("ledger opened (tab '{}')", g_tab);
			Story::Emit("EV_LEDGER_OPEN", { { "tab", g_tab } });
		});
		return true;
	}

	void Close()
	{
		SafeTask("ledger", [] { DoClose(); });
	}

	void RefreshIfOpen()
	{
		if (!g_open) return;
		SafeTask("ledger refresh", [] {
			if (g_open) Send("ledger.state", Restaurant::BuildLedgerState());
		});
	}
}
