#include "config.h"

namespace DIS::Config
{
	namespace
	{
		Settings g_settings;
		std::recursive_mutex g_lock;

		struct ZoneList
		{
			int                             zone;
			std::vector<RE::TESObjectREFR*> markers;
		};
		std::vector<ZoneList>                    g_zones;
		std::vector<RE::TESWorldSpace*>          g_nightWs, g_forestWs;
		std::vector<std::string>                 g_nightWsNames, g_forestWsNames;

		void CollectMarkers(RE::TESForm* f, std::vector<RE::TESObjectREFR*>& out, int depth = 0)
		{
			if (!f || depth > 3) return;
			if (auto ref = f->As<RE::TESObjectREFR>()) {
				out.push_back(ref);
				return;
			}
			if (auto list = f->As<RE::BGSListForm>()) {
				for (auto* x : list->forms) CollectMarkers(x, out, depth + 1);
				if (list->scriptAddedTempForms)
					for (auto id : *list->scriptAddedTempForms) CollectMarkers(RE::TESForm::LookupByID(id), out, depth + 1);
			}
		}

		bool WsMatches(RE::TESWorldSpace* ws, const std::vector<RE::TESWorldSpace*>& forms, const std::vector<std::string>& names)
		{
			if (!ws) return false;
			for (auto* w : forms)
				if (w == ws) return true;
			const char* eid = ws->GetFormEditorID();
			if (eid && *eid)
				for (auto& n : names)
					if (_stricmp(n.c_str(), eid) == 0) return true;
			return false;
		}

		RE::TESWorldSpace* WsOf(RE::TESObjectREFR* ref)
		{
			if (!ref) ref = RE::PlayerCharacter::GetSingleton();
			return ref ? ref->GetWorldspace() : nullptr;
		}
	}

	const Settings& Get() { return g_settings; }

	RE::TESForm* ParseFormSpec(const std::string& spec)
	{
		auto p = spec.find('~');
		if (p == std::string::npos) return RE::TESForm::LookupByEditorID(spec);
		std::uint32_t id = 0;
		try {
			id = static_cast<std::uint32_t>(std::stoul(spec.substr(0, p), nullptr, 16));
		} catch (...) {
			return nullptr;
		}
		auto dh = RE::TESDataHandler::GetSingleton();
		return dh ? dh->LookupForm(id & 0x00FFFFFF, spec.substr(p + 1)) : nullptr;
	}

	void Load()
	{
		std::scoped_lock l(g_lock);
		g_settings = {};
		// defaults = the marker lists and worldspaces of the installed deliciousinskyrim.esp (08.12.2026)
		g_settings.zoneMarkerLists = {
			{ 1, { "0x04E447~deliciousinskyrim.esp", "0x04E443~deliciousinskyrim.esp", "0x04E43F~deliciousinskyrim.esp", "0x04E43B~deliciousinskyrim.esp",
					 "0x05081C~deliciousinskyrim.esp", "0x050818~deliciousinskyrim.esp", "0x050814~deliciousinskyrim.esp", "0x050810~deliciousinskyrim.esp" } },
			{ 2, { "0x04E448~deliciousinskyrim.esp", "0x04E444~deliciousinskyrim.esp", "0x04E440~deliciousinskyrim.esp", "0x04E43C~deliciousinskyrim.esp",
					 "0x05081D~deliciousinskyrim.esp", "0x050819~deliciousinskyrim.esp", "0x050815~deliciousinskyrim.esp", "0x050811~deliciousinskyrim.esp" } },
			{ 3, { "0x04E449~deliciousinskyrim.esp", "0x04E445~deliciousinskyrim.esp", "0x04E441~deliciousinskyrim.esp", "0x04E43D~deliciousinskyrim.esp",
					 "0x05081E~deliciousinskyrim.esp", "0x05081A~deliciousinskyrim.esp", "0x050816~deliciousinskyrim.esp", "0x050812~deliciousinskyrim.esp" } },
			{ 4, { "0x04E44A~deliciousinskyrim.esp", "0x04E446~deliciousinskyrim.esp", "0x04E442~deliciousinskyrim.esp", "0x04E43E~deliciousinskyrim.esp",
					 "0x05081F~deliciousinskyrim.esp", "0x05081B~deliciousinskyrim.esp", "0x050817~deliciousinskyrim.esp", "0x050813~deliciousinskyrim.esp" } },
		};
		g_settings.nightWorldspaces = { "EE_ForestNightWorld", "EE_NightForestWorld", "0x04E44B~deliciousinskyrim.esp" };
		g_settings.forestWorldspaces = { "EE_ForestWorld", "0x04C8DD~deliciousinskyrim.esp" };

		std::filesystem::path p = "Data/SKSE/Plugins/Delicious/DeliciousCore.json";
		std::ifstream f(p, std::ios::binary);
		if (!f) {
			logger::info("settings: {} not found, using defaults", p.string());
			return;
		}
		try {
			json j = json::parse(f, nullptr, true, true);
			g_settings.notifications = j.value("notifications", true);
			g_settings.debugLog = j.value("debugLog", false);
			g_settings.vanillaToolFallback = j.value("vanillaToolFallback", false);
			g_settings.zoneSearchRadius = j.value("zoneSearchRadius", 600.0f);
			if (auto z = j.find("zoneMarkerLists"); z != j.end() && z->is_object()) {
				g_settings.zoneMarkerLists.clear();
				for (auto& [k, v] : z->items()) {
					int zone = 0;
					try {
						zone = std::stoi(k);
					} catch (...) {}
					if (zone < 1 || zone > 4 || !v.is_array()) continue;
					for (auto& s : v)
						if (s.is_string()) g_settings.zoneMarkerLists[zone].push_back(s.get<std::string>());
				}
			}
			auto strList = [&](const char* key, std::vector<std::string>& out) {
				if (auto a = j.find(key); a != j.end() && a->is_array()) {
					out.clear();
					for (auto& s : *a)
						if (s.is_string()) out.push_back(s.get<std::string>());
				}
			};
			strList("nightWorldspaces", g_settings.nightWorldspaces);
			strList("forestWorldspaces", g_settings.forestWorldspaces);
			logger::info("settings loaded from {}", p.string());
		} catch (const std::exception& e) {
			logger::error("settings: {} is broken ({}), using defaults", p.string(), e.what());
		}
	}

