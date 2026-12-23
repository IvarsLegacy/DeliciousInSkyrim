#pragma once

// Profile configuration: Data/SKSE/Plugins/RandomSpawnFramework/Profiles/<Profile>/config.ini + <SubProfile>.ini.
// Everything is resolved once at kDataLoaded (and again on ReloadConfig). Form pointers stay valid for the whole
// session because Skyrim never unloads plugin forms.
namespace RSF
{
	enum class ProfileMode
	{
		kTemporary,   // cleanup on leave, regenerate every time (dungeon rooms)
		kPersistent   // snapshot on leave, restore until RegenerateHours expired (resource forest)
	};

	enum class TimeFilter
	{
		kAny,
		kDay,
		kNight
	};

	struct SpawnEntry
	{
		std::string                            name;          // section suffix, for the log
		std::string                            formSpec;
		RE::TESForm*                           form{ nullptr };  // bound object, leveled list or FormList; nullptr when isNothing
		bool                                   isNothing{ false };  // Form=NONE: weighted "empty" result
		float                                  weight{ 1.0f };
		float                                  weightPerLevel{ 0.0f };
		int                                    minLevel{ 0 };
		int                                    maxLevel{ 0 };     // 0 = no upper bound
		TimeFilter                             time{ TimeFilter::kAny };
		int                                    countMin{ 1 };
		int                                    countMax{ 1 };
		std::unordered_map<std::string, float> zoneMult;          // lowercase zone -> weight multiplier
		RE::TESGlobal*                         requireGlobal{ nullptr };  // entry only while global >= requireMin (unlocks, axe tiers)
		float                                  requireMin{ 1.0f };
		RE::TESGlobal*                         weightGlobal{ nullptr };   // weight multiplied by this global (upgrade hooks)
	};

	struct MarkerList
	{
		std::string             name;       // section name / spec, for the log
		std::string             zone;       // lowercase, "" = default
		int                     levelBonus{ 0 };
		std::vector<RE::FormID> markers;    // resolved placed references
		RE::TESGlobal*          requireGlobal{ nullptr };  // list used only while global >= requireMin (zone unlocks)
		float                   requireMin{ 1.0f };
	};

	struct SubProfileRules
	{
		float spawnChance{ 100.0f };   // % per marker for the first spawn
		float extraChance{ 0.0f };     // % for each further spawn after a success (chained)
		int   maxPerMarker{ 1 };       // refs per marker (counts copies from Count too)
		int   maxTotal{ -1 };          // refs per subprofile and generation, -1 unlimited
		bool  uniquePerMarker{ false };  // never the same entry twice on one marker
		float scatter{ 0.0f };         // random XY offset radius in game units
		float minDistance{ 0.0f };     // no second spawn of this subprofile on a marker closer than this to a used one (0 = off)
		float minDistanceOther{ 0.0f };  // the same towards markers used by the profile's other subprofiles (file order: earlier ones win)
		bool  randomRotation{ false }; // random Z rotation instead of marker heading
		bool  forcePersist{ false };   // abForcePersist of PlaceAtMe
		bool  disabledIsConsumed{ true };
		bool  missingIsConsumed{ false };  // missing non-item refs count as consumed instead of lost
		bool  respawnLostOnLoad{ false };  // respawn refs that could not be re-associated after loading a save
		RE::TESGlobal* chanceMultGlobal{ nullptr };         // SpawnChance and ExtraChance multiplied by this global (clamped 0..100)
		RE::TESGlobal* maxPerMarkerBonusGlobal{ nullptr };  // added to MaxPerMarker (rounded, result >= 1)
	};

	struct SubProfile
	{
		std::string             name;
		std::filesystem::path   file;
		std::vector<MarkerList> markerLists;
		std::vector<SpawnEntry> entries;
		SubProfileRules         rules;
		bool                    enabled{ true };
		bool                    valid{ false };
		std::size_t             MarkerCount() const;
	};

	// generation event ("lucky forest event"): rolled once per new generation, scales chances/weights of that generation
	struct GenEvent
	{
		std::string                            name;          // section suffix (original spelling), saved in the co-save
		float                                  chance{ 0.0f };  // % per new generation, events rolled in file order, first hit wins
		RE::TESGlobal*                         chanceGlobal{ nullptr };  // optional multiplier of Chance (upgrade hook)
		std::string                            message;       // optional on-screen notification when it starts
		int                                    minLevel{ 0 };
		std::unordered_map<std::string, float> subChance;     // lowercase subprofile -> SpawnChance/ExtraChance multiplier
		std::unordered_map<std::string, int>   subMaxBonus;   // lowercase subprofile -> MaxPerMarker bonus
		std::unordered_map<std::string, float> entryWeight;   // "sub.entry" lowercase ("sub.*" = all entries) -> weight multiplier
	};

	struct AutoTrigger
	{
		bool                    enabled{ false };
		std::vector<RE::FormID> worldspaces;
		std::vector<RE::FormID> cells;        // interior (or single exterior) cells
		int                     enterDelayMs{ 1500 };
		bool                    Matches(RE::TESObjectCELL* a_cell, RE::TESWorldSpace* a_world) const;
	};

	struct Profile
	{
		std::string             name;
		std::filesystem::path   dir;
		ProfileMode             mode{ ProfileMode::kTemporary };
		float                   regenerateHours{ 72.0f };
		RE::TESGlobal*          regenerateHoursGlobal{ nullptr };  // optional: overrides RegenerateHours while its value is > 0
		float RegenHours() const { return regenerateHoursGlobal && regenerateHoursGlobal->value > 0.0f ? regenerateHoursGlobal->value : regenerateHours; }
		RE::TESGlobal*          levelGlobal{ nullptr };  // nullptr = player level
		int                     defaultLevel{ 1 };       // used when neither global nor player is available
		int                     maxTotal{ -1 };
		std::uint32_t           seed{ 0 };               // 0 = random, otherwise reproducible per generation
		float                   nightStart{ 20.0f };
		float                   nightEnd{ 6.0f };
		AutoTrigger             trigger;
		std::vector<GenEvent>   events;
		std::vector<SubProfile> subs;
		bool                    valid{ false };

		const SubProfile* FindSub(std::string_view a_name) const;
		const GenEvent*   FindEvent(std::string_view a_name) const;
	};

	class ConfigLoader
	{
	public:
		static ConfigLoader& Get();

		void LoadAll();  // (re)loads every profile folder; thread: game thread at kDataLoaded / via task

		// copies are cheap enough and avoid dangling pointers across ReloadConfig
		std::shared_ptr<const Profile>              Find(std::string_view a_name) const;
		std::vector<std::shared_ptr<const Profile>> All() const;

	private:
		std::shared_ptr<Profile> LoadProfile(const std::filesystem::path& a_dir);
		bool                     LoadSub(Profile& a_profile, SubProfile& a_sub);

		mutable std::mutex                                       _lock;
		std::map<std::string, std::shared_ptr<const Profile>> _profiles;  // key lowercase
	};

	const char* ModeName(ProfileMode a_mode);
}
