#include "uisettings.h"
#include "toast.h"
#include "ui_garden.h"
#include "ui_story.h"
#include "util.h"

namespace DIS::UISettings
{
	namespace
	{
		std::mutex       g_lock;
		Settings         g_s;
		std::atomic_bool g_preview{ false };
		constexpr const char* kPath = "Data/SKSE/Plugins/Delicious/DeliciousUI.json";

		float F(const json& j, const char* k, float def, float lo, float hi)
		{
			return std::clamp(static_cast<float>(JNum(j, k, def)), lo, hi);
		}

		void ClampSlot(Slot& p)
		{
			p.x = std::clamp(p.x, 0.0f, 90.0f);
			p.y = std::clamp(p.y, 0.0f, 92.0f);
			p.scale = std::clamp(p.scale, 0.5f, 2.0f);
		}

		void Clamp(Settings& s)
		{
			ClampSlot(s.slot);
			ClampSlot(s.cor);
			ClampSlot(s.garden);
			ClampSlot(s.carry);
			s.toast.x = std::clamp(s.toast.x, 5.0f, 95.0f);
			s.toast.y = std::clamp(s.toast.y, 0.0f, 92.0f);
			s.toast.scale = std::clamp(s.toast.scale, 0.5f, 2.0f);
			s.toast.max = std::clamp(s.toast.max, 1, 6);
			s.talkFrequency = std::clamp(s.talkFrequency, 0, 3);
			s.speechPace = std::clamp(s.speechPace, 0, 2);
			s.serveStyle = std::clamp(s.serveStyle, 0, 1);
		}

		Slot ReadSlot(const json& j, const Slot& def)
		{
			Slot p;
			p.x = F(j, "x", def.x, 0.0f, 90.0f);
			p.y = F(j, "y", def.y, 0.0f, 92.0f);
			p.scale = F(j, "scale", def.scale, 0.5f, 2.0f);
			return p;
		}

		json SlotOut(const Slot& p) { return { { "x", p.x }, { "y", p.y }, { "scale", p.scale } }; }

		std::atomic<float> g_corH{ 0.0f };  // visible corruption bar height (% screen height), reported by the story view
	}

	void InitIndividualFromShared(Settings& s)
	{
		// own places start where the widgets sit in the shared stack (corruption bar, carry panel, garden HUD below each other)
		float sc = s.slot.scale;
		s.cor = s.slot;
		s.carry = { s.slot.x, s.slot.y + (kCorH + kGap) * sc, sc };
		s.garden = { s.slot.x, s.slot.y + (kCorH + kCarryH + 2.0f * kGap) * sc, sc };
		s.individualSet = true;
		Clamp(s);
	}

	void Load()
	{
		Settings s;
		std::ifstream f(kPath, std::ios::binary);
		if (f) {
			try {
				auto j = json::parse(f);
				s.systemMessages = j.value("systemMessages", false);
				auto sl = j.value("slot", json::object());
				if (j.value("version", 1) >= 2) {
					s.slot = ReadSlot(sl, Slot{});
					s.individual = j.value("individual", false);
					s.individualSet = j.contains("cor") && j.contains("garden") && j.contains("carry");
					if (s.individualSet) {
						s.cor = ReadSlot(j["cor"], s.slot);
						s.garden = ReadSlot(j["garden"], s.slot);
						s.carry = ReadSlot(j["carry"], s.slot);
					}
				} else {
					// version 1 (morning of 10.12.): slot x/y were a SHIFT from each widget's own default place
					// (corruption bar left 2.2 / top 36). 0/0 -> the new shared default spot; otherwise the spot goes where the
					// corruption bar was shifted to. The scale is kept.
					float ox = static_cast<float>(JNum(sl, "x", 0.0)), oy = static_cast<float>(JNum(sl, "y", 0.0));
					s.slot.scale = F(sl, "scale", 1.0f, 0.5f, 2.0f);
					if (std::abs(ox) > 0.01f || std::abs(oy) > 0.01f) {
						s.slot.x = 2.2f + ox;
						s.slot.y = 36.0f + oy;
					}
					logger::info("interface settings: old offset slot ({:.1f}/{:.1f}) migrated to the shared spot", ox, oy);
				}
				if (s.individual && !s.individualSet) InitIndividualFromShared(s);
				auto t = j.value("toast", json::object());
				s.toast.x = F(t, "x", 50.0f, 5.0f, 95.0f);
				s.toast.y = F(t, "y", 62.0f, 0.0f, 92.0f);
				s.toast.scale = F(t, "scale", 1.0f, 0.5f, 2.0f);
				s.toast.max = static_cast<int>(JNum(t, "max", 4));
				s.toast.newestOnTop = t.value("newestOnTop", true);
				s.talkFrequency = j.value("talkFrequency", 2);
				s.speechPace = j.value("speechPace", 1);
				s.serveStyle = j.value("serveStyle", 0);
				Clamp(s);
				logger::info("interface settings loaded ({}): talk frequency {}, system messages {}, widget spot {:.1f}/{:.1f} x{:.2f}{}, toasts {:.1f}/{:.1f} x{:.2f}", kPath,
					TalkFrequencyName(s.talkFrequency), s.systemMessages, s.slot.x, s.slot.y, s.slot.scale, s.individual ? " (individual places)" : "", s.toast.x, s.toast.y, s.toast.scale);
			} catch (const std::exception& e) {
				logger::warn("interface settings: {} unreadable ({}), defaults used", kPath, e.what());
				s = {};
			}
		} else {
			logger::info("interface settings: {} not found, defaults (system messages off)", kPath);
		}
		std::scoped_lock l(g_lock);
		g_s = s;
	}

