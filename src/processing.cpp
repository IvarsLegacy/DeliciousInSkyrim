#include "processing.h"
#include "area.h"
#include "kitchen.h"
#include "craft.h"
#include "skills.h"
#include "story.h"
#include "config.h"
#include "espindex.h"
#include "nodes.h"
#include "util.h"

namespace DIS::Processing
{
	namespace
	{
		std::atomic_bool g_started{ false };

		// phase B: finished tools (tool bench) go into the PLAYER inventory - collected under the state lock, handed out afterwards on
		// the game thread (DeliverGives)
		std::mutex                               g_giveLock;
		std::vector<std::pair<std::string, int>> g_gives;

		std::string RName(const Catalog& cat, const ProcRecipe& r) { return r.name.empty() ? cat.ItemName(r.output) : r.name; }

		void DeliverGives()
		{
			std::vector<std::pair<std::string, int>> todo;
			{
				std::scoped_lock l(g_giveLock);
				todo.swap(g_gives);
			}
			if (todo.empty()) return;
			SafeTask("tool bench give", [todo]() {
				for (auto& [edid, n] : todo) {
					Nodes::GiveItem(edid, n, true);
					Story::Emit("EV_TOOL_CRAFTED", { { "give", edid } });
				}
				Nodes::UpdateOwned();
			});
		}

		// highest purchased station stage (<upgrade>_N), 0 = not built
		int StationLevel(const State& st, const ProcStation& ps)
		{
			int lvl = 0;
			for (auto& [l, v] : ps.levels)
				if (st.upgrades.contains(std::format("{}_{}", ps.upgrade, l))) lvl = (std::max)(lvl, l);
			return lvl;
		}

		std::array<double, 4> LevelValues(const ProcStation& ps, int lvl)
		{
			auto it = ps.levels.find(lvl);
			if (it != ps.levels.end()) return it->second;
			return { 1.0, 4.0, 1.0, 1.0 };
		}

		// units made together in one cycle (user correction 09.12.: several ingots at once from the start)
		int Batch(const ProcStation& ps, int lvl) { return (std::max)(1, static_cast<int>(LevelValues(ps, (std::max)(1, lvl))[3])); }
		int Cycles(int units, int batch) { return units <= 0 ? 0 : (units + batch - 1) / batch; }

		double HoursPerUnit(const State& st, const ProcStation& ps, const ProcRecipe& r, int lvl)
		{
			auto v = LevelValues(ps, lvl);
			int  sl = 1;
			if (auto sk = ParseSkill(ps.skill)) sl = st.Level(*sk);
			double cut = (std::min)(ps.skillSpeedMax, ps.skillSpeedPerLevel * sl);
			double sk = ps.id == "smelter" && Skills::RankOf(st, "efficient_furnace") > 0 ? Skills::Val("efficient_furnace", "timeMult", 0.75) : 1.0;   // block 7
			double tm = 1.0;   // bonus of the terrace stone
			if (auto cat = Data::Get())
				if (auto t = Rules::Terrace(*cat, st))
					if (auto it2 = t->timeMult.find(ps.id); it2 != t->timeMult.end()) tm = it2->second;
			return (std::max)(1.0, r.hours * (1.0 - cut) / (std::max)(0.1, v[2]) * sk * tm);   // user 12.12.: everything takes at least one game hour
		}

		json& StationDoc(State& st, const std::string& id)
		{
			auto& s = st.processing[id];
			if (!s.is_object()) s = json::object();
			if (!s.contains("orders") || !s["orders"].is_array()) s["orders"] = json::array();
			if (!s.contains("seq")) s["seq"] = 0;
			if (!s.contains("last")) s["last"] = -1.0;
			return s;
		}

		int Have(const State& st, const std::string& id) { return State::Total(st.stock, id); }

		// takes n units of an item, lowest stars first; returns the taken counts per star (empty if not enough)
		std::optional<StarCounts> Take(State& st, const std::string& id, int n)
		{
			if (Have(st, id) < n) return std::nullopt;
			StarCounts by{};
			for (int s = 1; s <= kStars && n > 0; ++s) {
				int t = (std::min)(n, State::Count(st.stock, id, s));
				if (t <= 0) continue;
				State::Remove(st.stock, id, s, t);
				by[s - 1] += t;
				n -= t;
			}
			return by;
		}

