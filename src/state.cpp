#include "state.h"

namespace DIS
{
	namespace
	{
		constexpr const char* kSkillIds[kSkillCount] = { "cooking", "garden", "forest", "fishing", "hunting", "foraging", "woodcutting", "delving", "mining", "husbandry" };
		constexpr const char* kSkillNames[kSkillCount] = { "Cooking", "Gardening", "Forest", "Fishing", "Hunting", "Foraging", "Woodcutting", "Expedition", "Mining", "Husbandry" };

		json StockToJson(const StockMap& m)
		{
			json o = json::object();
			for (auto& [id, s] : m) {
				bool any = false;
				for (auto v : s) any |= v != 0;
				if (any) o[id] = s;
			}
			return o;
		}

		void StockFromJson(const json& j, StockMap& m)
		{
			m.clear();
			if (!j.is_object()) return;
			for (auto& [id, arr] : j.items()) {
				if (!arr.is_array()) continue;
				StarCounts s{};
				for (std::size_t i = 0; i < kStars && i < arr.size(); ++i)
					if (arr[i].is_number()) s[i] = (std::max)(0, arr[i].get<int>());
				m[id] = s;
			}
		}

		std::int64_t I64(const json& j, const char* k)
		{
			auto it = j.find(k);
			return (it != j.end() && it->is_number()) ? it->get<std::int64_t>() : 0;
		}
		double Dbl(const json& j, const char* k, double def = 0.0)
		{
			auto it = j.find(k);
			return (it != j.end() && it->is_number()) ? it->get<double>() : def;
		}
	}

	const char* SkillId(Skill s) { return kSkillIds[std::clamp(static_cast<int>(s), 0, kSkillCount - 1)]; }
	const char* SkillName(Skill s) { return kSkillNames[std::clamp(static_cast<int>(s), 0, kSkillCount - 1)]; }
	std::optional<Skill> ParseSkill(std::string_view id)
	{
		std::string low(id);
		std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (low == "gardening") low = "garden";
		for (int i = 0; i < kSkillCount; ++i)
			if (low == kSkillIds[i]) return static_cast<Skill>(i);
		return std::nullopt;
	}

	State& State::Get()
	{
		static State s;
		return s;
	}

	int State::Count(const StockMap& m, const std::string& id, int star)
	{
		if (star < 1 || star > kStars) return 0;
		auto it = m.find(id);
		return it != m.end() ? it->second[star - 1] : 0;
	}

	int State::Total(const StockMap& m, const std::string& id)
	{
		auto it = m.find(id);
		if (it == m.end()) return 0;
		int t = 0;
		for (auto v : it->second) t += v;
		return t;
	}

	void State::Add(StockMap& m, const std::string& id, int star, int n)
	{
		if (n == 0 || id.empty()) return;
		star = std::clamp(star, 1, kStars);
		auto& row = m[id];
		row[star - 1] = (std::max)(0, row[star - 1] + n);
	}

	bool State::Remove(StockMap& m, const std::string& id, int star, int n)
	{
		if (n <= 0) return true;
		if (star < 1 || star > kStars) return false;
		auto it = m.find(id);
		if (it == m.end() || it->second[star - 1] < n) return false;
		it->second[star - 1] -= n;
		return true;
	}

	void State::Prune(StockMap& m)
	{
		for (auto it = m.begin(); it != m.end();) {
			bool any = false;
			for (auto v : it->second) any |= v != 0;
			it = any ? std::next(it) : m.erase(it);
		}
	}

