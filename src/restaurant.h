#pragma once

#include "economy.h"

// Delicious in Skyrim - restaurant operation (02_Restaurant_Gaeste_Personal.md, 03_Hausausbau_Design.md, 08_Wirtschaft).
// Layout-agnostic: the restaurant cell is built by hand in the Creation Kit; everything is found at runtime through
// EditorID naming conventions (RESTAURANT-CK-ANLEITUNG.md) or overrides in DeliciousCore.json -> "restaurant".
//   - expansion stages / single furniture items / design variants = enable-parent markers or FormLists
//     (a piece is visible when its stage or item is unlocked AND its design variant is the active one of its slot)
//   - physical guests: spawned vanilla citizens, AI through DeliciousGuests.esp (quest aliases with vanilla packages,
//     linked refs set by Papyrus DIS_GuestCtl), seats = chairs found by name, served by the player (tray) or servers
//   - carpenter builds with build time, design unlocks + free switching, menu board, staff hooks, wages
// Restaurant state lives in its own co-save record (DRES) and is guarded by State::Get().lock (one lock, no ordering issues).
namespace DIS::Restaurant
{
	inline constexpr std::uint32_t kRecord = 'DRES';
	inline constexpr std::uint32_t kVersion = 1;

	// ---- startup / lifecycle (plugin.cpp)
	void OnDataLoaded();        // after kDataLoaded and EspIndex::Build: settings, levels.json restaurant section, world discovery
	void OnGameLoaded();        // after load / new game: cleans guests of the save, re-applies the world, starts the heartbeat
	void Save(SKSE::SerializationInterface* s);
	void Load(SKSE::SerializationInterface* s, std::uint32_t version, std::uint32_t length);
	void Revert();
	bool RegisterPapyrus(RE::BSScript::IVirtualMachine* vm);  // script DIS_Restaurant

	// ---- ledger menu bridge (ui_ledger.cpp); all game thread
	json BuildLedgerState();
	json LedgerAction(const json& request);  // {op, ...} -> {ok, messages[], fade}
	void QueueWorldSync();
	// 18.12.2026 (user): applicants come in like guests and sit down at the tables (only while the restaurant is closed); game thread
	void SeatApplicants(const std::vector<RE::Actor*>& actors);
	void ApplicantUnseated(RE::FormID actor);   // 18.12.: frees the applicant's table + Sit alias slot (0 = all)
	std::string CarryText();
	int         GuestsPresent();   // 15.12.2026: guests in the restaurant now (story ambient "guests" / "guestsMin")  // HUD line of the order slip / plate the player carries (solo serving), empty if none

	// 14.12.2026 kitchen concept 3.3: while the service runs a station only starts what open orders still need (minus what is
	// in stock); intermediate products for those dishes count too. Returns false when no service runs (free production before
	// opening). need: recipe id -> portions still missing; wishCats: dish categories hungry guests (solo phase) fancy.
	// Caller holds State::Get().lock.
	bool ServiceDemand(const Catalog& cat, const State& st, std::map<std::string, int>& need, std::map<std::string, int>& wishCats);
	// 14.12.2026 concept 3.4 order tickets: per open order item the table, the dish and the next missing step
	// [{table, dish, dishName, step, station, stationName, here}] - stock is handed out once (no portion counts for two tickets)
	json OpenTickets(const Catalog& cat, const State& st, const std::string& station);

	// ---- world (restaurant_world.cpp)
	namespace World
	{
		enum class Kind
		{
			kStage,   // cumulative: visible when stage <= house stage
			kUntil,   // visible while house stage < stage (inner walls that an expansion removes)
			kShell,   // exclusive: visible only at exactly this stage
			kItem,    // visible when the upgrade is owned (kitchen stations, bard corner, ...)
			kSlot,    // table slot / deco point variant: slot stage reached AND this variant chosen for the slot
			kDesign,  // no unlock condition, only the design variant
			kFill,    // 14.12.2026 storeroom fill level: EE_RestFill_<store>_<pct>_parent visible when the store is filled >= pct %
			kTier     // 15.12.2026 material tier: EE_RestTier_<family>_<n>_parent visible when the highest owned <family>_<k> is exactly n (0 = none)
		};

