#pragma once

// Delicious in Skyrim - data catalog. Everything the design keeps in DESIGN/data/*.json is read at runtime from
// Data/SKSE/Plugins/Delicious/data/*.json. The catalog is immutable after loading; a reload builds a new catalog
// and swaps the shared pointer, so readers never see a half-built state. Bad data is logged and skipped, never fatal.
namespace DIS
{
	inline constexpr int kStars = 5;
	using StarCounts = std::array<std::int32_t, kStars>;  // index 0 = 1 star ... index 4 = 5 stars

	enum class ItemKind
	{
		kIngredient,  // pantry (ingredients, intermediates, byproducts)
		kSeed,        // pantry, seed_<crop>
		kWood,        // wood shed, capacity per wood type
		kMaterial,    // material chest (stone, iron, nails, glass)
		kLoot         // physical vanilla item (pelts), never stocked
	};

	struct VanillaRef
	{
		std::string   master;
		std::string   editorId;
		std::uint32_t formId{ 0 };  // master-local (lower 24 bits are used)
		bool          verified{ false };
	};

	struct Item
	{
		std::string               id;
		std::string               name;
		std::string               category;
		std::string               rarity{ "common" };
		double                    baseValue{ 0.0 };
		ItemKind                  kind{ ItemKind::kIngredient };
		std::optional<VanillaRef> vanilla;
		std::string               store;          // materials (phase A): ore | ingot | stone | block | pantry | "" (material chest)
		bool                      noStars{ false };  // stones: no star quality (always booked as 1 star)
	};

	struct Slot
	{
		int                      index{ 0 };
		std::vector<std::string> acceptsRaw;  // as written in the data ("@cheese", "beef")
		std::vector<std::string> options;     // expanded, validated item ids
		int                      qty{ 1 };
		std::string              role{ "standard" };
		double                   weight{ 1.0 };
		bool                     optional{ false };
	};

	struct Dish
	{
		std::string       id;
		std::string       name;
		std::string       category;
		int               tier{ 1 };
		int               minLevel{ 1 };
		int               difficulty{ 1 };
		std::string       station;
		std::vector<Slot> slots;
		bool              outputIsDish{ true };
		std::string       outputId;
		int               outputQty{ 1 };
		bool              cask{ false };      // 19.12.2026: drink brewed / sold as a whole cask (taps.h)
		double            cookMinutes{ 30.0 };
		double            agingHours{ 0.0 };
		bool              requiresScroll{ false };
		double            xpPerCook{ 0.0 };
		bool              sellable{ false };
		double            basePriceGold{ 0.0 };
		double            baseReputation{ 0.0 };
		std::string       courseType;
		double            priceStar[5]{ 0, 0, 0, 0, 0 };  // 14.12.2026: gold per portion by star (dishes.json priceByStar); 0 = old formula
		// 14.12.2026 legend dishes: unlocked by owning a key ingredient ("ingredient") or by the story ("story"); the FIRST serving pays a one-time reward
		bool                     legend{ false };
		std::string              legendUnlock;
		std::vector<std::string> legendKeys;
		double                   legendRep{ 0.0 }, legendGold{ 0.0 };
	};

	struct Tier
	{
		int         tier{ 1 };
		int         minLevel{ 1 };
		std::string name;
	};

	struct NamedId
	{
		std::string id;
		std::string name;
	};

	struct Curve
	{
		int                 maxLevel{ 20 };
		std::vector<double> xpToNext;  // [level-1]
		double ToNext(int level) const;
	};

	struct Drop
	{
		std::string item;
		int         min{ 1 };
		int         max{ 1 };
	};

	// one entry of a forest spawn table (trees, forage nodes, fish, animals)
	struct SpawnEntry
	{
		std::string           id;
		std::string           kind;
		std::string           rarity{ "common" };
		double                baseWeight{ 0.0 };
		double                weightPerLevel{ 0.0 };
		int                   minForestLevel{ 1 };
		std::array<double, 4> zoneMult{ 1.0, 1.0, 1.0, 1.0 };
		double                zoneRareFactor{ 0.0 };
		bool                  nightOnly{ false };
		bool                  dayOnly{ false };
		double                catchDifficulty{ 0.0 };
		std::vector<Drop>     gives;
		double                xp{ 0.0 };
		std::string           spawnForm;
	};