	namespace
	{
		json PlotToJson(const PlotState& p)
		{
			json j = { { "crop", p.crop }, { "seedStar", p.seedStar }, { "plants", p.plants }, { "plantsStart", p.plantsStart }, { "plantedAt", p.plantedAt },
				{ "lastUpdate", p.lastUpdate }, { "progress", p.progress }, { "harvestsDone", p.harvestsDone }, { "fertiliser", p.fertiliser },
				{ "wateredUntil", p.wateredUntil }, { "wetHours", p.wetHours }, { "dryHours", p.dryHours }, { "lastCare", p.lastCare },
				{ "problemSince", p.problemSince }, { "problemHours", p.problemHours }, { "nextDeathAt", p.nextDeathAt }, { "withered", p.withered },
				{ "visuals", p.visuals }, { "visualKey", p.visualKey }, { "border", p.border }, { "soilLevel", p.soilLevel }, { "frostNext", p.frostNext } };
			if (p.partOf >= 0) j["partOf"] = p.partOf;
			if (!p.ownedBorders.empty()) j["ownedBorders"] = p.ownedBorders;
			if (!p.slots.empty()) {
				json a = json::array();
				for (auto& s : p.slots) a.push_back(PlotToJson(s));
				j["slots"] = a;
			}
			return j;
		}

		PlotState PlotFromJson(const json& v)
		{
			PlotState p;
			p.crop = v.value("crop", "");
			p.seedStar = v.value("seedStar", 1) >= 6 ? 6 : std::clamp(v.value("seedStar", 1), 1, kStars);   // block 5: 6 = Legendary planting
			p.plants = (std::max)(0, v.value("plants", 0));
			p.plantsStart = (std::max)(p.plants, v.value("plantsStart", p.plants));
			p.plantedAt = Dbl(v, "plantedAt");
			p.lastUpdate = Dbl(v, "lastUpdate");
			p.progress = std::clamp(Dbl(v, "progress"), 0.0, 1.0);
			p.harvestsDone = (std::max)(0, v.value("harvestsDone", 0));
			p.fertiliser = v.value("fertiliser", "");
			p.wateredUntil = Dbl(v, "wateredUntil");
			p.wetHours = Dbl(v, "wetHours");
			p.dryHours = Dbl(v, "dryHours");
			p.lastCare = Dbl(v, "lastCare");
			for (auto& [pk, pv] : v.value("problemSince", json::object()).items())
				if (pv.is_number()) p.problemSince[pk] = pv.get<double>();
			for (auto& [pk, pv] : v.value("problemHours", json::object()).items())
				if (pv.is_number()) p.problemHours[pk] = pv.get<double>();
			p.nextDeathAt = Dbl(v, "nextDeathAt");
			p.withered = v.value("withered", false);
			for (auto& f : v.value("visuals", json::array()))
				if (f.is_number_unsigned() || f.is_number_integer()) p.visuals.push_back(f.get<std::uint32_t>());
			p.visualKey = v.value("visualKey", "");
			p.border = v.value("border", "");
			p.soilLevel = (std::max)(0, v.value("soilLevel", 0));
			p.frostNext = Dbl(v, "frostNext");
			p.partOf = v.value("partOf", -1);
			for (auto& b : v.value("ownedBorders", json::array()))
				if (b.is_string()) p.ownedBorders.push_back(b.get<std::string>());
			if (auto s = v.find("slots"); s != v.end() && s->is_array())
				for (auto& e : *s)
					if (e.is_object()) p.slots.push_back(PlotFromJson(e));
			return p;
		}
	}

