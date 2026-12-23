#pragma once
#include "economy.h"

// Delicious in Skyrim - drink casks (user 19.12.2026, DESIGN/62): ale, cider, mead and wine come as WHOLE casks. A brew (one batch) fills
// one cask; the supplier sells whole casks. Casks are built (upgrades tap_cask_N, effect "tapCasks"; one cask stands from the start):
// the number of built casks = how many cask drinks are in stock at once. A cask is busy while it holds portions or while its brew
// is still fermenting/aging. The portions stay in State::dishes (serving code unchanged) but do NOT count against the warming pass.
// Casks live in State::flags["taps"] = [{id, star, left}], reconciled with the real dish count: when a drink is served the loose
// portions (old saves) go first, then the casks from the front. Recipes are marked by output.cask in dishes.json.
// Caller holds State::Get().lock.
namespace DIS::Taps
{
	bool IsCask(const Catalog& cat, const std::string& id);              // drink that comes in casks
	int  Portions(const Catalog& cat, const std::string& id);            // portions per cask (recipe output) or 0
	int  Built(const Effects& fx);                                       // casks standing in the kitchen
	int  Held(const State& st);                                          // portions held in casks (not in the warming pass)
	void Reconcile(State& st);                                           // drop served portions from the casks
	int  Busy(const Catalog& cat, const State& st);                            // casks holding a drink or waiting for a brew
	int  Free(const Catalog& cat, const State& st, const Effects& fx);
	void Fill(const Catalog& cat, State& st, const std::string& id, int star, int portions);   // portions already added to st.dishes
	json Json(const Catalog& cat, State& st, const Effects& fx);
}
