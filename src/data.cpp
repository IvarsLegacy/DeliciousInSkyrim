#include "addons.h"
#include <set>
#include "data.h"
#include "seasons.h"

namespace DIS
{
	double Curve::ToNext(int level) const
	{
		if (level < 1 || level >= maxLevel) return 0.0;
		if (level - 1 < static_cast<int>(xpToNext.size())) return xpToNext[level - 1];
		return 0.0;
	}

	const Item* Catalog::FindItem(const std::string& id) const
	{
		auto it = items.find(id);
		return it != items.end() ? &it->second : nullptr;
	}
	const Dish* Catalog::FindDish(const std::string& id) const
	{
		auto it = dishes.find(id);
		return it != dishes.end() ? &it->second : nullptr;
	}
	const NodeDef* Catalog::FindNode(const std::string& id) const
	{
		for (auto& n : nodes)
			if (n.id == id) return &n;
		return nullptr;
	}

	const NodeDef* Catalog::NodeByRecord(const std::string& editorId) const
	{
		for (auto& n : nodes)
			if (_stricmp(n.record.c_str(), editorId.c_str()) == 0) return &n;
		return nullptr;
	}

	const Upgrade* Catalog::FindUpgrade(const std::string& id) const
	{
		auto it = upgrades.find(id);
		return it != upgrades.end() ? &it->second : nullptr;
	}
	const SpawnEntry* Catalog::FindSpawn(const std::string& table, const std::string& id) const
	{
		auto t = tables.find(table);
		if (t == tables.end()) return nullptr;
		for (auto& e : t->second)
			if (e.id == id) return &e;
		return nullptr;
	}
	const SpawnEntry* Catalog::FindForageNode(const std::string& id) const
	{
		for (auto* t : { "forage_ground", "forage_bush", "forage_special" })
			if (auto e = FindSpawn(t, id)) return e;
		return nullptr;
	}
	std::string Catalog::ItemName(const std::string& id) const
	{
		if (auto i = FindItem(id)) return i->name;
		if (auto d = FindDish(id)) return d->name;
		return id;
	}
	std::string Catalog::StationName(const std::string& id) const
	{
		for (auto& s : stations)
			if (s.id == id) return s.name;
		return id;
	}
	std::string Catalog::TierName(int tier) const
	{
		for (auto& t : tiers)
			if (t.tier == tier) return t.name;
		return std::format("Tier {}", tier);
	}
	const Curve& Catalog::GetCurve(const std::string& skill) const
	{
		static const Curve fallback{ 20, {} };
		auto it = curves.find(skill);
		return it != curves.end() ? it->second : fallback;
	}
	const Axe& Catalog::AxeForTier(int tier) const
	{
		static const Axe fallback{ 1, "Woodcutter's Axe", 25.0, 0.0 };
		const Axe* best = nullptr;
		for (auto& a : axes)
			if (a.tier <= tier && (!best || a.tier > best->tier)) best = &a;
		return best ? *best : fallback;
	}
	const Dish* Catalog::DishProducing(const std::string& itemId) const
	{
		for (auto& id : dishOrder) {
			auto& d = dishes.at(id);
			if (!d.outputIsDish && d.outputId == itemId) return &d;
		}
		return nullptr;
	}

	const Crop* Catalog::FindCrop(const std::string& id) const
	{
		auto it = crops.find(id);
		return it != crops.end() ? &it->second : nullptr;
	}
	const Crop* Catalog::CropBySeed(const std::string& seedId) const
	{
		for (auto& [id, c] : crops)
			if (c.seedId == seedId) return &c;
		return nullptr;
	}
	const Crop* Catalog::CropByProduce(const std::string& itemId) const
	{
		for (auto& id : cropOrder) {
			auto& c = crops.at(id);
			if (c.produce == itemId) return &c;
		}
		return nullptr;
	}
	const GardenProblem* GardenTuning::FindProblem(const std::string& id) const
	{
		for (auto& p : problems)
			if (p.id == id) return &p;
		return nullptr;
	}
	const Fertiliser* GardenTuning::FindFertiliser(const std::string& id) const
	{
		for (auto& f : fertilisers)
			if (f.id == id) return &f;
		return nullptr;
	}
	const GardenTuning::BuildCost* GardenTuning::CostFor(const std::string& area, int index) const
	{
		auto it = buildCosts.find(area);
		if (it == buildCosts.end() || it->second.empty()) return nullptr;
		for (auto& c : it->second)
			if (index + 1 <= c.upTo) return &c;
		return &it->second.back();
	}
	int GardenTuning::SiteLevel(const std::string& area, int index) const
	{
		auto it = siteLevels.find(area);
		if (it == siteLevels.end() || it->second.empty()) return 1;
		return it->second[(std::min)(static_cast<std::size_t>((std::max)(0, index)), it->second.size() - 1)];
	}
	int GardenTuning::Capacity(const std::string& area) const
	{
		auto it = capacity.find(area);
		return it != capacity.end() ? (std::max)(1, it->second) : 1;
	}

	namespace
	{
		// tiny helpers that never throw: wrong types are logged and the default is used
		struct Ctx
		{
			Catalog*    cat;
			std::string file;

			void Warn(const std::string& msg)
			{
				++cat->warnings;
				logger::warn("[data] {}: {}", file, msg);
			}
			void Error(const std::string& msg)
			{
				++cat->errors;
				logger::error("[data] {}: {}", file, msg);
			}
		};

		std::string Str(const json& j, const char* key, const std::string& def = {})
		{
			auto it = j.find(key);
			if (it == j.end() || !it->is_string()) return def;
			return it->get<std::string>();
		}
		double Num(const json& j, const char* key, double def = 0.0)
		{
			auto it = j.find(key);
			if (it == j.end() || !it->is_number()) return def;
			return it->get<double>();
		}
		int Int(const json& j, const char* key, int def = 0)
		{
			auto it = j.find(key);
			if (it == j.end() || !it->is_number()) return def;
			return static_cast<int>(std::lround(it->get<double>()));
		}
		bool Bool(const json& j, const char* key, bool def = false)
		{
			auto it = j.find(key);
			if (it == j.end()) return def;
			if (it->is_boolean()) return it->get<bool>();
			if (it->is_number()) return it->get<double>() != 0.0;
			return def;
		}
		const json& Arr(const json& j, const char* key)
		{
			static const json empty = json::array();
			auto it = j.find(key);
			return (it != j.end() && it->is_array()) ? *it : empty;
		}
		const json& Obj(const json& j, const char* key)
		{
			static const json empty = json::object();
			auto it = j.find(key);
			return (it != j.end() && it->is_object()) ? *it : empty;
		}

		std::uint32_t ParseFormId(const std::string& s)
		{
			if (s.empty()) return 0;
			try {
				return static_cast<std::uint32_t>(std::stoul(s, nullptr, 16));
			} catch (...) {
				return 0;
			}
		}

		std::optional<json> ReadFile(Ctx& c, const std::filesystem::path& p)
		{
			std::ifstream f(p, std::ios::binary);
			if (!f) {
				c.Error(std::format("file missing: {}", p.string()));
				return std::nullopt;
			}
			try {
				json j = json::parse(f, nullptr, true, true);
				Seasons::Adapt(j);
				Addons::Overlay(j, "data/" + p.filename().string());   // 27.12.2026 content add-ons
				if (!j.is_object()) {
					c.Error("top level is not an object");
					return std::nullopt;
				}
				return j;
			} catch (const std::exception& e) {
				c.Error(std::format("JSON parse error: {}", e.what()));
				return std::nullopt;
			}
		}

		std::array<double, 4> Zone4(const json& j, const char* key)
		{
			std::array<double, 4> r{ 1.0, 1.0, 1.0, 1.0 };
			auto& a = Arr(j, key);
			for (std::size_t i = 0; i < 4 && i < a.size(); ++i)
				if (a[i].is_number()) r[i] = a[i].get<double>();
			return r;
		}

