// Delicious in Skyrim - message toasts (Prisma). C++ -> JS: DIS.init(layout), DIS.layout(layout), DIS.push([{text, sys}]).
// JS -> C++: dis_toast_ready, dis_toast_log.
#include "toast.h"
#include <deque>
#include "PrismaUI_API.h"
#include "uihost.h"
#include "perf.h"
#include "ui_story.h"
#include "uisettings.h"
#include "util.h"

namespace DIS::Toast
{
	namespace
	{
		PRISMA_UI_API::IVPrismaUI1* g_prisma = nullptr;
		PrismaView                  g_view = 0;
		std::atomic_bool            g_ready{ false }, g_shown{ false }, g_gameLoaded{ false };
		std::mutex                  g_qLock;
		std::deque<json>            g_queue;  // waits while vanilla menus / loading screens are open (or before a game is loaded)
		// 11.12. performance: the (full-screen) toast view is only shown while it has strips; the page reports "idle" with the number
		// of the last batch it got - an older idle report (a new batch is already on its way) is ignored
		std::atomic_bool            g_idle{ true };
		std::atomic<std::uint64_t>  g_sent{ 0 };

		constexpr const char* kViewPath = "DeliciousInSkyrim/toast/index.html";
		constexpr std::size_t kQueueMax = 16;

		std::string J(const json& j) { return j.dump(-1, ' ', true, json::error_handler_t::replace); }

		void Invoke(const std::string& js)
		{
			if (g_prisma && g_view && g_ready) g_prisma->Invoke(g_view, js.c_str());
		}

		bool Allowed() { return UISettings::Preview() || (g_gameLoaded && StoryUI::HudAllowedNow()); }

		void UpdateVisibility()
		{
			if (!g_prisma || !g_view || !g_ready) return;
			bool want = Allowed() && (!g_idle || UISettings::Preview());
			if (want && !g_shown.exchange(true)) g_prisma->Show(g_view);
			else if (!want && g_shown.exchange(false)) g_prisma->Hide(g_view);
		}

		void Flush()  // game thread
		{
			Perf::Scope p("toast.flush");
			if (!g_ready || !Allowed()) {
				UpdateVisibility();
				return;
			}
			json batch = json::array();
			{
				std::scoped_lock l(g_qLock);
				while (!g_queue.empty()) {
					batch.push_back(std::move(g_queue.front()));
					g_queue.pop_front();
				}
			}
			if (batch.empty()) {
				UpdateVisibility();
				return;
			}
			g_idle = false;
			auto seq = ++g_sent;
			UpdateVisibility();
			Invoke(std::format("window.DIS && window.DIS.push({}, {});", J(batch), seq));
		}

		void OnDomReady(PrismaView v)
		{
			g_ready = true;
			if (g_prisma) {
				g_prisma->SetOrder(v, 15);  // above the garden HUD, below the story view (talk window / tutorial card)
				g_prisma->Hide(v);
			}
			g_shown = false;
			SafeTask("toast view", [] {
				Invoke(std::format("window.DIS && window.DIS.init({});", J(UISettings::ToastJson())));
				Flush();
			});
			logger::info("toast view ready");
		}

		void OnReady(const char*) {}
		void OnIdle(const char* a)
		{
			std::uint64_t seq = 0;
			try {
				seq = a ? std::stoull(a) : 0;
			} catch (...) {
				return;
			}
			SafeTask("toast idle", [seq] {
				if (seq != g_sent.load()) return;   // a newer batch is on its way
				g_idle = true;
				UpdateVisibility();
			});
		}
		void OnLog(const char* a)
		{
			if (a) logger::info("[toast view] {}", a);
		}

		class Events : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent*, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				SafeTask("toast view", [] { Flush(); });
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_events;
		bool g_registered = false;

		std::vector<std::string> Lines(const std::string& text)
		{
			std::vector<std::string> out;
			std::size_t              a = 0;
			while (a <= text.size()) {
				auto b = text.find('\n', a);
				if (b == std::string::npos) b = text.size();
				auto line = text.substr(a, b - a);
				while (!line.empty() && (line.back() == ' ' || line.back() == '\r')) line.pop_back();
				while (!line.empty() && line.front() == ' ') line.erase(line.begin());
				if (!line.empty()) out.push_back(line);
				a = b + 1;
			}
			return out;
		}
	}

	void Init()
	{
		g_prisma = DIS::UIHost::Acquire();
		if (!g_prisma) {
			logger::warn("neither Prisma UI nor Magelight UI installed - messages use vanilla notifications");
			return;
		}
		g_view = g_prisma->CreateView(kViewPath, OnDomReady);
		g_prisma->Hide(g_view);
		g_prisma->RegisterJSListener(g_view, "dis_toast_ready", OnReady);
		g_prisma->RegisterJSListener(g_view, "dis_toast_log", OnLog);
		g_prisma->RegisterJSListener(g_view, "dis_toast_idle", OnIdle);
		logger::info("toast view created ({})", kViewPath);
	}

	void RegisterEvents()
	{
		if (g_registered) return;
		if (auto ui = RE::UI::GetSingleton()) {
			ui->AddEventSink<RE::MenuOpenCloseEvent>(&g_events);
			g_registered = true;
		}
	}

	void SetGameLoaded(bool on)
	{
		g_gameLoaded = on;
		SafeTask("toast view", [] { Flush(); });
	}

	void Push(const std::string& text, bool system)
	{
		auto lines = Lines(text);
		if (lines.empty()) return;
		if (system && !UISettings::SystemMessages()) {
			for (auto& l : lines) logger::info("system message (hidden): {}", l);
			return;
		}
		if (!g_ready) {  // no Prisma UI / page missing: vanilla notification as before
			for (auto& l : lines) {
				logger::info("notify (vanilla): {}", l);
				RE::DebugNotification(l.c_str());
			}
			return;
		}
		{
			std::scoped_lock l(g_qLock);
			for (auto& ln : lines) {
				logger::info("toast{}: {}", system ? " (system)" : "", ln);
				g_queue.push_back({ { "text", ln }, { "sys", system } });
				while (g_queue.size() > kQueueMax) g_queue.pop_front();
			}
		}
		SafeTask("toast view", [] { Flush(); });
	}

	void ApplyLayout(const json& layout)
	{
		Invoke(std::format("window.DIS && window.DIS.layout({});", J(layout)));
		UpdateVisibility();
		Flush();
	}

	void SamplePush()
	{
		Push("Fieldstone +1" + std::string(kDot) + "Storage 266/300", false);
		Push("Fieldstone +1" + std::string(kDot) + "Storage 267/300", false);
		Push("Fieldstone +1" + std::string(kDot) + "Storage 268/300", false);
		Push("Venison +2 (3-star)" + std::string(kDot) + "Storage 121/300\nVenison +1 (4-star)" + std::string(kDot) + "Storage 122/300", false);
		Push("Your axe is too weak for this stump - you need an Iron Axe (tier 2).", false);
		Push("Dark stone destroyed.", false);
		Push("Dark stone destroyed.", false);
		Push("Delicious: test system message (only with System messages on).", true);
	}
}
