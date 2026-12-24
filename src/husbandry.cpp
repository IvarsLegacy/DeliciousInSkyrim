#include "husbandry.h"
#include "config.h"
#include "espindex.h"
#include "garden.h"
#include "seasons.h"
#include "skills.h"
#include "story.h"
#include "util.h"

#include <sstream>
#include <thread>

// DESIGN/25_Tierhaltung-System.md (Phase B 11.12.2026). All numbers: animals.json -> husbandry (DESIGN/tools/data_husbandry.py),
// per species: animals.json -> farm[] (FarmAnimal::raw). New per-animal data lives in AnimalState::ext, stable data in State::farm.
namespace DIS::Husbandry
{
	namespace
	{
		// ------------------------------------------------------------------------------------------ small json helpers
		const json& JO(const json& j, const char* k)
		{
			static const json empty = json::object();
			if (!j.is_object()) return empty;
			auto it = j.find(k);
			return (it != j.end() && it->is_object()) ? *it : empty;
		}
		const json& JA(const json& j, const char* k)
		{
			static const json empty = json::array();
			if (!j.is_object()) return empty;
			auto it = j.find(k);
			return (it != j.end() && it->is_array()) ? *it : empty;
		}
		std::string JS(const json& j, const char* k, const std::string& d = {})
		{
			if (!j.is_object()) return d;
			auto it = j.find(k);
			return (it != j.end() && it->is_string()) ? it->get<std::string>() : d;
		}
		int JI(const json& j, const char* k, int d) { return static_cast<int>(std::lround(JNum(j, k, d))); }
		bool JB(const json& j, const char* k, bool d)
		{
			if (!j.is_object()) return d;
			auto it = j.find(k);
			return (it != j.end() && it->is_boolean()) ? it->get<bool>() : d;
		}
		json& Sub(json& j, const char* k)  // object member (created)
		{
			if (!j.is_object()) j = json::object();
			auto& x = j[k];
			if (!x.is_object()) x = json::object();
			return x;
		}

		const FarmAnimal* Find(const Catalog& cat, const std::string& id)
		{
			for (auto& f : cat.farm)
				if (f.id == id) return &f;
			return nullptr;
		}
		const json& T(const Catalog& cat) { return cat.husbandry.raw; }

		double Num(const Effects& fx, const std::string& k, double d = 0.0)
		{
			auto it = fx.numbers.find(k);
			return it != fx.numbers.end() ? it->second : d;
		}

		int Day(double hours) { return static_cast<int>(std::floor(hours / 24.0)); }

		// ------------------------------------------------------------------------------------------ animal accessors
		bool        HasGenetics(const FarmAnimal& f) { return JB(f.raw, "genetics", true) && !JO(f.raw, "sexes").empty(); }
		std::string SexOf(const AnimalState& a) { return JS(a.ext, "sex", "f"); }
		int         GradeOf(const AnimalState& a) { return std::clamp(JI(a.ext, "grade", 2), 1, kStars); }
		double      HappyOf(const AnimalState& a) { return std::clamp(JNum(a.ext, "happy", 60.0), 0.0, 100.0); }
		bool        IsYoung(const AnimalState& a, double now) { return a.ext.contains("adultAt") && JNum(a.ext, "adultAt", -1.0e9) > now; }
		bool        IsLegendary(const AnimalState& a) { return JB(a.ext, "legendary", false); }
		// 13.12. (user): animals grow old, fall ill and die. husbandry.life.<type> = {oldDays, maxDays}; husbandry.illness.<id> = {...}
		double AgeDays(const AnimalState& a, double at) { return (at - JNum(a.ext, "bornAt", a.boughtAt)) / 24.0; }
		const json& LifeOf(const Catalog& cat, const std::string& type);
		bool IsOld(const Catalog& cat, const AnimalState& a, double at) { auto& L = LifeOf(cat, a.type); return L.is_object() && JNum(L, "oldDays", 0.0) > 0.0 && AgeDays(a, at) >= JNum(L, "oldDays", 0.0); }
		std::string IllOf(const AnimalState& a) { return JS(a.ext, "ill"); }
		// 13.12. (user): life stage for the menu and the meat - "prime" / "getting on" (from lifeRules.agingFrom x oldDays) / "old"
		std::string LifeStage(const Catalog& cat, const AnimalState& a, double at);
		std::string Gene(const AnimalState& a, const char* locus) { return JS(JO(a.ext, "genes"), locus, ""); }
		int         CountUpper(const std::string& g, char c)
		{
			int n = 0;
			for (char x : g) n += x == c ? 1 : 0;
			return n;
		}
		// 13.12. (user): talents I-V replace the old Q/Y/R genes; a.ext["talents"] = { id: level }
		int TalentLevel(const json& t, const std::string& id) { return std::clamp(JI(t, id.c_str(), 0), 0, 5); }
		int TalentLevel(const AnimalState& a, const std::string& id) { return TalentLevel(JO(a.ext, "talents"), id); }
		const json& TalentList(const Catalog& cat) { return JA(JO(T(cat), "talents"), "list"); }
		double Talent(const Catalog& cat, const AnimalState& a, const std::string& id)   // level x effect per level
		{
			int l = TalentLevel(a, id);
			if (l > 0)
				for (auto& t : TalentList(cat))
					if (JS(t, "id") == id) return l * JNum(t, "per", 0.0);
			return 0.0;
		}
		int TalentSum(const json& t)
		{
			int n = 0;
			for (auto& [id, l] : t.items()) n += l.is_number() ? l.get<int>() : 0;
			return n;
		}
		bool RareExpressed(const AnimalState& a) { return Gene(a, "A") == "aa"; }
		bool SunExpressed(const AnimalState& a) { return Gene(a, "S") == "ss"; }
		bool Known(const AnimalState& a, const char* locus) { return JB(JO(a.ext, "known"), locus, false); }

		std::string SexLabel(const FarmAnimal& f, const std::string& sex) { return JS(JO(JO(f.raw, "sexes"), sex.c_str()), "label", f.name); }
		std::string TypeLabel(const FarmAnimal& f, const AnimalState& a, double now)
		{
			if (IsYoung(a, now)) return JS(JO(f.raw, "young"), "label", "Young " + f.name);
			return HasGenetics(f) ? SexLabel(f, SexOf(a)) : f.name;
		}
		std::string PortraitOf(const Catalog& cat, const FarmAnimal& f, const AnimalState& a, double now);   // npc editor id = view-src/garden/animals/<id>.png
		std::string DisplayName(const FarmAnimal& f, const AnimalState& a)
		{
			if (!IsLegendary(a)) return a.name;
			auto& L = JO(f.raw, "legendary");
			return std::format("{}, {}", a.name, JS(L, SexOf(a) == "m" ? "maleTitle" : "title", "the Legendary"));
		}

		// ------------------------------------------------------------------------------------------ pastures (economy block 11.12.2026)
		// animals.json -> husbandry.pastures: {id: {name, housings[], upgrade, marker, radius, circles[], levels[]}}; the level is the
		// highest purchased stage of the upgrade family <upgrade>_N (effect key "pasture_<id>", numeric max in ComputeEffects)
		struct PastureRef
		{
			std::string id;
			const json* cfg{ nullptr };
			int         level{ 0 };
			const json* lvl{ nullptr };
		};
		PastureRef PastureFor(const Catalog& cat, const Effects& fx, const std::string& housing)
		{
			PastureRef p;
			for (auto& [pid, cfg] : JO(cat.husbandry.raw, "pastures").items()) {
				bool mine = false;
				for (auto& h : JA(cfg, "housings")) mine = mine || (h.is_string() && h.get<std::string>() == housing);
				if (!mine) continue;
				p.id = pid;
				p.cfg = &cfg;
				p.level = static_cast<int>(Num(fx, "pasture_" + pid, 0.0));
				auto& L = JA(cfg, "levels");
				if (p.level > 0 && !L.empty()) p.lvl = &L[(std::min)(static_cast<std::size_t>(p.level), L.size()) - 1];
				return p;
			}
			return p;
		}
		double PastureNum(const PastureRef& p, const char* k, double d) { return p.lvl ? JNum(*p.lvl, k, d) : d; }
		json   PastureJson(const Catalog& cat, const Effects& fx, const std::string& housing)
		{
			auto p = PastureFor(cat, fx, housing);
			if (!p.cfg) return nullptr;
			auto& r = JO(cat.husbandry.raw, "pastureRules");
			auto& dh = JA(r, "dayHours");
			return { { "id", p.id }, { "name", JS(*p.cfg, "name", p.id) }, { "level", p.level }, { "levelName", p.lvl ? JS(*p.lvl, "name") : std::string("Pen only") },
				{ "capacity", PastureNum(p, "capacity", 0.0) }, { "comfort", PastureNum(p, "comfort", 0.0) }, { "productMult", PastureNum(p, "productMult", 1.0) },
				{ "twinChance", PastureNum(p, "twinChance", 0.0) }, { "from", dh.size() > 0 ? dh[0].get<double>() : 7.0 }, { "to", dh.size() > 1 ? dh[1].get<double>() : 19.0 } };
		}

		int Capacity(const Catalog& cat, const Effects& fx, const std::string& housing)
		{
			auto it = cat.husbandry.housing.find(housing);
			if (it == cat.husbandry.housing.end()) return 0;
			int base = static_cast<int>(Num(fx, it->second.capacityKey));
			return base > 0 ? base + static_cast<int>(PastureNum(PastureFor(cat, fx, housing), "capacity", 0.0)) : 0;
		}
		int CountIn(const Catalog& cat, const State& st, const std::string& housing)
		{
			int n = 0;
			for (auto& a : st.animals)
				if (auto f = Find(cat, a.type); f && f->housing == housing) ++n;
			return n;
		}
		int PendingOrders(const Catalog& cat, const State& st, const std::string& housing)
		{
			int n = 0;
			for (auto& o : JA(st.farm, "orders"))
				if (auto f = Find(cat, JS(o, "type")); f && f->housing == housing) ++n;
			return n;
		}
		bool StableBuilt(const Catalog& cat, const State& st, const std::string& housing)
		{
			auto it = cat.husbandry.housing.find(housing);
			return it != cat.husbandry.housing.end() && st.upgrades.contains(it->second.upgrade);
		}

		int BloomingBeds(const Catalog& cat, const State& st)
		{
			int n = 0;
			for (auto& [k, p] : st.plots) n += Garden::PlotCropCount(p, cat.husbandry.bloomingCrops) > 0 ? 1 : 0;
			return n;
		}

		double AvgFeed(const AnimalState& a)
		{
			if (a.feedHistory.empty()) return 1.0;
			double s = 0.0;
			for (auto v : a.feedHistory) s += v;
			return s / a.feedHistory.size();
		}
		double AvgHappy(const AnimalState& a)
		{
			auto& h = JA(a.ext, "hh");
			if (h.empty()) return HappyOf(a);
			double s = 0.0;
			for (auto& v : h) s += v.is_number() ? v.get<double>() : 0.0;
			return s / h.size();
		}
		int HungryRecent(const AnimalState& a, int days)
		{
			auto& h = JA(a.ext, "hu");
			int   n = 0, k = 0;
			for (auto it = h.rbegin(); it != h.rend() && k < days; ++it, ++k) n += (it->is_number() && it->get<int>() > 0) ? 1 : 0;
			return n;
		}
		void PushHist(json& ext, const char* key, const json& v, int keep)
		{
			auto& h = ext[key];
			if (!h.is_array()) h = json::array();
			h.push_back(v);
			while (static_cast<int>(h.size()) > keep) h.erase(h.begin());
		}

		std::string MoodWord(const Catalog& cat, double h)
		{
			std::string w = "Content";
			for (auto& e : JA(JO(T(cat), "happiness"), "words"))
				if (e.is_array() && e.size() == 2 && e[0].is_number() && h + 1e-9 >= e[0].get<double>()) w = e[1].get<std::string>();
			return w;
		}

		// stable buff from a dungeon feed: active at hour `at`?
		bool BuffActive(const State& st, const std::string& housing, const std::string& feed, double at)
		{
			return JNum(JO(JO(st.farm, "buffs"), housing.c_str()), feed.c_str(), -1.0) > at;
		}
		double BuffNum(const Catalog& cat, const State& st, const std::string& housing, const char* key, double def, double at)
		{
			double v = def;
			for (auto& [id, until] : JO(JO(st.farm, "buffs"), housing.c_str()).items()) {
				if (!until.is_number() || until.get<double>() <= at) continue;
				auto& d = JO(JO(T(cat), "dungeonFeeds"), id.c_str());
				if (d.contains(key) && d[key].is_number()) v = (key == std::string("mutationMult") || key == std::string("fattenMult")) ? v * d[key].get<double>() : v + d[key].get<double>();
			}
			return v;
		}

		// ------------------------------------------------------------------------------------------ genetics
		const std::vector<std::string>& Loci()
		{
			static const std::vector<std::string> l{ "A", "S" };
			return l;
		}
		bool RecessiveLocus(const std::string& l) { return l == "A" || l == "S"; }
		// allele: good/dominant = upper case letter, else lower case. Freq = chance of Q/Y/R (good) or of a/s (rare)
		char RandomAllele(const std::string& locus, double freq)
		{
			char up = locus[0], lo = static_cast<char>(std::tolower(up));
			if (RecessiveLocus(locus)) return Rng::Chance(freq) ? lo : up;
			return Rng::Chance(freq) ? up : lo;
		}
		std::string Pair(char x, char y)  // upper case first ("Qq")
		{
			if (std::isupper(static_cast<unsigned char>(y)) && !std::isupper(static_cast<unsigned char>(x))) std::swap(x, y);
			return std::string{ x, y };
		}
		json RandomGenes(const json& freq, double homozygousRare = 0.0)
		{
			json g = json::object();
			for (auto& l : Loci()) {
				double f = JNum(freq, l.c_str(), RecessiveLocus(l) ? 0.04 : 0.3);
				g[l] = Pair(RandomAllele(l, f), RandomAllele(l, f));
			}
			if (homozygousRare > 0.0 && Rng::Chance(homozygousRare)) g["A"] = "aa";
			return g;
		}
		char Flip(char c) { return std::isupper(static_cast<unsigned char>(c)) ? static_cast<char>(std::tolower(c)) : static_cast<char>(std::toupper(c)); }
		json Inherit(const json& mg, const json& fg, double mutation)
		{
			json g = json::object();
			for (auto& l : Loci()) {
				auto a = JS(mg, l.c_str(), std::string(2, l[0])), b = JS(fg, l.c_str(), std::string(2, l[0]));
				if (a.size() < 2) a = std::string(2, l[0]);
				if (b.size() < 2) b = std::string(2, l[0]);
				char x = a[Rng::Range(0, 1)], y = b[Rng::Range(0, 1)];
				for (char* c : { &x, &y })
					if (Rng::Chance(mutation)) {
						if (RecessiveLocus(l)) *c = static_cast<char>(std::tolower(*c));  // A/S only mutate towards the rare allele
						else *c = Flip(*c);
					}
				g[l] = Pair(x, y);
			}
			return g;
		}
		json KnownAll(bool v)
		{
			json k = json::object();
			for (auto& l : Loci()) k[l] = v;
			return k;
		}
		// what the player sees: always the phenotype; the exact genotype once known (offspring / pedigree / Stockman's Eye)
		json GeneView(const Catalog& cat, const FarmAnimal& f, const AnimalState& a, bool eye)
		{
			json out = json::array();
			auto& names = JO(JO(T(cat), "genes"), "names");
			auto& rare = JO(f.raw, "rare");
			for (auto& l : Loci()) {
				auto g = Gene(a, l.c_str());
				bool known = eye || Known(a, l.c_str());
				std::string name = JS(names, l.c_str(), l), text;
				if (l == "A") name = JS(rare, "name", name);
				{
					bool expr = g.size() == 2 && g[0] == g[1] && std::islower(static_cast<unsigned char>(g[0]));
					if (expr) { text = "yes"; known = true; }
					else if (known) text = CountUpper(g, l[0]) == 1 ? "carrier" : "no";
					else text = "?";
				}
				out.push_back({ { "locus", l }, { "name", name }, { "text", text }, { "known", known }, { "genotype", known ? g : std::string() } });
			}
			return out;
		}

		// ------------------------------------------------------------------------------------------ talents
		std::string Roman(int l) { static const char* r[] = { "", "I", "II", "III", "IV", "V" }; return r[std::clamp(l, 0, 5)]; }
		std::string TalentNames(const Catalog& cat, const json& t)
		{
			std::string out;
			for (auto& d : TalentList(cat))
				if (int l = TalentLevel(t, JS(d, "id")); l > 0) out += (out.empty() ? "" : ", ") + JS(d, "name") + " " + Roman(l);
			return out;
		}
		json TalentView(const Catalog& cat, const json& t)
		{
			json out = json::array();
			for (auto& d : TalentList(cat)) {
				int l = TalentLevel(t, JS(d, "id"));
				if (l <= 0) continue;
				double v = l * JNum(d, "per", 0.0) * JNum(d, "show", 100.0);
				auto   text = JS(d, "text"), num = std::abs(v - std::round(v)) < 0.01 ? std::format("{:.0f}", v) : std::format("{:.1f}", v);
				if (auto p = text.find("{n}"); p != std::string::npos) text.replace(p, 3, num);
				out.push_back({ { "id", JS(d, "id") }, { "name", JS(d, "name") }, { "short", JS(d, "short", JS(d, "name")) }, { "level", l }, { "roman", Roman(l) }, { "text", text } });
			}
			return out;
		}
		// n different random talents, level 1..maxLevel
		json RollTalents(const Catalog& cat, int n, int maxLevel)
		{
			std::vector<std::string> ids;
			for (auto& d : TalentList(cat)) ids.push_back(JS(d, "id"));
			json t = json::object();
			for (; n > 0 && !ids.empty(); --n) {
				int k = Rng::Range(0, static_cast<int>(ids.size()) - 1);
				t[ids[k]] = Rng::Range(1, (std::max)(1, maxLevel));
				ids.erase(ids.begin() + k);
			}
			return t;
		}
		json OrderTalents(const Catalog& cat) { return RollTalents(cat, Rng::Chance(JNum(JO(T(cat), "talents"), "orderChance", 0.35)) ? 1 : 0, 1); }
		// both parents: safe, equal levels may rise by one, unequal ones toss for the higher; one parent: half the young; rarely a new one
		json InheritTalents(const Catalog& cat, const json& m, const json& f, double newMult)
		{
			auto& D = JO(T(cat), "talents");
			int   top = JI(D, "maxLevel", 5);
			std::vector<std::pair<int, std::string>> got;
			std::vector<std::string> fresh;
			for (auto& d : TalentList(cat)) {
				auto id = JS(d, "id");
				int  a = TalentLevel(m, id), b = TalentLevel(f, id), l = 0;
				if (a > 0 && b > 0) l = a == b ? (std::min)(top, a + (Rng::Chance(JNum(D, "sameUp", 0.25)) ? 1 : 0)) : Rng::Chance(0.5) ? a : b;
				else if (a + b > 0) l = Rng::Chance(JNum(D, "single", 0.5)) ? a + b : 0;
				else fresh.push_back(id);
				if (l > 0) got.emplace_back(l * 10 + Rng::Range(0, 9), id);   // last digit: random order among equal levels
			}
			std::sort(got.rbegin(), got.rend());
			std::size_t cap = static_cast<std::size_t>((std::max)(1, JI(D, "max", 3)));
			if (got.size() > cap) got.resize(cap);
			json t = json::object();
			for (auto& [l, id] : got) t[id] = l / 10;
			if (got.size() < cap && !fresh.empty() && Rng::Chance(JNum(D, "newChance", 0.06) * newMult)) t[fresh[Rng::Range(0, static_cast<int>(fresh.size()) - 1)]] = 1;
			return t;
		}
		// the same rules as text, shown before pairing
		json TalentChances(const Catalog& cat, const json& m, const json& f)
		{
			auto& D = JO(T(cat), "talents");
			int   top = JI(D, "maxLevel", 5), up = static_cast<int>(std::lround(JNum(D, "sameUp", 0.25) * 100.0)), one = static_cast<int>(std::lround(JNum(D, "single", 0.5) * 100.0));
			json  out = json::array();
			for (auto& d : TalentList(cat)) {
				int a = TalentLevel(m, JS(d, "id")), b = TalentLevel(f, JS(d, "id"));
				if (a + b == 0) continue;
				std::string text = a == 0 || b == 0 ? std::format("{}% {}", one, Roman(a + b)) :
				                   a != b           ? std::format("50% {}, 50% {}", Roman((std::max)(a, b)), Roman((std::min)(a, b))) :
				                   a >= top         ? std::format("100% {}", Roman(a)) :
				                                      std::format("{}% {}, {}% {}", up, Roman(a + 1), 100 - up, Roman(a));
				out.push_back({ { "name", JS(d, "name") }, { "text", text } });
			}
			return out;
		}

