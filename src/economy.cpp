#include "forestprog.h"
#include "story.h"
#include "skills.h"
#include "economy.h"
#include "staff.h"
#include "forest.h"
#include "util.h"
#include "taps.h"

namespace DIS
{
	namespace
	{
		// "fisher_gloves_2" -> ("fisher_gloves", 2); "spice_rack" -> ("spice_rack", 0)
		std::pair<std::string, int> Family(const std::string& id)
		{
			auto p = id.find_last_of('_');
			if (p != std::string::npos && p + 1 < id.size() && std::all_of(id.begin() + p + 1, id.end(), [](unsigned char c) { return std::isdigit(c); }))
				return { id.substr(0, p), std::stoi(id.substr(p + 1)) };
			return { id, 0 };
		}

		bool EndsWith(const std::string& s, std::string_view suf) { return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0; }

		struct GlobalRefs
		{
			RE::TESGlobal* axeDamage{ nullptr };
			RE::TESGlobal* forestLevel{ nullptr };
			RE::TESGlobal* forestBonusDrops{ nullptr };
			RE::TESGlobal* fish[4]{};
			RE::TESGlobal* cookingXpMult{ nullptr };
			RE::TESGlobal* gatherXpMult{ nullptr };
			RE::TESGlobal* cookingLevel{ nullptr };
			RE::TESGlobal* gardenLevel{ nullptr };
			RE::TESGlobal* reputation{ nullptr };
			RE::TESGlobal* renownRank{ nullptr };
			RE::TESGlobal* houseStage{ nullptr };
			RE::TESGlobal* nightForestOpen{ nullptr };
		} g_globals;

		constexpr const char* kPlugin = "deliciousinskyrim.esp";

		void SetG(RE::TESGlobal* g, float v)
		{
			if (g) g->value = v;
		}
	}

	std::string DescribeGain(const Catalog& cat, const std::string& id, const StarCounts& byStar, const State* st)
	{
		int total = 0, kinds = 0, only = 0;
		for (int s = 1; s <= kStars; ++s)
			if (byStar[s - 1] > 0) {
				total += byStar[s - 1];
				++kinds;
				only = s;
			}
		if (total == 0) return {};
		// toast format (user 10.12.2026): "Fieldstone +1 . Storage 266/300" (kDot = middle dot) - name first, amount, optional stars, store fill used/total
		std::string out = std::format("{} +{}", cat.ItemName(id), total);
		auto        item = cat.FindItem(id);
		if (!(item && item->noStars)) {
			if (kinds == 1) out += std::format(" ({})", Stars(only));
			else {
				std::string parts;
				for (int s = kStars; s >= 1; --s)
					if (byStar[s - 1] > 0) parts += std::format("{}{}x {}", parts.empty() ? "" : ", ", byStar[s - 1], Stars(s));
				out += " (" + parts + ")";
			}
		}
		if (st) out += StorageNote(cat, *st, id);
		return out;
	}

	std::string StorageNote(const Catalog& cat, const State& st, const std::string& id)
	{
		auto item = cat.FindItem(id);
		if (!item) return {};
		if (Rules::StoreOf(cat, id) != Store::kNone) {
			auto fx = Rules::ComputeEffects(cat, st);
			return std::format("{}Storage {}/{}", kDot, Rules::StoreUsed(cat, st, id), Rules::StoreCapacity(fx, cat, id));
		}
		if (item->store == "essence") return std::format("{}Total {}", kDot, State::Total(st.stock, id));
		return {};
	}

	namespace Rules
	{
		const Catalog::TerraceStone* Terrace(const Catalog& cat, const State& st)
		{
			if (cat.terraceStones.empty() || !st.upgrades.contains(cat.terraceUpgrade)) return nullptr;
			auto id = st.flags.is_object() ? st.flags.value("terrace", std::string()) : std::string();
			for (auto& s : cat.terraceStones)
				if (s.id == id) return &s;
			return &cat.terraceStones.front();
		}