	struct WildSeed
	{
		std::string seedId;
		double      weight{ 0.0 };
		int         minForestLevel{ 1 };
		bool        nightOnly{ false };
	};

	// block 5 (11.12.2026, user): wild herbs / berries that are also garden crops drop seeds of that crop now and then
	// (forest_spawn_tables.json tables.forage_seed_drops); a small share of those are Legendary seeds (forest only)
	struct ForageSeedDrop
	{
		std::string seedId;
		double      chance{ 0.0 };
		int         min{ 1 }, max{ 1 };
	};
	struct LegendarySeedTuning
	{
		double chance{ 0.04 };            // share of forage seed drops that are Legendary
		double nightBonus{ 0.02 };        // + at night
		double perForestLevel{ 0.002 };   // + per forest level
		double cap{ 0.10 };
		double yieldMult{ 1.25 };         // harvest of a Legendary planting: all produce 5-star, x yield
	};

	struct WoodType
	{
		std::string id;
		std::string name;
		std::string treeActivator;
		std::string rarity{ "common" };
		double      treeHP{ 100.0 };
		int         yieldBase{ 1 };
		double      xp{ 0.0 };
		double      forestXp{ 0.0 };
		int         minForestLevel{ 1 };
		int         minAxeTier{ 1 };
		bool        nightOnly{ false };
	};

	struct Axe
	{
		int         tier{ 1 };
		std::string name;
		double      damage{ 25.0 };
		double      qualityBonus{ 0.0 };
	};

	struct FishSpecies
	{
		std::string id;
		std::string ingredient;
		std::string name;
		std::string rarity{ "common" };
		std::string water{ "both" };
		int         minForestLevel{ 1 };
		bool        nightOnly{ false };
		double      catchDifficulty{ 0.0 };
		double      xp{ 0.0 };
		int         countMin{ 1 };
		int         countMax{ 1 };
	};

	struct Animal
	{
		std::string       id;
		std::string       name;
		bool              dangerous{ false };
		std::vector<Drop> drops;
		double            xp{ 0.0 };
		double            forestXp{ 0.0 };
		int               minForestLevel{ 1 };
		bool              nightOnly{ false };
		double            starBonus{ 0.0 };  // e.g. luminous hare "+0.3 Sternmittel"
	};

	struct MaterialCost
	{
		std::string item;
		int         qty{ 0 };
		int         minStars{ 1 };
	};

	struct Upgrade
	{
		std::string                id;
		std::string                name;
		std::string                category;
		int                        tier{ 0 };
		std::vector<std::string>   prereqs;  // "requires" in the data (keyword in C++20)
		std::map<std::string, int> requiresLevels;  // cooking|garden|forest|...|renownRank
		double                     costReputation{ 0.0 };
		int                        costGold{ 0 };
		std::vector<MaterialCost>  materials;
		std::string                build;
		double                     buildHours{ 0.0 };
		json                       effects = json::object();
	};

	struct RenownRank
	{
		int         rank{ 1 };
		std::string name;
		double      lifetime{ 0.0 };
	};

	// numeric constants of the gathering formula (levels.json -> formulas.gathering)
	struct GatherTuning
	{
		double                        sigma{ 0.85 };
		std::array<double, 4>         zoneBonus{ 0.0, 0.1, 0.2, 0.35 };
		double                        nightBonus{ 0.2 };
		std::map<std::string, double> rarityShift{ { "common", 0.0 }, { "uncommon", 0.1 }, { "rare", 0.2 }, { "epic", 0.3 }, { "legendary", 0.5 } };
		double                        zoneRareBonus{ 0.15 };
		double                        nightDayResourceMult{ 0.5 };
		int                           nightStart{ 20 };
		int                           nightEnd{ 5 };
		int                           spotCatchMin{ 1 };
		int                           spotCatchMax{ 3 };
		double                        spotLostOnFail{ 0.5 };
	};

