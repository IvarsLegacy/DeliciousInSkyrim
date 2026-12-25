#include "spoil.h"
#include "staff.h"
#include <functional>
#include <set>
#include "cooking.h"
#include "restaurant.h"
#include "kitchen.h"
#include "skills.h"
#include "story.h"
#include "water.h"
#include "util.h"
#include "taps.h"

namespace DIS::Cooking
{
	namespace
	{
		constexpr double kSigma = 0.55;
		constexpr double kLevelMu = 0.06;
		constexpr double kDifficultyMu = 0.12;
		constexpr double kOptionalMu = 0.15;
		constexpr double kFailBase = 0.02, kFailPerDifficulty = 0.05, kFailPerLevel = 0.015, kFailMax = 0.35;
		constexpr double kFailXpFactor = 0.30;
		constexpr const char* kBurnt = "burnt_leftovers";

		std::atomic_bool g_busy{ false };

		// UTF-8 black star (bytes spelled out so the source stays ASCII)
		std::string UiStar(int s)
		{
			static const char kStar[] = { static_cast<char>(0xE2), static_cast<char>(0x98), static_cast<char>(0x85), 0 };
			return std::string(kStar) + std::to_string(s);
		}

		struct Validated
		{
			bool                     structural{ false };  // allocations complete -> quality can be computed
			bool                     valid{ false };
			std::string              code;
			std::vector<std::string> errors;
			const Dish*              dish{ nullptr };
			// per filled slot: weight, optional flag, unit stars (whole run, sorted best first)
			struct Filled
			{
				int              slot;
				double           weight;
				bool             optional;
				int              qty;
				std::vector<int> stars;
			};
			std::vector<Filled> filled;
			int                 filledOptional{ 0 };
			std::map<std::pair<std::string, int>, int> use;  // (item, star) -> units for the run
		};

		void Fail(Validated& v, const char* code, std::string msg)
		{
			if (v.code.empty()) v.code = code;
			v.errors.push_back(std::move(msg));
		}

		// 14.12.2026 kitchen concept 3.3: while the restaurant is open only open orders can be cooked for (also checked at the start)
		std::string ServiceLock(const Catalog& cat, const State& st, const Dish& d, int* maxBatches = nullptr)
		{
			std::map<std::string, int> need, wish;
			if (!Restaurant::ServiceDemand(cat, st, need, wish)) return {};
			int n = 0;
			if (auto it = need.find(d.id); it != need.end()) n = it->second;
			if (n <= 0 && d.outputIsDish && d.sellable)
				if (auto w = wish.find(d.category); w != wish.end()) n = w->second - State::Total(st.dishes, d.id);
			if (n <= 0) return "Restaurant open: no open order needs this";
			if (maxBatches) *maxBatches = (n + (std::max)(1, d.outputQty) - 1) / (std::max)(1, d.outputQty);
			return {};
		}
		// 15.12.2026 user: what is cooked is chosen at the plating table - the kitchen stations only offer the steps of the dishes set
		// on its places (and the parts those need: cutting step, broth ...), outside the opening hours as well
		std::set<std::string> Planned(const Catalog& cat)
		{
			std::set<std::string> out;
			std::map<std::string, const Dish*> maker;
			for (auto& [id, d] : cat.dishes)
				if (!d.outputIsDish && !d.outputId.empty()) maker.emplace(d.outputId, &d);
			std::function<void(const Dish&, int)> add = [&](const Dish& d, int depth) {
				if (!out.insert(d.id).second || depth >= 4) return;
				for (auto& s : d.slots)
					for (auto& o : s.options)
						if (auto m = maker.find(o); m != maker.end()) add(*m->second, depth + 1);
			};
			for (auto& id : Kitchen::PlannedDishes())
				if (auto d = cat.FindDish(id)) add(*d, 0);
			return out;
		}
		std::string PlanLock(const Catalog& cat, const Dish& d, const std::string& station)
		{
			if (!IsJobStation(station) || d.station != station) return {};
			if (!d.outputIsDish && !d.id.starts_with("prep_")) return {};   // feed, water, dough, broth ... can always be made ahead
			if (Kitchen::ShapeFor(d) == "cup") return {};   // 25.12.2026 (tester): drinks are never plated, so they can never be chosen there - always allowed
			return Planned(cat).contains(d.id) ? std::string{} : std::string("Choose this dish at the plating table first");
		}
		std::string LockReason(const Catalog& cat, const State& st, const Effects& fx, const Dish& d, const std::string& station)
		{
			auto r = Rules::RecipeLockReason(cat, st, fx, d, station);
			if (r.empty()) r = PlanLock(cat, d, station);
			return r.empty() ? ServiceLock(cat, st, d) : r;
		}