		void GiveBack(State& st, const json& counts)
		{
			if (!counts.is_object()) return;
			for (auto& [id, arr] : counts.items())
				if (arr.is_array())
					for (std::size_t s = 0; s < arr.size() && s < kStars; ++s)
						if (arr[s].is_number() && arr[s].get<int>() > 0) State::Add(st.stock, id, static_cast<int>(s) + 1, arr[s].get<int>());
		}

		// delivers waiting output units into the store (as many as fit); returns units still waiting
		int FlushTray(const Catalog& cat, State& st, json& o, const ProcRecipe& r, const Effects& fx)
		{
			auto& tray = o["tray"];
			if (!tray.is_array()) tray = json::array({ 0, 0, 0, 0, 0 });
			if (r.output.starts_with("crockery:")) {   // 14.12.2026 user: plates (stonemason) and cups (smelter) are made in the garden -> crockery stock
				int n = 0;
				for (int s = 1; s <= kStars; ++s) {
					n += tray[s - 1].get<int>();
					tray[s - 1] = 0;
				}
				if (n > 0) {
					auto rest = r.output.substr(9);   // "flat:granite"
					auto c = rest.find(':');
					Kitchen::AddCrafted(rest.substr(0, c), c == std::string::npos ? std::string{} : rest.substr(c + 1), n);
					o["delivered"] = o.value("delivered", 0) + n;
				}
				return 0;
			}
			if (!r.give.empty()) {  // real item (tool): straight into the player inventory, never waits
				int n = 0;
				for (int s = 1; s <= kStars; ++s) {
					n += tray[s - 1].get<int>();
					tray[s - 1] = 0;
				}
				if (n > 0) {
					std::scoped_lock gl(g_giveLock);
					g_gives.emplace_back(r.give, n);
					o["delivered"] = o.value("delivered", 0) + n;
				}
				return 0;
			}
			int waiting = 0;
			for (int s = kStars; s >= 1; --s) {
				int n = tray[s - 1].get<int>();
				if (n <= 0) continue;
				int put = (std::min)(n, Rules::FreeFor(cat, st, fx, r.output));
				if (put > 0) {
					State::Add(st.stock, r.output, s, put);
					tray[s - 1] = n - put;
					o["delivered"] = o.value("delivered", 0) + put;
				}
				waiting += tray[s - 1].get<int>();
			}
			return waiting;
		}

		// runs one order for t hours; returns the time left over if the order finished (all made and delivered), else 0
		double RunOrder(const Catalog& cat, State& st, const ProcStation& ps, json& o, double t, int lvl, const Effects& fx, std::vector<std::string>& notes)
		{
			auto r = ps.Find(o.value("recipe", ""));
			if (!r) {
				o["made"] = o.value("qty", 0);
				return t;
			}
			int qty = o.value("qty", 0);
			double hpu = HoursPerUnit(st, ps, *r, lvl);  // one cycle (a whole batch) takes the time of one unit
			int batch = Batch(ps, lvl);
			while (true) {
				int waiting = FlushTray(cat, st, o, *r, fx);
				int made = o.value("made", 0);
				if (waiting > 0) {
					if (!o.value("warned", false)) {
						notes.push_back(std::format("{}: output tray full - {} {} waiting (make room in the {}).", ps.name, waiting, RName(cat, *r),
							Rules::StoreName(Rules::StoreOf(cat, r->output))));
						o["warned"] = true;
					}
					return 0.0;  // paused while the store is full
				}
				o["warned"] = false;
				if (made >= qty) return t;
				if (t <= 0.0) return 0.0;
				double prog = o.value("progress", 0.0);
				double need = (std::max)(0.0, hpu - prog);
				if (t + 1e-9 < need) {
					o["progress"] = prog + t;
					return 0.0;
				}
				t -= need;
				o["progress"] = 0.0;
				int n = (std::min)(batch, qty - made);
				auto& units = o["units"];
				for (int u = made; u < made + n; ++u) {
					int star = 1;
					if (units.is_array() && u < static_cast<int>(units.size())) star = std::clamp(units[u].value("out", 1), 1, kStars);
					int q = r->qty;
					// second ingot / block: skill Double Pour (smelter) + terrace stone are added up and rolled ONCE (user 12.12.) - never more than one extra
					double twice = 0.0;
					if (ps.id == "smelter" && Skills::RankOf(st, "double_pour") > 0) twice += Skills::Val("double_pour", "chance", 0.1);
					if (auto t = Rules::Terrace(cat, st)) twice += t->extraChance;
					if (twice > 0.0 && r->give.empty() && !r->output.starts_with("crockery:") && Rng::Chance((std::min)(twice, 1.0))) q += r->qty;
					o["tray"][star - 1] = o["tray"][star - 1].get<int>() + q;
				}
				o["made"] = made + n;
				if (auto sk = ParseSkill(ps.skill)) Rules::AddXP(cat, st, *sk, ps.xpPerUnit * n * Rules::GatherXpMult(), Config::Get().notifications);
			}
		}