		Effects ComputeEffects(const Catalog& cat, const State& st)
		{
			Effects fx;
			std::map<std::string, std::pair<int, const Upgrade*>> top;
			for (auto& id : st.upgrades) {
				auto u = cat.FindUpgrade(id);
				if (!u) continue;
				auto [fam, stage] = Family(id);
				auto& t = top[fam];
				if (!t.second || stage > t.first) t = { stage, u };
				// sets come from every purchased stage
				for (auto& [k, v] : u->effects.items()) {
					if (k == "station" && v.is_string()) fx.stations.insert(v.get<std::string>());
					else if (k == "unlocks" && v.is_array()) {
						for (auto& x : v)
							if (x.is_string()) fx.unlocks.insert(x.get<std::string>());
					} else if (k == "enables" && v.is_string()) fx.enables.insert(v.get<std::string>());
					else if (k == "unlockDungeon" && v.is_string()) fx.unlocks.insert("dungeon:" + v.get<std::string>());
				}
			}
			std::map<std::string, double> sum, prod, mx;
			for (auto& [fam, t] : top) {
				if (fam == "house") fx.houseStage = (std::max)(fx.houseStage, t.first);
				for (auto& [k, v] : t.second->effects.items()) {
					if (!v.is_number()) continue;
					double x = v.get<double>();
					if (EndsWith(k, "Bonus")) sum[k] += x;
					else if (EndsWith(k, "Mult")) prod.try_emplace(k, 1.0).first->second *= x;
					else {
						auto [it, fresh] = mx.try_emplace(k, x);
						if (!fresh) it->second = (std::max)(it->second, x);
					}
				}
			}
			for (auto& m : { &sum, &prod, &mx })
				for (auto& [k, v] : *m) fx.numbers[k] = v;

			auto num = [&](const char* k, double def) {
				auto it = fx.numbers.find(k);
				return it != fx.numbers.end() ? it->second : def;
			};
			fx.batchMax = (std::max)(5, static_cast<int>(num("batchMax", 5)));
			fx.pantryCapacity = (std::max)(500, static_cast<int>(num("pantryCapacity", 500)));   // 15.12.2026: start pantry 500 (was 300)
			fx.pantryCapacity += static_cast<int>(num("pantryExtraBonus", 0.0));   // 14.12.2026: fruit barrels of the cellar expansion
			auto base = [&](const char* k, double def) {
				auto it = cat.storageBase.find(k);
				return static_cast<int>(it != cat.storageBase.end() ? it->second : def);
			};
			fx.woodCapacityPerType = (std::max)(base("woodCapacityPerType", 60), static_cast<int>(num("woodCapacityPerType", 0)));
			fx.oreCapacityPerType = (std::max)(base("oreCapacityPerType", 30), static_cast<int>(num("oreCapacityPerType", 0)));
			fx.ingotCapacityPerType = (std::max)(base("ingotCapacityPerType", 15), static_cast<int>(num("ingotCapacityPerType", 0)));
			fx.stoneCapacityPerType = (std::max)(base("stoneCapacityPerType", 40), static_cast<int>(num("stoneCapacityPerType", 0)));
			fx.blockCapacityPerType = (std::max)(base("blockCapacityPerType", 20), static_cast<int>(num("blockCapacityPerType", 0)));
			if (auto t = Terrace(cat, st)) {   // bonus of the terrace stone
				fx.woodCapacityPerType = static_cast<int>(std::lround(fx.woodCapacityPerType * t->woodMult));
				fx.stoneCapacityPerType = static_cast<int>(std::lround(fx.stoneCapacityPerType * t->stoneMult));
				fx.blockCapacityPerType = static_cast<int>(std::lround(fx.blockCapacityPerType * t->stoneMult));
			}
			fx.materialCapacity = (std::max)(200, static_cast<int>(num("materialCapacity", 200)));
			fx.dishCapacity = (std::max)(60, static_cast<int>(num("dishCapacity", 60)));
			fx.stationsMax = (std::max)(3, static_cast<int>(num("stationsMax", 3)));
			fx.kitchenQualityBonus = num("kitchenQualityBonus", 0.0);
			fx.failChanceMult = num("failChanceMult", 1.0);
			fx.optionalSlotBonusMult = num("optionalSlotBonusMult", 1.0);
			fx.axeTier = std::clamp(static_cast<int>(num("axeTier", 1)), 1, 4);
			fx.axeDamage = num("axeDamage", cat.AxeForTier(fx.axeTier).damage);
			fx.woodcuttingQualityBonus = num("woodcuttingQualityBonus", cat.AxeForTier(fx.axeTier).qualityBonus);
			fx.fishingCatchBonus = num("fishingCatchBonus", 0.0);
			fx.fishingQualityBonus = num("fishingQualityBonus", 0.0);
			fx.huntingQualityBonus = num("huntingQualityBonus", 0.0);
			fx.foragingQualityBonus = num("foragingQualityBonus", 0.0);
			fx.meatYieldBonus = static_cast<int>(num("meatYieldBonus", 0.0));
			fx.forageYieldBonus = static_cast<int>(num("forageYieldBonus", 0.0));
			fx.markerFillBonus = num("markerFillBonus", 0.0);
			fx.regenDays = num("regenDays", 3.0);
			fx.zonesUnlocked = (std::max)(1, static_cast<int>(num("unlockZone", 1)));
			ForestProg::AddEffects(st, fx);  // phase C2a: Thornvale's forest upgrades (tvChance, tvYield, tvRegenCut, tvRich, tvHerds, tvWaters, tvEcho)
			Skills::AddEffects(st, fx);      // block 7: player skill tree (sk_<id> + fishing hooks)
			Staff::ApplyEffects(st, fx);   // 15.12.2026 hired staff (data/staff.json)
			return fx;
		}

