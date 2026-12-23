#pragma once

#include "economy.h"

// Delicious in Skyrim - block 5 (11.12.2026, user): "Keen Eye", a cheap Thornvale upgrade with 3 ranks (forest_progress.json
// upgrades[keen_eye]: radius per rank, nightRank, form lists). In the day / night forest a small golden glint (MSTT EE_DIS_KeenEyeGlint,
// no collision) hovers above SMALL finds near the player - herbs, mushrooms, berries, seed pods, nests and small animals; never fish
// spots, stones / ore, stumps / trees or big animals. Rank 3 also marks the rare night-only finds.
// Cheap: one ForEachReferenceInRange scan every scanSec (1 s), glint refs are created once and reused (pool, maxGlints), animals are
// followed every animalSec (0.25 s); harvested / disabled / dead targets lose their glint at the next scan. Leaving the forests
// deletes the pool.
namespace DIS::KeenEye
{
	void Tick();             // story.cpp 20 Hz tick (game thread)
	void OnGameLoaded();     // forget the pool of the previous session (its temporary refs are gone)
	// block 5 tutorial: nearest standing forage find (seed pods first) for Lumi's "@forage" target; nullptr = none within radius
	RE::TESObjectREFR* NearestForage(const RE::NiPoint3& around, float radius);
}