		std::vector<Drop> Drops(const json& arr)
		{
			std::vector<Drop> out;
			for (auto& d : arr) {
				if (d.is_object()) {
					Drop x{ Str(d, "item"), Int(d, "min", 1), Int(d, "max", 1) };
					if (!x.item.empty()) out.push_back(x);
				} else if (d.is_array() && d.size() >= 3 && d[0].is_string()) {
					out.push_back({ d[0].get<std::string>(), d[1].is_number() ? d[1].get<int>() : 1, d[2].is_number() ? d[2].get<int>() : 1 });
				}
			}
			for (auto& x : out) {
				x.min = (std::max)(0, x.min);
				x.max = (std::max)(x.min, x.max);
			}
			return out;
		}

		void AddItem(Ctx& c, Item it)
		{
			if (it.id.empty()) {
				c.Warn("item without id skipped");
				return;
			}
			if (c.cat->items.contains(it.id)) {
				c.Warn(std::format("duplicate item id '{}' ignored", it.id));
				return;
			}
			if (it.name.empty()) it.name = it.id;
			c.cat->itemOrder.push_back(it.id);
			c.cat->items.emplace(it.id, std::move(it));
		}

		// ---------------------------------------------------------------- ingredients.json
		void LoadIngredients(Catalog& cat, const std::filesystem::path& dir)
		{
			Ctx c{ &cat, "ingredients.json" };
			auto j = ReadFile(c, dir / "ingredients.json");
			if (!j) return;
			for (auto& e : Arr(*j, "items")) {
				if (!e.is_object()) continue;
				Item it;
				it.id = Str(e, "id");
				it.name = Str(e, "name");
				it.category = Str(e, "category");
				it.rarity = Str(e, "rarity", "common");
				it.baseValue = Num(e, "baseValueGold");
				it.kind = ItemKind::kIngredient;   // 12.12. (user): no links to Skyrim food any more, every item in the world is our own record
				AddItem(c, std::move(it));
			}
			for (auto& e : Arr(*j, "espItems")) {
				Catalog::EspItem x{ Str(e, "editorId"), Str(e, "id"), Str(e, "skill", "foraging"), Bool(e, "nightOnly"), Bool(e, "legendary") };
				if (!x.editorId.empty() && !x.id.empty()) cat.espItems.push_back(std::move(x));
			}
			for (auto& [g, list] : Obj(*j, "groups").items()) {
				if (!list.is_array()) continue;
				std::vector<std::string> ids;
				for (auto& x : list)
					if (x.is_string()) ids.push_back(x.get<std::string>());
				cat.groups[g] = std::move(ids);
			}
		}

		// ---------------------------------------------------------------- wood.json
		void LoadWood(Catalog& cat, const std::filesystem::path& dir)
		{
			Ctx c{ &cat, "wood.json" };
			auto j = ReadFile(c, dir / "wood.json");
			if (!j) return;
			for (auto& a : Arr(*j, "axes")) {
				Axe x{ Int(a, "tier", 1), Str(a, "name"), Num(a, "axeDamage", 25.0), Num(a, "woodcuttingQualityBonus") };
				cat.axes.push_back(x);
			}
			std::sort(cat.axes.begin(), cat.axes.end(), [](auto& a, auto& b) { return a.tier < b.tier; });
			for (auto& w : Arr(*j, "woods")) {
				WoodType t;
				t.id = Str(w, "id");
				t.name = Str(w, "name", t.id);
				t.treeActivator = Str(w, "treeActivator");
				t.rarity = Str(w, "rarity", "common");
				t.treeHP = (std::max)(1.0, Num(w, "treeHP", 100.0));
				t.yieldBase = Int(w, "yieldBase", 1);
				t.xp = Num(w, "xp");
				t.forestXp = Num(w, "forestXp", t.xp);
				t.minForestLevel = Int(w, "minForestLevel", 1);
				t.minAxeTier = Int(w, "minAxeTier", 1);
				t.nightOnly = Bool(w, "nightOnly");
				if (t.id.empty()) continue;
				Item it;
				it.id = t.id;
				it.name = t.name;
				it.category = "wood";
				it.rarity = t.rarity;
				it.baseValue = Num(w, "goldValuePerUnit", 2.0);
				it.kind = ItemKind::kWood;
				AddItem(c, std::move(it));
				cat.woods[t.id] = std::move(t);
			}
		}

		// ---------------------------------------------------------------- upgrades.json (+ materials, loot items)
		void LoadUpgrades(Catalog& cat, const std::filesystem::path& dir)
		{
			Ctx c{ &cat, "upgrades.json" };
			auto j = ReadFile(c, dir / "upgrades.json");
			if (!j) return;
			for (auto& m : Arr(*j, "materials")) {
				Item it;
				it.id = Str(m, "id");
				it.name = Str(m, "name");
				it.category = Str(m, "category", "material");
				it.baseValue = Num(m, "goldPerUnit", 1.0);
				it.kind = ItemKind::kMaterial;
				it.store = Str(m, "store");
				it.noStars = Bool(m, "noStars");
				auto v = m.find("vanilla");
				if (v != m.end() && v->is_object()) {
					VanillaRef r{ Str(*v, "master"), Str(*v, "editorId"), ParseFormId(Str(*v, "formId")), Bool(*v, "verified") };
					if (!r.master.empty()) it.vanilla = r;
				}
				AddItem(c, std::move(it));
			}
			for (auto& m : Arr(*j, "lootItems")) {
				Item it;
				it.id = Str(m, "id");
				it.name = Str(m, "name");
				it.category = "loot";
				it.baseValue = Num(m, "goldValue", 1.0);
				it.kind = ItemKind::kLoot;
				auto v = m.find("vanilla");
				if (v != m.end() && v->is_object()) {
					VanillaRef r{ Str(*v, "master"), Str(*v, "editorId"), ParseFormId(Str(*v, "formId")), Bool(*v, "verified") };
					if (!r.master.empty()) it.vanilla = r;
				}
				AddItem(c, std::move(it));
			}
			cat.forestGlobals = Obj(*j, "forestGlobals");
			for (auto& u : Arr(*j, "items")) {
				Upgrade x;
				x.id = Str(u, "id");
				if (x.id.empty()) continue;
				if (Bool(u, "hidden")) continue;   // 21.12.2026 (release 1.0): taken out until the content exists (DESIGN/64)
				x.name = Str(u, "name", x.id);
				x.category = Str(u, "category");
				x.tier = Int(u, "tier");
				for (auto& r : Arr(u, "requires"))
					if (r.is_string()) x.prereqs.push_back(r.get<std::string>());
				for (auto& [k, v] : Obj(u, "requiresLevels").items())
					if (v.is_number()) x.requiresLevels[k] = v.get<int>();
				auto& cost = Obj(u, "cost");
				x.costReputation = Num(cost, "reputation");
				// 14.12.2026 (user, replaces the closed economy of 11.12.): built things cost a lot of gold plus resources (gold sink)
				x.costGold = (std::max)(0, Int(cost, "gold"));
				for (auto& [k, v] : Obj(cost, "materials").items()) {
					if (v.is_object()) x.materials.push_back({ k, Int(v, "qty"), (std::max)(1, Int(v, "minStars", 1)) });
					else if (v.is_number()) x.materials.push_back({ k, v.get<int>(), 1 });
				}
				x.build = Str(u, "build", "self");
				x.buildHours = Num(u, "buildHours");
				x.effects = Obj(u, "effects");
				cat.upgradeOrder.push_back(x.id);
				cat.upgrades[x.id] = std::move(x);
			}
		}

		// ---------------------------------------------------------------- crops.json (seeds as items, crops, garden tuning)
		std::vector<ModelPart> Parts(const json& v)
		{
			std::vector<ModelPart> out;
			auto one = [&](const json& p) {
				if (!p.is_object()) return;
				ModelPart m{ Str(p, "mesh"), static_cast<float>(Num(p, "scale", 1.0)), static_cast<float>(Num(p, "x")), static_cast<float>(Num(p, "y")),
					static_cast<float>(Num(p, "z")), static_cast<float>(Num(p, "rz")) };
				if (!m.mesh.empty()) out.push_back(std::move(m));
			};
			if (v.is_array())
				for (auto& p : v) one(p);
			else
				one(v);
			return out;
		}