	// ---------------------------------------------------------------- garden (crops.json)
	struct ModelPart
	{
		std::string mesh;
		float       scale{ 1.0f };
		float       x{ 0.0f }, y{ 0.0f }, z{ 0.0f }, rz{ 0.0f };  // offset around the plant position (units, degrees)
	};

	struct Crop
	{
		std::string id;
		std::string name;
		std::string produce;
		std::string seedId;
		std::string plot{ "bed" };  // bed | orchard | greenhouse
		double      growHours{ 48.0 };
		double      yieldBase{ 1.0 };  // per plant
		double      yieldPerLevel{ 0.0 };
		double      regrowHours{ 0.0 };
		int         maxHarvests{ 1 };  // 0 = unlimited
		int         minGardenLevel{ 1 };
		double      seedReturnBase{ 0.2 };
		double      xpPerHarvest{ 1.0 };
		double      waterNeed{ 1.0 };
		bool        placeholder{ false };
		std::map<std::string, std::vector<ModelPart>> models;  // stage (sprout/young/grown/ripe) -> parts
		std::set<std::string> seasons;   // growing seasons (seasons mode)
		bool        hardy{ false };      // survives winter dormant instead of freezing
		struct Fruiting                   // multi-harvest crops: single fruits hanging on the plant
		{
			struct Anchor
			{
				std::array<float, 3> pos{};
				std::array<float, 9> m{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };  // rows: fruit-local -> plant-local
				float                scale{ 1.0f };
				bool                 rotated{ false };
			};
			std::string         fruit, unripe;
			float               scale{ 1.0f }, unripeScale{ 0.55f };
			std::vector<Anchor> anchors;
		};
		std::optional<Fruiting> fruiting;
		std::vector<std::pair<std::string, double>> byproducts;  // item, units per plant (straw from grain)
		bool        plantable{ true };   // false = forest-only plant (not allowed in beds)
		std::string orient;              // "outward" = turn the plant to the outside of the bed (trellis), else random
		std::string regrowVisual;        // stage model shown right after a harvest of a regrowing crop ("grown" = plant stays, "young" = cut back); empty = automatic
		int         slots{ 1 };          // garden block 2: bed slots one planting takes (1, 2 = whole row, 4 = two rows)
		int         slotPlants{ 2 };     // plants in those slots
		bool        seedTable{ true };   // false = cannot be multiplied at the seed table (special fruit trees)
	};

	struct GardenProblem
	{
		std::string              id;
		std::string              name;
		std::string              action{ "Treat" };
		std::string              cureLabel;
		std::vector<std::string> cureItems;  // any of these items (any star); empty = by hand
		int                      cureQty{ 0 };
		double                   chancePerDay{ 0.1 };
		double                   dryMult{ 1.0 };
		double                   neglectPerDay{ 0.0 };
		double                   neglectCapDays{ 4.0 };
		double                   weedMult{ 1.0 };
		double                   growthMult{ 1.0 };
		double                   qualityPenalty{ 0.0 };
		double                   yieldPenalty{ 0.0 };
		double                   witherHours{ 72.0 };
		double                   dieEveryHours{ 24.0 };
		double                   minutes{ 10.0 };
		double                   minProgress{ 0.0 };    // appears only from this growth progress on (birds: ripening crops)
		double                   scarecrowMult{ 1.0 };  // chance x this on plots covered by a scarecrow
	};

	struct ProblemVisual
	{
		std::string mesh;
		std::string form;  // "0xID~Plugin.esp" of an existing form instead of a generated activator
		float       scale{ 1.0f };
		int         count{ 1 };
		float       z{ 0.0f };
	};

	struct Fertiliser
	{
		std::string id;
		double      qualityBonus{ 0.25 };
		double      yieldMult{ 1.15 };
		int         units{ 1 };
	};

