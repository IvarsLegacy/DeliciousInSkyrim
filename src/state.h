#pragma once

#include "data.h"

// Delicious in Skyrim - per-save state (SKSE co-save). Everything is kept as numbers per item AND per star.
// The co-save record holds a versioned JSON document: unknown ids from older data survive a load untouched and
// new fields simply get their defaults, so data changes never break a save.
namespace DIS
{
	enum class Skill : int
	{
		kCooking,
		kGarden,
		kForest,
		kFishing,
		kHunting,
		kForaging,
		kWoodcutting,
		kDelving,  // food dungeon expeditions (dungeon.cpp, 09.12.2026)
		kMining,   // ore / stone nodes (nodes.cpp, forest plan phase A 09.12.2026)
		kHusbandry,  // farm animals (husbandry.cpp, 11.12.2026: own level for the skill tree)
		kCount
	};
	inline constexpr int kSkillCount = static_cast<int>(Skill::kCount);

	const char*          SkillId(Skill s);    // "cooking", "garden", ...
	const char*          SkillName(Skill s);  // "Cooking", "Gardening", ... (English, in game)
	std::optional<Skill> ParseSkill(std::string_view id);

	struct SkillState
	{
		int    level{ 1 };
		double xp{ 0.0 };  // progress inside the current level
	};

	struct AgingEntry
	{
		std::string recipe;
		std::string outputId;
		bool        isDish{ false };
		int         qty{ 0 };
		int         stars{ 1 };
		std::string station;
		double      readyAt{ 0.0 };  // game hours (Calendar::GetHoursPassed)
		std::uint32_t job{ 0 };      // 14.12.2026: >0 = a cooking job at a kitchen station (picked up there; holds a station place)
	};

	struct Stats
	{
		std::int64_t goldEarned{ 0 };
		std::int64_t goldSpent{ 0 };
		std::int64_t cookRuns{ 0 };       // single recipe executions
		std::int64_t failedRuns{ 0 };
		std::int64_t portionsCooked{ 0 };
		std::int64_t portionsSold{ 0 };
		std::int64_t gatheredUnits{ 0 };
		std::int64_t fishCaught{ 0 };
		std::int64_t treesFelled{ 0 };
		std::int64_t animalsButchered{ 0 };
	};

	using StockMap = std::map<std::string, StarCounts>;

	// one garden plot (bed, orchard plot or greenhouse bed). Key in State::plots: "<area>:<index>" (area bed|orchard|greenhouse).
	// Growth is simulated lazily (Garden::Advance) from lastUpdate to now; all times in game hours.
	struct PlotState
	{
		std::string crop;                 // empty = free
		int         seedStar{ 1 };
		int         plants{ 0 };          // living plants
		int         plantsStart{ 0 };     // planted (dead = plantsStart - plants)
		double      plantedAt{ 0.0 };
		double      lastUpdate{ 0.0 };
		double      progress{ 0.0 };      // 0..1 of the current growth cycle (1 = ripe)
		int         harvestsDone{ 0 };
		std::string fertiliser;           // fertiliser of the current cycle ("" = none)
		double      wateredUntil{ 0.0 };
		double      wetHours{ 0.0 };      // growth hours of this cycle with moist soil
		double      dryHours{ 0.0 };
		double      lastCare{ 0.0 };
		std::map<std::string, double> problemSince;  // active problem -> game hour it appeared
		std::map<std::string, double> problemHours;  // growth hours of this cycle with the problem
		double      nextDeathAt{ 0.0 };
		bool        withered{ false };    // all plants died
		std::string border;                  // design slot of the bed border ("" = default of the data)
		int         soilLevel{ 0 };          // per-bed soil upgrade (0 = plain soil)
		std::vector<std::string> ownedBorders;  // runde 4: borders this bed has paid for - switching back to one is free
		double      frostNext{ 0.0 };        // next frost death (seasons mode; 0 = none scheduled)
		std::vector<std::uint32_t> visuals;  // placed references (save-persistent FormIDs)
		std::string visualKey;               // what the visuals show (re-placed only on change)
		// garden block 2 (10.12.2026): a bed has bedSlots slots, each with its own crop/growth/harvests (the fields above);
		// watering, fertiliser action, soil, border, problems and visuals stay on the bed. Fields (grain) keep one crop on the plot itself.
		std::vector<PlotState> slots;
		int         partOf{ -1 };            // slot only: taken by the bigger crop planted in slot partOf (-1 = own slot)
	};