		void LoadGardenTuning(Ctx& c, GardenTuning& g, const json& j)
		{
			for (auto& [k, v] : Obj(j, "plotCapacity").items())
				if (v.is_number()) g.capacity[k] = (std::max)(1, v.get<int>());
			if (auto& st = Arr(j, "stages"); !st.empty()) {
				g.stages.clear();
				for (auto& s : st) g.stages.emplace_back(Str(s, "id"), Num(s, "from"));
				std::sort(g.stages.begin(), g.stages.end(), [](auto& a, auto& b) { return a.second < b.second; });
			}
			g.regrowStart = std::clamp(Num(j, "regrowStartProgress", g.regrowStart), 0.0, 0.95);
			for (auto& [k, v] : Obj(j, "plantSpacing").items())
				if (v.is_number()) g.spacing[k] = v.get<double>();
			g.harvestMinutes = Num(j, "harvestMinutesPerPlant", g.harvestMinutes);
			g.plantMinutes = Num(j, "plantMinutesPerPlant", g.plantMinutes);
			g.waterMinutes = Num(j, "waterMinutesPerBed", g.waterMinutes);
			auto& w = Obj(j, "water");
			g.canCapacity = (std::max)(1.0, Num(w, "canCapacity", g.canCapacity));
			g.unitsPerPlant = (std::max)(0.0, Num(w, "unitsPerPlant", g.unitsPerPlant));
			g.hoursPerWatering = (std::max)(1.0, Num(w, "hoursPerWatering", g.hoursPerWatering));
			g.dryGrowthRate = std::clamp(Num(w, "dryGrowthRate", g.dryGrowthRate), 0.05, 1.0);
			g.waterQualityBonus = Num(w, "qualityBonus", g.waterQualityBonus);
			g.dryQualityPenalty = Num(w, "dryQualityPenalty", g.dryQualityPenalty);
			g.waterYieldBonus = Num(w, "yieldBonus", g.waterYieldBonus);
			g.dryYieldPenalty = Num(w, "dryYieldPenalty", g.dryYieldPenalty);
			g.minWaterShare = std::clamp(Num(w, "minWaterShare", g.minWaterShare), 0.0, 1.0);
			if (auto& fz = Obj(j, "fertilisers"); !fz.empty()) {
				g.fertilisers.clear();
				for (auto& [k, v] : fz.items())
					g.fertilisers.push_back({ k, Num(v, "qualityBonus", 0.25), Num(v, "yieldMult", 1.15), (std::max)(1, Int(v, "unitsPerBed", 1)) });
			}
			for (auto& [k, v] : Obj(j, "problems").items()) {
				GardenProblem p;
				p.id = k;
				p.name = Str(v, "name", k);
				p.action = Str(v, "action", "Treat");
				p.chancePerDay = std::clamp(Num(v, "chancePerDay", 0.1), 0.0, 1.0);
				p.dryMult = Num(v, "dryMult", 1.0);
				p.neglectPerDay = Num(v, "neglectPerDay");
				p.neglectCapDays = Num(v, "neglectCapDays", 4.0);
				p.weedMult = Num(v, "weedMult", 1.0);
				p.growthMult = std::clamp(Num(v, "growthMult", 1.0), 0.0, 1.0);
				p.qualityPenalty = Num(v, "qualityPenalty");
				p.yieldPenalty = std::clamp(Num(v, "yieldPenalty"), 0.0, 1.0);
				p.witherHours = (std::max)(1.0, Num(v, "witherHours", 72.0));
				p.dieEveryHours = (std::max)(1.0, Num(v, "dieEveryHours", 24.0));
				p.minutes = Num(v, "minutes", 10.0);
				p.minProgress = Num(v, "minProgress", 0.0);
				p.scarecrowMult = Num(v, "scarecrowMult", 1.0);
				auto& cure = Obj(v, "cure");
				p.cureLabel = Str(cure, "label");
				p.cureQty = (std::max)(0, Int(cure, "qty"));
				for (auto& x : Arr(cure, "anyOf")) {
					if (!x.is_string()) continue;
					auto id = x.get<std::string>();
					if (!c.cat->FindItem(id)) c.Warn(std::format("problem {}: unknown cure item {}", k, id));
					else p.cureItems.push_back(id);
				}
				if (p.cureQty > 0 && p.cureItems.empty()) p.cureQty = 0;
				g.problems.push_back(std::move(p));
			}
			for (auto& [k, v] : Obj(Obj(j, "visuals"), "problems").items())
				g.problemVisuals[k] = { Str(v, "mesh"), Str(v, "form"), static_cast<float>(Num(v, "scale", 1.0)), (std::max)(0, Int(v, "count", 1)), static_cast<float>(Num(v, "z")) };
			for (auto& x : Arr(j, "modelCredits"))
				if (x.is_string()) g.credits.push_back(x.get<std::string>());
			g.otherProblemMult = std::clamp(Num(j, "otherProblemMult", g.otherProblemMult), 0.0, 1.0);
			g.scarecrowRadius = Num(j, "scarecrowRadius", g.scarecrowRadius);
		if (auto bs = j.find("bedSlots"); bs != j.end() && bs->is_object()) {
			g.bedSlots = std::clamp(static_cast<int>(Num(*bs, "slots", 6)), 1, 12);
			g.plantsPerSlot = std::clamp(static_cast<int>(Num(*bs, "plantsPerSlot", 2)), 1, 4);
		}
			g.rainWaterHours = Num(j, "rainWaterHours", g.rainWaterHours);
			if (auto& se = Obj(j, "seasons"); !se.empty()) {
				auto& m = Arr(se, "months");
				for (std::size_t i = 0; i < 12 && i < m.size(); ++i)
					if (m[i].is_string()) g.seasonOfMonth[i] = m[i].get<std::string>();
				if (auto& fs = Arr(se, "frostSeasons"); !fs.empty()) {
					g.frostSeasons.clear();
					for (auto& x : fs)
						if (x.is_string()) g.frostSeasons.insert(x.get<std::string>());
				}
				g.frostDieHours = (std::max)(1.0, Num(se, "frostDieHours", g.frostDieHours));
				g.plantOnlyInSeason = Bool(se, "plantOnlyInSeason", g.plantOnlyInSeason);
			}
			// building
			auto cost = [&](const json& v) {
				GardenTuning::BuildCost bc;
				bc.upTo = Int(v, "upTo", 999);
				if (Int(v, "gold") > 0) c.Warn("garden build cost: gold ignored (closed economy)");
				bc.gold = 0;   // economy block 11.12.2026: never a gold cost
				bc.reputation = (std::max)(0.0, Num(v, "reputation"));
				for (auto& [rk, rv] : Obj(v, "requires").items())
					if (rv.is_number()) bc.gates[rk] = rv.get<int>();
				for (auto& [item, q] : Obj(v, "materials").items()) {
					if (!c.cat->FindItem(item)) {
						c.Warn(std::format("garden build cost: unknown material {}", item));
						continue;
					}
					if (q.is_array() && q.size() >= 1 && q[0].is_number())
						bc.materials.push_back({ item, q[0].get<int>(), q.size() > 1 && q[1].is_number() ? (std::max)(1, q[1].get<int>()) : 1 });
					else if (q.is_number())
						bc.materials.push_back({ item, q.get<int>(), 1 });
				}
				return bc;
			};
			if (auto& sb = Obj(j, "startBuilt"); !sb.empty()) {
				g.startBuilt.clear();
				for (auto& [k, v] : sb.items())
					if (v.is_number()) g.startBuilt[k] = (std::max)(0, v.get<int>());
			}
			for (auto& [k, v] : Obj(j, "buildMinutes").items())
				if (v.is_number()) g.buildMinutes[k] = v.get<double>();
			for (auto& [k, v] : Obj(j, "buildCosts").items()) {
				auto& list = g.buildCosts[k];
				for (auto& e : (v.is_array() ? v : json::array())) list.push_back(cost(e));
				std::sort(list.begin(), list.end(), [](auto& a, auto& b) { return a.upTo < b.upTo; });
			}
			for (auto& [k, v] : Obj(j, "siteLevels").items())
				if (v.is_array())
					for (auto& x : v) g.siteLevels[k].push_back(x.is_number() ? (std::max)(1, x.get<int>()) : 1);
			for (auto& x : Arr(j, "buildSites"))
				if (x.is_string()) g.buildSites.push_back(x.get<std::string>());
			if (auto db = j.find("defaultBorder"); db != j.end()) {
				if (db->is_string()) g.defaultBorder = db->get<std::string>();
				else if (db->is_object())
					for (auto& [k, v] : db->items())
						if (v.is_string()) g.defaultBorderBy[k] = v.get<std::string>();
			}
			if (auto bc = j.find("borderChoices"); bc != j.end()) {
				if (bc->is_array()) {
					for (auto& x : *bc)
						if (x.is_string()) g.borderChoices.push_back(x.get<std::string>());
				} else if (bc->is_object()) {
					for (auto& [k, v] : bc->items())
						if (v.is_array())
							for (auto& x : v)
								if (x.is_string()) g.borderChoicesBy[k].push_back(x.get<std::string>());
				}
			}
			for (auto& [k, v] : Obj(j, "borderCosts").items()) g.borderCosts[k] = cost(v);
			g.borderMinutes = Num(j, "borderMinutes", g.borderMinutes);
			for (auto& [k, v] : Obj(j, "borderEffects").items()) {
				GardenTuning::BorderEffect e;
				e.name = Str(v, "name", k);
				e.text = Str(v, "text", "");
				e.waterMult = Num(v, "waterMult", 1.0);
				e.wetHours = Num(v, "wetHours", 0.0);
				e.fertMult = Num(v, "fertMult", 1.0);
				e.starBonus = Num(v, "starBonus", 0.0);
				e.problemMult = Num(v, "problemMult", 1.0);
				e.growthMult = Num(v, "growthMult", 1.0);
				e.weedMult = Num(v, "weedMult", 1.0);
				e.pestMult = Num(v, "pestMult", 1.0);
				e.wetMult = (std::max)(0.1, Num(v, "wetMult", 1.0));
				e.frostProtect = v.is_object() && v.value("frostProtect", false);
				g.borderEffects[k] = std::move(e);
			}
			for (auto& e : Arr(Obj(j, "bedUpgrades"), "soil"))
				g.soilLevels.push_back({ Str(e, "name", "Better Soil"), Num(e, "qualityBonus"), cost(e) });
			g.bedUpgradeMinutes = Num(j, "bedUpgradeMinutes", g.bedUpgradeMinutes);
			auto& qv = Obj(j, "qualityVisual");
			for (int i = 0; i < kStars; ++i) {
				auto& sc = Arr(qv, "scaleByStar");
				if (i < static_cast<int>(sc.size()) && sc[i].is_number()) g.scaleByStar[i] = sc[i].get<double>();
				auto& rp = Arr(qv, "ripePartsByStar");
				if (i < static_cast<int>(rp.size()) && rp[i].is_number()) g.ripePartsByStar[i] = (std::max)(0, rp[i].get<int>());
			}
			g.problemScale = Num(qv, "problemScale", g.problemScale);
			g.dryScale = Num(qv, "dryScale", g.dryScale);
			g.activeModels = Str(j, "activeModels", g.activeModels);
			for (auto& [area, ms] : Obj(Obj(j, "modelSets"), g.activeModels.c_str()).items()) {
				GardenTuning::ModelSet set;
				auto soil = Parts(Obj(ms, "soil"));
				if (!soil.empty()) set.soil = soil[0];
				for (auto& a : Arr(ms, "anchors"))
					if (a.is_array() && a.size() >= 2)
						set.anchors.push_back({ a[0].is_number() ? a[0].get<float>() : 0.0f, a[1].is_number() ? a[1].get<float>() : 0.0f,
							a.size() > 2 && a[2].is_number() ? a[2].get<float>() : 0.0f });
				for (auto& [b, parts] : Obj(ms, "borders").items()) set.borders[b] = Parts(parts);
				for (auto& [o, parts] : Obj(ms, "overlays").items()) set.overlays[o] = Parts(parts);
				g.models[area] = std::move(set);
			}
		}