		// ------------------------------------------------------------------------------------------ ext init / migration
		std::string NewName(const Catalog& cat, const State& st, const FarmAnimal& f, const std::string& sex)
		{
			std::vector<std::string> pool;
			for (auto& n : JA(JO(f.raw, "names"), sex.c_str()))
				if (n.is_string()) pool.push_back(n.get<std::string>());
			if (pool.empty())
				if (auto it = cat.husbandry.names.find(f.id); it != cat.husbandry.names.end()) pool = it->second;
			std::vector<std::string> free;
			for (auto& nm : pool) {
				bool used = false;
				for (auto& a : st.animals) used |= a.name == nm;
				if (!used) free.push_back(nm);
			}
			if (!free.empty()) return free[Rng::Range(0, static_cast<int>(free.size()) - 1)];
			return std::format("{} {}", SexLabel(f, sex), st.animalSeq + 1);
		}

		void EnsureExt(const Catalog& cat, AnimalState& a)
		{
			if (!a.ext.contains("talents")) {   // 13.12.: animals of older saves keep their old genes as talents
				json t = json::object();
				if (int q = CountUpper(Gene(a, "Q"), 'Q')) t["fine_taste"] = q;
				if (int y = CountUpper(Gene(a, "Y"), 'Y')) t["generous"] = y;
				if (int r = CountUpper(Gene(a, "R"), 'R')) t["easygoing"] = r;
				a.ext["talents"] = t;
			}
			if (a.ext.contains("sex")) return;
			auto f = Find(cat, a.type);
			a.ext["sex"] = "f";   // old saves: every animal was a producing female
			a.ext["grade"] = 2;
			a.ext["happy"] = JNum(JO(T(cat), "happiness"), "start", 60.0);
			a.ext["genes"] = RandomGenes(JO(JO(T(cat), "genes"), "orderFreq"));
			a.ext["known"] = json::object();
			a.ext["gen"] = 1;
			a.ext["bornAt"] = a.boughtAt;
			a.ext["adultAt"] = 0.0;
			(void)f;
			(void)cat;
		}

		AnimalState NewAnimal(const Catalog& cat, State& st, const FarmAnimal& f, const std::string& sex, int grade, const json& genes, double now)
		{
			AnimalState a;
			a.uid = std::format("a{}", ++st.animalSeq);
			a.type = f.id;
			a.boughtAt = a.lastTick = now;
			a.ext["sex"] = HasGenetics(f) ? sex : "f";
			a.name = NewName(cat, st, f, JS(a.ext, "sex"));
			a.ext["grade"] = std::clamp(grade, 1, kStars);
			a.ext["happy"] = JNum(JO(T(cat), "happiness"), "start", 60.0);
			a.ext["genes"] = genes;
			a.ext["talents"] = json::object();
			a.ext["known"] = json::object();
			a.ext["gen"] = 1;
			a.ext["bornAt"] = now;
			a.ext["adultAt"] = 0.0;
			return a;
		}

		std::string Stars(int n)
		{
			std::string s;
			for (int i = 0; i < n; ++i) s += "â";
			return s;
		}

		int RollOrderGrade(const Catalog& cat)
		{
			std::vector<double> w;
			for (auto& x : JA(JO(T(cat), "grade"), "orderWeights")) w.push_back(x.is_number() ? x.get<double>() : 0.0);
			int i = Rng::Weighted(w);
			return i < 0 ? 1 : i + 1;
		}

		// ------------------------------------------------------------------------------------------ prices (13.12. user: living animals cost gold, a lot of it)
		int PriceGold(const FarmAnimal& f, const std::string& sex)
		{
			auto& p = JO(f.raw, "priceGold");
			return JI(p, sex.c_str(), JI(p, "f", 50));
		}

		// ------------------------------------------------------------------------------------------ trough (per stable)
		StarCounts Trough(const State& st, const std::string& housing)
		{
			StarCounts c{};
			auto&      t = JA(JO(st.farm, "troughs"), housing.c_str());
			for (std::size_t i = 0; i < kStars && i < t.size(); ++i) c[i] = t[i].is_number() ? (std::max)(0, t[i].get<int>()) : 0;
			return c;
		}
		void SetTrough(State& st, const std::string& housing, const StarCounts& c) { Sub(st.farm, "troughs")[housing] = c; }
		int  Total(const StarCounts& c)
		{
			int n = 0;
			for (auto v : c) n += v;
			return n;
		}
		double NeedPerDay(const Catalog& cat, const State& st, const std::string& housing, double now)
		{
			double n = 0.0;
			for (auto& a : st.animals) {
				auto f = Find(cat, a.type);
				if (!f || f->housing != housing) continue;
				double need = (f->feedPerDay + (a.ration ? f->rationExtraFeed : 0.0)) * (1.0 - Talent(cat, a, "small_eater"));
				n += IsYoung(a, now) ? need * 0.5 : need;
			}
			return n;
		}
		// takes n units from the trough (lowest stars first); average star, 0 = not enough
		double TakeTrough(State& st, const std::string& housing, int n)
		{
			if (n <= 0) return -1.0;
			auto c = Trough(st, housing);
			if (Total(c) < n) return 0.0;
			double sum = 0.0;
			int    left = n;
			for (int s = 0; s < kStars && left > 0; ++s) {
				int k = (std::min)(left, c[s]);
				c[s] -= k;
				left -= k;
				sum += (s + 1) * k;
			}
			SetTrough(st, housing, c);
			return sum / n;
		}

		// takes n units of a pantry item, lowest stars first (pond feed)
		double TakeStock(State& st, int n, const std::string& id)
		{
			if (n <= 0) return -1.0;
			if (State::Total(st.stock, id) < n) return 0.0;
			double starSum = 0.0;
			int    left = n;
			for (int s = 1; s <= kStars && left > 0; ++s) {
				int k = (std::min)(left, State::Count(st.stock, id, s));
				if (k > 0) {
					State::Remove(st.stock, id, s, k);
					starSum += s * k;
					left -= k;
				}
			}
			State::Prune(st.stock);
			return starSum / n;
		}

		// ------------------------------------------------------------------------------------------ star formulas
		double ProductMu(const Catalog& cat, const Effects& fx, const FarmAnimal& f, const AnimalState& a, double feedStar, bool hungry, bool cold, double buffMu)
		{
			auto& m = JO(T(cat), "mu");
			double mu = JNum(m, "base", 0.9) + JNum(m, "perFeedStar", 0.4) * (feedStar - 1.0) + JNum(m, "perHappy100", 0.8) * HappyOf(a) / 100.0 +
			            JNum(m, "perGrade", 0.3) * (GradeOf(a) - 1) + Num(fx, "housingQualityBonus") + Talent(cat, a, "fine_taste") +
			            (SunExpressed(a) ? JNum(m, "sun", 0.1) : 0.0) + buffMu;
			if (hungry) mu -= JNum(T(cat), "hungryMuPenalty", 0.5);
			if (cold) mu -= cat.husbandry.coldMuPenalty;
			(void)f;
			return mu;
		}
		double MeatShare(const Catalog& cat, const FarmAnimal& f, const AnimalState& a)
		{
			double span = (std::max)(1.0, cat.husbandry.maxFatten - f.slaughterFatten);
			return std::clamp((a.fatten - f.slaughterFatten) / span, 0.0, 1.0);
		}
		// 13.12. (user): meat of old animals loses stars
		double AgeMeatMu(const Catalog& cat, const AnimalState& a)
		{
			auto  stage = LifeStage(cat, a, Game::GameHours());
			auto& LR = JO(T(cat), "lifeRules");
			return stage == "old" ? JNum(LR, "oldMeatMu", -0.8) : stage == "getting on" ? JNum(LR, "agingMeatMu", -0.3) : 0.0;
		}
		double MeatMu(const Catalog& cat, const Effects& fx, const FarmAnimal& f, const AnimalState& a)
		{
			auto& m = JO(T(cat), "mu");
			auto& t = JO(T(cat), "meat");
			double pen = (std::min)(JNum(t, "maxHungryPenalty", 0.6), JNum(t, "perHungryDay", 0.15) * HungryRecent(a, 10));
			return JNum(t, "base", 0.8) + JNum(m, "perFeedStar", 0.4) * (AvgFeed(a) - 1.0) + JNum(m, "perHappy100", 0.8) * AvgHappy(a) / 100.0 +
			       JNum(m, "perGrade", 0.3) * (GradeOf(a) - 1) + Num(fx, "housingQualityBonus") + Talent(cat, a, "fine_taste") +
			       JNum(t, "perFatten", 0.5) * MeatShare(cat, f, a) - pen + AgeMeatMu(cat, a);
		}
		double Sigma(const Catalog& cat) { return JNum(JO(T(cat), "mu"), "sigma", 0.6); }

		bool ButcherReady(const FarmAnimal& f, const AnimalState& a, double now) { return !f.drops.empty() && !IsYoung(a, now) && a.fatten + 1e-6 >= f.slaughterFatten; }

		// ------------------------------------------------------------------------------------------ locking + results
		struct Lock
		{
			std::shared_ptr<const Catalog> cat;
			State&                         st;
			std::scoped_lock<std::recursive_mutex> l;
			Effects                        fx;
			double                         now;
			Lock() :
				cat(Data::Get()), st(State::Get()), l(st.lock), fx(Rules::ComputeEffects(*cat, st)), now(Game::GameHours())
			{
				Garden::AdvanceAll(*cat, st, now);  // settles plots and animals
			}
		};

		json Result(bool ok, std::vector<std::string> msgs, double minutes = 0.0)
		{
			return { { "ok", ok }, { "messages", msgs }, { "minutes", std::round(minutes) } };
		}

		void Finish(Lock& c, double minutes)
		{
			c.st.Touch();
			Rules::SyncGlobals(*c.cat, c.st);
			if (minutes > 0.0) Game::AdvanceMinutes(minutes);
			Garden::QueueSync();
		}

		AnimalState* Get(State& st, const std::string& uid)
		{
			for (auto& a : st.animals)
				if (a.uid == uid) return &a;
			return nullptr;
		}

		void XP(const Catalog& cat, State& st, double xp)
		{
			if (xp > 0.0) Rules::AddXP(cat, st, Skill::kHusbandry, xp, true);
		}

		// disable now, delete 3 s later: deleting a moving creature at once crashed in the boss code (its movement job still held it)
		void RemoveCreature(RE::TESObjectREFR* ref)
		{
			RE::ObjectRefHandle h = ref->CreateRefHandle();
			ref->Disable();
			std::thread([h]() {
				std::this_thread::sleep_for(std::chrono::milliseconds(3000));
				SafeTask("farm remove", [h]() {
					if (auto x = h.get(); x && x->IsDisabled()) x->SetDelete(true);
				});
			}).detach();
		}
		void RemoveRef(std::uint32_t id)
		{
			if (!id) return;
			SafeTask("husbandry", [id] {
				auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
				if (!r || r->IsDeleted()) return;
				RemoveCreature(r);
			});
		}

		// gold is taken on the game thread; what is already promised but not yet taken counts as spent (two quick orders)
		std::atomic<int> g_goldDue{ 0 };
		int PlayerGold()
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			auto gold = RE::TESForm::LookupByID<RE::TESBoundObject>(0x0000000F);
			if (!pc || !gold) return 0;
			// not Actor::GetGoldAmount: it reads the default object table with the wrong layout on 1.5.97 and crashes
			int have = pc->GetInventoryCounts([gold](RE::TESBoundObject& o) { return &o == gold; })[gold];
			return (std::max)(0, have - g_goldDue.load());
		}
		bool PayGold(int n)
		{
			if (n <= 0) return true;
			if (PlayerGold() < n) return false;
			g_goldDue += n;
			SafeTask("husbandry pay", [n] {
				auto pc = RE::PlayerCharacter::GetSingleton();
				auto gold = RE::TESForm::LookupByID<RE::TESBoundObject>(0x0000000F);
				if (pc && gold) pc->RemoveItem(gold, n, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
				g_goldDue -= n;
				logger::info("husbandry: player paid {} gold", n);
			});
			return true;
		}

		void GiveGold(int n)
		{
			if (n <= 0) return;
			SafeTask("husbandry gold", [n] {
				auto pc = RE::PlayerCharacter::GetSingleton();
				auto gold = RE::TESForm::LookupByID<RE::TESBoundObject>(0x0000000F);
				if (pc && gold) pc->AddObjectToContainer(gold, nullptr, n, nullptr);
			});
		}

		void AddMemorial(const Catalog& cat, State& st, const FarmAnimal& f, const AnimalState& a, const std::string& cause, double now)
		{
			auto& m = st.farm["memorial"];
			if (!m.is_array()) m = json::array();
			m.push_back({ { "name", DisplayName(f, a) }, { "type", TypeLabel(f, a, now) }, { "born", (std::max)(1, Day(JNum(a.ext, "bornAt", a.boughtAt)) + 1) },
				{ "died", Day(now) + 1 }, { "produce", JI(a.ext, "produce", 0) }, { "productName", f.product.empty() ? std::string{} : cat.ItemName(f.product) },
				{ "cause", cause }, { "legendary", IsLegendary(a) } });
			while (m.size() > 60) m.erase(m.begin());
		}

		void TickPond(const Catalog& cat, State& st, double now);
		void Deliver(const Catalog& cat, State& st, const Effects& fx, double now);
		void Births(const Catalog& cat, State& st, const Effects& fx, double now);
	}

	namespace
	{
		const json& LifeOf(const Catalog& cat, const std::string& type) { return JO(JO(T(cat), "life"), type.c_str()); }
		std::string LifeStage(const Catalog& cat, const AnimalState& a, double at)
		{
			auto&  L = LifeOf(cat, a.type);
			double o = JNum(L, "oldDays", 0.0), age = AgeDays(a, at);
			if (o <= 0.0) return "";
			if (age >= o) return "old";
			if (age >= o * JNum(JO(T(cat), "lifeRules"), "agingFrom", 0.8)) return "getting on";
			return "prime";
		}
	}

	// ================================================================================================ daily settlement
	// 19.12.: "Hire a stablehand" (needs house_5, 400 gold + 20 gold/day wage) was bought and paid but did nothing. Once per game day he
	// refills every stable trough from the pantry (cheapest feed first, up to the normal trough size) and puts the animal products into
	// storage. Costs the player no game time.
	static void StablehandDay(const Catalog& cat, State& st, double now)
	{
		if (!st.upgrades.contains("hire_stablehand")) return;
		int   day = static_cast<int>(std::floor(now / 24.0));
		auto& fl = st.flags["stablehandDay"];
		if (fl.is_number() && fl.get<int>() >= day) return;
		fl = day;
		std::set<std::string> hs;
		for (auto& f : cat.farm)
			if (!f.housing.empty() && StableBuilt(cat, st, f.housing)) hs.insert(f.housing);
		int   fed = 0, got = 0;
		auto& id = cat.husbandry.feedItem;
		for (auto& h : hs) {
			if (id.empty()) break;
			double perDay = NeedPerDay(cat, st, h, now);
			if (perDay <= 0.0) continue;
			int  cap = (std::max)(3, static_cast<int>(std::ceil(perDay * JNum(JO(T(cat), "trough"), "days", 7.0))));
			auto tr = Trough(st, h);
			int  room = cap - Total(tr);
			for (int s = 1; s <= kStars && room > 0; ++s) {
				int n = (std::min)(room, State::Count(st.stock, id, s));
				if (n <= 0) continue;
				State::Remove(st.stock, id, s, n);
				tr[s - 1] += n;
				room -= n;
				fed += n;
			}
			SetTrough(st, h, tr);
		}
		State::Prune(st.stock);
		for (auto& a : st.animals) {
			auto f = Find(cat, a.type);
			if (!f) continue;
			for (int s = 0; s < kStars; ++s)
				if (a.basket[s] > 0 && !f->product.empty()) {
					Rules::AddGathered(cat, st, f->product, s + 1, a.basket[s]);
					got += a.basket[s];
					a.ext["produce"] = JI(a.ext, "produce", 0) + a.basket[s];
					a.basket[s] = 0;
				}
			for (auto& [eid, arr] : Sub(a.ext, "extra").items()) {
				if (!arr.is_array()) continue;
				for (int s = 0; s < kStars && s < static_cast<int>(arr.size()); ++s) {
					int n = arr[s].get<int>();
					if (n <= 0) continue;
					Rules::AddGathered(cat, st, eid, s + 1, n);
					got += n;
					arr[s] = 0;
				}
			}
		}
		logger::info("husbandry: stablehand day {}: {} stable(s), filled troughs +{}, collected {}", day, hs.size(), fed, got);
		if (fed > 0 || got > 0) {
			Game::Notify(std::format("Your stablehand filled the troughs (+{}) and collected {} animal products.", fed, got));
		}
	}