		void AdvanceStation(const Catalog& cat, State& st, const ProcStation& ps, double now, std::vector<std::string>& notes)
		{
			auto& doc = StationDoc(st, ps.id);
			double last = doc.value("last", -1.0);
			if (last < 0.0 || last > now + 1.0) {
				doc["last"] = now;
				return;
			}
			double dt = now - last;
			doc["last"] = now;
			auto& orders = doc["orders"];
			if (orders.empty() || dt <= 0.0) return;
			int  lvl = StationLevel(st, ps);
			int  slots = (std::max)(1, static_cast<int>(LevelValues(ps, (std::max)(1, lvl))[0]));
			auto fx = Rules::ComputeEffects(cat, st);
			std::vector<int> waiting;
			for (int i = slots; i < static_cast<int>(orders.size()); ++i) waiting.push_back(i);
			std::size_t wi = 0;
			std::set<int> finished;
			for (int k = 0; k < slots && k < static_cast<int>(orders.size()); ++k) {
				int    idx = k;
				double t = dt;
				while (idx >= 0) {
					auto& o = orders[idx];
					double left = RunOrder(cat, st, ps, o, t, lvl, fx, notes);
					auto   rr = ps.Find(o.value("recipe", ""));
					bool   done = o.value("made", 0) >= o.value("qty", 0) && (!rr || FlushTray(cat, st, o, *rr, fx) == 0);
					if (!done) break;
					finished.insert(idx);
					if (rr && !rr->give.empty())
						notes.push_back(std::format("{}: {} done - it is in your inventory.", ps.name, RName(cat, *rr)));
					else
						notes.push_back(std::format("{}: {} {} done.", ps.name, o.value("delivered", 0), rr ? RName(cat, *rr) : std::string("?")));
					if (wi < waiting.size() && left > 0.0) {
						idx = waiting[wi++];
						t = left;
						continue;
					}
					break;
				}
			}
			if (!finished.empty()) {
				json keep = json::array();
				for (int i = 0; i < static_cast<int>(orders.size()); ++i)
					if (!finished.contains(i)) keep.push_back(orders[i]);
				orders = keep;
			}
			st.Touch();
		}

		const ProcStation* FindStation(const Catalog& cat, const std::string& id)
		{
			auto it = cat.procStations.find(Lower(id));
			return it != cat.procStations.end() ? &it->second : nullptr;
		}

		json Fail(const std::string& m) { return { { "ok", false }, { "messages", json::array({ m }) }, { "minutes", 0 } }; }
		json Ok(const std::string& m) { return { { "ok", true }, { "messages", json::array({ m }) }, { "minutes", 0 } }; }

		void Notify(const std::vector<std::string>& notes)
		{
			for (auto& n : notes) {
				logger::info("processing: {}", n);
				Game::Notify(n);
			}
		}

		void AdvanceAll(const Catalog& cat, State& st, double now, std::vector<std::string>& notes)
		{
			for (auto& [id, ps] : cat.procStations) AdvanceStation(cat, st, ps, now, notes);
		}
	}