		void LoadCrops(Catalog& cat, const std::filesystem::path& dir)
		{
			Ctx c{ &cat, "crops.json" };
			auto j = ReadFile(c, dir / "crops.json");
			if (!j) return;
			for (auto& e : Arr(*j, "items")) {
				Item it;
				it.id = Str(e, "seedId");
				if (it.id.empty()) continue;
				it.name = Str(e, "seedName", it.id);
				it.category = "seed";
				it.baseValue = Num(e, "seedPriceGold1Star", 1.0);
				it.kind = ItemKind::kSeed;
				AddItem(c, std::move(it));
			}
			LoadGardenTuning(c, cat.garden, Obj(*j, "garden"));
			for (auto& e : Arr(*j, "items")) {
				Crop cr;
				cr.id = Str(e, "id");
				if (cr.id.empty() || cat.crops.contains(cr.id)) continue;
				cr.name = Str(e, "name", cr.id);
				cr.produce = Str(e, "produce");
				cr.seedId = Str(e, "seedId");
				cr.plot = Str(e, "plot", "bed");
				cr.growHours = (std::max)(1.0, Num(e, "growHours", 48.0));
				cr.yieldBase = (std::max)(0.0, Num(e, "yieldBase", 1.0));
				cr.yieldPerLevel = Num(e, "yieldPerGardenLevel");
				cr.regrowHours = (std::max)(0.0, Num(e, "regrowHours"));
				cr.maxHarvests = (std::max)(0, Int(e, "maxHarvests", 1));
				cr.minGardenLevel = (std::max)(1, Int(e, "minGardenLevel", 1));
				cr.seedReturnBase = Num(e, "seedReturnBase", 0.2);
				cr.xpPerHarvest = Num(e, "xpPerHarvest", 1.0);
				cr.waterNeed = (std::max)(0.0, Num(e, "waterNeed", 1.0));
				cr.placeholder = Bool(e, "modelsPlaceholder");
				for (auto& x : Arr(e, "seasons"))
					if (x.is_string()) cr.seasons.insert(x.get<std::string>());
				cr.hardy = Bool(e, "hardy");
				cr.plantable = Bool(e, "plantable", true);
				cr.orient = Str(e, "orient");
				cr.regrowVisual = Str(e, "regrowVisual");
			cr.slots = std::clamp(static_cast<int>(Num(e, "slots", 1)), 1, 6);          // garden block 2: bed slots taken
			cr.slotPlants = std::clamp(static_cast<int>(Num(e, "slotPlants", 2)), 1, 4);  // plants in those slots
			cr.seedTable = Bool(e, "seedTable", true);
				if (auto& fr = Obj(e, "fruiting"); !fr.empty()) {
					Crop::Fruiting f;
					f.fruit = Str(fr, "fruit");
					f.unripe = Str(fr, "unripe", f.fruit);
					f.scale = static_cast<float>(Num(fr, "scale", 1.0));
					f.unripeScale = static_cast<float>(Num(fr, "unripeScale", f.scale * 0.55));
					for (auto& a : Arr(fr, "anchors")) {
						Crop::Fruiting::Anchor an;
						if (a.is_array() && a.size() >= 3) {
							an.pos = { a[0].get<float>(), a[1].get<float>(), a[2].get<float>() };
						} else if (a.is_object()) {
							auto& p = Arr(a, "pos");
							if (p.size() >= 3) an.pos = { p[0].get<float>(), p[1].get<float>(), p[2].get<float>() };
							auto& m = Arr(a, "matrix");
							if (m.size() == 3) {
								for (int r = 0; r < 3; ++r)
									for (int k = 0; k < 3; ++k)
										if (m[r].is_array() && m[r].size() == 3) an.m[r * 3 + k] = m[r][k].get<float>();
								an.rotated = true;
							}
							an.scale = static_cast<float>(Num(a, "scale", 1.0));
						} else {
							continue;
						}
						f.anchors.push_back(an);
					}
					if (!f.fruit.empty()) cr.fruiting = std::move(f);
				}
				for (auto& b : Arr(e, "byproducts"))
					if (b.is_array() && b.size() >= 2 && b[0].is_string() && b[1].is_number()) {
						if (!cat.FindItem(b[0].get<std::string>())) c.Warn(std::format("crop {}: unknown byproduct {}", cr.id, b[0].get<std::string>()));
						else cr.byproducts.emplace_back(b[0].get<std::string>(), b[1].get<double>());
					}
				for (auto& [st, v] : Obj(e, "models").items()) cr.models[st] = Parts(v);
				if (!cat.FindItem(cr.produce)) {
					c.Warn(std::format("crop {}: produce {} unknown, skipped", cr.id, cr.produce));
					continue;
				}
				cat.cropOrder.push_back(cr.id);
				cat.crops[cr.id] = std::move(cr);
			}
		}