	struct GardenTuning
	{
		std::map<std::string, int>                  capacity{ { "bed", 4 }, { "orchard", 1 }, { "greenhouse", 4 } };
		std::vector<std::pair<std::string, double>> stages{ { "seeded", 0.0 }, { "sprout", 0.08 }, { "young", 0.3 }, { "grown", 0.65 }, { "ripe", 1.0 } };
		double                                      regrowStart{ 0.3 };
		std::map<std::string, double>               spacing{ { "bed", 62.0 }, { "orchard", 0.0 }, { "greenhouse", 54.0 } };
		double                                      sigma{ 0.75 };
		double                                      harvestMinutes{ 10.0 };
		double                                      plantMinutes{ 2.0 };
		double                                      waterMinutes{ 2.0 };
		double                                      canCapacity{ 12.0 };
		double                                      unitsPerPlant{ 0.5 };
		double                                      hoursPerWatering{ 24.0 };
		double                                      dryGrowthRate{ 0.6 };
		double                                      waterQualityBonus{ 0.25 };
		double                                      dryQualityPenalty{ 0.15 };
		double                                      waterYieldBonus{ 0.20 };
		double                                      dryYieldPenalty{ 0.15 };
		double                                      minWaterShare{ 0.5 };
		std::vector<Fertiliser>                     fertilisers{ { "compost", 0.25, 1.15, 1 } };
		std::vector<GardenProblem>                  problems;
		std::map<std::string, ProblemVisual>        problemVisuals;
		std::vector<std::string>                    credits;
		double                                      otherProblemMult{ 0.35 };  // chance of a further problem x this per active problem
		double                                      scarecrowRadius{ 2500.0 };
		int                                         bedSlots{ 6 };       // garden block 2: slots per bed (crop chosen per slot)
		int                                         plantsPerSlot{ 2 };
		double                                      rainWaterHours{ 24.0 };
		std::array<std::string, 12>                 seasonOfMonth{ "winter", "winter", "spring", "spring", "spring", "summer", "summer", "summer", "autumn", "autumn", "autumn", "winter" };
		std::set<std::string>                       frostSeasons{ "winter" };
		double                                      frostDieHours{ 24.0 };
		bool                                        plantOnlyInSeason{ true };

