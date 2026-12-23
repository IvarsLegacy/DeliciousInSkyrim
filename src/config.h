#pragma once

// Delicious in Skyrim - DLL settings (Data/SKSE/Plugins/Delicious/DeliciousCore.json, hand written, optional).
// Holds what is not game design data: forest zone marker lists, night worldspaces, switches.
namespace DIS::Config
{
	struct Settings
	{
		bool                                    notifications{ true };
		bool                                    debugLog{ false };
		bool                                    vanillaToolFallback{ false };  // phase B: vanilla axes/pickaxes count as tier 0 (tests only; closed economy = off)
		float                                   zoneSearchRadius{ 600.0f };
		std::map<int, std::vector<std::string>> zoneMarkerLists;  // zone -> "0xID~Plugin.esp" FormLists of markers
		std::vector<std::string>                nightWorldspaces;  // EditorIDs or "0xID~Plugin.esp"
		std::vector<std::string>                forestWorldspaces;
	};

	const Settings& Get();
	void            Load();     // reads the file (startup)
	void            Resolve();  // resolves forms (after kDataLoaded)

	int  ZoneOf(RE::TESObjectREFR* ref);           // 1..4 (1 if unknown)
	bool IsNightForest(RE::TESObjectREFR* ref);    // ref (or player) in a night forest worldspace
	bool IsInForest(RE::TESObjectREFR* ref);

	RE::TESForm* ParseFormSpec(const std::string& spec);  // "0x123~Plugin.esp", or an EditorID
}
