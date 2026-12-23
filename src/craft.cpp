// Delicious in Skyrim - 12.12.2026: tool effects, custom endgame tools, bows, refinement (see craft.h).
#include "craft.h"
#include "config.h"
#include "espindex.h"
#include "forestprog.h"
#include "garden.h"
#include "gathering.h"
#include "nodes.h"
#include "skills.h"
#include "story.h"
#include "util.h"
#include <unordered_set>

namespace DIS::Craft
{
	namespace
	{
		struct Fx { std::string name, fx, text, ingot; double base{ 0 }, step{ 0 }; };
		struct Form { Mats m; std::string name; };
		std::mutex                                g_lock;
		std::map<std::string, Fx>                 g_ore, g_wood, g_bow;     // material -> effect
		std::vector<std::string>                  g_oreOrder, g_woodOrder;
		std::unordered_map<RE::FormID, Form>      g_forms;
		std::vector<std::pair<std::string, std::string>> g_tier;             // tier -> (ore, wood)
		std::unordered_set<RE::FormID>            g_animals;                // actor bases EE_Animal_*
		std::atomic<RE::TESAmmo*>                 g_ammo{ nullptr };
		Mats                                      g_hunter;
		std::chrono::steady_clock::time_point     g_hunterAt{}, g_seedAt{};

		const json& C()
		{
			static const json empty = json::object();
			auto& c = Data::Get()->craft;
			return c.is_object() ? c : empty;
		}
		const json& Sub(const char* k)
		{
			static const json empty = json::object();
			auto it = C().find(k);
			return it != C().end() ? *it : empty;
		}
		double At(const json& a, int i, double def)
		{
			return a.is_array() && i >= 0 && i < static_cast<int>(a.size()) && a[i].is_number() ? a[i].get<double>() : def;
		}
		const json& Doc(const State& st)
		{
			static const json empty = json::object();
			auto it = st.flags.find("craft");
			return it != st.flags.end() && it->is_object() ? *it : empty;
		}
		json& DocW(State& st)
		{
			auto& d = st.flags["craft"];
			if (!d.is_object()) d = json::object();
			if (!d["lv"].is_object()) d["lv"] = json::object();
			return d;
		}
		int Stage(const State& st, const std::string& mat)
		{
			auto& d = Doc(st);
			auto  l = d.find("lv");
			return l != d.end() && l->is_object() ? l->value(mat, 0) : 0;
		}
		int MaxStage()
		{
			auto it = Sub("refine").find("days");
			return it != Sub("refine").end() && it->is_array() ? static_cast<int>(it->size()) : 0;
		}
		double Value(const State& st, const std::string& mat, const Fx& f, int stage = -1) { return f.base + f.step * (stage < 0 ? Stage(st, mat) : stage); }
		std::string Text(const Fx& f, double v)
		{
			auto t = f.text;
			if (auto p = t.find("{v}"); p != std::string::npos) t.replace(p, 3, std::format("{:.0f}", v));
			return t;
		}
		const Fx* Find(const std::map<std::string, Fx>& m, const std::string& k)
		{
			auto it = m.find(k);
			return it != m.end() ? &it->second : nullptr;
		}

