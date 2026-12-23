#include "gathering.h"
#include "forestprog.h"
#include "config.h"
#include "util.h"
#include "skills.h"
#include "garden.h"
#include "espindex.h"

namespace DIS::Gather
{
	namespace
	{
		constexpr double kCleanKillBonus = 0.30;
		constexpr double kObstacleToolDamage = 60.0;  // quarry hammer / brush hook per hit

		double ToolBonus(const Effects& fx, Skill s)
		{
			switch (s) {
			case Skill::kFishing:
				return fx.fishingQualityBonus;
			case Skill::kHunting:
				return fx.huntingQualityBonus;
			case Skill::kForaging:
				return fx.foragingQualityBonus;
			case Skill::kWoodcutting:
				return fx.woodcuttingQualityBonus;
			default:
				return 0.0;
			}
		}

		std::string RarityOfItem(const Catalog& cat, const std::string& id)
		{
			auto it = cat.FindItem(id);
			return it ? it->rarity : "common";
		}

		// books units with individually rolled stars; returns the per-star result
		StarCounts RollAndStore(const Catalog& cat, State& st, const std::string& id, int count, double mu, double sigma, StoreResult& sr, int up = 0)
		{
			StarCounts by{};
			for (int i = 0; i < count; ++i) by[(std::min)(kStars, Rng::RollStar(mu, sigma) + up) - 1]++;
			for (int s = 1; s <= kStars; ++s) {
				if (by[s - 1] <= 0) continue;
				auto r = Rules::AddGathered(cat, st, id, s, by[s - 1]);
				sr.stored += r.stored;
				sr.satchel += r.satchel;
				sr.lost += r.lost;
				sr.physical += r.physical;
			}
			st.stats.gatheredUnits += count;
			return by;
		}

		std::string StoreNote(const StoreResult& sr)
		{
			std::string out;
			if (sr.lost > 0) out += std::format("\nStorage full: {} lost.", sr.lost);  // own toast line (warning)
			return out;
		}

		void GiveXP(const Catalog& cat, State& st, Skill s, double skillXp, double forestXp)
		{
			bool notify = Config::Get().notifications;
			if (skillXp > 0.0) Rules::AddXP(cat, st, s, skillXp * Rules::GatherXpMult(), notify);
			if (forestXp > 0.0) Rules::AddXP(cat, st, Skill::kForest, forestXp, notify);
			Rules::SyncGlobals(cat, st);
		}

		double SpawnWeight(const Catalog& cat, const SpawnEntry& e, int forestLevel, int zone, bool night)
		{
			if (forestLevel < e.minForestLevel) return 0.0;
			if (e.nightOnly && !night) return 0.0;
			if (e.dayOnly && night) return 0.0;
			int    z = std::clamp(zone, 1, 4);
			double w = (std::max)(0.0, e.baseWeight + e.weightPerLevel * (forestLevel - e.minForestLevel)) * e.zoneMult[z - 1] *
			           (1.0 + cat.gather.zoneRareBonus * (z - 1) * e.zoneRareFactor);
			if (night && !e.nightOnly) w *= cat.gather.nightDayResourceMult;
			return w;
		}

		std::string RandomWildSeed(const Catalog& cat, int forestLevel, bool nightPod)
		{
			std::vector<const WildSeed*> pool;
			std::vector<double>          w;
			for (int pass = 0; pass < 2 && pool.empty(); ++pass) {
				for (auto& s : cat.wildSeeds) {
					if (s.minForestLevel > forestLevel) continue;
					if (pass == 0 && nightPod != s.nightOnly) continue;  // night pods prefer night seeds
					pool.push_back(&s);
					w.push_back(s.weight);
				}
			}
			int i = Rng::Weighted(w);
			return i >= 0 ? pool[i]->seedId : std::string{};
		}

		std::string Join(const std::vector<std::string>& parts, const char* sep = "\n")  // one toast per gain
		{
			std::string s;
			for (auto& p : parts)
				if (!p.empty()) s += (s.empty() ? "" : sep) + p;
			return s;
		}
	}

	double QualityMu(const Catalog& cat, State& st, const Effects& fx, Skill skill, const std::string& rarity, int zone, bool night, double extra)
	{
		int  z = std::clamp(zone, 1, 4);
		auto rs = cat.gather.rarityShift.find(rarity);
		return 1.0 + 0.15 * (st.Level(skill) - 1) + ToolBonus(fx, skill) + cat.gather.zoneBonus[z - 1] + (night ? cat.gather.nightBonus : 0.0) +
		       (rs != cat.gather.rarityShift.end() ? rs->second : 0.0) + extra;
	}

