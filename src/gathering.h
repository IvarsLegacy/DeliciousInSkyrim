#pragma once

#include "craft.h"
#include "economy.h"

// Delicious in Skyrim - what happens when the player harvests, fishes, hunts or fells a tree (05_Wald_Holz_Jagd_Fischen.md).
// Spawning is done by the Random Spawn Framework; this module only rolls stars, yields and XP and books the stock.
// Every function locks the state itself and returns an English text for a notification ("" = nothing to say).
namespace DIS::Gather
{
	// mean of the star roll: 1.0 + 0.15*(skill-1) + tool + zone + night + rarity + extra
	double QualityMu(const Catalog& cat, State& st, const Effects& fx, Skill skill, const std::string& rarity, int zone, bool night, double extra);

	// generic entry: count units of itemId, each rolled with the skill; skillXp / forestXp are totals
	std::string GatherItem(Skill skill, const std::string& itemId, int count, int zone, bool night, double extraMu, double skillXp, double forestXp);

	std::string HarvestForageNode(const std::string& nodeId, int zone, bool night);

	// woodcutting
	bool        CanFell(const std::string& woodId, std::string& reason);
	double      AxeHitDamage();
	double      TreeHP(const std::string& woodId);
	int         TreeHitsNeeded(const std::string& woodId);
	std::string FellTree(const std::string& woodId, int zone, bool night, double toolStarBonus = 0.0, const Craft::Mats& tool = {});  // toolStarBonus: phase B tool tier, tool: material effects

	// fishing by hand
	std::string PickFish(const std::string& water, int zone, bool night);  // species id or ""
	double      FishCatchChance(const std::string& speciesId);
	std::string LandFish(const std::string& speciesId, int zone, bool night);
	int         RollSpotCatches();
	bool        SpotFleesOnMiss();

	// hunting
	std::string ButcherAnimal(const std::string& animalId, int zone, bool night, bool cleanKill);

	// obstacles (ids are the upgrade ids obstacle_trunk / obstacle_boulder / obstacle_thorns)
	std::string ObstacleBlockReason(const std::string& id);
	double      ObstacleHitDamage(const std::string& id);
	double      ObstacleProgress(const std::string& id);  // 0..1
	std::string HitObstacle(const std::string& id, double damage);

	bool HasStorageRoom(const std::string& itemId, int count);  // proper store or satchel has room

	// a pouch of wild seeds opens into one seed id (forest level, night pods prefer night seeds); "" if none
	std::string RandomSeed(bool night);
	// species of a fishing spot; water "river" / "pond" / "any"; minRarity e.g. "epic" for legendary spots ("" = all)
	std::string PickFishEx(const std::string& water, int zone, bool night, const std::string& minRarity);

	// block 5 (11.12.2026, user): wild herbs / berries that are also garden crops drop 1-2 seeds of that crop now and then
	// (forest_spawn_tables.json forage_seed_drops); a small share are LEGENDARY seeds - forest only, never bought, never from the
	// garden. Legendary seeds live beside the star stock (State::flags["legendarySeeds"][seedId] = count); planted they give
	// only 5-star produce (garden.cpp, seedStar = kLegendaryStar).
	std::string ForageSeedDrop(const std::string& produceId, int zone, bool night);   // "" = no drop
	int         LegendarySeeds(State& st, const std::string& seedId);                  // caller holds st.lock
	void        AddLegendarySeeds(State& st, const std::string& seedId, int n);
	bool        TakeLegendarySeeds(State& st, const std::string& seedId, int n);

	// block 6 (11.12.2026, user decision DESIGN/21_Skillbaum.md 7): every fishing spot holds exactly ONE species, fixed when the spot
	// appears (zone, day / night, rarity; legendary spots epic+). A try gives one fish of it or nothing; equipment (boots, gloves)
	// keeps its catch / quality bonus. Spots live in State::flags["fishSpots"][ref hex] = {s: species, t: tries, h: game hour}.
	// Skill hooks (Effects::numbers, filled by later skills): fishSecondChance > 0 -> after an empty try the spot stays for exactly
	// ONE more try; fishQualityBonus (star mu), fishNightBonus (catch chance at night), riverSense > 0 -> species shown from afar
	// (FishSpotSpecies, UI later).
	std::string FishSpotSpecies(RE::TESObjectREFR* spot, const std::string& water, bool legendary);   // assigns once, "" = none
	int         FishSpotTry(RE::TESObjectREFR* spot, const std::string& water, bool legendary, std::string& message);  // 1 caught, 2 empty but stays, 0 empty + gone
	void        FishSpotGone(RE::TESObjectREFR* spot);
}