		// ------------------------------------------------------------------------------------------- storage
		Store StoreOf(const Catalog& cat, const std::string& id)
		{
			auto it = cat.FindItem(id);
			if (!it) return Store::kNone;
			switch (it->kind) {
			case ItemKind::kIngredient:
				return it->category == "ice" ? Store::kIce : Store::kPantry;
			case ItemKind::kSeed:
				return Store::kPantry;
			case ItemKind::kWood:
				return Store::kWood;
			case ItemKind::kMaterial:
				if (it->store == "ore") return Store::kOre;
				if (it->store == "ingot") return Store::kIngot;
				if (it->store == "stone") return Store::kStone;
				if (it->store == "block") return Store::kBlock;
				if (it->store == "pantry") return Store::kPantry;
				if (it->store == "wood") return Store::kWood;
				if (it->store == "essence") return Store::kNone;  // correction 10.12.2026: forest essence has no storage limit (upgrade currency)
				return Store::kMaterial;
			default:
				return Store::kNone;
			}
		}

		const char* StoreName(Store s)
		{
			switch (s) {
			case Store::kPantry: return "Pantry";
			case Store::kWood: return "Wood shed";
			case Store::kMaterial: return "Material chest";
			case Store::kOre: return "Ore store";
			case Store::kIngot: return "Ore store";
			case Store::kStone: return "Stone yard";
			case Store::kBlock: return "Stone yard";
			case Store::kIce: return "Ice cellar";
			default: return "Store";
			}
		}

		int PantryUsed(const Catalog& cat, const State& st)
		{
			int used = 0;
			for (auto& [id, row] : st.stock)
				if (StoreOf(cat, id) == Store::kPantry)
					for (auto v : row) used += v;
			return used;
		}

		int DishUsed(const State& st)
		{
			int used = 0;
			for (auto& [id, row] : st.dishes)
				for (auto v : row) used += v;
			return (std::max)(0, used - Taps::Held(st));   // 19.12.2026: drinks in casks are not in the warming pass
		}

		int SatchelUsed(const State& st)
		{
			int used = 0;
			for (auto& [id, row] : st.satchel)
				for (auto v : row) used += v;
			return used;
		}

		int StoreUsed(const Catalog& cat, const State& st, const std::string& id)
		{
			switch (StoreOf(cat, id)) {
			case Store::kPantry:
				return PantryUsed(cat, st);
			case Store::kWood:
			case Store::kOre:
			case Store::kIngot:
			case Store::kStone:
			case Store::kBlock:
			case Store::kIce:
				return State::Total(st.stock, id);
			case Store::kMaterial:
				{
					int used = 0;
					for (auto& [mid, row] : st.stock)
						if (StoreOf(cat, mid) == Store::kMaterial)
							for (auto v : row) used += v;
					return used;
				}
			default:
				return 0;
			}
		}

