// Delicious in Skyrim - phase C2b: guardian fights and Nightshade (see bosses.h). Game thread only (ticker task + frame hook).
#include "testmenu.h"
#include "bosses.h"
#include "config.h"
#include "espindex.h"
#include "forestprog.h"
#include "nodes.h"
#include "state.h"
#include "story.h"
#include "ui_story.h"
#include "util.h"

namespace DIS::Bosses
{
	namespace
	{
		using Clock = std::chrono::steady_clock;
		double Now()
		{
			static const auto t0 = Clock::now();
			return std::chrono::duration<double>(Clock::now() - t0).count();
		}

		// ------------------------------------------------------------------------------------------- data
		json              g_glob = json::object();
		std::vector<json> g_defs;
		bool              g_loaded = false;

		void LoadData()
		{
			const std::filesystem::path p = "Data/SKSE/Plugins/Delicious/data/forest_progress.json";
			try {
				std::ifstream f(p, std::ios::binary);
				if (!f) return;
				auto d = json::parse(f, nullptr, true, true);
				g_glob = d.value("bossGlobal", json::object());
				g_defs.clear();
				for (auto& b : d.value("bosses", json::array()))
					if (b.is_object() && b.contains("id")) g_defs.push_back(b);
			} catch (const std::exception& e) {
				logger::error("bosses: {} could not be read: {}", p.string(), e.what());
			}
			logger::info("bosses: {} encounter(s) loaded", g_defs.size());
		}
		const json* DefById(const std::string& id)
		{
			for (auto& d : g_defs)
				if (d.value("id", std::string()) == id) return &d;
			return nullptr;
		}
		const json* DefByZone(const std::string& zone)
		{
			for (auto& d : g_defs)
				if (d.value("zone", std::string()) == zone) return &d;
			return nullptr;
		}
		double JIdx(const json& a, size_t i, double def) { return a.is_array() && i < a.size() && a[i].is_number() ? a[i].get<double>() : def; }
		double RangeRand(const json& a, double lo, double hi)
		{
			double a0 = JIdx(a, 0, lo), a1 = JIdx(a, 1, hi);
			return a0 + Rng::Uniform() * (std::max)(0.0, a1 - a0);
		}
		std::string Msg(const char* k, const char* def) { return g_glob.value("messages", json::object()).value(k, std::string(def)); }
		std::string Fill(std::string t, const std::string& k, const std::string& v)
		{
			for (auto p = t.find("{" + k + "}"); p != std::string::npos; p = t.find("{" + k + "}", p + v.size())) t.replace(p, k.size() + 2, v);
			return t;
		}
		RE::TESForm* FormSpec(const std::string& s)
		{
			if (s.empty()) return nullptr;
			if (auto f = Config::ParseFormSpec(s)) return f;
			return EspIndex::Lookup(s);
		}
		RE::TESBoundObject* Bound(const std::string& key)   // bossGlobal key (rockBurst ...) or a form spec
		{
			auto spec = g_glob.value(key, key);
			auto f = FormSpec(spec);
			return f ? f->As<RE::TESBoundObject>() : nullptr;
		}
		double LevelFactor(const char* key)
		{
			auto  c = g_glob.value(key, json::object());
			auto  pc = RE::PlayerCharacter::GetSingleton();
			double lvl = pc ? pc->GetLevel() : 10.0;
			return std::clamp(JNum(c, "base", 0.7) + JNum(c, "perLevel", 0.03) * lvl, JNum(c, "min", 0.85), JNum(c, "max", 2.4));
		}
		RE::NiPoint3 Ground(RE::NiPoint3 p, float up = 0.0f)
		{
			float h = 0.0f;
			if (auto tes = RE::TES::GetSingleton(); tes && tes->GetLandHeight({ p.x, p.y, p.z + 400.0f }, h)) p.z = h;
			p.z += up;
			return p;
		}
		RE::NiMatrix3 RotZm(float a)
		{
			RE::NiMatrix3 m;
			float c = std::cos(a), s = std::sin(a);
			m.entry[0][0] = c; m.entry[0][1] = s; m.entry[0][2] = 0;
			m.entry[1][0] = -s; m.entry[1][1] = c; m.entry[1][2] = 0;
			m.entry[2][0] = 0; m.entry[2][1] = 0; m.entry[2][2] = 1;
			return m;
		}
		RE::NiMatrix3 RotYm(float a)
		{
			RE::NiMatrix3 m;
			float c = std::cos(a), s = std::sin(a);
			m.entry[0][0] = c; m.entry[0][1] = 0; m.entry[0][2] = s;
			m.entry[1][0] = 0; m.entry[1][1] = 1; m.entry[1][2] = 0;
			m.entry[2][0] = -s; m.entry[2][1] = 0; m.entry[2][2] = c;
			return m;
		}

		// ------------------------------------------------------------------------------------------- fight state
		struct Moth
		{
			RE::ObjectRefHandle h;
			RE::FormID          id{ 0 };
			int                 hits{ 0 };
			float               lastHp{ -1.0f };
			double              t{ 0.0 }, nextGoal{ 0.0 };
			RE::NiPoint3        goal{};
			RE::NiAVObject*     artOn{ nullptr };
			bool                aiOff{ false };
		};
		struct Stone
		{
			RE::ObjectRefHandle h;
			RE::FormID          id{ 0 };
			int                 strikes{ 0 }, need{ 5 };
			bool                summon{ false };
			double              last{ 0.0 };
		};
		struct Timed   // a telegraphed effect that resolves later
		{
			double       t{ 0.0 };
			std::string  kind;      // burst | cast | slowstart
			RE::NiPoint3 at{};
			float        radius{ 0 }, damage{ 0 }, slow{ 0 }, slowSec{ 0 }, push{ 0 };
			std::string  burst;
			RE::SpellItem* spell{ nullptr };
			float        mag{ 0 };
		};
		struct TempRef
		{
			RE::ObjectRefHandle h;
			double              until{ 0.0 };
		};
		struct Fight
		{
			json                       d;
			std::string                id, zone;
			int                        state{ 0 };      // 1 fighting, 2 purified / defeated (epilogue), 3 knocked down (fading)
			bool                       musicOn{ false };   // 15.12.2026: own boss music pushed
			RE::ObjectRefHandle        boss;
			RE::FormID                 bossId{ 0 };
			std::vector<Moth>          moths;
			int                        mothHitsTotal{ 0 };
			float                      maxHp{ 1.0f };
			int                        phase{ 0 };
			double                     start{ 0.0 }, stateT{ 0.0 };
			std::map<std::string, double> next;
			std::vector<RE::ObjectRefHandle> summons;
			std::set<RE::FormID>       summonIds;
			std::vector<Stone>         stones;
			bool                       shield{ false };
			float                      shieldHp{ 0.0f };
			std::vector<Timed>         timed;
			double                     darkUntil{ 0.0 }, darkNext{ 0.0 };
			double                     healUntil{ 0.0 };
			int                        healHits{ 0 };
			double                     pullUntil{ 0.0 };
			float                      pullSpeed{ 0.0f };
			json                       pullAfter;
			float                      lastHp{ -1.0f };
			double                     lastHurtLine{ 0.0 }, leashSince{ -1.0 };
			double                     barT{ 0.0 };
			std::string                lastBar;
			RE::NiPoint3               arena{};
			float                      dmgFactor{ 1.0f };
			bool                       epilogueDone{ false };
		};
		std::optional<Fight>        g_f;
		std::vector<TempRef>        g_temp;
		double                      g_cooldownUntil = 0.0;
		std::set<std::string>       g_approachSaid;
		double                      g_nsNext = 0.0;
		double                      g_playerActAt = -100.0;
		float                       g_slowApplied = 0.0f;
		double                      g_slowUntil = 0.0;
		double                      g_lumiOffAt = -1.0;

		RE::Actor* BossActor() { return g_f ? (g_f->boss.get() ? g_f->boss.get()->As<RE::Actor>() : nullptr) : nullptr; }
		RE::PlayerCharacter* PC() { return RE::PlayerCharacter::GetSingleton(); }

		void TrackPlayerAttack()
		{
			auto pc = PC();
			if (!pc) return;
			bool act = false;
			if (auto as = pc->AsActorState()) act = as->GetAttackState() != RE::ATTACK_STATE_ENUM::kNone;
			for (auto src : { RE::MagicSystem::CastingSource::kLeftHand, RE::MagicSystem::CastingSource::kRightHand, RE::MagicSystem::CastingSource::kOther })
				if (auto mc = pc->GetMagicCaster(src); mc && mc->state.underlying() >= static_cast<std::uint32_t>(RE::MagicCaster::State::kUnk04) &&
				                                           mc->state.underlying() <= static_cast<std::uint32_t>(RE::MagicCaster::State::kCasting))
					act = true;
			if (act) g_playerActAt = Now();
		}
		bool PlayerAttackedRecently() { return Now() - g_playerActAt <= 3.0; }

