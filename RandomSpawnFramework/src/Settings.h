#pragma once

// Global settings (Data/SKSE/Plugins/RandomSpawnFramework.ini) and logging helpers.
namespace RSF
{
	inline constexpr auto kPluginName = "RandomSpawnFramework";
	inline constexpr auto kRootDir = "Data/SKSE/Plugins/RandomSpawnFramework";
	inline constexpr auto kGlobalIni = "Data/SKSE/Plugins/RandomSpawnFramework.ini";
	inline constexpr auto kModEventDone = "RSF_Done";

	enum class LogCat
	{
		kGeneral,
		kResolve,
		kRolls,
		kSpawns,
		kCleanup,
		kSerialization,
		kEvents,
		kCount
	};

	struct Settings
	{
		// [General]
		bool  autoTriggers{ true };     // master switch for [AutoTrigger] of all profiles
		float nightStart{ 20.0f };      // default night window, profiles may override
		float nightEnd{ 6.0f };
		bool  notifications{ false };   // DebugNotification on generate/restore (testing aid)

		// [Debug]
		bool debug[static_cast<int>(LogCat::kCount)]{ true, true, false, true, true, true, false };

		static Settings& Get();
		void             Load();
	};

	void SetupLog();
	bool LogOn(LogCat a_cat);

	// lowercase copy, used for all case-insensitive names (profiles, subprofiles, zones, keys)
	std::string Lower(std::string_view a_text);
	std::string Trim(std::string_view a_text);
	std::vector<std::string> SplitCsv(std::string_view a_text, char a_sep = ',');
	std::string Hex(std::uint32_t a_id);
}

#define RSF_LOG(cat, ...)                     \
	do {                                      \
		if (::RSF::LogOn(::RSF::LogCat::cat)) \
			logger::info(__VA_ARGS__);        \
	} while (false)