	void Tick(const Catalog& cat, State& st, const Effects& fx, double now)
	{
		TickPond(cat, st, now);
		StablehandDay(cat, st, now);
		auto& t = cat.husbandry;
		auto& R = T(cat);
		auto& hap = JO(R, "happiness");
		auto& prod = JO(R, "production");
		double housingBonus = Num(fx, "housingQualityBonus");
		int    bloom = -1;
		double keeper = Skills::RankOf(st, "gentle_keeper") > 0 ? Skills::Val("gentle_keeper", "happyPerDay", 2.0) : 0.0;
		double comfort = 0.0;
		for (auto& [up, v] : JO(hap, "comfort").items())
			if (st.upgrades.contains(up) && v.is_number()) comfort = (std::max)(comfort, v.get<double>());
		for (auto& a : st.animals) {
			auto f = Find(cat, a.type);
			if (!f) continue;
			EnsureExt(cat, a);
			if (a.lastTick < -1.0e7 || a.lastTick > now + 1.0) a.lastTick = now;   // early saves: game hours can be small or (debug) negative
			int days = static_cast<int>(std::floor((now - a.lastTick) / 24.0));
			if (days <= 0) continue;
			int  simulate = (std::min)(days, 60);
			bool full = CountIn(cat, st, f->housing) >= Capacity(cat, fx, f->housing);
			auto pasture = PastureFor(cat, fx, f->housing);   // economy block 11.12.: grazing = mood + product bonus
			double company = 0.0;   // talent "Good Company" of the stable mates
			for (auto& b : st.animals)
				if (b.uid != a.uid)
					if (auto g = Find(cat, b.type); g && g->housing == f->housing) company += Talent(cat, b, "good_company");
			company = (std::min)(company, JNum(JO(R, "talents"), "companyMax", 6.0));
			double pastureComfort = PastureNum(pasture, "comfort", 0.0), pastureProduct = PastureNum(pasture, "productMult", 1.0);
			for (int d = 0; d < simulate; ++d) {
				double dayAt = a.lastTick + (d + 1) * 24.0;
				bool   young = a.ext.contains("adultAt") && JNum(a.ext, "adultAt", -1.0e9) > dayAt;
				double star = 3.0, happy = HappyOf(a), dh = 0.0;
				bool   fed = true, hungry = false;
				if (f->feedPerDay > 0.0) {
					double need = (f->feedPerDay + (a.ration ? f->rationExtraFeed : 0.0)) * (young ? 0.5 : 1.0) * (1.0 - Talent(cat, a, "small_eater"));
					a.feedOwed += need;
					int    units = static_cast<int>(std::floor(a.feedOwed + 1e-9));
					double got = TakeTrough(st, f->housing, units);
					if (got == 0.0) {
						fed = false;
						a.feedOwed = (std::min)(a.feedOwed, need);
					} else {
						a.feedOwed -= (std::max)(0, units);
						star = got > 0.0 ? got : (a.feedHistory.empty() ? 1.0 : a.feedHistory.back());
					}
				}
				hungry = !fed;
				// winter (seasons mode): straw bedding, or a Frostclover buff
				bool cold = false;
				if (f->beddingPerDay > 0.0) {
					auto season = Seasons::At(dayAt);
					if (!season.empty() && cat.garden.frostSeasons.contains(season) && !BuffActive(st, f->housing, "feed_frost_clover", dayAt)) {
						int need = Rng::RandomRound(f->beddingPerDay);
						if (need > 0) {
							if (State::Total(st.stock, t.beddingItem) >= need) {
								for (int s = 1; s <= kStars && need > 0; ++s) {
									int k = (std::min)(need, State::Count(st.stock, t.beddingItem, s));
									if (k > 0) {
										State::Remove(st.stock, t.beddingItem, s, k);
										need -= k;
									}
								}
								State::Prune(st.stock);
							} else {
								cold = true;
								a.coldDays++;
								a.ext["coldDay"] = Day(dayAt);
							}
						}
					}
				}
				// mood
				double robust = (std::max)(0.2, 1.0 - Talent(cat, a, "easygoing"));
				if (fed && f->feedPerDay > 0.0) {
					dh += JNum(hap, "fed", 4.0);
					if (star + 1e-6 >= JNum(hap, "goodFeedStar", 3.0)) dh += JNum(hap, "goodFeed", 2.0);
				}
				if (f->feedPerDay <= 0.0) dh += 1.0;   // bees: content with the flowers
				if (hungry) dh += JNum(hap, "hungry", -12.0) * robust;
				if (cold) dh += JNum(hap, "cold", -8.0) * robust;
				if (full) dh += JNum(hap, "full", -1.0) * robust;
				dh += comfort + keeper + pastureComfort + company;
				if (dh <= 0.0 && !hungry && !cold) dh += happy > 50.0 ? -JNum(hap, "drift", 2.0) : JNum(hap, "drift", 2.0);
				happy = std::clamp(happy + dh, 0.0, 100.0);
				a.ext["happy"] = happy;
				PushHist(a.ext, "hh", happy, 10);
				PushHist(a.ext, "hu", hungry ? 1 : 0, 10);
				if (hungry) a.hungryDays++;
				// 13.12. (user): illness and old age (farm animals with genetics; not the beehives)
				double lifeMult = 1.0;
				if (HasGenetics(*f) && !young) {
					auto& IL = JO(R, "illness");
					bool  old = IsOld(cat, a, dayAt);
					if (auto ill = IllOf(a); !ill.empty()) {
						auto&  I = JO(IL, ill.c_str());
						double sick = (dayAt - JNum(a.ext, "illSince", dayAt)) / 24.0;
						happy = std::clamp(happy + JNum(I, "mood", -2.0), 0.0, 100.0);
						a.ext["happy"] = happy;
						lifeMult *= JNum(I, "productMult", 0.5);
						if (JNum(I, "deadlyAfter", 0.0) > 0.0 && sick > JNum(I, "deadlyAfter", 0.0) && Rng::Chance(JNum(I, "deathDaily", 0.1) * (old ? 1.5 : 1.0))) {
							a.ext["diedOf"] = JS(I, "name", "an illness");
							a.ext["diedAt"] = dayAt;
							break;
						}
					} else {
						for (auto& [id, I] : IL.items()) {
							auto when = JS(I, "when");
							bool cond = when == "cold" ? cold : when == "lowfeed" ? (hungry || (fed && f->feedPerDay > 0.0 && star <= 1.5)) : true;
							if (!cond) continue;
							double ch = JNum(I, "chance", 0.0) * (old ? JNum(JO(R, "lifeRules"), "oldIllMult", 1.5) : 1.0) * (1.0 - 0.5 * Talent(cat, a, "easygoing"));
							if (Rng::Chance(ch)) {
								a.ext["ill"] = id;
								a.ext["illSince"] = dayAt;
								Game::Notify(std::format("{} has fallen ill: {}.", a.name, JS(I, "name", id)));
								break;
							}
						}
					}
					if (old) {
						auto&  L = LifeOf(cat, a.type);
						auto&  LR = JO(R, "lifeRules");
						double o = JNum(L, "oldDays", 0.0), mx = (std::max)(o + 1.0, JNum(L, "maxDays", o + 30.0)), age = AgeDays(a, dayAt);
						lifeMult *= JNum(LR, "oldProductMult", 0.6);
						double pDie = age >= mx ? 1.0 : JNum(LR, "deathMaxDaily", 0.08) * std::pow((age - o) / (mx - o), JNum(LR, "deathCurve", 2.0));
						if (Rng::Chance(pDie)) {
							a.ext["diedOf"] = "old age";
							a.ext["diedAt"] = dayAt;
							break;
						}
					}
				}
				if (f->feedPerDay > 0.0 && fed) {
					a.feedHistory.push_back(star);
					while (static_cast<int>(a.feedHistory.size()) > t.feedHistoryDays) a.feedHistory.erase(a.feedHistory.begin());
				}
				// fattening (both sexes; young animals grow instead)
				if (f->fattenPerDay > 0.0 && !young) {
					if (hungry) a.fatten = (std::max)(0.0, a.fatten - t.unfedFattenLoss * robust);
					else if (cold) a.fatten = (std::max)(0.0, a.fatten - t.coldFattenLoss * robust);
					else {
						double gain = a.ration ? f->fattenRation : f->fattenPerDay;
						if (SexOf(a) == "m") gain *= JNum(R, "maleFattenMult", 1.25);
						gain *= 1.0 + Talent(cat, a, "fast_grower");
						gain *= 0.8 + 0.4 * happy / 100.0;
						gain *= BuffNum(cat, st, f->housing, "fattenMult", 1.0, dayAt);
						a.fatten = (std::min)(t.maxFatten, a.fatten + gain);
					}
				}
				if (young) continue;
				// products: the main product only from females (bees: every hive)
				double happyFactor = JNum(prod, "happyBase", 0.6) + JNum(prod, "happyPer100", 0.6) * happy / 100.0;
				double feedFactor = hungry ? JNum(R, "hungryProductMult", 0.4) : 1.0;
				double buffMu = BuffNum(cat, st, f->housing, "mu", 0.0, dayAt);
				bool   female = SexOf(a) == "f" || !HasGenetics(*f) || JB(f->raw, "productBothSexes", false);   // rabbits: manure from every animal
				if (!f->product.empty() && f->productPerDay > 0.0 && female) {
					double perDay = f->productPerDay, mu;
					if (f->feedPerDay <= 0.0) {  // beehive: flowers in the garden instead of feed
						if (bloom < 0) bloom = BloomingBeds(cat, st);
						perDay *= (std::min)(1.5, 1.0 + 0.1 * bloom);
						mu = t.honeyMuBase + (std::min)(t.honeyMaxBloom, t.honeyPerBed * bloom) + housingBonus;
					} else {
						perDay *= happyFactor * feedFactor * (1.0 + Talent(cat, a, "generous")) * pastureProduct * lifeMult;
						mu = ProductMu(cat, fx, *f, a, star, hungry, cold, buffMu);
					}
					if (cold) perDay *= t.coldProductMult;
					a.productOwed += perDay;
					int  cap = static_cast<int>(std::ceil(f->productPerDay * t.basketDays));
					auto& rare = JO(f->raw, "rare");
					double share = RareExpressed(a) ? JNum(rare, "share", 0.0) : 0.0;
					auto   rareId = JS(rare, "product");
					while (a.productOwed >= 1.0) {
						a.productOwed -= 1.0;
						int total = 0;
						for (auto v : a.basket) total += v;
						if (total >= cap) break;  // basket full: nothing more is produced
						int s = Rng::RollStar(mu, f->feedPerDay <= 0.0 ? t.productSigma : Sigma(cat)) - 1;
						if (share > 0.0 && !rareId.empty() && Rng::Chance(share)) {
							auto& ex = Sub(a.ext, "extra")[rareId];
							if (!ex.is_array() || ex.size() != kStars) ex = json::array({ 0, 0, 0, 0, 0 });
							ex[s] = ex[s].get<int>() + 1;
						} else a.basket[s]++;
					}
					a.productOwed = (std::min)(a.productOwed, 1.0);
				}
				// per-day rare finds (pig: Truffle Snout) for both sexes, legendary products
				auto addExtra = [&](const std::string& id, double perDay, const char* owedKey) {
					if (id.empty() || perDay <= 0.0) return;
					double owed = JNum(a.ext, owedKey, 0.0) + perDay;
					auto&  ex = Sub(a.ext, "extra")[id];
					if (!ex.is_array() || ex.size() != kStars) ex = json::array({ 0, 0, 0, 0, 0 });
					while (owed >= 1.0) {
						owed -= 1.0;
						int n = 0;
						for (auto& v : ex) n += v.get<int>();
						if (n >= 7) break;
						int s = Rng::RollStar(ProductMu(cat, fx, *f, a, star, hungry, cold, buffMu) + 0.5, Sigma(cat)) - 1;
						ex[s] = ex[s].get<int>() + 1;
					}
					a.ext[owedKey] = (std::min)(owed, 1.0);
				};
				auto& rare = JO(f->raw, "rare");
				if (RareExpressed(a) && JNum(rare, "perDay", 0.0) > 0.0) addExtra(JS(rare, "product"), JNum(rare, "perDay", 0.0) * happyFactor * feedFactor, "rareOwed");
				if (IsLegendary(a)) {
					auto& L = JO(f->raw, "legendary");
					double every = (std::max)(1.0, JNum(L, "everyDays", 4.0));
					double per = fed ? 1.0 / every : 0.0;
					if (Skills::RankOf(st, "living_legend") > 0) per *= Skills::Val("living_legend", "productMult", 1.1);
					addExtra(JS(L, "product"), per, "legOwed");
				}
			}
			a.lastTick += days * 24.0;
			st.Touch();
		}
		// 13.12.: animals that died (old age / illness) - memorial, creature away, a short notice
		for (auto it = st.animals.begin(); it != st.animals.end();) {
			if (!it->ext.contains("diedOf")) { ++it; continue; }
			auto f = Find(cat, it->type);
			std::string why = JS(it->ext, "diedOf");
			if (f) AddMemorial(cat, st, *f, *it, why == "old age" ? "old age" : "illness: " + why, JNum(it->ext, "diedAt", now));
			Game::Notify(why == "old age" ? std::format("{} has died of old age.", it->name) : std::format("{} has died of {}.", it->name, why));
			logger::info("husbandry: {} ({}) died - {}", it->name, it->type, why);
			RemoveRef(it->ref);
			it = st.animals.erase(it);
			st.Touch();
		}
		Deliver(cat, st, fx, now);
		Births(cat, st, fx, now);
	}

	namespace
	{
		// ------------------------------------------------------------------------------------------ order board deliveries
		void Deliver(const Catalog& cat, State& st, const Effects& fx, double now)
		{
			auto& orders = st.farm["orders"];
			if (!orders.is_array()) { orders = json::array(); return; }
			std::vector<std::string> msgs;
			for (auto it = orders.begin(); it != orders.end();) {
				double due = JNum(*it, "dueAt", 0.0);
				auto   f = Find(cat, JS(*it, "type"));
				if (!f) { it = orders.erase(it); continue; }
				if (due > now || CountIn(cat, st, f->housing) >= Capacity(cat, fx, f->housing)) { ++it; continue; }
				auto sex = JS(*it, "sex", "f");
				auto a = NewAnimal(cat, st, *f, sex, RollOrderGrade(cat), RandomGenes(JO(JO(T(cat), "genes"), "orderFreq")), due);
				a.ext["talents"] = OrderTalents(cat);
				a.lastTick = due;
				// Q (incomplete dominance) and the visible phenotypes are known; carriers are not
				st.animals.push_back(a);
				auto h = cat.husbandry.housing.find(f->housing);
				msgs.push_back(std::format("{} the {} was delivered to your {}.", a.name, SexLabel(*f, JS(a.ext, "sex", "f")), h != cat.husbandry.housing.end() ? h->second.name : f->housing));
				Story::Emit("EV_FARM_DELIVERY", { { "type", f->id }, { "name", a.name } });
				it = orders.erase(it);
				st.Touch();
			}
			for (auto& m : msgs) Game::Notify(m);
		}

		// ------------------------------------------------------------------------------------------ births
		int RollChildGrade(const Catalog& cat, const State& st, const AnimalState& m, const json& sire, const std::string& housing, int nQ, double at)
		{
			auto& g = JO(T(cat), "grade");
			int    gm = GradeOf(m), gf = std::clamp(JI(sire, "grade", 2), 1, kStars);
			double mean = (gm + gf) / 2.0;
			int    base = static_cast<int>(std::floor(mean));
			if (mean - base > 0.25 && Rng::Chance(0.5)) ++base;
			double H = (AvgHappy(m) + JNum(sire, "happy", AvgHappy(m))) / 2.0;
			double F = (AvgFeed(m) + JNum(sire, "feed", AvgFeed(m))) / 2.0;
			double skill = Skills::RankOf(st, "fine_lineage") > 0 ? Skills::Val("fine_lineage", "gradeUp", 0.06) : 0.0;
			double buff = BuffNum(cat, st, housing, "gradeUp", 0.0, at);
			double up = std::clamp(JNum(g, "upBase", 0.05) + JNum(g, "upHappy", 0.15) * H / 100.0 + JNum(g, "upFeed", 0.04) * (F - 1.0) + JNum(g, "upQ", 0.03) * nQ + skill + buff, 0.0,
				JNum(g, "upMax", 0.45) + skill + buff);
			double down = std::clamp(JNum(g, "downBase", 0.30) - JNum(g, "downHappy", 0.25) * H / 100.0 - JNum(g, "downFeed", 0.04) * (F - 1.0), JNum(g, "downMin", 0.03), JNum(g, "downMax", 0.35));
			double r = Rng::Uniform();
			if (r < up) ++base;
			else if (r < up + down) --base;
			return std::clamp(base, 1, kStars);
		}