	json State::ToJson()
	{
		std::scoped_lock l(lock);
		json j;
		j["schema"] = kStateVersion;
		j["stock"] = StockToJson(stock);
		j["satchel"] = StockToJson(satchel);
		j["dishes"] = StockToJson(dishes);
		json sk = json::object();
		for (int i = 0; i < kSkillCount; ++i) sk[kSkillIds[i]] = { { "level", skills[i].level }, { "xp", skills[i].xp } };
		j["skills"] = sk;
		j["reputation"] = reputation;
		j["lifetimeReputation"] = lifetimeReputation;
		j["stats"] = {
			{ "goldEarned", stats.goldEarned }, { "goldSpent", stats.goldSpent }, { "cookRuns", stats.cookRuns }, { "failedRuns", stats.failedRuns },
			{ "portionsCooked", stats.portionsCooked }, { "portionsSold", stats.portionsSold }, { "gatheredUnits", stats.gatheredUnits },
			{ "fishCaught", stats.fishCaught }, { "treesFelled", stats.treesFelled }, { "animalsButchered", stats.animalsButchered }
		};
		j["recipesUnlocked"] = recipesUnlocked;
		j["upgrades"] = upgrades;
		j["obstacleDamage"] = obstacleDamage;
		json ag = json::array();
		for (auto& a : aging)
			ag.push_back({ { "recipe", a.recipe }, { "output", a.outputId }, { "isDish", a.isDish }, { "qty", a.qty }, { "stars", a.stars }, { "station", a.station }, { "readyAt", a.readyAt }, { "job", a.job } });
		j["aging"] = ag;
		j["prefs"] = prefs;
		j["started"] = started;
		json g = json::object(), pl = json::object();
		for (auto& [k, p] : plots) {
			bool anySlot = false;
			for (auto& s : p.slots) anySlot |= !s.crop.empty();
			if (p.crop.empty() && !anySlot && p.visuals.empty() && p.border.empty() && p.soilLevel == 0 && p.ownedBorders.empty()) continue;
			pl[k] = PlotToJson(p);
		}
		g["plots"] = pl;
		g["canWater"] = canWater;
		json cb = json::array();
		for (auto& c : compost) cb.push_back({ { "qty", c.qty }, { "readyAt", c.readyAt } });
		g["compost"] = cb;
		g["built"] = builtPlots;
		g["building"] = plotBuildReady;
		json an = json::array();
		for (auto& a : animals)
			an.push_back({ { "uid", a.uid }, { "type", a.type }, { "name", a.name }, { "boughtAt", a.boughtAt }, { "lastTick", a.lastTick }, { "fatten", a.fatten },
				{ "feedOwed", a.feedOwed }, { "productOwed", a.productOwed }, { "feedHistory", a.feedHistory }, { "basket", a.basket },
				{ "hungryDays", a.hungryDays }, { "coldDays", a.coldDays }, { "ration", a.ration }, { "ref", a.ref }, { "ext", a.ext } });
		json pf = json::array();
		for (auto& f : pond)
			pf.push_back({ { "uid", f.uid }, { "species", f.species }, { "growth", f.growth }, { "feedOwed", f.feedOwed }, { "lastTick", f.lastTick },
				{ "feedHistory", f.feedHistory }, { "hungryDays", f.hungryDays } });
		j["husbandry"] = { { "animals", an }, { "seq", animalSeq }, { "pond", pf }, { "farm", farm } };
		j["garden"] = g;
		j["processing"] = processing;
		j["nodeHits"] = nodeHits;
		j["flags"] = flags;
		return j;
	}