		// ---------------------------------------------------------------- dishes.json
		void LoadDishes(Catalog& cat, const std::filesystem::path& dir)
		{
			Ctx c{ &cat, "dishes.json" };
			auto j = ReadFile(c, dir / "dishes.json");
			if (!j) return;
			for (auto& s : Arr(*j, "stations")) cat.stations.push_back({ Str(s, "id"), Str(s, "name", Str(s, "id")) });
			for (auto& s : Arr(*j, "categories")) cat.categories.push_back({ Str(s, "id"), Str(s, "name", Str(s, "id")) });
			static const char* kTierNames[] = { "Hearth Cooking", "Tavern Fare", "Hold Kitchen", "Noble Table", "Master's Cuisine", "Legendary Recipes" };
			for (auto& t : Arr(*j, "tiers")) {
				Tier x{ Int(t, "tier", 1), Int(t, "minCookingLevel", 1), Str(t, "name") };
				if (x.name.empty()) x.name = (x.tier >= 1 && x.tier <= 6) ? kTierNames[x.tier - 1] : std::format("Tier {}", x.tier);
				cat.tiers.push_back(x);
			}
			std::sort(cat.tiers.begin(), cat.tiers.end(), [](auto& a, auto& b) { return a.tier < b.tier; });

			for (auto& e : Arr(*j, "items")) {
				Dish d;
				d.id = Str(e, "id");
				if (d.id.empty()) {
					c.Warn("recipe without id skipped");
					continue;
				}
				if (cat.dishes.contains(d.id)) {
					c.Warn(std::format("duplicate recipe '{}' ignored", d.id));
					continue;
				}
				d.name = Str(e, "name", d.id);
				d.category = Str(e, "category");
				d.tier = std::clamp(Int(e, "tier", 1), 1, 6);
				d.minLevel = (std::max)(1, Int(e, "minCookingLevel", 1));
				d.difficulty = std::clamp(Int(e, "difficulty", 1), 1, 5);
				d.station = Str(e, "station", "hearth");
				d.cookMinutes = (std::max)(1.0, Num(e, "cookMinutes", 30.0));
				d.agingHours = (std::max)(0.0, Num(e, "agingHours"));
				d.requiresScroll = Bool(e, "requiresRecipeScroll");
				d.xpPerCook = (std::max)(0.0, Num(e, "xpPerCook"));
				d.sellable = Bool(e, "sellable");
				d.basePriceGold = Num(e, "basePriceGold");
				d.baseReputation = Num(e, "baseReputation");
				d.courseType = Str(e, "courseType");
				if (auto& lg = Obj(e, "legend"); lg.is_object() && !lg.empty()) {   // 14.12.2026 legend dishes
					d.legend = true;
					d.legendUnlock = Str(lg, "unlock", "ingredient");
					for (auto& k : Arr(lg, "keys"))
						if (k.is_string()) d.legendKeys.push_back(k.get<std::string>());
					d.legendRep = Num(lg, "firstServeRep");
					d.legendGold = Num(lg, "firstServeGold");
				}
				{
					int k = 0;
					for (auto& v : Arr(e, "priceByStar"))
						if (k < 5 && v.is_number()) d.priceStar[k++] = (std::max)(0.0, v.get<double>());
				}
				auto& out = Obj(e, "output");
				d.outputIsDish = Str(out, "type", "dish") != "ingredient";
				d.outputId = Str(out, "id", d.id);
				d.outputQty = (std::max)(1, Int(out, "qty", 1));
				d.cask = Bool(out, "cask");   // 19.12.2026 drink casks
				bool ok = true;
				for (auto& s : Arr(e, "slots")) {
					Slot sl;
					sl.index = Int(s, "slot", static_cast<int>(d.slots.size()));
					sl.qty = (std::max)(1, Int(s, "qty", 1));
					sl.role = Str(s, "role", "standard");
					sl.weight = Num(s, "weight", sl.role == "main" ? 2.0 : sl.role == "seasoning" ? 0.5 : 1.0);
					sl.optional = Bool(s, "optional");
					for (auto& a : Arr(s, "accepts")) {
						if (!a.is_string()) continue;
						auto raw = a.get<std::string>();
						sl.acceptsRaw.push_back(raw);
						if (raw.starts_with('@')) {
							auto g = cat.groups.find(raw.substr(1));
							if (g == cat.groups.end()) {
								c.Warn(std::format("{}: unknown group {}", d.id, raw));
								continue;
							}
							for (auto& id : g->second) {
								if (!cat.FindItem(id)) c.Warn(std::format("{}: group {} names unknown item {}", d.id, raw, id));
								else if (std::find(sl.options.begin(), sl.options.end(), id) == sl.options.end()) sl.options.push_back(id);
							}
						} else if (!cat.FindItem(raw)) {
							c.Warn(std::format("{}: unknown ingredient {}", d.id, raw));
						} else if (std::find(sl.options.begin(), sl.options.end(), raw) == sl.options.end()) {
							sl.options.push_back(raw);
						}
					}
					if (sl.options.empty()) {
						if (sl.optional) {
							c.Warn(std::format("{}: optional slot {} has no valid ingredient, dropped", d.id, sl.index));
							continue;
						}
						c.Error(std::format("{}: slot {} has no valid ingredient - recipe disabled", d.id, sl.index));
						ok = false;
					}
					d.slots.push_back(std::move(sl));
				}
				for (std::size_t i = 0; i < d.slots.size(); ++i) d.slots[i].index = static_cast<int>(i);
				if (d.slots.empty()) {
					c.Error(std::format("{}: no slots - recipe disabled", d.id));
					ok = false;
				}
				if (!d.outputIsDish && !cat.FindItem(d.outputId)) {
					c.Error(std::format("{}: output ingredient '{}' unknown - recipe disabled", d.id, d.outputId));
					ok = false;
				}
				if (!ok) continue;
				cat.dishOrder.push_back(d.id);
				cat.dishes[d.id] = std::move(d);
			}
		}