	void Start()
	{
		if (g_started.exchange(true)) return;
		std::thread([] {
			for (;;) {
				Area::WaitHome();   // 18.12.2026: no tick away from home - the stations settle by game time on the next one
				std::this_thread::sleep_for(std::chrono::seconds(5));
				if (!Area::Home()) continue;
				SafeTask("processing tick", [] {
					auto ui = RE::UI::GetSingleton();
					auto pc = RE::PlayerCharacter::GetSingleton();
					if (!pc || !pc->Get3D() || !ui || ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME) || ui->IsMenuOpen(RE::MainMenu::MENU_NAME)) return;
					Advance();
					Nodes::Tick();  // phase B: owned tools, starter tools on the first garden visit
				});
			}
		}).detach();
	}

	void Advance()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::vector<std::string> notes;
		{
			std::scoped_lock l(st.lock);
			if (!st.started) return;
			AdvanceAll(*cat, st, Game::GameHours(), notes);
			}
			DeliverGives();
			Notify(notes);
			}

	bool Working(const std::string& station)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto ps = FindStation(*cat, station);
		int  lvl = ps ? StationLevel(st, *ps) : 0;
		if (lvl <= 0) return false;
		int slots = (std::max)(1, static_cast<int>(LevelValues(*ps, lvl)[0])), i = 0;
		for (auto& o : StationDoc(st, ps->id)["orders"]) {
			if (i++ >= slots) break;
			if (o.value("made", 0) < o.value("qty", 0)) return true;
		}
		return false;
	}

	json BuildState(const std::string& station)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::vector<std::string> notes;
		json out;
		{
			std::scoped_lock l(st.lock);
			auto ps = FindStation(*cat, station);
			if (!ps) return json{ { "id", station }, { "known", false } };
			AdvanceAll(*cat, st, Game::GameHours(), notes);
			auto fx = Rules::ComputeEffects(*cat, st);
			int  lvl = StationLevel(st, *ps);
			auto v = LevelValues(*ps, (std::max)(1, lvl));
			auto& doc = StationDoc(st, ps->id);
			out = { { "id", ps->id }, { "known", true }, { "name", ps->name }, { "level", lvl }, { "built", lvl > 0 }, { "slots", static_cast<int>(v[0]) },
				{ "queueMax", static_cast<int>(v[1]) }, { "speed", v[2] }, { "batch", Batch(*ps, lvl) }, { "maxQty", cat->maxOrderQty } };
			json fuel = json::array();
			for (auto& f : ps->fuel) fuel.push_back({ { "id", f }, { "name", cat->ItemName(f) }, { "have", Have(st, f) } });
			out["fuel"] = fuel;
			json recipes = json::array();
			for (auto& r : ps->recipes) {
				int afford = cat->maxOrderQty;
				json ins = json::array();
				for (auto& [id, q] : r.inputs) {
					int h = Have(st, id);
					afford = (std::min)(afford, q > 0 ? h / q : afford);
					ins.push_back({ { "id", id }, { "name", cat->ItemName(id) }, { "qty", q }, { "have", h } });
				}
				int fuelHave = 0;
				for (auto& f : ps->fuel) fuelHave += Have(st, f);
				if (r.fuel > 0) afford = (std::min)(afford, fuelHave / r.fuel);
				if (r.maxQty > 0) afford = (std::min)(afford, r.maxQty);
				json rj = { { "id", r.id }, { "output", r.output }, { "name", RName(*cat, r) }, { "qty", r.qty }, { "inputs", ins }, { "fuel", r.fuel },
					{ "hours", HoursPerUnit(st, *ps, r, (std::max)(1, lvl)) }, { "afford", (std::max)(0, afford) } };
				if (!r.give.empty()) {  // tool: goes into the inventory; show the best tier of that kind the player owns
					rj["toPlayer"] = true;
					rj["tier"] = r.tier;
					rj["kind"] = r.kind;
					if (r.kind == "bow") {   // every bow has its own advantage: no "best" one, only owned or not
						auto o = st.flags.value("toolsOwned", json::array());
						rj["ownedTier"] = std::find(o.begin(), o.end(), json(std::format("B{}", r.tier))) != o.end() ? r.tier : -1;
					} else
						rj["ownedTier"] = Nodes::BestOwnedTier(r.kind);
					auto f = EspIndex::Lookup(r.give);
					rj["effects"] = Craft::Lines(st, Craft::Of(f));
					rj["maxQty"] = r.maxQty;
				} else if (r.output.starts_with("crockery:")) {   // plates / cups: no store limit, they go to the crockery stock
					auto rest = r.output.substr(9);
					rj["crockery"] = true;
					rj["stock"] = Kitchen::CleanCount(rest.substr(0, rest.find(':')));
					rj["capacity"] = 9999;
				} else {
					rj["stock"] = Have(st, r.output);
					rj["capacity"] = Rules::StoreCapacity(fx, *cat, r.output);
				}
				recipes.push_back(rj);
			}
			out["recipes"] = recipes;
			if (ps->id == "toolbench") out["craft"] = Craft::BuildState();
			json orders = json::array();
			int  idx = 0;
			for (auto& o : doc["orders"]) {
				auto r = ps->Find(o.value("recipe", ""));
				int  tray = 0;
				for (auto& x : o.value("tray", json::array())) tray += x.is_number() ? x.get<int>() : 0;
				double hpu = r ? HoursPerUnit(st, *ps, *r, (std::max)(1, lvl)) : 1.0;
				int    left = o.value("qty", 0) - o.value("made", 0);
				orders.push_back({ { "uid", o.value("uid", 0) }, { "recipe", o.value("recipe", "") }, { "name", r ? RName(*cat, *r) : std::string("?") },
					{ "qty", o.value("qty", 0) }, { "made", o.value("made", 0) }, { "tray", tray }, { "active", idx < static_cast<int>(v[0]) },
					{ "progress", hpu > 0 ? std::clamp(o.value("progress", 0.0) / hpu, 0.0, 1.0) : 0.0 },
					{ "etaHours", (std::max)(0.0, Cycles(left, Batch(*ps, lvl)) * hpu - o.value("progress", 0.0)) } });
				++idx;
			}
			out["orders"] = orders;
			// next station stage
			std::string next = std::format("{}_{}", ps->upgrade, lvl + 1);
			if (auto u = cat->FindUpgrade(next)) {
				json mats = json::array();
				for (auto& m : u->materials) mats.push_back({ { "id", m.item }, { "name", cat->ItemName(m.item) }, { "qty", m.qty }, { "have", Have(st, m.item) }, { "minStars", m.minStars } });
				auto nv = LevelValues(*ps, lvl + 1);
				out["next"] = { { "id", u->id }, { "name", u->name }, { "reason", Rules::UpgradeBlockReason(*cat, st, *u, fx, true) }, { "materials", mats },
					{ "gold", u->costGold }, { "reputation", u->costReputation }, { "slots", static_cast<int>(nv[0]) }, { "queueMax", static_cast<int>(nv[1]) }, { "speed", nv[2] },
					{ "batch", (std::max)(1, static_cast<int>(nv[3])) } };
			}
			}
			DeliverGives();
			Notify(notes);
			return out;
			}

	json AddOrder(const std::string& station, const std::string& recipe, int qty)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::vector<std::string> notes;
		json res;
		{
			std::scoped_lock l(st.lock);
			auto ps = FindStation(*cat, station);
			if (!ps) return Fail("Unknown station.");
			auto r = ps->Find(Lower(recipe));
			if (!r) return Fail("Unknown recipe.");
			AdvanceAll(*cat, st, Game::GameHours(), notes);
			int lvl = StationLevel(st, *ps);
			if (lvl <= 0) return Fail(std::format("Build the {} first.", ps->name));
			auto& doc = StationDoc(st, ps->id);
			auto v = LevelValues(*ps, lvl);
			if (static_cast<int>(doc["orders"].size()) >= static_cast<int>(v[1])) return Fail(std::format("The queue is full ({} orders). Upgrade the {} for more.", static_cast<int>(v[1]), ps->name));
			qty = std::clamp(qty, 1, r->maxQty > 0 ? r->maxQty : cat->maxOrderQty);
			// block 7 skills: Master Smelter (one ore less per ingot, min 1), Mason's Chisel / Perfect Alloy below
			auto inputs = r->inputs;
			if (ps->id == "smelter" && r->give.empty() && Skills::RankOf(st, "master_smelter") > 0)
				for (auto& [id, q] : inputs)
					if (id.starts_with("ore_")) q = (std::max)(1, q - static_cast<int>(Skills::Val("master_smelter", "oreLess", 1)));
			// check everything first, then reserve per unit (lowest stars first)
			for (auto& [id, q] : inputs)
				if (Have(st, id) < q * qty) return Fail(std::format("Not enough {} ({} needed, {} in stock).", cat->ItemName(id), q * qty, Have(st, id)));
			int fuelHave = 0;
			for (auto& f : ps->fuel) fuelHave += Have(st, f);
			if (r->fuel > 0 && fuelHave < r->fuel * qty) return Fail(std::format("Not enough firewood ({} {} needed).", r->fuel * qty, ps->fuel.empty() ? "wood" : cat->ItemName(ps->fuel.front())));
			json units = json::array();
			auto outItem = cat->FindItem(r->output);
			for (int u = 0; u < qty; ++u) {
				json in = json::object(), fu = json::object();
				double starSum = 0.0;
				int    starN = 0;
				bool chisel = ps->id == "stonemason" && r->give.empty() && Skills::RankOf(st, "masons_chisel") > 0 && Rng::Chance(Skills::Val("masons_chisel", "chance", 0.1));
				for (auto& [id, q] : inputs) {
					auto by = Take(st, id, q);
					if (!by) continue;
					for (int s = 1; s <= kStars; ++s) {
						starSum += s * (*by)[s - 1];
						starN += (*by)[s - 1];
					}
					if (chisel && id.starts_with("stone_")) {   // block 7: Mason's Chisel - the raw stone goes back (stars still count)
						for (int s = 1; s <= kStars; ++s)
							if ((*by)[s - 1] > 0) State::Add(st.stock, id, s, (*by)[s - 1]);
						continue;
					}
					in[id] = *by;
				}
				int need = r->fuel;
				for (auto& f : ps->fuel) {
					if (need <= 0) break;
					int t = (std::min)(need, Have(st, f));
					if (t <= 0) continue;
					if (auto by = Take(st, f, t)) {
						fu[f] = *by;
						need -= t;
					}
				}
				int out = outItem && outItem->noStars ? 1 : std::clamp(static_cast<int>(std::lround(starN ? starSum / starN : 1.0)), 1, kStars);
				if (ps->id == "smelter" && outItem && !outItem->noStars && Skills::RankOf(st, "perfect_alloy") > 0 && Rng::Chance(Skills::Val("perfect_alloy", "chance", 0.25)))
					out = (std::min)(kStars, out + 1);   // block 7
				units.push_back({ { "in", in }, { "fuel", fu }, { "out", out } });
			}
			State::Prune(st.stock);
			int uid = doc.value("seq", 0) + 1;
			doc["seq"] = uid;
			doc["orders"].push_back({ { "uid", uid }, { "recipe", r->id }, { "qty", qty }, { "made", 0 }, { "progress", 0.0 }, { "tray", json::array({ 0, 0, 0, 0, 0 }) },
				{ "delivered", 0 }, { "units", units } });
			if (doc.value("last", -1.0) < 0.0) doc["last"] = Game::GameHours();
			st.Touch();
			double hpu = HoursPerUnit(st, *ps, *r, lvl);
			int batch = Batch(*ps, lvl);
			if (!r->give.empty())
				res = Ok(std::format("{}: {} queued ({:.1f} h) - it goes into your inventory when done.", ps->name, RName(*cat, *r), hpu * Cycles(qty, batch)));
			else
				res = Ok(std::format("{}: {} {} queued ({} at once, {:.1f} h).", ps->name, qty * r->qty, RName(*cat, *r), (std::min)(batch, qty), hpu * Cycles(qty, batch)));
			logger::info("processing: order {} {} x{} queued at {}", ps->id, r->id, qty, uid);
			Story::Emit("EV_STATION_START", { { "station", ps->id }, { "recipe", r->id } });
			}
			DeliverGives();
			Notify(notes);
			return res;
	}

	json CancelOrder(const std::string& station, int uid)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto ps = FindStation(*cat, station);
		if (!ps) return Fail("Unknown station.");
		auto& doc = StationDoc(st, ps->id);
		auto& orders = doc["orders"];
		for (std::size_t i = 0; i < orders.size(); ++i) {
			auto& o = orders[i];
			if (o.value("uid", -1) != uid) continue;
			int made = o.value("made", 0), back = 0;
			auto& units = o["units"];
			for (int u = made; units.is_array() && u < static_cast<int>(units.size()); ++u) {
				GiveBack(st, units[u].value("in", json::object()));
				GiveBack(st, units[u].value("fuel", json::object()));
				++back;
			}
			// finished units still in the tray go into the store (also over the capacity - nothing is lost)
			auto r = ps->Find(o.value("recipe", ""));
			if (r && !r->give.empty()) {
				int n = 0;
				for (int s = 1; s <= kStars; ++s) n += o["tray"][s - 1].get<int>();
				if (n > 0) {
					std::scoped_lock gl(g_giveLock);
					g_gives.emplace_back(r->give, n);
				}
			} else if (r)
				for (int s = 1; s <= kStars; ++s) {
					int n = o["tray"][s - 1].get<int>();
					if (n > 0) State::Add(st.stock, r->output, s, n);
				}
			orders.erase(orders.begin() + static_cast<std::ptrdiff_t>(i));
			st.Touch();
			DeliverGives();
			return Ok(std::format("Order cancelled - material of {} unit(s) returned.", back));
		}
		return Fail("Order not found.");
	}

	json UpgradeStation(const std::string& station)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto ps = FindStation(*cat, station);
		if (!ps) return Fail("Unknown station.");
		std::vector<std::string> notes;
		AdvanceStation(*cat, st, *ps, Game::GameHours(), notes);
		int lvl = StationLevel(st, *ps);
		std::string next = std::format("{}_{}", ps->upgrade, lvl + 1);
		if (!cat->FindUpgrade(next)) return Fail(std::format("The {} is fully upgraded.", ps->name));
		std::string msg;
		bool ok = Rules::Purchase(*cat, st, next, msg);
		if (ok) Rules::SyncGlobals(*cat, st);
		return ok ? Ok(msg) : Fail(msg);
	}

	std::string Status(const std::string& station)
	{
		auto s = BuildState(station);
		if (!s.value("known", false)) return "unknown station";
		std::string out = std::format("{} L{} slots {} batch {} queue {}/{}", s.value("name", ""), s.value("level", 0), s.value("slots", 0), s.value("batch", 1), s["orders"].size(), s.value("queueMax", 0));
		for (auto& o : s["orders"])
			out += std::format(" | #{} {} {}/{} tray {} {}{:.0f}%", o.value("uid", 0), o.value("name", ""), o.value("made", 0), o.value("qty", 0), o.value("tray", 0),
				o.value("active", false) ? "active " : "waiting ", 100.0 * o.value("progress", 0.0));
		return out;
	}

	std::string DebugAdvance(double hours)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::vector<std::string> notes;
		{
			std::scoped_lock l(st.lock);
			double now = Game::GameHours();
			AdvanceAll(*cat, st, now, notes);  // settle first
			for (auto& [id, ps] : cat->procStations) {
				auto& doc = StationDoc(st, id);
				doc["last"] = now - (std::max)(0.0, hours);
			}
			AdvanceAll(*cat, st, now, notes);
			}
			DeliverGives();
			Notify(notes);
			std::string s;
		for (auto& n : notes) s += (s.empty() ? "" : " ") + n;
		return s.empty() ? std::format("advanced {:.1f} h", hours) : s;
	}
}
