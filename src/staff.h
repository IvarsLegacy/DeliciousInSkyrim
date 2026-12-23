#pragma once
#include "carry.h"

#include "economy.h"

// Delicious in Skyrim - hireable staff (user decisions 15.12.2026, DESIGN/45_Personal-Plan.md, data/staff.json).
// A fixed pool of named cooks and servers with fixed skill stars (they never improve). Every day 3 applicants from the
// people not hired; hiring costs gold once, then a wage per working hour in real gold from the cash box (user 15.12.). Slots: kitchen_1 = 1 cook, kitchen_2+ = 2 cooks,
// 2 servers from house_4. Hiring and firing happen in dialogue with the person (INFO "EE_Staff_<id>_hired_01" /
// "..._fired_01", seen through TESTopicInfoEvent) or through the ledger action "staffhire"/"stafffire".
// The skills become effect numbers in ComputeEffects (ApplyEffects), so the restaurant code reads them like upgrades.
// All functions: game thread / under State::Get().lock like the restaurant.
namespace DIS::Staff
{
	bool LoadData();                                   // data/staff.json (after Data::Load)
	void RegisterEvents();                             // TESTopicInfoEvent sink (kDataLoaded)
	void ApplyEffects(const State& st, Effects& fx);   // end of Rules::ComputeEffects

	int    CookCount();
	int    ServerCount();
	double WagePerHour();                              // all hired staff together, gold per working hour
	int    Work(double hours);                         // restaurant open: adds the wages, returns whole gold now owed
	void   Paid(int gold);                             // gold taken from the cash box for the wages
	double StationBonus(const std::string& station);   // best cook's +speed at this station (0.1 per star)
	double ThriftChance();                             // best cook: chance an ingredient unit is not used up
	double BreakReduce();                              // best server: 0 .. 0.75 less crockery breakage

	void        SetOpen(bool open);                              // 17.12.2026: applicants only while closed, no hiring while open
	void        SetPlayerAway(bool away);                        // 18.12.2026: seated applicants only while the player is inside
	void        DailyApplicants(const State& st, double now);   // new applicants once per game day
	std::string Hire(State& st, const std::string& id);         // "" on success, else the reason
	std::string Fire(const std::string& id);
	std::string Decline(const std::string& id);                 // applicant sent away for today

	json ToJson();
	void FromJson(const json& j);
	void Revert();
	json StatusJson(const State& st);                  // ledger: hired, applicants, slots
	void DebugApplicants(const std::vector<std::string>& ids);
	// 15.12.2026 visible servers (checklist 47 A): the abstract server slot <slot> walks the errand with the real dish in hand.
	// kind 0 = take the order (table, back), 1 = bring food (via = pass, pick up -> table, set down), 2 = clear (table, pick up ->
	// via = sink, set down). Game thread. Tick() moves the walks on (restaurant tick); a leg that takes too long ends with MoveTo.
	// 16.12.2026: token != 0 -> Staff marks it done when the server really reaches the table (TokenDone consumes it)
	void Errand(int slot, int kind, RE::FormID table, RE::FormID via, const std::vector<Carry::Part>& carry, int token = 0, RE::FormID aisle = 0);
	bool TokenDone(int token);
	// 16.12.2026: server <slot> still walks an errand (home walk not counted) or has one waiting
	bool Busy(int slot);
	void Tick();
	// 15.12.2026 visible cook: the first hired cook walks to the station (ref), works there ~10 s and goes back (ignored while walking)
	void CookErrand(RE::FormID station);
}
