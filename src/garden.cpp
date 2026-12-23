#include "perf.h"
#include "garden.h"
#include "story.h"
#include "config.h"
#include "espindex.h"
#include "husbandry.h"
#include "seasons.h"
#include "util.h"
#include "gathering.h"
#include "skills.h"

namespace DIS::Garden
{
	namespace
	{
		constexpr int    kLegendaryStar = 6;      // block 5: seedStar of a Legendary planting (forest seeds only)
		constexpr double kSeedStarOffset = -0.4;  // mu = seedStar - 0.4 + ...
		constexpr double kMuPerLevel = 0.08;
		constexpr double kStepHours = 6.0;        // problem rolls / growth integration step
		constexpr double kSeedExtraChance = 0.25;
		constexpr int    kSeedTableIn = 3, kSeedTableOut = 2, kSeedTableOutExotic = 1;
		constexpr double kSeedTableMinutes = 5.0, kSeedTableXp = 1.0;
		constexpr int    kCompostBurnt = 2, kCompostPlants = 3;
		constexpr double kCompostHours = 24.0;
		constexpr const char* kCompostItem = "compost";

		std::string UiStar(int s)
		{
			if (s >= kLegendaryStar) return "(Legendary)";   // block 5
			static const char kStar[] = { static_cast<char>(0xE2), static_cast<char>(0x98), static_cast<char>(0x85), 0 };
			return std::string(kStar) + std::to_string(s);
		}

		const char* AreaName(const std::string& a) { return a == "field" ? "South Beds" : a == "orchard" ? "Orchard" : a == "greenhouse" ? "Greenhouse" : "Beds"; }   // 11.12. user: every bed is a "Garden Bed"
		const char* PlotWord(const std::string& a) { return a == "orchard" ? "orchard plot" : a == "greenhouse" ? "greenhouse bed" : "garden bed"; }

		// units of an item with at least minStars stars
		int HaveMat(const State& st, const std::string& item, int minStars)
		{
			int n = 0;
			for (int s = (std::max)(1, minStars); s <= kStars; ++s) n += State::Count(st.stock, item, s);
			return n;
		}

		std::string RequireReason(const Catalog& cat, const State& st, const std::map<std::string, int>& req)
		{
			if (req.empty()) return {};
			auto fx = Rules::ComputeEffects(cat, st);
			for (auto& [k, v] : req) {
				if (k == "forestZone" && fx.zonesUnlocked < v) return std::format("Requires forest zone {} to be unlocked.", v);
				if (k == "houseStage" && fx.houseStage < v) return std::format("Requires house stage {}.", v);
				if (k == "reputation" && st.lifetimeReputation + 1e-6 < v) return std::format("Requires {} renown.", v);
				if (auto sk = ParseSkill(k); sk && st.Level(*sk) < v) return std::format("Requires {} level {}.", SkillName(*sk), v);
			}
			return {};
		}

		std::string CostReason(const Catalog& cat, const State& st, const GardenTuning::BuildCost& c)
		{
			if (auto r = RequireReason(cat, st, c.gates); !r.empty()) return r;
			std::string miss;
			for (auto& m : c.materials) {
				int have = HaveMat(st, m.item, m.minStars);
				if (have < m.qty)
					miss += std::format("{}{} {}{} ({} of {})", miss.empty() ? "" : ", ", m.qty, cat.ItemName(m.item), m.minStars > 1 ? std::format(" {}+", Stars(m.minStars)) : "", have, m.qty);
			}
			if (c.gold > 0 && Game::PlayerGold() < c.gold) miss += std::format("{}{} gold", miss.empty() ? "" : ", ", c.gold);
			if (c.reputation > 0.0 && st.reputation + 1e-6 < c.reputation) miss += std::format("{}{:.0f} reputation", miss.empty() ? "" : ", ", c.reputation);
			return miss.empty() ? std::string{} : "Missing: " + miss + ".";
		}

		void PayCost(State& st, const GardenTuning::BuildCost& c)
		{
			for (auto& m : c.materials) {
				int left = m.qty;
				for (int s = (std::max)(1, m.minStars); s <= kStars && left > 0; ++s) {  // cheapest allowed stars first
					int n = (std::min)(left, State::Count(st.stock, m.item, s));
					if (n > 0) {
						State::Remove(st.stock, m.item, s, n);
						left -= n;
					}
				}
			}
			State::Prune(st.stock);
			if (c.gold > 0) Game::RemovePlayerGold(c.gold);
			if (c.reputation > 0.0) Rules::SpendReputation(st, c.reputation);
		}

		json CostJson(const Catalog& cat, const State& st, const GardenTuning::BuildCost& c)
		{
			json mats = json::array();
			for (auto& m : c.materials)
				mats.push_back({ { "id", m.item }, { "name", cat.ItemName(m.item) }, { "qty", m.qty }, { "minStars", m.minStars }, { "have", HaveMat(st, m.item, m.minStars) } });
			return { { "materials", mats }, { "gold", c.gold }, { "reputation", c.reputation }, { "missing", CostReason(cat, st, c) } };
		}

		// ------------------------------------------------------------------------------------------- world forms
		struct World
		{
			bool                                             ready{ false };
			RE::TESWorldSpace*                               world{ nullptr };
			std::map<std::string, std::vector<RE::TESObjectREFR*>> plots;  // area -> refs in plot order
			std::vector<std::pair<std::string, RE::TESObjectREFR*>> markers;  // upgrade id -> marker
			RE::TESBoundObject*                              seeded{ nullptr };
			std::map<std::string, RE::TESBoundObject*>       bases;        // "crop|stage|part" -> activator
			std::map<std::string, RE::TESBoundObject*>       problemBase;  // problem/withered -> base
			std::set<RE::FormID>                             visualBases;
			std::map<std::string, RE::TESObjectREFR*>        builtMarkers;  // "bed:3" -> enable parent of the built bed
			std::map<std::string, RE::TESObjectREFR*>        sites;         // "bed:3" -> build site activator
			std::vector<std::pair<std::string, RE::TESObjectREFR*>> upgradeSites;  // upgrade id -> build site
			std::vector<std::pair<std::string, RE::TESObjectREFR*>> signs;         // 11.12.: "bed:3" / "up:fish_pond" -> signpost EE_GardenSign_*
			std::map<std::string, RE::TESBoundObject*>       borderBase;    // "area|variant|k"
			std::map<std::string, RE::TESBoundObject*>       overlayBase;   // "area|id|k"
			std::uint32_t                                    poolSig{ 0 };  // garden block 2: signature of the plant pool assignment
		} g_world;
		std::recursive_mutex g_worldLock;   // re-entrant: SyncNow holds it while helpers (TotalPlots) lock it again
		std::atomic_bool g_syncQueued{ false };
		std::set<std::string> g_cleaned;  // plots whose surroundings were cleaned of stray visuals this session

		std::uint32_t Hash(const std::string& s, int k)
		{
			std::uint32_t h = 2166136261u;
			for (unsigned char c : s) h = (h ^ c) * 16777619u;
			h = (h ^ static_cast<std::uint32_t>(k * 7919 + 13)) * 16777619u;
			return h;
		}

		const Fertiliser* FertOf(const Catalog& cat, const PlotState& p) { return p.fertiliser.empty() ? nullptr : cat.garden.FindFertiliser(p.fertiliser); }

		// ---------------------------------------------------------------- bed slots (garden block 2, 10.12.2026)
		// A bed has bedSlots slots (6 = 3 rows x 2 halves of the 4 x 3 anchor grid), each holding its own crop ("unit") with growth,
		// season check, harvests and regrowth. Water, fertiliser action, soil, border, problems and visuals belong to the bed.
		// Fields keep one crop on the plot itself (the plot is its only unit).
		// 10.12. (user feedback): the former grain fields work like every other bed (slots, frame); grain grows in any bed
		bool Slotted(const std::string& area) { return area == "bed" || area == "field"; }

		std::vector<PlotState*> Units(PlotState& p)
		{
			std::vector<PlotState*> out;
			if (!p.slots.empty()) {
				for (auto& s : p.slots)
					if (!s.crop.empty() && s.partOf < 0) out.push_back(&s);
			} else if (!p.crop.empty()) {
				out.push_back(&p);
			}
			return out;
		}
		std::vector<const PlotState*> Units(const PlotState& p)
		{
			std::vector<const PlotState*> out;
			for (auto u : Units(const_cast<PlotState&>(p))) out.push_back(u);
			return out;
		}
		bool Living(const PlotState& u) { return !u.crop.empty() && !u.withered && u.plants > 0; }
		bool AnyLiving(const PlotState& p)
		{
			for (auto u : Units(p))
				if (Living(*u)) return true;
			return false;
		}
		bool AllWithered(const PlotState& p)
		{
			auto us = Units(p);
			return !us.empty() && !AnyLiving(p);
		}

		// slots one planting of `size` takes when started at `slot` (size 2 = the whole row, size 4 = two rows)
		std::vector<int> Footprint(int size, int slot, int n)
		{
			std::vector<int> out;
			int rows = (std::max)(1, n / 2);
			if (size <= 1) out.push_back(slot);
			else if (size == 2) {
				int r = slot / 2;
				out = { r * 2, r * 2 + 1 };
			} else {
				int r = (std::min)(slot / 2, (std::max)(0, rows - 2));
				out = { r * 2, r * 2 + 1, r * 2 + 2, r * 2 + 3 };
			}
			std::erase_if(out, [&](int k) { return k < 0 || k >= n; });
			return out;
		}

		int OwnerOf(const PlotState& p, int k) { return (k >= 0 && k < static_cast<int>(p.slots.size()) && p.slots[k].partOf >= 0) ? p.slots[k].partOf : k; }

		// free for planting: empty, or its planting has died (it is cleared when planted over)
		bool SlotFree(const PlotState& p, int k)
		{
			if (k < 0 || k >= static_cast<int>(p.slots.size())) return false;
			auto& o = p.slots[OwnerOf(p, k)];
			return o.crop.empty() || o.withered || o.plants <= 0;
		}

		void ClearGroup(PlotState& p, int k)
		{
			int o = OwnerOf(p, k);
			if (o < 0 || o >= static_cast<int>(p.slots.size())) return;
			for (auto& s : p.slots)
				if (s.partOf == o) s = PlotState{};
			p.slots[o] = PlotState{};
		}

		// old saves: a bed planted as a whole (one crop, up to 12 plants) becomes slots of that crop, progress and plants kept
		void EnsureSlots(const Catalog& cat, PlotState& p, const std::string& key)
		{
			int n = cat.garden.bedSlots;
			if (static_cast<int>(p.slots.size()) >= n && p.crop.empty()) return;
			if (static_cast<int>(p.slots.size()) < n) p.slots.resize(n);
			if (p.crop.empty()) return;
			auto c = cat.FindCrop(p.crop);
			int  size = c ? c->slots : 1;
			std::vector<int> owners;
			for (int k = 0; k < n; ++k) {
				auto fp = Footprint(size, k, n);
				if (fp.empty() || fp[0] != k) continue;
				bool clash = false;
				for (int o : owners)
					for (int q : Footprint(size, o, n)) clash |= std::find(fp.begin(), fp.end(), q) != fp.end();
				if (!clash) owners.push_back(k);
			}
			int g = (std::max)(1, static_cast<int>(owners.size()));
			int living = (std::max)(0, p.plants), dead = (std::max)(0, p.plantsStart - p.plants);
			for (int i = 0; i < static_cast<int>(owners.size()); ++i) {
				int L = living / g + (i < living % g ? 1 : 0), D = dead / g + (i < dead % g ? 1 : 0);
				if (L + D == 0) continue;
				auto& s = p.slots[owners[i]];
				s = PlotState{};
				s.crop = p.crop;
				s.seedStar = p.seedStar;
				s.plants = L;
				s.plantsStart = L + D;
				s.plantedAt = p.plantedAt;
				s.lastUpdate = p.lastUpdate;
				s.progress = p.progress;
				s.harvestsDone = p.harvestsDone;
				s.fertiliser = p.fertiliser;
				s.wetHours = p.wetHours;
				s.dryHours = p.dryHours;
				s.problemHours = p.problemHours;
				s.frostNext = p.frostNext;
				s.lastCare = p.lastCare;
				s.withered = p.withered || L == 0;
				for (int q : Footprint(size, owners[i], n))
					if (q != owners[i]) {
						p.slots[q] = PlotState{};
						p.slots[q].partOf = owners[i];
					}
			}
			logger::info("garden: {} migrated to {} slots ({} x {}, {} living / {} planted, progress {:.2f})", key, n, owners.size(), p.crop, living, p.plantsStart,
				p.progress);
			p.crop.clear();
			p.plants = p.plantsStart = 0;
			p.progress = 0.0;
			p.harvestsDone = 0;
			p.fertiliser.clear();
			p.wetHours = p.dryHours = 0.0;
			p.problemHours.clear();
			p.withered = false;
			p.frostNext = 0.0;
			p.visualKey.clear();  // rebuild the visuals once
		}

		double GrowHours(const Catalog& cat, const Effects& fx, const Crop& c, const std::string& area, bool regrow)
		{
			auto num = [&](const char* k, double d) { auto it = fx.numbers.find(k); return it != fx.numbers.end() ? it->second : d; };
			double mult = num("growthMult", 1.0) * (area == "greenhouse" ? num("greenhouseGrowthMult", 1.0) : 1.0);
			double h = regrow && c.regrowHours > 0.0 ? c.regrowHours / (std::max)(0.05, 1.0 - cat.garden.regrowStart) : c.growHours;
			return (std::max)(1.0, h * mult);
		}

		// 11.12.2026 stone borders: the border a bed really has (wood / "stone" of older saves and unknown ids = the default stone)
		std::string BorderId(const Catalog& cat, const PlotState& p, const std::string& area = "bed")
		{
			auto&       g = cat.garden;
			std::string b = p.border.empty() ? g.DefaultBorder(area) : p.border;
			if (auto ms = g.models.find(area); ms != g.models.end() && !ms->second.borders.contains(b)) b = g.DefaultBorder(area);
			return b;
		}
		const GardenTuning::BorderEffect& BorderFx(const Catalog& cat, const PlotState& p, const std::string& area = "bed")
		{
			static const GardenTuning::BorderEffect kNone{};
			auto it = cat.garden.borderEffects.find(BorderId(cat, p, area));
			return it != cat.garden.borderEffects.end() ? it->second : kNone;
		}

		double WaterCost(const Catalog& cat, const Crop& c, int plants) { return plants * cat.garden.unitsPerPlant * c.waterNeed; }
		double WaterCost(const Catalog& cat, const PlotState& p)  // every living, still growing planting of the plot (x border water use)
		{
			double w = 0.0;
			for (auto u : Units(p))
				if (Living(*u) && u->progress < 1.0)
					if (auto c = cat.FindCrop(u->crop)) w += WaterCost(cat, *c, u->plants);
			return w * BorderFx(cat, p).waterMult;
		}
		bool AnyGrowing(const PlotState& p)
		{
			for (auto u : Units(p))
				if (Living(*u) && u->progress < 1.0) return true;
			return false;
		}
		bool AnyRipe(const PlotState& p)
		{
			for (auto u : Units(p))
				if (Living(*u) && u->progress >= 1.0) return true;
			return false;
		}

		bool Regrows(const Crop& c, int harvestsDone) { return c.regrowHours > 0.0 && (c.maxHarvests == 0 || harvestsDone < c.maxHarvests); }

		double Moisture(const Catalog& cat, const PlotState& p, double now)  // 0..1 remaining moisture
		{
			return std::clamp((p.wateredUntil - now) / cat.garden.hoursPerWatering, 0.0, 1.0);
		}

		// 13.12. (user): winter of the seasons mode - well, barrels and pond are frozen, the snow keeps the open beds moist, and no weeds,
		// pests or other problems appear
		bool Frozen(const Catalog& cat, double at)
		{
			auto s = Seasons::At(at);
			return !s.empty() && cat.garden.frostSeasons.contains(s);
		}
		bool NeedsWater(const Catalog& cat, const PlotState& p, double now)
		{
			return !Frozen(cat, now) && AnyGrowing(p) && Moisture(cat, p, now) < cat.garden.minWaterShare;
		}

		// lowest stars first; returns false (and changes nothing) if not enough
		bool TakeAny(State& st, const std::string& item, int qty)
		{
			if (qty <= 0) return true;
			if (State::Total(st.stock, item) < qty) return false;
			for (int s = 1; s <= kStars && qty > 0; ++s) {
				int n = (std::min)(qty, State::Count(st.stock, item, s));
				if (n > 0) {
					State::Remove(st.stock, item, s, n);
					qty -= n;
				}
			}
			State::Prune(st.stock);
			return true;
		}

