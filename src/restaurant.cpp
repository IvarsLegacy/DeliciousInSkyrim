// Delicious in Skyrim - restaurant operation: guests, orders, serving, payment, builds, design, staff, Papyrus API.
// Design: 02_Restaurant_Gaeste_Personal.md, 03_Hausausbau_Design.md, 08_Wirtschaft_Balancing.md + user decisions of
// 09.12.2026 (tiny start, single purchasable tables, upper floor only with servers, stage x wood enable parents).
#include "addons.h"
#include "testmenu.h"
#include "spoil.h"
#include "restaurant.h"
#include "area.h"
#include "seasons.h"
#include "gathering.h"
#include "skills.h"
#include "ui_skills.h"
#include "config.h"
#include "cooking.h"
#include "kitchen.h"
#include "water.h"
#include "espindex.h"
#include "ui.h"
#include "ui_ledger.h"
#include "ui_garden.h"
#include "util.h"
#include "taps.h"
#include "story.h"
#include "staff.h"
#include "carry.h"
#include "eatanim.h"

#include <deque>
#include <fstream>
#include <queue>
#include <set>
#include <thread>

namespace DIS::Restaurant
{
	namespace
	{
		using World::Info;

		// ------------------------------------------------------------------------------------------- tuning
		struct GuestType
		{
			std::string              id, name;
			double                   share{ 0.1 }, goldMult{ 1.0 }, repMult{ 1.0 }, tipMult{ 1.0 }, secondMain{ 0.0 }, belowMult{ 1.0 };
			double                   patienceMult{ 1.0 };   // 14.12.2026 (user): guests differ in how long they wait
			std::vector<std::string> prefers;
			int                      minRank{ 1 }, expectsStars{ 0 };
			bool                     critic{ false };
			// personality (guests.json): likes / dislikes by category, "tier>=N" or keyword in the dish id
			std::vector<std::string> likes, dislikes, keywords;
			std::string              npc{ "traveller" };
			std::map<std::string, std::string> lines;  // reaction -> feedback line
		};

		struct Reaction
		{
			double goldMult{ 1.0 }, repMult{ 1.0 }, tipMin{ 5 }, tipMax{ 10 }, repLoss{ 0 };
		};

		struct Tuning
		{
			std::map<int, std::pair<int, int>>             hours{ { 1, { 10, 20 } }, { 2, { 9, 21 } }, { 3, { 9, 21 } }, { 4, { 8, 22 } }, { 5, { 8, 22 } }, { 6, { 8, 22 } } };
			double                                         drinkChance{ 0.6 }, dessertChance{ 0.3 }, eatMin{ 45 }, eatMax{ 90 };
			std::string                                    eatIdle{ "soup" };   // 16.12. test: soup scene at the table
			int                                            trayStart{ 2 }, trayBig{ 4 };
			double                                         tipMin{ 5 }, tipMax{ 15 };
			std::vector<GuestType>                         types;
			GuestType                                      critic;
			int                                            criticMinRank{ 3 };
			double                                         criticEveryDays{ 7 }, criticBonus5{ 60 }, criticPenalty{ -40 };
			double                                         absenceMaxHours{ 72 }, absenceFactor{ 0.8 };
			// settings (DeliciousCore.json -> restaurant)
			bool                                           instantBuilds{ false }, switchWhileInside{ false }, seatCapFromData{ false };
			double                                         arrivalMult{ 1.0 }, patienceMinutes{ 90 }, serverDelayMinutes{ 12 }, deliverDistance{ 200 };
			int                                            walkTimeout{ 40 }, leaveTimeout{ 45 }, maxGuests{ 32 };
			std::map<std::string, std::vector<RE::FormID>> npcs;
			std::map<std::string, RE::FormID>              food;  // dish category -> vanilla food shown on the table
			RE::FormID                                     plate{ 0x000E2617 };  // BasicPlate01
			std::map<std::string, Reaction>                reactions{ { "loved", { 1.2, 1.3, 15, 25, 0 } }, { "ok", { 1.0, 0.8, 5, 10, 0 } }, { "disliked", { 0.6, 0.0, 0, 0, 3 } } };
			std::map<std::string, std::string>             wishText;  // dish category -> "something warm"
			std::map<std::string, std::pair<double, double>> eatByCat;  // dish category -> eating time (game minutes)
			bool                                           autoOpenWithStaff{ true };  // cook + server open/close by the hours
		};
		Tuning g_t;

		constexpr int        kSitSlots = 32, kLeaveSlots = 16, kLeaveBase = 40;

		// ------------------------------------------------------------------------------------------- state
		enum class Phase : int
		{
			kWalking,
			kOrdering,
			kWaiting,
			kEating,
			kLeaving,
			kCourseDone  // 14.12.2026 menu card: a course is eaten, the used plate waits on the table until it is cleared
		};
		const char* PhaseName(Phase p)
		{
			switch (p) {
			case Phase::kWalking: return "arriving";
			case Phase::kOrdering: return "ordering";
			case Phase::kWaiting: return "waiting";
			case Phase::kEating: return "eating";
			case Phase::kCourseDone: return "finished course";
			default: return "leaving";
			}
		}

		struct Item
		{
			std::string dish;
			int         star{ 0 };  // 0 until taken from the warming pass
			bool        cold{ false };  // 14.12.2026: a hot dish that had cooled down when it was taken (kitchen.cpp warm model)
			int         where{ 0 };     // 14.12.2026 (user: you carry one plate + one cup per trip): 0 pass, 1 in your hands, 2 on the table
		};

		struct Guest
		{
			std::uint32_t           id{ 0 };
			RE::FormID              ref{ 0 };
			std::string             type;
			int                     seat{ -1 }, sitSlot{ -1 }, leaveSlot{ -1 };  // seat: 1 = has a seat, -1 = none
			World::Seat             place;
			Phase                   phase{ Phase::kWalking };
			std::vector<Item>       items;
			bool                    onTray{ false }, served{ false }, alternative{ false }, teleported{ false };
			bool                    hungry{ false };            // solo phase: no order yet, only a wish (category)
			bool                    stoodClear{ false };        // 16.12.: moved behind the chair once after getting up
			bool                    approachPending{ false };   // 16.12.: walk first, sit package afterwards
			int                     atChair{ 0 };               // 16.12.: seconds standing beside the own chair without sitting
			RE::NiPoint3            spawnPos{};
			std::vector<RE::FormID> route;                      // 16.12.: way points still to walk (package target moves along)
			std::size_t             routeI{ 0 };
			std::vector<int>        netIdx;                     // 16.12.: network point numbers of route (for the busy lanes)
			int                     settleTick{ -100 };
			int                     walkExtra{ 0 };
			std::vector<RE::FormID> chain;                   // 16.12.: own X-marker chain of the patrol walk
			std::size_t             netBase{ 0 };            // 16.12.: first route point the Papyrus walk loop asks for
			bool                    netArrived{ false };     // 16.12.: the Papyrus walk loop reached the last point          // 16.12.: long network routes get more time (route length / 70 per s)
			bool                    netWalk{ false };           // walking the marker network with the walk alias
			int                     walkAt{ 0 };                // 16.12.: tick the walk starts (groups leave the door one after another)
			bool                    yielding{ false };          // 17.12.: standing still, someone with right of way passes
			std::chrono::steady_clock::time_point ySince{}, yEnd{}, yClear{};
			RE::FormID              standRef{ 0 };              // 17.12.: XMarker where he stands while letting someone pass
			std::string             wish, reaction;
			double                  orderedAt{ 0 }, servedAt{ 0 }, eatUntil{ 0 };
			int                     ticks{ 0 };
			int                     eatStep{ 0 };   // 15.12.2026 visible eating: 0 full, 1 = 3/4, 2 = 1/2 of the food left
			int                     stuck{ 0 };       // 15.12.2026: walking ticks without real progress
			RE::NiPoint3            lastPos{};
			std::vector<RE::FormID> props;  // plate / food placed on the table
			std::vector<std::string> plan;  // courses of this visit ("" = one classic order; else "starter" / "main" / "dessert")
			int                     course{ 0 };
			double                  doneAt{ 0 };
			bool                    reserved{ false };  // the order counts against the portions set on the menu card
			std::vector<Kitchen::Plate> plates;  // 14.12.2026: the stone plates this order is served on (crockery, kitchen.cpp)
			int                     visToken{ 0 };    // 16.12.2026: the visible server's errand (Staff::TokenDone when at the table)
			double                  serverDue{ -1.0 };  // 14.12.2026: a server is on the way for this table until then (one table each)
			double                  patience{ 0.0 };    // 14.12.2026 (user): own tolerance in minutes (type x mood x ambience x skill)
			int                     group{ 0 };         // 14.12.2026 (user): guests who came together share a table and order course by course together
			bool                    groupHold{ false }; // cleared, waits for the rest of the table before the next course
			bool                    groupDone{ false }; // no further course, stays until the whole table leaves
			RE::FormID              icon{ 0 };          // 14.12.2026 signal bubble over the guest (1 waiting for food, 2 clear the table)
			int                     iconKind{ 0 };
		};

		struct Build
		{
			std::string id;
			double      readyAt{ 0 };
		};

		struct MenuEntry
		{
			std::string dish, rule{ "high" };
			int         qty{ 0 };    // 14.12.2026: portions offered today (0 = as many as there are)
			int         sold{ 0 };   // ordered today
			int         offer{ 0 };  // price cut in percent (offer: ordered more often)
		};

		struct RState
		{
			bool                               open{ false }, autoMenu{ true }, strike{ false };  // solo: the player opens
			std::vector<MenuEntry>             menu;
			std::map<std::string, std::string> design;
			std::map<std::string, std::string> slotChoice;  // table slot / deco point -> furnishing type ("" = empty)
			std::set<std::string>              slotOwned;   // "slot:type" bought
			std::vector<Build>                 builds;
			std::vector<Guest>                 guests;
			std::uint32_t                      nextGuest{ 1 };
			double                             arrivalAcc{ 0 }, lastTick{ -1 }, lastSim{ -1 }, nextCriticAt{ -1 }, lastNotify{ 0 };
			// 14.12.2026 kitchen plan of the hired cook: keep `cookTarget` portions of every menu dish, ingredients up to cookMaxStar
			int                                cookTarget{ 5 }, cookMaxStar{ 3 };
			// 14.12.2026 (user): a server looks after ONE table at a time, walking there and back takes time
			struct ServerSlot
			{
				double      until{ -1.0 };
				std::string what;
				RE::FormID  table{ 0 };   // 16.12.: table of her current / last errand - errands of that table stay with her
				int         kind{ -1 };
				int         token{ 0 };
			};
			std::vector<ServerSlot>            servers;
			double                             cookAcc{ 0 };
			double                             lastWageDay{ -1 };
			int                                soldDay{ -1 };      // day the per-dish order counters belong to
			std::string                        special;           // dish of the day
			int                                specialDay{ -1 };
			bool                               specialByPlayer{ false };
			double                             boostUntil{ 0 };   // critic praise: more guests until then
			std::int64_t                       served{ 0 }, lost{ 0 };
			double                             pendGold{ 0 }, pendRep{ 0 };
			int                                pendGuests{ 0 };
			std::deque<std::string>            log;
		};
		RState g_r;

		std::atomic_bool g_running{ false }, g_tickQueued{ false }, g_syncQueued{ false };
		std::uint32_t    g_focusGuest = 0;  // guest the player activated (ledger opens on it)
		std::uint32_t    g_slip = 0;        // solo serving: guest whose order the player has taken (one at a time)
		bool             g_wasInside = false;
		std::size_t      g_upgradeSig = 0;
		json             g_settings = json::object();

		// ------------------------------------------------------------------------------------------- helpers
		double Num(const Effects& fx, const char* k, double def)
		{
			auto it = fx.numbers.find(k);
			return it != fx.numbers.end() ? it->second : def;
		}
		// 19.12.2026: upgrade "Banquet Events" (house_6, enables "banquets", note: once a week a banquet). Every Fredas from 17:00 the hall
		// holds a banquet: twice as many guests, tips +50 %, renown +25 %. The player is told once when it starts.
		bool BanquetNow(const Effects& fx)
		{
			if (!fx.enables.contains("banquets")) return false;
			auto cal = RE::Calendar::GetSingleton();
			return cal && cal->GetDayOfWeek() == RE::Calendar::Day::kFredas && cal->GetHour() >= 17.0f;
		}
		std::string Cap(std::string s)
		{
			if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
			for (auto& c : s)
				if (c == '_') c = ' ';
			return s;
		}
		void Log(const std::string& m)
		{
			g_r.log.push_front(m);
			while (g_r.log.size() > 12) g_r.log.pop_back();
		}
		RE::Actor* ActorOf(const Guest& g)
		{
			auto r = World::Ref(g.ref);
			return r ? r->As<RE::Actor>() : nullptr;
		}
		const GuestType& TypeOf(const std::string& id)
		{
			if (id == "critic") return g_t.critic;
			for (auto& t : g_t.types)
				if (t.id == id) return t;
			static GuestType def{ "traveller", "Traveller" };
			return g_t.types.empty() ? def : g_t.types.front();
		}
		bool CookHired(const State&) { return Staff::CookCount() > 0; }   // 15.12.2026: named staff pool (staff.cpp)

		bool Matches(const std::vector<std::string>& tags, const Dish& d)
		{
			for (auto& t : tags) {
				if (t == d.category) return true;
				if (t.starts_with("tier>=") && d.tier >= std::atoi(t.c_str() + 6)) return true;
			}
			return false;
		}

		// how the guest liked one dish: "loved" | "ok" | "disliked"
		std::string Evaluate(const GuestType& gt, const Dish& d, int star, const std::string& wish)
		{
			double score = 0.0;
			if (Matches(gt.likes, d)) score += 1.0;
			for (auto& k : gt.keywords)
				if (!k.empty() && d.id.find(k) != std::string::npos) {
					score += 0.75;
					break;
				}
			if (!wish.empty() && d.category == wish) score += 0.75;
			if (!g_r.special.empty() && d.id == g_r.special) score += 0.5;  // dish of the day
			if (Matches(gt.dislikes, d)) score -= 1.5;
			int miss = gt.expectsStars > 0 ? gt.expectsStars - star : 0;
			if (miss > 0) score -= 0.6 * miss;
			if (star >= 4) score += 0.25 * (star - 3);
			return score >= 1.0 ? "loved" : score < -0.25 ? "disliked" : "ok";
		}

		// 14.12.2026: "serversMax" of the house stage caps the hired servers (the room has space for that many)
		int Servers(const Effects& fx)
		{
			int n = static_cast<int>(Num(fx, "servers", 0.0));
			if (auto mx = static_cast<int>(Num(fx, "serversMax", 0.0)); mx > 0) n = (std::min)(n, mx);
			return n;
		}
		// cook + working server: the staff opens and closes by the opening hours; otherwise the player does it (solo)
		bool AutoOpen(const State& st, const Effects& fx) { return g_t.autoOpenWithStaff && CookHired(st) && Servers(fx) > 0 && !g_r.strike; }
		bool ServersWorking(const Effects& fx) { return Servers(fx) > 0 && !g_r.strike; }
		// test values (game minutes): walk to a table or back to the pass/sink, plus the task itself
		constexpr double kWalkMin = 2.0, kOrderMin = 2.0, kServeMin = 1.0, kClearMin = 1.0;
		// 16.12.2026 review: with hired (visible) servers there is exactly one slot per PERSON - "tables per server" (memory stars,
		// Rorik) used to add slots without a person, whose errands counted as done at once (food / clearing without anyone walking).
		// Free / busy of a visible server comes from her real walk, not from the estimated time.
		int SlotCount(const Effects& fx) { int v = Staff::ServerCount(); return v > 0 ? v : (std::max)(0, Servers(fx)); }
		bool SlotFree(std::size_t k, double now)
		{
			auto& sv = g_r.servers[k];
			if (Staff::ServerCount() > 0) return !Staff::Busy(static_cast<int>(k)) && (!sv.token || Staff::TokenDone(sv.token));
			return sv.until <= now;
		}
		bool HasFreeServer(const Effects& fx, double now)
		{
			g_r.servers.resize(static_cast<std::size_t>(SlotCount(fx)));
			for (std::size_t k = 0; k < g_r.servers.size(); ++k)
				if (SlotFree(k, now)) return true;
			return false;
		}
		// a free server takes the task for `minutes`; false = everybody is busy (the table waits)
		// 16.12.2026 (user: "es reichen ja die Eckpunkte der Tische ... ein Punkt ... der fuer alle gilt, die an dem Tisch sitzen"):
		// every table gets ONE serving spot - the corner facing the pass, pushed 40 units out from the table edge (outside the cut
		// table area of the navmesh). Servers walk there for every guest of that table; at long tables nobody has to squeeze
		// between seated guests. An invisible XMarker is placed there once per table.
		std::map<RE::FormID, RE::FormID> g_serveSpot;
		RE::FormID ServeSpot(RE::FormID tableId, RE::FormID passId)
		{
			auto table = RE::TESForm::LookupByID<RE::TESObjectREFR>(tableId);
			if (!table || !table->Is3DLoaded()) return 0;
			if (auto it = g_serveSpot.find(tableId); it != g_serveSpot.end())
				if (auto m = RE::TESForm::LookupByID<RE::TESObjectREFR>(it->second); m && !m->IsDeleted()) return it->second;
			auto xm = RE::TESForm::LookupByID<RE::TESBoundObject>(0x34);
			if (!xm) return 0;
			auto  t = table->GetPosition();
			RE::NiPoint3 aim = t;
			if (auto pr = RE::TESForm::LookupByID<RE::TESObjectREFR>(passId)) aim = pr->GetPosition();
			// 16.12.2026 user plan: the navmesh has a fixed no-go square of +-75 around every table spot (+20 actor clearance);
			// the serving point is the corner just outside it, on the aisle side towards the pass - the same for every
			// table variant (small, long, design) so it always lies on the navmesh
			constexpr float kCornerX = 80.0f, kCornerY = 80.0f;    // chairs are cut too (+-38 around them): stay in the aisle
			RE::NiPoint3 best{ t.x + (aim.x >= t.x ? kCornerX : -kCornerX), t.y + (aim.y >= t.y ? kCornerY : -kCornerY), t.z };
			auto r = table->PlaceObjectAtMe(xm, false);
			if (!r) return 0;
			r->SetPosition(best);
			g_serveSpot[tableId] = r->GetFormID();
			logger::info("restaurant: serving spot of table {:08X} at {:.0f} {:.0f} (corner towards the pass)", tableId, best.x, best.y);
			return r->GetFormID();
		}
		// 16.12.2026: point on the navmesh beside a chair (chairs are cut with ~38 clearance, table cores +-75):
		// top/bottom chairs -> 60 behind the chair, side chairs -> 90 towards the middle aisle
		std::map<RE::FormID, RE::FormID> g_approach;
		RE::FormID ApproachSpot(RE::FormID chairId, RE::FormID tableId)
		{
			auto chair = RE::TESForm::LookupByID<RE::TESObjectREFR>(chairId);
			auto table = RE::TESForm::LookupByID<RE::TESObjectREFR>(tableId);
			if (!chair || !table || chair == table || !chair->Is3DLoaded()) return 0;
			if (auto it = g_approach.find(chairId); it != g_approach.end())
				if (auto m = RE::TESForm::LookupByID<RE::TESObjectREFR>(it->second); m && !m->IsDeleted()) return it->second;
			auto cp = chair->GetPosition(), tp = table->GetPosition();
			float dx = cp.x - tp.x, dy = cp.y - tp.y;
			if (std::hypot(dx, dy) < 20.0f) return 0;   // bench seat of a long table: the old way
			RE::NiPoint3 at = cp;
			if (std::abs(dy) >= std::abs(dx)) {
				// 16.12.2026 (user: "von links betreten"; Skyrim.esm: CommonChair01 is entered from front/left/right, NEVER from
				// behind): the spot behind the chair was wrong - it goes beside the chair, on the side towards the pass, a little
				// outward (the navmesh was re-cut to the real table size so these sides are free)
				float side = 50.0f;
				if (auto pass = World::Get().passes.empty() ? nullptr : RE::TESForm::LookupByID<RE::TESObjectREFR>(*World::Get().passes.begin()))
					side = pass->GetPosition().x >= cp.x ? 50.0f : -50.0f;
				at.x += side;
				at.y += dy > 0 ? 4.0f : -4.0f;
			}
			else {
				float aisleY = 3000.0f;   // house 3 rows lie at 2835 / 3165 around the middle aisle
				if (auto pass = World::Get().passes.empty() ? nullptr : RE::TESForm::LookupByID<RE::TESObjectREFR>(*World::Get().passes.begin())) aisleY = pass->GetPosition().y;
				at.y += aisleY > cp.y ? 90.0f : -90.0f;
			}
			auto xm = RE::TESForm::LookupByID<RE::TESBoundObject>(0x34);
			if (!xm) return 0;
			auto r = chair->PlaceObjectAtMe(xm, false);
			if (!r) return 0;
			r->SetPosition(at);
			g_approach[chairId] = r->GetFormID();
			return r->GetFormID();
		}

		// 16.12.2026: fixed way points (XMarkers, placed once at runtime) for the guests' route door -> pass front -> middle aisle
		std::map<long long, RE::FormID> g_ways;
		// 16.12.2026 (user: other house stages and table layouts must not get way points through a wall): the fixed routes
		// (door wall -> pass front -> middle aisle) are measured for house stage 3 only; lower stages keep the free path search
		// until they have their own checked route
		struct Net;
		const Net* NetFor();
		bool FixedRoutes() { return NetFor() != nullptr; }   // 16.12.: only where a checked network fits the pass
		RE::FormID WayPoint(RE::TESObjectREFR* anchor, float x, float y, float z)
		{
			if (!anchor) return 0;
			long long key = static_cast<long long>(std::lround(x)) * 100000LL + std::lround(y);
			if (auto it = g_ways.find(key); it != g_ways.end())
				if (auto m = RE::TESForm::LookupByID<RE::TESObjectREFR>(it->second); m && !m->IsDeleted()) return it->second;
			auto xm = RE::TESForm::LookupByID<RE::TESBoundObject>(0x34);
			auto r = xm ? anchor->PlaceObjectAtMe(xm, false) : nullptr;
			if (!r) return 0;
			r->SetPosition(RE::NiPoint3{ x, y, z });
			g_ways[key] = r->GetFormID();
			return r->GetFormID();
		}

		// ---- 16.12.2026 marker network (user + modder friend): points on the navmesh with checked straight lines between them
		// (generated offline per house stage from that stage's navmesh: gen_wegenetz.py -> data/routes_house<N>.json). Guests
		// get a shortest route over it; the DLL moves the walk package's target from point to point.
		struct Net
		{
			bool                                         loaded{ false };
			int                                          stage{ 0 };
			std::vector<RE::NiPoint3>                    pt;
			std::vector<std::string>                     kind;
			std::vector<std::vector<std::pair<int, float>>> adj;
		};
		// 16.12.2026: chosen by WHERE the pass stands, not by the house stage global (the test save has stage < 3 although it
		// plays in the house-3 room). Every routes_house*.json carries its pass point; a network only counts when the restaurant's
		// pass really stands there - another stage / layout without its own checked network keeps the free path search
		std::vector<Net> g_nets;
		const Net* NetFor()
		{
			static bool s_loaded = false;
			if (!s_loaded) {
				s_loaded = true;
				std::error_code ec;
				for (auto& de : std::filesystem::directory_iterator("Data/SKSE/Plugins/Delicious/data", ec)) {
					auto fn = de.path().filename().string();
					if (!fn.starts_with("routes_house") || de.path().extension() != ".json") continue;
					try {
						std::ifstream f(de.path());
						auto j = json::parse(f, nullptr, true, true);
						Net n;
						n.stage = j.value("stage", 0);
						float z = j.value("z", 5.0f);
						for (auto& nd : j["nodes"]) {
							n.pt.push_back(RE::NiPoint3{ nd[0].get<float>(), nd[1].get<float>(), z });
							n.kind.push_back(nd[2].get<std::string>());
						}
						n.adj.resize(n.pt.size());
						for (auto& e : j["edges"]) {
							int a2 = e[0].get<int>(), b2 = e[1].get<int>();
							float d = std::hypot(n.pt[a2].x - n.pt[b2].x, n.pt[a2].y - n.pt[b2].y);
							n.adj[a2].push_back({ b2, d });
							n.adj[b2].push_back({ a2, d });
						}
						n.loaded = true;
						logger::info("restaurant: route network {} ({} points)", fn, n.pt.size());
						g_nets.push_back(std::move(n));
					} catch (...) { logger::warn("restaurant: route network {} could not be read", fn); }
				}
			}
			auto& w = World::Get();
			auto pass = w.passes.empty() ? nullptr : RE::TESForm::LookupByID<RE::TESObjectREFR>(*w.passes.begin());
			if (!pass) return nullptr;
			auto pp = pass->GetPosition();
			for (auto& n : g_nets)
				for (std::size_t i = 0; i < n.pt.size(); ++i)
					if (n.kind[i] == "pass" && std::hypot(n.pt[i].x - pp.x, n.pt[i].y - pp.y) < 160.0f) return &n;
			return nullptr;
		}
		int NetNearest(const Net& n, const RE::NiPoint3& p, const char* kind = nullptr, float maxD = 1e9f)
		{
			int best = -1;
			float bd = maxD;
			for (std::size_t i = 0; i < n.pt.size(); ++i) {
				if (kind && n.kind[i] != kind) continue;
				float d = std::hypot(n.pt[i].x - p.x, n.pt[i].y - p.y);
				if (d < bd) bd = d, best = static_cast<int>(i);
			}
			return best;
		}
		// shortest way (Dijkstra; ~550 points). busy: points other walkers use right now cost extra (keeps two lanes apart)
		std::vector<int> NetPath(const Net& n, int from, const std::vector<int>& goals, const std::set<int>& busy, float* len = nullptr)
		{
			std::vector<float> dist(n.pt.size(), 1e30f);
			std::vector<int>   prev(n.pt.size(), -1);
			std::priority_queue<std::pair<float, int>, std::vector<std::pair<float, int>>, std::greater<>> q;
			dist[from] = 0.0f;
			q.push({ 0.0f, from });
			std::set<int> goal(goals.begin(), goals.end());
			int hit = -1;
			while (!q.empty()) {
				auto [d, k] = q.top();
				q.pop();
				if (d > dist[k]) continue;
				if (goal.contains(k)) { hit = k; break; }
				for (auto [m, w] : n.adj[k]) {
					// chair sides / table corners are end points only - nobody walks THROUGH them
					if (m != from && !goal.contains(m) && n.kind[m] != "g" && n.kind[m] != "door" && n.kind[m] != "pass") continue;   // 16.12.: narrow points (n) NOT for guests - the test showed the passage at the counter is too narrow to walk
					// narrow points ('n', only 12 from the navmesh edge) only where no wide way is much shorter
					float c = d + w * ((n.kind[m] == "n" || n.kind[k] == "n") ? 1.8f : 1.0f) + (busy.contains(m) ? 60.0f : 0.0f);
					if (c < dist[m]) dist[m] = c, prev[m] = k, q.push({ c, m });
				}
			}
			std::vector<int> path;
			if (hit < 0) return path;
			if (len) *len = dist[hit];
			for (int k = hit; k >= 0; k = prev[k]) path.push_back(k);
			std::reverse(path.begin(), path.end());
			// thin out: keep a point only where the direction changes (fewer package changes, smoother walk)
			std::vector<int> out;
			for (std::size_t i = 0; i < path.size(); ++i) {
				if (i == 0 || i + 1 == path.size()) { out.push_back(path[i]); continue; }
				auto &a0 = n.pt[path[i - 1]], &a1 = n.pt[path[i]], &a2 = n.pt[path[i + 1]];
				float x1 = a1.x - a0.x, y1 = a1.y - a0.y, x2 = a2.x - a1.x, y2 = a2.y - a1.y;
				if (std::abs(x1 * y2 - y1 * x2) > 1.0f) out.push_back(path[i]);
			}
			return out;
		}
		std::set<int> NetBusy();
		// 16.12.2026 (test: the guests did not start walking): the walk package (vanilla DefaultMoveToCustom01) counts as done within
		// 128 units of its target. Network points closer than that are passed at once - otherwise the package was "done" at the
		// spawn point and the guest stood at the door. The last point (the chair side) is never skipped.
		constexpr float kNetReach = 140.0f;
		// the next point is given BEFORE the package stops (at 128): no stop-and-go at every point (the tick is 1 s)
		constexpr float kNetAdvance = 230.0f;
		std::size_t NetSkip(const std::vector<RE::FormID>& route, std::size_t i, const RE::NiPoint3& ap)
		{
			while (i + 1 < route.size()) {
				auto t = RE::TESForm::LookupByID<RE::TESObjectREFR>(route[i]);
				if (t && std::hypot(ap.x - t->GetPosition().x, ap.y - t->GetPosition().y) >= kNetReach) break;
				++i;
			}
			return i;
		}
		// 16.12.2026 (user: "von dem X-Marker zu dem X-Marker zu dem X-Marker, jetzt setz dich auf den Stuhl"): every walking guest
		// gets his OWN chain of X markers; each marker is linked (no keyword) to the next one. The walk alias runs a patrol package
		// (DIS_GuestPatrol, copy of vanilla DefaultPatrolLinkedRefNoConvo) that walks such a chain in one go - no target changes
		void SetLink(RE::TESObjectREFR* ref, RE::TESObjectREFR* target, RE::BGSKeyword* kw)
		{
			if (!ref) return;
			auto x = ref->extraList.GetByType<RE::ExtraLinkedRef>();
			if (!x) {
				if (!target) return;
				x = RE::BSExtraData::Create<RE::ExtraLinkedRef>();
				if (!x) return;
				std::construct_at(&x->linkedRefs);
				ref->extraList.Add(x);
			}
			for (auto& e : x->linkedRefs)
				if (e.keyword == kw) { e.refr = target; return; }
			if (target) x->linkedRefs.push_back({ kw, target });
		}
		std::vector<RE::FormID> MakeChain(const std::vector<RE::NiPoint3>& pts, RE::TESObjectREFR* anchor, RE::TESObjectREFR* tail)
		{
			std::vector<RE::FormID> out;
			auto xm = RE::TESForm::LookupByID<RE::TESBoundObject>(0x34);
			if (!xm || !anchor) return out;
			RE::TESObjectREFR* prev = nullptr;
			for (auto& p : pts) {
				auto r = anchor->PlaceObjectAtMe(xm, false);
				if (!r) break;
				r->SetPosition(RE::NiPoint3{ p.x, p.y, anchor->GetPosition().z });
				if (prev) SetLink(prev, r.get(), nullptr);
				prev = r.get();
				out.push_back(r->GetFormID());
			}
			if (prev && tail) SetLink(prev, tail, nullptr);
			return out;
		}
		void DeleteRef(RE::FormID id);
		void DropChain(std::vector<RE::FormID>& chain)
		{
			for (auto id : chain) DeleteRef(id);
			chain.clear();
		}
		RE::TESObjectREFR* NetRef(int i, RE::TESObjectREFR* anchor)
		{
			auto net = NetFor();
			if (!net) return nullptr;
			auto& p = net->pt[static_cast<std::size_t>(i)];
			return RE::TESForm::LookupByID<RE::TESObjectREFR>(WayPoint(anchor, p.x, p.y, anchor ? anchor->GetPosition().z : p.z));
		}

		void VisibleErrand(int slot, int kind, Guest& g)
		{
			auto& w = World::Get();
			// 16.12.2026: the tables are cut out of the navmesh now - servers walk to the guest's chair (free, reachable), which is
			// right at the table anyway
			RE::FormID table = g.place.chair ? g.place.chair : g.place.table;
			if (g.place.table)
				if (auto spot = ServeSpot(g.place.table, w.passes.empty() ? 0 : *w.passes.begin())) table = spot;
			RE::FormID via = 0;
			// 15.12.2026 (user): the real plate WITH the food on it, the cup beside it (both on the server's hands, see carry.cpp)
			std::vector<Carry::Part> parts;
			std::string plate, cup;
			for (auto& p : g.plates) {
				auto m = Carry::ModelOf(Kitchen::VesselBase(p.shape, p.mat));
				if (p.shape == "cup") { if (cup.empty()) cup = m; }
				else if (plate.empty()) plate = m;
			}
			// 16.12.2026 (user: "wenn man nur ein Getraenk nachbestellt, dass da nur ein Getraenk draufsteht"): only what this
			// trip really carries - food -> plate with the food, drink -> cup with the drink, both -> both
			std::string food, drink;
			if (auto cat = Data::Get())
				for (auto& it : g.items) {
					if (kind == 1 && it.where == 2) continue;   // already on the table (a re-order brings only the new things)
					auto d = cat->FindDish(it.dish);
					bool c = d && Kitchen::ShapeFor(*d) == "cup";
					(c ? drink : food) = it.dish;
				}
			if (kind == 1) {
				via = w.passes.empty() ? 0 : *w.passes.begin();
				if (!food.empty() || drink.empty()) {
					parts.push_back({ plate.empty() ? Carry::ModelOf(Kitchen::VesselBase("flat", "clay")) : plate, {} });
					if (auto b = food.empty() ? nullptr : Kitchen::FoodBase(food)) parts.push_back({ Carry::ModelOf(b), {} });
				}
				if (!drink.empty()) {
					RE::NiPoint3 at{ 0.0f, parts.empty() ? 0.0f : 19.0f, 0.0f };
					parts.push_back({ cup.empty() ? Carry::ModelOf(Kitchen::VesselBase("cup", "wood")) : cup, at });
					if (auto b = Kitchen::FoodBase(drink)) parts.push_back({ Carry::ModelOf(b), at });
				}
			} else if (kind == 2) {   // clearing: the empty plate / the empty cup that stood on the table
				// 16.12.2026 (user: "in der Kueche haben die ja eigentlich nichts zu suchen"): servers set the used dishes down at the
				// pass (their spot in front of it); the kitchen side takes them to the sink
				via = !w.passes.empty() ? *w.passes.begin() : w.sinks.empty() ? 0 : *w.sinks.begin();
				if (!plate.empty()) parts.push_back({ plate, {} });
				if (!cup.empty()) parts.push_back({ cup, { 0.0f, plate.empty() ? 0.0f : 19.0f, 0.0f } });
				if (parts.empty()) parts.push_back({ Carry::ModelOf(Kitchen::VesselBase("flat", "clay")), {} });
			}
			std::erase_if(parts, [](const Carry::Part& p) { return p.model.empty(); });
			if (kind == 1 && via) {   // the plate waits on the pass until this server picks it up (Staff -> Kitchen::PassPicked)
				std::string dish = food.empty() ? drink : food, shape = food.empty() && !drink.empty() ? "cup" : "flat", mat = "clay";
				for (auto& p : g.plates) if ((p.shape == "cup") == (shape == "cup")) { shape = p.shape; mat = p.mat; break; }
				Kitchen::PassPending(slot, dish, shape, mat);
			}
			static int s_token = 0;
			g.visToken = ++s_token;
			RE::FormID aisle = 0;   // 16.12.2026: the middle aisle at the table's height (fixed way point, see WayPoint)
			if (!w.passes.empty() && FixedRoutes())
				if (auto pass = RE::TESForm::LookupByID<RE::TESObjectREFR>(*w.passes.begin()))
					if (auto t = RE::TESForm::LookupByID<RE::TESObjectREFR>(table))
						aisle = WayPoint(t, t->GetPosition().x, pass->GetPosition().y, t->GetPosition().z);
			Staff::Errand(slot, kind, table, via, parts, g.visToken, aisle);
		}
		bool Dispatch(const Effects& fx, double now, double minutes, std::string what, double& due, Guest* vis = nullptr, int kind = 0)
		{
			g_r.servers.resize(static_cast<std::size_t>(SlotCount(fx)));
			// 14.12.2026 "tablesPerServer": more busy tables than the servers can look after -> every errand takes longer
			{
				std::set<RE::FormID> tables;
				for (auto& g : g_r.guests)
					if (g.seat >= 0 && g.phase != Phase::kLeaving) tables.insert(g.place.table ? g.place.table : g.place.chair);
				double can = (std::max)(1.0, Servers(fx) * Num(fx, "tablesPerServer", 5.0));
				minutes *= (std::max)(1.0, static_cast<double>(tables.size()) / can);
			}
			// 16.12.2026 (user: both servers ran to the same table for the same group, took orders twice and bumped into each other):
			// a table that already has a server keeps her - an order of the same table rides along on her walk, other errands
			// join her queue; only a table nobody looks after goes to the next free server
			if (vis) {
				RE::FormID key = vis->place.table ? vis->place.table : vis->place.chair;
				for (std::size_t k = 0; k < g_r.servers.size(); ++k) {
					auto& sv = g_r.servers[k];
					// her table as long as she is still on an errand for it (real walk state, not the estimated time)
					bool onIt = Staff::ServerCount() > 0 ? (Staff::Busy(static_cast<int>(k)) || (sv.token && !Staff::TokenDone(sv.token))) : sv.until > now;
					if (!key || sv.table != key || !onIt) continue;
					// ride along only while her order walk has NOT reached the table yet (review: a done token = order taken without a visit)
					// 17.12.2026 (user: one trip per table - she takes the order for everyone, brings all plates at once although the
					// tray shows one, clears all plates at once although she visibly carries one; "das spart eine Menge Laufarbeit"):
					// food and clearing of the same table ride along too while her walk has not reached the table
					if (kind == sv.kind && kind >= 0 && kind <= 2 && sv.token && !Staff::TokenDone(sv.token)) {
						vis->visToken = sv.token;
						due = sv.until;
						logger::info("restaurant: {} of guest #{} rides along with server {} (same table)", kind == 0 ? "order" : kind == 1 ? "food" : "clearing", vis->id, k);
						return true;
					}
					// 16.12. late (user: "die stehen vorne an der Theke rum"): only taking the order stays with her - food and clearing
					// go to a server who is free right now instead of waiting in her queue
					if (kind != 0) {
						bool otherFree = false;
						for (std::size_t j = 0; j < g_r.servers.size(); ++j)
							if (j != k && SlotFree(j, now)) otherFree = true;
						if (otherFree) break;
					}
					sv.until += minutes / 60.0;
					sv.what = std::move(what);
					sv.kind = kind;
					due = sv.until;
					VisibleErrand(static_cast<int>(k), kind, *vis);
					sv.token = vis->visToken;
					logger::info("restaurant: errand of guest #{} goes to server {} (she looks after this table)", vis->id, k);
					return true;
				}
			}
			// 17.12.2026 (user: "die beiden Servierkraefte laufen fast immer auf derselben Linie ... dabei ist so viel Platz"): every
			// server has her own half of the room (west / east of the middle of the tables) and is asked first for her tables; the
			// other one only takes it when she is busy - so their ways hardly cross
			std::vector<std::size_t> order;
			for (std::size_t k = 0; k < g_r.servers.size(); ++k) order.push_back(k);
			if (vis && order.size() >= 2)
				if (auto tr = World::Ref(vis->place.table ? vis->place.table : vis->place.chair)) {
					float minX = 1e9f, maxX = -1e9f;
					for (auto& se : World::Seats()) if (auto c = World::Ref(se.chair); c && !c->IsDisabled()) { minX = (std::min)(minX, c->GetPosition().x); maxX = (std::max)(maxX, c->GetPosition().x); }
					float f = maxX > minX ? (tr->GetPosition().x - minX) / (maxX - minX) : 0.0f;
					std::size_t zone = (std::min)(order.size() - 1, static_cast<std::size_t>(std::clamp(f, 0.0f, 0.999f) * static_cast<float>(order.size())));
					std::rotate(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(zone), order.end());
				}
			for (std::size_t k : order) {
				auto& sv = g_r.servers[k];
				// 16.12.2026 (user: two guests sat for 2-3 minutes in front of empty plates while both servers stood idle at the
				// pass): with visible servers "free" means really free - the estimated time (sv.until) ran on long after she was back
				bool free = vis ? SlotFree(k, now) : sv.until <= now;
				if (free) {
					sv.until = now + minutes / 60.0;
					sv.what = std::move(what);
					due = sv.until;
					sv.table = vis ? (vis->place.table ? vis->place.table : vis->place.chair) : 0;
					sv.kind = vis ? kind : -1;
					sv.token = 0;
					if (vis) { VisibleErrand(static_cast<int>(k), kind, *vis); sv.token = vis->visToken; }   // 15.12.2026: a hired server walks it visibly
					return true;
				}
			}
			return false;
		}
		// 16.12.2026 (user: the food suddenly stood on another table while the server was still walking): with a visible
		// server the order / plate / clearing happens when she really reaches the table; the timer only is a late safety net
		bool ServerAtTable(Guest& g, double now)
		{
			if (g.visToken) {
				if (Staff::TokenDone(g.visToken) || now >= g.serverDue + 1.0) { g.visToken = 0; return true; }
				return false;
			}
			return now >= g.serverDue;
		}
		int  TrayCap(const Effects& fx) { return fx.houseStage >= 2 ? g_t.trayBig : g_t.trayStart; }
		int  SeatCap(const Effects& fx) { return static_cast<int>(Num(fx, "seats", 4.0) + Num(fx, "extraSeats", 0.0)); }
		// main card places: house stage (10 at the start) + restaurant skills (14.12.2026)
		int  MenuSlots(const Effects& fx)
		{
			int n = static_cast<int>(Num(fx, "menuSlots", 10.0));
			if (Skills::Rank("welcoming_host") > 0) n += static_cast<int>(Skills::Val("welcoming_host", "menuSlots", 2));
			if (Skills::Rank("full_menu") > 0) n += static_cast<int>(Skills::Val("full_menu", "menuSlots", 3));
			return (std::max)(1, n);
		}
		int CardBonus() { return Skills::Rank("full_menu") > 0 ? static_cast<int>(Skills::Val("full_menu", "cardSlots", 1)) : 0; }
		std::pair<int, int> Hours(const Effects& fx)
		{
			auto it = g_t.hours.find(fx.houseStage);
			return it != g_t.hours.end() ? it->second : std::pair<int, int>{ 10, 20 };
		}
		bool HoursOk(const Effects& fx, double hourOfDay)
		{
			auto [o, c] = Hours(fx);
			return hourOfDay >= o && hourOfDay < c;
		}
		std::string DishName(const Catalog& cat, const std::string& id)
		{
			auto d = cat.FindDish(id);
			return d ? d->name : id;
		}
		std::string ItemsText(const Catalog& cat, const std::vector<Item>& items)
		{
			std::string s;
			for (auto& i : items) s += (s.empty() ? "" : ", ") + DishName(cat, i.dish) + (i.star ? " " + Stars(i.star) : "");
			return s;
		}

