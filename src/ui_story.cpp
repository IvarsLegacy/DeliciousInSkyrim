// Delicious in Skyrim - story view (subtitles, tutorial card, talk window). JS -> C++: dis_story_ready, dis_story_choice {id},
// dis_story_close, dis_story_log, dis_story_cor {h} (corruption bar height for the shared widget spot). C++ -> JS: DIS.settings, DIS.subtitle(who, text, seconds), DIS.clearSubtitle(),
// DIS.tutorial(card), DIS.talk(model), DIS.input(action, pressed, device).
#include "ui_story.h"
#include "PrismaUI_API.h"
#include "uihost.h"
#include "ui.h"
#include "uisettings.h"
#include "util.h"

namespace DIS::StoryUI
{
	namespace
	{
		PRISMA_UI_API::IVPrismaUI1* g_prisma = nullptr;
		PrismaView                  g_view = 0;
		std::atomic_bool            g_ready{ false }, g_talk{ false }, g_shown{ false };
		json                        g_settings = json::object();
		json                        g_card = json::object();      // last tutorial card (re-sent after the page loads)
		std::atomic_bool            g_cardAway{ false };          // 11.12.: player outside our worlds -> card hidden
		json                        g_cor = json::object();       // last corruption bar (phase C2a)
		json                        g_boss = json::object();      // last boss bar (phase C2b)
		json                        g_layout = json::object();    // shared widget slot {x, y, scale, preview} (interface settings)
		std::function<void(const std::string&)> g_onChoice;
		std::function<void()>                   g_onClose;

		constexpr const char* kViewPath = "DeliciousInSkyrim/story/index.html";

		std::string J(const json& j) { return j.dump(-1, ' ', true, json::error_handler_t::replace); }

		void Invoke(const std::string& js)
		{
			if (g_prisma && g_view && g_ready) g_prisma->Invoke(g_view, js.c_str());
		}

		// 11.12. perf 2: the full-screen view is only shown while it has something on screen (subtitle, card, corruption bar,
		// boss bar, talk window) - like the toast view. Every content push carries a number; the page answers dis_story_idle
		// with the number of the last push once everything has faded out, and only a current answer hides the view.
		std::atomic_bool g_content{ false };
		std::atomic_int  g_gen{ 0 };
		std::string Content(const std::string& js)
		{
			g_content = true;
			return std::format("window.__g={};{}", ++g_gen, js);
		}

		// HUD part hidden while vanilla menus (inventory, map, journal, dialogue, console ...) or the loading screen are open
		std::atomic_bool g_gameLoaded{ false };  // 10.12. boot fix: nothing shows before a save is loaded / a new game started (intro, logo, main menu)

		bool HudAllowed()
		{
			if (!g_gameLoaded) return false;
			auto ui = RE::UI::GetSingleton();
			if (!ui) return false;
			static const std::array<std::string_view, 19> kBlock{ RE::InventoryMenu::MENU_NAME, RE::MagicMenu::MENU_NAME, RE::MapMenu::MENU_NAME,
				RE::JournalMenu::MENU_NAME, RE::StatsMenu::MENU_NAME, RE::LoadingMenu::MENU_NAME, RE::MainMenu::MENU_NAME, RE::TweenMenu::MENU_NAME,
				RE::ContainerMenu::MENU_NAME, RE::BarterMenu::MENU_NAME, RE::FavoritesMenu::MENU_NAME, RE::LockpickingMenu::MENU_NAME,
				RE::BookMenu::MENU_NAME, RE::SleepWaitMenu::MENU_NAME, RE::DialogueMenu::MENU_NAME, RE::CraftingMenu::MENU_NAME,
				RE::LevelUpMenu::MENU_NAME, RE::Console::MENU_NAME, RE::RaceSexMenu::MENU_NAME };
			for (auto m : kBlock)
				if (ui->IsMenuOpen(m)) return false;
			return true;
		}