		// 15.12.2026 user (cooking flow): the stations make the parts, the plating table puts the dish together. Every pot / grill / oven
		// recipe whose ingredients have to be cut first gets a step at the prep table: recipe "prep_<dish>" takes exactly those slots
		// (same choices, same stars -> the prepared part carries their quality) and makes the part "prep_<dish>", which the cooking
		// step then needs instead of the raw pieces. Derived from the data, no hand-written list.
		void SynthesizePrep(Catalog& cat)
		{
			static const std::set<std::string> cut{ "vegetable", "fruit", "meat", "fish", "poultry", "seafood", "mushroom", "herb" };
			const Item* tmpl = cat.FindItem("broth_vegetable");
			int made = 0;
			auto order = cat.dishOrder;
			for (auto& id : order) {
				auto& d = cat.dishes.at(id);
				if (d.station != "hearth" && d.station != "grill" && d.station != "oven") continue;
				std::vector<Slot> moved, keep;
				for (auto& s : d.slots) {
					bool all = !s.options.empty() && std::ranges::all_of(s.options, [&](const std::string& o) {
						auto it = cat.FindItem(o);
						return it && cut.contains(it->category);
					});
					(all ? moved : keep).push_back(s);
				}
				if (moved.empty() || std::ranges::all_of(moved, [](const Slot& s) { return s.optional; })) continue;
				std::string pid = "prep_" + d.id;
				if (cat.items.contains(pid) || cat.dishes.contains(pid)) continue;
				Item it = tmpl ? *tmpl : Item{};
				it.id = pid;
				it.name = std::format("Cut for {}", d.name);
				it.category = "intermediate";
				it.baseValue = 0.0;
				it.vanilla.reset();
				cat.items[pid] = it;
				cat.itemOrder.push_back(pid);
				Dish p;
				p.id = pid;
				p.name = std::format("Cut for {}", d.name);
				p.category = "intermediate";
				p.tier = d.tier;
				p.minLevel = d.minLevel;
				p.difficulty = 1;
				p.station = "board";
				p.outputIsDish = false;
				p.outputId = pid;
				p.outputQty = 1;
				int pieces = 0;
				double w = 0.0;
				for (auto& s : moved) {
					pieces += s.qty;
					if (!s.optional) w += s.weight;
				}
				p.cookMinutes = std::clamp(3.0 * pieces, 5.0, 30.0);   // game minutes of cutting per batch
				p.xpPerCook = d.xpPerCook * 0.25;
				p.slots = moved;
				for (std::size_t i = 0; i < p.slots.size(); ++i) p.slots[i].index = static_cast<int>(i);
				Slot ps;
				ps.acceptsRaw = { pid };
				ps.options = { pid };
				ps.qty = 1;
				ps.role = "main";
				ps.weight = (std::max)(1.0, w);
				keep.insert(keep.begin(), ps);
				for (std::size_t i = 0; i < keep.size(); ++i) keep[i].index = static_cast<int>(i);
				d.slots = std::move(keep);
				cat.dishes[pid] = std::move(p);
				cat.dishOrder.push_back(pid);
				++made;
			}
			logger::info("data: {} cutting steps at the prep table derived from the recipes", made);
		}

		// ---------------------------------------------------------------- levels.json
		void LoadLevels(Catalog& cat, const std::filesystem::path& dir)
		{
			Ctx c{ &cat, "levels.json" };
			auto j = ReadFile(c, dir / "levels.json");
			if (!j) return;
			for (auto& [name, cv] : Obj(*j, "curves").items()) {
				if (!cv.is_object()) continue;
				Curve curve;
				curve.maxLevel = (std::max)(1, Int(cv, "maxLevel", 20));
				curve.xpToNext.assign(curve.maxLevel, 0.0);
				for (auto& row : Arr(cv, "table")) {
					int l = Int(row, "level");
					if (l >= 1 && l <= curve.maxLevel) curve.xpToNext[l - 1] = Num(row, "xpToNext");
				}
				bool bad = false;
				for (int l = 1; l < curve.maxLevel; ++l)
					if (curve.xpToNext[l - 1] <= 0.0) bad = true;
				if (bad) c.Warn(std::format("curve {} has missing levels (those level up for free)", name));
				cat.curves[name] = std::move(curve);
			}
			for (auto& r : Arr(*j, "renownRanks")) cat.renown.push_back({ Int(r, "rank", 1), Str(r, "name"), Num(r, "lifetimeReputation") });
			std::sort(cat.renown.begin(), cat.renown.end(), [](auto& a, auto& b) { return a.rank < b.rank; });
			auto& sm = Obj(*j, "starMultipliers");
			auto readStars = [&](const char* key, std::array<double, kStars>& out) {
				auto& o = Obj(sm, key);
				for (int s = 1; s <= kStars; ++s) out[s - 1] = Num(o, std::to_string(s).c_str(), out[s - 1]);
			};
			readStars("goldValue", cat.starGold);
			readStars("reputation", cat.starRep);
			readStars("cookingXp", cat.starXp);
			auto& g = Obj(Obj(*j, "formulas"), "gathering");
			cat.gather.sigma = Num(g, "sigma", cat.gather.sigma);
			cat.gather.nightBonus = Num(g, "nightBonus", cat.gather.nightBonus);
			cat.gather.zoneBonus = Zone4(g, "zoneQualityBonus");
			if (Arr(g, "zoneQualityBonus").empty()) cat.gather.zoneBonus = { 0.0, 0.1, 0.2, 0.35 };
			cat.garden.sigma = Num(Obj(Obj(*j, "formulas"), "garden"), "sigma", cat.garden.sigma);
			for (auto& [k, v] : Obj(g, "rarityShift").items())
				if (v.is_number()) cat.gather.rarityShift[k] = v.get<double>();
		}

		// ---------------------------------------------------------------- forest_spawn_tables.json
		void LoadSpawnTables(Catalog& cat, const std::filesystem::path& dir)
		{
			Ctx c{ &cat, "forest_spawn_tables.json" };
			auto j = ReadFile(c, dir / "forest_spawn_tables.json");
			if (!j) return;
			auto& t = Obj(*j, "tunables");
			cat.gather.zoneRareBonus = Num(t, "ZONE_RARE_BONUS", cat.gather.zoneRareBonus);
			cat.gather.nightDayResourceMult = Num(t, "nightDayResourceMult", cat.gather.nightDayResourceMult);
			cat.gather.nightStart = Int(t, "NIGHT_START_HOUR", cat.gather.nightStart);
			cat.gather.nightEnd = Int(t, "NIGHT_END_HOUR", cat.gather.nightEnd);
			if (auto& ls = Obj(*j, "legendarySeeds"); ls.is_object() && !ls.empty()) {   // block 5
				auto& L = cat.legendarySeeds;
				L.chance = Num(ls, "chance", L.chance);
				L.nightBonus = Num(ls, "nightBonus", L.nightBonus);
				L.perForestLevel = Num(ls, "perForestLevel", L.perForestLevel);
				L.cap = Num(ls, "cap", L.cap);
				L.yieldMult = Num(ls, "yieldMult", L.yieldMult);
			}
			for (auto& [name, arr] : Obj(*j, "tables").items()) {
				if (!arr.is_array()) continue;
				if (name == "forage_seed_drops") {   // block 5
					for (auto& e : arr) {
						ForageSeedDrop d{ Str(e, "seedId"), Num(e, "chance"), Int(e, "min", 1), Int(e, "max", 1) };
						auto item = Str(e, "item");
						if (!cat.FindItem(d.seedId) || !cat.FindItem(item)) {
							c.Warn(std::format("forage_seed_drops: unknown item {} / seed {}", item, d.seedId));
							continue;
						}
						cat.forageSeeds[item] = d;
					}
					continue;
				}
				if (name == "wild_seeds") {
					for (auto& e : arr) {
						WildSeed w{ Str(e, "seedId"), Num(e, "weight"), Int(e, "minForestLevel", 1), Bool(e, "nightOnly") };
						if (!cat.FindItem(w.seedId)) {
							c.Warn(std::format("wild_seeds: unknown seed {}", w.seedId));
							continue;
						}
						cat.wildSeeds.push_back(w);
					}
					continue;
				}
				auto& list = cat.tables[name];
				for (auto& e : arr) {
					SpawnEntry s;
					s.id = Str(e, "id");
					if (s.id.empty()) continue;
					s.kind = Str(e, "kind");
					s.rarity = Str(e, "rarity", "common");
					s.baseWeight = Num(e, "baseWeight");
					s.weightPerLevel = Num(e, "weightPerForestLevel");
					s.minForestLevel = Int(e, "minForestLevel", 1);
					s.zoneMult = Zone4(e, "zoneMult");
					s.zoneRareFactor = Num(e, "zoneRareFactor");
					s.nightOnly = Bool(e, "nightOnly");
					s.dayOnly = Bool(e, "dayOnly");
					s.catchDifficulty = Num(e, "catchDifficulty");
					s.gives = Drops(Arr(e, "gives"));
					s.xp = Num(e, "xp");
					s.spawnForm = Str(e, "spawnForm");
					for (auto& g : s.gives)
						if (!g.item.starts_with("seed_random") && !cat.FindItem(g.item)) c.Warn(std::format("{}/{}: unknown item {}", name, s.id, g.item));
					list.push_back(std::move(s));
				}
			}
		}

