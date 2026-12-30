#pragma once

// Delicious in Skyrim - EditorID index of our own plugin. Skyrim SE drops most EditorIDs at runtime, so the DLL reads
// deliciousinskyrim.esp once after kDataLoaded and maps the EditorIDs of ACTI/STAT/FLST/DOOR/WRLD/CELL/REFR records to
// their FormIDs. The generated garden records are found by name this way - no FormID list has to be kept in sync
// when the plugin is regenerated.
namespace DIS::EspIndex
{
	bool         Build(std::string_view plugin = "deliciousinskyrim.esp");  // after kDataLoaded
	bool         Add(std::string_view plugin);                              // 27.12.2026: also index a content add-on's plugin (main plugin keeps its EditorIDs)
	RE::TESForm* Lookup(std::string_view editorId);                         // nullptr if unknown or not loaded
	// every EditorID that starts with prefix (lower case), with its form
	std::vector<std::pair<std::string, RE::TESForm*>> WithPrefix(std::string_view prefix);
	std::size_t  Size();
	std::vector<std::pair<std::string, std::uint32_t>> IdsWithPrefix(std::string_view prefix);   // runtime FormIDs, no form lookup
}