		// ------------------------------------------------------------------------------------------- helpers
		RE::TESObjectREFR* Place(RE::TESBoundObject* base, const RE::NiPoint3& at, bool persist = false)
		{
			auto pc = PC();
			if (!base || !pc) return nullptr;
			auto r = pc->PlaceObjectAtMe(base, persist);
			if (!r) return nullptr;
			r->SetPosition(at);
			return r.get();
		}
		void Burst(const std::string& key, const RE::NiPoint3& at)
		{
			if (auto b = Bound(key)) Place(b, at);
		}
		void Haze(const RE::NiPoint3& at, double seconds)
		{
			auto h = Bound("haze");
			if (auto r = Place(h, Ground(at)))
				g_temp.push_back({ r->CreateRefHandle(), Now() + seconds });
		}
		void TempTick()
		{
			for (auto it = g_temp.begin(); it != g_temp.end();) {
				if (Now() >= it->until) {
					if (auto r = it->h.get()) {
						r->Disable();
						r->SetDelete(true);
					}
					it = g_temp.erase(it);
				} else
					++it;
			}
		}
		void Remove(RE::TESObjectREFR* r)
		{
			if (!r) return;
			r->Disable();
			if (!r->As<RE::Actor>()) {
				r->SetDelete(true);
				return;
			}
			// 10.12. test crash: deleting a just-spawned actor in the same frame (summoned fairy, then the purification) left its
			// movement controller on a job thread with a dead reference -> disable now, delete 3 s later
			RE::ObjectRefHandle h = r->CreateRefHandle();
			std::thread([h]() {
				std::this_thread::sleep_for(std::chrono::milliseconds(3000));
				SafeTask("boss remove", [h]() {
					if (auto x = h.get()) x->SetDelete(true);
				});
			}).detach();
		}
		void DamagePlayer(float dmg)
		{
			auto pc = PC();
			if (!pc || dmg <= 0.0f) return;
			// 10.12. test: a special move took the player below 0 -> bleedout, and another installed death mod moved him to its own
			// cell. Our damage never goes below 1 health; the knocked-down check (playerDownPct) then takes over.
			auto  avo = pc->AsActorValueOwner();
			float cur = avo->GetActorValue(RE::ActorValue::kHealth);
			dmg = (std::min)(dmg, (std::max)(0.0f, cur - 1.0f));
			if (dmg > 0.0f) avo->RestoreActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, -dmg);
		}
		void Stagger(float mag)
		{
			auto pc = PC();
			if (!pc || mag <= 0.0f) return;
			pc->SetGraphVariableFloat("staggerMagnitude", mag);
			pc->NotifyAnimationGraph("staggerStart");
		}
		void SlowPlayer(float slow, double seconds)
		{
			auto pc = PC();
			if (!pc || slow <= 0.0f) return;
			auto avo = pc->AsActorValueOwner();
			if (g_slowApplied <= 0.0f) {
				g_slowApplied = 100.0f * slow;
				avo->ModActorValue(RE::ActorValue::kSpeedMult, -g_slowApplied);
				avo->ModActorValue(RE::ActorValue::kCarryWeight, 0.01f);   // speed changes apply on the next movement update
				avo->ModActorValue(RE::ActorValue::kCarryWeight, -0.01f);
			}
			g_slowUntil = (std::max)(g_slowUntil, Now() + seconds);
		}
		void SlowTick(bool force = false)
		{
			if (g_slowApplied <= 0.0f || (!force && Now() < g_slowUntil)) return;
			if (auto pc = PC()) {
				auto avo = pc->AsActorValueOwner();
				avo->ModActorValue(RE::ActorValue::kSpeedMult, g_slowApplied);
				avo->ModActorValue(RE::ActorValue::kCarryWeight, 0.01f);
				avo->ModActorValue(RE::ActorValue::kCarryWeight, -0.01f);
			}
			g_slowApplied = 0.0f;
		}
		void SetPlayerEssential(bool on)
		{
			auto pc = PC();
			if (!pc) return;
			auto& f = pc->GetActorRuntimeData().boolFlags;
			if (on) f.set(RE::Actor::BOOL_FLAGS::kEssential);
			else f.reset(RE::Actor::BOOL_FLAGS::kEssential);
		}
		// 10.12. user: the guardian's / witch's lines are bound to her actor (dropped if she is gone or far when the line would start);
		// bound = false only for the deliberate last words at the moment of a knock-down (played at the fixed spot)
		RE::TESObjectREFR* SpeakerActor()
		{
			if (!g_f) return nullptr;
			if (auto b = g_f->boss.get()) return b.get();
			for (auto& m : g_f->moths)
				if (auto r = m.h.get(); r && !r->IsDisabled()) return r.get();
			return nullptr;
		}
		void SayOne(const std::string& id, bool quest, const RE::NiPoint3* at, bool bound = true)
		{
			if (id.empty()) return;
			auto spk = Story::SpeakerOf(id);
			bool own = spk != "Lumi" && spk != "Thornvale";
			if (!quest && own && Story::SpeakerBusy(spk)) return;   // move barks never queue up behind other lines (no lagging lines)
			Story::SayLine(id, quest, at, own && bound ? SpeakerActor() : nullptr);
		}
		void Say(const json& lines, bool quest, const RE::NiPoint3* at, bool bound = true)
		{
			if (!lines.is_array()) return;
			for (auto& l : lines)
				if (l.is_string()) SayOne(l.get<std::string>(), quest, at, bound);
		}
		std::string BossSpeaker()
		{
			if (!g_f) return {};
			for (auto k : { "intro", "purified", "downed", "hurt" }) {
				auto l = g_f->d.value("lines", json::object()).value(k, json::array());
				if (!l.empty() && l[0].is_string()) return Story::SpeakerOf(l[0].get<std::string>());
			}
			return {};
		}
		void LumiSay(const json& lines)
		{
			if (Story::LumiWithPlayer(2600.0f)) Say(lines, true, nullptr);
		}
		json LinesOf(const char* k) { return g_f ? g_f->d.value("lines", json::object()).value(k, json::array()) : json::array(); }