		// building (user decision 09.12.2026): area upgrades open build sites, every plot is built individually
		struct BuildCost
		{
			int                       upTo{ 0 };  // plot numbers 1..upTo use this cost
			std::vector<MaterialCost> materials;
			int                       gold{ 0 };
			double                    reputation{ 0.0 };
			std::map<std::string, int> gates;  // gating: forestZone, houseStage, reputation (lifetime), <skill> level
		};
		struct ModelSet  // models of one area (active set of crops.json -> garden.modelSets)
		{
			ModelPart                                     soil;
			std::vector<std::array<float, 3>>             anchors;   // plant positions (local x, y, z)
			std::map<std::string, std::vector<ModelPart>> borders;   // design slot: wood_normal, wood_elven, ..., stone
			std::map<std::string, std::vector<ModelPart>> overlays;  // wet, dry, weeds
		};
		std::map<std::string, int>                    startBuilt{ { "bed", 1 } };
		std::map<std::string, double>                 buildMinutes;
		std::map<std::string, std::vector<BuildCost>> buildCosts;
		std::map<std::string, std::vector<int>>       siteLevels;  // Gardening level needed per plot (index = plot number - 1)
		std::vector<std::string>                      buildSites;  // upgrades built at a site in the world
		std::string                                   defaultBorder{ "wood_normal" };
		std::vector<std::string>                      borderChoices;  // selectable borders (empty = every border of the model set)
		std::map<std::string, std::string>            defaultBorderBy;   // per area
		std::map<std::string, std::vector<std::string>> borderChoicesBy;  // per area
		std::string DefaultBorder(const std::string& area) const
		{
			auto it = defaultBorderBy.find(area);
			return it != defaultBorderBy.end() ? it->second : defaultBorder;
		}
		const std::vector<std::string>& BorderChoices(const std::string& area) const
		{
			auto it = borderChoicesBy.find(area);
			return it != borderChoicesBy.end() ? it->second : borderChoices;
		}
		std::map<std::string, BuildCost>              borderCosts;
		// 11.12.2026 stone borders: per-bed effect of the border (crops.json garden.borderEffects)
		struct BorderEffect
		{
			std::string name, text;
			double      waterMult{ 1.0 }, wetHours{ 0.0 }, fertMult{ 1.0 }, starBonus{ 0.0 }, problemMult{ 1.0 }, growthMult{ 1.0 };
			double      weedMult{ 1.0 }, pestMult{ 1.0 }, wetMult{ 1.0 };   // runde 4: weeds / pests only, watering duration factor
			bool        frostProtect{ false };
		};
		std::map<std::string, BorderEffect>           borderEffects;
		struct SoilLevel
		{
			std::string name;
			double      qualityBonus{ 0.0 };
			BuildCost   cost;
		};
		std::vector<SoilLevel>                        soilLevels;  // per-bed upgrade (level 1..n)
		double                                        bedUpgradeMinutes{ 30.0 };
		double                                        borderMinutes{ 30.0 };
		std::string                                   activeModels{ "placeholder" };
		std::map<std::string, ModelSet>               models;
		// quality -> look: plants of the expected star (and their health) are drawn bigger/smaller and fuller
		std::array<double, kStars>                    scaleByStar{ 0.72, 0.84, 0.95, 1.05, 1.15 };
		std::array<int, kStars>                       ripePartsByStar{ 1, 1, 2, 3, 3 };  // produce parts (after the plant) per plant
		double                                        problemScale{ 0.88 };  // x per active problem
		double                                        dryScale{ 0.92 };      // while the soil is dry

		const BuildCost*     CostFor(const std::string& area, int index) const;
		int                  SiteLevel(const std::string& area, int index) const;
		const GardenProblem* FindProblem(const std::string& id) const;
		const Fertiliser*    FindFertiliser(const std::string& id) const;
		int                  Capacity(const std::string& area) const;
	};

	// ---------------------------------------------------------------- husbandry (animals.json -> farm, husbandry)
	struct FarmAnimal
	{
		std::string       id;
		std::string       name;
		std::string       housing;
		int               price{ 0 };
		double            feedPerDay{ 0.0 };
		std::string       product;
		double            productPerDay{ 0.0 };
		double            fattenPerDay{ 0.0 };
		double            fattenRation{ 0.0 };
		double            rationExtraFeed{ 0.0 };
		double            slaughterFatten{ 0.0 };
		std::vector<Drop> drops;
		std::string       actor;      // "0xID~Plugin" of the creature, or empty
		std::string       actorMesh;  // static model instead of a creature (beehive)
		double            beddingPerDay{ 0.0 };  // straw per winter day (seasons mode)
		json              raw = json::object();  // 11.12.2026: the whole animals.json farm entry (sexes, breeding, rare lines, prices ...)
	};

