// Delicious in Skyrim - block 7 (11.12.2026): player skill tree "Lumi's Lessons" (see skills.h).
#include "addons.h"
#include "skills.h"
#include "seasons.h"
#include "util.h"
#include <fstream>

namespace DIS::Skills
{
	namespace
	{
		struct NodeDef
		{
			std::string id, icon, branch, name, desc, line;
			std::string after;   // values.after: this very node has to be learned first (12.12.: Whispering Walls -> Hidden Paths)
			int         ring{ 0 };
			int         ranks{ 1 };
			std::vector<int> rankRings;   // ring of every rank (Keen Eye 1/2/3), else {ring}
			json        values = json::object();
		};
		struct SkData
		{
			bool                     ok{ false };
			std::vector<int>         ringRank{ 1, 2, 4, 6, 8 };
			std::vector<std::string> pointSkills;
			int                      tutorialPoint{ 1 };
			json                     branches = json::array(), lines = json::object();
			std::vector<NodeDef>     nodes;
		} g_d;

		const NodeDef* Find(const std::string& id)
		{
			for (auto& n : g_d.nodes)
				if (n.id == id) return &n;
			return nullptr;
		}

		const json& SkillDoc(const State& st)
		{
			static const json empty = json::object();
			auto it = st.flags.find("skills");
			return it != st.flags.end() && it->is_object() ? *it : empty;
		}
		json& SkillDocW(State& st)
		{
			auto& s = st.flags["skills"];
			if (!s.is_object()) s = json::object();
			if (!s["r"].is_object()) s["r"] = json::object();
			if (!s["free"].is_object()) s["free"] = json::object();
			if (!s["spent"].is_number_integer()) s["spent"] = 0;
			return s;
		}

		int Earned(const State& st)
		{
			int n = 0;
			for (int i = 0; i < kSkillCount; ++i) {
				auto s = static_cast<Skill>(i);
				if (std::ranges::find(g_d.pointSkills, std::string(SkillId(s))) != g_d.pointSkills.end()) n += (std::max)(0, st.Level(s) - 1);
			}
			auto sit = st.flags.find("story");
			if (sit != st.flags.end() && sit->is_object()) {
				auto t = sit->find("tut");
				if (t != sit->end() && t->is_object() && t->value("finishedChain", false)) n += g_d.tutorialPoint;
			}
			return n;
		}
		int Spent(const State& st) { return SkillDoc(st).value("spent", 0); }

		int RingOfRank(const NodeDef& n, int rank)   // rank 1..ranks
		{
			if (!n.rankRings.empty() && rank >= 1 && rank <= static_cast<int>(n.rankRings.size())) return n.rankRings[rank - 1];
			return n.ring;
		}
		int RenownNeed(int ring) { return ring >= 0 && ring < static_cast<int>(g_d.ringRank.size()) ? g_d.ringRank[ring] : 99; }

		// can the NEXT rank of n be learned? reason empty = yes (points not checked)
		std::string LockReason(const Catalog& cat, const State& st, const NodeDef& n, int& ringOut)
		{
			int rank = RankOf(st, n.id);
			ringOut = RingOfRank(n, (std::min)(rank + 1, n.ranks));
			if (rank >= n.ranks) return "learned";
			int renown = Rules::RenownRank(cat, st);
			if (renown < RenownNeed(ringOut)) return std::format("needs renown rank {} ({})", RenownNeed(ringOut), Rules::RenownName(cat, RenownNeed(ringOut)));
			if (n.branch == "center") return {};
			if (RankOf(st, "lumis_blessing") <= 0) return "learn Lumi's Blessing first";
			if (rank > 0) return {};   // next rank of a node already learned (Keen Eye II/III)
			if (!n.after.empty())
				if (auto p = Find(n.after)) return RankOf(st, n.after) > 0 ? std::string() : std::format("learn {} first", p->name);
			// previous occupied ring of the branch
			int prev = -1;
			for (auto& o : g_d.nodes) {
				if (o.branch != n.branch) continue;
				for (int k = 1; k <= o.ranks; ++k) {
					int r = RingOfRank(o, k);
					if (r < ringOut) prev = (std::max)(prev, r);
				}
			}
			if (prev < 1) return {};   // first ring of the branch: the centre is enough
			for (auto& o : g_d.nodes) {
				if (o.branch != n.branch) continue;
				int have = RankOf(st, o.id);
				for (int k = 1; k <= have; ++k)
					if (RingOfRank(o, k) >= prev && RingOfRank(o, k) < ringOut) return {};
			}
			return "learn a skill of the inner ring of this branch first";
		}