		int StoreCapacity(const Effects& fx, const Catalog& cat, const std::string& id)
		{
			switch (StoreOf(cat, id)) {
			case Store::kPantry:
				return fx.pantryCapacity;
			case Store::kWood:
				return fx.woodCapacityPerType;
			case Store::kMaterial:
				return fx.materialCapacity;
			case Store::kOre:
				return fx.oreCapacityPerType;
			case Store::kIngot:
				return fx.ingotCapacityPerType;
			case Store::kStone:
				return fx.stoneCapacityPerType;
			case Store::kBlock:
				return fx.blockCapacityPerType;
			case Store::kIce:
				{
					auto it = fx.numbers.find("iceCapacity");
					return it != fx.numbers.end() ? static_cast<int>(it->second) : 0;
				}
			default:
				return (std::numeric_limits<int>::max)() / 4;
			}
		}

		int FreeFor(const Catalog& cat, const State& st, const Effects& fx, const std::string& id)
		{
			return (std::max)(0, StoreCapacity(fx, cat, id) - StoreUsed(cat, st, id));
		}

		StoreResult AddGathered(const Catalog& cat, State& st, const std::string& id, int star, int n)
		{
			StoreResult r;
			if (n <= 0) return r;
			auto item = cat.FindItem(id);
			if (item && item->noStars) star = 1;
			auto fx = ComputeEffects(cat, st);
			int free = StoreOf(cat, id) == Store::kNone ? n : FreeFor(cat, st, fx, id);
			int now = (std::min)(free, n);
			if (now > 0) State::Add(st.stock, id, star, now);
			// phase A (user 09.12.2026): no satchel buffering any more - a full store loses the rest
			r.stored = now;
			r.lost = n - now;
			if (r.lost > 0) Story::Emit("EV_STORE_FULL", { { "item", id }, { "lost", r.lost } });   // 18.12.: Lumi explains full stores once
			st.Touch();
			return r;
		}

		int LeatherStillNeeded(const Catalog& cat, const State& st)
		{
			std::string item = cat.leather.value("item", std::string("leather"));
			int need = 0;
			for (auto& [id, u] : cat.upgrades) {
				if (st.upgrades.contains(id)) continue;
				for (auto& m : u.materials)
					if (m.item == item) need += m.qty;
			}
			return need - State::Total(st.stock, item);
		}

		int MoveSatchelToStores(const Catalog& cat, State& st)
		{
			auto fx = ComputeEffects(cat, st);
			int moved = 0;
			for (auto& [id, row] : st.satchel) {
				for (int s = kStars; s >= 1; --s) {
					int have = row[s - 1];
					if (have <= 0) continue;
					int free = StoreOf(cat, id) == Store::kNone ? have : FreeFor(cat, st, fx, id);
					int n = (std::min)(free, have);
					if (n <= 0) continue;
					row[s - 1] -= n;
					State::Add(st.stock, id, s, n);
					moved += n;
				}
			}
			State::Prune(st.satchel);
			if (moved) st.Touch();
			return moved;
		}

		// ------------------------------------------------------------------------------------------- skills
		double XpToNext(const Catalog& cat, Skill s, int level) { return cat.GetCurve(SkillId(s)).ToNext(level); }
		int    MaxLevel(const Catalog& cat, Skill s) { return cat.GetCurve(SkillId(s)).maxLevel; }

		std::optional<LevelUp> AddXP(const Catalog& cat, State& st, Skill s, double xp, bool notify)
		{
			if (xp <= 0.0) return std::nullopt;
			auto& sk = st.SkillOf(s);
			int   maxL = MaxLevel(cat, s);
			if (sk.level >= maxL) {
				sk.xp = 0.0;
				return std::nullopt;
			}
			int from = sk.level;
			sk.xp += xp;
			while (sk.level < maxL) {
				double need = XpToNext(cat, s, sk.level);
				if (need <= 0.0 || sk.xp < need) break;
				sk.xp -= need;
				sk.level++;
			}
			if (sk.level >= maxL) sk.xp = 0.0;
			st.Touch();
			if (sk.level == from) return std::nullopt;
			if (notify) Game::Notify(std::format("{} increased to {}.", SkillName(s), sk.level));
			return LevelUp{ s, from, sk.level };
		}