		template <class... Args>
		void Ctl(const char* fn, Args... args)
		{
			auto vm = RE::SkyrimVM::GetSingleton();
			if (!vm || !DisAV::VMImpl(vm)) return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
			auto a = RE::MakeFunctionArguments(std::move(args)...);
			DisAV::VMImpl(vm)->DispatchStaticCall("DIS_GuestCtl"sv, fn, a, cb);
		}

		void ScaleRef(RE::TESObjectREFR* r, float s)
		{
			auto vm = RE::SkyrimVM::GetSingleton();
			if (!vm || !DisAV::VMImpl(vm) || !r) return;
			auto policy = DisAV::VMImpl(vm)->GetObjectHandlePolicy();
			if (!policy) return;
			auto h = policy->GetHandleForObject(RE::TESObjectREFR::FORMTYPE, r);
			if (h == policy->EmptyHandle()) return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
			auto args = RE::MakeFunctionArguments(std::move(s));
			DisAV::VMImpl(vm)->DispatchMethodCall(h, "ObjectReference"sv, "SetScale"sv, args, cb);
		}

		RE::TESBoundObject* Gold() { return RE::TESForm::LookupByID<RE::TESBoundObject>(0x0000000F); }

		int CashBoxGold()
		{
			auto box = World::Ref(World::Get().cashBox);
			auto gold = Gold();
			if (!box || !gold) return 0;
			auto counts = box->GetInventoryCounts([gold](RE::TESBoundObject& o) { return &o == gold; });
			auto it = counts.find(gold);
			return it != counts.end() ? it->second : 0;
		}

		void AddGold(int n)
		{
			auto gold = Gold();
			if (!gold || n <= 0) return;
			if (auto box = World::Ref(World::Get().cashBox)) {
				box->AddObjectToContainer(gold, nullptr, n, nullptr);
				logger::info("restaurant: {} gold -> cash box {:08X}", n, box->GetFormID());
			} else if (auto pc = RE::PlayerCharacter::GetSingleton()) {
				pc->AddObjectToContainer(gold, nullptr, n, nullptr);
				logger::info("restaurant: {} gold -> player (no cash box loaded)", n);
			}
		}

		void DeleteRef(RE::FormID id)
		{
			if (auto r = World::Ref(id)) {
				r->Disable();
				r->SetDelete(true);
			}
		}

		// ------------------------------------------------------------------------------------------- design
		const Upgrade* DesignUpgrade(const Catalog& cat, const std::string& slot, const std::string& variant)
		{
			bool styleSlot = slot == "style" || slot == "decor";
			for (auto& id : { "design_" + slot + "_" + variant, std::string(styleSlot ? "design_style_" : "design_wood_") + variant,
					 std::string(styleSlot ? "design_wood_" : "design_style_") + variant })
				if (auto u = cat.FindUpgrade(id)) return u;
			return nullptr;
		}
		bool VariantUnlocked(const Catalog& cat, const State& st, const std::string& slot, const std::string& v)
		{
			auto u = DesignUpgrade(cat, slot, v);
			// 15.12.2026: a free design (no gold, reputation or materials) is unlocked from the start (Normal wood, Rustic style)
			return !u || st.upgrades.contains(u->id) || (u->costGold <= 0 && u->costReputation <= 0.0 && u->materials.empty());
		}
		void EnsureDesignDefaults(const Catalog& cat, const State& st)
		{
			for (auto& [slot, vars] : World::Get().slots) {
				auto it = g_r.design.find(slot);
				if (it != g_r.design.end() && vars.contains(it->second) && VariantUnlocked(cat, st, slot, it->second)) continue;
				std::string pick;
				for (auto pref : { "rustic", "normal", "vanilla" })   // 15.12.2026: vanilla (the free original) wins
					if (vars.contains(pref) && VariantUnlocked(cat, st, slot, pref)) pick = pref;
				if (pick.empty())
					for (auto& v : vars)
						if (VariantUnlocked(cat, st, slot, v)) {
							pick = v;
							break;
						}
				if (pick.empty() && !vars.empty()) pick = *vars.begin();
				g_r.design[slot] = pick;
			}
		}
		double DecorBonus(const Catalog& cat);
		double DecoEffect(const Catalog& cat, const char* key);
		// 23.12.2026 (user): a table place holds a table OR a deco island (island_*); the island has no seats
		bool IsIsland(const std::string& type) { return type.starts_with("island_"); }
		// 14.12.2026 (user): decoration makes guests relaxed - they wait longer before leaving annoyed. Ambience = the decor bonus of
		// furniture, deco pieces and design (0 .. ~0.4) -> up to +100 % patience; skill Cosy Corner +30 %; upgrades "patienceBonus".
		double PatienceMult(const Catalog& cat, const Effects& fx)
		{
			double m = 1.0 + (std::min)(1.0, DecorBonus(cat) * 2.5) + DecoEffect(cat, "patienceBonus");
			if (Skills::Rank("cosy_corner") > 0) m *= Skills::Val("cosy_corner", "patienceMult", 1.3);
			return m * (1.0 + Num(fx, "patienceBonus", 0.0));
		}
		double Patience(const Guest& g) { return g.patience > 0.0 ? g.patience : g_t.patienceMinutes; }

		double DecorBonus(const Catalog& cat)
		{
			double woodSum = 0.0, style = 0.0;
			int    woodN = 0;
			for (auto& [slot, v] : g_r.design) {
				auto u = DesignUpgrade(cat, slot, v);
				double b = u ? JNum(u->effects, "decorBonus", 0.0) : 0.0;
				if (slot == "style" || slot == "decor") style = (std::max)(style, b);
				else {
					woodSum += b;
					++woodN;
				}
			}
			double deco = 0.0;
			std::map<std::string, int> copies;   // 16.12.2026: repeated deco types count less (0.5^(k-1))
			for (auto& [slot, type] : g_r.slotChoice)
				if (IsIsland(type)) continue;   // 23.12.2026: islands work only for the neighbouring tables (IslandEffect)
				else if (auto u = type.empty() ? nullptr : cat.FindUpgrade(type)) deco += JNum(u->effects, "decorBonus", 0.0) * std::pow(0.5, ++copies[type] - 1);
			return (woodN ? woodSum / woodN : 0.0) + style + (std::min)(deco, 0.25);
		}

		// 15.12.2026 deco sets: effects of the chosen deco pieces ("tipBonus", "repBonus", "patienceBonus"); a piece with
		// "season" counts double in its season (seasonal deco), half outside it (with seasons off: always full)
		double DecoEffect(const Catalog& cat, const char* key)
		{
			// 16.12.2026 (DESIGN/57 Abschnitt 4.3): the k-th copy of the same deco type counts 0.5^(k-1), soft cap instead of a hard
			// knee, and a mixed room (deco categories "decoCat") adds a small variety bonus to tips and reputation
			double sum = 0.0;
			std::string now = Seasons::Now();
			std::map<std::string, int> copies;
			std::set<std::string> cats;
			for (auto& [slot, type] : g_r.slotChoice) {
				auto u = type.empty() || IsIsland(type) ? nullptr : cat.FindUpgrade(type);   // 23.12.2026: islands -> IslandEffect
				if (!u) continue;
				int k = ++copies[type];
				auto c = u->effects.find("decoCat");
				cats.insert(c != u->effects.end() && c->is_string() ? c->get<std::string>() : type);
				double v = JNum(u->effects, key, 0.0);
				if (v == 0.0) continue;
				if (auto s = u->effects.find("season"); s != u->effects.end() && s->is_string() && !now.empty())
					v *= s->get<std::string>() == now ? 2.0 : 0.5;
				sum += v * std::pow(0.5, k - 1);
			}
			constexpr double kCap = 0.5;
			double r = kCap * (1.0 - std::exp(-sum / kCap));
			if (std::string_view(key) == "tipBonus" || std::string_view(key) == "repBonus") {
				auto n = static_cast<double>(cats.size());
				r += 0.005 * n + (cats.size() >= 5 ? 0.01 : 0.0);
			}
			return r;
		}

		// 23.12.2026 (user): an island gives its bonus only to the guests at the neighbouring table places (also diagonal), stronger
		// than wall deco. Table place centres come from DeliciousCore.json restaurant.tableSlotCenters ({"t01": [x, y], ...});
		// the guest's place = the centre nearest to his chair.
		std::optional<RE::NiPoint3> SlotCenter(const std::string& slot)
		{
			auto c = g_settings.find("tableSlotCenters");
			if (c == g_settings.end() || !c->is_object()) return std::nullopt;
			for (auto& [k, v] : c->items())
				if (Lower(k) == Lower(slot) && v.is_array() && v.size() >= 2 && v[0].is_number() && v[1].is_number())
					return RE::NiPoint3(v[0].get<float>(), v[1].get<float>(), 0.0f);
			return std::nullopt;
		}
		double IslandEffect(const Catalog& cat, RE::FormID chair, const char* key)
		{
			auto ch = chair ? World::Ref(chair) : nullptr;
			if (!ch) return 0.0;
			auto p = ch->GetPosition();
			auto d2 = [&](const RE::NiPoint3& c) { return std::hypot(p.x - c.x, p.y - c.y); };
			// own place of the guest
			std::string own;
			double best = 1e9;
			for (auto& [slot, si] : World::Get().tableSlots)
				if (auto c = si.deco ? std::nullopt : SlotCenter(slot); c && d2(*c) < best) best = d2(*c), own = slot;
			auto oc = own.empty() ? std::nullopt : SlotCenter(own);
			if (!oc) return 0.0;
			constexpr double kNeighbour = 450.0;   // grid 256 x 330: side and diagonal neighbours, not across the middle aisle (512)
			constexpr double kIslandMult = 2.0;    // stronger than wall deco - it costs a table
			std::string now = Seasons::Now();
			double sum = 0.0;
			for (auto& [slot, type] : g_r.slotChoice) {
				if (!IsIsland(type) || slot == own) continue;
				auto c = SlotCenter(slot);
				if (!c || std::hypot(oc->x - c->x, oc->y - c->y) > kNeighbour) continue;
				auto u = cat.FindUpgrade(type);
				if (!u) continue;
				double v = JNum(u->effects, key, 0.0);
				if (std::string_view(key) == "patienceBonus") v += JNum(u->effects, "decorBonus", 0.0) * 2.5;
				if (v == 0.0) continue;
				if (auto s = u->effects.find("season"); s != u->effects.end() && s->is_string() && !now.empty())
					v *= s->get<std::string>() == now ? 2.0 : 0.5;
				sum += v * kIslandMult;
			}
			return (std::min)(sum, 0.6);
		}

		// ------------------------------------------------------------------------------------------- table slots / deco points
		const Upgrade* FurnishType(const Catalog& cat, const std::string& type) { return cat.FindUpgrade(type); }
		bool FurnishFree(const Catalog& cat, const std::string& type)
		{
			auto u = FurnishType(cat, type);
			return !u || (u->costReputation <= 0.0 && u->costGold <= 0 && u->materials.empty());
		}
		bool SlotOwns(const Catalog& cat, const std::string& slot, const std::string& type)
		{
			return FurnishFree(cat, type) || g_r.slotOwned.contains(slot + ":" + type);
		}
		// free variants are owned from the start; an unlocked slot without a choice takes its first owned variant
		void EnsureSlotDefaults(const Catalog& cat, int houseStage)
		{
			for (auto& [slot, si] : World::Get().tableSlots) {
				auto it = g_r.slotChoice.find(slot);
				// 17.12.2026: a saved choice the slot no longer offers (T05 long table in front of the door) falls back to the default
				if (it != g_r.slotChoice.end() && !it->second.empty() && !si.deco && !si.variants.contains(it->second)) {
					g_r.slotChoice.erase(it);
					it = g_r.slotChoice.end();
				}
				if (it != g_r.slotChoice.end()) continue;
				if (si.stage > houseStage) continue;
				bool done = false;
				for (auto& v : si.variants)
					if (SlotOwns(cat, slot, v)) {
						g_r.slotChoice[slot] = v;
						done = true;
						break;
					}
				// 15.12.2026 (user): a house stage brings its tables (standard design: the small table of every table place);
				// it can be rearranged later. Deco points stay empty until the player chooses something.
				if (!done && !si.deco)
					for (const char* pref : { "table_square", "table_small", "table_bench" })
						if (si.variants.contains(pref)) {
							g_r.slotOwned.insert(slot + ":" + pref);
							g_r.slotChoice[slot] = pref;
							break;
						}
			}
		}

		// ------------------------------------------------------------------------------------------- world sync
		World::Wanted WantedNow(const Effects& fx, const State& st)
		{
			World::Wanted w;
			static std::map<std::string, int> fill;
			if (auto c = Data::Get()) fill = Kitchen::FillPercents(*c, st, fx);
			w.fill = &fill;
			w.houseStage = fx.houseStage;
			w.kitchenStage = 1;
			for (auto& u : st.upgrades)
				if (u.starts_with("kitchen_") && u.size() > 8 && std::isdigit(static_cast<unsigned char>(u[8]))) w.kitchenStage = (std::max)(w.kitchenStage, std::atoi(u.c_str() + 8));
			w.owned = &st.upgrades;
			w.design = &g_r.design;
			w.slotChoice = &g_r.slotChoice;
			return w;
		}

		void SyncWorldNow(const Catalog& cat, State& st)
		{
			// 15.12.2026 crash fix (house-3 test): two switches within a second (floor, then walls) disabled pieces whose 3D was
			// still queued on the loader thread -> havok access violation. A switch shortly after the last one waits for the tick.
			static std::chrono::steady_clock::time_point last{};
			auto now = std::chrono::steady_clock::now();
			if (now - last < std::chrono::milliseconds(3000)) {
				g_syncQueued = true;
				return;
			}
			last = now;
			EnsureDesignDefaults(cat, st);
			auto fx = Rules::ComputeEffects(cat, st);
			EnsureSlotDefaults(cat, fx.houseStage);
			World::Apply(WantedNow(fx, st));
		}

		std::size_t UpgradeSig(const State& st)
		{
			std::size_t h = st.upgrades.size();
			for (auto& u : st.upgrades) h = h * 131 + std::hash<std::string>{}(u);
			return h;
		}

		bool LayoutAffecting(const std::string& id)
		{
			if (id.starts_with("house_") || id.starts_with("kitchen_") || id.starts_with("design_")) return true;
			for (auto& g : World::Get().groups)
				if (g.kind == World::Kind::kItem && g.item == id) return true;
			return false;
		}

		// ------------------------------------------------------------------------------------------- menu / orders
		int StarFor(const State& st, const std::string& dish, const std::string& rule)
		{
			if (rule == "low") {
				for (int s = 1; s <= kStars; ++s)
					if (State::Count(st.dishes, dish, s) > 0) return s;
				return 0;
			}
			if (rule.starts_with("min") && rule.size() == 4) {
				int m = std::clamp(rule[3] - '0', 1, kStars);
				for (int s = m; s <= kStars; ++s)
					if (State::Count(st.dishes, dish, s) > 0) return s;
				return 0;
			}
			for (int s = kStars; s >= 1; --s)
				if (State::Count(st.dishes, dish, s) > 0) return s;
			return 0;
		}

		std::string RuleOf(const std::string& dish)
		{
			for (auto& m : g_r.menu)
				if (m.dish == dish) return m.rule;
			return "high";
		}

		std::string Course(const Dish& d)
		{
			if (d.courseType == "drink" || d.category == "drinks") return "drink";
			if (d.courseType == "dessert" || d.category == "desserts") return "dessert";
			if (d.courseType == "starter") return "starter";
			return "main";
		}

		// 14.12.2026 menu card (user concept): main card 10+ different dishes, starter card and dessert card (5 each) once bought.
		// Without its own card a starter or dessert stands on the main card and counts against its slots.
		int StarterSlots(const Effects& fx) { int n = static_cast<int>(Num(fx, "starterSlots", 0.0)); return n > 0 ? n + CardBonus() : 0; }
		int DessertSlots(const Effects& fx) { int n = static_cast<int>(Num(fx, "dessertSlots", 0.0)); return n > 0 ? n + CardBonus() : 0; }
		bool Courses(const Effects& fx) { return StarterSlots(fx) > 0 || DessertSlots(fx) > 0; }
		std::string CardOf(const Dish& d, const Effects& fx)
		{
			auto c = Course(d);
			if (c == "starter" && StarterSlots(fx) > 0) return "starter";
			if (c == "dessert" && DessertSlots(fx) > 0) return "dessert";
			return "main";
		}
		int CardSlots(const std::string& card, const Effects& fx)
		{
			return card == "starter" ? StarterSlots(fx) : card == "dessert" ? DessertSlots(fx) : MenuSlots(fx);
		}
		MenuEntry* EntryOf(const std::string& dish)
		{
			for (auto& m : g_r.menu)
				if (m.dish == dish) return &m;
			return nullptr;
		}
		bool EntryOpen(const MenuEntry& m) { return m.qty <= 0 || m.sold < m.qty; }
		int  OfferOf(const std::string& dish)
		{
			auto m = EntryOf(dish);
			return m ? std::clamp(m->offer, 0, 50) : 0;
		}
		// counts an order against the portions set for today (and gives them back when the guest leaves unserved)
		void Reserve(Guest& g, int sign)
		{
			if ((sign > 0) == g.reserved) return;
			for (auto& it : g.items)
				if (auto m = EntryOf(it.dish)) m->sold = (std::max)(0, m->sold + sign);
			g.reserved = sign > 0;
		}