	void State::FromJson(const json& j)
	{
		std::scoped_lock l(lock);
		StockFromJson(j.value("stock", json::object()), stock);
		StockFromJson(j.value("satchel", json::object()), satchel);
		StockFromJson(j.value("dishes", json::object()), dishes);
		skills.fill({});
		if (auto sk = j.find("skills"); sk != j.end() && sk->is_object()) {
			for (int i = 0; i < kSkillCount; ++i) {
				auto e = sk->find(kSkillIds[i]);
				if (e == sk->end() || !e->is_object()) continue;
				skills[i].level = (std::max)(1, static_cast<int>(I64(*e, "level")));
				skills[i].xp = (std::max)(0.0, Dbl(*e, "xp"));
			}
		}
		reputation = Dbl(j, "reputation");
		lifetimeReputation = (std::max)(reputation, Dbl(j, "lifetimeReputation"));
		auto st = j.value("stats", json::object());
		stats.goldEarned = I64(st, "goldEarned");
		stats.goldSpent = I64(st, "goldSpent");
		stats.cookRuns = I64(st, "cookRuns");
		stats.failedRuns = I64(st, "failedRuns");
		stats.portionsCooked = I64(st, "portionsCooked");
		stats.portionsSold = I64(st, "portionsSold");
		stats.gatheredUnits = I64(st, "gatheredUnits");
		stats.fishCaught = I64(st, "fishCaught");
		stats.treesFelled = I64(st, "treesFelled");
		stats.animalsButchered = I64(st, "animalsButchered");
		recipesUnlocked.clear();
		for (auto& r : j.value("recipesUnlocked", json::array()))
			if (r.is_string()) recipesUnlocked.insert(r.get<std::string>());
		upgrades.clear();
		for (auto& r : j.value("upgrades", json::array()))
			if (r.is_string()) upgrades.insert(r.get<std::string>());
		obstacleDamage.clear();
		for (auto& [k, v] : j.value("obstacleDamage", json::object()).items())
			if (v.is_number()) obstacleDamage[k] = v.get<double>();
		aging.clear();
		for (auto& a : j.value("aging", json::array())) {
			if (!a.is_object()) continue;
			AgingEntry e;
			e.recipe = a.value("recipe", "");
			e.outputId = a.value("output", "");
			e.isDish = a.value("isDish", false);
			e.qty = a.value("qty", 0);
			e.stars = std::clamp(a.value("stars", 1), 1, kStars);
			e.station = a.value("station", "");
			e.readyAt = a.value("readyAt", 0.0);
			e.job = a.value("job", 0u);
			if (!e.outputId.empty() && e.qty > 0) aging.push_back(e);
		}
		prefs = j.value("prefs", json::object());
		if (!prefs.is_object()) prefs = json::object();
		started = j.value("started", false);
		plots.clear();
		compost.clear();
		builtPlots.clear();
		plotBuildReady.clear();
		canWater = -1.0;
		if (auto g = j.find("garden"); g != j.end() && g->is_object()) {
			canWater = Dbl(*g, "canWater", -1.0);
			for (auto& [k, v] : g->value("plots", json::object()).items()) {
				if (!v.is_object()) continue;
				PlotState p = PlotFromJson(v);
				plots[k] = std::move(p);
			}
			(void)0;
		}
		animals.clear();
		animalSeq = 0;
		pond.clear();
		farm = json::object();
		if (auto h = j.find("husbandry"); h != j.end() && h->is_object()) {
			animalSeq = h->value("seq", 0);
			farm = h->value("farm", json::object());
			if (!farm.is_object()) farm = json::object();
			for (auto& v : h->value("pond", json::array())) {
				if (!v.is_object()) continue;
				PondFishState f;
				f.uid = v.value("uid", "");
				f.species = v.value("species", "");
				f.growth = Dbl(v, "growth");
				f.feedOwed = Dbl(v, "feedOwed");
				f.lastTick = Dbl(v, "lastTick");
				for (auto& x : v.value("feedHistory", json::array()))
					if (x.is_number()) f.feedHistory.push_back(x.get<double>());
				f.hungryDays = v.value("hungryDays", 0);
				if (!f.uid.empty() && !f.species.empty()) pond.push_back(std::move(f));
			}
			for (auto& v : h->value("animals", json::array())) {
				if (!v.is_object()) continue;
				AnimalState a;
				a.uid = v.value("uid", "");
				a.type = v.value("type", "");
				a.name = v.value("name", "");
				a.boughtAt = Dbl(v, "boughtAt");
				a.lastTick = Dbl(v, "lastTick");
				a.fatten = Dbl(v, "fatten");
				a.feedOwed = Dbl(v, "feedOwed");
				a.productOwed = Dbl(v, "productOwed");
				for (auto& x : v.value("feedHistory", json::array()))
					if (x.is_number()) a.feedHistory.push_back(x.get<double>());
				if (auto b = v.find("basket"); b != v.end() && b->is_array())
					for (std::size_t i = 0; i < kStars && i < b->size(); ++i)
						if ((*b)[i].is_number()) a.basket[i] = (std::max)(0, (*b)[i].get<int>());
				a.hungryDays = v.value("hungryDays", 0);
				a.coldDays = v.value("coldDays", 0);
				a.ration = v.value("ration", false);
				a.ref = v.value("ref", 0u);
				a.ext = v.value("ext", json::object());
				if (!a.ext.is_object()) a.ext = json::object();
				if (!a.uid.empty() && !a.type.empty()) animals.push_back(std::move(a));
			}
		}
		if (auto g = j.find("garden"); g != j.end() && g->is_object()) {
			for (auto& b : g->value("built", json::array()))
				if (b.is_string()) builtPlots.insert(b.get<std::string>());
			for (auto& [k, v] : g->value("building", json::object()).items())
				if (v.is_number()) plotBuildReady[k] = v.get<double>();
			for (auto& c : g->value("compost", json::array()))
				if (c.is_object() && c.value("qty", 0) > 0) compost.push_back({ c.value("qty", 0), Dbl(c, "readyAt") });
		}
		processing = j.value("processing", json::object());
		if (!processing.is_object()) processing = json::object();
		nodeHits = j.value("nodeHits", json::object());
		if (!nodeHits.is_object()) nodeHits = json::object();
		flags = j.value("flags", json::object());
		if (!flags.is_object()) flags = json::object();
		Touch();
	}