		void UpdateVisibility()
		{
			if (!g_prisma || !g_view || !g_ready) return;
			// 11.12. round 3 (user: hitches came back after the night's changes; before them - view always shown - none): the
			// hide-when-idle of perf 2 is OFF by default again (story.json ui.hideWhenIdle). Every Prisma Show/Hide of this
			// full-screen view is a candidate for the 100-200 ms hitches on the user's machine (not reproducible in the harness).
			bool hideIdle = g_settings.is_object() && g_settings.value("hideWhenIdle", false);
			bool want = g_talk || UISettings::Preview() || ((g_content || !hideIdle) && HudAllowed());  // preview / move mode: shown also while menus are open
			if (want && !g_shown.exchange(true)) {
				static bool first = true;
				if (first) {
					first = false;
					logger::info("story view: first show (game loaded {})", g_gameLoaded.load());
				}
				g_prisma->Show(g_view);
			}
			else if (!want && g_shown.exchange(false)) g_prisma->Hide(g_view);
		}

		void OnDomReady(PrismaView v)
		{
			g_ready = true;
			if (g_prisma) {
				g_prisma->SetOrder(v, 20);  // above the garden HUD / menus: the tutorial card explains them
				g_prisma->Hide(v);
			}
			g_shown = false;
			SafeTask("story view", [] {
				Invoke(std::format("window.DIS && window.DIS.settings({});", J(g_settings)));
				Invoke(std::format("window.DIS && window.DIS.layout && window.DIS.layout({});", J(UISettings::SlotJson())));
				if (!g_card.empty() && !g_cardAway) Invoke(Content(std::format("window.DIS && window.DIS.tutorial({});", J(g_card))));   // page idle check sorts out hidden ones
				if (!g_cor.empty()) Invoke(Content(std::format("window.DIS && window.DIS.corruption && window.DIS.corruption({});", J(g_cor))));
				if (!g_boss.empty()) Invoke(Content(std::format("window.DIS && window.DIS.boss && window.DIS.boss({});", J(g_boss))));
				UpdateVisibility();
			});
			logger::info("story view ready");
		}

		json Parse(const char* a)
		{
			if (!a || !*a) return json::object();
			try {
				auto j = json::parse(a);
				return j.is_object() ? j : json::object();
			} catch (...) {
				return json::object();
			}
		}

		void OnReady(const char*) {}
		void OnChoice(const char* a)
		{
			auto id = Parse(a).value("id", std::string());
			SafeTask("story choice", [id] {
				Game::PlayUISound("UIMenuOK");
				if (g_onChoice) g_onChoice(id);
			});
		}
		void OnClose(const char*)
		{
			SafeTask("story close", [] {
				if (g_onClose) g_onClose();
			});
		}
		// shared widget spot: visible height of the corruption bar (vh, 0 = hidden) -> the garden HUD / carry panel stack below it
		void OnCorHeight(const char* a)
		{
			auto j = Parse(a);
			UISettings::NoteCorruptionHeight(static_cast<float>(JNum(j, "h", 0.0)));
		}
		void OnIdle(const char* a)
		{
			int gen = static_cast<int>(JNum(Parse(a), "gen", -1.0));
			SafeTask("story idle", [gen] {
				if (gen != g_gen.load()) return;   // something new arrived meanwhile
				g_content = false;
				UpdateVisibility();
			});
		}
		void OnLog(const char* a)
		{
			if (a) logger::info("[story view] {}", a);
		}

		class Events : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* e, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				// runde 4 (user: talk choices only reacted after the current line): a vanilla menu that closes while our talk window is
				// open (Thornvale's hidden dialogue menu, a HUD / message box) may leave the Prisma view without input focus - take it back
				bool refocus = e && !e->opening && g_talk;
				SafeTask("story view", [refocus] {
					UpdateVisibility();
					if (refocus && g_talk && g_prisma && g_view && !g_prisma->HasFocus(g_view)) {
						g_prisma->Focus(g_view, false);
						static int n = 0;
						if (n++ < 10) logger::info("talk window: focus taken back after a game menu closed");
					}
				});
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_events;
		bool g_registered = false;
	}