		Validated Validate(const Catalog& cat, const State& st, const Effects& fx, const Request& r, const std::string& station)
		{
			Validated v;
			v.dish = cat.FindDish(r.dishId);
			if (!v.dish) {
				Fail(v, "INVALID_ALLOCATION", "Unknown recipe.");
				return v;
			}
			const Dish& d = *v.dish;
			auto lock = Rules::RecipeLockReason(cat, st, fx, d, station);
			if (!lock.empty()) Fail(v, (lock.starts_with("Requires:") || lock.starts_with("Cook at")) ? "NO_STATION" : "LOCKED", lock);
			else if (auto pl = PlanLock(cat, d, station); !pl.empty()) Fail(v, "LOCKED", pl + ".");
			else {
				int maxB = 0;
				if (auto sl = ServiceLock(cat, st, d, &maxB); !sl.empty()) Fail(v, "LOCKED", sl + ".");
				else if (maxB > 0 && r.quantity > maxB) Fail(v, "CAPACITY", std::format("Restaurant open: the open orders need only {} batch{}.", maxB, maxB == 1 ? "" : "es"));
			}
			if (IsJobStation(d.station)) {   // 14.12.2026: free station place and batch size (concept 10)
				int portions = (std::max)(1, r.quantity) * (std::max)(1, d.outputQty), cap = StationBatch(fx, d.station);
				int used = JobsAt(st, d.station), places = StationPlaces(fx, d.station);
				if (used >= places)
					Fail(v, "CAPACITY", std::format("{} {}/{} busy - pick up the finished food here first.", cat.StationName(d.station), used, places));
				else if (portions > cap)
					Fail(v, "CAPACITY", std::format("The {} holds {} portions per load.", cat.StationName(d.station), cap));
			}
			if (auto cold = Kitchen::ColdBlock(cat, st, fx, d, (std::max)(1, r.quantity) * (std::max)(1, d.outputQty)); !cold.empty()) Fail(v, "CAPACITY", cold);
			if (r.quantity < 1) Fail(v, "INVALID_ALLOCATION", "Choose at least one batch.");
			if (r.quantity > fx.batchMax) Fail(v, "CAPACITY", std::format("At most {} batches at once.", fx.batchMax));
			int q = (std::max)(1, r.quantity);

			bool structural = true;
			for (auto& slot : d.slots) {
				const SlotChoice* c = nullptr;
				for (auto& sc : r.slots)
					if (sc.slot == slot.index) c = &sc;
				int need = slot.qty * q;
				if (!c || c->item.empty()) {
					if (!slot.optional) {
						structural = false;
						Fail(v, "INVALID_ALLOCATION", std::format("Choose an ingredient for slot {}.", slot.index + 1));
					}
					continue;
				}
				if (std::find(slot.options.begin(), slot.options.end(), c->item) == slot.options.end()) {
					structural = false;
					Fail(v, "INVALID_ALLOCATION", std::format("{} does not fit this slot.", cat.ItemName(c->item)));
					continue;
				}
				int sum = 0;
				for (auto& [s, n] : c->alloc)
					if (s >= 1 && s <= kStars && n > 0) sum += n;
				if (sum != need) {
					structural = false;
					Fail(v, "INVALID_ALLOCATION", std::format("{}: {} of {} chosen.", cat.ItemName(c->item), sum, need));
					continue;
				}
				Validated::Filled f{ slot.index, slot.weight, slot.optional, slot.qty, {} };
				for (int s = kStars; s >= 1; --s) {
					auto it = c->alloc.find(s);
					if (it == c->alloc.end() || it->second <= 0) continue;
					for (int k = 0; k < it->second; ++k) f.stars.push_back(s);
					v.use[{ c->item, s }] += it->second;
				}
				if (slot.optional) ++v.filledOptional;
				v.filled.push_back(std::move(f));
			}
			// stock (summed over slots: the same item may fill two slots)
			for (auto& [key, n] : v.use) {
				int have = State::Count(st.stock, key.first, key.second);
				if (have < n) Fail(v, "STOCK_CHANGED", std::format("Not enough {} {} ({} of {}).", cat.ItemName(key.first), UiStar(key.second), have, n));
			}
			// room for the result
			if (structural && d.cask && d.outputIsDish) {   // 19.12.2026: every brew fills one empty drink cask
				int free = Taps::Free(cat, st, fx);
				if (q > free) Fail(v, "CAPACITY", free <= 0 ? std::string("No empty drink cask. Serve a cask empty or build another drink cask.")
				                                            : std::format("Only {} empty drink cask(s) - one brew fills one cask.", free));
			} else if (structural) {
				int portions = d.outputQty * q;
				if (d.agingHours <= 0.0) {
					if (d.outputIsDish) {
						int free = fx.dishCapacity - Rules::DishUsed(st);
						if (portions > free) Fail(v, "CAPACITY", std::format("Warming pass full ({} free).", (std::max)(0, free)));
					} else {
						int consumed = 0;
						for (auto& [key, n] : v.use)
							if (Rules::StoreOf(cat, key.first) == Rules::StoreOf(cat, d.outputId)) consumed += n;
						int free = Rules::FreeFor(cat, st, fx, d.outputId) + consumed;
						if (portions > free) Fail(v, "CAPACITY", std::format("Pantry full ({} free).", (std::max)(0, free)));
					}
				}
			}
			v.structural = structural;
			v.valid = v.errors.empty();
			return v;
		}

		// unit stars of every batch: batches[b][filledIndex] = stars of that slot in batch b
		std::vector<std::vector<std::vector<int>>> SplitBatches(const Validated& v, int q, bool bestFirst)
		{
			std::vector<std::vector<std::vector<int>>> b(q, std::vector<std::vector<int>>(v.filled.size()));
			for (std::size_t f = 0; f < v.filled.size(); ++f) {
				auto& units = v.filled[f].stars;  // sorted best first
				int   per = v.filled[f].qty;
				for (int k = 0; k < static_cast<int>(units.size()); ++k) {
					int batch;
					if (bestFirst) batch = (std::min)(q - 1, k / per);
					else {
						int round = k / q, pos = k % q;
						batch = (round % 2 == 0) ? pos : q - 1 - pos;  // snake dealing keeps the batches even
					}
					b[batch][f].push_back(units[k]);
				}
			}
			return b;
		}