	bool HasStorageRoom(const std::string& id, int count)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto fx = Rules::ComputeEffects(*cat, st);
		// accepts item ids and also forage node / fish species / animal ids (their main product counts)
		std::string itemId = id;
		if (auto node = cat->FindForageNode(id); node && !node->gives.empty()) itemId = node->gives.front().item;
		else if (auto f = cat->fish.find(id); f != cat->fish.end()) itemId = f->second.ingredient;
		else if (auto a = cat->animals.find(id); a != cat->animals.end()) {
			for (auto& d : a->second.drops)
				if (auto it = cat->FindItem(d.item); it && it->kind != ItemKind::kLoot) {
					itemId = d.item;
					break;
				}
		}
		if (itemId.starts_with("seed_random")) return Rules::PantryUsed(*cat, st) < fx.pantryCapacity;
		if (Rules::StoreOf(*cat, itemId) == Store::kNone) return true;
		return Rules::FreeFor(*cat, st, fx, itemId) >= (std::max)(1, count);
	}

	std::string GatherItem(Skill skill, const std::string& itemId, int count, int zone, bool night, double extraMu, double skillXp, double forestXp)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		if (!cat->FindItem(itemId)) {
			logger::warn("Gather: unknown item '{}'", itemId);
			return std::format("Unknown item id '{}' (see DeliciousCore.log).", itemId);
		}
		Rules::EnsureStarted(*cat, st);
		auto fx = Rules::ComputeEffects(*cat, st);
		double mu = QualityMu(*cat, st, fx, skill, RarityOfItem(*cat, itemId), zone, night, extraMu);
		StoreResult sr;
		auto by = RollAndStore(*cat, st, itemId, (std::max)(1, count), mu, cat->gather.sigma, sr);
		GiveXP(*cat, st, skill, skillXp, forestXp);
		return DescribeGain(*cat, itemId, by, &st) + StoreNote(sr);
	}

	std::string HarvestForageNode(const std::string& nodeId, int zone, bool night)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto node = cat->FindForageNode(nodeId);
		if (!node) {
			logger::warn("HarvestForageNode: unknown node '{}'", nodeId);
			return std::format("Unknown forage node id '{}' (see DeliciousCore.log).", nodeId);
		}
		Rules::EnsureStarted(*cat, st);
		auto fx = Rules::ComputeEffects(*cat, st);
		int  fl = st.Level(Skill::kForest);
		double mu = QualityMu(*cat, st, fx, Skill::kForaging, node->rarity, zone, night, 0.0);
		std::vector<std::string> parts;
		StoreResult sr;
		bool first = true;
		for (auto& g : node->gives) {
			int n = Rng::Range(g.min, g.max);
			if (first) n += fx.forageYieldBonus + st.Level(Skill::kForaging) / 8;  // yield bonus on the main product
			first = false;
			if (n <= 0) continue;
			if (g.item.starts_with("seed_random")) {
				bool nightPod = g.item == "seed_random_night";
				std::map<std::string, StarCounts> seeds;
				for (int i = 0; i < n; ++i) {
					auto seed = RandomWildSeed(*cat, fl, nightPod);
					if (seed.empty()) continue;
					int s = Rng::RollStar(mu, cat->gather.sigma);
					seeds[seed][s - 1]++;
					auto r = Rules::AddGathered(*cat, st, seed, s, 1);
					sr.stored += r.stored;
					sr.satchel += r.satchel;
				sr.lost += r.lost;
				}
				for (auto& [id, by] : seeds) parts.push_back(DescribeGain(*cat, id, by, &st));
				continue;
			}
			if (!cat->FindItem(g.item)) continue;
			auto by = RollAndStore(*cat, st, g.item, n, mu, cat->gather.sigma, sr);
			parts.push_back(DescribeGain(*cat, g.item, by, &st));
		}
		GiveXP(*cat, st, Skill::kForaging, node->xp, node->xp);
		auto text = Join(parts);
		return text.empty() ? "You found nothing useful." : text + StoreNote(sr);
	}

	bool CanFell(const std::string& woodId, std::string& reason)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto it = cat->woods.find(woodId);
		if (it == cat->woods.end()) {
			reason = "This tree cannot be felled.";
			return false;
		}
		auto fx = Rules::ComputeEffects(*cat, st);
		if (fx.axeTier < it->second.minAxeTier) {
			reason = "This wood is too hard for your axe.";
			return false;
		}
		reason.clear();
		return true;
	}

	double AxeHitDamage()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto fx = Rules::ComputeEffects(*cat, st);
		return fx.axeDamage * (1.0 + 0.02 * (st.Level(Skill::kWoodcutting) - 1));
	}

	double TreeHP(const std::string& woodId)
	{
		auto cat = Data::Get();
		auto it = cat->woods.find(woodId);
		return it != cat->woods.end() ? it->second.treeHP : 100.0;
	}

	int TreeHitsNeeded(const std::string& woodId)
	{
		double dmg = AxeHitDamage();
		return dmg > 0.0 ? static_cast<int>(std::ceil(TreeHP(woodId) / dmg - 1e-9)) : 99;
	}

	std::string FellTree(const std::string& woodId, int zone, bool night, double toolStarBonus, const Craft::Mats& tool)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto it = cat->woods.find(woodId);
		if (it == cat->woods.end()) {
			logger::warn("FellTree: unknown wood '{}'", woodId);
			return std::format("Unknown wood id '{}' (see DeliciousCore.log).", woodId);
		}
		auto& w = it->second;
		Rules::EnsureStarted(*cat, st);
		auto fx = Rules::ComputeEffects(*cat, st);
		int  wc = st.Level(Skill::kWoodcutting);
		int  n = w.yieldBase + wc / 5;
		n += ForestProg::YieldExtra(n);  // phase C2a: Thornvale's "Bountiful Gathering"
		n = Craft::Extra(st, tool, night, 0.0, Skills::RankOf(st, "heartwood") > 0 ? Skills::Val("heartwood", "chance", 0.15) : 0.0, n);   // block 7 + tool, one roll
		double mu = QualityMu(*cat, st, fx, Skill::kWoodcutting, w.rarity, zone, night, toolStarBonus);
		StoreResult sr;
		auto by = RollAndStore(*cat, st, w.id, n, mu, cat->gather.sigma, sr, Rng::Chance(Craft::P(st, tool, "star")) ? 1 : 0);
		std::vector<std::string> parts{ DescribeGain(*cat, w.id, by, &st) };
		// bonus find: 5 % + 0.75 % per forest level (bird's nest with egg or seed, honeycomb)
		double bonus = (5.0 + 0.75 * st.Level(Skill::kForest)) / 100.0;
		if (Skills::RankOf(st, "timber_bounty") > 0) bonus *= Skills::Val("timber_bounty", "mult", 2.0);   // block 7
		if (Rng::Chance(bonus)) {
			static const char* kBonus[] = { "chicken_egg", "seed_random", "honey" };
			std::string pick = kBonus[Rng::Range(0, 2)];
			if (pick == "seed_random") pick = RandomWildSeed(*cat, st.Level(Skill::kForest), night);
			if (!pick.empty() && cat->FindItem(pick)) {
				StarCounts b{};
				int s = Rng::RollStar(QualityMu(*cat, st, fx, Skill::kForaging, RarityOfItem(*cat, pick), zone, night, 0.0), cat->gather.sigma);
				b[s - 1] = 1;
				auto r = Rules::AddGathered(*cat, st, pick, s, 1);
				sr.satchel += r.satchel;
				sr.lost += r.lost;
				parts.push_back("Bonus find: " + DescribeGain(*cat, pick, b, &st));
			}
		}
		for (auto& [id, k] : Craft::Finds(st, tool, night, 0.0, 1)) {   // 12.12.: material effects of the axe
			auto it2 = cat->FindItem(id);
			if (!it2) continue;
			auto fb = RollAndStore(*cat, st, id, k, it2->noStars ? 1.0 : QualityMu(*cat, st, fx, Skill::kForaging, RarityOfItem(*cat, id), zone, night, 0.0), it2->noStars ? 0.0001 : cat->gather.sigma, sr);
			parts.push_back(DescribeGain(*cat, id, fb, &st));
		}
		st.stats.treesFelled++;
		GiveXP(*cat, st, Skill::kWoodcutting, w.xp * (1.0 + Craft::P(st, tool, "xp")), w.forestXp);
		return Join(parts) + StoreNote(sr);
	}

	std::string PickFish(const std::string& water, int zone, bool night)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		std::string table = Lower(water) == "pond" ? "fish_pond" : "fish_river";
		auto t = cat->tables.find(table);
		if (t == cat->tables.end()) return {};
		int fl = st.Level(Skill::kForest);
		std::vector<double> w;
		for (auto& e : t->second) w.push_back(cat->fish.contains(e.id) ? SpawnWeight(*cat, e, fl, zone, night) : 0.0);
		int i = Rng::Weighted(w);
		return i >= 0 ? t->second[i].id : std::string{};
	}

	std::string RandomSeed(bool night)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		return RandomWildSeed(*cat, st.Level(Skill::kForest), night);
	}

	std::string PickFishEx(const std::string& water, int zone, bool night, const std::string& minRarity)
	{
		static const std::map<std::string, int> kRank{ { "common", 0 }, { "uncommon", 1 }, { "rare", 2 }, { "epic", 3 }, { "legendary", 4 } };
		int   minR = minRarity.empty() || !kRank.contains(Lower(minRarity)) ? 0 : kRank.at(Lower(minRarity));
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto w = Lower(water);
		std::vector<const SpawnEntry*> pool;
		std::set<std::string>          seen;
		for (auto* table : { "fish_river", "fish_pond" }) {
			if ((w == "pond" && std::string(table) == "fish_river") || (w == "river" && std::string(table) == "fish_pond")) continue;
			auto t = cat->tables.find(table);
			if (t == cat->tables.end()) continue;
			for (auto& e : t->second)
				if (seen.insert(e.id).second) pool.push_back(&e);
		}
		int fl = st.Level(Skill::kForest);
		std::vector<double> weights;
		for (auto* e : pool) {
			auto f = cat->fish.find(e->id);
			int  r = f != cat->fish.end() && kRank.contains(f->second.rarity) ? kRank.at(f->second.rarity) : 0;
			weights.push_back(f != cat->fish.end() && r >= minR ? SpawnWeight(*cat, *e, (std::max)(fl, minR >= 3 ? 20 : fl), zone, night) : 0.0);
		}
		int i = Rng::Weighted(weights);
		return i >= 0 ? pool[i]->id : std::string{};
	}

	double FishCatchChance(const std::string& speciesId)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto f = cat->fish.find(speciesId);
		double diff = f != cat->fish.end() ? f->second.catchDifficulty : 0.0;
		auto fx = Rules::ComputeEffects(*cat, st);
		return std::clamp(0.55 + 0.02 * (st.Level(Skill::kFishing) - 1) + fx.fishingCatchBonus - diff / 100.0, 0.10, 0.95);
	}

	std::string LandFish(const std::string& speciesId, int zone, bool night)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto it = cat->fish.find(speciesId);
		if (it == cat->fish.end()) {
			logger::warn("LandFish: unknown species '{}'", speciesId);
			return std::format("Unknown fish species id '{}' (see DeliciousCore.log).", speciesId);
		}
		auto& f = it->second;
		Rules::EnsureStarted(*cat, st);
		auto fx = Rules::ComputeEffects(*cat, st);
		int  n = 1;   // block 6 (user): one fish per catch (countMin/countMax no longer used)
		double mu = QualityMu(*cat, st, fx, Skill::kFishing, f.rarity, zone, night, 0.0);
		StoreResult sr;
		auto by = RollAndStore(*cat, st, f.ingredient, n, mu, cat->gather.sigma, sr);
		st.stats.fishCaught += n;
		GiveXP(*cat, st, Skill::kFishing, f.xp, f.xp);
		return DescribeGain(*cat, f.ingredient, by, &st) + StoreNote(sr);
	}

	int RollSpotCatches()
	{
		auto cat = Data::Get();
		return Rng::Range(cat->gather.spotCatchMin, cat->gather.spotCatchMax);
	}

	bool SpotFleesOnMiss() { return Rng::Chance(Data::Get()->gather.spotLostOnFail); }

	// butchering (animals.json -> butchery): hunting skill perks by level (better stars, extra meat / pelts, prime cuts,
	// legendary parts), clean kill bonus, butcher knives (huntingQualityBonus / meatYieldBonus of the knife family)
	std::string ButcherAnimal(const std::string& animalId, int zone, bool night, bool cleanKill)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto it = cat->animals.find(animalId);
		if (it == cat->animals.end()) {
			logger::warn("ButcherAnimal: unknown animal '{}'", animalId);
			return std::format("Unknown animal id '{}' (see DeliciousCore.log).", animalId);
		}
		auto& a = it->second;
		Rules::EnsureStarted(*cat, st);
		auto fx = Rules::ComputeEffects(*cat, st);
		// perks of the current hunting level (all perks up to the level count, values add up)
		auto& B = cat->butchery;
		int   lvl = st.Level(Skill::kHunting);
		double starBonus = 0.0, peltChance = 0.0, primeChance = 0.0, legendaryChance = 0.0, xpMult = 1.0, leatherBonus = 0.0;
		int    extraMeat = 0;
		std::vector<std::string> perkNames;
		if (auto p = B.find("perks"); p != B.end() && p->is_array())
			for (auto& k : *p) {
				if (!k.is_object() || k.value("level", 99) > lvl) continue;
				starBonus += k.value("meatStarBonus", 0.0);
				peltChance += k.value("extraPeltChance", 0.0);
				leatherBonus += k.value("leatherChanceBonus", 0.0);
				primeChance += k.value("primeCutChance", 0.0);
				legendaryChance += k.value("legendaryPartChance", 0.0);
				extraMeat += k.value("extraMeat", 0);
			}
		// 19.12.: legendaryChanceBonus of the forest upgrades (Warden's Hut, Moonlight Lanterns) was bought but never read
		if (auto lb = fx.numbers.find("legendaryChanceBonus"); lb != fx.numbers.end()) legendaryChance *= 1.0 + lb->second;
		double cleanBonus = B.value("cleanKillStarBonus", kCleanKillBonus);
		if (cleanKill) xpMult = B.value("cleanKillXpMult", 1.25);
		std::string rarity = "common";
		for (auto* t : { "animals_passive", "animals_dangerous" })
			if (auto e = cat->FindSpawn(t, a.id)) rarity = e->rarity;
		// block 7 skills: Clean Kill (meat stars), Skilled Butcher (+1 meat), Tanner (leather x2), Prime Cuts (+ chance) - on top of the
		// hunting level perks of animals.json
		if (Skills::RankOf(st, "clean_kill") > 0) starBonus += Skills::Val("clean_kill", "mu", 0.5);
		if (Skills::RankOf(st, "prime_cuts") > 0) primeChance += Skills::Val("prime_cuts", "chance", 0.1);
		auto   hunter = Craft::Hunter();   // weapon of the hunt: its meat / XP effects
		double moreMeat = (Skills::RankOf(st, "skilled_butcher") > 0 ? Skills::Val("skilled_butcher", "chance", 0.25) : 0.0) + Craft::P(st, hunter, "meat");
		double mu = QualityMu(*cat, st, fx, Skill::kHunting, rarity, zone, night, a.starBonus + starBonus + (cleanKill ? cleanBonus : 0.0));
		std::vector<std::string> parts;
		StoreResult sr;
		for (auto& d : a.drops) {
			auto item = cat->FindItem(d.item);
			if (!item) continue;
			int n = Rng::Range(d.min, d.max);
			if (item->kind == ItemKind::kLoot) {  // vanilla loot items (old data)
				auto r = Rules::AddGathered(*cat, st, d.item, 1, n);
				if (r.physical > 0) parts.push_back(std::format("{} +{}", item->name, n));
				continue;
			}
			bool pelt = item->kind == ItemKind::kMaterial;
			if (pelt) {
				if (Rng::Chance(peltChance)) ++n;  // careful skinning
			} else {
				n += fx.meatYieldBonus + extraMeat + st.Level(Skill::kHunting) / 7;
				if (Rng::Chance(moreMeat)) ++n;
			}
			if (n <= 0) continue;
			auto by = RollAndStore(*cat, st, d.item, n, mu, cat->gather.sigma, sr);
			parts.push_back(DescribeGain(*cat, d.item, by, &st));
			if (!pelt && n > 0 && Rng::Chance(primeChance)) {  // prime cut: one more portion two stars better
				int s = 1;
				for (int k = kStars; k >= 1; --k)
					if (by[k - 1] > 0) { s = k; break; }
				s = (std::min)(kStars, s + 2);
				auto r = Rules::AddGathered(*cat, st, d.item, s, 1);
				sr.satchel += r.satchel;
				sr.lost += r.lost;
				parts.push_back(std::format("prime cut: {} {}", item->name, Stars(s)));
			}
			if (!pelt && !d.item.ends_with("_legendary") && Rng::Chance(legendaryChance)) {  // rare legendary part
				auto leg = d.item + "_legendary";
				if (cat->FindItem(leg)) {
					StarCounts b{};
					int s = Rng::RollStar(mu + 0.5, cat->gather.sigma);
					b[s - 1] = 1;
					auto r = Rules::AddGathered(*cat, st, leg, s, 1);
					sr.satchel += r.satchel;
					sr.lost += r.lost;
					parts.push_back("Legendary part: " + DescribeGain(*cat, leg, b, &st));
				}
			}
		}
		// leather (phase A, user 09.12.2026): ONE leather material, only for storage upgrades, a RARE butchering drop by skill or
		// luck; legendary animals always give 2. Stops once every storage upgrade with leather costs is built and the stock covers the rest.
		if (auto& L = cat->leather; L.is_object() && !L.empty()) {
			std::string item = L.value("item", std::string("leather"));
			bool covered = L.value("stopWhenCovered", true) && Rules::LeatherStillNeeded(*cat, st) <= 0;
			if (cat->FindItem(item) && !covered) {
				int n = 0;
				bool legendary = false;
				for (auto& x : L.value("legendary", json::array()))
					if (x.is_string() && x.get<std::string>() == a.id) legendary = true;
				if (legendary) n = L.value("legendaryCount", 2);
				else {
					double p = L.value("baseChance", 0.03) + L.value("perHuntingLevel", 0.007) * (lvl - 1) + leatherBonus + (cleanKill ? L.value("cleanKill", 0.03) : 0.0);
					if (auto am = L.find("animalMult"); am != L.end() && am->is_object() && am->contains(a.id)) p *= (*am)[a.id].get<double>();
					if (Skills::RankOf(st, "tanner") > 0) p *= Skills::Val("tanner", "mult", 2.0);   // block 7
					if (Rng::Chance(std::clamp(p, 0.0, 0.95))) n = 1;
				}
				if (n > 0) {
					auto by = RollAndStore(*cat, st, item, n, mu, cat->gather.sigma, sr);
					parts.push_back(DescribeGain(*cat, item, by, &st));
				}
			}
		}
		st.stats.animalsButchered++;
		GiveXP(*cat, st, Skill::kHunting, a.xp * xpMult * B.value("xpMult", 1.0) * (1.0 + Craft::P(st, hunter, "huntxp")), a.forestXp);
		auto text = Join(parts);
		return (text.empty() ? std::string("Nothing usable.") : text) + (cleanKill ? "\nClean kill!" : "") + StoreNote(sr);
	}

	std::string ObstacleBlockReason(const std::string& id)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto u = cat->FindUpgrade(id);
		if (!u) return "Nothing to do here.";
		if (st.upgrades.contains(id)) return "This way is already clear.";
		auto fx = Rules::ComputeEffects(*cat, st);
		// phase C2a: the gate prerequisites of the zone behind the obstacle (forest level, rank, tool tier, previous zone cleansed) come
		// from ForestProg::GateBlockReason inside UpgradeBlockReason; the tool itself is checked per strike (ForestProg::ObstacleStrike)
		return Rules::UpgradeBlockReason(*cat, st, *u, fx, false);
	}

	double ObstacleHitDamage(const std::string& id)
	{
		double wcFactor;
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			wcFactor = 1.0 + 0.02 * (st.Level(Skill::kWoodcutting) - 1);
		}
		if (id == "obstacle_trunk") return AxeHitDamage();
		return kObstacleToolDamage * wcFactor;
	}

	double ObstacleProgress(const std::string& id)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		if (st.upgrades.contains(id)) return 1.0;
		auto u = cat->FindUpgrade(id);
		double hp = u ? JNum(u->effects, "obstacleHP", 1000.0) : 1000.0;
		auto it = st.obstacleDamage.find(id);
		return it != st.obstacleDamage.end() ? std::clamp(it->second / hp, 0.0, 1.0) : 0.0;
	}

	std::string HitObstacle(const std::string& id, double damage)
	{
		auto reason = ObstacleBlockReason(id);
		if (!reason.empty()) return reason;
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto u = cat->FindUpgrade(id);
		if (!u) return {};
		double hp = JNum(u->effects, "obstacleHP", 1000.0);
		double& dmg = st.obstacleDamage[id];
		dmg += (std::max)(0.0, damage);
		st.Touch();
		if (dmg < hp) return {};
		st.obstacleDamage.erase(id);
		Rules::Grant(st, id);
		auto fx = Rules::ComputeEffects(*cat, st);
		std::vector<std::string> parts;
		StoreResult sr;
		if (auto y = u->effects.find("yields"); y != u->effects.end() && y->is_object()) {
			for (auto& [item, n] : y->items()) {
				if (!n.is_number() || !cat->FindItem(item)) continue;
				Skill sk = cat->woods.contains(item) || item == "stone" ? Skill::kWoodcutting : Skill::kForaging;
				double mu = QualityMu(*cat, st, fx, sk, RarityOfItem(*cat, item), 1, false, 0.0);
				auto by = RollAndStore(*cat, st, item, n.get<int>(), mu, cat->gather.sigma, sr);
				parts.push_back(DescribeGain(*cat, item, by, &st));
			}
		}
		double fxp = JNum(u->effects, "forestXp", 0.0);
		if (fxp > 0.0) Rules::AddXP(*cat, st, Skill::kForest, fxp, Config::Get().notifications);
		Rules::SyncGlobals(*cat, st);
		logger::info("obstacle cleared: {}", id);
		return std::format("{} - done!\n{}", u->name, Join(parts)) + StoreNote(sr);
	}

	// ---------------------------------------------------------------- block 5: seeds from wild herbs, Legendary seeds
	int LegendarySeeds(State& st, const std::string& seedId)
	{
		auto it = st.flags.find("legendarySeeds");
		if (it == st.flags.end() || !it->is_object()) return 0;
		return it->value(seedId, 0);
	}
	void AddLegendarySeeds(State& st, const std::string& seedId, int n)
	{
		if (n <= 0) return;
		auto& m = st.flags["legendarySeeds"];
		if (!m.is_object()) m = json::object();
		m[seedId] = m.value(seedId, 0) + n;
		st.Touch();
	}
	bool TakeLegendarySeeds(State& st, const std::string& seedId, int n)
	{
		int have = LegendarySeeds(st, seedId);
		if (n <= 0 || have < n) return false;
		auto& m = st.flags["legendarySeeds"];
		if (have == n) m.erase(seedId);
		else m[seedId] = have - n;
		st.Touch();
		return true;
	}

	std::string ForageSeedDrop(const std::string& produceId, int zone, bool night)
	{
		auto cat = Data::Get();
		if (!cat) return {};
		auto it = cat->forageSeeds.find(produceId);
		if (it == cat->forageSeeds.end()) return {};
		auto& d = it->second;
		auto& L = cat->legendarySeeds;
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		// block 7 skills: Seed Saver (x1.6 seed chance), Legendary Instinct (x2 legendary share, cap too)
		double seedChance = d.chance * (Skills::RankOf(st, "seed_saver") > 0 ? Skills::Val("seed_saver", "mult", 1.6) : 1.0);
		double legMult = Skills::RankOf(st, "legendary_instinct") > 0 ? Skills::Val("legendary_instinct", "mult", 2.0) : 1.0;
		{   // 19.12.: forest upgrades' legendaryChanceBonus (Warden's Hut, Moonlight Lanterns) - also more legendary seeds
			auto fx = Rules::ComputeEffects(*cat, st);
			if (auto lb = fx.numbers.find("legendaryChanceBonus"); lb != fx.numbers.end()) legMult *= 1.0 + lb->second;
		}
		if (!Rng::Chance((std::min)(0.95, seedChance))) return {};
		int n = Rng::Range(d.min, (std::max)(d.min, d.max)), leg = 0;
		double pl = (std::min)(L.cap * legMult, (L.chance + (night ? L.nightBonus : 0.0) + L.perForestLevel * st.Level(Skill::kForest)) * legMult);
		for (int k = 0; k < n; ++k)
			if (Rng::Chance(pl)) ++leg;
		std::vector<std::string> parts;
		if (n - leg > 0) parts.push_back("Seeds found: " + GatherItem(Skill::kForaging, d.seedId, n - leg, zone, night, 0.0, 0.5, 0.25));
		if (leg > 0) {
			AddLegendarySeeds(st, d.seedId, leg);
			parts.push_back(std::format("LEGENDARY seeds! {} {} (Legendary) - planted they grow only the finest harvest.", leg, cat->ItemName(d.seedId)));
			logger::info("forage: {} legendary {} (chance {:.3f})", leg, d.seedId, pl);
		}
		return Join(parts);
	}

	// ---------------------------------------------------------------- block 6: one species per fishing spot
	namespace
	{
		std::string SpotKey(RE::TESObjectREFR* r) { return std::format("{:08X}", r->GetFormID()); }
		json& SpotMap(State& st)
		{
			auto& m = st.flags["fishSpots"];
			if (!m.is_object()) m = json::object();
			return m;
		}
		double FxNum(const Effects& fx, const char* k)
		{
			auto it = fx.numbers.find(k);
			return it != fx.numbers.end() ? it->second : 0.0;
		}
	}

	std::string FishSpotSpecies(RE::TESObjectREFR* spot, const std::string& water, bool legendary)
	{
		if (!spot) return {};
		if (auto gw = EspIndex::Lookup("EE_GardenWorld"); gw && spot->GetWorldspace() == gw && Garden::FrostInDays(0) == 0) return {};   // 13.12.: the garden pond is frozen in winter
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto& m = SpotMap(st);
		auto  key = SpotKey(spot);
		if (auto it = m.find(key); it != m.end() && it->is_object() && !it->value("s", std::string()).empty()) return it->value("s", std::string());
		int  zone = Config::ZoneOf(spot);
		bool night = Config::IsNightForest(spot);
		auto w = Lower(water);
		std::string sp = legendary ? PickFishEx(w, zone, night, "epic") : w == "any" ? PickFishEx(w, zone, night, "") : PickFish(w, zone, night);
		if (sp.empty()) return {};
		double now = Game::GameHours();
		// forget spots older than 6 game days (RSF regenerates every 72 h; a spot never used again leaves no data behind)
		for (auto it = m.begin(); it != m.end();)
			if (!it->is_object() || now - it->value("h", now) > 144.0) it = m.erase(it);
			else ++it;
		m[key] = { { "s", sp }, { "t", 0 }, { "h", now } };
		st.Touch();
		return sp;
	}

	void FishSpotGone(RE::TESObjectREFR* spot)
	{
		if (!spot) return;
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		SpotMap(st).erase(SpotKey(spot));
		st.Touch();
	}

	int FishSpotTry(RE::TESObjectREFR* spot, const std::string& water, bool legendary, std::string& message)
	{
		auto sp = FishSpotSpecies(spot, water, legendary);
		if (sp.empty()) {
			message = "Nothing moves in the water right now.";
			return 0;
		}
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto it = cat->fish.find(sp);
		if (it == cat->fish.end()) {
			message = "Nothing moves in the water right now.";
			return 0;
		}
		int  zone = Config::ZoneOf(spot);
		bool night = Config::IsNightForest(spot);
		auto fx = Rules::ComputeEffects(*cat, st);
		double chance = FishCatchChance(sp) + (night ? FxNum(fx, "fishNightBonus") : 0.0);
		auto& rec = SpotMap(st)[SpotKey(spot)];
		int  tries = rec.is_object() ? rec.value("t", 0) : 0;
		if (Rng::Chance(std::clamp(chance, 0.05, 0.97))) {
			auto& f = it->second;
			Rules::EnsureStarted(*cat, st);
			double mu = QualityMu(*cat, st, fx, Skill::kFishing, f.rarity, zone, night, FxNum(fx, "fishQualityBonus") + (night ? FxNum(fx, "fishNightMu") : 0.0));
			StoreResult sr;
			auto by = RollAndStore(*cat, st, f.ingredient, 1, mu, cat->gather.sigma, sr);   // exactly one fish
			st.stats.fishCaught += 1;
			GiveXP(*cat, st, Skill::kFishing, f.xp, f.xp);
			message = DescribeGain(*cat, f.ingredient, by, &st) + StoreNote(sr);
			SpotMap(st).erase(SpotKey(spot));
			st.Touch();
			return 1;
		}
		if (FxNum(fx, "fishSecondChance") > 0.0 && tries == 0) {   // Second Chance: exactly one more try at this spot
			if (rec.is_object()) rec["t"] = 1;
			st.Touch();
			message = "The fish slipped away - but it's still there.";
			return 2;
		}
		message = std::format("The {} slipped away.", it->second.name);
		SpotMap(st).erase(SpotKey(spot));
		st.Touch();
		return 0;
	}
}

