#pragma once

#include "economy.h"

// Delicious in Skyrim - story phase C2a (10.12.2026, DESIGN/15_Wald-Fortschrittsplan.md, 16_Story-Drehbuch.md 2.1 / 2.4):
//  - Corruption per forest zone (day 1-4, night 1-4): the witch's dark stones (ACTI EE_Darkstone01/02, spawned by the Random Spawn
//    Framework on their own markers only in open + corrupted zones) are struck with any weapon (a Delicious pickaxe counts double);
//    each destroyed stone lowers the zone's corruption, a defined number per zone cleanses it. Prisma HUD bar while in the forest.
//  - Spirit creatures (NPC_ EE_Spirit_*, vanilla skeletons, dark vanilla effect shader at runtime) spawn only in corrupted zones,
//    drop "Stolen Forest Essence" straight into the stores (no loot, no butchering - Hunterborn does not see them); a cleansed zone
//    clears them at once and RSF spawns none there any more (global EE_corrupt_<zone> = 0).
//  - Thornvale's forest upgrades (correction 10.12.2026): 7 upgrades, open-ended levels paid ONLY with essence (stolen, from level 6
//    also radiant); the level cap starts at 5 and rises in steps (10, 15, ...) by milestones: feast courses, cleansed zones, guardians,
//    lifetime count of destroyed dark stones (zone counters + shadow remnants). Effects saturate (max*L/(L+half)). The effects reach
//    RSF through the forest globals (fx.numbers tv*). Shadow remnants: a share of the dark stone spawns in cleansed zones stays and
//    releases essence (endless late-game source, no spirits there).
//  - Zone gates in the order T1 T2 N1 T3 N2 T4 N3 N4 with separate night globals / gate groups; prerequisites per zone, final step
//    = obstacle / lanterns / guardian hook (phase C2b).
// Save data: State::flags["forest"] (JSON in the DSTA co-save record: stones, upg, feast, guardians, remnants, cleansedAt,
// guardianRewarded) - old saves simply start with no stones/upgrades; missing new fields count as 0.
namespace DIS::ForestProg
{
	void OnDataLoaded();  // after EspIndex::Build: data, forms, sinks, ticker
	void OnGameLoaded();  // after the co-save is loaded
	void Frame(float dt);  // every rendered frame (story.cpp frame hook): corrupted fairies' wings / upright art, freed fairy lights

	// ---- hooks from the other modules (caller may hold State::Get().lock - it is recursive)
	bool        IsSpirit(RE::FormID actorBase);                       // corrupted creature of our forests (craft.cpp)
	void        AddEffects(const State& st, Effects& fx);            // Rules::ComputeEffects: tvChance/tvYield/tvRegenCut/tvRich/tvHerds/tvWaters/tvEcho
	void        ApplyZoneGlobals(const State& st);                    // Forest::ApplyGlobals: zone-open / corrupt globals + day/night gate groups
	std::string GateBlockReason(const State& st, const std::string& upgradeId);  // zone final steps (obstacles, night lanterns): prerequisites
	int         YieldExtra(int units);                                // Bountiful Gathering: extra units for a forest yield
	bool        ZoneOpen(const std::string& key);                     // "d1".."n4"
	bool        ZoneCleansed(const std::string& key);                 // 15.12.2026: all dark stones of the zone broken (+ boss if needed)
	int         UpgradeLevel(const std::string& id);                  // block 5: Thornvale upgrade level (Keen Eye rank)
	json        UpgradeConfig(const std::string& id);                 // block 5: its forest_progress.json entry

	// ---- Thornvale's window (game thread, story.cpp)
	enum class Buy { kOk, kLack, kCap, kMax, kLocked, kUnknown };
	enum class Feast { kOk, kLast, kLocked, kMissing, kLowStar, kDone };
	json        UpgradeChoices();                       // [info, {id:"u:<id>", label, panel{title, rows[{l,r}], note}}, feast, back]
	json        OverviewPanel();                        // essence held, lifetime dark stones, cap + milestones of the next cap
	std::string CapLine();                              // line group for "cap reached": capFeast / capStones / capZone
	Buy         BuyUpgrade(const std::string& id, std::string& message);
	json        FeastPanel();                           // {title, rows, note}
	Feast       DeliverFeast(std::string& message);
	std::vector<std::string> LinesFor(const std::string& key);  // forest_progress.json "lines" (voice line ids)
	std::string NextZoneHint(std::string& lineId);  // what the next zone still needs (text) + Thornvale's hint line TV_hint_01..06

	// ---- obstacles (DIS_Obstacle.psc): strike with the weapon that hit; "" = normal hit (sound), else a message
	std::string ObstacleStrike(const std::string& id, RE::TESForm* weapon, bool power);

	// ---- Lumi as forest companion (10.12.2026, story.cpp, game thread)
	RE::TESObjectREFR* NearestDarkstone(const RE::NiPoint3& around, float radius);  // loaded, standing, in an open zone
	int                LumiPulse(RE::TESObjectREFR* stone, const RE::NiPoint3& from); // one weak strike: 0 none, 1 hit, 2 destroyed
	// 11.12.2026: visible pulse - charge glow on Lumi (follows the anchor story.cpp sets every frame), the bolt (returns its flight
	// seconds; LumiPulse is called at the arrival and shows the impact flash / sparks / chime, a bigger burst when the stone breaks)
	void               SetLumiFxAnchor(const RE::NiPoint3& p);
	void               LumiChargeFx(double seconds);
	double             LumiBolt(RE::TESObjectREFR* stone, const RE::NiPoint3& from, RE::TESObjectREFR* lumiRef = nullptr);

	bool        RegisterPapyrus(RE::BSScript::IVirtualMachine* vm);  // script DIS_Forest
	std::string StatusText();

	// ---- phase C2b (10.12.2026): guardian fights / Nightshade (bosses.cpp; game thread)
	bool        GuardianAvailable(const std::string& zone);   // fight may start: prerequisites met, not purified yet (witch: roots broken, alive)
	bool        GuardianIsDone(const std::string& zone);      // purified flag (not the legacy rule)
	void        SetGuardian(const std::string& zone, bool done);  // purified: flag + Thornvale's reward (once) + forest XP, zone globals
	bool        WitchDefeated();
	void        DefeatWitch();                                // Nightshade defeated: n4 cleansed, rewards, remnants stop, corrupted monoliths start
	void        SpawnFreedLightAt(const RE::NiPoint3& at);   // small light flying off (freed fairy / purified guardian)
	RE::TESEffectShader* SpiritShader();                      // violet ghost effect of the corrupted creatures
	std::string ZoneKeyOf(RE::TESObjectREFR* r);              // "d1".."n4" from the forest layout, "" outside the forests
	bool        IsWildMonolith(RE::FormID id);
}
