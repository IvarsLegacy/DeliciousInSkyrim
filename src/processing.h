#pragma once

#include "economy.h"

// Delicious in Skyrim - smelter and stonemason as QUEUES (forest plan phase A, user decision 09.12.2026, Stardew / Graveyard
// Keeper style): pick a recipe and a quantity, the material (and the fuel = tier-0 wood) is booked out at once, the active slots
// work in game time while the player is away (settled lazily + a light background tick), every finished unit goes straight into
// its store; a full store keeps it in the output tray (that slot pauses) - nothing is lost. Cancel = all unprocessed units back.
// Slots / queue size / speed come from the station upgrades (<station>_1..4, economy.json -> stations).
// State: State::processing (JSON, co-save). All functions lock the state themselves.
namespace DIS::Processing
{
	void Start();                                    // background tick (once, after kDataLoaded)
	void Advance();                                  // settle all stations up to now (game thread)
	json BuildState(const std::string& station);     // for the station panel of the garden view
	json AddOrder(const std::string& station, const std::string& recipe, int qty);
	json CancelOrder(const std::string& station, int uid);
	json UpgradeStation(const std::string& station);
	bool Working(const std::string& station);        // an active slot still has something to make (fire in the smelter)
	std::string Status(const std::string& station);  // one-line text (Papyrus / tests)
	std::string DebugAdvance(double hours);          // test: let the queues work for n game hours
}