	void Resolve()
	{
		std::scoped_lock l(g_lock);
		g_zones.clear();
		g_nightWs.clear();
		g_forestWs.clear();
		g_nightWsNames.clear();
		g_forestWsNames.clear();
		int markers = 0;
		for (auto& [zone, specs] : g_settings.zoneMarkerLists) {
			ZoneList zl{ zone, {} };
			for (auto& s : specs) {
				auto f = ParseFormSpec(s);
				if (!f) {
					logger::warn("settings: zone {} list {} not found", zone, s);
					continue;
				}
				CollectMarkers(f, zl.markers);
			}
			markers += static_cast<int>(zl.markers.size());
			g_zones.push_back(std::move(zl));
		}
		auto ws = [](const std::vector<std::string>& specs, std::vector<RE::TESWorldSpace*>& forms, std::vector<std::string>& names) {
			for (auto& s : specs) {
				if (s.find('~') == std::string::npos) {
					names.push_back(s);
					continue;
				}
				if (auto f = ParseFormSpec(s)) {
					if (auto w = f->As<RE::TESWorldSpace>()) forms.push_back(w);
				}
			}
		};
		ws(g_settings.nightWorldspaces, g_nightWs, g_nightWsNames);
		ws(g_settings.forestWorldspaces, g_forestWs, g_forestWsNames);
		logger::info("forest zones: {} marker(s) in {} zone list(s); night worldspaces {}+{} names, forest worldspaces {}+{} names", markers, g_zones.size(),
			g_nightWs.size(), g_nightWsNames.size(), g_forestWs.size(), g_forestWsNames.size());
	}

	int ZoneOf(RE::TESObjectREFR* ref)
	{
		if (!ref) return 1;
		std::scoped_lock l(g_lock);
		auto  ws = ref->GetWorldspace();
		auto  pos = ref->GetPosition();
		float best = g_settings.zoneSearchRadius;
		int   zone = 1;
		for (auto& zl : g_zones)
			for (auto* m : zl.markers) {
				if (!m || m->GetWorldspace() != ws) continue;
				float d = m->GetPosition().GetDistance(pos);
				if (d < best) {
					best = d;
					zone = zl.zone;
				}
			}
		return zone;
	}

	bool IsNightForest(RE::TESObjectREFR* ref)
	{
		std::scoped_lock l(g_lock);
		return WsMatches(WsOf(ref), g_nightWs, g_nightWsNames);
	}

	bool IsInForest(RE::TESObjectREFR* ref)
	{
		std::scoped_lock l(g_lock);
		auto ws = WsOf(ref);
		return WsMatches(ws, g_forestWs, g_forestWsNames) || WsMatches(ws, g_nightWs, g_nightWsNames);
	}
}
