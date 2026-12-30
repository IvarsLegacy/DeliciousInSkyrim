#include "addons.h"
#include "testmenu.h"
#include "dungeon.h"
#include "area.h"
#include "skills.h"
#include "bosses.h"
#include "config.h"
#include "ui_story.h"
#include "economy.h"
#include "espindex.h"
#include "forestprog.h"
#include "gathering.h"
#include "story.h"
#include "util.h"

#include <bit>
#include <thread>

// Food dungeon runs (rules of 09.12.2026, lighter than the roguelike mod):
//  - leave any time with the lesser power EE_DngLeavePower (granted on entry, removed on exit), exit door at the entry too
//  - sections along the path (markers EE_DngSec_<id>_<s>); enemies of a section are spawned by this module when the player
//    reaches the section trigger; gate EE_DngGate_<id>_<s> (between s and s+1) opens when all OUR enemies of s are dead
//  - the player cannot die inside: essential while in a run, bleedout or falling below EE_DngFloor_<id> = escape to the
//    hatch with a loss of runRules.escapeLossFraction of the units booked during this raid
//  - saving allowed: run/section state, spawned refs and raid loot are in the co-save; on load the uncleared active section
//    respawns if its enemies are gone, cleared sections stay open
namespace DIS::Dungeon
{
	namespace
	{
		struct Def
		{
			std::string id, name, cell, theme;
			int         tier{ 1 };
			double      weight{ 1.0 };
			bool        rare{ false };
			json        req = json::object();
			double      firstRep{ 0.0 };
			int         crystal{ 0 };                  // 11.12.: 1..4 = holds a heartlight crystal (first boss kill)
			std::vector<std::string> lumiFirst;        // Lumi lines queued on the first visit
			// phase 2 (11.12.2026): roguelike routes from whole small cells
			bool        block{ false };                // a building block of a route (never rolled on its own)
			bool        bossRoom{ false };             // block = boss room (end of a route)
			std::string route;                         // route def: theme key (cell empty) / block: its theme
			std::string lootTheme;                     // 11.12. dngcontent: loot table theme (dungeons.json lootThemes)
		};
		struct RouteDef
		{
			std::vector<std::string> blocks, bosses;
			int                      lmin{ 3 }, lmax{ 5 };
			double                   fork{ 0.5 };
		};
		std::map<std::string, RouteDef> g_routes;   // theme -> pools
		std::set<RE::FormID>            g_exitBases;  // DOOR bases of the route exits
		std::vector<Def>                                                g_defs;
		std::map<std::string, std::vector<std::pair<std::string, int>>> g_drops;  // theme -> (data id, count)

		// 12.12. (user idea, DESIGN/26): hidden pantry - sometimes one small static at a wall has no collision, walking into it leads
		// to ONE shared treasure room (EE_DngSecret); skill Hidden Paths shows the spot with a golden shimmer
		struct SecretRun
		{
			int           at{ -1 };        // route index from which a spot is searched, -1 = no hidden room in this run
			std::string   block, tried;    // block that holds the spot / block already searched without success
			std::uint32_t local{ 0 };      // local FormID of the static
			bool          inside{ false }, entered{ false };
			RE::NiPoint3  back;            // where the player stood before he walked in
		};
		struct Run
		{
			SecretRun                  secret;
			std::map<std::string, int> clears;
			std::set<std::string>      firstDone;
			std::string                next;      // rolled destination of the hatch
			std::string                current;   // dungeon the player is in ("" = none)
			bool                       bossDown{ false };
			int                        total{ 0 };
			int                        section{ -1 };  // highest section entered in this run
			int                        lastSection{ 0 };
			std::uint32_t              cleared{ 0 };   // bit s = section s cleared
			std::vector<RE::FormID>    spawned;        // our enemies of the active section (dynamic refs)
			std::vector<std::tuple<std::string, int, int>> raidLoot;  // (id, star, units) booked during this raid
			bool                       essential{ false };            // we made the player essential
			// dungeon block 11.12.2026 (DESIGN/17): Willa's key, heartlight crystals, pedestals
			bool                       keyQuest{ false }, keyFound{ false }, doorSpoken{ false }, pedestalsShown{ false }, pedNearSaid{ false };
			std::set<std::string>      crystalsFound;                 // dungeon ids whose crystal the player got
			std::uint32_t              placed{ 0 };                   // bit k = pedestal k+1 holds a crystal
			std::set<std::string>      visited;                       // dungeons visited at least once (Lumi's first-visit lines)
			bool                       crystalPending{ false };       // boss down in a crystal dungeon, crystal lies on the floor
			RE::FormID                 crystalRef{ 0 };
			// phase 2: route of the running visit (block ids, last = boss room), fork, harder-path bonus; rolled destination
			std::string                routeId;                       // "route_<theme>" while a route runs
			std::vector<std::string>   route;
			int                        routeIdx{ 0 }, forkAt{ -1 }, bonus{ 0 };
			std::string                forkAlt;
			std::vector<std::string>   nextRoute;                     // rolled with the entrance (g_run.next = route_<theme>)
			int                        nextForkAt{ -1 };
			std::string                nextForkAlt;
			// not saved: section 0 is spawned shortly after the run starts (the player stands in it), tick diagnostics
			std::chrono::steady_clock::time_point startAt{};
			bool                       startPending{ false };
			int                        ticks{ 0 };
		} g_run;
		std::recursive_mutex g_lock;
		json                 g_rules = json::object();
		bool                 g_escaping = false;
		std::atomic_bool     g_keyFound{ false };
		std::atomic<double>  g_gearTier{ 0.0 };     // 19.12.: Expedition gear upgrades (dungeonLootTierBonus), read at run start    // lock free copies (Unlocked() / ForestProg read them under State::lock)
		std::atomic_int      g_placedCount{ 0 };

		// ---- delving skill, perks, star rules (dungeons.json)
		struct Perk
		{
			int         level{ 1 };
			std::string name;
			json        fx;
		};
		std::vector<Perk>                                    g_perks;
		json                                                 g_xp = json::object();
		json                                                 g_stars = json::object();
		std::unordered_map<RE::TESBoundObject*, std::string> g_items;  // own inventory items -> data id

		int DelvingLevel()
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return st.Level(Skill::kDelving);
		}

		double PerkSum(const std::string& key)
		{
			bool   mult = key == "rareWeightMult";
			double v = mult ? 1.0 : 0.0;
			int    lvl = DelvingLevel();
			for (auto& p : g_perks)
				if (p.level <= lvl) {
					double x = JNum(p.fx, key.c_str(), mult ? 1.0 : 0.0);
					v = mult ? v * x : v + x;
				}
			return v;
		}

		void GiveXP(const char* key, double mult = 1.0)
		{
			double xp = JNum(g_xp, key, 0.0) * mult;
			if (xp <= 0) return;
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			int before = st.Level(Skill::kDelving);
			Rules::AddXP(*cat, st, Skill::kDelving, xp, true);
			int after = st.Level(Skill::kDelving);
			for (auto& p : g_perks)
				if (p.level > before && p.level <= after) Game::Notify(std::format("Expedition perk unlocked: {}", p.name));
			st.Touch();
		}

		const Def* Find(const std::string& id)
		{
			for (auto& d : g_defs)
				if (d.id == id) return &d;
			return nullptr;
		}

		RE::TESObjectREFR* Ref(const std::string& edid)
		{
			auto f = EspIndex::Lookup(edid);
			return f ? f->As<RE::TESObjectREFR>() : nullptr;
		}

		// Papyrus helpers in DIS_DungeonFx (fade-out of gates, door lock/open)
		template <class... Args>
		void Fx(const char* fn, Args... args)
		{
			auto vm = RE::SkyrimVM::GetSingleton();
			if (!vm || !DisAV::VMImpl(vm)) return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
			auto a = RE::MakeFunctionArguments(std::move(args)...);
			DisAV::VMImpl(vm)->DispatchStaticCall("DIS_DungeonFx"sv, fn, a, cb);
		}

		// dungeon entrance in the garden (09.12. block 2): the root-covered mine door EE_DngEntrance; the old cellar hatch
		// EE_DngHatch stays in the plugin (save compatibility) but is always disabled. Fallback: hatch, if the door is missing.
		RE::TESObjectREFR* Entrance()
		{
			if (auto e = Ref("EE_DngEntrance")) return e;
			return Ref("EE_DngHatch");
		}

