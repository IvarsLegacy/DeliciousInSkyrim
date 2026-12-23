#include "espindex.h"
#include "util.h"

namespace DIS::EspIndex
{
	namespace
	{
		std::string                                     g_plugin;
		std::unordered_map<std::string, std::uint32_t>  g_ids;  // lower-case EditorID -> local FormID
		std::mutex                                      g_lock;
		// 11.12. performance: TESDataHandler::LookupForm(id, plugin) searches the plugin by name in the whole load order
		// (~1900 files here) - resolved forms are kept (forms never move after the data is loaded)
		std::unordered_map<std::string, RE::TESForm*>   g_forms;
		// 11.12. perf 2: the plugin's load-order slot is resolved once; a lookup is then one engine FormID lookup (also for
		// forms that are not loaded yet - those used to repeat the plugin name search on every call). Load-order independent.
		const RE::TESFile* g_file = nullptr;

		std::uint32_t RuntimeId(std::uint32_t local)   // caller holds g_lock; 0 = plugin not loaded
		{
			if (!g_file) {
				auto dh = RE::TESDataHandler::GetSingleton();
				g_file = dh ? dh->LookupModByName(g_plugin) : nullptr;
				if (!g_file) return 0;
			}
			if (g_file->IsLight()) return 0xFE000000u | (static_cast<std::uint32_t>(g_file->GetSmallFileCompileIndex()) << 12) | (local & 0xFFFu);
			if (g_file->GetCompileIndex() == 0xFF) return 0;
			return (static_cast<std::uint32_t>(g_file->GetCompileIndex()) << 24) | (local & 0x00FFFFFFu);
		}

		std::string& LowerKey(std::string_view s)   // no allocation per call (thread-local buffer)
		{
			thread_local std::string k;
			k.assign(s);
			for (auto& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return k;
		}

		bool Interesting(const char* sig)
		{
			static constexpr const char* kTypes[] = { "ACTI", "STAT", "FLST", "DOOR", "WRLD", "CELL", "REFR", "GLOB", "MISC", "TREE", "INGR", "ALCH", "FLOR", "MUSC", "CONT", "NPC_", "LVLN", "SPEL", "SOUN", "SNDR", "EXPL", "WEAP", "KYWD", "ACHR", "LIGH", "EFSH", "ARTO", "MSTT", "RACE", "KEYM", "MESG", "INFO", "DIAL", "QUST", "VTYP", "FACT" };  // WEAP + KYWD: phase B tools; ACHR + LIGH: story C1 (Thornvale, Lumi); ARTO + MSTT + RACE: fog, auras, corrupted fairies (10.12.)
			for (auto t : kTypes)
				if (std::memcmp(sig, t, 4) == 0) return true;
			return false;
		}

		void Walk(const std::vector<char>& d, std::size_t a, std::size_t b, int& found)
		{
			std::size_t i = a;
			while (i + 24 <= b) {
				const char* sig = d.data() + i;
				std::uint32_t size;
				std::memcpy(&size, sig + 4, 4);
				if (std::memcmp(sig, "GRUP", 4) == 0) {
					if (size < 24 || i + size > b) return;
					Walk(d, i + 24, i + size, found);
					i += size;
					continue;
				}
				std::uint32_t flags, fid;
				std::memcpy(&flags, sig + 8, 4);
				std::memcpy(&fid, sig + 12, 4);
				std::size_t data = i + 24, end = data + size;
				if (end > b) return;
				if (Interesting(sig) && !(flags & 0x40000)) {  // compressed records are skipped (ours never are)
					std::size_t q = data;
					while (q + 6 <= end) {
						std::uint16_t n;
						std::memcpy(&n, d.data() + q + 4, 2);
						if (std::memcmp(d.data() + q, "EDID", 4) == 0 && q + 6 + n <= end && n > 1) {
							std::string e(d.data() + q + 6, n - 1);
							g_ids[Lower(e)] = fid & 0x00FFFFFF;
							++found;
							break;
						}
						q += 6 + n;
					}
				}
				i = end;
			}
		}
	}

	bool Build(std::string_view plugin)
	{
		std::scoped_lock l(g_lock);
		g_plugin = plugin;
		g_ids.clear();
		g_forms.clear();
		g_file = nullptr;
		std::filesystem::path p = std::filesystem::path("Data") / std::string(plugin);
		std::ifstream f(p, std::ios::binary);
		if (!f) {
			logger::warn("esp index: {} not readable - garden world objects cannot be found", p.string());
			return false;
		}
		std::vector<char> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
		if (d.size() < 24 || std::memcmp(d.data(), "TES4", 4) != 0) {
			logger::warn("esp index: {} is not a plugin", p.string());
			return false;
		}
		std::uint32_t hs;
		std::memcpy(&hs, d.data() + 4, 4);
		int found = 0;
		Walk(d, 24 + hs, d.size(), found);
		logger::info("esp index: {} EditorIDs read from {}", found, plugin);
		return found > 0;
	}

	RE::TESForm* Lookup(std::string_view editorId)
	{
		auto& key = LowerKey(editorId);
		std::uint32_t rid = 0;
		{
			std::scoped_lock l(g_lock);
			if (auto c = g_forms.find(key); c != g_forms.end()) return c->second;
			auto it = g_ids.find(key);
			if (it == g_ids.end()) return nullptr;
			rid = RuntimeId(it->second);
		}
		auto f = rid ? RE::TESForm::LookupByID(rid) : nullptr;
		if (f) {   // only found forms are kept (a lookup before kDataLoaded / of a temporary ref not loaded yet must not stick as "missing")
			std::scoped_lock l(g_lock);
			g_forms.emplace(key, f);
		}
		return f;
	}

	std::vector<std::pair<std::string, RE::TESForm*>> WithPrefix(std::string_view prefix)
	{
		std::vector<std::pair<std::string, std::uint32_t>> hits;
		{
			std::scoped_lock l(g_lock);
			auto pre = Lower(std::string(prefix));
			for (auto& [k, v] : g_ids)
				if (k.starts_with(pre)) hits.emplace_back(k, RuntimeId(v));
		}
		std::vector<std::pair<std::string, RE::TESForm*>> out;
		for (auto& [k, v] : hits)
			if (auto f = v ? RE::TESForm::LookupByID(v) : nullptr) out.emplace_back(k, f);
		return out;
	}

	std::vector<std::pair<std::string, std::uint32_t>> IdsWithPrefix(std::string_view prefix)
	{
		std::vector<std::pair<std::string, std::uint32_t>> hits;
		std::scoped_lock l(g_lock);
		auto pre = Lower(std::string(prefix));
		for (auto& [k, v] : g_ids)
			if (k.starts_with(pre)) hits.emplace_back(k, RuntimeId(v));
		return hits;
	}

	std::size_t Size()
	{
		std::scoped_lock l(g_lock);
		return g_ids.size();
	}
}
