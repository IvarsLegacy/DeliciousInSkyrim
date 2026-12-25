#include "kitchen.h"
#include <functional>
#include "water.h"
#include "espindex.h"
#include "skills.h"
#include "util.h"
#include "staff.h"
#include "spoil.h"

// Delicious in Skyrim - kitchen & cellar, see kitchen.h. Balancing values are the concept's test values.
namespace DIS::Kitchen
{
	double g_shardsUntil = -1.0;   // 14.12.2026 shards at the sink (not saved: a game hour)

	namespace
	{
		struct KState
		{
			std::map<std::string, int> clean;   // "shape|mat|dur" -> count (grouped stock, concept 9: no list of single plates)
			std::vector<Plate>         dirty;   // cleared, waiting for the sink (stack next to it)
			std::vector<Plate>         load;    // in the sink right now
			double                     washDone{ -1.0 };
			std::vector<Plate>         barLoad; // 14.12.2026: cups in the bar sink
			std::vector<Plate>         carry;   // 14.12.2026: cleared by hand, in the player's hands (plates + cups)
			double                     barDone{ -1.0 };
			std::vector<Plate>         ready;     // 14.12.2026 (user: 'Teller rein, Teller raus'): washed, still in the sink until taken out
			std::vector<Plate>         barReady;  // the same for the bar sink
			std::map<std::string, int> setSize; // "shape|mat" -> highest number owned (replacement target)
			int                        lastIceDay{ -1 };
			bool                       iceShort{ false };
			bool                       started{ false };
			std::vector<std::string>   msgs;
		};
		struct Warm
		{
			std::string dish;
			int         star{ 1 };
			double      until{ 0.0 };
			bool        onTable{ false };
		};
		struct WState
		{
			std::vector<Warm>                        warm;
			bool                                     fire{ false };
			double                                   fuelUntil{ -1.0 };
			std::vector<std::pair<std::string, int>> reheat;      // portions in the pot
			double                                   reheatDone{ -1.0 };
		};
		struct Place
		{
			bool        hasPlate{ false };
			Plate       plate;
			std::string dish;
			bool        filled{ false };
			int         star{ 0 };
			bool        cold{ false };
		};
		KState             g_k;
		WState             g_w;
		std::vector<Place> g_p;   // plating table places (size grows with the upgrade)
		struct TableProp
		{
			RE::FormID  table{ 0 };
			int         spot{ 0 };
			std::string key;
			RE::FormID  vessel{ 0 }, food{ 0 };
		};
		std::vector<TableProp>  g_tp;
		std::vector<RE::FormID> g_tpStale;   // refs of the last session (co-save) - removed at the next sync, then placed anew

		constexpr double kPassHours = 0.5;    // test value: a fresh hot plate on the pass stays warm half a game hour
		constexpr double kCoolHours = 0.25;   // fire out: the table plates cool within a quarter hour
		constexpr double kWoodHours = 1.0;    // one log keeps the fire going one game hour

		// test values (concept 9/10): new plate durability by stone, 8 washes per condition star
		const std::map<std::string, int> kMatDur{ { "clay", 12 }, { "fieldstone", 16 }, { "sandstone", 24 }, { "slate", 24 }, { "granite", 32 },
			{ "marble", 40 }, { "moonstone", 40 },
			// 14.12.2026 cups: wood = free start/emergency set, metals from the smelter's ingots (1 ingot = 3 cups); metal cups get dented
			{ "wood", 12 }, { "copper", 24 }, { "azurite", 32 }, { "moonsilver", 32 }, { "verdit", 40 }, { "fairy_bronze", 40 }, { "starsteel", 40 },
			{ "sungold", 40 } };
		const std::set<std::string> kMetals{ "copper", "azurite", "moonsilver", "verdit", "fairy_bronze", "starsteel", "sungold" };

		std::string Key(const Plate& p) { return std::format("{}|{}|{}", p.shape, p.mat, p.dur); }
		std::string SetKey(const Plate& p) { return p.shape + "|" + p.mat; }
		Plate FromKey(const std::string& k)
		{
			Plate p;
			auto a = k.find('|'), b = k.rfind('|');
			if (a == std::string::npos || b == a) return p;
			p.shape = k.substr(0, a);
			p.mat = k.substr(a + 1, b - a - 1);
			p.dur = std::atoi(k.c_str() + b + 1);
			return p;
		}
		void AddClean(const Plate& p, int n = 1)
		{
			g_k.clean[Key(p)] += n;
			int owned = 0;
			for (auto& [k, c] : g_k.clean)
				if (k.starts_with(SetKey(p) + "|")) owned += c;
			auto& s = g_k.setSize[SetKey(p)];
			s = (std::max)(s, owned);
		}
		int Owned(const std::string& setKey)  // clean + dirty + in the sink (plates out on tables are not counted: they come back)
		{
			int n = 0;
			for (auto& [k, c] : g_k.clean)
				if (k.starts_with(setKey + "|")) n += c;
			for (auto& p : g_k.dirty) n += SetKey(p) == setKey;
			for (auto& p : g_k.load) n += SetKey(p) == setKey;
			for (auto& p : g_k.barLoad) n += SetKey(p) == setKey;
			for (auto& p : g_k.ready) n += SetKey(p) == setKey;
			for (auto& p : g_k.barReady) n += SetKey(p) == setKey;
			return n;
		}
		void EnsureStart()
		{
			if (g_k.started) return;
			g_k.started = true;
			AddClean({ "flat", "clay", kMatDur.at("clay") }, 8);   // starting set: 8 flat + 4 deep clay plates (2 stars)
			AddClean({ "deep", "clay", kMatDur.at("clay") }, 4);
		}
		void EnsureCups()   // 14.12.2026: also for saves from before the cups
		{
			for (auto& [k, n] : g_k.setSize)
				if (k.starts_with("cup|")) return;
			AddClean({ "cup", "wood", kMatDur.at("wood") }, 8);
		}
		double BreakChance()
		{
			double b = Skills::Rank("careful_crockery") > 0 ? Skills::Val("careful_crockery", "breakChance", 0.5) : 0.7;
			return b * (1.0 - (std::min)(0.75, Staff::BreakReduce()));   // 15.12.2026 server with steady hands
		}
		// end of a wash: wear first, then exactly one break roll for every plate now at 0 stars (concept 9)
		void FinishLoad(std::vector<Plate>& load, std::vector<Plate>* into = nullptr)
		{
			int ok = 0, broke = 0, worn = 0;
			int dented = 0;
			for (auto& p : load) {
				int before = StarsOf(p.dur);
				p.dur = (std::max)(0, p.dur - 1);
				int now = StarsOf(p.dur);
				if (now < before) ++worn;
				if (now == 0 && Rng::Chance(BreakChance())) {
					if (p.shape == "cup") ++dented;   // a cup does not shatter: worn wood splits, worn metal is dented beyond use
					else ++broke;
					continue;
				}
				if (into) into->push_back(p);
				else g_k.clean[Key(p)] += 1;
				++ok;
			}
			load.clear();
			std::string m = std::format("Washing done: {} clean vessel{}", ok, ok == 1 ? "" : "s");
			if (into) m += " - take them out";
			if (worn) m += std::format(", {} lost a condition star", worn);
			if (broke) m += std::format(", {} worn-out plate{} broke", broke, broke == 1 ? "" : "s");
			if (dented) m += std::format(", {} worn-out cup{} had to be thrown away", dented, dented == 1 ? "" : "s");
			g_k.msgs.push_back(m + ".");
			if (broke) {
				g_k.msgs.push_back("@sound:break");   // 14.12.2026: clink of breaking crockery (played by the restaurant)
				g_shardsUntil = Game::GameHours() + 1.0;   // shards lie at the foot of the sink for a game hour
			}
		}
		std::string SourceOf(const std::string& mat) { return (kMetals.contains(mat) ? "ingot_" : "block_") + mat; }
		int BlockOf(const State& st, const std::string& mat) { return State::Total(st.stock, SourceOf(mat)); }
		bool IsCupMat(const std::string& mat) { return mat == "wood" || kMetals.contains(mat); }
	}

	int StarsOf(int dur) { return std::clamp((dur + kDurPerStar - 1) / kDurPerStar, 0, kStars); }