		struct BatchCalc
		{
			double score{ 0.0 };
			double mu{ 0.0 };
			int    cap{ 1 };
		};

		BatchCalc CalcBatch(const Validated& v, const std::vector<std::vector<int>>& slots, const Dish& d, int level, const Effects& fx)
		{
			double wsum = 0.0, ssum = 0.0;
			int    maxStar = 1;
			for (std::size_t f = 0; f < slots.size(); ++f)
				for (int s : slots[f]) {
					wsum += v.filled[f].weight;
					ssum += v.filled[f].weight * s;
					maxStar = (std::max)(maxStar, s);
				}
			BatchCalc c;
			c.score = wsum > 0.0 ? ssum / wsum : 1.0;
			// processing stations (cheese press, preserving pot, ...) can be improved: "<station>QualityBonus" upgrade effect
			auto stationBonus = fx.numbers.find(d.station + "QualityBonus");
			c.mu = c.score + kLevelMu * (level - d.minLevel) - kDifficultyMu * (d.difficulty - 1) + fx.kitchenQualityBonus +
			       kOptionalMu * v.filledOptional * fx.optionalSlotBonusMult + (stationBonus != fx.numbers.end() ? stationBonus->second : 0.0);
			c.cap = (std::min)(kStars, maxStar + 1);
			return c;
		}

		double FailChance(const Dish& d, int level, const Effects& fx)
		{
			return std::clamp((kFailBase + kFailPerDifficulty * (d.difficulty - 1) - kFailPerLevel * (level - d.minLevel)) * fx.failChanceMult, 0.0, kFailMax);
		}

		double Attenuation(const Dish& d, int level)
		{
			int over = level - d.minLevel;
			return over > 6 ? (std::max)(0.25, 1.0 - 0.1 * (over - 6)) : 1.0;
		}

		double BatchMinutes(const Dish& d, int q)
		{
			double sk = Skills::Rank("quick_knife") > 0 ? Skills::Val("quick_knife", "timeMult", 0.8) : 1.0;   // block 7: Quick Knife
			return d.cookMinutes * (1.0 + 0.6 * (q - 1)) * sk;
		}

		json StockJson(const Catalog& cat, const State& st)
		{
			json o = json::object();
			for (auto& [id, row] : st.stock) {
				auto k = Rules::StoreOf(cat, id);
				if (k != Store::kPantry) continue;
				o[id] = row;
			}
			return o;
		}

		// 15.12.2026 spoilage: next batch going off per item / dish: { id: [hours, qty] }
		json SpoilJson(const State& st, bool dish)
		{
			json o = json::object();
			double now = Game::GameHours();
			for (auto& [id, row] : dish ? st.dishes : st.stock)
				if (auto n = Spoil::NextFor(st, id, dish, now); n.hours >= 0.0) o[id] = { std::round(n.hours * 10.0) / 10.0, n.qty };
			return o;
		}

		json DishStockJson(const State& st)
		{
			json o = json::object();
			for (auto& [id, row] : st.dishes) o[id] = row;
			return o;
		}

		json PlayerJson(const Catalog& cat, const State& st)
		{
			int    lvl = st.Level(Skill::kCooking);
			double need = Rules::XpToNext(cat, Skill::kCooking, lvl);
			return { { "cookingLevel", lvl }, { "maxLevel", Rules::MaxLevel(cat, Skill::kCooking) }, { "xp", std::floor(st.skills[0].xp) },
				{ "xpToNext", need }, { "gold", Game::PlayerGold() }, { "reputation", std::floor(st.reputation) },
				{ "renownRank", Rules::RenownRank(cat, st) }, { "renownName", Rules::RenownName(cat, Rules::RenownRank(cat, st)) } };
		}

		json LimitsJson(const Catalog& cat, const State& st, const Effects& fx)
		{
			return { { "batchMax", fx.batchMax }, { "dishFree", (std::max)(0, fx.dishCapacity - Rules::DishUsed(st)) }, { "dishCapacity", fx.dishCapacity },
				{ "pantryFree", (std::max)(0, fx.pantryCapacity - Rules::PantryUsed(cat, st)) }, { "pantryCapacity", fx.pantryCapacity },
				{ "casksUsed", CasksUsed(st) }, { "caskSlots", CaskSlots(fx) },
				{ "casks", { { "aging", { { "used", CasksUsed(st, "aging") }, { "slots", CaskSlots(fx, "aging") } } } } } };
		}

		json AgingJson(const Catalog& cat, const State& st)
		{
			json a = json::array();
			double now = Game::GameHours();
			for (std::size_t i = 0; i < st.aging.size(); ++i) {
				auto& e = st.aging[i];
				a.push_back({ { "index", i }, { "id", e.outputId }, { "recipe", e.recipe }, { "name", cat.ItemName(e.outputId) }, { "qty", e.qty }, { "stars", e.stars },
					{ "station", e.station }, { "stationName", cat.StationName(e.station) }, { "readyInMinutes", (std::max)(0.0, std::ceil((e.readyAt - now) * 60.0)) },
					{ "job", e.job > 0 } });
			}
			return a;
		}

		json DishStateJson(const Catalog& cat, const State& st, const Effects& fx, const Dish& d, const std::string& station)
		{
			auto reason = LockReason(cat, st, fx, d, station);
			return { { "id", d.id }, { "locked", !reason.empty() }, { "lockReason", reason.empty() ? json(nullptr) : json(reason) }, { "maxCookable", MaxCookable(cat, st, d) } };
		}
	}

