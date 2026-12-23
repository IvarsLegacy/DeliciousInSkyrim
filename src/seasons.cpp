#include "seasons.h"
#include "util.h"

namespace DIS::Seasons
{
	namespace
	{
		bool                        g_active = false;
		std::string                 g_source = "off";
		std::array<std::string, 12> g_table;
		std::mutex                  g_lock;
		constexpr int kMonthDays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

		std::string Trim(std::string s)
		{
			auto b = s.find_first_not_of(" \t\r\n\xEF\xBB\xBF");
			auto e = s.find_last_not_of(" \t\r\n");
			return b == std::string::npos ? std::string{} : s.substr(b, e - b + 1);
		}

		// very small INI reader: section.key (lower case) -> value
		std::map<std::string, std::string> ReadIni(const std::filesystem::path& p)
		{
			std::map<std::string, std::string> out;
			std::ifstream f(p);
			if (!f) return out;
			std::string line, section;
			while (std::getline(f, line)) {
				line = Trim(line);
				if (line.empty() || line[0] == ';' || line[0] == '#') continue;
				if (line.front() == '[' && line.back() == ']') {
					section = Lower(Trim(line.substr(1, line.size() - 2)));
					continue;
				}
				auto eq = line.find('=');
				if (eq == std::string::npos) continue;
				auto v = Trim(line.substr(eq + 1));
				if (auto sc = v.find(';'); sc != std::string::npos) v = Trim(v.substr(0, sc));
				out[section + "." + Lower(Trim(line.substr(0, eq)))] = v;
			}
			return out;
		}
	}

	namespace
	{
		// ini + Seasons of Skyrim; independent of the data files, so it can be asked while they are being read
		std::pair<std::string, bool> Mode()
		{
			static const std::pair<std::string, bool> m = [] {
				auto ini = ReadIni("Data/SKSE/Plugins/Delicious/DeliciousGarden.ini");
				return std::pair{ Lower(ini.contains("garden.seasons") ? ini["garden.seasons"] : "auto"), std::filesystem::exists("Data/SKSE/Plugins/po3_SeasonsOfSkyrim.dll") };
			}();
			return m;
		}
		bool Wanted()
		{
			auto [mode, sos] = Mode();
			return mode == "on" || mode == "1" || mode == "true" || (mode != "off" && mode != "0" && mode != "false" && sos);
		}
		void AdaptRec(nlohmann::json& j)
		{
			if (j.is_object()) {
				if (auto it = j.find("noSeasons"); it != j.end()) {
					auto patch = *it;
					j.erase("noSeasons");
					if (patch.is_object()) j.merge_patch(patch);
				}
				for (auto& [k, v] : j.items()) AdaptRec(v);
			} else if (j.is_array()) {
				for (auto it = j.begin(); it != j.end();) {
					if (it->is_object() && it->contains("noSeasons") && (*it)["noSeasons"] == false) it = j.erase(it);
					else AdaptRec(*it++);
				}
			}
		}
	}

	void Adapt(nlohmann::json& data)
	{
		if (!Wanted()) AdaptRec(data);
	}

	void Init()
	{
		auto cat = Data::Get();
		std::scoped_lock l(g_lock);
		g_table = cat->garden.seasonOfMonth;
		auto [mode, sos] = Mode();
		g_active = Wanted();
		g_source = g_active ? "calendar" : "off";
		if (g_active && sos) {
			auto s = ReadIni("Data/SKSE/Plugins/po3_SeasonsOfSkyrim.ini");
			static const char* kNames[12] = { "morning star", "sun's dawn", "first seed", "rain's hand", "second seed", "mid year",
				"sun's height", "last seed", "hearthfire", "frost fall", "sun's dusk", "evening star" };
			static const char* kSeason[5] = { "", "winter", "spring", "summer", "autumn" };
			int type = s.contains("settings.season type") ? std::atoi(s["settings.season type"].c_str()) : 5;
			if (type >= 1 && type <= 4) {
				g_table.fill(kSeason[type]);
				g_source = std::format("Seasons of Skyrim (permanent {})", kSeason[type]);
			} else if (type == 5) {
				int n = 0;
				for (int m = 0; m < 12; ++m) {
					auto key = std::string("settings.") + kNames[m];
					if (!s.contains(key)) continue;
					int v = std::atoi(s[key].c_str());
					if (v >= 1 && v <= 4) {
						g_table[m] = kSeason[v];
						++n;
					}
				}
				g_source = n ? "Seasons of Skyrim" : "calendar";
			}
		}
		std::string t;
		for (auto& x : g_table) t += x.substr(0, 2) + " ";
		logger::info("seasons: {} (ini Seasons={}, Seasons of Skyrim {}) months: {}", g_active ? "ON" : "off", mode, sos ? "found" : "not found", t);
	}

	bool Active()
	{
		std::scoped_lock l(g_lock);
		return g_active;
	}

	std::string Source()
	{
		std::scoped_lock l(g_lock);
		return g_source;
	}

	int MonthAt(double hours)
	{
		auto c = RE::Calendar::GetSingleton();
		if (!c) return 6;
		int    month = static_cast<int>(c->GetMonth()) % 12;
		double day = c->GetDay();  // 1-based day of the month
		double hourOfDay = c->gameHour ? c->gameHour->value : 12.0;
		double doyNow = day - 1.0 + hourOfDay / 24.0;
		for (int m = 0; m < month; ++m) doyNow += kMonthDays[m];
		double doy = std::fmod(doyNow + (hours - Game::GameHours()) / 24.0, 365.0);
		if (doy < 0.0) doy += 365.0;
		for (int m = 0; m < 12; ++m) {
			if (doy < kMonthDays[m]) return m;
			doy -= kMonthDays[m];
		}
		return 11;
	}

	std::string At(double hours)
	{
		if (!Active()) return {};
		int m = MonthAt(hours);
		std::scoped_lock l(g_lock);
		return g_table[m];
	}

	std::string Now() { return At(Game::GameHours()); }
}
