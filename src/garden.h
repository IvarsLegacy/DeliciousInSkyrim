#pragma once

#include "economy.h"

// Delicious in Skyrim - garden (04_Garten.md + user decisions of 08.12.2026):
//  - garden block 2 (10.12.2026): a bed has 6 slots x 2 plants, crop per slot (big crops 2 slots, fruit trees 4); fields keep one crop
//  - growth is simulated lazily over game time (no per-frame updates): watering keeps the soil moist for some hours,
//    dry soil grows slower; weeds, pests and blight appear by chance (more often when dry or neglected), slow growth,
//    cost yield and stars and finally kill plants; the player weeds / sprays / treats with items from the stock
//  - harvest rolls every unit with the seed star as base (garden level, raised beds, greenhouse, fertiliser, moisture,
//    problems), returns seeds +-1 star, gives Gardening XP; fade + game time in the menu
//  - visuals: per plant and growth stage one or more activators EE_Plant_<crop>_<stage>_<part> (deliciousinskyrim.esp)
//    are placed on the plot; problems show weeds / insects / dead plants
// Every function locks the state itself. Menu-facing functions return JSON ({ok, messages[], minutes, ...}).
namespace DIS::Garden
{
	inline constexpr const char* kAreas[] = { "bed", "field", "orchard", "greenhouse" };  // orchard/greenhouse: no plots any more

	std::string Key(const std::string& area, int index);
	bool        ParseKey(const std::string& key, std::string& area, int& index);
	int         UnlockedPlots(const Catalog& cat, const Effects& fx, const std::string& area);
	int         TotalPlots(const std::string& area);  // plots that exist in the world (or the design maximum)

	bool IsBuilt(const Catalog& cat, const State& st, const std::string& area, int index);  // starting plots + built by the player
	int  ExpectedStar(const Catalog& cat, const Effects& fx, const State& st, const PlotState& p, const std::string& area, const PlotState* bed = nullptr);

	// simulation
	void        Advance(const Catalog& cat, const Effects& fx, PlotState& p, const std::string& area, double now, bool scarecrow = false);
	bool        InSeason(const Crop& c, double gameHours);  // always true when the seasons mode is off
	void        NoteWeather();                              // rain where the player is waters every planted bed (game thread)
	void        AdvanceAll(const Catalog& cat, State& st, double now);
	std::string Stage(const Catalog& cat, const PlotState& p);  // empty | seeded | sprout | young | grown | ripe | withered
	double      HarvestMu(const Catalog& cat, const Effects& fx, const State& st, const PlotState& p, const std::string& area, const PlotState* bed = nullptr);
	// garden block 2 (bed slots): any ripe planting / any living planting / living plantings of these crops (honey)
	bool        PlotRipe(const PlotState& p);
	bool        PlotHasCrop(const PlotState& p);
	int         PlotCropCount(const PlotState& p, const std::vector<std::string>& crops);

	// actions (plots = indices of one area)
	json Plant(const std::string& area, const std::vector<int>& plots, const std::string& crop, int star, int plants, const std::string& fertiliser);
	// beds (garden block 2): plant one slot (slot >= 0, takes the crop's footprint) or every free slot (slot -1); fields: whole plot
	json PlantSlot(const std::string& area, int index, int slot, const std::string& crop, int star, const std::string& fertiliser = {});
	json Harvest(const std::string& area, int index, int slot = -1);  // index -1 = all ripe plots of every area; slot -1 = every ripe slot
	json Water(const std::string& area, int index);    // index -1 = every plot that needs water (until the can is empty)
	json Cure(const std::string& area, int index, const std::string& problem);
	json Fertilise(const std::string& area, int index, const std::string& fertiliser);
	json Clear(const std::string& area, int index, int slot = -1);  // slot -1 = the whole plot
	json Build(const std::string& area, int index);                                    // build site -> bed (materials, gold, reputation)
	json SetTerrace(const std::string& stone);                                          // stone of the work yard terrace (bonus)
	json SetBorder(const std::string& area, int index, const std::string& variant);    // bed border design slot
	json BuyUpgrade(const std::string& id);
	json UpgradeSoil(const std::string& area, int index);                              // per-bed upgrade: better soil                                            // garden upgrade (Rules::Purchase)
	json MakeSeeds(const std::string& crop, int star, int batches);
	json MakeCompost(const std::string& source, int batches);
	std::string RefillCan();
	double      CanWater();  // current units (locks)
	// direct work at a bed (no menu): "harvest" | "water" | "dry" (needs water, can empty) | "" (nothing quick -> open the menu)
	std::string QuickState(const std::string& area, int index);
	bool        HasWeeds(const std::string& area, int index);  // runde 4: weeds that are pulled by hand (activation removes them first)
	void        PeriodicSync();                                // runde 4: plant visuals follow game time while the player is in the garden
	int         FrostInDays(int maxDays);                      // block 7 (Weather Wise): days until a frost season starts (0 = now), -1 = none / seasons off
	std::vector<std::string> HudLines();                       // block 7: Green Thumb / Weather Wise lines for the garden HUD
	// fertiliser the player carries from the compost heap to a bed (HUD widget); empty = none
	std::string CarriedFertiliser();
	std::string ToggleCarryFertiliser();  // at the compost heap: take one portion along / put it back; "" = nothing to take (open menu)
	void        ClearCarriedFertiliser();

	json BuildState(int messagesFromRevision = 0);  // full menu state

	// test helper: every planted plot lives through `hours` more game hours right now (watered = soil moist the whole time).
	// Returns a short report and logs before/after per plot.
	std::string DebugGrow(double hours, bool watered);
	std::string DebugSetPlot(const std::string& area, int index, double progress, bool build, int slot = -1);  // test: build a plot / set its growth (0..1, -1 = keep)
	std::string DebugLegacyBed(int index, const std::string& crop, int plants, double progress);  // test: old single-crop bed (migration)
	std::string DebugLegacyPlot(const std::string& area, int index, const std::string& crop, int plants, double progress, const std::string& border);

	// world (game thread)
	void ResolveWorld();   // after kDataLoaded (needs EspIndex::Build)
	void OnGameLoaded();   // new session state: re-check stray visuals, sync markers and plots
	bool WorldReady();
	void QueueSync();      // markers + visuals of all plots, on the game thread
	void SyncNow();        // game thread only
	void SyncPlotRef(RE::TESObjectREFR* ref);  // game thread; plot ref came into view (DIS_GardenPlot OnLoad)
	bool PlotOfRef(RE::TESObjectREFR* ref, std::string& area, int& index);  // plot itself or one of its visuals
	bool IsGardenWorld(RE::TESWorldSpace* ws);
	bool PlayerInGarden();
}