		void SetLevel(const Catalog& cat, State& st, Skill s, int level)
		{
			auto& sk = st.SkillOf(s);
			sk.level = std::clamp(level, 1, MaxLevel(cat, s));
			sk.xp = 0.0;
			st.Touch();
		}

		double CookingXpMult() { return (g_globals.cookingXpMult && g_globals.cookingXpMult->value > 0.0f) ? g_globals.cookingXpMult->value : 1.0; }
		double GatherXpMult() { return (g_globals.gatherXpMult && g_globals.gatherXpMult->value > 0.0f) ? g_globals.gatherXpMult->value : 1.0; }

		// ------------------------------------------------------------------------------------------- reputation
		int RenownRank(const Catalog& cat, const State& st)
		{
			int rank = 1;
			for (auto& r : cat.renown)
				if (st.lifetimeReputation + 1e-6 >= r.lifetime) rank = (std::max)(rank, r.rank);
			return rank;
		}

		std::string RenownName(const Catalog& cat, int rank)
		{
			for (auto& r : cat.renown)
				if (r.rank == rank) return r.name;
			return std::format("Rank {}", rank);
		}

		void AddReputation(const Catalog& cat, State& st, double amount, bool notify)
		{
			if (amount == 0.0) return;
			int before = RenownRank(cat, st);
			st.reputation = (std::max)(0.0, st.reputation + amount);
			if (amount > 0.0) st.lifetimeReputation += amount;
			int after = RenownRank(cat, st);
			st.Touch();
			if (notify && after > before) Game::Notify(std::format("Your restaurant is now known as: {}", RenownName(cat, after)));
		}

		bool SpendReputation(State& st, double amount)
		{
			if (amount < 0.0 || st.reputation + 1e-6 < amount) return false;
			st.reputation -= amount;
			st.Touch();
			return true;
		}

		// ------------------------------------------------------------------------------------------- recipes
		bool RecipeKnown(const State& st, const Dish& d) { return !d.requiresScroll || st.recipesUnlocked.contains(d.id); }

		std::string RecipeLockReason(const Catalog& cat, const State& st, const Effects& fx, const Dish& d, const std::string& station)
		{
			if (!RecipeKnown(st, d)) {
				if (d.legend && d.legendUnlock == "story") return "Legend dish - Willa's last recipe, given at the end of the forest story";
				if (d.legend) {   // 14.12.2026: legend dishes are learned by owning their legendary ingredient
					std::string k;
					for (auto& x : d.legendKeys) k += (k.empty() ? "" : " or ") + cat.ItemName(x);
					return "Legend dish - learned when you own " + k;
				}
				return "Requires the recipe scroll";
			}
			if (st.Level(Skill::kCooking) < d.minLevel) return std::format("Requires Cooking Level {}", d.minLevel);
			if (!fx.stations.contains(d.station)) return std::format("Requires: {}", cat.StationName(d.station));
			if (!station.empty() && station != d.station) return std::format("Cook at the {}", cat.StationName(d.station));
			return {};
		}

		// ------------------------------------------------------------------------------------------- upgrades
		void Grant(State& st, const std::string& id)
		{
			st.upgrades.insert(id);
			st.Touch();
		}

		void EnsureStarted(const Catalog& cat, State& st)
		{
			// saves from before the stone terrace: whoever already has a station gets the terrace below it
			if (cat.FindUpgrade(cat.terraceUpgrade) && !st.upgrades.contains(cat.terraceUpgrade))
				for (auto& [id, u] : cat.upgrades)
					if (st.upgrades.contains(id) && std::find(u.prereqs.begin(), u.prereqs.end(), cat.terraceUpgrade) != u.prereqs.end()) {
						Grant(st, cat.terraceUpgrade);
						logger::info("stone terrace granted: {} was built before it existed", id);
						break;
					}
			// 14.12.2026: the hearth was split into pot stove and grill - old saves get the grill next to their hearth
			if (st.upgrades.contains("station_hearth") && cat.FindUpgrade("station_grill") && !st.upgrades.contains("station_grill")) {
				Grant(st, "station_grill");
				logger::info("station_grill granted: hearth split into pot stove + grill");
			}
			if (st.started) return;
			for (auto& id : cat.upgradeOrder) {
				auto& u = cat.upgrades.at(id);
				// 19.12.: obstacles (fallen giant: free, no prereqs) are felled in the forest, never handed out at the start
				if (u.prereqs.empty() && u.requiresLevels.empty() && u.costReputation <= 0.0 && u.costGold <= 0 && u.materials.empty() &&
					!u.effects.contains("obstacleHP"))
					st.upgrades.insert(id);
			}
			st.started = true;
			st.Touch();
			logger::info("new save: starting upgrades granted ({} total)", st.upgrades.size());
		}