	Request ParseRequest(const json& j)
	{
		Request r;
		if (!j.is_object()) return r;
		r.requestId = j.value("requestId", 0);
		r.dishId = j.value("dishId", "");
		r.quantity = j.value("quantity", 1);
		r.bestFirst = j.value("distribution", "even") == "best";
		for (auto& s : j.value("slots", json::array())) {
			if (!s.is_object()) continue;
			SlotChoice c;
			c.slot = s.value("slot", -1);
			if (s.contains("item") && s["item"].is_string()) c.item = s["item"].get<std::string>();
			if (auto a = s.find("allocation"); a != s.end() && a->is_object()) {
				for (auto& [k, n] : a->items()) {
					int star = 0;
					try {
						star = std::stoi(k);
					} catch (...) {
						continue;
					}
					if (n.is_number() && star >= 1 && star <= kStars) c.alloc[star] += (std::max)(0, n.get<int>());
				}
			}
			r.slots.push_back(std::move(c));
		}
		return r;
	}

	int MaxCookable(const Catalog& cat, const State& st, const Dish& d)
	{
		int best = (std::numeric_limits<int>::max)();
		bool any = false;
		for (auto& s : d.slots) {
			if (s.optional) continue;
			any = true;
			int slotMax = 0;
			for (auto& id : s.options) {
				int have = State::Total(st.stock, id);
				if (id.starts_with("prep_"))   // 15.12.2026: parts that can still be cut from the stock count as available
					if (auto pd = cat.FindDish(id); pd && pd->id != d.id) have += MaxCookable(cat, st, *pd) * (std::max)(1, pd->outputQty);
				slotMax = (std::max)(slotMax, have / s.qty);
			}
			best = (std::min)(best, slotMax);
		}
		return any ? best : 0;
	}

	bool IsJobStation(const std::string& s) { return s == "hearth" || s == "grill" || s == "oven" || s == "board" || s == "icebarrel"; }

	// 14.12.2026 (user): the casks stand in the cellar; every run of a cask recipe fills one cask until it is collected.
	// User 14.12. later: the casks are shared - the player decides what goes into them (pickles, mead, beer, wine), as long as it
	// realistically belongs in a cask. Cheese does not: it ripens on the cheese press shelf and uses no cask.
	std::string CaskPool(const std::string& s)
	{
		if (s == "pickling_barrel" || s == "mead_keg" || s == "cellar" || s == "brew_kettle") return "aging";
		return {};
	}
	bool IsCaskStation(const std::string& s) { return !CaskPool(s).empty(); }
	// 19.12.: the ageing cellar also ripens cheese and the parfait - only drinks and vinegar go into a cask there (user 14.12.)
	bool UsesCask(const Dish& d)
	{
		if (!IsCaskStation(d.station)) return false;
		if (d.station != "cellar") return true;
		return d.category == "drinks" || d.id == "vinegar";
	}
	int CaskSlots(const Effects& fx, const std::string& pool)
	{
		const char* key = pool == "pickle" ? "pickleSlots" : pool == "mead" ? "meadSlots" : "caskSlots";
		int def = pool == "aging" || pool.empty() ? 3 : 2;
		auto it = fx.numbers.find(key);
		return (std::max)(def, it != fx.numbers.end() ? static_cast<int>(it->second) : def);
	}
	int CasksUsed(const State& st, const std::string& pool)
	{
		std::set<std::pair<std::string, long long>> runs;
		for (auto& e : st.aging)
			if (CaskPool(e.station) == (pool.empty() ? "aging" : pool) && [&] { auto c = Data::Get(); auto dd = c ? c->FindDish(e.recipe) : nullptr; return !dd || UsesCask(*dd); }()) runs.insert({ e.recipe, static_cast<long long>(std::llround(e.readyAt * 3600.0)) });
		return static_cast<int>(runs.size());
	}

	int StationPlaces(const Effects& fx, const std::string& s)
	{
		auto it = fx.numbers.find(s + "Places");
		return (std::max)(1, it != fx.numbers.end() ? static_cast<int>(it->second) : 1);
	}

	int StationBatch(const Effects& fx, const std::string& s)
	{
		// concept 10 test values: pot 10 side portions, grill 2 main portions (4 here, tested later), oven one tray, board 10, ice barrel 10
		auto it = fx.numbers.find(s + "Batch");
		if (it != fx.numbers.end()) return static_cast<int>(it->second);
		return s == "grill" ? 4 : s == "oven" ? 6 : 10;
	}

	int JobsAt(const State& st, const std::string& s)
	{
		std::set<std::uint32_t> ids;
		for (auto& e : st.aging)
			if (e.job && e.station == s) ids.insert(e.job);
		return static_cast<int>(ids.size());
	}

	int JobPortions(const State& st, const std::string& id)
	{
		int n = 0;
		for (auto& e : st.aging)
			if (e.job && e.outputId == id) n += e.qty;
		return n;
	}