		struct Group
		{
			Kind                       kind{ Kind::kStage };
			int                        stage{ 0 };
			bool                       kitchen{ false };  // stage of the kitchen family (kitchen_N) instead of house_N
			std::string                item;      // upgrade id (kItem)
			std::string                slotId;    // table slot / deco point id (kSlot)
			std::string                furnish;   // furnishing type = variant of the slot (kSlot)
			std::string                slot;      // design slot ("" = none), "wood" by default
			std::string                variant;   // design variant ("" = none)
			bool                       upper{ false };  // seats here are served only by hired servers
			// 15.12.2026 extra stage condition inside other group names: token [k|h](stage|until|shell)<N> (k = kitchen, h = house)
			Kind                       condKind{ Kind::kDesign };   // kDesign = no extra condition
			int                        condStage{ 0 };
			bool                       condKitchen{ false };
			std::string                needItem;   // 15.12.2026 "..._Need_<upgrade>" at the end of a name: that upgrade must be owned too
			std::string                source;    // EditorID it came from
			std::vector<RE::FormID>    refs;      // the parent marker, or the members of a FormList
		};

		struct Seat
		{
			RE::FormID  chair{ 0 };
			int         marker{ 0 };       // furniture sit marker index (benches seat several guests)
			RE::FormID  plate{ 0 };        // explicit plate marker (optional)
			RE::FormID  table{ 0 };        // nearest table of the same layout (plate placement)
			bool        staffOnly{ false };
			std::string label;
		};

		struct SlotInfo
		{
			int                   stage{ 1 };
			bool                  upper{ false };
			bool                  deco{ false };     // deco point (slot id starts with D / Deco)
			std::set<std::string> variants;          // furnishing types found in the layout
		};

		struct Info
		{
			bool                                         ready{ false };
			RE::FormID                                   cell{ 0 };   // explicit cell (settings), else the entry marker's cell
			RE::FormID                                   entry{ 0 }, exit{ 0 }, cashBox{ 0 };
			std::vector<RE::FormID>                      wait;
			std::set<RE::FormID>                         ledgers, passes, boards;
			std::map<std::string, std::vector<std::pair<RE::FormID, RE::FormID>>> fires;   // 15.12.: station -> (device ref, its fire enable parent EE_RestFire_<kind>_<sfx>)
			std::set<RE::FormID>                         sinks, warmTables, iceCellars, barSinks, waterCasks;  // 14.12.: EE_RestSink*, EE_RestWarmTable*, EE_RestIceCellar*
			std::set<RE::FormID>                         architects, cellarArchitects, platings, designs, suppliers;   // 14.12.: own places per menu           // + EE_RestPlating* (plating table)                     // 14.12.: EE_RestArchitect* (build / furnish / design)
			std::vector<Group>                           groups;
			std::vector<Seat>                            namedSeats;  // seats named / listed explicitly
			std::map<std::string, std::set<std::string>> slots;       // design slot -> variants found in the layout
			std::map<std::string, SlotInfo>              tableSlots;  // table slot / deco point id -> info
			int                                          maxStage{ 0 }, maxKitchenStage{ 0 };
			RE::FormID                                   servedPlate{ 0 };                // STAT EE_ServedPlate (never an item)
			std::map<std::string, RE::FormID>            servedFood;                      // dish category -> STAT EE_ServedFood_<cat>
			struct Anchor { RE::FormID target{ 0 }, anchor{ 0 }; int stage{ 1 }; };
			std::vector<Anchor>                          anchors;  // 13.12.: EE_RestAnchor_<TargetEditorID>_K<n> -> target moves there at kitchen stage >= n
			std::vector<std::string>                     plugins;
			std::string                                  problem;  // why not ready
		};

		struct Wanted
		{
			int                                houseStage{ 1 };
			int                                kitchenStage{ 1 };
			const std::set<std::string>*       owned{ nullptr };
			const std::map<std::string, std::string>* design{ nullptr };
			const std::map<std::string, std::string>* slotChoice{ nullptr };
			const std::map<std::string, int>*         fill{ nullptr };  // store -> fill percent (kitchen.cpp)
		};

		void        Discover(const json& settings, const Catalog& cat);  // after kDataLoaded
		const Info& Get();
		bool        PlayerInRestaurant();
		RE::TESObjectREFR* Ref(RE::FormID id);
		bool        GroupOn(const Group& g, const Wanted& w);
		// game thread: enables/disables every group; returns the number of switched refs; refreshes the seat list
		int  Apply(const Wanted& w);
		void RefreshSeats(const Wanted& w);           // game thread, cell loaded: named seats + chairs under active groups
		const std::vector<Seat>& Seats();
		std::string NormVariant(std::string v);
	}
}