		// effective menu: hand-picked entries, or (auto) the sellable dishes with the most portions, up to the card slots
		std::vector<MenuEntry> EffectiveMenu(const Catalog& cat, const State& st, const Effects& fx)
		{
			std::vector<MenuEntry> out;
			std::map<std::string, int> used;
			auto fits = [&](const Dish& d) {
				auto card = CardOf(d, fx);
				if (used[card] >= CardSlots(card, fx)) return false;
				++used[card];
				return true;
			};
			if (!g_r.autoMenu) {
				for (auto& m : g_r.menu)
					if (auto d = cat.FindDish(m.dish); d && fits(*d)) out.push_back(m);
				return out;
			}
			std::vector<std::pair<int, std::string>> have;
			for (auto& [id, row] : st.dishes) {
				auto d = cat.FindDish(id);
				if (!d || !d->sellable) continue;
				int n = State::Total(st.dishes, id);
				if (n > 0) have.emplace_back(n, id);
			}
			std::sort(have.begin(), have.end(), [](auto& a, auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
			for (auto& [n, id] : have)
				if (auto d = cat.FindDish(id); d && fits(*d)) {
					MenuEntry e{ id, RuleOf(id) };
					if (auto m = EntryOf(id)) e = *m;
					out.push_back(e);
				}
			return out;
		}

		int Variety(const Catalog& cat, const std::vector<MenuEntry>& menu)
		{
			std::set<std::string> cats;
			for (auto& m : menu)
				if (auto d = cat.FindDish(m.dish)) cats.insert(d->category);
			return std::clamp(static_cast<int>(cats.size()) - 2, 0, 4);
		}

		// 14.12.2026 concept 3.1/3.2/12C: how many portions of each menu dish can really still be served - finished plates, food on the
		// stove and what the shared pantry can still make. Open orders are served first, then dishes with a portion count on the card
		// (they reserve their share: "6 portions of mash are enough for 4 chicken and 2 fish"), then the rest. A finished plate never
		// reserves raw ingredients again; reserved is not used up (nothing is taken from the real stock here).
		std::map<std::string, int> MenuAvailability(const Catalog& cat, const State& st, const Effects& fx)
		{
			std::map<std::string, int> pantry, ready, avail;
			for (auto& [id, row] : st.stock) pantry[id] = State::Total(st.stock, id);
			std::map<std::string, const Dish*> maker;
			for (auto& [id, d] : cat.dishes)
				if (!d.outputIsDish && !d.outputId.empty()) maker.emplace(d.outputId, &d);
			auto readyOf = [&](const std::string& id) -> int& {
				auto it = ready.find(id);
				if (it == ready.end()) it = ready.emplace(id, State::Total(st.dishes, id) + Kitchen::PlatedCount(id) + Cooking::JobPortions(st, id)).first;
				return it->second;
			};
			auto usable = [&](const Dish& d) { return Rules::RecipeLockReason(cat, st, fx, d, {}).empty(); };
			// one batch from the pantry copy (missing intermediates are made from raw ingredients, one level deep)
			std::function<bool(const Dish&, int)> batch = [&](const Dish& d, int depth) -> bool {
				auto save = pantry;
				for (auto& s : d.slots) {
					if (s.optional) continue;
					int need = s.qty;
					for (auto& o : s.options) {
						int take = (std::min)(need, pantry[o]);
						pantry[o] -= take;
						need -= take;
						if (need <= 0) break;
					}
					for (auto& o : s.options) {
						if (need <= 0 || depth >= 1) break;
						auto m = maker.find(o);
						if (m == maker.end() || !usable(*m->second)) continue;
						while (need > 0 && batch(*m->second, depth + 1)) {
							int got = (std::min)(need, pantry[o]);
							pantry[o] -= got;
							need -= got;
						}
					}
					if (need > 0) {
						pantry = std::move(save);
						return false;
					}
				}
				if (!d.outputIsDish) pantry[d.outputId] += (std::max)(1, d.outputQty);
				return true;
			};
			auto serve = [&](const std::string& id, int want) -> int {
				auto d = cat.FindDish(id);
				if (!d || want <= 0) return 0;
				int got = (std::min)(want, readyOf(id));
				readyOf(id) -= got;
				while (got < want && usable(*d) && batch(*d, 0)) {
					int made = (std::max)(1, d->outputQty);
					readyOf(id) += made;
					int use = (std::min)(want - got, readyOf(id));
					readyOf(id) -= use;
					got += use;
				}
				return got;
			};
			for (auto& g : g_r.guests)
				if (g.phase == Phase::kWaiting && !g.onTray && !g.served && !g.hungry)
					for (auto& it : g.items) serve(it.dish, 1);
			auto menu = EffectiveMenu(cat, st, fx);
			for (int pass = 0; pass < 2; ++pass)
				for (auto& m : menu) {
					if ((m.qty > 0) != (pass == 0)) continue;
					int want = m.qty > 0 ? (std::max)(0, m.qty - m.sold) : 30;
					avail[m.dish] = serve(m.dish, want);
				}
			return avail;
		}

		bool HasOrderable(const Catalog& cat, const State& st, const Effects& fx)
		{
			auto av = MenuAvailability(cat, st, fx);
			for (auto& m : EffectiveMenu(cat, st, fx))
				if (EntryOpen(m) && av[m.dish] > 0) return true;
			return false;
		}

		// course "" = one classic order (main + maybe second main, drink, dessert); "starter" / "main" / "dessert" = one course of a visit
		// 15.12.2026 (user): no opening with an empty menu card - at least one dish on the card that can really be served
		bool MenuHasDish(const Catalog& cat, const State& st, const Effects& fx)
		{
			auto av = MenuAvailability(cat, st, fx);
			const auto& menu = CookHired(st) ? g_r.menu : EffectiveMenu(cat, st, fx);
			for (auto& m : menu)
				if (cat.FindDish(m.dish) && EntryOpen(m) && av[m.dish] > 0) return true;
			return false;
		}

		std::vector<Item> PickOrder(const Catalog& cat, const State& st, const Effects& fx, const GuestType& gt, const std::string& course = {})
		{
			struct Opt
			{
				const Dish* d;
				int         s, offer;
			};
			std::map<std::string, std::vector<Opt>> byCourse;
			std::vector<MenuEntry> menu;
			if (CookHired(st)) {  // cook phase: guests order from the menu board; the cook makes missing portions
				std::map<std::string, int> used;
				for (auto& m : g_r.menu)
					if (auto d = cat.FindDish(m.dish)) {
						auto card = CardOf(*d, fx);
						if (used[card] < CardSlots(card, fx)) ++used[card], menu.push_back(m);
					}
			} else menu = EffectiveMenu(cat, st, fx);
			auto av = MenuAvailability(cat, st, fx);   // 14.12.2026: only portions that can really be served
			for (auto& m : menu) {
				auto d = cat.FindDish(m.dish);
				if (!d || !EntryOpen(m) || av[m.dish] <= 0) continue;  // sold for today / nothing left to make it from
				int s = StarFor(st, m.dish, m.rule);
				if (s <= 0 && CookHired(st)) s = 3;  // weight only; the cook will make it
				if (s <= 0 && !CookHired(st)) s = 2; // solo: the player can still cook it (it is in the shared pantry)
				auto c = Course(*d);
				if (c == "starter" && StarterSlots(fx) <= 0) c = "main";  // without a starter card soups and salads are ordered like mains
				byCourse[c].push_back({ d, s, std::clamp(m.offer, 0, 50) });
			}
			auto pick = [&](const std::vector<Opt>& v, const Dish* not1 = nullptr) -> const Opt* {
				std::vector<double> w;
				std::vector<const Opt*> ref;
				int maxTier = 0;
				for (auto& o : v) maxTier = (std::max)(maxTier, o.d->tier);
				for (auto& o : v) {
					if (o.d == not1) continue;
					double x = 1.0 + 0.25 * (o.s - 1);
					for (auto& p : gt.prefers) {
						if (p == o.d->category) x *= 2.5;
						else if (p.starts_with("tier>=") && o.d->tier >= std::atoi(p.c_str() + 6)) x *= 3.0;
					}
					if (gt.critic && o.d->tier == maxTier) x *= 4.0;
					if (!g_r.special.empty() && o.d->id == g_r.special)  // dish of the day sells more often (user concept)
						x *= Skills::Rank("chefs_recommendation") > 0 ? Skills::Val("chefs_recommendation", "weight", 4.0) : 2.5;
					x *= 1.0 + o.offer / 25.0;                                       // offer: -20 % price -> ordered 1.8x as often
					w.push_back(x);
					ref.push_back(&o);
				}
				if (w.empty()) return nullptr;
				int i = Rng::Weighted(w);
				return i >= 0 ? ref[i] : nullptr;
			};
			// a cheap extra (user concept: with an offer guests sometimes add something cheap)
			auto cheapest = [&](const Dish* not1) -> const Dish* {
				const Dish* best = nullptr;
				double bp = 1e9;
				for (auto* list : { &byCourse["main"], &byCourse["starter"], &byCourse["dessert"], &byCourse["drink"] })
					for (auto& o : *list) {
						double p = cat.DishPrice(*o.d, 3) * (1.0 - o.offer / 100.0);
						if (o.d != not1 && p < bp) bp = p, best = o.d;
					}
				return best;
			};
			std::vector<Item> out;
			auto addDrink = [&](double chance) {
				if (Rng::Chance(chance))
					if (auto d = pick(byCourse["drink"])) out.push_back({ d->d->id, 0 });
			};
			if (course == "starter" || course == "dessert") {
				auto o = pick(byCourse[course]);
				if (!o) return out;
				out.push_back({ o->d->id, 0 });
				addDrink(course == "starter" ? g_t.drinkChance : g_t.drinkChance * 0.5);
				return out;
			}
			auto& mains = byCourse["main"];
			const Opt* main = pick(mains.empty() ? (byCourse["drink"].empty() ? byCourse["dessert"] : byCourse["drink"]) : mains);
			if (!main) return out;
			out.push_back({ main->d->id, 0 });
			if (gt.critic) return out;  // the critic judges exactly one dish
			if (!mains.empty() && Rng::Chance(gt.secondMain))
				if (auto m2 = pick(mains)) out.push_back({ m2->d->id, 0 });
			if (main->offer > 0 && Rng::Chance(Skills::Rank("bargain_hunter") > 0 ? Skills::Val("bargain_hunter", "extraChance", 0.6) : 0.35))
				if (auto c = cheapest(main->d)) out.push_back({ c->id, 0 });
			if (Course(*main->d) != "drink") addDrink(g_t.drinkChance + Num(fx, "staffExtraChance", 0.0));
			if (course.empty() && DessertSlots(fx) <= 0 && Course(*main->d) != "dessert" && Rng::Chance(g_t.dessertChance + Num(fx, "staffExtraChance", 0.0)))
				if (auto d = pick(byCourse["dessert"])) out.push_back({ d->d->id, 0 });
			return out;
		}

		// the courses of one visit: with a starter or dessert card guests eat course by course, the table is cleared in between
		std::vector<std::string> PlanCourses(const Catalog& cat, const State& st, const Effects& fx, const GuestType& gt)
		{
			if (!Courses(fx) || gt.critic) return { "" };
			bool starter = false, dessert = false;
			for (auto& m : EffectiveMenu(cat, st, fx)) {
				auto d = cat.FindDish(m.dish);
				if (!d || !EntryOpen(m) || (StarFor(st, m.dish, m.rule) <= 0 && !CookHired(st))) continue;
				auto c = CardOf(*d, fx);
				starter |= c == "starter";
				dessert |= c == "dessert";
			}
			std::vector<std::string> plan;
			if (starter && Rng::Chance(0.6)) plan.push_back("starter");
			plan.push_back("main");
			if (dessert && Rng::Chance(0.55)) plan.push_back("dessert");
			return plan;
		}

		// the order of the current course; skips a course nothing can be ordered for. Empty = the visit is over.
		std::vector<Item> OrderCourse(const Catalog& cat, const State& st, const Effects& fx, Guest& g)
		{
			if (g.plan.empty()) g.plan = { "" };
			while (g.course < static_cast<int>(g.plan.size())) {
				auto items = PickOrder(cat, st, fx, TypeOf(g.type), g.plan[g.course]);
				if (!items.empty()) return items;
				++g.course;
			}
			return {};
		}

		// 14.12.2026: the portion leaving the stock takes its warm entry with it (or is served cold)
		void MarkTemp(const Catalog& cat, Item& it)
		{
			auto d = cat.FindDish(it.dish);
			it.cold = d && Kitchen::IsHot(*d) && !Kitchen::TakeWarm(it.dish, it.star);
		}

		// takes the portions of one order from the warming pass (all or nothing)
		// 18.12.2026 (user: "keine Ganztischbestellung" - every plate came on its own walk): is the food of a guest on the pass
		// already? (a look only, nothing is taken)
		bool FoodReady(const State& st, const Guest& g)
		{
			for (auto& it : g.items) {
				int s = StarFor(st, it.dish, RuleOf(it.dish));
				if (s <= 0 || State::Count(st.dishes, it.dish, s) <= 0) return false;
			}
			return true;
		}
		// a guest whose food is ready waits a little for table mates who ordered at the same time and whose food is still cooking,
		// so the server brings the whole table in one walk (never longer than 40 % of his patience)
		bool HoldForTable(const State& st, const Guest& g, double now, double waited)
		{
			if (waited > Patience(g) * 0.4) return false;
			RE::FormID key = g.place.table ? g.place.table : g.place.chair;
			if (!key) return false;
			for (auto& m : g_r.guests) {
				if (&m == &g || m.phase != Phase::kWaiting || m.served || m.onTray || m.hungry) continue;
				if ((m.place.table ? m.place.table : m.place.chair) != key) continue;
				if (std::fabs(m.orderedAt - g.orderedAt) * 60.0 > 3.0) continue;
				if (!FoodReady(st, m)) return true;
			}
			return false;
		}
		// 25.12.2026 (tester: serving pass hard to find, drinks unclear): one-time hints per save on the first order / first drink order
		void OrderHints(const Catalog& cat, State& st, const Guest& g)
		{
			if (g.hungry || g.items.empty()) return;
			auto& h = st.flags["orderHints"];
			if (!h.is_object()) h = json::object();
			if (!h.value("pass", false)) {
				h["pass"] = true;
				Game::Notify("Orders are picked up at the Serving Pass - the silver platter by the kitchen. Plate the food at the Plating Table first.");
			}
			if (!h.value("drink", false))
				for (auto& it : g.items)
					if (auto d = cat.FindDish(it.dish); d && Kitchen::ShapeFor(*d) == "cup") {
						h["drink"] = true;
						Game::Notify(std::format("{}: make it {}. Drinks are not plated - they come along when you pick up the order.", d->name, Kitchen::WhereMade(cat, *d)));
						break;
					}
			st.Touch();
		}

		std::string TakeItems(const Catalog& cat, State& st, Guest& g)
		{
			std::vector<std::pair<std::string, int>> taken;
			// 14.12.2026 plating table (user): plated plates first; serving solo needs every dish plated, hired servers plate themselves
			bool                        staff = ServersWorking(Rules::ComputeEffects(cat, st));
			std::vector<Kitchen::Plate> plated;
			std::vector<std::string>    unplated;
			std::vector<std::size_t>    platedIdx;
			for (std::size_t i = 0; i < g.items.size(); ++i) {
				auto& it = g.items[i];
				Kitchen::Plate pl;
				int            ps = 0;
				bool           pc = false;
				if (Kitchen::TakePlated(it.dish, ps, pc, pl)) {
					it.star = ps;
					it.cold = pc;
					plated.push_back(pl);
					platedIdx.push_back(i);
				}
			}
			auto undoPlated = [&] {   // back to the pass, plates back clean (they never reached a guest)
				for (auto i : platedIdx) {
					auto& it = g.items[i];
					State::Add(st.dishes, it.dish, it.star, 1);
					if (!it.cold) Kitchen::ReturnWarm(it.dish, it.star, Game::GameHours());
				}
				Kitchen::ReturnClean(plated);
			};
			for (std::size_t i = 0; i < g.items.size(); ++i) {
				auto& it = g.items[i];
				if (std::find(platedIdx.begin(), platedIdx.end(), i) != platedIdx.end()) continue;
				auto d = cat.FindDish(it.dish);
				if (!staff && d && !Kitchen::ShapeFor(*d).empty() && Kitchen::ShapeFor(*d) != "cup") {   // drinks are poured, not plated
					for (auto& [dd, ts] : taken) State::Add(st.dishes, dd, ts, 1);
					undoPlated();
					for (auto& x : g.items) x.star = 0, x.cold = false;
					return std::format("Plate the {} at the plating table first (plate, then dish).", DishName(cat, it.dish));
				}
				unplated.push_back(it.dish);
				int s = StarFor(st, it.dish, RuleOf(it.dish));
				if (s <= 0 || !State::Remove(st.dishes, it.dish, s, 1)) {
					for (auto& [dd, ts] : taken) State::Add(st.dishes, dd, ts, 1);
					undoPlated();
					for (auto& x : g.items) x.star = 0, x.cold = false;
					if (d && Kitchen::ShapeFor(*d) == "cup")   // 25.12.2026: say where the drink is made
						return std::format("{} is not ready - make it {} first. Drinks are poured when you pick up the order here.", d->name, Kitchen::WhereMade(cat, *d));
					return d ? std::format("{} is not ready - cook it {} first.", d->name, Kitchen::WhereMade(cat, *d)) : std::format("{} is sold out.", DishName(cat, it.dish));
				}
				it.star = s;
				taken.emplace_back(it.dish, s);
				MarkTemp(cat, it);
			}
			// 14.12.2026 kitchen concept 9: no clean plate, no serving (plated dishes bring their own plate)
			std::string why;
			Kitchen::ReturnClean(g.plates);
			std::vector<Kitchen::Plate> fresh;
			if (!Kitchen::TakePlates(cat, unplated, fresh, why)) {
				for (auto& [dd, ts] : taken) State::Add(st.dishes, dd, ts, 1);
				for (std::size_t i = 0; i < g.items.size(); ++i) {
					auto& x = g.items[i];
					if (std::find(platedIdx.begin(), platedIdx.end(), i) == platedIdx.end() && !x.cold && x.star > 0) Kitchen::ReturnWarm(x.dish, x.star, Game::GameHours());
				}
				undoPlated();
				for (auto& x : g.items) x.star = 0, x.cold = false;
				return why;
			}
			g.plates = plated;
			g.plates.insert(g.plates.end(), fresh.begin(), fresh.end());
			State::Prune(st.dishes);
			st.Touch();
			return {};
		}

		void RefundItems(State& st, Guest& g)
		{
			if (!g.onTray || g.served) return;
			for (auto& it : g.items)
				if (it.star > 0 && it.where != 2) {
					State::Add(st.dishes, it.dish, it.star, 1);
					if (!it.cold) Kitchen::ReturnWarm(it.dish, it.star, Game::GameHours());
				}
			for (auto& it : g.items) it.star = 0, it.cold = false, it.where = 0;
			Kitchen::ReturnClean(g.plates);
			g.onTray = false;
			st.Touch();
		}

		// ------------------------------------------------------------------------------------------- NPC cook (cook phase)
		// The hired cook never levels: cooking level = player level + cookLevelOffset; only recipes the player knows, at built
		// stations; uses up to 3-star ingredients first (protects the best ones), one portion per call, no XP, no clock change.
		bool NpcCook(const Catalog& cat, State& st, const Effects& fx, const std::string& dishId, std::string& why)
		{
			auto d = cat.FindDish(dishId);
			if (!d || !d->outputIsDish) return why = "unknown dish", false;
			int lvl = st.Level(Skill::kCooking) + static_cast<int>(Num(fx, "cookLevelOffset", -5.0));
			if (!Rules::RecipeKnown(st, *d)) return why = "recipe unknown", false;
			if (!fx.stations.contains(d->station)) return why = "station missing", false;
			if (lvl < d->minLevel) return why = "too hard for the cook", false;
			struct Use { std::string item; int star; int n; };
			std::vector<Use> uses;
			double wsum = 0.0, isum = 0.0;
			int best = 1;
			auto have = [&](const std::string& item, int s) {
				int used = 0;
				for (auto& u : uses)
					if (u.item == item && u.star == s) used += u.n;
				return State::Count(st.stock, item, s) - used;
			};
			for (auto& sl : d->slots) {
				bool done = false;
				for (int pass = 0; pass < 2 && !done; ++pass) {  // pass 0: stars 1-3, pass 1: any
					for (auto& opt : sl.options) {
						int total = 0;
						for (int s = 1; s <= (pass ? kStars : 3); ++s) total += (std::max)(0, have(opt, s));
						if (total < sl.qty) continue;
						int need = sl.qty;
						for (int s = 1; s <= (pass ? kStars : 3) && need > 0; ++s) {
							int take = (std::min)(need, (std::max)(0, have(opt, s)));
							if (take <= 0) continue;
							uses.push_back({ opt, s, take });
							wsum += sl.weight * take;
							isum += sl.weight * take * s;
							best = (std::max)(best, s);
							need -= take;
						}
						done = true;
						break;
					}
				}
				if (!done && !sl.optional) return why = std::format("no {}", cat.ItemName(sl.options.empty() ? "" : sl.options.front())), false;
			}
			for (auto& u : uses) State::Remove(st.stock, u.item, u.star, u.n);
			State::Prune(st.stock);
			double mu = (wsum > 0 ? isum / wsum : 1.0) + 0.06 * (lvl - d->minLevel) - 0.12 * (d->difficulty - 1) + fx.kitchenQualityBonus;
			int star = Rng::RollStar(mu, 0.55, (std::min)(kStars, best + 1));
			State::Add(st.dishes, d->id, star, 1);
			st.Touch();
			logger::info("restaurant: cook made {} {}* (level {}, mu {:.2f})", d->id, star, lvl, mu);
			return true;
		}

		// cook phase: missing portions of an order are cooked from the restaurant stores first
		void CookMissing(const Catalog& cat, State& st, const Effects& fx, Guest& g)
		{
			if (!CookHired(st) || g_r.strike) return;
			for (auto& it : g.items)
				if (StarFor(st, it.dish, RuleOf(it.dish)) <= 0) {
					std::string why;
					if (!NpcCook(cat, st, fx, it.dish, why)) logger::info("restaurant: cook cannot make {} ({})", it.dish, why);
				}
		}

		// ------------------------------------------------------------------------------------------- guests
		void ReleaseGroup(const Catalog& cat, State& st, const Effects& fx, int group, double now, const char* by);
		RE::FormID g_spawnTable = 0;   // 14.12.2026: while a group is seated, only this table
		int        g_spawnGroup = 0;
		std::vector<const World::Seat*> FreeSeats(const Effects& fx, int* room = nullptr);
		std::optional<World::Seat> FreeSeat(const Effects& fx)
		{
			int room = 0;
			auto free = FreeSeats(fx, &room);
			if (g_spawnTable) std::erase_if(free, [](auto* s) { return s->table != g_spawnTable; });
			if (free.empty() || room <= 0) return std::nullopt;
			return *free[Rng::Range(0, static_cast<int>(free.size()) - 1)];
		}
		// the table with the most free seats (for a group); 0 = none known
		RE::FormID GroupTable(const Effects& fx, int want, int& got)
		{
			int room = 0;
			std::map<RE::FormID, int> n;
			for (auto* s : FreeSeats(fx, &room))
				if (s->table) ++n[s->table];
			RE::FormID best = 0;
			got = 0;
			std::vector<RE::FormID> fit;
			for (auto& [t, k] : n) {
				if (k >= want) fit.push_back(t);
				if (k > got) got = k, best = t;
			}
			if (!fit.empty()) {
				got = want;
				best = fit[Rng::Range(0, static_cast<int>(fit.size()) - 1)];
			}
			got = (std::min)(got, room);
			return best;
		}
		std::vector<const World::Seat*> FreeSeats(const Effects& fx, int* room)
		{
			int occupied = 0;
			// 17.12.2026 (test, house 1 with benches: guests #2 and #5 both got bench marker 5): a bench is ONE chair with several
			// sit markers and a guest gets a random free marker - so mark the exact (chair, marker) as taken, not a count per chair
			std::set<std::pair<RE::FormID, int>> used;
			for (auto& g : g_r.guests)
				if (g.phase != Phase::kLeaving && g.seat >= 0) {
					used.insert({ g.place.chair, static_cast<int>(g.place.marker) });
					++occupied;
				}
			if (room) *room = g_t.seatCapFromData ? SeatCap(fx) - occupied : 999;
			if (g_t.seatCapFromData && occupied >= SeatCap(fx)) return {};
			bool staff = ServersWorking(fx);
			std::vector<const World::Seat*> free;
			for (auto& s : World::Seats()) {
				if (used.contains({ s.chair, static_cast<int>(s.marker) }) || (s.staffOnly && !staff)) continue;
				auto r = World::Ref(s.chair);
				if (!r || r->IsDisabled()) continue;
				free.push_back(&s);
			}
			return free;
		}

		int FreeSitSlot()
		{
			std::set<int> used;
			for (auto& g : g_r.guests)
				if (g.sitSlot >= 0) used.insert(g.sitSlot);
			for (int i = 0; i < kSitSlots; ++i)
				if (!used.contains(i)) return i;
			return -1;
		}
		int FreeLeaveSlot()
		{
			std::set<int> used;
			for (auto& g : g_r.guests)
				if (g.leaveSlot >= 0) used.insert(g.leaveSlot);
			for (int i = 0; i < kLeaveSlots; ++i)
				if (!used.contains(i)) return i;
			return -1;
		}

		std::string PickType(const Catalog& cat, const State& st, double now)
		{
			int rank = Rules::RenownRank(cat, st);
			if (rank >= g_t.criticMinRank && now >= g_r.nextCriticAt) {
				g_r.nextCriticAt = now + 24.0 * g_t.criticEveryDays;
				return "critic";
			}
			std::vector<double> w;
			for (auto& t : g_t.types) w.push_back(rank >= t.minRank ? t.share : 0.0);
			int i = Rng::Weighted(w);
			return i >= 0 ? g_t.types[i].id : "traveller";
		}

		RE::TESNPC* NpcFor(const std::string& type)
		{
			auto it = g_t.npcs.find(type);
			if (it == g_t.npcs.end() || it->second.empty()) it = g_t.npcs.find("traveller");
			if (it == g_t.npcs.end() || it->second.empty()) return nullptr;
			auto& v = it->second;
			for (int tries = 0; tries < 4; ++tries)
				if (auto n = RE::TESForm::LookupByID<RE::TESNPC>(v[Rng::Range(0, static_cast<int>(v.size()) - 1)])) return n;
			return nullptr;
		}

		std::set<int> NetBusy()
		{
			std::set<int> b;
			for (auto& o : g_r.guests)
				if (o.netWalk)
					for (std::size_t k = o.routeI; k < o.netIdx.size(); ++k) b.insert(o.netIdx[k]);
			return b;
		}

		bool Spawn(const Catalog& cat, State& st, const Effects& fx, double now, std::string& why)
		{
			auto& w = World::Get();
			if (static_cast<int>(g_r.guests.size()) >= g_t.maxGuests) return why = "too many guests", false;
			auto seat = FreeSeat(fx);
			if (!seat) return why = "no free seat", false;
			int slot = FreeSitSlot();
			if (slot < 0) return why = "no free guest slot", false;
			auto entry = World::Ref(w.entry);
			auto chair = World::Ref(seat->chair);
			if (!entry || !chair) return why = "entry marker or chair not loaded", false;
			std::string type = PickType(cat, st, now);
			auto npc = NpcFor(type == "critic" ? "noble" : TypeOf(type).npc);
			if (!npc) return why = "guest NPC base not found", false;
			auto placed = entry->PlaceObjectAtMe(npc, false);
			auto actor = placed ? placed->As<RE::Actor>() : nullptr;
			if (!actor) return why = "could not place the guest", false;
			actor->SetDisplayName(TypeOf(type).name.c_str(), true);
			Guest g;
			g.id = g_r.nextGuest++;
			g.ref = actor->GetFormID();
			g.type = type;
			g.seat = 1;
			g.place = *seat;
			g.group = g_spawnGroup;
			g.patience = g_t.patienceMinutes * TypeOf(type).patienceMult * (0.6 + 0.8 * Rng::Uniform()) * PatienceMult(cat, fx) *
			             (1.0 + IslandEffect(cat, seat->chair, "patienceBonus"));   // 23.12.2026 island next to his table
			g.sitSlot = slot;
			g.approachPending = ApproachSpot(seat->chair, seat->table) != 0;
			g.spawnPos = actor->GetPosition();
			// 17.12.: rank 5 in EE_StaffFaction marks a restaurant guest for OAR (SoupEating) - staff use ranks 0/1
			if (auto fe = EspIndex::Lookup("EE_StaffFaction"); fe && fe->As<RE::TESFaction>()) actor->AddToFaction(fe->As<RE::TESFaction>(), 5);
			// 17.12.2026 (test: a group of three started at the same moment into the same aisle, one kept dodging the others,
			// lost his chair and was moved): a group walks in single file, one second apart - single guests walk at once
			if (g.group)
				for (auto& o : g_r.guests)
					if (o.group == g.group && o.approachPending) g.walkAt = (std::max)(g.walkAt, o.walkAt - o.ticks + 1);
			// 16.12.2026 (top-down test picture: three guests of a group bunched up in the narrow spot between the door, a post and
			// the chair in front of it and did not move): each guest still waiting at the door delays the next one by 3 s
			// (16.12. late: middle aisle free -> 1 s is enough; the waiting guest is held standing, see Hold)
			// 16.12. late (user): no stagger any more - the narrow spot at the door is gone, every guest knows his chair and walks at once
			g_r.guests.push_back(g);
			// 16.12.2026: NO walk alias before the walk starts - tried twice: a guest held at the door in the walk alias never
			// started walking afterwards (not even with a package restart). Sitting down at the door is handled: his place follows.
			// 16.12. late (user): no Hold any more - Hold/release could arrive in the wrong order and froze guest 5; the walk starts on the first tick instead
			if (!g.approachPending)
				Ctl("Seat", static_cast<RE::Actor*>(actor), static_cast<RE::TESObjectREFR*>(chair), static_cast<RE::TESObjectREFR*>(World::Ref(w.exit)), static_cast<std::int32_t>(slot));
			logger::info("restaurant: guest #{} ({}) arrives -> {} (chair {:08X}/{}), alias Sit{:02}", g.id, type, seat->label, seat->chair, seat->marker, slot);
			return true;
		}

		// plate (+ a vanilla dish of the category) on the explicit plate marker, else on the nearest table in front of the chair
		void PlaceProps(const Catalog& cat, Guest& g, bool onlyHand = false)
		{
			auto chair = World::Ref(g.place.chair);
			auto marker = World::Ref(g.place.plate);
			auto table = World::Ref(g.place.table);
			if (!chair || (!marker && !table)) return;
			RE::NiPoint3 pos;
			if (marker) pos = marker->GetPosition();
			else {
				// nearest point of the table/counter top (rotated bounds) to the chair, pulled 14 units inward:
				// lands right in front of the guest at tables AND at a long bar counter
				auto c = chair->GetPosition(), t = table->GetPosition();
				// 18.12.2026 (user: at the long tables the plates stood in the middle of the table, not in front of the people): a bench is
				// ONE chair with several sit markers - take the guest's own marker (n-th enabled marker of the furniture, FRN offset) instead
				// of the bench centre, so the plate lands in front of him (3 places per side)
				bool fromMarker = false;
				// 18.12. (test pictures): the game picks the free sit marker itself - our marker number is not always the one he sits
				// on. Where the guest really sits (near his chair) is the best point; the marker is only the fallback
				auto guestRef = RE::TESForm::LookupByID<RE::Actor>(g.ref);
				if (guestRef && guestRef->Is3DLoaded() && guestRef->GetPosition().GetDistance(c) < 160.0f) {
					auto gp = guestRef->GetPosition();
					c.x = gp.x, c.y = gp.y;
					fromMarker = true;
					logger::info("restaurant: plate spot of guest #{} from where he sits", g.id);
				} else if (auto root = chair->Get3D()) {
					if (auto frn = root->GetExtraData<RE::BSFurnitureMarkerNode>("FRN"); frn && !frn->markers.empty()) {
						auto fb  = chair->GetBaseObject() ? chair->GetBaseObject()->As<RE::TESFurniture>() : nullptr;
						int  want = static_cast<int>(g.place.marker), k = -1, bit = -1;
						if (fb)
							for (int i = 0; i < 24; ++i)
								if (fb->furnFlags.underlying() & (1u << i))
									if (++k == want) { bit = i; break; }
						if (bit < 0 || bit >= static_cast<int>(frn->markers.size())) bit = want;
						if (bit >= 0 && bit < static_cast<int>(frn->markers.size())) {
							const RE::NiPoint3 o = frn->markers[bit].offset;
							float ra = chair->GetAngleZ(), rs = chair->GetScale();
							c.x += (o.x * std::cos(ra) + o.y * std::sin(ra)) * rs;
							c.y += (-o.x * std::sin(ra) + o.y * std::cos(ra)) * rs;
							fromMarker = true;
							logger::info("restaurant: plate spot of guest #{} from sit marker {}", g.id, bit);
						}
					}
				}
				float a = table->GetAngleZ(), sc = table->GetScale();
				float ca = std::cos(a), sa = std::sin(a);
				float dx = c.x - t.x, dy = c.y - t.y;
				float lx = dx * ca - dy * sa, ly = dx * sa + dy * ca;
				auto mn = table->GetBoundMin(), mx = table->GetBoundMax();
				float x0 = mn.x * sc + 14.0f, x1 = mx.x * sc - 14.0f, y0 = mn.y * sc + 14.0f, y1 = mx.y * sc - 14.0f;
				if (x0 > x1) x0 = x1 = (mn.x + mx.x) * 0.5f * sc;
				if (y0 > y1) y0 = y1 = (mn.y + mx.y) * 0.5f * sc;
				// 18.12. (test pictures): "CommonTableTwoBenches" is table AND benches in one furniture - the guest's sit point lies
				// INSIDE its bounds (on the bench), so clamping does not move it. Pull it 34 units across the table towards the middle
				// line (across = the shorter side of the bounds); the position along the table stays the guest's own
				if (fromMarker && g.place.chair == g.place.table) {   // table and benches are one furniture: no inside test, always pull across
					float cx = (mn.x + mx.x) * 0.5f * sc, cy = (mn.y + mx.y) * 0.5f * sc;
					// across = the axis on which the sit markers lie far out (both benches), measured from the furniture's own markers -
					// the bounds are no guide (test 18.12.: bounds x +-106 / y +-153, the guests sat at y +-82). Bench seat ~82 out,
					// 18.12. (user: on one bench side the food lay almost on the guests): a FIXED 30 units from the middle line on the guest's
					// side - pulling a fixed amount in left it on the edge where the guests sit further out (both sides now look the same) puts the plate on the top in front of the guest (measured in the top-down test picture)
					float sx = 0.0f, sy = 0.0f;
					if (auto root2 = chair->Get3D())
						if (auto frn2 = root2->GetExtraData<RE::BSFurnitureMarkerNode>("FRN"))
							for (auto& mk : frn2->markers) sx += std::fabs(mk.offset.x), sy += std::fabs(mk.offset.y);
					if (sx > sy) lx = cx + (lx < cx ? -1.0f : 1.0f) * 30.0f;
					else ly = cy + (ly < cy ? -1.0f : 1.0f) * 30.0f;
				}
				if (fromMarker) logger::info("restaurant: plate spot local {:.0f} {:.0f} in bounds x {:.0f}..{:.0f} y {:.0f}..{:.0f} (one piece {})", lx, ly, mn.x * sc, mx.x * sc, mn.y * sc, mx.y * sc, g.place.chair == g.place.table);
				float px = std::clamp(lx, x0, x1), py = std::clamp(ly, y0, y1);
				float top = mx.z * sc;
				pos = { t.x + px * ca + py * sa, t.y - px * sa + py * ca, t.z + (top > 20.0f && top < 150.0f ? top : 78.0f) + 0.5f };
			}
			// 16.12. late (user screenshot: the bowl floats above the table): the bound top is the RIM of tables with a raised
			// border, not the surface - a ray straight down finds the real surface (only ever lowers, a hand above is ignored)
			if (auto tes = RE::TES::GetSingleton()) {
				const float     k = RE::bhkWorld::GetWorldScale();
				RE::bhkPickData pick;
				pick.rayInput.from = RE::hkVector4(pos.x * k, pos.y * k, (pos.z + 3.0f) * k, 0.0f);
				// 18.12. (user: on the long tables the food floats at head height): the bound top of "CommonTableTwoBenches" is far
				// above the table top - the old 30-unit ray never reached the surface. Now the ray goes down to 20 above the table's
				// floor point, so the first hit is the real table top wherever the bound top lies
				const float rayLen = (std::max)(33.0f, pos.z + 3.0f - (table->GetPosition().z + 20.0f));
				pick.rayInput.to = RE::hkVector4(pos.x * k, pos.y * k, (pos.z + 3.0f - rayLen) * k, 0.0f);
				DisAV::SetFilter(pick.rayInput.filterInfo, static_cast<std::uint32_t>(RE::COL_LAYER::kLOS));
				tes->Pick(pick);
				if (!pick.rayOutput.HasHit()) logger::info("restaurant: plate spot - no surface below ({:.1f}, ray {:.0f})", pos.z - table->GetPosition().z, rayLen);
				if (pick.rayOutput.HasHit()) {
					float hz = pos.z + 3.0f - rayLen * std::clamp(pick.rayOutput.hitFraction, 0.0f, 1.0f);
					if (hz < pos.z - 0.6f) {
						logger::info("restaurant: plate spot lowered onto the real surface ({:.1f} -> {:.1f})", pos.z, hz + 0.2f);
						pos.z = hz + 0.2f;
					}
				}
			}
			auto place = [&](RE::FormID id, float dz) {
				auto base = RE::TESForm::LookupByID<RE::TESBoundObject>(id);
				if (!base) return;
				auto r = chair->PlaceObjectAtMe(base, false);
				if (!r) return;
				r->SetPosition({ pos.x, pos.y, pos.z + dz });
				g.props.push_back(r->GetFormID());
			};
			// statics only (closed economy: nothing on the table can be picked up, eaten or sold)
			auto& w = World::Get();
			// 14.12.2026 (user): the real dish on the real plate of the set, cups to the right, further plates of a big order to the left.
			// Only what is not on the table yet is placed: the player brings one plate + one cup per trip (onlyHand), servers all at once.
			auto at = [&](RE::TESBoundObject* base, const RE::NiPoint3& p) {
				if (!base) return;
				if (auto r = chair->PlaceObjectAtMe(base, false)) {
					r->SetPosition(p);
					g.props.push_back(r->GetFormID());
				}
			};
			auto plateOf = [&](const std::string& shape, int nth) {
				int k = 0;
				for (auto& p : g.plates)
					if (p.shape == shape && k++ == nth) return p.mat;
				for (auto& p : g.plates)
					if (p.shape == shape) return p.mat;
				return std::string{};
			};
			bool real = false;
			for (auto& it : g.items) real |= Kitchen::FoodBase(it.dish) != nullptr;
			if (!real) {   // plugin without the food statics: the old generic plate + category food once
				if (g.props.empty()) {
					if (w.servedPlate) place(w.servedPlate, 0.0f);
					if (!g.items.empty())
						if (auto d = cat.FindDish(g.items.front().dish)) {
							auto it = w.servedFood.find(d->category);
							if (it != w.servedFood.end()) place(it->second, 1.5f);
						}
				}
				for (auto& it : g.items)
					if (!onlyHand || it.where == 1) it.where = 2;
				return;
			}
			auto c = chair->GetPosition();
			float dx = pos.x - c.x, dy = pos.y - c.y, len = std::sqrt(dx * dx + dy * dy);
			float sx = len > 1.0f ? dy / len : 1.0f, sy = len > 1.0f ? -dx / len : 0.0f;   // to the guest's right
			int foods = 0, cups = 0;
			for (auto& it : g.items)
				if (it.where == 2)
					if (auto d = cat.FindDish(it.dish)) ++(Kitchen::ShapeFor(*d) == "cup" ? cups : foods);
			for (auto& it : g.items) {
				if (it.where == 2 || (onlyHand && it.where != 1)) continue;
				auto d = cat.FindDish(it.dish);
				auto sh = d ? Kitchen::ShapeFor(*d) : std::string("flat");
				if (sh.empty()) sh = "flat";
				bool cup = sh == "cup";
				float off = cup ? 19.0f + 11.0f * static_cast<float>(cups) : -30.0f * static_cast<float>(foods);
				// 16.12. late (user: the plates seem to float): the flat plate stands on a foot ring (z 0) and its rim is 0.6..1.3
				// higher - sunk by 0.6 the rim lies on the surface and no air shows (the ring disappears in the wood)
				RE::NiPoint3 p{ pos.x + sx * off, pos.y + sy * off, pos.z - (sh == "flat" ? 0.6f : 0.0f) };
				at(Kitchen::VesselBase(sh, plateOf(sh, cup ? cups : foods)), p);
				at(Kitchen::FoodBase(it.dish), p);
				++(cup ? cups : foods);
				it.where = 2;
			}
		}

		// 14.12.2026 (user): the player carries one plate + one cup per trip; a big order means walking several times
		std::vector<Item> ItemsAt(const Guest& g, int where)
		{
			std::vector<Item> v;
			for (auto& it : g.items)
				if (it.where == where) v.push_back(it);
			return v;
		}
		int HandNext(const Catalog& cat, Guest& g)
		{
			bool food = false, cup = false;
			int  n = 0;
			for (auto& it : g.items) {
				if (it.where != 0) continue;
				auto d = cat.FindDish(it.dish);
				bool c = d && Kitchen::ShapeFor(*d) == "cup";
				if (c ? cup : food) continue;
				(c ? cup : food) = true;
				it.where = 1;
				++n;
			}
			return n;
		}
		std::string CarryMsg(const Catalog& cat, const Guest& g)
		{
			auto rest = ItemsAt(g, 0).size();
			return std::format("You carry {} - bring it to {}.{}", ItemsText(cat, ItemsAt(g, 1)), g.place.label,
				rest ? std::format(" {} more waiting at the pass.", rest) : std::string{});
		}

		void Deliver(const Catalog& cat, State& st, Guest& g, double now, const char* by)
		{
			g.served = true;
			g.onTray = false;
			g.servedAt = now;
			g.eatStep = 0;
			Story::Emit("EV_SERVED", { { "by", by }, { "table", g.place.label } });   // 14.12.2026 restaurant tutorial
			g.phase = Phase::kEating;
			g.ticks = 0;
			// visible eating time per dish category (guests.json -> eatMinutes): longest dish + 25 % per further dish
			double mins = 0.0;
			for (auto& it : g.items) {
				auto d = cat.FindDish(it.dish);
				auto e = d ? g_t.eatByCat.find(d->category) : g_t.eatByCat.end();
				if (e == g_t.eatByCat.end()) e = g_t.eatByCat.find("default");
				auto [lo, hi] = e != g_t.eatByCat.end() ? e->second : std::pair<double, double>{ g_t.eatMin, g_t.eatMax };
				mins = (std::max)(mins, lo + Rng::Uniform() * (hi - lo));
			}
			if (mins <= 0.0) mins = g_t.eatMin + Rng::Uniform() * (g_t.eatMax - g_t.eatMin);
			mins *= 1.0 + 0.25 * (std::max)(0, static_cast<int>(g.items.size()) - 1);
			g.eatUntil = now + mins / 60.0;
			PlaceProps(cat, g);
			Log(std::format("{} served {} to the {}.", by, ItemsText(cat, g.items), TypeOf(g.type).name));
			(void)st;
		}

		// 14.12.2026 open point "Bestell-Signal": a small bubble over the seated guest, turned to the player.
		// 1 = waiting for the food (dots), 2 = the table wants clearing (plates). Only while the player is in the restaurant.
		void DropIcon(Guest& g)
		{
			if (g.icon) DeleteRef(g.icon);
			g.icon = 0;
			g.iconKind = 0;
		}
		[[maybe_unused]] void SyncIcon(Guest& g, bool inside)
		{
			int kind = 0;
			if (inside && g.seat >= 0) {
				if (g.phase == Phase::kWaiting && !g.served) kind = 1;
				else if (g.phase == Phase::kCourseDone && !g.groupHold && !g.groupDone) kind = 2;
			}
			if (kind != g.iconKind) {
				DropIcon(g);
				if (!kind) return;
				auto base = EspIndex::Lookup(kind == 1 ? "EE_GuestIcon01" : "EE_GuestIcon02");
				auto a = ActorOf(g);
				auto bo = base ? base->As<RE::TESBoundObject>() : nullptr;
				if (!bo || !a) return;
				if (auto r = a->PlaceObjectAtMe(bo, false)) {
					g.icon = r->GetFormID();
					g.iconKind = kind;
				}
			}
			if (!g.icon) return;
			auto r = World::Ref(g.icon);
			auto a = ActorOf(g);
			auto pl = RE::PlayerCharacter::GetSingleton();
			if (!r || !a || !pl) return;
			auto p = a->GetPosition(), q = pl->GetPosition();
			float bob = 1.5f * std::sin(static_cast<float>(g.id) + static_cast<float>(Game::GameHours()) * 240.0f);
			r->SetPosition(RE::NiPoint3{ p.x, p.y, p.z + 112.0f + bob });
			r->SetAngle(RE::NiPoint3{ 0.0f, 0.0f, std::atan2(q.x - p.x, q.y - p.y) + 3.14159265f });   // front (-Y) towards the player
		}

		void Leave(State& st, Guest& g, const std::string& why)
		{
			RefundItems(st, g);
			if (!g.served) Reserve(g, -1);
			else Kitchen::ToDirty(g.plates);
			if (g.phase == Phase::kLeaving) return;
			DropIcon(g);
			for (auto id : g.props) DeleteRef(id);  // plate and dish go with the guest
			g.props.clear();
			g.phase = Phase::kLeaving;
			g.ticks = 0;
			g.seat = -1;
			auto a = ActorOf(g);
			// 16.12.2026 (user: getting up lands them in the table; review: the move came BEFORE the alias change, the sit package
			// sat him down again and he then stood up forwards into the table). Now ONE Papyrus call in a fixed order: target of
			// the way out, walk alias on, sit alias off, only then out of the chair to the free side spot (the stand-up animation
			// steps forward = into the table, so a seated guest is set beside the chair instead)
			int slot = FreeLeaveSlot();
			if (a && slot >= 0) {
				g.leaveSlot = slot;
				g.route.clear();
				g.netIdx.clear();
				g.routeI = 0;
				g.netWalk = false;
				bool seated = a->AsActorState()->GetSitSleepState() != RE::SIT_SLEEP_STATE::kNormal;
				auto spot = seated ? RE::TESForm::LookupByID<RE::TESObjectREFR>(ApproachSpot(g.place.chair, g.place.table)) : nullptr;
				auto from3 = spot ? spot->GetPosition() : a->GetPosition();
				if (auto net = FixedRoutes() ? NetFor() : nullptr) {
					int from = NetNearest(*net, from3, "seat", 70.0f);
					if (from < 0) from = NetNearest(*net, from3, "g", 150.0f);
					std::vector<int> goals;
					for (std::size_t i = 0; i < net->pt.size(); ++i) if (net->kind[i] == "exit" || net->kind[i] == "door") goals.push_back(static_cast<int>(i));
					auto path = from >= 0 ? NetPath(*net, from, goals, NetBusy()) : std::vector<int>{};
					std::vector<RE::NiPoint3> pts;
					for (std::size_t q = 0; q < path.size(); ++q) {
						auto& pt = net->pt[static_cast<std::size_t>(path[q])];
						if (q + 1 < path.size() && std::hypot(pt.x - from3.x, pt.y - from3.y) < 100.0f) continue;
						pts.push_back(pt);
						g.netIdx.push_back(path[q]);
					}
					DropChain(g.chain);
					g.chain = MakeChain(pts, World::Ref(g.place.chair), World::Ref(World::Get().exit));   // the chain ends at the exit marker
					g.route = g.chain;
				}
				RE::TESObjectREFR* first = World::Ref(World::Get().exit);
				if (!g.route.empty()) {
					g.netWalk = true;
					g.routeI = g.netBase = g.route.size() - 1;   // one travel target: the exit (end of his chain)
				}
				Ctl("LeaveNet", static_cast<RE::Actor*>(a), static_cast<std::int32_t>(kLeaveBase + slot), static_cast<std::int32_t>(g.sitSlot), spot, first);
				if (spot) {
					g.stoodClear = true;
					logger::info("restaurant: guest #{} gets up to the side of the chair", g.id);
				}
				if (g.netWalk) logger::info("restaurant: guest #{} walks out over the network ({} points)", g.id, g.route.size());
			} else if (a)
				logger::warn("restaurant: guest #{}: no free walk alias - stays in his sit alias until one is free", g.id);
			if (g.leaveSlot >= 0 || !a) g.sitSlot = -1;   // without a walk alias he keeps his sit alias (nobody else may get it)
			logger::info("restaurant: guest #{} leaves ({})", g.id, why);
		}

		void DropIcon(Guest& g);
		void Despawn(Guest& g)
		{
			DropChain(g.chain);
			DropIcon(g);
			if (g.standRef) { DeleteRef(g.standRef); g.standRef = 0; }
			for (auto id : g.props) DeleteRef(id);
			g.props.clear();
			if (auto a = ActorOf(g)) Ctl("Remove", static_cast<RE::Actor*>(a));
			else DeleteRef(g.ref);
		}

		struct PayResult
		{
			int    gold{ 0 };
			double rep{ 0 };
		};

		// ------------------------------------------------------------------------------------------- sounds (14.12.2026)
		// vanilla sound descriptors from Skyrim.esm (fixed FormIDs, master index 00 in every load order) - no own sound files needed
		constexpr RE::FormID kSfxOrder = 0x0004D2AC;   // PHYMaterialCeramicLSD: a cup tapped on the table = a guest ordered
		constexpr RE::FormID kSfxBreak = 0x0004D2AF;   // PHYMaterialCeramicHSD: crockery breaks in the wash
		constexpr RE::FormID kSfxWash = 0x00050AF5;    // PHYPotsPansLSD: the sink starts
		constexpr RE::FormID kSfxCoins = 0x0002133B;   // PHYCoinLSD: a guest pays
		void Sfx(RE::FormID id)
		{
			if (auto ti = SKSE::GetTaskInterface())
				ti->AddTask([id] {
					auto d = RE::TESForm::LookupByID<RE::BGSSoundDescriptorForm>(id);
					auto am = RE::BSAudioManager::GetSingleton();
					auto pc = RE::PlayerCharacter::GetSingleton();
					if (!d || !am || !pc) return;
					RE::BSSoundHandle h;
					DisAV::SoundFromDescriptor(am, h, d);
					h.SetPosition(pc->GetPosition());
					h.Play();
				});
		}

		// ------------------------------------------------------------------------------------------- legend dishes (14.12.2026)
		// Unlock: the first time a key ingredient lies in the stock, Lumi remembers Willa's recipe (story legends come from their story step).
		// One-time: the FIRST serving of each legend dish to a guest pays its reward (reputation + gold) and enters the legend book.
		json& LegendFlags(State& st)
		{
			auto& f = st.flags["legends"];
			if (!f.is_object()) f = json::object();
			if (!f["served"].is_object()) f["served"] = json::object();
			return f;
		}

		void LegendUnlocks(const Catalog& cat, State& st)
		{
			static double next = 0.0;
			double now = Game::GameHours();
			if (now < next && now > next - 1.0) return;   // a few times per game hour is plenty
			next = now + 0.1;
			for (auto& [id, d] : cat.dishes) {
				if (!d.legend || d.legendUnlock != "ingredient" || st.recipesUnlocked.contains(id)) continue;
				for (auto& k : d.legendKeys)
					if (State::Total(st.stock, k) > 0) {
						st.recipesUnlocked.insert(id);
						st.Touch();
						Game::Notify(std::format("LEGEND: Your {} reminds Lumi of one of Willa's recipes - {}!", cat.ItemName(k), d.name));
						Log(std::format("Legend recipe learned: {} (from {})", d.name, cat.ItemName(k)));
						Story::Emit("EV_LEGEND_UNLOCK", { { "dish", id } });
						break;
					}
			}
		}

		PayResult Pay(const Catalog& cat, State& st, const Effects& fx, Guest& g, double waitedMin, bool notifyCritic, bool countGuest = true)
		{
			auto& gt = TypeOf(g.type);
			double decor = DecorBonus(cat);
			auto menu = EffectiveMenu(cat, st, fx);
			double sat = 1.0 - 0.1 * (std::max)(0.0, (waitedMin - 30.0) / 15.0) + 0.05 * Variety(cat, menu) + Num(fx, "satisfactionBonus", 0.0);
			if (g.alternative) sat -= 0.1;
			sat = std::clamp(sat, 0.5, 1.3);
			double gold = 0.0, rep = 0.0, tipPct = 0.0;
			int    loved = 0, disliked = 0, coldServed = 0;
			for (auto& it : g.items) {
				auto d = cat.FindDish(it.dish);
				if (!d || it.star < 1) continue;
				int    s = it.star;
				auto   rname = Evaluate(gt, *d, s, g.wish);
				auto   rit = g_t.reactions.find(rname);
				Reaction rc = rit != g_t.reactions.end() ? rit->second : Reaction{};
				g.reaction = rname;
				loved += rname == "loved";
				disliked += rname == "disliked";
				tipPct = (std::max)(tipPct, rc.tipMin + Rng::Uniform() * (rc.tipMax - rc.tipMin));
				double ig = cat.DishPrice(*d, s) * gt.goldMult * (1.0 + decor) * rc.goldMult;
				double ir = d->baseReputation * cat.starRep[s - 1] * gt.repMult * sat * rc.repMult - rc.repLoss;
				if (!g_r.special.empty() && d->id == g_r.special) {  // dish of the day: bonus gold and reputation
					ig *= 1.15;
					ir += 2.0;
					if (g_r.specialByPlayer && Skills::Rank("signature_dish") > 0) {   // block 7: Signature Dish (the player's own choice)
						ig *= Skills::Val("signature_dish", "goldMult", 1.15);
						ir += Skills::Val("signature_dish", "rep", 1.5);
					}
				}
				if (it.cold) {   // 14.12.2026 concept 4: served cold - the guest notices
					ig *= 0.7;
					ir -= 1.0;
					++coldServed;
				}
				ig *= 1.0 - OfferOf(d->id) / 100.0;   // offer price set on the menu card
				if (s <= 1) ig = (std::min)(ig, 10.0);  // 14.12.2026 (user): a 0-1 star dish never brings more than about 10 gold
				if (gt.expectsStars > 0 && s < gt.expectsStars) ir *= gt.belowMult;
				if (gt.critic) {  // unannounced critic: the review is revealed after the meal
					if (rname == "loved") {
						ir += g_t.criticBonus5;
						g_r.boostUntil = Game::GameHours() + 72.0;  // more guests for three days
					} else if (rname == "disliked") ir += g_t.criticPenalty;
					if (notifyCritic)
						Game::Notify(rname == "loved" ? "A restaurant critic was among your guests - a glowing review! More guests will come." :
							rname == "disliked" ? "A restaurant critic was among your guests - a scathing review..." :
							"A restaurant critic was among your guests - the review is fair.");
				}
				if (d->legend && s >= 1) {   // 14.12.2026: the first serving of a legend dish is remembered forever
					auto& lf = LegendFlags(st);
					if (!lf["served"].contains(d->id)) {
						lf["served"][d->id] = { { "star", s }, { "at", Game::GameHours() }, { "guest", gt.name } };
						st.Touch();
						ig += d->legendGold;
						ir += d->legendRep;
						auto m = std::format("A LEGEND IS SERVED: {} {} - the whole room falls silent. +{} gold, +{} reputation.", d->name, Stars(s),
							static_cast<int>(d->legendGold), static_cast<int>(d->legendRep));
						Game::Notify(m);
						Log(m);
						Story::Emit("EV_LEGEND_SERVED", { { "dish", d->id } });
					}
				}
				gold += ig;
				rep += ir;
			}
			const bool banquet = BanquetNow(fx);
			double tip = gold * tipPct / 100.0 * gt.tipMult * (1.0 + Num(fx, "goldTipBonus", 0.0) + DecoEffect(cat, "tipBonus") + IslandEffect(cat, g.place.chair, "tipBonus") + (banquet ? 0.5 : 0.0));
			if (rep > 0) rep *= 1.0 + DecoEffect(cat, "repBonus") + IslandEffect(cat, g.place.chair, "repBonus") + (banquet ? 0.25 : 0.0);   // 15.12.2026 deco sets, 23.12. islands
			if (notifyCritic && !g.items.empty()) {  // feedback line of the guest (only for guests the player sees)
				std::string verdict = disliked > loved ? "disliked" : loved > 0 ? "loved" : "ok";
				auto li = gt.lines.find(verdict);
				std::string line = li != gt.lines.end() ? li->second : verdict == "loved" ? "Delicious!" : verdict == "disliked" ? "Not to my taste." : "Not bad.";
				auto m = std::format("{}: \"{}\" ({} {})", gt.name, line, verdict == "loved" ? "loved the" : verdict == "disliked" ? "disliked the" : "found the", DishName(cat, g.items.front().dish));
				if (coldServed) m += " - but it was served cold";
				Game::Notify(m);
				Log(m);
			}
			int total = (std::max)(0, Rng::RandomRound(gold + tip));
			AddGold(total);
			if (rep >= 0) Rules::AddReputation(cat, st, rep, true);
			else {
				st.reputation = (std::max)(0.0, st.reputation + rep);
				st.Touch();
			}
			logger::info("restaurant feedback: guest #{} {} -> {} | {} | gold +{} rep {:+.1f} (reputation now {:.1f})", g.id, gt.name,
				g.reaction.empty() ? "-" : g.reaction, ItemsText(cat, g.items), total, rep, st.reputation);
			st.stats.goldEarned += total;
			st.stats.portionsSold += static_cast<std::int64_t>(g.items.size());
			if (countGuest) ++g_r.served, ++g_r.pendGuests;
			if (notifyCritic && total > 0) Sfx(kSfxCoins);   // the guest pays (only guests the player sees)
			g_r.pendGold += total;
			g_r.pendRep += rep;
			return { total, rep };
		}

		void FlushNotify(double now, bool force)
		{
			if (g_r.pendGuests == 0 && g_r.pendGold <= 0.0) return;
			if (!force && (now - g_r.lastNotify) * 60.0 < 10.0) return;
			Game::Notify(std::format("Guests paid {:.0f} gold and {:+.0f} reputation ({} guest{}).", g_r.pendGold, g_r.pendRep, g_r.pendGuests, g_r.pendGuests == 1 ? "" : "s"));
			Log(std::format("{} guest(s) paid {:.0f} gold, {:+.0f} reputation.", g_r.pendGuests, g_r.pendGold, g_r.pendRep));
			g_r.pendGold = g_r.pendRep = 0.0;
			g_r.pendGuests = 0;
			g_r.lastNotify = now;
		}

		// pays eating guests, returns portions on the tray and removes every guest (player left / game loaded)
		void SettleAll(const Catalog& cat, State& st, const Effects& fx, double now, const char* why)
		{
			if (g_r.guests.empty()) return;
			for (auto& g : g_r.guests) {
				if (g.phase == Phase::kEating) Pay(cat, st, fx, g, (g.servedAt - g.orderedAt) * 60.0, false);
				RefundItems(st, g);
				Despawn(g);
			}
			logger::info("restaurant: {} guest(s) settled and removed ({})", g_r.guests.size(), why);
			g_r.guests.clear();
			FlushNotify(now, true);
		}

		// ------------------------------------------------------------------------------------------- staff, wages, absence
		// wage per day of all hired staff (highest stage per family, summed over families)
		int Wages(const Catalog& cat, const State& st)
		{
			std::map<std::string, std::pair<int, double>> fam;
			for (auto& id : st.upgrades) {
				auto u = cat.FindUpgrade(id);
				if (!u || u->category != "staff") continue;
				std::string f = id;
				auto p = f.find_last_of('_');
				if (p != std::string::npos && std::all_of(f.begin() + p + 1, f.end(), ::isdigit)) f = f.substr(0, p);
				if (f.starts_with("hire_cook")) f = "hire_cook";
				auto& e = fam[f];
				if (u->tier >= e.first) e = { u->tier, JNum(u->effects, "wageGoldPerDay", 0.0) };
			}
			double sum = 0.0;
			for (auto& [k, v] : fam) sum += v.second;
			return static_cast<int>(sum);
		}

		void PayWages(const Catalog& cat, State& st, double now)
		{
			double day = std::floor(now / 24.0);
			if (g_r.lastWageDay < 0) g_r.lastWageDay = day;
			while (g_r.lastWageDay < day) {
				g_r.lastWageDay += 1;
				int wage = Wages(cat, st);
				if (wage <= 0) {
					g_r.strike = false;
					continue;
				}
				// economy block 11.12.2026 (user): gold is never a requirement inside Delicious. Wages only come out of the
				// restaurant's own takings in the cash box (never from the player's purse); staff never strikes.
				int  inBox = CashBoxGold();
				auto box = World::Ref(World::Get().cashBox);
				int  paid = box ? (std::min)(inBox, wage) : 0;
				if (paid > 0) box->RemoveItem(Gold(), paid, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
				g_r.strike = false;
				Log(paid >= wage ? std::format("Wages paid from the takings: {} gold.", wage) :
				                   std::format("Wages: {} of {} gold from the takings - your staff works anyway.", paid, wage));
			}
		}

		// restaurant without the player: only with servers (design: no absence sales before staff)
		// 14.12.2026: the hired cook works through the kitchen plan (portionsPerHour while the restaurant runs)
		int CookFor(const Catalog& cat, State& st, const Effects& fx, double hours)
		{
			if (!CookHired(st) || hours <= 0.0 || g_r.strike) return 0;
			g_r.cookAcc = (std::min)(g_r.cookAcc + Num(fx, "portionsPerHour", 4.0) * hours, 200.0);
			int level = (std::max)(1, st.Level(Skill::kCooking) + static_cast<int>(Num(fx, "cookLevelOffset", -5.0)));
			int total = 0;
			std::set<std::string> skip;
			while (g_r.cookAcc >= 1.0) {
				const Dish* best = nullptr;
				int         bestGap = 0;
				for (auto& m : EffectiveMenu(cat, st, fx)) {
					auto d = cat.FindDish(m.dish);
					if (!d || skip.contains(d->id) || !fx.stations.contains(d->station)) continue;
					int target = g_r.cookTarget;
					if (m.qty > 0) target = (std::min)(target, (std::max)(0, m.qty - m.sold));
					int gap = target - State::Total(st.dishes, d->id) - Cooking::JobPortions(st, d->id);
					if (gap > bestGap) bestGap = gap, best = d;
				}
				if (!best) break;
				int made = Cooking::StaffCook(cat, st, fx, *best, 1, g_r.cookMaxStar, level);
				if (made <= 0) {
					skip.insert(best->id);
					continue;
				}
				total += made;
				{   // 15.12.2026 visible cook: walks to an active station of this kind (grill, hearth, oven, warming table); other stations
					// (cellar, churn, press ...): their enable marker EE_RestItem_station_<id>_<stage>_Parent stands at them
					auto&      w = World::Get();
					RE::FormID go = 0;
					if (auto f = w.fires.find(best->station); f != w.fires.end())
						for (auto& [ref, fire] : f->second)
							if (auto sr = RE::TESForm::LookupByID<RE::TESObjectREFR>(ref); sr && !sr->IsDisabled()) { go = ref; break; }
					if (!go) {
						auto pcell = RE::PlayerCharacter::GetSingleton()->GetParentCell();
						for (auto& [ed, id] : EspIndex::IdsWithPrefix("EE_RestItem_station_" + best->station + "_"))
							if (auto sr = RE::TESForm::LookupByID<RE::TESObjectREFR>(id); sr && !sr->IsDisabled() && sr->GetParentCell() == pcell) { go = id; break; }
					}
					if (go) Staff::CookErrand(go);
				}
				g_r.cookAcc -= made / (1.0 + Staff::StationBonus(best->station));   // 15.12.2026 cook's station skill: faster there
			}
			if (g_r.cookAcc > 0.0 && total == 0) g_r.cookAcc = (std::min)(g_r.cookAcc, 1.0);   // nothing to do: no stored-up rush later
			if (total) logger::info("restaurant: the cook made {} portion(s) from the kitchen plan", total);
			return total;
		}

		void AbsenceSim(const Catalog& cat, State& st, double now)
		{
			if (g_r.lastSim < 0) g_r.lastSim = now;
			double from = (std::max)(g_r.lastSim, now - g_t.absenceMaxHours);
			g_r.lastSim = now;
			auto fx = Rules::ComputeEffects(cat, st);
			if (g_r.open || AutoOpen(st, fx)) {   // 14.12.2026: the cook keeps cooking while the player is away
				double open = 0.0;
				for (double h = from; h < now; h += 0.25) open += HoursOk(fx, std::fmod(h, 24.0)) ? 0.25 : 0.0;
				if (int made = CookFor(cat, st, fx, open); made > 0) Log(std::format("While you were away the cook made {} portion(s).", made));
			}
			if (!ServersWorking(fx) || !g_r.open || now - from < 0.25) return;
			int    rank = Rules::RenownRank(cat, st);
			double rate = (1.5 + 0.45 * rank) * (1.0 + Num(fx, "guestDemandBonus", 0.0)) * g_t.arrivalMult;
			rate *= 1.0 + 0.04 * (std::max)(0, SeatCap(fx) - 4);   // 15.12.2026: same seat draw as while present
			double expected = 0.0;
			for (double h = from; h < now; h += 0.25) {
				double hod = std::fmod(h, 24.0);
				if (HoursOk(fx, hod)) expected += rate * 0.25 * g_t.absenceFactor;
			}
			int    n = Rng::RandomRound(expected), sold = 0, gold = 0;
			double rep = 0.0;
			for (int i = 0; i < n; ++i) {
				Guest g;
				g.type = PickType(cat, st, now);
				if (g.type == "critic") g.type = "noble";
				g.items = PickOrder(cat, st, fx, TypeOf(g.type));
				if (g.items.empty()) break;
				if (!TakeItems(cat, st, g).empty()) {
					Kitchen::InstantWash(cat, st);   // the staff washes up when the plates run out
					if (!TakeItems(cat, st, g).empty()) break;
				}
				for (auto& it : g.items) it.cold = false;   // the staff reheats what has cooled
				g.onTray = true;
				auto r = Pay(cat, st, fx, g, 20.0, false);
				Kitchen::ToDirty(g.plates);
				gold += r.gold;
				rep += r.rep;
				++sold;
			}
			g_r.pendGold = g_r.pendRep = 0.0;
			g_r.pendGuests = 0;
			if (sold > 0) {
				auto m = std::format("While you were away your servers looked after {} guest(s): {} gold, {:+.0f} reputation.", sold, gold, rep);
				Game::Notify(m);
				Log(m);
			}
			logger::info("restaurant: absence {:.1f} h -> expected {:.1f} guests, {} served", now - from, expected, sold);
		}

		// ------------------------------------------------------------------------------------------- builds
		std::string PayFor(const Catalog& cat, State& st, const Upgrade& u)
		{
			for (auto& b : g_r.builds)
				if (b.id == u.id) return "Already being built.";
			auto fx = Rules::ComputeEffects(cat, st);
			auto why = Rules::UpgradeBlockReason(cat, st, u, fx, true);
			if (!why.empty()) return why;
			if (u.costGold > 0 && !Game::RemovePlayerGold(u.costGold)) return "Not enough gold.";
			Rules::SpendReputation(st, u.costReputation);
			for (auto& m : u.materials) {
				int need = m.qty;
				for (int s = m.minStars; s <= kStars && need > 0; ++s) {
					int take = (std::min)(need, State::Count(st.stock, m.item, s));
					State::Remove(st.stock, m.item, s, take);
					need -= take;
				}
			}
			State::Prune(st.stock);
			st.stats.goldSpent += u.costGold;
			st.Touch();
			return {};
		}

		void Finish(const Catalog& cat, State& st, const std::string& id)
		{
			Rules::Grant(st, id);
			auto u = cat.FindUpgrade(id);
			Game::Notify(std::format("{} is finished.", u ? u->name : id));
			Log(std::format("Finished: {}.", u ? u->name : id));
			Rules::SyncGlobals(cat, st);
			if (id.starts_with("design_")) {
				// a freshly unlocked finish is applied to every slot that offers it (switch back any time for free)
				auto& slots = World::Get().slots;
				for (auto& [slot, vars] : slots)
					for (auto& v : vars)
						if (auto du = DesignUpgrade(cat, slot, v); du && du->id == id) g_r.design[slot] = v;
			}
			logger::info("restaurant: upgrade finished: {}", id);
		}

		int CompleteBuilds(const Catalog& cat, State& st, double now, bool inside, bool force)
		{
			int done = 0;
			for (auto it = g_r.builds.begin(); it != g_r.builds.end();) {
				bool ready = force || now >= it->readyAt;
				bool defer = !force && inside && !g_t.switchWhileInside && LayoutAffecting(it->id);
				if (ready && !defer) {
					Finish(cat, st, it->id);
					it = g_r.builds.erase(it);
					++done;
				} else ++it;
			}
			return done;
		}

		// 14.12.2026 (user): a drinks supplier - ready ale, cider, mead and wine (cold drinks, into the warming pass stock)
		// and wine / mead for cooking. Dearer than home-made (x1.5); new stock every 2 days, stars by renown rank.
		constexpr const char* kSupplierOffer[] = { "nordic_ale", "apple_cider", "juniper_mead", "jazbay_wine", "wine", "nord_mead" };
		constexpr double      kSupplierRestockHours = 48.0;
		// 21.12.2026 (release 1.0): ingredients nobody can grow, hunt or make (sources "merchant" only, or only rare dungeon loot) -
		// without them about 80 recipes (bread dough, cakes, ale, mead ...) could never be cooked. Delivered to the pantry.
		constexpr const char* kSupplierDry[] = { "salt", "black_pepper", "sugar", "yeast", "olive_oil", "lemon", "bay_leaf", "cinnamon", "nutmeg", "cloves",
			"eidar_cheese", "rice", "vanilla_bean" };
		bool IsDryGood(const std::string& id) { return std::ranges::any_of(kSupplierDry, [&](const char* x) { return id == x; }); }
		double SupplierStarMult(int s) { static const double m[] = { 0.7, 0.85, 1.0, 1.3, 1.75 }; return m[std::clamp(s, 1, 5) - 1]; }
		json& SupplierState(const Catalog& cat, State& st, double now)
		{
			auto& j = st.flags["supplier"];
			if (!j.is_object()) j = json::object();
			if (now >= j.value("restockAt", -1.0)) {
				int rank = Rules::RenownRank(cat, st), lo = rank >= 7 ? 2 : 1, hi = rank >= 7 ? 4 : rank >= 4 ? 3 : 2;
				json items = json::object();
				for (auto id : kSupplierOffer)
					if (cat.FindDish(id) || cat.FindItem(id))   // 19.12.2026: cask drinks come as whole casks (1-3 per delivery)
						items[id] = { { "star", Rng::Range(lo, hi) }, { "left", Taps::IsCask(cat, id) ? Rng::Range(1, 3) : Rng::Range(6, 12) } };
				for (auto id : kSupplierDry)
					if (cat.FindItem(id)) items[id] = { { "star", Rng::Range(lo, hi) }, { "left", Rng::Range(10, 25) } };
				j["items"] = items;
				j["restockAt"] = now + kSupplierRestockHours;
				st.Touch();
			}
			return j;
		}
		constexpr double kSupplierMarkup = 1.15;   // 15.12.2026 balancing: buying in may cost a little, never a sure loss (was 1.5)
		constexpr double kSupplierCaskDiscount = 0.85;   // 19.12.2026 (DESIGN/62): a whole cask = portions x portion price x 0.85
		int SupplierPrice(const Catalog& cat, const std::string& id, int star)
		{
			if (Taps::IsCask(cat, id))
				if (auto d = cat.FindDish(id))
					return static_cast<int>(std::ceil(cat.DishPrice(*d, star) * kSupplierMarkup * d->outputQty * kSupplierCaskDiscount));
			if (auto d = cat.FindDish(id); d && d->outputIsDish) return static_cast<int>(std::ceil(cat.DishPrice(*d, star) * kSupplierMarkup));
			auto it = cat.FindItem(id);
			return it ? (std::max)(1, static_cast<int>(std::ceil(it->baseValue * SupplierStarMult(star) * kSupplierMarkup))) : 0;
		}
		json SupplierJson(const Catalog& cat, State& st, const Effects& fx, double now)
		{
			auto& j = SupplierState(cat, st, now);
			json  rows = json::array();
			for (auto& [id, v] : j["items"].items()) {
				auto d = cat.FindDish(id);
				bool dish = d && d->outputIsDish;
				int  star = v.value("star", 1);
				bool cask = Taps::IsCask(cat, id);
				rows.push_back({ { "id", id }, { "name", cat.ItemName(id) }, { "star", star }, { "left", v.value("left", 0) }, { "price", SupplierPrice(cat, id, star) },
					{ "dish", dish }, { "cask", cask }, { "dry", IsDryGood(id) }, { "portions", cask ? Taps::Portions(cat, id) : 1 },
					{ "free", cask ? Taps::Free(cat, st, fx) : dish ? fx.dishCapacity - Rules::DishUsed(st) : Rules::FreeFor(cat, st, fx, id) } });
			}
			return { { "items", rows }, { "restockIn", (std::max)(0.0, j.value("restockAt", now) - now) } };
		}
		std::string SupplierBuy(const Catalog& cat, State& st, const Effects& fx, const std::string& id, int n, double now)
		{
			auto& j = SupplierState(cat, st, now);
			auto  it = j["items"].find(id);
			if (it == j["items"].end()) return "The supplier has none of that.";
			int  star = it->value("star", 1), left = it->value("left", 0);
			auto d = cat.FindDish(id);
			bool dish = d && d->outputIsDish;
			bool cask = Taps::IsCask(cat, id);
			int  room = cask ? Taps::Free(cat, st, fx) : dish ? fx.dishCapacity - Rules::DishUsed(st) : Rules::FreeFor(cat, st, fx, id);
			n = (std::min)({ n, left, room });
			if (left <= 0) return std::format("{} is sold out until the next delivery.", cat.ItemName(id));
			if (n <= 0) return cask ? "No empty drink cask. Serve a cask empty or build another drink cask." : dish ? "No room in the warming pass." : "No room in the pantry.";
			int price = SupplierPrice(cat, id, star) * n;
			if (!Game::RemovePlayerGold(price)) return std::format("Not enough gold ({} needed).", price);
			if (cask) {
				int por = Taps::Portions(cat, id) * n;
				State::Add(st.dishes, id, star, por);
				Taps::Fill(cat, st, id, star, por);
				(*it)["left"] = left - n;
				st.stats.goldSpent += price;
				st.Touch();
				Story::Emit("EV_SUPPLIER_BUY", { { "id", id }, { "qty", n } });
				return std::format("Bought {} cask(s) of {} ({}, {} portions each) for {} gold.", n, cat.ItemName(id), Stars(star), Taps::Portions(cat, id), price);
			}
			State::Add(dish ? st.dishes : st.stock, id, star, n);
			(*it)["left"] = left - n;
			st.stats.goldSpent += price;
			st.Touch();
			Story::Emit("EV_SUPPLIER_BUY", { { "id", id }, { "qty", n } });
			return std::format("Bought {} {} ({}) for {} gold.", n, cat.ItemName(id), Stars(star), price);
		}

		// 15.12.2026 (user): no rebuilding / rearranging while guests are in the restaurant
		constexpr const char* kNotWithGuests = "Not while guests are here. Close the restaurant and wait until the last guest has left.";
		bool GuestsInside() { return !g_r.guests.empty(); }

		json SpoilOf(const State& st, const std::string& id, bool dish)   // 15.12.2026: [hours, qty] of the next batch going off, or null
		{
			auto n = Spoil::NextFor(st, id, dish, Game::GameHours());
			return n.hours >= 0.0 ? json::array({ std::round(n.hours * 10.0) / 10.0, n.qty }) : json();
		}

		std::string Buy(const Catalog& cat, State& st, const std::string& id, bool& ok)
		{
			ok = false;
			auto u = cat.FindUpgrade(id);
			if (!u) return "Unknown upgrade.";
			if (LayoutAffecting(id) && GuestsInside()) return kNotWithGuests;   // 15.12.2026 (user)
			auto why = PayFor(cat, st, *u);
			if (!why.empty()) return why;
			ok = true;
			if (u->build == "carpenter" && u->buildHours > 0 && !g_t.instantBuilds) {
				g_r.builds.push_back({ id, Game::GameHours() + u->buildHours });
				Log(std::format("Carpenter hired: {} ({:.0f} h).", u->name, u->buildHours));
				logger::info("restaurant: build ordered {} ({} h)", id, u->buildHours);
				return std::format("The carpenter starts on {}. Ready in {:.0f} hours{}.", u->name, u->buildHours,
					LayoutAffecting(id) ? " (finished while you are away from the restaurant)" : "");
			}
			Finish(cat, st, id);
			return std::format("{} is done.", u->name);
		}

		// ------------------------------------------------------------------------------------------- heartbeat
		void ClearTable(const Catalog& cat, State& st, const Effects& fx, Guest& g, double now, const char* by);

		// 15.12.2026 (user: real dish visible in hand, max one plate + one cup): the player carries what is in the hands -
		// the plate WITH its food, the cup beside it (dirty dishes: the empty plate / cup). Third-person model only.
		Guest* SlipGuest();
		void PlayerCarrySync(const Catalog& cat)
		{
			static std::string shown;
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pc || !pc->Get3D(false)) return;
			std::vector<Carry::Part> parts;
			std::string key;
			auto plateModel = [](const std::string& shape, const std::string& mat) { return Carry::ModelOf(Kitchen::VesselBase(shape, mat)); };
			std::string plateShape = "flat", plateMat = "clay", cupMat = "wood";
			if (int p = Kitchen::CarriedPlates(), c = Kitchen::CarriedCups(); p + c > 0) {
				if (p) parts.push_back({ plateModel("flat", "clay"), {} });
				if (c) parts.push_back({ plateModel("cup", "wood"), { 0.0f, p ? 19.0f : 0.0f, 0.0f } });
				key = std::format("dirty{}{}", p > 0, c > 0);
			} else if (auto g = SlipGuest(); g && g->onTray) {
				for (auto& pl : g->plates) {
					if (pl.shape == "cup") cupMat = pl.mat;
					else { plateShape = pl.shape; plateMat = pl.mat; }
				}
				std::string food, drink;
				for (auto& it : ItemsAt(*g, 1)) {
					auto d = cat.FindDish(it.dish);
					bool c = d && Kitchen::ShapeFor(*d) == "cup";
					(c ? drink : food) = it.dish;
				}
				if (!food.empty()) {
					parts.push_back({ plateModel(plateShape, plateMat), {} });
					if (auto b = Kitchen::FoodBase(food)) parts.push_back({ Carry::ModelOf(b), {} });
				}
				if (!drink.empty()) {
					RE::NiPoint3 at{ 0.0f, food.empty() ? 0.0f : 19.0f, 0.0f };
					parts.push_back({ plateModel("cup", cupMat), at });
					if (auto b = Kitchen::FoodBase(drink)) parts.push_back({ Carry::ModelOf(b), at });
				}
				key = food + "|" + drink + "|" + plateShape + plateMat + cupMat;
			}
			std::erase_if(parts, [](const Carry::Part& p) { return p.model.empty(); });
			if (parts.empty()) key.clear();
			if (key == shown && (key.empty() || Carry::Has(pc, "DIS_CarryP"))) return;   // lost (weapon drawn, pose ended): put it back
			shown = key;
			if (key.empty()) {
				Carry::Detach(pc, "DIS_CarryP");
				Carry::Pose(pc, "OffsetStop");
				return;
			}
			if (Carry::AttachSet(pc, parts, "NPC R Hand [RHnd]", "DIS_CarryP")) Carry::Pose(pc, "OffsetCarryMQ201DrinkTray");
			logger::info("restaurant: player carries {}", key);
		}

		// 16.12.2026 (user: "bei der Durchreiche liegt irgendwas Komisches auf dem Boden"): the serving pass is an activator
		// with the vanilla silver platter mesh - that mesh is a havok object, so a bump by a server knocked it from the counter
		// (z 97) onto the floor. Every loaded pass is put back to its plugin place and made keyframed (no physics), which also
		// repairs games where it already fell.
		void PinPasses(const World::Info& w)
		{
			static std::unordered_map<RE::FormID, const void*> s_done;   // 3D the motion type was set for
			for (auto id : w.passes) {
				auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
				if (!r || !r->Is3DLoaded()) continue;
				if (auto sp = r->extraList.GetByType<RE::ExtraStartingPosition>()) {
					auto& sp0 = sp->startPosition;
					if (r->GetPosition().GetDistance(sp0.pos) > 2.0f) {
						logger::info("restaurant: serving pass {:08X} had fallen to {:.0f},{:.0f},{:.0f} - put back", id, r->GetPositionX(), r->GetPositionY(), r->GetPositionZ());
						r->SetPosition(sp0.pos);
						r->SetAngle(sp0.rot);
					}
				}
				if (auto n3 = r->Get3D(); n3 && !n3->GetAppCulled()) n3->SetAppCulled(true);   // invisible marker (collision stays: it can still be activated)
				auto d3 = static_cast<const void*>(r->Get3D());
				if (s_done[id] == d3) continue;
				s_done[id] = d3;
				auto vm = RE::SkyrimVM::GetSingleton();
				auto policy = vm && DisAV::VMImpl(vm) ? DisAV::VMImpl(vm)->GetObjectHandlePolicy() : nullptr;
				if (!policy) continue;
				auto h = policy->GetHandleForObject(RE::TESObjectREFR::FORMTYPE, r);
				if (h == policy->EmptyHandle()) continue;
				RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
				auto args = RE::MakeFunctionArguments(static_cast<std::int32_t>(4), true);   // Motion_Keyframed
				DisAV::VMImpl(vm)->DispatchMethodCall(h, "ObjectReference"sv, "SetMotionType"sv, args, cb);
			}
		}
		// 17.12.2026 (user: "manche bleiben stehen, andere laufen random irgendwo hin ... dann erst checken die wieder, wo sie
		// hinwollen"): the engine's dodging makes a walking guest lose his target. Guests now stand still instead (like the servers,
		// staff.cpp): someone moving within 120 ahead of him - the player always; a leaving guest before an arriving one; among
		// equals the earlier guest first. Servers always wait for guests. At most 3 s, then 2 s without stopping again.
		bool GuestBlocked(const Guest& g, RE::Actor* a, const RE::NiPoint3& to)
		{
			auto pl = RE::ProcessLists::GetSingleton();
			if (!pl) return false;
			auto p = a->GetPosition();
			float dx = to.x - p.x, dy = to.y - p.y, dl = std::hypot(dx, dy);
			if (dl < 60.0f) return false;
			dx /= dl; dy /= dl;
			bool leaving = g.phase == Phase::kLeaving;
			auto check = [&](RE::Actor* b, bool player) {
				if (!b || b == a || b->IsDead() || b->IsDisabled() || !b->Is3DLoaded()) return false;
				auto q = b->GetPosition();
				float vx = q.x - p.x, vy = q.y - p.y, d = std::hypot(vx, vy);
				if (d > 120.0f || d < 1.0f || std::abs(q.z - p.z) > 80.0f) return false;
				if ((vx * dx + vy * dy) < 0.5f * d) return false;
				if (!b->IsMoving()) return false;
				if (player) return true;
				for (auto& o : g_r.guests) {
					if (&o == &g || ActorOf(o) != b) continue;
					if (o.yielding) return false;
					bool ol = o.phase == Phase::kLeaving;
					if (ol != leaving) return ol;
					return o.id < g.id;
				}
				return false;   // staff and others wait for guests
			};
			if (check(RE::PlayerCharacter::GetSingleton(), true)) return true;
			for (auto& h : pl->highActorHandles)
				if (auto b = h.get(); b && check(b.get(), false)) return true;
			return false;
		}
		bool GuestYield(Guest& g, RE::Actor* a)
		{
			if (!g.netWalk || g.leaveSlot < 0 || g.route.empty()) return false;
			auto t = RE::TESForm::LookupByID<RE::TESObjectREFR>(g.route.back());
			if (!t) return false;
			auto now = std::chrono::steady_clock::now();
			auto p = a->GetPosition(), tp = t->GetPosition();
			std::int32_t alias = kLeaveBase + g.leaveSlot;
			bool atGoal = std::hypot(p.x - tp.x, p.y - tp.y) < 150.0f;
			bool blk = !atGoal && GuestBlocked(g, a, tp);
			if (!g.yielding) {
				if (!blk || now - g.yEnd < std::chrono::seconds(2)) return false;
				RE::TESObjectREFR* m = g.standRef ? RE::TESForm::LookupByID<RE::TESObjectREFR>(g.standRef) : nullptr;
				if (!m || m->IsDeleted()) {
					auto xm = RE::TESForm::LookupByID<RE::TESBoundObject>(0x34);
					auto r = xm ? a->PlaceObjectAtMe(xm, false) : nullptr;
					if (!r) return false;
					m = r.get();
					g.standRef = m->GetFormID();
				}
				// 17.12.: 25 ahead towards his target (the spot where he stood lay behind him when the call arrived - he turned back)
				RE::NiPoint3 sp = p;
				{ float h = a->GetAngleZ(); sp.x += std::sin(h) * 25.0f; sp.y += std::cos(h) * 25.0f; }   // his heading = the way he walks
				m->SetPosition(sp);
				Ctl("NetNext", a, m, alias);
				g.yielding = true;
				g.ySince = g.yClear = now;
				logger::info("restaurant: guest #{} stops and lets someone pass", g.id);
				return true;
			}
			if (blk) g.yClear = now;
			if (atGoal || now - g.yClear >= std::chrono::milliseconds(900) || now - g.ySince > std::chrono::seconds(3)) {
				g.yielding = false;
				g.yEnd = now;
				Ctl("NetNext", a, t, alias);
				return false;
			}
			return true;
		}

		void Tick()
		{
			g_tickQueued = false;
			auto& w = World::Get();
			if (!w.ready || !g_running) return;
			auto ui = RE::UI::GetSingleton();
			if (!ui || ui->GameIsPaused() || ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) return;
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			double now = Game::GameHours();
			bool   inside = World::PlayerInRestaurant();
			if (inside) PinPasses(w);
			if (g_r.lastTick < 0) g_r.lastTick = now;
			double dt = std::clamp(now - g_r.lastTick, 0.0, 2.0);
			g_r.lastTick = now;

			PayWages(*cat, st, now);
			Staff::SetOpen(g_r.open);          // 17.12.2026 (user): applicants only while closed
			Staff::SetPlayerAway(!inside);     // 18.12.2026 crash 19:52: applicants only while the player is in the restaurant
			Staff::DailyApplicants(st, now);   // 15.12.2026: new applicants once per game day
			Staff::Tick();                     // 15.12.2026: visible server walks
			if (cat) PlayerCarrySync(*cat);    // 15.12.2026: the player's plate / cup in the hands
			LegendUnlocks(*cat, st);
			if (inside) {   // 14.12.2026 kitchen plan: the hired cook works while the restaurant runs
				auto cfx = Rules::ComputeEffects(*cat, st);
				if (g_r.open || (AutoOpen(st, cfx) && HoursOk(cfx, std::fmod(now, 24.0)))) {
					CookFor(*cat, st, cfx, dt);
					// 15.12.2026 (user): the staff costs real gold for every hour they work, taken from the cash box;
					// what the box cannot pay is owed and paid as soon as gold comes in (they keep working)
					if (int owed = Staff::Work(dt); owed > 0)
						if (auto box = World::Ref(World::Get().cashBox)) {
							int pay = (std::min)(owed, CashBoxGold());
							if (pay > 0) {
								box->RemoveItem(Gold(), pay, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
								Staff::Paid(pay);
							}
						}
				}
			}
			{   // 14.12.2026 kitchen: sink timer, staff washing, daily ice of the cellar
				auto kfx = Rules::ComputeEffects(*cat, st);
				Kitchen::Tick(*cat, st, kfx, now, ServersWorking(kfx), g_r.open);
				for (auto& m : Kitchen::TakeMessages()) {
					if (m == "@sound:break") {   // breaking crockery: a clink where the player is (only in the restaurant)
						if (inside) Sfx(kSfxBreak);
						continue;
					}
					Game::Notify(m);
					Log(m);
				}
				{   // 14.12.2026 cellar shelves, ice, casks: refreshed every few ticks where the player is (3D loads after entering)
					static int s_cellarTick = 0;
					if (s_cellarTick % 3 == 2) Water::Tick();   // 14.12.2026 rain barrels, well, spring cistern
					if (++s_cellarTick % 3 == 0) {
						// 18.12.2026: the cell walk only when something changed, and a few times after entering (3D loads late)
						static std::map<std::string, int> s_fill;
						static int                        s_slots = -1, s_used = -1, s_after = 0;
						static std::uint32_t              s_enter = 0;
						static RE::FormID                 s_cell = 0;
						auto pcc = RE::PlayerCharacter::GetSingleton() ? RE::PlayerCharacter::GetSingleton()->GetParentCell() : nullptr;
						RE::FormID cellId = pcc ? pcc->GetFormID() : 0;
						if (Area::EnterCount() != s_enter || cellId != s_cell) s_enter = Area::EnterCount(), s_cell = cellId, s_after = 4;
						auto fill = Kitchen::FillPercents(*cat, st, kfx);
						int  slots = Cooking::CaskSlots(kfx), used = Cooking::CasksUsed(st);
						if (s_after > 0 || fill != s_fill || slots != s_slots || used != s_used) {
							if (s_after > 0) --s_after;
							Kitchen::UpdateCellar(fill, slots, used);
							s_fill = std::move(fill), s_slots = slots, s_used = used;
						}
					}
				}
				static std::map<std::string, int> lastFill;   // storeroom fill stages follow the stock
				if (auto f = Kitchen::FillPercents(*cat, st, kfx); f != lastFill) {
					bool first = lastFill.empty();
					lastFill = std::move(f);
					if (!first) QueueWorldSync();
				}
				static int lastShown = -1;
				int shown = Kitchen::DirtyCount() + (Kitchen::Washing() ? 1000 : 0) + (Kitchen::FireOn() ? 2000 : 0) + Kitchen::VisualSig() * 4096;
				if (inside && shown != lastShown) {
					lastShown = shown;
					Kitchen::UpdateVisuals(w.sinks, w.warmTables, w.barSinks, w.platings);
					LedgerUI::RefreshIfOpen();
				}
				if (inside) Kitchen::SyncTableFood(*cat, w.warmTables, w.platings, w.passes);   // 14.12.2026 real plates + dishes on the tables
				Kitchen::SyncFires(*cat, st, w.fires, [&](const std::string& s) { return Cooking::StationPlaces(kfx, s); });   // 15.12.2026 fire + food on the grate (also in test cells)
				// 14.12.2026: floating signal bubbles rejected by the user ("viel zu modern fuer Skyrim") - SyncIcon stays unused
			}
			{
				int day = static_cast<int>(std::floor(now / 24.0));
				if (day != g_r.soldDay) {
					g_r.soldDay = day;
					for (auto& m : g_r.menu) m.sold = 0;
					for (auto& g : g_r.guests) g.reserved = false;
				}
				if (day != g_r.specialDay) {  // a new day: the house picks a dish of the day unless the player chose one for today
					g_r.specialDay = day;
					bool keepSignature = g_r.specialByPlayer && !g_r.special.empty() && Skills::Rank("signature_dish") > 0;   // block 7
					if (keepSignature) {
						// Signature Dish: the player's own dish of the day stays until the player changes it
					} else if (!g_r.specialByPlayer || g_r.special.empty()) {
						auto menu = EffectiveMenu(*cat, st, Rules::ComputeEffects(*cat, st));
						std::vector<std::string> pool;
						for (auto& m : menu)
							if (m.dish != g_r.special) pool.push_back(m.dish);
						g_r.special = pool.empty() ? std::string{} : pool[Rng::Range(0, static_cast<int>(pool.size()) - 1)];
						if (!g_r.special.empty() && inside) Game::Notify(std::format("Dish of the day: {}", DishName(*cat, g_r.special)));
					}
					if (!keepSignature) g_r.specialByPlayer = false;
				}
			}
			if (CompleteBuilds(*cat, st, now, inside, false) > 0) {
				g_syncQueued = true;
				UI::RefreshIfOpen();
			}
			auto sig = UpgradeSig(st);
			if (sig != g_upgradeSig) {
				g_upgradeSig = sig;
				g_syncQueued = true;
			}
			if (inside && !g_wasInside) {
				AbsenceSim(*cat, st, now);
				g_syncQueued = true;
			}
			if (g_syncQueued.exchange(false)) SyncWorldNow(*cat, st);
			auto fx = Rules::ComputeEffects(*cat, st);
			{
				bool hoursOk = HoursOk(fx, std::fmod(now, 24.0));
				if (AutoOpen(st, fx)) {
					if (hoursOk && !g_r.open && !MenuHasDish(*cat, st, fx)) hoursOk = false;   // the staff does not open with an empty card
					if (g_r.open != hoursOk) {
						g_r.open = hoursOk;
						if (inside) Game::Notify(hoursOk ? "Your staff opens the restaurant." : "Closing time - your staff closes the restaurant.");
						LedgerUI::RefreshIfOpen();
					}
				} else if (g_r.open && !hoursOk) {  // solo: closing time ends the service; seated guests still finish
					g_r.open = false;
					auto [o, c] = Hours(fx);
					if (inside) Game::Notify(std::format("Closing time ({}:00) - no new guests. Seated guests finish their meal.", c));
					Log("Closing time.");
					LedgerUI::RefreshIfOpen();
				}
			}
			if (!inside) {
				if (g_wasInside || !g_r.guests.empty()) SettleAll(*cat, st, fx, now, "player left the restaurant");
				g_wasInside = false;
				return;
			}
			g_wasInside = true;
			g_r.lastSim = now;
			static int s_seatTick = 0;
			if (++s_seatTick % 10 == 1) World::RefreshSeats(WantedNow(fx, st));

			// ---- arrivals
			double hod = std::fmod(now, 24.0);
			bool canServe = CookHired(st) ? !g_r.menu.empty() : HasOrderable(*cat, st, fx);
			if (g_r.open && HoursOk(fx, hod) && canServe) {
				double rate = (1.5 + 0.45 * Rules::RenownRank(*cat, st)) * (1.0 + Num(fx, "guestDemandBonus", 0.0)) * g_t.arrivalMult;
				if (now < g_r.boostUntil) rate *= 1.3;
				if (BanquetNow(fx)) {
					rate *= 2.0;
					static double s_banquetDay = -1.0;
					if (double day = std::floor(now / 24.0); day != s_banquetDay) {
						s_banquetDay = day;
						Game::Notify("Fredas banquet: the hall is full tonight - more guests, better tips.");
						Log("Fredas banquet tonight.");
						logger::info("restaurant: banquet evening started");
					}
				}
				// 14.12.2026 (user): a bigger, further built restaurant gets really busy - more seats draw more guests
				rate *= 1.0 + 0.04 * (std::max)(0, SeatCap(fx) - 4);
				g_r.arrivalAcc = (std::min)(1.5, g_r.arrivalAcc + rate * dt * (0.5 + Rng::Uniform()));
				std::string why;
				if (g_r.arrivalAcc >= 1.0) {
					// groups (user 14.12.2026: by reputation LEVEL = renown rank, not the spendable points): from rank 3 "Hold Gossip"
					// guests come together and share one table; bigger groups with higher rank (rank 3: 2, rank 6: up to 3, rank 9: up to 4).
					// The seats (house stage) still limit them. Skill Full House: more often.
					int rr = Rules::RenownRank(*cat, st);
					double groupChance = rr >= 3 ? 0.08 * (rr - 2) + (Skills::Rank("full_house") > 0 ? Skills::Val("full_house", "groupChance", 0.2) : 0.0) : 0.0;
					int maxSize = (std::min)(4, 1 + rr / 3);
					int want = maxSize >= 2 && Rng::Chance((std::min)(0.7, groupChance)) ? 2 + static_cast<int>(Rng::Uniform() * (maxSize - 1) * 0.999) : 1;
					int got = 1;
					static int s_nextGroup = 1;
					if (want > 1) {
						g_spawnTable = GroupTable(fx, (std::min)(want, 4), got);
						if (!g_spawnTable || got < 2) g_spawnTable = 0, got = 1;
					}
					g_spawnGroup = got > 1 ? s_nextGroup++ : 0;
					int came = 0;
					for (int k = 0; k < got && Spawn(*cat, st, fx, now, why); ++k) ++came;
					g_spawnTable = 0;
					g_spawnGroup = 0;
					if (came) g_r.arrivalAcc -= 1.0;
					if (came > 1 && inside) {
						Game::Notify(std::format("A group of {} guests comes in and takes a table together.", came));
						Story::Emit("EV_GUEST_GROUP", { { "count", came } });
					}
				}
			}

			// ---- guests
			auto pc = RE::PlayerCharacter::GetSingleton();
			auto exitRef = World::Ref(w.exit);
			for (auto& g : g_r.guests) {
				auto a = ActorOf(g);
				if (!a || a->IsDead()) {
					g.phase = Phase::kLeaving;
					g.ticks = 1000;
					continue;
				}
				++g.ticks;
				// 17.12.2026: standing aside does not count towards walk timeouts / blocked checks
				if (GuestYield(g, static_cast<RE::Actor*>(a))) {
					--g.ticks;
					g.lastPos = a->GetPosition();
					g.stuck = 0;
					continue;
				}
				// 15.12.2026 (user): a rebuild (house stage / table change) can remove the chair a guest sits on - the guest stands up
				// and leaves (no reputation loss: it was the player's rebuild), never sits in the air
				if (g.phase != Phase::kWalking && g.phase != Phase::kLeaving && g.place.chair)
					if (auto ch = World::Ref(g.place.chair); !ch || ch->IsDisabled()) {
						Leave(st, g, "seat removed by a rebuild");
						continue;
					}
				// 16.12.2026 (user: Essensanimationen - Loeffel/Gabel vom Teller zum Mund): seated guests eat from their real plate
				if (auto ea = static_cast<RE::Actor*>(a)) {
					if (g.phase == Phase::kEating && !g.props.empty()) {
						RE::NiPoint3 plate{}, cup{};
						bool         havePlate = false;
						std::string  cut = "none";
						for (auto& it : g.items) {   // what stands on the table (delivered) decides spoon or fork
							auto d = cat->FindDish(it.dish);
							if (!d) continue;
							auto sh = Kitchen::ShapeFor(*d);
							if (sh == "deep") cut = "spoon";
							else if (sh == "flat" && cut != "spoon") cut = "fork";
						}
						for (std::size_t k = 0; k < g.props.size(); ++k) {
							auto r = World::Ref(g.props[k]);
							if (!r || !Kitchen::IsVesselBase(r->GetBaseObject())) continue;
							if (!havePlate) { plate = r->GetPosition(); havePlate = true; }
							else if (cup.x == 0.0f && cup.y == 0.0f) cup = r->GetPosition();
						}
						if (havePlate) EatAnim::Start(ea, plate, cut, cup);
					} else if (EatAnim::Active(ea))
						EatAnim::Stop(ea);
				}
				switch (g.phase) {
				case Phase::kWalking:
					{
						bool sitting = a->AsActorState()->GetSitSleepState() == RE::SIT_SLEEP_STATE::kIsSitting;
						// 16.12.2026: 2 s after arriving (3D and AI loaded) walk to the point beside the chair; the sit package
						// (alias) is given only there (Papyrus ApproachSeat)
						if (!sitting && g.approachPending && g.ticks >= g.walkAt && a->Is3DLoaded()) {
							g.approachPending = false;
							auto chair = World::Ref(g.place.chair);
							auto spot = RE::TESForm::LookupByID<RE::TESObjectREFR>(ApproachSpot(g.place.chair, g.place.table));
							// 16.12.2026 (user + modder friend: fixed ways): chairs on the door side are walked to directly, all others via
							// the front in front of the pass and the middle aisle at the table's height
							RE::TESObjectREFR* way1 = nullptr;   // door wall in front of the pass end
							RE::TESObjectREFR* way2 = nullptr;   // up beside the pass
							RE::TESObjectREFR* way3 = nullptr;   // pass front, start of the middle aisle
							RE::TESObjectREFR* way4 = nullptr;   // middle aisle at the table
							auto pass  = World::Get().passes.empty() ? nullptr : RE::TESForm::LookupByID<RE::TESObjectREFR>(*World::Get().passes.begin());
							auto entry = World::Ref(World::Get().entry);
							if (spot && pass && entry && chair) {
								auto sp = spot->GetPosition(), pp = pass->GetPosition(), ep = entry->GetPosition();
								bool doorSide = std::abs(sp.y - ep.y) < std::abs(sp.y - pp.y) && std::abs(sp.y - ep.y) < 120.0f;
								if (!doorSide && FixedRoutes()) {
									auto W = [&](float x, float y) { return RE::TESForm::LookupByID<RE::TESObjectREFR>(WayPoint(chair, x, y, sp.z)); };
									way1 = W(pp.x - 60.0f, ep.y + 40.0f);
									way2 = W(pp.x - 60.0f, pp.y - 100.0f);
									way3 = W(pp.x - 110.0f, pp.y);
									way4 = W(sp.x, pp.y);
								}
							}
							g.route.clear();
							g.netIdx.clear();
							g.routeI = 0;
							// 16.12.2026 marker network: shortest checked route from where he stands to a free entry side of his chair
							if (auto net = FixedRoutes() ? NetFor() : nullptr; net && chair) {
								auto cp = chair->GetPosition();
								std::vector<int> goals;
								// an entry point belongs to the chair it is NEAREST to (at 74 the side chair's point is close to the
								// top/bottom chair too - the guest must not walk to the neighbour's chair)
								for (std::size_t i = 0; i < net->pt.size(); ++i) {
									if (net->kind[i] != "seat") continue;
									float own = std::hypot(net->pt[i].x - cp.x, net->pt[i].y - cp.y);
									if (own > 100.0f) continue;
									bool mine = true;
									for (auto& se : World::Seats())
										if (se.chair != g.place.chair)
											if (auto oc = World::Ref(se.chair); oc && std::hypot(net->pt[i].x - oc->GetPosition().x, net->pt[i].y - oc->GetPosition().y) < own) { mine = false; break; }
									if (mine) goals.push_back(static_cast<int>(i));
								}
								int from = NetNearest(*net, a->GetPosition(), "door", 120.0f);
								if (from < 0) from = NetNearest(*net, a->GetPosition(), "g", 150.0f);
								bool held = g.leaveSlot >= 0;   // already in his walk alias since the spawn (waits standing)
								int slot = held ? g.leaveSlot : FreeLeaveSlot();
								float plen = 0.0f;
								auto path = (from >= 0 && !goals.empty() && slot >= 0) ? NetPath(*net, from, goals, NetBusy(), &plen) : std::vector<int>{};
								if (!path.empty()) {
									g.walkExtra = (std::max)(0, static_cast<int>(plen / 50.0f) + 15 - g_t.walkTimeout);
									// own marker chain: the route points (direction changes), the ones he already stands at left out
									std::vector<RE::NiPoint3> pts;
									auto sp0 = a->GetPosition();
									for (std::size_t q = 0; q < path.size(); ++q) {
										auto& pt = net->pt[static_cast<std::size_t>(path[q])];
										if (q + 1 < path.size() && std::hypot(pt.x - sp0.x, pt.y - sp0.y) < 100.0f) continue;
										pts.push_back(pt);
										g.netIdx.push_back(path[q]);
									}
									DropChain(g.chain);
									g.chain = MakeChain(pts, chair, nullptr);
									g.route = g.chain;
								}
								if (!g.route.empty()) {
									g.leaveSlot = slot;
									g.netWalk = true;
									// 16.12.2026 late (user's sketch: free middle aisle, cross lanes): the navmesh only leaves the lanes of
									// the sketch open, so ONE travel target is enough - the entry side of his own chair (last chain point).
									// The engine's path search can only take aisle + lane; no target change on the way (tests: patrol and
									// per-corner restarts stalled at corners)
									g.routeI = g.netBase = g.route.size() - 1;
									auto t0 = RE::TESForm::LookupByID<RE::TESObjectREFR>(g.route.back());
									Ctl("NetStart", static_cast<RE::Actor*>(a), t0, static_cast<std::int32_t>(kLeaveBase + slot));
									logger::info("restaurant: guest #{} walks the marker network to his chair ({} points, {:.0f} long, first {:.0f} {:.0f})", g.id, g.route.size(), plen,
									             t0 ? t0->GetPosition().x : 0.0f, t0 ? t0->GetPosition().y : 0.0f);
								} else
									logger::info("restaurant: guest #{}: no network route (start {}, {} chair sides) - old way", g.id, from, goals.size());
							}
							if (!g.netWalk) {
							Ctl("ApproachVia", static_cast<RE::Actor*>(a), way1, way2, way3, way4, spot, static_cast<RE::TESObjectREFR*>(chair),
							    static_cast<RE::TESObjectREFR*>(World::Ref(World::Get().exit)), static_cast<std::int32_t>(g.sitSlot));
							logger::info("restaurant: guest #{} walks to the spot beside the chair{}", g.id, way1 ? " (via the pass front and the middle aisle)" : " (door side, direct)");
							}
						}
						if (!sitting && !g.teleported && g.netWalk && !g.route.empty() && [&] {
							    auto lp = RE::TESForm::LookupByID<RE::TESObjectREFR>(g.route.back());
							    if (!lp) return true;
							    auto ap = a->GetPosition(), q = lp->GetPosition();
							    return std::hypot(ap.x - q.x, ap.y - q.y) < 90.0f;   // travel package radius 0; the sit package does the last bit
						    }()) {
							// the patrol reached the end of his chain (beside his chair): links / sit alias, walk alias off, sit down
							g.netWalk = false;
							g.netArrived = false;
							auto lastPt = g.route.empty() ? nullptr : RE::TESForm::LookupByID<RE::TESObjectREFR>(g.route.back());
							Ctl("NetSit", static_cast<RE::Actor*>(a), static_cast<RE::TESObjectREFR*>(World::Ref(g.place.chair)),
							    static_cast<RE::TESObjectREFR*>(World::Ref(World::Get().exit)), static_cast<std::int32_t>(g.sitSlot),
							    static_cast<std::int32_t>(g.leaveSlot >= 0 ? kLeaveBase + g.leaveSlot : -1), lastPt);
							g.leaveSlot = -1;
							g.atChair = -6;
							logger::info("restaurant: guest #{} reached his chair over the network - sits down", g.id);
						}
						if (!sitting && !g.teleported && !g.netWalk && g.routeI < g.route.size()) {
							auto t = RE::TESForm::LookupByID<RE::TESObjectREFR>(g.route[g.routeI]);
							auto ap = a->GetPosition();
							bool last = g.routeI + 1 >= g.route.size();
							if (!t || std::hypot(ap.x - t->GetPosition().x, ap.y - t->GetPosition().y) < (g.netWalk ? kNetAdvance : last ? 40.0f : 60.0f)) {
								g.routeI = g.netWalk ? NetSkip(g.route, g.routeI + 1, ap) : g.routeI + 1;
								if (g.netWalk && last) g.routeI = g.route.size();
								auto chair = World::Ref(g.place.chair);
								if (g.routeI < g.route.size())
								{
									auto nt = RE::TESForm::LookupByID<RE::TESObjectREFR>(g.route[g.routeI]);
									if (g.netWalk) {
										Ctl("NetNext", static_cast<RE::Actor*>(a), nt, static_cast<std::int32_t>(g.leaveSlot >= 0 ? kLeaveBase + g.leaveSlot : -1));
										logger::info("restaurant: guest #{} net point {}/{} -> {:.0f} {:.0f} (at {:.0f} {:.0f})", g.id, g.routeI + 1, g.route.size(),
										             nt ? nt->GetPosition().x : 0.0f, nt ? nt->GetPosition().y : 0.0f, ap.x, ap.y);
									}
									else Ctl("WalkTo", static_cast<RE::Actor*>(a), nt);
								}
								else if (chair && g.netWalk) {
									// the package stops within 128 of the chair side: the last bit is walked exactly (PathToReference
									// in NetSit), then links / sit alias, walk alias off, sit down
									g.netWalk = false;
									Ctl("NetSit", static_cast<RE::Actor*>(a), static_cast<RE::TESObjectREFR*>(chair),
									    static_cast<RE::TESObjectREFR*>(World::Ref(World::Get().exit)), static_cast<std::int32_t>(g.sitSlot),
									    static_cast<std::int32_t>(g.leaveSlot >= 0 ? kLeaveBase + g.leaveSlot : -1), t);
									g.leaveSlot = -1;
									g.atChair = -6;   // NetSit still walks the last bit - no extra "sit down again" before 10 s at the chair
									logger::info("restaurant: guest #{} reached his chair over the network - sits down", g.id);
								} else if (chair) {
									Ctl("ApproachSeat", static_cast<RE::Actor*>(a), static_cast<RE::TESObjectREFR*>(nullptr), static_cast<RE::TESObjectREFR*>(chair),
									    static_cast<RE::TESObjectREFR*>(World::Ref(World::Get().exit)), static_cast<std::int32_t>(g.sitSlot));
									logger::info("restaurant: guest #{} reached the end of the route - sits down", g.id);
								}
							}
						}
						// 15.12.2026 playthrough house 3: guests sometimes stand still in front of the door / a table for the whole
						// timeout - 6 ticks without 25 units of progress count as blocked (the player should not wait 40 s)
						if (!sitting && !g.teleported) {
							auto p = a->GetPosition();
							g.stuck = (g.ticks > g.walkAt && !g.approachPending && p.GetDistance(g.lastPos) < 25.0f) ? g.stuck + 1 : 0;
							// 16.12.2026 (test: 7 of 12 moved although they stood beside their chair): standing at the chair is not
							// "blocked" - the sit-down takes a moment; after 4 s there the chair is activated again, moved only at 20 s
							if (auto ch = g.netWalk ? nullptr : World::Ref(g.place.chair)) {
								auto cp = ch->GetPosition();
								if (std::hypot(p.x - cp.x, p.y - cp.y) < 130.0f) {
									if (++g.atChair == 4) {
										Ctl("ApproachSeat", static_cast<RE::Actor*>(a), static_cast<RE::TESObjectREFR*>(nullptr), static_cast<RE::TESObjectREFR*>(ch),
										    static_cast<RE::TESObjectREFR*>(World::Ref(World::Get().exit)), static_cast<std::int32_t>(g.sitSlot));
										logger::info("restaurant: guest #{} stands at the chair - sits down again", g.id);
									}
									g.stuck = g.atChair >= 20 ? 12 : 0;
								}
							}
							if (g.stuck == 0 || g.ticks <= g.walkAt) g.lastPos = p;
							if (g.stuck >= 12 && g.ticks <= g_t.walkTimeout + g.walkAt + g.walkExtra - 2) g.ticks = g_t.walkTimeout + g.walkAt + g.walkExtra - 1;   // 16.12.: 6 -> 12 (user: "mehr zurueckgesetzt, als dass sie laufen")
						}
						if (sitting) {
							// 16.12.2026 (user: a seated guest who had ordered got up and walked to another table; food stood at a
							// place where nobody sat). The chair he REALLY uses is asked from the game (occupied furniture). His
							// place follows it if it is a free guest seat; then sit alias + linked ref are set onto THAT chair and the
							// walk alias is cleared - no package left that could make him get up again.
							RE::FormID used = 0;
							if (auto h = a->GetOccupiedFurniture(); h) if (auto o = h.get()) used = o->GetFormID();
							bool ok = !used || used == g.place.chair;
							if (!ok) {
								for (auto& se : World::Seats()) {
									if (se.chair != used || se.staffOnly) continue;
									bool taken = false;
									for (auto& o : g_r.guests) if (&o != &g && o.place.chair == se.chair && o.place.marker == se.marker && o.phase != Phase::kLeaving) taken = true;
									if (taken) continue;
									logger::info("restaurant: guest #{} sat down on another chair ({:08X} instead of {:08X}) - his place follows him", g.id, used, g.place.chair);
									g.place = se;
									ok = true;
									break;
								}
							}
							if (ok || g.ticks - g.settleTick >= 6) {
								g.settleTick = g.ticks;
								Ctl("Settle", static_cast<RE::Actor*>(a), static_cast<RE::TESObjectREFR*>(World::Ref(g.place.chair)), static_cast<std::int32_t>(g.sitSlot),
								    static_cast<std::int32_t>(g.leaveSlot >= 0 ? kLeaveBase + g.leaveSlot : -1));
								g.netWalk = false;
								g.leaveSlot = -1;
								g.route.clear();
								g.routeI = 0;
								if (!ok) logger::info("restaurant: guest #{} sits on a chair that is not his ({:08X}) - his sit package sends him to his own", g.id, used);
							}
							if (ok) g.phase = Phase::kOrdering;
						}
						else if (g.ticks > g_t.walkTimeout + g.walkAt + g.walkExtra - 2 && !g.teleported) {
							// no navmesh / blocked path: put the guest BEHIND the chair (not into it), the sit package does the rest
							if (auto chair = World::Ref(g.place.chair)) {
								auto ap = a->GetPosition(), cp = chair->GetPosition();
								logger::info("restaurant: guest #{} was at {:.0f} {:.0f} ({:.0f} from the chair, {:.0f} from the start)", g.id, ap.x, ap.y,
								             std::hypot(ap.x - cp.x, ap.y - cp.y), ap.GetDistance(g.spawnPos));
								// 16.12.2026 review: to the free side spot (on the navmesh, chairs are never entered from behind);
								// behind the chair only where no side spot exists (benches)
								if (auto spot = RE::TESForm::LookupByID<RE::TESObjectREFR>(ApproachSpot(g.place.chair, g.place.table)))
									a->MoveTo(spot);
								else {
									a->MoveTo(chair);
									float ang = chair->GetAngleZ();
									auto  p = chair->GetPosition();
									a->SetPosition(RE::NiPoint3{ p.x - std::sin(ang) * 70.0f, p.y - std::cos(ang) * 70.0f, p.z + 5.0f }, true);
								}
							}
							// 15.12.2026 safety: no package evaluation in the same frame as the move (the actor's 3D/AI is being
							// rebuilt by MoveTo) - the next tick does it once the guest is loaded again
							g.teleported = true;
							if (g.netWalk) {   // out of the walk alias, the sit package takes over at the chair
								g.netWalk = false;
								g.leaveSlot = -1;
								g.route.clear();
								Ctl("NetSit", static_cast<RE::Actor*>(a), static_cast<RE::TESObjectREFR*>(World::Ref(g.place.chair)),
								    static_cast<RE::TESObjectREFR*>(World::Ref(World::Get().exit)), static_cast<std::int32_t>(g.sitSlot),
								    static_cast<std::int32_t>(g.leaveSlot >= 0 ? kLeaveBase + g.leaveSlot : -1), static_cast<RE::TESObjectREFR*>(nullptr));
								g.leaveSlot = -1;
							}
							logger::info("restaurant: guest #{} did not reach the seat - moved next to it", g.id);
						} else if (g.teleported && g.ticks == (g_t.walkTimeout + g.walkAt + g.walkExtra - 2) + 2) {
							if (a->Is3DLoaded()) a->EvaluatePackage(false, false);
						} else if (g.teleported && (g.ticks == (g_t.walkTimeout + g.walkAt + g.walkExtra - 2) + 6 || g.ticks == (g_t.walkTimeout + g.walkAt + g.walkExtra - 2) + 14)) {
							// still standing: ask the chair to seat the guest directly (Papyrus ObjectReference.Activate)
							if (auto chair = World::Ref(g.place.chair)) Ctl("SitNow", static_cast<RE::Actor*>(a), static_cast<RE::TESObjectREFR*>(chair));
						} else if (g.ticks > (g_t.walkTimeout + g.walkAt + g.walkExtra - 2) + 25) g.phase = Phase::kOrdering;  // eat standing rather than hang
						break;
					}
				case Phase::kOrdering:
					{
						auto label = g.place.label.empty() ? std::string("?") : g.place.label;
						if (ServersWorking(fx)) {   // a server walks over and takes the order (one table at a time)
							if (g.serverDue < 0.0) {
								Dispatch(fx, now, kWalkMin + kOrderMin, "taking the order at " + label, g.serverDue, &g, 0);   // all busy: the table waits
								break;
							}
							if (!ServerAtTable(g, now)) break;
							g.serverDue = -1.0;
						}
						auto& gt = TypeOf(g.type);
						std::string m;
						g.plan = PlanCourses(*cat, st, fx, gt);
						g.course = 0;
						if (g.group) {   // 14.12.2026 (user): a table orders the starter together (all or nobody); the dessert is each guest's own choice
							static std::map<int, bool> s_starter;
							bool has = !g.plan.empty() && g.plan.front() == "starter";
							auto [it, fresh] = s_starter.try_emplace(g.group, has);
							if (!fresh && it->second != has) {
								if (it->second) g.plan.insert(g.plan.begin(), "starter");
								else g.plan.erase(g.plan.begin());
							}
						}
						if (!CookHired(st) && g.plan.size() == 1) {
							// solo phase: the guest only says what kind of food they fancy; the player picks any dish
							std::vector<std::string> cats;
							for (auto& like : gt.likes)
								if (g_t.wishText.contains(like)) cats.push_back(like);
							if (cats.empty())
								for (auto& [k, v] : g_t.wishText) cats.push_back(k);
							g.wish = cats.empty() ? std::string{} : cats[Rng::Range(0, static_cast<int>(cats.size()) - 1)];
							g.hungry = true;
							auto wt = g_t.wishText.find(g.wish);
							m = std::format("{} ({}) is hungry - fancies {}.", gt.name, label, wt != g_t.wishText.end() ? wt->second : "anything good");
						} else {
							g.items = OrderCourse(*cat, st, fx, g);
							if (g.items.empty()) {
								Leave(st, g, "nothing on the menu board");
								Log(std::format("A {} left - nothing on the menu board could be ordered.", gt.name));
								break;
							}
							Reserve(g, +1);
							m = std::format("{} ({}) orders {}.", gt.name, label, ItemsText(*cat, g.items));
						}
						OrderHints(*cat, st, g);
						Story::Emit("EV_GUEST_ORDER", { { "hungry", g.hungry } });
						if (inside) Sfx(kSfxOrder);   // 14.12.2026 order signal: a cup tapped on the table
						g.phase = Phase::kWaiting;
						g.orderedAt = now;
						g.ticks = 0;
						Game::Notify(m);
						Log(m);
						LedgerUI::RefreshIfOpen();
						break;
					}
				case Phase::kWaiting:
					{
						double waited = (now - g.orderedAt) * 60.0;
						if (!g.hungry && !g.onTray && g.ticks == 3) CookMissing(*cat, st, fx, g);
						if (g.hungry) {
							if (waited > Patience(g)) {
								Leave(st, g, "nobody served");
								++g_r.lost;
								double loss = TypeOf(g.type).repMult;   // 14.12.2026: an annoyed noble costs more than a farmhand
								st.reputation = (std::max)(0.0, st.reputation - loss);
								st.Touch();
								Story::Emit("EV_GUEST_ANGRY", { { "type", g.type } });
								auto m = std::format("A {} got tired of waiting and left annoyed (-{:.1f} reputation).", TypeOf(g.type).name, loss);
								Game::Notify(m);
								Log(m);
								LedgerUI::RefreshIfOpen();
							}
						} else if (g.onTray && g.serverDue > 0.0) {
							// a server is carrying the plate over (walk to the pass, plate, walk to the table)
							if (ServerAtTable(g, now)) {
								g.serverDue = -1.0;
								Deliver(*cat, st, g, now, "Your server");
								LedgerUI::RefreshIfOpen();
							}
						} else if (g.onTray && !ServersWorking(fx)) {
							// the player carries this plate: delivered by activating the guest (no auto delivery)
						} else if (!g.onTray && ServersWorking(fx) && FoodReady(st, g) && HoldForTable(st, g, now, waited)) {
							// the table mates' food is still cooking - the whole table is served in one walk
						} else if (!g.onTray && ServersWorking(fx) && HasFreeServer(fx, now) && TakeItems(*cat, st, g).empty()) {
							g.onTray = true;
							Dispatch(fx, now, 2.0 * kWalkMin + kServeMin, "bringing food to " + g.place.label, g.serverDue, &g, 1);
							LedgerUI::RefreshIfOpen();
						} else if (waited > Patience(g)) {
							Leave(st, g, "waited too long");
							++g_r.lost;
							double loss = TypeOf(g.type).repMult;
							st.reputation = (std::max)(0.0, st.reputation - loss);
							st.Touch();
							Story::Emit("EV_GUEST_ANGRY", { { "type", g.type } });
							auto m = std::format("A {} got tired of waiting for the food and left annoyed (-{:.1f} reputation).", TypeOf(g.type).name, loss);
							Game::Notify(m);
							Log(m);
							LedgerUI::RefreshIfOpen();
						}
						break;
					}
				case Phase::kEating:
					// the vanilla eating idle holds its own bread/food prop - only without our eating animation
					// 16.12.: Skyrim's own seated eating animations (props swapped in EatAnim). guests.json "eatIdle": "soup" = the soup
					// scene at the table (ChairEatingSoupStart), otherwise the normal seated eating (bowl in the lap)
					// 17.12. (user: "Essensanimationen laufen nicht"; log: the props were loaded but nobody spooned): Papyrus PlayIdle goes
					// through the idle selection and the sit package's own idles win. The animation event is now sent straight into
					// the behaviour graph (main thread), the result is logged - soup scene first, the normal seated eating as fallback
					// 17.12. (user: "das ist Brot ... die falschen Animationen"; "die Animation muesste durchgaengig laufen"): the soup scene
					// event is taken but shows nothing on our chairs. Skyrim's seated eating (ChairEatingStart) does play - our guests
					// get Skyrim's own soup animation files in its place through OAR (SoupEating, guest rank 5 in EE_StaffFaction) and
					// the bread becomes the soup spoon (EatAnim::SwapProps). Sent again every 8 s; refused while the loop still runs
					if (g.ticks % 8 == 3)
						if (auto ea = static_cast<RE::Actor*>(a); ea && ea->AsActorState()->GetSitSleepState() == RE::SIT_SLEEP_STATE::kIsSitting) {
							bool ok = ea->NotifyAnimationGraph("ChairEatingStart");
							if (g.ticks < 40) logger::info("restaurant: guest #{} seated eating (soup via OAR): {}", g.id, ok);
						}
					{   // 15.12.2026 (checklist 47 A): the food gets visibly less while the guest eats (vessels keep their size)
						double span = g.eatUntil - g.servedAt;
						double prog = span > 0.0 ? (now - g.servedAt) / span : 0.0;
						int    step = prog >= 0.8 ? 2 : prog >= 0.5 ? 1 : 0;
						if (step > g.eatStep) {
							g.eatStep = step;
							float sc = step == 2 ? 0.5f : 0.75f;
							for (std::size_t k = 1; k < g.props.size(); ++k)
								if (auto r = World::Ref(g.props[k]); r && !Kitchen::IsVesselBase(r->GetBaseObject())) ScaleRef(r, sc);
						}
					}
					if (now >= g.eatUntil) {
						bool more = g.course + 1 < static_cast<int>(g.plan.size());
						Pay(*cat, st, fx, g, (g.servedAt - g.orderedAt) * 60.0, true, !more);
						{   // 14.12.2026 (user): plate and cup always have to be cleared - also after the last course (the guest has paid
							// and finishes the drink until then; clearing the last vessel lets them leave)
							// the food is eaten: the used plate and cup stay until the table is cleared (14.12.2026: real vessels)
							{
								std::vector<RE::FormID> keep;
								for (std::size_t k = 0; k < g.props.size(); ++k) {
									auto r = World::Ref(g.props[k]);
									bool vessel = k == 0 || (r && Kitchen::IsVesselBase(r->GetBaseObject()));
									if (vessel) keep.push_back(g.props[k]);
									else DeleteRef(g.props[k]);
								}
								g.props = std::move(keep);
							}
							g.phase = Phase::kCourseDone;
							g.doneAt = now;
							g.ticks = 0;
							if (!ServersWorking(fx)) {
								if (more)
									Game::Notify(std::format("{} ({}) has finished the {} - clear the table, then they order the next course.", TypeOf(g.type).name, g.place.label, g.plan[g.course]));
								else
									Game::Notify(std::format("{} ({}) has paid - clear the table.", TypeOf(g.type).name, g.place.label));
								Game::PlayUISound("UIQuestUpdate");
							}
						}
						LedgerUI::RefreshIfOpen();
					}
					break;
				case Phase::kCourseDone:
					{
						if (g.groupHold || g.groupDone) {   // cleared, waits for the table (also released when someone else left)
							if (g.groupHold && ++g.ticks % 5 == 0) ReleaseGroup(*cat, st, fx, g.group, now, "The table");
							break;
						}
						double waited = (now - g.doneAt) * 60.0;
						if (ServersWorking(fx) && g.serverDue > 0.0) {
							if (ServerAtTable(g, now)) {
								g.serverDue = -1.0;
								ClearTable(*cat, st, fx, g, now, "Your server");
								LedgerUI::RefreshIfOpen();
							}
						} else if (ServersWorking(fx) && Dispatch(fx, now, 2.0 * kWalkMin + kClearMin, "clearing " + g.place.label, g.serverDue, &g, 2)) {
							// walk over, clear, carry the plates to the sink
						} else if (g.course + 1 >= static_cast<int>(g.plan.size()) && waited > Patience(g)) {
							Leave(st, g, "paid, left the table uncleared");   // last course: they just go (no penalty), the dishes go to the sink
							LedgerUI::RefreshIfOpen();
						} else if (waited > Patience(g) * (Skills::Rank("quick_hands") > 0 ? Skills::Val("quick_hands", "clearPatienceMult", 2.0) : 1.0)) {
							Leave(st, g, "table never cleared");
							st.reputation = (std::max)(0.0, st.reputation - 0.5);
							st.Touch();
							auto m = std::format("A {} waited too long for the table to be cleared and left without a further course (-0.5 reputation).", TypeOf(g.type).name);
							Game::Notify(m);
							Log(m);
							LedgerUI::RefreshIfOpen();
						}
						break;
					}
				case Phase::kLeaving:
					break;
				}
			}
			// ---- leaving guests vanish at the exit
			for (auto it = g_r.guests.begin(); it != g_r.guests.end();) {
				bool gone = false;
				if (it->phase == Phase::kLeaving) {
					auto a = ActorOf(*it);
					// 16.12.2026 (user: getting up goes forward into the table, they stick on the chair/table): once standing,
					// a guest still at the table is put just behind the chair (away from the table) before walking off
					if (a && !it->stoodClear && it->ticks >= 1 && a->AsActorState()->GetSitSleepState() == RE::SIT_SLEEP_STATE::kNormal) {
						it->stoodClear = true;
						auto chair = RE::TESForm::LookupByID<RE::TESObjectREFR>(it->place.chair);
						auto table = RE::TESForm::LookupByID<RE::TESObjectREFR>(it->place.table);
						if (chair && table) {
							auto cp = chair->GetPosition(), tp = table->GetPosition(), ap = a->GetPosition();
							float dx = cp.x - tp.x, dy = cp.y - tp.y, l = std::hypot(dx, dy);
							if (l > 1.0f && std::hypot(ap.x - tp.x, ap.y - tp.y) < l + 20.0f) {
								RE::NiPoint3 out{ cp.x + dx / l * 60.0f, cp.y + dy / l * 60.0f, ap.z };
								a->SetPosition(out, true);
								logger::info("restaurant: guest #{} stood up into the table - put behind the chair", it->id);
							}
						}
					}
					gone = !a || it->ticks > g_t.leaveTimeout || (exitRef && a->GetPosition().GetDistance(exitRef->GetPosition()) < 150.0f);
				}
				if (gone) {
					Despawn(*it);
					it = g_r.guests.erase(it);
				} else ++it;
			}
			FlushNotify(now, false);
			{   // 14.12.2026: refresh the HUD line "wants to order / clear the table" when a guest's state changes
				static std::size_t lastSig = 0;
				std::size_t sig = g_r.guests.size();
				for (auto& g : g_r.guests) sig = sig * 31 + static_cast<std::size_t>(g.phase) * 7 + g.hungry * 3 + g.onTray + g.id * 131;
				if (sig != lastSig) {
					lastSig = sig;
					GardenUI::UpdateHud();
				}
			}
		}

		void Heartbeat()
		{
			std::thread([] {
				for (;;) {
					Area::WaitHome();   // 18.12.2026: only while the player is at home; everything settles by game time on return
					std::this_thread::sleep_for(std::chrono::milliseconds(1000));
					if (!g_running || !Area::Home() || g_tickQueued.exchange(true)) continue;
					SafeTask("restaurant tick", [] { Tick(); });
				}
			}).detach();
		}

		// closing by hand = safety net: every guest leaves (annoyed if not served yet), order slip and carried plate are reset
		void CloseAndReset(State& st)
		{
			if (auto c = Data::Get()) Kitchen::AfterClose(*c, st);   // 14.12.2026: replace broken plates after closing time
			int angry = 0;
			for (auto& g : g_r.guests) {
				if (g.phase == Phase::kLeaving) continue;
				if (!g.served) ++angry;
				Leave(st, g, "closed");
			}
			g_slip = 0;
			if (angry) {
				st.reputation = (std::max)(0.0, st.reputation - angry);
				st.Touch();
				auto m = std::format("You closed the restaurant - {} guest(s) leave annoyed (-{} reputation).", angry, angry);
				Game::Notify(m);
				Log(m);
			}
			GardenUI::UpdateHud();
		}

		// solo serving: the guest of the order slip / carried plate (validated: still waiting, not served); caller holds st.lock
		// after one guest of a table is served: the slip moves on to the next open order at the same table
		void NextAtTable(const Guest& done)
		{
			if (g_slip != done.id) return;
			g_slip = 0;
			for (auto& o : g_r.guests)
				if (&o != &done && o.phase == Phase::kWaiting && !o.served && !o.hungry && !o.place.label.empty() && o.place.label == done.place.label) {
					g_slip = o.id;
					return;
				}
		}

		Guest* SlipGuest()
		{
			for (auto& g : g_r.guests)
				if (g.phase == Phase::kWaiting && !g.served && g.onTray && !g.hungry) {  // a carried plate always wins (also after loading)
					g_slip = g.id;
					return &g;
				}
			if (!g_slip) return nullptr;
			for (auto& g : g_r.guests)
				if (g.id == g_slip && g.phase == Phase::kWaiting && !g.served && !g.hungry) return &g;
			g_slip = 0;
			return nullptr;
		}

		// 14.12.2026 menu card: the used plates of a finished course are cleared (player, or a server); then the next course is ordered
		void NextCourse(const Catalog& cat, State& st, const Effects& fx, Guest& g, double now, const char* by);
		// everyone at the table cleared (or gone) -> they order the next course together; who has no further course stays seated
		// until the whole table is finished, then they leave together
		void ReleaseGroup(const Catalog& cat, State& st, const Effects& fx, int group, double now, const char* by)
		{
			std::vector<Guest*> at;
			for (auto& m : g_r.guests)
				if (m.group == group && m.phase != Phase::kLeaving) at.push_back(&m);
			for (auto* m : at)
				if (!m->groupHold && !m->groupDone) return;   // someone still eats or waits for clearing
			bool anyMore = false;
			for (auto* m : at)
				if (m->groupHold && m->course + 1 < static_cast<int>(m->plan.size())) anyMore = true;
			for (auto* m : at) {
				if (!m->groupHold) continue;
				m->groupHold = false;
				if (m->course + 1 < static_cast<int>(m->plan.size()))
					NextCourse(cat, st, fx, *m, now, by);
				else if (anyMore) {
					m->groupDone = true;   // no dessert for this one - keeps the others company
					++m->course;
				} else
					NextCourse(cat, st, fx, *m, now, by);   // -> leaves
			}
			if (!anyMore)
				for (auto* m : at)
					if (m->groupDone && m->phase != Phase::kLeaving) Leave(st, *m, "the table leaves together");
		}

		void ClearTable(const Catalog& cat, State& st, const Effects& fx, Guest& g, double now, const char* by)
		{
			if (g.groupHold || g.groupDone) {
				Game::Notify(std::format("This guest at {} is waiting for the rest of the table.", g.place.label));
				return;
			}
			bool byHand = std::string_view(by) == "You";
			if (byHand) {   // 14.12.2026 (user): one plate + one cup per trip - plates to the sink, cups to the bar sink
				std::vector<Kitchen::Plate> take;
				bool hp = Kitchen::CarriedPlates() > 0, hc = Kitchen::CarriedCups() > 0;
				for (auto it = g.plates.begin(); it != g.plates.end();) {
					bool cup = it->shape == "cup";
					if (cup ? !hc : !hp) {
						take.push_back(*it);
						(cup ? hc : hp) = true;
						it = g.plates.erase(it);
					} else
						++it;
				}
				if (take.empty() && !g.plates.empty()) {
					Game::Notify("Your hands are full - put the used dishes down at the sink first.");
					return;
				}
				for (auto& p : take) {   // the matching vessel leaves the table
					bool cup = p.shape == "cup";
					for (auto k = g.props.begin(); k != g.props.end(); ++k) {
						auto r = World::Ref(*k);
						auto b = r ? r->GetBaseObject() : nullptr;
						if (b && Kitchen::IsVesselBase(b) && Kitchen::IsCupBase(b) == cup) {
							DeleteRef(*k);
							g.props.erase(k);
							break;
						}
					}
				}
				bool hasP = std::ranges::any_of(take, [](auto& p) { return p.shape != "cup"; }), hasC = std::ranges::any_of(take, [](auto& p) { return p.shape == "cup"; });
				std::string why;
				Kitchen::CarryDirty(take, why);
				auto left = g.plates.size();
				Game::Notify(std::format("You carry the used {}{} - {}.{}", hasP ? "plate" : "", hasP && hasC ? " and cup" : hasC ? "cup" : "",
					hasP && hasC ? "plate to the sink, cup to the bar sink" : hasP ? "to the sink" : "to the bar sink",
					left ? std::format(" {} more on the table.", left) : std::string{}));
				GardenUI::UpdateHud();
				if (left) return;   // the table is cleared once everything is gone
			} else
				Kitchen::ToDirty(g.plates);
			for (auto id : g.props) DeleteRef(id);
			g.props.clear();
			Story::Emit("EV_TABLE_CLEARED", { { "by", by } });
			if (g.group) {   // 14.12.2026 (user): the table orders the next course together, once everyone is cleared
				g.groupHold = true;
				g.ticks = 0;
				ReleaseGroup(cat, st, fx, g.group, now, by);
				return;
			}
			NextCourse(cat, st, fx, g, now, by);
		}

		void NextCourse(const Catalog& cat, State& st, const Effects& fx, Guest& g, double now, const char* by)
		{
			++g.course;
			g.items = OrderCourse(cat, st, fx, g);
			if (g.items.empty()) {
				Leave(st, g, "visit finished");
				Log(std::format("{} cleared {}. The {} is satisfied and leaves.", by, g.place.label, TypeOf(g.type).name));
				return;
			}
			Reserve(g, +1);
			g.served = g.onTray = g.hungry = false;
			g.phase = Phase::kWaiting;
			g.orderedAt = now;
			g.ticks = 0;
			auto m = std::format("{} cleared {}. Next course: {} orders {}.", by, g.place.label, TypeOf(g.type).name, ItemsText(cat, g.items));
			Game::Notify(m);
			OrderHints(cat, st, g);
			Log(m);
		}

		// ------------------------------------------------------------------------------------------- activation
		class ActivateSink : public RE::BSTEventSink<RE::TESActivateEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESActivateEvent* e, RE::BSTEventSource<RE::TESActivateEvent>*) override
			{
				if (!e || !e->objectActivated || !e->actionRef || !e->actionRef->IsPlayerRef()) return RE::BSEventNotifyControl::kContinue;
				auto id = e->objectActivated->GetFormID();
				auto& w = World::Get();
				if (w.passes.contains(id)) {  // warming pass: pick up / put back the plate of the taken order
					SafeTask("restaurant pass", [] {
						auto  cat = Data::Get();
						auto& st = State::Get();
						bool  ledger = false;
						{
							std::scoped_lock l(st.lock);
							auto g = SlipGuest();
							if (Kitchen::CarriedPlates() + Kitchen::CarriedCups() > 0 && g && !g->onTray) {
								Game::Notify("Your hands are full of dirty dishes - put them away at the sink first.");
								g = nullptr;
							} else if (!g) ledger = true;
							else if (g->onTray && !g->served) {
								// 14.12.2026 (user): one plate + one cup per trip - fetch the next, or put the whole order back
								auto hand = ItemsAt(*g, 1);
								if (!hand.empty()) {
									if (ItemsAt(*g, 2).empty()) {
										RefundItems(st, *g);
										Game::Notify(std::format("You put the order for {} back on the pass.", g->place.label));
									} else
										Game::Notify(std::format("Bring the {} to {} first.", ItemsText(*cat, hand), g->place.label));
								} else if (HandNext(*cat, *g))
									Game::Notify(CarryMsg(*cat, *g));
							} else {
								auto why = TakeItems(*cat, st, *g);
								if (why.empty()) {
									g->onTray = true;
									for (auto& it : g->items) it.where = 0;
									HandNext(*cat, *g);
									Game::Notify(CarryMsg(*cat, *g));
								} else
									Game::Notify(why);
							}
							LedgerUI::RefreshIfOpen();
						}
						GardenUI::UpdateHud();
						if (ledger) LedgerUI::Open("orders");
					});
					return RE::BSEventNotifyControl::kContinue;
				}
				// 14.12.2026 (user): water bucket -> water cask. Without a placed water cask the kitchen sink takes the water
				// (only when no dirty dishes are in your hands).
				if (w.waterCasks.contains(id) || (w.waterCasks.empty() && w.sinks.contains(id) && Kitchen::CarriedPlates() + Kitchen::CarriedCups() == 0 &&
						(Water::HasBucket() || (!Kitchen::Washing() && Kitchen::DirtyCount() == 0 && !Kitchen::SinkReady())))) {
					SafeTask("restaurant water cask", [] {
						Game::Notify(Water::Pour());
						Sfx(kSfxWash);
						GardenUI::UpdateHud();
						LedgerUI::RefreshIfOpen();
					});
					return RE::BSEventNotifyControl::kContinue;
				}
				if (w.sinks.contains(id)) {   // 14.12.2026 (user): no page - all dishes in + wash, when done clean dishes out
					SafeTask("restaurant sink", [] {
						auto  cat = Data::Get();
						auto& st = State::Get();
						std::scoped_lock l(st.lock);
						auto fx = Rules::ComputeEffects(*cat, st);
						bool bar = !World::Get().barSinks.empty() && Kitchen::BarSinkSlots(fx) > 0;
						std::vector<std::string> said;
						if (auto m = Kitchen::PutAtSink(!bar); !m.empty()) { said.push_back(m); Story::Emit("EV_PLATE_PUT"); Sfx(kSfxOrder); }
						if (auto m = Kitchen::TakeOutSink(); !m.empty()) said.push_back(m);
						if (!Kitchen::Washing() && Kitchen::DirtyCount() > 0) {
							auto m = Kitchen::StartWash(fx, Game::GameHours());
							if (m.starts_with("Washing") || m.starts_with("Rinsing")) { Story::Emit("EV_WASH_START"); Sfx(kSfxWash); }
							if (m != "Nothing to wash.") said.push_back(m);
						} else if (said.empty() && Kitchen::Washing()) said.push_back(Kitchen::StartWash(fx, Game::GameHours()));   // "The sink is busy ..."
						if (said.empty()) said.push_back("The sink is empty.");
						std::string all;
						for (auto& s : said) all += (all.empty() ? "" : " ") + s;
						Game::Notify(all);
						Kitchen::UpdateVisuals(World::Get().sinks, World::Get().warmTables, World::Get().barSinks, World::Get().platings);
						GardenUI::UpdateHud();
						LedgerUI::RefreshIfOpen();
					});
					return RE::BSEventNotifyControl::kContinue;
				}
				if (w.barSinks.contains(id)) {   // 14.12.2026 (user): the same for cups at the bar sink
					SafeTask("restaurant bar sink", [] {
						auto  cat = Data::Get();
						auto& st = State::Get();
						std::scoped_lock l(st.lock);
						auto fx = Rules::ComputeEffects(*cat, st);
						std::vector<std::string> said;
						if (auto m = Kitchen::PutAtBarSink(); !m.empty()) { said.push_back(m); Story::Emit("EV_CUP_PUT"); Sfx(kSfxOrder); }
						if (auto m = Kitchen::TakeOutBarSink(); !m.empty()) said.push_back(m);
						if (!Kitchen::BarWashing()) {
							auto m = Kitchen::StartBarWash(fx, Game::GameHours());
							if (m.starts_with("Rinsing")) { Sfx(kSfxWash); said.push_back(m); }
							else if (said.empty()) said.push_back(m == "No cups to wash." ? std::string("The bar sink is empty.") : m);
						} else if (said.empty()) said.push_back(Kitchen::StartBarWash(fx, Game::GameHours()));   // "The bar sink is busy ..."
						std::string all;
						for (auto& s : said) all += (all.empty() ? "" : " ") + s;
						Game::Notify(all);
						Kitchen::UpdateVisuals(World::Get().sinks, World::Get().warmTables, World::Get().barSinks, World::Get().platings);
						GardenUI::UpdateHud();
						LedgerUI::RefreshIfOpen();
					});
					return RE::BSEventNotifyControl::kContinue;
				}
				if (w.platings.contains(id)) {   // 15.12.2026 user: finished parts -> "Essen fertig" right away; nothing finished -> its page
					SafeTask("restaurant plating", [] {
						std::string m;
						{
							auto  cat = Data::Get();
							auto& st = State::Get();
							std::scoped_lock l(st.lock);
							m = Kitchen::PlateReady(*cat, st);
						}
						if (m.empty()) {
							LedgerUI::Open("plating");
							return;
						}
						Game::Notify(m);
						Story::Emit("EV_PLATE_SET");
						Sfx(kSfxOrder);
						Kitchen::UpdateVisuals(World::Get().sinks, World::Get().warmTables, World::Get().barSinks, World::Get().platings);
						LedgerUI::RefreshIfOpen();
					});
					return RE::BSEventNotifyControl::kContinue;
				}
				if (w.warmTables.contains(id)) {   // 14.12.2026 (user: every device its own menu): fire + reheat on the table's own page
					LedgerUI::Open("warm");
					return RE::BSEventNotifyControl::kContinue;
				}
				const char* tab = w.ledgers.contains(id) ? "staff" : w.boards.contains(id) ? "menu" : w.iceCellars.contains(id) ? "icecellar" :
								  w.platings.contains(id) ? "plating" : w.designs.contains(id) ? "design" : w.suppliers.contains(id) ? "supplier" :
								  w.cellarArchitects.contains(id) ? "cellarbuild" : w.architects.contains(id) ? "architect" : nullptr;

				if (tab) {
					LedgerUI::Open(tab);
					return RE::BSEventNotifyControl::kContinue;
				}
				SafeTask("restaurant activate", [id] {
					auto  cat = Data::Get();
					auto& st = State::Get();
					{
						std::scoped_lock l(st.lock);
						for (auto& g : g_r.guests) {
							if (g.ref == id && g.phase == Phase::kCourseDone) {
								ClearTable(*cat, st, Rules::ComputeEffects(*cat, st), g, Game::GameHours(), "You");
								Game::PlayUISound("UIMenuOK");
								LedgerUI::RefreshIfOpen();
								continue;
							}
							if (g.ref != id || g.phase != Phase::kWaiting) continue;
							// 15.12.2026 (user): guests at one table are ONE table to serve - talking to any of them handles the table's open order
							if (auto b = SlipGuest(); b && b != &g && b->place.label == g.place.label && !g.place.label.empty()) {
								if (b->onTray) {
									auto hand = ItemsAt(*b, 1);
									if (hand.empty()) { Game::Notify(std::format("The next dish for {} is waiting at the warming pass.", b->place.label)); continue; }
									PlaceProps(*cat, *b, true);
									Game::PlayUISound("UIMenuOK");
									if (auto rest = ItemsAt(*b, 0).size()) {
										Game::Notify(std::format("You serve the {}. {} more waiting at the pass.", ItemsText(*cat, hand), rest));
										Story::Emit("EV_SERVE_TRIP");
									} else {
										Deliver(*cat, st, *b, Game::GameHours(), "You");
										NextAtTable(*b);
									}
									GardenUI::UpdateHud();
									LedgerUI::RefreshIfOpen();
								} else
									Game::Notify(std::format("Order of {}: {}.", b->place.label, ItemsText(*cat, b->items)));
								continue;
							}
							if (g.onTray) {  // carrying this guest's plate (+ cup) -> set it down; the order is served once everything is there
								auto hand = ItemsAt(g, 1);
								if (hand.empty()) {
									Game::Notify(std::format("The next dish for {} is waiting at the warming pass.", g.place.label));
									continue;
								}
								PlaceProps(*cat, g, true);
								Game::PlayUISound("UIMenuOK");
								if (auto rest = ItemsAt(g, 0).size()) {
									Game::Notify(std::format("You serve the {}. {} more waiting at the pass.", ItemsText(*cat, hand), rest));
									Story::Emit("EV_SERVE_TRIP");
								} else {
									Deliver(*cat, st, g, Game::GameHours(), "You");
									NextAtTable(g);
								}
								GardenUI::UpdateHud();
								LedgerUI::RefreshIfOpen();
							} else if (auto busy = SlipGuest(); busy && busy != &g) {
								Game::Notify(std::format("You are already handling the order of {} ({}). Serve it first.", TypeOf(busy->type).name, busy->place.label));
							} else if (g.hungry) {  // take the order: the guest picks a dish from the menu
								auto fx = Rules::ComputeEffects(*cat, st);
								auto items = PickOrder(*cat, st, fx, TypeOf(g.type), g.plan.empty() ? std::string{} : g.plan[(std::min)(g.course, static_cast<int>(g.plan.size()) - 1)]);
								if (items.empty()) {
									Game::Notify("Nothing on the menu is ready. Cook something first (warming pass).");
								} else {
									g.items = std::move(items);
									g.hungry = false;
									Reserve(g, +1);
									g_slip = g.id;
									auto m = std::format("Order taken at {}: {}", g.place.label, ItemsText(*cat, g.items));
									// the whole table orders at once (one table = one order to handle)
									for (auto& o : g_r.guests) {
										if (&o == &g || o.phase != Phase::kWaiting || !o.hungry || o.place.label != g.place.label) continue;
										auto more = PickOrder(*cat, st, fx, TypeOf(o.type), o.plan.empty() ? std::string{} : o.plan[(std::min)(o.course, static_cast<int>(o.plan.size()) - 1)]);
										if (more.empty()) continue;
										o.items = std::move(more);
										o.hungry = false;
										Reserve(o, +1);
										m += ", " + ItemsText(*cat, o.items);
									}
									m += ".";
									Game::Notify(m);
									Log(m);
									LedgerUI::RefreshIfOpen();
								}
							} else if (!g.served) {  // order already taken (e.g. after loading): pick the slip up again
								g_slip = g.id;
								Game::Notify(std::format("Order: {} wants {}.", g.place.label, ItemsText(*cat, g.items)));
							}
						}
					}
					GardenUI::UpdateHud();
				});
				return RE::BSEventNotifyControl::kContinue;
			}
		};
		ActivateSink g_activate;
		// guests are no vendors/quest givers: talking to one only serves/takes the order -> close the vanilla dialogue at once
		class DialogueSink : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* e, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				if (!e || !e->opening || e->menuName != RE::DialogueMenu::MENU_NAME) return RE::BSEventNotifyControl::kContinue;
				auto mtm = RE::MenuTopicManager::GetSingleton();
				auto who = mtm ? mtm->speaker.get() : RE::NiPointer<RE::TESObjectREFR>{};
				if (!who) return RE::BSEventNotifyControl::kContinue;
				auto id = who->GetFormID();
				SafeTask("restaurant dialogue", [id] {
					bool ours = false;
					{
						auto& st = State::Get();
						std::scoped_lock l(st.lock);
						for (auto& g : g_r.guests) ours |= g.ref == id;
					}
					if (ours)
						if (auto q = RE::UIMessageQueue::GetSingleton()) q->AddMessage(RE::DialogueMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kHide, nullptr);
				});
				return RE::BSEventNotifyControl::kContinue;
			}
		};
		DialogueSink g_dialogue;
		bool         g_sinkRegistered = false;