		struct Ctx
		{
			std::shared_ptr<const Catalog> cat;
			State&                         st;
			std::scoped_lock<std::recursive_mutex> l;
			Effects                        fx;
			double                         now;
			Ctx() :
				cat(Data::Get()), st(State::Get()), l(st.lock), fx(Rules::ComputeEffects(*cat, st)), now(Game::GameHours())
			{
				if (st.canWater < 0.0) st.canWater = cat->garden.canCapacity;
				AdvanceAll(*cat, st, now);
			}
		};

		// block 7: Seed Keeper - now and then planting uses no seeds (the taken seeds go straight back)
		bool SeedKeeper(Ctx& c, const std::string& seedId, int star, int n)
		{
			if (n <= 0 || !c.fx.numbers.contains("sk_seed_keeper") || !Rng::Chance(Skills::Val("seed_keeper", "chance", 0.2))) return false;
			if (star >= kLegendaryStar) Gather::AddLegendarySeeds(c.st, seedId, n);
			else State::Add(c.st.stock, seedId, star, n);
			return true;
		}

		json Result(bool ok, std::vector<std::string> msgs, double minutes = 0.0)
		{
			return { { "ok", ok }, { "messages", msgs }, { "minutes", std::round(minutes) } };
		}

		void Finish(Ctx& c, double minutes)
		{
			c.st.Touch();
			Rules::SyncGlobals(*c.cat, c.st);
			if (minutes > 0.0) Game::AdvanceMinutes(minutes);
		}

		PlotState* PlotAt(Ctx& c, const std::string& area, int index, std::string& err)
		{
			if (index < 0 || index >= TotalPlots(area)) {
				err = "There is no such plot.";
				return nullptr;
			}
			if (index >= UnlockedPlots(*c.cat, c.fx, area)) {
				err = std::format("This plot is not part of your garden yet.");
				return nullptr;
			}
			if (!IsBuilt(*c.cat, c.st, area, index)) {
				err = std::format("Build this {} first.", PlotWord(area));
				return nullptr;
			}
			return &c.st.plots[Key(area, index)];
		}

		void ResetCycle(PlotState& p, double now)
		{
			p.wetHours = p.dryHours = 0.0;
			p.problemHours.clear();
			p.fertiliser.clear();
			p.lastUpdate = now;
		}
	}

	// ------------------------------------------------------------------------------------------- basics
	std::string Key(const std::string& area, int index) { return std::format("{}:{}", area, index); }

	bool ParseKey(const std::string& key, std::string& area, int& index)
	{
		auto p = key.find(':');
		if (p == std::string::npos) return false;
		area = key.substr(0, p);
		try {
			index = std::stoi(key.substr(p + 1));
		} catch (...) {
			return false;
		}
		return true;
	}

	int TotalPlots(const std::string& area)
	{
		{
			std::scoped_lock l(g_worldLock);
			if (g_world.ready) {
				auto it = g_world.plots.find(area);
				return it != g_world.plots.end() ? static_cast<int>(it->second.size()) : 0;
			}
		}
		return area == "bed" ? 8 : area == "field" ? 3 : 0;
	}

	int UnlockedPlots(const Catalog&, const Effects& fx, const std::string& area)
	{
		auto num = [&](const char* k, double d) { auto it = fx.numbers.find(k); return it != fx.numbers.end() ? it->second : d; };
		int n = 0;
		if (area == "bed") n = (std::max)(1, static_cast<int>(num("beds", 3)));
		else if (area == "field") n = static_cast<int>(num("fields", 0));
		else if (area == "orchard") n = static_cast<int>(num("orchardPlots", 0));
		else if (area == "greenhouse") n = static_cast<int>(num("greenhouseBeds", 0));
		return std::clamp(n, 0, TotalPlots(area));
	}

	bool IsBuilt(const Catalog& cat, const State& st, const std::string& area, int index)
	{
		auto it = cat.garden.startBuilt.find(area);
		if (it != cat.garden.startBuilt.end() && index < it->second) return true;
		auto key = Key(area, index);
		if (!st.builtPlots.contains(key)) return false;
		auto b = st.plotBuildReady.find(key);
		return b == st.plotBuildReady.end() || b->second <= Game::GameHours();  // still under construction
	}

	// construction time of a new bed (game hours) - the site shows "under construction" meanwhile
	double BuildHours(const std::string& area) { return area == "bed" ? 4.0 : 6.0; }

	int ExpectedStar(const Catalog& cat, const Effects& fx, const State& st, const PlotState& p, const std::string& area, const PlotState* bed)
	{
		return std::clamp(static_cast<int>(std::lround(HarvestMu(cat, fx, st, p, area, bed))), 1, kStars);
	}

	std::string Stage(const Catalog& cat, const PlotState& p)
	{
		if (p.crop.empty()) return "empty";
		if (p.withered || p.plants <= 0) return "withered";
		std::string s = "seeded";
		for (auto& [id, from] : cat.garden.stages)
			if (p.progress + 1e-9 >= from) s = id;
		if (p.progress >= 1.0) s = "ripe";
		return s;
	}

	// ------------------------------------------------------------------------------------------- simulation
	bool InSeason(const Crop& c, double gameHours)
	{
		auto s = Seasons::At(gameHours);
		return s.empty() || c.seasons.empty() || c.seasons.contains(s);
	}

	void Advance(const Catalog& cat, const Effects& fx, PlotState& p, const std::string& area, double now, bool scarecrow)
	{
		// garden block 2: the plot's plantings ("units") grow each for itself (season, frost, progress); water, problems and
		// withering are shared by the plot. A field has one unit (the plot itself).
		auto units = Units(p);
		bool slotted = !p.slots.empty();
		if (units.empty() || !AnyLiving(p)) {
			p.lastUpdate = now;
			return;
		}
		// clock went back (load of an older save): restart from now. NOTE: no "<= 0" check - game hours start near 0 in a new game,
		// so timestamps (and debug-shifted ones) may legitimately be zero or negative.
		if (p.lastUpdate > now + 1.0) p.lastUpdate = now;
		auto&  g = cat.garden;
		auto&  bfx = BorderFx(cat, p, area);   // stone border of the bed: growth, weeds/pests, frost
		double t = p.lastUpdate;
		while (t < now - 1e-6) {
			double h = (std::min)(kStepHours, now - t);
			bool   snow = Frozen(cat, t);
			if (snow) {   // the thaw leaves the soil as moist as one watering; nobody neglects a bed under the snow
				p.wateredUntil = (std::max)(p.wateredUntil, t + h + g.hoursPerWatering);
				p.lastCare = t + h;
				for (auto id : { "weeds", "pests", "birds" }) p.problemSince.erase(id);
				if (p.problemSince.empty()) p.nextDeathAt = 0.0;
			}
			bool   dryNow = t >= p.wateredUntil;
			double wet = std::clamp((std::min)(t + h, p.wateredUntil) - t, 0.0, h), dry = h - wet;
			double rate = bfx.growthMult;
			for (auto& [id, since] : p.problemSince)
				if (auto pr = g.FindProblem(id)) rate *= pr->growthMult;
			// seasons mode: out of season a planting rests (no growth); frost kills plantings that are not winter-hardy
			auto   season = Seasons::At(t);
			bool   anyAlive = false, anyGrowing = false;
			double maxProg = 0.0;
			for (auto u : units) {
				if (!Living(*u)) continue;
				auto c = cat.FindCrop(u->crop);
				if (!c) continue;
				bool inSeason = season.empty() || c->seasons.empty() || c->seasons.contains(season);
				bool frost = !bfx.frostProtect && !season.empty() && !inSeason && !c->hardy && g.frostSeasons.contains(season);
				if (frost) {
					if (u->frostNext == 0.0 || u->frostNext < t) u->frostNext = t + g.frostDieHours;
					while (u->frostNext <= t + h && u->plants > 0) {
						--u->plants;
						u->frostNext += g.frostDieHours;
					}
					if (u->plants <= 0) {
						u->withered = true;
						continue;
					}
				} else {
					u->frostNext = 0.0;
				}
				anyAlive = true;
				anyGrowing |= inSeason;
				if (u->progress < 1.0) {
					double grow = GrowHours(cat, fx, *c, area, u->harvestsDone > 0);
					// block 7: Deep Roots - a dry bed slows its plants only half as much
					double dryRate = fx.numbers.contains("sk_deep_roots") ? 1.0 - (1.0 - g.dryGrowthRate) * Skills::Val("deep_roots", "dryPenaltyMult", 0.5) : g.dryGrowthRate;
					u->progress = (std::min)(1.0, u->progress + (wet + dry * dryRate) * (inSeason ? rate : 0.0) / grow);
					u->wetHours += wet;
					u->dryHours += dry;
					for (auto& [id, since] : p.problemSince) u->problemHours[id] += h;
				}
				maxProg = (std::max)(maxProg, u->progress);
			}
			if (!anyAlive) {
				if (!slotted) p.withered = true;
				break;
			}
			// new problems (one roll per plot)
			double neglectDays = (std::max)(0.0, (t - p.lastCare) / 24.0);
			bool   weeds = p.problemSince.contains("weeds");
			double others = std::pow(g.otherProblemMult, static_cast<double>(p.problemSince.size()));  // one after the other
			for (auto& pr : g.problems) {
				if (snow || p.problemSince.contains(pr.id) || !anyGrowing || maxProg < pr.minProgress) continue;
				double pday = pr.chancePerDay * (dryNow ? pr.dryMult : 1.0) * (1.0 + pr.neglectPerDay * (std::min)(pr.neglectCapDays, neglectDays)) * (weeds ? pr.weedMult : 1.0) * others * (scarecrow ? pr.scarecrowMult : 1.0);
				if (pr.id == "weeds" || pr.id == "pests") pday *= bfx.problemMult;   // (old combined factor, kept for data compatibility)
				if (pr.id == "weeds") pday *= bfx.weedMult;    // runde 4: slate = no weeds
				if (pr.id == "pests") pday *= bfx.pestMult;    // runde 4: fieldstone = fewer pests
				pday = std::clamp(pday, 0.0, 0.95);
				double pstep = 1.0 - std::pow(1.0 - pday, h / 24.0);
				if (Rng::Chance(pstep)) p.problemSince[pr.id] = t + h * Rng::Uniform();
			}
			// withering: the oldest untreated problem past its limit kills one plant (of a random living planting) every dieEveryHours
			bool   anyProblem = false;
			double witherAt = 0.0, every = 0.0;
			for (auto& [id, since] : p.problemSince) {
				auto pr = g.FindProblem(id);
				if (!pr) continue;
				double at = since + pr->witherHours;
				if (!anyProblem || at < witherAt) witherAt = at;
				every = !anyProblem ? pr->dieEveryHours : (std::min)(every, pr->dieEveryHours);
				anyProblem = true;
			}
			if (anyProblem && witherAt <= t + h) {
				if (p.nextDeathAt == 0.0 || p.nextDeathAt < witherAt) p.nextDeathAt = witherAt;  // 0 = not scheduled yet
				bool any = true;
				while (p.nextDeathAt <= t + h) {
					std::vector<PlotState*> alive;
					for (auto u : units)
						if (Living(*u)) alive.push_back(u);
					if (alive.empty()) {
						any = false;
						break;
					}
					auto u = alive[static_cast<std::size_t>(Rng::Uniform() * alive.size()) % alive.size()];
					if (--u->plants <= 0) u->withered = true;
					p.nextDeathAt += every;
				}
				if (!any || !AnyLiving(p)) {
					if (!slotted) p.withered = true;
					break;
				}
			}
			t += h;
		}
		p.lastUpdate = now;
	}
	void AdvanceAll(const Catalog& cat, State& st, double now)
	{
		for (auto it = st.plotBuildReady.begin(); it != st.plotBuildReady.end();) {
			if (it->second > now) { ++it; continue; }
			std::string area;
			int         idx = -1;
			ParseKey(it->first, area, idx);
			Game::Notify(std::format("Construction finished: your new {} is ready.", PlotWord(area)));
			Story::Emit("EV_BUILD_DONE", { { "area", area }, { "index", idx }, { "kind", "bed" } });
			it = st.plotBuildReady.erase(it);
			st.Touch();
			QueueSync();
		}
		auto fx = Rules::ComputeEffects(cat, st);
		bool scare = fx.enables.contains("scarecrow");
		RE::NiPoint3 scarePos{};
		std::map<std::string, RE::NiPoint3> plotPos;
		if (scare) {
			std::scoped_lock wl(g_worldLock);
			auto sc = EspIndex::Lookup("EE_GardenScarecrowRef");
			if (auto r = sc ? sc->As<RE::TESObjectREFR>() : nullptr) scarePos = r->GetPosition();
			else scare = false;  // no world (no garden plugin): the scarecrow protects nothing
			for (auto& [a, refs] : g_world.plots)
				for (int i = 0; i < static_cast<int>(refs.size()); ++i)
					if (refs[i]) plotPos[Key(a, i)] = refs[i]->GetPosition();
		}
		for (auto& [k, p] : st.plots) {
			std::string area;
			int         idx;
			if (!ParseKey(k, area, idx)) continue;
			if (Slotted(area)) EnsureSlots(cat, p, k);  // garden block 2: slots (+ migration of old single-crop beds)
			bool covered = scare && plotPos.contains(k) && plotPos[k].GetDistance(scarePos) <= cat.garden.scarecrowRadius;
			Advance(cat, fx, p, area, now, covered);
		}
		Husbandry::Tick(cat, st, fx, now);
		// finished compost goes into the pantry when there is room
		for (auto it = st.compost.begin(); it != st.compost.end();) {
			if (it->readyAt <= now && Rules::FreeFor(cat, st, fx, kCompostItem) >= it->qty) {
				Rules::AddGathered(cat, st, kCompostItem, 1, it->qty);
				it = st.compost.erase(it);
			} else {
				++it;
			}
		}
	}

	double HarvestMu(const Catalog& cat, const Effects& fx, const State& st, const PlotState& p, const std::string& area, const PlotState* bed)
	{
		auto  num = [&](const char* k) { auto it = fx.numbers.find(k); return it != fx.numbers.end() ? it->second : 0.0; };
		auto& g = cat.garden;
		double total = p.wetHours + p.dryHours;
		double w = total > 0.0 ? p.wetHours / total : 0.0;
		double mu = p.seedStar + kSeedStarOffset + kMuPerLevel * (st.Level(Skill::kGarden) - 1);
		if (area == "bed") mu += num("bedQualityBonus");
		if (area == "greenhouse") mu += num("greenhouseQualityBonus");
		auto& bfx = BorderFx(cat, bed ? *bed : p, area);   // stone border: fertiliser strength, star bonus
		if (auto f = FertOf(cat, p)) mu += f->qualityBonus * bfx.fertMult;
		mu += bfx.starBonus;
		if (fx.numbers.contains("sk_star_grower")) mu += Skills::Val("star_grower", "mu", 0.5);   // block 7: Star Grower
		int soil = bed ? bed->soilLevel : p.soilLevel;  // soil belongs to the bed (slots carry no soil of their own)
		if (soil > 0 && !g.soilLevels.empty()) mu += g.soilLevels[(std::min)(soil, static_cast<int>(g.soilLevels.size())) - 1].qualityBonus;
		mu += g.waterQualityBonus * w - g.dryQualityPenalty * (1.0 - w);
		for (auto& [id, hours] : p.problemHours)
			if (auto pr = g.FindProblem(id); pr && total > 0.0) mu -= pr->qualityPenalty * (std::min)(1.0, hours / total);
		return mu;
	}

	bool PlotRipe(const PlotState& p) { return AnyRipe(p); }
	bool PlotHasCrop(const PlotState& p) { return AnyLiving(p); }
	int  PlotCropCount(const PlotState& p, const std::vector<std::string>& crops)
	{
		int n = 0;
		for (auto u : Units(p))
			if (Living(*u) && std::find(crops.begin(), crops.end(), u->crop) != crops.end()) ++n;
		return n;
	}

	// ------------------------------------------------------------------------------------------- actions
	namespace
	{
		std::string SeasonList(const Crop& crop)
		{
			std::string t;
			for (auto& x : crop.seasons) t += (t.empty() ? "" : ", ") + x;
			return t;
		}

		// common checks of a crop for planting; empty = ok
		std::string PlantBlock(Ctx& c, const Crop* crop, const std::string& area)
		{
			if (!crop) return "Unknown plant.";
			if (!crop->plantable) return std::format("{} grows only wild in the forest.", crop->name);
			if (crop->plot != area && !(Slotted(crop->plot) && Slotted(area))) return std::format("{} grows only in the {}.", crop->name, AreaName(crop->plot));
			if (c.st.Level(Skill::kGarden) < crop->minGardenLevel) return std::format("{} needs Gardening level {}.", crop->name, crop->minGardenLevel);
			if (c.cat->garden.plantOnlyInSeason && !InSeason(*crop, c.now))
				return std::format("{} cannot be planted now ({}). It grows in: {}.", crop->name, Seasons::Now(), SeasonList(*crop));
			return {};
		}