		std::string UpgradeBlockReason(const Catalog& cat, State& st, const Upgrade& u, const Effects& fx, bool checkCosts)
		{
			if (st.upgrades.contains(u.id)) return "Already built.";
			if (auto g = ForestProg::GateBlockReason(st, u.id); !g.empty()) return g;  // phase C2a: zone gate prerequisites (obstacles, night lanterns)
			for (auto& r : u.prereqs)
				if (!st.upgrades.contains(r)) {
					auto ru = cat.FindUpgrade(r);
					return std::format("Requires: {}", ru ? ru->name : r);
				}
			for (auto& [k, v] : u.requiresLevels) {
				if (k == "renownRank") {
					if (RenownRank(cat, st) < v) return std::format("Requires renown rank {} ({})", v, RenownName(cat, v));
					continue;
				}
				auto sk = ParseSkill(k);
				if (sk && st.Level(*sk) < v) return std::format("Requires {} Level {}", SkillName(*sk), v);
			}
			if (u.effects.contains("station")) {
				int built = static_cast<int>(fx.stations.size());
				if (built >= fx.stationsMax) return "No room for another station - expand the house first.";
			}
			if (!checkCosts) return {};
			if (st.reputation + 1e-6 < u.costReputation) return std::format("Not enough reputation ({:.0f} needed)", u.costReputation);
			if (u.costGold > 0 && Game::PlayerGold() < u.costGold) return std::format("Not enough gold ({} needed)", u.costGold);
			for (auto& m : u.materials) {
				int have = 0;
				for (int s = m.minStars; s <= kStars; ++s) have += State::Count(st.stock, m.item, s);
				if (have < m.qty) return std::format("Not enough {} ({} needed{})", cat.ItemName(m.item), m.qty, m.minStars > 1 ? std::format(", at least {}", Stars(m.minStars)) : "");
			}
			return {};
		}

		bool Purchase(const Catalog& cat, State& st, const std::string& id, std::string& message)
		{
			auto u = cat.FindUpgrade(id);
			if (!u) {
				message = "Unknown upgrade.";
				return false;
			}
			auto fx = ComputeEffects(cat, st);
			message = UpgradeBlockReason(cat, st, *u, fx, true);
			if (!message.empty()) return false;
			if (u->costGold > 0 && !Game::RemovePlayerGold(u->costGold)) {
				message = "Not enough gold.";
				return false;
			}
			SpendReputation(st, u->costReputation);
			for (auto& m : u->materials) {
				int need = m.qty;
				for (int s = m.minStars; s <= kStars && need > 0; ++s) {  // cheapest qualifying stars first
					int take = (std::min)(need, State::Count(st.stock, m.item, s));
					State::Remove(st.stock, m.item, s, take);
					need -= take;
				}
			}
			State::Prune(st.stock);
			st.stats.goldSpent += u->costGold;
			Grant(st, id);
			message = std::format("{} is done.", u->name);
			logger::info("upgrade purchased: {}", id);
			return true;
		}