		// ------------------------------------------------------------------------------------------- settings
		void LoadTuning()
		{
			g_t = Tuning{};
			// levels.json -> restaurant
			try {
				std::ifstream f(Data::Directory() / "levels.json");
				if (f) {
					auto j = json::parse(f, nullptr, true, true);
					Addons::Overlay(j, "data/levels.json");
					auto r = j.value("restaurant", json::object());
					if (auto oh = r.find("openingHours"); oh != r.end() && oh->is_object())
						for (auto& [k, v] : oh->items())
							if (k.starts_with("house_") && v.is_array() && v.size() == 2) g_t.hours[std::atoi(k.c_str() + 6)] = { v[0].get<int>(), v[1].get<int>() };
					auto mix = r.value("orderMix", json::object());
					g_t.drinkChance = JNum(mix, "drink", 0.6);
					g_t.dessertChance = JNum(mix, "dessert", 0.3);
					if (auto e = r.find("eatMinutes"); e != r.end() && e->is_array() && e->size() == 2) g_t.eatMin = (*e)[0].get<double>(), g_t.eatMax = (*e)[1].get<double>();
					if (auto e = r.find("eatIdle"); e != r.end() && e->is_string()) g_t.eatIdle = e->get<std::string>();
					auto carry = r.value("carryOrders", json::object());
					g_t.trayStart = static_cast<int>(JNum(carry, "start", 2));
					g_t.trayBig = static_cast<int>(JNum(carry, "servingTray", 4));
					if (auto tp = r.find("tipPercent"); tp != r.end() && tp->is_array() && tp->size() == 2) g_t.tipMin = (*tp)[0].get<double>(), g_t.tipMax = (*tp)[1].get<double>();
					for (auto& t : r.value("guestTypes", json::array())) {
						GuestType gt;
						gt.id = t.value("id", "");
						gt.name = t.value("name", gt.id);
						gt.share = JNum(t, "share", 0.1);
						gt.goldMult = JNum(t, "goldMult", 1.0);
						gt.repMult = JNum(t, "repMult", 1.0);
						gt.tipMult = JNum(t, "tipMult", 1.0);
						gt.secondMain = JNum(t, "secondMainChance", 0.0);
						gt.patienceMult = JNum(t, "patienceMult", 1.0);
						gt.minRank = static_cast<int>(JNum(t, "minRank", 1));
						gt.expectsStars = static_cast<int>(JNum(t, "expectsStars", 0));
						gt.belowMult = JNum(t, "belowExpectationRepMult", 1.0);
						for (auto& p : t.value("prefers", json::array()))
							if (p.is_string()) gt.prefers.push_back(p.get<std::string>());
						if (!gt.id.empty()) g_t.types.push_back(gt);
					}
					auto fc = r.value("events", json::object()).value("foodCritic", json::object());
					g_t.criticMinRank = static_cast<int>(JNum(fc, "minRank", 3));
					g_t.criticEveryDays = JNum(fc, "everyDays", 7);
					g_t.critic = { "critic", "Food Critic", 0.0, JNum(fc, "goldMult", 2.0), JNum(fc, "repMult", 4.0) };
					g_t.critic.critic = true;
					g_t.critic.expectsStars = 4;
					g_t.critic.likes = { "tier>=3" };
					g_t.critic.npc = "noble";
					g_t.critic.lines = { { "loved", "Exquisite." }, { "ok", "Competent." }, { "disliked", "Disappointing." } };
					g_t.criticBonus5 = JNum(fc, "bonus5Star", 60);
					g_t.criticPenalty = JNum(fc, "penaltyMax2Star", -40);
					auto ab = r.value("absence", json::object());
					g_t.absenceMaxHours = JNum(ab, "maxSimulatedHours", 72);
					g_t.absenceFactor = JNum(ab, "guestFactor", 0.8);
				}
			} catch (const std::exception& e) {
				logger::warn("restaurant: levels.json restaurant section not readable ({}) - defaults used", e.what());
			}
			// guests.json: personalities replace the plain guest types of levels.json
			try {
				std::ifstream f(Data::Directory() / "guests.json");
				if (f) {
					auto j = json::parse(f, nullptr, true, true);
					Addons::Overlay(j, "data/guests.json");
					std::vector<GuestType> types;
					auto strs = [](const json& a) {
						std::vector<std::string> v;
						if (a.is_array())
							for (auto& x : a)
								if (x.is_string()) v.push_back(Lower(x.get<std::string>()));
						return v;
					};
					for (auto& t : j.value("archetypes", json::array())) {
						GuestType gt;
						gt.id = t.value("id", "");
						gt.name = t.value("name", gt.id);
						gt.share = JNum(t, "share", 0.1);
						gt.goldMult = JNum(t, "goldMult", 1.0);
						gt.repMult = JNum(t, "repMult", 1.0);
						gt.tipMult = JNum(t, "tipMult", 1.0);
						gt.minRank = static_cast<int>(JNum(t, "minRank", 1));
						gt.expectsStars = static_cast<int>(JNum(t, "expectsStars", 0));
						gt.likes = strs(t.value("likes", json::array()));
						gt.dislikes = strs(t.value("dislikes", json::array()));
						gt.keywords = strs(t.value("likeKeywords", json::array()));
						gt.prefers = gt.likes;
						gt.npc = t.value("npc", "traveller");
						if (auto l = t.find("lines"); l != t.end() && l->is_object())
							for (auto& [k, v] : l->items())
								if (v.is_string()) gt.lines[k] = v.get<std::string>();
						if (!gt.id.empty()) types.push_back(gt);
					}
					if (!types.empty()) g_t.types = types;
					if (auto em = j.find("eatMinutes"); em != j.end() && em->is_object())
						for (auto& [k, v] : em->items())
							if (v.is_array() && v.size() == 2 && v[0].is_number() && v[1].is_number()) g_t.eatByCat[k] = { v[0].get<double>(), v[1].get<double>() };
					if (auto w = j.find("categoryWish"); w != j.end() && w->is_object())
						for (auto& [k, v] : w->items())
							if (v.is_string()) g_t.wishText[k] = v.get<std::string>();
					if (auto r = j.find("reactions"); r != j.end() && r->is_object())
						for (auto& [k, v] : r->items()) {
							Reaction rc;
							rc.goldMult = JNum(v, "goldMult", 1.0);
							rc.repMult = JNum(v, "repMult", 1.0);
							rc.repLoss = JNum(v, "repLoss", 0.0);
							if (auto tp = v.find("tipPercent"); tp != v.end() && tp->is_array() && tp->size() == 2) rc.tipMin = (*tp)[0].get<double>(), rc.tipMax = (*tp)[1].get<double>();
							g_t.reactions[k] = rc;
						}
					logger::info("restaurant: guests.json - {} personalities, {} wish texts", g_t.types.size(), g_t.wishText.size());
				}
			} catch (const std::exception& e) {
				logger::warn("restaurant: guests.json not readable ({})", e.what());
			}
			if (g_t.wishText.empty())
				g_t.wishText = { { "soups_stews", "something warm" }, { "meat", "something hearty" }, { "fish_seafood", "fish" }, { "bread_bakery", "fresh bread" },
					{ "vegetarian_sides", "something light" }, { "desserts", "something sweet" }, { "drinks", "a good drink" } };
			if (g_t.types.empty()) g_t.types.push_back({ "traveller", "Traveller", 1.0 });

			// DeliciousCore.json -> restaurant
			g_settings = json::object();
			try {
				std::ifstream f("Data/SKSE/Plugins/Delicious/DeliciousCore.json");
				if (f) {
					auto j = json::parse(f, nullptr, true, true);
					if (j.contains("restaurant") && j["restaurant"].is_object()) g_settings = j["restaurant"];
				}
			} catch (const std::exception& e) {
				logger::warn("restaurant: DeliciousCore.json not readable ({})", e.what());
			}
			auto& s = g_settings;
			g_t.instantBuilds = s.value("instantBuilds", false);
			g_t.autoOpenWithStaff = s.value("autoOpenWithStaff", true);
			g_t.switchWhileInside = s.value("switchWhileInside", false);
			g_t.seatCapFromData = s.value("seatCapFromData", false);
			g_t.arrivalMult = JNum(s, "arrivalMult", 1.0);
			g_t.patienceMinutes = JNum(s, "patienceMinutes", 90);
			g_t.serverDelayMinutes = JNum(s, "serverDelayMinutes", 12);
			g_t.deliverDistance = JNum(s, "deliverDistance", 200);
			g_t.walkTimeout = static_cast<int>(JNum(s, "walkTimeoutSeconds", 40));
			g_t.leaveTimeout = static_cast<int>(JNum(s, "leaveTimeoutSeconds", 45));
			g_t.maxGuests = std::clamp(static_cast<int>(JNum(s, "maxGuests", 32)), 1, kSitSlots);
			// vanilla citizens (Skyrim.esm) per guest type; overridable with "guestNpcs": {"farmhand": ["0x1034E4~Skyrim.esm", ...]}
			g_t.npcs = {
				{ "farmhand", { 0x001034E4, 0x001034E6, 0x00106A61 } },
				{ "traveller", { 0x001034E4, 0x001034E6, 0x000BBCD2, 0x000B5D5A } },
				{ "adventurer", { 0x001034E4, 0x00106A61 } },
				{ "merchant", { 0x000BBCD2, 0x000B5D5A } },
				{ "noble", { 0x00102D62, 0x00102D63 } },
			};
			// 16.12.2026 (user: "ganz viele NPCs, die ein und derselbe sind"): our own guest figures (patch_gaeste_gesichter.py) draw
			// race, sex and face from a list of free vanilla faces - used as soon as the plugin has them
			for (auto& [k, v] : g_t.npcs)
				if (auto f = EspIndex::Lookup("EE_GuestNPC_" + k); f && f->Is(RE::FormType::NPC)) v = { f->GetFormID() };
			if (auto it = s.find("guestNpcs"); it != s.end() && it->is_object())
				for (auto& [k, v] : it->items()) {
					std::vector<RE::FormID> ids;
					for (auto& x : v)
						if (x.is_string())
							if (auto f = Config::ParseFormSpec(x.get<std::string>())) ids.push_back(f->GetFormID());
					if (!ids.empty()) g_t.npcs[k] = ids;
				}
			g_t.food = { { "soups_stews", 0x000F431E }, { "meat", 0x000F4314 }, { "fish_seafood", 0x00064B3B }, { "bread_bakery", 0x00065C97 },
				{ "vegetarian_sides", 0x00064B3A }, { "desserts", 0x00064B3D }, { "drinks", 0x00034C5D } };
			logger::info("restaurant: tuning - {} guest type(s), tray {}/{}, eat {}-{} min, instant builds {}, seat cap from data {}", g_t.types.size(), g_t.trayStart,
				g_t.trayBig, g_t.eatMin, g_t.eatMax, g_t.instantBuilds, g_t.seatCapFromData);
		}