	std::string MatName(const std::string& mat)
	{
		if (mat.empty()) return {};
		std::string n = mat;
		n[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(n[0])));
		return n;
	}

	std::string ShapeFor(const Dish& d)
	{
		if (d.courseType == "drink" || d.category == "drinks") return "cup";
		if (d.category == "soups_stews" || d.station == "icebarrel") return "deep";  // soup, stew, ice cream: deep plate (concept 5)
		return "flat";
	}

	bool IsMetal(const std::string& mat) { return kMetals.contains(mat); }

	bool TakePlates(const Catalog& cat, const std::vector<std::string>& dishes, std::vector<Plate>& out, std::string& why)
	{
		EnsureStart();
		EnsureCups();
		out.clear();
		for (auto& id : dishes) {
			auto d = cat.FindDish(id);
			auto shape = d ? ShapeFor(*d) : std::string("flat");
			if (shape.empty()) continue;
			// best condition first (the same set is used evenly as it wears)
			std::string best;
			int bestDur = -1;
			for (auto& [k, c] : g_k.clean) {
				if (c <= 0) continue;
				auto p = FromKey(k);
				if (p.shape == shape && p.dur > bestDur) bestDur = p.dur, best = k;
			}
			if (best.empty()) {
				ReturnClean(out);
				why = shape == "cup" ? std::string("No clean cup left - wash the cups.") : std::format("No clean {} plate left - wash the dishes at the sink.", shape);
				return false;
			}
			if (--g_k.clean[best] <= 0) g_k.clean.erase(best);
			out.push_back(FromKey(best));
		}
		return true;
	}

	void ReturnClean(std::vector<Plate>& plates)
	{
		for (auto& p : plates) g_k.clean[Key(p)] += 1;
		plates.clear();
	}

	void ToDirty(std::vector<Plate>& plates)
	{
		for (auto& p : plates) g_k.dirty.push_back(p);
		plates.clear();
	}

	bool CarryDirty(std::vector<Plate>& plates, std::string& why)
	{
		// one plate and one cup in your hands at most (user 14.12.2026)
		bool plate = std::ranges::any_of(plates, [](const Plate& p) { return p.shape != "cup"; });
		bool cup = std::ranges::any_of(plates, [](const Plate& p) { return p.shape == "cup"; });
		if ((plate && CarriedPlates() > 0) || (cup && CarriedCups() > 0)) {
			why = plate && CarriedPlates() > 0 ? "You already carry a used plate - take it to the sink first." : "You already carry a used cup - take it to the bar sink first.";
			return false;
		}
		for (auto& p : plates) g_k.carry.push_back(p);
		plates.clear();
		return true;
	}
	int CarriedCups() { return static_cast<int>(std::ranges::count_if(g_k.carry, [](const Plate& p) { return p.shape == "cup"; })); }
	int CarriedPlates() { return static_cast<int>(g_k.carry.size()) - CarriedCups(); }

	std::string PutAtSink(bool cupsToo)
	{
		int n = 0, c = 0;
		std::erase_if(g_k.carry, [&](const Plate& p) {
			bool cup = p.shape == "cup";
			if (cup && !cupsToo) return false;
			g_k.dirty.push_back(p);
			(cup ? c : n) += 1;
			return true;
		});
		if (!n && !c) return {};
		std::string what = n ? std::format("{} plate{}", n, n == 1 ? "" : "s") : std::string{};
		if (c) what += std::format("{}{} cup{}", what.empty() ? "" : " and ", c, c == 1 ? "" : "s");
		return std::format("You put {} by the sink.{}", what, CarriedCups() ? " The cups go to the bar sink." : "");
	}

	std::string PutAtBarSink()
	{
		int c = 0;
		std::erase_if(g_k.carry, [&](const Plate& p) {
			if (p.shape != "cup") return false;
			g_k.dirty.push_back(p);
			++c;
			return true;
		});
		if (!c) return {};
		return std::format("You put {} cup{} by the bar sink.{}", c, c == 1 ? "" : "s", CarriedPlates() ? " The plates go to the sink." : "");
	}

	void UpdateCellar(const std::map<std::string, int>& fill, int caskSlots, int casksUsed)
	{
		static std::map<RE::FormID, std::pair<std::string, int>> bases;   // base -> store key / rack number
		if (bases.empty()) {
			for (auto [ed, key] : std::initializer_list<std::pair<const char*, const char*>>{ { "EE_CellarPantry01", "pantry" }, { "EE_CellarIce01", "ice" },
					 { "EE_CellarCold01", "cold" }, { "EE_CellarDishes01", "dishes" }, { "EE_CellarCrockery01", "crockery" } })
				if (auto f = EspIndex::Lookup(ed)) bases[f->GetFormID()] = { key, 0 };
			for (int k = 1; k <= 4; ++k)
				if (auto f = EspIndex::Lookup(std::format("EE_CellarCasks{:02}", k))) bases[f->GetFormID()] = { "", k };
			if (bases.empty()) bases[0xFFFFFFFF] = { "", 0 };
		}
		auto pl = RE::PlayerCharacter::GetSingleton();
		auto cell = pl ? pl->GetParentCell() : nullptr;
		if (!cell) return;
		auto vis = [](RE::NiAVObject* root, const std::string& name, bool on) {
			if (auto n = root->GetObjectByName(name)) {
				if (on) n->GetFlags().reset(RE::NiAVObject::Flag::kHidden);
				else n->GetFlags().set(RE::NiAVObject::Flag::kHidden);
			}
		};
		cell->ForEachReference([&](RE::TESObjectREFR* rp) {
			if (!rp) return RE::BSContainer::ForEachResult::kContinue;
			auto& r = *rp;
			auto b = r.GetBaseObject();
			auto it = b ? bases.find(b->GetFormID()) : bases.end();
			if (it == bases.end()) return RE::BSContainer::ForEachResult::kContinue;
			auto root = r.Get3D();
			if (!root) return RE::BSContainer::ForEachResult::kContinue;
			if (it->second.second == 0) {   // store: stage n shows from (n-1)*25+1 %
				auto f = fill.find(it->second.first);
				int pct = f != fill.end() ? f->second : 0;
				for (int n = 1; n <= 4; ++n)
					for (const char* suf : { "", "b", "c", "d", "e", "f", "g" }) vis(root, std::format("Fill{}{}", n, suf), pct > (n - 1) * 25);
			} else {
				for (int i = 1; i <= 6; ++i) {
					int n = (it->second.second - 1) * 6 + i;
					vis(root, std::format("Cask{:02}", n), n <= caskSlots);
					vis(root, std::format("Cask{:02}b", n), n <= caskSlots);
					vis(root, std::format("Busy{:02}", n), n <= casksUsed && n <= caskSlots);
				}
			}
			return RE::BSContainer::ForEachResult::kContinue;
		});
	}

	bool IsCupBase(RE::TESBoundObject* base)
	{
		static std::set<RE::FormID> ids;
		if (ids.empty()) {
			for (auto m : { "Wood", "Iron", "Copper", "Azurite", "Verdit", "Sungold", "Moonsilver", "FairyBronze", "Starsteel" })
				if (auto f = EspIndex::Lookup(std::string("EE_Cup01_") + m)) ids.insert(f->GetFormID());
			if (ids.empty()) ids.insert(0xFFFFFFFF);
		}
		return base && ids.contains(base->GetFormID());
	}

	bool IsVesselBase(RE::TESBoundObject* base)
	{
		static std::set<RE::FormID> ids;
		if (ids.empty()) {
			for (auto s : { "Fieldstone", "Sandstone", "Granite", "Marble", "Slate", "Moonstone" })
				for (auto pre : { "EE_Plate01_", "EE_Plate02_" })
					if (auto f = EspIndex::Lookup(std::string(pre) + s)) ids.insert(f->GetFormID());
			for (auto m : { "Wood", "Iron", "Copper", "Azurite", "Verdit", "Sungold", "Moonsilver", "FairyBronze", "Starsteel" })
				if (auto f = EspIndex::Lookup(std::string("EE_Cup01_") + m)) ids.insert(f->GetFormID());
			if (ids.empty()) ids.insert(0xFFFFFFFF);   // plugin without the statics: nothing counts as vessel
		}
		return base && ids.contains(base->GetFormID());
	}

	int CleanCount(const std::string& shape)
	{
		EnsureStart();
		int n = 0;
		for (auto& [k, c] : g_k.clean)
			if (shape.empty() || k.starts_with(shape + "|")) n += c;
		return n;
	}

	int DirtyCount() { return static_cast<int>(g_k.dirty.size()); }

	int SinkSlots(const Effects& fx)
	{
		auto it = fx.numbers.find("sinkSlots");
		return (std::max)(4, it != fx.numbers.end() ? static_cast<int>(it->second) : 4);
	}

	bool Washing() { return g_k.washDone >= 0.0; }

	int BarSinkSlots(const Effects& fx)
	{
		// 14.12.2026 (user): the bar sink is there from the start like the kitchen sink (6 cups); the upgrade makes it bigger
		auto it = fx.numbers.find("barSinkSlots");
		return (std::max)(6, it != fx.numbers.end() ? static_cast<int>(it->second) : 6);
	}

	namespace
	{
		// moves up to n dirty vessels into `into`; cupsOnly / noCups pick the kind
		int Pick(std::vector<Plate>& into, int n, bool cupsOnly, bool noCups)
		{
			into.clear();
			for (auto it = g_k.dirty.begin(); it != g_k.dirty.end() && static_cast<int>(into.size()) < n;) {
				bool cup = it->shape == "cup";
				if ((cupsOnly && !cup) || (noCups && cup)) {
					++it;
					continue;
				}
				into.push_back(*it);
				it = g_k.dirty.erase(it);
			}
			return static_cast<int>(into.size());
		}
	}

	namespace
	{
		std::string TakeOut(std::vector<Plate>& v, const char* where)
		{
			if (v.empty()) return {};
			int n = static_cast<int>(v.size()), c = static_cast<int>(std::ranges::count_if(v, [](auto& p) { return p.shape == "cup"; }));
			for (auto& p : v) g_k.clean[Key(p)] += 1;
			v.clear();
			std::string what = n - c ? std::format("{} clean plate{}", n - c, n - c == 1 ? "" : "s") : std::string{};
			if (c) what += std::format("{}{} clean cup{}", what.empty() ? "" : " and ", c, c == 1 ? "" : "s");
			return std::format("You take {} out of the {}.", what, where);
		}
	}
	std::string TakeOutSink() { return TakeOut(g_k.ready, "sink"); }
	std::string TakeOutBarSink() { return TakeOut(g_k.barReady, "bar sink"); }
	bool        BarWashing() { return g_k.barDone >= 0.0; }
	bool        SinkReady() { return !g_k.ready.empty(); }

	std::string StartBarWash(const Effects& fx, double now)
	{
		int slots = BarSinkSlots(fx);
		if (slots <= 0) return "You have no bar sink yet (kitchen upgrade).";
		if (g_k.barDone >= 0.0) return std::format("The bar sink is busy ({} cups).", g_k.barLoad.size());
		int n = Pick(g_k.barLoad, slots, true, false);
		if (!n) return "No cups to wash.";
		double minutes = 0.5 + 0.25 * n;   // a cup is rinsed faster than a plate
		g_k.barDone = now + minutes / 60.0;
		return std::format("Rinsing {} cup{} at the bar sink ({:.0f} game minutes).", n, n == 1 ? "" : "s", std::ceil(minutes));
	}

	std::string StartWash(const Effects& fx, double now)
	{
		if (Washing()) return std::format("The sink is busy ({} vessels).", g_k.load.size());
		if (g_k.dirty.empty()) return "Nothing to wash.";
		bool bar = BarSinkSlots(fx) > 0;   // with a bar sink the cups go there
		int  n = Pick(g_k.load, SinkSlots(fx), false, bar);
		if (!n) return bar ? StartBarWash(fx, now) : "Nothing to wash.";
		double minutes = 1.0 + 0.5 * n;  // concept 9: 1 game minute preparation + 30 game seconds per vessel
		g_k.washDone = now + minutes / 60.0;
		return std::format("Washing {} vessel{} ({:.0f} game minutes).", n, n == 1 ? "" : "s", std::ceil(minutes));
	}

	void InstantWash(const Catalog&, State&)
	{
		for (auto& p : g_k.ready) g_k.clean[Key(p)] += 1;
		for (auto& p : g_k.barReady) g_k.clean[Key(p)] += 1;
		g_k.ready.clear(), g_k.barReady.clear();
		if (Washing()) FinishLoad(g_k.load), g_k.washDone = -1.0;
		if (g_k.barDone >= 0.0) FinishLoad(g_k.barLoad), g_k.barDone = -1.0;
		if (g_k.dirty.empty()) return;
		auto all = std::move(g_k.dirty);
		g_k.dirty.clear();
		FinishLoad(all);
	}

	// ---- cold shelves
	bool IsCold(const Dish& d) { return d.station == "icebarrel"; }

	int ColdCapacity(const Effects& fx)
	{
		auto it = fx.numbers.find("coldShelves");
		return it != fx.numbers.end() ? static_cast<int>(it->second) : 0;
	}

	int ColdUsed(const Catalog& cat, const State& st)
	{
		int n = 0;
		for (auto& [id, row] : st.dishes)
			if (auto d = cat.FindDish(id); d && IsCold(*d))
				for (auto v : row) n += v;
		for (auto& a : st.aging)
			if (auto d = a.isDish ? cat.FindDish(a.outputId) : nullptr; d && IsCold(*d)) n += a.qty;
		return n;
	}

	std::string ColdBlock(const Catalog& cat, const State& st, const Effects& fx, const Dish& d, int portions)
	{
		if (!IsCold(d)) return {};
		int cap = ColdCapacity(fx);
		if (cap <= 0) return "Needs the ice cellar to keep it cold.";
		if (g_k.iceShort && State::Total(st.stock, "ice_block") <= 0) return "The ice cellar has no ice left - bring ice from the ice dungeons first.";
		int free = cap - ColdUsed(cat, st);
		if (portions > free) return std::format("The cold shelves of the ice cellar hold only {} more portion{}.", (std::max)(0, free), free == 1 ? "" : "s");
		return {};
	}

	// ---- warm / cold
	namespace
	{
		int    WarmPlaces(const Effects& fx) { auto it = fx.numbers.find("warmPlaces"); return it != fx.numbers.end() ? static_cast<int>(it->second) : 0; }
		double WarmHours(const Effects& fx) { auto it = fx.numbers.find("warmHours"); return it != fx.numbers.end() ? it->second : 2.0; }
		int    OnTable()
		{
			int n = 0;
			for (auto& w : g_w.warm) n += w.onTable;
			return n;
		}
		int WarmOf(const std::string& dish, int star)
		{
			int n = 0;
			for (auto& w : g_w.warm) n += w.dish == dish && w.star == star;
			return n;
		}
		// fill free table places with plates still warm on the pass (only while the fire burns)
		void PlaceOnTable(const Effects& fx, double now)
		{
			if (!g_w.fire) return;
			int free = WarmPlaces(fx) - OnTable();
			for (auto& w : g_w.warm) {
				if (free <= 0) break;
				if (w.onTable || w.until <= now) continue;
				w.onTable = true;
				w.until = now + WarmHours(fx);
				--free;
			}
		}
		bool TakeWood(State& st, const Catalog& cat)
		{
			for (int s = 1; s <= kStars; ++s)
				for (auto& [id, row] : st.stock)
					if (row[s - 1] > 0 && Rules::StoreOf(cat, id) == Store::kWood && State::Remove(st.stock, id, s, 1)) {
						State::Prune(st.stock);
						st.Touch();
						return true;
					}
			return false;
		}
	}

	bool IsHot(const Dish& d)
	{
		if (d.station != "hearth" && d.station != "grill" && d.station != "oven" && d.station != "smoker") return false;
		return d.category == "meat" || d.category == "fish_seafood" || d.category == "soups_stews" || d.category == "vegetarian_sides";
	}

	void AddWarm(const Catalog& cat, const Effects& fx, const std::string& dish, int star, int qty, double now)
	{
		auto d = cat.FindDish(dish);
		if (!d || !IsHot(*d)) return;
		for (int i = 0; i < qty; ++i) g_w.warm.push_back({ dish, star, now + kPassHours, false });
		PlaceOnTable(fx, now);
	}

	bool TakeWarm(const std::string& dish, int star)
	{
		// the plate that would cool first goes out first
		auto best = g_w.warm.end();
		for (auto it = g_w.warm.begin(); it != g_w.warm.end(); ++it)
			if (it->dish == dish && it->star == star && (best == g_w.warm.end() || it->until < best->until)) best = it;
		if (best == g_w.warm.end()) return false;
		g_w.warm.erase(best);
		return true;
	}

	int WarmPortions(const std::string& dish)
	{
		int n = 0;
		for (auto& w : g_w.warm) n += w.dish == dish;
		return n;
	}

	void ReturnWarm(const std::string& dish, int star, double now) { g_w.warm.push_back({ dish, star, now + kCoolHours, false }); }

	int ColdCount(const Catalog& cat, const State& st)
	{
		int n = 0;
		for (auto& [id, row] : st.dishes) {
			auto d = cat.FindDish(id);
			if (!d || !IsHot(*d)) continue;
			for (int s = 1; s <= kStars; ++s) n += (std::max)(0, row[s - 1] - WarmOf(id, s));
		}
		for (auto& [id, s] : g_w.reheat) --n;
		return (std::max)(0, n);
	}

	std::string ToggleFire(const Catalog& cat, State& st, const Effects& fx, double now)
	{
		if (WarmPlaces(fx) <= 0) return "You have no warming table yet (kitchen upgrade).";
		if (g_w.fire) {
			g_w.fire = false;
			for (auto& w : g_w.warm)
				if (w.onTable) w.until = (std::min)(w.until, now + kCoolHours), w.onTable = false;
			return "Warming table fire put out - the plates on it will cool down.";
		}
		if (now >= g_w.fuelUntil) {
			if (!TakeWood(st, cat)) return "No firewood in the wood shed for the warming table.";
			g_w.fuelUntil = now + kWoodHours;
		}
		g_w.fire = true;
		PlaceOnTable(fx, now);
		return std::format("Warming table lit ({} places, keeps food warm {:.0f} h, 1 log per hour).", WarmPlaces(fx), WarmHours(fx));
	}

	std::string StartReheat(const Catalog& cat, const State& st, const Effects& fx, double now)
	{
		if (g_w.reheatDone >= 0.0) return std::format("The pot is busy reheating {} portion{}.", g_w.reheat.size(), g_w.reheat.size() == 1 ? "" : "s");
		auto it = fx.numbers.find("potPortions");
		int  cap = it != fx.numbers.end() ? static_cast<int>(it->second) : 10;   // concept 10: one pot, up to 10 side portions
		std::vector<std::pair<std::string, int>> load;
		for (auto& [id, row] : st.dishes) {
			auto d = cat.FindDish(id);
			if (!d || !IsHot(*d)) continue;
			for (int s = kStars; s >= 1 && static_cast<int>(load.size()) < cap; --s)
				for (int c = (std::max)(0, row[s - 1] - WarmOf(id, s)); c > 0 && static_cast<int>(load.size()) < cap; --c) load.emplace_back(id, s);
		}
		if (load.empty()) return "Nothing cold to reheat.";
		double minutes = 2.0 + 0.25 * static_cast<double>(load.size());   // concept 7: reheating mash takes 2-3 game minutes
		g_w.reheat = std::move(load);
		g_w.reheatDone = now + minutes / 60.0;
		return std::format("Reheating {} portion{} in the pot ({:.0f} game minutes, the stars stay).", g_w.reheat.size(), g_w.reheat.size() == 1 ? "" : "s", std::ceil(minutes));
	}

	std::string TempText(const Catalog& cat, const State& st, const std::string& dish)
	{
		auto d = cat.FindDish(dish);
		if (!d || !IsHot(*d)) return {};
		double now = Game::GameHours();
		int warm = 0, cooling = 0, total = State::Total(st.dishes, dish);
		for (auto& w : g_w.warm)
			if (w.dish == dish) (w.until - now < 0.15 ? cooling : warm) += 1;
		int cold = (std::max)(0, total - warm - cooling);
		std::string out;
		auto add = [&](int n, const char* what) { if (n) out += (out.empty() ? "" : " \xC2\xB7 ") + std::format("{} {}", n, what); };
		add(warm, "warm");
		add(cooling, "cooling");
		add(cold, "cold");
		return out;
	}

	// ---- plating table
	int PlatingPlaces(const Effects& fx)
	{
		auto it = fx.numbers.find("platingPlaces");
		return std::clamp(it != fx.numbers.end() ? static_cast<int>(it->second) : 2, 1, 12);   // concept 10: 2 to test
	}

	namespace
	{
		Place* PlaceAt(const Effects& fx, int idx)
		{
			if (static_cast<int>(g_p.size()) < PlatingPlaces(fx)) g_p.resize(PlatingPlaces(fx));
			return idx >= 0 && idx < PlatingPlaces(fx) ? &g_p[idx] : nullptr;
		}
		// one ready portion per place that waits for it (warm first, then cold; best stars first)
		void FillPlaces(const Catalog& cat, State& st)
		{
			for (auto& p : g_p) {
				if (!p.hasPlate || p.dish.empty() || p.filled) continue;
				auto it = st.dishes.find(p.dish);
				if (it == st.dishes.end()) continue;
				int pick = 0;
				for (int s = kStars; s >= 1 && !pick; --s)
					if (it->second[s - 1] > 0 && WarmOf(p.dish, s) > 0) pick = s;
				for (int s = kStars; s >= 1 && !pick; --s)
					if (it->second[s - 1] > 0) pick = s;
				if (!pick || !State::Remove(st.dishes, p.dish, pick, 1)) continue;
				auto d = cat.FindDish(p.dish);
				p.cold = d && IsHot(*d) && !TakeWarm(p.dish, pick);
				p.star = pick;
				p.filled = true;
				State::Prune(st.dishes);
				st.Touch();
				g_k.msgs.push_back(std::format("Plated: {} {} - ready to serve.", d ? d->name : p.dish, std::string(pick, '*')));
			}
		}
	}

	std::string WhereMade(const Catalog& cat, const Dish& d)
	{
		if (d.cask) return "in the " + cat.StationName(d.station) + " (it fills a drink cask) or from the supplier";
		return "at the " + cat.StationName(d.station);
	}

	std::string PlaceSetPlate(const Effects& fx, int idx, const std::string& shape, const std::string& mat, int stars)
	{
		if (shape == "cup") return "Cups are not plated. Make drinks at their station (tea: Pot Stove, juice: Hand Mill, water: Prep Table) - they are poured when you serve the order.";
		EnsureStart();
		auto p = PlaceAt(fx, idx);
		if (!p) return "No such place on the plating table.";
		if (p->hasPlate) return "There is already a plate on this place.";
		std::string best;
		int bestDur = -1;
		for (auto& [k, c] : g_k.clean) {
			auto pl = FromKey(k);
			if (c <= 0 || pl.shape != shape || pl.mat != mat || StarsOf(pl.dur) != stars) continue;
			if (pl.dur > bestDur) bestDur = pl.dur, best = k;
		}
		if (best.empty()) return "No clean plate of that kind - wash the dishes first.";
		if (--g_k.clean[best] <= 0) g_k.clean.erase(best);
		*p = Place{};
		p->hasPlate = true;
		p->plate = FromKey(best);
		return std::format("{} {} plate put on place {}. Now choose the dish.", MatName(p->plate.mat), shape, idx + 1);
	}

	std::string PlaceSetDish(const Catalog& cat, int idx, const std::string& dish)
	{
		if (idx < 0 || idx >= static_cast<int>(g_p.size()) || !g_p[idx].hasPlate) return "Put a plate on the place first.";
		auto& p = g_p[idx];
		if (p.filled) return "This plate is already served up.";
		auto d = cat.FindDish(dish);
		if (!d) return "Unknown dish.";
		auto need = ShapeFor(*d);
		if (need.empty() || need == "cup") return std::format("Drinks are not plated. Make {} {} - it is poured into a cup when you pick up the order at the serving pass.", d->name, WhereMade(cat, *d));
		if (need != p.plate.shape) return std::format("{} needs a {} plate.", d->name, need);
		p.dish = dish;
		return std::format("Place {}: {} - make it at the stations, then activate the plating table to plate it.", idx + 1, d->name);
	}

	std::string PlaceClear(const Catalog& cat, State& st, int idx, double now)
	{
		if (idx < 0 || idx >= static_cast<int>(g_p.size()) || !g_p[idx].hasPlate) return "This place is empty.";
		auto& p = g_p[idx];
		if (p.filled) {   // the food goes back to the pass (no new roll), the plate counts as used
			State::Add(st.dishes, p.dish, p.star, 1);
			if (!p.cold) ReturnWarm(p.dish, p.star, now);
			g_k.dirty.push_back(p.plate);
			st.Touch();
		} else g_k.clean[Key(p.plate)] += 1;   // an empty plate goes back clean
		p = Place{};
		(void)cat;
		return std::format("Place {} cleared.", idx + 1);
	}

	std::vector<std::string> PlannedDishes()
	{
		std::vector<std::string> v;
		for (auto& p : g_p)
			if (p.hasPlate && !p.filled && !p.dish.empty()) v.push_back(p.dish);
		return v;
	}

	// 15.12.2026 user: "an den Anrichtetisch und sagt: Essen fertig, zack" - activating the plating table puts every finished
	// portion on its waiting plate (before, the plates filled by themselves; servers still do that)
	std::string PlateReady(const Catalog& cat, State& st)
	{
		auto before = g_k.msgs.size();
		FillPlaces(cat, st);
		int n = static_cast<int>(g_k.msgs.size() - before);
		g_k.msgs.resize(before);
		if (!n) return {};
		std::string names;
		for (auto& p : g_p)
			if (p.filled) {
				auto d = cat.FindDish(p.dish);
				names += (names.empty() ? "" : ", ") + (d ? d->name : p.dish);
			}
		return std::format("Dish{} ready on the plating table: {}.", n == 1 ? "" : "es", names);
	}

	int PlatedCount(const std::string& dish)
	{
		int n = 0;
		for (auto& p : g_p) n += p.hasPlate && p.filled && p.dish == dish;
		return n;
	}

	bool TakePlated(const std::string& dish, int& star, bool& cold, Plate& plate)
	{
		for (auto& p : g_p)
			if (p.hasPlate && p.filled && p.dish == dish) {
				star = p.star;
				cold = p.cold;
				plate = p.plate;
				p = Place{};
				return true;
			}
		return false;
	}

	json PlacesJson(const Catalog& cat, const State& st, const Effects& fx)
	{
		EnsureStart();
		if (static_cast<int>(g_p.size()) < PlatingPlaces(fx)) g_p.resize(PlatingPlaces(fx));
		json places = json::array();
		for (int i = 0; i < PlatingPlaces(fx); ++i) {
			auto& p = g_p[i];
			auto  d = p.dish.empty() ? nullptr : cat.FindDish(p.dish);
			places.push_back({ { "index", i }, { "plate", p.hasPlate }, { "shape", p.plate.shape }, { "mat", p.plate.mat }, { "matName", MatName(p.plate.mat) },
				{ "plateStars", p.hasPlate ? StarsOf(p.plate.dur) : 0 }, { "dish", p.dish }, { "dishName", d ? d->name : std::string{} }, { "ready", p.filled },
				{ "star", p.star }, { "cold", p.cold }, { "inStock", p.dish.empty() ? 0 : State::Total(st.dishes, p.dish) } });
		}
		// clean plate groups to choose from, and the dishes that can be plated (finished or on the card)
		std::map<std::tuple<std::string, std::string, int>, int> groups;
		for (auto& [k, c] : g_k.clean) {
			auto pl = FromKey(k);
			groups[{ pl.shape, pl.mat, StarsOf(pl.dur) }] += c;
		}
		json plates = json::array();
		for (auto& [g, n] : groups)
			plates.push_back({ { "shape", std::get<0>(g) }, { "mat", std::get<1>(g) }, { "matName", MatName(std::get<1>(g)) }, { "stars", std::get<2>(g) }, { "count", n } });
		json dishes = json::array();
		for (auto& [id, row] : st.dishes) {
			auto d = cat.FindDish(id);
			int  n = 0;
			for (auto v : row) n += v;
			if (d && n > 0 && !ShapeFor(*d).empty() && ShapeFor(*d) != "cup") dishes.push_back({ { "id", id }, { "name", d->name }, { "shape", ShapeFor(*d) }, { "count", n } });
		}
		return { { "places", places }, { "plates", plates }, { "dishes", dishes } };
	}

	// ---- time
	void Tick(const Catalog& cat, State& st, const Effects& fx, double now, bool staff, bool service)
	{
		EnsureStart();
		{   // 15.12.2026 spoilage (spoil.cpp): a few times per game hour is plenty
			static double lastSpoil = -1.0;
			if (lastSpoil < 0.0 || now - lastSpoil >= 0.05 || now < lastSpoil) {
				lastSpoil = now;
				bool ice = ColdCapacity(fx) > 0 && State::Total(st.stock, "ice_block") > 0;
				for (auto& m : Spoil::Tick(cat, st, fx, now, ice)) g_k.msgs.push_back(m);
			}
		}
		if (static_cast<int>(g_p.size()) < PlatingPlaces(fx)) g_p.resize(PlatingPlaces(fx));
		if (staff) FillPlaces(cat, st);   // 15.12.2026: the player plates by activating the plating table (PlateReady)
		// warming table fire: one log per game hour while lit, out without wood
		if (g_w.fire && now >= g_w.fuelUntil) {
			if (TakeWood(st, cat)) g_w.fuelUntil = (std::max)(g_w.fuelUntil, now - kWoodHours) + kWoodHours;
			else {
				g_w.fire = false;
				for (auto& w : g_w.warm)
					if (w.onTable) w.until = (std::min)(w.until, now + kCoolHours), w.onTable = false;
				g_k.msgs.push_back("The warming table fire went out - no firewood left. The plates on it are cooling.");
			}
		}
		if (g_w.fire && WarmPlaces(fx) <= 0) g_w.fire = false;
		// cooled plates simply become cold portions (the stock stays); entries never exceed the real stock
		std::erase_if(g_w.warm, [&](const Warm& w) { return w.until <= now; });
		{
			std::map<std::pair<std::string, int>, int> left;
			for (auto& [id, row] : st.dishes)
				for (int s = 1; s <= kStars; ++s)
					if (row[s - 1] > 0) left[{ id, s }] = row[s - 1];
			std::erase_if(g_w.warm, [&](const Warm& w) { return --left[{ w.dish, w.star }] < 0; });
		}
		PlaceOnTable(fx, now);
		if (g_w.reheatDone >= 0.0 && now >= g_w.reheatDone) {
			int n = 0;
			for (auto& [id, s] : g_w.reheat) {
				int stock = 0;
				if (auto it = st.dishes.find(id); it != st.dishes.end()) stock = it->second[s - 1];
				if (WarmOf(id, s) >= stock) continue;   // already served meanwhile
				g_w.warm.push_back({ id, s, now + kPassHours, false });
				++n;
			}
			g_w.reheat.clear();
			g_w.reheatDone = -1.0;
			PlaceOnTable(fx, now);
			if (n) g_k.msgs.push_back(std::format("{} portion{} reheated - warm again.", n, n == 1 ? "" : "s"));
		}
		if (staff && service && g_w.reheatDone < 0.0 && ColdCount(cat, st) > 0) logger::info("kitchen: staff - {}", StartReheat(cat, st, fx, now));
		if (Washing() && now >= g_k.washDone) {   // 14.12.2026: the clean plates stay in the sink until taken out (servers do it themselves)
			FinishLoad(g_k.load, staff ? nullptr : &g_k.ready);
			g_k.washDone = -1.0;
		}
		if (g_k.barDone >= 0.0 && now >= g_k.barDone) {
			FinishLoad(g_k.barLoad, staff ? nullptr : &g_k.barReady);
			g_k.barDone = -1.0;
		}
		if (staff) {
			for (auto& p : g_k.ready) g_k.clean[Key(p)] += 1;
			for (auto& p : g_k.barReady) g_k.clean[Key(p)] += 1;
			g_k.ready.clear(); g_k.barReady.clear();
		}
		if (staff && !Washing() && !g_k.dirty.empty()) {   // servers wash when the sink is free (same timer as the player)
			auto m = StartWash(fx, now);
			logger::info("kitchen: staff - {}", m);
		}
		if (staff && g_k.barDone < 0.0 && BarSinkSlots(fx) > 0 && std::ranges::any_of(g_k.dirty, [](auto& p) { return p.shape == "cup"; }))
			logger::info("kitchen: staff - {}", StartBarWash(fx, now));
		// daily cooling: 1 ice block per started 15 cold portions (test value); no ice = no new cold batches, nothing is destroyed
		int day = static_cast<int>(std::floor(now / 24.0));
		if (day != g_k.lastIceDay) {
			bool first = g_k.lastIceDay < 0;
			g_k.lastIceDay = day;
			int cold = ColdUsed(cat, st);
			if (!first && cold > 0 && ColdCapacity(fx) > 0) {
				int need = (cold + 14) / 15, used = 0;
				for (int s = 1; s <= kStars && used < need; ++s)
					while (used < need && State::Remove(st.stock, "ice_block", s, 1)) ++used;
				State::Prune(st.stock);
				st.Touch();
				bool shortNow = used < need;
				if (shortNow && !g_k.iceShort) g_k.msgs.push_back("The ice cellar ran out of ice - no new ice cream until you bring ice from the ice dungeons.");
				g_k.iceShort = shortNow;
			}
		}
	}

	void AfterClose(const Catalog&, State& st)
	{
		EnsureStart();
		// 14.12.2026 (user): closing never leaves you stuck - dishes still in your hands land on the stack by the sink, nothing is lost
		if (!g_k.carry.empty()) {
			g_k.msgs.push_back(std::format("Closing time: the {} dish{} in your hands went onto the stack by the sink.", g_k.carry.size(), g_k.carry.size() == 1 ? "" : "es"));
			for (auto& p : g_k.carry) g_k.dirty.push_back(p);
			g_k.carry.clear();
		}
		// replacement order after closing time (concept 9): missing plates of each stone set, 1 block of the stone per 2 plates
		int replaced = 0, blocks = 0;
		std::vector<std::string> noStone;
		for (auto& [sk, size] : g_k.setSize) {
			Plate p;
			auto bar = sk.find('|');
			p.shape = sk.substr(0, bar);
			p.mat = sk.substr(bar + 1);
			if (p.mat == "clay" || p.mat == "wood") continue;  // clay plates / wooden cups are the free emergency sets below
			int missing = size - Owned(sk);
			if (missing <= 0) continue;
			auto d = kMatDur.find(p.mat);
			p.dur = d != kMatDur.end() ? d->second : 16;
			while (missing > 0) {
				if (BlockOf(st, p.mat) <= 0) {
					noStone.push_back(MatName(p.mat));
					break;
				}
				State::Remove(st.stock, SourceOf(p.mat), 1, 1);
				++blocks;
				int n = (std::min)(p.shape == "cup" ? 3 : 2, missing);
				g_k.clean[Key(p)] += n;
				replaced += n;
				missing -= n;
			}
		}
		// emergency set: at least 6 flat and 3 deep plates exist (clay, free) so bad luck never stops the service
		int emergency = 0;
		EnsureCups();
		for (auto [shape, minN] : { std::pair{ "flat", 6 }, std::pair{ "deep", 3 }, std::pair{ "cup", 6 } }) {
			int have = CleanCount(shape);
			for (auto& p : g_k.dirty) have += p.shape == shape;
			for (auto& p : g_k.load) have += p.shape == shape;
			for (auto& p : g_k.barLoad) have += p.shape == shape;
			for (auto& p : g_k.ready) have += p.shape == shape;
			for (auto& p : g_k.barReady) have += p.shape == shape;
			if (have < minN) {
				std::string em = std::string(shape) == "cup" ? "wood" : "clay";
				g_k.clean[Key({ shape, em, kMatDur.at(em) })] += minN - have;
				emergency += minN - have;
			}
		}
		State::Prune(st.stock);
		st.Touch();
		if (replaced) g_k.msgs.push_back(std::format("{} vessel{} replaced after closing ({} block{} / ingot{}).", replaced, replaced == 1 ? "" : "s", blocks, blocks == 1 ? "" : "s", blocks == 1 ? "" : "s"));
		if (!noStone.empty()) g_k.msgs.push_back(std::format("Not enough {} to replace broken {} vessels.", noStone.front() == "Wood" ? "material" : "blocks or ingots", noStone.front()));
		if (emergency) g_k.msgs.push_back(std::format("{} simple vessel{} (clay plates / wooden cups) from the emergency set.", emergency, emergency == 1 ? "" : "s"));
	}

	void AddCrafted(const std::string& shape, const std::string& mat, int n)
	{
		EnsureStart();
		EnsureCups();
		auto d = kMatDur.find(mat);
		if (n <= 0 || d == kMatDur.end() || (shape != "flat" && shape != "deep" && shape != "cup")) {
			logger::warn("kitchen: crafted crockery '{}:{}' unknown - ignored", shape, mat);
			return;
		}
		AddClean({ shape, mat, d->second }, n);
		logger::info("kitchen: {} {} {} crafted", n, mat, shape);
	}

	std::string MakePlates(const Catalog& cat, State& st, const std::string& shape, const std::string& mat)
	{
		EnsureStart();
		EnsureCups();
		if (shape != "flat" && shape != "deep" && shape != "cup") return "Unknown vessel.";
		auto d = kMatDur.find(mat);
		if (shape == "cup") {   // 14.12.2026 cups: 1 ingot -> 3 metal cups
			if (d == kMatDur.end() || !kMetals.contains(mat)) return "Cups are made of metal ingots (smelter).";
			if (BlockOf(st, mat) <= 0) return std::format("You need a {} (smelter).", cat.ItemName(SourceOf(mat)));
			State::Remove(st.stock, SourceOf(mat), 1, 1);
			State::Prune(st.stock);
			st.Touch();
			Plate c{ "cup", mat, d->second };
			AddClean(c, 3);
			return std::format("Three {} cups ({} condition stars).", MatName(mat), StarsOf(c.dur));
		}
		if (d == kMatDur.end() || mat == "clay" || IsCupMat(mat)) return "Plates are made of stone blocks (fieldstone, sandstone, slate, granite, marble, moonstone).";
		if (BlockOf(st, mat) <= 0) return std::format("You need a {} block (stonemason).", cat.ItemName("block_" + mat));
		State::Remove(st.stock, "block_" + mat, 1, 1);
		State::Prune(st.stock);
		st.Touch();
		Plate p{ shape, mat, d->second };
		AddClean(p, 2);
		return std::format("Two {} {} plates ({} condition stars).", MatName(mat), shape, StarsOf(p.dur));
	}

	std::map<std::string, int> FillPercents(const Catalog& cat, const State& st, const Effects& fx)
	{
		std::map<std::string, int> out;
		auto pct = [](int used, int cap) { return cap <= 0 ? 0 : std::clamp(used * 100 / cap, 0, 100); };
		out["pantry"] = pct(Rules::PantryUsed(cat, st), fx.pantryCapacity);
		out["dishes"] = pct(Rules::DishUsed(st), fx.dishCapacity);
		int wood = 0, woodCap = 0, ore = 0, oreCap = 0, stone = 0, stoneCap = 0;
		for (auto& [id, it] : cat.items) {
			auto s = Rules::StoreOf(cat, id);
			int used = State::Total(st.stock, id);
			if (s == Store::kWood) wood += used, woodCap += fx.woodCapacityPerType;
			else if (s == Store::kOre || s == Store::kIngot) ore += used, oreCap += s == Store::kOre ? fx.oreCapacityPerType : fx.ingotCapacityPerType;
			else if (s == Store::kStone || s == Store::kBlock) stone += used, stoneCap += s == Store::kStone ? fx.stoneCapacityPerType : fx.blockCapacityPerType;
		}
		out["wood"] = pct(wood, woodCap);
		out["ore"] = pct(ore, oreCap);
		out["stone"] = pct(stone, stoneCap);
		out["ice"] = pct(State::Total(st.stock, "ice_block"), Rules::StoreCapacity(fx, cat, "ice_block"));
		out["cold"] = pct(ColdUsed(cat, st), ColdCapacity(fx));
		int total = 0;
		for (auto& [k, n] : g_k.setSize) total += n;
		out["crockery"] = pct(CleanCount(), (std::max)(1, total));
		out["sink"] = pct(static_cast<int>(g_k.load.size() + g_k.dirty.size()), SinkSlots(fx) + BarSinkSlots(fx));
		return out;
	}

	json StateJson(const Catalog& cat, const State& st, const Effects& fx, double now)
	{
		EnsureStart();
		// clean stock grouped by shape, material and condition stars (concept 9)
		std::map<std::tuple<std::string, std::string, int>, int> groups;
		for (auto& [k, c] : g_k.clean) {
			auto p = FromKey(k);
			groups[{ p.shape, p.mat, StarsOf(p.dur) }] += c;
		}
		json clean = json::array();
		for (auto& [g, n] : groups)
			clean.push_back({ { "shape", std::get<0>(g) }, { "mat", std::get<1>(g) }, { "matName", MatName(std::get<1>(g)) }, { "stars", std::get<2>(g) }, { "count", n } });
		json mats = json::array(), cupMats = json::array();
		for (auto& [m, dur] : kMatDur) {
			if (m == "clay" || m == "wood") continue;
			json x = { { "id", m }, { "name", MatName(m) }, { "stars", StarsOf(dur) }, { "blocks", BlockOf(st, m) } };
			(kMetals.contains(m) ? cupMats : mats).push_back(x);
		}
		int dirtyCups = static_cast<int>(std::ranges::count_if(g_k.dirty, [](auto& p) { return p.shape == "cup"; }));
		return { { "clean", clean }, { "cleanFlat", CleanCount("flat") }, { "cleanDeep", CleanCount("deep") }, { "cleanCups", CleanCount("cup") },
			{ "dirty", g_k.dirty.size() }, { "dirtyCups", dirtyCups }, { "cupMaterials", cupMats },
			{ "sink", { { "slots", SinkSlots(fx) }, { "load", g_k.load.size() }, { "washing", Washing() },
						  { "minutesLeft", Washing() ? (std::max)(0.0, (g_k.washDone - now) * 60.0) : 0.0 } } },
			{ "barSink", { { "slots", BarSinkSlots(fx) }, { "load", g_k.barLoad.size() }, { "washing", g_k.barDone >= 0.0 },
						  { "minutesLeft", g_k.barDone >= 0.0 ? (std::max)(0.0, (g_k.barDone - now) * 60.0) : 0.0 } } },
			{ "breakChance", BreakChance() }, { "materials", mats },
			{ "ice", { { "blocks", State::Total(st.stock, "ice_block") }, { "capacity", Rules::StoreCapacity(fx, cat, "ice_block") }, { "short", g_k.iceShort } } },
			{ "cold", { { "used", ColdUsed(cat, st) }, { "capacity", ColdCapacity(fx) } } },
			{ "fill", FillPercents(cat, st, fx) }, { "water", Water::PageJson() },
			{ "warm", { { "places", WarmPlaces(fx) }, { "onTable", OnTable() }, { "hours", WarmHours(fx) }, { "fire", g_w.fire },
						  { "warmPortions", g_w.warm.size() }, { "cold", ColdCount(cat, st) }, { "reheating", g_w.reheat.size() },
						  { "reheatLeft", g_w.reheatDone >= 0.0 ? (std::max)(0.0, (g_w.reheatDone - now) * 60.0) : 0.0 } } } };
	}

	json ToJson()
	{
		auto plates = [](const std::vector<Plate>& v) {
			json a = json::array();
			for (auto& p : v) a.push_back(Key(p));
			return a;
		};
		return { { "clean", g_k.clean }, { "dirty", plates(g_k.dirty) }, { "load", plates(g_k.load) }, { "washDone", g_k.washDone },
			{ "barLoad", plates(g_k.barLoad) }, { "barDone", g_k.barDone }, { "carry", plates(g_k.carry) },
			{ "ready", plates(g_k.ready) }, { "barReady", plates(g_k.barReady) },
			{ "setSize", g_k.setSize }, { "lastIceDay", g_k.lastIceDay }, { "iceShort", g_k.iceShort }, { "started", g_k.started },
			{ "warm", [] {
				 json a = json::array();
				 for (auto& w : g_w.warm) a.push_back({ w.dish, w.star, w.until, w.onTable });
				 return a;
			 }() },
			{ "fire", g_w.fire }, { "fuelUntil", g_w.fuelUntil }, { "reheat", g_w.reheat }, { "reheatDone", g_w.reheatDone },
			{ "plating", [] {
				 json a = json::array();
				 for (auto& p : g_p) a.push_back({ p.hasPlate, Key(p.plate), p.dish, p.filled, p.star, p.cold });
				 return a;
			 }() },
			{ "tableProps", [] {
				 json a = json::array();
				 for (auto& t : g_tp) a.push_back({ t.vessel, t.food });
				 return a;
			 }() } };
	}

	void FromJson(const json& j)
	{
		g_k = KState{};
		g_w = WState{};
		g_p.clear();
		g_tp.clear();
		g_tpStale.clear();
		if (j.is_object())
			for (auto& x : j.value("tableProps", json::array()))
				if (x.is_array())
					for (auto& v : x)
						if (v.is_number_unsigned() && v.get<RE::FormID>()) g_tpStale.push_back(v.get<RE::FormID>());
		if (j.is_object())
			for (auto& x : j.value("plating", json::array()))
				if (x.is_array() && x.size() == 6) {
					Place p;
					p.hasPlate = x[0].get<bool>();
					p.plate = FromKey(x[1].get<std::string>());
					p.dish = x[2].get<std::string>();
					p.filled = x[3].get<bool>();
					p.star = x[4].get<int>();
					p.cold = x[5].get<bool>();
					g_p.push_back(p);
				}
		if (!j.is_object()) return;
		for (auto& x : j.value("warm", json::array()))
			if (x.is_array() && x.size() == 4) g_w.warm.push_back({ x[0].get<std::string>(), x[1].get<int>(), x[2].get<double>(), x[3].get<bool>() });
		g_w.fire = j.value("fire", false);
		g_w.fuelUntil = j.value("fuelUntil", -1.0);
		if (auto it = j.find("reheat"); it != j.end() && it->is_array())
			for (auto& x : *it)
				if (x.is_array() && x.size() == 2) g_w.reheat.emplace_back(x[0].get<std::string>(), x[1].get<int>());
		g_w.reheatDone = g_w.reheat.empty() ? -1.0 : j.value("reheatDone", 0.0);
		if (auto it = j.find("clean"); it != j.end() && it->is_object())
			for (auto& [k, v] : it->items())
				if (v.is_number_integer() && v.get<int>() > 0) g_k.clean[k] = v.get<int>();
		if (auto it = j.find("setSize"); it != j.end() && it->is_object())
			for (auto& [k, v] : it->items())
				if (v.is_number_integer()) g_k.setSize[k] = v.get<int>();
		for (auto& x : j.value("dirty", json::array()))
			if (x.is_string()) g_k.dirty.push_back(FromKey(x.get<std::string>()));
		for (auto& x : j.value("load", json::array()))
			if (x.is_string()) g_k.load.push_back(FromKey(x.get<std::string>()));
		// a wash running at save time finishes at its stored time (no new roll, no double credit)
		g_k.washDone = g_k.load.empty() ? -1.0 : j.value("washDone", -1.0);
		if (!g_k.load.empty() && g_k.washDone < 0) g_k.washDone = 0.0;
		for (auto& x : j.value("carry", json::array()))
			if (x.is_string()) g_k.carry.push_back(FromKey(x.get<std::string>()));
		for (auto& x : j.value("barLoad", json::array()))
			if (x.is_string()) g_k.barLoad.push_back(FromKey(x.get<std::string>()));
		g_k.barDone = g_k.barLoad.empty() ? -1.0 : (std::max)(0.0, j.value("barDone", 0.0));
		for (auto& x : j.value("ready", json::array()))
			if (x.is_string()) g_k.ready.push_back(FromKey(x.get<std::string>()));
		for (auto& x : j.value("barReady", json::array()))
			if (x.is_string()) g_k.barReady.push_back(FromKey(x.get<std::string>()));
		g_k.lastIceDay = j.value("lastIceDay", -1);
		g_k.iceShort = j.value("iceShort", false);
		g_k.started = j.value("started", false);
	}

	std::vector<std::string> TakeMessages()
	{
		auto m = std::move(g_k.msgs);
		g_k.msgs.clear();
		return m;
	}

	bool FireOn() { return g_w.fire; }
	void DebugSetFire(bool on, double now) { g_w.fire = on; if (on) g_w.fuelUntil = (std::max)(g_w.fuelUntil, now + 2.0); }   // test hook (15.12.)

	// ------------------------------------------------------------------------------------------- real dishes on the tables
	namespace
	{

		std::string CapName(const std::string& s)   // fairy_bronze -> FairyBronze, granite -> Granite
		{
			std::string o;
			bool up = true;
			for (char c : s) {
				if (c == '_') { up = true; continue; }
				o += up ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
				up = false;
			}
			return o;
		}
		void DropRef(RE::FormID id)
		{
			if (!id) return;
			if (auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(id)) {
				r->Disable();
				r->SetDelete(true);
			}
		}
		RE::FormID PlaceAt(RE::TESObjectREFR* anchor, RE::TESBoundObject* base, const RE::NiPoint3& pos, float angle)
		{
			if (!anchor || !base) return 0;
			auto r = anchor->PlaceObjectAtMe(base, false);
			if (!r) return 0;
			r->SetPosition(pos);
			r->SetAngle({ 0.0f, 0.0f, angle });
			return r->GetFormID();
		}
	}

	RE::TESBoundObject* VesselBase(const std::string& shape, const std::string& mat)
	{
		RE::TESForm* f = nullptr;
		if (shape == "cup") {
			f = EspIndex::Lookup("EE_Cup01_" + (mat.empty() ? std::string("Wood") : CapName(mat)));
			if (!f) f = EspIndex::Lookup("EE_Cup01_Wood");
		} else {
			// clay (free emergency set) has no own mesh yet: the light sandstone plate stands in
			auto stone = mat.empty() || mat == "clay" ? std::string("Sandstone") : CapName(mat);
			auto pre = shape == "deep" ? std::string("EE_Plate02_") : std::string("EE_Plate01_");
			f = EspIndex::Lookup(pre + stone);
			if (!f) f = EspIndex::Lookup(pre + "Fieldstone");
		}
		return f ? f->As<RE::TESBoundObject>() : nullptr;
	}

	RE::TESBoundObject* FoodBase(const std::string& dish)
	{
		auto f = dish.empty() ? nullptr : EspIndex::Lookup("EE_Food_" + dish);
		return f ? f->As<RE::TESBoundObject>() : nullptr;
	}

	namespace
	{
		// 15.12.2026: every kitchen stage has its own devices - visuals only on the switched-on (enabled) ones
		std::set<RE::FormID> LiveRefs(const std::set<RE::FormID>& all)
		{
			std::set<RE::FormID> out;
			for (auto id : all)
				if (auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(id); r && !r->IsDisabled()) out.insert(id);
			return out;
		}
	}

	namespace
	{
		struct PassPlate { int slot; std::string dish, shape, mat; };
		std::vector<PassPlate> g_passPending;
	}
	void PassPending(int slot, const std::string& dish, const std::string& shape, const std::string& mat)
	{
		std::erase_if(g_passPending, [&](const PassPlate& p) { return p.slot == slot; });
		g_passPending.push_back({ slot, dish, shape.empty() ? "flat" : shape, mat.empty() ? "clay" : mat });
	}
	void PassPicked(int slot) { std::erase_if(g_passPending, [&](const PassPlate& p) { return p.slot == slot; }); }

	void SyncTableFood(const Catalog& cat, const std::set<RE::FormID>& warmTablesAll, const std::set<RE::FormID>& platingsAll,
		const std::set<RE::FormID>& passesAll)
	{
		auto warmTables = LiveRefs(warmTablesAll), platings = LiveRefs(platingsAll);
		for (auto id : g_tpStale) DropRef(id);
		g_tpStale.clear();
		struct Want
		{
			RE::FormID   table;
			int          spot;
			std::string  key, shape, mat, dish;
			RE::NiPoint3 local;
		};
		std::vector<Want> want;
		// spots in mesh space (meshes-src/kitchen/build_devices.py): plating table top z 63, 3 x 2; warming table slab z 63, 4 in a row (15.12. user: 4 plates per warming table)
		static constexpr float kPX[3]{ -38.0f, 0.0f, 38.0f }, kPY[2]{ -12.5f, 14.0f };
		static constexpr float kWX[4]{ -60.0f, -20.0f, 20.0f, 60.0f };
		int tableNo = 0;
		for (auto id : platings) {
			int base = 6 * tableNo++;
			for (int i = 0; i < 6; ++i) {
				int k = base + i;
				if (k >= static_cast<int>(g_p.size()) || !g_p[k].hasPlate) continue;
				auto& p = g_p[k];
				want.push_back({ id, i, {}, p.plate.shape, p.plate.mat, p.filled ? p.dish : std::string{}, { kPX[i % 3], kPY[i / 3], 63.1f } });
			}
		}
		std::vector<const Warm*> on;
		for (auto& w : g_w.warm)
			if (w.onTable) on.push_back(&w);
		tableNo = 0;
		for (auto id : warmTables) {
			int base = 4 * tableNo++;
			for (int i = 0; i < 4; ++i) {
				int k = base + i;
				if (k >= static_cast<int>(on.size())) break;
				auto d = cat.FindDish(on[k]->dish);
				auto sh = d ? ShapeFor(*d) : std::string("flat");
				if (sh.empty() || sh == "cup") sh = "flat";
				want.push_back({ id, i, {}, sh, "fieldstone", on[k]->dish, { kWX[i], 0.0f, 63.1f } });
			}
		}
		// 16.12.2026: the pass (counter top z 97, 340 long, the pass marker stands on it) - six places in a row along the
		// counter: first the plates a server is coming for, then the finished dishes still waiting warm (not on a warming table)
		{
			static constexpr float kSY[6]{ -90.0f, -54.0f, -18.0f, 18.0f, 54.0f, 90.0f };   // the ends hold the order book and the box
			// (user 16.12.: "fuer wen ist das Essen auf der Theke? ... die Leute haben doch alle schon bestellt"): only plates of a
			// real order wait on the pass; dishes cooked ahead stay warm in the kitchen and are not set out for nobody
			std::vector<PassPlate> show(g_passPending.begin(), g_passPending.end());
			for (auto id : LiveRefs(passesAll)) {
				for (int i = 0; i < 6 && i < static_cast<int>(show.size()); ++i)
					want.push_back({ id, 100 + i, {}, show[i].shape, show[i].mat, show[i].dish, { 20.0f, kSY[i], 0.2f } });
				break;   // one pass
			}
		}
		for (auto& w : want) w.key = std::format("{}|{}|{}", w.shape, w.mat, w.dish);
		auto same = [](RE::FormID t, int s) { return [t, s](const auto& x) { return x.table == t && x.spot == s; }; };
		std::erase_if(g_tp, [&](const TableProp& t) {
			auto it = std::ranges::find_if(want, same(t.table, t.spot));
			bool keep = it != want.end() && it->key == t.key;
			if (!keep) {
				DropRef(t.vessel);
				DropRef(t.food);
			}
			return !keep;
		});
		for (auto& w : want) {
			if (std::ranges::any_of(g_tp, same(w.table, w.spot))) continue;
			auto tr = RE::TESForm::LookupByID<RE::TESObjectREFR>(w.table);
			if (!tr || !tr->Is3DLoaded()) continue;
			float a = tr->GetAngleZ(), sc = tr->GetScale(), ca = std::cos(a), sa = std::sin(a);
			auto t = tr->GetPosition();
			RE::NiPoint3 pos{ t.x + (w.local.x * ca + w.local.y * sa) * sc, t.y + (-w.local.x * sa + w.local.y * ca) * sc, t.z + w.local.z * sc };
			if (w.spot >= 100) { pos = { t.x + w.local.x, t.y + w.local.y, t.z + w.local.z }; a = 0.0f; }   // pass places: world offsets
			TableProp tp{ w.table, w.spot, w.key };
			tp.vessel = PlaceAt(tr, VesselBase(w.shape, w.mat), pos, a);
			if (!w.dish.empty()) tp.food = PlaceAt(tr, FoodBase(w.dish), pos, a);
			g_tp.push_back(tp);
		}
	}

	// 15.12.2026 user: while the grill works a real Skyrim fire burns under it (enable parent EE_RestGrillFire_*) and the meat / fish
	// lies on the grate - one piece per job, the jobs spread over the grills in the order of the refs
	namespace
	{
		struct GrillProp
		{
			RE::FormID  grill{ 0 };
			int         spot{ 0 };
			std::string key;
			RE::FormID  ref{ 0 };
		};
		std::vector<GrillProp> g_gp;

		std::string GrillKey(const Catalog& cat, const std::string& recipe)
		{
			static const std::set<std::string> flesh{ "meat", "fish", "poultry", "seafood" };
			static const std::pair<const char*, const char*> map[] = { { "venison", "Venison" }, { "elk", "Venison" }, { "beef", "Beef" }, { "boar", "Boar" },
				{ "goat", "Goat" }, { "bear", "Mammoth" }, { "mammoth", "Mammoth" }, { "pork", "Horse" }, { "ham", "Horse" }, { "horse", "Horse" },
				{ "rabbit", "Chicken" }, { "pheasant", "Chicken" }, { "chicken", "Chicken" }, { "mudcrab", "Mudcrab" }, { "crayfish", "Mudcrab" },
				{ "clam", "Clam" }, { "salmon", "Salmon" }, { "char", "Salmon" }, { "trout", "Salmon" }, { "sturgeon", "Salmon" }, { "koi", "Salmon" } };
			for (auto id : { "prep_" + recipe, recipe }) {
				auto d = cat.FindDish(id);
				if (!d) continue;
				for (auto& s : d->slots)
					for (auto& o : s.options) {
						auto it = cat.FindItem(o);
						if (!it || !flesh.contains(it->category)) continue;
						for (auto& [k, v] : map)
							if (o.find(k) != std::string::npos) return v;
						return it->category == "fish" ? "Slaughterfish" : it->category == "poultry" ? "Chicken" : it->category == "seafood" ? "Mudcrab" : "Beef";
					}
			}
			return {};
		}
	}

	namespace
	{
		void SetFire(RE::FormID parent, bool burn)
		{
			auto f = parent ? RE::TESForm::LookupByID<RE::TESObjectREFR>(parent) : nullptr;
			if (!f || f->IsDisabled() != burn) return;
			if (burn) f->Enable(false);
			else f->Disable();
		}
	}

	void SyncFires(const Catalog& cat, const State& st, const std::map<std::string, std::vector<std::pair<RE::FormID, RE::FormID>>>& fires,
		const std::function<int(const std::string&)>& places)
	{
		double now = Game::GameHours();
		// 15.12.2026: every kitchen stage has its own devices - only switched-on (enabled) devices count, the others' fires go out
		std::map<std::string, std::vector<std::pair<RE::FormID, RE::FormID>>> live;
		std::set<RE::FormID> liveFires, deadFires;   // a fire parent can be shared by the material tiers of one device
		for (auto& [station, all] : fires)
			for (auto& d : all) {
				auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(d.first);
				if (r && !r->IsDisabled()) live[station].push_back(d), liveFires.insert(d.second);
				else if (d.second) deadFires.insert(d.second);
			}
		for (auto f : deadFires)
			if (!liveFires.contains(f)) SetFire(f, false);
		for (auto& [station, devs] : live) {
			if (station == "grill" || devs.empty()) continue;
			if (station == "warm") {   // warming tables burn while the warming fire is lit
				for (auto& d : devs) SetFire(d.second, g_w.fire);
				continue;
			}
			std::vector<const AgingEntry*> jobs;   // jobs fill the devices in order, places spread evenly
			for (auto& e : st.aging)
				if (e.job && e.station == station) jobs.push_back(&e);
			int per = (std::max)(1, (places(station) + static_cast<int>(devs.size()) - 1) / static_cast<int>(devs.size()));
			for (std::size_t g = 0; g < devs.size(); ++g) {
				bool burn = false;
				for (int i = 0; i < per; ++i)
					if (auto k = g * per + i; k < jobs.size()) burn |= jobs[k]->readyAt > now;
				if (devs[g].second) SetFire(devs[g].second, burn);
				else if (auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(devs[g].first); r && r->Get3D())   // oven: its own flames, glow and smoke
					for (const char* name : { "m_Flames", "m_Glow", "smoke" })
						if (auto n = r->Get3D()->GetObjectByName(name)) {
							if (burn) n->GetFlags().reset(RE::NiAVObject::Flag::kHidden);
							else n->GetFlags().set(RE::NiAVObject::Flag::kHidden);
						}
			}
		}
		if (auto it = live.find("grill"); it != live.end()) SyncGrills(cat, st, it->second, places("grill"));
	}

	void SyncGrills(const Catalog& cat, const State& st, const std::vector<std::pair<RE::FormID, RE::FormID>>& grills, int places)
	{
		if (grills.empty()) return;
		double now = Game::GameHours();
		std::vector<const AgingEntry*> jobs;
		for (auto& e : st.aging)
			if (e.job && e.station == "grill") jobs.push_back(&e);
		int per = (std::max)(1, (places + static_cast<int>(grills.size()) - 1) / static_cast<int>(grills.size()));
		static constexpr float kX[4]{ -16.0f, 16.0f, -46.0f, 46.0f };   // first pieces in the middle of the grate
		struct Want { RE::FormID grill; int spot; std::string key; };
		std::vector<Want> want;
		for (std::size_t g = 0; g < grills.size(); ++g) {
			bool burn = false;
			for (int i = 0; i < per && i < 4; ++i) {
				std::size_t k = g * per + i;
				if (k >= jobs.size()) break;
				burn |= jobs[k]->readyAt > now;
				auto key = GrillKey(cat, jobs[k]->recipe);
				want.push_back({ grills[g].first, i, key.empty() ? "dish:" + jobs[k]->recipe : key });
			}
			SetFire(grills[g].second, burn);
		}
		std::erase_if(g_gp, [&](const GrillProp& p) {
			bool keep = std::ranges::any_of(want, [&](const Want& w) { return w.grill == p.grill && w.spot == p.spot && w.key == p.key; });
			if (!keep) DropRef(p.ref);
			return !keep;
		});
		for (auto& w : want) {
			if (std::ranges::any_of(g_gp, [&](const GrillProp& p) { return p.grill == w.grill && p.spot == w.spot; })) continue;
			auto tr = RE::TESForm::LookupByID<RE::TESObjectREFR>(w.grill);
			if (!tr || !tr->Is3DLoaded()) continue;
			RE::TESBoundObject* base = nullptr;
			if (w.key.starts_with("dish:")) base = FoodBase(w.key.substr(5));
			else if (auto f = EspIndex::Lookup("EE_GrillFood_" + w.key)) base = f->As<RE::TESBoundObject>();
			float a = tr->GetAngleZ(), sc = tr->GetScale(), ca = std::cos(a), sa = std::sin(a);
			auto t = tr->GetPosition();
			float lx = kX[w.spot], ly = -6.0f;
			// 15.12.2026 user: the food lies ON the grate (bars top z 69.7), not between the bars: lift by the model's lower bound
			float lift = base ? -static_cast<float>(base->boundData.boundMin.z) : 0.0f;
			RE::NiPoint3 pos{ t.x + (lx * ca + ly * sa) * sc, t.y + (-lx * sa + ly * ca) * sc, t.z + 69.8f * sc + lift };
			g_gp.push_back({ w.grill, w.spot, w.key, PlaceAt(tr, base, pos, a + 0.4f * (w.spot - 1.5f)) });
		}
	}

	int VisualSig()
	{
		int sig = Game::GameHours() < g_shardsUntil ? 1 : 0;
		for (auto& w : g_w.warm) sig += w.onTable;
		for (std::size_t i = 0; i < g_p.size(); ++i) sig = sig * 3 + (g_p[i].hasPlate ? 1 + g_p[i].filled : 0);
		return sig & 0x7FFF;
	}

	void UpdateVisuals(const std::set<RE::FormID>& sinks, const std::set<RE::FormID>& warmTables, const std::set<RE::FormID>& barSinks,
		const std::set<RE::FormID>& platings)
	{
		auto show = [](RE::NiAVObject* root, const std::string& name, bool on) {
			if (auto n = root->GetObjectByName(name)) {
				if (on) n->GetFlags().reset(RE::NiAVObject::Flag::kHidden);
				else n->GetFlags().set(RE::NiAVObject::Flag::kHidden);
			}
		};
		(void)show;
		(void)platings;   // plates + dishes on the plating / warming tables: SyncTableFood
		int cups = static_cast<int>(g_k.barLoad.size() + g_k.barReady.size()) + static_cast<int>(std::ranges::count_if(g_k.dirty, [](auto& p) { return p.shape == "cup"; }));
		for (auto id : barSinks) {   // bar sink: nodes Cup01..06 per cup waiting / in the basin
			auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
			auto root = r ? r->Get3D() : nullptr;
			if (!root) continue;
			for (int i = 1; i <= 6; ++i)
				if (auto n = root->GetObjectByName(std::format("Cup{:02}", i))) {
					if (i <= cups) n->GetFlags().reset(RE::NiAVObject::Flag::kHidden);
					else n->GetFlags().set(RE::NiAVObject::Flag::kHidden);
				}
		}
		for (auto id : warmTables) {
			auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
			auto root = r ? r->Get3D() : nullptr;
			if (!root) continue;
			for (const char* name : { "Fire", "Embers", "FireLight" })
				if (auto n = root->GetObjectByName(name)) {
					if (g_w.fire) n->GetFlags().reset(RE::NiAVObject::Flag::kHidden);
					else n->GetFlags().set(RE::NiAVObject::Flag::kHidden);
				}
		}
		int shown = static_cast<int>(g_k.load.size() + g_k.dirty.size() + g_k.ready.size());
		for (auto id : sinks) {
			auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
			auto root = r ? r->Get3D() : nullptr;
			if (!root) continue;
			if (auto n = root->GetObjectByName("Shards")) {   // 14.12.2026 broken plates of the last wash
				if (Game::GameHours() < g_shardsUntil) n->GetFlags().reset(RE::NiAVObject::Flag::kHidden);
				else n->GetFlags().set(RE::NiAVObject::Flag::kHidden);
			}
			for (int i = 1; i <= 8; ++i)
				if (auto n = root->GetObjectByName(std::format("Plate{:02}", i))) {
					if (i <= shown) n->GetFlags().reset(RE::NiAVObject::Flag::kHidden);
					else n->GetFlags().set(RE::NiAVObject::Flag::kHidden);
				}
		}
	}
}