		// ------------------------------------------------------------------------------------------- globals
		void ResolveGlobals()
		{
			auto& g = g_globals;
			g.axeDamage = Game::FindGlobal("EE_axedamage", 0x014C5D, kPlugin);
			g.forestLevel = Game::FindGlobal("EE_forestlevel", 0x014C5E, kPlugin);
			g.forestBonusDrops = Game::FindGlobal("EE_forestbonusdrops", 0x014C5F, kPlugin);
			g.fish[0] = Game::FindGlobal("EE_fishcommon", 0x014C60, kPlugin);
			g.fish[1] = Game::FindGlobal("EE_fishrare", 0x014C61, kPlugin);
			g.fish[2] = Game::FindGlobal("EE_fishepic", 0x014C62, kPlugin);
			g.fish[3] = Game::FindGlobal("EE_fishlegendary", 0x014C63, kPlugin);
			g.cookingXpMult = Game::FindGlobal("EE_cookingxpmult");
			g.gatherXpMult = Game::FindGlobal("EE_gatherxpmult");
			g.cookingLevel = Game::FindGlobal("EE_cookinglevel");
			g.gardenLevel = Game::FindGlobal("EE_gardenlevel");
			g.reputation = Game::FindGlobal("EE_reputation");
			g.renownRank = Game::FindGlobal("EE_renownrank");
			g.houseStage = Game::FindGlobal("EE_housestage");
			g.nightForestOpen = Game::FindGlobal("EE_nightforestopen");
			int found = 0, total = 0;
			for (auto* p : { g.axeDamage, g.forestLevel, g.forestBonusDrops, g.fish[0], g.fish[1], g.fish[2], g.fish[3] }) {
				++total;
				found += p ? 1 : 0;
			}
			logger::info("globals of {}: {}/{} found (optional new globals: xpmult {}/{}, mirrors {}{}{}{}{}{})", kPlugin, found, total,
				g.cookingXpMult ? 1 : 0, g.gatherXpMult ? 1 : 0, g.cookingLevel ? "C" : "-", g.gardenLevel ? "G" : "-", g.reputation ? "R" : "-",
				g.renownRank ? "N" : "-", g.houseStage ? "H" : "-", g.nightForestOpen ? "L" : "-");
		}

		void SyncGlobals(const Catalog& cat, const State& st)
		{
			auto fx = ComputeEffects(cat, st);
			int fl = st.Level(Skill::kForest);
			SetG(g_globals.axeDamage, static_cast<float>(fx.axeDamage));
			SetG(g_globals.forestLevel, static_cast<float>(fl));
			SetG(g_globals.forestBonusDrops, static_cast<float>(5.0 + 0.75 * fl));
			// fish rarity shares in per mille (river, zone 1, day) - display only
			static const char* kRar[4] = { "common", "rare", "epic", "legendary" };
			double w[4]{}, total = 0.0;
			auto t = cat.tables.find("fish_river");
			if (t != cat.tables.end()) {
				for (auto& e : t->second) {
					if (e.nightOnly || fl < e.minForestLevel) continue;
					double x = (std::max)(0.0, e.baseWeight + e.weightPerLevel * (fl - e.minForestLevel)) * e.zoneMult[0];
					int r = 0;
					for (int i = 0; i < 4; ++i)
						if (e.rarity == kRar[i]) r = i;
					if (e.rarity == "uncommon") r = 0;
					w[r] += x;
					total += x;
				}
			}
			for (int i = 0; i < 4; ++i) SetG(g_globals.fish[i], total > 0.0 ? static_cast<float>(std::round(1000.0 * w[i] / total)) : 0.0f);
			SetG(g_globals.cookingLevel, static_cast<float>(st.Level(Skill::kCooking)));
			SetG(g_globals.gardenLevel, static_cast<float>(st.Level(Skill::kGarden)));
			SetG(g_globals.reputation, static_cast<float>(st.reputation));
			SetG(g_globals.renownRank, static_cast<float>(RenownRank(cat, st)));
			SetG(g_globals.houseStage, static_cast<float>(fx.houseStage));
			SetG(g_globals.nightForestOpen, fx.unlocks.contains("night_forest") ? 1.0f : 0.0f);
			Forest::ApplyGlobals(cat, fx);  // EE_RSF_*, zone-open globals, axe tier, gates
		}

		// ------------------------------------------------------------------------------------------- vanilla bridge
		// closed economy (user rule 09.12.2026): Skyrim items are never booked into the Delicious stock and Delicious never hands any out
		// (12.12.: the links to Skyrim food are gone from the data, too). Kept as a native because old scripts may still call it.
		int StoreVanillaItems(const Catalog&, State&, RE::TESObjectREFR*, std::string& message)
		{
			message = "Delicious uses only its own ingredients - vanilla food cannot be stored.";
			return 0;
		}
	}
}
