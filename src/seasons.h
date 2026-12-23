#pragma once

// Delicious in Skyrim - seasons mode of the garden and the farm (user decision 09.12.2026).
// Data/SKSE/Plugins/Delicious/DeliciousGarden.ini:  [Garden]  Seasons=Auto|On|Off
//   Auto: on when Seasons of Skyrim (po3_SeasonsOfSkyrim.dll) is installed. The season of a month then follows its
//   po3_SeasonsOfSkyrim.ini (Season Type + month table, the same rule Seasons of Skyrim uses); without it (or with On and
//   no Seasons of Skyrim) the month table of crops.json -> garden.seasons is used (Skyrim calendar).
//   Not covered: a season forced at runtime by another mod through Seasons of Skyrim's override API.
namespace DIS::Seasons
{
	void        Init();                     // after the data is loaded
	bool        Active();
	std::string At(double gameHours);       // "winter" / "spring" / "summer" / "autumn", "" when the mode is off
	std::string Now();
	std::string Source();                   // short text for the menu / log
	// 13.12. (user): without seasons nothing in the mod talks about them. Every data object may carry "noSeasons": a JSON merge patch
	// (null = remove the key) that is applied when the mode is off, or false = drop the array entry. Run on every data file while loading.
	void        Adapt(nlohmann::json& data);
	int         MonthAt(double gameHours);  // 0 = Morning Star ... 11 = Evening Star
}
