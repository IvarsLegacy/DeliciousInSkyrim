#pragma once
#include <functional>
#include <map>

#include "economy.h"

// Delicious in Skyrim - kitchen & cellar (14.12.2026, user's kitchen concept G:\Downloads\Delicious_in_Skyrim_Kuechenkonzept.md
// sections 4, 9, 10, 12B and the storeroom decision 09.12.: visible fill levels).
//   - crockery: stone plates (flat / deep) with remaining durability; condition stars = durability / kDurPerStar (0..5).
//     A plate is bound to a served order, cleared into the dirty stack, washed at the sink (one click = one load, time per vessel),
//     loses durability only when washed; a plate at 0 stars gets exactly ONE break roll per wash (70 %, skill 50 %).
//     After closing time missing plates of a set are replaced from stone blocks (1 block = 2 plates); a free clay emergency set
//     keeps the service going. No breakage when carrying, plating or eating.
//   - ice cellar: ice blocks only from the ice dungeons (store kIce, capacity iceCapacity; without a cellar the ice melts),
//     cold shelves for ice-barrel dishes (coldShelves), cooling uses ice once per day; without ice no new cold batches (nothing
//     stored is destroyed silently).
//   - fill levels: percent per store for the visible storeroom stages (EE_RestFill_<store>_<pct>_parent in restaurant_world.cpp).
// State is stored inside the restaurant co-save record (Restaurant ToJson / FromJson). Caller holds State::Get().lock.
namespace DIS::Kitchen
{
	inline constexpr int kDurPerStar = 8;

	struct Plate
	{
		std::string shape{ "flat" };  // flat | deep
		std::string mat{ "clay" };    // clay | fieldstone | sandstone | slate | granite | marble | moonstone
		int         dur{ 16 };
	};

	int         StarsOf(int dur);
	std::string ShapeFor(const Dish& d);  // flat | deep | cup (drinks, 14.12.2026)
	// 25.12.2026 (tester: "can't make drinks on the plating table"): where a dish / drink is made, e.g. "at the Pot Stove"
	std::string WhereMade(const Catalog& cat, const Dish& d);
	bool        IsMetal(const std::string& mat);   // cups: wood (free emergency set) or metal from ingots (1 ingot = 3 cups)
	std::string MatName(const std::string& mat);

	// ---- crockery
	// one plate per item (drinks none); all or nothing. why = message when a shape is missing.
	bool TakePlates(const Catalog& cat, const std::vector<std::string>& dishes, std::vector<Plate>& out, std::string& why);
	void ReturnClean(std::vector<Plate>& plates);  // an unserved order goes back: plates were never used
	void ToDirty(std::vector<Plate>& plates);      // cleared table (servers: straight to the sink)
	// 14.12.2026 (user): clearing by hand = carrying the plates AND the cups; the plates go into the sink, the cups into the bar
	// sink. One plate and one cup in your hands at most; while carrying no food is picked up at the pass.
	bool        CarryDirty(std::vector<Plate>& plates, std::string& why);
	int         CarriedPlates();
	int         CarriedCups();
	std::string PutAtSink(bool cupsToo);   // "" if nothing to put down
	std::string PutAtBarSink();
	bool        IsVesselBase(RE::TESBoundObject* base);   // plate / cup statics (stay on the table after eating)
	bool        IsCupBase(RE::TESBoundObject* base);
	// 14.12.2026 cellar: store meshes EE_Cellar<Store>01 show Fill1..4 by fill percent, cask racks EE_CellarCasks0k show Cask/Busy NN
	void        UpdateCellar(const std::map<std::string, int>& fill, int caskSlots, int casksUsed);
	int  CleanCount(const std::string& shape = {});
	int  DirtyCount();

	// ---- sink
	int         SinkSlots(const Effects& fx);
	bool        Washing();
	std::string StartWash(const Effects& fx, double now);   // message
	// 14.12.2026 bar sink (upgrade, barSinkSlots): a second basin that washes only cups, own timer; without it cups go into the sink
	int         BarSinkSlots(const Effects& fx);
	std::string StartBarWash(const Effects& fx, double now);
	// 14.12.2026 (user): no sink pages - activate = all dishes in + wash, activate when done = clean dishes out
	void        AddCrafted(const std::string& shape, const std::string& mat, int n);   // 14.12.2026: plates/cups from stonemason/smelter
	void        DebugSetFire(bool on, double now);
	void        SyncFires(const Catalog& cat, const State& st, const std::map<std::string, std::vector<std::pair<RE::FormID, RE::FormID>>>& fires,
		const std::function<int(const std::string&)>& places);   // 15.12.2026 vanilla fire under every working station
	void        SyncGrills(const Catalog& cat, const State& st, const std::vector<std::pair<RE::FormID, RE::FormID>>& grills, int places);   // 15.12.2026 fire + food on the grills
	std::vector<std::string> PlannedDishes();   // 15.12.2026: dishes waiting on plating places (= what the stations offer)
	std::string PlateReady(const Catalog& cat, State& st);   // "" if nothing finished to plate
	std::string TakeOutSink();      // "" if nothing washed is waiting
	std::string TakeOutBarSink();
	bool        BarWashing();
	bool        SinkReady();   // washed plates wait in the sink
	void        InstantWash(const Catalog& cat, State& st);  // staff while the player is away (same wear and break rules)

