#pragma once

#include "economy.h"

// Delicious in Skyrim - cooking rules (01_Kochen.md) and the JSON messages of the cooking menu (09_Prisma_Kochmenue_UI.md).
// The DLL is the only truth for stocks, formulas and rolls; the menu only shows and collects choices.
namespace DIS::Cooking
{
	struct SlotChoice
	{
		int                slot{ 0 };
		std::string        item;   // empty = optional slot left empty
		std::map<int, int> alloc;  // star (1..5) -> units for the whole run
	};

	struct Request
	{
		int                     requestId{ 0 };
		std::string             dishId;
		int                     quantity{ 1 };
		bool                    bestFirst{ false };  // distribution "best" instead of "even"
		std::vector<SlotChoice> slots;
	};

	Request ParseRequest(const json& j);

	// menu messages (all expect to run on the game thread; they lock the state themselves)
	json BuildInit(const std::string& station, const std::string& device);
	json BuildStockUpdate(const std::string& station);
	json Preview(const Request& r, const std::string& station);                 // dis.preview.result
	json Cook(const Request& r, const std::string& station, bool& ok);           // dis.cook.result or dis.error payload

	int  MaxCookable(const Catalog& cat, const State& st, const Dish& d);
	// credits finished aging entries that fit into the stores; index -1 = all ready entries.
	// at: "*" = also every cooking job, "<station>" = cooking jobs of that station only (picked up there), "-" = no cooking jobs
	int  CollectAging(const Catalog& cat, State& st, int index, std::vector<std::string>* messages, const std::string& at = "*");

	// 14.12.2026 kitchen concept 2/10 (user decision: cooking runs in the background, pick up at the station)
	bool        IsJobStation(const std::string& station);
	bool        IsCaskStation(const std::string& station);
	std::string CaskPool(const std::string& station);   // "aging" / "pickle" / "mead" / ""
	int         CaskSlots(const Effects& fx, const std::string& pool = "aging");
	int         CasksUsed(const State& st, const std::string& pool = "aging");
	int         StationPlaces(const Effects& fx, const std::string& station);
	int         StationBatch(const Effects& fx, const std::string& station);   // portions per job
	int         JobsAt(const State& st, const std::string& station);         // places in use (running or ready, not picked up)
	int         JobPortions(const State& st, const std::string& outputId);   // portions still cooking
	// 14.12.2026 hired cook (kitchen plan): cooks `batches` of a dish from stock, using ingredient units of at most `maxStar`
	// (lowest first, the good ones stay for the player); the plates go straight onto the pass (warm). Returns portions made.
	int         StaffCook(const Catalog& cat, State& st, const Effects& fx, const Dish& d, int batches, int maxStar, int level);
}