		// ---------------------------------------------------------------- fish.json
		void LoadFish(Catalog& cat, const std::filesystem::path& dir)
		{
			Ctx c{ &cat, "fish.json" };
			auto j = ReadFile(c, dir / "fish.json");
			if (!j) return;
			auto& sc = Obj(*j, "spotCatches");
			cat.gather.spotCatchMin = (std::max)(1, Int(sc, "min", 1));
			cat.gather.spotCatchMax = (std::max)(cat.gather.spotCatchMin, Int(sc, "max", 3));
			cat.gather.spotLostOnFail = Num(sc, "spotLostOnFailChance", 0.5);
			for (auto& e : Arr(*j, "species")) {
				FishSpecies f;
				f.id = Str(e, "id");
				if (f.id.empty()) continue;
				f.ingredient = Str(e, "ingredient", f.id);
				f.name = Str(e, "name", f.id);
				f.rarity = Str(e, "rarity", "common");
				f.water = Str(e, "water", "both");
				f.minForestLevel = Int(e, "minForestLevel", 1);
				f.nightOnly = Bool(e, "nightOnly");
				f.catchDifficulty = Num(e, "catchDifficulty");
				f.xp = Num(e, "xp");
				f.countMin = (std::max)(1, Int(e, "countMin", 1));
				f.countMax = (std::max)(f.countMin, Int(e, "countMax", 1));
				if (!cat.FindItem(f.ingredient)) {
					c.Warn(std::format("fish {}: ingredient {} unknown, skipped", f.id, f.ingredient));
					continue;
				}
				cat.fish[f.id] = std::move(f);
			}
		}

		// ---------------------------------------------------------------- animals.json
		void LoadAnimals(Catalog& cat, const std::filesystem::path& dir)
		{
			Ctx c{ &cat, "animals.json" };
			auto j = ReadFile(c, dir / "animals.json");
			if (!j) return;
			for (auto& e : Arr(*j, "farm")) {
				FarmAnimal f;
				f.id = Str(e, "id");
				if (f.id.empty()) continue;
				f.name = Str(e, "name", f.id);
				f.housing = Str(e, "housing");
				f.price = Int(e, "priceGold");
				f.feedPerDay = Num(e, "feedPerDay");
				f.product = Str(e, "product");
				f.productPerDay = Num(e, "productPerDay");
				f.fattenPerDay = Num(e, "fattenPerDay");
				f.fattenRation = Num(e, "fattenPerDayWithRation", f.fattenPerDay);
				f.rationExtraFeed = Num(e, "rationExtraFeed");
				f.slaughterFatten = Num(e, "slaughterRequiresFatten");
				f.drops = Drops(Arr(e, "slaughterDrops"));
				f.actor = Str(e, "actor");
				f.actorMesh = Str(e, "actorMesh");
				f.beddingPerDay = Num(e, "beddingPerDay");
				f.raw = e;
				if (!f.product.empty() && !cat.FindItem(f.product)) c.Warn(std::format("farm {}: unknown product {}", f.id, f.product));
				cat.farm.push_back(std::move(f));
			}
			cat.butchery = Obj(*j, "butchery");
			{
				auto& h = Obj(*j, "husbandry");
				auto& t = cat.husbandry;
				t.raw = h;
				t.feedItem = Str(h, "feedItem", t.feedItem);
				t.basketDays = Num(h, "basketDays", t.basketDays);
				t.muBase = Num(h, "muBase", t.muBase);
				t.muPerFeedStar = Num(h, "muPerFeedStar", t.muPerFeedStar);
				t.productSigma = Num(h, "productSigma", t.productSigma);
				t.beddingItem = Str(h, "beddingItem", t.beddingItem);
				t.coldFattenLoss = Num(h, "coldFattenLoss", t.coldFattenLoss);
				t.coldProductMult = Num(h, "coldProductMult", t.coldProductMult);
				t.coldMuPenalty = Num(h, "coldMuPenalty", t.coldMuPenalty);
				t.feedHistoryDays = (std::max)(1, Int(h, "feedHistoryDays", t.feedHistoryDays));
				t.unfedFattenLoss = Num(h, "unfedFattenLoss", t.unfedFattenLoss);
				t.maxFatten = (std::max)(1.0, Num(h, "maxFatten", t.maxFatten));
				t.fattenStarBonus = Num(h, "fattenStarBonus", t.fattenStarBonus);
				t.honeyMuBase = Num(h, "honeyMuBase", t.honeyMuBase);
				t.honeyPerBed = Num(h, "honeyPerBloomingBed", t.honeyPerBed);
				t.honeyMaxBloom = Num(h, "honeyMaxBloomBonus", t.honeyMaxBloom);
				for (auto& x : Arr(h, "bloomingCrops"))
					if (x.is_string()) t.bloomingCrops.push_back(x.get<std::string>());
				t.scaleMin = Num(h, "scaleMin", t.scaleMin);
				t.scaleMax = Num(h, "scaleMax", t.scaleMax);
				t.collectMinutes = Num(h, "collectMinutes", t.collectMinutes);
				t.slaughterMinutes = Num(h, "slaughterMinutes", t.slaughterMinutes);
				t.buyMinutes = Num(h, "buyMinutes", t.buyMinutes);
				for (auto& [k, v] : Obj(h, "housing").items())
					t.housing[k] = { k, Str(v, "name", k), Str(v, "upgrade"), Str(v, "capacity"), Str(v, "pen") };
				if (auto& pd = Obj(h, "fishPond"); !pd.empty()) {
					auto& p = t.pond;
					p.upgrade = Str(pd, "upgrade", p.upgrade);
					p.capacityKey = Str(pd, "capacity", p.capacityKey);
					p.feedItem = Str(pd, "feedItem", p.feedItem);
					p.feedPerFishDay = Num(pd, "feedPerFishDay", p.feedPerFishDay);
					p.muBase = Num(pd, "muBase", p.muBase);
					p.muPerFeedStar = Num(pd, "muPerFeedStar", p.muPerFeedStar);
					p.sigma = Num(pd, "sigma", p.sigma);
					p.stockFromCatchGrowth = Num(pd, "stockFromCatchGrowth", p.stockFromCatchGrowth);
					p.harvestMinutes = Num(pd, "harvestMinutes", p.harvestMinutes);
					p.stockMinutes = Num(pd, "stockMinutes", p.stockMinutes);
					for (auto& [sid, sv] : Obj(pd, "species").items()) {
						if (!cat.FindItem(sid)) {
							c.Warn(std::format("fish pond: unknown fish {}", sid));
							continue;
						}
						HusbandryTuning::PondSpecies ps;
						ps.fryPrice = Int(sv, "fryPrice", 10);
						ps.growthPerDay = Num(sv, "growthPerDay", 10.0);
						auto& cnt = Arr(sv, "count");
						if (cnt.size() >= 2) {
							ps.countMin = cnt[0].get<int>();
							ps.countMax = (std::max)(ps.countMin, cnt[1].get<int>());
						}
						p.species[sid] = ps;
					}
				}
				for (auto& [k, v] : Obj(h, "names").items())
					if (v.is_array())
						for (auto& x : v)
							if (x.is_string()) t.names[k].push_back(x.get<std::string>());
				if (!t.feedItem.empty() && !cat.FindItem(t.feedItem)) c.Warn(std::format("husbandry: unknown feed item {}", t.feedItem));
			}
			for (auto& e : Arr(*j, "wild")) {
				Animal a;
				a.id = Str(e, "id");
				if (a.id.empty()) continue;
				a.name = Str(e, "name", a.id);
				a.dangerous = Bool(e, "dangerous");
				a.drops = Drops(Arr(e, "drops"));
				a.xp = Num(e, "xp");
				a.forestXp = Num(e, "forestXp", (std::max)(5.0, a.xp / 2.0));
				a.minForestLevel = Int(e, "minForestLevel", 1);
				a.nightOnly = Bool(e, "nightOnly");
				a.starBonus = Num(e, "starBonus");
				// the design notes "+0.3 Sternmittel" for the luminous hare in the free text note
				auto note = Str(e, "note");
				if (auto p = note.find("Sternmittel"); p != std::string::npos && a.starBonus == 0.0) {
					auto plus = note.rfind('+', p);
					if (plus != std::string::npos) {
						try {
							a.starBonus = std::stod(note.substr(plus + 1));
						} catch (...) {}
					}
				}
				for (auto& d : a.drops)
					if (!cat.FindItem(d.item)) c.Warn(std::format("animal {}: unknown drop {}", a.id, d.item));
				cat.animals[a.id] = std::move(a);
			}
		}