		void Births(const Catalog& cat, State& st, const Effects& fx, double now)
		{
			std::vector<AnimalState> born;
			for (auto& m : st.animals) {
				if (!m.ext.contains("dueAt")) continue;
				double due = JNum(m.ext, "dueAt", 0.0);
				if (due > now) continue;
				auto f = Find(cat, m.type);
				if (!f) { m.ext.erase("dueAt"); continue; }
				int waiting = 0;   // newborn of this round that go into the same housing
				for (auto& b : born)
					if (auto bf = Find(cat, b.type); bf && bf->housing == f->housing) ++waiting;
				int room = Capacity(cat, fx, f->housing) - CountIn(cat, st, f->housing) - waiting;
				if (room <= 0) { m.ext["waitingRoom"] = true; continue; }
				m.ext.erase("waitingRoom");
				auto& br = JO(f->raw, "breed");
				auto& lit = JA(br, "litter");
				int   n = Rng::Range(lit.size() > 0 ? lit[0].get<int>() : 1, lit.size() > 1 ? lit[1].get<int>() : 1);
				if (Skills::RankOf(st, "twin_blessing") > 0 && Rng::Chance(Skills::Val("twin_blessing", "chance", 0.10))) ++n;
				if (Rng::Chance(Talent(cat, m, "fertile"))) ++n;
				if (Rng::Chance(PastureNum(PastureFor(cat, fx, f->housing), "twinChance", 0.0))) ++n;   // economy block 11.12.: meadow
				n = (std::min)(n, room);
				json sire = JO(m.ext, "sire");
				double mut = JNum(JO(T(cat), "genes"), "mutation", 0.02) * BuffNum(cat, st, f->housing, "mutationMult", 1.0, due) *
				             (Skills::RankOf(st, "wild_strain") > 0 ? Skills::Val("wild_strain", "mult", 1.5) : 1.0);
				auto& Lg = JO(T(cat), "legendary");
				bool  nectar = BuffActive(st, f->housing, JS(Lg, "nectar", "feed_sunbloom_nectar"), due - 24.0 * JNum(Lg, "nectarDays", 3.0));
				nectar = nectar || BuffActive(st, f->housing, JS(Lg, "nectar", "feed_sunbloom_nectar"), due);
				for (int k = 0; k < n; ++k) {
					json genes = Inherit(m.ext.value("genes", json::object()), JO(sire, "genes"), mut);
					json talents = InheritTalents(cat, JO(m.ext, "talents"), JO(sire, "talents"), mut / (std::max)(0.001, JNum(JO(T(cat), "genes"), "mutation", 0.02)));
					int  grade = RollChildGrade(cat, st, m, sire, f->housing, TalentLevel(talents, "fine_taste"), due);
					auto sex = Rng::Chance(0.5) ? std::string("f") : std::string("m");
					AnimalState c = NewAnimal(cat, st, *f, sex, grade, genes, due);
					c.lastTick = due;
					c.ext["talents"] = talents;
					c.ext["happy"] = (HappyOf(m) + JNum(sire, "happy", HappyOf(m))) / 2.0;
					c.ext["gen"] = (std::max)(JI(m.ext, "gen", 1), JI(sire, "gen", 1)) + 1;
					c.ext["mother"] = m.uid;
					c.ext["motherName"] = m.name;
					c.ext["fatherName"] = JS(sire, "name", "?");
					c.ext["father"] = JS(sire, "uid");
					double mature = JNum(br, "mature", 8.0);
					if (Skills::RankOf(st, "quick_growth") > 0) mature *= Skills::Val("quick_growth", "mult", 0.7);
					mature /= 1.0 + Talent(cat, c, "fast_grower");
					c.ext["adultAt"] = due + mature * 24.0;
					// knowledge: the child's own phenotype; parents revealed by the child (Mendel)
					json known = json::object();
					for (const char* l : { "A", "S" })
						if (JS(genes, l) == std::string(2, static_cast<char>(std::tolower(l[0])))) {
							known[l] = true;
							// both parents carry at least one rare allele: a non-expressing parent is a carrier
							for (auto* p : { &m }) {
								auto& kn = Sub(p->ext, "known");
								kn[l] = true;
							}
							if (auto father = Get(st, JS(sire, "uid"))) Sub(father->ext, "known")[l] = true;
						}
					// a parent that expresses the rare trait makes every child a known carrier (or expressing)
					for (const char* l : { "A", "S" }) {
						std::string rr(2, static_cast<char>(std::tolower(l[0])));
						if (Gene(m, l) == rr || JS(JO(sire, "genes"), l) == rr) known[l] = true;
					}
					c.ext["known"] = known;
					bool legendary = false;
					if (RareExpressed(c) && SunExpressed(c) && grade >= kStars && nectar && !JO(f->raw, "legendary").empty()) {
						double ch = JNum(Lg, "chance", 0.25);
						if (IsLegendary(m) || JB(sire, "legendary", false)) ch += JNum(Lg, "parentBonus", 0.15);
						if (Skills::RankOf(st, "living_legend") > 0) ch += Skills::Val("living_legend", "chance", 0.10);
						legendary = Rng::Chance(ch);
					}
					if (legendary) c.ext["legendary"] = true;
					int upGrade = grade - (std::max)(GradeOf(m), JI(sire, "grade", 1));
					double xp = JNum(JO(T(cat), "xp"), "birth", 15.0) + (upGrade > 0 ? JNum(JO(T(cat), "xp"), "birthGradeUp", 10.0) : 0.0) +
					            (RareExpressed(c) ? JNum(JO(T(cat), "xp"), "rare", 25.0) : 0.0) + (legendary ? JNum(JO(T(cat), "xp"), "legendary", 200.0) : 0.0);
					XP(cat, st, xp * JNum(f->raw, "xpMult", 1.0));
					Game::Notify(legendary ? std::format("A legendary {} was born: {}!", JS(JO(f->raw, "legendary"), "name", f->name), DisplayName(*f, c)) :
					                         std::format("{} had a little one: {} ({}{}{}).", m.name, c.name, Stars(grade), RareExpressed(c) ? ", " + JS(JO(f->raw, "rare"), "name") : "",
					                             talents.empty() ? std::string{} : ", " + TalentNames(cat, talents)));
					Story::Emit(legendary ? "EV_FARM_LEGEND" : "EV_FARM_BIRTH", { { "type", f->id }, { "name", c.name }, { "rare", RareExpressed(c) }, { "gradeUp", upGrade > 0 } });
					born.push_back(std::move(c));
				}
				m.ext.erase("dueAt");
				m.ext.erase("sire");
				m.ext["recoverUntil"] = due + JNum(br, "recover", 6.0) * 24.0;
			}
			for (auto& c : born) st.animals.push_back(std::move(c));
			if (!born.empty()) st.Touch();
		}

		// ------------------------------------------------------------------------------------------ fish pond
		int PondCapacity(const Catalog& cat, const Effects& fx) { return static_cast<int>(Num(fx, cat.husbandry.pond.capacityKey)); }

		void TickPond(const Catalog& cat, State& st, double now)
		{
			auto& P = cat.husbandry.pond;
			for (auto& f : st.pond) {
				auto sp = P.species.find(f.species);
				if (sp == P.species.end()) continue;
				if (f.lastTick < -1.0e7 || f.lastTick > now + 1.0) f.lastTick = now;
				int days = static_cast<int>(std::floor((now - f.lastTick) / 24.0));
				if (days <= 0) continue;
				for (int d = 0; d < (std::min)(days, 60); ++d) {
					auto season = Seasons::At(f.lastTick + (d + 1) * 24.0);
					if (!season.empty() && cat.garden.frostSeasons.contains(season)) continue;  // frozen pond: no feeding, no growth
					if (f.growth >= 100.0) continue;
					f.feedOwed += P.feedPerFishDay;
					int    units = static_cast<int>(std::floor(f.feedOwed + 1e-9));
					double got = TakeStock(st, units, P.feedItem);
					if (got == 0.0) {
						f.hungryDays++;
						f.feedOwed = (std::min)(f.feedOwed, P.feedPerFishDay);
						continue;
					}
					f.feedOwed -= (std::max)(0, units);
					f.feedHistory.push_back(got > 0.0 ? got : (f.feedHistory.empty() ? 1.0 : f.feedHistory.back()));
					while (static_cast<int>(f.feedHistory.size()) > cat.husbandry.feedHistoryDays) f.feedHistory.erase(f.feedHistory.begin());
					f.growth = (std::min)(100.0, f.growth + sp->second.growthPerDay);
				}
				f.lastTick += days * 24.0;
				st.Touch();
			}
		}

		double FishMu(const Catalog& cat, const Effects& fx, const PondFishState& f)
		{
			double avg = 1.0;
			if (!f.feedHistory.empty()) {
				avg = 0.0;
				for (auto v : f.feedHistory) avg += v;
				avg /= f.feedHistory.size();
			}
			return cat.husbandry.pond.muBase + cat.husbandry.pond.muPerFeedStar * (avg - 1.0) + Num(fx, "pondQualityBonus");
		}

		// ------------------------------------------------------------------------------------------ drover
		bool DroverPresent(const Catalog& cat, const State& st, double now)
		{
			auto& D = JO(T(cat), "drover");
			if (JNum(JO(st.farm, "drover"), "forceUntil", -1.0) > now) return true;
			if (Rules::RenownRank(cat, st) < JI(D, "minRenownRank", 3)) return false;
			int every = (std::max)(1, JI(D, "everyDays", 7)), day = Day(now);
			if (((day - JI(D, "firstDay", 3)) % every + every) % every != 0) return false;
			double h = now - day * 24.0;
			auto&  hr = JA(D, "hours");
			double h0 = hr.size() > 0 ? hr[0].get<double>() : 8.0, h1 = hr.size() > 1 ? hr[1].get<double>() : 18.0;
			return h >= h0 && h < h1;
		}
		// offers of the current visit (generated once per visit day)
		json& DroverOffers(const Catalog& cat, State& st, double now)
		{
			auto& dr = Sub(st.farm, "drover");
			int   visit = JNum(dr, "forceUntil", -1.0) > now ? -1000 - Day(JNum(dr, "forceUntil", 0.0)) : Day(now);
			if (JI(dr, "visit", -99999) != visit || !dr["offers"].is_array()) {
				dr["visit"] = visit;
				json offers = json::array();
				auto& D = JO(T(cat), "drover");
				auto& n = JA(D, "offers");
				int   count = Rng::Range(n.size() > 0 ? n[0].get<int>() : 3, n.size() > 1 ? n[1].get<int>() : 5);
				std::vector<const FarmAnimal*> kinds;
				for (auto& f : cat.farm)
					if (HasGenetics(f) && !JB(f.raw, "noShop", false)) kinds.push_back(&f);
				auto& gr = JA(JO(T(cat), "grade"), "droverRange");
				for (int i = 0; i < count && !kinds.empty(); ++i) {
					auto f = kinds[Rng::Range(0, static_cast<int>(kinds.size()) - 1)];
					auto sex = Rng::Chance(0.5) ? std::string("f") : std::string("m");
					int  g = Rng::Range(gr.size() > 0 ? gr[0].get<int>() : 2, gr.size() > 1 ? gr[1].get<int>() : 4);
					json genes = RandomGenes(JO(JO(T(cat), "genes"), "droverFreq"), JNum(JO(T(cat), "genes"), "droverHomozygousChance", 0.03));
					auto& dt = JA(JO(T(cat), "talents"), "drover");
					json talents = RollTalents(cat, Rng::Range(0, dt.size() > 0 ? dt[0].get<int>() : 2), dt.size() > 1 ? dt[1].get<int>() : 2);
					int  price = static_cast<int>(std::lround(PriceGold(*f, sex) * (1.0 + JNum(JO(T(cat), "talents"), "pricePerLevel", 0.1) * TalentSum(talents)) * (1.0 + JNum(D, "gradeMult", 0.35) * (g - 2)) * JNum(D, "pedigreeMult", 1.2)));
					offers.push_back({ { "type", f->id }, { "sex", sex }, { "grade", g }, { "genes", genes }, { "talents", talents }, { "price", (std::max)(10, price) }, { "sold", false } });
				}
				dr["offers"] = offers;
			}
			return dr["offers"];
		}
		json NameIdeas(const State& st, const FarmAnimal& f, const std::string& sex)
		{
			json out = json::array();
			for (auto& n : JA(JO(f.raw, "names"), sex.c_str())) {
				if (!n.is_string()) continue;
				bool used = false;
				for (auto& a : st.animals) used |= a.name == n.get<std::string>();
				if (!used) out.push_back(n);
			}
			return out;
		}
		int SellGold(const Catalog& cat, const FarmAnimal& f, const AnimalState& a)
		{
			auto& D = JO(T(cat), "drover");
			double g = PriceGold(f, SexOf(a)) * JNum(D, "buyBack", 0.2) * (1.0 + JNum(D, "gradeMult", 0.35) * (GradeOf(a) - 2)) * (1.0 + JNum(JO(T(cat), "talents"), "pricePerLevel", 0.1) * TalentSum(JO(a.ext, "talents")));
			if (IsLegendary(a)) g *= 5.0;
			return (std::max)(1, static_cast<int>(std::lround(g)));
		}
	}