		std::string Pick(const json& arr)
		{
			if (!arr.is_array() || arr.empty()) return {};
			return arr[Rng::Range(0, static_cast<int>(arr.size()) - 1)].get<std::string>();
		}
	}

	void Load()
	{
		SkData d;
		std::ifstream f("Data/SKSE/Plugins/Delicious/data/skills.json");
		if (!f) {
			logger::warn("skills: skills.json missing - skill tree disabled");
			g_d = d;
			return;
		}
		try {
			json j = json::parse(f);
			Seasons::Adapt(j);
			Addons::Overlay(j, "data/skills.json");
			if (j.contains("ringRank")) d.ringRank = j["ringRank"].get<std::vector<int>>();
			d.pointSkills = j.value("pointSkills", std::vector<std::string>{});
			d.tutorialPoint = j.value("tutorialPoint", 1);
			d.branches = j.value("branches", json::array());
			d.lines = j.value("lines", json::object());
			for (auto& n : j.value("nodes", json::array())) {
				NodeDef x;
				x.id = n.value("id", "");
				x.icon = n.value("icon", x.id);
				x.branch = n.value("branch", "");
				x.ring = n.value("ring", 1);
				x.name = n.value("name", x.id);
				x.desc = n.value("desc", "");
				x.line = n.value("line", "");
				x.values = n.value("values", json::object());
				x.ranks = x.values.value("ranks", 1);
				x.after = x.values.value("after", std::string());
				if (x.values.contains("rankRings")) x.rankRings = x.values["rankRings"].get<std::vector<int>>();
				d.nodes.push_back(std::move(x));
			}
			d.ok = !d.nodes.empty();
		} catch (const std::exception& e) {
			logger::error("skills: skills.json unreadable: {}", e.what());
		}
		g_d = std::move(d);
		logger::info("skills: {} nodes, {} branches", g_d.nodes.size(), g_d.branches.size());
	}

	int RankOf(const State& st, const std::string& id)
	{
		auto& d = SkillDoc(st);
		auto  r = d.find("r");
		if (r == d.end() || !r->is_object()) return 0;
		auto it = r->find(id);
		return it != r->end() && it->is_number_integer() ? it->get<int>() : 0;
	}