		// ---------------------------------------------------------------- costs
		struct Cost
		{
			std::vector<std::pair<std::string, int>> mats;
			double                                   rep{ 0 };
		};
		void Put(Cost& c, const std::string& item, int n)
		{
			if (n <= 0 || item.empty()) return;
			for (auto& [i, q] : c.mats)
				if (i == item) { q += n; return; }
			c.mats.emplace_back(item, n);
		}
		std::string Reason(const Catalog& cat, const State& st, const Cost& c)
		{
			std::string miss;
			for (auto& [i, n] : c.mats)
				if (int h = State::Total(st.stock, i); h < n) miss += std::format("{}{} {} ({} of {})", miss.empty() ? "" : ", ", n, cat.ItemName(i), h, n);
			if (st.reputation + 1e-6 < c.rep) miss += std::format("{}{:.0f} reputation", miss.empty() ? "" : ", ", c.rep);
			return miss.empty() ? std::string{} : "Missing: " + miss + ".";
		}
		json CostJson(const Catalog& cat, const State& st, const Cost& c)
		{
			json m = json::array();
			for (auto& [i, n] : c.mats) m.push_back({ { "id", i }, { "name", cat.ItemName(i) }, { "qty", n }, { "have", State::Total(st.stock, i) }, { "minStars", 1 } });
			return { { "materials", m }, { "gold", 0 }, { "reputation", c.rep }, { "missing", Reason(cat, st, c) } };
		}
		void Pay(State& st, const Cost& c)
		{
			for (auto& [i, n] : c.mats) {
				int left = n;
				for (int s = 1; s <= kStars && left > 0; ++s) {
					int t = (std::min)(left, State::Count(st.stock, i, s));
					if (t > 0) State::Remove(st.stock, i, s, t), left -= t;
				}
			}
			State::Prune(st.stock);
			if (c.rep > 0) Rules::SpendReputation(st, c.rep);
		}
		Cost RefineCost(const std::string& mat, int stage)   // stage = the one to reach, 1-based
		{
			Cost  c;
			auto& r = Sub("refine");
			int   i = stage - 1;
			auto  arr = [&](const char* k) { return static_cast<int>(At(r.value(k, json::array()), i, 0)); };
			if (auto o = Find(g_ore, mat)) Put(c, o->ingot, arr("ingots"));
			else Put(c, mat, arr("logs"));
			Put(c, C().value("fuel", std::string("wood_skyrim")), arr("fuel"));
			auto ex = r.value("extra", json::array());
			if (i < static_cast<int>(ex.size()) && ex[i].is_object())
				for (auto& [k, v] : ex[i].items()) Put(c, k, v.get<int>());
			c.rep = arr("reputation");
			return c;
		}
		Cost ForgeCost(const std::string& ore, const std::string& wood)
		{
			Cost  c;
			auto& j = Sub("custom");
			if (auto o = Find(g_ore, ore)) Put(c, o->ingot, j.value("ingots", 40));
			Put(c, wood, j.value("logs", 80));
			Put(c, "ingot_shadowsteel", j.value("shadowsteel", 20));
			c.rep = j.value("reputation", 600.0);
			return c;
		}
		double Hours(const State& st, double h)   // the terrace stone of the tool bench counts here, too
		{
			if (auto t = Rules::Terrace(*Data::Get(), st))
				if (auto it = t->timeMult.find("toolbench"); it != t->timeMult.end()) return h * it->second;
			return h;
		}
		double Risk(const State& st, int stage)
		{
			double r = At(Sub("refine").value("risk", json::array()), stage - 1, 0.5);
			return Skills::RankOf(st, "steady_hand") > 0 ? r * Skills::Val("steady_hand", "riskMult", 0.5) : r;
		}
		std::string Locked(const State& st)
		{
			int  t = C().value("unlockTier", 8);
			auto o = st.flags.value("toolsOwned", json::array());
			for (auto& x : o)
				if (x == std::format("P{}", t) || x == std::format("A{}", t)) return {};
			return std::format("First craft a {} or a {}.", Nodes::ToolTierName("pickaxe", t), Nodes::ToolTierName("axe", t));
		}
		std::string FormId(const std::string& kind, const std::string& ore, const std::string& wood)
		{
			return std::format("EE_Custom_{}_{}_{}", kind == "axe" ? "Axe" : "Pickaxe", ore, wood.starts_with("wood_") ? wood.substr(5) : wood);
		}
		json Fail(const std::string& m) { return { { "ok", false }, { "messages", json::array({ m }) }, { "minutes", 0 } }; }
		json Ok(const std::string& m) { return { { "ok", true }, { "messages", json::array({ m }) }, { "minutes", 0 } }; }
		std::string MatName(const std::string& mat) { return g_ore.contains(mat) ? g_ore[mat].name : Data::Get()->ItemName(mat); }
		json JobJson(const json& j)
		{
			double h = (std::max)(0.01, JNum(j, "hours", 1.0)), t = std::clamp(Game::GameHours() - JNum(j, "start", 0.0), 0.0, h);
			return { { "name", j.value("name", std::string()) }, { "progress", t / h }, { "etaHours", h - t }, { "risk", JNum(j, "risk", 0.0) }, { "mat", j.value("mat", std::string()) } };
		}