	void Init()
	{
		g_prisma = DIS::UIHost::Acquire();
		if (!g_prisma) {
			logger::warn("neither Prisma UI nor Magelight UI installed - story subtitles/tutorial use notifications only");
			return;
		}
		g_view = g_prisma->CreateView(kViewPath, OnDomReady);
		g_prisma->Hide(g_view);
		g_prisma->RegisterJSListener(g_view, "dis_story_ready", OnReady);
		g_prisma->RegisterJSListener(g_view, "dis_story_choice", OnChoice);
		g_prisma->RegisterJSListener(g_view, "dis_story_close", OnClose);
		g_prisma->RegisterJSListener(g_view, "dis_story_log", OnLog);
		g_prisma->RegisterJSListener(g_view, "dis_story_idle", OnIdle);
		g_prisma->RegisterJSListener(g_view, "dis_story_cor", OnCorHeight);
		logger::info("story view created ({})", kViewPath);
	}

	void RegisterEvents()
	{
		if (g_registered) return;
		if (auto ui = RE::UI::GetSingleton()) {
			ui->AddEventSink<RE::MenuOpenCloseEvent>(&g_events);
			g_registered = true;
		}
		SafeTask("story view", [] { UpdateVisibility(); });
	}

	bool Ready() { return g_ready; }

	bool HudAllowedNow() { return HudAllowed(); }

	void ApplyLayout(const json& layout)
	{
		g_layout = layout;
		Invoke(std::format("window.DIS && window.DIS.layout && window.DIS.layout({});", J(layout)));
		UpdateVisibility();
	}

	void SetHandlers(std::function<void(const std::string&)> onChoice, std::function<void()> onClose)
	{
		g_onChoice = std::move(onChoice);
		g_onClose = std::move(onClose);
	}

	void ApplySettings(const json& s)
	{
		g_settings = s.is_object() ? s : json::object();
		if (g_prisma && g_view) SafeTask("story view settings", [] { UpdateVisibility(); });
		Invoke(std::format("window.DIS && window.DIS.settings({});", J(g_settings)));
	}

	void Subtitle(const std::string& speaker, const std::string& text, double seconds)
	{
		if (!g_ready) {  // no Prisma: vanilla notification as a fallback
			Game::Notify(speaker.empty() ? text : speaker + ": " + text);
			return;
		}
		auto js = Content(std::format("window.DIS && window.DIS.subtitle({}, {}, {});", J(speaker), J(text), seconds));
		UpdateVisibility();
		Invoke(js);
	}

	void ClearSubtitle() { Invoke("window.DIS && window.DIS.clearSubtitle();"); }

	// 11.12. round 3 (user): the tutorial card stays hidden while the player is outside our worlds (Skyrim, foreign interiors)
	// and comes back with the last model on return. Story::Tick decides (SetCardAway).
	void Tutorial(const json& card)
	{
		g_card = card;
		json shown = g_cardAway ? json{ { "visible", false } } : card;
		auto js = std::format("window.DIS && window.DIS.tutorial({});", J(shown));
		if (shown.value("visible", false)) js = Content(js);
		UpdateVisibility();
		Invoke(js);
	}
	void SetCardAway(bool away)
	{
		if (g_cardAway.exchange(away) == away) return;
		logger::info("story view: tutorial card {}", away ? "hidden (player outside our worlds)" : "shown again (back in our worlds)");
		if (g_card.is_null() || g_card.empty()) return;
		json keep = g_card;
		Tutorial(keep);
	}

	void Corruption(const json& model)
	{
		g_cor = model;
		auto js = std::format("window.DIS && window.DIS.corruption && window.DIS.corruption({});", J(model));
		if (model.value("visible", false) && model.value("state", std::string()) != "sealed") js = Content(js);
		UpdateVisibility();
		Invoke(js);
	}

	void Boss(const json& model)
	{
		g_boss = model;
		auto js = std::format("window.DIS && window.DIS.boss && window.DIS.boss({});", J(model));
		if (model.value("visible", false)) js = Content(js);
		UpdateVisibility();
		Invoke(js);
	}