	int Rank(const std::string& id)
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		return RankOf(st, id);
	}

	const json& Values(const std::string& id)
	{
		static const json empty = json::object();
		auto n = Find(id);
		return n ? n->values : empty;
	}

	double Val(const std::string& id, const char* key, double def)
	{
		auto& v = Values(id);
		auto  it = v.find(key);
		return it != v.end() && it->is_number() ? it->get<double>() : def;
	}

	void AddEffects(const State& st, Effects& fx)
	{
		auto& sd = SkillDoc(st);
		if (auto rr = sd.find("r"); rr != sd.end() && rr->is_object())
		for (auto& [id, r] : rr->items())
			if (r.is_number_integer() && r.get<int>() > 0) fx.numbers["sk_" + id] = r.get<int>();
		// block 6 fishing hooks
		if (RankOf(st, "patient_line") > 0) fx.numbers["fishSecondChance"] += 1.0;
		if (RankOf(st, "quality_catch") > 0) fx.numbers["fishQualityBonus"] += Val("quality_catch", "mu", 0.5);
		if (RankOf(st, "double_hook") > 0) fx.fishingCatchBonus += Val("double_hook", "catch", 0.08);
		if (RankOf(st, "night_angler") > 0) {
			fx.numbers["fishNightBonus"] += Val("night_angler", "nightCatch", 0.15);
			fx.numbers["fishNightMu"] += Val("night_angler", "nightMu", 0.5);
		}
		if (RankOf(st, "river_sense") > 0) fx.numbers["riverSense"] = 1.0;
		if (RankOf(st, "taste_tester") > 0) fx.failChanceMult *= Val("taste_tester", "failMult", 0.5);
	}

	int FreePoints()
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		return (std::max)(0, Earned(st) - Spent(st));
	}

	void OnGameLoaded()
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		// Keen Eye moved from Thornvale's upgrades (block 5) into the tree: the bought level becomes free ranks, once
		auto fit = st.flags.find("forest");
		if (fit == st.flags.end() || !fit->is_object()) return;
		auto uit = fit->find("upg");   // 11.12. abends: find, not operator[] - that created "upg": null and crashed AddEffects on load
		if (uit == fit->end()) return;
		if (!uit->is_object()) {
			fit->erase(uit);
			return;
		}
		auto& upg = *uit;
		if (!upg.contains("keen_eye")) return;
		int old = (std::min)(3, upg.value("keen_eye", 0));
		upg.erase("keen_eye");
		auto& d = SkillDocW(st);
		int have = d["r"].value("keen_eye", 0);
		if (old > have) {
			d["r"]["keen_eye"] = old;
			d["free"]["keen_eye"] = d["free"].value("keen_eye", 0) + (old - have);
			// the centre opens the branches - a migrated rank includes it for free
			if (d["r"].value("lumis_blessing", 0) <= 0) {
				d["r"]["lumis_blessing"] = 1;
				d["free"]["lumis_blessing"] = 1;
			}
		}
		st.Touch();
		logger::info("skills: Keen Eye rank {} taken over from Thornvale's upgrade (free)", old);
	}

	json Model(bool learnMode)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		int  earned = Earned(st), spent = Spent(st), renown = Rules::RenownRank(*cat, st);
		json nodes = json::array();
		for (auto& n : g_d.nodes) {
			int  ring = n.ring, rank = RankOf(st, n.id);
			auto why = LockReason(*cat, st, n, ring);
			std::string state = rank >= n.ranks ? "learned" : why.empty() ? (earned - spent > 0 ? "learnable" : "reachable") : "locked";
			json rr = json::array();
			for (int k = 1; k <= n.ranks; ++k) rr.push_back(RingOfRank(n, k));
			nodes.push_back({ { "id", n.id }, { "icon", n.icon }, { "branch", n.branch }, { "ring", n.ring }, { "name", n.name }, { "desc", n.desc },
				{ "rank", rank }, { "ranks", n.ranks }, { "rankRings", rr }, { "nextRing", ring }, { "state", state }, { "partial", rank > 0 && rank < n.ranks },
				{ "why", why == "learned" ? std::string() : why }, { "after", n.after } });
		}
		json ringRanks = json::array();
		for (std::size_t i = 0; i < g_d.ringRank.size(); ++i) ringRanks.push_back({ { "ring", i }, { "rank", g_d.ringRank[i] }, { "name", Rules::RenownName(*cat, g_d.ringRank[i]) }, { "open", renown >= g_d.ringRank[i] } });
		return { { "points", (std::max)(0, earned - spent) }, { "earned", earned }, { "spent", spent }, { "renown", renown },
			{ "renownName", Rules::RenownName(*cat, renown) }, { "rings", ringRanks }, { "branches", g_d.branches }, { "nodes", nodes }, { "learnMode", learnMode } };
	}

	bool Learn(const std::string& id, std::string& message, std::string& lineId)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto n = Find(id);
		if (!n) {
			message = "Unknown skill.";
			return false;
		}
		int ring = n->ring;
		auto why = LockReason(*cat, st, *n, ring);
		if (why == "learned") {
			message = std::format("{} is already learned.", n->name);
			return false;
		}
		if (!why.empty()) {
			message = std::format("{}: {}.", n->name, why);
			if (why.starts_with("needs renown")) lineId = g_d.lines.value("locked", std::string());
			return false;
		}
		if (Earned(st) - Spent(st) <= 0) {
			message = "No free skill points - level up your crafts (cooking, garden, forest, fishing, hunting, foraging, woodcutting, mining).";
			return false;
		}
		auto& d = SkillDocW(st);
		int r = d["r"].value(id, 0) + 1;
		d["r"][id] = r;
		d["spent"] = d.value("spent", 0) + 1;
		st.Touch();
		Rules::SyncGlobals(*cat, st);
		message = n->ranks > 1 ? std::format("Learned {} {}.", n->name, r == 2 ? "II" : r == 3 ? "III" : "I") : std::format("Learned {}.", n->name);
		lineId = n->line;
		logger::info("skills: learned {} rank {} (points left {})", id, r, Earned(st) - Spent(st));
		return true;
	}

	std::string OpenLine(bool withPoints) { return Pick(g_d.lines.value(withPoints ? "openPoints" : "openNone", json::array())); }
	std::string CloseLine() { return Pick(g_d.lines.value("close", json::array())); }
}