		// garden block 2: plant one slot (with the footprint of the crop) or every free slot (slot -1) of a bed
		json PlantBedSlots(Ctx& c, const std::string& area, int index, int slot, const Crop* crop, int star, const std::string& fertiliser)
		{
			std::string err;
			auto p = PlotAt(c, area, index, err);
			if (!p) return Result(false, { err });
			EnsureSlots(*c.cat, *p, Key(area, index));
			int n = static_cast<int>(p->slots.size());
			std::vector<std::vector<int>> picks;
			std::set<int> taken;
			auto tryAt = [&](int k) {
				auto fp = Footprint(crop->slots, k, n);
				if (fp.empty() || static_cast<int>(fp.size()) < (std::min)(crop->slots, n)) return false;
				for (int q : fp)
					if (!SlotFree(*p, q) || taken.contains(q)) return false;
				for (int q : fp) taken.insert(q);
				picks.push_back(fp);
				return true;
			};
			if (slot >= 0) {
				if (slot >= n) return Result(false, { "There is no such patch." });
				if (!tryAt(slot)) {
					auto fp = Footprint(crop->slots, slot, n);
					return Result(false, { crop->slots > 1 ? std::format("{} needs {} free patches ({}).", crop->name, crop->slots, [&] {
						std::string s;
						for (int q : fp) s += (s.empty() ? "" : ", ") + std::to_string(q + 1);
						return s;
					}())
					                                       : std::string("This patch is not free.") });
				}
			} else {
				for (int k = 0; k < n; ++k) {
					auto fp = Footprint(crop->slots, k, n);
					if (!fp.empty() && fp[0] == k) tryAt(k);
				}
				if (picks.empty())
					return Result(false, { crop->slots > 1 ? std::format("No {} free patches next to each other for {}.", crop->slots, crop->name) : std::string("No free patch in this bed.") });
			}
			int per = crop->slotPlants, seeds = per * static_cast<int>(picks.size());
			int have = star >= kLegendaryStar ? Gather::LegendarySeeds(c.st, crop->seedId) : State::Count(c.st.stock, crop->seedId, star);
			if (have < per) return Result(false, { std::format("Not enough {} {} ({} of {}).", c.cat->ItemName(crop->seedId), UiStar(star), have, per) });
			if (have < seeds) {  // "plant all": as many slots as the seeds allow
				picks.resize(have / per);
				seeds = per * static_cast<int>(picks.size());
			}
			const Fertiliser* fert = fertiliser.empty() ? nullptr : c.cat->garden.FindFertiliser(fertiliser);
			if (!fertiliser.empty() && !fert) return Result(false, { "Unknown fertiliser." });
			if (fert && State::Total(c.st.stock, fert->id) < fert->units) return Result(false, { std::format("Not enough {}.", c.cat->ItemName(fert->id)) });
			if (star >= kLegendaryStar) Gather::TakeLegendarySeeds(c.st, crop->seedId, seeds);
			else State::Remove(c.st.stock, crop->seedId, star, seeds);
			bool kept = SeedKeeper(c, crop->seedId, star, seeds);
			if (fert) TakeAny(c.st, fert->id, fert->units);
			State::Prune(c.st.stock);
			std::string where;
			for (auto& fp : picks) {
				for (int q : fp) ClearGroup(*p, q);
				auto& u = p->slots[fp[0]];
				u.crop = crop->id;
				u.seedStar = star;
				u.plants = u.plantsStart = per;
				u.plantedAt = u.lastUpdate = u.lastCare = c.now;
				if (fert) u.fertiliser = fert->id;
				for (std::size_t i = 1; i < fp.size(); ++i) p->slots[fp[i]].partOf = fp[0];
				where += (where.empty() ? "" : ", ") + std::to_string(fp[0] + 1) + (fp.size() > 1 ? "-" + std::to_string(fp.back() + 1) : "");
			}
			p->lastCare = c.now;
			double minutes = c.cat->garden.plantMinutes * seeds;
			Finish(c, minutes);
			QueueSync();
			Story::Emit("EV_PLANT", { { "crop", crop->id }, { "area", area }, { "plots", 1 }, { "slots", static_cast<int>(picks.size()) } });
			logger::info("garden: {}:{} planted {} x {} star {} in slot(s) {}", area, index, picks.size(), crop->id, star, where);
			return Result(true, { std::format("Planted {} {} {} in patch{} {}. {}{}", seeds, crop->name, UiStar(star), picks.size() > 1 || picks[0].size() > 1 ? "es" : "", where, Frozen(*c.cat, c.now) ? "The snow keeps the soil moist." : "Keep the soil moist.", kept ? " Seed Keeper: your seeds stayed in the pouch!" : "") },
				minutes);
		}
	}

	json PlantSlot(const std::string& area, int index, int slot, const std::string& cropId, int star, const std::string& fertiliser)
	{
		Ctx  c;
		auto crop = c.cat->FindCrop(cropId);
		if (auto b = PlantBlock(c, crop, area); !b.empty()) return Result(false, { b });
		if (!Slotted(area)) return Plant(area, { index }, cropId, star, c.cat->garden.Capacity(area), fertiliser);
		return PlantBedSlots(c, area, index, slot, crop, star >= kLegendaryStar ? kLegendaryStar : std::clamp(star, 1, kStars), fertiliser);
	}

	json Plant(const std::string& area, const std::vector<int>& plots, const std::string& cropId, int star, int plants, const std::string& fertiliser)
	{
		Ctx  c;
		auto crop = c.cat->FindCrop(cropId);
		if (auto b = PlantBlock(c, crop, area); !b.empty()) return Result(false, { b });
		star = star >= kLegendaryStar ? kLegendaryStar : std::clamp(star, 1, kStars);
		if (plots.empty()) return Result(false, { "Choose a plot." });
		if (Slotted(area)) {  // beds: fill every free slot of the (first) bed
			return PlantBedSlots(c, area, plots[0], -1, crop, star, fertiliser);
		}
		int cap = c.cat->garden.Capacity(area);
		plants = std::clamp(plants, 1, cap);
		std::vector<PlotState*> targets;
		for (int i : plots) {
			std::string err;
			auto p = PlotAt(c, area, i, err);
			if (!p) return Result(false, { err });
			if (!p->crop.empty() && !p->withered) return Result(false, { std::format("Plot {} is not free.", i + 1) });
			targets.push_back(p);
		}
		int seedsNeeded = plants * static_cast<int>(targets.size());
		int have = star >= kLegendaryStar ? Gather::LegendarySeeds(c.st, crop->seedId) : State::Count(c.st.stock, crop->seedId, star);
		if (have < seedsNeeded) return Result(false, { std::format("Not enough {} {} ({} of {}).", c.cat->ItemName(crop->seedId), UiStar(star), have, seedsNeeded) });
		const Fertiliser* fert = fertiliser.empty() ? nullptr : c.cat->garden.FindFertiliser(fertiliser);
		if (!fertiliser.empty() && !fert) return Result(false, { "Unknown fertiliser." });
		if (fert && State::Total(c.st.stock, fert->id) < fert->units * static_cast<int>(targets.size()))
			return Result(false, { std::format("Not enough {} for {} plot(s).", c.cat->ItemName(fert->id), targets.size()) });
		if (star >= kLegendaryStar) Gather::TakeLegendarySeeds(c.st, crop->seedId, seedsNeeded);
		else State::Remove(c.st.stock, crop->seedId, star, seedsNeeded);
		bool kept = SeedKeeper(c, crop->seedId, star, seedsNeeded);
		if (fert) TakeAny(c.st, fert->id, fert->units * static_cast<int>(targets.size()));
		State::Prune(c.st.stock);
		for (auto p : targets) {
			auto keepVisuals = p->visuals;
			auto keepKey = p->visualKey;
			auto keepBorder = p->border;
			auto keepOwned = p->ownedBorders;   // runde 4
			int  keepSoil = p->soilLevel;
			*p = PlotState{};
			p->visuals = std::move(keepVisuals);
			p->visualKey = std::move(keepKey);
			p->border = std::move(keepBorder);
			p->soilLevel = keepSoil;
			p->ownedBorders = std::move(keepOwned);
			p->crop = crop->id;
			p->seedStar = star;
			p->plants = p->plantsStart = plants;
			p->plantedAt = p->lastUpdate = p->lastCare = c.now;
			if (fert) p->fertiliser = fert->id;
		}
		double minutes = c.cat->garden.plantMinutes * seedsNeeded;
		Finish(c, minutes);
		QueueSync();
		Story::Emit("EV_PLANT", { { "crop", crop->id }, { "area", area }, { "plots", static_cast<int>(targets.size()) } });
		return Result(true, { std::format("Planted {} {} {} in {} plot(s). Keep the soil moist.{}", seedsNeeded, crop->name, UiStar(star), targets.size(), kept ? " Seed Keeper: your seeds stayed in the pouch!" : "") }, minutes);
	}

	json Harvest(const std::string& area, int index, int slot)
	{
		Ctx  c;
		auto& g = c.cat->garden;
		struct Todo
		{
			std::string a;
			int         i;
			PlotState*  bed;
			PlotState*  u;
			int         slot;
		};
		std::vector<Todo> todo;
		auto ripeUnits = [&](const std::string& a, int i, PlotState& p, int onlySlot) {
			if (Slotted(a)) EnsureSlots(*c.cat, p, Key(a, i));
			if (!p.slots.empty()) {
				for (int k = 0; k < static_cast<int>(p.slots.size()); ++k) {
					auto& u = p.slots[k];
					if (u.partOf >= 0 || !Living(u) || u.progress < 1.0) continue;
					if (onlySlot >= 0 && OwnerOf(p, onlySlot) != k) continue;
					todo.push_back({ a, i, &p, &u, k });
				}
			} else if (Living(p) && p.progress >= 1.0) {
				todo.push_back({ a, i, &p, &p, -1 });
			}
		};
		if (index < 0) {
			for (auto a : kAreas)
				for (int i = 0; i < UnlockedPlots(*c.cat, c.fx, a); ++i) {
					auto it = c.st.plots.find(Key(a, i));
					if (it != c.st.plots.end()) ripeUnits(a, i, it->second, -1);
				}
			if (todo.empty()) return Result(false, { "Nothing is ripe yet." });
		} else {
			std::string err;
			auto p = PlotAt(c, area, index, err);
			if (!p) return Result(false, { err });
			ripeUnits(area, index, *p, slot);
			if (todo.empty()) {
				if (!AnyLiving(*p)) return Result(false, { Units(*p).empty() ? "Nothing grows here." : "The plants have withered. Clear the bed." });
				return Result(false, { "Not ripe yet." });
			}
		}
		std::map<std::string, StarCounts> gained;
		std::set<std::string> plotsDone;
		double xp = 0.0, minutes = 0.0;
		int    lvl = c.st.Level(Skill::kGarden), units = 0;
		std::vector<std::string> msgs;
		auto num = [&](const char* k, double d) { auto it = c.fx.numbers.find(k); return it != c.fx.numbers.end() ? it->second : d; };
		for (auto& td : todo) {
			auto& p = *td.u;
			auto  crop = c.cat->FindCrop(p.crop);
			if (!crop) continue;
			plotsDone.insert(Key(td.a, td.i));
			double total = p.wetHours + p.dryHours, w = total > 0.0 ? p.wetHours / total : 0.0;
			double mu = HarvestMu(*c.cat, c.fx, c.st, p, td.a, td.bed);
			double mult = num("yieldMult", 1.0) * (1.0 + g.waterYieldBonus * w - g.dryYieldPenalty * (1.0 - w));
			if (auto f = FertOf(*c.cat, p)) mult *= f->yieldMult;
			for (auto& [id, hours] : p.problemHours)
				if (auto pr = g.FindProblem(id); pr && total > 0.0) mult *= 1.0 - pr->yieldPenalty * (std::min)(1.0, hours / total);
			double perPlant = crop->yieldBase + crop->yieldPerLevel * (lvl - 1);
			bool   legendary = p.seedStar >= kLegendaryStar;   // block 5: Legendary seeds -> only 5-star produce, more of it
			if (legendary) mult *= c.cat->legendarySeeds.yieldMult;
			int    n = (std::max)(1, Rng::RandomRound(perPlant * p.plants * (std::max)(0.05, mult)));
			StarCounts by{};
			int best = 1;
			for (int k = 0; k < n; ++k) {
				int s = legendary ? kStars : Rng::RollStar(mu, g.sigma);
				by[s - 1]++;
				best = (std::max)(best, s);
			}
			if (c.fx.numbers.contains("sk_bountiful") && Rng::Chance(Skills::Val("bountiful", "chance", 0.15))) ++by[best - 1];   // block 7: Bountiful
			for (int s = 0; s < kStars; ++s)
				if (by[s]) {
					Rules::AddGathered(*c.cat, c.st, crop->produce, s + 1, by[s]);
					gained[crop->produce][s] += by[s];
				}
			units += n;
			for (auto& [bid, perPl] : crop->byproducts) {  // e.g. straw from grain
				int bn = Rng::RandomRound(perPl * p.plants);
				if (bn > 0) {
					Rules::AddGathered(*c.cat, c.st, bid, 1, bn);
					gained[bid][0] += bn;
				}
			}
			// seeds: per plant chance, star = best harvest star (60 %), +1 (20 %), -1 (20 %)
			double pSeed = crop->seedReturnBase > 0.0 ? crop->seedReturnBase + 0.01 * lvl : 0.0;  // special fruit trees give no seeds
			for (int k = 0; k < p.plants; ++k) {
				if (!Rng::Chance(pSeed)) continue;
				int cnt = 1 + (Rng::Chance(kSeedExtraChance) ? 1 : 0);
				double r = Rng::Uniform();
				int s = r < 0.6 ? best : r < 0.8 ? (std::min)(kStars, best + 1) : (std::max)(1, best - 1);
				Rules::AddGathered(*c.cat, c.st, crop->seedId, s, cnt);
				gained[crop->seedId][s - 1] += cnt;
			}
			xp += crop->xpPerHarvest * (1.0 + 0.5 * (p.plants - 1)) * (p.harvestsDone > 0 ? 0.5 : 1.0);
			minutes += g.harvestMinutes * p.plants;
			p.harvestsDone++;
			if (Regrows(*crop, p.harvestsDone)) {
				p.progress = g.regrowStart;
				ResetCycle(p, c.now);
			} else if (td.slot >= 0) {
				ClearGroup(*td.bed, td.slot);  // single harvest (or the last one): the slot is free again
			} else {
				auto keepVisuals = p.visuals;
				auto keepKey = p.visualKey;
				auto keepBorder = p.border;
				auto keepOwned = p.ownedBorders;   // runde 4
				int  keepSoil = p.soilLevel;
				auto keepWater = p.wateredUntil;
				p = PlotState{};
				p.visuals = std::move(keepVisuals);
				p.visualKey = std::move(keepKey);
				p.border = std::move(keepBorder);
				p.soilLevel = keepSoil;
				p.ownedBorders = std::move(keepOwned);
				p.wateredUntil = keepWater;
			}
			td.bed->lastCare = c.now;
		}
		c.st.stats.gatheredUnits += units;
		for (auto& [id, by] : gained) msgs.push_back(DescribeGain(*c.cat, id, by, &c.st));
		auto up = Rules::AddXP(*c.cat, c.st, Skill::kGarden, xp, false);
		msgs.push_back(std::format("Gardening XP +{:.0f}", xp));
		if (up) msgs.push_back(std::format("Gardening increased to {}.", up->to));
		Finish(c, minutes);
		QueueSync();
		json r = Result(true, msgs, minutes);
		json gj = json::object();
		for (auto& [id, by] : gained) gj[id] = { { "name", c.cat->ItemName(id) }, { "byStar", by } };
		r["gained"] = gj;
		r["xp"] = std::round(xp);
		r["levelUp"] = up ? json(up->to) : json(nullptr);
		r["plots"] = static_cast<int>(plotsDone.size());
		r["slots"] = static_cast<int>(todo.size());
		Story::Emit("EV_HARVEST", { { "plots", static_cast<int>(plotsDone.size()) } });
		return r;
	}