	// ================================================================================================ menu state
	json BuildState(const Catalog& cat, const State& st, const Effects& fx, double now)
	{
		auto& t = cat.husbandry;
		auto& R = T(cat);
		json  j;
		j["feed"] = { { "id", t.feedItem }, { "name", cat.ItemName(t.feedItem) }, { "have", State::Total(st.stock, t.feedItem) },
			{ "byStar", st.stock.contains(t.feedItem) ? st.stock.at(t.feedItem) : StarCounts{} } };
		bool eye = Skills::RankOf(st, "stockmans_eye") > 0;
		bool studBook = st.upgrades.contains("stud_book");
		bool drover = DroverPresent(cat, st, now);
		j["currency"] = "gold";
		const int purse = PlayerGold();
		j["gold"] = purse;
		j["reputation"] = std::floor(st.reputation);
		j["droverPresent"] = drover;
		j["studBook"] = studBook;
		json animals = json::array();
		for (auto& a : st.animals) {
			auto f = Find(cat, a.type);
			if (!f) continue;
			bool   young = IsYoung(a, now);
			double share = MeatShare(cat, *f, a);
			json   drops = json::array();
			int    lo = 0, hi = 0;
			for (auto& d : f->drops) {
				int n = d.min + static_cast<int>(std::lround((d.max - d.min) * share));
				n = static_cast<int>(std::lround(n * (1.0 + Talent(cat, a, "generous"))));
				drops.push_back({ { "name", cat.ItemName(d.item) }, { "now", n }, { "max", d.max } });
				if (&d == &f->drops[0]) { lo = n; hi = d.max; }
			}
			std::string reason;
			if (f->drops.empty()) reason = "Not for the butcher.";
			else if (young) reason = "Too young. Lumi would never forgive you.";
			else if (a.fatten + 1e-6 < f->slaughterFatten) reason = std::format("Not fattened enough yet ({:.0f} / {:.0f}).", a.fatten, f->slaughterFatten);
			json extras = json::array();
			int  extraTotal = 0;
			for (auto& [id, arr] : JO(a.ext, "extra").items()) {
				int n = 0;
				if (arr.is_array())
					for (auto& v : arr) n += v.get<int>();
				if (n > 0) extras.push_back({ { "id", id }, { "name", cat.ItemName(id) }, { "n", n } });
				extraTotal += n;
			}
			// breeding status
			std::string breedWhy;
			auto& B = JO(R, "breeding");
			if (!HasGenetics(*f)) breedWhy = "-";
			else if (young) breedWhy = "Too young.";
			else if (a.ext.contains("dueAt")) breedWhy = "Expecting.";
			else if (JNum(a.ext, "recoverUntil", 0.0) > now) breedWhy = std::format("Resting ({:.0f} h).", JNum(a.ext, "recoverUntil", 0.0) - now);
			else if (HappyOf(a) < JNum(B, "minHappy", 60.0)) breedWhy = std::format("Not happy enough (mood {:.0f}, needs {:.0f}).", HappyOf(a), JNum(B, "minHappy", 60.0));
			else if (HungryRecent(a, JI(B, "fedDays", 3)) > 0) breedWhy = "Went hungry recently.";
			bool confirmTwice = IsLegendary(a) || (now - JNum(a.ext, "bornAt", a.boughtAt)) / 24.0 > JNum(JO(R, "butcher"), "confirmTwiceDays", 30.0) ||
			                    HappyOf(a) >= JNum(JO(R, "butcher"), "confirmTwiceHappy", 80.0);
			json partners = json::array();
			if (breedWhy.empty() && SexOf(a) == "f") {
				for (auto& b : st.animals) {
					if (b.type != a.type || SexOf(b) != "m" || IsYoung(b, now)) continue;
					bool ok = HappyOf(b) >= JNum(B, "minHappy", 60.0) && HungryRecent(b, JI(B, "fedDays", 3)) == 0;
					json p = { { "uid", b.uid }, { "name", b.name }, { "grade", GradeOf(b) }, { "ok", ok }, { "legendary", IsLegendary(b) }, { "talents", TalentChances(cat, JO(a.ext, "talents"), JO(b.ext, "talents")) } };
					if (studBook) {   // Punnett preview from what is KNOWN (unknown carriers count as non-carriers)
						auto chance = [&](const char* l) {
							auto ga = (eye || Known(a, l) || Gene(a, l) == std::string(2, static_cast<char>(std::tolower(l[0])))) ? Gene(a, l) : std::string(2, l[0]);
							auto gb = (eye || Known(b, l) || Gene(b, l) == std::string(2, static_cast<char>(std::tolower(l[0])))) ? Gene(b, l) : std::string(2, l[0]);
							double pa = (2 - CountUpper(ga, l[0])) / 2.0, pb = (2 - CountUpper(gb, l[0])) / 2.0;
							return pa * pb;
						};
						p["rareChance"] = std::round(chance("A") * 100.0);
						p["sunChance"] = std::round(chance("S") * 100.0);
						double mean = (GradeOf(a) + GradeOf(b)) / 2.0;
						p["gradeMean"] = mean;
					}
					partners.push_back(p);
				}
			}
			// what the mood does right now, in plain words
			std::string moodText;
			auto addMood = [&](const std::string& x) { moodText += (moodText.empty() ? "" : ", ") + x; };
			if (!young && f->feedPerDay > 0.0) {
				if (!f->product.empty() && SexOf(a) == "f") {
					int pc = static_cast<int>(std::lround((JNum(JO(R, "production"), "happyBase", 0.6) + JNum(JO(R, "production"), "happyPer100", 0.6) * HappyOf(a) / 100.0 - 1.0) * 100.0));
					if (pc != 0) addMood(std::format("gives {}% {}", std::abs(pc), pc < 0 ? "less" : "more"));
				}
				int fp = static_cast<int>(std::lround((0.4 * HappyOf(a) / 100.0 - 0.2) * 100.0));
				if (f->fattenPerDay > 0.0 && fp != 0) addMood(std::format("fattens {}% {}", std::abs(fp), fp < 0 ? "slower" : "faster"));
				if (HasGenetics(*f) && HappyOf(a) < JNum(B, "minHappy", 60.0)) addMood("won't breed");
			}
			auto h = t.housing.find(f->housing);
			animals.push_back({ { "uid", a.uid }, { "type", a.type }, { "typeName", TypeLabel(*f, a, now) }, { "species", f->name }, { "name", a.name },
				{ "displayName", DisplayName(*f, a) }, { "housing", f->housing }, { "housingName", h != t.housing.end() ? h->second.name : f->housing },
				{ "sex", SexOf(a) }, { "young", young }, { "ageDays", std::floor((now - JNum(a.ext, "bornAt", a.boughtAt)) / 24.0) },
				{ "old", HasGenetics(*f) && IsOld(cat, a, now) }, { "lifeStage", HasGenetics(*f) && !young ? LifeStage(cat, a, now) : std::string{} }, { "oldDays", JNum(LifeOf(cat, a.type), "oldDays", 0.0) }, { "maxDays", JNum(LifeOf(cat, a.type), "maxDays", 0.0) },
				{ "ill", IllOf(a) }, { "illName", IllOf(a).empty() ? std::string{} : JS(JO(JO(T(cat), "illness"), IllOf(a).c_str()), "name") },
				{ "medicine", IllOf(a).empty() ? std::string{} : JS(JO(JO(T(cat), "illness"), IllOf(a).c_str()), "medicine") },
				{ "medicineName", IllOf(a).empty() ? std::string{} : cat.ItemName(JS(JO(JO(T(cat), "illness"), IllOf(a).c_str()), "medicine")) },
				{ "medicineHave", IllOf(a).empty() ? 0 : State::Total(st.stock, JS(JO(JO(T(cat), "illness"), IllOf(a).c_str()), "medicine")) },
				{ "illDays", IllOf(a).empty() ? 0.0 : std::floor((now - JNum(a.ext, "illSince", now)) / 24.0) },
				{ "adultInHours", young ? std::ceil(JNum(a.ext, "adultAt", 0.0) - now) : 0.0 }, { "grade", GradeOf(a) }, { "genetics", HasGenetics(*f) },
				{ "happy", std::round(HappyOf(a)) }, { "mood", MoodWord(cat, HappyOf(a)) }, { "moodText", moodText }, { "talents", TalentView(cat, JO(a.ext, "talents")) },
				{ "fatten", std::round(a.fatten) }, { "maxFatten", t.maxFatten }, { "slaughterFatten", f->slaughterFatten },
				{ "canSlaughter", reason.empty() }, { "butcherReason", reason }, { "confirmTwice", confirmTwice },
				{ "meatStar", std::clamp(static_cast<int>(std::lround(MeatMu(cat, fx, *f, a))), 1, kStars) }, { "meatNow", lo }, { "meatMax", hi }, { "drops", drops },
				{ "meatName", f->drops.empty() ? std::string{} : cat.ItemName(f->drops[0].item) }, { "basket", a.basket }, { "extras", extras }, { "extraTotal", extraTotal },
				{ "productName", f->product.empty() || SexOf(a) == "m" ? std::string{} : cat.ItemName(f->product) }, { "hungryDays", a.hungryDays },
				{ "hungryRecent", HungryRecent(a, 3) }, { "coldDays", a.coldDays }, { "beddingPerDay", f->beddingPerDay }, { "ration", a.ration },
				{ "hasRation", f->rationExtraFeed > 0.0 }, { "eats", f->feedPerDay > 0.0 }, { "legendary", IsLegendary(a) },
				{ "rare", RareExpressed(a) }, { "rareName", JS(JO(f->raw, "rare"), "name") }, { "sun", SunExpressed(a) },
				{ "genes", HasGenetics(*f) ? GeneView(cat, *f, a, eye) : json::array() },
				{ "mother", JS(a.ext, "motherName") }, { "father", JS(a.ext, "fatherName") }, { "generation", JI(a.ext, "gen", 1) },
				{ "expecting", a.ext.contains("dueAt") }, { "dueInHours", std::ceil((std::max)(0.0, JNum(a.ext, "dueAt", 0.0) - now)) },
				{ "waitingRoom", JB(a.ext, "waitingRoom", false) }, { "breedWhy", breedWhy }, { "partners", partners },
				{ "produce", JI(a.ext, "produce", 0) }, { "sellGold", SellGold(cat, *f, a) }, { "nameIdeas", NameIdeas(st, *f, SexOf(a)) }, { "pedigree", JB(a.ext, "pedigree", false) },
				{ "days", std::floor((now - a.boughtAt) / 24.0) }, { "portrait", PortraitOf(cat, *f, a, now) } });
		}
		j["animals"] = animals;
		// stables
		json stables = json::array(), shop = json::array();
		double perDayAll = 0.0;
		for (auto& [id, h] : t.housing) {
			auto   up = cat.FindUpgrade(h.upgrade);
			auto   tr = Trough(st, id);
			double perDay = NeedPerDay(cat, st, id, now);
			perDayAll += perDay;
			int    cap = (std::max)(3, static_cast<int>(std::ceil(perDay * JNum(JO(R, "trough"), "days", 7.0))));
			json   buffs = json::array();
			for (auto& [fid, until] : JO(JO(st.farm, "buffs"), id.c_str()).items())
				if (until.is_number() && until.get<double>() > now)
					buffs.push_back({ { "id", fid }, { "name", cat.ItemName(fid) }, { "hours", std::ceil(until.get<double>() - now) },
						{ "text", JS(JO(JO(R, "dungeonFeeds"), fid.c_str()), "text") } });
			// treats for this stable: the species' treats + dungeon feeds (from the pantry)
			json treats = json::array();
			std::set<std::string> seen;
			for (auto& f : cat.farm) {
				if (f.housing != id) continue;
				int qty = JI(f.raw, "treatQty", 1), minStar = JI(f.raw, "treatMinStar", 1);
				for (auto& x : JA(f.raw, "treats")) {
					if (!x.is_string() || seen.contains(x.get<std::string>())) continue;
					auto iid = x.get<std::string>();
					seen.insert(iid);
					int have = 0;
					for (int s = minStar; s <= kStars; ++s) have += State::Count(st.stock, iid, s);
					treats.push_back({ { "id", iid }, { "name", cat.ItemName(iid) }, { "qty", qty }, { "minStar", minStar }, { "have", have }, { "dungeon", false } });
				}
			}
			if (id != "apiary")
				for (auto& [fid, d] : JO(R, "dungeonFeeds").items())
					treats.push_back({ { "id", fid }, { "name", cat.ItemName(fid) }, { "qty", 1 }, { "minStar", 1 }, { "have", State::Total(st.stock, fid) },
						{ "dungeon", true }, { "text", JS(d, "text") } });
			int basketTotal = 0;
			for (auto& a : st.animals) {
				auto f = Find(cat, a.type);
				if (!f || f->housing != id) continue;
				for (auto v : a.basket) basketTotal += v;
				for (auto& [x, arr] : JO(a.ext, "extra").items())
					if (arr.is_array())
						for (auto& v : arr) basketTotal += v.get<int>();
			}
			bool slop = false;
			for (auto& f : cat.farm)
				if (f.housing == id && !JA(f.raw, "slop").empty()) slop = true;
			stables.push_back({ { "id", id }, { "name", h.name }, { "built", st.upgrades.contains(h.upgrade) }, { "upgrade", h.upgrade },
				{ "upgradeName", up ? up->name : h.upgrade }, { "capacity", Capacity(cat, fx, id) }, { "count", CountIn(cat, st, id) },
				{ "pending", PendingOrders(cat, st, id) }, { "trough", tr }, { "troughHave", Total(tr) }, { "troughCap", cap }, { "perDay", perDay },
				{ "daysLeft", perDay > 0.0 ? std::floor(Total(tr) / perDay * 10.0) / 10.0 : 99.0 },
				{ "treatToday", JI(JO(st.farm, "treatDay"), id.c_str(), -1) == Day(now) }, { "buffs", buffs }, { "treats", treats },
				{ "basketTotal", basketTotal }, { "slop", slop }, { "eats", perDay > 0.0 }, { "pasture", PastureJson(cat, fx, id) },
				{ "canOrder", std::any_of(cat.farm.begin(), cat.farm.end(), [&](auto& f) { return f.housing == id && !JB(f.raw, "noShop", false); }) } });
		}
		j["feedPerDay"] = perDayAll;
		// order board
		for (auto& f : cat.farm) {
			if (JB(f.raw, "noShop", false)) continue;   // 13.12.: rabbits are caught in the forest, never bought
			auto h = t.housing.find(f.housing);
			std::vector<std::string> sexes;
			for (auto& [s, v] : JO(f.raw, "sexes").items()) sexes.push_back(s);
			if (sexes.empty()) sexes.push_back("f");
			for (auto& s : sexes) {
				int         price = PriceGold(f, s);
				std::string reason;
				if (h == t.housing.end()) reason = "No stable for this animal.";
				else if (!st.upgrades.contains(h->second.upgrade)) reason = std::format("Build the {} first.", h->second.name);
				else if (CountIn(cat, st, f.housing) + PendingOrders(cat, st, f.housing) >= Capacity(cat, fx, f.housing)) reason = std::format("The {} is full.", h->second.name);
				else if (purse < price) reason = std::format("Costs {} gold, you have {}.", price, purse);
				json mats = json::array();
				for (auto& [m, v] : JO(f.raw, "priceMats").items()) {
					int qty = v.is_array() && !v.empty() ? v[0].get<int>() : 1, minS = v.is_array() && v.size() > 1 ? v[1].get<int>() : 1, have = 0;
					for (int k = minS; k <= kStars; ++k) have += State::Count(st.stock, m, k);
					mats.push_back({ { "id", m }, { "name", cat.ItemName(m) }, { "qty", qty }, { "have", have } });
					if (reason.empty() && have < qty) reason = std::format("Needs {} {}.", qty, cat.ItemName(m));
				}
				shop.push_back({ { "id", f.id }, { "sex", s }, { "name", HasGenetics(f) ? SexLabel(f, s) : f.name }, { "species", f.name }, { "price", price },
					{ "mats", mats }, { "housing", f.housing }, { "reason", reason }, { "feedPerDay", f.feedPerDay },
					{ "productName", f.product.empty() || s == "m" ? std::string{} : cat.ItemName(f.product) },
					{ "meatName", f.drops.empty() ? std::string{} : cat.ItemName(f.drops[0].item) } });
			}
		}
		j["stables"] = stables;
		j["shop"] = shop;
		json orders = json::array();
		for (auto& o : JA(st.farm, "orders"))
			if (auto f = Find(cat, JS(o, "type")))
				orders.push_back({ { "type", f->id }, { "name", SexLabel(*f, JS(o, "sex", "f")) }, { "housing", f->housing }, { "inHours", std::ceil((std::max)(0.0, JNum(o, "dueAt", 0.0) - now)) } });
		j["orders"] = orders;
		// drover offers (only while he is here)
		json dro = json::array();
		if (drover) {
			auto& offers = DroverOffers(cat, const_cast<State&>(st), now);
			int   i = 0;
			for (auto& o : offers) {
				auto f = Find(cat, JS(o, "type"));
				if (f) {
					AnimalState tmp;
					tmp.ext["genes"] = o.value("genes", json::object());
					tmp.ext["sex"] = JS(o, "sex", "f");
					tmp.ext["known"] = KnownAll(true);
					std::string reason;
					if (JB(o, "sold", false)) reason = "Sold.";
					else if (!StableBuilt(cat, st, f->housing)) reason = std::format("Build the {} first.", t.housing.at(f->housing).name);
					else if (CountIn(cat, st, f->housing) + PendingOrders(cat, st, f->housing) >= Capacity(cat, fx, f->housing)) reason = "Your stable is full.";
					else if (purse < JI(o, "price", 0)) reason = std::format("Costs {} gold, you have {}.", JI(o, "price", 0), purse);
					dro.push_back({ { "index", i }, { "type", f->id }, { "name", SexLabel(*f, JS(o, "sex", "f")) }, { "species", f->name }, { "sex", JS(o, "sex", "f") },
						{ "grade", JI(o, "grade", 2) }, { "price", JI(o, "price", 0) }, { "genes", GeneView(cat, *f, tmp, true) }, { "talents", TalentView(cat, JO(o, "talents")) }, { "reason", reason },
						{ "rare", JS(JO(o, "genes"), "A") == "aa" }, { "rareName", JS(JO(f->raw, "rare"), "name") } });
				}
				++i;
			}
		}
		j["drover"] = { { "present", drover }, { "offers", dro } };
		j["memorial"] = JA(st.farm, "memorial");
		double bed = 0.0;
		for (auto& a : st.animals)
			if (auto f = Find(cat, a.type)) bed += f->beddingPerDay;
		auto season = Seasons::Now();
		j["winter"] = !season.empty() && cat.garden.frostSeasons.contains(season);
		j["bedding"] = { { "id", t.beddingItem }, { "name", cat.ItemName(t.beddingItem) }, { "have", State::Total(st.stock, t.beddingItem) }, { "perDay", bed },
			{ "seasons", Seasons::Active() } };
		// fish pond
		auto& P = cat.husbandry.pond;
		json  pond = { { "built", st.upgrades.contains(P.upgrade) }, { "upgradeName", cat.FindUpgrade(P.upgrade) ? cat.FindUpgrade(P.upgrade)->name : P.upgrade },
			 { "capacity", PondCapacity(cat, fx) }, { "count", st.pond.size() },
			 { "feed", { { "id", P.feedItem }, { "name", cat.ItemName(P.feedItem) }, { "have", State::Total(st.stock, P.feedItem) } } } };
		pond["frozen"] = !season.empty() && cat.garden.frostSeasons.contains(season);
		json fishes = json::array(), fshop = json::array();
		for (auto& f : st.pond)
			fishes.push_back({ { "uid", f.uid }, { "species", f.species }, { "name", cat.ItemName(f.species) }, { "growth", std::round(f.growth) },
				{ "ready", f.growth >= 100.0 }, { "star", std::clamp(static_cast<int>(std::lround(FishMu(cat, fx, f))), 1, kStars) }, { "hungryDays", f.hungryDays } });
		for (auto& [sid, sp] : P.species)
			fshop.push_back({ { "id", sid }, { "name", cat.ItemName(sid) }, { "price", sp.fryPrice }, { "growthPerDay", sp.growthPerDay },
				{ "caught", State::Total(st.stock, sid) } });
		pond["fish"] = fishes;
		pond["shop"] = fshop;
		j["pond"] = pond;
		return j;
	}

	// ================================================================================================ actions
	json Order(const std::string& type, const std::string& sex)
	{
		Lock c;
		auto f = Find(*c.cat, type);
		if (!f) return Result(false, { "Unknown animal." });
		if (JB(f->raw, "noShop", false)) return Result(false, { std::format("{} cannot be bought - catch them in the forest.", f->name) });
		auto& t = c.cat->husbandry;
		auto  h = t.housing.find(f->housing);
		if (h == t.housing.end() || !c.st.upgrades.contains(h->second.upgrade)) return Result(false, { "Build the stable first." });
		if (CountIn(*c.cat, c.st, f->housing) + PendingOrders(*c.cat, c.st, f->housing) >= Capacity(*c.cat, c.fx, f->housing))
			return Result(false, { std::format("The {} is full.", h->second.name) });
		std::string s = HasGenetics(*f) ? (sex == "m" ? "m" : "f") : "f";
		int price = PriceGold(*f, s);
		for (auto& [m, v] : JO(f->raw, "priceMats").items()) {
			int qty = v.is_array() && !v.empty() ? v[0].get<int>() : 1, minS = v.is_array() && v.size() > 1 ? v[1].get<int>() : 1, have = 0;
			for (int k = minS; k <= kStars; ++k) have += State::Count(c.st.stock, m, k);
			if (have < qty) return Result(false, { std::format("You need {} {}.", qty, c.cat->ItemName(m)) });
		}
		if (!PayGold(price)) return Result(false, { std::format("You need {} gold.", price) });
		for (auto& [m, v] : JO(f->raw, "priceMats").items()) {
			int left = v.is_array() && !v.empty() ? v[0].get<int>() : 1, minS = v.is_array() && v.size() > 1 ? v[1].get<int>() : 1;
			for (int k = minS; k <= kStars && left > 0; ++k) {
				int n = (std::min)(left, State::Count(c.st.stock, m, k));
				if (n > 0) {
					State::Remove(c.st.stock, m, k, n);
					left -= n;
				}
			}
		}
		State::Prune(c.st.stock);
		double hour = JNum(JO(T(*c.cat), "order"), "deliveryHour", 6.0);
		double due = (Day(c.now) + 1) * 24.0 + hour;
		auto&  orders = c.st.farm["orders"];
		if (!orders.is_array()) orders = json::array();
		orders.push_back({ { "type", f->id }, { "sex", s }, { "dueAt", due }, { "price", price } });
		XP(*c.cat, c.st, JNum(JO(T(*c.cat), "xp"), "order", 3.0));
		Finish(c, JNum(JO(T(*c.cat), "order"), "minutes", 2.0));
		return Result(true, { std::format("Ordered: one {} for the {} ({} gold). It arrives tomorrow morning.", SexLabel(*f, s), h->second.name, price) },
			JNum(JO(T(*c.cat), "order"), "minutes", 2.0));
	}

	json Buy(const std::string& type, bool free)
	{
		if (!free) return Order(type, "f");
		Lock c;
		auto f = Find(*c.cat, type);
		if (!f) return Result(false, { "Unknown animal." });
		auto a = NewAnimal(*c.cat, c.st, *f, "f", RollOrderGrade(*c.cat), RandomGenes(JO(JO(T(*c.cat), "genes"), "orderFreq")), c.now);
		a.ext["talents"] = OrderTalents(*c.cat);
		c.st.animals.push_back(a);
		Finish(c, 0.0);
		return Result(true, { std::format("{} the {} joined your farm.", a.name, f->name) });
	}

	// 13.12. (user): rabbits are caught in the forest - an own animal with the coat it had there (rare / legendary coats = rare line / legendary)
	json CatchWild(const std::string& type, int coat, bool rare, bool legendary)
	{
		Lock c;
		auto f = Find(*c.cat, type);
		if (!f) return Result(false, { "Unknown animal." });
		auto& t = T(*c.cat);
		auto  h = JO(JO(t, "housing"), f->housing.c_str());
		std::string up = JS(h, "upgrade"), hn = JS(h, "name", "hutch");
		if (!up.empty() && !c.st.upgrades.contains(up)) return Result(false, { std::format("You have nowhere to keep it - build the {} first.", hn) });
		if (CountIn(*c.cat, c.st, f->housing) + PendingOrders(*c.cat, c.st, f->housing) >= Capacity(*c.cat, c.fx, f->housing)) return Result(false, { std::format("The {} is full.", hn) });
		std::string sex = Rng::Chance(0.5) ? "m" : "f";
		json genes = RandomGenes(JO(JO(t, "genes"), "orderFreq"));
		if (rare) genes["A"] = "aa";
		auto a = NewAnimal(*c.cat, c.st, *f, sex, RollOrderGrade(*c.cat), genes, c.now);
		a.ext["talents"] = OrderTalents(*c.cat);
		a.ext["coat"] = coat;
		a.ext["caught"] = true;
		if (legendary) a.ext["legendary"] = true;
		if (rare) a.ext["known"]["A"] = true;
		c.st.animals.push_back(a);
		XP(*c.cat, c.st, 6.0 * (legendary ? 4.0 : rare ? 2.0 : 1.0));
		Finish(c, 0.0);
		return Result(true, { std::format("Caught! {} the {} {} is on its way to your {}.", a.name, SexLabel(*f, sex), legendary ? "(legendary)" : rare ? "(rare coat)" : "", hn) });
	}

	json Collect(const std::string& housing)
	{
		Lock c;
		std::map<std::string, StarCounts> got;
		int animals = 0, units = 0;
		double xp = 0.0;
		for (auto& a : c.st.animals) {
			auto f = Find(*c.cat, a.type);
			if (!f) continue;
			if (!housing.empty() && f->housing != housing && a.uid != housing) continue;
			int mine = 0;
			for (int s = 0; s < kStars; ++s)
				if (a.basket[s] > 0 && !f->product.empty()) {
					Rules::AddGathered(*c.cat, c.st, f->product, s + 1, a.basket[s]);
					got[f->product][s] += a.basket[s];
					mine += a.basket[s];
					a.basket[s] = 0;
				}
			for (auto& [id, arr] : Sub(a.ext, "extra").items()) {
				if (!arr.is_array()) continue;
				for (int s = 0; s < kStars && s < static_cast<int>(arr.size()); ++s) {
					int n = arr[s].get<int>();
					if (n <= 0) continue;
					Rules::AddGathered(*c.cat, c.st, id, s + 1, n);
					got[id][s] += n;
					mine += n;
					arr[s] = 0;
				}
			}
			if (mine > 0) {
				++animals;
				units += mine;
				a.ext["produce"] = JI(a.ext, "produce", 0) + mine;
				xp += mine / JNum(JO(T(*c.cat), "xp"), "collectPer", 3.0) * JNum(JO(T(*c.cat), "xp"), "collect", 1.0) * JNum(f->raw, "xpMult", 1.0);
			}
		}
		if (got.empty()) return Result(false, { "Nothing to collect yet." });
		std::vector<std::string> msgs;
		for (auto& [id, by] : got) msgs.push_back(DescribeGain(*c.cat, id, by, &c.st));
		XP(*c.cat, c.st, xp);
		double minutes = c.cat->husbandry.collectMinutes + JNum(T(*c.cat), "collectPerAnimalMinutes", 2.0) * animals;
		Story::Emit("EV_FARM_COLLECT", { { "housing", housing }, { "units", units } });
		Finish(c, minutes);
		return Result(true, msgs, minutes);
	}

