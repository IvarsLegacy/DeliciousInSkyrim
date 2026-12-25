// 22.12.2026: UI host selection + Magelight UI adapter (see uihost.h).
// The pages stay in Data/PrismaUI/views/DeliciousInSkyrim/<view>/ - one copy of the files for both hosts;
// Magelight gets absolute paths to them (each page only reads files inside its own folder).
#include "uihost.h"

#include "MagelightUI_API.h"

namespace ML = MAGELIGHT_API;

namespace DIS::UIHost
{
	namespace
	{
		const char* g_name = "none";

		std::string ExeDirU8()
		{
			wchar_t buf[MAX_PATH]{};
			GetModuleFileNameW(nullptr, buf, MAX_PATH);
			auto u = std::filesystem::path(buf).parent_path().u8string();
			return std::string(reinterpret_cast<const char*>(u.data()), u.size());
		}

		std::string ReadChoice()
		{
			std::ifstream f("Data/SKSE/Plugins/Delicious/DeliciousCore.json", std::ios::binary);
			if (!f) return "auto";
			try {
				auto j = nlohmann::json::parse(f, nullptr, true, true);
				auto s = j.value("uiHost", std::string("auto"));
				for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				return s;
			} catch (...) {
				return "auto";
			}
		}

		// Keyboard -> abstract actions inside the page (Magelight only, see Focus). Same table as ui.cpp's Input sink:
		// [action, repeatable]; a repeatable action also gets its release, the page repeats it while held.
		// Installed once per page load; skipped while a text field has the focus.
		constexpr const char* kKeyShim = R"JS((function(){
if (window.__disMlKeys) return; window.__disMlKeys = 1;
var K = {ArrowUp:['up',1],KeyW:['up',1],ArrowDown:['down',1],KeyS:['down',1],ArrowLeft:['left',1],KeyA:['left',1],
ArrowRight:['right',1],KeyD:['right',1],Enter:['accept',0],NumpadEnter:['accept',0],Space:['accept',0],Insert:['back',0],
KeyQ:['tabPrev',0],KeyE:['tabNext',0],Digit1:['star1',0],Digit2:['star2',0],Digit3:['star3',0],Digit4:['star4',0],
Digit5:['star5',0],KeyF:['autofill',0],Equal:['plus',1],NumpadAdd:['plus',1],Minus:['minus',1],NumpadSubtract:['minus',1],
KeyC:['cook',0],KeyH:['help',0],KeyR:['water',0],PageUp:['scrollUp',1],PageDown:['scrollDown',1]};
function typing(t){ return t && (t.tagName==='INPUT' || t.tagName==='TEXTAREA' || t.tagName==='SELECT' || t.isContentEditable); }
function send(a, p){ if (window.DIS && typeof window.DIS.input === 'function') window.DIS.input(a, p, 'kbm'); }
window.addEventListener('keydown', function(e){
  var k = K[e.code]; if (!k || typing(e.target) || e.ctrlKey || e.altKey || e.metaKey) return;
  e.preventDefault(); e.stopPropagation(); if (!e.repeat) send(k[0], true);
}, true);
window.addEventListener('keyup', function(e){
  var k = K[e.code]; if (!k || typing(e.target)) return;
  e.preventDefault(); e.stopPropagation(); if (k[1]) send(k[0], false);
}, true);
})();)JS";

		// ------------------------------------------------------------------------------------------- Magelight adapter
		class MagelightAdapter final : public PRISMA_UI_API::IVPrismaUI1
		{
		public:
			const ML::MagelightApi4* api = nullptr;
			ML::ModId                mod = 0;

			struct ViewState
			{
				bool                                   panel = false;
				bool                                   shown = false;
				bool                                   releasing = false;  // our own Unfocus: the next UIModeExited is expected
				PRISMA_UI_API::JSListenerCallback      close = nullptr;    // the page's own close listener ("..._close")
			};
			std::mutex                              lock;
			std::unordered_map<ML::ViewId, ViewState> views;
			std::atomic<ML::ViewId>                 focus{ 0 };   // our view that holds (or has requested) UI mode

			bool Has(std::uint32_t packed) const { return api && api->hostVersionNumber >= packed; }
			bool HitTest() const { return Has(10902) && api->QueryCapability && api->QueryCapability("hitTest") == 1; }

			static void Tramp(ML::ViewId, const char* arg, void* user)
			{
				if (auto cb = reinterpret_cast<PRISMA_UI_API::JSListenerCallback>(user)) cb(arg ? arg : "");
			}
			static void EvalTramp(ML::ViewId, const char* result, const char*, void* user)
			{
				if (auto cb = reinterpret_cast<PRISMA_UI_API::JSCallback>(user)) cb(result ? result : "");
			}

			void CloseByHost(ML::ViewId v, const char* why)
			{
				PRISMA_UI_API::JSListenerCallback cb = nullptr;
				{
					std::scoped_lock l(lock);
					if (auto it = views.find(v); it != views.end()) cb = it->second.close;
				}
				logger::info("Magelight: view {} lost UI mode ({}) - closing it", v, why);
				if (cb) cb("{}");
			}

			void OnEvent(const ML::EventData* ev)
			{
				if (!ev) return;
				const ML::ViewId v = ev->view;
				switch (ev->type) {
				case ML::Event::UIModeEntered:
					{
						std::scoped_lock l(lock);
						if (views.contains(v)) focus = v;
					}
					break;
				case ML::Event::UIModeExited:
					{
						bool expected = false, ours = false;
						{
							std::scoped_lock l(lock);
							if (auto it = views.find(v); it != views.end()) {
								ours = true;
								expected = it->second.releasing;
								it->second.releasing = false;
							}
						}
						if (!ours) break;
						if (focus == v) {
							focus = 0;
							// Escape, the host's toggle key, a load boundary: the page did not ask to close - close it like its own close button
							if (!expected) CloseByHost(v, "Escape / host key / load");
						}
					}
					break;
				case ML::Event::UIModeRefused:
					if (focus == v) {
						focus = 0;
						CloseByHost(v, ev->detail && *ev->detail ? ev->detail : "refused");
					}
					break;
				case ML::Event::ViewLoadFailed:
					logger::error("Magelight: page of view {} failed to load: {}", v, ev->detail ? ev->detail : "");
					break;
				case ML::Event::ConsoleMessage:
					if (ev->x >= 2) logger::warn("Magelight page {} (line {}): {}", v, ev->y, ev->detail ? ev->detail : "");
					break;
				case ML::Event::RenderDead:
					logger::error("Magelight: the overlay turned itself off for this session - Delicious menus are unavailable");
					break;
				default:
					break;
				}
			}

			static void EventThunk(const ML::EventData* ev, void* user) { static_cast<MagelightAdapter*>(user)->OnEvent(ev); }
			static void LogThunk(int level, const char* msg, void*)
			{
				if (level >= 2) logger::error("Magelight: {}", msg ? msg : "");
				else if (level == 1) logger::warn("Magelight: {}", msg ? msg : "");
				else logger::info("Magelight: {}", msg ? msg : "");
			}

			bool Init(const ML::MagelightApi4* a)
			{
				api = a;
				ML::ModDesc d{};
				d.size = sizeof(d);
				d.modId = "DeliciousInSkyrim";
				d.displayName = "Delicious in Skyrim";
				d.modVersion = ML::PackVersion(1, 2, 1);
				d.minHostVersion = ML::PackVersion(1, 0, 0);
				d.callbackThread = ML::CallbackThread::GameThread;
				d.onEvent = &EventThunk;
				d.onLog = &LogThunk;
				d.user = this;
				d.sessionName = nullptr;
				auto r = api->RegisterMod(&d, &mod);
				if (r != ML::Result::Ok || !mod) {
					logger::warn("Magelight UI: RegisterMod refused (result {}, host {}) - falling back", static_cast<int>(r), api->hostVersionNumber);
					api = nullptr;
					return false;
				}
				return true;
			}

			// ---- IVPrismaUI1
			PrismaView CreateView(const char* htmlPath, PRISMA_UI_API::OnDomReadyCallback onDomReady) noexcept override
			{
				if (!api || !htmlPath) return 0;
				std::string rel = htmlPath;
				std::string full = ExeDirU8() + "\\Data\\PrismaUI\\views\\" + rel;
				std::replace(full.begin(), full.end(), '/', '\\');
				// view name = the folder of the page ("DeliciousInSkyrim/cooking/index.html" -> "cooking")
				std::string name = rel;
				if (auto p = name.find('/'); p != std::string::npos) name = name.substr(p + 1);
				if (auto p = name.find('/'); p != std::string::npos) name = name.substr(0, p);
				const bool hud = name == "gardenhud" || name == "toast";   // never take input: HUD layer, click-through

				ML::ViewDesc d{};
				d.size = sizeof(d);
				d.name = name.c_str();
				d.htmlPath = full.c_str();
				d.anchor = ML::Anchor::TopLeft;
				d.fullscreen = true;
				d.clickThrough = hud;
				d.startVisible = false;
				// the story view (tutorial card, talk window, subtitles) explains the menus, so it sits above them like under
				// Prisma (order 20): own layer + content hit test, its empty parts let the mouse through (1.9.2+)
				const bool story = name == "story" && HitTest();
				d.layer = hud ? ML::Layer::Hud : (story ? ML::Layer::Popup : ML::Layer::Panel);
				d.uiScale = 0.0f;
				d.onDomReady = onDomReady;
				ML::ViewId out = 0;
				auto r = api->CreateViewEx(mod, &d, &out);
				if (r != ML::Result::Ok || !out) {
					const char* why = api->GetLastErrorMessage ? api->GetLastErrorMessage(mod) : "";
					logger::error("Magelight: view '{}' not created (result {}): {}", name, static_cast<int>(r), why ? why : "");
					return 0;
				}
				{
					std::scoped_lock l(lock);
					views[out].panel = !hud;
				}
				if (story) {
					auto h = api->SetViewHitTest(out, ML::kHitTestContent);
					if (h != ML::Result::Ok) logger::warn("Magelight: hit test for '{}' not set (result {})", name, static_cast<int>(h));
				}
				logger::info("Magelight: view '{}' = {} ({})", name, out, hud ? "hud" : (story ? "popup, content hit test" : "panel"));
				return out;
			}

			void Invoke(PrismaView view, const char* script, PRISMA_UI_API::JSCallback callback) noexcept override
			{
				if (!api || !view || !script) return;
				if (callback && Has(1400)) api->EvalJS(view, script, &EvalTramp, reinterpret_cast<void*>(callback));
				else api->InvokeJS(view, script);
			}

			void InteropCall(PrismaView view, const char* fn, const char* arg) noexcept override
			{
				if (api && view && fn) api->InteropCall(view, fn, arg ? arg : "");
			}

			void RegisterJSListener(PrismaView view, const char* fn, PRISMA_UI_API::JSListenerCallback cb) noexcept override
			{
				if (!api || !view || !fn || !cb) return;
				auto r = api->RegisterJSListenerEx(view, fn, &Tramp, reinterpret_cast<void*>(cb));
				if (r != ML::Result::Ok) logger::warn("Magelight: listener '{}' not registered (result {})", fn, static_cast<int>(r));
				std::string n = fn;
				if (n.size() >= 5 && n.compare(n.size() - 5, 5, "close") == 0) {
					std::scoped_lock l(lock);
					views[view].close = cb;
				}
			}

			bool HasFocus(PrismaView view) noexcept override { return view && focus == view; }

			bool Focus(PrismaView view, bool pauseGame, bool) noexcept override
			{
				if (!api || !view) return false;
				std::uint32_t flags = pauseGame ? ML::kUIModeFlagPause : ML::kUIModeFlagNone;
				if (Has(10100)) flags |= ML::kUIModeFlagReclaim;   // a quick close + reopen keeps the mode instead of losing it
				api->RaiseView(view);                                  // the view that takes the input is the top one of its layer
				{
					std::scoped_lock l(lock);
					views[view].releasing = false;
				}
				auto r = api->RequestUIMode(view, flags);
				if (r != ML::Result::Ok) {
					const char* why = api->GetLastErrorMessage ? api->GetLastErrorMessage(mod) : "";
					logger::warn("Magelight: UI mode for view {} refused (result {}): {}", view, static_cast<int>(r), why ? why : "");
					return false;
				}
				focus = view;
				// Under Magelight's UI mode the KEYBOARD goes to the page and no longer reaches the game's input
				// devices, so our BSInputDeviceManager sinks stay silent (tested 22.12.: arrows/Enter/H did nothing).
				// The page then translates its own key events into the same abstract actions the sinks send
				// (window.DIS.input(action, pressed, "kbm")), with the same key table as ui.cpp. Escape is left to
				// Magelight (it ends UI mode -> CloseByHost). The gamepad stays the game's (no SetViewGamepad), so
				// the sinks keep handling it exactly as under Prisma.
				api->InvokeJS(view, kKeyShim);
				return true;
			}

			void Unfocus(PrismaView view) noexcept override
			{
				if (!api || !view || focus != view) return;
				{
					std::scoped_lock l(lock);
					views[view].releasing = true;
				}
				focus = 0;
				api->ReleaseUIMode(mod);
			}

			void Show(PrismaView view) noexcept override
			{
				if (!api || !view) return;
				{
					std::scoped_lock l(lock);
					views[view].shown = true;
				}
				api->ShowView(view, true);
			}

			void Hide(PrismaView view) noexcept override
			{
				if (!api || !view) return;
				{
					std::scoped_lock l(lock);
					views[view].shown = false;
				}
				api->ShowView(view, false);
			}

			bool IsHidden(PrismaView view) noexcept override
			{
				std::scoped_lock l(lock);
				auto it = views.find(view);
				return it == views.end() || !it->second.shown;
			}

			int  GetScrollingPixelSize(PrismaView) noexcept override { return 40; }
			void SetScrollingPixelSize(PrismaView view, int px) noexcept override
			{
				if (Has(2800) && view) api->SetScrollStep(view, px);
			}
			bool IsValid(PrismaView view) noexcept override { return api && view && api->IsViewValid(view); }
			void Destroy(PrismaView view) noexcept override
			{
				if (api && view) api->DestroyView(view);
			}
			void SetOrder(PrismaView view, int order) noexcept override
			{
				if (Has(2800) && view) api->SetViewOrder(view, static_cast<std::uint64_t>(order < 0 ? 0 : order));
			}
			int GetOrder(PrismaView view) noexcept override
			{
				std::uint64_t o = 0;
				if (Has(2800) && view) api->GetViewOrder(view, &o);
				return static_cast<int>(o);
			}
			void CreateInspectorView(PrismaView) noexcept override {}
			void SetInspectorVisibility(PrismaView view, bool visible) noexcept override
			{
				if (Has(2800) && view) api->ShowInspector(view, visible);
			}
			bool IsInspectorVisible(PrismaView view) noexcept override
			{
				bool v = false;
				if (Has(2800) && view) api->IsInspectorVisible(view, &v);
				return v;
			}
			void SetInspectorBounds(PrismaView, float, float, unsigned int, unsigned int) noexcept override {}
			bool HasAnyActiveFocus() noexcept override { return api && api->IsUIModeActive(); }
		};

		MagelightAdapter g_ml;
		PRISMA_UI_API::IVPrismaUI1* g_api = nullptr;
		bool g_done = false;
	}

	PRISMA_UI_API::IVPrismaUI1* Acquire()
	{
		if (g_done) return g_api;
		g_done = true;
		const std::string choice = ReadChoice();
		auto* prisma = static_cast<PRISMA_UI_API::IVPrismaUI1*>(PRISMA_UI_API::RequestPluginAPI(PRISMA_UI_API::InterfaceVersion::V1));
		const ML::MagelightApi4* ml = ML::RequestApi4();
		logger::info("UI host: PrismaUI {}, Magelight UI {} (host {}), setting uiHost = '{}'",
			prisma ? "installed" : "absent", ml ? "installed" : "absent", ml ? ml->hostVersionNumber : 0, choice);

		auto useMagelight = [&]() -> bool {
			if (!ml || !g_ml.Init(ml)) return false;
			g_api = &g_ml;
			g_name = "Magelight UI";
			return true;
		};
		auto usePrisma = [&]() -> bool {
			if (!prisma) return false;
			g_api = prisma;
			g_name = "PrismaUI";
			return true;
		};

		// 22.12.: Magelight before 1.9.2 has no per-view hit test, so the story view (tutorial card, talk window) cannot sit
		// above an open menu without taking the mouse from it - the card was hidden behind the cooking menu. "auto" takes
		// such an old Magelight only when Prisma UI is missing.
		const bool mlFull = ml && ml->hostVersionNumber >= 10902 && ml->QueryCapability && ml->QueryCapability("hitTest") == 1;
		if (choice == "prisma") {
			if (!usePrisma()) useMagelight();
		} else if (choice == "magelight" || mlFull) {
			// Magelight UI first (GPU rendering, hidden pages pause), PrismaUI otherwise
			if (!useMagelight()) usePrisma();
		} else {
			if (ml && prisma) logger::info("UI host: Magelight UI {} is older than 1.9.2 (no hit test for the tutorial card above menus) - using PrismaUI; update Magelight UI or set uiHost = 'magelight'", ml->hostVersionNumber);
			if (!usePrisma()) useMagelight();
		}
		if (g_api == &g_ml && !mlFull) logger::warn("UI host: Magelight UI older than 1.9.2 - the tutorial card can be covered by an open menu");
		logger::info("UI host: using {}", g_name);
		return g_api;
	}

	const char* Name() { return g_name; }
}
