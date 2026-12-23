#pragma once

#include "economy.h"

// Delicious in Skyrim - link to the forest content of deliciousinskyrim.esp (forest agent, 09.12.2026):
//  - own inventory items (INGR/ALCH/MISC: berries, mushrooms, honey, game meat, hides, fish, soils, seed pouches) are mapped
//    EditorID -> data id (ingredients.json -> espItems). Where they were picked up is remembered (zone, night); the pantry
//    store books them into the Delicious stock with stars like gathering (skill, tool, zone, night, rarity). Vanilla items are
//    never accepted (closed economy). Seed pouches open into a random wild seed.
//  - forest globals (EE_RSF_*, EE_forestzone<N>open, EE_forestaxetier) follow the upgrades (upgrades.json -> forestGlobals);
//    the gate groups EE_ForestGate<N>_0 are switched off when zone N is unlocked.
namespace DIS::Forest
{
	void        Resolve();         // after kDataLoaded + EspIndex::Build
	void        RegisterEvents();  // container-changed sink (pickups of own items)
	std::string StoreOwnItems(RE::TESObjectREFR* from);  // game thread; returns the notification text
	// sets the forest globals from the effects and queues the gate switching to the game thread (any thread; no locks taken).
	// called from Rules::SyncGlobals, i.e. on load/new game and after every purchase
	void        ApplyGlobals(const Catalog& cat, const Effects& fx);
	bool        IsOwnItem(RE::TESBoundObject* obj);
	// phase A: a picked-up own forest item leaves the inventory again and is booked into the virtual stores (game thread)
	void        BookPickup(RE::FormID baseId, int count);
}