		float BossHp()
		{
			if (!g_f) return 0.0f;
			if (!g_f->moths.empty() || g_f->d.contains("swarm")) {
				int total = (std::max)(1, g_f->mothHitsTotal), left = 0;
				int need = g_f->d.value("swarm", json::object()).value("hitsToFree", 3);
				for (auto& m : g_f->moths) left += (std::max)(0, need - m.hits);
				return static_cast<float>(left) / total;
			}
			auto a = BossActor();
			if (!a) return 0.0f;
			return std::clamp(a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth) / (std::max)(1.0f, g_f->maxHp), 0.0f, 1.0f);
		}
		const json& PhaseDef()
		{
			static const json e = json::object();
			if (!g_f) return e;
			auto& ph = g_f->d["phases"];
			return ph.is_array() && g_f->phase < static_cast<int>(ph.size()) ? ph[g_f->phase] : e;
		}
		double Rate() { return JNum(PhaseDef(), "rate", 1.0); }

		void PushBar(bool force = false)
		{
			if (!g_f) {
				StoryUI::Boss({ { "visible", false } });
				return;
			}
			if (!force && Now() - g_f->barT < 0.12) return;
			g_f->barT = Now();
			json m{ { "visible", g_f->state == 1 }, { "name", g_f->d.value("name", g_f->id) }, { "pct", std::round(BossHp() * 1000.0) / 10.0 },
				{ "phase", g_f->phase + 1 }, { "phases", static_cast<int>(g_f->d.value("phases", json::array()).size()) }, { "shield", g_f->shield } };
			if (!g_f->moths.empty()) m["note"] = std::format("Moths left: {}", g_f->moths.size());
			else if (Now() < g_f->healUntil) m["note"] = "Healing in her thorns - strike her!";
			auto s = m.dump();
			if (s == g_f->lastBar && !force) return;
			g_f->lastBar = s;
			StoryUI::Boss(m);
		}

		// ------------------------------------------------------------------------------------------- spawning
		void ApplyCorruptLook(RE::Actor* a)
		{
			if (!a) return;
			if (auto sh = FormSpec(g_glob.value("shader", std::string())); sh && sh->As<RE::TESEffectShader>()) a->ApplyEffectShader(sh->As<RE::TESEffectShader>(), -1.0f);
			for (auto& e : g_glob.value("aura", json::array()))
				if (auto f = e.is_string() ? FormSpec(e.get<std::string>()) : nullptr; f && f->As<RE::BGSArtObject>()) a->ApplyArtObject(f->As<RE::BGSArtObject>(), -1.0f);
		}
		void Schedule(const std::string& mv, bool first)
		{
			auto m = g_f->d.value("moves", json::object()).value(mv, json::object());
			double t = first && m.contains("first") ? JNum(m, "first", 3.0) : RangeRand(m.value("every", json::array({ 8, 12 })), 8, 12) / (std::max)(0.2, Rate());
			g_f->next[mv] = Now() + t;
		}
		void Execute(const std::string& mv);
		void EnterPhase(int idx, bool silent = false)
		{
			g_f->phase = idx;
			auto& ph = PhaseDef();
			auto  b = BossActor();
			RE::NiPoint3 at = b ? b->GetPosition() : g_f->arena;
			if (!silent) {
				// the phase line comes now, not behind older ones (intro / hurt / move lines of this speaker are dropped)
				Story::DropSpeaker(BossSpeaker(), "new phase");
				SayOne(ph.value("line", std::string()), true, &at);
				if (auto l = ph.value("lumi", std::string()); !l.empty() && Story::LumiWithPlayer(3000.0f)) SayOne(l, true, nullptr);
			}
			SayOne(ph.value("lineEnter", std::string()), true, &at);
			if (b) {
				auto avo = b->AsActorValueOwner();
				double base = JNum(g_f->d, "damageMult", 1.0) * g_f->dmgFactor * JNum(ph, "damage", 1.0);
				avo->SetActorValue(RE::ActorValue::kAttackDamageMult, static_cast<float>(base));
				if (ph.contains("speed")) avo->SetActorValue(RE::ActorValue::kSpeedMult, static_cast<float>(100.0 * JNum(ph, "speed", 1.0)));
			}
			g_f->next.clear();
			for (auto& m : ph.value("moves", json::array()))
				if (m.is_string()) Schedule(m.get<std::string>(), true);
			for (auto& m : ph.value("enter", json::array()))
				if (m.is_string()) Execute(m.get<std::string>());
			logger::info("bosses: {} phase {}", g_f->id, idx + 1);
			PushBar(true);
		}

		void SpawnMoths(const RE::NiPoint3& c)
		{
			auto sw = g_f->d.value("swarm", json::object());
			auto f = EspIndex::Lookup(g_f->d.value("form", std::string()));
			auto npc = f ? f->As<RE::TESNPC>() : nullptr;
			if (!npc) return;
			int n = sw.value("count", 5);
			for (int k = 0; k < n; ++k) {
				float ang = 6.2831853f * k / n;
				auto  r = Place(npc, Ground({ c.x + std::cos(ang) * 260.0f, c.y + std::sin(ang) * 260.0f, c.z }, 140.0f));
				auto  a = r ? r->As<RE::Actor>() : nullptr;
				if (!a) continue;
				Moth m;
				m.h = a->CreateRefHandle();
				m.id = a->GetFormID();
				m.t = Rng::Uniform() * 3.0;
				g_f->moths.push_back(m);
			}
			g_f->mothHitsTotal = static_cast<int>(g_f->moths.size()) * sw.value("hitsToFree", 3);
		}

		// ---- 11.12.2026 (user): game time stands still while a guardian / Nightshade fight runs (dawn can never hit mid-fight).
		// TimeScale (Skyrim.esm 0x3A) -> bossGlobal.freezeTimeScale (0); the old value is kept in the co-save (forest.bossTimeScale)
		// and restored at the end of the fight (purified after the epilogue, knocked down, aborted, left, error) and on every load.
		RE::TESGlobal* TimeScaleG() { return RE::TESForm::LookupByID<RE::TESGlobal>(0x0000003A); }
		void FreezeTime()
		{
			auto g = TimeScaleG();
			if (!g || !g_glob.value("freezeTime", true)) return;
			float frozen = static_cast<float>(JNum(g_glob, "freezeTimeScale", 0.0));
			auto& st = State::Get();
			{
				std::scoped_lock l(st.lock);
				auto& f = st.flags["forest"];
				if (!f.is_object()) f = json::object();
				if (!f.contains("bossTimeScale")) f["bossTimeScale"] = g->value > frozen ? g->value : 20.0f;
				st.Touch();
			}
			logger::info("bosses: time stands still (TimeScale {:.2f} -> {:.2f})", g->value, frozen);
			g->value = frozen;
		}
		void ThawTime(const char* why)
		{
			auto g = TimeScaleG();
			if (!g) return;
			float  frozen = static_cast<float>(JNum(g_glob, "freezeTimeScale", 0.0));
			double back = -1.0;
			auto&  st = State::Get();
			{
				std::scoped_lock l(st.lock);
				auto it = st.flags.find("forest");
				if (it != st.flags.end() && it->is_object() && it->contains("bossTimeScale")) {
					auto& v = (*it)["bossTimeScale"];
					back = v.is_number() ? v.get<double>() : 20.0;
					it->erase("bossTimeScale");
					st.Touch();
				}
			}
			if (back > 0.0) {
				g->value = static_cast<float>(back);
				logger::info("bosses: time runs again (TimeScale {:.2f}, {})", back, why);
			} else if (g->value <= frozen + 0.0001f) {   // never stuck: no stored value but still frozen
				g->value = 20.0f;
				logger::warn("bosses: TimeScale was {:.3f} without a running fight - reset to 20 ({})", frozen, why);
			}
		}

		// 11.12.2026 (user): no fight in the night forest starts from 04:00 until dawn - a short Lumi line / toast instead
		std::set<std::string> g_lateSaid;
		bool TooLate(const json& d)
		{
			if (!d.value("night", false)) return false;
			double h = Game::GameHourOfDay();
			return h >= JNum(g_glob, "nightLastStartHour", 4.0) && h < JNum(g_glob, "nightEndHour", 5.0);
		}
		void RefuseLate(const json& d)
		{
			auto id = d.value("id", std::string());
			if (g_lateSaid.contains(id)) return;
			g_lateSaid.insert(id);
			Game::Notify(Msg("tooLate", "Not now - the night is almost over."));
			if (auto ln = g_glob.value("tooLateLumi", std::string("LU_wald_dawn_01")); !ln.empty() && Game::GameHourOfDay() < JNum(g_glob, "tooLateLumiBefore", 4.5) && Story::LumiWithPlayer(2600.0f))
				SayOne(ln, false, nullptr);   // from 4:30 the dawn warning already says it
			logger::info("bosses: {} not started - too close to dawn ({:.2f})", id, Game::GameHourOfDay());
		}

		void BossMusic(bool on);
		bool Start(const json& d, bool forced)
		{
			auto pc = PC();
			if (!pc) return false;
			if (TooLate(d)) {
				RefuseLate(d);
				return false;
			}
			Fight f;
			f.d = d;
			f.id = d.value("id", std::string());
			f.zone = d.value("zone", std::string());
			f.state = 1;
			f.start = Now();
			auto ar = d.value("arena", json::array());
			f.arena = Ground({ static_cast<float>(JIdx(ar, 0, pc->GetPositionX())), static_cast<float>(JIdx(ar, 1, pc->GetPositionY())), pc->GetPositionZ() });
			f.dmgFactor = static_cast<float>(LevelFactor("damageLevel"));
			g_f = std::move(f);
			if (d.contains("swarm")) {
				SpawnMoths(g_f->arena);
				if (g_f->moths.empty()) {
					g_f.reset();
					return false;
				}
			} else {
				auto fm = EspIndex::Lookup(d.value("form", std::string()));
				auto npc = fm ? fm->As<RE::TESNPC>() : nullptr;
				auto r = npc ? Place(npc, Ground(g_f->arena, 5.0f)) : nullptr;
				auto a = r ? r->As<RE::Actor>() : nullptr;
				if (!a) {
					logger::warn("bosses: {} - form {} could not be placed", g_f->id, d.value("form", std::string()));
					g_f.reset();
					return false;
				}
				g_f->boss = a->CreateRefHandle();
				g_f->bossId = a->GetFormID();
				auto dv = pc->GetPosition() - a->GetPosition();
				a->SetAngle({ 0.0f, 0.0f, std::atan2(dv.x, dv.y) });
				g_f->maxHp = static_cast<float>(JNum(d, "health", 500.0) * LevelFactor("healthLevel"));
				auto avo = a->AsActorValueOwner();
				avo->SetBaseActorValue(RE::ActorValue::kHealth, g_f->maxHp);
				avo->RestoreActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, 100000.0f);
				avo->SetActorValue(RE::ActorValue::kAggression, 2.0f);
				avo->SetActorValue(RE::ActorValue::kConfidence, 4.0f);
				ApplyCorruptLook(a);
				g_f->lastHp = g_f->maxHp;
			}
			SetPlayerEssential(true);
			FreezeTime();
			if (d.value("lumi", false)) Story::SetBossLumi(true);
			RE::NiPoint3 at = g_f->arena;
			Say(LinesOf("intro"), true, &at);
			LumiSay(LinesOf("introLumi"));
			EnterPhase(0, true);
			PushBar(true);
			BossMusic(true);
			Story::Emit("EV_BOSS_START", { { "boss", g_f->id }, { "zone", g_f->zone }, { "forced", forced } });
			logger::info("bosses: {} started at {:.0f},{:.0f} (health {:.0f}, damage x{:.2f}{})", g_f->id, g_f->arena.x, g_f->arena.y, g_f->maxHp, g_f->dmgFactor,
				forced ? ", forced" : "");
			return true;
		}

		// ------------------------------------------------------------------------------------------- ending
		void ClearSpawns(bool bursts)
		{
			if (!g_f) return;
			for (auto& h : g_f->summons)
				if (auto r = h.get(); r && !r->IsDisabled()) {
					if (bursts) Burst("darkBurst", r->GetPosition());
					Remove(r.get());
				}
			g_f->summons.clear();
			g_f->summonIds.clear();
			for (auto& s : g_f->stones)
				if (auto r = s.h.get(); r && !r->IsDisabled()) {
					if (bursts) Burst("darkBurst", r->GetPosition());
					Remove(r.get());
				}
			g_f->stones.clear();
			g_f->shield = false;
			for (auto& m : g_f->moths)
				if (auto r = m.h.get()) {
					if (bursts) ForestProg::SpawnFreedLightAt(r->GetPosition());
					Remove(r.get());
				}
			g_f->moths.clear();
		}
		void StopDarkness()
		{
			if (auto f = FormSpec(g_glob.value("darkImod", std::string())); f && f->As<RE::TESImageSpaceModifier>())
				RE::ImageSpaceModifierInstanceForm::Stop(f->As<RE::TESImageSpaceModifier>());
			if (g_f) g_f->darkUntil = 0.0;
		}
		// 15.12.2026 (user): own boss music ("music": MUSC editor id in the boss data; Nightshade = the user's harder forest song).
		// MusicType.Add / Remove via Papyrus (pushes on top of the forest music, the forest music comes back afterwards).
		void BossMusic(bool on)
		{
			if (!g_f) return;
			auto id = g_f->d.value("music", std::string());
			if (id.empty() || g_f->musicOn == on) return;
			auto f = EspIndex::Lookup(id);
			auto m = f ? f->As<RE::BGSMusicType>() : nullptr;
			auto vm = RE::SkyrimVM::GetSingleton();
			if (!m || !vm || !vm->impl) { logger::warn("bosses: music {} not found", id); return; }
			auto policy = vm->impl->GetObjectHandlePolicy();
			auto h = policy ? policy->GetHandleForObject(RE::BGSMusicType::FORMTYPE, m) : 0;
			if (!policy || h == policy->EmptyHandle()) return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
			auto args = RE::MakeFunctionArguments();
			vm->impl->DispatchMethodCall(h, "MusicType"sv, on ? "Add"sv : "Remove"sv, args, cb);
			g_f->musicOn = on;
			logger::info("bosses: music {} {}", id, on ? "on" : "off");
		}
		void EndFight(const char* why, bool removeBoss)
		{
			if (!g_f) return;
			BossMusic(false);
			ClearSpawns(false);
			StopDarkness();
			if (removeBoss && g_f->state != 3) Story::DropSpeaker(BossSpeaker(), "speaker removed");   // nobody talks after leaving
			if (removeBoss)
				if (auto b = BossActor()) Remove(b);
			SetPlayerEssential(false);
			SlowTick(true);
			ThawTime(why);
			if (g_f->d.value("lumi", false)) g_lumiOffAt = Now() + 20.0;
			logger::info("bosses: {} ended ({})", g_f->id, why);
			g_f.reset();
			PushBar(true);
		}

		void Purify()
		{
			auto& d = g_f->d;
			g_f->state = 2;
			g_f->stateT = Now();
			bool witch = d.value("witch", false);
			auto b = BossActor();
			RE::NiPoint3 at = b ? b->GetPosition() : g_f->arena;
			if (!g_f->moths.empty())
				if (auto r = g_f->moths.front().h.get()) at = r->GetPosition();
			ClearSpawns(true);
			StopDarkness();
			SlowTick(true);
			SetPlayerEssential(false);
			PushBar(true);
			if (b) {
				b->StopCombat();
				auto avo = b->AsActorValueOwner();
				avo->SetActorValue(RE::ActorValue::kAggression, 0.0f);
				avo->RestoreActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, 100000.0f);
				if (auto fac = EspIndex::Lookup("DIS_SpiritFaction"); fac && fac->As<RE::TESFaction>()) b->RemoveFromFaction(fac->As<RE::TESFaction>());
				if (auto pl = RE::ProcessLists::GetSingleton()) {
					pl->StopCombatAndAlarmOnActor(b, false);
					if (!witch) pl->StopAllMagicEffects(*b);   // the darkness leaves the guardian (violet ghost shader + aura off)
				}
				if (witch) b->EnableAI(false);                 // she sinks to her knees in her last words; then she crumbles
				Burst("darkBurst", b->GetPosition());
			}
			if (!witch) ForestProg::SpawnFreedLightAt({ at.x, at.y, at.z + 120.0f });
			// older lines of the speaker go; the relieved / dying lines start right now and she stays until they are said
			Story::DropSpeaker(BossSpeaker(), witch ? "defeated" : "purified");
			Say(LinesOf("purified"), true, &at);
			if (witch) {
				ForestProg::DefeatWitch();
				Game::Notify(Msg("witch", "Nightshade is defeated. The stolen light returns to the forest."));
			} else {
				ForestProg::SetGuardian(g_f->zone, true);
				Game::Notify(Fill(Msg("purified", "{name} is purified."), "name", d.value("name", g_f->id)));
			}
			LumiSay(LinesOf("lumiAfter"));
			{  // 19.12. (user): Lumi waits after the guardian's / witch's last words - lumiAfterPause seconds (witch longer)
				auto la = LinesOf("lumiAfter");
				if (la.is_array() && !la.empty() && la[0].is_string())
					Story::PauseBefore(la[0].get<std::string>(), JNum(d, "lumiAfterPause", witch ? 6.0 : 2.5));
			}
			{  // story fix 10.12.2026: Lumi's remark is never lost - said now when she is near, otherwise at her lantern window
				std::vector<std::string> later;
				for (auto& l : LinesOf("lumiLater"))
					if (l.is_string()) later.push_back(l.get<std::string>());
				if (!later.empty()) {
					if (Story::LumiWithPlayer(2600.0f)) for (auto& l : later) SayOne(l, true, nullptr);
					else Story::QueueLumi(later);
				}
			}
			std::vector<std::string> tv;
			for (auto& l : LinesOf("tvAfter"))
				if (l.is_string()) tv.push_back(l.get<std::string>());
			if (!tv.empty()) Story::QueueThornvale(tv);
			Story::Emit(witch ? "EV_BOSS_DEFEATED" : "EV_GUARDIAN_PURIFIED", { { "boss", g_f->id }, { "zone", g_f->zone } });
			logger::info("bosses: {} {}", g_f->id, witch ? "defeated" : "purified");
		}

		// knocked down: fade, wake at the retreat point with health, the fight resets (no loss)
		RE::TESImageSpaceModifier* Imod(const char* key)
		{
			auto f = FormSpec(g_glob.value(key, std::string()));
			return f ? f->As<RE::TESImageSpaceModifier>() : nullptr;
		}
		void Downed()
		{
			g_f->state = 3;
			g_f->stateT = Now();
			StopDarkness();
			if (auto f = Imod("fadeImod")) RE::ImageSpaceModifierInstanceForm::Trigger(f, 1.0f, nullptr);
			PushBar(true);
			RE::NiPoint3 at = BossActor() ? BossActor()->GetPosition() : g_f->arena;
			Story::DropSpeaker(BossSpeaker(), "player knocked down");
			Say(LinesOf("downed"), true, &at, false);   // the deliberate last words at the knock-down (played at that spot)
			logger::info("bosses: player knocked down by {}", g_f->id);
		}
		void DownedTick()
		{
			auto pc = PC();
			if (!pc || Now() - g_f->stateT < 1.3) return;
			if (auto h = Imod("holdImod")) RE::ImageSpaceModifierInstanceForm::Trigger(h, 1.0f, nullptr);
			auto& d = g_f->d;
			if (auto rr = d.value("retreatRef", std::string()); !rr.empty()) {
				if (auto f = EspIndex::Lookup(rr); f && f->As<RE::TESObjectREFR>()) pc->MoveTo(f->As<RE::TESObjectREFR>());
			} else {
				auto r = d.value("retreat", json::array());
				pc->SetPosition(Ground({ static_cast<float>(JIdx(r, 0, g_f->arena.x)), static_cast<float>(JIdx(r, 1, g_f->arena.y - 1500.0)), pc->GetPositionZ() }, 30.0f), true);
			}
			auto avo = pc->AsActorValueOwner();
			float mx = avo->GetPermanentActorValue(RE::ActorValue::kHealth);
			float cur = avo->GetActorValue(RE::ActorValue::kHealth);
			avo->RestoreActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, (std::max)(0.0f, mx * static_cast<float>(JNum(g_glob, "downRestore", 0.6)) - cur));
			if (pc->AsActorState()->IsBleedingOut()) pc->NotifyAnimationGraph("BleedoutStop");
			pc->StopCombat();
			LumiSay(LinesOf("downedLumi"));
			std::vector<std::string> tv;
			for (auto& l : LinesOf("downedTv"))
				if (l.is_string()) tv.push_back(l.get<std::string>());
			if (!tv.empty()) Story::QueueThornvale(tv);
			Game::Notify(Msg("downed", "You were knocked down - you wake at a safe place."));
			Story::Emit("EV_PLAYER_DOWNED", { { "boss", g_f->id } });
			g_cooldownUntil = Now() + JNum(g_glob, "reTriggerSec", 25.0);
			EndFight("knocked down", true);
			std::thread([]() {
				std::this_thread::sleep_for(std::chrono::milliseconds(2200));
				SafeTask("boss fade back", []() {
					auto fade = FormSpec(g_glob.value("fadeImod", std::string()));
					auto hold = FormSpec(g_glob.value("holdImod", std::string()));
					auto back = FormSpec(g_glob.value("backImod", std::string()));
					if (fade && fade->As<RE::TESImageSpaceModifier>()) RE::ImageSpaceModifierInstanceForm::Stop(fade->As<RE::TESImageSpaceModifier>());
					if (hold && hold->As<RE::TESImageSpaceModifier>()) RE::ImageSpaceModifierInstanceForm::Stop(hold->As<RE::TESImageSpaceModifier>());
					if (back && back->As<RE::TESImageSpaceModifier>()) RE::ImageSpaceModifierInstanceForm::Trigger(back->As<RE::TESImageSpaceModifier>(), 1.0f, nullptr);
				});
			}).detach();
		}

		// ------------------------------------------------------------------------------------------- moves
		RE::Actor* Caster()
		{
			if (!g_f->moths.empty()) {
				auto& m = g_f->moths[Rng::Range(0, static_cast<int>(g_f->moths.size()) - 1)];
				return m.h.get() ? m.h.get()->As<RE::Actor>() : nullptr;
			}
			return BossActor();
		}
		void CastAt(RE::SpellItem* sp, float mag)
		{
			auto c = Caster();
			auto pc = PC();
			if (!c || !pc || !sp) return;
			bool unused = false;
			if (!c->HasLineOfSight(pc, unused)) return;
			if (auto mc = c->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant)) mc->CastSpellImmediate(sp, false, pc, 1.0f, false, mag, c);
		}
		float Dmg(const json& m) { return static_cast<float>(JNum(m, "damage", 20.0) * g_f->dmgFactor * JNum(PhaseDef(), "damage", 1.0)); }
		void Roots(const json& m, const RE::NiPoint3& target)
		{
			double w = JNum(m, "windup", 1.3);
			Haze(target, w + 0.8);
			Timed t;
			t.t = Now() + w;
			t.kind = "burst";
			t.at = Ground(target);
			t.radius = static_cast<float>(JNum(m, "radius", 230.0));
			t.damage = Dmg(m);
			t.slow = static_cast<float>(JNum(m, "slow", 0.0));
			t.slowSec = static_cast<float>(JNum(m, "slowSec", 3.0));
			t.burst = m.value("burst", std::string("darkBurst"));
			g_f->timed.push_back(t);
		}
		void Execute(const std::string& mv)
		{
			if (!g_f || g_f->state != 1) return;
			auto m = g_f->d.value("moves", json::object()).value(mv, json::object());
			auto type = m.value("type", std::string());
			auto pc = PC();
			auto b = BossActor();
			if (!pc) return;
			RE::NiPoint3 bpos = b ? b->GetPosition() : g_f->arena;
			if (type == "cast") {
				auto f = FormSpec(m.value("spell", std::string()));
				auto sp = f ? f->As<RE::SpellItem>() : nullptr;
				if (!sp || pc->GetPosition().GetDistance(Caster() ? Caster()->GetPosition() : bpos) > JNum(m, "range", 2400.0)) return;
				float mag = static_cast<float>(JNum(m, "magnitude", 12.0) * g_f->dmgFactor * JNum(PhaseDef(), "damage", 1.0));
				int   n = m.value("count", 1);
				for (int k = 0; k < n; ++k) {
					Timed t;
					t.t = Now() + k * JNum(m, "gap", 0.5);
					t.kind = "cast";
					t.spell = sp;
					t.mag = mag;
					g_f->timed.push_back(t);
				}
			} else if (type == "darkness") {
				g_f->darkUntil = Now() + JNum(m, "seconds", 7.0);
				g_f->darkNext = 0.0;
				if (auto l = m.value("line", std::string()); !l.empty()) {
					auto at = Caster() ? Caster()->GetPosition() : bpos;
					SayOne(l, false, &at);
				}
			} else if (type == "slam") {
				double w = JNum(m, "windup", 1.4);
				Haze(bpos, w + 0.6);
				Timed t;
				t.t = Now() + w;
				t.kind = "burst";
				t.at = bpos;
				t.radius = static_cast<float>(JNum(m, "radius", 380.0));
				t.damage = Dmg(m);
				t.push = static_cast<float>(JNum(m, "push", 1.0));
				t.burst = m.value("burst", std::string("rockBurstBig"));
				g_f->timed.push_back(t);
			} else if (type == "rolling") {
				auto  dv = pc->GetPosition() - bpos;
				float len = (std::max)(1.0f, std::hypot(dv.x, dv.y));
				RE::NiPoint3 dir{ dv.x / len, dv.y / len, 0.0f };
				int n = m.value("count", 6);
				for (int k = 0; k < n; ++k) {
					float s = static_cast<float>(JNum(m, "spacing", 170.0)) * (k + 1);
					auto  p = Ground({ bpos.x + dir.x * s, bpos.y + dir.y * s, bpos.z });
					Timed t;
					t.t = Now() + 0.6 + k * JNum(m, "interval", 0.22);
					t.kind = "burst";
					t.at = p;
					t.radius = static_cast<float>(JNum(m, "radius", 150.0));
					t.damage = Dmg(m);
					t.push = 0.4f;
					t.burst = m.value("burst", std::string("rockBurst"));
					g_f->timed.push_back(t);
					if (k % 2 == 0) Haze(p, 1.2 + k * 0.22);
				}
			} else if (type == "roots") {
				Roots(m, pc->GetPosition());
				for (int k = 0; k < m.value("extra", 0); ++k) {
					float ang = static_cast<float>(Rng::Uniform() * 6.2831853), r = 240.0f + static_cast<float>(Rng::Uniform()) * 200.0f;
					auto  p = pc->GetPosition();
					Roots(m, { p.x + std::cos(ang) * r, p.y + std::sin(ang) * r, p.z });
				}
			} else if (type == "blink") {
				if (!b) return;
				auto  rr = m.value("radius", json::array({ 500, 800 }));
				float ang = static_cast<float>(Rng::Uniform() * 6.2831853), r = static_cast<float>(RangeRand(rr, 500, 800));
				auto  p = pc->GetPosition();
				auto  to = Ground({ p.x + std::cos(ang) * r, p.y + std::sin(ang) * r, p.z }, 5.0f);
				if (std::abs(to.z - p.z) > 450.0f) return;   // not onto a cliff / into a gorge
				Burst("darkBurst", bpos);
				b->SetPosition(to, true);
				Burst("darkBurst", to);
				auto dv = p - to;
				b->SetAngle({ 0.0f, 0.0f, std::atan2(dv.x, dv.y) });
				if (Rng::Chance(JNum(m, "lineChance", 0.0))) SayOne(m.value("line", std::string()), false, &to);
				if (Rng::Chance(JNum(m, "lumiChance", 0.0)) && Story::LumiWithPlayer(2600.0f)) SayOne(m.value("lumi", std::string()), false, nullptr);
			} else if (type == "summon") {
				std::erase_if(g_f->summons, [](const RE::ObjectRefHandle& h) { auto r = h.get(); auto a = r ? r->As<RE::Actor>() : nullptr; return !a || a->IsDead() || a->IsDisabled(); });
				int alive = static_cast<int>(g_f->summons.size()), mx = m.value("max", 3), n = (std::min)(m.value("count", 2), mx - alive);
				auto forms = m.value("forms", json::array());
				for (int k = 0; k < n && !forms.empty(); ++k) {
					auto f = EspIndex::Lookup(forms[Rng::Range(0, static_cast<int>(forms.size()) - 1)].get<std::string>());
					auto npc = f ? f->As<RE::TESNPC>() : nullptr;
					float ang = static_cast<float>(Rng::Uniform() * 6.2831853), r = static_cast<float>(JNum(m, "radius", 380.0));
					auto  p = Ground({ bpos.x + std::cos(ang) * r, bpos.y + std::sin(ang) * r, bpos.z }, npc && std::string(f->GetFormEditorID() ? f->GetFormEditorID() : "").find("Fairy") != std::string::npos ? 150.0f : 5.0f);
					if (auto a = npc ? Place(npc, p) : nullptr) {
						Burst("darkBurst", p);
						g_f->summons.push_back(a->CreateRefHandle());
						g_f->summonIds.insert(a->GetFormID());
					}
				}
			} else if (type == "heal") {
				g_f->healUntil = Now() + JNum(m, "seconds", 6.0);
				g_f->healHits = 0;
				Haze(bpos, JNum(m, "seconds", 6.0));
				SayOne(m.value("line", std::string()), false, &bpos);
				if (auto l = m.value("lumi", std::string()); !l.empty() && Story::LumiWithPlayer(3000.0f)) SayOne(l, true, nullptr);   // 20.12. (user: the boss must not explain itself) - Lumi gives the hint
			} else if (type == "pull") {
				g_f->pullUntil = Now() + JNum(m, "seconds", 0.8);
				g_f->pullSpeed = static_cast<float>(JNum(m, "distance", 450.0) / (std::max)(0.2, JNum(m, "seconds", 0.8)));
				g_f->pullAfter = m.value("slamAfter", json::object());
				g_f->pullAfter["slow"] = JNum(m, "slow", 0.0);
				g_f->pullAfter["slowSec"] = JNum(m, "slowSec", 3.0);
				Haze(pc->GetPosition(), 1.6);
				if (Rng::Chance(JNum(m, "lineChance", 1.0))) SayOne(m.value("line", std::string()), false, &bpos);
			} else if (type == "monoliths" || type == "shield") {
				bool summon = type == "monoliths";
				auto f = EspIndex::Lookup(m.value("form", std::string("EE_Darkstone01")));
				auto base = f ? f->As<RE::TESBoundObject>() : nullptr;
				int  n = m.value("count", 2);
				RE::NiPoint3 c = summon ? g_f->arena : bpos;
				float a0 = static_cast<float>(Rng::Uniform() * 6.2831853);
				for (int k = 0; k < n && base; ++k) {
					float ang = a0 + 6.2831853f * k / n, r = static_cast<float>(JNum(m, "radius", 600.0));
					auto  p = Ground({ c.x + std::cos(ang) * r, c.y + std::sin(ang) * r, c.z });
					if (auto s = Place(base, p, true)) {
						Burst("darkBurst", p);
						Stone st;
						st.h = s->CreateRefHandle();
						st.id = s->GetFormID();
						st.need = m.value("strikes", 5);
						st.summon = summon;
						g_f->stones.push_back(st);
					}
				}
				if (!summon) {
					g_f->shield = true;
					g_f->shieldHp = b ? b->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth) : 0.0f;
					SayOne(m.value("line", std::string()), true, &bpos);
					if (auto l = m.value("lumi", std::string()); !l.empty() && Story::LumiWithPlayer(3000.0f)) SayOne(l, true, nullptr);   // 20.12.: Lumi, not the witch, says the stones shield her
				}
				PushBar(true);
			}
			logger::info("bosses: {} move {} ({})", g_f->id, mv, type);
		}

		void ResolveTimed()
		{
			auto pc = PC();
			if (!pc) return;
			for (auto it = g_f->timed.begin(); it != g_f->timed.end();) {
				if (Now() < it->t) {
					++it;
					continue;
				}
				auto t = *it;
				it = g_f->timed.erase(it);
				if (t.kind == "cast") {
					CastAt(t.spell, t.mag);
					continue;
				}
				Burst(t.burst, t.at);
				if (t.burst == "rockBurstBig") Burst("dustBurst", t.at);
				RE::ShakeCamera(0.5f, t.at, 0.45f);
				auto pp = pc->GetPosition();
				if (std::hypot(pp.x - t.at.x, pp.y - t.at.y) <= t.radius && std::abs(pp.z - t.at.z) < 260.0f) {
					DamagePlayer(t.damage);
					if (t.push > 0.0f) Stagger(0.35f * t.push);
					if (t.slow > 0.0f) SlowPlayer(t.slow, t.slowSec);
				}
				if (!g_f) return;
			}
		}

		// ------------------------------------------------------------------------------------------- per frame
		void AnimateMoth(RE::NiAVObject* root, double t)
		{
			if (!root) return;
			float flap = 0.75f * std::sin(static_cast<float>(t) * 3.2f * 6.2831853f) + 0.25f;
			if (auto w = root->GetObjectByName("WingL")) w->local.rotate = RotYm(-flap);
			if (auto w = root->GetObjectByName("WingR")) w->local.rotate = RotYm(flap);
			if (auto sw = root->GetObjectByName("LumiSwirlSpin")) sw->local.rotate = RotZm(static_cast<float>(t) * 1.1f);
			for (int k = 0; k < 3; ++k)
				if (auto sp = root->GetObjectByName(std::format("Spark{}", k))) {
					float a = static_cast<float>(t) * 1.5f + 2.094f * k;
					sp->local.translate = { 9.0f * std::cos(a), 9.0f * std::sin(a), 2.0f * std::sin(static_cast<float>(t) * 1.7f + k) };
				}
		}
		void MothFrame(float dt)
		{
			auto pc = PC();
			static const json kNoSwarm = json::object();
			auto swIt = g_f->d.find("swarm");   // 11.12. perf 2: no copy of the swarm block every frame
			const json& sw = swIt != g_f->d.end() && swIt->is_object() ? *swIt : kNoSwarm;
			RE::BGSArtObject* art = nullptr;
			if (auto f = EspIndex::Lookup(sw.value("art", std::string()))) art = f->As<RE::BGSArtObject>();
			int need = sw.value("hitsToFree", 3);
			bool byPlayer = PlayerAttackedRecently();
			for (auto it = g_f->moths.begin(); it != g_f->moths.end();) {
				auto r = it->h.get();
				auto a = r ? r->As<RE::Actor>() : nullptr;
				if (!a || a->IsDisabled()) {
					it = g_f->moths.erase(it);
					continue;
				}
				it->t += dt;
				auto root = a->Get3D();
				if (root && it->artOn != root) {
					if (art) a->ApplyArtObject(art, -1.0f);
					it->artOn = root;
				}
				if (!it->aiOff) {
					a->EnableAI(false);
					it->aiOff = true;
				}
				// hits: health drop while the player attacks (the AI-off actor sends no hit event), else healed back
				float hp = a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth);
				if (it->lastHp >= 0.0f && hp < it->lastHp - 0.5f) {
					if (byPlayer) ++it->hits;
					else a->AsActorValueOwner()->RestoreActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, it->lastHp - hp);
				}
				it->lastHp = a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth);
				if (it->hits >= need || (byPlayer && hp <= 0.0f)) {
					auto p = a->GetPosition();
					if (root)
						if (auto n = root->GetObjectByName("Witchlight Body Lag")) p = n->world.translate;
					Burst("darkBurst", p);
					ForestProg::SpawnFreedLightAt(p);
					if (root) root->GetFlags().set(RE::NiAVObject::Flag::kHidden);
					Remove(a);
					logger::info("bosses: lantern moth {:08X} freed", it->id);
					it = g_f->moths.erase(it);
					PushBar(true);
					continue;
				}
				// flight: erratic hops around the player (DLL-driven like the corrupted fairies)
				auto me = a->GetPosition();
				if (Now() >= it->nextGoal || (it->goal - me).Length() < 25.0f) {
					auto  rr = sw.value("radius", json::array({ 240, 600 })), up = sw.value("up", json::array({ 40, 190 }));
					float ang = static_cast<float>(Rng::Uniform() * 6.2831853), rad = static_cast<float>(RangeRand(rr, 240, 600));
					auto  pp = pc->GetPosition();
					it->goal = { pp.x + std::cos(ang) * rad, pp.y + std::sin(ang) * rad, pp.z + static_cast<float>(RangeRand(up, 40, 190)) };
					it->nextGoal = Now() + (0.7 + Rng::Uniform()) / Rate();
				}
				auto  dv = it->goal - me;
				float dist = dv.Length(), sp = static_cast<float>(JNum(sw, "flySpeed", 430.0) * Rate());
				if (dist > 1.0f) {
					auto step = dv * ((std::min)(dist, sp * dt) / dist);
					step.z += std::sin(static_cast<float>(it->t) * 6.0f) * 22.0f * dt;
					a->SetPosition(me + step, true);
				}
				auto d2 = pc->GetPosition() - me;
				a->SetAngle({ 0.0f, 0.0f, std::atan2(d2.x, d2.y) });
				if (root)
					if (auto fr = root->GetObjectByName("DarkFairyRoot")) {
						if (auto par = fr->parent) fr->local.rotate = par->world.rotate.Transpose() * RotZm(a->GetAngleZ());
						AnimateMoth(fr, it->t);
						RE::NiUpdateData ud;
						fr->Update(ud);
					}
				++it;
			}
		}

		void FightFrame(float dt)
		{
			auto pc = PC();
			if (!pc || !g_f) return;
			if (g_f->state == 3) {
				DownedTick();
				return;
			}
			if (g_f->state == 2) {   // epilogue: the purified guardian stays a moment, then leaves as a small light / the witch crumbles
				double stay = JNum(g_glob, "purifyStaySec", 16.0);
				// 10.12. user: the last words come BEFORE she / it disappears - wait while the speaker still talks (at most 40 s)
				bool talking = Story::SpeakerBusy(BossSpeaker()) && Now() - g_f->stateT < 40.0;
				if (Now() - g_f->stateT >= stay && !talking) {
					if (auto b = BossActor()) {
						auto p = b->GetPosition();
						if (g_f->d.value("witch", false)) {
							Burst("darkBurst", p);
							Burst("dustBurst", p);
						} else
							ForestProg::SpawnFreedLightAt({ p.x, p.y, p.z + 100.0f });
						Remove(b);
					}
					EndFight(g_f->d.value("witch", false) ? "witch crumbled" : "guardian left in peace", false);
				}
				return;
			}
			TrackPlayerAttack();
			// knocked down?
			auto  avo = pc->AsActorValueOwner();
			float mx = (std::max)(1.0f, avo->GetPermanentActorValue(RE::ActorValue::kHealth));
			if (avo->GetActorValue(RE::ActorValue::kHealth) <= mx * JNum(g_glob, "playerDownPct", 0.1) || pc->AsActorState()->IsBleedingOut() || pc->IsDead()) {
				Downed();
				return;
			}
			// left the arena / the forest
			bool sameWorld = Config::IsInForest(pc) && (Config::IsNightForest(pc) == g_f->d.value("night", false));
			double farDist = std::hypot(pc->GetPositionX() - g_f->arena.x, pc->GetPositionY() - g_f->arena.y);
			if (!sameWorld || farDist > JNum(g_glob, "leashRange", 5200.0)) {
				if (g_f->leashSince < 0) g_f->leashSince = Now();
				if (!sameWorld || Now() - g_f->leashSince > JNum(g_glob, "leashSec", 12.0)) {
					g_cooldownUntil = Now() + 5.0;
					EndFight(sameWorld ? "player ran away" : "player left the forest", true);
					return;
				}
			} else
				g_f->leashSince = -1.0;
			if (!g_f->moths.empty()) MothFrame(dt);
			if (!g_f) return;
			auto b = BossActor();
			if (b) {
				auto bavo = b->AsActorValueOwner();
				float hp = bavo->GetActorValue(RE::ActorValue::kHealth);
				// shield: no damage while a crystal stands
				if (g_f->shield && hp < g_f->shieldHp) {
					bavo->RestoreActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, g_f->shieldHp - hp);
					hp = g_f->shieldHp;
				}
				if (g_f->lastHp >= 0.0f && hp < g_f->lastHp - 0.5f) {
					if (Now() < g_f->healUntil && ++g_f->healHits >= g_f->d.value("moves", json::object()).value("heal", json::object()).value("breakHits", 3)) {
						g_f->healUntil = 0.0;
						Game::Notify("Her thorns break - the healing stops.");
					}
					auto hl = LinesOf("hurt");
					if (!hl.empty() && Now() - g_f->lastHurtLine > 12.0 && Rng::Chance(0.35) && !Story::SpeakerBusy(BossSpeaker())) {   // never stacks up
						g_f->lastHurtLine = Now();
						auto at = b->GetPosition();
						SayOne(hl[Rng::Range(0, static_cast<int>(hl.size()) - 1)].get<std::string>(), false, &at);
					}
				}
				// healing in her thorns
				if (Now() < g_f->healUntil) {
					auto hm = g_f->d.value("moves", json::object()).value("heal", json::object());
					bavo->RestoreActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, static_cast<float>(JNum(hm, "pctPerSec", 0.03) * g_f->maxHp * dt));
				}
				g_f->lastHp = bavo->GetActorValue(RE::ActorValue::kHealth);
				// mire pull: the player slides towards the guardian, then a slam
				if (Now() < g_f->pullUntil) {
					auto pp = pc->GetPosition(), bp = b->GetPosition();
					auto dv = bp - pp;
					float len = std::hypot(dv.x, dv.y);
					if (len > 230.0f) {
						float s = (std::min)(len - 230.0f, g_f->pullSpeed * dt);
						pc->SetPosition(Ground({ pp.x + dv.x / len * s, pp.y + dv.y / len * s, pp.z }, 2.0f), true);
					}
				} else if (!g_f->pullAfter.empty()) {
					auto pa = g_f->pullAfter;
					g_f->pullAfter = json::object();
					SlowPlayer(static_cast<float>(JNum(pa, "slow", 0.0)), JNum(pa, "slowSec", 3.0));
					if (pa.contains("radius")) {
						Timed t;
						t.t = Now() + 0.35;
						t.kind = "burst";
						t.at = b->GetPosition();
						t.radius = static_cast<float>(JNum(pa, "radius", 300.0));
						t.damage = Dmg(pa);
						t.push = 0.8f;
						t.burst = pa.value("burst", std::string("dustBurst"));
						g_f->timed.push_back(t);
					}
				}
			}
			// phases by health
			float pct = BossHp();
			// purified / defeated first (a killing blow must not still start the next phase and its summons)
			bool done = g_f->d.contains("swarm") ? g_f->moths.empty() : (pct <= JNum(g_glob, "purifyAt", 0.05) || (b && b->IsDead(false)));
			if (done && !g_f->shield) {
				Purify();
				return;
			}
			static const json kNoPhases = json::array();
			auto phIt = g_f->d.find("phases");   // 11.12. perf 2: no copy of all phases every frame (EnterPhase returns at once)
			const json& phs = phIt != g_f->d.end() && phIt->is_array() ? *phIt : kNoPhases;
			for (int k = static_cast<int>(phs.size()) - 1; k > g_f->phase; --k)
				if (pct <= JNum(phs[k], "at", 0.0) + 0.002) {   // float health: 612/2040 must count as 30 %
					EnterPhase(k);
					return;   // the new phase's moves start next frame
				}
			if (!g_f) return;
			// moves of the current phase
			for (auto& mv : PhaseDef().value("moves", json::array())) {
				if (!mv.is_string()) continue;
				auto id = mv.get<std::string>();
				if (!g_f->next.contains(id)) Schedule(id, true);
				if (Now() >= g_f->next[id]) {
					Schedule(id, false);
					Execute(id);
					if (!g_f) return;
				}
			}
			ResolveTimed();
			if (!g_f) return;
			// darkness: the vanilla darkness image space, re-triggered while it lasts
			if (Now() < g_f->darkUntil && Now() >= g_f->darkNext) {
				g_f->darkNext = Now() + 1.5;
				if (auto im = Imod("darkImod")) RE::ImageSpaceModifierInstanceForm::Trigger(im, 1.0f, nullptr);
			}
			PushBar();
		}

		// ------------------------------------------------------------------------------------------- 2 Hz
		std::set<RE::FormID> BossBases()
		{
			std::set<RE::FormID> s;
			for (auto& d : g_defs)
				if (auto f = EspIndex::Lookup(d.value("form", std::string()))) s.insert(f->GetFormID());
			return s;
		}
		void OrphanSweep()   // guardians / moths from a save made during a fight: gone (the fight starts fresh)
		{
			auto pl = RE::ProcessLists::GetSingleton();
			if (!pl) return;
			// 11.12. perf 2: guardians only exist in the forests (no work elsewhere); the base set is built every 30 s, not every tick
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pc || !Config::IsInForest(pc)) return;
			static std::set<RE::FormID> bases;
			static double basesAt = -100.0;
			if (bases.empty() || Now() - basesAt > 30.0) {
				bases = BossBases();
				basesAt = Now();
			}
			for (auto& h : pl->highActorHandles) {
				auto a = h.get();
				auto bb = a ? a->GetActorBase() : nullptr;
				if (!bb || !bases.contains(bb->GetFormID()) || a->IsDisabled()) continue;
				if (g_f && (a->GetFormID() == g_f->bossId || std::ranges::any_of(g_f->moths, [&](auto& m) { return m.id == a->GetFormID(); }))) continue;
				logger::info("bosses: orphan {:08X} removed", a->GetFormID());
				Remove(a.get());
			}
		}
		void Announce()
		{
			auto& st = State::Get();
			for (auto& d : g_defs) {
				auto zone = d.value("zone", std::string());
				bool said = false;
				{
					std::scoped_lock l(st.lock);   // 11.12. perf 2: find chain instead of copying the whole forest save object per guardian per tick
					if (auto fi = st.flags.find("forest"); fi != st.flags.end() && fi->is_object())
						if (auto bi = fi->find("bossAnnounced"); bi != fi->end() && bi->is_object())
							if (auto zi = bi->find(zone); zi != bi->end() && zi->is_boolean()) said = zi->get<bool>();
				}
				if (said || !ForestProg::GuardianAvailable(zone)) continue;
				{
					std::scoped_lock l(st.lock);
					auto& f = st.flags["forest"];
					if (!f["bossAnnounced"].is_object()) f["bossAnnounced"] = json::object();
					f["bossAnnounced"][zone] = true;
					st.Touch();
				}
				Game::Notify(Fill(Msg("announce", "New task from Thornvale: {quest}"), "quest", d.value("quest", std::string())));
				std::vector<std::string> tv;
				for (auto& l : d.value("lines", json::object()).value("announce", json::array()))
					if (l.is_string()) tv.push_back(l.get<std::string>());
				if (!tv.empty()) Story::QueueThornvale(tv);
				Story::Emit("EV_GUARDIAN_TASK", { { "boss", d.value("id", std::string()) }, { "zone", zone } });
				logger::info("bosses: task announced - {}", d.value("id", std::string()));
			}
		}
		void Triggers()
		{
			auto pc = PC();
			if (!pc || g_f || Now() < g_cooldownUntil || !Config::IsInForest(pc)) return;
			bool night = Config::IsNightForest(pc);
			for (auto& d : g_defs) {
				if (d.value("night", false) != night) continue;
				auto   ar = d.value("arena", json::array());
				double dist = std::hypot(pc->GetPositionX() - JIdx(ar, 0, 0.0), pc->GetPositionY() - JIdx(ar, 1, 0.0));
				double trig = JNum(d, "triggerRange", 1700.0);
				if (dist > trig + 1400.0) {
					g_approachSaid.erase(d.value("id", std::string()));
					g_lateSaid.erase(d.value("id", std::string()));
					continue;
				}
				auto zone = d.value("zone", std::string());
				if (!ForestProg::GuardianAvailable(zone)) continue;
				if (TooLate(d)) {
					if (dist <= trig) RefuseLate(d);
					continue;
				}
				if (d.value("lumi", false)) Story::SetBossLumi(true);   // Lumi joins before the clearing
				if (!g_approachSaid.contains(d.value("id", std::string()))) {
					g_approachSaid.insert(d.value("id", std::string()));
					auto al = d.value("lines", json::object()).value("approachLumi", json::array());
					if (Story::LumiWithPlayer(2600.0f)) Say(al, false, nullptr);
				}
				if (dist <= trig) {
					Start(d, false);
					return;
				}
			}
		}
		void NightshadeWhispers()
		{
			auto pc = PC();
			if (!pc || g_f || Now() < g_nsNext || !Config::IsNightForest(pc) || ForestProg::WitchDefeated()) return;   // 11.12. perf 2: checks before the copy
			auto a = g_glob.value("nsAmbient", json::object());
			auto key = ForestProg::ZoneKeyOf(pc);
			bool in = false;
			for (auto& z : a.value("zones", json::array())) in = in || (z.is_string() && z.get<std::string>() == key);
			if (!in || !ForestProg::ZoneOpen(key)) return;
			g_nsNext = Now() + RangeRand(a.value("every", json::array({ 240, 420 })), 240, 420);
			auto lines = a.value("lines", json::array());
			if (lines.empty()) return;
			auto  p = pc->GetPosition();
			float ang = static_cast<float>(Rng::Uniform() * 6.2831853);
			RE::NiPoint3 at{ p.x + std::cos(ang) * 900.0f, p.y + std::sin(ang) * 900.0f, p.z + 120.0f };
			Story::SayAt(lines[Rng::Range(0, static_cast<int>(lines.size()) - 1)].get<std::string>(), at, 3, 2.0);
		}

		// ------------------------------------------------------------------------------------------- hit events (moths / boss)
		class HitSink : public RE::BSTEventSink<RE::TESHitEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent* e, RE::BSTEventSource<RE::TESHitEvent>*) override
			{
				if (!e || !e->target || !e->cause || e->cause.get() != RE::PlayerCharacter::GetSingleton()) return RE::BSEventNotifyControl::kContinue;
				auto id = e->target->GetFormID();
				bool power = e->flags.any(RE::TESHitEvent::Flag::kPowerAttack);
				SafeTask("boss hit", [id, power]() {
					if (!g_f || g_f->state != 1) return;
					g_playerActAt = Now();
					for (auto& m : g_f->moths)
						if (m.id == id) {
							m.hits += power ? g_f->d.value("swarm", json::object()).value("powerHits", 2) : 1;
							if (auto r = m.h.get(); r && r->As<RE::Actor>()) m.lastHp = r->As<RE::Actor>()->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth);
							PushBar(true);
						}
				});
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_hits;
		bool g_sinkOn = false;

		// ------------------------------------------------------------------------------------------- papyrus (tests)
		using Tag = RE::StaticFunctionTag;
		using Str = RE::BSFixedString;
		std::string Low(const Str& s) { return s.empty() ? std::string{} : Lower(std::string(s.c_str())); }
		const json* DefAny(const std::string& k) { auto d = DefById(k); return d ? d : DefByZone(k); }
		bool P_BossStart(Tag*, Str key, bool force)
		{
			auto k = Low(key);
			auto d = DefAny(k);
			if (!d) return false;
			json copy = *d;
			SafeTask("boss start", [copy, force]() {
				g_lateSaid.erase(copy.value("id", std::string()));
				if (g_f) EndFight("restart (test)", true);
				if (force || ForestProg::GuardianAvailable(copy.value("zone", std::string()))) Start(copy, force);
			});
			return true;
		}
		void P_BossTeleport(Tag*, Str key)
		{
			auto d = DefAny(Low(key));
			if (!d) return;
			json copy = *d;
			SafeTask("boss teleport", [copy]() {
				auto pc = PC();
				auto ar = copy.value("arena", json::array());
				auto rt = copy.value("retreat", json::array());
				double ax = JIdx(ar, 0, 0.0), ay = JIdx(ar, 1, 0.0);
				double dx = JIdx(rt, 0, ax) - ax, dy = JIdx(rt, 1, ay - 1500.0) - ay, l = (std::max)(1.0, std::hypot(dx, dy));
				double tr = JNum(copy, "triggerRange", 1700.0) + 300.0;
				if (pc) pc->SetPosition(Ground({ static_cast<float>(ax + dx / l * tr), static_cast<float>(ay + dy / l * tr), pc->GetPositionZ() }, 40.0f), true);
			});
		}
		Str P_BossStatus(Tag*)
		{
			if (!g_f) return std::format("no fight (cooldown {:.0f} s)", (std::max)(0.0, g_cooldownUntil - Now())).c_str();
			auto b = BossActor();
			return std::format("{} state {} phase {} hp {:.3f} ({:.0f}/{:.0f}) shield {} moths {} summons {} stones {} dark {} heal {} timed {}", g_f->id, g_f->state,
				g_f->phase + 1, BossHp(), b ? b->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth) : 0.0f, g_f->maxHp, g_f->shield, g_f->moths.size(),
				g_f->summons.size(), g_f->stones.size(), Now() < g_f->darkUntil, Now() < g_f->healUntil, g_f->timed.size()).c_str();
		}
		void P_BossDamage(Tag*, float frac)
		{
			SafeTask("boss damage", [frac]() {
				if (!g_f || g_f->state != 1) return;
				if (!g_f->moths.empty()) {   // frees about frac of the swarm (test)
					int n = (std::max)(1, static_cast<int>(std::round(frac * g_f->moths.size() + 0.01)));
					int need = g_f->d.value("swarm", json::object()).value("hitsToFree", 3);
					for (int k = 0; k < n && k < static_cast<int>(g_f->moths.size()); ++k) g_f->moths[k].hits = need;
					return;
				}
				if (auto b = BossActor()) {
					g_playerActAt = Now();
					b->AsActorValueOwner()->RestoreActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, -frac * g_f->maxHp);
				}
			});
		}
		void P_BossMove(Tag*, Str mv)
		{
			auto m = std::string(mv.c_str());
			SafeTask("boss move", [m]() { Execute(m); });
		}
		void P_BossAbort(Tag*)
		{
			SafeTask("boss abort", []() { EndFight("aborted (test)", true); g_cooldownUntil = Now() + 3.0; });
		}
		void P_BossDown(Tag*)
		{
			SafeTask("boss down", []() { if (g_f && g_f->state == 1) Downed(); });
		}
		RE::Actor* P_BossActor(Tag*) { return BossActor(); }
		std::int32_t P_BossStoneCount(Tag*) { return g_f ? static_cast<std::int32_t>(g_f->stones.size()) : 0; }
		RE::TESObjectREFR* P_BossStone(Tag*, std::int32_t i)
		{
			if (!g_f || i < 0 || i >= static_cast<int>(g_f->stones.size())) return nullptr;
			auto r = g_f->stones[i].h.get();
			return r.get();
		}
		bool P_GuardianAvailable(Tag*, Str zone) { return ForestProg::GuardianAvailable(Low(zone)); }
	}

	// =========================================================================================== public
	const json* Def(const std::string& id) { return id.empty() ? nullptr : DefById(id); }
	bool FightActive() { return g_f.has_value(); }
	bool OwnsRef(RE::FormID id)
	{
		if (!g_f || !id) return false;
		if (id == g_f->bossId || g_f->summonIds.contains(id)) return true;
		if (std::ranges::any_of(g_f->stones, [id](auto& s) { return s.id == id; })) return true;
		return std::ranges::any_of(g_f->moths, [id](auto& m) { return m.id == id; });
	}
	bool IsSummonStone(RE::FormID id)
	{
		return g_f && std::ranges::any_of(g_f->stones, [id](auto& s) { return s.id == id && s.summon; });
	}
	int StoneStrike(RE::TESObjectREFR* ref, RE::TESForm* weapon, int forced)
	{
		if (!g_f || !ref) return -1;
		auto it = std::ranges::find_if(g_f->stones, [&](auto& s) { return s.id == ref->GetFormID(); });
		if (it == g_f->stones.end()) return -1;
		if (forced <= 0 && Now() - it->last < 0.5) return 0;
		it->last = Now();
		int add = forced > 0 ? forced : 1;
		std::string kind;
		int tier = -1;
		if (forced <= 0)
			if (auto w = weapon ? weapon->As<RE::TESObjectWEAP>() : nullptr; w && Nodes::ToolOfWeapon(w, kind, tier) && kind == "pickaxe") add = 2;
		it->strikes += add;
		if (it->strikes < it->need) {
			// runde 4 (user): health bar instead of the "N more strike(s)" message
			StoryUI::NodeHealth(ref, it->summon ? "Witch's Monolith" : "Shield Stone", 1.0 - static_cast<double>(it->strikes) / (std::max)(1, it->need), true);
			return 1;
		}
		StoryUI::NodeHealth(ref, it->summon ? "Witch's Monolith" : "Shield Stone", 0.0, true);
		auto p = ref->GetPosition();
		Burst("darkBurst", p);
		Remove(ref);
		bool summon = it->summon;
		g_f->stones.erase(it);
		if (!summon && g_f->shield && std::ranges::none_of(g_f->stones, [](auto& s) { return !s.summon; })) {
			g_f->shield = false;
			Game::Notify("The shield is broken!");
			auto sm = g_f->d.value("moves", json::object()).value("shield", json::object());
			if (auto l = sm.value("lumiBroken", std::string()); !l.empty() && Story::LumiWithPlayer(3000.0f)) SayOne(l, true, nullptr);
			if (auto b = BossActor()) g_f->lastHp = b->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth);
		}
		PushBar(true);
		logger::info("bosses: {} {:08X} broken", summon ? "monolith" : "shield crystal", ref->GetFormID());
		return 2;
	}

	void OnDataLoaded()
	{
		LoadData();
		if (!g_sinkOn)
			if (auto h = RE::ScriptEventSourceHolder::GetSingleton()) {
				h->AddEventSink<RE::TESHitEvent>(&g_hits);
				g_sinkOn = true;
			}
		g_loaded = true;
	}

	float SlowApplied() { return g_slowApplied; }

	void OnGameLoaded()
	{
		g_f.reset();
		g_temp.clear();
		g_cooldownUntil = Now() + 8.0;
		g_approachSaid.clear();
		g_nsNext = Now() + 90.0;
		g_slowApplied = 0.0f;
		g_lumiOffAt = -1.0;
		g_lateSaid.clear();
		SetPlayerEssential(false);
		ThawTime("game loaded");   // a save made during a fight: the stored TimeScale comes back
		Story::SetBossLumi(false);
		StoryUI::Boss({ { "visible", false } });
	}

	void Tick()
	{
		if (!g_loaded || !g_glob.value("enabled", true)) return;
		TempTick();
		OrphanSweep();
		Announce();
		Triggers();
		NightshadeWhispers();
		if (!g_f && g_lumiOffAt > 0.0 && Now() >= g_lumiOffAt) {
			g_lumiOffAt = -1.0;
			Story::SetBossLumi(false);
		}
		if (!g_f) SlowTick();
	}

	void Frame(float dt)
	{
		if (!g_f) return;
		dt = std::clamp(dt, 0.0f, 0.1f);
		try {
			FightFrame(dt);
			SlowTick();
		} catch (const std::exception& e) {
			logger::error("bosses: frame failed: {}", e.what());
			EndFight("error", true);
		}
	}

	bool RegisterPapyrus(RE::BSScript::IVirtualMachine* vm)
	{
		constexpr auto C = "DIS_Forest"sv;
		if (TestMenu::NativeAllowed("BossStart")) vm->RegisterFunction("BossStart"sv, C, P_BossStart);
		if (TestMenu::NativeAllowed("BossTeleport")) vm->RegisterFunction("BossTeleport"sv, C, P_BossTeleport);
		if (TestMenu::NativeAllowed("BossStatus")) vm->RegisterFunction("BossStatus"sv, C, P_BossStatus);
		if (TestMenu::NativeAllowed("BossDamage")) vm->RegisterFunction("BossDamage"sv, C, P_BossDamage);
		if (TestMenu::NativeAllowed("BossMove")) vm->RegisterFunction("BossMove"sv, C, P_BossMove);
		if (TestMenu::NativeAllowed("BossAbort")) vm->RegisterFunction("BossAbort"sv, C, P_BossAbort);
		if (TestMenu::NativeAllowed("BossDown")) vm->RegisterFunction("BossDown"sv, C, P_BossDown);
		if (TestMenu::NativeAllowed("BossActor")) vm->RegisterFunction("BossActor"sv, C, P_BossActor);
		if (TestMenu::NativeAllowed("BossStoneCount")) vm->RegisterFunction("BossStoneCount"sv, C, P_BossStoneCount);
		if (TestMenu::NativeAllowed("BossStone")) vm->RegisterFunction("BossStone"sv, C, P_BossStone);
		if (TestMenu::NativeAllowed("GuardianAvailable")) vm->RegisterFunction("GuardianAvailable"sv, C, P_GuardianAvailable);
		return true;
	}
}