		// ------------------------------------------------------------------------------------------- JSON (co-save)
		json ToJson()
		{
			json j;
			j["open"] = g_r.open;
			j["autoMenu"] = g_r.autoMenu;
			j["strike"] = g_r.strike;
			j["menu"] = json::array();
			for (auto& m : g_r.menu) j["menu"].push_back({ { "dish", m.dish }, { "rule", m.rule }, { "qty", m.qty }, { "sold", m.sold }, { "offer", m.offer } });
			j["soldDay"] = g_r.soldDay;
			j["kitchen"] = Kitchen::ToJson();
			j["staff"] = Staff::ToJson();
			j["cookPlan"] = { g_r.cookTarget, g_r.cookMaxStar };
			j["design"] = g_r.design;
			j["slotChoice"] = g_r.slotChoice;
			j["slotOwned"] = g_r.slotOwned;
			j["builds"] = json::array();
			for (auto& b : g_r.builds) j["builds"].push_back({ { "id", b.id }, { "readyAt", b.readyAt } });
			j["lastSim"] = g_r.lastSim;
			j["nextCriticAt"] = g_r.nextCriticAt;
			j["lastWageDay"] = g_r.lastWageDay;
			j["special"] = g_r.special;
			j["specialDay"] = g_r.specialDay;
			j["specialByPlayer"] = g_r.specialByPlayer;
			j["boostUntil"] = g_r.boostUntil;
			j["served"] = g_r.served;
			j["lost"] = g_r.lost;
			// guests are not resumed after a load: they are paid / refunded and removed (refs listed for cleanup)
			j["guests"] = json::array();
			for (auto& g : g_r.guests) {
				json items = json::array();
				for (auto& i : g.items) items.push_back({ { "dish", i.dish }, { "star", i.star } });
				json props = json::array();
				for (auto p : g.props) props.push_back(p);
				if (g.icon) props.push_back(g.icon);   // the bubble is removed with the guest after a load
				j["guests"].push_back({ { "ref", g.ref }, { "type", g.type }, { "phase", static_cast<int>(g.phase) }, { "items", items }, { "onTray", g.onTray },
					{ "served", g.served }, { "props", props }, { "waited", (g.servedAt - g.orderedAt) * 60.0 } });
			}
			return j;
		}

