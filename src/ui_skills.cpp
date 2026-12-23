// Delicious in Skyrim - block 7: Prisma skill tree view (copy of the ledger view plumbing).
// JS -> C++: dis_skills_ready, dis_skills_action {op: "learn", id}, dis_skills_sound, dis_skills_close, dis_skills_log
// C++ -> JS: DIS.receive("skills.init" | "skills.state" | "skills.result" | "skills.close", payload), DIS.input(action, pressed, device)
// Controller layout of the user (same as the cooking menu): no Y, no D-pad left/right, no shoulder buttons or triggers.
//   D-pad up/down + left stick move | left stick left/right: column / value | right stick left/right: tabs, up/down scroll |
//   A accept | B back | X secondary action | View help.  Keyboard: arrows/WASD, Enter/Space, Insert = back, Esc = close,
//   Q/E tabs, F secondary, H help.  Mouse: handled by the page.
#include "ui_skills.h"
#include "ui_ledger.h"
#include "skills.h"
#include "story.h"
#include "PrismaUI_API.h"
#include "uihost.h"
#include "restaurant.h"
#include "ui.h"
#include "ui_garden.h"
#include "util.h"

namespace DIS::SkillsUI
{
	namespace
	{
		PRISMA_UI_API::IVPrismaUI1* g_prisma = nullptr;
		PrismaView                  g_view = 0;
		std::atomic_bool            g_ready{ false }, g_open{ false };
		std::string                 g_device = "kbm";
		bool                        g_learn = false;  // game thread only

		constexpr const char* kViewPath = "DeliciousInSkyrim/skills/index.html";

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
				logger::error("skills ui: could not serialize {}: {}", type, e.what());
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
				logger::warn("skills ui: bad JSON from the page: {}", e.what());
				return json::object();
			}
		}

		void SendInit()
		{
			auto s = Skills::Model(g_learn);
			s["input"] = { { "device", g_device } };
			Send("skills.init", s);
		}

		void DoClose()
		{
			if (!g_open.exchange(false)) return;
			if (g_prisma && g_view) {
				Send("skills.close", json::object());
				g_prisma->Unfocus(g_view);
				g_prisma->Hide(g_view);
			}
			if (g_learn)
				if (auto l = Skills::CloseLine(); !l.empty()) Story::SayLine(l, false);
			logger::info("skill tree closed");
			UI::AfterMenuClose("skills", [] {
				if (!g_open && g_prisma && g_view && g_prisma->HasFocus(g_view)) {
					g_prisma->Unfocus(g_view);
					logger::warn("skills: view still had focus after closing - released");
				}
			});
		}

		void QueueInput(const char* action, bool pressed, const char* device)
		{
			std::string a = action, d = device;
			SafeTask("skills input", [a, pressed, d] {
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
			logger::info("skill tree view ready");
		}

		void OnReady(const char*)
		{
			SafeTask("skills", [] {
				if (g_open) SendInit();
			});
		}

		void OnAction(const char* arg)
		{
			auto j = ParseArg(arg);
			SafeTask("skills action", [j] {
				if (!g_open) return;
				std::string op = j.value("op", ""), id = j.value("id", ""), msg, line;
				bool ok = false;
				if (op == "learn") {
					if (!g_learn) msg = "Talk to Lumi to learn a skill (\"I want to learn something.\").";
					else ok = Skills::Learn(id, msg, line);
				}
				Game::PlayUISound(ok ? "UIMenuOK" : "UIMenuCancel");
				if (!line.empty()) Story::SayLine(line, false);
				auto st = Skills::Model(g_learn);
				Send("skills.result", { { "ok", ok }, { "id", id }, { "message", msg }, { "state", st } });
				if (ok) Story::Emit("EV_SKILL_LEARNED", { { "id", id } });
				UI::RefreshIfOpen();
			});
		}

		void OnSound(const char* arg)
		{
			auto        j = ParseArg(arg);
			std::string id = j.value("id", "select");
			std::string s = id == "back" || id == "error" ? "UIMenuCancel" : id == "ok" ? "UIMenuOK" : id == "tab" ? "UIMenuPrevNext" : "UIMenuFocus";
			SafeTask("skills sound", [s] { Game::PlayUISound(s.c_str()); });
		}

		void OnClose(const char*)
		{
			SafeTask("skills", [] { DoClose(); });
		}

		void OnLog(const char* arg)
		{
			if (arg) logger::info("[skills] {}", arg);
		}
	}

	void Init()
	{
		g_prisma = DIS::UIHost::Acquire();
		if (!g_prisma) {
			logger::warn("neither Prisma UI nor Magelight UI installed - the skill tree is not available");
			return;
		}
		g_view = g_prisma->CreateView(kViewPath, OnDomReady);
		g_prisma->Hide(g_view);
		g_prisma->RegisterJSListener(g_view, "dis_skills_ready", OnReady);
		g_prisma->RegisterJSListener(g_view, "dis_skills_action", OnAction);
		g_prisma->RegisterJSListener(g_view, "dis_skills_sound", OnSound);
		g_prisma->RegisterJSListener(g_view, "dis_skills_close", OnClose);
		g_prisma->RegisterJSListener(g_view, "dis_skills_log", OnLog);
		static Input input;
		if (auto mgr = RE::BSInputDeviceManager::GetSingleton()) mgr->AddEventSink(&input);
		logger::info("skill tree view created ({})", kViewPath);
	}

	bool IsOpen() { return g_open; }

	bool Open(bool learnMode)
	{
		if (!g_prisma || !g_view || !g_ready) {
			Game::Notify("Delicious: the skill tree needs Prisma UI or Magelight UI.");
			return false;
		}
		SafeTask("skills open", [learnMode] {
			if (UI::IsOpen()) UI::CloseNow();
			if (GardenUI::IsOpen()) GardenUI::CloseNow();
			if (LedgerUI::IsOpen()) LedgerUI::Close();
			g_learn = learnMode;
			SendInit();
			if (!g_open) {
				g_prisma->Show(g_view);
				g_prisma->Focus(g_view, true);
				g_open = true;
			}
			logger::info("skill tree opened ({})", learnMode ? "learn" : "view");
		});
		return true;
	}

	void Close()
	{
		SafeTask("skills", [] { DoClose(); });
	}

	void RefreshIfOpen()
	{
		if (!g_open) return;
		SafeTask("skills refresh", [] {
			if (g_open) Send("skills.state", Skills::Model(g_learn));
		});
	}
}
