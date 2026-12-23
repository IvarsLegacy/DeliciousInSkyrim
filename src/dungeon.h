#pragma once

// Delicious in Skyrim - food dungeons (09.12.2026). The dungeons are cloned vanilla interiors made by
// Claude-Delicious-20261208/gen_dungeons.py; enemies/loot come from the Random Spawn Framework (Temporary profiles
// DeliciousDng_<id>, re-rolled on every visit). This module:
//  - reads data/dungeons.json (id, cell, tier, weight, rare, unlockReq, firstClearReputation, enemyTheme, enemyDrops)
//  - rolls the next dungeon among the unlocked ones (weight) and re-targets the garden hatch EE_DngHatch (load door) to
//    EE_DngExit_<id> / EE_DngEntry_<id>; the hatch is disabled while no dungeon is unlocked
//  - tracks runs (enter/leave by player cell), boss kills (Papyrus DIS_DungeonBoss -> DIS_Dungeon.BossKilled), clears,
//    first-clear reputation; co-save record 'DDNG'
//  - closed economy: vanilla food in the inventory of enemies dying in a dungeon is removed (own death items stay)
namespace DIS::Dungeon
{
	inline constexpr std::uint32_t kRecord = 'DDNG';
	inline constexpr std::uint32_t kVersion = 1;

	void OnDataLoaded();    // kDataLoaded (after EspIndex::Build)
	void OnGameLoaded();    // post load / new game: sinks, roll if needed, hatch
	bool RegisterPapyrus(RE::BSScript::IVirtualMachine* vm);  // script "DIS_Dungeon"
	void Save(SKSE::SerializationInterface* s);
	void Load(SKSE::SerializationInterface* s, std::uint32_t version, std::uint32_t length);
	void Revert();
	int  CrystalsPlaced();   // 11.12.: heartlight crystals on the Thornheart pedestals (0..4, lock free) - N4 requirement
	bool KeyQuestOpen();     // hpbar block: Willa's key quest running, key not found yet ("What should I do next?" hints)
	bool PedestalsWaiting(); // hpbar block: the Thornheart pedestals are shown and not all four crystals are home yet
	int  CrystalsFound();
}