		std::vector<json> g_loadedGuests;

		void FromJson(const json& j)
		{
			g_r = RState{};
			g_r.open = j.value("open", false);
			g_r.autoMenu = j.value("autoMenu", true);
			g_r.strike = false;   // economy block 11.12.2026: no strikes any more
			for (auto& m : j.value("menu", json::array()))
				if (m.is_object()) g_r.menu.push_back({ Lower(m.value("dish", "")), m.value("rule", "high"), m.value("qty", 0), m.value("sold", 0), m.value("offer", 0) });
			g_r.soldDay = j.value("soldDay", -1);
			Kitchen::FromJson(j.value("kitchen", json::object()));
			Staff::FromJson(j.value("staff", json::object()));
			if (auto cp = j.value("cookPlan", json::array()); cp.is_array() && cp.size() == 2) {
				g_r.cookTarget = std::clamp(cp[0].get<int>(), 0, 99);
				g_r.cookMaxStar = std::clamp(cp[1].get<int>(), 1, kStars);
			}
			if (j.contains("design") && j["design"].is_object())
				for (auto& [k, v] : j["design"].items())
					if (v.is_string()) g_r.design[k] = v.get<std::string>();
			if (j.contains("slotChoice") && j["slotChoice"].is_object())
				for (auto& [k, v] : j["slotChoice"].items())
					if (v.is_string()) g_r.slotChoice[k] = v.get<std::string>();
			for (auto& x : j.value("slotOwned", json::array()))
				if (x.is_string()) g_r.slotOwned.insert(x.get<std::string>());
			for (auto& b : j.value("builds", json::array()))
				if (b.is_object()) g_r.builds.push_back({ b.value("id", ""), JNum(b, "readyAt", 0.0) });
			g_r.lastSim = JNum(j, "lastSim", -1);
			g_r.nextCriticAt = JNum(j, "nextCriticAt", -1);
			g_r.lastWageDay = JNum(j, "lastWageDay", -1);
			g_r.special = j.value("special", "");
			g_r.specialDay = j.value("specialDay", -1);
			g_r.specialByPlayer = j.value("specialByPlayer", false);
			g_r.boostUntil = JNum(j, "boostUntil", 0.0);
			g_r.served = j.value("served", static_cast<std::int64_t>(0));
			g_r.lost = j.value("lost", static_cast<std::int64_t>(0));
			g_loadedGuests.clear();
			for (auto& g : j.value("guests", json::array())) g_loadedGuests.push_back(g);
		}

		// guests saved with the game: eating ones pay, portions on the tray go back, all refs are removed
		void CleanLoadedGuests(const Catalog& cat, State& st)
		{
			if (g_loadedGuests.empty()) return;
			auto fx = Rules::ComputeEffects(cat, st);
			int  n = 0;
			for (auto& j : g_loadedGuests) {
				Guest g;
				g.ref = j.value("ref", 0u);
				g.type = j.value("type", "traveller");
				g.phase = static_cast<Phase>(j.value("phase", 0));
				g.onTray = j.value("onTray", false);
				g.served = j.value("served", false);
				for (auto& i : j.value("items", json::array())) g.items.push_back({ i.value("dish", ""), i.value("star", 0) });
				for (auto& p : j.value("props", json::array()))
					if (p.is_number()) g.props.push_back(p.get<RE::FormID>());
				if (g.phase == Phase::kEating) Pay(cat, st, fx, g, JNum(j, "waited", 20.0), false);
				RefundItems(st, g);
				Despawn(g);
				++n;
			}
			g_loadedGuests.clear();
			FlushNotify(Game::GameHours(), true);
			logger::info("restaurant: {} guest(s) from the save settled and removed", n);
		}

		// ------------------------------------------------------------------------------------------- ledger JSON
		json StockRow(const State& st, const std::string& id)
		{
			json a = json::array();
			for (int s = 1; s <= kStars; ++s) a.push_back(State::Count(st.dishes, id, s));
			return a;
		}