		// ---------------------------------------------------------------- hits on our forest animals
		enum Target { kNone, kAnimal, kCorrupted };
		Target KindOf(RE::Actor* a)
		{
			auto b = a ? a->GetActorBase() : nullptr;
			if (!b) return kNone;
			{
				std::scoped_lock l(g_lock);
				if (g_animals.contains(b->GetFormID())) return kAnimal;
			}
			return ForestProg::IsSpirit(b->GetFormID()) ? kCorrupted : kNone;
		}
		float HitDamage(RE::Actor* a, RE::TESObjectWEAP* w)
		{
			auto p = a->GetActorRuntimeData().currentProcess;
			auto h = p && p->middleHigh ? p->middleHigh->lastHitData : nullptr;
			if (h && h->totalDamage > 0.0f && h->aggressor.get().get() == RE::PlayerCharacter::GetSingleton()) return h->totalDamage;
			return w ? static_cast<float>(w->GetAttackDamage()) : 0.0f;
		}

		std::string Apply(RE::Actor* a, const Mats& m, bool bow, float dmg, bool unnoticed, float dist)
		{
			auto kind = KindOf(a);
			if (kind == kNone || a->IsDead()) return {};
			auto&       st = State::Get();
			auto        cat = Data::Get();
			std::string out;
			double      more = 0.0, finish = 0.0;
			bool        arrow = false, crit = false;
			{
				std::scoped_lock l(st.lock);
				g_hunter = m;
				g_hunterAt = std::chrono::steady_clock::now();
				more += P(st, m, kind == kCorrupted ? "corrupted" : "animals");
				bool distant = dist >= static_cast<float>(C().value("farDistance", 1500.0));
				if (bow) {
					if (distant) more += P(st, m, "far");
					double cc = C().value("bowCrit", 0.05) + P(st, m, "crit");
					if (Skills::RankOf(st, "eagle_eye") > 0) cc += Skills::Val("eagle_eye", distant ? "critFar" : "crit", distant ? 0.2 : 0.1);
					if (Rng::Chance((std::min)(cc, 0.9))) {
						crit = true;
						more += (Skills::RankOf(st, "heart_shot") > 0 ? Skills::Val("heart_shot", "critMult", 3.0) : C().value("bowCritMult", 2.0)) - 1.0;
					}
					if (unnoticed && Skills::RankOf(st, "first_arrow") > 0) more += Skills::Val("first_arrow", "bonus", 1.0);
					if (kind == kAnimal) finish = P(st, m, "finish");
					arrow = Rng::Chance(P(st, m, "arrow"));
				}
				auto now = std::chrono::steady_clock::now();
				if (double p = P(st, m, "hitseed"); p > 0.0 && now - g_seedAt > std::chrono::milliseconds(static_cast<int>(1000.0 * C().value("seedLockSeconds", 2.0)))) {
					g_seedAt = now;
					if (Rng::Chance(p))
						if (auto s = Gather::RandomSeed(Config::IsNightForest(a)); !s.empty()) {
							auto r = Rules::AddGathered(*cat, st, s, 1, 1);
							if (r.stored > 0) out = std::format("{} +1", cat->ItemName(s));
							st.Touch();
						}
				}
			}
			auto  avo = a->AsActorValueOwner();
			float hp = avo->GetActorValue(RE::ActorValue::kHealth), full = (std::max)(1.0f, avo->GetPermanentActorValue(RE::ActorValue::kHealth));
			float extra = dmg * static_cast<float>(more);
			bool  fell = finish > 0.0 && hp - extra > 0.0f && (hp - extra) / full < finish;
			if (fell) extra = hp + 1.0f;
			if (hp > 0.0f && extra > 0.0f) {
				if (extra >= hp) a->KillImpl(RE::PlayerCharacter::GetSingleton(), extra, true, false);   // counts as the player's kill
				else avo->RestoreActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, -extra);
			}
			if (arrow)
				if (auto am = g_ammo.load()) RE::PlayerCharacter::GetSingleton()->AddObjectToContainer(am, nullptr, 1, nullptr);
			if (crit) out += std::string(out.empty() ? "" : "\n") + "Critical hit!";
			logger::info("craft: hit {} {:08X} with {} {}/{}: {:.1f} + {:.1f} (health {:.1f} of {:.0f}){}{}{}{}", kind == kCorrupted ? "corrupted" : "animal", a->GetFormID(),
				m.kind.empty() ? "other" : m.kind, m.ore, m.wood, dmg, extra, hp, full, crit ? " crit" : "", fell ? " finished" : "", unnoticed ? " unnoticed" : "", arrow ? " arrow back" : "");
			return out;
		}

