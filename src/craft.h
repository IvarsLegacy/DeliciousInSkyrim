#pragma once

#include "economy.h"

// Delicious in Skyrim - 12.12.2026 (user): every tool material has ONE effect of its own (ore = head, wood = handle), a custom endgame tool
// combines any ore with any wood at top hardness, bows per wood for our forest animals, and endgame refinement (10 stages per material:
// expensive, takes days, can fail - the reached stage is never lost). Data: economy.json "craft" (DESIGN/tools/data_craft.py).
// Rule: chances of tool, skill, level perk and terrace are added up and rolled ONCE, at most one extra.
// Save data: State::flags["craft"] = { lv: {material: stage}, job: {mat, to, start, hours, paid}, forge: {form, name, start, hours}, last: {P, A} }
namespace DIS::Craft
{
	struct Mats
	{
		std::string kind;        // "pickaxe" / "axe" / "bow", "" = not ours
		std::string ore, wood;   // "copper" ... / "wood_sand" ..., "" = no effect (tier 0)
		bool        custom{ false };
		explicit    operator bool() const { return !kind.empty(); }
	};

	void Resolve();              // after EspIndex::Build and Nodes::Resolve
	void RegisterEvents();
	Mats Of(const RE::TESForm* weapon);
	Mats OfTool(const std::string& kind, int tier);                  // the fixed pairing of a tier
	Mats Parse(const std::string& spec);                             // tests: "pickaxe:starsteel:wood_sand"
	Mats Equipped();                                                 // right hand of the player
	Mats Hunter();                                                   // weapon of the player's last hit on a forest animal (10 minutes), else Equipped

	double Pct(const State& st, const Mats& m, const char* fx);      // percent of an effect incl. refinement, 0 = the weapon does not have it
	inline double P(const State& st, const Mats& m, const char* fx) { return Pct(st, m, fx) / 100.0; }
	std::vector<std::string> Lines(const State& st, const Mats& m);  // "8 % chance of double yield"
	// one roll for everything that gives more: double (Master Miner, Copper) first, else one more piece (Vein Reader / Heartwood, Moonsilver)
	int  Extra(const State& st, const Mats& m, bool night, double doubleBase, double plusBase, int count);
	// small finds of a broken rock / stump: random seed, fairy dust (dustBase = skill Gem Glint), fruit / berries / mushrooms / herbs
	std::vector<std::pair<std::string, int>> Finds(const State& st, const Mats& m, bool night, double dustBase, int dustMax);
	std::string FindItem(const char* list);                          // random "fruit" / "berry" / "mushroom" / "herb"

	json BuildState();                                               // "craft" part of the tool bench panel
	json Refine(const std::string& material);
	json Forge(const std::string& kind, const std::string& ore, const std::string& wood);
	void Tick();                                                     // game thread, every few seconds: finished jobs, starter bow
	void Ammo();                                                     // remembers the arrow in use
	std::string LastCustom(const std::string& kind);                 // EditorID of the newest custom tool ("" = none)
	std::string Debug(const std::string& cmd);                       // tests: "refine:copper", "forge:axe:copper:wood_sand", "stage:copper:3", "finish", "risk:0", "state", "own:P8"
}
