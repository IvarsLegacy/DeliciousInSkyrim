#pragma once

// Delicious in Skyrim - phase C2b (10.12.2026, DESIGN/15_Wald-Fortschrittsplan.md "Umsetzung C2b", 16_Story-Drehbuch.md 2.4 / 3.4):
// the five forest guardians and Nightshade as real encounters.
//  - Data: forest_progress.json "bossGlobal" + "bosses" (DESIGN/tools/data_forestprog.py). One fight at a time.
//  - A guardian becomes available when its zone's prerequisites are met (ForestProg::GuardianAvailable): Thornvale announces the task
//    (toast + his quest lines at the next talk); the guardian is spawned at its arena when the player comes near (vanilla skeletons,
//    NPC_ copies of patch_c2b.py), corrupted look = the violet ghost shader of the spirits + dark aura, removed on purification.
//  - Special moves are DLL-driven and data based (cast / volley, darkness, slam, rolling stones, thorn roots, blink, summons, healing in
//    thorns, mire pull, monoliths that release corrupted fairies, darkstone shield); telegraphs are soft dark fog clouds, never discs.
//  - Phases by health, boss bar in the story view (vanilla-like), "knocked down" = fade, wake at the retreat point, no loss.
//  - Guardians are PURIFIED, never killed (essential + DLL check at low health): relieved lines, calm, vanish peacefully as a small light;
//    reward via ForestProg::SetGuardian. Nightshade is defeated (dying lines, crumbles): ForestProg::DefeatWitch.
namespace DIS::Bosses
{
	void OnDataLoaded();
	void OnGameLoaded();
	void Tick();               // 2 Hz (forest progress ticker, game thread): announcements, triggers, orphan cleanup, Nightshade's whispers
	void Frame(float dt);      // every frame (game thread): the running fight
	const json* Def(const std::string& id);   // forest_progress.json bosses[] by id (nullptr = unknown)
	bool FightActive();
	float SlowApplied();       // speed currently taken from the player (dungeon.cpp writes it into the co-save)
	bool OwnsRef(RE::FormID id);              // boss actor, moths, summons, monoliths, shield crystals of the running fight
	bool IsSummonStone(RE::FormID id);        // Nightshade's monoliths (release corrupted fairies through ForestProg's fairy code)
	int  StoneStrike(RE::TESObjectREFR* ref, RE::TESForm* weapon, int forced);  // -1 = not a boss stone, else 0 none / 1 hit / 2 broken
	bool RegisterPapyrus(RE::BSScript::IVirtualMachine* vm);  // DIS_Forest.Boss* (tests)
}