	int StaffCook(const Catalog& cat, State& st, const Effects& fx, const Dish& d, int batches, int maxStar, int level)
	{
		int made = 0;
		double now = Game::GameHours();
		for (int b = 0; b < batches; ++b) {
			if (d.cask ? Taps::Free(cat, st, fx) < 1 : d.outputIsDish && fx.dishCapacity - Rules::DishUsed(st) < d.outputQty) break;
			for (auto& s : d.slots)   // 15.12.2026: the cook cuts the parts first (prep table step) when none are ready
				if (!s.optional && s.options.size() == 1 && s.options[0].starts_with("prep_"))
					if (int miss = s.qty - State::Total(st.stock, s.options[0]); miss > 0)
						if (auto pd = cat.FindDish(s.options[0])) StaffCook(cat, st, fx, *pd, miss, maxStar, level);
			// pick units per required slot (lowest stars first, never above maxStar)
			std::vector<std::tuple<std::string, int, int>> take;   // item, star, n
			double wsum = 0.0, ssum = 0.0;
			int    top = 1;
			bool   ok = true;
			for (auto& s : d.slots) {
				if (s.optional) continue;
				int need = s.qty;
				for (auto& o : s.options) {
					for (int star = 1; star <= maxStar && need > 0; ++star) {
						int have = State::Count(st.stock, o, star);
						for (auto& [ti, ts, tn] : take)
							if (ti == o && ts == star) have -= tn;
						int n = (std::min)(need, have);
						if (n <= 0) continue;
						take.emplace_back(o, star, n);
						need -= n;
						wsum += s.weight * n;
						ssum += s.weight * n * star;
						top = (std::max)(top, star);
					}
					if (need <= 0) break;
				}
				if (need > 0) { ok = false; break; }
			}
			if (!ok) break;
			for (auto& [ti, ts, tn] : take) {   // 15.12.2026 thrifty cook: each unit may be saved (Staff::ThriftChance)
				int use = tn;
				for (int u = 0; u < tn; ++u)
					if (Rng::Chance(Staff::ThriftChance())) --use;
				State::Remove(st.stock, ti, ts, use);
			}
			State::Prune(st.stock);
			double score = wsum > 0.0 ? ssum / wsum : 1.0;
			double mu = score + kLevelMu * (level - d.minLevel) - kDifficultyMu * (d.difficulty - 1) + fx.kitchenQualityBonus;
			int    star = Rng::RollStar(mu, kSigma, (std::min)(kStars, top + 1));
			State::Add(d.outputIsDish ? st.dishes : st.stock, d.outputId, star, d.outputQty);
			if (d.cask && d.outputIsDish) Taps::Fill(cat, st, d.outputId, star, d.outputQty);
			else if (d.outputIsDish) Kitchen::AddWarm(cat, fx, d.outputId, star, d.outputQty, now);
			made += d.outputQty;
			st.stats.portionsCooked += d.outputQty;
		}
		if (made) st.Touch();
		return made;
	}

	int CollectAging(const Catalog& cat, State& st, int index, std::vector<std::string>* messages, const std::string& at)
	{
		double now = Game::GameHours();
		auto   fx = Rules::ComputeEffects(cat, st);
		int    collected = 0;
		for (int i = static_cast<int>(st.aging.size()) - 1; i >= 0; --i) {
			if (index >= 0 && i != index) continue;
			auto& e = st.aging[i];
			if (e.readyAt > now + 1e-6) continue;
			if (e.job && at != "*" && at != e.station) continue;   // cooking jobs are picked up at their own station
			bool cask = e.isDish && Taps::IsCask(cat, e.outputId);   // 19.12.2026: its cask was reserved when the brew started
			int free = cask ? e.qty : e.isDish ? fx.dishCapacity - Rules::DishUsed(st) : Rules::FreeFor(cat, st, fx, e.outputId);
			if (free < e.qty) {
				if (messages) messages->push_back(std::format("No room for {} {} yet.", e.qty, cat.ItemName(e.outputId)));
				continue;
			}
			State::Add(e.isDish ? st.dishes : st.stock, e.outputId, e.stars, e.qty);
			if (cask) Taps::Fill(cat, st, e.outputId, e.stars, e.qty);
			else if (e.job && e.isDish) Kitchen::AddWarm(cat, fx, e.outputId, e.stars, e.qty, now);   // straight from the pot: warm
			if (e.job) Story::Emit("EV_JOB_PICKUP", { { "station", e.station } });
			if (messages)
				messages->push_back(e.job ? std::format("Picked up {} {} ({}).", e.qty, cat.ItemName(e.outputId), Stars(e.stars))
										  : std::format("{} {} ({}) finished aging.", e.qty, cat.ItemName(e.outputId), Stars(e.stars)));
			collected += e.qty;
			st.aging.erase(st.aging.begin() + i);
		}
		if (collected) st.Touch();
		return collected;
	}