	struct HusbandryTuning
	{
		struct Housing
		{
			std::string id, name, upgrade, capacityKey, pen;
		};
		std::string                                     feedItem{ "animal_feed" };
		double                                          basketDays{ 7.0 };
		double                                          muBase{ 1.2 }, muPerFeedStar{ 0.55 }, productSigma{ 0.7 };
		int                                             feedHistoryDays{ 10 };
		double                                          unfedFattenLoss{ 5.0 }, maxFatten{ 150.0 }, fattenStarBonus{ 0.5 };
		double                                          honeyMuBase{ 1.5 }, honeyPerBed{ 0.1 }, honeyMaxBloom{ 0.8 };
		std::vector<std::string>                        bloomingCrops;
		double                                          scaleMin{ 0.9 }, scaleMax{ 1.12 };
		double                                          collectMinutes{ 5.0 }, slaughterMinutes{ 30.0 }, buyMinutes{ 10.0 };
		std::string                                     beddingItem{ "straw" };
		double                                          coldFattenLoss{ 4.0 }, coldProductMult{ 0.5 }, coldMuPenalty{ 0.3 };
		std::map<std::string, Housing>                  housing;
		struct PondSpecies
		{
			int    fryPrice{ 10 };
			double growthPerDay{ 10.0 };
			int    countMin{ 1 }, countMax{ 1 };
		};
		struct Pond
		{
			std::string                        upgrade{ "fish_pond" }, capacityKey{ "pondFish" }, feedItem{ "fish_feed" };
			double                             feedPerFishDay{ 0.25 }, muBase{ 1.3 }, muPerFeedStar{ 0.5 }, sigma{ 0.7 };
			double                             stockFromCatchGrowth{ 50.0 }, harvestMinutes{ 20.0 }, stockMinutes{ 5.0 };
			std::map<std::string, PondSpecies> species;
		} pond;
		std::map<std::string, std::vector<std::string>> names;
		json                                            raw = json::object();  // 11.12.2026: the whole husbandry object (husbandry.cpp reads the new keys)
	};

	// ---------------------------------------------------------------- forest economy, phase A (economy.json)
	struct NodeDef  // hit node (ore / stone rock or tree stump): the DLL counts the hits (nodes.cpp)
	{
		std::string id, record, kind, tool, item, rarity{ "common" }, name;
		double      hp{ 8.0 };
		int         minTool{ 1 };
		int         yieldMin{ 1 }, yieldMax{ 1 };
		double      xp{ 0.0 };
		bool        rich{ false }, ore{ false };
	};
	struct ProcRecipe
	{
		std::string                id, output;
		int                        qty{ 1 };
		std::map<std::string, int> inputs;
		int                        fuel{ 0 };
		double                     hours{ 1.0 };
		std::string                name;       // display name (tool bench: the tool), empty = item name of output
		std::string                give;       // phase B: EditorID of a real item that goes into the PLAYER inventory (tools)
		int                        maxQty{ 0 };  // per order (0 = station default)
		int                        tier{ -1 };   // tool tier (tool bench)
		std::string                kind;         // "pickaxe" / "axe" (tool bench)
	};
	struct ProcStation
	{
		std::string                                 id, name, upgrade, skill;
		std::vector<ProcRecipe>                     recipes;
		std::vector<std::string>                    fuel;
		std::map<int, std::array<double, 4>>        levels;  // level -> active slots, queue size, speed, batch (units per cycle)
		double                                      skillSpeedPerLevel{ 0.01 }, skillSpeedMax{ 0.2 }, xpPerUnit{ 1.0 };
		const ProcRecipe* Find(const std::string& rid) const
		{
			for (auto& r : recipes)
				if (r.id == rid) return &r;
			return nullptr;
		}
	};