	json FillTrough(const std::string& housing, const std::string& mode)
	{
		Lock c;
		if (!StableBuilt(*c.cat, c.st, housing)) return Result(false, { "Build the stable first." });
		double perDay = NeedPerDay(*c.cat, c.st, housing, c.now);
		int    cap = (std::max)(3, static_cast<int>(std::ceil(perDay * JNum(JO(T(*c.cat), "trough"), "days", 7.0))));
		auto   tr = Trough(c.st, housing);
		int    room = cap - Total(tr);
		if (room <= 0) return Result(false, { "The trough is full." });
		int moved = 0;
		if (mode == "slop") {
			std::vector<std::string> slop;
			for (auto& f : c.cat->farm)
				if (f.housing == housing)
					for (auto& x : JA(f.raw, "slop"))
						if (x.is_string()) slop.push_back(x.get<std::string>());
			if (slop.empty()) return Result(false, { "These animals do not eat leftovers." });
			for (auto& id : slop)
				for (int s = 1; s <= kStars && room > 0; ++s) {
					int n = (std::min)(room, State::Count(c.st.stock, id, s));
					if (n <= 0) continue;
					State::Remove(c.st.stock, id, s, n);
					tr[0] += n;   // leftovers count as one-star feed
					room -= n;
					moved += n;
				}
		} else {
			auto& id = c.cat->husbandry.feedItem;
			bool  best = mode == "best";
			for (int k = 0; k < kStars && room > 0; ++k) {
				int s = best ? kStars - k : k + 1;
				int n = (std::min)(room, State::Count(c.st.stock, id, s));
				if (n <= 0) continue;
				State::Remove(c.st.stock, id, s, n);
				tr[s - 1] += n;
				room -= n;
				moved += n;
			}
		}
		State::Prune(c.st.stock);
		if (moved <= 0) return Result(false, { mode == "slop" ? "No leftovers in the pantry." : std::format("No {} in the pantry.", c.cat->ItemName(c.cat->husbandry.feedItem)) });
		SetTrough(c.st, housing, tr);
		double minutes = JNum(JO(T(*c.cat), "trough"), "fillMinutes", 5.0);
		Story::Emit("EV_FARM_FEED", { { "housing", housing }, { "units", moved } });
		Finish(c, minutes);
		return Result(true, { std::format("Trough filled: +{} ({} / {}, about {:.1f} days).", moved, Total(tr), cap, perDay > 0.0 ? Total(tr) / perDay : 0.0) }, minutes);
	}

	json Treat(const std::string& housing, const std::string& item)
	{
		Lock c;
		auto& R = T(*c.cat);
		if (!StableBuilt(*c.cat, c.st, housing)) return Result(false, { "Build the stable first." });
		if (JI(JO(c.st.farm, "treatDay"), housing.c_str(), -1) == Day(c.now)) return Result(false, { "They already had a treat today." });
		bool dungeon = JO(R, "dungeonFeeds").contains(item);
		int  qty = 1, minStar = 1;
		bool allowed = dungeon;
		for (auto& f : c.cat->farm)
			if (f.housing == housing)
				for (auto& x : JA(f.raw, "treats"))
					if (x.is_string() && x.get<std::string>() == item) {
						allowed = true;
						qty = JI(f.raw, "treatQty", 1);
						minStar = JI(f.raw, "treatMinStar", 1);
					}
		if (!allowed) return Result(false, { "They don't want that." });
		int have = 0;
		for (int s = minStar; s <= kStars; ++s) have += State::Count(c.st.stock, item, s);
		if (have < qty) return Result(false, { std::format("You need {} {} ({}+ stars).", qty, c.cat->ItemName(item), minStar) });
		int left = qty;
		for (int s = minStar; s <= kStars && left > 0; ++s) {
			int n = (std::min)(left, State::Count(c.st.stock, item, s));
			if (n > 0) {
				State::Remove(c.st.stock, item, s, n);
				left -= n;
			}
		}
		State::Prune(c.st.stock);
		double add = JNum(JO(R, "happiness"), "treat", 8.0);
		std::string extra;
		if (dungeon) {
			auto& d = JO(JO(R, "dungeonFeeds"), item.c_str());
			Sub(Sub(c.st.farm, "buffs"), housing.c_str())[item] = c.now + JNum(d, "days", 3.0) * 24.0;
			add += JNum(d, "happy", 0.0);
			extra = " " + JS(d, "text");
		}
		if (item == "black_truffle") add += 7.0;
		int n = 0;
		for (auto& a : c.st.animals) {
			auto f = Find(*c.cat, a.type);
			if (!f || f->housing != housing) continue;
			EnsureExt(*c.cat, a);
			a.ext["happy"] = std::clamp(HappyOf(a) + add, 0.0, 100.0);
			++n;
		}
		Sub(c.st.farm, "treatDay")[housing] = Day(c.now);
		double minutes = JNum(JO(R, "happiness"), "treatMinutes", 2.0);
		Finish(c, minutes);
		return Result(true, { std::format("{} animal(s) got {} (mood +{:.0f}).{}", n, c.cat->ItemName(item), add, extra) }, minutes);
	}

	json SetRation(const std::string& uid, bool on)
	{
		Lock c;
		auto a = Get(c.st, uid);
		if (!a) return Result(false, { "Unknown animal." });
		auto f = Find(*c.cat, a->type);
		if (!f || f->rationExtraFeed <= 0.0) return Result(false, { "This animal gets no fattening ration." });
		a->ration = on;
		Finish(c, 0.0);
		return Result(true, { on ? std::format("{} now gets a fattening ration (+{} feed a day).", a->name, f->rationExtraFeed) : std::format("{} is back on normal feed.", a->name) });
	}

	json Rename(const std::string& uid, const std::string& name)
	{
		Lock c;
		auto a = Get(c.st, uid);
		if (!a) return Result(false, { "Unknown animal." });
		std::string n = name;
		while (!n.empty() && std::isspace(static_cast<unsigned char>(n.back()))) n.pop_back();
		while (!n.empty() && std::isspace(static_cast<unsigned char>(n.front()))) n.erase(n.begin());
		if (n.empty() || n.size() > 24) return Result(false, { "That name does not fit." });
		for (auto& b : c.st.animals)
			if (b.uid != uid && b.name == n) return Result(false, { std::format("{} already lives on your farm.", n) });
		auto old = a->name;
		a->name = n;
		a->ext["renamed"] = true;
		Story::Emit("EV_FARM_RENAME", { { "type", a->type }, { "name", n } });
		Finish(c, 0.0);
		return Result(true, { std::format("{} is now called {}.", old, n) });
	}

	// 13.12. (user): give the medicine for its illness ("Medicine", not "Cure") (made in the kitchen from herbs, see data_dishes)
	json Cure(const std::string& uid)
	{
		Lock c;
		auto a = Get(c.st, uid);
		if (!a) return Result(false, { "Unknown animal." });
		auto ill = IllOf(*a);
		if (ill.empty()) return Result(false, { std::format("{} is not ill.", a->name) });
		auto& I = JO(JO(T(*c.cat), "illness"), ill.c_str());
		auto  med = JS(I, "medicine");
		bool  done = false;
		for (int s = 1; s <= kStars && !done; ++s) done = State::Remove(c.st.stock, med, s, 1);
		if (!done) return Result(false, { std::format("You need {} - make it in the kitchen.", c.cat->ItemName(med)) });
		State::Prune(c.st.stock);
		a->ext.erase("ill");
		a->ext.erase("illSince");
		XP(*c.cat, c.st, 5.0);
		Finish(c, 10.0);
		return Result(true, { std::format("{} took the medicine and is getting better - the {} is gone.", a->name, JS(I, "name", ill)) }, 10.0);
	}

	json Breed(const std::string& femaleUid, const std::string& maleUid)
	{
		Lock c;
		auto m = Get(c.st, femaleUid);
		auto s = Get(c.st, maleUid);
		if (!m || !s) return Result(false, { "Unknown animal." });
		auto f = Find(*c.cat, m->type);
		if (!f || !HasGenetics(*f) || s->type != m->type) return Result(false, { "These two cannot have young ones." });
		EnsureExt(*c.cat, *m);
		EnsureExt(*c.cat, *s);
		if (SexOf(*m) != "f" || SexOf(*s) != "m") return Result(false, { "You need a female and a male." });
		auto& B = JO(T(*c.cat), "breeding");
		for (auto* a : { m, s }) {
			if (IsYoung(*a, c.now)) return Result(false, { std::format("{} is too young.", a->name) });
			if (IsOld(*c.cat, *a, c.now)) return Result(false, { std::format("{} is too old for young ones.", a->name) });
			if (!IllOf(*a).empty()) return Result(false, { std::format("{} is ill - give it its medicine first.", a->name) });
			if (HappyOf(*a) < JNum(B, "minHappy", 60.0)) return Result(false, { std::format("{} is not in the mood (mood {:.0f}, needs {:.0f}).", a->name, HappyOf(*a), JNum(B, "minHappy", 60.0)) });
			if (HungryRecent(*a, JI(B, "fedDays", 3)) > 0) return Result(false, { std::format("{} went hungry recently.", a->name) });
		}
		if (m->ext.contains("dueAt")) return Result(false, { std::format("{} is already expecting.", m->name) });
		if (JNum(m->ext, "recoverUntil", 0.0) > c.now) return Result(false, { std::format("{} needs some rest first.", m->name) });
		double days = JNum(JO(f->raw, "breed"), "days", 5.0);
		m->ext["dueAt"] = c.now + days * 24.0;
		m->ext["sire"] = { { "uid", s->uid }, { "name", s->name }, { "grade", GradeOf(*s) }, { "genes", s->ext.value("genes", json::object()) }, { "talents", s->ext.value("talents", json::object()) },
			{ "happy", AvgHappy(*s) }, { "feed", AvgFeed(*s) }, { "gen", JI(s->ext, "gen", 1) }, { "legendary", IsLegendary(*s) } };
		double minutes = JNum(B, "minutes", 10.0);
		Story::Emit("EV_FARM_BREED", { { "type", f->id }, { "mother", m->name }, { "father", s->name } });
		Finish(c, minutes);
		return Result(true, { std::format("{} and {} are a pair now. The little one(s) are due in about {:.0f} day(s).", m->name, s->name, days) }, minutes);
	}

	json Slaughter(const std::string& uid)
	{
		Lock c;
		auto it = std::find_if(c.st.animals.begin(), c.st.animals.end(), [&](auto& a) { return a.uid == uid; });
		if (it == c.st.animals.end()) return Result(false, { "Unknown animal." });
		auto f = Find(*c.cat, it->type);
		if (!f || f->drops.empty()) return Result(false, { "This one cannot go to the butcher." });
		EnsureExt(*c.cat, *it);
		if (IsYoung(*it, c.now)) return Result(false, { "Too young. Lumi would never forgive you." });
		if (it->fatten + 1e-6 < f->slaughterFatten) return Result(false, { std::format("{} is not fattened enough yet.", it->name) });
		double mu = MeatMu(*c.cat, c.fx, *f, *it), share = MeatShare(*c.cat, *f, *it);
		std::vector<std::string> msgs;
		double yieldMult = 1.0 + Talent(*c.cat, *it, "generous");
		auto give = [&](const std::string& item, int n, double m2) {
			if (n <= 0) return;
			StarCounts by{};
			for (int k = 0; k < n; ++k) by[Rng::RollStar(m2, Sigma(*c.cat)) - 1]++;
			for (int s = 0; s < kStars; ++s)
				if (by[s]) Rules::AddGathered(*c.cat, c.st, item, s + 1, by[s]);
			msgs.push_back(DescribeGain(*c.cat, item, by, &c.st));
		};
		for (auto& d : f->drops) give(d.item, static_cast<int>(std::lround((d.min + std::lround((d.max - d.min) * share)) * yieldMult)), mu);
		if (IsLegendary(*it))
			for (auto& b : JA(JO(f->raw, "legendary"), "slaughterBonus"))
				if (b.is_array() && b.size() == 3) give(b[0].get<std::string>(), Rng::Range(b[1].get<int>(), b[2].get<int>()), mu + 1.0);
		// leftover baskets are collected too
		if (!f->product.empty())
			for (int s = 0; s < kStars; ++s)
				if (it->basket[s] > 0) Rules::AddGathered(*c.cat, c.st, f->product, s + 1, it->basket[s]);
		for (auto& [id, arr] : JO(it->ext, "extra").items())
			if (arr.is_array())
				for (int s = 0; s < kStars && s < static_cast<int>(arr.size()); ++s)
					if (arr[s].get<int>() > 0) Rules::AddGathered(*c.cat, c.st, id, s + 1, arr[s].get<int>());
		// series (dark humour): how many went to the butcher in the last days
		auto& log = c.st.farm["butcherLog"];
		if (!log.is_array()) log = json::array();
		log.push_back(c.now);
		double window = JNum(JO(T(*c.cat), "butcher"), "seriesDays", 7.0) * 24.0;
		int    recent = 0;
		for (auto& v : log) recent += v.is_number() && v.get<double>() > c.now - window ? 1 : 0;
		while (log.size() > 20) log.erase(log.begin());
		auto display = DisplayName(*f, *it);
		int  produce = JI(it->ext, "produce", 0);
		int  born = (std::max)(1, Day(JNum(it->ext, "bornAt", it->boughtAt)) + 1), died = (std::max)(1, Day(c.now) + 1);
		msgs.insert(msgs.begin(), std::format("{} went to the big pasture in the sky.", display));
		std::string memo = produce > 0 && !f->product.empty() ? std::format("In memory of {}{}Day {} - Day {}{}{} {}", it->name, kDot, born, died, kDot, produce, c.cat->ItemName(f->product)) :
		                                                        std::format("In memory of {}{}Day {} - Day {}", it->name, kDot, born, died);
		AddMemorial(*c.cat, c.st, *f, *it, "butcher", c.now);
		Story::Emit("EV_FARM_BUTCHER", { { "type", f->id }, { "name", it->name }, { "legendary", IsLegendary(*it) }, { "series", recent >= JI(JO(T(*c.cat), "butcher"), "seriesCount", 3) },
			{ "beloved", HappyOf(*it) >= 80.0 }, { "named", JB(it->ext, "renamed", false) } });
		XP(*c.cat, c.st, JNum(JO(T(*c.cat), "xp"), "butcher", 5.0) * JNum(f->raw, "xpMult", 1.0));
		RemoveRef(it->ref);
		c.st.animals.erase(it);
		c.st.stats.animalsButchered++;
		Finish(c, c.cat->husbandry.slaughterMinutes);
		Game::Notify(memo);
		return Result(true, msgs, c.cat->husbandry.slaughterMinutes);
	}

	json Sell(const std::string& uid)
	{
		Lock c;
		if (!DroverPresent(*c.cat, c.st, c.now)) return Result(false, { "The drover is not here today." });
		auto it = std::find_if(c.st.animals.begin(), c.st.animals.end(), [&](auto& a) { return a.uid == uid; });
		if (it == c.st.animals.end()) return Result(false, { "Unknown animal." });
		auto f = Find(*c.cat, it->type);
		if (!f) return Result(false, { "Unknown animal." });
		EnsureExt(*c.cat, *it);
		int gold = SellGold(*c.cat, *f, *it);
		auto name = it->name;
		AddMemorial(*c.cat, c.st, *f, *it, "sold", c.now);
		Story::Emit("EV_FARM_SELL", { { "type", f->id }, { "name", name } });
		RemoveRef(it->ref);
		c.st.animals.erase(it);
		c.st.stats.goldEarned += gold;
		GiveGold(gold);
		Finish(c, 5.0);
		return Result(true, { std::format("Brannoc paid {} gold for {}. \"She'll retire on a farm near Falkreath.\" Probably.", gold, name) }, 5.0);
	}

	json DroverBuy(int offer)
	{
		Lock c;
		if (!DroverPresent(*c.cat, c.st, c.now)) return Result(false, { "The drover is not here today." });
		auto& offers = DroverOffers(*c.cat, c.st, c.now);
		if (offer < 0 || offer >= static_cast<int>(offers.size())) return Result(false, { "Unknown offer." });
		auto& o = offers[offer];
		if (JB(o, "sold", false)) return Result(false, { "Already sold." });
		auto f = Find(*c.cat, JS(o, "type"));
		if (!f || !StableBuilt(*c.cat, c.st, f->housing)) return Result(false, { "Build the stable first." });
		if (CountIn(*c.cat, c.st, f->housing) + PendingOrders(*c.cat, c.st, f->housing) >= Capacity(*c.cat, c.fx, f->housing)) return Result(false, { "Your stable is full." });
		int price = JI(o, "price", 0);
		if (!PayGold(price)) return Result(false, { std::format("You need {} gold.", price) });
		auto a = NewAnimal(*c.cat, c.st, *f, JS(o, "sex", "f"), JI(o, "grade", 3), o.value("genes", json::object()), c.now);
		a.ext["talents"] = o.value("talents", json::object());
		a.ext["known"] = KnownAll(true);   // pedigree papers
		a.ext["pedigree"] = true;
		o["sold"] = true;
		c.st.animals.push_back(a);
		Story::Emit("EV_FARM_ARRIVE", { { "type", f->id }, { "name", a.name }, { "drover", true } });
		Finish(c, 10.0);
		return Result(true, { std::format("{} the {} ({}) now lives in your {}. Pedigree papers included.", a.name, SexLabel(*f, JS(o, "sex", "f")),
			Stars(JI(o, "grade", 3)), c.cat->husbandry.housing.at(f->housing).name) }, 10.0);
	}

	std::string DebugDays(int days)
	{
		days = std::clamp(days, 1, 365);
		Lock c;  // settles everything up to now first
		double dh = days * 24.0;
		logger::info("husbandry debug days: {} at {:.1f}, {} animal(s)", days, c.now, c.st.animals.size());
		for (auto& a : c.st.animals) {
			a.lastTick -= dh;
			a.boughtAt -= dh;
			for (const char* k : { "bornAt", "adultAt", "dueAt", "recoverUntil" })
				if (a.ext.contains(k) && a.ext[k].is_number()) a.ext[k] = a.ext[k].get<double>() - dh;
		}
		for (auto& o : c.st.farm["orders"])
			if (o.is_object()) o["dueAt"] = JNum(o, "dueAt", 0.0) - dh;
		for (auto& f : c.st.pond) f.lastTick -= dh;
		Tick(*c.cat, c.st, c.fx, c.now);
		int baskets = 0;
		for (auto& a : c.st.animals)
			for (int s = 0; s < kStars; ++s) baskets += a.basket[s];
		Finish(c, 0.0);
		auto msg = std::format("Farm: {} day(s) simulated - {} animal(s), {} pond fish, {} product(s) in the baskets.", days, c.st.animals.size(), c.st.pond.size(), baskets);
		logger::info("{}", msg);
		for (auto& a : c.st.animals)
			logger::info("  farm {} {} {} sex {} grade {} happy {:.0f} fatten {:.0f} genes {} talents {} young {} legendary {}", a.uid, a.type, a.name, SexOf(a), GradeOf(a), HappyOf(a), a.fatten,
				a.ext.value("genes", json::object()).dump(), a.ext.value("talents", json::object()).dump(), IsYoung(a, c.now), IsLegendary(a));
		return msg;
	}