	json Water(const std::string& area, int index)
	{
		Ctx  c;
		auto& g = c.cat->garden;
		if (Frozen(*c.cat, c.now)) return Result(false, { "No watering in winter - the snow keeps your beds moist." });
		std::vector<std::pair<std::string, int>> todo;
		if (index < 0) {
			for (auto a : kAreas)
				for (int i = 0; i < UnlockedPlots(*c.cat, c.fx, a); ++i) {
					auto it = c.st.plots.find(Key(a, i));
					if (it != c.st.plots.end() && NeedsWater(*c.cat, it->second, c.now)) todo.emplace_back(a, i);
				}
			if (todo.empty()) return Result(false, { "No bed needs water right now." });
		} else {
			std::string err;
			auto p = PlotAt(c, area, index, err);
			if (!p) return Result(false, { err });
			if (!AnyLiving(*p)) return Result(false, { "Nothing to water here." });
			if (!AnyGrowing(*p)) return Result(false, { "Ripe plants need no more water - harvest them." });
			if (!NeedsWater(*c.cat, *p, c.now)) return Result(false, { "The soil is still moist." });
			todo.emplace_back(area, index);
		}
		int    done = 0;
		double minutes = 0.0, used = 0.0;
		for (auto& [a, i] : todo) {
			auto&  p = c.st.plots[Key(a, i)];
			double cost = WaterCost(*c.cat, p);
			if (c.st.canWater + 1e-6 < cost) break;
			c.st.canWater -= cost;
			used += cost;
			{
				auto& bf = BorderFx(*c.cat, p, a);
				p.wateredUntil = c.now + g.hoursPerWatering * bf.wetMult + bf.wetHours;   // runde 4: granite = watering lasts twice as long
			}
			p.lastCare = c.now;
			minutes += g.waterMinutes;
			++done;
		}
		if (done == 0) return Result(false, { "Your watering can is empty. Fill it at the well or at a rain barrel." });
		Finish(c, minutes);
		std::vector<std::string> msgs{ std::format("Watered {} plot(s).", done) };
		if (done < static_cast<int>(todo.size())) msgs.push_back(std::format("The can ran dry - {} plot(s) still need water.", todo.size() - done));
		json r = Result(true, msgs, minutes);
		r["can"] = c.st.canWater;
		Story::Emit("EV_WATER", { { "plots", done } });
		return r;
	}

	json Cure(const std::string& area, int index, const std::string& problem)
	{
		Ctx  c;
		std::string err;
		auto p = PlotAt(c, area, index, err);
		if (!p) return Result(false, { err });
		auto pr = c.cat->garden.FindProblem(problem);
		if (!pr || !p->problemSince.contains(problem)) return Result(false, { "Nothing to treat." });
		std::string used;
		if (pr->cureQty > 0) {
			for (auto& item : pr->cureItems)
				if (State::Total(c.st.stock, item) >= pr->cureQty) {
					used = item;
					break;
				}
			if (used.empty()) return Result(false, { std::format("You need: {}.", pr->cureLabel.empty() ? "a remedy" : pr->cureLabel) });
			TakeAny(c.st, used, pr->cureQty);
		}
		p->problemSince.erase(problem);
		if (p->problemSince.empty()) p->nextDeathAt = 0.0;
		p->lastCare = c.now;
		Finish(c, pr->minutes);
		QueueSync();
		return Result(true, { used.empty() ? std::format("{}: done.", pr->action) : std::format("{}: used {} {}.", pr->action, pr->cureQty, c.cat->ItemName(used)) }, pr->minutes);
	}

	// runde 4 (user): activating a bed pulls its weeds directly (like watering) - true when the bed has weeds that need no item
	bool HasWeeds(const std::string& area, int index)
	{
		Ctx  c;
		std::string err;
		auto p = PlotAt(c, area, index, err);
		if (!p || !p->problemSince.contains("weeds")) return false;
		auto pr = c.cat->garden.FindProblem("weeds");
		return pr && pr->cureQty <= 0;
	}

	std::string QuickState(const std::string& area, int index)
	{
		Ctx  c;
		std::string err;
		auto p = PlotAt(c, area, index, err);
		if (!p || !AnyLiving(*p)) return {};
		if (AnyRipe(*p)) return "harvest";
		if (!NeedsWater(*c.cat, *p, c.now)) return {};
		if (c.st.canWater + 1e-6 < WaterCost(*c.cat, *p)) return "dry";
		return "water";
	}

	namespace
	{
		std::string g_carryFert;  // runtime only: a reload simply puts it back
	}
	std::string CarriedFertiliser() { return g_carryFert; }
	void        ClearCarriedFertiliser() { g_carryFert.clear(); }
	std::string ToggleCarryFertiliser()
	{
		Ctx c;
		if (!g_carryFert.empty()) {
			auto name = c.cat->ItemName(g_carryFert);
			g_carryFert.clear();
			return std::format("You put the {} back.", name);
		}
		auto f = c.cat->garden.FindFertiliser("compost");
		if (!f || State::Total(c.st.stock, f->id) < f->units) return {};
		g_carryFert = f->id;
		Story::Emit("EV_COMPOST_TAKEN");
		return std::format("You carry {} - use it on a bed.", c.cat->ItemName(f->id));
	}

	// fertiliser is worked into the whole bed: every growing planting without fertiliser gets it (one portion per bed)
	json Fertilise(const std::string& area, int index, const std::string& fertiliser)
	{
		Ctx  c;
		std::string err;
		auto p = PlotAt(c, area, index, err);
		if (!p) return Result(false, { err });
		if (!AnyLiving(*p)) return Result(false, { "Nothing grows here." });
		std::vector<PlotState*> targets;
		for (auto u : Units(*p))
			if (Living(*u) && u->progress < 1.0 && u->fertiliser.empty()) targets.push_back(u);
		if (targets.empty()) return Result(false, { AnyGrowing(*p) ? "This plot is already fertilised." : "Ripe plants need no fertiliser - harvest them." });
		auto f = c.cat->garden.FindFertiliser(fertiliser.empty() ? "compost" : fertiliser);
		if (!f) return Result(false, { "Unknown fertiliser." });
		if (!TakeAny(c.st, f->id, f->units)) return Result(false, { std::format("You need {} {}.", f->units, c.cat->ItemName(f->id)) });
		for (auto u : targets) u->fertiliser = f->id;
		p->lastCare = c.now;
		Finish(c, 5.0);
		Story::Emit("EV_FERTILIZE", { { "area", area }, { "index", index } });
		return Result(true, { std::format("Worked {} into the soil.", c.cat->ItemName(f->id)) }, 5.0);
	}

	json Clear(const std::string& area, int index, int slot)
	{
		Ctx  c;
		std::string err;
		auto p = PlotAt(c, area, index, err);
		if (!p) return Result(false, { err });
		if (Units(*p).empty()) return Result(false, { "The plot is already empty." });
		if (!p->slots.empty()) {
			if (slot >= 0) {
				if (slot >= static_cast<int>(p->slots.size()) || p->slots[OwnerOf(*p, slot)].crop.empty()) return Result(false, { "This patch is already empty." });
				ClearGroup(*p, slot);
			} else {
				for (int k = 0; k < static_cast<int>(p->slots.size()); ++k) p->slots[k] = PlotState{};
			}
			if (Units(*p).empty()) {
				p->problemSince.clear();
				p->nextDeathAt = 0.0;
			}
		} else {
			auto keepVisuals = p->visuals;
			auto keepKey = p->visualKey;
			auto keepBorder = p->border;
			auto keepOwned = p->ownedBorders;   // runde 4
			int  keepSoil = p->soilLevel;
			*p = PlotState{};
			p->visuals = std::move(keepVisuals);
			p->visualKey = std::move(keepKey);
			p->border = std::move(keepBorder);
			p->soilLevel = keepSoil;
			p->ownedBorders = std::move(keepOwned);
		}
		Finish(c, 10.0);
		QueueSync();
		return Result(true, { slot >= 0 ? "The patch is cleared." : "The plot is cleared." }, 10.0);
	}

	json MakeSeeds(const std::string& cropId, int star, int batches)
	{
		Ctx  c;
		if (!c.fx.enables.contains("seed_extraction")) return Result(false, { "Build the Seed Table first." });
		auto crop = c.cat->FindCrop(cropId);
		if (!crop) return Result(false, { "Unknown plant." });
		if (!crop->seedTable) return Result(false, { std::format("{} cannot be multiplied at the Seed Table.", crop->name) });
		star = std::clamp(star, 1, kStars);
		batches = (std::max)(1, batches);
		int need = kSeedTableIn * batches;
		int have = State::Count(c.st.stock, crop->produce, star);
		if (have < need) return Result(false, { std::format("Not enough {} {} ({} of {}).", c.cat->ItemName(crop->produce), UiStar(star), have, need) });
		int out = (crop->plot == "greenhouse" ? kSeedTableOutExotic : kSeedTableOut) * batches;
		State::Remove(c.st.stock, crop->produce, star, need);
		State::Prune(c.st.stock);
		Rules::AddGathered(*c.cat, c.st, crop->seedId, star, out);
		auto up = Rules::AddXP(*c.cat, c.st, Skill::kGarden, kSeedTableXp * batches, false);
		double minutes = kSeedTableMinutes * batches;
		Finish(c, minutes);
		std::vector<std::string> msgs{ std::format("{} +{} ({})", c.cat->ItemName(crop->seedId), out, Stars(star)) + StorageNote(*c.cat, c.st, crop->seedId) };
		if (up) msgs.push_back(std::format("Gardening increased to {}.", up->to));
		return Result(true, msgs, minutes);
	}

	json MakeCompost(const std::string& source, int batches)
	{
		Ctx  c;
		if (!c.fx.enables.contains("compost")) return Result(false, { "Build the Compost Heap first." });
		batches = (std::max)(1, batches);
		auto item = c.cat->FindItem(source);
		if (!item) return Result(false, { "Unknown ingredient." });
		int per;
		if (source == "burnt_leftovers") per = kCompostBurnt;
		else if (item->category == "vegetable" || item->category == "fruit" || item->category == "herb") per = kCompostPlants;
		else return Result(false, { "Only burnt leftovers or 1-star vegetables, fruit and herbs can be composted." });
		int need = per * batches;
		bool any = source == "burnt_leftovers";
		int have = any ? State::Total(c.st.stock, source) : State::Count(c.st.stock, source, 1);
		if (have < need) return Result(false, { std::format("Not enough {} ({} of {}).", item->name, have, need) });
		if (any) TakeAny(c.st, source, need);
		else State::Remove(c.st.stock, source, 1, need);
		State::Prune(c.st.stock);
		c.st.compost.push_back({ batches, c.now + kCompostHours });
		Finish(c, 5.0);
		return Result(true, { std::format("{} compost is rotting down (ready in {:.0f} h).", batches, kCompostHours) }, 5.0);
	}