	void State::Save(SKSE::SerializationInterface* s)
	{
		std::string text;
		try {
			text = ToJson().dump();
		} catch (const std::exception& e) {
			logger::error("co-save: could not serialize state: {}", e.what());
			return;
		}
		if (!s->OpenRecord(kRecordState, kStateVersion)) {
			logger::error("co-save: OpenRecord failed");
			return;
		}
		std::uint32_t n = static_cast<std::uint32_t>(text.size());
		s->WriteRecordData(n);
		s->WriteRecordData(text.data(), n);
		logger::info("co-save: state written ({} bytes)", n);
	}

	void State::Load(SKSE::SerializationInterface* s, std::uint32_t version, std::uint32_t length)
	{
		Revert();
		if (version != kStateVersion) {
			logger::error("co-save: unknown state version {} - starting fresh", version);
			return;
		}
		std::uint32_t n = 0;
		if (length < sizeof(n) || s->ReadRecordData(n) != sizeof(n) || n > length - sizeof(n) || n > (64u << 20)) {
			logger::error("co-save: broken state record");
			return;
		}
		std::string text(n, '\0');
		if (s->ReadRecordData(text.data(), n) != n) {
			logger::error("co-save: truncated state record");
			return;
		}
		try {
			FromJson(json::parse(text));
			logger::info("co-save: state loaded ({} bytes, {} stock rows, {} dish rows, {} upgrades)", n, stock.size(), dishes.size(), upgrades.size());
		} catch (const std::exception& e) {
			logger::error("co-save: state could not be parsed ({}), starting fresh", e.what());
			Revert();
		}
	}

	void State::Revert()
	{
		std::scoped_lock l(lock);
		stock.clear();
		satchel.clear();
		dishes.clear();
		skills.fill({});
		reputation = 0.0;
		lifetimeReputation = 0.0;
		stats = {};
		recipesUnlocked.clear();
		upgrades.clear();
		obstacleDamage.clear();
		aging.clear();
		prefs = json::object();
		started = false;
		plots.clear();
		compost.clear();
		builtPlots.clear();
		plotBuildReady.clear();
		animals.clear();
		animalSeq = 0;
		pond.clear();
		farm = json::object();
		processing = json::object();
		nodeHits = json::object();
		flags = json::object();
		canWater = -1.0;
		Touch();
	}
}