	std::string DebugAdd(const std::string& type, const std::string& sex, int grade, const std::string& genes)
	{
		Lock c;
		auto f = Find(*c.cat, type);
		if (!f) return "unknown animal";
		json g = RandomGenes(JO(JO(T(*c.cat), "genes"), "orderFreq"));
		json talents = json::object();   // debug: letter + level: q fine_taste, y generous, r easygoing, e small_eater, g fast_grower, f fertile, c good_company
		static const std::map<char, const char*> kTal{ { 'q', "fine_taste" }, { 'y', "generous" }, { 'r', "easygoing" }, { 'e', "small_eater" }, { 'g', "fast_grower" }, { 'f', "fertile" }, { 'c', "good_company" } };
		std::istringstream is(genes);
		std::string tok;
		// "q2 y1 r0 a0 s0": letter + number of UPPER-case alleles (Papyrus strings lose their case): a0 = aa (rare), q2 = QQ
		while (is >> tok)
			if (tok.size() == 2 && std::isdigit(static_cast<unsigned char>(tok[1])) && std::tolower(static_cast<unsigned char>(tok[0])) != 'j') {
				if (auto k = kTal.find(static_cast<char>(std::tolower(static_cast<unsigned char>(tok[0])))); k != kTal.end()) {
					if (tok[1] > '0') talents[k->second] = std::clamp(tok[1] - '0', 1, 5);
					continue;
				}
				char up = static_cast<char>(std::toupper(static_cast<unsigned char>(tok[0]))), lo = static_cast<char>(std::tolower(static_cast<unsigned char>(tok[0])));
				int  n = std::clamp(tok[1] - '0', 0, 2);
				g[std::string(1, up)] = Pair(n >= 1 ? up : lo, n >= 2 ? up : lo);
			}
		auto a = NewAnimal(*c.cat, c.st, *f, sex == "m" ? "m" : "f", grade > 0 ? grade : RollOrderGrade(*c.cat), g, c.now);
		a.ext["happy"] = 80.0;
		a.ext["talents"] = talents;
		if (genes.find("l1") != std::string::npos || genes.find("L1") != std::string::npos) a.ext["legendary"] = true;   // debug: legendary
		a.ext["known"] = KnownAll(true);
		// debug "jN" (economy block 11.12.): a young animal, N/10 of its growth done; mother = the newest adult female of the kind
		if (auto jp = genes.find_first_of("jJ"); jp != std::string::npos && jp + 1 < genes.size() && std::isdigit(static_cast<unsigned char>(genes[jp + 1])) && HasGenetics(*f)) {
			double mature = JNum(JO(f->raw, "breed"), "mature", 8.0) * 24.0, done = (genes[jp + 1] - '0') / 10.0;
			a.ext["bornAt"] = c.now - mature * done;
			a.ext["adultAt"] = c.now + mature * (1.0 - done);
			for (auto it = c.st.animals.rbegin(); it != c.st.animals.rend(); ++it)
				if (it->type == type && SexOf(*it) == "f" && !IsYoung(*it, c.now)) {
					a.ext["mother"] = it->uid;
					a.ext["motherName"] = it->name;
					break;
				}
		}
		auto name = a.name;
		c.st.animals.push_back(a);
		Finish(c, 0.0);
		return std::format("{} ({} {}) added: grade {} genes {}", name, type, sex, a.ext["grade"].get<int>(), g.dump());
	}

	std::string DebugDrover(bool on)
	{
		Lock c;
		Sub(c.st.farm, "drover")["forceUntil"] = on ? c.now + 10.0 : -1.0;
		Finish(c, 0.0);
		return on ? "drover: visiting for 10 game hours" : "drover: visit ended";
	}

	json BuyFry(const std::string& species)
	{
		Lock c;
		if (Garden::FrostInDays(0) == 0) return Result(false, { "The pond is frozen. Come back in spring." });   // 13.12. (user): nothing to do at the pond in winter
		auto& P = c.cat->husbandry.pond;
		auto  sp = P.species.find(species);
		if (sp == P.species.end()) return Result(false, { "This fish cannot be farmed." });
		if (!c.st.upgrades.contains(P.upgrade)) return Result(false, { "Build the fish pond first." });
		if (static_cast<int>(c.st.pond.size()) >= PondCapacity(*c.cat, c.fx)) return Result(false, { "The pond is full." });
		if (!PayGold(sp->second.fryPrice)) return Result(false, { std::format("Young fish cost {} gold.", sp->second.fryPrice) });
		c.st.pond.push_back({ std::format("f{}", ++c.st.animalSeq), species, 0.0, 0.0, c.now, {}, 0 });
		Finish(c, P.stockMinutes);
		return Result(true, { std::format("Young {} released into the pond.", c.cat->ItemName(species)) }, P.stockMinutes);
	}

	json StockFromCatch(const std::string& species)
	{
		Lock c;
		if (Garden::FrostInDays(0) == 0) return Result(false, { "The pond is frozen. Come back in spring." });   // 13.12. (user): nothing to do at the pond in winter
		auto& P = c.cat->husbandry.pond;
		if (!P.species.contains(species)) return Result(false, { "This fish cannot be farmed." });
		if (!c.st.upgrades.contains(P.upgrade)) return Result(false, { "Build the fish pond first." });
		if (static_cast<int>(c.st.pond.size()) >= PondCapacity(*c.cat, c.fx)) return Result(false, { "The pond is full." });
		int star = 0;
		for (int s = 1; s <= kStars && !star; ++s)
			if (State::Count(c.st.stock, species, s) > 0) star = s;
		if (!star) return Result(false, { std::format("You have no fresh {} from the forest.", c.cat->ItemName(species)) });
		State::Remove(c.st.stock, species, star, 1);
		State::Prune(c.st.stock);
		c.st.pond.push_back({ std::format("f{}", ++c.st.animalSeq), species, P.stockFromCatchGrowth, 0.0, c.now, { static_cast<double>(star) }, 0 });
		Finish(c, P.stockMinutes);
		return Result(true, { std::format("A fresh {} now lives in the pond.", c.cat->ItemName(species)) }, P.stockMinutes);
	}

	json HarvestFish(const std::string& uid)
	{
		Lock c;
		if (Garden::FrostInDays(0) == 0) return Result(false, { "The pond is frozen. Come back in spring." });   // 13.12. (user): nothing to do at the pond in winter
		auto& P = c.cat->husbandry.pond;
		std::map<std::string, StarCounts> got;
		for (auto it = c.st.pond.begin(); it != c.st.pond.end();) {
			bool take = (uid.empty() || it->uid == uid) && it->growth >= 100.0;
			if (!take) {
				++it;
				continue;
			}
			auto   sp = P.species.find(it->species);
			int    n = sp != P.species.end() ? Rng::Range(sp->second.countMin, sp->second.countMax) : 1;
			double mu = FishMu(*c.cat, c.fx, *it);
			for (int k = 0; k < n; ++k) {
				int s = Rng::RollStar(mu, P.sigma);
				Rules::AddGathered(*c.cat, c.st, it->species, s, 1);
				got[it->species][s - 1]++;
			}
			it = c.st.pond.erase(it);
		}
		if (got.empty()) return Result(false, { "No fish is fully grown yet." });
		std::vector<std::string> msgs;
		for (auto& [id, by] : got) msgs.push_back(DescribeGain(*c.cat, id, by, &c.st));
		c.st.stats.fishCaught += static_cast<int>(msgs.size());
		Finish(c, P.harvestMinutes);
		return Result(true, msgs, P.harvestMinutes);
	}

	// ================================================================================================ hints
	std::vector<std::string> HintStates(const Catalog& cat, const State& st, double now)
	{
		std::vector<std::string> out;
		auto add = [&](const char* s) {
			if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
		};
		double hsum = 0.0;
		int    hn = 0;
		for (auto& [id, h] : cat.husbandry.housing) {
			if (!st.upgrades.contains(h.upgrade)) continue;
			if (NeedPerDay(cat, st, id, now) > 0.0 && Total(Trough(st, id)) < 1) add("farm_hungry");
		}
		for (auto& a : st.animals) {
			auto f = Find(cat, a.type);
			if (!f) continue;
			int total = 0;
			for (auto v : a.basket) total += v;
			for (auto& [x, arr] : JO(a.ext, "extra").items())
				if (arr.is_array())
					for (auto& v : arr) total += v.get<int>();
			if (total > 0) add("farm_produce");
			if (f->productPerDay > 0.0 && total >= static_cast<int>(std::ceil(f->productPerDay * cat.husbandry.basketDays))) add("farm_full");
			if (JI(a.ext, "coldDay", -9) >= Day(now) - 1) add("farm_cold");
			if (JB(a.ext, "waitingRoom", false)) add("farm_noroom");
			hsum += HappyOf(a);
			++hn;
		}
		if (hn > 0 && hsum / hn < 35.0) add("farm_grumpy");
		return out;
	}

	// ================================================================================================ world
	bool AimedAnimal(const RE::NiPoint3& from, const RE::NiPoint3& fwd, float reach, bool already, std::string& title, std::string& text, std::string& housing)
	{
		auto cat = Data::Get();
		auto pc = RE::PlayerCharacter::GetSingleton();
		if (!cat || !pc) return false;
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		const AnimalState* best = nullptr;
		float bestAlong = 1.0e9f;
		for (auto& a : st.animals) {
			if (!a.ref) continue;
			auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(a.ref);
			if (!r || r->IsDeleted() || r->IsDisabled() || !r->Is3DLoaded() || r->GetWorldspace() != pc->GetWorldspace()) continue;
			auto p = r->GetPosition();
			if (p.GetDistance(pc->GetPosition()) > reach) continue;
			float h = std::clamp(r->GetBoundMax().z * r->GetScale(), 20.0f, 140.0f);
			p.z += h * 0.55f;
			auto  d = p - from;
			float along = d.x * fwd.x + d.y * fwd.y + d.z * fwd.z;
			if (along < 10.0f || along > bestAlong) continue;
			if ((d - fwd * along).Length() > h * (already ? 0.60f : 0.45f)) continue;
			best = &a;
			bestAlong = along;
		}
		if (!best) return false;
		auto f = Find(*cat, best->type);
		if (!f || !HasGenetics(*f)) return false;
		const double now = Game::GameHours();
		title = DisplayName(*f, *best);
		title += ' ';
		for (int i = 0; i < std::clamp(GradeOf(*best), 1, 5); ++i) title += "\xE2\x98\x85";   // its grade, same stars as in the menu
		text = TypeLabel(*f, *best, now);
		if (HungryRecent(*best, 3)) text += " \xC2\xB7 hungry";
		if (best->ext.contains("dueAt")) text += " \xC2\xB7 expecting";
		if (ButcherReady(*f, *best, now)) text += " \xC2\xB7 ready for the butcher";
		text += " \xC2\xB7 Activate: Look after";
		housing = f->housing;
		return true;
	}

	std::string NearestHousing()
	{
		auto cat = Data::Get();
		auto pc = RE::PlayerCharacter::GetSingleton();
		if (!cat || !pc) return {};
		std::string best;
		float       bd = 1e9f;
		for (auto& [id, h] : cat->husbandry.housing) {
			auto form = EspIndex::Lookup(h.pen);
			auto r = form ? form->As<RE::TESObjectREFR>() : nullptr;
			if (!r || r->GetWorldspace() != pc->GetWorldspace()) continue;
			float d = r->GetPosition().GetDistance(pc->GetPosition());
			if (d < bd) { bd = d; best = id; }
		}
		return best;
	}

	namespace
	{
		std::uint32_t UidHash(const AnimalState& a)
		{
			std::uint32_t h = 2166136261u;
			for (unsigned char ch : a.uid) h = (h ^ ch) * 16777619u;
			return h ^ (h >> 15);
		}
		thread_local std::string g_lookEd;   // editor id of the npc BaseFor picked last (= file name of the menu portrait)
		RE::TESBoundObject* BaseFor(const Catalog& cat, const FarmAnimal& f, const AnimalState& a, double now)
		{
			// builds (pigs, user 13.12.): piglet / lean / normal / fat = ready for the butcher; the same npc name with an ending
			std::string build;
			if (auto& bd = JO(f.raw, "bodies"); bd.is_object() && !bd.empty()) {
				if (IsYoung(a, now)) build = JS(bd, "young");
				else if (f.slaughterFatten > 0.0 && a.fatten + 1e-6 >= f.slaughterFatten) build = JS(bd, "fat");
				else if (a.fatten < f.slaughterFatten * JNum(bd, "leanBelow", 0.35)) build = JS(bd, "lean");
			}
			auto look = [&build](const std::string& ed) -> RE::TESBoundObject* {
				if (ed.empty()) return nullptr;
				auto bf = build.empty() ? nullptr : EspIndex::Lookup(ed + build);
				g_lookEd = bf ? ed + build : ed;
				if (!bf) bf = EspIndex::Lookup(ed);
				return bf ? bf->As<RE::TESBoundObject>() : nullptr;
			};
			if (!f.actorMesh.empty() || !HasGenetics(f)) return look("EE_FarmBeehive");
			std::string sex = SexOf(a);
			if (IsYoung(a, now) && JB(JO(f.raw, "young"), "femaleBody", false)) sex = "f";   // calves: no bull hump yet
			// legendary line (Codex texture variants): own NPC bases (young / female / male)
			if (IsLegendary(a))
				if (auto b = look(JS(JO(JO(f.raw, "legendary"), "npc"), IsYoung(a, now) ? "young" : sex.c_str()))) return b;
			if (IsYoung(a, now))
				if (auto b = look(JS(JO(f.raw, "young"), "npc"))) return b;
			// rare-line variant (Codex textures): own NPC base when the esp has one, else the base animal + tint shader
			if (RareExpressed(a))
				if (auto b = look(JS(JO(JO(f.raw, "rare"), "npc"), sex.c_str()))) return b;
			// ordinary coats (pigs: pink / spotted / ginger): picked by the animal's own id, so it keeps its coat for life ("" = the plain npc)
			if (auto& coats = JA(JO(JO(f.raw, "sexes"), sex.c_str()), "coats"); coats.is_array() && !coats.empty()) {
				// 13.12.: a caught rabbit keeps the coat it had in the forest (ext "coat" = index in the coat list)
				auto& pick = a.ext.contains("coat") && a.ext["coat"].is_number_integer() ? coats[static_cast<std::size_t>((std::max)(0, a.ext["coat"].get<int>())) % coats.size()] : coats[UidHash(a) % coats.size()];
				if (pick.is_string())
					if (auto b = look(pick.get<std::string>())) return b;
			}
			if (auto b = look(JS(JO(JO(f.raw, "sexes"), sex.c_str()), "npc"))) return b;
			if (!f.actor.empty()) {
				auto bf = Config::ParseFormSpec(f.actor);
				return bf ? bf->As<RE::TESBoundObject>() : nullptr;
			}
			(void)cat;
			return nullptr;
		}
		std::string PortraitOf(const Catalog& cat, const FarmAnimal& f, const AnimalState& a, double now)
		{
			g_lookEd.clear();
			return BaseFor(cat, f, a, now) && HasGenetics(f) ? g_lookEd : std::string{};
		}
		std::string ShaderFor(const FarmAnimal& f, const AnimalState& a, RE::TESBoundObject* base)
		{
			if (IsLegendary(a)) return JS(JO(f.raw, "legendary"), "shader", "EE_FarmShader_Legendary");
			if (RareExpressed(a)) {
				auto variantNpc = JS(JO(JO(f.raw, "rare"), "npc"), SexOf(a).c_str());
				bool hasVariant = !variantNpc.empty() && base && EspIndex::Lookup(variantNpc) == static_cast<RE::TESForm*>(base);
				if (!hasVariant) return JS(JO(f.raw, "rare"), "tint");
			}
			return {};
		}
		std::map<std::uint32_t, std::pair<std::string, const void*>> g_shaderApplied;   // ref -> shader + the 3D it was applied to (re-apply after a reload)

		// ---------------------------------------------------------------------------------- pastures in the world (economy block 11.12.)
		// A pasture is the union of circles around XMarkerHeading refs EE_FarmPasture_<id>_<n> (the user moves AND scales them in the
		// CK: radius = pastures.<id>.radius * marker scale). By day the animals of the pasture's stables get a sandbox centre on the
		// pasture (Actor editor location = centre of the vanilla "sandbox near editor location" package), re-picked every
		// recentreSeconds so the herd spreads over the meadow; young animals keep their centre next to their mother. At night (and in
		// frost seasons) the centre is the pen marker again. The DLL leash (this sync, every 20 s in the garden) keeps them inside:
		// outside the area or inside an avoid zone (beds, fields, restaurant) -> unobserved: moved inside; observed: they walk back.
		struct Circle
		{
			RE::NiPoint3 c;
			float        r;
		};
		struct Graze
		{
			std::chrono::steady_clock::time_point next{};
			RE::NiPoint3                          centre{};
			bool                                  onPasture{ false };
		};
		std::map<std::string, Graze> g_graze;   // animal uid -> sandbox centre (not saved: re-picked after a load)
		bool                         g_editorLocLogged = false;