		// ---------------------------------------------------------------- economy.json (forest economy, phase A)
		void LoadEconomy(Catalog& cat, const std::filesystem::path& dir)
		{
			Ctx c{ &cat, "economy.json" };
			auto j = ReadFile(c, dir / "economy.json");
			if (!j) return;
			cat.mining = Obj(*j, "mining");
			cat.leather = Obj(*j, "leather");
			cat.craft = Obj(*j, "craft");
			cat.maxOrderQty = (std::max)(1, Int(*j, "maxOrderQty", 99));
			for (auto& [k, v] : Obj(*j, "storageBase").items())
				if (v.is_number()) cat.storageBase[k] = v.get<double>();
			for (auto& t : Arr(Obj(*j, "terrace"), "stones")) {
				Catalog::TerraceStone s;
				s.id = Str(t, "id");
				s.name = Str(t, "name", s.id.c_str());
				s.text = Str(t, "text");
				s.cost.reputation = (std::max)(0.0, Num(t, "reputation"));
				for (auto& [item, q] : Obj(t, "materials").items()) {
					if (cat.FindItem(item) && q.is_number()) s.cost.materials.push_back({ item, q.get<int>(), 1 });
					else c.Warn(std::format("terrace {}: unknown material {}", s.id, item));
				}
				s.woodMult = (std::max)(1.0, Num(t, "woodMult", 1.0));
				s.stoneMult = (std::max)(1.0, Num(t, "stoneMult", 1.0));
				s.extraChance = std::clamp(Num(t, "extraChance"), 0.0, 1.0);
				for (auto& [k, v] : Obj(t, "timeMult").items())
					if (v.is_number()) s.timeMult[k] = (std::max)(0.1, v.get<double>());
				cat.terraceStones.push_back(std::move(s));
			}
			for (auto& n : Arr(*j, "nodes")) {
				NodeDef d;
				d.id = Str(n, "id");
				d.record = Str(n, "record");
				d.kind = Str(n, "kind", "rock");
				d.tool = Str(n, "tool", "pickaxe");
				d.item = Str(n, "item");
				d.rarity = Str(n, "rarity", "common");
				d.name = Str(n, "name");
				d.hp = (std::max)(1.0, Num(n, "hp", 8.0));
				d.minTool = Int(n, "minTool", 1);
				d.yieldMin = Int(n, "yieldMin", 1);
				d.yieldMax = (std::max)(d.yieldMin, Int(n, "yieldMax", d.yieldMin));
				d.xp = Num(n, "xp");
				d.rich = Bool(n, "rich");
				d.ore = Bool(n, "ore");
				if (d.id.empty() || d.record.empty()) continue;
				if (!cat.FindItem(d.item)) c.Warn(std::format("node {} gives unknown item {}", d.id, d.item));
				cat.nodes.push_back(std::move(d));
			}
			for (auto& [sid, sj] : Obj(*j, "stations").items()) {
				ProcStation ps;
				ps.id = sid;
				ps.name = Str(sj, "name", sid);
				ps.upgrade = Str(sj, "upgrade", sid);
				ps.skill = Str(sj, "skill", "mining");
				ps.skillSpeedPerLevel = Num(sj, "skillSpeedPerLevel", 0.01);
				ps.skillSpeedMax = Num(sj, "skillSpeedMax", 0.2);
				ps.xpPerUnit = Num(sj, "xpPerUnit", 1.0);
				for (auto& f : Arr(sj, "fuel"))
					if (f.is_string()) ps.fuel.push_back(f.get<std::string>());
				for (auto& [lv, arr] : Obj(sj, "levels").items())
					if (arr.is_array() && arr.size() >= 3)
						ps.levels[std::atoi(lv.c_str())] = { arr[0].get<double>(), arr[1].get<double>(), arr[2].get<double>(), arr.size() >= 4 ? arr[3].get<double>() : 1.0 };
				for (auto& r : Arr(sj, "recipes")) {
					ProcRecipe pr;
					pr.id = Str(r, "id");
					pr.output = Str(r, "output");
					pr.qty = (std::max)(1, Int(r, "qty", 1));
					pr.fuel = Int(r, "fuel", 0);
					pr.hours = (std::max)(0.01, Num(r, "hours", 1.0));
					for (auto& [k, v] : Obj(r, "inputs").items())
						if (v.is_number()) pr.inputs[k] = v.get<int>();
					pr.name = Str(r, "name");
					pr.give = Str(r, "give");
					pr.maxQty = (std::max)(0, Int(r, "maxQty", 0));
					pr.tier = Int(r, "tier", -1);
					pr.kind = Str(r, "kind");
					if (pr.give.empty() && !pr.output.starts_with("crockery:") && !cat.FindItem(pr.output)) c.Warn(std::format("station {}: recipe {} makes unknown item {}", sid, pr.id, pr.output));
					ps.recipes.push_back(std::move(pr));
				}
				cat.procStations[sid] = std::move(ps);
			}
			logger::info("economy: {} nodes, {} processing station(s), storage base {} value(s)", cat.nodes.size(), cat.procStations.size(), cat.storageBase.size());
		}

		std::shared_ptr<const Catalog> g_catalog = std::make_shared<Catalog>();
		std::mutex                     g_catalogLock;
	}

	namespace Data
	{
		std::filesystem::path Directory() { return std::filesystem::path("Data/SKSE/Plugins/Delicious/data"); }

		bool Load()
		{
			auto cat = std::make_shared<Catalog>();
			auto dir = Directory();
			logger::info("loading data from {}", std::filesystem::absolute(dir).string());
			// order matters: items first, recipes and tables reference them
			LoadIngredients(*cat, dir);
			LoadWood(*cat, dir);
			LoadUpgrades(*cat, dir);
			LoadCrops(*cat, dir);
			LoadLevels(*cat, dir);
			LoadDishes(*cat, dir);
			SynthesizePrep(*cat);
			LoadSpawnTables(*cat, dir);
			LoadFish(*cat, dir);
			LoadAnimals(*cat, dir);
			LoadEconomy(*cat, dir);

			// cross checks of the upgrade data
			Ctx c{ cat.get(), "upgrades.json" };
			for (auto& [id, u] : cat->upgrades) {
				for (auto& r : u.prereqs)
					if (!cat->upgrades.contains(r)) c.Warn(std::format("{} requires unknown upgrade {}", id, r));
				for (auto& m : u.materials)
					if (!cat->FindItem(m.item)) c.Warn(std::format("{} costs unknown material {}", id, m.item));
			}
			for (const char* skill : { "cooking", "garden", "forest", "fishing", "hunting", "foraging", "woodcutting", "delving", "mining", "husbandry" })
				if (!cat->curves.contains(skill)) c.Warn(std::format("levels.json: curve '{}' missing, using level cap 20 without XP table", skill));

			logger::info("data: {} items, {} groups, {} recipes, {} upgrades, {} fish, {} animals, {} woods, {} crops - {} warning(s), {} error(s)",
				cat->items.size(), cat->groups.size(), cat->dishes.size(), cat->upgrades.size(), cat->fish.size(), cat->animals.size(), cat->woods.size(), cat->crops.size(),
				cat->warnings, cat->errors);
			bool usable = !cat->dishes.empty() && !cat->items.empty();
			{
				std::scoped_lock l(g_catalogLock);
				g_catalog = cat;
			}
			return usable;
		}

		std::shared_ptr<const Catalog> Get()
		{
			std::scoped_lock l(g_catalogLock);
			return g_catalog;
		}
	}
}