	// one farm animal (husbandry). Days are settled lazily from lastTick (whole game days).
	struct AnimalState
	{
		std::string      uid;
		std::string      type;      // farm animal id (chicken, goat, cow, beehive)
		std::string      name;
		double           boughtAt{ 0.0 };
		double           lastTick{ 0.0 };
		double           fatten{ 0.0 };
		double           feedOwed{ 0.0 };
		double           productOwed{ 0.0 };
		std::vector<double> feedHistory;  // feed star of the last fed days
		StarCounts       basket{};        // products waiting to be collected
		int              hungryDays{ 0 };
		bool             groomed{ false };  // unused (grooming was removed - needs animations); kept for old saves
		int              coldDays{ 0 };     // winter days without straw bedding
		bool             ration{ false };   // fattening ration (more feed, faster fattening)
		std::uint32_t    ref{ 0 };          // spawned creature / beehive reference (save-persistent)
		json             ext = json::object();  // 11.12.2026 husbandry block: sex, grade, genes, happiness, parents, breeding ... (husbandry.cpp)
	};

	// one fish in the garden pond (fish farming)
	struct PondFishState
	{
		std::string         uid;
		std::string         species;
		double              growth{ 0.0 };  // 0..100 (100 = ready to harvest)
		double              feedOwed{ 0.0 };
		double              lastTick{ 0.0 };
		std::vector<double> feedHistory;
		int                 hungryDays{ 0 };
	};

	struct CompostBatch
	{
		int    qty{ 0 };
		double readyAt{ 0.0 };
	};

	class State
	{
	public:
		static State& Get();

		std::recursive_mutex lock;

		StockMap                              stock;    // pantry, wood shed, material chest
		StockMap                              satchel;  // overflow buffer when a store is full
		StockMap                              dishes;   // warming pass
		std::array<SkillState, kSkillCount>   skills{};
		double                                reputation{ 0.0 };          // spendable
		double                                lifetimeReputation{ 0.0 };  // renown, never decreases
		Stats                                 stats;
		std::set<std::string>                 recipesUnlocked;  // recipe scrolls read
		std::set<std::string>                 upgrades;         // purchased / granted upgrades
		std::map<std::string, double>         obstacleDamage;   // obstacle progress (HP removed)
		std::vector<AgingEntry>               aging;
		json                                  prefs = json::object();  // cooking menu preferences
		std::map<std::string, PlotState>      plots;                   // garden plots ("bed:0", ...)
		double                                canWater{ -1.0 };        // watering can (-1 = full on first use)
		std::vector<CompostBatch>             compost;                 // compost maturing (24 h)
		std::set<std::string>                 builtPlots;
		std::map<std::string, double>         plotBuildReady;          // bed under construction -> game hour it is finished
		std::vector<AnimalState>              animals;                 // husbandry
		int                                   animalSeq{ 0 };
		std::vector<PondFishState>            pond;
		json                                  farm = json::object();   // 11.12.2026: troughs, treats, buffs, orders, drover, memorial (husbandry.cpp)
		json                                  nodeHits = json::object();    // partly struck rocks/stumps: "%08X" ref -> damage (nodes.cpp, saved)
		json                                  processing = json::object();  // smelter / stonemason / tool bench queues (processing.cpp)
		json                                  flags = json::object();       // one-time events per save ("starterTools": phase B, nodes.cpp)              // plots built by the player ("bed:3"); starting plots are implicit
		bool                                  started{ false };        // starting upgrades granted

		SkillState&       SkillOf(DIS::Skill s) { return skills[static_cast<int>(s)]; }
		int               Level(DIS::Skill s) const { return skills[static_cast<int>(s)].level; }

		// raw stock access (no capacity checks)
		static int  Count(const StockMap& m, const std::string& id, int star);
		static int  Total(const StockMap& m, const std::string& id);
		static void Add(StockMap& m, const std::string& id, int star, int n);
		static bool Remove(StockMap& m, const std::string& id, int star, int n);
		static void Prune(StockMap& m);

		void Save(SKSE::SerializationInterface* s);
		void Load(SKSE::SerializationInterface* s, std::uint32_t version, std::uint32_t length);
		void Revert();

		json ToJson();
		void FromJson(const json& j);

		std::atomic_uint32_t revision{ 0 };  // bumped on every change (UI refresh hints)
		void                 Touch() { revision.fetch_add(1); }
	};

	inline constexpr std::uint32_t kRecordState = 'DSTA';
	inline constexpr std::uint32_t kStateVersion = 1;
}