		RE::TESObjectREFR* RefByEd(const std::string& ed)
		{
			auto f = ed.empty() ? nullptr : EspIndex::Lookup(ed);
			return f ? f->As<RE::TESObjectREFR>() : nullptr;
		}
		std::vector<Circle> PastureCircles(const json& cfg, int level, const std::string& housing)
		{
			std::vector<Circle> out;
			auto& cs = JA(cfg, "circles");
			int   n = level <= 0 ? 0 : (cs.empty() ? 1 : cs[(std::min)(static_cast<std::size_t>(level), cs.size()) - 1].get<int>());
			float r0 = static_cast<float>(JNum(cfg, "radius", 400.0));
			auto  own = JS(JO(cfg, "markers"), housing.c_str());   // garden v8 12.12.: every kind has its own fenced pen, also inside one shared pasture upgrade
			for (int i = 1; i <= n; ++i)
				if (auto m = RefByEd((own.empty() ? JS(cfg, "marker") : own) + std::to_string(i)))
					out.push_back({ m->GetPosition(), r0 * (std::max)(0.2f, m->GetScale()) });
			return out;
		}
		const std::vector<Circle>& AvoidZones(const json& rules)
		{
			static std::vector<Circle> zones;
			static bool                built = false;
			if (built) return zones;
			built = true;
			for (auto& z : JA(rules, "avoid")) {
				float r = static_cast<float>(JNum(z, "radius", 250.0));
				if (auto ref = RefByEd(JS(z, "ref"))) zones.push_back({ ref->GetPosition(), r });
				auto pre = JS(z, "prefix");
				if (pre.empty()) continue;
				for (int i = 0; i < 40; ++i) {
					auto ref = RefByEd(std::format("{}{:02}", pre, i));
					if (!ref) {
						if (i > 2) break;
						continue;
					}
					zones.push_back({ ref->GetPosition(), r });
				}
			}
			logger::info("husbandry: {} pasture avoid zone(s)", zones.size());
			return zones;
		}
		float Dist2D(const RE::NiPoint3& a, const RE::NiPoint3& b) { return std::hypot(a.x - b.x, a.y - b.y); }
		// economy block 11.12. (in-game test): SetPosition / MoveTo on a loaded farm actor did not stick (the character controller put it
		// back, or it vanished). Relocating = the proven spawn path: delete the creature and place a fresh one of the same base at the
		// pen marker, positioned before its 3D loads (all animal data lives in the co-save, the creature itself is only a visual).
		RE::TESObjectREFR* Respawn(RE::TESObjectREFR* ref, RE::TESObjectREFR* pen, AnimalState& a, float x, float y, float z)
		{
			auto base = ref->GetBaseObject();
			if (!pen || !base) return ref;
			float scale = ref->GetScale();
			auto  nr = pen->PlaceObjectAtMe(base, true);
			if (!nr) return ref;
			RemoveCreature(ref);
			g_shaderApplied.erase(a.ref);
			nr->SetPosition(x, y, z);
			nr->SetAngle({ 0.0f, 0.0f, static_cast<float>(Rng::Uniform() * 6.2831853) });
			nr->SetScale(scale);
			a.ref = nr->GetFormID();
			return nr.get();
		}
		bool  InCircles(const std::vector<Circle>& cs, const RE::NiPoint3& p, float extra)
		{
			for (auto& c : cs)
				if (Dist2D(c.c, p) <= c.r + extra) return true;
			return false;
		}
		RE::NiPoint3 RandomIn(const std::vector<Circle>& cs, const std::vector<Circle>& avoid, float margin)
		{
			double total = 0.0;
			for (auto& c : cs) total += static_cast<double>(c.r) * c.r;
			RE::NiPoint3 p = cs.front().c;
			for (int t = 0; t < 10; ++t) {
				double pick = Rng::Uniform() * total;
				const Circle* c = &cs.front();
				for (auto& x : cs) {
					pick -= static_cast<double>(x.r) * x.r;
					if (pick <= 0.0) { c = &x; break; }
				}
				float r = (std::max)(20.0f, c->r - margin) * static_cast<float>(std::sqrt(Rng::Uniform())), w = static_cast<float>(Rng::Uniform() * 6.2831853);
				p = { c->c.x + r * std::cos(w), c->c.y + r * std::sin(w), c->c.z };
				if (!InCircles(avoid, p, 0.0f)) break;
			}
			return p;
		}
		bool Observed(RE::TESObjectREFR* ref, RE::PlayerCharacter* pc, double notLookingDist)
		{
			auto         pp = pc->GetPosition();
			RE::NiPoint3 toRef = ref->GetPosition() - pp;
			float        heading = pc->GetAngleZ();
			float        len = std::sqrt(toRef.x * toRef.x + toRef.y * toRef.y);
			bool         behind = len > 1.0f && (toRef.x * std::sin(heading) + toRef.y * std::cos(heading)) / len < 0.0f;
			return !behind && len <= notLookingDist;
		}
		// sets the centre of the vanilla "sandbox near editor location" package; true if it moved
		bool SetSandboxCentre(RE::Actor* actor, const RE::NiPoint3& c)
		{
			auto& rd = actor->GetActorRuntimeData();
			if (!g_editorLocLogged) {
				g_editorLocLogged = true;
				logger::info("husbandry: editor location of {:08X} was ({:.0f}, {:.0f}, {:.0f}) form {:08X}", actor->GetFormID(), rd.editorLocCoord.x,
					rd.editorLocCoord.y, rd.editorLocCoord.z, rd.editorLocForm ? rd.editorLocForm->GetFormID() : 0u);
			}
			if (Dist2D(rd.editorLocCoord, c) < 40.0f) return false;
			rd.editorLocCoord = c;
			if (!rd.editorLocForm) rd.editorLocForm = actor->GetWorldspace();
			return true;
		}
	}

	// 24.12.2026 (user: "lauter grosse Apiaries ineinander"): a bought hive sat at full size, 70 apart in a line (the model is 230
	// wide). Now hive k takes the k-th placed hive stand of the apiary (EE_FarmBeehive refs from the plugin near the pen, sorted):
	// same spot, angle and size, so it never overlaps anything (Seasons of Skyrim's snow cap of that stand fits it as well).
	// More hives than stands: a row beside the pen, 130 apart at the stands' size.
	namespace
	{
		struct HiveSlot { RE::NiPoint3 pos; float ang; float scale; };
		std::vector<HiveSlot> HiveSlots(RE::TESObjectREFR* a_pen)
		{
			std::vector<HiveSlot> out;
			auto tes = RE::TES::GetSingleton();
			auto bf = EspIndex::Lookup("EE_FarmBeehive");
			if (!tes || !bf || !a_pen) return out;
			tes->ForEachReferenceInRange(a_pen, 450.0f, [&](RE::TESObjectREFR* r) {
				if (r && r->GetBaseObject() == bf && !r->IsDisabled() && !r->IsDeleted() && !r->IsDynamicForm())
					out.push_back({ r->GetPosition(), r->GetAngleZ(), r->GetScale() });
				return RE::BSContainer::ForEachResult::kContinue;
			});
			std::ranges::sort(out, [](const HiveSlot& a, const HiveSlot& b) { return a.pos.x != b.pos.x ? a.pos.x < b.pos.x : a.pos.y < b.pos.y; });
			return out;
		}
		HiveSlot HiveSlotFor(RE::TESObjectREFR* a_pen, int a_k, std::map<RE::FormID, std::vector<HiveSlot>>& a_cache)
		{
			auto it = a_cache.find(a_pen->GetFormID());
			if (it == a_cache.end()) it = a_cache.emplace(a_pen->GetFormID(), HiveSlots(a_pen)).first;   // once per sync and pen
			auto& sl = it->second;
			if (a_k >= 0 && a_k < static_cast<int>(sl.size())) return sl[a_k];
			float sc = sl.empty() ? 0.45f : sl.front().scale;
			auto  pos = a_pen->GetPosition();
			float ang = a_pen->GetAngleZ();
			float off = (static_cast<float>(a_k - static_cast<int>(sl.size())) - 1.0f) * 130.0f;
			return { { pos.x + off * std::cos(ang), pos.y - off * std::sin(ang), pos.z + 5.0f }, ang, sc };
		}
	}

	void SyncWorld(State& st, const Catalog& cat)
	{
		auto&  t = cat.husbandry;
		double now = Game::GameHours();
		auto   fx = Rules::ComputeEffects(cat, st);
		auto   pc = RE::PlayerCharacter::GetSingleton();
		std::map<std::string, int> perPen;
		std::map<RE::FormID, std::vector<HiveSlot>> hiveSlots;
		for (auto& a : st.animals) {
			auto f = Find(cat, a.type);
			if (!f) continue;
			EnsureExt(cat, a);
			auto h = t.housing.find(f->housing);
			if (h == t.housing.end()) continue;
			int  k = perPen[f->housing]++;
			auto ref = a.ref ? RE::TESForm::LookupByID<RE::TESObjectREFR>(a.ref) : nullptr;
			auto base = BaseFor(cat, *f, a, now);
			// young -> adult (chick -> hen/rooster), rare-line variant or an old vanilla base: replace the creature
			if (ref && !ref->IsDeleted() && base && ref->GetBaseObject() != base && HasGenetics(*f)) {
				RemoveCreature(ref);
				g_shaderApplied.erase(a.ref);
				a.ref = 0;
				ref = nullptr;
			}
			auto penForm = EspIndex::Lookup(h->second.pen);
			auto pen = penForm ? penForm->As<RE::TESObjectREFR>() : nullptr;
			double radius = JNum(JO(JO(T(cat), "housing"), f->housing.c_str()), "radius", 300.0);
			if (!ref || ref->IsDeleted()) {
				if (!pen || !base) continue;
				if (!pen->Is3DLoaded() && !(pc && pc->GetWorldspace() == pen->GetWorldspace())) continue;
				auto nr = pen->PlaceObjectAtMe(base, true);
				if (!nr) continue;
				auto  pos = pen->GetPosition();
				float ang = pen->GetAngleZ();
				if (!HasGenetics(*f)) {
					auto hs = HiveSlotFor(pen, k, hiveSlots);   // 24.12.: on a hive stand, at its size (see HiveSlots)
					nr->SetPosition(hs.pos);
					nr->SetScale(hs.scale);
					ang = hs.ang;
				} else {
					float r = static_cast<float>(radius * 0.6 * std::sqrt(Rng::Uniform())), w = static_cast<float>(Rng::Uniform() * 6.2831853);
					nr->SetPosition(pos.x + r * std::cos(w), pos.y + r * std::sin(w), pos.z + 5.0f);
				}
				nr->SetAngle({ 0.0f, 0.0f, ang });
				a.ref = nr->GetFormID();
				ref = nr.get();
				st.Touch();
				logger::info("husbandry: spawned {} ({} {}) at {}", a.name, a.type, SexOf(a), h->second.pen);
			}
			if (!ref) continue;
			// 24.12.: hives from older saves (full size in a tight row) move onto their stand once
			if (!HasGenetics(*f) && pen && ref->Is3DLoaded()) {
				auto hs = HiveSlotFor(pen, k, hiveSlots);
				auto p0 = ref->GetPosition();
				if (std::abs(ref->GetScale() - hs.scale) > 0.01f || std::hypot(p0.x - hs.pos.x, p0.y - hs.pos.y) > 5.0f) {
					ref->SetPosition(hs.pos);
					ref->SetScale(hs.scale);
					ref->SetAngle({ 0.0f, 0.0f, hs.ang });
					logger::info("husbandry: hive {} moved onto its stand", a.name);
				}
			}
			// name on the creature (crosshair)
			if (HasGenetics(*f)) {
				auto dn = DisplayName(*f, a);
				if (std::string(ref->GetDisplayFullName() ? ref->GetDisplayFullName() : "") != dn) ref->SetDisplayName(dn.c_str(), true);
			}
			// size: young animals grow, adults with the fattening
			if (f->actorMesh.empty() && HasGenetics(*f)) {
				float sc;
				if (IsYoung(a, now)) {
					auto&  ys = JA(JO(f->raw, "young"), "scale");
					double s0 = ys.size() > 0 ? ys[0].get<double>() : 0.5, s1 = ys.size() > 1 ? ys[1].get<double>() : 0.9;
					double born = JNum(a.ext, "bornAt", now), adult = JNum(a.ext, "adultAt", now);
					double p = adult > born ? std::clamp((now - born) / (adult - born), 0.0, 1.0) : 1.0;
					// the chick has its own model: grow it from 1.0 (chick size is in the mesh)
					sc = static_cast<float>(JS(JO(f->raw, "young"), "npc").empty() ? s0 + (s1 - s0) * p : 0.8 + 0.4 * p);
				} else sc = static_cast<float>(t.scaleMin + (t.scaleMax - t.scaleMin) * std::clamp(a.fatten / t.maxFatten, 0.0, 1.0));
				if (double v = JNum(f->raw, "sizeVary", 0.0); v > 0.0) sc *= static_cast<float>(1.0 - v + 2.0 * v * ((UidHash(a) >> 8) % 1000) / 999.0);   // no two alike
				if (std::abs(ref->GetScale() - sc) > 0.01f) ref->SetScale(sc);
			}
			// legendary sheen / rare-line tint (until the Codex textures + variant NPCs exist)
			auto shader = ShaderFor(*f, a, ref->GetBaseObject());
			if (!shader.empty() && ref->Is3DLoaded() && g_shaderApplied[a.ref] != std::make_pair(shader, static_cast<const void*>(ref->Get3D()))) {
				if (auto sf = EspIndex::Lookup(shader); sf && sf->Is(RE::FormType::EffectShader)) {
					ref->ApplyEffectShader(sf->As<RE::TESEffectShader>(), -1.0f);
					g_shaderApplied[a.ref] = { shader, static_cast<const void*>(ref->Get3D()) };
				}
			}
			// economy block 11.12.: pasture by day (union of marker circles), pen at night / in frost seasons
			if (pen && pc && HasGenetics(*f) && ref->Is3DLoaded()) {
				auto  actor = ref->As<RE::Actor>();
				auto& L = JO(T(cat), "leash");
				auto& PR = JO(T(cat), "pastureRules");
				auto  pz = PastureFor(cat, fx, f->housing);
				double hod = std::fmod(now, 24.0);
				auto&  dhr = JA(PR, "dayHours");
				bool   day = hod >= (dhr.size() > 0 ? dhr[0].get<double>() : 7.0) && hod < (dhr.size() > 1 ? dhr[1].get<double>() : 19.0);
				auto   season = Seasons::At(now);
				bool   winter = JB(PR, "stayInWinter", true) && !season.empty() && cat.garden.frostSeasons.contains(season);
				std::vector<Circle> area;
				// 13.12. (user): also without the pasture upgrade the herd uses the whole pen by day instead of crowding at the stable
				// (garden v8: circle 1 lies inside the kind's own fenced pen; the upgrade still gives its bonuses)
				if (pz.cfg && day && !winter) area = PastureCircles(*pz.cfg, (std::max)(1, pz.level), f->housing);
				auto& gz = g_graze[a.uid];
				double notLooking = JNum(L, "notLookingDist", 1500.0);
				if (!area.empty()) {
					auto& avoid = AvoidZones(PR);
					auto  clock = std::chrono::steady_clock::now();
					bool  fresh = !gz.onPasture;
					gz.onPasture = true;
					// young ones stay close to their mother when she is out on the pasture
					RE::TESObjectREFR* mother = nullptr;
					if (IsYoung(a, now))
						if (auto mu = JS(a.ext, "mother"); !mu.empty())
							for (auto& m : st.animals)
								if (m.uid == mu && m.ref)
									if (auto mr = RE::TESForm::LookupByID<RE::TESObjectREFR>(m.ref); mr && !mr->IsDeleted() && mr->Is3DLoaded() && InCircles(area, mr->GetPosition(), 0.0f))
										mother = mr;
					if (mother) {
						float fm = static_cast<float>(JNum(PR, "followMother", 220.0)), w = static_cast<float>(Rng::Uniform() * 6.2831853);
						auto  mp = mother->GetPosition();
						gz.centre = { mp.x + fm * std::cos(w), mp.y + fm * std::sin(w), mp.z };
						gz.next = clock + std::chrono::seconds(15);
					} else if (fresh || clock >= gz.next || !InCircles(area, gz.centre, 0.0f)) {
						gz.centre = RandomIn(area, avoid, static_cast<float>(JNum(PR, "margin", 120.0)));
						gz.next = clock + std::chrono::milliseconds(static_cast<int>(JNum(PR, "recentreSeconds", 60.0) * (750 + Rng::Uniform() * 500)));
					}
					bool moved = actor && SetSandboxCentre(actor, gz.centre);
					auto p = ref->GetPosition();
					bool outside = !InCircles(area, p, static_cast<float>(JNum(PR, "leashExtra", 150.0))) || InCircles(avoid, p, 0.0f);
					if (outside && !Observed(ref, pc, notLooking)) {
						auto np = RandomIn(area, avoid, static_cast<float>(JNum(PR, "margin", 120.0)));
						ref = Respawn(ref, pen, a, np.x, np.y, np.z + 5.0f);
						actor = ref->As<RE::Actor>();
						if (actor) SetSandboxCentre(actor, gz.centre);
						ref->SetDisplayName(DisplayName(*f, a).c_str(), true);
						st.Touch();
						if (fresh) logger::info("husbandry: {} out to the {} ({})", a.name, JS(*pz.cfg, "name"), pz.lvl ? JS(*pz.lvl, "name") : "");
					}
					if ((moved || outside) && actor) actor->EvaluatePackage();
				} else {
					auto pos = pen->GetPosition();
					bool back = gz.onPasture;
					gz.onPasture = false;
					if (actor && SetSandboxCentre(actor, pos)) actor->EvaluatePackage();
					float d = ref->GetPosition().GetDistance(pos);
					if (d > radius + JNum(L, "extra", 200.0)) {
						if (!Observed(ref, pc, notLooking)) {
							float r = static_cast<float>(radius * 0.5 * std::sqrt(Rng::Uniform())), w = static_cast<float>(Rng::Uniform() * 6.2831853);
							ref = Respawn(ref, pen, a, pos.x + r * std::cos(w), pos.y + r * std::sin(w), pos.z + 5.0f);
							actor = ref->As<RE::Actor>();
							ref->SetDisplayName(DisplayName(*f, a).c_str(), true);
							st.Touch();
							logger::info("husbandry: {} {} ({:.0f} units) - back in the pen", a.name, back ? "home from the pasture" : "wandered off", d);
						}
						if (actor) actor->EvaluatePackage();
					}
				}
			}
		}
		// the drover's visit: cart reference enabled / disabled; Brannoc himself is a vanilla farmer spawned at EE_DroverMarker
		// (fix 11.12.: a persistent own NPC reference crashed the garden load) and removed after the visit
		bool  present = DroverPresent(cat, st, now);
		auto& D = JO(T(cat), "drover");
		if (auto cf = EspIndex::Lookup(JS(D, "cart")); cf)
			if (auto r = cf->As<RE::TESObjectREFR>()) {
				if (present && r->IsDisabled()) r->Enable(false);
				else if (!present && !r->IsDisabled()) r->Disable();
			}
		auto& dr = Sub(st.farm, "drover");
		auto  id = static_cast<std::uint32_t>(JNum(dr, "ref", 0.0));
		auto  ref = id ? RE::TESForm::LookupByID<RE::TESObjectREFR>(id) : nullptr;
		if (ref && ref->IsDeleted()) ref = nullptr;
		if (present && !ref) {
			auto mf = EspIndex::Lookup(JS(D, "marker"));
			auto marker = mf ? mf->As<RE::TESObjectREFR>() : nullptr;
			auto bf = Config::ParseFormSpec(JS(D, "npcBase", "0x1034E4~Skyrim.esm"));
			auto base = bf ? bf->As<RE::TESBoundObject>() : nullptr;
			if (marker && base && pc && pc->GetWorldspace() == marker->GetWorldspace()) {
				if (auto nr = marker->PlaceObjectAtMe(base, true)) {
					nr->SetDisplayName(JS(D, "name", "Brannoc the Drover").c_str(), true);
					dr["ref"] = static_cast<double>(nr->GetFormID());
					st.Touch();
					Story::Emit("EV_DROVER_ARRIVE", json::object());
					logger::info("husbandry: the drover arrived ({:08X})", nr->GetFormID());
				}
			}
		} else if (ref && present) {
			if (std::string(ref->GetDisplayFullName() ? ref->GetDisplayFullName() : "") != JS(D, "name", "Brannoc the Drover"))
				ref->SetDisplayName(JS(D, "name", "Brannoc the Drover").c_str(), true);
		} else if (ref && !present) {
			RemoveCreature(ref);
			dr.erase("ref");
			st.Touch();
			logger::info("husbandry: the drover left");
		}
	}
}
