#pragma once

#include "economy.h"

// Delicious in Skyrim - animal husbandry (DESIGN/25_Tierhaltung-System.md, Phase B 11.12.2026; replaces 06_Tierhaltung.md).
// Stables are garden upgrades (coop_1, goat_pen, barn_1, pigsty_1, apiary_1) with a station (feeding trough / apiary). The station
// opens the garden menu on the stable nearest to the player (pen marker EE_FarmPen_<stable>). Everything is paid with reputation
// (closed economy, user 11.12.), gold is only an output (selling to the drover). Animals have a sex, a star grade, Mendel genes
// (Q/Y/R/A/S), a mood, fattening and a name; females give the daily product into a basket, both sexes can be sent to the butcher,
// pairs breed offspring (inheritance + mutation, rare lines, legendary animals). Days are settled lazily from time stamps.
namespace DIS::Husbandry
{
	// settles whole game days of all animals, births, deliveries (caller holds the state lock)
	void Tick(const Catalog& cat, State& st, const Effects& fx, double now);
	// menu data (caller holds the state lock)
	json BuildState(const Catalog& cat, const State& st, const Effects& fx, double now);

	// menu actions (lock themselves; json like the garden actions: {ok, messages[], minutes})
	json Buy(const std::string& type, bool free = false);                 // debug: an order-board animal at once
	json CatchWild(const std::string& type, int coat, bool rare, bool legendary);   // 13.12.: a rabbit caught in the forest (coat = index in the coat list)
	json Order(const std::string& type, const std::string& sex);          // order board: delivery the next morning
	json Collect(const std::string& housing);                             // "" = every stable
	json FillTrough(const std::string& housing, const std::string& mode); // mode cheap | best | slop
	json Treat(const std::string& housing, const std::string& item);
	json SetRation(const std::string& uid, bool on);
	json Rename(const std::string& uid, const std::string& name);
	json Breed(const std::string& femaleUid, const std::string& maleUid);
	json Slaughter(const std::string& uid);
	json Cure(const std::string& uid);                                   // 13.12.: remedy against its illness
	json Sell(const std::string& uid);                                    // to the drover (gold)
	json DroverBuy(int offer);
	// fish pond
	json BuyFry(const std::string& species);
	json StockFromCatch(const std::string& species);  // one caught fish of the pantry becomes a half-grown pond fish
	json HarvestFish(const std::string& uid);         // "" = every grown fish

	// debug: settle n game days at once for all animals and pond fish (feed, fattening, products); returns a summary
	std::string DebugDays(int days);
	// debug: add an animal at once (no cost): genes "" = random, else e.g. "q2 y2 r1 a0 s0" (letter + count of upper-case alleles; a0 = aa); grade 0 = random
	std::string DebugAdd(const std::string& type, const std::string& sex, int grade, const std::string& genes);
	std::string DebugDrover(bool on);   // force the drover visit now (on) / end it

	// stable whose pen marker is nearest to the player (game thread); "" if none is loaded
	std::string NearestHousing();
	// 13.12. (user): the farm animal the camera points at (game thread): name line, status line, its stable; false = none in reach
	bool AimedAnimal(const RE::NiPoint3& from, const RE::NiPoint3& fwd, float reach, bool already, std::string& title, std::string& text, std::string& housing);
	// Lumi hint states of the farm ("farm_hungry", "farm_produce", "farm_full", "farm_cold", "farm_grumpy", "farm_noroom")
	std::vector<std::string> HintStates(const Catalog& cat, const State& st, double now);

	// world (game thread): spawn missing creatures in their pen, scale them, names, shaders, keep them in the pen, drover visit
	void SyncWorld(State& st, const Catalog& cat);
}