	json BuildInit(const std::string& station, const std::string& device)
	{
		Water::Tick();   // 14.12.2026: the kitchen water cask (first use: full) before the stock is shown
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		Rules::EnsureStarted(*cat, st);
		auto fx = Rules::ComputeEffects(*cat, st);
		int  level = st.Level(Skill::kCooking);

		json j;
		j["v"] = 1;
		j["input"] = { { "device", device.empty() ? "kbm" : device } };
		j["station"] = station;
		if (IsJobStation(station))
			j["stationUse"] = { { "used", JobsAt(st, station) }, { "places", StationPlaces(fx, station) }, { "batch", StationBatch(fx, station) } };
		j["stationName"] = station.empty() ? "Kitchen" : cat->StationName(station);
		j["stationsUnlocked"] = fx.stations;
		{
			std::map<std::string, int> need, wish;
			j["service"] = Restaurant::ServiceDemand(*cat, st, need, wish);   // 14.12.2026: only open orders can be cooked for
			j["tickets"] = Restaurant::OpenTickets(*cat, st, station);       // 14.12.2026: order tickets (concept 3.4)
		}
		json stations = json::array();
		for (auto& s : cat->stations) stations.push_back({ { "id", s.id }, { "name", s.name } });
		j["stations"] = stations;
		j["player"] = PlayerJson(*cat, st);
		j["limits"] = LimitsJson(*cat, st, fx);
		j["kitchen"] = { { "qualityBonus", fx.kitchenQualityBonus }, { "failMult", fx.failChanceMult }, { "optionalBonusMult", fx.optionalSlotBonusMult } };
		json tiers = json::array();
		for (auto& t : cat->tiers) tiers.push_back({ { "tier", t.tier }, { "name", t.name }, { "minLevel", t.minLevel }, { "unlocked", level >= t.minLevel } });
		j["tiers"] = tiers;
		json cats = json::array();
		for (auto& c : cat->categories) cats.push_back({ { "id", c.id }, { "name", c.name } });
		j["categories"] = cats;
		json items = json::object();
		for (auto& id : cat->itemOrder) {
			auto& it = cat->items.at(id);
			if (it.kind != ItemKind::kIngredient) continue;
			items[id] = { { "name", it.name }, { "category", it.category }, { "value", it.baseValue }, { "rarity", it.rarity } };
		}
		j["items"] = items;
		j["groups"] = cat->groups;
		j["stock"] = StockJson(*cat, st);
		j["dishStock"] = DishStockJson(st);
		j["spoil"] = SpoilJson(st, false);
		j["dishSpoil"] = SpoilJson(st, true);
		json dishes = json::array();
		for (auto& id : cat->dishOrder) {
			auto& d = cat->dishes.at(id);
			auto  reason = LockReason(*cat, st, fx, d, station);
			json  slots = json::array();
			json  prices = json::array();   // 14.12.2026: gold per star (priceByStar), 1 star capped at 10
			for (int s = 1; s <= kStars; ++s) prices.push_back(s <= 1 ? (std::min)(cat->DishPrice(d, s), 10.0) : cat->DishPrice(d, s));
			for (auto& s : d.slots)
				slots.push_back({ { "slot", s.index }, { "accepts", s.acceptsRaw }, { "options", s.options }, { "qty", s.qty }, { "role", s.role }, { "weight", s.weight }, { "optional", s.optional } });
			dishes.push_back({ { "id", d.id }, { "name", d.name }, { "tier", d.tier }, { "category", d.category }, { "minCookingLevel", d.minLevel },
				{ "difficulty", d.difficulty }, { "station", d.station }, { "stationName", cat->StationName(d.station) }, { "cookMinutes", d.cookMinutes },
				{ "agingHours", d.agingHours }, { "outputQty", d.outputQty }, { "outputId", d.outputId }, { "outputIsDish", d.outputIsDish },
				{ "xpPerCook", d.xpPerCook }, { "basePriceGold", d.basePriceGold }, { "prices", prices }, { "courseType", d.courseType }, { "baseReputation", d.baseReputation }, { "sellable", d.sellable },
				{ "requiresScroll", d.requiresScroll }, { "legend", d.legend }, { "locked", !reason.empty() }, { "lockReason", reason.empty() ? json(nullptr) : json(reason) },
				{ "maxCookable", MaxCookable(*cat, st, d) }, { "slots", slots } });
		}
		j["dishes"] = dishes;
		j["aging"] = AgingJson(*cat, st);
		json prefs = st.prefs.is_object() ? st.prefs : json::object();
		j["prefs"] = { { "lastTier", prefs.value("lastTier", 1) }, { "lastCategory", prefs.value("lastCategory", "all") }, { "sort", prefs.value("sort", "level") },
			{ "onlyCookable", prefs.value("onlyCookable", false) }, { "show", prefs.value("show", std::string{}) }, { "chip", prefs.value("chip", std::string("all")) }, { "distribution", prefs.value("distribution", "even") }, { "lastDish", prefs.value("lastDish", "") } };
		return j;
	}

