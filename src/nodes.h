#pragma once

#include "economy.h"

// Delicious in Skyrim - hit nodes of the forest (forest plan phase A, 09.12.2026): ore / stone rocks (EE_Rock_<sort>[_rich]) and
// tree stumps (EE_Stump_<wood>) are activators without scripts. Like the user's Star Mine (EE_minerockironscript): the player strikes
// them with a drawn tool, every strike adds tool value x skill bonus (crits x2, power attacks x1.5, 1 s cooldown), the node breaks
// at its hit points with the shatter / wood-break sound and a debris burst, the yield books straight into the virtual stores
// (store full = lost) and the node is disabled (the Random Spawn Framework counts it as consumed).
namespace DIS::Nodes
{
	void Resolve();         // after EspIndex::Build (node bases, sounds, explosions, tool keywords)
	void RegisterEvents();  // TESHitEvent + TESActivateEvent sinks (once)

	// test / debug: strike a node as if the player hit it with a tool ("axe" / "pickaxe", tier 0..8); returns the notification text
	std::string DebugStrike(RE::TESObjectREFR* node, const std::string& tool, int tier, bool power);
	// test / debug: force the tier of a tool kind (-1 = automatic from the weapon again; 0..8 = forced)
	void        SetToolOverride(const std::string& tool, int tier);

	// phase B (09.12.2026): real tools WEAP EE_Tool_Pickaxe0..8 / EE_Tool_Axe0..8 (keywords DIS_ToolPickaxe/DIS_ToolAxe + DIS_ToolTier<n>)
	void        Tick();                                  // game thread (processing tick): owned tools cache, starter tools on garden entry
	void        UpdateOwned();                           // game thread
	void        RefreshOwned();                          // 18.12.2026 game thread: owned tools from the save flags (game load)
	void        NoteTool(RE::TESForm* weapon);            // 18.12.2026 game thread: a tool Delicious gave / the player struck with
	int         BestOwnedTier(const std::string& kind);  // best tool tier in the player's inventory, -1 = none (cached)
	bool        GiveItem(const std::string& editorId, int count, bool silent);  // game thread
	std::string GiveStarterTools(bool force);            // Willa's Pick + Willa's Hatchet (tier-0 tools) once per save (story hook: trigger "story")
	std::string ToolInfo(RE::TESForm* weapon);           // "pickaxe 3 Azurite Pickaxe" / "vanilla pickaxe (does not count)" / "none"
	std::string Describe(RE::TESObjectREFR* node);  // "rock_copper 3/8 hp" or ""
	const NodeDef* NodeDefOf(RE::TESObjectREFR* node);   // block 7 (look info): node definition of a rock / stump ref, nullptr = no node
	// phase C2a: kind ("axe" / "pickaxe") + tier of a Delicious tool (test override applied); false = no Delicious tool
	bool        ToolOfWeapon(RE::TESObjectWEAP* w, std::string& kind, int& tier);
	std::string ToolTierName(const std::string& kind, int tier);  // "Copper Forester's Axe" (economy.json mining.toolNames)
}