		bool Unlocked(const Def& d)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			for (auto& [k, v] : d.req.items()) {
				if (k == "upgrade" && v.is_string() && !st.upgrades.contains(v.get<std::string>())) return false;
				// 11.12.: Willa's key replaces the "Rootbound Door" upgrade (old saves with that upgrade keep their access)
				if (k == "key" && v.is_boolean() && v.get<bool>() && !g_keyFound.load() && !st.upgrades.contains("dungeon_hatch")) return false;
				if (k == "clears" && v.is_number() && g_run.total < v.get<int>()) return false;
				if (k == "dungeonCleared" && v.is_string() && g_run.clears[v.get<std::string>()] <= 0) return false;
				if (k == "lifetimeReputation" && v.is_number() && st.lifetimeReputation < v.get<double>()) return false;
				if (k == "delving" && v.is_number() && st.Level(Skill::kDelving) < v.get<int>()) return false;
			}
			return true;
		}

		void Roll()
		{
			std::vector<const Def*> pool;
			std::vector<double>     w;
			double                  rareMult = PerkSum("rareWeightMult");
			double                  cmult = JNum(g_rules, "uncollectedCrystalWeightMult", 3.0);
			std::set<std::string>   found;
			{
				std::scoped_lock l(g_lock);
				found = g_run.crystalsFound;
			}
			for (auto& d : g_defs)
				if (!d.block && Unlocked(d)) {
					pool.push_back(&d);
					w.push_back(d.weight * (d.rare ? rareMult : 1.0) * (d.crystal > 0 && !found.contains(d.id) ? cmult : 1.0));
				}
			std::scoped_lock l(g_lock);
			int k = Rng::Weighted(w);
			g_run.next = k >= 0 ? pool[k]->id : std::string();
			logger::info("dungeon: {} unlocked, next destination '{}'", pool.size(), g_run.next);
		}

		void RollRoute(const std::string& routeDefId);

		void ApplyHatch()
		{
			std::string next;
			{
				std::scoped_lock l(g_lock);
				next = g_run.next;
			}
			auto hatch = Entrance();
			if (!hatch) {
				logger::warn("dungeon: EE_DngEntrance/EE_DngHatch not found (plugin without food dungeons?)");
				return;
			}
			auto old = Ref("EE_DngHatch");
			bool isDoor = old != hatch;  // the new entrance: stays visible, locked while nothing is unlocked
			if (isDoor && old && !old->IsDisabled()) old->Disable();
			if (next.empty()) {
				if (isDoor) {
					if (hatch->IsDisabled()) hatch->Enable(false);
					Fx("SetEntranceLocked", hatch, true);
				} else if (!hatch->IsDisabled()) hatch->Disable();
				logger::info("dungeon: no dungeon unlocked - entrance {}", isDoor ? "locked" : "disabled");
				return;
			}
			if (hatch->IsDisabled()) hatch->Enable(false);
			if (isDoor) Fx("SetEntranceLocked", hatch, false);
			if (auto nd = Find(next); nd && !nd->route.empty() && nd->cell.empty()) {   // a route: the door leads into its first block
				RollRoute(next);
				std::scoped_lock l(g_lock);
				if (!g_run.nextRoute.empty()) next = g_run.nextRoute[0];
			}
			auto door = Ref("EE_DngExit_" + next);
			auto entry = Ref("EE_DngEntry_" + next);
			auto xt = hatch->extraList.GetByType<RE::ExtraTeleport>();
			if (!door || !entry || !xt || !xt->teleportData) {
				logger::error("dungeon: cannot re-target the hatch to '{}' (door {}, entry {}, teleport {})", next, door != nullptr, entry != nullptr, xt != nullptr);
				return;
			}
			xt->teleportData->linkedDoor = door->CreateRefHandle();
			xt->teleportData->position = entry->GetPosition();
			xt->teleportData->rotation = entry->GetAngle();
			logger::info("dungeon: entrance {:08X} -> {}", hatch->GetFormID(), next);
		}

		// 12.12. (user): a food dungeon is fresh again after every run - doors, levers, chains, bridges, coffins, traps, containers.
		// Papyrus Cell.Reset = the engine's own "reset before the next load"; our gates / exits are set again on entering.
		void ResetBlocks(const std::vector<std::string>& ids, const char* why)
		{
			auto vm = RE::SkyrimVM::GetSingleton();
			auto policy = vm && DisAV::VMImpl(vm) ? DisAV::VMImpl(vm)->GetObjectHandlePolicy() : nullptr;
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!policy || !pc) return;
			std::string done;
			auto all = ids;
			all.push_back("secret_pantry");
			for (auto& id : all) {
				auto d = Find(id);
				auto f = id == "secret_pantry" ? EspIndex::Lookup("EE_DngSecret") : d && !d->cell.empty() ? EspIndex::Lookup(d->cell) : nullptr;
				auto cell = f ? f->As<RE::TESObjectCELL>() : nullptr;
				if (!cell || cell == pc->GetParentCell()) continue;
				auto h = policy->GetHandleForObject(RE::FormType::Cell, cell);
				if (h == policy->EmptyHandle()) continue;
				RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
				auto a = RE::MakeFunctionArguments();
				DisAV::VMImpl(vm)->DispatchMethodCall(h, "Cell"sv, "Reset"sv, a, cb);
				done += id + " ";
			}
			if (!done.empty()) logger::info("dungeon: cells reset ({}): {}", why, done);
		}
		// test 12.12.: the flag only works when the cell is LOADED again - right after a run it still sits in the interior buffer and came
		// back with every lever and door as the player left it. So the buffered cells are dropped once, shortly after he is out.
		// Test 2: leaving / unloading writes a fresh detach time into the cell and cancels an earlier reset - so: drop first, reset after.
		std::atomic<double>      g_purgeAt{ 0.0 };
		std::vector<std::string> g_resetLater;   // game thread
		bool                     g_dropped = false;
		double Seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
		const Def* DungeonOfCell(RE::TESObjectCELL* cell);
		void PurgeTick()
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			auto cell = pc ? pc->GetParentCell() : nullptr;
			auto ui = RE::UI::GetSingleton();
			auto tes = RE::TES::GetSingleton();
			if (!cell || !ui || !tes || ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) return;   // tried again next second
			if (DungeonOfCell(cell)) return;
			if (g_dropped) {   // a second later: the cells are gone, now the reset sticks
				g_purgeAt = 0.0;
				g_dropped = false;
				ResetBlocks(g_resetLater, "after the run");
				g_resetLater.clear();
				return;
			}
			double t = Seconds();
			tes->PurgeBufferedCells();
			g_dropped = true;
			g_purgeAt = t + 0.5;
			logger::info("dungeon: buffered cells dropped in {:.1f} ms", (Seconds() - t) * 1000.0);
		}
		// the dungeon that is entered next (also cleans up what an older version left open)
		void ResetNext()
		{
			std::vector<std::string> ids;
			{
				std::scoped_lock l(g_lock);
				ids = g_run.nextRoute;
				if (!g_run.nextForkAlt.empty()) ids.push_back(g_run.nextForkAlt);
				if (!g_run.next.empty()) ids.push_back(g_run.next);
			}
			ResetBlocks(ids, "next");
		}
		void RollAndApply()
		{
			Roll();
			SafeTask("dungeon hatch", []() {
				ApplyHatch();
				ResetNext();
			});
		}

		// route roll: 3-5 blocks of the theme pool + one boss room; fork = a second exit in block forkAt that leads to forkAlt
		void RollRoute(const std::string& routeDefId)
		{
			auto d = Find(routeDefId);
			std::vector<std::string> r;
			int fork = -1;
			std::string alt;
			if (d && g_routes.contains(d->route)) {
				auto& R = g_routes[d->route];
				auto pool = R.blocks;
				std::shuffle(pool.begin(), pool.end(), std::mt19937(std::random_device{}()));
				int n = (std::min)(static_cast<int>(pool.size()), Rng::Range(R.lmin, R.lmax));
				r.assign(pool.begin(), pool.begin() + n);
				if (!R.bosses.empty()) r.push_back(R.bosses[Rng::Range(0, static_cast<int>(R.bosses.size()) - 1)]);
				if (n >= 2 && static_cast<int>(pool.size()) > n && Rng::Chance(R.fork)) {
					fork = Rng::Range(0, n - 2);   // the alternative replaces block fork+1 (never the boss room)
					alt = pool[n];
				}
			}
			std::scoped_lock l(g_lock);
			g_run.nextRoute = r;
			g_run.nextForkAt = fork;
			g_run.nextForkAlt = alt;
			std::string s;
			for (auto& b : r) s += b + " ";
			logger::info("dungeon: route {} rolled: {}| fork at {} -> {}", routeDefId, s, fork, alt.empty() ? "-" : alt);
		}

		const Def* DungeonOfCell(RE::TESObjectCELL* cell)
		{
			if (!cell) return nullptr;
			for (auto& d : g_defs) {
				if (d.cell.empty()) continue;
				auto f = EspIndex::Lookup(d.cell);
				if (f && f->GetFormID() == cell->GetFormID()) return &d;
			}
			return nullptr;
		}

		// ------------------------------------------------------------------ player protection + leave power
		void SetProtection(bool on)
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pc) return;
			auto base = pc->GetActorBase();
			auto f = EspIndex::Lookup("EE_DngLeavePower");
			auto power = f ? f->As<RE::SpellItem>() : nullptr;
			std::scoped_lock l(g_lock);
			if (on) {
				if (base && !base->IsEssential()) {
					base->actorData.actorBaseFlags.set(RE::ACTOR_BASE_DATA::Flag::kEssential);
					g_run.essential = true;
				}
				if (power && !pc->HasSpell(power)) pc->AddSpell(power);
			} else {
				if (base && g_run.essential) base->actorData.actorBaseFlags.reset(RE::ACTOR_BASE_DATA::Flag::kEssential);
				g_run.essential = false;
				if (power && pc->HasSpell(power)) pc->RemoveSpell(power);
			}
		}

		// ------------------------------------------------------------------ sections
		int AliveSpawned()
		{
			int n = 0;
			std::scoped_lock l(g_lock);
			for (auto fid : g_run.spawned) {
				auto a = RE::TESForm::LookupByID<RE::Actor>(fid);
				if (a && !a->IsDead() && !a->IsDisabled() && !a->IsDeleted()) ++n;  // vanished refs count as gone
			}
			return n;
		}

		void DeleteSpawned()
		{
			std::vector<RE::FormID> list;
			{
				std::scoped_lock l(g_lock);
				list.swap(g_run.spawned);
			}
			for (auto fid : list)
				if (auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(fid); r && (fid >> 24) == 0xFF) {
					r->Disable();
					r->SetDelete(true);
				}
		}

		// gate s (between section s and s+1): EE_DngGate_<id>_<s> = invisible collision box (barrier) with the visible pieces
		// (portcullis / root wall / web curtain) as enable-state children; optional EE_DngGateDoor_<id>_<s> = a real vanilla
		// door of the cloned dungeon that is closed + locked ("requires key") while the gate is shut and opens with it
		void SetGate(const std::string& id, int s, bool open)
		{
			auto g = Ref(std::format("EE_DngGate_{}_{}", id, s));
			auto door = Ref(std::format("EE_DngGateDoor_{}_{}", id, s));
			if (!g && !door) return;
			if (g && !door && (open == g->IsDisabled())) return;  // already in that state
			Fx("SetGate", g, door, open);
		}

		void SetGates(const std::string& id, int last, std::uint32_t cleared)
		{
			for (int s = 0; s < last; ++s) SetGate(id, s, (cleared & (1u << s)) != 0);
		}

		void StartBossFight(const Def& d, RE::FormID boss);   // 11.12. dngcontent
		void EndBossFight(const char* why);
		// leveled actor list -> one NPC (player level filter; non-NPC entries of other mods are re-rolled, at most 8 tries)
		RE::TESForm* ResolveLeveled(RE::TESForm* f)
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			int  lvl = pc ? pc->GetLevel() : 1;
			auto top = f;
			for (int tries = 0; tries < 8 && top; ++tries) {
				auto g = top;
				for (int depth = 0; g && depth < 6; ++depth) {
					if (g->As<RE::TESNPC>()) return g;
					auto lev = g->As<RE::TESLevCharacter>();
					if (!lev) break;
					std::vector<RE::TESForm*> ok, all;
					for (auto& e : lev->entries)
						if (e.form) {
							all.push_back(e.form);
							if (e.level <= lvl) ok.push_back(e.form);
						}
					auto& pool = ok.empty() ? all : ok;
					if (pool.empty()) break;
					g = pool[Rng::Range(0, static_cast<int>(pool.size()) - 1)];
				}
				if (g && g->As<RE::TESNPC>()) return g;
			}
			return nullptr;
		}

		void JoinDungeonFaction(RE::TESObjectREFR* r);   // 18.12. defined below (common faction of all run creatures)
		void SpawnSection(const Def& d, int s)
		{
			DeleteSpawned();
			auto normal = EspIndex::Lookup("EE_DngLL_" + d.id + "_Normal");
			auto elite = EspIndex::Lookup("EE_DngLL_" + d.id + "_Elite");
			int  tier;
			{
				std::scoped_lock l(g_lock);
				tier = (std::min)(4, d.tier + g_run.bonus);   // harder path of a fork: +1 tier for the rest of the route
			}
			double chance = JNum(g_rules.value("enemyMarkerSpawnChance", json::object()), std::to_string(tier).c_str(), 65.0) / 100.0;
			std::vector<RE::FormID> out;
			int failed = 0;
			// ROOT CAUSE of the missing enemies (test 09.12.): PlaceObjectAtMe(LVLN) does NOT resolve the leveled list - it places
			// a plain reference whose base is the list itself (no actor, no 3D, counts as dead). Resolve the list here.
			auto resolve = [](RE::TESForm* f) -> RE::TESForm* { return ResolveLeveled(f); };
			auto place = [&](RE::TESObjectREFR* marker, RE::TESForm* base) {
				base = resolve(base);
				auto b = base ? base->As<RE::TESBoundObject>() : nullptr;
				if (!marker || !b) {
					++failed;
					return;
				}
				auto r = marker->PlaceObjectAtMe(b, false);
				if (r && !r->As<RE::Actor>()) logger::warn("dungeon:   placed {:08X} is not an actor (base {:08X})", r->GetFormID(), b->GetFormID());
				// 18.12. (user test: wolves, frostbite spider and ice wraith fought each other): all creatures of a run share one
				// faction that is allied with itself - the friendliest relation wins, their own factions keep the player an enemy
				JoinDungeonFaction(r.get());
				if (r) {
					out.push_back(r->GetFormID());
					auto q = r->GetPosition();
					logger::info("dungeon:   spawned {:08X} ({}) at marker {:08X} pos ({:.0f},{:.0f},{:.0f})", r->GetFormID(),
						r->GetBaseObject() ? r->GetBaseObject()->GetName() : "?", marker->GetFormID(), q.x, q.y, q.z);
				} else ++failed;
			};
			auto spawnList = [&](const std::string& edid, RE::TESForm* base, double p, double extra) {
				auto f = EspIndex::Lookup(edid);
				auto fl = f ? f->As<RE::BGSListForm>() : nullptr;
				logger::info("dungeon:   list {} {} ({} markers), base {}", edid, fl ? "found" : "MISSING", fl ? fl->forms.size() : 0,
					base ? std::format("{:08X}", base->GetFormID()) : std::string("MISSING"));
				if (!fl) return;
				for (auto m : fl->forms) {
					auto mk = m ? m->As<RE::TESObjectREFR>() : nullptr;
					if (!mk) {
						++failed;
						continue;
					}
					if (!Rng::Chance(p)) continue;
					place(mk, base);
					if (Rng::Chance(extra)) place(mk, base);
				}
			};
			spawnList(std::format("EE_RSF_Dng_{}_S{}_Enemy", d.id, s), normal, chance, 0.15 + 0.05 * tier);
			spawnList(std::format("EE_RSF_Dng_{}_S{}_Elite", d.id, s), elite, 0.35 + 0.1 * tier, 0.0);
			int last;
			{
				std::scoped_lock l(g_lock);
				last = g_run.lastSection;
			}
			if (s == last) {
				size_t before = out.size();
				place(Ref("EE_DngBossMk_" + d.id), EspIndex::Lookup("EE_DngBoss_" + d.id));
				if (out.size() > before) StartBossFight(d, out.back());   // 11.12. dngcontent: special moves + health bar
			}
			if (out.empty()) {  // a section always has a pack
				auto f = EspIndex::Lookup(std::format("EE_RSF_Dng_{}_S{}_Enemy", d.id, s));
				if (auto fl = f ? f->As<RE::BGSListForm>() : nullptr; fl && !fl->forms.empty()) place(fl->forms[0]->As<RE::TESObjectREFR>(), normal);
			}
			std::scoped_lock l(g_lock);
			g_run.spawned = out;
			logger::info("dungeon: section {} of {} - {} enemies spawned ({} failed placements)", s, d.id, out.size(), failed);
		}

		void Escape();
		void FillCellContainers(RE::TESObjectREFR* center);
		void CrystalGot(const Def& d, bool give);
		void DispatchLeave(bool escape);
		int  BankPool();
		int  PoolUnits();
		void ApplyStones(const Def& d);
		void SecretClear();
		void SecretRoll(const Def& d);
		bool SecretBack(RE::TESObjectREFR* door);
		RE::TESObjectCELL* SecretCell();
		void SecretTick();
		std::atomic_bool g_secretActive{ false };
		std::string g_leaveMsg;   // set by a return stone for the next DoLeave
		void StoryTick();
		void StoneGlows(const Def& d, RE::TESObjectCELL* cell);   // hpbar block: soft light at usable return stones
		void ClearStoneGlows();
		std::atomic_int g_glowCount{ 0 };
		// 11.12. dngcontent
		std::atomic_bool                                     g_bossActive{ false };
		// test 11.12. spaet: after a route exit the player position jumps before the cell changes - the fall check of the OLD block
		// saw the new (lower) entry and rescued him ("fell below the floor"). No fall / health rescue while in transit.
		std::chrono::steady_clock::time_point                g_transitUntil{};
		std::string                                          g_fallBlock;       // 18.12.: block of the last floor fall (game thread)
		int                                                  g_fallBacks = 0;   // floor falls put back in that block
		// 18.12. (user test: wolves, frostbite spider and ice wraith fought each other): every creature of a run (sections, boss,
		// boss summons) joins one faction that is allied with itself - the friendliest relation wins, so they never fight each
		// other, while their own factions keep the player an enemy
		void JoinDungeonFaction(RE::TESObjectREFR* r)
		{
			auto a = r ? r->As<RE::Actor>() : nullptr;
			if (!a) return;
			static RE::TESFaction* fac = [] { auto f = EspIndex::Lookup("EE_DngEnemyFaction"); return f ? f->As<RE::TESFaction>() : nullptr; }();
			if (fac) a->AddToFaction(fac, 0);
			else {
				static bool warned = false;
				if (!warned) { warned = true; logger::warn("dungeon: EE_DngEnemyFaction missing - creatures may fight each other"); }
			}
		}
		void                                                 BossTick();
		std::set<RE::FormID>                                 g_filled;     // container refs already rolled (g_lock)
		// what the roll put into each filled container (g_lock): the engine can re-resolve the template lists of the base
		// container on a later transfer (test 11.12.: RemoveAllItems gave the old fieldstone / ingots back) - only these units are booked
		std::map<RE::FormID, std::map<RE::FormID, int>>      g_fillAdded;
		std::set<RE::FormID>                                 g_noseDone;   // Treasure Nose: chests of this run that gave their extra item (g_lock)
		// 12.12. code review: a save made during a boss slow / after a one-time boss move has to come back consistent
		std::atomic<float>                                   g_slowPending{ 0.0f };   // game thread after a load: speed to give back
		float                                                g_speedAtSave = 0.0f;
		std::vector<bool>                                    g_loadedDone;            // one-time moves the loaded boss already used
		std::string                                          g_loadedBoss;
		std::unordered_map<RE::FormID, std::string>          g_contKind;   // own container base -> "chest" | "boss"
		std::unordered_map<std::string, RE::TESBoundObject*> g_formOf;     // data id -> own inventory record
		json g_secretRules = json::object();
		json g_lootThemes = json::object(), g_lootRules = json::object(), g_bossFights = json::object(), g_bossFx = json::object();
		std::thread::id                                      g_mainThread;

		// game thread, every second while in a run: section triggers, section clears, pits
		void Tick()
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			const Def* d;
			int        sec, last, ticks;
			std::uint32_t cleared;
			bool       pending;
			std::chrono::steady_clock::time_point startAt;
			{
				std::scoped_lock l(g_lock);
				d = Find(g_run.current);
				sec = g_run.section; last = g_run.lastSection; cleared = g_run.cleared;
				pending = g_run.startPending; startAt = g_run.startAt; ticks = ++g_run.ticks;
			}
			if (!d || !pc) return;
			auto cell = pc->GetParentCell();
			if (std::chrono::steady_clock::now() < g_transitUntil) return;
			if (g_escaping || DungeonOfCell(cell) != d) {
				if (g_glowCount > 0) ClearStoneGlows();
				if (ticks % 10 == 1)
					logger::info("dungeon tick: waiting (escaping {}, player cell {:08X}, run {})", g_escaping, cell ? cell->GetFormID() : 0, d->id);
				return;
			}
			StoneGlows(*d, cell);
			if (ticks % 2 == 0) FillCellContainers(pc);   // 11.12. dngcontent: chests of the run get their loot tier rolls
			auto p = pc->GetPosition();
			if (auto fl = Ref("EE_DngFloor_" + d->id); fl && p.z < fl->GetPositionZ() - 600.0f) {
				// 18.12. (test: fell through at a route exit and lost the run loot): falling through the floor is an engine
				// fault, not a defeat - put the player back at the start of the current section, loot kept.
				// Only the third fall in the same block counts as a collapse (no endless loop).
				if (g_fallBlock != d->id) { g_fallBlock = d->id; g_fallBacks = 0; }
				auto back = Ref(std::format("EE_DngSec_{}_{}", d->id, sec));
				if (!back) back = Ref("EE_DngEntry_" + d->id);
				if (back && g_fallBacks < 2) {
					++g_fallBacks;
					logger::info("dungeon: player fell below the floor of {} (z {:.0f}) - back to the start of section {} ({}. time, loot kept)", d->id, p.z, sec, g_fallBacks);
					g_transitUntil = std::chrono::steady_clock::now() + std::chrono::seconds(3);
					pc->MoveTo(back);
					return;
				}
				logger::info("dungeon: player fell below the floor of {} (z {:.0f}) again - escape", d->id, p.z);
				Escape();
				return;
			}
			// 11.12. (user): no death in a dungeon - below rescueHealthFraction (or bleedout, sink below) the player is pulled out
			{
				auto  av = pc->AsActorValueOwner();
				float cur = av->GetActorValue(RE::ActorValue::kHealth);
				float mx = av->GetPermanentActorValue(RE::ActorValue::kHealth);
				if (mx > 0.0f && cur / mx <= static_cast<float>(JNum(g_rules, "rescueHealthFraction", 0.03))) {
					logger::info("dungeon: player health {:.0f}/{:.0f} in {} - rescue", cur, mx, d->id);
					Escape();
					return;
				}
			}
			// section 0: the player starts in it - spawn shortly after entering, no trigger needed
			if (sec < 0 && pending) {
				if (std::chrono::steady_clock::now() < startAt) return;
				{
					std::scoped_lock l(g_lock);
					g_run.section = 0;
					g_run.startPending = false;
				}
				logger::info("dungeon: entering section 0 of {} (player at {:.0f},{:.0f},{:.0f})", d->id, p.x, p.y, p.z);
				SpawnSection(*d, 0);
				return;
			}
			if (sec >= 0 && sec < last) {
				auto t = Ref(std::format("EE_DngSec_{}_{}", d->id, sec + 1));
				bool open = (cleared & (1u << sec)) != 0;
				if (t && open) {
					auto  q = t->GetPosition();
					float dxy = std::hypot(p.x - q.x, p.y - q.y), dz = std::abs(p.z - q.z);
					if (dxy < 520.0f && dz < 350.0f) {
						{
							std::scoped_lock l(g_lock);
							g_run.section = sec + 1;
						}
						logger::info("dungeon: entering section {} of {} (trigger distance {:.0f}/{:.0f})", sec + 1, d->id, dxy, dz);
						SpawnSection(*d, sec + 1);
						return;
					}
					if (ticks % 15 == 0) logger::info("dungeon tick: section {} cleared, next trigger {:.0f} away (dz {:.0f})", sec, dxy, dz);
				} else if (!t && ticks % 30 == 0)
					logger::warn("dungeon tick: trigger EE_DngSec_{}_{} missing", d->id, sec + 1);
			}
			if (sec >= 0 && !(cleared & (1u << sec))) {
				int alive = AliveSpawned();
				if (alive == 0) {
					{
						std::scoped_lock l(g_lock);
						g_run.cleared |= 1u << sec;
					}
					logger::info("dungeon: section {} of {} cleared", sec, d->id);
					if (sec < last) {
						SetGate(d->id, sec, true);
						Game::Notify("The way ahead opens.");
					}
				} else if (ticks % 15 == 0)
					logger::info("dungeon tick: section {} - {} enemies alive", sec, alive);
			}
		}

		// 20.12.2026: the ticker threads keep running while the game shuts down (qqq) - the UI is gone then, treat that as paused
		bool UiPaused()
		{
			auto ui = RE::UI::GetSingleton();
			return !ui || ui->GameIsPaused();
		}

		void StartTicker()
		{
			static bool started = false;
			if (started) return;
			started = true;
			std::thread([]() {
				for (;;) {
					std::this_thread::sleep_for(std::chrono::milliseconds(1000));
					bool run;
					{
						std::scoped_lock l(g_lock);
						run = !g_run.current.empty();
					}
					Area::SetDungeon(run);   // 18.12.2026: during a run Lumi and the story keep their full pace
					if (run && !UiPaused()) SafeTask("dungeon tick", []() { Tick(); });
					else if (!run && g_glowCount > 0) SafeTask("dungeon glow", []() { ClearStoneGlows(); });
					if (double at = g_purgeAt; at > 0.0 && Seconds() > at) SafeTask("dungeon purge", []() { if (g_purgeAt > 0.0) PurgeTick(); });
					static int n = 0;
					// 18.12.2026: the key / pedestal hints only matter in the garden and the forest
					if (++n % 2 == 0 && Area::Ours() && !UiPaused()) SafeTask("dungeon story", []() { StoryTick(); });
				}
			}).detach();
			// 11.12. dngcontent: boss fights need a finer clock (telegraphs, health bar)
			std::thread([]() {
				for (;;) {
					std::this_thread::sleep_for(std::chrono::milliseconds(150));
					if (g_secretActive && !UiPaused()) SafeTask("dungeon secret", []() { SecretTick(); });
					if (g_bossActive && !UiPaused()) SafeTask("dungeon boss", []() { BossTick(); });
				}
			}).detach();
		}

		// Lumi does not come into the cellars: her lines wait for the next lantern window, or she says them now when she is near
		void LumiLines(const std::vector<std::string>& ids, bool now)
		{
			if (ids.empty()) return;
			if (now && Story::LumiWithPlayer(2500.0f)) {
				for (auto& i : ids) Story::SayLine(i, true);
			} else
				Story::QueueLumi(ids);
		}
		std::vector<std::string> StoryLines(const char* key)
		{
			std::vector<std::string> out;
			for (auto& x : g_rules.value("story", json::object()).value(key, json::array()))
				if (x.is_string()) out.push_back(x.get<std::string>());
			return out;
		}
		void SyncFlags()
		{
			int found, placed;
			bool key;
			{
				std::scoped_lock l(g_lock);
				found = static_cast<int>(g_run.crystalsFound.size());
				placed = std::popcount(g_run.placed);
				key = g_run.keyFound;
			}
			g_keyFound = key;
			g_placedCount = placed;
			Story::SetFlag("keyFound", key);
			Story::SetFlag("crystals", found);
			Story::SetFlag("crystalsPlaced", placed);
			if (found > 0) Story::SetFlag("sealKnown", true);
		}

		void BeginRun(const Def& d)
		{
			{   // 19.12.: the Expedition gear upgrades were bought but did nothing - their dungeonLootTierBonus now lifts the loot stars
				auto& st = State::Get();
				std::scoped_lock sl(st.lock);
				auto fx = Rules::ComputeEffects(*Data::Get(), st);
				auto it = fx.numbers.find("dungeonLootTierBonus");
				g_gearTier = it != fx.numbers.end() ? it->second : 0.0;
			}
			int last = 0;
			while (Ref(std::format("EE_DngSec_{}_{}", d.id, last + 1))) ++last;
			bool first;
			int  nVisited;
			{
				std::scoped_lock l(g_lock);
				first = g_run.visited.insert(d.id).second;
				nVisited = static_cast<int>(g_run.visited.size());
				g_run.crystalPending = false;
				g_run.crystalRef = 0;
			}
			if (first) {
				LumiLines(d.lumiFirst, false);
				Story::Emit("EV_DUNGEON_FIRST", { { "dungeon", d.id }, { "n", nVisited } });
			}
			{
				std::scoped_lock l(g_lock);
				g_run.current = d.id;
				g_run.bossDown = false;
				g_run.section = -1;
				g_run.lastSection = last;
				g_run.cleared = 0;
				g_run.spawned.clear();
				g_run.raidLoot.clear();
				g_run.startPending = true;
				g_run.startAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
				g_run.ticks = 0;
			}
			SetGates(d.id, last, 0);
			SetProtection(true);
			Game::Notify(std::format("Food Dungeon: {}{}", d.name, d.rare ? " (rare!)" : ""));
			logger::info("dungeon: run started in {} ({} sections)", d.id, last + 1);
		}

		void EndRun()
		{
			std::string id;
			bool        boss;
			std::vector<std::string> used;   // every block of this run
			{
				std::scoped_lock l(g_lock);
				id = g_run.current;
				if (!g_run.forkAlt.empty()) used.push_back(g_run.forkAlt);
				boss = g_run.bossDown;
				if (id.empty()) return;
				g_run.current.clear();
				g_run.bossDown = false;
				g_run.section = -1;
				g_run.cleared = 0;
				g_run.raidLoot.clear();
				used.insert(used.end(), g_run.route.begin(), g_run.route.end());
				used.push_back(id);
				if (!g_run.routeId.empty()) id = g_run.routeId;   // a route counts as one clear of route_<theme>
				g_run.route.clear();
				g_run.routeId.clear();
				g_run.routeIdx = 0;
				g_run.forkAt = -1;
				g_run.forkAlt.clear();
				g_run.bonus = 0;
				if (boss) {
					++g_run.clears[id];
					++g_run.total;
				}
			}
			DeleteSpawned();
			SetProtection(false);
			EndBossFight("run ended");
			SecretClear();
			g_resetLater.insert(g_resetLater.end(), used.begin(), used.end());
			g_dropped = false;
			g_purgeAt = Seconds() + 1.0;
			{
				std::scoped_lock l(g_lock);
				g_filled.clear();
				g_fillAdded.clear();
				g_noseDone.clear();
			}
			auto d = Find(id);
			// a heartlight crystal still lying in the dungeon (left without picking it up) is given directly - no soft lock
			RE::FormID cref = 0;
			bool       pending;
			{
				std::scoped_lock l(g_lock);
				pending = g_run.crystalPending;
				cref = g_run.crystalRef;
				g_run.crystalPending = false;
				g_run.crystalRef = 0;
			}
			if (pending && d) {
				if (auto r = cref ? RE::TESForm::LookupByID<RE::TESObjectREFR>(cref) : nullptr; r && !r->IsDisabled()) {
					r->Disable();
					r->SetDelete(true);
				}
				CrystalGot(*d, true);
			}
			if (boss && d) {
				bool first;
				{
					std::scoped_lock l(g_lock);
					first = g_run.firstDone.insert(id).second;
				}
				if (first && d->firstRep > 0) {
					auto  cat = Data::Get();
					auto& st = State::Get();
					std::scoped_lock l(st.lock);
					Rules::AddReputation(*cat, st, d->firstRep, false);
					st.Touch();
				}
				Game::Notify(first ? std::format("{} cleared for the first time! +{} reputation.", d->name, static_cast<int>(d->firstRep)) :
				                     std::format("{} cleared.", d->name));
				GiveXP("clearPerTier", d->tier);
				if (first) GiveXP("firstClear");
			}
			RollAndApply();
		}

		// route exits of a block: A always (in the boss room: the way home), B only at the fork
		void ApplyExits(const Def& d)
		{
			bool fork;
			{
				std::scoped_lock l(g_lock);
				fork = !g_run.route.empty() && g_run.routeIdx == g_run.forkAt && !g_run.forkAlt.empty();
			}
			ApplyStones(d);
			if (auto a = Ref("EE_RtExitA_" + d.id); a && a->IsDisabled()) a->Enable(false);
			if (auto b = Ref("EE_RtExitB_" + d.id)) {
				if (fork && b->IsDisabled()) b->Enable(false);
				else if (!fork && !b->IsDisabled()) b->Disable();
			}
		}
		// the player arrived in the next block of the running route (teleport through an exit)
		void AdvanceBlock(const Def& d)
		{
			DeleteSpawned();
			int last = 0;
			while (Ref(std::format("EE_DngSec_{}_{}", d.id, last + 1))) ++last;
			int idx, n;
			{
				std::scoped_lock l(g_lock);
				g_run.routeIdx = static_cast<int>(std::ranges::find(g_run.route, d.id) - g_run.route.begin());
				idx = g_run.routeIdx; n = static_cast<int>(g_run.route.size());
				g_run.current = d.id;
				g_run.bossDown = false;
				g_run.section = -1;
				g_run.lastSection = last;
				g_run.cleared = 0;
				g_run.startPending = true;
				g_run.startAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
				g_run.ticks = 0;
			}
			SetGates(d.id, last, 0);
			ApplyExits(d);
			SetProtection(true);
			Game::Notify(d.bossRoom ? std::string("The lair of the master - the last hall of this route.") : std::format("Deeper in - hall {} of {}.", idx + 1, n));
			logger::info("dungeon: route block {} ({} / {}), {} sections", d.id, idx + 1, n, last + 1);
		}
		bool RouteNextIs(const std::string& id)
		{
			std::scoped_lock l(g_lock);
			if (g_run.route.empty()) return false;
			int i = static_cast<int>(std::ranges::find(g_run.route, id) - g_run.route.begin());
			return i < static_cast<int>(g_run.route.size()) && i > g_run.routeIdx;
		}

		void OnPlayerCell(RE::TESObjectCELL* cell)
		{
			auto d = DungeonOfCell(cell);
			std::string cur;
			{
				std::scoped_lock l(g_lock);
				cur = g_run.current;
			}
			if (cell && cell == SecretCell()) {   // the hidden pantry belongs to the running block
				if (cur.empty()) {                // no run (console / broken save): never stuck in here
					logger::warn("secret: in the pantry without a run - back to the garden");
					if (auto hub = Ref("EE_DngHubMarker"))
						if (auto pc = RE::PlayerCharacter::GetSingleton()) pc->MoveTo(hub);
				}
				return;
			}
			if (d && cur == d->id) return;
			if (d && d->block && !cur.empty() && RouteNextIs(d->id)) {
				AdvanceBlock(*d);
				return;
			}
			if (!cur.empty()) EndRun();
			else if (!d) {
				std::string next;
				{
					std::scoped_lock l(g_lock);
					next = g_run.next;
				}
				auto nd = Find(next);
				if (!nd || !Unlocked(*nd)) RollAndApply();
			}
			if (d && d->block) {   // a route starts (the entrance led into its first block) - or a block entered directly (test): one-block route
				std::scoped_lock l(g_lock);
				if (!g_run.nextRoute.empty() && g_run.nextRoute[0] == d->id) {
					g_run.route = g_run.nextRoute;
					g_run.forkAt = g_run.nextForkAt;
					g_run.forkAlt = g_run.nextForkAlt;
					g_run.routeId = "route_" + d->route;
				} else {
					g_run.route = { d->id };
					g_run.forkAt = -1;
					g_run.forkAlt.clear();
					g_run.routeId = "route_" + d->route;
				}
				g_run.nextRoute.clear();
				g_run.routeIdx = 0;
				g_run.bonus = 0;
			}
			if (d) BeginRun(*d);
			if (d) SecretRoll(*d);
			if (d && d->block) ApplyExits(*d);
		}

		// route exit activated (DOOR EE_RtExit_* / EE_RtExitHard_* / EE_RtExitHome_*): all enemies of the block down -> next block
		void RouteExit(RE::TESObjectREFR* ref)
		{
			if (SecretBack(ref)) return;
			const Def* d;
			bool       cleared, isB = false, home;
			std::string next;
			{
				std::scoped_lock l(g_lock);
				d = Find(g_run.current);
				if (!d || !d->block || g_run.route.empty()) return;
				isB = ref == Ref("EE_RtExitB_" + d->id);
				home = d->bossRoom && !isB;
				std::uint32_t all = g_run.lastSection >= 31 ? 0xFFFFFFFFu : ((1u << (g_run.lastSection + 1)) - 1u);
				cleared = (g_run.cleared & all) == all;
				if (!home && g_run.routeIdx + 1 < static_cast<int>(g_run.route.size())) {
					if (isB && !g_run.forkAlt.empty()) next = g_run.forkAlt;
					else next = g_run.route[g_run.routeIdx + 1];
				}
			}
			if (!cleared) {
				Game::Notify("The way on is blocked - defeat the enemies of this hall first.");
				return;
			}
			if (home) {   // the way home of a boss room (after the boss, all halls clear) secures the run loot like a return stone
				int n = BankPool();
				g_leaveMsg = n > 0 ? std::format("Loot secured: {} item(s) stored.", n) : std::string("You climb back out into the garden.");
				DispatchLeave(false);
				return;
			}
			auto entry = Ref("EE_DngEntry_" + next);
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (next.empty() || !entry || !pc) {
				// 18.12.2026 Gesamttest: a run that began inside a route hall (not through the route entrance) has no next hall - the
				// exit did nothing and the player was stuck. Never a dead end: the exit takes him home and secures the run loot.
				logger::warn("dungeon: route exit without a next block ('{}') - the exit leads home", next);
				int n = BankPool();
				g_leaveMsg = n > 0 ? std::format("Loot secured: {} item(s) stored.", n) : std::string("You climb back out into the garden.");
				DispatchLeave(false);
				return;
			}
			{
				std::scoped_lock l(g_lock);
				if (isB) {
					g_run.route[g_run.routeIdx + 1] = next;
					++g_run.bonus;
					g_run.forkAt = -1;
				}
			}
			if (isB) Game::Notify("You take the harder path - richer finds await.");
			logger::info("dungeon: route exit {} -> {}", isB ? "B (harder)" : "A", next);
			g_transitUntil = std::chrono::steady_clock::now() + std::chrono::seconds(6);
			pc->MoveTo(entry);
		}

		// ------------------------------------------------------------------ 12.12. hidden pantry
		struct Spot
		{
			std::uint32_t local;
			RE::NiPoint3  c;          // centre of the static's bounds, z = its foot
			float         h, fx, fy, ext, half;   // height, direction into the room, half depth along it, half width
		};
		std::vector<RE::ObjectRefHandle> g_secretGlints;   // game thread
		const void*                      g_secretRoot = nullptr;   // 3D that already lost its collision (compared only)
		bool                             g_secretArmed = false;
		int                              g_secretKind = 0;       // test: 2 = wall points only, 3 = objects only
		bool                             g_secretShow = false;   // test: shimmer without the skill

		RE::TESObjectCELL* SecretCell()
		{
			auto f = EspIndex::Lookup("EE_DngSecret");
			return f ? f->As<RE::TESObjectCELL>() : nullptr;
		}
		std::vector<Spot> SecretSpots(const std::string& block)
		{
			std::vector<Spot> out;
			auto all = g_secretRules.value("spots", json::object());
			for (auto& e : all.value(block, json::array()))
				if (e.is_array() && e.size() >= 9)
					out.push_back({ e[0].get<std::uint32_t>(), { e[1].get<float>(), e[2].get<float>(), e[3].get<float>() }, e[4].get<float>(), e[5].get<float>(),
						e[6].get<float>(), e[7].get<float>(), e[8].get<float>() });
			return out;
		}
		RE::TESObjectREFR* SpotRef(std::uint32_t local)
		{
			auto dh = RE::TESDataHandler::GetSingleton();
			auto f = dh && local ? dh->LookupForm(local, "deliciousinskyrim.esp") : nullptr;
			return f ? f->As<RE::TESObjectREFR>() : nullptr;
		}
		// ids from 0xF00000 on = a plain wall point (no object at all, 12.12. user: really hard to find); walked into by pushing on
		bool IsWallSpot(std::uint32_t local) { return local >= 0xF00000; }
		float RayHit(const RE::NiPoint3& a, const RE::NiPoint3& b)   // 0..1, 1 = free
		{
			auto tes = RE::TES::GetSingleton();
			if (!tes) return 1.0f;
			const float     k = RE::bhkWorld::GetWorldScale();
			RE::bhkPickData pick;
			pick.rayInput.from = RE::hkVector4(a.x * k, a.y * k, a.z * k, 0.0f);
			pick.rayInput.to = RE::hkVector4(b.x * k, b.y * k, b.z * k, 0.0f);
			DisAV::SetFilter(pick.rayInput.filterInfo, static_cast<std::uint32_t>(RE::COL_LAYER::kLOS));
			tes->Pick(pick);
			return pick.rayOutput.HasHit() ? std::clamp(pick.rayOutput.hitFraction, 0.0f, 1.0f) : 1.0f;
		}
		bool RayFree(const RE::NiPoint3& a, const RE::NiPoint3& b) { return RayHit(a, b) >= 1.0f; }
		void SecretGlintsOff()
		{
			for (auto& h : g_secretGlints)
				if (auto r = h.get()) {
					r->Disable();
					r->SetDelete(true);
				}
			g_secretGlints.clear();
		}
		void SecretClear()
		{
			SecretGlintsOff();
			g_secretRoot = nullptr;
			g_secretArmed = false;
			g_secretActive = false;
			std::scoped_lock l(g_lock);
			g_run.secret = SecretRun{};
		}
		// once per run (route start / fixed dungeon): does it hold a hidden pantry, and in which hall does the search begin?
		double SecretChance()   // 12.12. user: rare; the skill Whispering Walls makes them turn up more often
		{
			double c = JNum(g_secretRules, "chance", 0.0);
			return Skills::Rank("whispering_walls") > 0 ? c * Skills::Val("whispering_walls", "chanceMult", 2.5) : c;
		}
		void SecretRoll(const Def& d)
		{
			SecretClear();
			double chance = SecretChance();
			if (!SecretCell()) return;
			bool has = Rng::Chance(chance);
			logger::info("secret: chance {:.2f} -> {}", chance, has);
			if (!has) return;
			std::scoped_lock l(g_lock);
			int n = d.block ? static_cast<int>(g_run.route.size()) - 1 : 1;   // never the boss room of a route
			g_run.secret.at = n > 1 ? Rng::Range(0, n - 1) : 0;
			g_secretActive = true;
			logger::info("secret: this run holds a hidden pantry (from hall {})", g_run.secret.at + 1);
		}
		void SecretForce()   // test
		{
			SecretClear();
			std::scoped_lock l(g_lock);
			g_run.secret.at = g_run.routeIdx;
			g_secretActive = true;
		}
		void SecretTick()
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			auto cell = pc ? pc->GetParentCell() : nullptr;
			const Def* d;
			SecretRun  sr;
			int        idx, sec;
			{
				std::scoped_lock l(g_lock);
				d = Find(g_run.current);
				sr = g_run.secret;
				idx = g_run.routeIdx;
				sec = g_run.section;
			}
			if (!d || !cell || sr.at < 0 || g_escaping) return;
			if (cell == SecretCell()) {
				FillCellContainers(pc);
				return;
			}
			if (DungeonOfCell(cell) != d || !cell->IsAttached() || std::chrono::steady_clock::now() < g_transitUntil) return;
			if (sr.block.empty()) {   // search: a static that really leans on a wall, with free room in front of it
				if (sec < 0 || idx < sr.at || sr.tried == d->id || d->bossRoom) return;
				static double      nextTry = 0.0, since = 0.0;
				static std::string searched;
				double             t = Seconds();
				if (searched != d->id) {
					searched = d->id;
					since = t;
				} else if (t < nextTry)
					return;
				nextTry = t + 1.0;
				auto spots = SecretSpots(d->id);
				std::shuffle(spots.begin(), spots.end(), std::mt19937(std::random_device{}()));
				if (g_secretKind > 1) std::erase_if(spots, [](const Spot& x) { return IsWallSpot(x.local) != (g_secretKind == 2); });
				const Spot* hit = nullptr;
				int         no3d = 0, gone = 0, noWall = 0, noRoom = 0;
				for (auto& s : spots) {
					if (!IsWallSpot(s.local)) {
						auto ref = SpotRef(s.local);
						if (!ref || ref->IsDisabled()) {
							++gone;
							continue;
						}
						if (!ref->Get3D()) {
							++no3d;
							continue;
						}
					}
					RE::NiPoint3 f{ s.fx, s.fy, 0.0f }, m{ s.c.x, s.c.y, s.c.z + 50.0f };
					bool wall = !RayFree(m - f * (s.ext + 1.0f), m - f * (s.ext + 75.0f));
					if (wall && IsWallSpot(s.local)) {   // a real wall: also closed at head height, not only a low ledge
						RE::NiPoint3 h{ m.x, m.y, s.c.z + 115.0f };
						wall = !RayFree(h - f * 2.0f, h - f * 110.0f);
					}
					bool room = RayFree(m + f * (s.ext + 6.0f), m + f * (s.ext + 80.0f));
					if (wall && room) {
						hit = &s;
						break;
					}
					++(wall ? noRoom : noWall);
				}
				if (!hit && no3d > 0 && t - since < 8.0) return;   // still loading
				searched.clear();
				if (!hit) logger::info("secret: {} - no 3D {}, missing {}, no wall {}, no room {}", d->id, no3d, gone, noWall, noRoom);
				std::scoped_lock l(g_lock);
				if (hit) {
					g_run.secret.block = d->id;
					logger::info("secret: kind {}", IsWallSpot(hit->local) ? "wall" : "object");
					g_run.secret.local = hit->local;
					g_run.secret.back = { hit->c.x + hit->fx * (hit->ext + 80.0f), hit->c.y + hit->fy * (hit->ext + 80.0f), hit->c.z + 6.0f };
				} else
					g_run.secret.tried = d->id;
				logger::info("secret: {} candidate(s) in {} -> {}", spots.size(), d->id, hit ? std::format("{:06X} at ({:.0f}, {:.0f}, {:.0f}) front ({:.2f}, {:.2f}) depth {:.0f}",
					hit->local, hit->c.x, hit->c.y, hit->c.z, hit->fx, hit->fy, hit->ext) : std::string("none, next hall"));
				return;
			}
			if (sr.block != d->id) {
				if (!g_secretGlints.empty()) SecretGlintsOff();
				return;
			}
			auto spots = SecretSpots(d->id);
			auto it = std::ranges::find_if(spots, [&](const Spot& s) { return s.local == sr.local; });
			const bool plain = IsWallSpot(sr.local);
			auto ref = plain ? nullptr : SpotRef(sr.local);
			auto root = ref ? ref->Get3D() : nullptr;
			if (it == spots.end() || (!root && !plain)) return;
			if (root && root != g_secretRoot) {   // new 3D (entered again / loaded) = collision is back -> off again, only for this one reference
				g_secretRoot = root;
				root->SetCollisionLayer(RE::COL_LAYER::kNonCollidable);
			}
			// the shimmer is no map marker: it shows only when the player is near
			float away = pc->GetPosition().GetDistance(it->c), range = static_cast<float>(JNum(g_secretRules, "shimmerRange", 850.0));
			if (!g_secretGlints.empty() && away > range * 1.25f) SecretGlintsOff();
			if (g_secretGlints.empty() && away < range && (g_secretShow || Skills::Rank("hidden_paths") > 0)) {
				if (auto g = EspIndex::Lookup("EE_DIS_KeenEyeGlint"); g && g->As<RE::TESBoundObject>()) {
					auto light = RE::TESForm::LookupByID<RE::TESBoundObject>(static_cast<RE::FormID>(JNum(g_secretRules, "light", 0x88238)));
					std::vector<RE::TESObjectREFR*> old;   // left behind by a save made next to the spot
					cell->ForEachReference([&](RE::TESObjectREFR* o) {
						if (o && o->GetFormID() >= 0xFF000000 && !o->IsDeleted() && (o->GetBaseObject() == g || (light && o->GetBaseObject() == light)) &&
							o->GetPosition().GetDistance(it->c) < 320.0f)
							old.push_back(o);
						return RE::BSContainer::ForEachResult::kContinue;
					});
					for (auto o : old) {
						o->Disable();
						o->SetDelete(true);
					}
					if (light)   // a small warm light makes the spot readable in dark halls
						if (auto r = pc->PlaceObjectAtMe(light, false)) {
							r->SetPosition(RE::NiPoint3(it->c.x + it->fx * (it->ext + 34.0f), it->c.y + it->fy * (it->ext + 34.0f), it->c.z + (std::min)(it->h * 0.7f, 90.0f)));
							g_secretGlints.push_back(r->CreateRefHandle());
						}
					int k = 0;
					for (auto [side, up] : { std::pair{ -0.45f, 0.35f }, std::pair{ 0.4f, 0.6f }, std::pair{ -0.1f, 0.85f } }) {
						auto r = pc->PlaceObjectAtMe(g->As<RE::TESBoundObject>(), false);
						if (!r) break;
						r->SetScale(0.9f);
						float w = it->half * side, o = it->ext + 14.0f, z = it->c.z + (std::min)(it->h, 150.0f) * up;
						if (plain) {   // right on the wall face
							RE::NiPoint3 q{ it->c.x + it->fx * 20.0f + it->fy * w, it->c.y + it->fy * 20.0f - it->fx * w, z }, f{ it->fx, it->fy, 0.0f };
							o = 20.0f - RayHit(q, q - f * 120.0f) * 120.0f + 14.0f;
							if (o < -70.0f) o = 5.0f;
						}
						r->SetPosition(RE::NiPoint3(it->c.x + it->fx * o + it->fy * w, it->c.y + it->fy * o - it->fx * w, z));
						g_secretGlints.push_back(r->CreateRefHandle());
						++k;
					}
					logger::info("secret: golden shimmer shown ({})", k);
				}
			}
			auto  p = pc->GetPosition() - it->c;
			float a = p.x * it->fx + p.y * it->fy, side = std::abs(p.x * it->fy - p.y * it->fx);
			float dist = std::hypot(p.x, p.y);
			if (dist > it->ext + 55.0f) {
				g_secretArmed = true;
				if (dist < 260.0f && a > it->ext + 30.0f && std::abs(p.z) < 80.0f && !pc->IsInMidair()) {
					std::scoped_lock l(g_lock);
					g_run.secret.back = pc->GetPosition();
				}
			}
			float deep = (std::max)(it->ext * 0.4f, 26.0f - it->ext);   // well inside the object - out of reach while it still collides
			// neighbours (barrels stand in groups) can stop him before he is deep enough: pushing on against the spot counts as well
			static int push = 0;
			float      h = pc->GetAngleZ();
			bool       at = std::sin(h) * -it->fx + std::cos(h) * -it->fy > 0.7f && a < it->ext + 30.0f && side < it->half + 12.0f;
			push = at && pc->IsMoving() ? push + 1 : 0;
			if (!g_secretArmed || a < -it->ext - 40.0f || std::abs(p.z) > 110.0f || ((plain || a > deep || side > it->half) && push < (plain ? 6 : 4))) return;
			push = 0;
			auto entry = Ref("EE_DngEntry_secret_pantry");
			if (!entry) return;
			bool first;
			{
				std::scoped_lock l(g_lock);
				first = !g_run.secret.entered;
				g_run.secret.entered = g_run.secret.inside = true;
			}
			SecretGlintsOff();
			g_secretArmed = false;
			g_transitUntil = std::chrono::steady_clock::now() + std::chrono::seconds(4);
			logger::info("secret: player walked through {:06X} into the pantry", sr.local);
			if (first) Game::Notify("It was never solid! You step through into a hidden pantry...");
			pc->MoveTo(entry);
		}
		// ladder of the pantry: back to the spot in front of the hiding place
		bool SecretBack(RE::TESObjectREFR* door)
		{
			auto f = EspIndex::Lookup("EE_DngSecretExit");
			if (!door || !f || door->GetBaseObject() != f) return false;
			auto pc = RE::PlayerCharacter::GetSingleton();
			const Def* d;
			RE::NiPoint3 to;
			{
				std::scoped_lock l(g_lock);
				d = Find(g_run.current);
				to = g_run.secret.back;
				g_run.secret.inside = false;
			}
			if (!pc) return true;
			auto cf = d ? EspIndex::Lookup(d->cell) : nullptr;
			auto cell = cf ? cf->As<RE::TESObjectCELL>() : nullptr;
			g_transitUntil = std::chrono::steady_clock::now() + std::chrono::seconds(6);
			g_secretRoot = nullptr;
			g_secretArmed = false;
			if (!cell || (to.x == 0.0f && to.y == 0.0f)) {
				auto r = d ? Ref("EE_DngEntry_" + d->id) : Ref("EE_DngHubMarker");
				logger::warn("secret: no way back stored - {}", d ? "entry of the hall" : "garden");
				if (r) pc->MoveTo(r);
				return true;
			}
			using func_t = void(RE::TESObjectREFR*, const RE::ObjectRefHandle&, RE::TESObjectCELL*, RE::TESWorldSpace*, const RE::NiPoint3&, const RE::NiPoint3&);
			static REL::Relocation<func_t> move{ RELOCATION_ID(56227, 56626) };
			to.z += 4.0f;
			RE::NiPoint3 rot = pc->GetAngle();
			move(pc, RE::ObjectRefHandle(), cell, nullptr, to, rot);
			logger::info("secret: back into {} at ({:.0f}, {:.0f}, {:.0f})", d->id, to.x, to.y, to.z);
			return true;
		}

		// ------------------------------------------------------------------ leave / escape
		// ------------------------------------------------------------------ heartlight crystals (DESIGN/17)
		RE::TESBoundObject* CrystalForm()
		{
			auto f = EspIndex::Lookup("EE_HeartlightCrystal");
			return f ? f->As<RE::TESBoundObject>() : nullptr;
		}
		// the player has the crystal of dungeon d (picked up, or given when he left without it)
		void CrystalGot(const Def& d, bool give)
		{
			int n;
			{
				std::scoped_lock l(g_lock);
				if (!g_run.crystalsFound.insert(d.id).second) return;
				n = static_cast<int>(g_run.crystalsFound.size());
				g_run.crystalPending = false;
			}
			if (give)
				if (auto c = CrystalForm(); c)
					if (auto pc = RE::PlayerCharacter::GetSingleton()) pc->AddObjectToContainer(c, nullptr, 1, nullptr);
			int total = static_cast<int>(JNum(g_rules, "crystalCount", 4));
			Game::Notify(std::format("Heartlight Crystal {} of {} - one of the forest's lost hearts.", n, total));
			logger::info("dungeon: heartlight crystal of {} ({} / {}){}", d.id, n, total, give ? " given on leaving" : "");
			if (n == 1) {
				LumiLines(StoryLines("crystalFirst"), false);
				Story::QueueThornvale(StoryLines("crystalFirstTv"));
			} else
				LumiLines(StoryLines(n >= total ? "crystalLast" : "crystalNext"), false);
			SyncFlags();
			Story::Emit("EV_CRYSTAL_FOUND", { { "n", n }, { "dungeon", d.id } });
		}
		void OnCrystalPicked()
		{
			const Def* d;
			{
				std::scoped_lock l(g_lock);
				d = Find(g_run.current);
				if (!d || !g_run.crystalPending) return;
				g_run.crystalRef = 0;
			}
			CrystalGot(*d, false);
		}
		// boss down in a crystal dungeon (first time): the crystal appears where the boss fell
		void DropCrystal(const Def& d, RE::Actor* boss)
		{
			if (d.crystal <= 0) return;
			{
				std::scoped_lock l(g_lock);
				if (g_run.crystalsFound.contains(d.id) || g_run.crystalPending) return;
			}
			auto c = CrystalForm();
			RE::TESObjectREFR* at = boss ? static_cast<RE::TESObjectREFR*>(boss) : Ref("EE_DngBossMk_" + d.id);
			if (!c || !at) return;
			auto r = at->PlaceObjectAtMe(c, false);
			if (!r) return;
			auto q = at->GetPosition();
			r->SetPosition(RE::NiPoint3(q.x, q.y, q.z + 60.0f));
			{
				std::scoped_lock l(g_lock);
				g_run.crystalPending = true;
				g_run.crystalRef = r->GetFormID();
			}
			Game::Notify("A warm light glows where the master of this place fell...");
			logger::info("dungeon: heartlight crystal {:08X} placed in {}", r->GetFormID(), d.id);
		}

		// ------------------------------------------------------------------ Willa's key + pedestals
		void StartKeyQuest(const char* why)
		{
			{
				std::scoped_lock l(g_lock);
				if (g_run.keyQuest) return;
				g_run.keyQuest = true;
			}
			if (auto k = Ref("EE_WillasKeyRef"); k && k->IsDisabled() && !g_keyFound) k->Enable(false);
			if (auto g = Ref("EE_WillasKeyGlow"); g && g->IsDisabled() && !g_keyFound) g->Enable(false);
			Game::Notify("New task: Willa's Key - Lumi has something to tell you.");
			LumiLines(StoryLines("keyStart"), false);
			Story::QueueThornvale(StoryLines("keyStartTv"));
			Story::Emit("EV_KEYQUEST_START");
			logger::info("dungeon: Willa's key quest started ({})", why);
		}
		void OnKeyPicked()
		{
			{
				std::scoped_lock l(g_lock);
				if (g_run.keyFound) return;
				g_run.keyFound = g_run.keyQuest = true;
			}
			SyncFlags();
			if (auto g = Ref("EE_WillasKeyGlow"); g && !g->IsDisabled()) g->Disable();
			Game::Notify("Willa's Cellar Key - the old cellar door in the garden opens now.");
			LumiLines(StoryLines("keyFound"), true);
			Story::Emit("EV_KEY_FOUND");
			logger::info("dungeon: Willa's key found");
			RollAndApply();
		}
		int PedestalIndex(RE::TESObjectREFR* r)
		{
			for (int k = 1; k <= 4; ++k)
				if (auto p = Ref(std::format("EE_HeartPedestal_{}", k)); p && p == r) return k;
			return 0;
		}
		void ApplyPedestals()
		{
			bool shown;
			std::uint32_t placed;
			{
				std::scoped_lock l(g_lock);
				shown = g_run.pedestalsShown;
				placed = g_run.placed;
			}
			for (int k = 1; k <= 4; ++k) {
				auto e = Ref(std::format("EE_HeartPedestal_{}", k)), lit = Ref(std::format("EE_HeartPedestalLit_{}", k));
				bool on = (placed & (1u << (k - 1))) != 0;
				if (e) {
					bool want = shown && !on;
					if (want && e->IsDisabled()) e->Enable(false);
					else if (!want && !e->IsDisabled()) e->Disable();
				}
				if (lit) {
					if (on && lit->IsDisabled()) lit->Enable(false);
					else if (!on && !lit->IsDisabled()) lit->Disable();
				}
			}
		}
		void ShowPedestals(const char* why)
		{
			{
				std::scoped_lock l(g_lock);
				if (g_run.pedestalsShown) return;
				g_run.pedestalsShown = true;
			}
			ApplyPedestals();
			Story::QueueThornvale(StoryLines("pedestalsTv"));
			Story::Emit("EV_PEDESTALS_APPEAR");
			logger::info("dungeon: heartlight pedestals appear in the Thornheart ({})", why);
		}
		void PedestalActivated(int k)
		{
			int avail, placedN;
			bool on;
			{
				std::scoped_lock l(g_lock);
				placedN = std::popcount(g_run.placed);
				avail = static_cast<int>(g_run.crystalsFound.size()) - placedN;
				on = (g_run.placed & (1u << (k - 1))) != 0;
			}
			if (on) return;
			if (avail <= 0) {
				Game::Notify("An empty pedestal. One of the four heartlight crystals belongs here.");
				LumiLines(StoryLines("pedWait"), true);
				return;
			}
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (auto c = CrystalForm(); c && pc) {
				int have = pc->GetInventoryCounts([c](RE::TESBoundObject& o) { return &o == c; })[c];
				if (have > 0) pc->RemoveItem(c, 1, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
			}
			{
				std::scoped_lock l(g_lock);
				g_run.placed |= 1u << (k - 1);
				placedN = std::popcount(g_run.placed);
			}
			ApplyPedestals();
			SyncFlags();
			bool all = placedN >= 4;
			logger::info("dungeon: heartlight crystal placed on pedestal {} ({} / 4)", k, placedN);
			if (all) {
				Game::Notify("All four heartlights shine again. The way to the witch's clearing lies open.");
				LumiLines(StoryLines("pedAll"), true);
				Story::QueueThornvale(StoryLines("pedAllTv"));
			} else {
				Game::Notify(std::format("The heartlight crystal settles into the pedestal ({} / 4).", placedN));
				auto pl = StoryLines("pedPlace");
				if (!pl.empty()) LumiLines({ pl[(placedN - 1) % pl.size()] }, true);
			}
			Story::Emit("EV_PEDESTAL_PLACED", { { "n", placedN }, { "all", all } });
		}
		// every 2 s (game thread, also outside runs): quest start, key ref, pedestals, Lumi at the cellar door / pedestals
		// ------------------------------------------------------------------ return stones (user 11.12.): bank the run pool + leave
		// refs EE_DngStone_<id>_B (after the boss: needs the boss down) / EE_DngStone_<id>_S<k> (mid run: section k cleared)
		struct Stone
		{
			std::string id;
			int         sec{ -1 };   // -1 = boss stone
		};
		std::map<RE::FormID, Stone> g_stones;
		void IndexStones()
		{
			g_stones.clear();
			for (auto& d : g_defs) {
				if (d.cell.empty()) continue;
				if (auto f = EspIndex::Lookup("EE_DngStone_" + d.id + "_B")) g_stones[f->GetFormID()] = { d.id, -1 };
				for (int k = 0; k < 12; ++k)
					if (auto f = EspIndex::Lookup(std::format("EE_DngStone_{}_S{}", d.id, k))) g_stones[f->GetFormID()] = { d.id, k };
			}
		}
		void ApplyStones(const Def& d)   // route blocks: mid stones only in the middle block and at the fork, boss room always
		{
			if (!d.block) return;
			bool on;
			{
				std::scoped_lock l(g_lock);
				int n = static_cast<int>(g_run.route.size());
				on = d.bossRoom || g_run.routeIdx == g_run.forkAt || (n >= 3 && g_run.routeIdx == n / 2 - 1);
			}
			for (auto& [fid, s] : g_stones)
				if (s.id == d.id)
					if (auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(fid)) {
						bool want = s.sec < 0 ? d.bossRoom : (on && !d.bossRoom);
						if (want && r->IsDisabled()) r->Enable(false);
						else if (!want && !r->IsDisabled()) r->Disable();
					}
		}
		void UseStone(RE::TESObjectREFR* ref)
		{
			auto it = ref ? g_stones.find(ref->GetFormID()) : g_stones.end();
			if (it == g_stones.end()) return;
			bool ok;
			{
				std::scoped_lock l(g_lock);
				if (g_run.current != it->second.id) return;
				ok = it->second.sec < 0 ? g_run.bossDown : (g_run.cleared & (1u << it->second.sec)) != 0;
			}
			if (!ok) {
				Game::Notify(it->second.sec < 0 ? "The return stone is still dark - defeat the master of this place first." :
												  "The return stone is still dark - defeat the enemies of this hall first.");
				return;
			}
			int n = BankPool();
			g_leaveMsg = n > 0 ? std::format("Loot secured: {} item(s) stored.", n) : std::string("The return stone carries you back to the garden.");
			logger::info("dungeon: return stone {:08X} used ({} units banked)", ref->GetFormID(), n);
			DispatchLeave(false);
		}

		// 11.12. hpbar block (user): a USABLE return stone glows softly so it reads as "use me" - two shadowless vanilla green lights
		// (Skyrim.esm DefaultGreen01NS, radius 256, the colour of the leaf rune) in front of / behind the rune faces, placed while
		// the stone is enabled, in the player's cell and its hall / boss is done; removed again when not (dark stone = not usable).
		// Game thread (dungeon Tick, 1 Hz). Lights of older sessions at the same spot are re-used, never doubled.
		std::unordered_map<RE::FormID, std::vector<RE::ObjectRefHandle>> g_glow;
		void ClearStoneGlows()
		{
			for (auto& [fid, hs] : g_glow)
				for (auto& h : hs)
					if (auto r = h.get(); r && !r->IsDeleted()) {
						r->Disable();
						r->SetDelete(true);
					}
			if (!g_glow.empty()) logger::info("dungeon: return stone glow removed ({} stone(s))", g_glow.size());
			g_glow.clear();
			g_glowCount = 0;
		}
		void StoneGlows(const Def& d, RE::TESObjectCELL* cell)
		{
			// 18.12. (user: the floor around the stone looked weird): the strong green vanilla light tinted the cave green/pink with the
			// torches - now one soft teal light in front of the rune of the new obelisk (EE_DngReturnStone01.nif, blue rune)
			static auto* oldGreen = RE::TESForm::LookupByID<RE::TESBoundObject>(0x000F7CC2);   // DefaultGreen01NS (old saves)
			static auto* light = [] { auto f = EspIndex::Lookup("EE_NightOrbLight_Teal"); auto b = f ? f->As<RE::TESBoundObject>() : nullptr; return b ? b : RE::TESForm::LookupByID<RE::TESBoundObject>(0x000F7CC2); }();
			if (!light || !cell) return;
			bool          boss;
			std::uint32_t cleared;
			std::string   cur;
			{
				std::scoped_lock l(g_lock);
				boss = g_run.bossDown;
				cleared = g_run.cleared;
				cur = g_run.current;
			}
			static RE::TESObjectCELL* scanned = nullptr;
			if (scanned != cell && g_glow.empty()) {   // new cell: our created lights left behind by an older session go (re-placed if usable)
				scanned = cell;
				int n = 0;
				std::vector<RE::NiPoint3> at;
				for (auto& [fid, s] : g_stones)
					if (auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(fid); r && r->GetParentCell() == cell) at.push_back(r->GetPosition());
				if (!at.empty())
					cell->ForEachReference([&](RE::TESObjectREFR* o) {
						if (o && (o->GetBaseObject() == light || o->GetBaseObject() == oldGreen) && (o->GetFormID() >> 24) == 0xFF && !o->IsDeleted())
							for (auto& q : at)
								if (o->GetPosition().GetDistance(q) < 160.0f) {
									o->Disable();
									o->SetDelete(true);
									++n;
									break;
								}
						return RE::BSContainer::ForEachResult::kContinue;
					});
				if (n) logger::info("dungeon: {} old return stone light(s) removed", n);
			}
			for (auto& [fid, s] : g_stones) {
				auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(fid);
				bool usable = r && s.id == cur && s.id == d.id && !r->IsDisabled() && r->GetParentCell() == cell && r->Is3DLoaded() &&
				              (s.sec < 0 ? boss : (cleared & (1u << s.sec)) != 0);
				auto it = g_glow.find(fid);
				if (!usable) {
					if (it != g_glow.end()) {
						for (auto& h : it->second)
							if (auto g = h.get(); g && !g->IsDeleted()) {
								g->Disable();
								g->SetDelete(true);
							}
						g_glow.erase(it);
					}
					continue;
				}
				if (it != g_glow.end()) continue;
				auto  p = r->GetPosition();
				float a = r->GetAngleZ(), sc = r->GetScale();
				std::vector<RE::ObjectRefHandle> hs;
				for (float side : { 1.0f }) {   // one light, 45 in front of the rune face, at rune height
					RE::NiPoint3 q{ p.x + side * 45.0f * sc * std::sin(a), p.y + side * 45.0f * sc * std::cos(a), p.z + 120.0f * sc };
					RE::TESObjectREFR* found = nullptr;
					cell->ForEachReference([&](RE::TESObjectREFR* o) {
						if (o && o->GetBaseObject() == light && !o->IsDeleted() && o->GetPosition().GetDistance(q) < 30.0f) {
							found = o;
							return RE::BSContainer::ForEachResult::kStop;
						}
						return RE::BSContainer::ForEachResult::kContinue;
					});
					if (found) {
						if (found->IsDisabled()) found->Enable(false);
						hs.push_back(found->CreateRefHandle());
						continue;
					}
					if (auto g = r->PlaceObjectAtMe(light, false)) {
						g->SetPosition(q);
						hs.push_back(g->CreateRefHandle());
					}
				}
				logger::info("dungeon: return stone {:08X} usable - soft glow on ({} light(s))", fid, hs.size());
				g_glow[fid] = std::move(hs);
			}
			g_glowCount = static_cast<int>(g_glow.size());
		}

		void StoryTick()
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pc || !pc->Is3DLoaded()) return;
			bool quest, key, door, shown, pedNear;
			{
				std::scoped_lock l(g_lock);
				quest = g_run.keyQuest; key = g_run.keyFound; door = g_run.doorSpoken; shown = g_run.pedestalsShown; pedNear = g_run.pedNearSaid;
			}
			if (!quest && !key && ForestProg::GuardianIsDone("d3")) StartKeyQuest("Mossback purified");
			if (!shown && (ForestProg::GuardianIsDone("d4") || ForestProg::ZoneOpen("n3"))) ShowPedestals("Thornheart purified");
			auto ws = pc->GetWorldspace();
			std::string w = ws && ws->GetFormEditorID() ? Lower(std::string(ws->GetFormEditorID())) : std::string();
			if (key && !door && w == "ee_gardenworld")
				if (auto e = Entrance(); e && e->GetPosition().GetDistance(pc->GetPosition()) < 650.0f) {
					{
						std::scoped_lock l(g_lock);
						g_run.doorSpoken = true;
					}
					LumiLines(StoryLines("door"), true);
				}
			if (shown && !pedNear && w == "ee_forestworld" && Story::LumiWithPlayer(2500.0f))
				if (auto p1 = Ref("EE_HeartPedestal_1"); p1 && p1->GetPosition().GetDistance(pc->GetPosition()) < 1000.0f) {
					{
						std::scoped_lock l(g_lock);
						g_run.pedNearSaid = true;
					}
					LumiLines(StoryLines("pedNear"), true);
				}
		}

		void DispatchLeave(bool escape)
		{
			auto vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			if (!vm) return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
			auto args = RE::MakeFunctionArguments(static_cast<bool>(escape));
			vm->DispatchStaticCall("DIS_DungeonFx", "Leave", args, cb);
		}

		void Escape()
		{
			if (g_escaping) return;
			g_escaping = true;
			DispatchLeave(true);  // fade -> DIS_Dungeon.DoLeave(true)
		}

		int PoolUnits()
		{
			std::scoped_lock l(g_lock);
			int n = 0;
			for (auto& [i, s, u] : g_run.raidLoot) n += u;
			return n;
		}
		// return stone: the run pool goes into the real storage (overflow -> saddlebag as every gathered item)
		int BankPool()
		{
			std::vector<std::tuple<std::string, int, int>> loot;
			{
				std::scoped_lock l(g_lock);
				loot.swap(g_run.raidLoot);
			}
			int  n = 0;
			auto cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			for (auto& [id0, star, u] : loot) {
				std::string id = id0;
				if (id.starts_with("seed_random")) {   // hpbar block: pool entries of older saves - a pouch becomes a real wild seed
					id = Gather::RandomSeed(id0 == "seed_random_night");   // st.lock is recursive
					if (id.empty()) continue;
				}
				if (id.starts_with("L:")) {   // 11.12. dngcontent: Legendary Seeds (same store as the forest's: flags.legendarySeeds)
					Gather::AddLegendarySeeds(st, id.substr(2), u);
					n += u;
					continue;
				}
				Rules::AddGathered(*cat, st, id, star, u);
				n += u;
			}
			st.stats.gatheredUnits += n;
			st.Touch();
			logger::info("dungeon: run pool banked ({} units, {} stacks)", n, loot.size());
			return n;
		}
		// penalty of a forced escape (user 11.12.): the whole run pool is lost, nothing of the normal inventory / storage
		std::string ApplyEscapeLoss()
		{
			if (int n = PoolUnits(); n > 0) {
				std::scoped_lock l(g_lock);
				g_run.raidLoot.clear();
				return std::format(" Your run loot ({} item(s)) is lost.", n);
			}
			return {};
			double frac = JNum(g_rules, "escapeLossFraction", 0.0);   // 11.12. user: rescue without any loss (0)
			std::vector<std::tuple<std::string, int, int>> loot;
			{
				std::scoped_lock l(g_lock);
				loot = g_run.raidLoot;
				g_run.raidLoot.clear();
			}
			std::vector<std::pair<std::string, int>> units;
			for (auto& [id, star, n] : loot)
				for (int k = 0; k < n; ++k) units.emplace_back(id, star);
			int lose = static_cast<int>(std::floor(units.size() * frac + 0.5));
			if (lose <= 0) return {};
			std::shuffle(units.begin(), units.end(), std::mt19937(std::random_device{}()));
			int lost = 0;
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			for (int k = 0; k < lose; ++k) {
				auto& [id, star] = units[k];
				if (State::Remove(st.stock, id, star, 1) || State::Remove(st.satchel, id, star, 1)) ++lost;
			}
			st.Touch();
			return std::format(" You lost {} of the {} item(s) found on this raid.", lost, units.size());
		}

		// ------------------------------------------------------------------ loot stars
		int RollStar(const Def& d, const std::string& id, bool boss)
		{
			auto&  s = g_stars;
			auto   cat = Data::Get();
			auto   it = cat->FindItem(id);
			int bonus;
			{
				std::scoped_lock l(g_lock);
				bonus = g_run.bonus;
			}
			double mu = JNum(s, "base", 1.6) + JNum(s, "perTier", 0.45) * (d.tier + bonus) + JNum(s, "perLevel", 0.06) * (DelvingLevel() - 1) +
			            PerkSum("starBonus") + (boss ? JNum(s, "boss", 0.5) : 0.0) + (d.rare ? JNum(s, "rareDungeon", 0.3) : 0.0);
			if (it && s.contains("rarity")) mu += JNum(s["rarity"], it->rarity.c_str(), 0.0);
			if (Skills::Rank("fresh_loot") > 0) mu += Skills::Val("fresh_loot", "mu", 0.5);   // block 7: Fresh Loot
			mu += JNum(g_lootRules, "starBonus", 0.0);   // 11.12. dngcontent (user: few but valuable finds)
			mu += JNum(g_lootRules, "gearTierMu", 0.25) * g_gearTier.load();   // 19.12.: Expedition gear I/II/III = +0.25/+0.5/+0.75
			int star = Rng::RollStar(mu, JNum(s, "sigma", 0.8));
			if (boss && Skills::Rank("boss_feast") > 0) star = (std::max)(star, static_cast<int>(Skills::Val("boss_feast", "minStar", 4)));   // block 7: Boss Feast
			return star;
		}

		void BookPickup(RE::FormID baseId, int count, RE::FormID fromRef)
		{
			const Def* d = nullptr;
			{
				std::scoped_lock l(g_lock);
				d = Find(g_run.current);
			}
			auto obj = RE::TESForm::LookupByID<RE::TESBoundObject>(baseId);
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!d || !obj || !pc || count <= 0) return;
			auto it = g_items.find(obj);
			if (it == g_items.end()) return;
			bool boss = false, chest = false;
			if (auto from = fromRef ? RE::TESForm::LookupByID<RE::TESObjectREFR>(fromRef) : nullptr) {
				auto b = from->GetBaseObject();
				chest = b && b->Is(RE::FormType::Container);
				auto bc = EspIndex::Lookup("EE_DngBossChest_" + d->id), bn = EspIndex::Lookup("EE_DngBoss_" + d->id);
				boss = b && ((bc && b == bc) || (bn && b == bn));
			}
			int have = pc->GetInventoryCounts([obj](RE::TESBoundObject& o) { return &o == obj; })[obj];
			int n = (std::min)(count, have);
			if (n <= 0) return;
			pc->RemoveItem(obj, n, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
			{   // 11.12. dngcontent: from a rolled container only the rolled units count (template leftovers vanish unbooked)
				std::scoped_lock l(g_lock);
				if (auto fa = g_fillAdded.find(fromRef); fa != g_fillAdded.end()) {
					int& left = fa->second[baseId];
					int  ok = (std::min)(n, left);
					if (ok < n) logger::info("dungeon loot: {} unit(s) of {:08X} from container {:08X} were no roll - dropped", n - ok, baseId, fromRef);
					left -= ok;
					n = ok;
				}
			}
			if (n <= 0) return;
			int    units = n;
			double bonus = PerkSum("lootBonusChance") + (boss ? PerkSum("bossLootBonusChance") : 0.0);
			if (bonus > 0 && Rng::Chance((std::min)(bonus, 0.9))) ++units;
			bool nose = false;   // block 7: Treasure Nose - one extra item per chest and run
			if (chest && Skills::Rank("treasure_nose") > 0) {
				std::scoped_lock l(g_lock);
				nose = g_noseDone.insert(fromRef).second;
			}
			if (nose) {
				units += static_cast<int>(Skills::Val("treasure_nose", "extra", 1));
			}
			// 11.12. hpbar block: a pouch of wild seeds (seed_random / seed_random_night) is no stock item - it opens into one real
			// wild seed per unit like in the forest (toast showed the raw id "seed_random", and banking it stored nothing)
			std::map<std::string, StarCounts> got;
			for (int k = 0; k < units; ++k) {
				std::string id = it->second;
				if (id.starts_with("seed_random")) {
					id = Gather::RandomSeed(id == "seed_random_night");
					if (id.empty()) continue;
				}
				++got[id][std::clamp(RollStar(*d, id, boss), 1, kStars) - 1];
			}
			auto cat = Data::Get();
			// 11.12. (user): dungeon loot goes into the RUN POOL - banked only at a return stone; lost on rescue / leave power
			int pool = 0;
			{
				std::scoped_lock l2(g_lock);
				for (auto& [id, sc] : got)
					for (int s = 0; s < kStars; ++s)
						if (sc[s]) g_run.raidLoot.emplace_back(id, s + 1, sc[s]);
				for (auto& [i_, s_, u_] : g_run.raidLoot) pool += u_;
			}
			std::string msg;
			for (auto& [id, sc] : got) {
				auto part = DescribeGain(*cat, id, sc, nullptr);
				if (!part.empty()) msg += (msg.empty() ? "" : "\n") + part;
			}
			if (msg.empty()) msg = std::format("{} +{}", cat->ItemName(it->second), units);
			Game::Notify(std::format("{}\nRun loot: {} item(s) - secure it at a return stone{}", msg, pool, units > n ? "\nDeep Pockets!" : ""));
			GiveXP("lootUnit", units);
		}

		// ------------------------------------------------------------------ 11.12. dngcontent: loot tiers
		// regular tiers (common / uncommon / rare) = physical own items in chests and corpses, stars rolled at pickup (BookPickup);
		// legendary (named legendary ingredient 4-5* or Legendary Seeds) and special (rare dungeon-only seeds) go straight into the
		// run pool with a toast. Rules: dungeons.json lootRules / lootThemes (DESIGN/tools/data_dungeons.py, sim_dungeon_loot.py).
		struct Drop
		{
			std::string id;
			int         n{ 1 };
		};
		const json& LootTable(const Def& d, const char* tierKey)
		{
			static const json empty = json::array();
			auto t = g_lootThemes.find(d.lootTheme.empty() ? std::string("creature") : d.lootTheme);
			if (t == g_lootThemes.end()) t = g_lootThemes.find("creature");
			if (t == g_lootThemes.end() || !t->is_object()) return empty;
			auto it = t->find(tierKey);
			return it != t->end() && it->is_array() ? *it : empty;
		}
		const json* PickEntry(const json& arr)
		{
			std::vector<double> w;
			// 11.12.2026 husbandry block: skill "Feed Forager" - the special animal feeds (feed_*) turn up more often
			double feedMult = Skills::Rank("feed_forager") > 0 ? Skills::Val("feed_forager", "mult", 2.0) : 1.0;
			for (auto& e : arr) w.push_back(JNum(e, "weight", 1.0) * (e.value("item", std::string()).starts_with("feed_") ? feedMult : 1.0));
			int k = Rng::Weighted(w);
			return k >= 0 ? &arr[k] : nullptr;
		}
		RE::TESBoundObject* FormOf(const std::string& id)
		{
			auto it = g_formOf.find(id);
			return it != g_formOf.end() ? it->second : nullptr;
		}
		int RunTier(const Def& d)
		{
			std::scoped_lock l(g_lock);
			return std::clamp(d.tier + g_run.bonus, 1, 4);
		}
		double LegendaryMult(const std::string& src)
		{
			double m = (std::min)(JNum(g_lootRules, "perkLegendaryCap", 1.25), 1.0 + PerkSum("legendaryChance"));
			auto sk = g_lootRules.value("skills", json::object());
			if (src == "chest" && Skills::Rank("treasure_nose") > 0) m *= JNum(sk.value("treasure_nose", json::object()), "legendaryMult", 1.0);
			if (src == "boss" && Skills::Rank("boss_feast") > 0) m *= JNum(sk.value("boss_feast", json::object()), "legendaryMult", 1.0);
			return m;
		}
		void PoolAdd(const std::string& id, int star, int n)
		{
			std::scoped_lock l(g_lock);
			g_run.raidLoot.emplace_back(id, star, n);
		}
		// legendary roll of one source (forced = debug native: ingredient AND seeds)
		void RollLegendary(const Def& d, bool forced)
		{
			auto cat = Data::Get();
			auto sk = g_lootRules.value("skills", json::object());
			if (forced || Rng::Chance(JNum(g_lootRules, "legendaryIngredientShare", 0.6))) {
				if (auto e = PickEntry(LootTable(d, "legendary"))) {
					std::string id = e->value("item", std::string());
					int minStar = static_cast<int>(Skills::Rank("fresh_loot") > 0 ? JNum(sk.value("fresh_loot", json::object()), "legendaryMinStar", 5) :
					                                                                JNum(g_lootRules, "legendaryMinStar", 4));
					int star = (std::max)(minStar, RollStar(d, id, true));
					PoolAdd(id, star, 1);
					Game::Notify(std::format("LEGENDARY find: {} {} - in your run loot!", cat ? cat->ItemName(id) : id, Stars(star)));
					logger::info("dungeon loot: LEGENDARY {} {}* ({})", id, star, d.id);
					if (!forced) return;
				}
			}
			if (auto e = PickEntry(LootTable(d, "legendarySeeds"))) {
				std::string id = e->value("item", std::string());
				auto rc = g_lootRules.value("legendarySeedCount", json::array({ 1, 2 }));
				int n = Rng::Range(rc[0].get<int>(), rc[1].get<int>());
				PoolAdd("L:" + id, 5, n);
				Game::Notify(std::format("LEGENDARY seeds! {}x {} (Legendary) - in your run loot!", n, cat ? cat->ItemName(id) : id));
				logger::info("dungeon loot: LEGENDARY seeds {} x{} ({})", id, n, d.id);
			}
		}
		void RollSpecial(const Def& d)
		{
			auto cat = Data::Get();
			if (auto e = PickEntry(LootTable(d, "special"))) {
				std::string id = e->value("item", std::string());
				int star = std::clamp(RollStar(d, id, true) + (Rng::Chance(JNum(g_lootRules, "specialStarBonus", 0.5)) ? 1 : 0), 1, kStars);
				PoolAdd(id, star, 1);
				Game::Notify(std::format("Rare find: {} {} - only the deep cellars hold these! (run loot)", cat ? cat->ItemName(id) : id, Stars(star)));
				logger::info("dungeon loot: SPECIAL {} {}* ({})", id, star, d.id);
			}
		}
		// rolls of one source ("chest" | "boss" | "enemy" | "bossCorpse"): physical drops into out, legendary / special into the pool
		void RollLoot(const Def& d, const std::string& src, std::vector<Drop>& out)
		{
			auto sr = g_lootRules.value("sources", json::object()).value(src, json::object());
			if (sr.empty() || !Rng::Chance(JNum(sr, "chance", 1.0))) return;
			int  t = RunTier(d);
			auto tw = g_lootRules.value("tierWeights", json::object()).value(std::to_string(t), json::array({ 60, 29, 11 }));
			auto sk = g_lootRules.value("skills", json::object());
			bool nose = src == "chest" && Skills::Rank("treasure_nose") > 0, feast = src == "boss" && Skills::Rank("boss_feast") > 0;
			double rareMult = JNum(sr, "rareMult", 1.0) * (nose ? JNum(sk.value("treasure_nose", json::object()), "rareMult", 1.0) : 1.0);
			std::vector<double> w = { tw[0].get<double>() * JNum(sr, "commonMult", 1.0), tw[1].get<double>(), tw[2].get<double>() * rareMult };
			auto rr = sr.value("rolls", json::array({ 1, 1 }));
			double extra = JNum(sr, "perTier", 0.0) * (t - 1);
			int n = Rng::Range(rr[0].get<int>(), rr[1].get<int>()) + static_cast<int>(std::floor(extra + Rng::Uniform()));
			int minRare = static_cast<int>(JNum(sr, "minRare", 0));
			if (feast) minRare = (std::max)(minRare, static_cast<int>(JNum(sk.value("boss_feast", json::object()), "minRare", 2)));
			int maxCount = static_cast<int>(JNum(sr, "maxCount", 99));
			static const char* kTier[3] = { "common", "uncommon", "rare" };
			std::string what;
			for (int k = 0; k < n; ++k) {
				int ti = k < minRare ? 2 : Rng::Weighted(w);
				if (ti < 0) ti = 0;
				auto e = PickEntry(LootTable(d, kTier[ti]));
				if (!e) continue;
				std::string id = e->value("item", std::string());
				int lo = e->value("min", 1), hi = (std::max)(lo, e->value("max", 1));
				int cnt = (std::min)(maxCount, Rng::Range(lo, hi));
				if (cnt <= 0) continue;
				if (!FormOf(id)) {
					logger::warn("dungeon loot: no own record for '{}' - skipped", id);
					continue;
				}
				out.push_back({ id, cnt });
				what += std::format(" {}x{}({})", id, cnt, kTier[ti][0]);
			}
			double lm = LegendaryMult(src);
			bool leg = Rng::Chance(JNum(sr, "legendary", 0.0) * lm), spec = Rng::Chance(JNum(sr, "special", 0.0) * lm);
			logger::info("dungeon loot: {} of {} (tier {}):{}{}{}", src, d.id, t, what.empty() ? " -" : what, leg ? " +LEGENDARY" : "", spec ? " +SPECIAL" : "");
			if (leg) RollLegendary(d, false);
			if (spec) RollSpecial(d);
		}
		const Def* RunDef()
		{
			std::scoped_lock l(g_lock);
			return Find(g_run.current);
		}
		// an own dungeon container of the run: the template lists' items go, the loot tier rolls come in (recipe scrolls etc. stay)
		void FillContainer(RE::TESObjectREFR* ref)
		{
			auto b = ref ? ref->GetBaseObject() : nullptr;
			if (!b) return;
			auto it = g_contKind.find(b->GetFormID());
			if (it == g_contKind.end()) return;
			auto d = RunDef();
			if (!d || (DungeonOfCell(ref->GetParentCell()) != d && ref->GetParentCell() != SecretCell())) return;
			{
				std::scoped_lock l(g_lock);
				if (!g_filled.insert(ref->GetFormID()).second) return;
			}
			int removed = 0;
			for (auto& [obj, n] : ref->GetInventoryCounts())
				if (obj && n > 0 && g_items.contains(obj)) {
					ref->RemoveItem(obj, n, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
					removed += n;
				}
			std::vector<Drop> drops;
			RollLoot(*d, it->second, drops);
			int added = 0;
			for (auto& x : drops)
				if (auto f = FormOf(x.id)) {
					ref->AddObjectToContainer(f, nullptr, x.n, nullptr);
					added += x.n;
					std::scoped_lock l(g_lock);
					g_fillAdded[ref->GetFormID()][f->GetFormID()] += x.n;
				}
			logger::info("dungeon loot: {} {:08X} filled ({} template units out, {} units in)", it->second, ref->GetFormID(), removed, added);
		}
		void FillCellContainers(RE::TESObjectREFR* center)
		{
			auto cell = center ? center->GetParentCell() : nullptr;
			if (!cell || g_contKind.empty()) return;
			std::vector<RE::TESObjectREFR*> list;
			cell->ForEachReference([&](RE::TESObjectREFR* o) {
				if (o && !o->IsDisabled() && !o->IsDeleted() && o->GetBaseObject() && g_contKind.contains(o->GetBaseObject()->GetFormID())) {
					bool done;
					{
						std::scoped_lock l(g_lock);
						done = g_filled.contains(o->GetFormID());
					}
					if (!done) list.push_back(o);
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
			for (auto o : list) FillContainer(o);
		}

		// closed economy: no vanilla food from dungeon enemies; own drops are rolled from the loot tiers (11.12. dngcontent)
		void CleanCorpse(RE::Actor* a)
		{
			if (!a) return;
			const Def* d = nullptr;
			{
				std::scoped_lock l(g_lock);
				d = Find(g_run.current);
			}
			if (!d || DungeonOfCell(a->GetParentCell()) != d) return;
			GiveXP("kill");
			int removed = 0;
			auto inv = a->GetInventoryCounts();
			for (auto& [obj, n] : inv) {
				if (n <= 0 || !obj) continue;
				bool food = obj->Is(RE::FormType::Ingredient) || (obj->Is(RE::FormType::AlchemyItem) && obj->As<RE::AlchemyItem>()->IsFood()) ||
				            (obj->Is(RE::FormType::Misc) && obj->GetFormID() != 0x0000000F);   // 11.12. closed economy: pelts, ore, gems ... (gold stays)
				if (g_items.contains(obj) || food) {   // own death-list items are replaced by the tier roll below
					a->RemoveItem(obj, n, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
					if (!g_items.contains(obj)) removed += n;
				}
			}
			auto bn = EspIndex::Lookup("EE_DngBoss_" + d->id);
			bool boss = bn && a->GetActorBase() == bn;
			std::vector<Drop> drops;
			RollLoot(*d, boss ? "bossCorpse" : "enemy", drops);
			for (auto& x : drops)
				if (auto f = FormOf(x.id)) a->AddObjectToContainer(f, nullptr, x.n, nullptr);
			if (removed) logger::info("dungeon: removed {} vanilla food item(s) from a dead enemy", removed);
		}

		// ------------------------------------------------------------------ 11.12. dngcontent: boss fights
		// Every food dungeon boss has 1-2 telegraphed moves (dungeons.json bossFights[<dungeon/block id>].moves) and a health bar
		// (the story view's boss bar, StoryUI::Boss). Game thread only (BossTick via SafeTask from a 150 ms ticker).
		double BNow()
		{
			static const auto t0 = std::chrono::steady_clock::now();
			return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		}
		struct BossTimed
		{
			double       t{ 0.0 };
			int          move{ 0 };
			RE::NiPoint3 at{};
		};
		struct BossFight
		{
			RE::ObjectRefHandle    h;
			std::string            id, name;
			int                    tier{ 1 };
			float                  maxHp{ 1.0f };
			std::vector<json>      moves;
			std::vector<double>    next;
			std::vector<bool>      done, warned;
			std::vector<BossTimed> timed;
			bool                   combat{ false }, shown{ false };
			double                 barT{ 0.0 }, noteUntil{ 0.0 };
			std::string            note, lastBar;
		};
		std::optional<BossFight> g_bf;
		float                    g_slowApplied = 0.0f;
		double                   g_slowUntil = 0.0;

		RE::TESForm* FxForm(const char* key)
		{
			auto spec = g_bossFx.value(key, std::string());
			return spec.empty() ? nullptr : Config::ParseFormSpec(spec);
		}
		void PlaceFx(const char* key, const RE::NiPoint3& at)
		{
			auto f = FxForm(key);
			auto b = f ? f->As<RE::TESBoundObject>() : nullptr;
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!b || !pc) return;
			if (auto r = pc->PlaceObjectAtMe(b, false)) r->SetPosition(at);
		}
		void ShaderOn(RE::Actor* a, const char* key, float sec)
		{
			auto f = FxForm(key);
			if (auto sh = f ? f->As<RE::TESEffectShader>() : nullptr; sh && a) a->ApplyEffectShader(sh, sec);
		}
		void HurtPlayer(float pctOfMax)
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pc || pctOfMax <= 0.0f) return;
			auto  avo = pc->AsActorValueOwner();
			float mx = avo->GetPermanentActorValue(RE::ActorValue::kHealth), cur = avo->GetActorValue(RE::ActorValue::kHealth);
			float dmg = mx * pctOfMax;
			dmg = (std::min)(dmg, (std::max)(0.0f, cur - 1.0f));   // never below 1: the rescue (3 %) takes over, no death
			if (dmg > 0.0f) DisAV::Restore(avo, RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, -dmg);
			logger::info("dungeon boss: player hit for {:.0f} ({:.0f} % of {:.0f})", dmg, pctOfMax * 100.0f, mx);
		}
		void SlowPlayer(float slow, double sec)
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pc || slow <= 0.0f) return;
			auto avo = pc->AsActorValueOwner();
			if (g_slowApplied <= 0.0f) {
				g_slowApplied = 100.0f * slow;
				DisAV::Mod(avo, RE::ActorValue::kSpeedMult, -g_slowApplied);
				DisAV::Mod(avo, RE::ActorValue::kCarryWeight, 0.01f);
				DisAV::Mod(avo, RE::ActorValue::kCarryWeight, -0.01f);
			}
			g_slowUntil = (std::max)(g_slowUntil, BNow() + sec);
		}
		void SlowRestore(bool force)
		{
			if (g_slowApplied <= 0.0f || (!force && BNow() < g_slowUntil)) return;
			if (auto pc = RE::PlayerCharacter::GetSingleton()) {
				auto avo = pc->AsActorValueOwner();
				DisAV::Mod(avo, RE::ActorValue::kSpeedMult, g_slowApplied);
				DisAV::Mod(avo, RE::ActorValue::kCarryWeight, 0.01f);
				DisAV::Mod(avo, RE::ActorValue::kCarryWeight, -0.01f);
			}
			g_slowApplied = 0.0f;
		}
		std::string FillName(std::string t, const std::string& name)
		{
			for (auto p = t.find("{name}"); p != std::string::npos; p = t.find("{name}", p + name.size())) t.replace(p, 6, name);
			return t;
		}
		// 18.12.2026 (user: "Boss-Kampfmusik wird von der normalen Skyrim-Kampfmusik ueberlagert"): the boss rooms only had the boss track as
		// cell music, which the vanilla combat music (MUSCombat, priority 2) always beats. Now EE_MUS_DungeonBoss (priority 1 in the plugin)
		// is pushed with MusicType.Add when the fight starts and removed when it ends - like the forest bosses.
		bool g_bossMusicOn = false;
		void DungeonBossMusic(bool on)
		{
			if (g_bossMusicOn == on) return;
			auto f = EspIndex::Lookup("EE_MUS_DungeonBoss");
			auto m = f ? f->As<RE::BGSMusicType>() : nullptr;
			auto vm = RE::SkyrimVM::GetSingleton();
			if (!m || !vm || !DisAV::VMImpl(vm)) { logger::warn("dungeon boss: music EE_MUS_DungeonBoss not found"); return; }
			auto policy = DisAV::VMImpl(vm)->GetObjectHandlePolicy();
			auto h = policy ? policy->GetHandleForObject(RE::BGSMusicType::FORMTYPE, m) : 0;
			if (!policy || h == policy->EmptyHandle()) return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
			auto args = RE::MakeFunctionArguments();
			DisAV::VMImpl(vm)->DispatchMethodCall(h, "MusicType"sv, on ? "Add"sv : "Remove"sv, args, cb);
			g_bossMusicOn = on;
			logger::info("dungeon boss: music {}", on ? "on" : "off");
		}
		void EndBossFight(const char* why)
		{
			DungeonBossMusic(false);
			if (g_bf) logger::info("dungeon boss: fight {} ended ({})", g_bf->id, why);
			if (g_bf && g_bf->shown) StoryUI::Boss({ { "visible", false } });
			g_bf.reset();
			g_bossActive = false;
			SlowRestore(true);
		}
		void StartBossFight(const Def& d, RE::FormID boss)
		{
			auto a = RE::TESForm::LookupByID<RE::Actor>(boss);
			if (!a) return;
			EndBossFight("new boss");
			BossFight f;
			f.h = a->CreateRefHandle();
			f.id = d.id;
			f.tier = RunTier(d);
			auto nm = a->GetDisplayFullName();
			f.name = nm && *nm ? std::string(nm) : d.name;
			for (auto& m : g_bossFights.value(d.id, json::object()).value("moves", json::array()))
				if (m.is_object()) f.moves.push_back(m);
			f.next.assign(f.moves.size(), 1e18);
			f.done.assign(f.moves.size(), false);
			f.warned.assign(f.moves.size(), false);
			if (g_loadedBoss == f.id && g_loadedDone.size() == f.done.size()) f.done = g_loadedDone;   // loaded mid fight: no second rage / call for help
			g_loadedBoss.clear();
			g_loadedDone.clear();
			g_bf = std::move(f);
			g_bossActive = true;
			logger::info("dungeon boss: fight {} started - '{}' {:08X}, {} move(s)", d.id, g_bf->name, boss, g_bf->moves.size());
		}
		void BossNote(const std::string& n, double sec)
		{
			if (!g_bf) return;
			g_bf->note = n;
			g_bf->noteUntil = BNow() + sec;
			g_bf->barT = 0.0;
		}
		// telegraph of a timed move (slam / poison / breath) or an instant hp move (summon / enrage)
		void BossMove(int i, bool forced)
		{
			if (!g_bf || i < 0 || i >= static_cast<int>(g_bf->moves.size())) return;
			auto r = g_bf->h.get();
			auto a = r ? r->As<RE::Actor>() : nullptr;
			if (!a) return;
			auto  m = g_bf->moves[i];
			auto  type = m.value("type", std::string());
			auto  now = BNow();
			if (type == "summon") {
				auto ll = EspIndex::Lookup("EE_DngLL_" + g_bf->id + "_Normal");
				int  n = m.value("count", 2), placed = 0;
				for (int k = 0; k < n; ++k) {
					auto base = ll ? ResolveLeveled(ll) : nullptr;
					auto b = base ? base->As<RE::TESBoundObject>() : nullptr;
					if (!b) continue;
					if (auto s = a->PlaceObjectAtMe(b, false)) {
						JoinDungeonFaction(s.get());
						std::scoped_lock l(g_lock);
						g_run.spawned.push_back(s->GetFormID());
						++placed;
					}
				}
				PlaceFx("dustWarn", a->GetPosition());
				Game::Notify(m.value("line", std::string("The master calls for help!")));
				BossNote("Reinforcements!", 4.0);
				logger::info("dungeon boss: {} move summon - {} add(s){}", g_bf->id, placed, forced ? " (debug)" : "");
				g_bf->done[i] = true;
				return;
			}
			if (type == "enrage") {
				auto avo = a->AsActorValueOwner();
				avo->SetActorValue(RE::ActorValue::kAttackDamageMult, avo->GetActorValue(RE::ActorValue::kAttackDamageMult) * static_cast<float>(JNum(m, "damage", 1.5)));
				DisAV::Mod(avo, RE::ActorValue::kSpeedMult, 100.0f * static_cast<float>(JNum(m, "speed", 1.25) - 1.0));
				DisAV::Mod(avo, RE::ActorValue::kCarryWeight, 0.01f);
				DisAV::Mod(avo, RE::ActorValue::kCarryWeight, -0.01f);
				ShaderOn(a, "rageShader", -1.0f);
				Game::Notify(m.value("line", std::string("The master flies into a rage!")));
				BossNote("Enraged!", 600.0);
				logger::info("dungeon boss: {} move enrage{}", g_bf->id, forced ? " (debug)" : "");
				g_bf->done[i] = true;
				return;
			}
			double wind = JNum(m, "windup", 1.5);
			auto   at = a->GetPosition();
			if (type == "slam") PlaceFx("dustWarn", at);
			if (type == "poison") ShaderOn(a, "poisonShader", static_cast<float>(wind + 0.4));
			if (type == "breath") ShaderOn(a, "frostShader", static_cast<float>(wind + 0.4));
			if (!g_bf->warned[i] || forced) Game::Notify(FillName(m.value("warn", std::string("{name} prepares an attack!")), g_bf->name));
			g_bf->warned[i] = true;
			BossNote(m.value("note", std::string("Look out!")), wind + 0.8);
			g_bf->timed.push_back({ now + wind, i, at });
			logger::info("dungeon boss: {} move {} telegraphed (windup {:.1f} s){}", g_bf->id, type, wind, forced ? " (debug)" : "");
		}
		void BossResolve(const BossTimed& t)
		{
			auto r = g_bf->h.get();
			auto a = r ? r->As<RE::Actor>() : nullptr;
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!a || !pc || a->IsDead()) return;
			auto  m = g_bf->moves[t.move];
			auto  type = m.value("type", std::string());
			float tierMult = 1.0f + static_cast<float>(JNum(g_bossFx, "damageTierMult", 0.2)) * (g_bf->tier - 1);
			auto  pp = pc->GetPosition();
			bool  hit = false;
			if (type == "slam" || type == "poison") {
				PlaceFx(type == "slam" ? "rocks" : "rocksSmall", t.at);
				PlaceFx("dust", t.at);
				RE::ShakeCamera(type == "slam" ? 0.6f : 0.3f, t.at, 0.45f);
				hit = std::hypot(pp.x - t.at.x, pp.y - t.at.y) <= static_cast<float>(JNum(m, "radius", 330.0)) && std::abs(pp.z - t.at.z) < 260.0f;
				if (hit) {
					HurtPlayer(static_cast<float>(JNum(m, "damagePct", 0.2)) * tierMult);
					if (type == "slam") {
						pc->SetGraphVariableFloat("staggerMagnitude", 0.35f * static_cast<float>(JNum(m, "push", 1.0)));
						pc->NotifyAnimationGraph("staggerStart");
					} else {
						SlowPlayer(static_cast<float>(JNum(m, "slow", 0.35)), JNum(m, "slowSec", 4.0));
						ShaderOn(pc, "playerPoison", 3.0f);
					}
				}
			} else if (type == "breath") {
				if (auto f = FxForm("frostBreath"); f && f->As<RE::SpellItem>())
					if (auto mc = a->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant))
						mc->CastSpellImmediate(f->As<RE::SpellItem>(), false, pc, 1.0f, false, 0.0f, a);
				auto  bp = a->GetPosition();
				float dx = pp.x - bp.x, dy = pp.y - bp.y, dist = std::hypot(dx, dy);
				float ang = std::atan2(dx, dy) - a->GetAngleZ();
				while (ang > 3.14159f) ang -= 6.28318f;
				while (ang < -3.14159f) ang += 6.28318f;
				hit = dist < static_cast<float>(JNum(m, "range", 900.0)) && std::abs(ang) < 0.70f && std::abs(pp.z - bp.z) < 300.0f;
				if (hit) {
					HurtPlayer(static_cast<float>(JNum(m, "damagePct", 0.10)) * tierMult);
					SlowPlayer(static_cast<float>(JNum(m, "slow", 0.3)), JNum(m, "slowSec", 3.0));
					ShaderOn(pc, "playerFrost", 2.5f);
				}
			}
			logger::info("dungeon boss: {} move {} resolved - player {}", g_bf->id, type, hit ? "HIT" : "dodged");
		}
		void BossTick()
		{
			if (!g_bf) {
				g_bossActive = false;
				return;
			}
			SlowRestore(false);
			auto r = g_bf->h.get();
			auto a = r ? r->As<RE::Actor>() : nullptr;
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!a || !pc || a->IsDeleted() || a->IsDisabled()) {
				EndBossFight("boss gone");
				return;
			}
			if (a->IsDead()) {
				if (g_bf->shown) {
					StoryUI::Boss({ { "visible", true }, { "name", g_bf->name }, { "pct", 0.0 }, { "phase", 1 }, { "phases", 1 }, { "shield", false }, { "note", "Defeated!" } });
					std::thread([]() {
						std::this_thread::sleep_for(std::chrono::milliseconds(2500));
						SafeTask("dungeon boss bar", []() { if (!g_bf) StoryUI::Boss({ { "visible", false } }); });
					}).detach();
					g_bf->shown = false;
				}
				EndBossFight("boss defeated");
				return;
			}
			if (a->GetParentCell() != pc->GetParentCell()) {
				EndBossFight("player left the boss cell");
				return;
			}
			auto  avo = a->AsActorValueOwner();
			g_bf->maxHp = (std::max)({ 1.0f, g_bf->maxHp, avo->GetPermanentActorValue(RE::ActorValue::kHealth) });
			float pct = std::clamp(avo->GetActorValue(RE::ActorValue::kHealth) / g_bf->maxHp, 0.0f, 1.0f);
			double now = BNow();
			float  dist = pc->GetPosition().GetDistance(a->GetPosition());
			bool   combat = a->IsInCombat() || pct < 0.999f;
			if (combat && !g_bf->combat) {
				g_bf->combat = true;
				for (size_t i = 0; i < g_bf->moves.size(); ++i)
					if (g_bf->moves[i].contains("every")) g_bf->next[i] = now + JNum(g_bf->moves[i], "first", 6.0);
				logger::info("dungeon boss: {} engaged (hp {:.0f})", g_bf->id, g_bf->maxHp);
				DungeonBossMusic(true);
			}
			if (g_bf->combat) {
				for (size_t i = 0; g_bf && i < g_bf->moves.size(); ++i)
					if (g_bf->moves[i].contains("hpBelow") && !g_bf->done[i] && pct <= JNum(g_bf->moves[i], "hpBelow", 0.5)) BossMove(static_cast<int>(i), false);
				bool pending = !g_bf->timed.empty();
				for (size_t i = 0; i < g_bf->moves.size() && !pending; ++i) {
					auto& m = g_bf->moves[i];
					if (!m.contains("every") || now < g_bf->next[i] || dist > 2600.0f) continue;
					BossMove(static_cast<int>(i), false);
					auto ev = m.value("every", json::array({ 10, 14 }));
					g_bf->next[i] = now + JNum(m, "windup", 1.5) + ev[0].get<double>() + Rng::Uniform() * (ev[1].get<double>() - ev[0].get<double>());
					pending = true;
				}
			}
			for (size_t k = 0; g_bf && k < g_bf->timed.size();) {
				if (now < g_bf->timed[k].t) {
					++k;
					continue;
				}
				auto t = g_bf->timed[k];
				g_bf->timed.erase(g_bf->timed.begin() + k);
				BossResolve(t);
			}
			if (!g_bf) return;
			bool show = dist < static_cast<float>(JNum(g_bossFx, "barRange", 3200.0)) && g_bf->combat;
			if (!show && !g_bf->shown) return;
			if (now - g_bf->barT < 0.15) return;
			g_bf->barT = now;
			int phases = 1, phase = 1;
			for (size_t i = 0; i < g_bf->moves.size(); ++i)
				if (g_bf->moves[i].contains("hpBelow")) {
					++phases;
					if (g_bf->done[i]) ++phase;
				}
			json bar{ { "visible", show }, { "name", g_bf->name }, { "pct", std::round(pct * 1000.0) / 10.0 }, { "phase", phase }, { "phases", phases }, { "shield", false } };
			if (now < g_bf->noteUntil && !g_bf->note.empty()) bar["note"] = g_bf->note;
			auto sj = bar.dump();
			if (sj == g_bf->lastBar) return;
			g_bf->lastBar = sj;
			g_bf->shown = show;
			StoryUI::Boss(bar);
		}

		// ------------------------------------------------------------------ event sinks
		class LootSink : public RE::BSTEventSink<RE::TESContainerChangedEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESContainerChangedEvent* e, RE::BSTEventSource<RE::TESContainerChangedEvent>*) override
			{
				if (!e || e->newContainer != 0x14 || e->itemCount <= 0) return RE::BSEventNotifyControl::kContinue;
				bool inRun;
				{
					std::scoped_lock l(g_lock);
					inRun = !g_run.current.empty();
				}
				auto base = e->baseObj;
				if (auto c = EspIndex::Lookup("EE_HeartlightCrystal"); c && c->GetFormID() == base) {
					if (inRun) SafeTask("dungeon crystal", []() { OnCrystalPicked(); });
					return RE::BSEventNotifyControl::kContinue;
				}
				if (auto k = EspIndex::Lookup("EE_WillasKey"); k && k->GetFormID() == base) {
					SafeTask("dungeon key", []() { OnKeyPicked(); });
					return RE::BSEventNotifyControl::kContinue;
				}
				if (inRun) {
					auto cnt = e->itemCount;
					auto from = e->oldContainer;
					SafeTask("dungeon loot", [base, cnt, from]() { BookPickup(base, cnt, from); });
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_lootSink;

		class CellSink : public RE::BSTEventSink<RE::BGSActorCellEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::BGSActorCellEvent* e, RE::BSTEventSource<RE::BGSActorCellEvent>*) override
			{
				if (e && e->flags.get() == RE::BGSActorCellEvent::CellFlag::kEnter) {
					auto id = e->cellID;
					SafeTask("dungeon cell", [id]() { OnPlayerCell(RE::TESForm::LookupByID<RE::TESObjectCELL>(id)); });
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_cellSink;

		class DeathSink : public RE::BSTEventSink<RE::TESDeathEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESDeathEvent* e, RE::BSTEventSource<RE::TESDeathEvent>*) override
			{
				if (e && e->dead && e->actorDying) {
					auto h = e->actorDying->GetHandle();
					SafeTask("dungeon corpse", [h]() {
						auto r = h.get();
						if (r) CleanCorpse(r->As<RE::Actor>());
					});
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_deathSink;

		// the essential player goes into bleedout instead of dying -> escape at once
		class BleedSink : public RE::BSTEventSink<RE::TESEnterBleedoutEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESEnterBleedoutEvent* e, RE::BSTEventSource<RE::TESEnterBleedoutEvent>*) override
			{
				if (e && e->actor && e->actor->IsPlayerRef()) {
					bool run;
					{
						std::scoped_lock l(g_lock);
						run = !g_run.current.empty();
					}
					if (run) SafeTask("dungeon escape", []() { Escape(); });
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_bleedSink;

		// heartlight pedestals (ACTI EE_HeartPedestal, no script): activation by the player places a crystal
		class ActivateSink : public RE::BSTEventSink<RE::TESActivateEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESActivateEvent* e, RE::BSTEventSource<RE::TESActivateEvent>*) override
			{
				if (!e || !e->objectActivated || !e->actionRef || !e->actionRef->IsPlayerRef()) return RE::BSEventNotifyControl::kContinue;
				auto ped = EspIndex::Lookup("EE_HeartPedestal");
				auto obj = e->objectActivated.get();
				if (auto b = obj ? obj->GetBaseObject() : nullptr; b && b->Is(RE::FormType::Door) && g_exitBases.contains(b->GetFormID())) {
					auto h = obj->CreateRefHandle();
					SafeTask("dungeon route exit", [h]() {
						if (auto r = h.get()) RouteExit(r.get());
					});
					return RE::BSEventNotifyControl::kContinue;
				}
				if (auto b = obj ? obj->GetBaseObject() : nullptr; b && g_contKind.contains(b->GetFormID())) {   // 11.12. dngcontent
					if (std::this_thread::get_id() == g_mainThread) FillContainer(obj);
					else {
						auto h = obj->CreateRefHandle();
						SafeTask("dungeon chest", [h]() { if (auto r = h.get()) FillContainer(r.get()); });
					}
					return RE::BSEventNotifyControl::kContinue;
				}
				if (auto st = EspIndex::Lookup("EE_DngReturnStone"); st && obj && obj->GetBaseObject() == st) {
					auto h = obj->CreateRefHandle();
					SafeTask("dungeon return stone", [h]() {
						if (auto r = h.get()) UseStone(r.get());
					});
					return RE::BSEventNotifyControl::kContinue;
				}
				if (ped && obj && obj->GetBaseObject() == ped) {
					auto h = obj->CreateRefHandle();
					SafeTask("dungeon pedestal", [h]() {
						auto r = h.get();
						if (int k = r ? PedestalIndex(r.get()) : 0; k > 0) PedestalActivated(k);
					});
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_actSink;
		bool g_sinks = false;

		// ------------------------------------------------------------------ Papyrus (script DIS_Dungeon)
		using Tag = RE::StaticFunctionTag;
		void BossKilled(Tag*, RE::Actor* boss)
		{
			std::string name;
			const Def*  def = nullptr;
			{
				std::scoped_lock l(g_lock);
				if (g_run.current.empty() || g_run.bossDown) return;
				g_run.bossDown = true;
				def = Find(g_run.current);
				if (def) name = def->name;
			}
			Game::Notify(std::format("The master of {} is defeated - the gourmet hoard is yours.", name));
			if (def) DropCrystal(*def, boss);
			GiveXP("bossKill");
			// 11.12. dngcontent: the Expedition perks "legendaryChance" now multiply the legendary / special rolls (LegendaryMult)
		}
		RE::BGSMusicType* BossMusic(Tag*)
		{
			auto f = EspIndex::Lookup("EE_MUS_DungeonBoss");
			return f ? f->As<RE::BGSMusicType>() : nullptr;
		}
		// called by DIS_DungeonFx.Leave (lesser power or escape) while the screen is black
		void DoLeave(Tag*, bool escape)
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			auto hub = Ref("EE_DngHubMarker");
			bool run;
			{
				std::scoped_lock l(g_lock);
				run = !g_run.current.empty();
			}
			if (!pc || !hub || !run) {
				g_escaping = false;
				if (pc && escape) {   // nothing to leave (run already over): still make sure the player is not left dying
					DisAV::Restore(pc->AsActorValueOwner(), RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, 100000.0f);
					pc->NotifyAnimationGraph("BleedoutStop");
				}
				return;
			}
			std::string loss;
			if (escape) {
				loss = ApplyEscapeLoss();
				auto av = pc->AsActorValueOwner();
				DisAV::Restore(av, RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, 100000.0f);
				DisAV::Restore(av, RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kStamina, 100000.0f);
				pc->NotifyAnimationGraph("BleedoutStop");
			}
			if (!escape) {
				if (!g_leaveMsg.empty()) {
					Game::Notify(g_leaveMsg);
					g_leaveMsg.clear();
					pc->MoveTo(hub);
					g_escaping = false;
					return;
				}
				if (int n = PoolUnits(); n > 0) {
					std::scoped_lock l(g_lock);
					g_run.raidLoot.clear();
					loss = std::format(" Your run loot ({} item(s)) stays behind.", n);
				}
			}
			if (escape) {   // enemies of the section and their aggression stay behind (deleted with the run), no combat follows
				pc->StopCombat();
				if (auto pl = RE::ProcessLists::GetSingleton()) pl->StopCombatAndAlarmOnActor(pc, false);
			}
			pc->MoveTo(hub);
			g_escaping = false;
			Game::Notify(escape ? "You collapsed - and woke up at the cellar door. Nothing in your bags or storage is lost." + loss :
								  "You step back out into the garden." + loss);
		}
		bool EnterDungeon(Tag*, RE::BSFixedString id)
		{
			std::string want(id.c_str());
			if (want.empty()) {
				std::scoped_lock l(g_lock);
				want = g_run.next;
			}
			if (auto nd = Find(want); nd && nd->cell.empty() && !nd->route.empty()) {   // a route: roll it, go to its first block
				RollRoute(want);
				std::scoped_lock l(g_lock);
				if (g_run.nextRoute.empty()) return false;
				want = g_run.nextRoute[0];
			}
			auto entry = Ref("EE_DngEntry_" + want);
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!entry || !pc) return false;
			pc->MoveTo(entry);
			return true;
		}
		// test: "route_bandit: [b1 b2 ...] idx 1 fork 0 -> alt bonus 0 | current ... section ... cleared ..."
		RE::BSFixedString GetRouteStatus(Tag*)
		{
			std::scoped_lock l(g_lock);
			std::string s = g_run.routeId + ": [";
			for (auto& b : g_run.route) s += b + " ";
			s += std::format("] idx {} fork {} -> {} bonus {} | current {} section {}/{} cleared {:x} | next {} [", g_run.routeIdx, g_run.forkAt, g_run.forkAlt,
				g_run.bonus, g_run.current, g_run.section, g_run.lastSection, g_run.cleared, g_run.next);
			for (auto& b : g_run.nextRoute) s += b + " ";
			return (s + "]").c_str();
		}
		RE::BSFixedString GetNextDungeon(Tag*)
		{
			std::scoped_lock l(g_lock);
			return g_run.next.c_str();
		}
		void Reroll(Tag*) { RollAndApply(); }
		// test helper: FormIDs (hex, comma separated) of our living enemies of the active section
		RE::BSFixedString GetSpawnedList(Tag*)
		{
			std::string s;
			std::scoped_lock l(g_lock);
			for (auto fid : g_run.spawned) {
				auto a = RE::TESForm::LookupByID<RE::Actor>(fid);
				if (a && !a->IsDead() && !a->IsDisabled() && !a->IsDeleted()) s += (s.empty() ? "" : ",") + std::format("{:08X}", fid);
			}
			return s.c_str();
		}
		std::int32_t GetClears(Tag*, RE::BSFixedString id)
		{
			std::scoped_lock l(g_lock);
			return g_run.clears[std::string(id.c_str())];
		}
		// test natives (dungeon block 11.12.): what = "keyquest" | "key" | "crystals" (n = how many, first n crystal dungeons) |
		// "pedestals" | "place" (n = pedestal 1..4, as if activated) | "rescue"
		void DebugSet(Tag*, RE::BSFixedString what, std::int32_t n)
		{
			std::string w = Lower(std::string(what.c_str()));   // BSFixedString keeps the casing of the global string pool
			if (w == "keyquest") StartKeyQuest("debug");
			else if (w == "key") {
				auto k = EspIndex::Lookup("EE_WillasKey");
				if (auto b = k ? k->As<RE::TESBoundObject>() : nullptr)
					if (auto pc = RE::PlayerCharacter::GetSingleton()) pc->AddObjectToContainer(b, nullptr, 1, nullptr);   // -> OnKeyPicked
			} else if (w == "crystals") {
				std::vector<const Def*> cd;
				for (auto& d : g_defs)
					if (d.crystal > 0) cd.push_back(&d);
				std::ranges::sort(cd, {}, &Def::crystal);
				for (int i = 0; i < n && i < static_cast<int>(cd.size()); ++i) CrystalGot(*cd[i], true);
			} else if (w == "clears") {   // 13.12. test menu: number of finished runs (opens dungeons that need n clears)
				std::scoped_lock l(g_lock);
				g_run.total = (std::max)(0, static_cast<int>(n));
			} else if (w == "pedestals") ShowPedestals("debug");
			else if (w == "place" && n >= 1 && n <= 4) PedestalActivated(n);
			else if (w == "rescue") Escape();
			// 11.12. dngcontent: "legendary" (n rolls, ingredient + seeds) | "special" (n) | "fillchests" | "bossmove" (n = move index)
			// | "bosshp" (n = health percent of the boss)
			else if (w == "secret") {
				g_secretKind = n;
				SecretForce();
			}
			else if (w == "secretshimmer") g_secretShow = n != 0;
			else if (w == "secretrolls") {   // test: how often would n runs hold a hidden room?
				int hit = 0;
				for (int k = 0; k < n; ++k) hit += Rng::Chance(SecretChance()) ? 1 : 0;
				logger::info("secret: test {} of {} rolls at chance {:.2f}", hit, static_cast<int>(n), SecretChance());
			} else if (w == "secretlearn") {   // test: 1 = Whispering Walls, 2 = Hidden Paths, through the real rules
				std::string msg, line;
				bool        ok = Skills::Learn(n == 2 ? "hidden_paths" : "whispering_walls", msg, line);
				logger::info("secret: learn {} -> {} ({}) line {}", static_cast<int>(n), ok, msg, line);
			}
			else if (w == "legendary" || w == "special") {
				if (auto d = RunDef())
					for (int k = 0; k < (std::max)(1, static_cast<int>(n)); ++k) {
						if (w == "legendary") RollLegendary(*d, true);
						else RollSpecial(*d);
					}
			} else if (w == "fillchests") FillCellContainers(RE::PlayerCharacter::GetSingleton());
			else if (w == "bossmove") BossMove(n, true);
			else if (w == "bosshp" && g_bf) {
				if (auto r = g_bf->h.get(); r && r->As<RE::Actor>()) {
					auto  avo = r->As<RE::Actor>()->AsActorValueOwner();
					float mx = (std::max)(g_bf->maxHp, avo->GetPermanentActorValue(RE::ActorValue::kHealth));
					float want = mx * static_cast<float>(std::clamp(static_cast<int>(n), 1, 100)) / 100.0f, cur = avo->GetActorValue(RE::ActorValue::kHealth);
					if (cur > want) DisAV::Restore(avo, RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, want - cur);
				}
			}
		}
		std::int32_t RunLootCount(Tag*) { return PoolUnits(); }
		RE::BGSMessage* LeaveConfirmMessage(Tag*)
		{
			auto f = EspIndex::Lookup("EE_DngLeaveConfirm");
			return f ? f->As<RE::BGSMessage>() : nullptr;
		}
		RE::BSFixedString GetQuestStatus(Tag*)
		{
			std::scoped_lock l(g_lock);
			std::string found;
			for (auto& c : g_run.crystalsFound) found += (found.empty() ? "" : ",") + c;
			return std::format("keyQuest {} keyFound {} doorSpoken {} | crystals {} [{}] pending {} | pedestals shown {} placed {:x} | visited {}",
				g_run.keyQuest, g_run.keyFound, g_run.doorSpoken, g_run.crystalsFound.size(), found, g_run.crystalPending,
				g_run.pedestalsShown, g_run.placed, g_run.visited.size()).c_str();
		}
		RE::BSFixedString GetStatus(Tag*)
		{
			std::string s;
			int alive = AliveSpawned();
			std::scoped_lock l(g_lock);
			for (auto& d : g_defs)
				s += std::format("{}: tier {}, weight {}, {}, clears {}\n", d.id, d.tier, d.weight, Unlocked(d) ? "unlocked" : "locked", g_run.clears[d.id]);
			s += std::format("next: {} | current: {} | section {}/{} cleared mask {:x} | enemies alive {} | boss down: {} | total clears: {}\nExpedition level {} | perks:",
				g_run.next, g_run.current, g_run.section, g_run.lastSection, g_run.cleared, alive, g_run.bossDown, g_run.total, DelvingLevel());
			for (auto& p : g_perks)
				if (p.level <= DelvingLevel()) s += " " + p.name;
			return s.c_str();
		}
	}

	void OnDataLoaded()
	{
		g_defs.clear();
		g_drops.clear();
		std::ifstream f("Data/SKSE/Plugins/Delicious/data/dungeons.json");
		if (!f) {
			logger::warn("dungeon: data/dungeons.json missing - food dungeons disabled");
			return;
		}
		json j = json::parse(f, nullptr, false);
		if (j.is_discarded()) {
			logger::error("dungeon: dungeons.json is not valid JSON");
			return;
		}
		Addons::Overlay(j, "data/dungeons.json");
		for (auto& e : j.value("items", json::array())) {
			Def d;
			d.id = e.value("id", "");
			d.name = e.value("name", d.id);
			d.cell = e.value("cell", "");
			d.theme = e.value("enemyTheme", "");
			d.tier = e.value("tier", 1);
			d.weight = JNum(e, "weight", 1.0);
			d.rare = e.value("rare", false);
			d.req = e.value("unlockReq", json::object());
			d.firstRep = JNum(e, "firstClearReputation", 0.0);
			d.crystal = e.value("crystal", 0);
			d.lootTheme = e.value("lootTheme", "");
			for (auto& x : e.value("lumiFirst", json::array()))
				if (x.is_string()) d.lumiFirst.push_back(x.get<std::string>());
			if (!d.id.empty() && !d.cell.empty()) g_defs.push_back(std::move(d));
		}
		// phase 2: routes (pseudo dungeons, rolled at the entrance) + their building blocks
		g_routes.clear();
		for (auto& [theme, r] : j.value("routes", json::object()).items()) {
			Def d;
			d.id = r.value("id", "route_" + theme);
			d.name = r.value("name", d.id);
			d.route = theme;
			d.theme = r.value("enemyTheme", "");
			d.lootTheme = r.value("lootTheme", theme);
			d.tier = r.value("tier", 1);
			d.weight = JNum(r, "weight", 1.0);
			d.req = r.value("unlockReq", json::object());
			d.firstRep = JNum(r, "firstClearReputation", 0.0);
			RouteDef rd;
			for (auto& b : r.value("blocks", json::array())) rd.blocks.push_back(b.get<std::string>());
			for (auto& b : r.value("bossRooms", json::array())) rd.bosses.push_back(b.get<std::string>());
			auto len = r.value("length", json::array({ 3, 5 }));
			rd.lmin = len[0].get<int>(); rd.lmax = len[1].get<int>();
			rd.fork = JNum(r, "forkChance", 0.5);
			if (!rd.blocks.empty() && !rd.bosses.empty()) {
				g_routes[theme] = rd;
				g_defs.push_back(std::move(d));
			}
		}
		for (auto& b : j.value("routeBlocks", json::array())) {
			Def d;
			d.id = b.value("id", "");
			d.name = b.value("name", d.id);
			d.cell = b.value("cell", "");
			d.theme = b.value("enemyTheme", "");
			d.tier = b.value("tier", 1);
			d.block = true;
			d.bossRoom = b.value("boss", false);
			d.route = b.value("theme", "");
			d.lootTheme = b.value("lootTheme", d.route);
			if (!d.id.empty() && !d.cell.empty()) g_defs.push_back(std::move(d));
		}
		IndexStones();
		g_exitBases.clear();
		if (auto f = EspIndex::Lookup("EE_DngSecretExit")) g_exitBases.insert(f->GetFormID());
		g_secretRules = j.value("secretRules", json::object());
		for (auto& [theme, r] : g_routes)
			for (auto pre : { "EE_RtExit_", "EE_RtExitHard_", "EE_RtExitHome_" })
				if (auto f = EspIndex::Lookup(pre + theme)) g_exitBases.insert(f->GetFormID());
		for (auto& [theme, list] : j.value("enemyDrops", json::object()).items())
			for (auto& x : list)
				if (x.is_array() && x.size() == 2) g_drops[theme].emplace_back(x[0].get<std::string>(), x[1].get<int>());
		g_rules = j.value("runRules", json::object());
		g_perks.clear();
		for (auto& p : j.value("delvingPerks", json::array()))
			if (p.is_object()) g_perks.push_back({ p.value("level", 1), p.value("name", std::string("?")), p.value("effects", json::object()) });
		g_xp = j.value("delvingXp", json::object());
		g_stars = j.value("starRules", json::object());
		g_items.clear();
		int  noRot = 0, marked = 0;
		auto kwForm = EspIndex::Lookup("EE_DeliciousItem");
		auto ownKw = kwForm ? kwForm->As<RE::BGSKeyword>() : nullptr;
		if (auto cat = Data::Get())
			for (auto& e : cat->espItems) {
				auto fo = EspIndex::Lookup(e.editorId);
				auto b = fo ? fo->As<RE::TESBoundObject>() : nullptr;
				if (!b) continue;
				g_items.emplace(b, e.id);
				// 12.12.: these records are only carriers until the pickup is booked into the own stock. Needs mods (Last Seed, ...) rot
				// every food with these vanilla keywords inside chests - our loot turned into "Perished Food". So they drop the keywords.
				// EE_DeliciousItem marks everything of ours for other mods (user idea).
				if (auto kf = b->As<RE::BGSKeywordForm>(); kf && ownKw && !kf->HasKeyword(ownKw) && kf->AddKeyword(ownKw)) ++marked;
				if (auto kf = b->As<RE::BGSKeywordForm>())
					for (RE::FormID k : { 0x0008CDEA, 0x000A0E56 })   // VendorItemFood, VendorItemFoodRaw
						if (auto kw = RE::TESForm::LookupByID<RE::BGSKeyword>(k); kw && kf->HasKeyword(kw)) {
							kf->RemoveKeyword(kw);
							++noRot;
						}
			}
		logger::info("dungeon: {} food keyword(s) taken off the own records, {} marked with EE_DeliciousItem", noRot, marked);
		// 11.12. dngcontent: loot tiers, boss fights, own containers, data id -> record
		g_lootThemes = j.value("lootThemes", json::object());
		g_lootRules = j.value("lootRules", json::object());
		g_bossFights = j.value("bossFights", json::object());
		g_bossFx = j.value("bossFx", json::object());
		g_mainThread = std::this_thread::get_id();
		g_formOf.clear();
		if (auto cat = Data::Get())
			for (auto& e : cat->espItems) {
				auto fo = EspIndex::Lookup(e.editorId);
				auto b = fo ? fo->As<RE::TESBoundObject>() : nullptr;
				if (!b) continue;
				bool dng = e.editorId.starts_with("EE_dng_");
				if (!g_formOf.contains(e.id) || dng) g_formOf[e.id] = b;
			}
		g_contKind.clear();
		if (auto f = EspIndex::Lookup("EE_DngSecretChest")) g_contKind[f->GetFormID()] = "secret";
		for (auto& d : g_defs) {
			if (d.cell.empty()) continue;
			for (auto [pre, kind] : { std::pair{ "EE_DngChest_", "chest" }, std::pair{ "EE_DngSack_", "chest" }, std::pair{ "EE_DngBossChest_", "boss" } })
				if (auto f = EspIndex::Lookup(std::string(pre) + d.id)) g_contKind[f->GetFormID()] = kind;
		}
		int found = 0;
		for (auto& d : g_defs) found += EspIndex::Lookup(d.cell) != nullptr;
		logger::info("dungeon: {} loot themes, {} boss fights, {} own containers, {} loot records", g_lootThemes.size(), g_bossFights.size(), g_contKind.size(), g_formOf.size());
		logger::info("dungeon: {} dungeons ({} cells found), {} perks, {} own items booked with stars on pickup", g_defs.size(), found, g_perks.size(), g_items.size());
	}

	void OnGameLoaded()
	{
		if (!g_sinks) {
			if (auto pc = RE::PlayerCharacter::GetSingleton()) pc->AsBGSActorCellEventSource()->AddEventSink(&g_cellSink);
			if (auto src = RE::ScriptEventSourceHolder::GetSingleton()) {
				src->AddEventSink<RE::TESDeathEvent>(&g_deathSink);
				src->AddEventSink<RE::TESContainerChangedEvent>(&g_lootSink);
				src->AddEventSink<RE::TESEnterBleedoutEvent>(&g_bleedSink);
				src->AddEventSink<RE::TESActivateEvent>(&g_actSink);
			}
			g_sinks = true;
		}
		StartTicker();
		g_escaping = false;
		Roll();
		SafeTask("dungeon load", []() {
			if (g_bf) {   // the fight of the session before: its actor is gone, nothing to give back (Revert cleared the slow)
				StoryUI::Boss({ { "visible", false } });
				g_bf.reset();
				g_bossActive = false;
			}
			if (float slow = g_slowPending.exchange(0.0f); slow > 0.0f)
				if (auto p = RE::PlayerCharacter::GetSingleton()) {
					auto  avo = p->AsActorValueOwner();
					float now = avo->GetActorValue(RE::ActorValue::kSpeedMult);
					bool  kept = now < g_speedAtSave + slow * 0.5f;   // only if the save really kept the slowed value
					if (kept) DisAV::Mod(avo, RE::ActorValue::kSpeedMult, slow);
					logger::info("dungeon: saved during a boss slow (-{:.0f}), speed now {:.0f}, at save {:.0f} - {}", slow, now, g_speedAtSave, kept ? "given back" : "nothing to do");
				}
			SyncFlags();
			{
				bool quest, key;
				{
					std::scoped_lock l(g_lock);
					quest = g_run.keyQuest; key = g_run.keyFound;
				}
				if (auto k = Ref("EE_WillasKeyRef"); k) {
					bool want = quest && !key;
					if (want && k->IsDisabled()) k->Enable(false);
					else if (!want && !k->IsDisabled() && key) k->Disable();
				}
				if (auto g = Ref("EE_WillasKeyGlow"); g) {
					bool want = quest && !key;
					if (want && g->IsDisabled()) g->Enable(false);
					else if (!want && !g->IsDisabled()) g->Disable();
				}
			}
			ApplyPedestals();
			ApplyHatch();
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pc) return;
			std::string cur;
			int sec, last;
			std::uint32_t cleared;
			{
				std::scoped_lock l(g_lock);
				cur = g_run.current; sec = g_run.section; last = g_run.lastSection; cleared = g_run.cleared;
			}
			auto d = Find(cur);
			if (d && DungeonOfCell(pc->GetParentCell()) == d) {  // loaded inside a run: consistent state
				SetGates(d->id, last, cleared);
				SetProtection(true);
				if (d->block) ApplyExits(*d);
				bool missing = true;
				{
					std::scoped_lock l(g_lock);
					for (auto fid : g_run.spawned)
						if (RE::TESForm::LookupByID<RE::Actor>(fid)) missing = false;
				}
				if (sec >= 0 && !(cleared & (1u << sec)) && missing) SpawnSection(*d, sec);
				else if (sec == last && !missing) {   // 11.12. dngcontent: the boss fight (moves, bar) continues after a load
					std::vector<RE::FormID> sp;
					{
						std::scoped_lock l(g_lock);
						sp = g_run.spawned;
					}
					auto bn = EspIndex::Lookup("EE_DngBoss_" + d->id);
					for (auto fid : sp)
						if (auto a = RE::TESForm::LookupByID<RE::Actor>(fid); a && bn && a->GetActorBase() == bn && !a->IsDead()) StartBossFight(*d, fid);
				}
				if (sec < 0) {
					std::scoped_lock l(g_lock);
					g_run.startPending = true;
					g_run.startAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
				}
				logger::info("dungeon: loaded inside {} (section {}, cleared {:x})", d->id, sec, cleared);
			} else {
				SetProtection(false);
				OnPlayerCell(pc->GetParentCell());
			}
		});
	}

	bool RegisterPapyrus(RE::BSScript::IVirtualMachine* vm)
	{
		constexpr auto C = "DIS_Dungeon"sv;
		if (TestMenu::NativeAllowed("BossKilled")) vm->RegisterFunction("BossKilled"sv, C, BossKilled);
		if (TestMenu::NativeAllowed("BossMusic")) vm->RegisterFunction("BossMusic"sv, C, BossMusic);
		if (TestMenu::NativeAllowed("DoLeave")) vm->RegisterFunction("DoLeave"sv, C, DoLeave);
		if (TestMenu::NativeAllowed("EnterDungeon")) vm->RegisterFunction("EnterDungeon"sv, C, EnterDungeon);
		if (TestMenu::NativeAllowed("GetNextDungeon")) vm->RegisterFunction("GetNextDungeon"sv, C, GetNextDungeon);
		if (TestMenu::NativeAllowed("Reroll")) vm->RegisterFunction("Reroll"sv, C, Reroll);
		if (TestMenu::NativeAllowed("GetSpawnedList")) vm->RegisterFunction("GetSpawnedList"sv, C, GetSpawnedList);
		if (TestMenu::NativeAllowed("GetClears")) vm->RegisterFunction("GetClears"sv, C, GetClears);
		if (TestMenu::NativeAllowed("GetStatus")) vm->RegisterFunction("GetStatus"sv, C, GetStatus);
		if (TestMenu::NativeAllowed("DebugSet")) vm->RegisterFunction("DebugSet"sv, C, DebugSet);
		if (TestMenu::NativeAllowed("GetQuestStatus")) vm->RegisterFunction("GetQuestStatus"sv, C, GetQuestStatus);
		if (TestMenu::NativeAllowed("GetRouteStatus")) vm->RegisterFunction("GetRouteStatus"sv, C, GetRouteStatus);
		if (TestMenu::NativeAllowed("RunLootCount")) vm->RegisterFunction("RunLootCount"sv, C, RunLootCount);
		if (TestMenu::NativeAllowed("LeaveConfirmMessage")) vm->RegisterFunction("LeaveConfirmMessage"sv, C, LeaveConfirmMessage);
		return true;
	}

	void Save(SKSE::SerializationInterface* s)
	{
		json j;
		{
			std::scoped_lock l(g_lock);
			json loot = json::array();
			for (auto& [id, star, n] : g_run.raidLoot) loot.push_back({ id, star, n });
			j = { { "clears", g_run.clears }, { "firstDone", g_run.firstDone }, { "next", g_run.next }, { "current", g_run.current },
				{ "bossDown", g_run.bossDown }, { "total", g_run.total }, { "section", g_run.section }, { "lastSection", g_run.lastSection },
				{ "cleared", g_run.cleared }, { "spawned", g_run.spawned }, { "raidLoot", loot }, { "essential", g_run.essential },
				{ "keyQuest", g_run.keyQuest }, { "keyFound", g_run.keyFound }, { "doorSpoken", g_run.doorSpoken }, { "pedestalsShown", g_run.pedestalsShown },
				{ "pedNearSaid", g_run.pedNearSaid }, { "crystalsFound", g_run.crystalsFound }, { "placed", g_run.placed }, { "visited", g_run.visited },
				{ "crystalPending", g_run.crystalPending }, { "crystalRef", g_run.crystalRef },
				{ "routeId", g_run.routeId }, { "route", g_run.route }, { "routeIdx", g_run.routeIdx }, { "forkAt", g_run.forkAt }, { "forkAlt", g_run.forkAlt },
				{ "bonus", g_run.bonus }, { "nextRoute", g_run.nextRoute }, { "nextForkAt", g_run.nextForkAt }, { "nextForkAlt", g_run.nextForkAlt } };
			json added = json::array();
			for (auto& [ref, items] : g_fillAdded)
				for (auto& [item, left] : items) added.push_back({ ref, item, left });
			j["filled"] = g_filled;
			j["secret"] = { { "at", g_run.secret.at }, { "block", g_run.secret.block }, { "tried", g_run.secret.tried }, { "local", g_run.secret.local },
				{ "inside", g_run.secret.inside }, { "entered", g_run.secret.entered }, { "back", { g_run.secret.back.x, g_run.secret.back.y, g_run.secret.back.z } } };
			j["fillAdded"] = added;
			j["noseDone"] = g_noseDone;
		}
		if (g_bf) {
			json done = json::array();
			for (std::size_t i = 0; i < g_bf->done.size(); ++i) done.push_back(static_cast<bool>(g_bf->done[i]));
			j["bossFight"] = { { "id", g_bf->id }, { "done", done } };
		}
		if (float slow = g_slowApplied + Bosses::SlowApplied(); slow > 0.0f)
			if (auto pc = RE::PlayerCharacter::GetSingleton())
				j["slow"] = { { "applied", slow }, { "speed", pc->AsActorValueOwner()->GetActorValue(RE::ActorValue::kSpeedMult) } };
		auto          str = j.dump();
		std::uint32_t n = static_cast<std::uint32_t>(str.size());
		if (s->OpenRecord(kRecord, kVersion)) {
			s->WriteRecordData(n);
			s->WriteRecordData(str.data(), n);
		}
	}

	void Load(SKSE::SerializationInterface* s, std::uint32_t version, std::uint32_t length)
	{
		// 12.12. code review: lengths are checked and everything is decoded into a temporary run - a broken record is skipped, never thrown
		if (version != kVersion) {
			logger::error("co-save: unknown dungeon version {} - skipped", version);
			return;
		}
		std::uint32_t n = 0;
		if (length < sizeof(n) || s->ReadRecordData(n) != sizeof(n) || n > length - sizeof(n) || n > (16u << 20)) {
			logger::error("co-save: broken dungeon record");
			return;
		}
		std::string str(n, '\0');
		if (n && s->ReadRecordData(str.data(), n) != n) {
			logger::error("co-save: truncated dungeon record");
			return;
		}
		json j = json::parse(str, nullptr, false);
		if (!j.is_object()) return;
		try {
			Run run;
			for (auto& [k, v] : j.value("clears", json::object()).items())
				if (v.is_number()) run.clears[k] = v.get<int>();
			for (auto& x : j.value("firstDone", json::array()))
				if (x.is_string()) run.firstDone.insert(x.get<std::string>());
			run.next = j.value("next", "");
			run.current = j.value("current", "");
			run.bossDown = j.value("bossDown", false);
			run.total = j.value("total", 0);
			run.section = j.value("section", -1);
			run.lastSection = j.value("lastSection", 0);
			run.cleared = j.value("cleared", 0u);
			run.essential = j.value("essential", false);
			for (auto& x : j.value("spawned", json::array())) {
				if (!x.is_number()) continue;
				RE::FormID fid = x.get<RE::FormID>(), now = 0;
				if (s->ResolveFormID(fid, now)) run.spawned.push_back(now);
			}
			for (auto& x : j.value("raidLoot", json::array()))
				if (x.is_array() && x.size() == 3 && x[0].is_string() && x[1].is_number() && x[2].is_number()) run.raidLoot.emplace_back(x[0].get<std::string>(), x[1].get<int>(), x[2].get<int>());
			run.keyQuest = j.value("keyQuest", false);
			run.keyFound = j.value("keyFound", false);
			run.doorSpoken = j.value("doorSpoken", false);
			run.pedestalsShown = j.value("pedestalsShown", false);
			run.pedNearSaid = j.value("pedNearSaid", false);
			run.placed = j.value("placed", 0u);
			run.crystalPending = j.value("crystalPending", false);
			for (auto& x : j.value("crystalsFound", json::array()))
				if (x.is_string()) run.crystalsFound.insert(x.get<std::string>());
			for (auto& x : j.value("visited", json::array()))
				if (x.is_string()) run.visited.insert(x.get<std::string>());
			if (RE::FormID cr = j.value("crystalRef", 0u), now = 0; cr && s->ResolveFormID(cr, now)) run.crystalRef = now;
			run.routeId = j.value("routeId", "");
			for (auto& x : j.value("route", json::array()))
				if (x.is_string()) run.route.push_back(x.get<std::string>());
			for (auto& x : j.value("nextRoute", json::array()))
				if (x.is_string()) run.nextRoute.push_back(x.get<std::string>());
			run.routeIdx = j.value("routeIdx", 0);
			run.forkAt = j.value("forkAt", -1);
			run.forkAlt = j.value("forkAlt", "");
			run.bonus = j.value("bonus", 0);
			run.nextForkAt = j.value("nextForkAt", -1);
			run.nextForkAlt = j.value("nextForkAlt", "");
			auto resolve = [s](const json& x) {
				RE::FormID now = 0;
				return x.is_number() && s->ResolveFormID(x.get<RE::FormID>(), now) ? now : RE::FormID{ 0 };
			};
			std::set<RE::FormID> filled, nose;
			std::map<RE::FormID, std::map<RE::FormID, int>> added;
			for (auto& x : j.value("filled", json::array()))
				if (auto f = resolve(x)) filled.insert(f);
			for (auto& x : j.value("noseDone", json::array()))
				if (auto f = resolve(x)) nose.insert(f);
			for (auto& x : j.value("fillAdded", json::array()))
				if (x.is_array() && x.size() == 3 && x[2].is_number()) {
					auto ref = resolve(x[0]), item = resolve(x[1]);
					if (ref && item) added[ref][item] = x[2].get<int>();
				}
			if (auto sc = j.value("secret", json::object()); !sc.empty()) {
				run.secret.at = sc.value("at", -1);
				run.secret.block = sc.value("block", std::string());
				run.secret.tried = sc.value("tried", std::string());
				run.secret.local = sc.value("local", 0u);
				run.secret.inside = sc.value("inside", false);
				run.secret.entered = sc.value("entered", false);
				if (auto b = sc.value("back", json::array()); b.size() == 3 && b[0].is_number() && b[1].is_number() && b[2].is_number())
					run.secret.back = { b[0].get<float>(), b[1].get<float>(), b[2].get<float>() };
			}
			auto              fight = j.value("bossFight", json::object());
			std::string       boss = fight.value("id", std::string());
			std::vector<bool> done;
			for (auto& x : fight.value("done", json::array())) done.push_back(x.is_boolean() && x.get<bool>());
			auto  slow = j.value("slow", json::object());
			float applied = slow.value("applied", 0.0f), speed = slow.value("speed", 0.0f);

			std::scoped_lock l(g_lock);
			g_run = std::move(run);
			g_filled = std::move(filled);
			g_fillAdded = std::move(added);
			g_noseDone = std::move(nose);
			g_loadedBoss = std::move(boss);
			g_loadedDone = std::move(done);
			g_speedAtSave = speed;
			g_slowPending = applied;
			g_secretActive = g_run.secret.at >= 0;
			g_keyFound = g_run.keyFound;
			g_placedCount = std::popcount(g_run.placed);
		} catch (const std::exception& e) {
			logger::error("co-save: dungeon record could not be read ({})", e.what());
		}
	}

	void Revert()
	{
		std::scoped_lock l(g_lock);
		g_run = Run{};
		g_secretActive = false;
		g_filled.clear();
		g_fillAdded.clear();
		g_noseDone.clear();
		g_loadedBoss.clear();
		g_loadedDone.clear();
		g_slowPending = 0.0f;
		g_slowApplied = 0.0f;   // belongs to the player of the session before
		g_escaping = false;
		g_keyFound = false;
		g_placedCount = 0;
	}

	int CrystalsPlaced() { return g_placedCount.load(); }
	bool KeyQuestOpen()
	{
		std::scoped_lock l(g_lock);
		return g_run.keyQuest && !g_run.keyFound;
	}
	bool PedestalsWaiting()
	{
		std::scoped_lock l(g_lock);
		return g_run.pedestalsShown && std::popcount(g_run.placed) < 4;
	}
	int CrystalsFound()
	{
		std::scoped_lock l(g_lock);
		return static_cast<int>(g_run.crystalsFound.size());
	}
}