	// ---- 11.12. hpbar (user): world-anchored node health bars
	namespace
	{
		struct NodeBar
		{
			RE::NiPoint3 top;                 // world point above the object's top (bounds), fixed at the last hit
			std::string  name;
			double       pct{ 100.0 };
			bool         corrupt{ false };
			double       last{ 0.0 };         // steady seconds of the last hit
			bool         broken{ false };
		};
		std::mutex                                 g_barLock;
		std::unordered_map<RE::FormID, NodeBar>    g_bars;
		std::atomic_int                            g_barCount{ 0 };
		bool                                       g_barsSent = false;   // game thread: the page shows bars (send one empty list after the last)
		double                                     g_barNext = 0.0;

		double SteadyNow() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

		// top centre of the object: OBND x scale (like Lumi's target height), else the 3D bound sphere
		RE::NiPoint3 TopOf(RE::TESObjectREFR* r)
		{
			RE::NiPoint3 p = r->GetPosition();
			auto  bmin = r->GetBoundMin(), bmax = r->GetBoundMax();
			float sc = r->GetScale();
			auto  root = r->Get3D();
			if (root && root->worldBound.radius > 1.0f && root->worldBound.radius < 3000.0f) {
				p.x = root->worldBound.center.x;
				p.y = root->worldBound.center.y;
			}
			if (bmax.z > bmin.z) p.z = r->GetPositionZ() + sc * bmax.z;
			else if (root && root->worldBound.radius > 1.0f && root->worldBound.radius < 3000.0f) p.z = root->worldBound.center.z + root->worldBound.radius * 0.8f;
			else p.z += 80.0f;
			p.z += 22.0f;
			return p;
		}
	}

	void NodeHealth(RE::TESObjectREFR* ref, const std::string& name, double remaining, bool corrupt, float maxHeight)
	{
		if (!g_prisma || !g_view || !g_ready) {   // no Prisma: short vanilla notification as before
			Game::Notify(std::format("{}: {:.0f} %", name, std::clamp(remaining, 0.0, 1.0) * 100.0));
			return;
		}
		if (!ref) return;
		NodeBar b;
		b.top = TopOf(ref);
		if (maxHeight > 0.0f) b.top.z = (std::min)(b.top.z, ref->GetPositionZ() + maxHeight * ref->GetScale() + 22.0f);
		b.name = name;
		b.pct = std::round(std::clamp(remaining, 0.0, 1.0) * 1000.0) / 10.0;
		b.corrupt = corrupt;
		b.last = SteadyNow();
		b.broken = b.pct <= 0.0;
		auto id = ref->GetFormID();
		{
			std::scoped_lock l(g_barLock);
			g_bars[id] = b;
			g_barCount = static_cast<int>(g_bars.size());
		}
	}

