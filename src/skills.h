#pragma once

#include "economy.h"

// Delicious in Skyrim - block 7 (11.12.2026, DESIGN/21_Skillbaum.md section 8): the player skill tree "Lumi's Lessons".
//  - Data: Data/SKSE/Plugins/Delicious/data/skills.json (DESIGN/tools/data_skills.py): branches, rings, nodes, values, Lumi lines.
//  - One shared point pool: earned = sum over cooking / garden / forest / fishing / hunting / foraging / woodcutting / mining of
//    (level - 1) + 1 after the tutorial (finished or skipped) - computed from the levels, so it works for old saves too.
//  - Rings need a renown rank (ring 0 = 1, 1 = 2, 2 = 4, 3 = 6, 4 = 8); a node needs the centre and a learned node of the previous
//    occupied ring of its branch. Keen Eye has 3 ranks (rings 1 / 2 / 3).
//  - Save data: State::flags["skills"] = {r: {id: rank}, spent: n, free: {id: ranks given for free}} (DSTA co-save).
//  - Keen Eye moved here from Thornvale's upgrades: a bought upgrade level becomes free skill ranks once (flags.forest.upg).
//  - Effects: Effects::numbers["sk_<id>"] = rank (Rules::ComputeEffects) plus Rank()/Val() for the modules.
namespace DIS::Skills
{
	void   Load();                                   // after the data is loaded
	void   OnGameLoaded();                           // migration (Keen Eye)
	void   AddEffects(const State& st, Effects& fx); // Rules::ComputeEffects
	int    RankOf(const State& st, const std::string& id);
	int    Rank(const std::string& id);              // locks the state
	double Val(const std::string& id, const char* key, double def);  // skills.json node values
	const json& Values(const std::string& id);
	int    FreePoints();
	json   Model(bool learnMode);                    // for the Prisma view
	// learn one rank: ok + message; lineId = Lumi's comment (or the "locked" line)
	bool   Learn(const std::string& id, std::string& message, std::string& lineId);
	std::string OpenLine(bool withPoints);           // Lumi line id when the tree is opened
	std::string CloseLine();
}
