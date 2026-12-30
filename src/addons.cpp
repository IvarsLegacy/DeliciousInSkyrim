#include "addons.h"
#include "seasons.h"

namespace DIS::Addons
{
	namespace
	{
		std::vector<Info> g_list;
		std::mutex        g_lock;
		bool              g_scanned = false;

		const std::filesystem::path kRoot = "Data/SKSE/Plugins/Delicious/addons";

		bool AllHaveId(const json& a)
		{
			if (!a.is_array() || a.empty()) return false;
			for (auto& e : a)
				if (!e.is_object() || !e.contains("id") || !e["id"].is_string()) return false;
			return true;
		}

		void Merge(json& base, const json& add, int& changed)
		{
			if (base.is_object() && add.is_object()) {
				for (auto& [k, v] : add.items()) {
					if (k.starts_with("_")) continue;   // _doc and other notes
					auto it = base.find(k);
					if (it == base.end()) {
						base[k] = v;
						++changed;
					} else
						Merge(*it, v, changed);
				}
				return;
			}
			if (base.is_array() && add.is_array()) {
				if (AllHaveId(add) && (base.empty() || AllHaveId(base))) {
					std::unordered_map<std::string, std::size_t> at;
					for (std::size_t i = 0; i < base.size(); ++i) at[base[i]["id"].get<std::string>()] = i;
					for (auto& e : add) {
						auto id = e["id"].get<std::string>();
						if (auto f = at.find(id); f != at.end())
							Merge(base[f->second], e, changed);
						else {
							at[id] = base.size();
							base.push_back(e);
							++changed;
						}
					}
				} else {
					for (auto& e : add) base.push_back(e);
					changed += static_cast<int>(add.size());
				}
				return;
			}
			base = add;
			++changed;
		}
	}

	void Scan()
	{
		std::scoped_lock l(g_lock);
		g_list.clear();
		g_scanned = true;
		std::error_code ec;
		if (!std::filesystem::is_directory(kRoot, ec)) return;
		std::vector<std::filesystem::path> dirs;
		for (auto& de : std::filesystem::directory_iterator(kRoot, ec))
			if (de.is_directory(ec)) dirs.push_back(de.path());
		std::sort(dirs.begin(), dirs.end());   // fixed order: folder name
		auto dh = RE::TESDataHandler::GetSingleton();
		for (auto& d : dirs) {
			std::ifstream f(d / "addon.json", std::ios::binary);
			if (!f) {
				logger::warn("add-on: {} has no addon.json - skipped", d.string());
				continue;
			}
			json j = json::parse(f, nullptr, false, true);
			if (j.is_discarded() || !j.is_object()) {
				logger::error("add-on: {}/addon.json is not valid JSON - skipped", d.string());
				continue;
			}
			Info a;
			a.id = j.value("id", d.filename().string());
			a.name = j.value("name", a.id);
			a.plugin = j.value("plugin", std::string());
			a.dir = d;
			if (!a.plugin.empty() && !(dh && dh->LookupModByName(a.plugin))) {
				logger::warn("add-on '{}': plugin {} is not active - add-on skipped", a.name, a.plugin);
				continue;
			}
			bool dup = false;
			for (auto& o : g_list) dup = dup || o.id == a.id;
			if (dup) {
				logger::warn("add-on '{}': id '{}' is used twice - second copy skipped ({})", a.name, a.id, d.string());
				continue;
			}
			logger::info("add-on '{}' (id {}, plugin {}) found in {}", a.name, a.id, a.plugin.empty() ? "-" : a.plugin, d.string());
			g_list.push_back(std::move(a));
		}
	}

	const std::vector<Info>& List()
	{
		if (!g_scanned) Scan();
		return g_list;
	}

	void Overlay(json& j, std::string_view rel)
	{
		if (!j.is_object()) return;
		for (auto& a : List()) {
			auto p = a.dir / std::filesystem::path(std::string(rel));
			std::ifstream f(p, std::ios::binary);
			if (!f) continue;
			json add = json::parse(f, nullptr, false, true);
			if (add.is_discarded() || !add.is_object()) {
				logger::error("add-on '{}': {} is not valid JSON - not merged", a.name, p.string());
				continue;
			}
			Seasons::Adapt(add);
			int changed = 0;
			Merge(j, add, changed);
			logger::info("add-on '{}': {} merged ({} change(s))", a.name, rel, changed);
		}
	}
}