		std::string EffectsText(const Upgrade& u)
		{
			static const std::map<std::string, std::string> kLabel{ { "seats", "Seats" }, { "tables", "Tables" }, { "menuSlots", "Menu slots" },
				{ "stationsMax", "Stations" }, { "extraTables", "Extra tables" }, { "extraSeats", "Extra seats" }, { "servers", "Servers" },
				{ "pantryCapacity", "Pantry" }, { "woodCapacityPerType", "Wood per type" }, { "materialCapacity", "Materials" }, { "dishCapacity", "Warming pass" },
				{ "batchMax", "Batch size" }, { "guestDemandBonus", "Guests +" }, { "satisfactionBonus", "Satisfaction +" }, { "decorBonus", "Decor +" },
				{ "wageGoldPerDay", "Wage/day" }, { "portionsPerHour", "Portions/h" }, { "kitchenQualityBonus", "Kitchen quality +" },
				// 21.12.2026 (release 1.0): labels for every effect the restaurant ledger can show
				{ "starterSlots", "Starters" }, { "dessertSlots", "Desserts" }, { "tapCasks", "Drink casks" }, { "caskSlots", "Ageing casks" },
				{ "goldTipBonus", "Tips +" }, { "tipBonus", "Tips +" }, { "repBonus", "Renown +" }, { "patienceBonus", "Patience +" },
				{ "dungeonLootTierBonus", "Loot stars +" }, { "barSinkSlots", "Cup sink" }, { "sinkSlots", "Sink" }, { "coldShelves", "Cold shelves" },
				{ "iceCapacity", "Ice" }, { "failChanceMult", "Mistakes" }, { "platingPlaces", "Plating places" }, { "warmHours", "Keeps warm (h)" },
				{ "warmPlaces", "Warm places" }, { "waterTankCap", "Water" }, { "waterSpringPerDay", "Spring water/day" }, { "pantryExtraBonus", "Pantry +" },
				{ "optionalSlotBonusMult", "Extras x" }, { "maxChickens", "Chickens" }, { "maxCows", "Cows" }, { "maxGoats", "Goats" }, { "maxPigs", "Pigs" },
				{ "maxRabbits", "Rabbits" }, { "maxBeehives", "Beehives" }, { "housingQualityBonus", "Animal care +" } };
			std::string s;
			for (auto& [k, v] : u.effects.items()) {
				std::string val;
				if (k == "station" && v.is_string()) {
					s += (s.empty() ? "" : ", ") + std::string("Station");
					continue;
				}
				if (v.is_boolean() && v.get<bool>() && (k == "autoFeed" || k == "autoCollectAnimalProducts")) {   // stablehand
					s += (s.empty() ? "" : ", ") + std::string(k == "autoFeed" ? "Feeds the animals" : "Collects the produce");
					continue;
				}
				if (k == "enables" && v.is_string() && v.get<std::string>() == "banquets") { s += (s.empty() ? "" : ", ") + std::string("Banquet every Fredas"); continue; }
				auto it = kLabel.find(k);
				if (it == kLabel.end() || !v.is_number()) continue;
				double x = v.get<double>();
				val = (x != std::floor(x) && std::abs(x) < 1.0) ? std::format("{:.0f}%", x * 100) : std::format("{:.0f}", x);
				s += (s.empty() ? "" : ", ") + it->second + " " + val;
			}
			return s;
		}