	class Catalog
	{
	public:
		std::unordered_map<std::string, Item>                     items;
		std::vector<std::string>                                  itemOrder;
		std::map<std::string, std::vector<std::string>>           groups;
		std::unordered_map<std::string, Dish>                     dishes;
		std::vector<std::string>                                  dishOrder;
		std::vector<Tier>                                         tiers;
		std::vector<NamedId>                                      stations;
		std::vector<NamedId>                                      categories;
		std::map<std::string, Curve>                              curves;
		std::array<double, kStars>                                starGold{ 0.7, 0.85, 1.0, 1.3, 1.75 };
		std::array<double, kStars>                                starRep{ 0.4, 0.75, 1.0, 1.5, 2.2 };
		std::array<double, kStars>                                starXp{ 1.0, 1.05, 1.1, 1.2, 1.3 };
		std::vector<RenownRank>                                   renown;
		GatherTuning                                              gather;
		std::map<std::string, std::vector<SpawnEntry>>            tables;  // trees, forage_ground, ..., fish_river
		std::vector<WildSeed>                                     wildSeeds;
		std::unordered_map<std::string, ForageSeedDrop>           forageSeeds;   // produce item id -> seed drop (block 5)
		LegendarySeedTuning                                       legendarySeeds;
		std::unordered_map<std::string, WoodType>                 woods;
		std::vector<Axe>                                          axes;
		std::unordered_map<std::string, FishSpecies>              fish;
		std::unordered_map<std::string, Animal>                   animals;
		std::unordered_map<std::string, Upgrade>                  upgrades;
		std::vector<std::string>                                  upgradeOrder;
		std::unordered_map<std::string, Crop>                     crops;
		std::vector<std::string>                                  cropOrder;
		GardenTuning                                              garden;
		std::vector<FarmAnimal>                                   farm;
		struct EspItem  // own inventory items of deliciousinskyrim.esp (forest) -> data id
		{
			std::string editorId, id, skill;
			bool        nightOnly{ false }, legendary{ false };
		};
		std::vector<EspItem>                                      espItems;
		json                                                      forestGlobals = json::object();
		json                                                      butchery = json::object();  // animals.json -> butchery (hunting perks)
		HusbandryTuning                                           husbandry;
		// phase A economy (economy.json)
		std::vector<NodeDef>                                      nodes;
		json                                                      mining = json::object();
		json                                                      craft = json::object();   // 12.12.2026: tool effects, bows, custom tool, refinement (craft.cpp)
		json                                                      leather = json::object();
		std::map<std::string, double>                             storageBase;  // woodCapacityPerType, oreCapacityPerType, ...
		std::map<std::string, ProcStation>                        procStations;
		int                                                       maxOrderQty{ 99 };
		// 12.12.2026 stone terrace of the work yard (economy.json "terrace"): built first, every other station stands on it; its stone gives a bonus
		struct TerraceStone
		{
			std::string                   id, name, text;
			GardenTuning::BuildCost       cost;
			double                        woodMult{ 1.0 }, stoneMult{ 1.0 };   // capacity of the wood / stone (raw + blocks) storage
			double                        extraChance{ 0.0 };                    // smelter / stonemason: chance of a second ingot or block
			std::map<std::string, double> timeMult;                              // station id -> hours per unit
		};
		std::string               terraceUpgrade{ "terrace_1" };
		std::vector<TerraceStone> terraceStones;   // first = the stone it is built with
		const NodeDef*     FindNode(const std::string& id) const;
		const NodeDef*     NodeByRecord(const std::string& editorId) const;

		int warnings{ 0 };
		int errors{ 0 };

		const Item*        FindItem(const std::string& id) const;
		const Dish*        FindDish(const std::string& id) const;
		// 14.12.2026: base gold of one portion at the given star (1-5): priceByStar from the data, else basePrice x star multiplier
		double DishPrice(const Dish& d, int star) const
		{
			int s = (star < 1 ? 1 : star > 5 ? 5 : star);
			return d.priceStar[s - 1] > 0.0 ? d.priceStar[s - 1] : d.basePriceGold * starGold[s - 1];
		}
		const Upgrade*     FindUpgrade(const std::string& id) const;
		const SpawnEntry*  FindSpawn(const std::string& table, const std::string& id) const;
		const SpawnEntry*  FindForageNode(const std::string& id) const;  // any forage_* table
		std::string        ItemName(const std::string& id) const;
		std::string        StationName(const std::string& id) const;
		std::string        TierName(int tier) const;
		const Curve&       GetCurve(const std::string& skill) const;
		const Axe&         AxeForTier(int tier) const;
		const Dish*        DishProducing(const std::string& itemId) const;  // basics recipe that makes an item
		const Crop*        FindCrop(const std::string& id) const;
		const Crop*        CropBySeed(const std::string& seedId) const;
		const Crop*        CropByProduce(const std::string& itemId) const;
	};

	namespace Data
	{
		std::filesystem::path Directory();
		bool                  Load();  // builds and installs a new catalog, returns false on fatal problems
		std::shared_ptr<const Catalog> Get();
	}
}