	std::string RefillCan()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		if (Frozen(*cat, Game::GameHours())) return "The water is frozen. In winter the snow keeps your beds moist.";
		st.canWater = cat->garden.canCapacity;
		st.Touch();
		Story::Emit("EV_CAN_FILLED");
		return "Your watering can is full.";
	}

	double CanWater()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		return st.canWater < 0.0 ? cat->garden.canCapacity : st.canWater;
	}

	// test helper (garden stages 10.12.2026): build a plot without materials and/or put its crop(s) at a growth fraction (stage models / fruits).
	// garden block 2: slot -1 = every planting of the plot, otherwise only that slot
	std::string DebugSetPlot(const std::string& area, int index, double progress, bool build, int slot)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		double now = Game::GameHours();
		auto   key = Key(area, index);
		if (index < 0 || index >= TotalPlots(area)) return "no such plot";
		if (build) {
			st.builtPlots.insert(key);
			st.plotBuildReady.erase(key);
		}
		auto& p = st.plots[key];
		if (Slotted(area)) EnsureSlots(*cat, p, key);
		if (progress >= 0.0) {
			int k = 0;
			for (auto& s : p.slots) {
				bool sel = slot < 0 || OwnerOf(p, slot) == k;
				++k;
				if (!sel || s.crop.empty() || s.partOf >= 0) continue;
				s.progress = (std::min)(1.0, progress);
				s.lastUpdate = now;
				s.lastCare = now;
			}
			if (p.slots.empty() && !p.crop.empty()) p.progress = (std::min)(1.0, progress);
			p.lastUpdate = now;
			p.lastCare = now;
			p.wateredUntil = (std::max)(p.wateredUntil, now + 24.0);
		}
		st.Touch();
		std::string desc;
		for (auto u : Units(p)) desc += std::format("{}{} {:.0f}% h{}", desc.empty() ? "" : ", ", u->crop, u->progress * 100.0, u->harvestsDone);
		logger::info("garden debug set {}: built {} {}", key, IsBuilt(*cat, st, area, index), desc.empty() ? "empty" : desc);
		return std::format("{} built {} {}", key, IsBuilt(*cat, st, area, index) ? 1 : 0, desc.empty() ? "empty" : desc);
	}

	// test helper (garden block 2): turn a bed into an OLD single-crop bed (as saved before the slots) to test the migration
	std::string DebugLegacyBed(int index, const std::string& cropId, int plants, double progress) { return DebugLegacyPlot("bed", index, cropId, plants, progress, {}); }

	// any area; border "" = keep (e.g. "open" = the frameless look of an old grain field)
	std::string DebugLegacyPlot(const std::string& area, int index, const std::string& cropId, int plants, double progress, const std::string& border)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto crop = cat->FindCrop(cropId);
		if (!crop) return "unknown crop";
		auto key = Key(area, index);
		st.builtPlots.insert(key);
		st.plotBuildReady.erase(key);
		auto& p = st.plots[key];
		double now = Game::GameHours();
		p.slots.clear();
		p.crop = crop->id;
		p.seedStar = 3;
		p.plants = p.plantsStart = (std::max)(1, plants);
		p.plantedAt = p.lastUpdate = p.lastCare = now;
		p.progress = std::clamp(progress, 0.0, 1.0);
		p.harvestsDone = 0;
		p.withered = false;
		p.wateredUntil = now + 24.0;
		p.visualKey.clear();
		if (!border.empty()) p.border = border;
		st.Touch();
		logger::info("garden debug legacy bed {}: {} x{} {:.0f}% (old single-crop layout, migrates on the next update)", key, crop->id, p.plants, p.progress * 100.0);
		return std::format("{} legacy {} x{} {:.0f}%", key, crop->id, p.plants, p.progress * 100.0);
	}

	std::string DebugGrow(double hours, bool watered)
	{
		if (hours <= 0.0) return "Give a positive number of hours.";
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto   fx = Rules::ComputeEffects(*cat, st);
		double now = Game::GameHours();
		AdvanceAll(*cat, st, now);  // bring everything to "now" first
		int    n = 0;
		std::string report;
		for (auto& [k, p] : st.plots) {
			std::string area;
			int         idx;
			auto        units = Units(p);
			if (units.empty() || !ParseKey(k, area, idx)) continue;
			std::vector<double> before;
			for (auto u : units) before.push_back(u->progress);
			logger::info("garden debug grow {}: now {:.2f} lastUpdate {:.2f} wateredUntil {:.2f} lastCare {:.2f}", k, now, p.lastUpdate, p.wateredUntil, p.lastCare);
			// move every timestamp of the plot `hours` into the past, then simulate up to now again
			p.lastUpdate = now - hours;
			p.lastCare -= hours;
			for (auto u : units) {
				u->plantedAt -= hours;
				if (u != &p) u->lastCare -= hours;
				if (u->frostNext != 0.0) u->frostNext -= hours;  // frost schedule moves with the clock (test helper)
			}
			for (auto& [id, since] : p.problemSince) since -= hours;
			if (p.nextDeathAt != 0.0) p.nextDeathAt -= hours;  // 0 = no death scheduled
			if (watered) p.wateredUntil = (std::max)(p.wateredUntil - hours, now);  // moist for the whole window
			else p.wateredUntil = (std::min)(p.wateredUntil - hours, now - hours);  // dry for the whole window
			Advance(*cat, fx, p, area, now);
			std::string probs;
			for (auto& [id, since] : p.problemSince) probs += " " + id;
			for (std::size_t i = 0; i < units.size(); ++i) {
				auto u = units[i];
				logger::info("garden debug grow {:.1f} h: {} {} progress {:.3f} -> {:.3f}, plants {}/{}, wet {:.1f} h dry {:.1f} h, problems:{}{}", hours, k, u->crop, before[i],
					u->progress, u->plants, u->plantsStart, u->wetHours, u->dryHours, probs.empty() ? " none" : probs, u->withered ? " WITHERED" : "");
				report += std::format("{}{}{} {:.0f}%->{:.0f}%", report.empty() ? "" : ", ", k, units.size() > 1 ? "/" + u->crop : "", before[i] * 100.0, u->progress * 100.0);
			}
			++n;
		}
		for (auto& c : st.compost) c.readyAt -= hours;
		AdvanceAll(*cat, st, now);
		st.Touch();
		return n ? report : "No planted plots.";
	}

	// ------------------------------------------------------------------------------------------- building
	json Build(const std::string& area, int index)
	{
		Ctx  c;
		auto& g = c.cat->garden;
		if (index < 0 || index >= TotalPlots(area)) return Result(false, { "There is no such plot." });
		if (IsBuilt(*c.cat, c.st, area, index)) return Result(false, { std::format("This {} is already built.", PlotWord(area)) });
		if (auto b = c.st.plotBuildReady.find(Key(area, index)); b != c.st.plotBuildReady.end())
			return Result(false, { std::format("Under construction - ready in {} h.", (int)std::ceil((std::max)(0.0, b->second - c.now))) });
		if (index >= UnlockedPlots(*c.cat, c.fx, area)) return Result(false, { "Expand the garden first (garden upgrade)." });
		int need = g.SiteLevel(area, index);
		if (c.st.Level(Skill::kGarden) < need) return Result(false, { std::format("Building here needs Gardening level {}.", need) });
		auto cost = g.CostFor(area, index);
		GardenTuning::BuildCost none;
		if (!cost) cost = &none;
		auto why = CostReason(*c.cat, c.st, *cost);
		if (!why.empty()) return Result(false, { why });
		PayCost(c.st, *cost);
		c.st.builtPlots.insert(Key(area, index));
		double hours = BuildHours(area);
		c.st.plotBuildReady[Key(area, index)] = c.now + hours;
		auto& p = c.st.plots[Key(area, index)];
		if (p.border.empty()) p.border = g.DefaultBorder(area);
		double minutes = 15.0;  // ordering the work; the construction itself runs in the background
		Finish(c, minutes);
		QueueSync();
		logger::info("garden: construction of {}:{} started ({} h)", area, index, hours);
		Story::Emit("EV_BUILD_START", { { "area", area }, { "index", index }, { "kind", "bed" } });
		return Result(true, { std::format("Construction of a new {} started - ready in {} h.", PlotWord(area), (int)hours) }, minutes);
	}

	// wood, stones and blocks above the capacity the terrace stone would give (remove = delete them, worst quality first)
	int TerraceSurplus(Ctx& c, const std::string& stone, bool remove)
	{
		auto old = c.st.flags.value("terrace", std::string());
		c.st.flags["terrace"] = stone;
		auto fx = Rules::ComputeEffects(*c.cat, c.st);
		int  lost = 0;
		std::vector<std::pair<std::string, int>> over;
		for (auto& [id, row] : c.st.stock) {
			auto s = Rules::StoreOf(*c.cat, id);
			if (s != Store::kWood && s != Store::kStone && s != Store::kBlock) continue;
			if (int n = State::Total(c.st.stock, id) - Rules::StoreCapacity(fx, *c.cat, id); n > 0) over.emplace_back(id, n);
		}
		for (auto& [id, n] : over) {
			lost += n;
			for (int star = 1; remove && n > 0 && star <= kStars; ++star)
				if (int k = (std::min)(n, State::Count(c.st.stock, id, star)); k > 0 && State::Remove(c.st.stock, id, star, k)) n -= k;
		}
		if (!remove) c.st.flags["terrace"] = old;
		return lost;
	}

	json TerraceJson(Ctx& c)
	{
		auto cur = Rules::Terrace(*c.cat, c.st);
		json out = { { "built", cur != nullptr }, { "stones", json::array() } };
		auto owned = c.st.flags.value("terraceOwned", json::array());
		for (auto& s : c.cat->terraceStones) {
			bool has = &s == &c.cat->terraceStones.front() || std::find(owned.begin(), owned.end(), json(s.id)) != owned.end();
			out["stones"].push_back({ { "id", s.id }, { "name", s.name }, { "text", s.text }, { "current", cur == &s }, { "owned", has },
				{ "cost", has ? json(nullptr) : CostJson(*c.cat, c.st, s.cost) }, { "reason", has ? std::string() : CostReason(*c.cat, c.st, s.cost) },
				{ "lost", cur && cur != &s ? TerraceSurplus(c, s.id, false) : 0 } });
		}
		return out;
	}

	json SetTerrace(const std::string& stone)
	{
		Ctx  c;
		auto cur = Rules::Terrace(*c.cat, c.st);
		if (!cur) return Result(false, { "Build the stone terrace first." });
		const Catalog::TerraceStone* s = nullptr;
		for (auto& x : c.cat->terraceStones)
			if (x.id == stone) s = &x;
		if (!s) return Result(false, { "Unknown stone." });
		if (s == cur) return Result(false, { "The terrace is already made of it." });
		auto owned = c.st.flags.value("terraceOwned", json::array());
		bool has = s == &c.cat->terraceStones.front() || std::find(owned.begin(), owned.end(), json(s->id)) != owned.end();
		if (!has) {   // a stone that was paid for once stays unlocked, like the bed borders
			if (auto why = CostReason(*c.cat, c.st, s->cost); !why.empty()) return Result(false, { why });
			PayCost(c.st, s->cost);
			owned.push_back(s->id);
			c.st.flags["terraceOwned"] = owned;
		}
		int lost = TerraceSurplus(c, s->id, true);
		Finish(c, c.cat->garden.borderMinutes);
		QueueSync();
		logger::info("garden: terrace is now {} ({} surplus item(s) removed)", s->id, lost);
		json msg = json::array({ std::format("The terrace is now made of {}: {}.", s->name, s->text) });
		if (lost > 0) msg.push_back(std::format("{} item(s) no longer fit into the storages and are gone.", lost));
		auto r = Result(true, { msg[0].get<std::string>() }, c.cat->garden.borderMinutes);
		r["messages"] = msg;
		return r;
	}

	json SetBorder(const std::string& area, int index, const std::string& variant)
	{
		Ctx  c;
		auto& g = c.cat->garden;
		std::string err;
		auto p = PlotAt(c, area, index, err);
		if (!p) return Result(false, { err });
		auto ms = g.models.find(area);
		if (ms == g.models.end() || !ms->second.borders.contains(variant) ||
			(!g.BorderChoices(area).empty() && std::find(g.BorderChoices(area).begin(), g.BorderChoices(area).end(), variant) == g.BorderChoices(area).end()))
			return Result(false, { "This border is not available here." });
		auto cur = BorderId(*c.cat, *p, area);
		if (cur == variant) return Result(false, { "It already has this border." });
		// runde 4 (user): a border a bed has paid for stays unlocked for THIS bed - switching back is free (other beds pay their own)
		auto owns = [&](const std::string& b) { return std::find(p->ownedBorders.begin(), p->ownedBorders.end(), b) != p->ownedBorders.end(); };
		if (!owns(cur)) p->ownedBorders.push_back(cur);   // the border it has now (bought earlier or the default) stays available
		bool free = owns(variant) || variant == g.DefaultBorder(area);
		auto cost = g.borderCosts.find(variant);
		if (!free && cost != g.borderCosts.end()) {
			auto why = CostReason(*c.cat, c.st, cost->second);
			if (!why.empty()) return Result(false, { why });
			PayCost(c.st, cost->second);
		}
		if (!owns(variant)) p->ownedBorders.push_back(variant);
		p->border = variant;
		Finish(c, g.borderMinutes);
		QueueSync();
		return Result(true, { free ? "The bed has its border back (already unlocked for this bed)." : "The bed has a new border." }, g.borderMinutes);
	}

	json UpgradeSoil(const std::string& area, int index)
	{
		Ctx  c;
		auto& g = c.cat->garden;
		std::string err;
		auto p = PlotAt(c, area, index, err);
		if (!p) return Result(false, { err });
		if (p->soilLevel >= static_cast<int>(g.soilLevels.size())) return Result(false, { "The soil of this bed is already the best." });
		auto& lv = g.soilLevels[p->soilLevel];
		auto  why = CostReason(*c.cat, c.st, lv.cost);
		if (!why.empty()) return Result(false, { why });
		PayCost(c.st, lv.cost);
		p->soilLevel++;
		Finish(c, g.bedUpgradeMinutes);
		QueueSync();
		return Result(true, { std::format("{}: the bed now gives better crops (+{:.2f} quality).", lv.name, lv.qualityBonus) }, g.bedUpgradeMinutes);
	}

	json BuyUpgrade(const std::string& id)
	{
		std::string msg;
		bool        ok;
		{
			Ctx c;
			auto u = c.cat->FindUpgrade(id);
			if (!u) return Result(false, { "Unknown upgrade." });
			ok = Rules::Purchase(*c.cat, c.st, id, msg);
			if (ok) Finish(c, 0.0);
		}
		QueueSync();
		if (ok) Story::Emit("EV_BUILD_DONE", { { "upgrade", id }, { "kind", "upgrade" } });
		return Result(ok, { msg.empty() ? (ok ? "Built." : "Not possible.") : msg });
	}

	// ------------------------------------------------------------------------------------------- menu state
	json BuildState(int)
	{
		Ctx   c;
		auto& cat = *c.cat;
		auto& g = cat.garden;
		auto  num = [&](const char* k, double d) { auto it = c.fx.numbers.find(k); return it != c.fx.numbers.end() ? it->second : d; };
		int   lvl = c.st.Level(Skill::kGarden);
		json  j;
		j["v"] = 1;
		j["player"] = { { "level", lvl }, { "maxLevel", Rules::MaxLevel(cat, Skill::kGarden) }, { "xp", std::floor(c.st.SkillOf(Skill::kGarden).xp) },
			{ "xpToNext", Rules::XpToNext(cat, Skill::kGarden, lvl) }, { "gold", Game::PlayerGold() } };
		j["can"] = { { "water", c.st.canWater }, { "capacity", g.canCapacity } };
		j["worldReady"] = WorldReady();
		j["terrace"] = TerraceJson(c);
		j["season"] = { { "active", Seasons::Active() }, { "now", Seasons::Now() }, { "source", Seasons::Source() } };
		json areas = json::array();
		static const std::map<std::string, std::vector<std::string>> kUnlocks{ { "bed", { "garden_2", "garden_3", "garden_4", "garden_5" } }, { "field", { "field_1", "field_2", "field_3" } },
			{ "orchard", { "orchard_1", "orchard_2", "orchard_3" } }, { "greenhouse", { "greenhouse" } } };
		for (auto a : kAreas) {
			std::string next;
			for (auto& u : kUnlocks.at(a))
				if (!c.st.upgrades.contains(u)) {
					auto up = cat.FindUpgrade(u);
					next = up ? up->name : u;
					break;
				}
			double mu = kSeedStarOffset + kMuPerLevel * (lvl - 1) + (std::string(a) == "bed" ? num("bedQualityBonus", 0.0) : 0.0) +
			            (std::string(a) == "greenhouse" ? num("greenhouseQualityBonus", 0.0) : 0.0);
			areas.push_back({ { "id", a }, { "name", AreaName(a) }, { "unlocked", UnlockedPlots(cat, c.fx, a) }, { "total", TotalPlots(a) },
				{ "capacity", g.Capacity(a) }, { "next", next }, { "muOffset", mu } });
		}
		j["areas"] = areas;
		json plots = json::array();
		for (auto a : kAreas) {
			int unlocked = UnlockedPlots(cat, c.fx, a);
			for (int i = 0; i < TotalPlots(a); ++i) {
				bool built = IsBuilt(cat, c.st, a, i);
				json pj{ { "area", a }, { "index", i }, { "locked", i >= unlocked }, { "built", built }, { "siteLevel", g.SiteLevel(a, i) } };
				if (auto b = c.st.plotBuildReady.find(Key(a, i)); b != c.st.plotBuildReady.end()) {
					pj["buildingHours"] = std::ceil((std::max)(0.0, b->second - c.now));
					pj["buildingLeftH"] = std::round((std::max)(0.0, b->second - c.now) * 10.0) / 10.0;
				}
				if (!built && i < unlocked) {
					auto cost = g.CostFor(a, i);
					GardenTuning::BuildCost none;
					pj["cost"] = CostJson(cat, c.st, cost ? *cost : none);
					pj["buildMinutes"] = g.buildMinutes.contains(a) ? g.buildMinutes.at(a) : 60.0;
				}
				auto it = c.st.plots.find(Key(a, i));
				if (built) {
					{
						std::string bd = (it != c.st.plots.end() && !it->second.border.empty()) ? it->second.border : g.DefaultBorder(a);
						auto        msb = g.models.find(a);
						if (msb != g.models.end() && !msb->second.borders.contains(bd)) bd = g.DefaultBorder(a);
						pj["border"] = bd;
						if (auto be = g.borderEffects.find(bd); be != g.borderEffects.end()) pj["borderBonus"] = be->second.text;
						json owned = json::array({ bd, g.DefaultBorder(a) });   // runde 4: unlocked borders of THIS bed (free to switch back)
						if (it != c.st.plots.end())
							for (auto& ob : it->second.ownedBorders) owned.push_back(ob);
						pj["ownedBorders"] = owned;
					}
					int sl = it != c.st.plots.end() ? it->second.soilLevel : 0;
					pj["soilLevel"] = sl;
					pj["soilName"] = sl > 0 && sl <= static_cast<int>(g.soilLevels.size()) ? g.soilLevels[sl - 1].name : std::string("Plain Soil");
					if (sl < static_cast<int>(g.soilLevels.size()))
						pj["soilNext"] = { { "name", g.soilLevels[sl].name }, { "qualityBonus", g.soilLevels[sl].qualityBonus }, { "cost", CostJson(cat, c.st, g.soilLevels[sl].cost) } };
				}
				auto unitJson = [&](const PlotState& u, const PlotState& bed) {
					auto   crop = cat.FindCrop(u.crop);
					double grow = crop ? GrowHours(cat, c.fx, *crop, a, u.harvestsDone > 0) : 1.0;
					double total = u.wetHours + u.dryHours;
					// 11.12. (user): remaining game time to the next stage / ripeness at the CURRENT conditions: moist until wateredUntil,
					// then dry (g.dryGrowthRate), problems slow it down (growthMult); out of season = resting (no time)
					double pr = BorderFx(cat, bed, a).growthMult;
					for (auto& [pid, since] : bed.problemSince)
						if (auto pb = g.FindProblem(pid)) pr *= pb->growthMult;
					bool   inSeasonNow = crop ? InSeason(*crop, c.now) : true;
					double wetLeft = (std::max)(0.0, bed.wateredUntil - c.now);
					auto   eta = [&](double target) -> double {   // game hours until progress reaches target, -1 = not growing
						if (!Living(u) || u.progress >= target) return 0.0;
						if (!inSeasonNow || pr <= 0.0) return -1.0;
						double need = (target - u.progress) * grow / pr;   // in "moist hours"
						if (need <= wetLeft) return need;
						return wetLeft + (need - wetLeft) / (std::max)(0.05, g.dryGrowthRate);
					};
					std::string nextStage;
					double      nextFrom = 1.0;
					for (auto& [sid, from] : g.stages)
						if (from > u.progress + 1e-9 && from < nextFrom) nextFrom = from, nextStage = sid;
					if (nextStage.empty()) nextStage = "ripe";
					json tj{ { "nextStage", nextStage }, { "nextStageH", std::round(eta(nextFrom) * 10.0) / 10.0 }, { "ripeH", std::round(eta(1.0) * 10.0) / 10.0 },
						{ "dryNow", Living(u) && u.progress < 1.0 && c.now >= bed.wateredUntil }, { "dryRate", g.dryGrowthRate }, { "slowedBy", pr } };
					return json{ { "crop", u.crop }, { "cropName", crop ? crop->name : u.crop }, { "seedStar", u.seedStar }, { "plants", u.plants },
						{ "plantsStart", u.plantsStart }, { "stage", Stage(cat, u) }, { "progress", u.progress }, { "hoursLeft", std::round((1.0 - u.progress) * grow) },
						{ "ripe", u.progress >= 1.0 && Living(u) }, { "withered", !Living(u) }, { "wetShare", total > 0.0 ? u.wetHours / total : 0.0 },
						{ "fertiliser", u.fertiliser }, { "harvestsDone", u.harvestsDone }, { "regrows", crop ? Regrows(*crop, u.harvestsDone + 1) : false },
						{ "dormant", crop ? !InSeason(*crop, c.now) : false }, { "frost", u.frostNext > 0.0 }, { "size", crop ? crop->slots : 1 },
						{ "mu", std::round(HarvestMu(cat, c.fx, c.st, u, a, &bed) * 100.0) / 100.0 }, { "timing", tj } };
				};
				if (built && Slotted(a)) {  // garden block 2: slots
					static const PlotState kEmpty{};
					const PlotState& bed = it != c.st.plots.end() ? it->second : kEmpty;
					int  n = g.bedSlots, free = 0, ripe = 0, growing = 0, living = 0, fertilisable = 0, plantings = 0;
					json sl = json::array();
					for (int k = 0; k < n; ++k) {
						json sj{ { "slot", k } };
						if (k < static_cast<int>(bed.slots.size())) {
							auto& s = bed.slots[k];
							if (s.partOf >= 0) sj["partOf"] = s.partOf;
							else if (!s.crop.empty()) {
								sj.update(unitJson(s, bed));
								++plantings;
								if (Living(s)) {
									++living;
									if (s.progress >= 1.0) ++ripe;
									else {
										++growing;
										if (s.fertiliser.empty()) ++fertilisable;
									}
								}
							}
							sj["free"] = SlotFree(bed, k);
						} else {
							sj["free"] = true;
						}
						if (sj["free"].get<bool>()) ++free;
						sl.push_back(std::move(sj));
					}
					json probs = json::array();
					for (auto& [id, since] : bed.problemSince) {
						auto pr = g.FindProblem(id);
						if (!pr) continue;
						bool canCure = pr->cureQty == 0;
						for (auto& item : pr->cureItems) canCure |= State::Total(c.st.stock, item) >= pr->cureQty;
						probs.push_back({ { "id", id }, { "name", pr->name }, { "action", pr->action }, { "hours", std::round(c.now - since) },
							{ "witherIn", std::round((std::max)(0.0, since + pr->witherHours - c.now)) }, { "cure", pr->cureLabel }, { "canCure", canCure } });
					}
					pj.update({ { "slotted", true }, { "slots", sl }, { "freeSlots", free }, { "ripeSlots", ripe }, { "growingSlots", growing }, { "livingSlots", living },
						{ "plantings", plantings }, { "fertilisable", fertilisable }, { "ripe", ripe > 0 }, { "withered", plantings > 0 && living == 0 },
						{ "moisture", Moisture(cat, bed, c.now) }, { "needsWater", NeedsWater(cat, bed, c.now) }, { "waterCost", WaterCost(cat, bed) },
						{ "problems", probs } });
				} else if (it != c.st.plots.end() && !it->second.crop.empty()) {
					auto& p = it->second;
					json probs = json::array();
					for (auto& [id, since] : p.problemSince) {
						auto pr = g.FindProblem(id);
						if (!pr) continue;
						bool canCure = pr->cureQty == 0;
						for (auto& item : pr->cureItems) canCure |= State::Total(c.st.stock, item) >= pr->cureQty;
						probs.push_back({ { "id", id }, { "name", pr->name }, { "action", pr->action }, { "hours", std::round(c.now - since) },
							{ "witherIn", std::round((std::max)(0.0, since + pr->witherHours - c.now)) }, { "cure", pr->cureLabel }, { "canCure", canCure } });
					}
					pj.update(unitJson(p, p));
					pj.update({ { "moisture", Moisture(cat, p, c.now) }, { "needsWater", NeedsWater(cat, p, c.now) }, { "waterCost", WaterCost(cat, p) }, { "problems", probs } });
				}
				plots.push_back(std::move(pj));
			}
		}
		j["plots"] = plots;
		j["bedSlots"] = { { "slots", g.bedSlots }, { "plantsPerSlot", g.plantsPerSlot } };
		json bordersBy = json::object();
		for (auto& [area, ms] : g.models) {
			json borders = json::array();
			auto& choices = g.BorderChoices(area);
			std::vector<std::string> order = choices;   // menu in the order of the data (stone borders: cheap -> precious)
			if (order.empty())
				for (auto& [b, parts] : ms.borders) order.push_back(b);
			for (auto& b : order) {
				if (!ms.borders.contains(b)) continue;
				auto cost = g.borderCosts.find(b);
				GardenTuning::BuildCost none;
				auto        be = g.borderEffects.find(b);
				std::string name = be != g.borderEffects.end() ? be->second.name : b == "stone" ? std::string("Stone") : b == "open" ? std::string("No frame") : cat.ItemName(b);
				borders.push_back({ { "id", b }, { "name", name }, { "bonus", be != g.borderEffects.end() ? be->second.text : std::string() },
					{ "cost", CostJson(cat, c.st, cost != g.borderCosts.end() ? cost->second : none) } });
			}
			bordersBy[area] = borders;
		}
		j["bordersByArea"] = bordersBy;
		j["borders"] = bordersBy.contains("bed") ? bordersBy["bed"] : json::array();
		json ups = json::array();
		for (auto& id : cat.upgradeOrder) {
			auto& u = cat.upgrades.at(id);
			if (u.category != "garden" && u.category != "husbandry" && !id.starts_with("woodshed_") && !id.starts_with("stone_yard_") && !id.starts_with("ore_store_")) continue;
			bool owned = c.st.upgrades.contains(id);
			json mats = json::array();
			for (auto& m : u.materials)
				mats.push_back({ { "id", m.item }, { "name", cat.ItemName(m.item) }, { "qty", m.qty }, { "minStars", m.minStars }, { "have", HaveMat(c.st, m.item, m.minStars) } });
			std::string eff;
			for (auto& [k, v] : u.effects.items()) {
				if (k.starts_with("pasture_") && v.is_number()) {   // economy block 11.12.: pastures
					eff += std::string(eff.empty() ? "" : ", ") + (v.get<int>() >= 2 ? "Meadow" : "Paddock") +
					       ": animals graze here by day and sleep in the stable - happier, more produce, more room";
					continue;
				}
				static const std::map<std::string, std::string> kWords = { { "mill", "Grinds flour, spices and oil" }, { "rain_barrels", "Fill the watering can right beside the beds" },
					{ "compost", "Turns scraps into fertiliser" }, { "seed_extraction", "Turns your harvest into seeds of the same star" }, { "scarecrow", "Keep birds away from the beds" }, { "lanterns_1", "Light the paths, the square, the beds and the gates at night" }, { "lanterns_2", "Fire bowls in the work yard, more lanterns along the pens and the pond" },
					{ "smelter", "Melts ore into ingots" }, { "stonemason", "Cuts stone into blocks" }, { "toolbench", "Crafts and refines picks, axes and bows" } };
				static const std::map<std::string, std::string> kNames = { { "beds", "Garden beds: up to {}" }, { "fields", "Beds in the south garden: {}" }, { "bedQualityBonus", "Harvest quality +{}" },
					{ "pondFish", "Fish in the pond: up to {}" }, { "pondQualityBonus", "Fish quality +{}" }, { "maxChickens", "Room for {} chickens" }, { "maxCows", "Room for {} cows" }, { "maxGoats", "Room for {} goats" },
					{ "maxPigs", "Room for {} pigs" }, { "maxBeehives", "Room for {} beehives" }, { "maxRabbits", "Room for {} rabbits" }, { "housingQualityBonus", "Quality of animal products +{}" }, { "studBook", "Keeps a record of the bloodlines of your animals" } };
				std::string val = v.is_string() ? v.get<std::string>() : v.dump(), part;
				if (auto w = kWords.find(val); w != kWords.end()) part = w->second;
				else if (auto nm = kNames.find(k); nm != kNames.end()) { part = nm->second; if (auto at = part.find("{}"); at != std::string::npos) part.replace(at, 2, val); }
				else part = k + " " + val;
				eff += (eff.empty() ? "" : ", ") + part;
			}
			ups.push_back({ { "id", id }, { "name", u.name }, { "owned", owned }, { "reason", owned ? std::string{} : Rules::UpgradeBlockReason(cat, c.st, u, c.fx, true) },
				{ "reputation", u.costReputation }, { "gold", u.costGold }, { "materials", mats }, { "effects", u.id == c.cat->terraceUpgrade ? std::string("Solid ground for the wood and stone storages, the smelter and the work benches") : std::string(eff) },
				{ "site", std::find(g.buildSites.begin(), g.buildSites.end(), id) != g.buildSites.end() } });
		}
		j["upgrades"] = ups;
		j["reputation"] = std::floor(c.st.reputation);
		j["husbandry"] = Husbandry::BuildState(cat, c.st, c.fx, c.now);
		json crops = json::array();
		for (auto& id : cat.cropOrder) {
			auto& cr = cat.crops.at(id);
			auto produceItem = cat.FindItem(cr.produce);
			crops.push_back({ { "id", cr.id }, { "name", cr.name }, { "plot", cr.plot }, { "category", produceItem ? produceItem->category : std::string("other") },{ "minLevel", cr.minGardenLevel }, { "locked", lvl < cr.minGardenLevel },
				{ "seedId", cr.seedId }, { "seedName", cat.ItemName(cr.seedId) }, { "seeds", c.st.stock.contains(cr.seedId) ? c.st.stock.at(cr.seedId) : StarCounts{} }, { "legendary", Gather::LegendarySeeds(c.st, cr.seedId) },
				{ "produce", cr.produce }, { "produceName", cat.ItemName(cr.produce) },
				{ "produceStock", c.st.stock.contains(cr.produce) ? c.st.stock.at(cr.produce) : StarCounts{} },
				{ "growHours", std::round(GrowHours(cat, c.fx, cr, cr.plot, false)) }, { "regrowHours", cr.regrowHours }, { "maxHarvests", cr.maxHarvests },
				{ "yieldPerPlant", std::round((cr.yieldBase + cr.yieldPerLevel * (lvl - 1)) * num("yieldMult", 1.0) * 10.0) / 10.0 },
				{ "seedReturn", cr.seedReturnBase + 0.01 * lvl }, { "xp", cr.xpPerHarvest }, { "waterNeed", cr.waterNeed },
				{ "inSeason", InSeason(cr, c.now) }, { "plantable", cr.plantable }, { "seasons", cr.seasons }, { "hardy", cr.hardy }, { "multiHarvest", cr.fruiting.has_value() || cr.regrowHours > 0.0 },
				{ "slots", cr.slots }, { "slotPlants", cr.slotPlants }, { "seedTable", cr.seedTable } });
		}
		j["crops"] = crops;
		json ferts = json::array();
		for (auto& f : g.fertilisers)
			ferts.push_back({ { "id", f.id }, { "name", cat.ItemName(f.id) }, { "have", State::Total(c.st.stock, f.id) }, { "units", f.units },
				{ "qualityBonus", f.qualityBonus }, { "yieldMult", f.yieldMult } });
		j["fertilisers"] = ferts;
		j["tuning"] = { { "sigma", g.sigma }, { "waterQualityBonus", g.waterQualityBonus }, { "dryQualityPenalty", g.dryQualityPenalty },
			{ "waterYieldBonus", g.waterYieldBonus }, { "dryYieldPenalty", g.dryYieldPenalty }, { "hoursPerWatering", g.hoursPerWatering },
			{ "dryGrowthRate", g.dryGrowthRate }, { "yieldMult", num("yieldMult", 1.0) } };
		// seed table and compost
		json st = { { "unlocked", c.fx.enables.contains("seed_extraction") }, { "in", kSeedTableIn }, { "out", kSeedTableOut }, { "outExotic", kSeedTableOutExotic } };
		j["seedTable"] = st;
		json sources = json::array();
		sources.push_back({ { "id", "burnt_leftovers" }, { "name", cat.ItemName("burnt_leftovers") }, { "have", State::Total(c.st.stock, "burnt_leftovers") }, { "per", kCompostBurnt } });
		for (auto& id : cat.itemOrder) {
			auto& it = cat.items.at(id);
			if (it.kind != ItemKind::kIngredient || (it.category != "vegetable" && it.category != "fruit" && it.category != "herb")) continue;
			int have = State::Count(c.st.stock, id, 1);
			if (have >= kCompostPlants) sources.push_back({ { "id", id }, { "name", it.name }, { "have", have }, { "per", kCompostPlants } });
		}
		json batches = json::array();
		for (auto& b : c.st.compost) batches.push_back({ { "qty", b.qty }, { "readyInHours", std::round((std::max)(0.0, b.readyAt - c.now)) } });
		j["compost"] = { { "unlocked", c.fx.enables.contains("compost") }, { "sources", sources }, { "batches", batches }, { "hours", kCompostHours },
			{ "have", State::Total(c.st.stock, kCompostItem) } };
		return j;
	}

	int FrostInDays(int maxDays)
	{
		if (!Seasons::Active()) return -1;
		auto cat = Data::Get();
		double now = Game::GameHours();
		for (int d = 0; d <= maxDays; ++d)
			if (cat->garden.frostSeasons.contains(Seasons::At(now + 24.0 * d))) return d;
		return -1;
	}

	std::vector<std::string> HudLines()
	{
		std::vector<std::string> out;
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		bool gt = Skills::RankOf(st, "green_thumb") > 0, ww = Skills::RankOf(st, "weather_wise") > 0;
		if (!gt && !ww) return out;
		double now = Game::GameHours();
		if (gt) {
			auto fx = Rules::ComputeEffects(*cat, st);
			double best = 1e9;
			std::string bestCrop;
			int dry = 0, ripe = 0;
			for (auto& [k, p] : st.plots) {
				bool bedDry = false;
				auto look = [&](const PlotState& u) {
					if (u.crop.empty() || u.partOf >= 0 || u.withered) return;
					auto crop = cat->FindCrop(u.crop);
					if (!crop) return;
					if (u.progress >= 1.0) { ++ripe; return; }
					if (now >= p.wateredUntil) bedDry = true;
					double left = (1.0 - u.progress) * GrowHours(*cat, fx, *crop, k.substr(0, k.find(':')), u.harvestsDone > 0);
					if (left < best) best = left, bestCrop = crop->name;
				};
				if (p.slots.empty()) look(p);
				else
					for (auto& u : p.slots) look(u);
				dry += bedDry;
			}
			if (ripe) out.push_back(std::format("{} planting(s) ripe", ripe));
			if (!bestCrop.empty()) out.push_back(std::format("Next ripe: {} in about {:.0f} h (kept moist)", bestCrop, std::ceil(best)));
			out.push_back(dry ? std::format("{} bed(s) need water", dry) : std::string("All beds are watered"));
		}
		if (ww) {
			auto sky = RE::Sky::GetSingleton();
			if (sky && sky->currentWeather && sky->currentWeather->data.flags.any(RE::TESWeather::WeatherDataFlag::kRainy)) out.push_back("Rain - your beds are being watered");
			int fd = FrostInDays(static_cast<int>(Skills::Val("weather_wise", "warnDays", 3)) + 4);
			if (fd == 0) out.push_back("Winter - only frost-resistant plants grow, the snow keeps the beds moist");
			else if (fd > 0) out.push_back(std::format("Frost in about {} day(s)", fd));
		}
		return out;
	}

	void NoteWeather()
	{
		auto sky = RE::Sky::GetSingleton();
		auto pc = RE::PlayerCharacter::GetSingleton();
		if (!sky || !sky->currentWeather || !pc) return;
		if (auto cell = pc->GetParentCell(); !cell || cell->IsInteriorCell()) return;
		if (!sky->currentWeather->data.flags.any(RE::TESWeather::WeatherDataFlag::kRainy)) return;
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		double now = Game::GameHours(), until = now + cat->garden.rainWaterHours * (Skills::RankOf(st, "weather_wise") > 0 ? Skills::Val("weather_wise", "rainMult", 1.0) : 1.0);
		int    n = 0;
		for (auto& [k, p] : st.plots)
			if (AnyLiving(p) && p.wateredUntil < until - 1.0) {
				p.wateredUntil = until;
				++n;
			}
		if (n) {
			st.Touch();
			logger::info("garden: it rains - {} bed(s) watered", n);
		}
	}

	// ------------------------------------------------------------------------------------------- world
	// One generic visual mechanism for all crops: the plant/fruit activators of the esp (EE_Plant_<crop>_<stage>_<n>, _fruit_0, _fruitu_0) keep
	// their records, their model path comes from crops.json (10.12.2026 garden stages). Set once after kDataLoaded, before any 3D loads.
	static int ApplyModel(RE::TESBoundObject* b, const std::string& mesh)
	{
		if (!b || mesh.empty()) return 0;
		auto m = b->As<RE::TESModel>();
		if (!m) return 0;
		const char* cur = m->GetModel();
		if (cur && _stricmp(cur, mesh.c_str()) == 0) return 0;
		m->SetModel(mesh.c_str());
		return 1;
	}

	void ResolveWorld()
	{
		auto cat = Data::Get();
		World w;
		w.world = EspIndex::Lookup("EE_GardenWorld") ? EspIndex::Lookup("EE_GardenWorld")->As<RE::TESWorldSpace>() : nullptr;
		static const std::pair<const char*, const char*> kLists[] = { { "bed", "EE_GardenBeds" }, { "field", "EE_GardenFields" }, { "orchard", "EE_OrchardPlots" },
			{ "greenhouse", "EE_GreenhouseBeds" } };
		int plots = 0;
		for (auto& [area, list] : kLists) {
			auto f = EspIndex::Lookup(list);
			auto fl = f ? f->As<RE::BGSListForm>() : nullptr;
			auto& v = w.plots[area];
			if (!fl) continue;
			for (auto e : fl->forms) {
				auto r = e ? e->As<RE::TESObjectREFR>() : nullptr;
				v.push_back(r);
				plots += r ? 1 : 0;
			}
		}
		for (auto& [edid, form] : EspIndex::WithPrefix("ee_gardenupg_"))
			if (auto r = form->As<RE::TESObjectREFR>()) w.markers.emplace_back(edid.substr(13), r);
		auto bound = [](RE::TESForm* f) { return f ? f->As<RE::TESBoundObject>() : nullptr; };
		w.seeded = bound(EspIndex::Lookup("EE_Plant_Seeded"));
		if (w.seeded) w.visualBases.insert(w.seeded->GetFormID());
		int missing = 0, overrides = 0, missingFruit = 0;
		// garden block 2: generic pool of plant activators (EE_PlantPool_000..) for every crop/stage/part without its own EE_Plant_* record.
		// Assignment is deterministic (crop order, stage, part); its signature goes into every visual key so a changed assignment
		// re-places the visuals once instead of showing a wrong mesh on old references.
		std::vector<RE::TESBoundObject*> pool;
		{
			auto pv = EspIndex::WithPrefix("ee_plantpool_");
			std::sort(pv.begin(), pv.end(), [](auto& x, auto& y) { return x.first < y.first; });
			for (auto& [edid, form] : pv)
				if (auto b = bound(form)) pool.push_back(b);
		}
		std::size_t   poolNext = 0;
		std::uint32_t poolSig = 2166136261u;
		auto fromPool = [&](const std::string& key, const std::string& mesh, const std::string& name) -> RE::TESBoundObject* {
			if (poolNext >= pool.size()) return nullptr;
			auto b = pool[poolNext++];
			overrides += ApplyModel(b, mesh);
			if (auto fn = b->As<RE::TESFullName>()) fn->fullName = name;
			for (unsigned char ch : key) poolSig = (poolSig ^ ch) * 16777619u;
			poolSig = (poolSig ^ static_cast<std::uint32_t>(b->GetFormID())) * 16777619u;
			return b;
		};
		int pooled = 0;
		for (auto& id : cat->cropOrder) {
			auto& cr = cat->crops.at(id);
			for (auto& [stage, parts] : cr.models)
				for (std::size_t k = 0; k < parts.size(); ++k) {
					auto b = bound(EspIndex::Lookup(std::format("EE_Plant_{}_{}_{}", id, stage, k)));
					if (!b && (b = fromPool(std::format("{}|{}|{}", id, stage, k), parts[k].mesh, cr.name))) {
						++pooled;
						w.bases[std::format("{}|{}|{}", id, stage, k)] = b;
						w.visualBases.insert(b->GetFormID());
						continue;
					}
					if (!b) {
						++missing;
						continue;
					}
					w.bases[std::format("{}|{}|{}", id, stage, k)] = b;
					w.visualBases.insert(b->GetFormID());
					overrides += ApplyModel(b, parts[k].mesh);
				}
		}
		for (auto& id : cat->cropOrder)
			if (cat->crops.at(id).fruiting)
				for (auto* kind : { "fruit", "fruitu" })
					if (auto b = bound(EspIndex::Lookup(std::format("EE_Plant_{}_{}_0", id, kind)))) {
						w.bases[std::format("{}|{}|0", id, kind)] = b;
						w.visualBases.insert(b->GetFormID());
						auto& fr = *cat->crops.at(id).fruiting;
						overrides += ApplyModel(b, std::strcmp(kind, "fruit") == 0 ? fr.fruit : fr.unripe);
					} else if (auto& fr = *cat->crops.at(id).fruiting;
							   (b = fromPool(std::format("{}|{}|0", id, kind), std::strcmp(kind, "fruit") == 0 ? fr.fruit : fr.unripe, cat->crops.at(id).name))) {
						++pooled;
						w.bases[std::format("{}|{}|0", id, kind)] = b;
						w.visualBases.insert(b->GetFormID());
					} else {
						++missingFruit;
						logger::warn("garden world: EE_Plant_{}_{}_0 missing - fruits of {} stay invisible", id, kind, id);
					}
		for (auto& [pid, v] : cat->garden.problemVisuals) {
			RE::TESBoundObject* b = v.form.empty() ? bound(EspIndex::Lookup("EE_GardenFx_" + pid)) : bound(Config::ParseFormSpec(v.form));
			if (b) {
				w.problemBase[pid] = b;
				w.visualBases.insert(b->GetFormID());
			}
		}
		auto splitKey = [](const std::string& rest, std::string& area, std::string& tail) {  // "bed_03" / "bed_wood_normal_0"
			auto u = rest.find('_');
			if (u == std::string::npos) return false;
			area = rest.substr(0, u);
			tail = rest.substr(u + 1);
			return true;
		};
		for (auto& [edid, form] : EspIndex::WithPrefix("ee_gardenbuilt_")) {
			std::string area, num;
			if (auto r = form->As<RE::TESObjectREFR>(); r && splitKey(edid.substr(15), area, num)) w.builtMarkers[Key(area, std::atoi(num.c_str()))] = r;
		}
		for (auto& [edid, form] : EspIndex::WithPrefix("ee_gardensite_")) {
			auto r = form->As<RE::TESObjectREFR>();
			if (!r) continue;
			auto rest = edid.substr(14);
			if (rest.starts_with("up_")) {
				w.upgradeSites.emplace_back(rest.substr(3), r);
				continue;
			}
			std::string area, num;
			if (splitKey(rest, area, num)) w.sites[Key(area, std::atoi(num.c_str()))] = r;
		}
		// 11.12. (user: where can I build?): signposts EE_GardenSign_<bed_03 | up_fish_pond> beside every build site
		for (auto& [edid, form] : EspIndex::WithPrefix("ee_gardensign_")) {
			auto r = form->As<RE::TESObjectREFR>();
			if (!r) continue;   // the base ACTI EE_GardenSignpost
			auto rest = edid.substr(14);
			if (rest.starts_with("up_")) {
				w.signs.emplace_back("up:" + rest.substr(3), r);
				continue;
			}
			// 11.12. round 3 (user): no signposts for Garden Beds / field beds - those refs stay disabled; station signs stay
			if (!r->IsDisabled()) r->Disable();
		}
		auto parts = [&](const char* prefix, std::map<std::string, RE::TESBoundObject*>& out) {
			std::size_t n = std::strlen(prefix);
			for (auto& [edid, form] : EspIndex::WithPrefix(prefix)) {
				auto b = bound(form);
				std::string area, tail;
				if (!b || !splitKey(edid.substr(n), area, tail)) continue;
				auto u = tail.find_last_of('_');
				if (u == std::string::npos) continue;
				out[std::format("{}|{}|{}", area, tail.substr(0, u), tail.substr(u + 1))] = b;
				w.visualBases.insert(b->GetFormID());
			}
		};
		parts("ee_gardenborder_", w.borderBase);
		// 10.12.: border/frame meshes come from crops.json (the former field frames now show the bed frame)
		int borderModels = 0;
		for (auto& [area, ms] : cat->garden.models)
			for (auto& [variant, partsList] : ms.borders)
				for (std::size_t k = 0; k < partsList.size(); ++k)
					if (auto b = w.borderBase.find(std::format("{}|{}|{}", area, variant, k)); b != w.borderBase.end()) borderModels += ApplyModel(b->second, partsList[k].mesh);
		logger::info("garden world: {} border model path(s) taken from crops.json", borderModels);
		parts("ee_gardenoverlay_", w.overlayBase);
		logger::info("garden world: {} built markers, {} build sites, {} upgrade sites, {} signposts, {} border parts, {} overlay parts", w.builtMarkers.size(), w.sites.size(),
			w.upgradeSites.size(), w.signs.size(), w.borderBase.size(), w.overlayBase.size());
		w.ready = plots > 0;
		w.poolSig = poolSig;
		logger::info("garden world: {} of {} pool activator(s) EE_PlantPool_* used for crops without own records (signature {:08X})", pooled, pool.size(), poolSig);
		// 11.12.2026 (user): every bed is just "Garden Bed" (the former grain fields too; the esp still says "Grain Field")
		for (auto edid : { "EE_GardenField", "EE_GardenBed" })
			if (auto f = EspIndex::Lookup(edid))
				if (auto fn = f->As<RE::TESFullName>()) fn->fullName = "Garden Bed";
		logger::info("garden world: {} plant model path(s) taken from crops.json (stage meshes override the esp MODL), {} fruit record(s) missing", overrides,
			missingFruit);
		logger::info("garden world: {} | plots bed {} orchard {} greenhouse {} | {} upgrade markers | {} plant models ({} missing) | {} problem visuals",
			w.world ? "EE_GardenWorld found" : "EE_GardenWorld MISSING", w.plots["bed"].size(), w.plots["orchard"].size(), w.plots["greenhouse"].size(),
			w.markers.size(), w.bases.size(), missing, w.problemBase.size());
		std::scoped_lock l(g_worldLock);
		g_world = std::move(w);
	}

	bool WorldReady()
	{
		std::scoped_lock l(g_worldLock);
		return g_world.ready;
	}

	bool IsGardenWorld(RE::TESWorldSpace* ws)
	{
		std::scoped_lock l(g_worldLock);
		return ws && ws == g_world.world;
	}

	bool PlayerInGarden()
	{
		auto pc = RE::PlayerCharacter::GetSingleton();
		return pc && IsGardenWorld(pc->GetWorldspace());
	}

	namespace
	{
		struct Spot
		{
			RE::TESBoundObject* base;
			float               x, y, z, rz, scale;
			bool                hasM{ false };
			RE::NiMatrix3       m{};  // rotation in the plot frame (instead of rz) - fruits hanging on a plant
		};

		// heading rotation in the same convention as the offsets in SyncPlot (x' = x cos + y sin, y' = -x sin + y cos)
		RE::NiMatrix3 RotZ(float h)
		{
			RE::NiMatrix3 r;
			float c = std::cos(h), s = std::sin(h);
			r.entry[0][0] = c;
			r.entry[0][1] = s;
			r.entry[0][2] = 0.0f;
			r.entry[1][0] = -s;
			r.entry[1][1] = c;
			r.entry[1][2] = 0.0f;
			r.entry[2][0] = 0.0f;
			r.entry[2][1] = 0.0f;
			r.entry[2][2] = 1.0f;
			return r;
		}

		void DeleteRef(std::uint32_t id)
		{
			auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
			if (!r || r->IsDeleted()) return;
			r->Disable();
			r->SetDelete(true);
		}

		// desired visuals of a plot (local offsets are rotated by the plot's heading): border (design slot), plants per anchor
		// in the size/fullness of their expected star and health, dead plants, overlays (wet / dry / weeds), problem visuals
		std::vector<Spot> Desired(const Catalog& cat, const Effects& fx, const State& st, const World& w, const PlotState& p, const std::string& area,
			const std::string& key, double now, std::string& vkey)
		{
			std::vector<Spot> out;
			auto& g = cat.garden;
			auto  msIt = g.models.find(area);
			static const GardenTuning::ModelSet kNoSet{};
			auto& ms = msIt != g.models.end() ? msIt->second : kNoSet;
			std::string border = p.border.empty() ? g.DefaultBorder(area) : p.border;
			if (!ms.borders.contains(border)) border = g.DefaultBorder(area);  // e.g. "open" of a former grain field -> the normal frame
			vkey = "b:" + border;
			if (auto bit = ms.borders.find(border); bit != ms.borders.end())
				for (std::size_t k = 0; k < bit->second.size(); ++k)
					if (auto b = w.borderBase.find(std::format("{}|{}|{}", area, border, k)); b != w.borderBase.end()) {
						auto& part = bit->second[k];
						out.push_back({ b->second, part.x, part.y, part.z, part.rz, part.scale });
					}
			auto units = Units(p);
			if (units.empty()) return out;
			bool dry = NeedsWater(cat, p, now), wet = !dry && !Frozen(cat, now) && AnyGrowing(p) && Moisture(cat, p, now) > 0.0;
			std::vector<std::string> probs;
			for (auto& [id, since] : p.problemSince) probs.push_back(id);
			vkey += std::format("|P{:08X}|{}{}", w.poolSig, dry ? "dry" : "", wet ? "wet" : "");
			for (auto& s : probs) vkey += "|" + s;
			int cap = g.Capacity(area);
			// plant positions of one planting: slots = halves of the rows of the 4 x 3 anchor grid (garden block 2);
			// a field (or an unknown layout) uses its anchors in order
			auto positions = [&](const PlotState& u, int owner, int size, int count) {
				std::vector<std::array<float, 3>> pos;
				auto A = [&](int r, int c) { return ms.anchors[static_cast<std::size_t>(r * 4 + c)]; };
				auto mid = [](std::array<float, 3> a, std::array<float, 3> b) { return std::array<float, 3>{ (a[0] + b[0]) * 0.5f, (a[1] + b[1]) * 0.5f, (a[2] + b[2]) * 0.5f }; };
				if (owner >= 0 && ms.anchors.size() >= 12) {
					int r = owner / 2, h = owner % 2;
					if (size <= 1) pos = { A(r, 2 * h), A(r, 2 * h + 1) };
					else if (size == 2) pos = count <= 1 ? std::vector<std::array<float, 3>>{ mid(A(r, 1), A(r, 2)) } : std::vector<std::array<float, 3>>{ mid(A(r, 0), A(r, 1)), mid(A(r, 2), A(r, 3)) };
					else {
						int r2 = (std::min)(r + 1, 2);
						auto c1 = mid(mid(A(r, 1), A(r, 2)), mid(A(r2, 1), A(r2, 2)));
						if (count <= 1) pos = { c1 };
						else pos = { mid(A(r, 1), A(r, 2)), mid(A(r2, 1), A(r2, 2)) };
					}
				} else if (owner >= 0) {  // other bed layouts: slots along the bed
					for (int k = 0; k < (std::max)(1, count); ++k) pos.push_back({ (owner * 2 + k - 5.5f) * 28.0f, 0.0f, ms.anchors.empty() ? 0.0f : ms.anchors[0][2] });
				} else {
					for (int k = 0; k < cap; ++k) {
						if (k < static_cast<int>(ms.anchors.size())) pos.push_back(ms.anchors[k]);
						else pos.push_back({ (k - (cap - 1) * 0.5f) * 56.0f, 0.0f, 0.0f });
					}
				}
				(void)u;
				return pos;
			};
			auto  withered = w.problemBase.contains("withered") ? w.problemBase.at("withered") : nullptr;
			float wsc = g.problemVisuals.contains("withered") ? g.problemVisuals.at("withered").scale : 0.3f;
			for (auto up : units) {
				auto& u = *up;
				int   owner = p.slots.empty() ? -1 : static_cast<int>(up - p.slots.data());
				auto  crop = cat.FindCrop(u.crop);
				auto  stage = Stage(cat, u);
				int   star = ExpectedStar(cat, fx, st, u, area, &p);
				double scale = g.scaleByStar[star - 1] * std::pow(g.problemScale, static_cast<double>(probs.size())) * (dry ? g.dryScale : 1.0);
				int    ripeParts = g.ripePartsByStar[star - 1];
				int    size = crop ? crop->slots : 1;
				if (owner >= 0 && crop && crop->plot == "field") scale *= 0.6;  // grain tufts were sized for the old 8-plant field rows
				auto   pos = positions(u, owner, size, crop ? crop->slotPlants : 2);
				int    shown = (std::min)((std::max)(u.plantsStart, 1), static_cast<int>(pos.size()));
				int    alive = (std::min)(u.plants, shown);
				std::string ukey = std::format("{}#{}", key, owner);
				vkey += std::format("|{}:{}:{}:{}/{}:s{}:h{}", owner, u.crop, stage, u.plants, u.plantsStart, star, u.harvestsDone > 0 ? 1 : 0);
				for (int k = 0; k < shown; ++k) {
					float x = pos[k][0], y = pos[k][1], z = pos[k][2];
					float a = static_cast<float>(Hash(ukey, k) % 360);
					if (stage == "seeded") {
						if (w.seeded && k < alive) out.push_back({ w.seeded, x, y, z, a, 0.45f * (size >= 2 ? 1.4f : 1.0f) });
						else if (withered && k >= alive) out.push_back({ withered, x, y, z, a, wsc });
						continue;
					}
					if (crop && crop->orient == "outward") a = y > 0.0f ? 180.0f : 0.0f;  // e.g. cucumber trellis (on the plant's -Y side) to the outside
					if (stage == "withered" || k >= alive) {
						if (withered) out.push_back({ withered, x, y, z, a, wsc });
						continue;
					}
					// multi-harvest crops keep their plant after a harvest: fruit crops show the grown plant while the fruits grow again,
					// cut herbs/leaves regrow from the cut-back (young) plant, woody perennials stay grown (crops.json regrowVisual)
					std::string pstage = stage;
					if (crop && u.harvestsDone > 0 && (stage == "seeded" || stage == "sprout" || stage == "young")) {
						std::string rv = crop->regrowVisual.empty() ? (crop->fruiting ? "grown" : "young") : crop->regrowVisual;
						if (rv == "grown" || stage != "young") pstage = rv;
					}
					if (!crop || !crop->models.contains(pstage)) continue;
					if (crop->fruiting && (pstage == "grown" || pstage == "ripe")) {
						auto&  fr = *crop->fruiting;
						double start = u.harvestsDone > 0 ? g.regrowStart : 0.65;
						double share = u.progress >= 1.0 ? 1.0 : std::clamp((u.progress - start) / (std::max)(0.05, 1.0 - start), 0.0, 1.0);
						int    nf = static_cast<int>(std::lround(fr.anchors.size() * share));
						if (p.problemSince.contains("birds")) nf = static_cast<int>(nf * 0.6);  // pecked fruits
						bool   ripe = u.progress >= 1.0;
						auto   fb = w.bases.find(std::format("{}|{}|0", u.crop, ripe ? "fruit" : "fruitu"));
						auto   plantRot = RotZ(a * 0.0174533f);
						for (int q = 0; q < nf && fb != w.bases.end(); ++q) {
							auto&        an = fr.anchors[q];
							RE::NiPoint3 lp{ an.pos[0] * static_cast<float>(scale), an.pos[1] * static_cast<float>(scale), an.pos[2] * static_cast<float>(scale) };
							auto         off = plantRot * lp;  // plant-local -> plot-local
							float        fsc = an.scale * static_cast<float>(scale) * (ripe ? fr.scale : fr.unripeScale * static_cast<float>(0.7 + 0.3 * share));
							Spot sp{ fb->second, x + off.x, y + off.y, z + off.z, static_cast<float>(Hash(ukey, 100 + q) % 360), fsc };
							if (an.rotated) {
								RE::NiMatrix3 m;
								for (int r = 0; r < 3; ++r)
									for (int k2 = 0; k2 < 3; ++k2) m.entry[r][k2] = an.m[r * 3 + k2];
								sp.hasM = true;
								sp.m = plantRot * m;
							}
							out.push_back(sp);
						}
						if (k == 0) vkey += std::format(":f{}{}", nf, ripe ? "r" : "u");
					}
					auto& parts = crop->models.at(pstage);
					for (std::size_t j = 0; j < parts.size(); ++j) {
						if (pstage == "ripe" && j > 0 && static_cast<int>(j) > ripeParts) break;  // fuller plants for better stars
						auto it = w.bases.find(std::format("{}|{}|{}", u.crop, pstage, j));
						if (it == w.bases.end()) continue;
						float rad = a * 0.0174533f, ox = parts[j].x, oy = parts[j].y;
						float rx = ox * std::cos(rad) - oy * std::sin(rad), ry = ox * std::sin(rad) + oy * std::cos(rad);
						float sc = j == 0 ? static_cast<float>(scale) : static_cast<float>(0.85 + 0.15 * scale / g.scaleByStar[2]);  // produce stays near life size
						out.push_back({ it->second, x + rx, y + ry, z + parts[j].z, a + parts[j].rz, parts[j].scale * sc });
					}
				}
			}
			// overlays from the bed model set (custom meshes), otherwise the generic problem visuals
			auto overlay = [&](const char* id) {
				auto oit = ms.overlays.find(id);
				if (oit == ms.overlays.end() || oit->second.empty()) return false;
				for (std::size_t k = 0; k < oit->second.size(); ++k)
					if (auto b = w.overlayBase.find(std::format("{}|{}|{}", area, id, k)); b != w.overlayBase.end()) {
						auto& part = oit->second[k];
						out.push_back({ b->second, part.x, part.y, part.z, part.rz, part.scale });
					}
				return true;
			};
			if (wet) overlay("wet");
			if (dry) overlay("dry");
			float spanX = 40.0f, spanY = 30.0f;
			for (auto& an : ms.anchors) {
				spanX = (std::max)(spanX, std::abs(an[0]) + 20.0f);
				spanY = (std::max)(spanY, std::abs(an[1]) + 30.0f);
			}
			for (auto& id : probs) {
				if (id == "weeds" && overlay("weeds")) continue;
				auto bit = w.problemBase.find(id);
				auto vit = g.problemVisuals.find(id);
				if (bit == w.problemBase.end() || vit == g.problemVisuals.end()) continue;
				for (int k = 0; k < vit->second.count; ++k) {
					auto  h = Hash(key + id, k);
					float fx2 = ((h % 1000) / 999.0f) * 2.0f - 1.0f, fy2 = (((h >> 10) % 1000) / 999.0f) * 2.0f - 1.0f;
					float az = 0.0f;
					if (!ms.anchors.empty()) az = ms.anchors[0][2];
					out.push_back({ bit->second, fx2 * spanX, fy2 * spanY, az + vit->second.z, static_cast<float>((h >> 3) % 360), vit->second.scale });
				}
			}
			return out;
		}

		void Show(RE::TESObjectREFR* ref, bool want)
		{
			if (!ref) return;
			if (want && ref->IsDisabled()) ref->Enable(false);
			else if (!want && !ref->IsDisabled()) ref->Disable();
		}

		void SyncMarkers(const Catalog& cat, const Effects& fx, const State& st, const World& w)
		{
			// 12.12. (user): cheese press, preserving pot, pickling barrel, mead keg stand in the restaurant - only stations listed in crops.json buildSites have something in the garden
			auto& bs = cat.garden.buildSites;
			auto inGarden = [&](const std::string& id) { return !id.starts_with("station_") || std::find(bs.begin(), bs.end(), id) != bs.end(); };
			for (auto& [id, ref] : w.markers) {
				if (auto at = id.find("__"); at != std::string::npos) {   // EE_GardenUpg_<a>__<b>: shared by two neighbours (fence between two pens), there as soon as one of them is built
					Show(ref, st.upgrades.contains(id.substr(0, at)) || st.upgrades.contains(id.substr(at + 2)));
					continue;
				}
				Show(ref, st.upgrades.contains(id) && inGarden(id));
			}
			{   // 12.12. (user): lanterns - posts come with the upgrade, their light only from dusk to dawn (markers EE_GardenLampLight_1/2 are the enable parents of the lights)
				auto   cal = RE::Calendar::GetSingleton();
				double h = cal ? cal->GetHour() : 12.0;
				for (int i = 1; i <= 2; ++i)
					if (auto f = EspIndex::Lookup(std::format("EE_GardenLampLight_{}", i))) Show(f->AsReference(), (h >= 18.0 || h < 7.0) && st.upgrades.contains(std::format("lanterns_{}", i)));
			}
			for (auto& [id, ref] : w.upgradeSites) Show(ref, false);   // 12.12. (user): everything but the beds is built at the architect's table, no build sites / signposts outside
			for (auto& [key, ref] : w.builtMarkers) {
				std::string area;
				int         idx;
				if (ParseKey(key, area, idx)) Show(ref, IsBuilt(cat, st, area, idx));
			}
			for (auto& [key, ref] : w.sites) {
				std::string area;
				int         idx;
				if (ParseKey(key, area, idx)) Show(ref, !IsBuilt(cat, st, area, idx) && idx < UnlockedPlots(cat, fx, area));
			}
			// signposts: visible while their site can still be built (bed under construction: still shown, the menu says how long)
			for (auto& [key, ref] : w.signs) {
				std::string name;
				bool        want = false;
				if (key.starts_with("up:")) {
					auto id = key.substr(3);
					auto u = cat.FindUpgrade(id);
					name = u ? u->name : id;
				} else {
					std::string area;
					int         idx;
					if (!ParseKey(key, area, idx)) continue;
					name = area == "orchard" ? "Orchard Plot" : area == "greenhouse" ? "Greenhouse Bed" : "Garden Bed";
				}
				Show(ref, want);
				if (want) {
					auto label = "Build site: " + name;
					if (const char* cur = ref->GetDisplayFullName(); !cur || label != cur) ref->SetDisplayName(label, true);
				}
			}
		}

		void SyncPlot(const Catalog& cat, const Effects& fx, State& st, const World& w, const std::string& area, int index, double now, bool force)
		{
			auto pit = w.plots.find(area);
			if (pit == w.plots.end() || index >= static_cast<int>(pit->second.size())) return;
			auto ref = pit->second[index];
			if (!ref) return;
			auto  key = Key(area, index);
			auto& p = st.plots[key];
			std::string vkey;
			std::vector<Spot> want;
			// plot not in a loaded cell: placing now loses the refs (they never show up) - its OnLoad syncs it later
			if (!ref->Is3DLoaded() && !ref->GetParentCell()) return;
			if (!ref->GetParentCell() || !ref->GetParentCell()->IsAttached()) return;
			if (IsBuilt(cat, st, area, index)) want = Desired(cat, fx, st, w, p, area, key, now, vkey);
			bool        present = true;
			for (auto id : p.visuals) {
				auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
				present &= r && !r->IsDeleted() && r->GetParentCell() == ref->GetParentCell();  // lost refs from an earlier unloaded sync
			}
			if (!force && vkey == p.visualKey && present && (p.visuals.size() == want.size())) return;
			p.visualKey = vkey;
			auto  pos = ref->GetPosition();
			float h = ref->GetAngleZ(), ch = std::cos(h), sh = std::sin(h);
			// 11.12. fix (user: watering made the bed visuals vanish and come back): only the refs that really differ are replaced -
			// every existing visual with the same base, place, angle and scale as a wanted one stays (e.g. watering only adds the wet
			// overlay and keeps all plants / the frame)
			struct Place
			{
				const Spot*  s;
				RE::NiPoint3 at, ang;
				bool         done{ false };
			};
			std::vector<Place> places;
			places.reserve(want.size());
			for (auto& s : want) {
				// Skyrim heading: x' = x cos + y sin, y' = -x sin + y cos (clockwise from north)
				float        wx = s.x * ch + s.y * sh, wy = -s.x * sh + s.y * ch;
				RE::NiPoint3 ang{ 0.0f, 0.0f, h + s.rz * 0.0174533f };
				if (s.hasM) (RotZ(h) * s.m).ToEulerAnglesXYZ(ang);  // the game's own matrix -> ref angles
				places.push_back({ &s, { pos.x + wx, pos.y + wy, pos.z + s.z }, ang });
			}
			std::vector<std::uint32_t> kept;
			int                        removed = 0;
			for (auto id : p.visuals) {
				auto r = force ? nullptr : RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
				bool keep = false;
				if (r && !r->IsDeleted() && !r->IsDisabled() && r->GetParentCell() == ref->GetParentCell()) {
					auto b = r->GetBaseObject();
					auto rp = r->GetPosition();
					auto ra = r->GetAngle();
					float sc = r->GetScale();
					for (auto& pl : places) {
						if (pl.done || pl.s->base != b) continue;
						if (rp.GetDistance(pl.at) > 0.6f || std::abs(sc - pl.s->scale) > 0.004f) continue;
						if (std::abs(std::remainder(ra.z - pl.ang.z, 6.2831853f)) > 0.01f || std::abs(std::remainder(ra.x - pl.ang.x, 6.2831853f)) > 0.01f ||
							std::abs(std::remainder(ra.y - pl.ang.y, 6.2831853f)) > 0.01f) continue;
						pl.done = keep = true;
						break;
					}
				}
				if (keep) kept.push_back(id);
				else {
					DeleteRef(id);
					++removed;
				}
			}
			p.visuals = std::move(kept);
			int placed = 0;
			for (auto& pl : places) {
				if (pl.done) continue;
				auto nr = ref->PlaceObjectAtMe(pl.s->base, false);
				if (!nr) continue;
				nr->SetPosition(pl.at);
				nr->SetAngle(pl.ang);
				if (std::abs(pl.s->scale - 1.0f) > 0.001f) nr->SetScale(pl.s->scale);
				p.visuals.push_back(nr->GetFormID());
				++placed;
			}
			logger::info("garden: {} visuals updated -> {} ref(s) ({} kept, {} new, {} removed) [{}]{}", key, p.visuals.size(), p.visuals.size() - placed, placed, removed, vkey,
				ref->Is3DLoaded() ? "" : " (plot not loaded)");
			if (Units(p).empty() && p.visuals.empty() && p.border.empty() && p.soilLevel == 0 && p.ownedBorders.empty()) st.plots.erase(key);
			st.Touch();
		}

		// stray visuals (e.g. from a reverted state) around a loaded plot
		void CleanAround(State& st, const World& w, RE::TESObjectREFR* ref, const std::string& key)
		{
			if (!ref || !ref->Is3DLoaded() || g_cleaned.contains(key)) return;
			g_cleaned.insert(key);
			std::set<RE::FormID> tracked;
			for (auto& [k, p] : st.plots)
				for (auto id : p.visuals) tracked.insert(id);
			std::vector<RE::TESObjectREFR*> stray;
			if (auto tes = RE::TES::GetSingleton()) {
				tes->ForEachReferenceInRange(ref, 140.0f, [&](RE::TESObjectREFR* r) {
					auto b = r ? r->GetBaseObject() : nullptr;
					if (b && w.visualBases.contains(b->GetFormID()) && r->IsDynamicForm() && !tracked.contains(r->GetFormID()) && !r->IsDeleted()) stray.push_back(r);
					return RE::BSContainer::ForEachResult::kContinue;
				});
			}
			for (auto r : stray) {
				r->Disable();
				r->SetDelete(true);
			}
			if (!stray.empty()) logger::info("garden: removed {} stray plant visual(s) near {}", stray.size(), key);
		}
	}

	static void SyncNowImpl()
	{
		Perf::Scope perf("garden.sync");
		auto  cat = Data::Get();
		auto& st = State::Get();
		// lock order everywhere: State::lock first, then g_worldLock (the actions hold the state lock and call TotalPlots)
		std::scoped_lock l(st.lock);
		std::scoped_lock wl(g_worldLock);
		if (!g_world.ready) return;
		double now = Game::GameHours();
		NoteWeather();
		AdvanceAll(*cat, st, now);
		auto fx = Rules::ComputeEffects(*cat, st);
		SyncMarkers(*cat, fx, st, g_world);
		for (auto a : kAreas) {
			auto& refs = g_world.plots[a];
			for (int i = 0; i < static_cast<int>(refs.size()); ++i) {
				if (!IsBuilt(*cat, st, a, i) && !st.plots.contains(Key(a, i))) continue;
				CleanAround(st, g_world, refs[i], Key(a, i));
				SyncPlot(*cat, fx, st, g_world, a, i, now, false);
			}
		}
		Husbandry::SyncWorld(st, *cat);
	}

	// never let an exception escape into the game's task queue (it would terminate Skyrim)
	void SyncNow()
	{
		try {
			SyncNowImpl();
		} catch (const std::exception& e) {
			logger::error("garden sync failed: {}", e.what());
		} catch (...) {
			logger::error("garden sync failed: unknown exception");
		}
	}

	void OnGameLoaded()
	{
		SafeTask("garden", [] {
			g_cleaned.clear();
			SyncNow();
		});
	}

	void QueueSync()
	{
		if (g_syncQueued.exchange(true)) return;
		SafeTask("garden", [] {
			g_syncQueued = false;
			SyncNow();
		});
	}

	// runde 4 (user): growth stages, weeds and wet/dry soil showed only after the bed was activated. While the player is in the
	// garden the visuals are synced every gardenSyncSec (20 s real time) and right after entering it. SyncPlot only replaces
	// refs whose look really changed (visual key), so an unchanged garden costs one AdvanceAll + key compare per plot.
	void PeriodicSync()
	{
		static bool   wasIn = false;
		static auto   last = std::chrono::steady_clock::now() - std::chrono::hours(1);
		bool          in = PlayerInGarden();
		auto          now = std::chrono::steady_clock::now();
		bool          enter = in && !wasIn;
		wasIn = in;
		if (!in) return;
		if (auto ui = RE::UI::GetSingleton(); ui && ui->GameIsPaused()) return;
		if (!enter && now - last < std::chrono::seconds(20)) return;
		last = now;
		QueueSync();
	}

	void SyncPlotRef(RE::TESObjectREFR* ref)
	{
		std::string area;
		int         idx;
		if (!PlotOfRef(ref, area, idx)) return;
		QueueSync();
	}

	bool PlotOfRef(RE::TESObjectREFR* ref, std::string& area, int& index)
	{
		if (!ref) return false;
		{
			std::scoped_lock l(g_worldLock);
			for (auto& [k, r] : g_world.sites)
				if (r == ref) return ParseKey(k, area, index);
			for (auto& [k, r] : g_world.signs)   // 11.12.: a signpost of a bed / field site = that site
				if (r == ref && !k.starts_with("up:")) return ParseKey(k, area, index);
			for (auto& [a, refs] : g_world.plots)
				for (int i = 0; i < static_cast<int>(refs.size()); ++i)
					if (refs[i] == ref) {
						area = a;
						index = i;
						return true;
					}
		}
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto id = ref->GetFormID();
		for (auto& [k, p] : st.plots)
			if (std::find(p.visuals.begin(), p.visuals.end(), id) != p.visuals.end()) return ParseKey(k, area, index);
		return false;
	}
}