		json UpgradeJson(const Catalog& cat, State& st, const Effects& fx, const Upgrade& u, double now)
		{
			json mats = json::array();
			for (auto& m : u.materials) {
				int have = 0;
				for (int s = m.minStars; s <= kStars; ++s) have += State::Count(st.stock, m.item, s);
				mats.push_back({ { "id", m.item }, { "name", cat.ItemName(m.item) }, { "qty", m.qty }, { "minStars", m.minStars }, { "have", have } });
			}
			std::string status = "available", reason;
			double readyIn = 0;
			for (auto& b : g_r.builds)
				if (b.id == u.id) {
					status = "building";
					readyIn = (std::max)(0.0, b.readyAt - now);
				}
			if (status != "building") {
				if (st.upgrades.contains(u.id)) status = "owned";
				else {
					reason = Rules::UpgradeBlockReason(cat, st, u, fx, true);
					if (!reason.empty()) status = Rules::UpgradeBlockReason(cat, st, u, fx, false).empty() ? "cost" : "locked";
				}
			}
			return { { "id", u.id }, { "name", u.name }, { "category", u.category }, { "tier", u.tier }, { "status", status }, { "reason", reason },
				{ "rep", u.costReputation }, { "gold", u.costGold }, { "materials", mats }, { "build", u.build }, { "hours", u.buildHours }, { "readyIn", readyIn },
				{ "effects", EffectsText(u) }, { "layout", LayoutAffecting(u.id) } };
		}
	}

	// =============================================================================================== public
	void QueueWorldSync() { g_syncQueued = true; }

	json BuildLedgerState()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto&  w = World::Get();
		auto   fx = Rules::ComputeEffects(*cat, st);
		double now = Game::GameHours();
		EnsureDesignDefaults(*cat, st);
		int rank = Rules::RenownRank(*cat, st);
		json j;
		j["v"] = 1;
		j["reputation"] = st.reputation;
		j["lifetime"] = st.lifetimeReputation;
		j["rank"] = rank;
		j["rankName"] = Rules::RenownName(*cat, rank);
		for (auto& r : cat->renown)
			if (r.rank == rank + 1) j["nextRank"] = { { "rank", r.rank }, { "name", r.name }, { "need", r.lifetime } };
		j["gold"] = Game::PlayerGold();
		j["cashBox"] = CashBoxGold();
		j["hasCashBox"] = World::Ref(w.cashBox) != nullptr;
		auto [o, c] = Hours(fx);
		j["open"] = g_r.open;
		j["autoOpen"] = AutoOpen(st, fx);
		j["hours"] = { o, c };
		j["hourNow"] = std::fmod(now, 24.0);
		j["openNow"] = g_r.open && HoursOk(fx, std::fmod(now, 24.0));
		j["house"] = fx.houseStage;
		if (auto hu = cat->FindUpgrade(std::format("house_{}", fx.houseStage))) j["houseName"] = hu->name;
		j["inside"] = World::PlayerInRestaurant();
		j["worldReady"] = w.ready;
		j["worldProblem"] = w.problem;
		if (World::PlayerInRestaurant()) World::RefreshSeats(WantedNow(fx, st));
		int active = 0, staffOnly = 0;
		for (auto& s : World::Seats()) {
			++active;
			staffOnly += s.staffOnly ? 1 : 0;
		}
		{
			json sv = json::array();
			g_r.servers.resize(static_cast<std::size_t>(SlotCount(fx)));
			for (auto& x : g_r.servers)
				sv.push_back(x.until > now ? json{ { "busy", true }, { "what", x.what }, { "minutes", std::ceil((x.until - now) * 60.0) } } : json{ { "busy", false } });
			j["servers"] = sv;
		}
		j["seats"] = { { "active", active }, { "cap", g_t.seatCapFromData ? SeatCap(fx) : active }, { "staffOnly", staffOnly }, { "staffServed", ServersWorking(fx) } };
		j["servers"] = Servers(fx);
		j["strike"] = g_r.strike;
		j["wages"] = Wages(*cat, st);
		j["staffPool"] = Staff::StatusJson(st);   // 15.12.2026 named staff
		j["decor"] = DecorBonus(*cat);
		{   // 14.12.2026 recipe collection: how many recipes the player can cook and how to get the rest
			int known = 0, total = 0, scrolls = 0, scrollsHave = 0, nextLevel = 0, nextCount = 0;
			int lvl = st.Level(Skill::kCooking);
			std::map<std::string, int> noStation;
			for (auto& [id, d] : cat->dishes) {
				if (!d.outputIsDish) continue;
				++total;
				if (d.requiresScroll && !d.legend) ++scrolls, scrollsHave += st.recipesUnlocked.contains(d.id);
				if (!Rules::RecipeKnown(st, d)) continue;
				if (d.minLevel > lvl) {
					if (!nextLevel || d.minLevel < nextLevel) nextLevel = d.minLevel, nextCount = 0;
					if (d.minLevel == nextLevel) ++nextCount;
					continue;
				}
				if (!fx.stations.contains(d.station)) {
					++noStation[cat->StationName(d.station)];
					continue;
				}
				++known;
			}
			json ns = json::array();
			for (auto& [n, c] : noStation) ns.push_back({ { "station", n }, { "count", c } });
			j["recipes"] = { { "known", known }, { "total", total }, { "scrolls", scrolls }, { "scrollsHave", scrollsHave }, { "nextLevel", nextLevel },
				{ "nextCount", nextCount }, { "noStation", ns } };
			json lg = json::array();   // 14.12.2026 legend book
			auto& lf = LegendFlags(st);
			for (auto& [id, d] : cat->dishes) {
				if (!d.legend) continue;
				json keys = json::array();
				for (auto& k : d.legendKeys) keys.push_back(cat->ItemName(k));
				bool served = lf["served"].contains(id);
				lg.push_back({ { "id", id }, { "name", d.name }, { "known", st.recipesUnlocked.contains(id) }, { "served", served },
					{ "star", served ? lf["served"][id].value("star", 0) : 0 }, { "keys", keys }, { "story", d.legendUnlock == "story" },
					{ "rep", static_cast<int>(d.legendRep) }, { "gold", static_cast<int>(d.legendGold) } });
			}
			j["legends"] = lg;
		}
		j["stats"] = { { "served", g_r.served }, { "lost", g_r.lost }, { "goldEarned", st.stats.goldEarned }, { "portionsSold", st.stats.portionsSold } };

		// ---- orders and tray
		int onTray = 0;
		json orders = json::array();
		json walking = json::array();   // 15.12.2026 test harness: guests still on their way (id, ref, seat)
		for (auto& g : g_r.guests)
			if (g.phase == Phase::kWalking) walking.push_back({ { "id", g.id }, { "ref", g.ref }, { "seat", g.place.label }, { "ticks", g.ticks } });
		j["walking"] = walking;
		for (auto& g : g_r.guests) {
			if (g.onTray && !g.served) ++onTray;
			if (g.phase == Phase::kLeaving || g.phase == Phase::kWalking) continue;
			json items = json::array();
			bool soldOut = false;
			for (auto& i : g.items) {
				int s = g.onTray || g.served ? i.star : StarFor(st, i.dish, RuleOf(i.dish));
				if (!g.onTray && !g.served && s == 0) soldOut = true;
				items.push_back({ { "dish", i.dish }, { "name", DishName(*cat, i.dish) }, { "star", s }, { "stock", StockRow(st, i.dish) } });
			}
			orders.push_back({ { "id", g.id }, { "ref", g.ref }, { "type", g.type }, { "typeName", TypeOf(g.type).name }, { "phase", PhaseName(g.phase) },
				{ "seat", g.place.label }, { "items", items },
				{ "waited", g.phase == Phase::kWaiting ? (now - g.orderedAt) * 60.0 : 0.0 }, { "patience", Patience(g) }, { "onTray", g.onTray },
				{ "served", g.served }, { "soldOut", soldOut }, { "hungry", g.hungry }, { "wish", g.wish },
				{ "wishText", g_t.wishText.contains(g.wish) ? g_t.wishText.at(g.wish) : std::string("anything good") }, { "reaction", g.reaction }, { "eatLeft", g.phase == Phase::kEating ? (std::max)(0.0, (g.eatUntil - now) * 60.0) : 0.0 } });
		}
		j["orders"] = orders;
		j["kitchen"] = Kitchen::StateJson(*cat, st, fx, now);
		j["kitchen"]["supplier"] = SupplierJson(*cat, st, fx, now);   // 14.12.2026 drinks supplier
		j["kitchen"]["taps"] = Taps::Json(*cat, st, fx);              // 19.12.2026 drink casks
		j["plating"] = Kitchen::PlacesJson(*cat, st, fx);
		{   // 15.12.2026 user: at the plating table you choose what is made - closed: every dish you can cook, open: only what is ordered
			std::map<std::string, int> need, wish;
			bool   open = ServiceDemand(*cat, st, need, wish);
			json   ch = json::array();
			for (auto& id : cat->dishOrder) {
				auto& d = cat->dishes.at(id);
				if (!d.outputIsDish || !d.sellable) continue;
				auto shape = Kitchen::ShapeFor(d);
				if (shape.empty() || shape == "cup") continue;
				if (open ? !(need.contains(id) || wish.contains(d.category)) : !Rules::RecipeLockReason(*cat, st, fx, d, d.station).empty()) continue;
				ch.push_back({ { "id", id }, { "name", d.name }, { "shape", shape }, { "station", cat->StationName(d.station) }, { "ordered", need.contains(id) ? need.at(id) : 0 } });
			}
			j["plating"]["choices"] = ch;
			j["plating"]["open"] = open;
		}
		{   // 14.12.2026 concept 12B: batches with amount, stars, state; reserved = open orders not yet taken
			std::map<std::string, int> reserved;
			for (auto& g : g_r.guests)
				if (g.phase == Phase::kWaiting && !g.onTray && !g.served && !g.hungry)
					for (auto& it : g.items) ++reserved[it.dish];
			std::set<std::string> kitchenMade;
			for (auto& [id, d] : cat->dishes)
				if (!d.outputIsDish) kitchenMade.insert(d.outputId);
			json b = json::array();
			auto rowJson = [&](const std::string& id, const StarCounts& row, bool dish) {
				auto d = dish ? cat->FindDish(id) : nullptr;
				int  total = 0;
				for (auto v : row) total += v;
				if (total <= 0) return;
				bool cold = d && (Kitchen::IsCold(*d) || !Kitchen::IsHot(*d));
				b.push_back({ { "id", id }, { "name", dish && d ? d->name : cat->ItemName(id) }, { "dish", dish }, { "byStar", row }, { "total", total },
					{ "reserved", (std::min)(total, reserved[id]) }, { "free", (std::max)(0, total - reserved[id]) },
					{ "temp", d ? Kitchen::TempText(*cat, st, id) : std::string{} },
					{ "where", !dish ? "pantry" : d && Kitchen::IsCold(*d) ? "ice cellar" : cold ? "cold store" : "pass" } });
			};
			for (auto& [id, row] : st.dishes) rowJson(id, row, true);
			for (auto& [id, row] : st.stock)
				if (kitchenMade.contains(id)) rowJson(id, row, false);
			j["batches"] = b;
		}
		j["kitchen"]["plan"] = { { "hired", CookHired(st) }, { "target", g_r.cookTarget }, { "maxStar", g_r.cookMaxStar },
			{ "perHour", Num(fx, "portionsPerHour", 0.0) }, { "level", (std::max)(1, st.Level(Skill::kCooking) + static_cast<int>(Num(fx, "cookLevelOffset", -5.0))) } };
		j["cookPhase"] = CookHired(st);
		j["focusGuest"] = g_focusGuest;
		g_focusGuest = 0;
		j["guests"] = g_r.guests.size();
		j["tray"] = { { "cap", TrayCap(fx) }, { "used", onTray } };
		j["log"] = g_r.log;

		// ---- menu
		auto menu = EffectiveMenu(*cat, st, fx);
		auto prices = [&](const Dish& d) {
			json a = json::array();
			for (int s = 1; s <= kStars; ++s) {
				double p = cat->DishPrice(d, s) * (1.0 - OfferOf(d.id) / 100.0);
				a.push_back(s <= 1 ? (std::min)(p, 10.0) : p);
			}
			return a;
		};
		json entries = json::array();
		auto avail = MenuAvailability(*cat, st, fx);   // 14.12.2026: servable portions (shared pantry, no double counting)
		std::map<std::string, int> used;
		for (auto& m : menu) {
			auto d = cat->FindDish(m.dish);
			if (!d) continue;
			auto card = CardOf(*d, fx);
			++used[card];
			entries.push_back({ { "dish", m.dish }, { "name", d->name }, { "category", d->category }, { "course", Course(*d) }, { "card", card }, { "rule", m.rule },
				{ "stock", StockRow(st, m.dish) }, { "price", cat->DishPrice(*d, 3) * (1.0 - m.offer / 100.0) }, { "prices", prices(*d) }, { "rep", d->baseReputation },
				{ "qty", m.qty }, { "sold", m.sold }, { "offer", m.offer }, { "cookable", Cooking::MaxCookable(*cat, st, *d) }, { "temp", Kitchen::TempText(*cat, st, d->id) },
					{ "available", avail[m.dish] } });
		}
		json cards = json::array();
		for (const char* c : { "main", "starter", "dessert" })
			cards.push_back({ { "id", c }, { "slots", CardSlots(c, fx) }, { "used", used[c] } });
		j["menu"] = { { "slots", MenuSlots(fx) }, { "cards", cards }, { "courses", Courses(fx) }, { "dirty", Kitchen::DirtyCount() }, { "auto", g_r.autoMenu }, { "entries", entries }, { "variety", Variety(*cat, menu) },
			{ "special", g_r.special }, { "specialName", g_r.special.empty() ? std::string{} : DishName(*cat, g_r.special) }, { "specialByPlayer", g_r.specialByPlayer } };
		json dishes = json::array();
		for (auto& id : cat->dishOrder) {
			auto& d = cat->dishes.at(id);
			if (!d.sellable) continue;
			bool onMenu = std::any_of(g_r.menu.begin(), g_r.menu.end(), [&](const MenuEntry& m) { return m.dish == id; });
			// 14.12.2026: every sellable recipe is listed; the view filters "in stock" / "can cook now" / "all"
			int have = State::Total(st.dishes, id), cookable = Cooking::MaxCookable(*cat, st, d);
			dishes.push_back({ { "id", id }, { "name", d.name }, { "category", d.category }, { "course", Course(d) }, { "card", CardOf(d, fx) }, { "tier", d.tier }, { "stock", StockRow(st, id) },
				{ "have", have }, { "spoil", SpoilOf(st, id, true) }, { "cookable", cookable }, { "price", cat->DishPrice(d, 3) }, { "prices", prices(d) }, { "rep", d.baseReputation }, { "onMenu", onMenu }, { "rule", RuleOf(id) } });
		}
		j["dishes"] = dishes;
		// ---- pantry overview: everything in stock (ingredients, wood, materials ...) grouped by category
		json pantry = json::array();
		std::set<std::string> listed;
		for (auto& [id, counts] : st.stock) {
			int total = State::Total(st.stock, id);
			int leg = Gather::LegendarySeeds(st, id);   // block 6: Legendary seeds (forest only) beside the star stock
			if (total <= 0 && leg <= 0) continue;
			auto it = cat->FindItem(id);
			listed.insert(id);
			pantry.push_back({ { "id", id }, { "name", cat->ItemName(id) }, { "category", it && !it->category.empty() ? it->category : std::string("other") },
				{ "total", total + leg }, { "stars", StockRow(st, id) }, { "legendary", leg }, { "spoil", SpoilOf(st, id, false) } });
		}
		if (auto ls = st.flags.find("legendarySeeds"); ls != st.flags.end() && ls->is_object())
			for (auto& [id, n] : ls->items()) {
				if (listed.contains(id) || !n.is_number_integer() || n.get<int>() <= 0) continue;
				auto it = cat->FindItem(id);
				pantry.push_back({ { "id", id }, { "name", cat->ItemName(id) }, { "category", it && !it->category.empty() ? it->category : std::string("seeds") },
					{ "total", n.get<int>() }, { "stars", json::array({ 0, 0, 0, 0, 0 }) }, { "legendary", n.get<int>() } });
			}
		j["pantry"] = pantry;

		// ---- build list
		static const std::vector<std::pair<std::string, std::string>> kCats{ { "house", "Expansions" }, { "furniture", "Furniture" }, { "kitchen", "Kitchen" },
			{ "storage", "Storage" }, { "staff", "Staff" }, { "marketing", "Dining Room" }, { "husbandry", "Farmyard" }, { "dungeon", "Expeditions" } };
		json cats = json::array(), items = json::array();
		for (auto& [k, n] : kCats) cats.push_back({ { "id", k }, { "name", n } });
		for (auto& id : cat->upgradeOrder) {
			auto& u = cat->upgrades.at(id);
			bool known = std::any_of(kCats.begin(), kCats.end(), [&](auto& p) { return p.first == u.category; });
			if (!known) continue;
			items.push_back(UpgradeJson(*cat, st, fx, u, now));
		}
		j["build"] = { { "categories", cats }, { "items", items } };
		json builds = json::array();
		for (auto& b : g_r.builds) {
			auto u = cat->FindUpgrade(b.id);
			builds.push_back({ { "id", b.id }, { "name", u ? u->name : b.id }, { "readyIn", (std::max)(0.0, b.readyAt - now) },
				{ "waiting", now >= b.readyAt } });
		}
		j["builds"] = builds;

		// ---- design
		json slots = json::array();
		for (auto& [slot, vars] : w.slots) {
			json vs = json::array();
			for (auto& v : vars) {
				auto u = DesignUpgrade(*cat, slot, v);
				json e{ { "id", v }, { "name", u ? u->name : Cap(v) }, { "unlocked", VariantUnlocked(*cat, st, slot, v) }, { "decor", u ? JNum(u->effects, "decorBonus", 0.0) : 0.0 } };
				if (u) e["upgrade"] = UpgradeJson(*cat, st, fx, *u, now);
				vs.push_back(e);
			}
			auto cur = g_r.design.find(slot);
			slots.push_back({ { "id", slot }, { "name", Cap(slot) }, { "current", cur != g_r.design.end() ? cur->second : "" }, { "variants", vs } });
		}
		json designUps = json::array();
		for (auto& id : cat->upgradeOrder) {
			auto& u = cat->upgrades.at(id);
			if (u.category != "design") continue;
			bool used = w.slots.empty();
			for (auto& [slot, vars] : w.slots)
				for (auto& v : vars)
					if (auto du = DesignUpgrade(*cat, slot, v); du && du->id == u.id) used = true;
			if (used) designUps.push_back(UpgradeJson(*cat, st, fx, u, now));
		}
		j["design"] = { { "slots", slots }, { "unlocks", designUps } };

		// ---- table slots and deco points (furnish)
		EnsureSlotDefaults(*cat, fx.houseStage);
		json tslots = json::array();
		for (auto& [slot, si] : w.tableSlots) {
			json vs = json::array();
			for (auto& v : si.variants) {
				auto u = FurnishType(*cat, v);
				json e{ { "id", v }, { "name", u ? u->name : Cap(v) }, { "owned", SlotOwns(*cat, slot, v) }, { "seats", u ? JNum(u->effects, "seats", 0.0) : 0.0 },
					{ "decor", u ? JNum(u->effects, "decorBonus", 0.0) : 0.0 } };
				if (u) {
					auto uj = UpgradeJson(*cat, st, fx, *u, now);
					if (SlotOwns(*cat, slot, v)) uj["status"] = "owned", uj["reason"] = "";
					else if (uj["status"] == "owned") uj["status"] = "available";  // the type is bought per slot, not once
					e["upgrade"] = uj;
				}
				vs.push_back(e);
			}
			auto cur = g_r.slotChoice.find(slot);
			tslots.push_back({ { "id", slot }, { "stage", si.stage }, { "open", si.stage <= fx.houseStage }, { "upper", si.upper }, { "deco", si.deco },
				{ "current", cur != g_r.slotChoice.end() ? cur->second : "" }, { "variants", vs } });
		}
		j["furnish"] = tslots;
		return j;
	}

	json LedgerAction(const json& rq)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto   fx = Rules::ComputeEffects(*cat, st);
		double now = Game::GameHours();
		std::string op = Lower(rq.value("op", ""));
		std::uint32_t gid = rq.value("guest", 0u);
		json res{ { "ok", false }, { "messages", json::array() }, { "fade", false } };
		auto msg = [&](const std::string& m) { res["messages"].push_back(m); };
		auto guest = [&]() -> Guest* {
			for (auto& g : g_r.guests)
				if (g.id == gid) return &g;
			return nullptr;
		};

		if (op == "openskills") {   // block 7: view the skill tree from the book
			res["ok"] = true;
			SafeTask("skills from ledger", [] { SkillsUI::Open(false); });
			return res;
		}
		if (op == "toggleopen") {
			auto [o, c] = Hours(fx);
			if (AutoOpen(st, fx)) msg(std::format("Your staff opens and closes the restaurant by the opening hours ({}:00 - {}:00).", o, c));
			else if (!g_r.open && !MenuHasDish(*cat, st, fx)) msg("Your menu card is empty - put at least one dish you can serve on the menu first.");
			else if (!g_r.open && !HoursOk(fx, std::fmod(now, 24.0))) msg(std::format("You can only open during the opening hours ({}:00 - {}:00).", o, c));
			else {
				g_r.open = !g_r.open;
				res["ok"] = true;
				if (g_r.open) Story::Emit("EV_REST_OPEN");
				if (!g_r.open) CloseAndReset(st);
				msg(g_r.open ? "The restaurant is open - guests will come." : "The restaurant is closed - all guests leave, open orders are cancelled.");
			}
		} else if (op == "take" || op == "serve") {
			auto g = guest();
			if (!g || g->phase != Phase::kWaiting) msg("This order is no longer open.");
			else {
				if (!g->onTray) {
					int used = 0;
					for (auto& x : g_r.guests) used += (x.onTray && !x.served) ? 1 : 0;
					if (op == "take" && used >= TrayCap(fx)) msg(std::format("Your tray is full ({} orders).", TrayCap(fx)));
					else if (CookMissing(*cat, st, fx, *g), false) {
					} else if (auto why = TakeItems(*cat, st, *g); !why.empty()) msg(why + " Offer an alternative or send the guest away.");
					else g->onTray = true;
				}
				if (g->onTray && op == "serve") {
					Deliver(*cat, st, *g, now, "You");
					res["ok"] = true;
					msg("Served.");
				} else if (g->onTray) {
					res["ok"] = true;
					msg(std::format("On your tray: {}. Bring it to the {} ({}).", ItemsText(*cat, g->items), TypeOf(g->type).name, g->place.label));
				}
			}
		} else if (op == "wash") {
			auto m = Kitchen::StartWash(fx, now);
			res["ok"] = m.starts_with("Washing");
			if (res["ok"]) Story::Emit("EV_WASH_START"), Sfx(kSfxWash);
			msg(m);
			Kitchen::UpdateVisuals(World::Get().sinks, World::Get().warmTables, World::Get().barSinks, World::Get().platings);
		} else if (op == "washbar") {   // 14.12.2026 cups at the bar sink
			auto m = Kitchen::StartBarWash(fx, now);
			res["ok"] = m.starts_with("Rinsing");
			if (res["ok"]) Sfx(kSfxWash);
			msg(m);
			Kitchen::UpdateVisuals(World::Get().sinks, World::Get().warmTables, World::Get().barSinks, World::Get().platings);
		} else if (op == "warmfire") {
			auto m = Kitchen::ToggleFire(*cat, st, fx, now);
			res["ok"] = !m.starts_with("No") && !m.starts_with("You have");
			if (Kitchen::FireOn()) Story::Emit("EV_FIRE_LIT");
			msg(m);
			Kitchen::UpdateVisuals(World::Get().sinks, World::Get().warmTables, World::Get().barSinks, World::Get().platings);
		} else if (op == "supplierbuy") {
			auto m = SupplierBuy(*cat, st, fx, Lower(rq.value("id", std::string{})), (std::clamp)(rq.value("n", 1), 1, 99), now);
			res["ok"] = m.starts_with("Bought");
			if (res["ok"]) Sfx(kSfxOrder);
			msg(m);
		} else if (op == "reheat") {
			auto m = Kitchen::StartReheat(*cat, st, fx, now);
			res["ok"] = m.starts_with("Reheating");
			msg(m);
		} else if (op == "cookplan") {
			g_r.cookTarget = std::clamp(rq.value("target", g_r.cookTarget), 0, 99);
			g_r.cookMaxStar = std::clamp(rq.value("maxStar", g_r.cookMaxStar), 1, kStars);
			res["ok"] = true;
			msg(std::format("Kitchen plan: keep {} portion{} of every menu dish, ingredients up to {} stars.", g_r.cookTarget, g_r.cookTarget == 1 ? "" : "s", g_r.cookMaxStar));
		} else if (op == "placeplate") {
			auto m = Kitchen::PlaceSetPlate(fx, rq.value("place", -1), rq.value("shape", std::string{}), rq.value("mat", std::string{}), rq.value("stars", 0));
			res["ok"] = m.find("put on place") != std::string::npos;
			msg(m);
		} else if (op == "placedish") {
			std::string m;
			{   // 15.12.2026 user: while the restaurant is open only dishes that are really ordered (from the menu card) can be made
				std::map<std::string, int> need, wish;
				auto dish = rq.value("dish", std::string{});
				auto d = cat->FindDish(dish);
				if (Restaurant::ServiceDemand(*cat, st, need, wish) && d && !need.contains(dish) && !wish.contains(d->category))
					m = "Restaurant open: only dishes that guests have ordered.";
			}
			if (m.empty()) m = Kitchen::PlaceSetDish(*cat, rq.value("place", -1), rq.value("dish", std::string{}));
			res["ok"] = m.starts_with("Place ");
			if (res["ok"]) Story::Emit("EV_DISH_CHOSEN", { { "dish", rq.value("dish", std::string{}) } });   // 15.12.: EV_PLATE_SET = plated at the table
			msg(m);
			Kitchen::Tick(*cat, st, fx, now, false, false);   // 15.12.2026: no auto plating any more (activate the plating table)
			for (auto& km : Kitchen::TakeMessages()) msg(km);
		} else if (op == "plateready") {   // 18.12.2026: same as activating the plating table (all finished portions onto their plates) - used by the test
			auto m = Kitchen::PlateReady(*cat, st);
			res["ok"] = !m.empty();
			msg(m.empty() ? std::string("Nothing finished to plate.") : m);
		} else if (op == "placeclear") {
			auto m = Kitchen::PlaceClear(*cat, st, rq.value("place", -1), now);
			res["ok"] = m.ends_with("cleared.");
			msg(m);
		} else if (op == "makeplates") {
			auto m = Kitchen::MakePlates(*cat, st, rq.value("shape", std::string("flat")), rq.value("mat", std::string{}));
			res["ok"] = m.starts_with("Two") || m.starts_with("Three");
			msg(m);
		} else if (op == "nearrefs") {   // 16.12. debug: what lies around a point (user saw a wooden board on the floor at the pass)
			RE::NiPoint3 c{ rq.value("x", 0.0f), rq.value("y", 0.0f), rq.value("z", 0.0f) };
			float rad = rq.value("r", 250.0f), zmax = rq.value("zmax", 60.0f);
			json arr = json::array();
			if (auto pc = RE::PlayerCharacter::GetSingleton(); pc && pc->GetParentCell()) {
				pc->GetParentCell()->ForEachReference([&](RE::TESObjectREFR* r) {
					if (!r || r->IsDisabled()) return RE::BSContainer::ForEachResult::kContinue;
					auto q = r->GetPosition();
					if (std::hypot(q.x - c.x, q.y - c.y) > rad || q.z > zmax) return RE::BSContainer::ForEachResult::kContinue;
					auto b = r->GetBaseObject();
					auto m = b ? b->As<RE::TESModel>() : nullptr;
					auto an = r->GetAngle();
					arr.push_back({ { "ref", std::format("{:08X}", r->GetFormID()) }, { "base", b ? std::format("{:08X}", b->GetFormID()) : "" },
						{ "type", b ? static_cast<int>(b->GetFormType()) : -1 }, { "model", m && m->GetModel() ? m->GetModel() : "" },
						{ "pos", { std::round(q.x), std::round(q.y), std::round(q.z) } }, { "ang", { std::round(an.x * 57.3f), std::round(an.y * 57.3f), std::round(an.z * 57.3f) } } });
					return RE::BSContainer::ForEachResult::kContinue;
				});
			}
			res["refs"] = arr;
			res["ok"] = true;
		} else if (op == "cleartable") {
			auto g = guest();
			if (!g || g->phase != Phase::kCourseDone) msg("Nothing to clear at this table.");
			else {
				ClearTable(*cat, st, fx, *g, now, "You");
				res["ok"] = true;
			}
		} else if (op == "servedish") {
			auto g = guest();
			std::string dish = Lower(rq.value("dish", ""));
			int star = rq.value("star", 0);
			auto d = cat->FindDish(dish);
			if (!g || g->phase != Phase::kWaiting || !g->hungry) msg("This guest is not waiting for food.");
			else if (!d) msg("Unknown dish.");
			else {
				// 14.12.2026 plating table: a plated plate of this dish goes first; serving solo needs one
				Kitchen::Plate pl;
				int            ps = 0;
				bool           pc = false;
				bool           staff = ServersWorking(fx);
				if (Kitchen::TakePlated(dish, ps, pc, pl)) {
					g->items = { { dish, ps } };
					g->items.front().cold = pc;
					g->plates = { pl };
					g->hungry = false;
					Reserve(*g, +1);
					g->onTray = true;
					Deliver(*cat, st, *g, now, "You");
					res["ok"] = true;
					msg(std::format("You serve {} {} to the {}.", d->name, Stars(ps), TypeOf(g->type).name));
					return res;
				}
				if (!staff && !Kitchen::ShapeFor(*d).empty() && Kitchen::ShapeFor(*d) != "cup") {
					msg(std::format("Plate the {} at the plating table first (plate, then dish).", d->name));
					return res;
				}
				if (star < 1 || star > kStars || State::Count(st.dishes, dish, star) <= 0) star = StarFor(st, dish, "high");
				if (star <= 0 || !State::Remove(st.dishes, dish, star, 1)) msg(std::format("No {} left.", d->name));
				else {
					State::Prune(st.dishes);
					st.Touch();
					g->items = { { dish, star } };
					MarkTemp(*cat, g->items.front());
					std::string why;
					if (!Kitchen::TakePlates(*cat, { dish }, g->plates, why)) {
						State::Add(st.dishes, dish, star, 1);
						if (!g->items.front().cold) Kitchen::ReturnWarm(dish, star, now);
						g->items.clear();
						msg(why);
						return res;
					}
					g->hungry = false;
					Reserve(*g, +1);
					g->onTray = true;
					Deliver(*cat, st, *g, now, "You");
					res["ok"] = true;
					msg(std::format("You serve {} {} to the {}.", d->name, Stars(star), TypeOf(g->type).name));
				}
			}
		} else if (op == "alternative") {
			auto g = guest();
			if (!g || g->phase != Phase::kWaiting || g->onTray) msg("Not possible for this order.");
			else {
				int changed = 0;
				auto menu = EffectiveMenu(*cat, st, fx);
				for (auto& it : g->items) {
					if (StarFor(st, it.dish, RuleOf(it.dish)) > 0) continue;
					auto d = cat->FindDish(it.dish);
					std::string course = d ? Course(*d) : "main", best;
					int bestStar = 0;
					for (auto& m : menu) {
						auto md = cat->FindDish(m.dish);
						int  s = StarFor(st, m.dish, m.rule);
						if (md && s > bestStar && Course(*md) == course) bestStar = s, best = m.dish;
					}
					if (!best.empty()) it.dish = best, ++changed;
				}
				if (changed) {
					g->alternative = true;
					res["ok"] = true;
					msg(std::format("The guest accepts: {} (a little less happy).", ItemsText(*cat, g->items)));
				} else msg("Nothing comparable is in stock.");
			}
		} else if (op == "dismiss") {
			auto g = guest();
			if (!g || g->phase == Phase::kLeaving) msg("This guest is already leaving.");
			else {
				Leave(st, *g, "sent away with an apology");
				st.reputation = (std::max)(0.0, st.reputation - 1.0);
				st.Touch();
				++g_r.lost;
				res["ok"] = true;
				msg("You apologise. The guest leaves (-1 reputation).");
			}
		} else if (op == "menuadd" || op == "menuremove" || op == "menurule") {
			std::string dish = Lower(rq.value("dish", ""));
			auto d = cat->FindDish(dish);
			if (!d || !d->sellable) msg("Unknown dish.");
			else if (op == "menuadd") {
				Story::Emit("EV_MENU_ADD");
				if (g_r.autoMenu) {  // switching to a hand-picked menu starts from what the automatic menu showed
					g_r.menu.clear();
					for (auto& m : EffectiveMenu(*cat, st, fx)) g_r.menu.push_back(m);
					g_r.autoMenu = false;
				}
				bool has = std::any_of(g_r.menu.begin(), g_r.menu.end(), [&](auto& m) { return m.dish == dish; });
				if (has) res["ok"] = true;
				else if (auto card = CardOf(*d, fx); std::count_if(g_r.menu.begin(), g_r.menu.end(), [&](const MenuEntry& m) {
							 auto md = cat->FindDish(m.dish);
							 return md && CardOf(*md, fx) == card;
						 }) >= CardSlots(card, fx))
					msg(std::format("The {} card has {} places - remove a dish first.", card, CardSlots(card, fx)));
				else {
					g_r.menu.push_back({ dish, "high" });
					res["ok"] = true;
				}
			} else if (op == "menuremove") {
				if (g_r.autoMenu) {
					g_r.menu.clear();
					for (auto& m : EffectiveMenu(*cat, st, fx)) g_r.menu.push_back(m);
					g_r.autoMenu = false;
				}
				std::erase_if(g_r.menu, [&](auto& m) { return m.dish == dish; });
				res["ok"] = true;
			} else {
				std::string rule = Lower(rq.value("rule", "high"));
				if (rule != "high" && rule != "low" && !(rule.starts_with("min") && rule.size() == 4)) rule = "high";
				bool found = false;
				for (auto& m : g_r.menu)
					if (m.dish == dish) m.rule = rule, found = true;
				if (!found) g_r.menu.push_back({ dish, rule });
				res["ok"] = true;
			}
		} else if (op == "menuqty" || op == "menuoffer") {
			std::string dish = Lower(rq.value("dish", ""));
			auto m = EntryOf(dish);
			auto d = cat->FindDish(dish);
			if (!m || !d) msg("Put the dish on the menu first.");
			else if (op == "menuqty") {
				m->qty = std::clamp(rq.value("qty", 0), 0, 999);
				res["ok"] = true;
				msg(m->qty ? std::format("{}: {} portions today ({} ordered so far).", d->name, m->qty, m->sold) : std::format("{}: no limit - as long as there are portions.", d->name));
			} else {
				m->offer = std::clamp(rq.value("offer", 0), 0, 50);
				res["ok"] = true;
				msg(m->offer ? std::format("{} on offer: -{}% price. Guests order it more often and sometimes add a cheap extra.", d->name, m->offer) : std::format("{}: normal price again.", d->name));
			}
		} else if (op == "special") {
			std::string dish = Lower(rq.value("dish", ""));
			auto d = cat->FindDish(dish);
			if (!d || !d->sellable) msg("Unknown dish.");
			else {
				g_r.special = dish;
				g_r.specialByPlayer = true;
				g_r.specialDay = static_cast<int>(std::floor(now / 24.0));
				res["ok"] = true;
				msg(std::format("Dish of the day: {} (+15% gold, +2 reputation per portion; guests like it a little more).", d->name));
			}
		} else if (op == "menuauto") {
			g_r.autoMenu = rq.value("on", !g_r.autoMenu);
			res["ok"] = true;
			msg(g_r.autoMenu ? "Automatic menu: the dishes with the most portions are offered." : "Hand-picked menu.");
		} else if (op == "staffhire" || op == "stafffire") {   // 15.12.2026: normally in dialogue; ledger/test fallback
			auto id = Lower(rq.value("id", ""));
			std::string m = op == "staffhire" ? Staff::Hire(st, id) : Staff::Fire(id);
			res["ok"] = m.find("now works") != std::string::npos || m.find("has left") != std::string::npos;
			msg(m);
			g_syncQueued = true;
		} else if (op == "buy") {
			bool ok = false;
			msg(Buy(*cat, st, Lower(rq.value("id", "")), ok));
			res["ok"] = ok;
			if (ok) Story::Emit("EV_REST_BUY", { { "id", Lower(rq.value("id", "")) } });
			if (ok) {
				g_syncQueued = true;
				res["fade"] = !World::PlayerInRestaurant() || g_t.switchWhileInside || g_r.builds.empty();
			}
		} else if ((op == "design" || op == "slotbuy" || op == "slotset" || op == "slotclear") && GuestsInside()) {
			msg(kNotWithGuests);
		} else if (op == "design") {
			std::string slot = Lower(rq.value("slot", "")), v = World::NormVariant(rq.value("variant", ""));
			auto& slots = World::Get().slots;
			auto it = slots.find(slot);
			if (it == slots.end() || !it->second.contains(v)) msg("This design is not built in your restaurant.");
			else if (!VariantUnlocked(*cat, st, slot, v)) {
				auto u = DesignUpgrade(*cat, slot, v);
				msg(std::format("Unlock {} first.", u ? u->name : v));
			} else {
				g_r.design[slot] = v;
				SyncWorldNow(*cat, st);
				res["ok"] = true;
				res["fade"] = true;
				auto du = DesignUpgrade(*cat, slot, v);
				msg(du ? std::format("{}: {}.", Cap(slot), du->name) : std::format("{}: {}.", Cap(slot), Cap(v)));
				Story::Emit("EV_DESIGN_SET", { { "slot", slot }, { "variant", v } });   // 15.12.2026 tutorial: design table
			}
		} else if (op == "slotbuy" || op == "slotset" || op == "slotclear") {
			std::string slot = Lower(rq.value("slot", "")), type = Lower(rq.value("variant", ""));
			auto& ts = World::Get().tableSlots;
			auto it = ts.find(slot);
			if (it == ts.end()) msg("Unknown slot.");
			else if (it->second.stage > fx.houseStage) msg(std::format("This place opens with expansion {}.", it->second.stage));
			// 23.12.2026 (user): table places change only after closing time (nobody is sitting there) ...
			else if (!it->second.deco && g_r.open) msg("Close the restaurant first - tables and islands are changed after closing time.");
			// ... and at least one table always stays, otherwise the restaurant cannot open
			else if (!it->second.deco && (op == "slotclear" || IsIsland(type)) && [&] {
				for (auto& [s2, si2] : ts) {
					if (s2 == slot || si2.deco || si2.stage > fx.houseStage) continue;
					auto c = g_r.slotChoice.find(s2);
					if (c != g_r.slotChoice.end() && !c->second.empty() && !IsIsland(c->second)) return false;
				}
				return true;
			}()) msg("At least one table must stay - otherwise the restaurant cannot open.");
			else if (op == "slotclear") {
				g_r.slotChoice[slot] = "";
				SyncWorldNow(*cat, st);
				res["ok"] = true;
				res["fade"] = true;
			} else if (!it->second.variants.contains(type)) msg("This layout is not built for this place.");
			else if (op == "slotset" && !SlotOwns(*cat, slot, type)) msg("Buy this layout first.");
			else {
				bool ok = true;
				if (!SlotOwns(*cat, slot, type)) {
					auto u = FurnishType(*cat, type);
					// pay like an upgrade, but the furnishing is owned per slot (st.upgrades stays untouched)
					auto why = u ? Rules::UpgradeBlockReason(*cat, st, *u, fx, true) : std::string{};
					if (why == "Already built.") why.clear();
					if (u && why.empty()) {
						if (u->costGold > 0 && !Game::RemovePlayerGold(u->costGold)) why = "Not enough gold.";
						else {
							Rules::SpendReputation(st, u->costReputation);
							for (auto& m : u->materials) {
								int need = m.qty;
								for (int s2 = m.minStars; s2 <= kStars && need > 0; ++s2) {
									int take = (std::min)(need, State::Count(st.stock, m.item, s2));
									State::Remove(st.stock, m.item, s2, take);
									need -= take;
								}
							}
							State::Prune(st.stock);
							st.stats.goldSpent += u->costGold;
							st.Touch();
							g_r.slotOwned.insert(slot + ":" + type);
							Log(std::format("Bought {} for place {}.", u->name, slot));
						}
					}
					if (!why.empty()) {
						msg(why);
						ok = false;
					}
				}
				if (ok) {
					g_r.slotChoice[slot] = type;
					SyncWorldNow(*cat, st);
					res["ok"] = true;
					res["fade"] = true;
					auto u = FurnishType(*cat, type);
					msg(std::format("Place {}: {}.", slot, u ? u->name : Cap(type)));
					Story::Emit("EV_SLOT_SET", { { "kind", slot.starts_with("d") ? "deco" : "table" }, { "slot", slot }, { "type", type } });
				}
			}
		} else if (op == "collectcash") {
			int n = CashBoxGold();
			auto box = World::Ref(World::Get().cashBox);
			if (n <= 0 || !box) msg("The cash box is empty.");
			else {
				box->RemoveItem(Gold(), n, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
				if (auto pc = RE::PlayerCharacter::GetSingleton()) pc->AddObjectToContainer(Gold(), nullptr, n, nullptr);
				res["ok"] = true;
				msg(std::format("You take {} gold from the cash box.", n));
			}
		} else msg("Unknown action.");
		Rules::SyncGlobals(*cat, st);
		return res;
	}

	void OnDataLoaded()
	{
		LoadTuning();
		World::Discover(g_settings, *Data::Get());
	}

	void OnGameLoaded()
	{
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			CleanLoadedGuests(*cat, st);
			g_r.guests.clear();
			g_r.lastTick = -1;
			g_wasInside = false;
			g_upgradeSig = UpgradeSig(st);
			if (g_r.nextCriticAt < 0) g_r.nextCriticAt = Game::GameHours() + 24.0 * g_t.criticEveryDays;
			if (World::Get().ready) SyncWorldNow(*cat, st);
		}
		if (!g_sinkRegistered)
			if (auto src = RE::ScriptEventSourceHolder::GetSingleton()) {
				src->AddEventSink<RE::TESActivateEvent>(&g_activate);
				if (auto ui = RE::UI::GetSingleton()) ui->AddEventSink<RE::MenuOpenCloseEvent>(&g_dialogue);
				g_sinkRegistered = true;
			}
		if (!g_running.exchange(true)) Heartbeat();
		auto qf = EspIndex::Lookup("DIS_GuestQuest");   // 15.12.2026: merged into deliciousinskyrim.esp (one plugin only)
		if (!qf || !qf->As<RE::TESQuest>()) logger::warn("restaurant: DIS_GuestQuest not found - guests cannot walk or sit (they are teleported to their seats)");
	}

	int GuestsPresent()
	{
		std::scoped_lock l(State::Get().lock);
		return static_cast<int>(g_r.guests.size());
	}

	void Save(SKSE::SerializationInterface* s)
	{
		std::string text;
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			try {
				text = ToJson().dump();
			} catch (const std::exception& e) {
				logger::error("co-save: restaurant state not serialized: {}", e.what());
				return;
			}
		}
		if (!s->OpenRecord(kRecord, kVersion)) return;
		std::uint32_t n = static_cast<std::uint32_t>(text.size());
		s->WriteRecordData(n);
		s->WriteRecordData(text.data(), n);
	}

	void Load(SKSE::SerializationInterface* s, std::uint32_t version, std::uint32_t length)
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		g_r = RState{};
		std::uint32_t n = 0;
		if (version != kVersion || length < sizeof(n) || s->ReadRecordData(n) != sizeof(n) || n > length - sizeof(n)) {
			logger::error("co-save: restaurant record broken - fresh restaurant state");
			return;
		}
		std::string text(n, '\0');
		if (s->ReadRecordData(text.data(), n) != n) return;
		try {
			FromJson(json::parse(text));
			// created refs (0xFF...) keep their id; plugin refs are not stored
			logger::info("co-save: restaurant loaded ({} bytes, {} build(s), {} guest(s) to clean)", n, g_r.builds.size(), g_loadedGuests.size());
		} catch (const std::exception& e) {
			logger::error("co-save: restaurant state not parsed ({})", e.what());
			g_r = RState{};
		}
	}

	void Revert()
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		g_r = RState{};
		Kitchen::FromJson(json::object());
		Staff::Revert();
		g_loadedGuests.clear();
	}

	// =============================================================================================== Papyrus
	namespace
	{
		using Tag = RE::StaticFunctionTag;
		using Str = RE::BSFixedString;
		std::string S(const Str& s) { return s.empty() ? std::string{} : Lower(std::string(s.c_str())); }

		bool OpenLedger(Tag*, Str tab) { return LedgerUI::Open(S(tab)); }
		bool IsLedgerOpen(Tag*) { return LedgerUI::IsOpen(); }

		// 16.12.2026 test hook: a group of n guests at one shared table (normally from renown rank 3)
		void ForceGroup(Tag*, std::int32_t n)
		{
			n = std::clamp(n, 2, 4);
			SafeTask("restaurant force group", [n] {
				auto  cat = Data::Get();
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				if (!World::PlayerInRestaurant()) return;
				auto fx = Rules::ComputeEffects(*cat, st);
				int got = 1;
				static int s_testGroup = 9000;
				g_spawnTable = GroupTable(fx, n, got);
				if (!g_spawnTable || got < 2) { g_spawnTable = 0; Game::NotifySystem("Delicious: no free table for a group."); return; }
				g_spawnGroup = s_testGroup++;
				std::string why;
				int came = 0;
				for (int k = 0; k < got && Spawn(*cat, st, fx, Game::GameHours(), why); ++k) ++came;
				g_spawnTable = 0;
				g_spawnGroup = 0;
				logger::info("restaurant: test group of {} guests at one table", came);
			});
		}
		void ForceGuests(Tag*, std::int32_t n)
		{
			n = std::clamp(n, 1, 16);
			SafeTask("restaurant force guests", [n] {
				auto  cat = Data::Get();
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				if (!World::PlayerInRestaurant()) {
					Game::NotifySystem("Delicious: go into the restaurant first.");
					return;
				}
				auto fx = Rules::ComputeEffects(*cat, st);
				int  ok = 0;
				std::string why;
				for (int i = 0; i < n; ++i) {
					if (!Spawn(*cat, st, fx, Game::GameHours(), why)) break;
					++ok;
				}
				Game::NotifySystem(std::format("Delicious: {} guest(s) arrive{}", ok, ok < n ? " (" + why + ")" : "."));
			});
		}

		void ServeAll(Tag*)
		{
			SafeTask("restaurant serve all", [] {
				auto  cat = Data::Get();
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				int n = 0;
				int none = 0;
				for (auto& g : g_r.guests)
					if (g.phase == Phase::kWaiting) {
						if (g.hungry) {  // solo phase: pick the best dish in stock (wish first, then stars)
							std::string best;
							int bestStar = 0, bestScore = -1;
							for (auto& [id, row] : st.dishes) {
								auto d = cat->FindDish(id);
								if (!d || !d->sellable) continue;
								int s = StarFor(st, id, "high");
								if (s <= 0) continue;
								int score = (d->category == g.wish ? 10 : 0) + s;
								if (score > bestScore) bestScore = score, best = id, bestStar = s;
							}
							if (best.empty() || !State::Remove(st.dishes, best, bestStar, 1)) {
								++none;
								continue;
							}
							State::Prune(st.dishes);
							st.Touch();
							g.items = { { best, bestStar } };
							MarkTemp(*cat, g.items.front());
							g.hungry = false;
						} else if (!g.onTray && !TakeItems(*cat, st, g).empty()) {
							++none;
							continue;
						}
						g.onTray = true;
						Deliver(*cat, st, g, Game::GameHours(), "You");
						++n;
					}
				Game::NotifySystem(std::format("Delicious: {} order(s) served{}.", n, none ? std::format(", {} without a dish in stock", none) : ""));
				LedgerUI::RefreshIfOpen();
			});
		}

		void FinishBuilds(Tag*)
		{
			SafeTask("restaurant finish builds", [] {
				auto  cat = Data::Get();
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				int n = CompleteBuilds(*cat, st, Game::GameHours(), World::PlayerInRestaurant(), true);
				SyncWorldNow(*cat, st);
				Game::NotifySystem(std::format("Delicious: {} build(s) finished.", n));
				LedgerUI::RefreshIfOpen();
			});
		}

		Str BuyUpgrade(Tag*, Str id)
		{
			std::string m;
			{
				auto  cat = Data::Get();
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				bool ok = false;
				m = Buy(*cat, st, S(id), ok);
				if (ok) g_syncQueued = true;
			}
			LedgerUI::RefreshIfOpen();
			return m.c_str();
		}

		Str SetDesign(Tag*, Str slot, Str variant)
		{
			std::string sl = S(slot), v = S(variant);
			SafeTask("restaurant design", [sl, v] {
				auto r = LedgerAction({ { "op", "design" }, { "slot", sl }, { "variant", v } });
				for (auto& m : r["messages"]) Game::Notify(m.get<std::string>());
			});
			return "";
		}

		void SetOpen(Tag*, bool on)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			bool was = g_r.open;
			g_r.open = on;
			if (was && !on) CloseAndReset(st);
		}

		bool IsOpenNow(Tag*)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			auto fx = Rules::ComputeEffects(*cat, st);
			return g_r.open && HoursOk(fx, std::fmod(Game::GameHours(), 24.0));
		}

		Str GetStatus(Tag*)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			auto& w = World::Get();
			auto  fx = Rules::ComputeEffects(*cat, st);
			int   active = static_cast<int>(World::Seats().size());
			auto [o, c] = Hours(fx);
			std::string s = std::format("Restaurant: house {} | {} | hours {}-{} | inside {} | guests {} | seats {} (named {}, data cap {}) | servers {}{} | builds {} | served {} lost {} | world {}{}",
				fx.houseStage, g_r.open ? "open" : "closed", o, c, World::PlayerInRestaurant(), g_r.guests.size(), active, w.namedSeats.size(), SeatCap(fx),
				Servers(fx), g_r.strike ? " (strike)" : "", g_r.builds.size(), g_r.served, g_r.lost, w.ready ? "ok" : "NOT READY", w.problem.empty() ? "" : " - " + w.problem);
			for (auto& [slot, v] : g_r.design) s += std::format(" | {}={}", slot, v);
			for (auto& [slot, v] : g_r.slotChoice) s += std::format(" | {}:{}", slot, v.empty() ? "-" : v);
			return s.c_str();
		}

		void Resync(Tag*) { g_syncQueued = true; }

		// debug: per guest phase, current AI package, linked ref (no keyword), chair, distance, sit state
		Str DebugGuests(Tag*)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			std::string out = std::format("{} guest(s), {} usable seat(s)", g_r.guests.size(), World::Seats().size());
			for (auto& g : g_r.guests) {
				auto a = ActorOf(g);
				auto chair = World::Ref(g.place.chair);
				std::string pkg = "-", link = "-";
				int sit = -1;
				float dist = -1.0f;
				if (a) {
					if (auto p = a->GetCurrentPackage()) pkg = std::format("{:08X}", p->GetFormID());
					if (auto lr = a->GetLinkedRef(nullptr)) link = std::format("{:08X}", lr->GetFormID());
					sit = static_cast<int>(a->AsActorState()->GetSitSleepState());
					if (chair) dist = a->GetPosition().GetDistance(chair->GetPosition());
				}
				auto line = std::format(" | #{} {} {} pkg {} link {} chair {:08X}{} dist {:.0f} sit {} alias Sit{:02}", g.id, g.type, PhaseName(g.phase), pkg, link,
					g.place.chair, chair && chair->IsDisabled() ? "(disabled)" : "", dist, sit, g.sitSlot);
				out += line;
				logger::info("restaurant debug:{}", line);
			}
			return out.c_str();
		}

		void DismissGuests(Tag*)
		{
			SafeTask("restaurant dismiss", [] {
				auto  cat = Data::Get();
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				SettleAll(*cat, st, Rules::ComputeEffects(*cat, st), Game::GameHours(), "dismissed");
			});
		}

		bool ActivateRef(Tag*, RE::TESObjectREFR* ref, Str mode)
		{
			std::string m = S(mode);
			if (m.empty() && ref) {
				auto& w = World::Get();
				auto id = ref->GetFormID();
				m = w.passes.contains(id) ? "orders" : w.boards.contains(id) ? "menu" : "staff";
			}
			return LedgerUI::Open(m);
		}
	}

	bool RegisterPapyrus(RE::BSScript::IVirtualMachine* vm)
	{
		// 15.12.2026 (release: no foreign dependency, one plugin): guest helpers formerly from PO3 / DeliciousGuests.esp
		if (TestMenu::NativeAllowed("GuestQuestNative")) vm->RegisterFunction("GuestQuestNative"sv, "DIS_GuestCtl"sv, +[](RE::StaticFunctionTag*) -> RE::TESQuest* {
			auto f = EspIndex::Lookup("DIS_GuestQuest");
			return f ? f->As<RE::TESQuest>() : nullptr;
		});
		if (TestMenu::NativeAllowed("Link")) vm->RegisterFunction("Link"sv, "DIS_GuestCtl"sv, +[](RE::StaticFunctionTag*, RE::TESObjectREFR* ref, RE::TESObjectREFR* target, RE::BGSKeyword* kw) {
			if (!ref) return;
			auto x = ref->extraList.GetByType<RE::ExtraLinkedRef>();
			if (!x) {
				if (!target) return;
				x = RE::BSExtraData::Create<RE::ExtraLinkedRef>();
				if (!x) return;
				std::construct_at(&x->linkedRefs);
				ref->extraList.Add(x);
			}
			for (auto& e : x->linkedRefs)
				if (e.keyword == kw) { e.refr = target; return; }
			if (target) x->linkedRefs.push_back({ kw, target });
		});
		// 16.12.2026 (test: a move package does NOT take a new target while it runs - the guests stood at the first corner):
		// the walk over the network is a Papyrus loop of PathToReference calls (like the servers' walks). It asks the DLL for
		// point i of the guest's route; None = the end (or the walk was cancelled, e.g. moved / sat down)
		if (TestMenu::NativeAllowed("NetPoint")) vm->RegisterFunction("NetPoint"sv, "DIS_GuestCtl"sv, +[](RE::StaticFunctionTag*, RE::Actor* a, std::int32_t i) -> RE::TESObjectREFR* {
			if (!a || i < 0) return nullptr;
			std::scoped_lock l(State::Get().lock);
			for (auto& g : g_r.guests) {
				if (ActorOf(g) != a) continue;
				if (!g.netWalk) return nullptr;
				std::size_t k = g.netBase + static_cast<std::size_t>(i);
				if (k < g.route.size()) {
					auto t = RE::TESForm::LookupByID<RE::TESObjectREFR>(g.route[k]);
					if (k != g.routeI || i == 0) {   // log each new point once (the loop also asks to check for a cancel)
						auto ap = a->GetPosition();
						logger::info("restaurant: guest #{} net point {}/{} -> {:.0f} {:.0f} (at {:.0f} {:.0f})", g.id, k + 1, g.route.size(),
						             t ? t->GetPosition().x : 0.0f, t ? t->GetPosition().y : 0.0f, ap.x, ap.y);
					}
					g.routeI = k;
					return t;
				}
				if (g.phase == Phase::kLeaving && k == g.route.size()) { g.routeI = k; return World::Ref(World::Get().exit); }
				return nullptr;
			}
			return nullptr;
		});
		if (TestMenu::NativeAllowed("NetArrived")) vm->RegisterFunction("NetArrived"sv, "DIS_GuestCtl"sv, +[](RE::StaticFunctionTag*, RE::Actor* a) {
			if (!a) return;
			std::scoped_lock l(State::Get().lock);
			for (auto& g : g_r.guests) if (ActorOf(g) == a && g.netWalk) g.netArrived = true;
		});
		constexpr auto C = "DIS_Restaurant"sv;
		if (TestMenu::NativeAllowed("OpenLedger")) vm->RegisterFunction("OpenLedger"sv, C, OpenLedger);
		if (TestMenu::NativeAllowed("IsLedgerOpen")) vm->RegisterFunction("IsLedgerOpen"sv, C, IsLedgerOpen);
		if (TestMenu::NativeAllowed("ForceGuests")) vm->RegisterFunction("ForceGuests"sv, C, ForceGuests);
		if (TestMenu::NativeAllowed("ForceGroup")) vm->RegisterFunction("ForceGroup"sv, C, ForceGroup);
		if (TestMenu::NativeAllowed("ServeAll")) vm->RegisterFunction("ServeAll"sv, C, ServeAll);
		if (TestMenu::NativeAllowed("FinishBuilds")) vm->RegisterFunction("FinishBuilds"sv, C, FinishBuilds);
		if (TestMenu::NativeAllowed("BuyUpgrade")) vm->RegisterFunction("BuyUpgrade"sv, C, BuyUpgrade);
		if (TestMenu::NativeAllowed("SetDesign")) vm->RegisterFunction("SetDesign"sv, C, SetDesign);
		if (TestMenu::NativeAllowed("SetOpen")) vm->RegisterFunction("SetOpen"sv, C, SetOpen);
		if (TestMenu::NativeAllowed("IsOpenNow")) vm->RegisterFunction("IsOpenNow"sv, C, IsOpenNow);
		if (TestMenu::NativeAllowed("GetStatus")) vm->RegisterFunction("GetStatus"sv, C, GetStatus);
		if (TestMenu::NativeAllowed("Resync")) vm->RegisterFunction("Resync"sv, C, Resync);
		if (TestMenu::NativeAllowed("DebugGuests")) vm->RegisterFunction("DebugGuests"sv, C, DebugGuests);
		if (TestMenu::NativeAllowed("DismissGuests")) vm->RegisterFunction("DismissGuests"sv, C, DismissGuests);
		if (TestMenu::NativeAllowed("ActivateRef")) vm->RegisterFunction("ActivateRef"sv, C, ActivateRef);
		logger::info("Papyrus natives registered (script DIS_Restaurant)");
		return true;
	}

	bool ServiceDemand(const Catalog& cat, const State& st, std::map<std::string, int>& need, std::map<std::string, int>& wishCats)
	{
		auto fx = Rules::ComputeEffects(cat, st);
		bool running = g_r.open || (AutoOpen(st, fx) && HoursOk(fx, std::fmod(Game::GameHours(), 24.0)));
		if (!running) return false;
		std::map<std::string, int> dishes;
		for (auto& g : g_r.guests) {
			if (g.phase != Phase::kWaiting || g.served || g.onTray) continue;
			if (g.hungry) {
				++wishCats[g.wish];
				continue;
			}
			for (auto& it : g.items) ++dishes[it.dish];
		}
		// outputs of intermediate recipes (an ingredient made in the kitchen)
		std::map<std::string, const Dish*> maker;
		for (auto& [id, d] : cat.dishes)
			if (!d.outputIsDish && !d.outputId.empty()) maker.emplace(d.outputId, &d);
		std::function<void(const Dish&, int, int)> add = [&](const Dish& d, int portions, int depth) {
			if (portions <= 0) return;
			need[d.id] += portions;
			if (depth >= 3) return;
			int batches = (portions + (std::max)(1, d.outputQty) - 1) / (std::max)(1, d.outputQty);
			for (auto& s : d.slots) {
				if (s.optional) continue;
				for (auto& o : s.options) {
					auto m = maker.find(o);
					if (m == maker.end()) continue;
					int missing = s.qty * batches - State::Total(st.stock, o);
					if (missing > 0) add(*m->second, missing, depth + 1);
				}
			}
		};
		for (auto& [id, n] : dishes)
			if (auto d = cat.FindDish(id)) add(*d, n - State::Total(st.dishes, id) - Cooking::JobPortions(st, id), 0);   // still on the stove counts
		return true;
	}

	json OpenTickets(const Catalog& cat, const State& st, const std::string& station)
	{
		json out = json::array();
		std::map<std::string, int> stock, warm, jobs, inter;
		std::map<std::string, const Dish*> maker;
		for (auto& [id, d] : cat.dishes)
			if (!d.outputIsDish && !d.outputId.empty()) maker.emplace(d.outputId, &d);
		auto sname = [&](const std::string& s) { return cat.StationName(s); };
		// 15.12.2026 new cooking flow (solo): choose the dish at the plating table -> parts at the stations -> plate it -> carry it
		bool staff = ServersWorking(Rules::ComputeEffects(cat, st));
		std::map<std::string, int> plated, planned;
		for (auto& p : Kitchen::PlannedDishes()) ++planned[p];
		for (auto& g : g_r.guests) {
			if (g.phase != Phase::kWaiting || g.served || g.onTray || g.hungry) continue;
			for (auto& it : g.items) {
				auto d = cat.FindDish(it.dish);
				if (!d) continue;
				if (!stock.contains(d->id)) {
					stock[d->id] = State::Total(st.dishes, d->id);
					warm[d->id] = Kitchen::WarmPortions(d->id);
					jobs[d->id] = Cooking::JobPortions(st, d->id);
				}
				std::string step, at, cookId = d->id;
				if (!plated.contains(d->id)) plated[d->id] = Kitchen::PlatedCount(d->id);
				if (!staff && plated[d->id] > 0) {
					--plated[d->id];
					step = "Plated - take it from the plating table to the table";
				} else if (!staff && stock[d->id] > 0) {
					--stock[d->id];
					if (planned[d->id]-- > 0) step = "Finished - activate the plating table to plate it";
					else step = "Finished - set a plate for it at the plating table, then activate it";
				} else if (!staff && jobs[d->id] <= 0 && planned[d->id] <= 0) {
					step = "Choose it at the plating table first";
				} else if (stock[d->id] > 0) {
					--stock[d->id];
					if (!Kitchen::IsHot(*d) || warm[d->id]-- > 0) step = "Ready - take it from the pass to the table";
					else step = "Cold - reheat it in the pot (Kitchen & Cellar) or serve it cold", at = "hearth";
				} else if (jobs[d->id] > 0) {
					--jobs[d->id];
					step = std::format("On the {} - pick it up there when it is done", sname(d->station)), at = d->station;
				} else {
					// a missing intermediate first (mash before "fish with mash")
					const Dish* first = nullptr;
					for (auto& s : d->slots) {
						if (s.optional || first) continue;
						for (auto& o : s.options) {
							auto m = maker.find(o);
							if (m == maker.end()) continue;
							if (!inter.contains(o)) inter[o] = State::Total(st.stock, o);
							if (inter[o] >= s.qty) {
								inter[o] -= s.qty;
								first = nullptr;
								break;
							}
							first = m->second;
						}
					}
					if (first) step = std::format("First: {} at the {}", first->name, sname(first->station)), at = first->station, cookId = first->id;
					else step = std::format("Cook it at the {}", sname(d->station)), at = d->station;
				}
				out.push_back({ { "table", g.place.label.empty() ? std::string("?") : g.place.label }, { "dish", d->id }, { "dishName", d->name },
					{ "step", step }, { "station", at }, { "stationName", at.empty() ? std::string{} : sname(at) }, { "here", !at.empty() && at == station },
					{ "cookId", cookId } });
			}
		}
		return out;
	}

	std::string CarryText()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		if (!cat) return {};
		if (int p = Kitchen::CarriedPlates(), c = Kitchen::CarriedCups(); p + c > 0) {   // 14.12.2026 dirty dishes in hand
			bool bar = !World::Get().barSinks.empty() && Kitchen::BarSinkSlots(Rules::ComputeEffects(*cat, st)) > 0;
			std::string t;
			if (p) t = std::format("{} plate{} to the sink", p, p == 1 ? "" : "s");
			if (c) t += std::format("{}{} cup{} to the {}", t.empty() ? "" : " \xC2\xB7 ", c, c == 1 ? "" : "s", bar ? "bar sink" : "sink");
			return std::format("dirty|{}|{}|{}", p, c, t);
		}
		auto g = SlipGuest();
		if (g && g->onTray) {   // 14.12.2026: what is in your hands now, and how much of the order still waits at the pass
			auto hand = ItemsAt(*g, 1);
			auto rest = ItemsAt(*g, 0).size();
			return std::format("carry|{}|{}{}", g->place.label, hand.empty() ? std::string("fetch the next dish at the pass") : ItemsText(*cat, hand),
				rest ? std::format("  (+{} at the pass)", rest) : std::string{});
		}
		if (g) return std::format("order|{}|{}", g->place.label, ItemsText(*cat, g->items));
		// 14.12.2026: nothing in hand - tell the player which tables want something (several at once in one line)
		if (ServersWorking(Rules::ComputeEffects(*cat, st))) return {};
		std::vector<std::string> order, serve, clear;
		for (auto& x : g_r.guests) {
			auto label = x.place.label.empty() ? std::string("?") : x.place.label;
			auto add = [&](std::vector<std::string>& v) { if (std::find(v.begin(), v.end(), label) == v.end()) v.push_back(label); };   // one table = one entry
			if (x.phase == Phase::kWaiting && x.hungry) add(order);
			else if (x.phase == Phase::kWaiting && !x.onTray && !x.served) add(serve);
			else if (x.phase == Phase::kCourseDone) add(clear);
		}
		if (order.empty() && serve.empty() && clear.empty()) return {};
		auto join = [](const std::vector<std::string>& v) {
			std::string o;
			for (auto& x : v) o += (o.empty() ? "" : ", ") + x;
			return o;
		};
		std::string t;
		if (!order.empty()) t += std::format("wants to order: {}", join(order));
		if (!serve.empty()) t += std::format("{}waiting for food: {}", t.empty() ? "" : " \xC2\xB7 ", join(serve));
		if (!clear.empty()) t += std::format("{}clear the table: {}", t.empty() ? "" : " \xC2\xB7 ", join(clear));
		if (!serve.empty()) {   // 14.12.2026 bon line outside the menu: the next step of the oldest open order
			auto tk = OpenTickets(*cat, st, std::string{});
			if (tk.is_array() && !tk.empty())
				t += std::format(" \xC2\xB7 next: {} ({}) - {}", tk[0].value("dishName", std::string{}), tk[0].value("table", std::string{}), tk[0].value("step", std::string{}));
		}
		int n = static_cast<int>(order.size() + serve.size() + clear.size());
		return std::format("calls|{}|{}", n, t);
	}

	// 18.12.2026 (user: "dass die Bewerber reinkommen und sich auch an den Tisch setzen ... wie Gaeste"): applicants are only there
	// while the restaurant is closed - every one gets a seat at a different table (alias slots from the top, guests start at 0),
	// appears at the entry and walks to the seat like a guest; with the cell not loaded he is set beside the chair
	// 18.12.2026 test: applicants still seated from before (kept by staff SyncWorld) held their table + Sit alias, but every call picked
	// from table 1 and slot 31 again - a new applicant got the SAME alias (the seated one lost her sit package while sitting = the
	// 11:38 crash state) and her table (could not sit). Now the seated ones keep table + slot until staff releases them.
	struct AppSeat { int slot; std::string table; RE::FormID chair; };
	std::map<RE::FormID, AppSeat> g_appSeats;   // game thread
	double AppNow() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
	std::map<std::string, double> g_vacatedAt;   // table -> real time its applicant left (Kontrolle 18.12.: the chair of one who just
	                                             // stood up is still taken in that frame - the next applicant stood beside it)
	void ApplicantUnseated(RE::FormID actor)   // 0 = all (game load)
	{
		if (!actor) { g_appSeats.clear(); g_vacatedAt.clear(); return; }
		if (auto it = g_appSeats.find(actor); it != g_appSeats.end()) {
			g_vacatedAt[it->second.table] = AppNow();
			g_appSeats.erase(it);
		}
	}
	// a seated applicant must really sit: up to 2 more tries 4 s apart (the furniture may still be released by the one before)
	void CheckApplicantsSeated(int tries)
	{
		std::thread([tries] {
			std::this_thread::sleep_for(std::chrono::seconds(4));
			SafeTask("applicants sit check", [tries] {
				bool again = false;
				for (auto& [id, as] : g_appSeats) {
					auto a = RE::TESForm::LookupByID<RE::Actor>(id);
					auto chair = World::Ref(as.chair);
					if (!a || !chair || a->IsDisabled() || !a->Is3DLoaded()) continue;
					if (a->AsActorState()->GetSitSleepState() != RE::SIT_SLEEP_STATE::kNormal) continue;
					logger::info("staff: applicant {} is not seated yet - sit again ({} tries left)", a->GetDisplayFullName(), tries);
					Ctl("SitNow", static_cast<RE::Actor*>(a), static_cast<RE::TESObjectREFR*>(chair));
					again = true;
				}
				if (again && tries > 1) CheckApplicantsSeated(tries - 1);
			});
		}).detach();
	}

	void SeatApplicants(const std::vector<RE::Actor*>& actors)
	{
		try {
			if (actors.empty() || g_r.open) return;
			auto& w = World::Get();
			std::set<std::string> tables;   // by table number (label) - the same key the guests use
			std::set<int>         slots;
			for (auto& a : actors)
				if (a) g_appSeats.erase(a->GetFormID());   // re-seated: its old place is free again
			for (auto& [id, as] : g_appSeats) tables.insert(as.table), slots.insert(as.slot);
			std::vector<const World::Seat*> pick;
			for (int pass = 0; pass < 2; ++pass)   // first tables nobody left a moment ago, then those too
				for (auto& s : World::Seats()) {
					if (s.staffOnly || !s.chair || pick.size() >= actors.size()) continue;
					auto c = World::Ref(s.chair);
					if (!c || c->IsDisabled()) continue;
					std::string tk = !s.label.empty() ? s.label : std::format("~{:08X}", s.table ? s.table : s.chair);
					if (tables.contains(tk)) continue;
					if (pass == 0)
						if (auto v = g_vacatedAt.find(tk); v != g_vacatedAt.end() && AppNow() - v->second < 30.0) continue;
					tables.insert(tk);
					pick.push_back(&s);
				}
			auto exit = World::Ref(w.exit);
			int nextSlot = kSitSlots - 1;
			for (std::size_t i = 0; i < actors.size() && i < pick.size(); ++i) {
				auto a = actors[i];
				auto chair = World::Ref(pick[i]->chair);
				if (!a || !chair) continue;
				while (nextSlot >= 0 && slots.contains(nextSlot)) --nextSlot;
				if (nextSlot < kSitSlots - 8) { logger::warn("staff: no free Sit alias for applicant {}", a->GetDisplayFullName()); break; }   // Sit24..31 only
				int slot = nextSlot--;
				slots.insert(slot);
				g_appSeats[a->GetFormID()] = { slot, !pick[i]->label.empty() ? pick[i]->label : std::format("~{:08X}", pick[i]->table ? pick[i]->table : pick[i]->chair), pick[i]->chair };
				// 18.12. test: walked from the entry with ApproachSeat they were still standing at the door after 25 s (the guests need
				// the fixed way points for that walk). Applicants come in the morning while the restaurant is closed - set beside the
				// chair and sat down at once, so the player finds them seated
				RE::FormID spot = ApproachSpot(pick[i]->chair, pick[i]->table);
				a->MoveTo(spot ? World::Ref(spot) : chair);
				Ctl("Seat", static_cast<RE::Actor*>(a), static_cast<RE::TESObjectREFR*>(chair), static_cast<RE::TESObjectREFR*>(exit), static_cast<std::int32_t>(slot));
				Ctl("SitNow", static_cast<RE::Actor*>(a), static_cast<RE::TESObjectREFR*>(chair));
				logger::info("staff: applicant {} comes in and sits at {} (alias Sit{:02})", a->GetDisplayFullName(), pick[i]->label, slot);
			}
			if (!pick.empty()) CheckApplicantsSeated(2);
		} catch (...) { logger::warn("restaurant: seating the applicants failed"); }
	}
}