		class Sinks : public RE::BSTEventSink<RE::TESHitEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent* e, RE::BSTEventSource<RE::TESHitEvent>*) override
			{
				auto pc = RE::PlayerCharacter::GetSingleton();
				if (!e || !e->target || !e->cause || e->cause.get() != pc || !e->source) return RE::BSEventNotifyControl::kContinue;
				auto a = e->target->As<RE::Actor>();
				if (!a || a->IsDead() || KindOf(a) == kNone) return RE::BSEventNotifyControl::kContinue;
				auto w = RE::TESForm::LookupByID<RE::TESObjectWEAP>(e->source);
				if (!w) return RE::BSEventNotifyControl::kContinue;
				float dmg = HitDamage(a, w);
				bool  bow = w->IsBow() || w->IsCrossbow();
				bool  quiet = e->flags.any(RE::TESHitEvent::Flag::kSneakAttack) || !a->IsInCombat();
				RE::ObjectRefHandle h = a->CreateRefHandle();
				RE::FormID src = e->source;
				SafeTask("craft hit", [h, src, dmg, bow, quiet]() {
					auto r = h.get();
					auto t = r ? r->As<RE::Actor>() : nullptr;
					auto p = RE::PlayerCharacter::GetSingleton();
					if (!t || !p || !Config::IsInForest(t)) return;
					auto hp = t->AsActorValueOwner();
					// not noticed = the first hit on an animal that neither fights nor flees
					bool first = quiet && hp->GetActorValue(RE::ActorValue::kHealth) + dmg * 1.05f + 1.0f >= hp->GetPermanentActorValue(RE::ActorValue::kHealth);
					auto msg = Apply(t, Of(RE::TESForm::LookupByID(src)), bow, dmg, first, p->GetPosition().GetDistance(t->GetPosition()));
					if (!msg.empty()) Game::Notify(msg);
				});
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_sinks;
	}

	void Resolve()
	{
		std::scoped_lock l(g_lock);
		g_ore.clear(), g_wood.clear(), g_bow.clear(), g_oreOrder.clear(), g_woodOrder.clear(), g_forms.clear(), g_animals.clear(), g_tier.clear();
		auto read = [](const char* key, std::map<std::string, Fx>& to, std::vector<std::string>* order) {
			for (auto& x : C().value(key, json::array())) {
				auto id = x.value("id", std::string());
				to[id] = { x.value("name", id), x.value("fx", std::string()), x.value("text", std::string()), x.value("ingot", std::string()), JNum(x, "base", 0), JNum(x, "step", 0) };
				if (order) order->push_back(id);
			}
		};
		read("ores", g_ore, &g_oreOrder);
		read("woods", g_wood, &g_woodOrder);
		read("bowFx", g_bow, nullptr);
		g_tier.push_back({ "", "" });
		for (std::size_t i = 0; i < g_oreOrder.size() && i < g_woodOrder.size(); ++i) g_tier.push_back({ g_oreOrder[i], g_woodOrder[i] });
		int missing = 0;
		for (auto& [kind, arr] : Data::Get()->mining.value("toolForms", json::object()).items())
			for (std::size_t t = 0; arr.is_array() && t < arr.size() && t < g_tier.size(); ++t)
				if (auto f = EspIndex::Lookup(arr[t].get<std::string>())) g_forms[f->GetFormID()] = { { kind, g_tier[t].first, g_tier[t].second, false }, "" };
		for (const char* kind : { "pickaxe", "axe" })
			for (auto& o : g_oreOrder)
				for (auto& w : g_woodOrder) {
					if (auto f = EspIndex::Lookup(FormId(kind, o, w))) g_forms[f->GetFormID()] = { { kind, o, w, true }, "" };
					else ++missing;
				}
		for (auto& b : C().value("bows", json::array()))
			if (auto f = EspIndex::Lookup(b.value("form", std::string()))) {
				auto w = b.value("wood", std::string());
				g_forms[f->GetFormID()] = { { "bow", "", g_bow.contains(w) ? w : "", false }, b.value("name", std::string()) };
			} else
				++missing;
		for (auto& [id, f] : EspIndex::WithPrefix("ee_animal_"))
			if (f->Is(RE::FormType::NPC)) g_animals.insert(f->GetFormID());
		logger::info("craft: {} ore / {} wood / {} bow effect(s), {} weapon form(s) ({} missing), {} forest animal base(s), {} refinement stage(s)",
			g_ore.size(), g_wood.size(), g_bow.size(), g_forms.size(), missing, g_animals.size(), MaxStage());
	}

	void RegisterEvents()
	{
		static bool done = false;
		if (done) return;
		if (auto s = RE::ScriptEventSourceHolder::GetSingleton()) s->AddEventSink<RE::TESHitEvent>(&g_sinks), done = true;
	}

	Mats Of(const RE::TESForm* f)
	{
		if (!f) return {};
		std::scoped_lock l(g_lock);
		auto it = g_forms.find(f->GetFormID());
		return it != g_forms.end() ? it->second.m : Mats{};
	}

	Mats OfTool(const std::string& kind, int tier)
	{
		std::scoped_lock l(g_lock);
		if (tier < 0 || tier >= static_cast<int>(g_tier.size())) return { kind, "", "", false };
		return { kind, g_tier[tier].first, g_tier[tier].second, false };
	}

	Mats Parse(const std::string& s)
	{
		auto a = s.find(':'), b = a == std::string::npos ? a : s.find(':', a + 1);
		Mats m{ s.substr(0, a), "", "", true };
		if (b != std::string::npos) m.ore = s.substr(a + 1, b - a - 1), m.wood = s.substr(b + 1);
		return m;
	}

	Mats Equipped()
	{
		auto pc = RE::PlayerCharacter::GetSingleton();
		return pc ? Of(pc->GetEquippedObject(false)) : Mats{};
	}

	Mats Hunter()
	{
		std::scoped_lock l(State::Get().lock);
		return g_hunterAt.time_since_epoch().count() && std::chrono::steady_clock::now() - g_hunterAt < std::chrono::minutes(10) ? g_hunter : Equipped();
	}

	double Pct(const State& st, const Mats& m, const char* fx)
	{
		if (!m) return 0.0;
		double v = 0.0;
		if (auto o = Find(g_ore, m.ore); o && o->fx == fx) v += Value(st, m.ore, *o);
		if (auto w = Find(m.kind == "bow" ? g_bow : g_wood, m.wood); w && w->fx == fx) v += Value(st, m.wood, *w);
		return v;
	}

	std::vector<std::string> Lines(const State& st, const Mats& m)
	{
		std::vector<std::string> v;
		if (auto o = Find(g_ore, m.ore)) v.push_back(Text(*o, Value(st, m.ore, *o)));
		if (auto w = Find(m.kind == "bow" ? g_bow : g_wood, m.wood)) v.push_back(Text(*w, Value(st, m.wood, *w)));
		return v;
	}

	std::string FindItem(const char* list)
	{
		auto a = Sub("finds").value(list, json::array());
		return a.empty() ? std::string{} : a[Rng::Range(0, static_cast<int>(a.size()) - 1)].get<std::string>();
	}

	int Extra(const State& st, const Mats& m, bool night, double doubleBase, double plusBase, int count)
	{
		double twice = doubleBase + P(st, m, "double"), plus = plusBase + (night ? P(st, m, "night") : 0.0), r = Rng::Uniform();
		return r < twice ? count * 2 : r < twice + plus ? count + 1 : count;
	}

	std::vector<std::pair<std::string, int>> Finds(const State& st, const Mats& m, bool night, double dustBase, int dustMax)
	{
		std::vector<std::pair<std::string, int>> v;
		auto put = [&](const std::string& id, int n) { if (!id.empty()) v.emplace_back(id, n); };
		bool axe = m.kind == "axe";
		if (Rng::Chance(P(st, m, "seed"))) put(Gather::RandomSeed(night), 1);
		if (Rng::Chance(dustBase + P(st, m, "dust"))) put("fairy_dust", Rng::Range(1, (std::max)(1, dustMax)));
		if (Rng::Chance(P(st, m, "fruit"))) put(FindItem(axe ? "fruit" : "berry"), 1);
		if (Rng::Chance(P(st, m, "herb"))) put(FindItem(axe ? "mushroom" : "herb"), 1);
		return v;
	}

	json BuildState()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto& d = Doc(st);
		json  out{ { "locked", Locked(st) }, { "maxStage", MaxStage() }, { "steady", Skills::RankOf(st, "steady_hand") > 0 }, { "waste", Skills::RankOf(st, "nothing_wasted") > 0 } };
		json  mats = json::array();
		auto  add = [&](const std::string& id, bool ore) {
			int  s = Stage(st, id), mx = MaxStage();
			json now = json::array(), next = json::array();
			auto line = [&](const Fx* f, const char* tag) {
				if (!f) return;
				now.push_back(std::string(tag) + Text(*f, Value(st, id, *f)));
				if (s < mx) next.push_back(std::string(tag) + Text(*f, Value(st, id, *f, s + 1)));
			};
			line(Find(ore ? g_ore : g_wood, id), ore ? "" : "Tools: ");
			if (!ore) line(Find(g_bow, id), "Bow: ");
			auto f = Find(ore ? g_ore : g_wood, id);
			json m{ { "id", id }, { "ore", ore }, { "item", ore ? f->ingot : id }, { "name", MatName(id) }, { "short", f->name }, { "stage", s }, { "now", now }, { "next", next },
				{ "have", State::Total(st.stock, ore ? f->ingot : id) } };
			if (s < mx) {
				auto c = RefineCost(id, s + 1);
				m["cost"] = CostJson(*cat, st, c);
				m["risk"] = Risk(st, s + 1);
				m["hours"] = Hours(st, 24.0 * At(Sub("refine").value("days", json::array()), s, 7.0));
			}
			mats.push_back(m);
		};
		for (auto& o : g_oreOrder) add(o, true);
		for (auto& w : g_woodOrder) add(w, false);
		out["mats"] = mats;
		if (auto j = d.find("job"); j != d.end() && j->is_object()) out["job"] = JobJson(*j);
		if (auto j = d.find("forge"); j != d.end() && j->is_object()) out["forge"] = JobJson(*j);
		auto& cu = Sub("custom");
		out["custom"] = { { "ingots", cu.value("ingots", 40) }, { "logs", cu.value("logs", 80) }, { "shadowsteel", cu.value("shadowsteel", 20) }, { "reputation", cu.value("reputation", 600) },
			{ "hours", Hours(st, cu.value("hours", 48.0)) }, { "shadowHave", State::Total(st.stock, "ingot_shadowsteel") }, { "shadowName", cat->ItemName("ingot_shadowsteel") },
			{ "repHave", st.reputation } };
		return out;
	}

	json Refine(const std::string& mat)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		if (!g_ore.contains(mat) && !g_wood.contains(mat)) return Fail("Unknown material.");
		if (auto why = Locked(st); !why.empty()) return Fail(why);
		auto& d = DocW(st);
		if (d.contains("job") && d["job"].is_object()) return Fail("Something is being refined already - one material at a time.");
		int s = Stage(st, mat) + 1;
		if (s > MaxStage()) return Fail("This material is refined to the limit.");
		auto c = RefineCost(mat, s);
		if (auto why = Reason(*cat, st, c); !why.empty()) return Fail(why);
		Pay(st, c);
		json paid = json::object();
		for (auto& [i, n] : c.mats) paid[i] = n;
		double h = Hours(st, 24.0 * At(Sub("refine").value("days", json::array()), s - 1, 7.0));
		d["job"] = { { "mat", mat }, { "to", s }, { "start", Game::GameHours() }, { "hours", h }, { "risk", Risk(st, s) }, { "paid", paid }, { "name", std::format("{} {}", MatName(mat), s) } };
		st.Touch();
		logger::info("craft: refining {} to stage {} started ({:.0f} h, risk {:.0f} %)", mat, s, h, 100.0 * Risk(st, s));
		Story::Emit("EV_STATION_START", { { "station", "toolbench" }, { "recipe", "refine" } });
		return Ok(std::format("Refining {} to stage {} - ready in {:.1f} days.", MatName(mat), s, h / 24.0));
	}

	json Forge(const std::string& kind, const std::string& ore, const std::string& wood)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		if ((kind != "pickaxe" && kind != "axe") || !g_ore.contains(ore) || !g_wood.contains(wood)) return Fail("Unknown combination.");
		if (auto why = Locked(st); !why.empty()) return Fail(why);
		auto& d = DocW(st);
		if (d.contains("forge") && d["forge"].is_object()) return Fail("A custom tool is being forged already.");
		auto edid = FormId(kind, ore, wood);
		if (!EspIndex::Lookup(edid)) return Fail("This tool is missing in the plugin.");
		auto c = ForgeCost(ore, wood);
		if (auto why = Reason(*cat, st, c); !why.empty()) return Fail(why);
		Pay(st, c);
		double h = Hours(st, Sub("custom").value("hours", 48.0));
		auto   name = std::format("{} & {} {}", g_ore[ore].name, g_wood[wood].name, kind == "axe" ? "Forester's Axe" : "Pickaxe");
		d["forge"] = { { "form", edid }, { "kind", kind }, { "name", name }, { "start", Game::GameHours() }, { "hours", h } };
		st.Touch();
		logger::info("craft: custom tool {} started ({:.0f} h)", edid, h);
		Story::Emit("EV_STATION_START", { { "station", "toolbench" }, { "recipe", "custom" } });
		return Ok(std::format("{} - ready in {:.1f} days.", name, h / 24.0));
	}

	void Tick()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::vector<std::string> notes;
		std::string              give;
		bool                     bow = false;
		{
			std::scoped_lock l(st.lock);
			if (!st.started) return;
			double now = Game::GameHours();
			auto   due = [&](const char* k) {
                auto& d = Doc(st);
                auto  j = d.find(k);
                return j != d.end() && j->is_object() && now >= JNum(*j, "start", 0) + JNum(*j, "hours", 0);
			};
			if (due("job")) {
				auto& d = DocW(st);
				auto  j = d["job"];
				d.erase("job");
				auto mat = j.value("mat", std::string());
				int  to = j.value("to", 1);
				// the risk shown at the start counts; a Steady Hand learned meanwhile only makes it better
				double risk = (std::min)(JNum(j, "risk", 0.5), Risk(st, to));
				if (Rng::Chance(risk)) {
					std::string back;
					if (Skills::RankOf(st, "nothing_wasted") > 0)
						for (auto& [i, n] : j.value("paid", json::object()).items())
							if (int k = static_cast<int>(n.get<int>() * Skills::Val("nothing_wasted", "refund", 0.5)); k > 0) {
								State::Add(st.stock, i, 1, k);
								back += std::format("{}{} {}", back.empty() ? "" : ", ", k, cat->ItemName(i));
							}
					notes.push_back(std::format("Refining {} failed. It stays at stage {}.", MatName(mat), to - 1));
					if (!back.empty()) notes.push_back("Saved: " + back);
				} else {
					d["lv"][mat] = to;
					notes.push_back(std::format("Refining worked: {} is now at stage {} of {}.", MatName(mat), to, MaxStage()));
				}
				logger::info("craft: refining {} to stage {}: {} (risk {:.0f} %)", mat, to, Stage(st, mat) >= to ? "done" : "FAILED", 100.0 * risk);
				st.Touch();
			}
			if (due("forge")) {
				auto& d = DocW(st);
				auto  j = d["forge"];
				d.erase("forge");
				give = j.value("form", std::string());
				d["last"][j.value("kind", std::string("pickaxe"))] = give;
				notes.push_back(std::format("Tool Bench: {} done - it is in your inventory.", j.value("name", std::string("Custom tool"))));
				st.Touch();
			}
			bow = st.flags.value("starterTools", false) && !st.flags.value("starterBow", false);
		}
		if (!give.empty()) {
			Nodes::GiveItem(give, 1, true);
			Story::Emit("EV_TOOL_CRAFTED", { { "give", give } });
			Nodes::UpdateOwned();
		}
		if (bow && Garden::PlayerInGarden()) {   // Willa's old hunting bow: once per save, after the first tools
			auto& b = Sub("starterBow");
			if (Nodes::GiveItem(b.value("item", std::string("EE_Bow_Willa")), 1, true)) {
				if (auto f = Config::ParseFormSpec(b.value("ammo", std::string())))
					if (auto o = f->As<RE::TESBoundObject>()) RE::PlayerCharacter::GetSingleton()->AddObjectToContainer(o, nullptr, b.value("count", 30), nullptr);
				notes.push_back(b.value("message", std::string("You received a bow.")));
				std::scoped_lock l(st.lock);
				st.flags["starterBow"] = true;
				st.Touch();
			}
		}
		for (auto& n : notes) Game::Notify(n);
	}

	void Ammo()
	{
		if (auto pc = RE::PlayerCharacter::GetSingleton())
			if (auto a = pc->GetCurrentAmmo()) g_ammo = a;
	}

	std::string LastCustom(const std::string& kind)
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto& d = Doc(st);
		auto  it = d.find("last");
		return it != d.end() && it->is_object() ? it->value(kind, std::string()) : std::string();
	}

	std::string Debug(const std::string& cmd)
	{
		std::vector<std::string> a;
		for (std::size_t p = 0, q; p <= cmd.size(); p = q + 1) {
			q = (std::min)(cmd.find(':', p), cmd.size());
			a.push_back(cmd.substr(p, q - p));
		}
		auto& st = State::Get();
		auto  arg = [&](std::size_t i) { return i < a.size() ? a[i] : std::string(); };
		if (arg(0) == "refine") return Refine(arg(1)).dump();
		if (arg(0) == "forge") return Forge(arg(1), arg(2), arg(3)).dump();
		if (arg(0) == "state") return BuildState().dump();
		if (arg(0) == "own" && !arg(1).empty()) {   // "own:p8" (tests only) - 19.12.: owned tiers take effect at once
			auto t = arg(1);
			t[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(t[0])));
			{ std::scoped_lock l0(st.lock); st.flags["toolsOwned"].push_back(t); st.Touch(); }
			Nodes::UpdateOwned();
			return "ok";
		}
		std::scoped_lock l(st.lock);
		if (arg(0) == "stage") return DocW(st)["lv"][arg(1)] = std::atoi(arg(2).c_str()), "ok";
		if (arg(0) == "risk") {
			if (auto& d = DocW(st); d.contains("job")) d["job"]["risk"] = std::atof(arg(1).c_str());
			return "ok";
		}
		if (arg(0) == "finish") {
			auto& d = DocW(st);
			for (auto k : { "job", "forge" })
				if (d.contains(k)) d[k]["hours"] = 0.0;
			return "ok";
		}
		if (arg(0) == "skill") return st.flags["skills"]["r"][arg(1)] = 1, "ok";
		if (arg(0) == "own" && !arg(1).empty()) {   // "own:p8"
			auto t = arg(1);
			t[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(t[0])));
			st.flags["toolsOwned"].push_back(t);
			return "ok";
		}
		return "unknown";
	}
}
