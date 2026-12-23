#include "Settings.h"
#include "Ini.h"

namespace RSF
{
	Settings& Settings::Get()
	{
		static Settings s;
		return s;
	}

	void Settings::Load()
	{
		Ini ini;
		if (!ini.Load(kGlobalIni)) {
			logger::info("global INI {} not found - using defaults", kGlobalIni);
			return;
		}
		autoTriggers = ini.Bool("General", "AutoTriggers", autoTriggers);
		nightStart = std::clamp(ini.Float("General", "NightStart", nightStart), 0.0f, 24.0f);
		nightEnd = std::clamp(ini.Float("General", "NightEnd", nightEnd), 0.0f, 24.0f);
		notifications = ini.Bool("General", "Notifications", notifications);

		static constexpr const char* kKeys[] = { "General", "Resolve", "Rolls", "Spawns", "Cleanup", "Serialization", "Events" };
		for (int i = 0; i < static_cast<int>(LogCat::kCount); ++i)
			debug[i] = ini.Bool("Debug", kKeys[i], debug[i]);

		logger::info("global INI loaded: AutoTriggers={} Night={}-{} Notifications={}", autoTriggers, nightStart, nightEnd, notifications);
		logger::info("debug: General={} Resolve={} Rolls={} Spawns={} Cleanup={} Serialization={} Events={}",
			debug[0], debug[1], debug[2], debug[3], debug[4], debug[5], debug[6]);
	}

	void SetupLog()
	{
		auto path = SKSE::log::log_directory();
		if (!path) return;
		*path /= "RandomSpawnFramework.log";
		auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path->string(), true);
		auto log = std::make_shared<spdlog::logger>("RandomSpawnFramework", sink);
		log->set_pattern("[%H:%M:%S.%e] [%l] %v");
		log->set_level(spdlog::level::info);
		log->flush_on(spdlog::level::info);
		spdlog::set_default_logger(log);
	}

	bool LogOn(LogCat a_cat)
	{
		return Settings::Get().debug[static_cast<int>(a_cat)];
	}

	std::string Lower(std::string_view a_text)
	{
		std::string s(a_text);
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}

	std::string Trim(std::string_view a_text)
	{
		auto b = a_text.find_first_not_of(" \t\r\n");
		if (b == std::string_view::npos) return {};
		auto e = a_text.find_last_not_of(" \t\r\n");
		return std::string(a_text.substr(b, e - b + 1));
	}

	std::vector<std::string> SplitCsv(std::string_view a_text, char a_sep)
	{
		std::vector<std::string> out;
		std::size_t              start = 0;
		while (start <= a_text.size()) {
			auto end = a_text.find(a_sep, start);
			if (end == std::string_view::npos) end = a_text.size();
			auto part = Trim(a_text.substr(start, end - start));
			if (!part.empty()) out.push_back(std::move(part));
			start = end + 1;
		}
		return out;
	}

	std::string Hex(std::uint32_t a_id)
	{
		return std::format("0x{:08X}", a_id);
	}
}