	json BuildStockUpdate(const std::string& station)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto fx = Rules::ComputeEffects(*cat, st);
		json j;
		j["v"] = 1;
		j["stock"] = StockJson(*cat, st);
		j["dishStock"] = DishStockJson(st);
		j["spoil"] = SpoilJson(st, false);
		j["dishSpoil"] = SpoilJson(st, true);
		j["limits"] = LimitsJson(*cat, st, fx);
		j["player"] = PlayerJson(*cat, st);
		j["aging"] = AgingJson(*cat, st);
		j["tickets"] = Restaurant::OpenTickets(*cat, st, station);
		if (IsJobStation(station))
			j["stationUse"] = { { "used", JobsAt(st, station) }, { "places", StationPlaces(fx, station) }, { "batch", StationBatch(fx, station) } };
		int level = st.Level(Skill::kCooking);
		json tiers = json::array();
		for (auto& t : cat->tiers) tiers.push_back({ { "tier", t.tier }, { "name", t.name }, { "minLevel", t.minLevel }, { "unlocked", level >= t.minLevel } });
		j["tiers"] = tiers;
		json ds = json::array();
		for (auto& id : cat->dishOrder) ds.push_back(DishStateJson(*cat, st, fx, cat->dishes.at(id), station));
		j["dishes"] = ds;
		return j;
	}

	json Preview(const Request& r, const std::string& station)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto fx = Rules::ComputeEffects(*cat, st);
		auto v = Validate(*cat, st, fx, r, station);
		json j;
		j["v"] = 1;
		j["requestId"] = r.requestId;
		j["valid"] = v.valid;
		j["errors"] = v.errors;
		j["sigma"] = kSigma;
		std::array<double, kStars> dist{};
		if (!v.dish || !v.structural) {
			j["ingredientScore"] = 0.0;
			j["mu"] = 0.0;
			j["cap"] = 0;
			j["distribution"] = dist;
			j["failChance"] = 0.0;
			j["xpEstimate"] = 0;
			j["gameMinutes"] = v.dish ? std::round(BatchMinutes(*v.dish, (std::max)(1, r.quantity))) : 0.0;
			j["portions"] = v.dish ? v.dish->outputQty * (std::max)(1, r.quantity) : 0;
			j["perBatch"] = json::array();
			j["repEstimate"] = 0.0;
			j["goldEstimate"] = 0.0;
			return j;
		}
		const Dish& d = *v.dish;
		int    q = (std::max)(1, r.quantity);
		int    level = st.Level(Skill::kCooking);
		double fail = FailChance(d, level, fx);
		double atten = Attenuation(d, level);
		double xpMult = Rules::CookingXpMult();
		auto   batches = SplitBatches(v, q, r.bestFirst);
		double scoreSum = 0.0, muSum = 0.0, xp = 0.0;
		int    capMax = 1;
		json   per = json::array();
		for (int b = 0; b < q; ++b) {
			auto c = CalcBatch(v, batches[b], d, level, fx);
			auto p = Rng::StarDistribution(c.mu, kSigma, c.cap);
			for (int s = 0; s < kStars; ++s) dist[s] += p[s] / q;
			double ex = 0.0;
			for (int s = 0; s < kStars; ++s) ex += p[s] * cat->starXp[s];
			xp += ((1.0 - fail) * ex + fail * kFailXpFactor) * d.xpPerCook * atten * xpMult;
			scoreSum += c.score;
			muSum += c.mu;
			capMax = (std::max)(capMax, c.cap);
			per.push_back({ { "batch", b + 1 }, { "mu", std::round(c.mu * 100.0) / 100.0 }, { "cap", c.cap } });
		}
		double rep = 0.0, gold = 0.0;
		for (int s = 0; s < kStars; ++s) {
			rep += dist[s] * d.baseReputation * cat->starRep[s];
			gold += dist[s] * cat->DishPrice(d, s + 1);
		}
		j["ingredientScore"] = std::round(scoreSum / q * 100.0) / 100.0;
		j["mu"] = std::round(muSum / q * 100.0) / 100.0;
		j["cap"] = capMax;
		j["distribution"] = dist;
		j["failChance"] = fail;
		j["xpEstimate"] = std::round(xp);
		j["gameMinutes"] = std::round(BatchMinutes(d, q));
		j["portions"] = d.outputQty * q;
		j["perBatch"] = per;
		j["repEstimate"] = std::round(rep * 10.0) / 10.0;
		j["goldEstimate"] = std::round(gold);
		return j;
	}

	json Cook(const Request& r, const std::string& station, bool& ok)
	{
		ok = false;
		if (g_busy.exchange(true)) return { { "v", 1 }, { "requestId", r.requestId }, { "code", "BUSY" }, { "message", "Already cooking." } };
		struct Reset
		{
			~Reset() { g_busy = false; }
		} reset;

		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto fx = Rules::ComputeEffects(*cat, st);
		auto v = Validate(*cat, st, fx, r, station);
		if (!v.valid || !v.dish) {
			std::string msg;
			for (auto& e : v.errors) msg += (msg.empty() ? "" : " ") + e;
			if (v.code == "STOCK_CHANGED") msg = "Your stock changed. Please review the recipe. " + msg;
			return { { "v", 1 }, { "requestId", r.requestId }, { "code", v.code.empty() ? "INVALID_ALLOCATION" : v.code }, { "message", msg } };
		}
		const Dish& d = *v.dish;
		if (d.agingHours > 0.0 && UsesCask(d)) {
			auto pool = CaskPool(d.station);
			int used = CasksUsed(st, pool), cap = CaskSlots(fx, pool);
			if (used >= cap) {
				Story::Emit("EV_CASKS_FULL", { { "used", used } });
				return { { "v", 1 }, { "requestId", r.requestId }, { "code", "CASKS_FULL" },
					{ "message", std::format("All casks in the cellar are in use ({}/{}). Collect a finished batch or buy more casks at the cellar architect's table.", used, cap) } };
			}
		}
		int    q = r.quantity;
		int    level = st.Level(Skill::kCooking);
		double fail = FailChance(d, level, fx);
		double atten = Attenuation(d, level);
		double xpMult = Rules::CookingXpMult();
		auto   batches = SplitBatches(v, q, r.bestFirst);

		// 1) take the ingredients (validated above, so this cannot fail)
		for (auto& [key, n] : v.use) State::Remove(st.stock, key.first, key.second, n);
		// block 7: Leftover Magic - now and then one unit of one ingredient stays in the pantry
		std::string leftover;
		if (!v.use.empty() && Skills::RankOf(st, "leftover_magic") > 0 && Rng::Chance(Skills::Val("leftover_magic", "chance", 0.1))) {
			auto it = v.use.begin();
			std::advance(it, Rng::Range(0, static_cast<int>(v.use.size()) - 1));
			State::Add(st.stock, it->first.first, it->first.second, 1);
			leftover = cat->ItemName(it->first.first);
			Game::Notify(std::format("Leftover magic: one {} stays in your pantry.", leftover));
		}
		State::Prune(st.stock);

		// 2) roll every batch (one batch = one pot, all its portions share the star)
		StarCounts produced{}, burnt{};
		double     xp = 0.0;
		json       bj = json::array();
		int        failedRuns = 0;
		for (int b = 0; b < q; ++b) {
			auto c = CalcBatch(v, batches[b], d, level, fx);
			if (Rng::Chance(fail)) {
				burnt[0] += 1;
				++failedRuns;
				xp += kFailXpFactor * d.xpPerCook * atten * xpMult;
				bj.push_back({ { "batch", b + 1 }, { "stars", 0 }, { "failed", true }, { "portions", 0 } });
			} else {
				int s = Rng::RollStar(c.mu, kSigma, c.cap);
				if (Skills::RankOf(st, "master_chef") > 0) {   // block 7: Master Chef - only 4-star and better ingredients: one star better
					int mn = kStars;
					bool any = false;
					for (auto& slot : batches[b])
						for (int x : slot) { mn = (std::min)(mn, x); any = true; }
					if (any && mn >= 4) s = (std::min)(kStars, s + static_cast<int>(Skills::Val("master_chef", "bonus", 1)));
				}
				produced[s - 1] += d.outputQty;
				xp += d.xpPerCook * cat->starXp[s - 1] * atten * xpMult;
				bj.push_back({ { "batch", b + 1 }, { "stars", s }, { "failed", false }, { "portions", d.outputQty } });
			}
		}

		// 3) credit results (aging recipes go into the aging store with their star fixed now)
		double minutes = BatchMinutes(d, q);
		json   agingJson = nullptr;
		bool   anyProduced = false;
		for (auto v2 : produced) anyProduced |= v2 > 0;
		bool job = IsJobStation(d.station);
		std::uint32_t jobId = 0;
		if (job) {
			for (auto& e : st.aging) jobId = (std::max)(jobId, e.job);
			++jobId;
		}
		if ((d.agingHours > 0.0 || job) && anyProduced) {
			agingJson = json::array();
			double readyAt = Game::GameHours() + minutes / 60.0 + d.agingHours;
			for (int s = 1; s <= kStars; ++s) {
				if (produced[s - 1] <= 0) continue;
				st.aging.push_back({ d.id, d.outputId, d.outputIsDish, produced[s - 1], s, d.station, readyAt, jobId });
				agingJson.push_back({ { "id", d.outputId }, { "qty", produced[s - 1] }, { "stars", s }, { "station", d.station }, { "readyInMinutes", std::ceil((readyAt - Game::GameHours()) * 60.0) } });
			}
		} else {
			for (int s = 1; s <= kStars; ++s)
				if (produced[s - 1] > 0) {
					State::Add(d.outputIsDish ? st.dishes : st.stock, d.outputId, s, produced[s - 1]);
					if (d.outputIsDish) Kitchen::AddWarm(*cat, fx, d.outputId, s, produced[s - 1], Game::GameHours());   // 14.12.: fresh = warm
				}
		}
		if (burnt[0] > 0) State::Add(st.stock, kBurnt, 1, burnt[0]);

		// 4) XP, stats, clock
		auto up = Rules::AddXP(*cat, st, Skill::kCooking, xp, false);
		st.stats.cookRuns += q;
		st.stats.failedRuns += failedRuns;
		int portions = 0;
		for (auto n : produced) portions += n;
		st.stats.portionsCooked += portions;
		st.Touch();
		Story::Emit("EV_COOK", { { "recipe", d.id }, { "portions", portions }, { "station", d.station }, { "dish", d.outputIsDish }, { "prep", d.id.starts_with("prep_") } });
		if (d.agingHours > 0.0 && UsesCask(d)) Story::Emit("EV_CASK_START", { { "recipe", d.id } });

		json res;
		res["v"] = 1;
		res["requestId"] = r.requestId;
		res["ok"] = true;
		res["dishId"] = d.id;
		res["dishName"] = d.name;
		res["quantity"] = q;
		res["batches"] = bj;
		if (d.agingHours > 0.0 || job) res["produced"] = { { "id", d.outputId }, { "name", cat->ItemName(d.outputId) }, { "type", d.outputIsDish ? "dish" : "ingredient" }, { "byStar", StarCounts{} } };
		else res["produced"] = { { "id", d.outputId }, { "name", cat->ItemName(d.outputId) }, { "type", d.outputIsDish ? "dish" : "ingredient" }, { "byStar", produced } };
		res["byproducts"] = burnt[0] > 0 ? json{ { kBurnt, burnt } } : json::object();
		res["xpGained"] = std::round(xp);
		if (up) {
			json newDishes = json::array(), names = json::array();
			for (auto& id : cat->dishOrder) {
				auto& nd = cat->dishes.at(id);
				if (nd.minLevel > up->from && nd.minLevel <= up->to && Rules::RecipeKnown(st, nd)) {
					newDishes.push_back(nd.id);
					names.push_back(nd.name);
				}
			}
			res["levelUp"] = { { "from", up->from }, { "to", up->to }, { "newDishes", newDishes }, { "newDishNames", names } };
		} else {
			res["levelUp"] = nullptr;
		}
		res["gameMinutesPassed"] = job ? 0.0 : std::round(minutes);
		res["job"] = job;
		if (job) res["stationName"] = cat->StationName(d.station);
		res["aging"] = agingJson;
		res["player"] = PlayerJson(*cat, st);
		Rules::SyncGlobals(*cat, st);
		logger::info("cooked {} x{}: produced {}/{}/{}/{}/{} burnt {} xp {:.1f}", d.id, q, produced[0], produced[1], produced[2], produced[3], produced[4], burnt[0], xp);
		if (!job) Game::AdvanceMinutes(minutes);   // kitchen stations run in the background (no time skip)
		ok = true;
		return res;
	}
}
