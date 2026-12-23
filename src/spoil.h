#pragma once
#include "economy.h"

// Delicious in Skyrim - spoilage (user decision 09.12.2026, built 15.12.2026): every perishable food has a realistic shelf life in
// Skyrim time. Pre-cooking is allowed but the portions spoil too; the menus show when the next batch goes off; the ice cellar
// (built and holding ice) keeps food longer. Data: DESIGN/data/spoilage.json.
// Works on the existing stock without touching any call site: each tick the lots of every perishable (item, star) are reconciled
// with the real count - more = a new lot (expires now + shelf life), less = the OLDEST lots were used first. Expired lots are
// removed from the stock. Lots live in State::flags["spoil"] (co-save). Caller holds State::Get().lock.
namespace DIS::Spoil
{
	// returns player messages ("3 Brook Trout spoiled in the pantry.")
	std::vector<std::string> Tick(const Catalog& cat, State& st, const Effects& fx, double now, bool iceCellar);
	// hours until the next lot of this item goes off (any star) and how many it is; hours < 0 = keeps
	struct Next
	{
		double hours{ -1.0 };
		int    qty{ 0 };
	};
	Next NextFor(const State& st, const std::string& id, bool dish, double now);
	void DebugAge(State& st, double hours);   // test only: makes every stored batch older by <hours>
	double ShelfHours(const Catalog& cat, const std::string& id, bool dish, bool iceCellar);   // 0 = does not spoil
}