	void Save()
	{
		Settings s = Get();
		json     j{ { "version", 2 }, { "systemMessages", s.systemMessages },
				{ "slot", SlotOut(s.slot) }, { "individual", s.individual },
				{ "toast", { { "x", s.toast.x }, { "y", s.toast.y }, { "scale", s.toast.scale }, { "max", s.toast.max }, { "newestOnTop", s.toast.newestOnTop } } }, { "talkFrequency", s.talkFrequency }, { "speechPace", s.speechPace }, { "serveStyle", s.serveStyle } };
		if (s.individualSet) {  // own places only once they were used (until then they follow the shared spot)
			j["cor"] = SlotOut(s.cor);
			j["garden"] = SlotOut(s.garden);
			j["carry"] = SlotOut(s.carry);
		}
		try {
			std::filesystem::create_directories(std::filesystem::path(kPath).parent_path());
			std::ofstream f(kPath, std::ios::binary | std::ios::trunc);
			f << j.dump(2);
			logger::info("interface settings saved");
		} catch (const std::exception& e) {
			logger::warn("interface settings: could not write {}: {}", kPath, e.what());
		}
	}

	Settings Get()
	{
		std::scoped_lock l(g_lock);
		return g_s;
	}

	void Set(const Settings& s, bool saveNow)
	{
		{
			std::scoped_lock l(g_lock);
			g_s = s;
			if (g_s.individual && !g_s.individualSet) InitIndividualFromShared(g_s);
			Clamp(g_s);
		}
		if (saveNow) Save();
		Apply();
	}

	bool SystemMessages()
	{
		std::scoped_lock l(g_lock);
		return g_s.systemMessages;
	}

	double TalkIntervalScale()
	{
		std::scoped_lock l(g_lock);
		switch (g_s.talkFrequency) {
		case 0: return 0.0;
		case 1: return 2.0;
		case 3: return 0.5;
		default: return 1.0;
		}
	}

	double SpeechPauseScale()
	{
		std::scoped_lock l(g_lock);
		return g_s.speechPace == 0 ? 0.5 : (g_s.speechPace == 2 ? 1.8 : 1.0);
	}

	const char* TalkFrequencyName(int f)
	{
		static const char* n[] = { "Off", "Rare", "Normal", "Often" };
		return n[std::clamp(f, 0, 3)];
	}

	json SlotJson()
	{
		auto s = Get();
		return { { "individual", s.individual }, { "shared", SlotOut(s.slot) }, { "cor", SlotOut(s.individual ? s.cor : s.slot) },
			{ "garden", SlotOut(s.individual ? s.garden : s.slot) }, { "carry", SlotOut(s.individual ? s.carry : s.slot) },
			{ "corH", g_corH.load() }, { "preview", g_preview.load() } };
	}

	json ToastJson()
	{
		auto s = Get();
		return { { "x", s.toast.x }, { "y", s.toast.y }, { "scale", s.toast.scale }, { "max", s.toast.max }, { "newestOnTop", s.toast.newestOnTop },
			{ "preview", g_preview.load() } };
	}

	void NoteCorruptionHeight(float vh)
	{
		vh = std::clamp(vh, 0.0f, 60.0f);
		if (std::abs(g_corH.exchange(vh) - vh) < 0.05f) return;
		SafeTask("interface stack", [] { GardenUI::ApplyLayout(SlotJson()); });
	}

	bool Preview() { return g_preview; }

	void SetPreview(bool on)
	{
		if (g_preview.exchange(on) == on) return;
		logger::info("interface preview {}", on ? "on" : "off");
		Apply();
	}

	void Apply()
	{
		SafeTask("interface layout", [] {
			auto slot = SlotJson();
			Toast::ApplyLayout(ToastJson());
			StoryUI::ApplyLayout(slot);
			GardenUI::ApplyLayout(slot);
		});
	}
}