	void NodeBarsFrame()
	{
		if (g_barCount.load() == 0 && !g_barsSent) return;
		if (!g_prisma || !g_view || !g_ready) return;
		double now = SteadyNow();
		if (now < g_barNext) return;
		g_barNext = now + 1.0 / 30.0;
		constexpr double kFadeAfter = 4.0, kFadeBroken = 0.7, kFadeTime = 0.45;
		constexpr float  kMaxDist = 3000.0f;
		// the game's own world->screen matrix and viewport of the main scene (as used by TrueHUD etc.); Main::WorldRootCamera()
		// projected nonsense in the first in-game test (x -78 %, distance ~3000 for a stone 520 away)
		static REL::Relocation<float(*)[4]>        worldToCam{ RELOCATION_ID(519579, 406126) };
		static REL::Relocation<RE::NiRect<float>*> viewPort{ RELOCATION_ID(519618, 406160) };
		auto pcam = RE::PlayerCamera::GetSingleton();
		bool cam = pcam && pcam->cameraRoot;
		RE::NiPoint3 eye = cam ? pcam->cameraRoot->world.translate : RE::NiPoint3{};
		json arr = json::array();
		{
			std::scoped_lock l(g_barLock);
			for (auto it = g_bars.begin(); it != g_bars.end();) {
				auto& b = it->second;
				double age = now - b.last, life = b.broken ? kFadeBroken : kFadeAfter;
				if (age > life + kFadeTime) {
					it = g_bars.erase(it);
					continue;
				}
				bool  vis = false;
				float x = 0, y = 0, z = 0, dist = eye.GetDistance(b.top);
				if (cam && dist < kMaxDist && RE::NiCamera::WorldPtToScreenPt3(worldToCam.get(), *viewPort.get(), b.top, x, y, z, 1e-5f) && z > 0.0f &&
					x > -0.05f && x < 1.05f && y > -0.05f && y < 1.05f)
					vis = true;
				static int dbg = 0;
				if (dbg < 400 && (dbg++ % 20) == 0)
					logger::info("node bars: {:08X} eye ({:.0f},{:.0f},{:.0f}) top ({:.0f},{:.0f},{:.0f}) dist {:.0f} -> x {:.3f} y {:.3f} z {:.3f} vis {}",
						it->first, eye.x, eye.y, eye.z, b.top.x, b.top.y, b.top.z, dist, x, y, z, vis);
				// size: full close up, a bit smaller far away (0.6 at 3000)
				double s = std::clamp(1.15 - static_cast<double>(dist) / 5500.0, 0.6, 1.1);
				arr.push_back({ { "id", it->first }, { "x", std::round(x * 10000.0) / 100.0 }, { "y", std::round((1.0 - y) * 10000.0) / 100.0 },
					{ "s", std::round(s * 100.0) / 100.0 }, { "vis", vis }, { "fade", age > life }, { "pct", b.pct }, { "corrupt", b.corrupt }, { "name", b.name } });
				++it;
			}
			g_barCount = static_cast<int>(g_bars.size());
		}
		if (arr.empty()) {
			if (!g_barsSent) return;
			g_barsSent = false;
			Invoke("window.DIS && window.DIS.nodebars && window.DIS.nodebars([]);");
			return;
		}
		auto js = std::format("window.DIS && window.DIS.nodebars && window.DIS.nodebars({});", J(arr));
		if (!g_barsSent) {
			static int n = 0;
			if (n++ < 12) logger::info("node bars: {} bar(s), first {}", arr.size(), arr[0].dump());
			g_barsSent = true;
			js = Content(js);   // view shown (hide-when-idle mode), page answers idle after the last bar
			UpdateVisibility();
		}
		Invoke(js);
	}

	void LookInfo(const std::string& title, const std::string& text)
	{
		if (!g_prisma || !g_view || !g_ready) return;
		static std::string last;
		json m = title.empty() ? json(nullptr) : json{ { "title", title }, { "text", text } };
		auto key = m.dump();
		if (key == last) return;
		last = key;
		auto js = std::format("window.DIS && window.DIS.lookinfo && window.DIS.lookinfo({});", J(m));
		if (!title.empty()) js = Content(js);
		UpdateVisibility();
		Invoke(js);
	}

	bool TalkOpen() { return g_talk; }

	void Talk(const json& model)
	{
		if (!g_prisma || !g_view || !g_ready) return;
		json m = model;
		m["open"] = true;
		Invoke(Content(std::format("window.DIS && window.DIS.talk({});", J(m))));
		if (!g_talk.exchange(true)) {
			UpdateVisibility();
			g_prisma->Focus(g_view, false);   // 13.12. (user): the world keeps running while talking, like the vanilla dialogue
		}
	}

	void CloseTalk()
	{
		if (!g_talk.exchange(false)) return;
		Invoke("window.DIS && window.DIS.talk({open:false});");
		if (g_prisma && g_view) g_prisma->Unfocus(g_view);
		UpdateVisibility();
		UI::AfterMenuClose("talk", [] {
			if (!g_talk && g_prisma && g_view && g_prisma->HasFocus(g_view)) {
				g_prisma->Unfocus(g_view);
				logger::warn("talk window: story view still had focus after closing - released");
			}
		});
	}

	void Input(const std::string& action, bool pressed, const std::string& device)
	{
		if (!g_talk) return;
		Invoke(std::format("window.DIS && window.DIS.input(\"{}\", {}, \"{}\");", action, pressed ? "true" : "false", device));
	}

	void SetGameLoaded(bool on)
	{
		g_gameLoaded = on;
		SafeTask("story view", [] { UpdateVisibility(); });
	}
}
