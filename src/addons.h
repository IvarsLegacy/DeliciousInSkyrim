#pragma once

// Delicious in Skyrim - content add-ons (27.12.2026, base for "Flavors of Akavir").
//
// An add-on is a folder Data\SKSE\Plugins\Delicious\addons\<folder>\ with an addon.json:
//   { "id": "akavir", "name": "Flavors of Akavir", "plugin": "DeliciousAkavir.esp" }
// and copies of any data files it extends, in the same layout as the main mod:
//   addons\<folder>\data\dishes.json, ...\data\ingredients.json, ...\story\lines.json, ...
// Those copies only hold the NEW entries. They are merged into the main files when the data is read:
//   - objects merge key by key (keys starting with "_" are ignored),
//   - arrays of objects with an "id" merge by id (same id = entry is extended / changed, new id = appended),
//   - other arrays are appended, plain values are replaced.
// An add-on whose plugin is not loaded is skipped completely (its data would point to missing forms).
// The add-on's plugin is added to the EditorID index, so its forms are found by EditorID like the main plugin's -
// load-order independent, ESL plugins included.
namespace DIS::Addons
{
	struct Info
	{
		std::string           id;      // short id, e.g. "akavir"
		std::string           name;    // display name
		std::string           plugin;  // its plugin file (may be empty for data-only add-ons)
		std::filesystem::path dir;     // the add-on folder
	};

	// scans the add-on folders (once per call; call after kDataLoaded so plugin checks work)
	void Scan();
	const std::vector<Info>& List();

	// merges the add-on copies of a data file into j. rel = path below Data\SKSE\Plugins\Delicious, e.g. "data/dishes.json"
	void Overlay(json& j, std::string_view rel);
}
