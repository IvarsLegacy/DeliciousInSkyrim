#pragma once

#include "state.h"

// Delicious in Skyrim - shared game rules: upgrade effects, storage capacities, XP and levels, reputation,
// upgrade purchases, the display globals in deliciousinskyrim.esp and the vanilla-item bridge.
// All functions expect the caller to hold State::Get().lock unless noted otherwise.
namespace DIS
{
	// effective values of all purchased upgrades. effects in upgrades.json are absolute target values per stage:
	// inside one family (id without the _N suffix) the highest purchased stage counts; across families
	// "...Bonus" keys add up, "...Mult" keys multiply, everything else takes the maximum.
	struct Effects
	{
		int    batchMax{ 5 };
		int    pantryCapacity{ 300 };
		int    woodCapacityPerType{ 60 };
		int    materialCapacity{ 200 };
		int    oreCapacityPerType{ 30 };     // phase A: ore store, per ore
		int    ingotCapacityPerType{ 15 };   //          per ingot
		int    stoneCapacityPerType{ 40 };   // stone yard, per raw stone
		int    blockCapacityPerType{ 20 };   //             per refined stone
		int    dishCapacity{ 60 };
		int    stationsMax{ 3 };
		int    houseStage{ 1 };
		double kitchenQualityBonus{ 0.0 };
		double failChanceMult{ 1.0 };
		double optionalSlotBonusMult{ 1.0 };
		int    axeTier{ 1 };
		double axeDamage{ 25.0 };
		double woodcuttingQualityBonus{ 0.0 };
		double fishingCatchBonus{ 0.0 };
		double fishingQualityBonus{ 0.0 };
		double huntingQualityBonus{ 0.0 };
		double foragingQualityBonus{ 0.0 };
		int    meatYieldBonus{ 0 };
		int    forageYieldBonus{ 0 };
		double markerFillBonus{ 0.0 };
		double regenDays{ 3.0 };
		int    zonesUnlocked{ 1 };
		std::set<std::string> stations;  // built cooking stations
		std::set<std::string> unlocks;   // "night_forest", "dungeon_hatch", ...
		std::set<std::string> enables;
		std::map<std::string, double> numbers;  // every numeric effect key (GetEffect)
	};

	inline constexpr int kSatchelCapacity = 200;

	enum class Store
	{
		kPantry,
		kWood,
		kMaterial,
		kOre,    // phase A stores with a capacity PER SORT
		kIngot,
		kStone,
		kBlock,
		kIce,   // 14.12.2026: ice blocks from the ice dungeons live only in the ice cellar (capacity 0 without one = melts)
		kNone  // loot items (physical) or unknown ids
	};

	struct StoreResult
	{
		int stored{ 0 };     // went into the proper store
		int satchel{ 0 };    // unused since phase A (no buffering: a full store loses the yield)
		int physical{ 0 };   // handed to the player as vanilla items
		int lost{ 0 };       // stores and satchel full - left behind (capacity upgrades matter)
	};

	struct LevelUp
	{
		Skill skill;
		int   from{ 1 };
		int   to{ 1 };
	};

	namespace Rules
	{
		Effects ComputeEffects(const Catalog& cat, const State& st);

		// ---- storage
		Store StoreOf(const Catalog& cat, const std::string& id);
		int   StoreUsed(const Catalog& cat, const State& st, const std::string& id);  // used units of the store the item belongs to
		int   StoreCapacity(const Effects& fx, const Catalog& cat, const std::string& id);
		int   FreeFor(const Catalog& cat, const State& st, const Effects& fx, const std::string& id);
		int   PantryUsed(const Catalog& cat, const State& st);
		int   DishUsed(const State& st);
		int   SatchelUsed(const State& st);
		// books units into the right store; phase A (user 09.12.2026): no buffering - what does not fit is LOST (r.lost);
		// loot items become vanilla items. Stones (noStars) are always booked as 1 star.
		StoreResult AddGathered(const Catalog& cat, State& st, const std::string& id, int star, int n);
		const char* StoreName(Store s);  // "Wood shed", "Ore store", ...
		// leather still needed for the storage upgrades not built yet (minus the stock); <= 0 -> leather stops dropping
		int         LeatherStillNeeded(const Catalog& cat, const State& st);
		int         MoveSatchelToStores(const Catalog& cat, State& st);  // returns units moved

		// ---- skills
		double                 XpToNext(const Catalog& cat, Skill s, int level);
		int                    MaxLevel(const Catalog& cat, Skill s);
		std::optional<LevelUp> AddXP(const Catalog& cat, State& st, Skill s, double xp, bool notify);
		void                   SetLevel(const Catalog& cat, State& st, Skill s, int level);
		double                 CookingXpMult();  // EE_cookingxpmult (1.0 if missing)
		double                 GatherXpMult();   // EE_gatherxpmult (1.0 if missing)

		// ---- reputation / renown
		void        AddReputation(const Catalog& cat, State& st, double amount, bool notify);
		bool        SpendReputation(State& st, double amount);
		int         RenownRank(const Catalog& cat, const State& st);
		std::string RenownName(const Catalog& cat, int rank);

		// ---- recipes
		bool        RecipeKnown(const State& st, const Dish& d);  // scroll check only
		std::string RecipeLockReason(const Catalog& cat, const State& st, const Effects& fx, const Dish& d, const std::string& station);

		// ---- upgrades
		std::string UpgradeBlockReason(const Catalog& cat, State& st, const Upgrade& u, const Effects& fx, bool checkCosts);
		bool        Purchase(const Catalog& cat, State& st, const std::string& id, std::string& message);
		void        Grant(State& st, const std::string& id);
		const Catalog::TerraceStone* Terrace(const Catalog& cat, const State& st);   // stone of the work yard terrace (null = not built yet)
		void        EnsureStarted(const Catalog& cat, State& st);  // grants the free starting upgrades once per save

		// ---- globals of deliciousinskyrim.esp (display mirrors)
		void ResolveGlobals();
		void SyncGlobals(const Catalog& cat, const State& st);

		// ---- vanilla bridge (game thread)
		int  StoreVanillaItems(const Catalog& cat, State& st, RE::TESObjectREFR* from, std::string& message);
	}

	// short gain line for the toasts: "Venison +3 (2x 3-star, 1x 4-star) · Storage 120/300" (storage part only with st; caller holds st.lock)
	std::string DescribeGain(const Catalog& cat, const std::string& id, const StarCounts& byStar, const State* st = nullptr);
	// " · Storage used/total" of the store the item goes to (" · Total n" for essence, "" for loot); caller holds st.lock
	std::string StorageNote(const Catalog& cat, const State& st, const std::string& id);
}