	// ---- cold shelves (ice cellar)
	int  ColdCapacity(const Effects& fx);
	int  ColdUsed(const Catalog& cat, const State& st);
	bool IsCold(const Dish& d);
	// empty = a batch of `portions` cold portions may start
	std::string ColdBlock(const Catalog& cat, const State& st, const Effects& fx, const Dish& d, int portions);

	// ---- warm / cold (concept 4, 14.12.2026): hot dishes stay warm a while after cooking (on the pass 0.5 h), on the warming
	// table as long as its stone holds (warmHours) while the wood fire burns. A cold plate is never destroyed: reheat it in the pot
	// or serve it cold (guest pays less). Portions without a warm entry are cold. Caller holds st.lock.
	bool        IsHot(const Dish& d);
	void        AddWarm(const Catalog& cat, const Effects& fx, const std::string& dish, int star, int qty, double now);
	bool        TakeWarm(const std::string& dish, int star);   // true = the portion taken was warm
	int         WarmPortions(const std::string& dish);
	void        ReturnWarm(const std::string& dish, int star, double now);
	int         ColdCount(const Catalog& cat, const State& st);  // cold portions of hot dishes in stock
	std::string ToggleFire(const Catalog& cat, State& st, const Effects& fx, double now);
	std::string StartReheat(const Catalog& cat, const State& st, const Effects& fx, double now);
	std::string TempText(const Catalog& cat, const State& st, const std::string& dish);  // "2 warm · 1 cooling · 3 cold"

	// ---- plating table (concept 3a, user 14.12.2026): first put a clean plate on a free place, then choose the dish for it;
	// as soon as a finished portion of that dish exists (warm first) it goes onto the plate by itself -> "ready to serve".
	// Serving an order takes the plated plate of that dish. Solo, a dish must be plated first; hired servers plate themselves.
	int         PlatingPlaces(const Effects& fx);
	std::string PlaceSetPlate(const Effects& fx, int idx, const std::string& shape, const std::string& mat, int stars);
	std::string PlaceSetDish(const Catalog& cat, int idx, const std::string& dish);
	std::string PlaceClear(const Catalog& cat, State& st, int idx, double now);   // plate back clean, food back to the pass
	// a plated, ready portion of `dish`: frees the place; star/cold/plate of that plate
	bool        TakePlated(const std::string& dish, int& star, bool& cold, Plate& plate);
	int         PlatedCount(const std::string& dish);   // ready plates of that dish on the plating table
	json        PlacesJson(const Catalog& cat, const State& st, const Effects& fx);

	// ---- time, closing, data
	// wash finished, staff washing, daily ice, fire wood, warm entries, reheat; service = guests are being served right now
	void Tick(const Catalog& cat, State& st, const Effects& fx, double now, bool staff, bool service = false);
	void AfterClose(const Catalog& cat, State& st);  // replacement orders + emergency set
	std::string MakePlates(const Catalog& cat, State& st, const std::string& shape, const std::string& mat);  // 1 block -> 2 plates, 1 ingot -> 3 cups
	std::map<std::string, int> FillPercents(const Catalog& cat, const State& st, const Effects& fx);  // store -> 0..100
	json StateJson(const Catalog& cat, const State& st, const Effects& fx, double now);
	json ToJson();
	void FromJson(const json& j);
	std::vector<std::string> TakeMessages();   // finished washes, replacements, ice warnings (restaurant log + notify)

	// game thread: dirty plates visible in the sink (shapes Plate01..08), coal glow of the warming table while it works
	// warming table: nodes named "Fire*" / "Embers*" shown only while the fire burns
	void UpdateVisuals(const std::set<RE::FormID>& sinks, const std::set<RE::FormID>& warmTables, const std::set<RE::FormID>& barSinks = {},
		const std::set<RE::FormID>& platings = {});
	// node names: sink "Plate01..08" (dirty plates), bar sink "Cup01..06" (dirty cups). Plates and dishes on the plating and warming
	// tables are real refs (SyncTableFood), not nodes.
	bool FireOn();
	int  VisualSig();
	// 14.12.2026 the real dish meshes (user: "wozu haben wir die Gerichtsmeshes gemacht"): statics of the plugin
	// EE_Food_<dish> (food only, origin = vessel centre) on EE_Plate01_<Stone> / EE_Plate02_<Stone> / EE_Cup01_<Metal|Wood>
	RE::TESBoundObject* VesselBase(const std::string& shape, const std::string& mat);
	RE::TESBoundObject* FoodBase(const std::string& dish);
	// places real plates + dishes on the plating tables (6 places per table) and the warming tables (8 per table); call every tick
	// while the player is inside - only changed places are touched
	void SyncTableFood(const Catalog& cat, const std::set<RE::FormID>& warmTables, const std::set<RE::FormID>& platings,
		const std::set<RE::FormID>& passes = {});
	// 16.12.2026 (user: the pass has places for the plates - cooks put them down, servers pick them up there):
	// a plate a visible server is coming for stands on the pass until the server picks it up
	void PassPending(int slot, const std::string& dish, const std::string& shape, const std::string& mat);
	void PassPicked(int slot);   // changes when plates on the warming / plating table change (visual refresh)
}
