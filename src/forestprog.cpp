// Delicious in Skyrim - story phase C2a: corruption, dark stones, spirit creatures, Thornvale's forest upgrades, zone gates.
// Data: Data/SKSE/Plugins/Delicious/data/forest_progress.json (generated from DESIGN/tools/data_forestprog.py).
// Save: State::flags["forest"] = {"stones": {zone: destroyed}, "upg": {id: level}, "feast": stage, "guardians": {zone: true}}.
#include "testmenu.h"
#include "forestprog.h"
#include "area.h"
#include "craft.h"
#include "dungeon.h"
#include "bosses.h"
#include "config.h"
#include "espindex.h"
#include "gathering.h"
#include "nodes.h"
#include "perf.h"
#include <deque>
#include <unordered_set>
#include "story.h"
#include "ui_story.h"
#include "util.h"

namespace DIS::ForestProg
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
		struct SpiritDef
		{
			std::string edid, name;
			int         essMin{ 1 }, essMax{ 1 };
		};
		struct Data_
		{
			json                                       d = json::object();
			std::vector<json>                          zones;  // in gate order
			std::map<std::string, int>                 zoneIdx;
			std::set<RE::FormID>                       darkBases;
			std::unordered_map<RE::FormID, SpiritDef>  spirits;
			RE::TESEffectShader*                       shader{ nullptr };
			RE::TESEffectShader*                       deathShader{ nullptr };
			// 11.12. (user): corrupted ANIMALS use the proven 'Spirit Animals' look - own EFSH copy of SFSA_VioletShader, played
			// endlessly + an explicit non-fading actor alpha (like SFSpiritAnimalEffect.psc Play(-1) + SetAlpha(Opacity, False)).
			// Fairies keep 'shader'.
			RE::TESEffectShader*                       animalShader{ nullptr };
			float                                      animalAlpha{ 0.0f };   // 0 = do not touch the actor alpha
			bool                                       animalLook{ true };    // 11.12. (user): false = animals get NOTHING over the body (no shader/alpha/aura)
			RE::TESBoundObject*                        burst{ nullptr };
			std::map<std::string, RE::BGSSoundDescriptorForm*> sounds;
			// 10.12.: dark aura on the spirits, corrupted fairies of the night monoliths, black zone fog
			std::vector<RE::BGSArtObject*>             auraArts;
			RE::TESNPC*                                fairyBase{ nullptr };
			RE::BGSArtObject*                          fairyArt{ nullptr };
			RE::TESBoundObject*                        freedLight{ nullptr };
			std::vector<RE::SpellItem*>                fairySpells;
			RE::TESBoundObject*                        hazeForm{ nullptr };
			RE::TESBoundObject*                        dustPile{ nullptr };
			RE::TESBoundObject*                        ashPile{ nullptr };
			bool                                       ok{ false };
		} g_d;
		std::recursive_mutex g_dLock;

		const json& D() { return g_d.d; }
		const json& Sub(const char* k)
		{
			static const json empty = json::object();
			auto it = D().find(k);
			return it != D().end() ? *it : empty;
		}
		const json* Zone(const std::string& key)
		{
			auto it = g_d.zoneIdx.find(key);
			return it == g_d.zoneIdx.end() ? nullptr : &g_d.zones[it->second];
		}
		std::string ZoneName(const std::string& key)
		{
			auto z = Zone(key);
			return z ? z->value("name", key) : key;
		}

		std::string Fill(std::string t, const std::map<std::string, std::string>& v)
		{
			for (auto& [k, x] : v)
				for (auto p = t.find("{" + k + "}"); p != std::string::npos; p = t.find("{" + k + "}", p + x.size())) t.replace(p, k.size() + 2, x);
			return t;
		}
		std::string Msg(const char* sub, const char* key, const char* def) { return Sub(sub).value("messages", json::object()).value(key, std::string(def)); }

		void LoadData()
		{
			Data_ d;
			const std::filesystem::path p = "Data/SKSE/Plugins/Delicious/data/forest_progress.json";
			try {
				std::ifstream f(p, std::ios::binary);
				if (!f) {
					logger::warn("forest progress: {} not found - corruption / Thornvale upgrades off", p.string());
					return;
				}
				d.d = json::parse(f, nullptr, true, true);
			} catch (const std::exception& e) {
				logger::error("forest progress: {} could not be read: {}", p.string(), e.what());
				return;
			}
			for (auto& z : d.d.value("zones", json::array()))
				if (z.is_object() && z.contains("key")) {
					d.zoneIdx[z["key"].get<std::string>()] = static_cast<int>(d.zones.size());
					d.zones.push_back(z);
				}
			auto ds = d.d.value("darkstone", json::object());
			for (auto& e : ds.value("forms", json::array()))
				if (e.is_string())
					if (auto f = EspIndex::Lookup(e.get<std::string>())) d.darkBases.insert(f->GetFormID());
			for (auto& [k, v] : ds.value("sounds", json::object()).items()) {
				if (!v.is_string()) continue;
				auto f = EspIndex::Lookup(v.get<std::string>());
				RE::BGSSoundDescriptorForm* sd = nullptr;
				if (f) {
					if (auto s = f->As<RE::TESSound>()) sd = s->descriptor;
					else sd = f->As<RE::BGSSoundDescriptorForm>();
				}
				if (sd) d.sounds[k] = sd;
			}
			if (auto b = Config::ParseFormSpec(ds.value("burst", std::string("0x0E7722~Skyrim.esm")))) d.burst = b->As<RE::TESBoundObject>();
			auto sp = d.d.value("spirits", json::object());
			for (auto& [edid, v] : sp.value("forms", json::object()).items()) {
				auto f = EspIndex::Lookup(edid);
				if (!f) continue;
				SpiritDef s;
				s.edid = edid;
				s.name = v.value("name", edid);
				auto e = v.value("essence", json::array({ 1, 1 }));
				if (e.is_array() && e.size() == 2) {
					s.essMin = e[0].get<int>();
					s.essMax = e[1].get<int>();
				}
				d.spirits[f->GetFormID()] = s;
			}
			if (auto f = Config::ParseFormSpec(sp.value("shader", std::string()))) d.shader = f->As<RE::TESEffectShader>();
			if (!d.shader)  // 10.12.: EditorID of an own record (EFSH EE_DIS_SpiritGhostShader = vanilla ghost effect, violet)
				if (auto f = EspIndex::Lookup(sp.value("shader", std::string()))) d.shader = f->As<RE::TESEffectShader>();
			if (auto f = Config::ParseFormSpec(sp.value("deathShader", std::string()))) d.deathShader = f->As<RE::TESEffectShader>();
			if (auto f = EspIndex::Lookup(sp.value("animalShader", std::string()))) d.animalShader = f->As<RE::TESEffectShader>();
			d.animalAlpha = std::clamp(sp.value("animalAlpha", 0.0f), 0.0f, 1.0f);
			d.animalLook = sp.value("animalLook", true);
			logger::info("forest progress: animal look {}", d.animalLook ? "on" : "OFF (plain vanilla-like bodies)");
			logger::info("forest progress: animal shader {} alpha {:.2f}", d.animalShader ? "ok" : "none (fallback: shader)", d.animalAlpha);
			if (auto f = EspIndex::Lookup(sp.value("ashPile", std::string("EE_SpiritAshPile")))) d.ashPile = f->As<RE::TESBoundObject>();
			for (auto& e : sp.value("aura", json::array()))
				if (e.is_string())
					if (auto f = EspIndex::Lookup(e.get<std::string>()); f && f->As<RE::BGSArtObject>()) d.auraArts.push_back(f->As<RE::BGSArtObject>());
			if (auto f = EspIndex::Lookup(ds.value("hazeForm", std::string("EE_ZoneFogWisp")))) d.hazeForm = f->As<RE::TESBoundObject>();
			auto fy = d.d.value("fairies", json::object());
			if (auto f = EspIndex::Lookup(fy.value("form", std::string("EE_DarkFairy")))) d.fairyBase = f->As<RE::TESNPC>();
			if (auto f = EspIndex::Lookup(fy.value("art", std::string("EE_DIS_DarkFairyArt")))) d.fairyArt = f->As<RE::BGSArtObject>();
			if (auto f = EspIndex::Lookup(fy.value("freedLight", std::string("EE_DIS_FreedFairyLight")))) d.freedLight = f->As<RE::TESBoundObject>();
			if (auto f = EspIndex::Lookup(fy.value("dustPile", std::string("EE_FairyDustPile")))) d.dustPile = f->As<RE::TESBoundObject>();
			for (auto& e : fy.value("spells", json::array()))
				if (e.is_object())
					if (auto f = Config::ParseFormSpec(e.value("form", std::string())); f && f->As<RE::SpellItem>()) d.fairySpells.push_back(f->As<RE::SpellItem>());
			d.ok = !d.zones.empty();
			logger::info("forest progress: {} zones, {} dark stone base(s), {} spirit base(s), shader {}, {} upgrade(s), {} feast stage(s)", d.zones.size(),
				d.darkBases.size(), d.spirits.size(), d.shader ? "ok" : "MISSING", d.d.value("upgrades", json::array()).size(), d.d.value("feast", json::array()).size());
			logger::info("forest progress: {} aura art(s), fairy base {}, fairy art {}, freed light {}, {} fairy spell(s)", d.auraArts.size(), d.fairyBase ? "ok" : "MISSING",
				d.fairyArt ? "ok" : "MISSING", d.freedLight ? "ok" : "MISSING", d.fairySpells.size());
			std::scoped_lock l(g_dLock);
			g_d = std::move(d);
		}

		// ------------------------------------------------------------------------------------------- save state
		// 11.12. performance: a reference, no copy of the whole forest save object per call (called per dark stone in the scans)
		const json& Fj(const State& st)
		{
			static const json empty = json::object();
			auto it = st.flags.find("forest");
			return it != st.flags.end() && it->is_object() ? *it : empty;
		}
		json& Fw(State& st)
		{
			if (!st.flags["forest"].is_object()) st.flags["forest"] = json::object();
			return st.flags["forest"];
		}
		int Stones(const State& st, const std::string& key) { return Fj(st).value("stones", json::object()).value(key, 0); }
		// 11.12. abends (crash fix): "upg" may exist as null (old skills.cpp migration created it with operator[]) - never call
		// value() on a non-object, it throws type_error and took the game down while loading
		json UpgObj(const State& st)
		{
			auto& f = Fj(st);
			auto  it = f.find("upg");
			return it != f.end() && it->is_object() ? *it : json::object();
		}
		int UpgLevel(const State& st, const std::string& id)
		{
			auto u = UpgObj(st);
			auto it = u.find(id);
			return it != u.end() && it->is_number() ? it->get<int>() : 0;
		}
		int FeastStage(const State& st) { return Fj(st).value("feast", 0); }
		int StonesNeeded(const std::string& key)
		{
			auto z = Zone(key);
			return z ? (std::max)(1, z->value("stones", 5)) : 5;
		}
		// C2b: Nightshade defeated = the corruption story is over (forest.witch); the witch's clearing is only clean after her defeat
		bool Witch(const State& st) { return Fj(st).value("witch", false); }
		bool Cleansed(const State& st, const std::string& key)
		{
			if (Stones(st, key) < StonesNeeded(key)) return false;
			auto z = Zone(key);
			return !(z && z->value("cleanseNeedsBoss", false) && !Witch(st));
		}

		std::string ToolName(const std::string& kind, int tier) { return Nodes::ToolTierName(kind, tier); }

		// prerequisites of a zone (forest level, renown rank, skills, tool tiers, previous zone cleansed)
		std::string PrereqReason(const State& st, const json& z)
		{
			auto cat = Data::Get();
			for (auto& [k, v] : z.value("requires", json::object()).items()) {
				if (k == "cleansed" && v.is_string()) {
					auto prev = v.get<std::string>();
					if (!Cleansed(st, prev))
						return std::format("The {} must be cleansed first ({}/{} dark stones destroyed).", ZoneName(prev), Stones(st, prev), StonesNeeded(prev));
					continue;
				}
				if (!v.is_number()) continue;
				int n = v.get<int>();
				if (k == "crystals") {   // dungeon block 11.12.: heartlight crystals on Willa's pedestals in the Thornheart (DESIGN/17)
					if (int c = Dungeon::CrystalsPlaced(); c < n)
						return std::format("The way to her clearing is sealed. Set Willa's heartlight crystals on the pedestals in the Thornheart first ({}/{}).", c, n);
					continue;
				}
				if (k == "renownRank") {
					if (Rules::RenownRank(*cat, st) < n) return std::format("Requires renown rank {} ({}).", n, Rules::RenownName(*cat, n));
					continue;
				}
				if (k == "axe" || k == "pickaxe") {
					if (Nodes::BestOwnedTier(k) < n) return std::format("Requires {} (tier {}) or better.", ToolName(k, n), n);
					continue;
				}
				if (auto sk = ParseSkill(k); sk && st.Level(*sk) < n) return std::format("Requires {} Level {}.", SkillName(*sk), n);
			}
			return {};
		}
		// C2b: a guardian counts as done when purified (forest.guardians) - or for zones that were already open before the guardian
		// fights existed (forest.guardianLegacy, set once per save at the first load with this DLL: nobody loses an opened zone;
		// the fight stays available there as an optional encounter)
		bool GuardianPurifiedFlag(const State& st, const std::string& key) { return Fj(st).value("guardians", json::object()).value(key, false); }
		bool GuardianDone(const State& st, const json& z)
		{
			auto g = z.value("guardian", json::object());
			if (!g.value("enforced", false)) return true;  // not a fight (d2 blessing, n4 = witch inside the zone)
			auto key = z.value("key", std::string());
			return GuardianPurifiedFlag(st, key) || Fj(st).value("guardianLegacy", json::object()).value(key, false);
		}
		bool OpenZOld(const State& st, const json& z)   // the rule before C2b (only for the one-time legacy migration)
		{
			auto f = z.value("final", json::object());
			if (f.value("open", false)) return true;
			if (auto u = f.value("upgrade", std::string()); !u.empty()) return st.upgrades.contains(u);
			if (f.value("guardian", false)) return PrereqReason(st, z).empty();
			return false;
		}
		bool OpenZ(const State& st, const json& z)
		{
			auto f = z.value("final", json::object());
			if (f.value("open", false)) return true;
			// N1: lanterns bought + moths purified; T3 / T4: boulder / thorn wall cleared (only possible after the purification)
			if (auto u = f.value("upgrade", std::string()); !u.empty()) return st.upgrades.contains(u) && GuardianDone(st, z);
			if (f.value("guardian", false)) return PrereqReason(st, z).empty() && GuardianDone(st, z);
			return false;
		}
		bool Open(const State& st, const std::string& key)
		{
			auto z = Zone(key);
			return z && OpenZ(st, *z);
		}

		// ---- correction 10.12.2026 (user): essence-only costs, open-ended levels, caps raised by milestones
		// Dark stone rule: lifetime total of destroyed dark stones = zone counters (all zones, day + night) + shadow remnants.
		int Remnants(const State& st) { return Fj(st).value("remnants", 0); }
		int DarkTotal(const State& st)
		{
			int n = 0;
			for (auto& z : g_d.zones) {
				auto k = z.value("key", std::string());
				n += (std::min)(Stones(st, k), StonesNeeded(k));
			}
			return n + Remnants(st);
		}
		int CapBase() { return D().value("capBase", 5); }
		int CapHardMax()
		{
			int mx = D().value("capMax", 0);
			return mx > 0 ? mx : 999;
		}
		// milestones of a cap value (listed in "caps", beyond the list: "capEndless" = more dark stones per step)
		json CapNeeds(int cap)
		{
			auto caps = D().value("caps", json::array());
			int  maxStones = 0, lastCap = CapBase();
			for (auto& c : caps) {
				if (c.value("cap", 0) == cap) return c.value("needs", json::array());
				lastCap = (std::max)(lastCap, c.value("cap", 0));
				for (auto& n : c.value("needs", json::array()))
					if (n.value("type", std::string()) == "darkstones") maxStones = (std::max)(maxStones, n.value("n", 0));
			}
			auto e = D().value("capEndless", json::object());
			int  step = (std::max)(1, e.value("step", 5));
			if (cap <= lastCap || caps.empty()) return json::array();
			long long k = (cap - lastCap) / step, first = e.value("firstStep", 250), grow = e.value("stepGrowth", 50);
			long long need = maxStones + first * k + grow * k * (k - 1) / 2;
			return json::array({ { { "type", "darkstones" }, { "n", static_cast<int>((std::min)(need, 1000000000LL)) } } });
		}
		int NextCapValue(int cap)
		{
			for (auto& c : D().value("caps", json::array()))
				if (c.value("cap", 0) > cap) return c.value("cap", 0);
			return cap + (std::max)(1, D().value("capEndless", json::object()).value("step", 5));
		}
		bool GuardianFlag(const State& st, const std::string& zone)
		{
			auto z = Zone(zone);
			if (!z) return false;
			if (!z->value("guardian", json::object()).value("enforced", false)) return Open(st, zone);  // not a fight: the opened zone counts
			return GuardianDone(st, *z);
		}
		bool NeedMet(const State& st, const json& n)
		{
			auto t = n.value("type", std::string());
			if (t == "feast") return FeastStage(st) >= n.value("n", 1);
			if (t == "cleansed") return Cleansed(st, n.value("zone", std::string()));
			if (t == "guardian") return GuardianFlag(st, n.value("zone", std::string()));
			if (t == "darkstones") return DarkTotal(st) >= n.value("n", 0);
			return false;
		}
		std::string NeedText(const State& st, const json& n)
		{
			auto t = n.value("type", std::string());
			auto zk = n.value("zone", std::string());
			if (t == "feast") {
				int  k = n.value("n", 1);
				auto feast = D().value("feast", json::array());
				std::string name = k >= 1 && k <= static_cast<int>(feast.size()) && FeastStage(st) >= k - 1 ? feast[k - 1].value("name", std::string("?")) : std::string("???");
				return std::format("Thornvale's feast: course {} ({})", k, name);
			}
			if (t == "cleansed") return std::format("{} cleansed ({}/{} dark stones)", ZoneName(zk), (std::min)(Stones(st, zk), StonesNeeded(zk)), StonesNeeded(zk));
			if (t == "guardian") {
				auto z = Zone(zk);
				auto g = z ? z->value("guardian", json::object()) : json::object();
				auto who = g.value("note", std::string("the guardian"));
				return g.value("enforced", false) ? std::format("Guardian purified: {} ({})", who, ZoneName(zk))
				                                  : std::format("Guardian of the {}: {} (once the zone is open)", ZoneName(zk), who);
			}
			if (t == "darkstones") return std::format("Dark stones destroyed: {} / {}", DarkTotal(st), n.value("n", 0));
			return t;
		}
		int Cap(const State& st)
		{
			int cap = CapBase(), hard = CapHardMax();
			while (cap < hard) {
				int  next = NextCapValue(cap);
				auto needs = CapNeeds(next);
				if (needs.empty()) break;
				bool ok = true;
				for (auto& n : needs) ok = ok && NeedMet(st, n);
				if (!ok) break;
				cap = (std::min)(next, hard);
			}
			return cap;
		}
		// voice line group for "cap reached": first missing milestone of the next cap
		std::string CapLineKey(const State& st)
		{
			for (auto& n : CapNeeds(NextCapValue(Cap(st))))
				if (!NeedMet(st, n)) {
					auto t = n.value("type", std::string());
					return t == "feast" ? "capFeast" : t == "darkstones" ? "capStones" : "capZone";
				}
			return "cap";
		}

		// zone of a reference from the forest layout (gen_forest.py ridges, same in both forests)
		int ZoneFromPos(const RE::NiPoint3& p)
		{
			static constexpr double kRidges[3] = { -12288.0 + 2048.0, 0.0 + 1024.0, 12288.0 - 1024.0 };
			int z = 1;
			for (int k = 0; k < 3; ++k) {
				double by = kRidges[k] + 1400.0 * std::sin(p.x / 3100.0 + k * 1.7) + 700.0 * std::sin(p.x / 1300.0 + k);
				if (p.y > by) ++z;
			}
			return std::clamp(z, 1, 4);
		}
		std::string KeyOf(RE::TESObjectREFR* r)
		{
			if (!r || !Config::IsInForest(r)) return {};
			return std::format("{}{}", Config::IsNightForest(r) ? 'n' : 'd', ZoneFromPos(r->GetPosition()));
		}

		// 10.12.2026 (user died in the forest tutorial): no corrupted animals while the tutorial runs (all zones) and none in the
		// tutorial zones (spirits.tutorialBlock.zones, default d1) until the tutorial is finished or switched off.
		// Unknown story state (-1, before the first story tick) blocks nothing.
		bool TutorialBlocks(const std::string& key, int gate)
		{
			if (gate < 0 || key.empty()) return false;
			std::scoped_lock l(g_dLock);
			auto tb = Sub("spirits").value("tutorialBlock", json::object());
			if (!tb.value("enabled", true)) return false;
			if ((gate & 1) && tb.value("whileRunning", true)) return true;
			if (gate & 2)
				for (auto& z : tb.value("zones", json::array({ "d1" })))
					if (z.is_string() && z.get<std::string>() == key) return true;
			return false;
		}
		bool TutorialBlocks(const std::string& key) { return TutorialBlocks(key, Story::TutorialSpiritGate()); }

		void SetG(const std::string& edid, float v)
		{
			auto f = edid.empty() ? nullptr : EspIndex::Lookup(edid);
			if (auto g = f ? f->As<RE::TESGlobal>() : nullptr) g->value = v;
		}

		void PlaySound(const std::string& key, RE::TESObjectREFR* at)
		{
			RE::BGSSoundDescriptorForm* d = nullptr;
			{
				std::scoped_lock l(g_dLock);
				auto it = g_d.sounds.find(key);
				if (it != g_d.sounds.end()) d = it->second;
			}
			auto am = RE::BSAudioManager::GetSingleton();
			if (!d || !am || !at) return;
			RE::BSSoundHandle h;
			DisAV::SoundFromDescriptor(am, h, d);
			h.SetPosition(at->GetPosition());
			h.Play();
		}

		void DisableLater(RE::TESObjectREFR* ref, int ms)
		{
			RE::ObjectRefHandle h = ref->CreateRefHandle();
			std::thread([h, ms]() {
				std::this_thread::sleep_for(std::chrono::milliseconds(ms));
				SafeTask("forest disable", [h]() {
					if (auto r = h.get(); r && !r->IsDisabled()) r->Disable();
				});
			}).detach();
		}

		double g_lastHint = -100.0;
		void Hint(const std::string& text)
		{
			if (Now() - g_lastHint < 2.5) return;
			g_lastHint = Now();
			Game::Notify(text);
		}

		// per forest visit (EV_RETURN_FOREST when the player comes back to the garden)
		struct Visit
		{
			int  stones{ 0 }, kills{ 0 };
			bool cleansed{ false };
		} g_visit;

		std::unordered_map<RE::FormID, int>     g_strikes;     // dark stone ref -> strikes (session)
		std::unordered_map<RE::FormID, double>  g_lastStrike;
		std::unordered_map<RE::FormID, int>             g_alphaFix;  // spirit ref -> alpha re-sets on the current 3D
		std::unordered_map<RE::FormID, RE::NiAVObject*> g_shaded;  // spirit ref -> 3D root the shader was applied to
		std::set<RE::FormID>                    g_seen, g_dead;
		std::atomic_bool                        g_sweep{ true };
		double                                  g_fastSweepUntil = 0.0;  // RSF spawns ~2.5 s after entering: sweep every second for a while

		void Resync()
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			Rules::SyncGlobals(*cat, st);
			st.Touch();
		}

		bool IsRemnantRef(RE::FormID id);
		bool RemnantsAllowed(const State& st, const std::string& key);
		RE::FormID WildRef(const State& st);

		// ------------------------------------------------------------------------------------------- dark stone cache (11.12.2026 performance fix)
		// Before: Sweep (30000 radius), HazeTick (7000), FairyTick and NearestDarkstone walked ALL loaded references (incl. ~10,000 RSF
		// markers) several times per second. Now the dark stones of the attached cells are kept here: every newly attached grid cell is
		// scanned once (budget per tick), a cell already scanned is re-checked round robin (RSF spawns), and TESObjectLoadedEvent /
		// TESCellAttachDetachEvent add stones at once. Consumers iterate only these few handles. Main thread (sinks only queue form IDs).
		struct StoneE
		{
			RE::ObjectRefHandle h;
			std::string         key;   // zone key (d1..n4) - stones do not move
		};
		std::recursive_mutex                                  g_scLock;
		std::unordered_map<RE::FormID, StoneE>                g_stoneCache;
		std::unordered_set<RE::TESObjectCELL*>                g_scannedCells;
		std::deque<RE::TESObjectCELL*>                        g_cellTodo;
		std::size_t                                           g_cellRR = 0;
		std::atomic<RE::TESWorldSpace*>                       g_cacheWorld{ nullptr };
		std::mutex                                            g_pendLock;
		std::vector<RE::FormID>                               g_pendRefs;     // from the event sinks (any thread)
		std::unordered_set<RE::FormID>                        g_hazedIds;     // our haze refs (form IDs) - others of that base are orphans
		std::vector<RE::ObjectRefHandle>                      g_hazeOrphans;  // saved haze clouds of an earlier session, removed a few per tick

		void QueueRef(RE::FormID id)
		{
			std::scoped_lock l(g_pendLock);
			if (g_pendRefs.size() < 20000) g_pendRefs.push_back(id);
		}
		bool IsDarkBase(RE::TESBoundObject* b)
		{
			if (!b) return false;
			std::scoped_lock l(g_dLock);
			return g_d.darkBases.contains(b->GetFormID());
		}
		void ConsiderRef(RE::TESObjectREFR* r, RE::TESBoundObject* hz, const std::vector<RE::FormID>* bases = nullptr)
		{
			if (!r || r->IsDeleted()) return;
			auto b = r->GetBaseObject();
			if (!b) return;
			if (hz && b == hz) {
				if ((r->GetFormID() >> 24) == 0xFF && !g_hazedIds.contains(r->GetFormID()) && !r->IsDisabled()) g_hazeOrphans.push_back(r->CreateRefHandle());
				return;
			}
			const bool dark = bases ? std::ranges::find(*bases, b->GetFormID()) != bases->end() : IsDarkBase(b);
			if (!dark || g_stoneCache.contains(r->GetFormID())) return;
			g_stoneCache[r->GetFormID()] = StoneE{ r->CreateRefHandle(), KeyOf(r) };
		}
		std::size_t ScanCell(RE::TESObjectCELL* c, RE::TESBoundObject* hz)
		{
			std::size_t n = 0;
			std::vector<RE::FormID> bases;   // 11.12. perf 2: one lock per cell instead of one per reference (cells hold up to thousands of RSF markers)
			{
				std::scoped_lock l(g_dLock);
				bases.assign(g_d.darkBases.begin(), g_d.darkBases.end());
			}
			c->ForEachReference([&](RE::TESObjectREFR* r) {
				++n;
				ConsiderRef(r, hz, &bases);
				return RE::BSContainer::ForEachResult::kContinue;
			});
			return n;
		}
		void ClearStoneCache()
		{
			std::scoped_lock l(g_scLock);
			g_stoneCache.clear();
			g_scannedCells.clear();
			g_cellTodo.clear();
			g_cellRR = 0;
			g_cacheWorld = nullptr;
			g_hazeOrphans.clear();
			std::scoped_lock p(g_pendLock);
			g_pendRefs.clear();
		}
		void CacheTick(bool fast)
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			auto tes = RE::TES::GetSingleton();
			if (!pc || !tes || !Config::IsInForest(pc)) {
				if (!g_stoneCache.empty() || !g_scannedCells.empty()) ClearStoneCache();
				return;
			}
			std::scoped_lock l(g_scLock);
			if (pc->GetWorldspace() != g_cacheWorld.load()) {
				ClearStoneCache();
				g_cacheWorld = pc->GetWorldspace();
			}
			RE::TESBoundObject* hz;
			{
				std::scoped_lock d(g_dLock);
				hz = g_d.hazeForm;
			}
			// 1) refs reported by the sinks
			std::vector<RE::FormID> pend;
			{
				std::scoped_lock p(g_pendLock);
				pend.swap(g_pendRefs);
			}
			for (auto id : pend)
				if (auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(id); r && r->GetParentCell() && r->GetParentCell()->IsAttached()) ConsiderRef(r, hz);
			// 2) grid cells: new ones are queued, gone ones forgotten
			std::vector<RE::TESObjectCELL*> grid;
			tes->ForEachCell([&](RE::TESObjectCELL* c) {
				if (c && c->IsAttached()) grid.push_back(c);
			});
			std::unordered_set<RE::TESObjectCELL*> now(grid.begin(), grid.end());
			std::erase_if(g_scannedCells, [&](RE::TESObjectCELL* c) { return !now.contains(c); });
			std::erase_if(g_cellTodo, [&](RE::TESObjectCELL* c) { return !now.contains(c); });
			for (auto c : grid)
				if (!g_scannedCells.contains(c) && std::ranges::find(g_cellTodo, c) == g_cellTodo.end()) g_cellTodo.push_back(c);
			// 3) scan queued cells within a budget of references per tick (at least one cell)
			std::size_t budget = static_cast<std::size_t>(JNum(Sub("perf"), "refsPerTick", 3000.0)), done = 0;
			while (!g_cellTodo.empty() && (done == 0 || done < budget)) {
				auto c = g_cellTodo.front();
				g_cellTodo.pop_front();
				done += ScanCell(c, hz);
				g_scannedCells.insert(c);
			}
			// 4) re-check scanned cells round robin (RSF places / enables stones after the cell attached)
			if (g_cellTodo.empty() && !grid.empty()) {
				int k = fast ? 4 : 1;
				for (int i = 0; i < k && i < static_cast<int>(grid.size()); ++i) ScanCell(grid[g_cellRR++ % grid.size()], hz);
			}
			// 5) drop stones that are gone or whose cell detached (they come back with the next scan of the cell)
			std::erase_if(g_stoneCache, [](auto& kv) {
				auto r = kv.second.h.get();
				if (!r || r->IsDeleted()) return true;
				auto c = r->GetParentCell();
				return !c || !c->IsAttached();
			});
		}
		// calls f(ref, key) for every cached dark stone (enabled or not - the callers check like before)
		template <class F>
		void ForCachedStones(F&& f)
		{
			std::vector<std::pair<RE::NiPointer<RE::TESObjectREFR>, std::string>> v;
			{
				std::scoped_lock l(g_scLock);
				v.reserve(g_stoneCache.size());
				for (auto& [id, e] : g_stoneCache)
					if (auto r = e.h.get()) v.emplace_back(r, e.key);
			}
			for (auto& [r, key] : v) f(r.get(), key);
		}

		// clears dark stones and spirits of cleansed zones in the loaded area (they would otherwise stay until the next generation)
		void Sweep()
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pc || !Config::IsInForest(pc)) return;
			auto& st = State::Get();
			int n = 0;
			ForCachedStones([&](RE::TESObjectREFR* r, const std::string& key) {
				if (r->IsDisabled()) return;
				bool clean;
				{
					std::scoped_lock l(st.lock);
					clean = Cleansed(st, key);
				}
				if (clean) {
					bool keep;
					{
						std::scoped_lock l(st.lock);
						keep = (RemnantsAllowed(st, key) && IsRemnantRef(r->GetFormID())) || WildRef(st) == r->GetFormID() || Bosses::OwnsRef(r->GetFormID());
					}
					if (!keep) {
						r->Disable();
						++n;
					}
				}
			});
			if (n) logger::info("forest progress: {} dark stone(s) of cleansed zones removed", n);
		}

		// ------------------------------------------------------------------------------------------- essence booking
		// books essence / rewards straight into the stores (essence has no storage limit: store "essence"); returns "+3 Stolen Forest Essence (57)"
		std::string Book(const Catalog& cat, State& st, const std::string& id, int units)
		{
			if (units <= 0 || !cat.FindItem(id)) return {};
			auto r = Rules::AddGathered(cat, st, id, 1, units);
			// toast line "Stolen Forest Essence +3 Â· Total 57" / "Fairy Dust +1 Â· Storage 12/300"
			std::string t = std::format("{} +{}", cat.ItemName(id), r.stored) + StorageNote(cat, st, id);
			if (r.lost > 0) t += std::format("\nStorage full: {} lost.", r.lost);
			return t;
		}
		std::string BookAll(const Catalog& cat, State& st, const json& items)
		{
			std::string out;
			for (auto& [id, q] : items.items())
				if (q.is_number())
					if (auto t = Book(cat, st, id, q.get<int>()); !t.empty()) out += (out.empty() ? "" : "\n") + t;
			return out;
		}
		// Essence Echo (id crystal_echo): expected extra essence per drop (value 1.4 = +1 and 40 % chance of +2)
		int EchoExtra(const Catalog& cat, const State& st, double more = 0.0)   // more: Shadowsteel tool (12.12.), added to the Echo and rolled once
		{
			auto   fx = Rules::ComputeEffects(cat, st);
			auto   it = fx.numbers.find("tvEcho");
			double e = (it == fx.numbers.end() ? 0.0 : (std::max)(0.0, it->second)) + more;
			int    n = static_cast<int>(std::floor(e));
			return n + (Rng::Chance(e - n) ? 1 : 0);
		}
		// shadow remnants: a fixed share of the dark stone spawns in a cleansed zone stays (per reference), from delayHours after the cleansing
		bool IsRemnantRef(RE::FormID id)
		{
			double keep = JNum(Sub("darkstone").value("remnants", json::object()), "keep", 0.3);
			std::uint32_t h = id * 2654435761u;
			h ^= h >> 15;
			return (h % 1000u) < static_cast<std::uint32_t>(std::clamp(keep, 0.0, 1.0) * 1000.0);
		}
		bool RemnantsAllowed(const State& st, const std::string& key)
		{
			if (Witch(st)) return false;   // C2b: after Nightshade the cleansed forest is quiet - the rare corrupted monoliths replace the remnants
			auto at = Fj(st).value("cleansedAt", json::object());
			if (!at.contains(key) || !at[key].is_number()) return true;  // cleansed before this rule (old saves)
			return Game::GameHours() - at[key].get<double>() >= JNum(Sub("darkstone").value("remnants", json::object()), "delayHours", 72.0);
		}

		// ------------------------------------------------------------------------------------------- C2b: corrupted monoliths after Nightshade
		// forest_progress.json "wild": now and then ONE monolith rises in the forest the player is in (on a free dark stone marker 1800-4200
		// away), keeps spawning enemies (night: the corrupted fairies of FairyTick, day: corrupted animals) until it is broken. Rarer than the
		// story's dark stones; a broken one releases more essence and counts as several dark stones (endless caps). Save: forest.wild.
		double       JIdx(const json& a, size_t i, double def);
		RE::NiPoint3 Ground(const RE::NiPoint3& p);
		std::set<RE::FormID>   g_wildSpawns;      // corrupted animals of the monolith (not removed by SpiritTick in cleansed zones)
		double                 g_wildNextSpawn = 0.0;
		std::unordered_map<RE::FormID, int> g_wildStrikes;
		const json& Wd() { return Sub("wild"); }
		RE::FormID WildRef(const State& st) { return Fj(st).value("wild", json::object()).value("ref", 0u); }
		bool IsWild(RE::FormID id)
		{
			if (!id) return false;
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return WildRef(st) == id;
		}
		void WildSchedule(State& st, double fromHours)
		{
			auto& w = Fw(st)["wild"];
			if (!w.is_object()) w = json::object();
			auto ev = Wd().value("everyHours", json::array({ 16, 30 }));
			double lo = ev.is_array() && ev.size() == 2 ? ev[0].get<double>() : 16.0, hi = ev.is_array() && ev.size() == 2 ? ev[1].get<double>() : 30.0;
			w["ref"] = 0u;
			w["next"] = fromHours + lo + Rng::Uniform() * (hi - lo);
			st.Touch();
		}
		void WildClear(const char* why)
		{
			auto& st = State::Get();
			RE::FormID id;
			{
				std::scoped_lock l(st.lock);
				id = WildRef(st);
				WildSchedule(st, Game::GameHours());
			}
			if (auto r = id ? RE::TESForm::LookupByID<RE::TESObjectREFR>(id) : nullptr; r && !r->IsDisabled()) {
				r->Disable();
				r->SetDelete(true);
			}
			g_wildStrikes.clear();
			logger::info("forest progress: corrupted monolith {:08X} gone ({})", id, why);
		}
		int StrikeWild(RE::TESObjectREFR* ref, RE::TESForm* weapon, int forced, bool quiet)
		{
			auto& w = Wd();
			auto  id = ref->GetFormID();
			if (forced <= 0) {
				auto it = g_lastStrike.find(id);
				if (it != g_lastStrike.end() && Now() - it->second < 0.6) return 0;
			}
			g_lastStrike[id] = Now();
			int add = forced > 0 ? forced : 1;
			std::string kind;
			int tier = -1;
			if (forced <= 0)
				if (auto wp = weapon ? weapon->As<RE::TESObjectWEAP>() : nullptr; wp && Nodes::ToolOfWeapon(wp, kind, tier) && kind == "pickaxe") add = Sub("darkstone").value("pickaxeStrikes", 2);
			int& done = g_wildStrikes[id];
			done += add;
			int need = w.value("strikes", 14);
			if (forced <= 0) {   // 12.12.: Sand Wood tool - now and then the stone shatters at once (never the witch's boss stones, handled above)
				std::scoped_lock l(State::Get().lock);
				if (Rng::Chance(Craft::P(State::Get(), Craft::Of(weapon), "darkstone"))) done = need;
			}
			if (done < need) {
				PlaySound("hit", ref);
				// runde 4 (user): small health bar instead of the "N more strike(s)" message
				if (!quiet) StoryUI::NodeHealth(ref, "Corrupted Monolith", 1.0 - static_cast<double>(done) / (std::max)(1, need), true);
				return 1;
			}
			if (!quiet) StoryUI::NodeHealth(ref, "Corrupted Monolith", 0.0, true);
			PlaySound("break", ref);
			RE::TESBoundObject* burst;
			{
				std::scoped_lock l(g_dLock);
				burst = g_d.burst;
			}
			if (burst) ref->PlaceObjectAtMe(burst, false);
			bool night = Config::IsNightForest(ref);
			auto cat = Data::Get();
			auto& st = State::Get();
			std::string gain;
			int total;
			{
				std::scoped_lock l(st.lock);
				auto  es = w.value("essence", json::array({ 4, 7 }));
				int   lo = es.is_array() && es.size() == 2 ? es[0].get<int>() : 4, hi = es.is_array() && es.size() == 2 ? es[1].get<int>() : 7;
				auto& sp = Sub("spirits");
				gain = Book(*cat, st, sp.value("item", std::string("forest_essence")), Rng::Range(lo, (std::max)(lo, hi)) + EchoExtra(*cat, st));
				if (Rng::Chance(JNum(w, night ? "radiantChanceNight" : "radiantChanceDay", night ? 0.4 : 0.25)))
					if (auto t = Book(*cat, st, sp.value("radiantItem", std::string("forest_essence_radiant")), 1); !t.empty()) gain += "\n" + t;
				auto& f = Fw(st);
				f["remnants"] = f.value("remnants", 0) + (std::max)(1, w.value("countsAs", 5));   // lifetime dark stone count (endless caps)
				f["wildBroken"] = f.value("wildBroken", 0) + 1;
				total = DarkTotal(st);
				bool notify = Config::Get().notifications;
				Rules::AddXP(*cat, st, Skill::kForest, JNum(w, "forestXp", 60.0), notify);
				Rules::AddXP(*cat, st, Skill::kMining, JNum(w, "miningXp", 20.0) * Rules::GatherXpMult(), notify);
				WildSchedule(st, Game::GameHours());
			}
			g_wildStrikes.erase(id);
			DisableLater(ref, 200);
			Game::Notify(w.value("messages", json::object()).value("broken", std::string("Corrupted monolith shattered.")));
			if (!gain.empty()) Game::Notify(gain);
			Story::Emit("EV_STONE_DESTROYED", { { "zone", KeyOf(ref) }, { "wild", true } });
			logger::info("forest progress: corrupted monolith {:08X} destroyed (lifetime dark stones {})", id, total);
			return 2;
		}
		RE::TESObjectREFR* WildPickMarker(RE::PlayerCharacter* pc)
		{
			bool night = Config::IsNightForest(pc);
			auto& w = Wd();
			double mn = JNum(w, "minDist", 1800.0), mx = JNum(w, "maxDist", 4200.0);
			std::vector<RE::TESObjectREFR*> cand;
			for (int z = 1; z <= 4; ++z) {
				auto f = EspIndex::Lookup(std::format("EE_RSF_{}DarkstoneMarkers_Z{}", night ? "Night" : "", z));
				auto fl = f ? f->As<RE::BGSListForm>() : nullptr;
				if (!fl) continue;
				for (auto e : fl->forms) {
					auto r = e ? e->As<RE::TESObjectREFR>() : nullptr;
					if (!r || r->GetWorldspace() != pc->GetWorldspace()) continue;
					double d = r->GetPosition().GetDistance(pc->GetPosition());
					if (d >= mn && d <= mx) cand.push_back(r);
				}
			}
			return cand.empty() ? nullptr : cand[Rng::Range(0, static_cast<int>(cand.size()) - 1)];
		}
		void WildTick()
		{
			auto& w = Wd();
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pc || !w.value("enabled", true)) return;
			bool inForest = Config::IsInForest(pc);
			if (!inForest && !g_wildSpawns.empty()) {   // the monolith's animals do not wait for the player
				for (auto id : g_wildSpawns)
					if (auto a = RE::TESForm::LookupByID<RE::Actor>(id); a && !a->IsDisabled()) {
						a->Disable();
						a->SetDelete(true);
					}
				g_wildSpawns.clear();
			}
			auto& st = State::Get();
			RE::FormID id;
			double next, born;
			{
				std::scoped_lock l(st.lock);
				if (!Witch(st)) return;
				auto wj = Fj(st).value("wild", json::object());
				if (!wj.contains("next")) {   // first time after the witch: the first monolith comes a little later
					Fw(st)["wild"] = { { "ref", 0u }, { "next", Game::GameHours() + JNum(w, "firstHours", 6.0) } };
					st.Touch();
					return;
				}
				id = wj.value("ref", 0u);
				next = JNum(wj, "next", 0.0);
				born = JNum(wj, "born", 0.0);
			}
			if (id) {
				auto r = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
				if (!r || r->IsDisabled()) {
					WildClear("missing");
					return;
				}
				if (Game::GameHours() - born > JNum(w, "lifeHours", 24.0)) {
					WildClear("faded");
					return;
				}
				// day: corrupted animals around it while the player is near (night: FairyTick releases fairies from it)
				if (!Config::IsNightForest(r) && inForest && r->GetWorldspace() == pc->GetWorldspace() && !Bosses::FightActive()) {
					auto dj = w.value("day", json::object());
					std::erase_if(g_wildSpawns, [](RE::FormID s) { auto a = RE::TESForm::LookupByID<RE::Actor>(s); return !a || a->IsDead() || a->IsDisabled(); });
					if (r->GetPosition().GetDistance(pc->GetPosition()) < JNum(dj, "range", 3500.0) && Now() >= g_wildNextSpawn &&
						static_cast<int>(g_wildSpawns.size()) < dj.value("max", 3)) {
						auto ev = dj.value("every", json::array({ 18, 32 }));
						g_wildNextSpawn = Now() + JIdx(ev, 0, 18.0) + Rng::Uniform() * (JIdx(ev, 1, 32.0) - JIdx(ev, 0, 18.0));
						auto forms = dj.value("forms", json::array());
						if (!forms.empty())
							if (auto f = EspIndex::Lookup(forms[Rng::Range(0, static_cast<int>(forms.size()) - 1)].get<std::string>()); f && f->As<RE::TESNPC>())
								if (auto a = r->PlaceObjectAtMe(f->As<RE::TESNPC>(), false)) {
									auto  rad = dj.value("radius", json::array({ 260, 520 }));
									float ang = static_cast<float>(Rng::Uniform() * 6.2831853);
									float d = static_cast<float>(JIdx(rad, 0, 260.0) + Rng::Uniform() * (JIdx(rad, 1, 520.0) - JIdx(rad, 0, 260.0)));
									auto  p = r->GetPosition();
									a->SetPosition(Ground({ p.x + std::cos(ang) * d, p.y + std::sin(ang) * d, p.z }));
									g_wildSpawns.insert(a->GetFormID());
									logger::info("forest progress: corrupted monolith {:08X} spawned {:08X}", id, a->GetFormID());
								}
					}
				}
				return;
			}
			if (!inForest || Game::GameHours() < next || Bosses::FightActive()) return;
			auto m = WildPickMarker(pc);
			auto forms = w.value("forms", json::array());
			auto base = forms.empty() ? nullptr : EspIndex::Lookup(forms[Rng::Range(0, static_cast<int>(forms.size()) - 1)].get<std::string>());
			if (!m || !base || !base->As<RE::TESBoundObject>()) return;
			auto ref = m->PlaceObjectAtMe(base->As<RE::TESBoundObject>(), true);
			if (!ref) return;
			ref->SetPosition(m->GetPosition());
			{
				std::scoped_lock l(st.lock);
				auto& wj = Fw(st)["wild"];
				wj["ref"] = ref->GetFormID();
				wj["born"] = Game::GameHours();
				st.Touch();
			}
			g_wildStrikes.clear();
			g_wildNextSpawn = Now() + 8.0;
			Game::Notify(w.value("messages", json::object()).value("appear", std::string("A corrupted monolith has risen somewhere in the forest...")));
			Story::Emit("EV_WILD_MONOLITH", { { "zone", KeyOf(ref.get()) } });
			logger::info("forest progress: corrupted monolith {:08X} rose at marker {:08X} ({:.0f} from the player)", ref->GetFormID(), m->GetFormID(),
				ref->GetPosition().GetDistance(pc->GetPosition()));
		}

		// ------------------------------------------------------------------------------------------- dark stones
		int StrikeDarkstone(RE::TESObjectREFR* ref, RE::TESForm* weapon, int forced, bool quiet = false)
		{
			if (!ref || ref->IsDisabled()) return 0;
			if (int b = Bosses::StoneStrike(ref, weapon, forced); b >= 0) return b;   // C2b: Nightshade's monoliths / shield crystals
			if (IsWild(ref->GetFormID())) return StrikeWild(ref, weapon, forced, quiet);
			auto  key = KeyOf(ref);
			auto  z = Zone(key);
			auto& ds = Sub("darkstone");
			auto  zn = ZoneName(key);
			auto& st = State::Get();
			auto  cat = Data::Get();
			bool  remnant = false;
			{
				std::scoped_lock l(st.lock);
				if (!z || !Open(st, key)) {
					Hint(Msg("darkstone", "sealed", "This part of the forest is still sealed."));
					return 0;
				}
				if (Cleansed(st, key)) {
					if (!RemnantsAllowed(st, key) || !IsRemnantRef(ref->GetFormID())) {
						Hint(Fill(Msg("darkstone", "already", "This stone has lost its power."), { { "zone", zn } }));
						DisableLater(ref, 200);
						return 0;
					}
					remnant = true;  // shadow remnant in a cleansed zone: essence + lifetime counter, the zone stays clean
				}
			}
			auto rem = ds.value("remnants", json::object());
			auto id = ref->GetFormID();
			if (forced <= 0) {
				auto it = g_lastStrike.find(id);
				if (it != g_lastStrike.end() && Now() - it->second < JNum(ds, "cooldownSec", 0.6)) return 0;
			}
			g_lastStrike[id] = Now();
			int add = 1;
			std::string kind;
			int tier = -1;
			if (forced > 0) add = forced;
			else if (auto w = weapon ? weapon->As<RE::TESObjectWEAP>() : nullptr; w && Nodes::ToolOfWeapon(w, kind, tier) && kind == "pickaxe")
				add = ds.value("pickaxeStrikes", 2);
			auto strikes = ds.value("strikes", json::array());
			int order = z->value("order", 1);
			int need = strikes.is_array() && order - 1 < static_cast<int>(strikes.size()) ? strikes[order - 1].get<int>() : 8;
			int& done = g_strikes[id];
			done += add;
			if (forced <= 0) {   // 12.12.: Sand Wood tool - now and then the stone shatters at once (never the witch's boss stones, handled above)
				std::scoped_lock l(State::Get().lock);
				if (Rng::Chance(Craft::P(State::Get(), Craft::Of(weapon), "darkstone"))) done = need;
			}
			if (done < need) {
				PlaySound("hit", ref);
				// runde 4 (user): small health bar instead of the "Dark stone: N more strike(s)" message
				if (!quiet) StoryUI::NodeHealth(ref, remnant ? "Shadow Remnant" : "Dark Stone", 1.0 - static_cast<double>(done) / (std::max)(1, need), true);
				Story::Emit("EV_STONE_HIT", { { "fraction", static_cast<double>(done) / (std::max)(1, need) } });   // 11.12.: tutorial progress
				return 1;
			}
			g_strikes.erase(id);
			g_lastStrike.erase(id);
			if (!quiet) StoryUI::NodeHealth(ref, remnant ? "Shadow Remnant" : "Dark Stone", 0.0, true);
			PlaySound("break", ref);
			RE::TESBoundObject* burst;
			{
				std::scoped_lock l(g_dLock);
				burst = g_d.burst;
			}
			if (burst) ref->PlaceObjectAtMe(burst, false);
			DisableLater(ref, 200);
			// essence released by the stone (per zone order), Essence Echo, Radiant chance (day / night)
			std::string gain;
			{
				bool night = key[0] == 'n';
				auto ess = ds.value("essence", json::array());
				int  lo = 1, hi = 2;
				if (ess.is_array() && order - 1 < static_cast<int>(ess.size()) && ess[order - 1].is_array() && ess[order - 1].size() == 2) {
					lo = ess[order - 1][0].get<int>();
					hi = ess[order - 1][1].get<int>();
				}
				auto& sp = Sub("spirits");
				std::scoped_lock l(st.lock);
				int n = Rng::Range(lo, (std::max)(lo, hi));
				if (remnant) n = static_cast<int>(std::round(n * JNum(rem, "essenceMult", 1.0)));
				n += EchoExtra(*cat, st);
				gain = Book(*cat, st, sp.value("item", std::string("forest_essence")), n);
				const json& rc = remnant ? rem : ds;
				if (Rng::Chance(JNum(rc, night ? "radiantChanceNight" : "radiantChanceDay", night ? 0.15 : 0.05)))
					if (auto t = Book(*cat, st, sp.value("radiantItem", std::string("forest_essence_radiant")), 1); !t.empty()) gain += ", " + t;
			}
			if (remnant) {
				int total;
				{
					std::scoped_lock l(st.lock);
					auto& f = Fw(st);
					f["remnants"] = f.value("remnants", 0) + 1;
					total = DarkTotal(st);
					bool notify = Config::Get().notifications;
					Rules::AddXP(*cat, st, Skill::kForest, JNum(rem, "forestXp", 15.0), notify);
					Rules::AddXP(*cat, st, Skill::kMining, JNum(rem, "miningXp", 5.0) * Rules::GatherXpMult(), notify);
					st.Touch();
				}
				Game::Notify(Fill(rem.value("messages", json::object()).value("broken", std::string("Shadow remnant shattered: {gain}")),
					{ { "gain", gain }, { "total", std::to_string(total) }, { "zone", zn } }));
				Story::Emit("EV_REMNANT_DESTROYED", { { "zone", key }, { "total", total } });
				logger::info("forest progress: shadow remnant {:08X} destroyed in {} (lifetime dark stones {})", id, key, total);
				return 2;
			}
			int  stones, needZ = StonesNeeded(key);
			bool nowClean;
			std::string reward;
			{
				std::scoped_lock l(st.lock);
				auto& f = Fw(st);
				if (!f["stones"].is_object()) f["stones"] = json::object();
				bool was = Cleansed(st, key);
				stones = f["stones"].value(key, 0) + 1;
				f["stones"][key] = stones;
				nowClean = !was && Cleansed(st, key);   // C2b: the witch's clearing waits for her defeat (WitchDefeated)
				if (nowClean) {
					if (!f["cleansedAt"].is_object()) f["cleansedAt"] = json::object();
					f["cleansedAt"][key] = Game::GameHours();
					reward = BookAll(*cat, st, z->value("cleanseReward", json::object()));
				}
				bool notify = Config::Get().notifications;
				Rules::AddXP(*cat, st, Skill::kForest, JNum(ds, "forestXp", 25.0), notify);
				Rules::AddXP(*cat, st, Skill::kMining, JNum(ds, "miningXp", 8.0) * Rules::GatherXpMult(), notify);
				st.Touch();
			}
			if (!gain.empty()) Game::Notify(Fill(Msg("spirits", "stone", "{gain}"), { { "gain", gain } }));
			++g_visit.stones;
			int pct = static_cast<int>(std::round(100.0 * (std::max)(0, needZ - stones) / needZ));
			Game::Notify(Fill(Msg("darkstone", "broken", "Dark stone destroyed."),
				{ { "zone", zn }, { "done", std::to_string((std::min)(stones, needZ)) }, { "need", std::to_string(needZ) }, { "pct", std::to_string(pct) } }));
			Story::Emit("EV_STONE_DESTROYED", { { "zone", key }, { "done", stones }, { "need", needZ } });
			logger::info("forest progress: dark stone {:08X} destroyed in {} ({}/{})", id, key, stones, needZ);
			if (nowClean) {
				g_visit.cleansed = true;
				Game::Notify(Fill(Msg("darkstone", "cleansed", "{zone} is cleansed."), { { "zone", zn } }));
				if (!reward.empty()) Game::Notify(Fill(Msg("spirits", "reward", "Thornvale's reward: {gain}"), { { "gain", reward } }));
				Story::Emit("EV_ZONE_CLEANSED", { { "zone", key } });
				logger::info("forest progress: zone {} cleansed", key);
				Resync();          // EE_corrupt_<zone> = 0 -> no more dark stones / spirits from the next generation on
				g_sweep = true;    // and the loaded ones go now
			}
			return 2;
		}

		// ------------------------------------------------------------------------------------------- spirits
		// 10.12. user: every corrupted animal crumbles into ash on the ground; the essence is taken from the heap (activate)
		struct AshRt
		{
			RE::ObjectRefHandle h;
			RE::FormID          id{ 0 };     // 11.12.: the handle is empty while the pile's cell is unloaded - removal by FormID
			double              born{ 0.0 };
			int                 n{ 1 };
			bool                radiant{ false };
			std::string         spirit;
		};
		std::vector<AshRt> g_ash;
		RE::NiPoint3 Ground(const RE::NiPoint3& p)
		{
			RE::NiPoint3 g = p;
			float h = 0.0f;
			if (auto tes = RE::TES::GetSingleton(); tes && tes->GetLandHeight({ p.x, p.y, p.z + 50.0f }, h)) g.z = h;
			return g;
		}
		void SpiritToAsh(RE::Actor* a, const SpiritDef& s)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			auto& sp = Sub("spirits");
			bool  night = Config::IsNightForest(a);
			AshRt ash;
			ash.n = Rng::Range(s.essMin, (std::max)(s.essMin, s.essMax));
			{
				std::scoped_lock l(st.lock);
				ash.n += EchoExtra(*cat, st, Craft::P(st, Craft::Hunter(), "essence"));
				Rules::AddXP(*cat, st, Skill::kForest, JNum(sp, "forestXp", 15.0), Config::Get().notifications);
				st.Touch();
			}
			ash.radiant = Rng::Chance(JNum(sp, night ? "radiantChanceNight" : "radiantChanceDay", night ? 0.25 : 0.05));
			ash.spirit = s.edid;
			++g_visit.kills;
			RE::TESBoundObject* pile;
			{
				std::scoped_lock l(g_dLock);
				pile = g_d.ashPile;
			}
			if (pile)
				if (auto r = a->PlaceObjectAtMe(pile, false)) {
					r->SetPosition(Ground(a->GetPosition()));
					ash.h = r->CreateRefHandle();
					ash.id = r->GetFormID();
					ash.born = Now();
					g_ash.push_back(ash);
				}
			Story::Emit("EV_CRYSTAL_DROP", { { "n", ash.n }, { "spirit", s.edid } });
			logger::info("forest progress: spirit {} ({:08X}) crumbled to ash ({} essence{})", s.edid, a->GetFormID(), ash.n, ash.radiant ? " + radiant" : "");
		}
		bool TakeAsh(RE::TESObjectREFR* r)
		{
			for (auto it = g_ash.begin(); it != g_ash.end(); ++it) {
				if (it->h.get().get() != r && it->id != r->GetFormID()) continue;
				auto  cat = Data::Get();
				auto& st = State::Get();
				auto& sp = Sub("spirits");
				std::vector<std::string> parts;
				{
					std::scoped_lock l(st.lock);
					if (auto t = Book(*cat, st, sp.value("item", std::string("forest_essence")), it->n); !t.empty()) parts.push_back(t);
					if (it->radiant)
						if (auto t = Book(*cat, st, sp.value("radiantItem", std::string("forest_essence_radiant")), 1); !t.empty()) parts.push_back(t);
					st.Touch();
				}
				std::string gain;
				for (auto& p : parts) gain += (gain.empty() ? "" : "\n") + p;
				if (!gain.empty()) Game::Notify(gain);
				logger::info("forest progress: ashes of {} taken -> {}", it->spirit, gain);
				Story::Emit("EV_ASH_TAKEN", { { "spirit", it->spirit } });
				g_ash.erase(it);
				r->Disable();
				r->SetDelete(true);
				return true;
			}
			return false;
		}
		void AshTick()
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			bool inForest = pc && Config::IsInForest(pc);
			for (auto it = g_ash.begin(); it != g_ash.end();) {
				auto r = it->h.get();
				RE::TESObjectREFR* rr = r ? r.get() : (it->id ? RE::TESForm::LookupByID<RE::TESObjectREFR>(it->id) : nullptr);
				if (!rr || rr->IsDisabled() || !inForest || Now() - it->born > JNum(Sub("spirits"), "pileSeconds", 600.0)) {
					if (rr && !rr->IsDeleted()) {
						rr->Disable();
						rr->SetDelete(true);
					}
					it = g_ash.erase(it);
				} else
					++it;
			}
		}

		// ------------------------------------------------------------------------------------------- beasts of the dark stones (user 13.12.2026)
		// Corrupted animals no longer spawn anywhere in the forest: some standing dark stones of corrupted, open zones bring 1-2 of them along
		// (spirits.stoneBeasts). Rolled once per stone and remembered in the co-save, so a reload adds no second pack.
		// The beasts guard their stone: calm (aggression 0) until the player comes near or hurts them - without this they noticed the player
		// 3000+ units away, ran off and the stone looked empty. Calm ones are recognised again after loading (spirit base + aggression 0).
		std::unordered_map<RE::FormID, RE::NiPoint3> g_calmBeasts;   // actor -> its stone
		void CalmBeasts(RE::PlayerCharacter* pc, const json& sb)
		{
			auto pl = RE::ProcessLists::GetSingleton();
			if (!pl) return;
			const double wake = JNum(sb, "wakeDist", 1100.0), leash = JNum(sb, "leash", 650.0), aggr = JNum(sb, "aggression", 1.0);
			std::set<RE::FormID> bases;
			{
				std::scoped_lock l(g_dLock);
				for (auto& [id, s] : g_d.spirits) bases.insert(id);
			}
			for (auto& h : pl->highActorHandles) {
				auto a = h.get();
				if (!a || a->IsDead() || a->IsDisabled()) continue;
				auto base = a->GetActorBase();
				auto av = a->AsActorValueOwner();
				if (!base || !av || !bases.contains(base->GetFormID())) continue;
				auto id = a->GetFormID();
				if (av->GetActorValue(RE::ActorValue::kAggression) > 0.5f) {
					g_calmBeasts.erase(id);
					continue;
				}
				auto it = g_calmBeasts.try_emplace(id, a->GetPosition()).first;
				const bool hurt = av->GetActorValue(RE::ActorValue::kHealth) < av->GetPermanentActorValue(RE::ActorValue::kHealth) - 1.0f;
				// 13.12. (test): one chased something else 3000 units away from its stone - only the player wakes a guardian, other fights end at once
				auto       foe = a->IsInCombat() ? a->GetActorRuntimeData().currentCombatTarget.get() : nullptr;
				const bool playerFight = foe && foe->IsPlayerRef();
				static std::unordered_map<RE::FormID, double> lastStop;   // StopCombat resets the animation: not every second
				if (a->IsInCombat() && !playerFight && !hurt && Now() - lastStop[id] > 8.0) {
					lastStop[id] = Now();
					static int logs = 0;
					if (logs++ < 40) logger::info("forest progress: guardian beast {:08X} left a fight with {}", id, foe ? foe->GetName() : "nobody");
					a->StopCombat();
				}
				if (hurt || playerFight || a->GetPosition().GetDistance(pc->GetPosition()) < wake) {
					av->SetActorValue(RE::ActorValue::kAggression, static_cast<float>(aggr));
					a->EvaluatePackage(true, false);
					g_calmBeasts.erase(it);
					logger::info("forest progress: guardian beast {:08X} woke up ({})", id, hurt ? "hurt" : playerFight ? "fights the player" : "player near");
				} else if (a->GetPosition().GetDistance(it->second) > leash && a->GetPosition().GetDistance(pc->GetPosition()) > 2500.0f) {
					auto p = it->second;   // strayed while nobody looks closely: back to the stone
					a->SetPosition(Ground({ p.x + 180.0f, p.y + 120.0f, p.z }), true);
				}
			}
		}

		void StoneBeastTick()
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pc || !Config::IsInForest(pc) || Bosses::FightActive()) return;
			static double s_next = 0.0;
			if (Now() < s_next) return;
			s_next = Now() + 1.0;
			json sb;
			{
				std::scoped_lock l(g_dLock);
				sb = Sub("spirits").value("stoneBeasts", json::object());
			}
			if (!sb.value("enabled", false)) return;
			CalmBeasts(pc, sb);
			auto&        st = State::Get();
			const auto   ppos = pc->GetPosition();
			const double maxD = JNum(sb, "range", 5000.0), minD = JNum(sb, "minPlayerDist", 1200.0);
			struct Job { RE::TESObjectREFR* stone; std::string key; };
			std::vector<Job> jobs;
			{
				std::scoped_lock l(st.lock);
				auto             done = Fj(st).value("beastStones", json::array());
				ForCachedStones([&](RE::TESObjectREFR* r, const std::string& key) {
					if (key.empty() || r->IsDisabled() || !r->Get3D()) return;
					double d = r->GetPosition().GetDistance(ppos);
					if (d > maxD || d < minD) return;
					auto id = r->GetFormID();
					if (Bosses::OwnsRef(id) || WildRef(st) == id || !Open(st, key) || Cleansed(st, key)) return;
					for (auto& x : done)
						if (x.is_number_unsigned() && x.get<std::uint32_t>() == id) return;
					jobs.push_back({ r, key });
				});
			}
			for (auto& j : jobs) {
				if (TutorialBlocks(j.key)) continue;
				{
					std::scoped_lock l(st.lock);
					auto&            f = Fw(st);
					if (!f.contains("beastStones") || !f["beastStones"].is_array()) f["beastStones"] = json::array();
					auto& a = f["beastStones"];
					a.push_back(j.stone->GetFormID());
					while (a.size() > 160) a.erase(a.begin());
					st.Touch();
				}
				if (Rng::Uniform() >= (j.key[0] == 'n' ? JNum(sb, "chanceNight", 0.12) : JNum(sb, "chance", 0.22))) continue;
				int  n = Rng::Uniform() < JNum(sb, "pairChance", 0.35) ? 2 : 1, zone = j.key.back() - '0';
				auto forms = sb.value("forms", json::array());
				for (int i = 0; i < n; ++i) {
					double total = 0.0;
					for (auto& e : forms)
						if (zone >= e.value("minZone", 1)) total += JNum(e, "weight", 1.0);
					double pick = Rng::Uniform() * total;
					RE::TESNPC* npc = nullptr;
					for (auto& e : forms) {
						if (zone < e.value("minZone", 1)) continue;
						pick -= JNum(e, "weight", 1.0);
						if (pick > 0.0) continue;
						if (auto f = EspIndex::Lookup(e.value("id", std::string{}))) npc = f->As<RE::TESNPC>();
						break;
					}
					if (!npc) continue;
					if (auto a = j.stone->PlaceObjectAtMe(npc, false)) {
						float ang = static_cast<float>(Rng::Uniform() * 6.2831853), d = static_cast<float>(200.0 + 220.0 * Rng::Uniform());
						auto  p = j.stone->GetPosition();
						a->SetPosition(Ground({ p.x + std::cos(ang) * d, p.y + std::sin(ang) * d, p.z }));
						if (auto act = a->As<RE::Actor>()) {
							act->AsActorValueOwner()->SetActorValue(RE::ActorValue::kAggression, 0.0f);
							g_calmBeasts[act->GetFormID()] = p;
						}
						logger::info("forest progress: dark stone {:08X} ({}) brought {} {:08X}", j.stone->GetFormID(), j.key, npc->GetName(), a->GetFormID());
					}
				}
			}
		}

		void SpiritTick()
		{
			auto pl = RE::ProcessLists::GetSingleton();
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pl || !pc || !Config::IsInForest(pc)) return;
			RE::TESEffectShader* shader;
			float                alpha;
			bool                 look;
			{
				std::scoped_lock l(g_dLock);
				shader = g_d.animalShader ? g_d.animalShader : g_d.shader;
				alpha = g_d.animalAlpha;
				look = g_d.animalLook;
			}
			auto& st = State::Get();
			for (auto& h : pl->highActorHandles) {
				auto a = h.get();
				if (!a) continue;
				auto base = a->GetActorBase();
				if (!base) continue;
				SpiritDef s;
				{
					std::scoped_lock l(g_dLock);
					auto it = g_d.spirits.find(base->GetFormID());
					if (it == g_d.spirits.end()) continue;
					s = it->second;
				}
				auto id = a->GetFormID();
				if (a->IsDead() || a->IsDisabled()) continue;
				auto key = KeyOf(a.get());
				bool clean;
				{
					std::scoped_lock l(st.lock);
					clean = !key.empty() && Cleansed(st, key);
				}
				if (clean && (g_wildSpawns.contains(id) || Bosses::OwnsRef(id))) clean = false;   // C2b: monolith animals / guardian summons
				if (clean) {  // a cleansed zone has no spirits: the restored / remaining ones vanish (RSF counts them as consumed)
					a->Disable();
					logger::info("forest progress: spirit {:08X} removed (zone {} cleansed)", id, key);
					continue;
				}
				// 10.12.2026: tutorial gate (already spawned RSF spirits of this generation vanish; guardian summons stay)
				if (!Bosses::OwnsRef(id) && TutorialBlocks(key)) {
					a->Disable();
					logger::info("forest progress: spirit {:08X} removed (zone {}, forest tutorial not finished)", id, key);
					continue;
				}
				auto root = look ? a->Get3D() : nullptr;   // look off: never touch shader / alpha / art of the animal
				// non-fading alpha like Spirit Animals' SetAlpha(Opacity, False); set with the shader on every new 3D and re-set when the
				// engine changed it afterwards (max 3 times per 3D, no per-frame fight)
				if (root && alpha > 0.0f && g_shaded[id] == root && g_alphaFix[id] < 3 && std::abs(a->GetAlpha() - alpha) > 0.01f) {
					a->SetAlpha(alpha);
					++g_alphaFix[id];
				}
				if (root && g_shaded[id] != root) {
					if (alpha > 0.0f) a->SetAlpha(alpha);
					g_alphaFix[id] = 0;
					if (shader) a->ApplyEffectShader(shader, -1.0f);
					std::vector<RE::BGSArtObject*> arts;
					{
						std::scoped_lock l(g_dLock);
						arts = g_d.auraArts;
					}
					for (auto art : arts) a->ApplyArtObject(art, -1.0f);  // 10.12.: black mist around the spirit, thickest at the feet
					g_shaded[id] = root;
					static std::set<std::string> logged;
					if (logged.insert(s.edid).second)
						logger::info("forest progress: spirit look applied to {} ({:08X}): shader {:08X} arts {} alpha {:.2f} (target {:.2f})", s.edid, id,
							shader ? shader->GetFormID() : 0u, arts.size(), a->GetAlpha(), alpha);
				}
				if (!g_seen.contains(id)) {
					g_seen.insert(id);
					Story::Emit("EV_CREATURE_SPAWN", { { "spirit", s.edid }, { "zone", key } });
				}
			}
		}


		// ------------------------------------------------------------------------------------------- corrupted fairies (10.12.2026)
		// Night-forest monoliths keep releasing corrupted fairies (NPC_ EE_DarkFairy, vanilla witchlight skeleton, own art object
		// = dark Lumi-like orb with wings) while the crystal stands: at most perStone alive per monolith, maxAlive in total, a cooldown
		// per monolith. A destroyed crystal frees its fairies. A defeated fairy is "cleansed": the darkness bursts off (dark burst),
		// a small bright light flies away (LIGH EE_DIS_FreedFairyLight, moved by the DLL) and sometimes leaves Fairy Dust (pantry).
		// They drop no essence. Spells: vanilla shock bolt / ice spike cast by the DLL (the witchlight graph has no casting).
		struct FairyRt
		{
			RE::ObjectRefHandle h;
			RE::FormID          stone{ 0 };
			double              nextCast{ 0.0 }, born{ 0.0 };
			RE::NiAVObject*     artOn{ nullptr };
			double              t{ 0.0 };
			RE::NiPoint3        home{}, goal{};
			double              nextGoal{ 0.0 };
			bool                aiOff{ false };
			int                 hits{ 0 };        // 10.12.: player hits (weapon / spell) - freed at fairies.hitsToFree (AI off: health may not "kill")
			float               lastHp{ -1.0f };  // health at the last tick: a drop counts as a hit (TESHitEvent is not sent for AI-off actors)
			bool                noticed{ false };  // spot line said for this fairy
			RE::NiPoint3        vis{};             // 15.12.: world position of the VISIBLE fairy (DarkFairyRoot after its per-frame update)
			double              visAt{ -100.0 };
			std::string         visParent;
		};
		std::unordered_map<RE::FormID, FairyRt> g_fairies;      // fairy actor -> runtime
		// 10.12. fix (user test): fairies hit each other with their spells (the bolts aimed at the player pass other fairies) and
		// every health drop counted as a player hit -> free Fairy Dust. Now a drop only counts while the player is attacking
		// (melee swing / bow / spell cast seen in the last fairies.playerHitWindow seconds, tracked every frame); other drops are
		// healed back and ignored, and a fairy brought to 0 health by others is removed without dust.
		double g_playerActAt = -100.0;
		bool PlayerAttackedRecently(const json& fy) { return Now() - g_playerActAt <= JNum(fy, "playerHitWindow", 3.0); }
		void TrackPlayerAttack()
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pc) return;
			bool act = false;
			if (auto as = pc->AsActorState()) act = as->GetAttackState() != RE::ATTACK_STATE_ENUM::kNone;
			for (auto src : { RE::MagicSystem::CastingSource::kLeftHand, RE::MagicSystem::CastingSource::kRightHand, RE::MagicSystem::CastingSource::kOther })
				if (auto mc = pc->GetMagicCaster(src); mc && mc->state.underlying() >= static_cast<std::uint32_t>(RE::MagicCaster::State::kUnk04) &&
				                                           mc->state.underlying() <= static_cast<std::uint32_t>(RE::MagicCaster::State::kCasting))
					act = true;
			if (act) g_playerActAt = Now();
		}
		std::unordered_map<RE::FormID, double>  g_stoneNext;    // monolith -> earliest next spawn
		struct FreedRt
		{
			RE::ObjectRefHandle h;
			RE::NiPoint3        pos, vel;
			double              t{ 0.0 }, life{ 3.5 };
		};
		std::vector<FreedRt> g_freed;
		struct PileRt
		{
			RE::ObjectRefHandle h;
			double              born{ 0.0 };
		};
		std::vector<PileRt> g_piles;  // fairy dust heaps on the ground (activate = take Fairy Dust)

		double JIdx(const json& a, size_t i, double def) { return a.is_array() && i < a.size() && a[i].is_number() ? a[i].get<double>() : def; }

		// ---- corrupted fairy voice (10.12.2026, speaker "fairyfoe", WAVs FF_*): positional at the fairy, never bound to one fairy,
		// cooldown per kind + a global gap, so it never spams (forest_progress.json fairies.voice)
		std::unordered_map<std::string, double> g_ffNext;
		double                                  g_ffAny = 0.0;
		std::unordered_map<std::string, std::string> g_ffLast;
		void FairyVoice(const std::string& kind, const RE::NiPoint3& at)
		{
			auto  v = Sub("fairies").value("voice", json::object());
			if (!v.value("enabled", true)) return;
			auto  k = v.value(kind, json::object());
			auto  lines = k.value("lines", json::array());
			if (lines.empty() || Now() < g_ffAny || Now() < g_ffNext[kind] || !Rng::Chance(JNum(k, "chance", 1.0))) return;
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pc || pc->GetPosition().GetDistance(at) > JNum(v, "maxDist", 2600.0)) return;
			std::string pick = lines[Rng::Range(0, static_cast<int>(lines.size()) - 1)].get<std::string>();
			if (lines.size() > 1 && pick == g_ffLast[kind]) pick = lines[Rng::Range(0, static_cast<int>(lines.size()) - 1)].get<std::string>();
			if (!Story::SayAt(pick, at, k.value("prio", 3), JNum(v, "maxWait", 1.5))) return;
			g_ffLast[kind] = pick;
			g_ffNext[kind] = Now() + JNum(k, "cooldown", 15.0);
			g_ffAny = Now() + JNum(v, "globalGap", 4.0);
			logger::info("forest progress: fairy voice {} ({})", pick, kind);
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
		// wings / swirl / sparks of a fairy model (same node names as Lumi's DIS_LumiOrb.nif)
		void AnimateFairy(RE::NiAVObject* root, double t, float flapMult)
		{
			if (!root) return;
			float flap = 0.55f * std::sin(static_cast<float>(t) * 4.6f * flapMult * 6.2831853f) + 0.22f;
			if (auto w = root->GetObjectByName("WingL")) w->local.rotate = RotYm(-flap);
			if (auto w = root->GetObjectByName("WingR")) w->local.rotate = RotYm(flap);
			if (auto sw = root->GetObjectByName("LumiSwirlSpin")) sw->local.rotate = RotZm(static_cast<float>(t) * 1.6f);
			for (int k = 0; k < 3; ++k)
				if (auto sp = root->GetObjectByName(std::format("Spark{}", k))) {
					float a = static_cast<float>(t) * 1.9f + 2.094f * k;
					float r = 7.5f + 1.5f * std::sin(static_cast<float>(t) * 2.3f + k);
					sp->local.translate = { r * std::cos(a), r * std::sin(a), 2.5f * std::sin(static_cast<float>(t) * 1.9f + k * 1.3f) };
				}
		}

		bool IsFairy(RE::Actor* a)
		{
			auto b = a ? a->GetActorBase() : nullptr;
			std::scoped_lock l(g_dLock);
			return b && g_d.fairyBase && b->GetFormID() == g_d.fairyBase->GetFormID();
		}

		void SpawnFreedLight(const RE::NiPoint3& at)
		{
			RE::TESBoundObject* lb;
			{
				std::scoped_lock l(g_dLock);
				lb = g_d.freedLight;
			}
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!lb || !pc) return;
			auto ref = pc->PlaceObjectAtMe(lb, false);
			if (!ref) return;
			ref->SetPosition(at);
			FreedRt f;
			f.h = ref->CreateRefHandle();
			f.pos = at;
			float a = static_cast<float>(Rng::Uniform() * 6.2831853);
			f.vel = { std::cos(a) * 60.0f, std::sin(a) * 60.0f, 90.0f };
			f.life = JNum(Sub("fairies"), "freedSeconds", 3.5);
			g_freed.push_back(f);
		}

		// ---- 11.12.2026 (user): Lumi's light pulses must be clearly VISIBLE. No new records: our warm gold glow orb (STAT
		// EE_NightOrb_Gold = vanilla billboard glow fxglowfillroundmid with own colour, no discs / rings) and the gold light
		// EE_NightOrbLight_Gold, placed and moved / scaled by the DLL: charge (Lumi brightens), bolt (bright head + a trail of fading
		// orbs, the light travels with it), impact (flash + sparks + soft chime), a bigger burst when her pulse breaks the stone.
		// Data: forest_progress.json darkstone.lumiFx (all optional), sounds Sound\Delicious\Fx\LumiPulse*.xwm (tools/make_lumi_chimes.py).
		struct FxRt
		{
			RE::ObjectRefHandle h;
			RE::NiPoint3        pos{}, vel{};
			double              t{ 0.0 }, life{ 0.5 };
			float               s0{ 1.0f }, s1{ 0.0f };
			int                 curve{ 0 };   // 0 linear s0 -> s1, 1 flash (fast rise to s1, slow fall), 2 grow (s0 -> s1, eased)
			float               grav{ 0.0f }, drag{ 0.0f };
			bool                anchor{ false };   // follows Lumi (charge glow)
			RE::TESBoundObject* base{ nullptr };   // 11.12. perf 2: placed by FxFrame within a per-frame budget (pending until then)
			float               placeScale{ 1.0f };
			bool                pending{ false };
		};
		struct BoltRt
		{
			RE::ObjectRefHandle head, light;
			RE::NiPoint3        from{}, to{};
			double              t{ 0.0 }, life{ 0.3 }, nextTrail{ 0.0 };
			float               scale{ 0.7f };
		};
		std::vector<FxRt>   g_fx;
		std::vector<BoltRt> g_bolts;
		RE::NiPoint3        g_lumiAnchor{};
		bool                g_lumiAnchorOk = false;

		const json& LumiFxCfg() { static const json e = json::object(); auto& d = Sub("darkstone"); auto it = d.find("lumiFx"); return it != d.end() && it->is_object() ? *it : e; }
		RE::TESBoundObject* FxForm(const char* key, const char* def)
		{
			auto f = EspIndex::Lookup(LumiFxCfg().value(key, std::string(def)));
			return f ? f->As<RE::TESBoundObject>() : nullptr;
		}
		// vanilla effect forms by form spec ("0x08C1AC~Skyrim.esm"): explosions for the pulse ring / impact (no damage, no enchantment)
		RE::TESBoundObject* FxSpec(const char* key, const char* def)
		{
			auto f = Config::ParseFormSpec(LumiFxCfg().value(key, std::string(def)));
			return f ? f->As<RE::TESBoundObject>() : nullptr;
		}
		RE::TESObjectREFR* FxPlace(RE::TESBoundObject* b, const RE::NiPoint3& at, float scale)
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!b || !pc) return nullptr;
			auto r = pc->PlaceObjectAtMe(b, false);
			if (!r) return nullptr;
			if (scale > 0.0f && std::abs(scale - 1.0f) > 0.01f) r->SetScale(scale);
			r->SetPosition(at);
			return r.get();
		}
		void FxRemove(RE::TESObjectREFR* r)
		{
			if (!r) return;
			r->Disable();
			r->SetDelete(true);
		}
		void FxSet(RE::TESObjectREFR* r, const RE::NiPoint3& p, float scale)
		{
			r->data.location = p;
			auto root = r->Get3D();
			if (!root) return;
			RE::NiPoint3 want = p;
			if (auto par = root->parent) want = par->world.Invert() * want;
			root->local.translate = want;
			if (scale >= 0.0f) root->local.scale = (std::max)(0.001f, scale);
			RE::NiUpdateData ud;
			root->Update(ud);
		}
		float DayMult(const RE::NiPoint3&)
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			return pc && !Config::IsNightForest(pc) ? static_cast<float>(JNum(LumiFxCfg(), "dayScale", 1.3)) : 1.0f;
		}
		void FxAdd(RE::TESBoundObject* b, const RE::NiPoint3& at, const RE::NiPoint3& vel, double life, float s0, float s1, int curve, float grav = 0.0f,
			float drag = 0.0f, bool anchor = false)
		{
			// 11.12. perf 2: a pulse asked for 40-90 temporary objects in ONE frame (PlaceObjectAtMe clones the 3D each time) - a visible
			// hitch. They are queued and placed by FxFrame, at most darkstone.lumiFx.placePerFrame (8) per frame; an effect starts when placed.
			if (!b) return;
			FxRt f;
			f.base = b;
			f.placeScale = curve == 1 ? 0.05f : (std::max)(0.05f, s0);
			f.pending = true;
			f.pos = at;
			f.vel = vel;
			f.life = life;
			f.s0 = s0;
			f.s1 = s1;
			f.curve = curve;
			f.grav = grav;
			f.drag = drag;
			f.anchor = anchor;
			g_fx.push_back(f);
		}

		void FxFrame(float dt)
		{
			for (auto it = g_bolts.begin(); it != g_bolts.end();) {
				it->t += dt;
				auto head = it->head.get();
				auto lt = it->light.get();
				if (it->t >= it->life) {
					FxRemove(head.get());
					FxRemove(lt.get());
					it = g_bolts.erase(it);
					continue;
				}
				double u = it->t / it->life;
				double e = u * u * (3.0 - 2.0 * u) * 0.35 + u * 0.65;   // quick start, a little easing
				RE::NiPoint3 p = it->from + (it->to - it->from) * static_cast<float>(e);
				p.z += static_cast<float>(std::sin(u * 3.14159) * JNum(LumiFxCfg(), "boltArc", 28.0));
				float flick = 1.0f + 0.12f * static_cast<float>(std::sin(it->t * 70.0));
				if (head) FxSet(head.get(), p, it->scale * flick);
				if (lt) FxSet(lt.get(), p, -1.0f);
				if (it->t >= it->nextTrail) {   // the visible beam: a trail of fading orbs behind the head
					it->nextTrail = it->t + JNum(LumiFxCfg(), "trailEvery", 0.045);
					if (auto orb = FxForm("trail", "EE_DIS_FreedFairyLight"))
						FxAdd(orb, p, {}, JNum(LumiFxCfg(), "trailLife", 0.3), it->scale * 0.7f, 0.0f, 0);
				}
				++it;
			}
			static int budgetCfg = -1;
			static double budgetAt = -100.0;
			if (Now() - budgetAt > 5.0) {
				budgetAt = Now();
				budgetCfg = (std::max)(1, LumiFxCfg().value("placePerFrame", 8));
			}
			int budget = budgetCfg;
			for (auto it = g_fx.begin(); it != g_fx.end();) {
				if (it->pending) {
					if (budget <= 0) {
						++it;
						continue;
					}
					--budget;
					it->pending = false;
					RE::NiPoint3 at = it->anchor && g_lumiAnchorOk ? g_lumiAnchor : it->pos;
					auto pr = FxPlace(it->base, at, it->placeScale);
					if (!pr) {
						it = g_fx.erase(it);
						continue;
					}
					it->h = pr->CreateRefHandle();
					it->pos = at;
				}
				it->t += dt;
				auto r = it->h.get();
				if (!r || it->t >= it->life) {
					if (r) FxRemove(r.get());
					it = g_fx.erase(it);
					continue;
				}
				if (it->anchor) {
					if (g_lumiAnchorOk) it->pos = g_lumiAnchor;
				} else {
					it->vel.z += it->grav * dt;
					if (it->drag > 0.0f) it->vel *= (std::max)(0.0f, 1.0f - it->drag * dt);
					it->pos += it->vel * dt;
				}
				float u = static_cast<float>(it->t / it->life), s;
				if (it->curve == 1) s = it->s1 * (u < 0.18f ? u / 0.18f : 1.0f - std::pow((u - 0.18f) / 0.82f, 0.8f));
				else if (it->curve == 2) s = it->s0 + (it->s1 - it->s0) * (u * u * (3.0f - 2.0f * u));
				else s = it->s0 + (it->s1 - it->s0) * u;
				FxSet(r.get(), it->pos, s);
				++it;
			}
		}

		void ImpactFx(const RE::NiPoint3& at, bool big)
		{
			auto& C = LumiFxCfg();
			auto orb = FxForm("orb", "EE_NightOrb_Gold");
			auto light = FxForm("light", "EE_NightOrbLight_Gold");
			float dm = DayMult(at);
			if (orb) {
				FxAdd(orb, at, {}, big ? 0.75 : 0.45, 0.0f, static_cast<float>(JNum(C, big ? "breakFlash" : "hitFlash", big ? 2.6 : 1.6)) * dm, 1);
				if (big) FxAdd(orb, at, {}, 1.4, 0.0f, 1.3f * dm, 1);
				int n = big ? C.value("breakSparks", 26) : C.value("hitSparks", 12);
				for (int k = 0; k < n; ++k) {
					float a = static_cast<float>(Rng::Uniform() * 6.2831853);
					float sp = static_cast<float>((big ? 220.0 : 140.0) + Rng::Uniform() * (big ? 260.0 : 170.0));
					RE::NiPoint3 v{ std::cos(a) * sp, std::sin(a) * sp, static_cast<float>(80.0 + Rng::Uniform() * (big ? 260.0 : 160.0)) };
					FxAdd(orb, at, v, 0.5 + Rng::Uniform() * 0.45, (big ? 0.32f : 0.26f) * dm, 0.0f, 0, -480.0f, 1.6f);
				}
				if (big)
					for (int k = 0; k < 10; ++k) {   // slow rising motes after the break
						float a = static_cast<float>(Rng::Uniform() * 6.2831853), rr = static_cast<float>(Rng::Uniform() * 60.0);
						RE::NiPoint3 p{ at.x + std::cos(a) * rr, at.y + std::sin(a) * rr, at.z - 40.0f };
						FxAdd(orb, p, { std::cos(a) * 15.0f, std::sin(a) * 15.0f, static_cast<float>(55.0 + Rng::Uniform() * 70.0) }, 1.4 + Rng::Uniform() * 0.7, 0.24f * dm, 0.0f, 0);
					}
			}
			if (light) FxAdd(light, at, {}, big ? 0.95 : 0.5, 1.0f, 1.0f, 0);

			Story::PlaySfx(C.value(big ? "breakSound" : "hitSound", std::string(big ? "Sound\\Delicious\\Fx\\LumiPulseBreak01.xwm" : "Sound\\Delicious\\Fx\\LumiPulseChime01.xwm")),
				at, static_cast<float>(JNum(C, "volume", 0.8)));
		}

		// darkness bursts off, a small light flies away; dust only for a defeated fairy (not when its crystal broke)
		void CleanseFairy(RE::Actor* a, bool dust)
		{
			if (!a) return;
			auto id = a->GetFormID();
			static std::unordered_map<RE::FormID, double> done;   // death event + hit + tick may all report the same fairy (ids get reused later)
			if (auto it = done.find(id); it != done.end() && Now() - it->second < 10.0) return;
			done[id] = Now();
			g_fairies.erase(id);
			RE::NiPoint3 at = a->GetPosition();
			at.z += 100.0f;
			if (auto root = a->Get3D())
				if (auto n = root->GetObjectByName("Witchlight Body Lag")) at = n->world.translate;
			RE::TESBoundObject* burst;
			{
				std::scoped_lock l(g_dLock);
				burst = g_d.burst;
			}
			if (burst)
				if (auto b = a->PlaceObjectAtMe(burst, false)) b->SetPosition(at);
			SpawnFreedLight(at);
			if (dust) FairyVoice("free", at);
			// nothing may stay in the air: the body (and its art) is hidden at once, the reference removed a moment later
			if (auto root = a->Get3D()) root->GetFlags().set(RE::NiAVObject::Flag::kHidden);
			RE::ObjectRefHandle h = a->CreateRefHandle();
			std::thread([h]() {
				std::this_thread::sleep_for(std::chrono::milliseconds(150));
				SafeTask("fairy remove", [h]() {
					if (auto r = h.get()) {
						r->Disable();
						r->SetDelete(true);
					}
				});
			}).detach();
			auto& fy = Sub("fairies");
			std::string gain;
			if (dust) {
				// 10.12. user: like Skyrim's ghosts - the fairy dissolves, a small shimmering heap stays on the GROUND (activate = Fairy Dust)
				auto dd = fy.value("dust", json::object());
				RE::TESBoundObject* pile;
				{
					std::scoped_lock l(g_dLock);
					pile = g_d.dustPile;
				}
				if (pile && Rng::Chance(JNum(dd, "chance", 0.3))) {
					RE::NiPoint3 g{ at.x, at.y, a->GetPositionZ() };
					float h = 0.0f;
					if (auto tes = RE::TES::GetSingleton(); tes && tes->GetLandHeight({ at.x, at.y, at.z + 50.0f }, h)) g.z = h;
					if (auto r = a->PlaceObjectAtMe(pile, false)) {
						r->SetPosition(g);
						g_piles.push_back({ r->CreateRefHandle(), Now() });
						gain = "pile";
					}
				}
				Game::Notify(fy.value("messages", json::object()).value("freed", std::string("Fairy freed.")));
			}
			Story::Emit("EV_FAIRY_FREED", { { "dust", !gain.empty() }, { "defeated", dust } });
			logger::info("forest progress: fairy {:08X} cleansed ({}){}", id, dust ? "defeated" : "crystal broken", gain.empty() ? "" : " -> " + gain);
		}

		void RemoveAllFairies(const char* why)
		{
			int n = 0;
			for (auto& [id, f] : g_fairies)
				if (auto r = f.h.get()) {
					r->Disable();
					r->SetDelete(true);
					++n;
				}
			g_fairies.clear();
			g_stoneNext.clear();
			for (auto& p : g_piles)
				if (auto r = p.h.get()) {
					r->Disable();
					r->SetDelete(true);
				}
			g_piles.clear();
		g_ash.clear();
			if (n) logger::info("forest progress: {} corrupted fairie(s) removed ({})", n, why);
		}

		void FairyTick()
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			auto tes = RE::TES::GetSingleton();
			RE::TESNPC* base;
			{
				std::scoped_lock l(g_dLock);
				base = g_d.fairyBase;
			}
			if (!pc || !tes || !base) return;
			if (!Config::IsNightForest(pc)) {
				if (!g_fairies.empty() || !g_piles.empty()) RemoveAllFairies("player left the night forest");
				return;
			}
			auto& fy = Sub("fairies");
			if (!fy.value("enabled", true)) return;
			// adopt fairies we do not know (e.g. after loading a save) and count the living ones per monolith
			if (auto pl = RE::ProcessLists::GetSingleton())
				for (auto& h : pl->highActorHandles) {
					auto a = h.get();
					if (!a || a->IsDead() || a->IsDisabled() || !IsFairy(a.get())) continue;
					if (!g_fairies.contains(a->GetFormID())) {
						FairyRt f;
						f.h = a->CreateRefHandle();
						f.born = Now();
						f.home = a->GetPosition();
						g_fairies[a->GetFormID()] = f;
					}
				}
			std::map<RE::FormID, int> alive;
			std::vector<RE::Actor*>  deadNow, deadByOthers;
			bool                     byPlayer = PlayerAttackedRecently(fy);
			for (auto it = g_fairies.begin(); it != g_fairies.end();) {
				auto r = it->second.h.get();
				auto a = r ? r->As<RE::Actor>() : nullptr;
				if (a && !a->IsDisabled() && (a->IsDead() || a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth) <= 0.0f)) {   // AI off: no 'dead' event
					if (byPlayer) deadNow.push_back(a);
					else if (a->IsDead()) deadByOthers.push_back(a);   // killed by other fairies' spells: no dust
					else {
						auto avo = a->AsActorValueOwner();
						DisAV::Restore(avo, RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, -avo->GetActorValue(RE::ActorValue::kHealth) + 1.0f +
							(std::max)(0.0f, it->second.lastHp));
						it->second.lastHp = avo->GetActorValue(RE::ActorValue::kHealth);
						logger::info("forest progress: fairy {:08X} at 0 health without a player attack - healed back (friendly fire)", a->GetFormID());
						++alive[it->second.stone];
						++it;
						continue;
					}
					++it;
					continue;
				}
				if (a && !a->IsDisabled()) {   // 10.12. test: no TESHitEvent for AI-off fairies -> every health drop = one hit
					float hp = a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth);
					auto& f = it->second;
					if (f.lastHp >= 0.0f && hp < f.lastHp - 0.5f && !byPlayer) {   // another fairy's spell: heal back, does not count
						DisAV::Restore(a->AsActorValueOwner(), RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, f.lastHp - hp);
						logger::info("forest progress: fairy {:08X} lost {:.0f} health without a player attack - ignored (friendly fire)", a->GetFormID(), f.lastHp - hp);
						hp = a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth);
					} else if (f.lastHp >= 0.0f && hp < f.lastHp - 0.5f) {
						++f.hits;
						logger::info("forest progress: fairy {:08X} hurt ({} / {}, health {:.0f})", a->GetFormID(), f.hits, fy.value("hitsToFree", 3), hp);
						if (f.hits >= fy.value("hitsToFree", 3)) {
							deadNow.push_back(a);
							++it;
							continue;
						}
						FairyVoice("hurt", a->GetPosition());
					}
					f.lastHp = hp;
				}
				if (!a || a->IsDisabled()) {
					it = g_fairies.erase(it);
					continue;
				}
				++alive[it->second.stone];
				++it;
			}
			for (auto d : deadNow) CleanseFairy(d, true);
			for (auto d : deadByOthers) CleanseFairy(d, false);
			// heaps: removed after pileSeconds or when the player leaves the night forest (FairyTick returns early there: see RemoveAllFairies)
			for (auto it = g_piles.begin(); it != g_piles.end();) {
				auto r = it->h.get();
				if (!r || r->IsDisabled() || Now() - it->born > JNum(fy, "pileSeconds", 600.0)) {
					if (r) {
						r->Disable();
						r->SetDelete(true);
					}
					it = g_piles.erase(it);
				} else
					++it;
			}
			int total = static_cast<int>(g_fairies.size());
			int perStone = fy.value("perStone", 2), maxAlive = fy.value("maxAlive", 6);
			float radius = static_cast<float>(JNum(fy, "radius", 3500.0));
			auto cd = fy.value("cooldownSec", json::array({ 25.0, 45.0 }));
			auto fd = fy.value("firstDelaySec", json::array({ 3.0, 9.0 }));
			auto& st = State::Get();
			std::set<RE::FormID> standing;
			const auto ppos = pc->GetPosition();
			// 15.12. user: in the night forest almost every dark stone has fairies around it - pass 0 gives every stone its first
			// fairy, pass 1 fills up to perStone (maxAlive stays the overall cap)
			for (int pass = 0; pass < 2; ++pass)
			ForCachedStones([&](RE::TESObjectREFR* r, const std::string& key) {   // 11.12.: cached stones instead of a reference scan
				if (r->IsDisabled() || !r->Get3D() || r->GetPosition().GetDistance(ppos) > radius) return;
				if (key.empty() || key[0] != 'n') return;
				auto sid = r->GetFormID();
				{
					std::scoped_lock l(st.lock);
					if (Bosses::OwnsRef(sid) && !Bosses::IsSummonStone(sid)) return;   // shield crystals
					bool wild = WildRef(st) == sid || Bosses::IsSummonStone(sid);   // C2b: corrupted monolith after the witch / Nightshade's monoliths
					if (!wild && ((!Open(st, key) && !fy.value("debugIgnoreSeal", false)) || Cleansed(st, key)))
						return;  // remnants release no fairies
				}
				standing.insert(sid);
				auto it = g_stoneNext.find(sid);
				if (it == g_stoneNext.end()) {
					if (pass == 1) return;
					g_stoneNext[sid] = Now() + JIdx(fd, 0, 3.0) + Rng::Uniform() * (JIdx(fd, 1, 9.0) - JIdx(fd, 0, 3.0));
					return;
				}
				if (Now() < it->second || alive[sid] >= (pass == 0 ? 1 : perStone) || total >= maxAlive) return;
				auto ref = r->PlaceObjectAtMe(base, false);
				auto a = ref ? ref->As<RE::Actor>() : nullptr;
				if (!a) return;
				float ang = static_cast<float>(Rng::Uniform() * 6.2831853), d = static_cast<float>(JNum(fy, "spawnDist", 170.0));
				auto  p = r->GetPosition();
				a->SetPosition({ p.x + std::cos(ang) * d, p.y + std::sin(ang) * d, p.z + static_cast<float>(JNum(fy, "spawnDz", 20.0)) }, true);
				FairyRt f;
				f.h = a->CreateRefHandle();
				f.stone = sid;
				f.born = Now();
				f.nextCast = Now() + 2.0 + Rng::Uniform() * 2.0;
				f.home = p;
				g_fairies[a->GetFormID()] = f;
				++alive[sid];
				++total;
				it->second = Now() + JIdx(cd, 0, 25.0) + Rng::Uniform() * (JIdx(cd, 1, 45.0) - JIdx(cd, 0, 25.0));
				Story::Emit("EV_FAIRY_SPAWN", { { "zone", key } });
				if (a->GetPosition().GetDistance(pc->GetPosition()) < JNum(fy, "aggroRange", 3500.0)) {
					g_fairies[a->GetFormID()].noticed = true;
					FairyVoice("spot", a->GetPosition());
				}
				logger::info("forest progress: monolith {:08X} ({}) released corrupted fairy {:08X} ({} alive)", sid, key, a->GetFormID(), total);
				return;
			});
			// a broken crystal frees the fairies it released (no dust)
			std::vector<RE::Actor*> freeNow;
			for (auto& [id, f] : g_fairies) {
				if (!f.stone) continue;
				auto s = RE::TESForm::LookupByID<RE::TESObjectREFR>(f.stone);
				if (!s || s->IsDisabled())
					if (auto r = f.h.get(); r && r->As<RE::Actor>()) freeNow.push_back(r->As<RE::Actor>());
			}
			for (auto a : freeNow) CleanseFairy(a, false);
			// spells: shock bolt / ice spike at the player while in combat and in sight
			std::vector<std::pair<RE::SpellItem*, float>> spells;
			{
				std::scoped_lock l(g_dLock);
				for (auto sp : g_d.fairySpells) spells.emplace_back(sp, 0.0f);
			}
			auto sj = fy.value("spells", json::array());
			for (size_t k = 0; k < spells.size() && k < sj.size(); ++k) spells[k].second = static_cast<float>(JNum(sj[k], "magnitude", 0.0));
			auto ce = fy.value("castEverySec", json::array({ 2.5, 4.5 }));
			float range = static_cast<float>(JNum(fy, "castRange", 2200.0));
			for (auto& [id, f] : g_fairies) {
				auto r = f.h.get();
				auto a = r ? r->As<RE::Actor>() : nullptr;
				if (!a || spells.empty() || Now() < f.nextCast) continue;
				f.nextCast = Now() + JIdx(ce, 0, 2.5) + Rng::Uniform() * (JIdx(ce, 1, 4.5) - JIdx(ce, 0, 2.5));
				if (a->IsDead() || pc->IsDead() || a->GetPosition().GetDistance(pc->GetPosition()) > range) continue;  // AI is off: the DLL decides
				bool unused = false;
				if (!a->HasLineOfSight(pc, unused)) continue;
				auto& [sp, mag] = spells[Rng::Range(0, static_cast<int>(spells.size()) - 1)];
				// 15.12. user: the bolts must visibly come FROM the fairy - launched at the visible body (DarkFairyRoot), aimed at the chest
				RE::NiPoint3 from = a->GetPosition();
				bool         atBody = false;
				if (auto root = a->Get3D()) {
					// 15.12. test: DarkFairyRoot's world position can still be (0,0,0) here -> use it only when it is really at the fairy
					from = root->world.translate;
					atBody = from.GetDistance(a->GetPosition()) < 300.0f;
					if (!atBody) from = a->GetPosition();
					from.z += 100.0f;   // like CleanseFairy: the visible body floats ~100 above the actor position
					from.z += static_cast<float>(JNum(fy, "castDz", 0.0));
					if (Now() - f.visAt < 1.0) from = f.vis;   // the fairy as it is drawn (Frame)
					atBody = true;
				}
				auto spell = sp ? sp->As<RE::SpellItem>() : nullptr;
				if (atBody && spell) {
					RE::NiPoint3 to = pc->GetPosition();
					to.z += pc->GetHeight() * 0.6f;
					auto  d = to - from;
					float hd = std::sqrt(d.x * d.x + d.y * d.y);
					RE::Projectile::ProjectileRot rot{ -std::atan2(d.z, (std::max)(hd, 1.0f)), std::atan2(d.x, d.y) };
					RE::Projectile::LaunchData ld(a, from, rot, spell);
					ld.castingSource = RE::MagicSystem::CastingSource::kInstant;
					ld.desiredTarget = pc;
					ld.parentCell = a->GetParentCell();
					if (auto ef = spell->GetCostliestEffectItem(); ef && mag > 0.0f && ef->effectItem.magnitude > 0.0f)
						ld.power = mag / ef->effectItem.magnitude;   // fairies.spells[].magnitude
					RE::ProjectileHandle ph;
					RE::Projectile::Launch(&ph, ld);
					auto ap = a->GetPosition();
					logger::info("forest progress: fairy {:08X} casts {:08X} from its body ({:.0f},{:.0f},{:.0f}; vis {} under '{}'; dist to actor {:.0f}; actor {:.0f},{:.0f},{:.0f}) power {:.2f} -> {}",
						a->GetFormID(), spell->GetFormID(), from.x, from.y, from.z, Now() - f.visAt < 1.0 ? "yes" : "no", f.visParent, from.GetDistance(ap), ap.x, ap.y, ap.z, ld.power, ph ? "launched" : "FAILED");
					FairyVoice("atk", from);
				} else if (auto mc = a->GetMagicCaster(RE::MagicSystem::CastingSource::kInstant)) {
					mc->CastSpellImmediate(sp, false, pc, 1.0f, false, mag, a);
					FairyVoice("atk", a->GetPosition());
				}
			}
			// a fairy that comes close for the first time notices the player (spot line, global cooldown)
			for (auto& [id, f] : g_fairies) {
				if (f.noticed) continue;
				auto r = f.h.get();
				if (!r || r->GetPosition().GetDistance(pc->GetPosition()) > JNum(fy, "noticeRange", 1500.0)) continue;
				f.noticed = true;
				FairyVoice("spot", r->GetPosition());
			}
		}

		// every frame: fairy art upright + wings, freed lights fly off
		void FairyFrame(float dt)
		{
			dt = std::clamp(dt, 0.0f, 0.1f);
			if (!g_fairies.empty()) TrackPlayerAttack();
			for (auto& [id, f] : g_fairies) {
				auto r = f.h.get();
				auto a = r ? r->As<RE::Actor>() : nullptr;
				if (!a) continue;
				auto root = a->Get3D();
				if (!root) {
					f.artOn = nullptr;
					continue;
				}
				if (f.artOn != root) {
					RE::BGSArtObject* art;
					{
						std::scoped_lock l(g_dLock);
						art = g_d.fairyArt;
					}
					if (art) a->ApplyArtObject(art, -1.0f);
					RE::TESEffectShader* gs;
					{
						std::scoped_lock l(g_dLock);
						gs = g_d.shader;
					}
					if (gs && Sub("fairies").value("ghostShader", true)) a->ApplyEffectShader(gs, -1.0f);   // same violet ghost effect as the spirits
					f.artOn = root;
				}
				f.t += dt;
				// 10.12. live test: the witchlight AI never engaged - the DLL flies them (AI off): erratic hops around the player inside
				// aggroRange, slow drifting around their monolith otherwise. Hard to hit: new goal every 0.6-1.6 s, fast.
				if (!f.aiOff) {
					a->EnableAI(false);
					f.aiOff = true;
				}
				if (!a->IsDead()) {
					auto& fy = Sub("fairies");
					auto  pc = RE::PlayerCharacter::GetSingleton();
					auto  me = a->GetPosition();
					bool  hunt = pc && me.GetDistance(pc->GetPosition()) < JNum(fy, "aggroRange", 2600.0);
					if (Now() >= f.nextGoal || (f.goal - me).Length() < 25.0f) {
						float ang = static_cast<float>(Rng::Uniform() * 6.2831853);
						if (hunt) {
							auto  pp = pc->GetPosition();
							float r = 220.0f + static_cast<float>(Rng::Uniform()) * 320.0f;
							f.goal = { pp.x + std::cos(ang) * r, pp.y + std::sin(ang) * r, pp.z + 20.0f + static_cast<float>(Rng::Uniform()) * 140.0f };
							f.nextGoal = Now() + 0.6 + Rng::Uniform();
						} else {
							float r = 120.0f + static_cast<float>(Rng::Uniform()) * 260.0f;
							f.goal = { f.home.x + std::cos(ang) * r, f.home.y + std::sin(ang) * r, f.home.z + 10.0f + static_cast<float>(Rng::Uniform()) * 120.0f };
							f.nextGoal = Now() + 1.5 + Rng::Uniform() * 2.0;
						}
					}
					auto  dv = f.goal - me;
					float dist = dv.Length();
					float sp = static_cast<float>(JNum(fy, hunt ? "flySpeed" : "idleSpeed", hunt ? 380.0 : 140.0));
					if (dist > 1.0f) {
						auto step = dv * ((std::min)(dist, sp * dt) / dist);
						step.z += std::sin(static_cast<float>(f.t) * 7.0f) * 25.0f * dt;   // flutter
						a->SetPosition(me + step, true);
					}
					if (hunt) {
						auto d2 = pc->GetPosition() - me;
						a->SetAngle({ 0.0f, 0.0f, std::atan2(d2.x, d2.y) });
					}
				}
				// 15.12. test: with AI off the game does not move the actor's 3D any more - the visible fairy stayed at its spawn point
				// while the (invisible) actor flew around and cast. Move the 3D with the actor every frame.
				if (root->world.translate.GetDistance(a->GetPosition()) > 1.0f) {
					a->Update3DPosition(true);
					if (root->world.translate.GetDistance(a->GetPosition()) > 1.0f) {
						root->local.translate = a->GetPosition();
						RE::NiUpdateData rud;
						root->Update(rud);
					}
				}
				auto fr = root->GetObjectByName("DarkFairyRoot");
				if (!fr) continue;
				if (auto par = fr->parent) fr->local.rotate = par->world.rotate.Transpose() * RotZm(a->GetAngleZ());
				AnimateFairy(fr, f.t, a->IsInCombat() ? 1.4f : 1.0f);
				RE::NiUpdateData ud;
				fr->Update(ud);
				if (fr->world.translate.Length() > 1.0f) {
					f.vis = fr->world.translate;
					f.visAt = Now();
					f.visParent = fr->parent ? fr->parent->name.c_str() : "";
				}
			}
			for (auto it = g_freed.begin(); it != g_freed.end();) {
				it->t += dt;
				auto r = it->h.get();
				if (!r || it->t > it->life) {
					if (r) {
						r->Disable();
						r->SetDelete(true);
					}
					it = g_freed.erase(it);
					continue;
				}
				it->vel.z += 60.0f * dt;
				it->pos += it->vel * dt;
				r->data.location = it->pos;
				if (auto root = r->Get3D()) {
					RE::NiPoint3 want = it->pos;
					if (auto par = root->parent) want = par->world.Invert() * want;
					root->local.translate = want;
					float fade = static_cast<float>((std::max)(0.0, 1.0 - it->t / it->life));
					root->local.scale = 0.4f + 0.6f * fade;
					AnimateFairy(root, it->t, 1.8f);
					RE::NiUpdateData ud;
					root->Update(ud);
				}
				++it;
			}
		}

		// soft dark haze at every loaded dark stone (10.12. live tests: no discs / rings in the stone mesh, art objects on activators did not
		// show): a temporary MSTT (forest_progress.json darkstone.hazeForm, the small dark fog cloud) placed at the stone.
		// 11.12. performance fix: placed ONCE per stone and kept (it lives in the stone's cell and unloads / reloads with it) - before,
		// it was removed whenever the stone's 3D unloaded or the stone was > 7000 away and placed again on the way back (churn while
		// walking). Removed only when the stone is broken / disabled / deleted, or when the player leaves the forest. New clouds are
		// placed a few per tick (darkstone.hazePerTick, 2), never as a burst on cell load.
		std::unordered_map<RE::FormID, RE::ObjectRefHandle> g_hazed;
		void RemoveHaze(RE::FormID stone)
		{
			auto it = g_hazed.find(stone);
			if (it == g_hazed.end()) return;
			if (auto r = it->second.get()) {
				g_hazedIds.erase(r->GetFormID());
				r->Disable();
				r->SetDelete(true);
			}
			g_hazed.erase(it);
		}
		void HazeTick()
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			RE::TESBoundObject* hz;
			{
				std::scoped_lock l(g_dLock);
				hz = g_d.hazeForm;
			}
			if (!pc || !hz) return;
			if (!Config::IsInForest(pc)) {
				if (!g_hazed.empty()) {
					std::vector<RE::FormID> all;
					for (auto& [sid, h] : g_hazed) all.push_back(sid);
					for (auto sid : all) RemoveHaze(sid);
				}
				g_hazedIds.clear();
				return;
			}
			// stones that are gone: their haze goes
			std::vector<RE::FormID> gone;
			for (auto& [sid, h] : g_hazed) {
				auto s = RE::TESForm::LookupByID<RE::TESObjectREFR>(sid);
				if (!s || s->IsDisabled() || s->IsDeleted() || s->GetWorldspace() != pc->GetWorldspace() || !h.get()) gone.push_back(sid);
			}
			for (auto sid : gone) RemoveHaze(sid);
			// saved clouds of an earlier session (found by the cell scans of the stone cache)
			{
				std::scoped_lock l(g_scLock);
				for (int k = 0; k < 6 && !g_hazeOrphans.empty(); ++k) {
					if (auto r = g_hazeOrphans.back().get(); r && !g_hazedIds.contains(r->GetFormID())) {
						r->Disable();
						r->SetDelete(true);
					}
					g_hazeOrphans.pop_back();
				}
			}
			// new clouds for loaded stones within 7000, a few per tick
			int        budget = static_cast<int>(JNum(Sub("darkstone"), "hazePerTick", 2.0));
			const auto ppos = pc->GetPosition();
			ForCachedStones([&](RE::TESObjectREFR* r, const std::string&) {
				if (budget <= 0 || r->IsDisabled() || !r->Get3D() || g_hazed.contains(r->GetFormID()) || r->GetPosition().GetDistance(ppos) > 7000.0f) return;
				if (auto f = r->PlaceObjectAtMe(hz, false)) {
					g_hazed[r->GetFormID()] = f->CreateRefHandle();
					g_hazedIds.insert(f->GetFormID());
					--budget;
				}
			});
		}

		// ------------------------------------------------------------------------------------------- black zone fog (10.12.2026)
		// per zone one persistent enable parent EE_ZoneFogParent_<zone> (patch_fairyfog.py); its fog refs (MSTT EE_ZoneFogLow /
		// EE_ZoneFogWisp) show while the zone is open and still corrupted
		void FogTick()
		{
			// 11.12. perf 2: outside the forests every 10 s instead of every second (the fog parents only matter there)
			static double fogAt = -100.0;
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!(pc && Config::IsInForest(pc)) && Now() - fogAt < 10.0) return;
			fogAt = Now();
			auto& st = State::Get();
			{   // 19.12.: warden's camp (patch_waldhuette.py) - enable parent EE_ForestUpg_wardens_hut shows tent, bedroll and fire pit once the upgrade is bought
				static auto* hut = [] { auto f = EspIndex::Lookup("EE_ForestUpg_wardens_hut"); return f ? f->As<RE::TESObjectREFR>() : nullptr; }();
				if (hut) {
					bool want;
					{
						std::scoped_lock l(st.lock);
						want = st.upgrades.contains("wardens_hut");
					}
					if (want && hut->IsDisabled()) hut->Enable(false);
					else if (!want && !hut->IsDisabled()) hut->Disable();
				}
			}
			for (auto& z : g_d.zones) {
				auto key = z.value("key", std::string());
				auto f = EspIndex::Lookup("EE_ZoneFogParent_" + key);
				auto r = f ? f->As<RE::TESObjectREFR>() : nullptr;
				if (!r) continue;
				bool want;
				{
					std::scoped_lock l(st.lock);
					want = Open(st, key) && !Cleansed(st, key);
				}
				if (want && r->IsDisabled()) r->Enable(false);
				else if (!want && !r->IsDisabled()) r->Disable();
			}
		}

		// ------------------------------------------------------------------------------------------- HUD bar
		std::string g_lastHud;
		void HudTick()
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			json m{ { "visible", false } };
			if (pc && g_d.ok && Config::IsInForest(pc)) {
				auto key = KeyOf(pc);
				auto z = Zone(key);
				if (z) {
					auto& st = State::Get();
					std::scoped_lock l(st.lock);
					int  need = StonesNeeded(key), done = (std::min)(Stones(st, key), need);
					bool open = Open(st, key), clean = Cleansed(st, key);
					int  pct = clean ? 0 : (std::max)(done >= need ? 15 : 0, static_cast<int>(std::round(100.0 * (need - done) / need)));   // roots broken, witch alive: 15 %
					m = { { "visible", true }, { "zone", z->value("name", key) },
						{ "pct", pct }, { "done", done }, { "need", need },
						{ "state", !open ? "sealed" : clean ? "cleansed" : "corrupted" }, { "hud", Sub("hud") } };
				}
			}
			auto s = m.dump();
			if (s == g_lastHud) return;
			g_lastHud = s;
			StoryUI::Corruption(m);
		}

		// ------------------------------------------------------------------------------------------- visits
		std::string g_lastWorld;
		double      g_returnAt = -1.0;
		json        g_returnDetail;
		void VisitTick()
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pc) return;
			std::string w = Config::IsInForest(pc) ? "forest" : "other";
			if (w == "other") {
				if (auto ws = pc->GetWorldspace(); ws && ws->GetFormEditorID() && Lower(ws->GetFormEditorID()) == "ee_gardenworld") w = "garden";
			}
			if (w != g_lastWorld) {
				if (g_lastWorld == "forest" && w == "garden") {
					std::string kind = g_visit.cleansed ? "cleansed" : g_visit.stones >= 3 ? "stones3" : g_visit.stones > 0 ? "stones" : g_visit.kills > 0 ? "kills" : "plain";
					g_returnDetail = { { "kind", kind }, { "stones", g_visit.stones }, { "kills", g_visit.kills } };
					g_returnAt = Now() + 4.0;   // Thornvale's 3D must be loaded for his comment
				}
				if (w == "forest" && g_lastWorld != "forest") {
					g_visit = {};
					g_sweep = true;
					g_fastSweepUntil = Now() + 20.0;
				}
				g_lastWorld = w;
			}
			if (g_returnAt > 0 && Now() >= g_returnAt) {
				g_returnAt = -1.0;
				Story::Emit("EV_RETURN_FOREST", g_returnDetail);
			}
		}

		// runde 4 (user): the tutorial gate kept the forest free of spirits (RSF rolled none where the corrupt global was 0, the ones
		// already spawned were disabled). Once the tutorial is finished or skipped, the Spirits subprofile of each forest is rolled
		// again ONCE (co-save flag per forest) a few seconds after the player is in that forest (profile active) - RSF
		// SpawnSubProfile (global Papyrus native of RandomSpawnFramework, dispatched on the VM; no-op without RSF).
		void TutorialSpiritRespawn()
		{
			static double inSince = -1.0;
			static bool   lastNight = false;
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!pc || Story::TutorialSpiritGate() != 0 || !Config::IsInForest(pc)) {
				inSince = -1.0;
				return;
			}
			bool night = Config::IsNightForest(pc);
			if (inSince < 0.0 || night != lastNight) {
				inSince = Now();
				lastNight = night;
				return;
			}
			if (Now() - inSince < 5.0) return;
			// 20.12.2026: ohne RSF existiert das Skript RandomSpawnFramework nicht - DispatchStaticCall darauf stuerzte im reinen
			// 1.5.97 beim zweiten Versuch ab (SkyrimSE+125AC81, Nachtwald). Nur aufrufen, wenn die RSF-DLL geladen ist.
			static const bool rsf = ::GetModuleHandleW(L"RandomSpawnFramework.dll") != nullptr;
			if (!rsf) {
				static bool told = false;
				if (!told) { told = true; logger::warn("forest progress: Random Spawn Framework not installed - spirits are not rolled"); }
				return;
			}
			const char* key = night ? "tutSpiritRespawnNight" : "tutSpiritRespawnDay";
			{
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				if (st.flags.value(key, false)) return;
				st.flags[key] = true;
				st.Touch();
			}
			auto vm = RE::SkyrimVM::GetSingleton();
			if (!vm || !DisAV::VMImpl(vm)) return;
			std::string prof = night ? "DeliciousNightForest" : "DeliciousForest";
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
			auto args = RE::MakeFunctionArguments(RE::BSFixedString(prof), RE::BSFixedString("Spirits"));
			bool ok = DisAV::VMImpl(vm)->DispatchStaticCall("RandomSpawnFramework"sv, "SpawnSubProfile"sv, args, cb);
			logger::info("forest progress: tutorial over - spirits of {} rolled again (RSF SpawnSubProfile {})", prof, ok ? "dispatched" : "not available");
		}

		// ------------------------------------------------------------------------------------------- ticker
		std::atomic_bool g_loaded{ false }, g_pending{ false };
		double           g_nextSweep = 0.0, g_nextSlow = 0.0;
		std::mutex       g_statusLock;
		std::string      g_status;

		void Tick()
		{
			if (!g_loaded || !g_d.ok) return;
			Perf::Scope all("forest.tick");
			{ Perf::Scope p("forest.visit"); VisitTick(); }
			{ Perf::Scope p("forest.hud"); HudTick(); }
			{ Perf::Scope p("forest.cache"); CacheTick(Now() < g_fastSweepUntil); }
			if (Now() >= g_nextSlow) {
				g_nextSlow = Now() + 1.0;
				{
					// 10.12.2026: tutorial gate changed (started / finished / switched off / game loaded) -> corrupt globals again
					static int lastGate = -2;
					int gate = Story::TutorialSpiritGate();
					if (gate != lastGate) {
						lastGate = gate;
						Resync();
						logger::info("forest progress: tutorial spirit gate {} (bit0 running, bit1 unfinished) -> corrupt globals synced", gate);
					}
				}
				TutorialSpiritRespawn();   // runde 4
				{ Perf::Scope p("forest.spirit"); SpiritTick(); }
				{ Perf::Scope p("forest.beasts"); StoneBeastTick(); }
				{ Perf::Scope p("forest.fairy"); FairyTick(); }
				{ Perf::Scope p("forest.fog"); FogTick(); }
				{ Perf::Scope p("forest.haze"); HazeTick(); }
				{ Perf::Scope p("forest.ash"); AshTick(); }
				{ Perf::Scope p("forest.wild"); WildTick(); }
			}
			{ Perf::Scope p("bosses.tick"); Bosses::Tick(); }   // C2b: guardian encounters (2 Hz; the moves run in Bosses::Frame)
			if (g_sweep.exchange(false) || Now() >= g_nextSweep) {
				g_nextSweep = Now() + (Now() < g_fastSweepUntil ? 1.0 : 6.0);
				Perf::Scope p("forest.sweep");
				Sweep();
			}
		}

		void StartTicker()
		{
			static std::atomic_bool started{ false };
			if (started.exchange(true)) return;
			std::thread([] {
				for (;;) {
					Area::WaitOurs();   // 18.12.2026: forest, spirits, guardians only in the Delicious area
					std::this_thread::sleep_for(std::chrono::milliseconds(500));
					if (!g_loaded || !Area::Ours() || g_pending.exchange(true)) continue;
					SKSE::GetTaskInterface()->AddTask([] {
						g_pending = false;
						try {
							Tick();
						} catch (const std::exception& e) {
							static int n = 0;
							if (n++ < 20) logger::error("forest progress tick failed: {}", e.what());
						}
					});
				}
			}).detach();
		}

		// ------------------------------------------------------------------------------------------- event sinks
		class Sinks : public RE::BSTEventSink<RE::TESHitEvent>, public RE::BSTEventSink<RE::TESDeathEvent>, public RE::BSTEventSink<RE::TESActivateEvent>,
		              public RE::BSTEventSink<RE::TESObjectLoadedEvent>, public RE::BSTEventSink<RE::TESCellAttachDetachEvent>
		{
		public:
			// 11.12. stone cache: refs whose 3D loads / whose cell attaches are checked by CacheTick (only queued here: cheap, any thread)
			RE::BSEventNotifyControl ProcessEvent(const RE::TESObjectLoadedEvent* e, RE::BSTEventSource<RE::TESObjectLoadedEvent>*) override
			{
				if (e && e->loaded && g_cacheWorld.load()) QueueRef(e->formID);
				return RE::BSEventNotifyControl::kContinue;
			}
			RE::BSEventNotifyControl ProcessEvent(const RE::TESCellAttachDetachEvent* e, RE::BSTEventSource<RE::TESCellAttachDetachEvent>*) override
			{
				if (e && e->attached && e->reference && g_cacheWorld.load()) QueueRef(e->reference->GetFormID());
				return RE::BSEventNotifyControl::kContinue;
			}
			// fairy dust heap: take it -> Fairy Dust booked into the pantry (virtual), heap gone
			RE::BSEventNotifyControl ProcessEvent(const RE::TESActivateEvent* e, RE::BSTEventSource<RE::TESActivateEvent>*) override
			{
				if (!e || !e->objectActivated || !e->actionRef || e->actionRef.get() != RE::PlayerCharacter::GetSingleton()) return RE::BSEventNotifyControl::kContinue;
				auto b = e->objectActivated->GetBaseObject();
				bool ash;
				{
					std::scoped_lock l(g_dLock);
					ash = b && g_d.ashPile && b == g_d.ashPile;
					if (!ash && (!b || !g_d.dustPile || b != g_d.dustPile)) return RE::BSEventNotifyControl::kContinue;
				}
				if (ash) {
					RE::ObjectRefHandle ha = e->objectActivated->CreateRefHandle();
					SafeTask("spirit ashes", [ha]() {
						if (auto r = ha.get(); r && !r->IsDisabled() && !TakeAsh(r.get())) {
							// 11.12. fix (user: no toast for a pile that survived leaving / re-entering): an unknown (stale) heap still
							// gives the base essence of a spirit, with the normal toast, then it is gone
							auto  cat = Data::Get();
							auto& st = State::Get();
							auto& sp = Sub("spirits");
							std::string gain;
							{
								std::scoped_lock l(st.lock);
								gain = Book(*cat, st, sp.value("item", std::string("forest_essence")), (std::max)(1, sp.value("staleEssence", 1)));
								st.Touch();
							}
							if (!gain.empty()) Game::Notify(gain);
							logger::info("forest progress: stale ash pile {:08X} taken -> {}", r->GetFormID(), gain);
							Story::Emit("EV_ASH_TAKEN", { { "stale", true } });
							r->Disable();
							r->SetDelete(true);
						}
					});
					return RE::BSEventNotifyControl::kContinue;
				}
				RE::ObjectRefHandle h = e->objectActivated->CreateRefHandle();
				SafeTask("fairy dust", [h]() {
					auto r = h.get();
					if (!r || r->IsDisabled()) return;
					auto& fy = Sub("fairies");
					auto  dd = fy.value("dust", json::object());
					auto  n = dd.value("n", json::array({ 1, 1 }));
					int   k = n.is_array() && n.size() == 2 ? Rng::Range(n[0].get<int>(), (std::max)(n[0].get<int>(), n[1].get<int>())) : 1;
					std::string gain;
					{
						auto  cat = Data::Get();
						auto& st = State::Get();
						std::scoped_lock l(st.lock);
						gain = Book(*cat, st, dd.value("item", std::string("fairy_dust")), k);
						Rules::AddXP(*cat, st, Skill::kForest, JNum(fy, "forestXp", 6.0), Config::Get().notifications);
						st.Touch();
					}
					if (!gain.empty()) Game::Notify(gain);
					r->Disable();
					r->SetDelete(true);
					Story::Emit("EV_FAIRY_DUST", { { "n", k } });
					logger::info("forest progress: fairy dust taken -> {}", gain);
				});
				return RE::BSEventNotifyControl::kContinue;
			}
			RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent* e, RE::BSTEventSource<RE::TESHitEvent>*) override
			{
				if (!e || !e->target || !e->cause || e->cause.get() != RE::PlayerCharacter::GetSingleton()) return RE::BSEventNotifyControl::kContinue;
				auto b = e->target->GetBaseObject();
				bool fairy;
				{
					std::scoped_lock l(g_dLock);
					fairy = b && g_d.fairyBase && b->GetFormID() == g_d.fairyBase->GetFormID();
					if (!fairy && (!b || !g_d.darkBases.contains(b->GetFormID()))) return RE::BSEventNotifyControl::kContinue;
				}
				if (fairy) {
					// 10.12. fix: real weapon / spell hits free a corrupted fairy after fairies.hitsToFree hits (power attack 2) or at 0 health -
					// with its AI off the game never reports it as dead, and the console 'kill' does nothing to it
					RE::ObjectRefHandle fh = e->target->CreateRefHandle();
					bool power = e->flags.any(RE::TESHitEvent::Flag::kPowerAttack);
					SafeTask("fairy hit", [fh, power]() {
						auto r = fh.get();
						auto a = r ? r->As<RE::Actor>() : nullptr;
						if (!a || a->IsDisabled()) return;
						auto it = g_fairies.find(a->GetFormID());
						if (it == g_fairies.end()) return;
						auto& fy = Sub("fairies");
						it->second.hits += power ? fy.value("powerHits", 2) : 1;
						float hp = a->AsActorValueOwner()->GetActorValue(RE::ActorValue::kHealth);
						it->second.lastHp = hp;   // the tick must not count this hit again
						logger::info("forest progress: fairy {:08X} hit ({} / {}, health {:.0f})", a->GetFormID(), it->second.hits, fy.value("hitsToFree", 3), hp);
						if (it->second.hits >= fy.value("hitsToFree", 3) || hp <= 0.0f) CleanseFairy(a, true);
						else FairyVoice("hurt", a->GetPosition());
					});
					return RE::BSEventNotifyControl::kContinue;
				}
				RE::ObjectRefHandle h = e->target->CreateRefHandle();
				RE::FormID          src = e->source;
				SafeTask("darkstone hit", [h, src]() {
					if (auto r = h.get()) StrikeDarkstone(r.get(), RE::TESForm::LookupByID(src), 0);
				});
				return RE::BSEventNotifyControl::kContinue;
			}
			RE::BSEventNotifyControl ProcessEvent(const RE::TESDeathEvent* e, RE::BSTEventSource<RE::TESDeathEvent>*) override
			{
				if (!e || !e->dead || !e->actorDying) return RE::BSEventNotifyControl::kContinue;
				auto a = e->actorDying->As<RE::Actor>();
				auto base = a ? a->GetActorBase() : nullptr;
				if (!base) return RE::BSEventNotifyControl::kContinue;
				bool fairy;
				{
					std::scoped_lock l(g_dLock);
					fairy = g_d.fairyBase && base->GetFormID() == g_d.fairyBase->GetFormID();
					if (!fairy && !g_d.spirits.contains(base->GetFormID())) return RE::BSEventNotifyControl::kContinue;
				}
				RE::ObjectRefHandle h = a->CreateRefHandle();
				if (fairy) {
					SafeTask("fairy defeated", [h]() {
						if (auto r = h.get(); r && r->As<RE::Actor>()) CleanseFairy(r->As<RE::Actor>(), true);
					});
					return RE::BSEventNotifyControl::kContinue;
				}
				SafeTask("spirit death", [h]() {
					auto ref = h.get();
					auto act = ref ? ref->As<RE::Actor>() : nullptr;
					if (!act) return;
					auto id = act->GetFormID();
					if (g_dead.contains(id)) return;
					g_dead.insert(id);
					SpiritDef s;
					RE::TESEffectShader* ds;
					{
						std::scoped_lock l(g_dLock);
						auto it = g_d.spirits.find(act->GetActorBase()->GetFormID());
						if (it == g_d.spirits.end()) return;
						s = it->second;
						ds = g_d.deathShader;
					}
					SpiritToAsh(act, s);
					if (ds) act->ApplyEffectShader(ds, 1.5f);
					RE::ObjectRefHandle hh = act->CreateRefHandle();
					// 11.12. round 3 (user: game crashed without a log right after a spirit died): the corpse was disabled AND deleted 1.2 s
					// after death - while the 1.5 s death shader, the endless spirit shader, the aura art objects and other mods' OnDying
					// scripts (blood pools with Utility.Wait) still referenced its 3D. Now: wait until the death shader is over
					// (min. 2.5 s), stop all effects on it, disable one step later and only delete 3 s after that - each step on its own
					// frame, each checking the handle again.
					int ms = static_cast<int>(1000.0 * (std::max)(2.5, JNum(Sub("spirits"), "corpseSeconds", 2.5)));
					std::thread([hh, ms]() {
						std::this_thread::sleep_for(std::chrono::milliseconds(ms));
						SafeTask("spirit corpse fx", [hh]() {
							auto r = hh.get();
							if (!r || r->IsDeleted()) return;
							if (auto pl = RE::ProcessLists::GetSingleton()) pl->StopAllMagicEffects(*r);
						});
						std::this_thread::sleep_for(std::chrono::milliseconds(500));
						SafeTask("spirit corpse", [hh]() {
							auto r = hh.get();
							if (r && !r->IsDisabled() && !r->IsDeleted()) r->Disable();
						});
						std::this_thread::sleep_for(std::chrono::milliseconds(3000));
						SafeTask("spirit corpse delete", [hh]() {
							auto r = hh.get();
							if (r && r->IsDisabled() && !r->IsDeleted()) r->SetDelete(true);
						});
					}).detach();
				});
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_sinks;
		bool g_sinksOn = false;

		// ------------------------------------------------------------------------------------------- costs / effects
		int Have(const State& st, const std::string& id)
		{
			int n = 0;
			for (int s = 1; s <= kStars; ++s) n += State::Count(st.stock, id, s);
			return n;
		}
		const json* UpgDef(const std::string& id)
		{
			for (auto& u : D().value("upgrades", json::array()))
				if (u.value("id", std::string()) == id) {
					static thread_local json keep;
					keep = u;
					return &keep;
				}
			return nullptr;
		}
		// effect of level L: saturation max*L/(L+half) (correction 10.12.: diminishing returns, nothing breaks at high levels);
		// old data without "max" keeps the linear perLevel*L
		double EffectValue(const json& u, int level)
		{
			if (level <= 0) return 0.0;
			if (u.contains("max")) {
				double mx = JNum(u, "max", 0.0), half = (std::max)(0.001, JNum(u, "half", 10.0));
				return mx * level / (level + half);
			}
			return JNum(u, "perLevel", 0.0) * level;
		}
		// cost of level L: only essence (stolen: add + base*L^pow; radiant from level "from": max(1, base*L^pow)), times costMult
		json LevelCost(const json& u, int level)
		{
			json out = json::object();
			auto c = D().value("cost", json::object());
			double mult = JNum(u, "costMult", 1.0);
			auto s = c.value("stolen", json::object());
			int  sn = static_cast<int>(std::lround(mult * (JNum(s, "add", 2.0) + JNum(s, "base", 0.8) * std::pow(level, JNum(s, "pow", 1.25)))));
			out[s.value("item", std::string("forest_essence"))] = (std::max)(1, sn);
			auto r = c.value("radiant", json::object());
			if (!r.empty() && level >= r.value("from", 6))
				out[r.value("item", std::string("forest_essence_radiant"))] = (std::max)(1, static_cast<int>(std::lround(mult * JNum(r, "base", 0.04) * std::pow(level, JNum(r, "pow", 1.25)))));
			return out;
		}
		std::string EffectText(const json& u, int level)
		{
			double v = EffectValue(u, level);
			auto   e = u.value("effect", std::string());
			if (level <= 0) return "none";
			if (e == "tvRegen") return std::format("-{:.1f} h regrowth", v);
			if (e == "tvRich") return std::format("+{:.2f} % rich veins", 100.0 * v);
			if (e == "tvChance") return std::format("+{:.1f} % find chance", 100.0 * v);
			if (e == "tvYield") return std::format("+{:.1f} % yield", 100.0 * v);
			if (e == "tvHerds") return std::format("+{:.1f} % animals", 100.0 * v);
			if (e == "tvWaters") return std::format("+{:.1f} % fish spots and shoals", 100.0 * v);
			if (e == "tvEcho") return std::format("+{:.2f} essence per drop", v);
			if (e == "tvKeenEye") {   // block 5
				auto ke = u.value("keenEye", json::object());
				auto rad = ke.value("radius", json::array());
				int  r = level < static_cast<int>(rad.size()) ? rad[level].get<int>() : 0;
				return std::format("rank {}: glints within {} units{}", level, r, level >= ke.value("nightRank", 3) ? ", rare night finds too" : "");
			}
			return std::format("{:g}", v);
		}
		std::string CheckMark(bool ok) { return ok ? "  âœ“" : ""; }
		void NeedRows(const State& st, int cap, json& rows)
		{
			for (auto& n : CapNeeds(cap)) {
				bool ok = NeedMet(st, n);
				rows.push_back({ { "l", ok ? "âœ“" : "â€“" }, { "r", NeedText(st, n) } });
			}
		}
	}

	// =========================================================================================== public
	bool IsSpirit(RE::FormID base)
	{
		std::scoped_lock l(g_dLock);
		return g_d.spirits.contains(base);
	}

	void AddEffects(const State& st, Effects& fx)
	{
		std::scoped_lock l(g_dLock);
		if (!g_d.ok) return;
		for (auto& u : D().value("upgrades", json::array())) {
			int lvl = UpgLevel(st, u.value("id", std::string()));
			if (lvl <= 0) continue;
			fx.numbers[u.value("effect", std::string())] += EffectValue(u, lvl);
		}
		// Swift Regrowth: hours cut from the regrowth (RSF EE_RSF_RegenHours = regenDays*24 - cut), never below regenMinHours
		if (auto it = fx.numbers.find("tvRegen"); it != fx.numbers.end()) {
			double room = (std::max)(0.0, fx.regenDays * 24.0 - JNum(D(), "regenMinHours", 32.0));
			fx.numbers["tvRegenCut"] = (std::min)(it->second, room);
		}
	}

	// block 5: Keen Eye (keeneye.cpp) reads its rank and settings
	int UpgradeLevel(const std::string& id)
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		return UpgLevel(st, id);
	}
	json UpgradeConfig(const std::string& id)
	{
		std::scoped_lock l(g_dLock);
		if (auto u = UpgDef(id)) return *u;
		return json::object();
	}

	bool ZoneOpen(const std::string& key)
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		return Open(st, key);
	}

	// ---- C2b: guardian fights / Nightshade (bosses.cpp, game thread)
	bool GuardianAvailable(const std::string& zone)
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		std::scoped_lock l2(g_dLock);
		auto z = Zone(zone);
		if (!z) return false;
		auto b = Bosses::Def(z->value("guardian", json::object()).value("boss", std::string()));
		if (!b) return false;
		if (b->value("witch", false)) return OpenZ(st, *z) && !Witch(st) && Stones(st, zone) >= b->value("needsStones", 4);
		if (GuardianPurifiedFlag(st, zone) || !PrereqReason(st, *z).empty()) return false;
		if (auto u = b->value("requiresUpgrade", std::string()); !u.empty() && !st.upgrades.contains(u)) return false;
		return true;
	}
	bool ZoneCleansed(const std::string& key)
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		return !key.empty() && Cleansed(st, key);
	}
	bool GuardianIsDone(const std::string& zone)
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		return GuardianPurifiedFlag(st, zone);
	}
	void SetGuardian(const std::string& k, bool done)
	{
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			auto& f = Fw(st);
			if (!f["guardians"].is_object()) f["guardians"] = json::object();
			f["guardians"][k] = done;
			// correction 10.12.: a purified guardian thanks the player once (zones[].guardian.reward, Radiant essence)
			if (!f["guardianRewarded"].is_object()) f["guardianRewarded"] = json::object();
			auto z = Zone(k);
			if (done && z && !f["guardianRewarded"].value(k, false)) {
				f["guardianRewarded"][k] = true;
				auto cat = Data::Get();
				auto t = BookAll(*cat, st, z->value("guardian", json::object()).value("reward", json::object()));
				if (auto b = Bosses::Def(z->value("guardian", json::object()).value("boss", std::string())))
					Rules::AddXP(*cat, st, Skill::kForest, JNum(b->value("reward", json::object()), "forestXp", 0.0), Config::Get().notifications);
				if (!t.empty()) Game::Notify(Fill(Msg("spirits", "reward", "Thornvale's reward: {gain}"), { { "gain", t } }));
			}
			st.Touch();
		}
		Resync();
		g_sweep = true;
	}
	bool WitchDefeated()
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		return Witch(st);
	}
	void DefeatWitch()
	{
		std::string reward;
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			if (Witch(st)) return;
			auto& f = Fw(st);
			f["witch"] = true;
			f["witchAt"] = Game::GameHours();
			auto z = Zone("n4");
			if (z && Stones(st, "n4") >= StonesNeeded("n4")) {
				if (!f["cleansedAt"].is_object()) f["cleansedAt"] = json::object();
				f["cleansedAt"]["n4"] = Game::GameHours();
				auto cat = Data::Get();
				reward = BookAll(*cat, st, z->value("cleanseReward", json::object()));
			}
			st.Touch();
		}
		SetGuardian("n4", true);   // Thornvale's thanks for the witch (zones n4 guardian.reward) + forest XP
		Game::Notify(Fill(Msg("darkstone", "cleansed", "{zone} is cleansed."), { { "zone", ZoneName("n4") } }));
		if (!reward.empty()) Game::Notify(Fill(Msg("spirits", "reward", "Thornvale's reward: {gain}"), { { "gain", reward } }));
		Story::Emit("EV_ZONE_CLEANSED", { { "zone", "n4" } });
		Story::Emit("EV_WITCH_DEFEATED");
		{   // 14.12.2026 legend dishes (story FQ9): Willa's last recipe after the witch
			auto& s2 = State::Get();
			std::scoped_lock l2(s2.lock);
			if (s2.recipesUnlocked.insert("willas_last_recipe").second) {
				s2.Touch();
				Game::Notify("Lumi gives you Willa's last recipe: Willa's Heart of the Forest. A legend dish!");
			}
		}
		logger::info("forest progress: Nightshade defeated - the corruption story is over (remnants stop, corrupted monoliths from now on)");
		Resync();
		g_sweep = true;
	}
	void SpawnFreedLightAt(const RE::NiPoint3& at) { SpawnFreedLight(at); }
	RE::TESEffectShader* SpiritShader()
	{
		std::scoped_lock l(g_dLock);
		return g_d.shader;
	}
	std::string ZoneKeyOf(RE::TESObjectREFR* r) { return KeyOf(r); }
	bool IsWildMonolith(RE::FormID id) { return IsWild(id); }

	void ApplyZoneGlobals(const State& st)
	{
		std::scoped_lock l(g_dLock);
		if (!g_d.ok) return;
		auto gl = Sub("globals");
		std::map<std::string, bool> open;
		for (auto& z : g_d.zones) {
			auto key = z.value("key", std::string());
			bool o = OpenZ(st, z);
			open[key] = o;
			// 10.12.2026: corrupt global also 0 while the tutorial gate blocks the zone -> RSF rolls no spirits there
			SetG(gl.value("corrupt", json::object()).value(key, std::string()), o && !Cleansed(st, key) && !TutorialBlocks(key) ? 1.0f : 0.0f);
		}
		for (auto& [n, g] : gl.value("zoneDay", json::object()).items()) SetG(g.get<std::string>(), open["d" + n] ? 1.0f : 0.0f);
		for (auto& [n, g] : gl.value("zoneNight", json::object()).items()) SetG(g.get<std::string>(), open["n" + n] ? 1.0f : 0.0f);
		// gate groups: EE_ForestGate<z>_0 (day) / EE_NightGate<z>_0 (night) are the enable parents of all parts of a gate
		std::string pd = gl.value("gatePrefixDay", std::string("EE_ForestGate")), pn = gl.value("gatePrefixNight", std::string("EE_NightGate"));
		SafeTask("forest gates", [open, pd, pn]() {
			for (int z = 2; z <= 4; ++z)
				for (auto& [pre, key] : { std::pair<std::string, std::string>{ pd, std::format("d{}", z) }, { pn, std::format("n{}", z) } }) {
					auto f = EspIndex::Lookup(std::format("{}{}_0", pre, z));
					auto ref = f ? f->As<RE::TESObjectREFR>() : nullptr;
					if (!ref || ref->extraList.GetByType<RE::ExtraEnableStateParent>()) continue;   // before the C2a patch: night parts follow the day trunk
					bool o = open.contains(key) && open.at(key);
					if (o && !ref->IsDisabled()) ref->Disable();
					else if (!o && ref->IsDisabled()) ref->Enable(false);
				}
		});
	}

	std::string GateBlockReason(const State& st, const std::string& upgradeId)
	{
		std::scoped_lock l(g_dLock);
		if (!g_d.ok) return {};
		for (auto& z : g_d.zones)
			if (z.value("final", json::object()).value("upgrade", std::string()) == upgradeId) {
				auto r = PrereqReason(st, z);
				if (!r.empty()) return r;
				// C2b: the boulder / thorn wall only give way after their guardian is purified (N1: the lanterns come BEFORE the moths)
				auto b = Bosses::Def(z.value("guardian", json::object()).value("boss", std::string()));
				if (!GuardianDone(st, z) && b && b->value("requiresUpgrade", std::string()) != upgradeId)
					return std::format("{} still guards this passage - purify the guardian first.", b->value("name", std::string("The guardian")));
				return {};
			}
		return {};
	}

	int YieldExtra(int units)
	{
		if (units <= 0) return 0;
		double bonus = 0.0;
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			std::scoped_lock l2(g_dLock);
			for (auto& u : D().value("upgrades", json::array()))
				if (u.value("effect", std::string()) == "tvYield") bonus += EffectValue(u, UpgLevel(st, u.value("id", std::string())));
		}
		if (bonus <= 0.0) return 0;
		double x = units * bonus;
		int    n = static_cast<int>(std::floor(x));
		return n + (Rng::Chance(x - n) ? 1 : 0);
	}

	std::vector<std::string> LinesFor(const std::string& key)
	{
		std::vector<std::string> out;
		std::scoped_lock l(g_dLock);
		for (auto& v : Sub("lines").value(key, json::array()))
			if (v.is_string()) out.push_back(v.get<std::string>());
		return out;
	}

	json OverviewPanel()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		std::scoped_lock l2(g_dLock);
		auto c = D().value("cost", json::object());
		auto si = c.value("stolen", json::object()).value("item", std::string("forest_essence"));
		auto ri = c.value("radiant", json::object()).value("item", std::string("forest_essence_radiant"));
		int  cap = Cap(st), next = NextCapValue(cap);
		json rows = json::array();
		rows.push_back({ { "l", cat->ItemName(si) }, { "r", std::to_string(Have(st, si)) } });
		rows.push_back({ { "l", cat->ItemName(ri) }, { "r", std::to_string(Have(st, ri)) } });
		rows.push_back({ { "l", "Dark stones destroyed" }, { "r", std::format("{}  (zones {} + remnants {})", DarkTotal(st), DarkTotal(st) - Remnants(st), Remnants(st)) } });
		rows.push_back({ { "l", "Level cap" }, { "r", std::to_string(cap) } });
		if (cap < CapHardMax()) {
			rows.push_back({ { "l", std::format("Cap {} needs", next) }, { "r", "" } });
			NeedRows(st, next, rows);
		}
		return { { "title", "Thornvale's gifts" }, { "rows", rows },
			{ "note", "Upgrades cost the essence her spirits stole (higher levels also Radiant essence). Levels have no end, but each step of the cap "
			          "needs a milestone. Dark stones count for life: every zone, day and night, and the shadow remnants that grow back in cleansed zones." } };
	}

	json UpgradeChoices()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		std::scoped_lock l2(g_dLock);
		json out = json::array();
		int  cap = Cap(st), next = NextCapValue(cap);
		out.push_back({ { "id", "info" }, { "label", std::format("Essence & level cap   (cap {}, dark stones {})", cap, DarkTotal(st)) }, { "panel", OverviewPanel() } });
		for (auto& u : D().value("upgrades", json::array())) {
			auto id = u.value("id", std::string());
			int  lvl = UpgLevel(st, id);
			json rows = json::array();
			rows.push_back({ { "l", u.value("maxLevel", 0) > 0 ? "Rank" : "Level" }, { "r", std::format("{} / {}", lvl, u.value("maxLevel", 0) > 0 ? u.value("maxLevel", 0) : cap) } });
			rows.push_back({ { "l", "Now" }, { "r", EffectText(u, lvl) } });
			std::string note = u.value("desc", std::string());
			std::string state;
			int umax = u.value("maxLevel", 0);   // block 5: Keen Eye has 3 ranks
			if (lvl >= CapHardMax() || (umax > 0 && lvl >= umax)) state = "complete";
			else {
				rows.push_back({ { "l", "Next" }, { "r", EffectText(u, lvl + 1) } });
				bool afford = true;
				for (auto& [item, q] : LevelCost(u, lvl + 1).items()) {
					int have = Have(st, item), need = q.get<int>();
					afford = afford && have >= need;
					rows.push_back({ { "l", cat->ItemName(item) }, { "r", std::format("{} / {}{}", have, need, CheckMark(have >= need)) } });
				}
				if (lvl >= cap) {
					state = "cap";
					rows.push_back({ { "l", std::format("Cap {} needs", next) }, { "r", "" } });
					NeedRows(st, next, rows);
					note += std::format(" - Level {} needs a higher cap: reach the milestones above.", lvl + 1);
				} else if (!afford) state = "lack";
				else state = "ready";
			}
			std::string tag = state == "ready" ? "  - buy" : state == "complete" ? "  - complete" : state == "cap" ? "  - capped" : "";
			out.push_back({ { "id", "u:" + id }, { "label", std::format("{}   {} / {}{}", u.value("name", id), lvl, u.value("maxLevel", 0) > 0 ? u.value("maxLevel", 0) : cap, tag) },
				{ "panel", { { "title", u.value("name", id) }, { "rows", rows }, { "note", note } } } });
		}
		int fs = FeastStage(st), fmax = static_cast<int>(D().value("feast", json::array()).size());
		out.push_back({ { "id", "feast" }, { "label", std::format("Thornvale's feast   {} / {}", fs, fmax) }, { "panel", FeastPanel() } });
		out.push_back({ { "id", "back" }, { "label", "Back" } });
		return out;
	}

	std::string CapLine()
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		std::scoped_lock l2(g_dLock);
		return CapLineKey(st);
	}

	Buy BuyUpgrade(const std::string& id, std::string& message)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		std::scoped_lock l2(g_dLock);
		auto u = UpgDef(id);
		if (!u) {
			message = "Unknown upgrade.";
			return Buy::kUnknown;
		}
		auto name = u->value("name", id);
		int  lvl = UpgLevel(st, id), cap = Cap(st);
		if (lvl >= CapHardMax() || (u->value("maxLevel", 0) > 0 && lvl >= u->value("maxLevel", 0))) {
			message = std::format("{} is complete.", name);
			return Buy::kMax;
		}
		if (lvl >= cap) {
			std::string miss;
			for (auto& n : CapNeeds(NextCapValue(cap)))
				if (!NeedMet(st, n)) miss += (miss.empty() ? "" : "; ") + NeedText(st, n);
			message = std::format("{}: level {} needs cap {} - {}.", name, lvl + 1, NextCapValue(cap), miss);
			return Buy::kCap;
		}
		auto cost = LevelCost(*u, lvl + 1);
		std::vector<std::string> miss;
		for (auto& [item, q] : cost.items())
			if (Have(st, item) < q.get<int>()) miss.push_back(std::format("{} {}", q.get<int>() - Have(st, item), cat->ItemName(item)));
		if (!miss.empty()) {
			std::string t;
			for (auto& m : miss) t += (t.empty() ? "" : ", ") + m;
			message = std::format("Still missing for {}: {}.", name, t);
			return Buy::kLack;
		}
		for (auto& [item, q] : cost.items()) {
			int need = q.get<int>();
			for (int s = 1; s <= kStars && need > 0; ++s) {  // cheapest stars first
				int take = (std::min)(need, State::Count(st.stock, item, s));
				State::Remove(st.stock, item, s, take);
				need -= take;
			}
		}
		State::Prune(st.stock);
		auto& f = Fw(st);
		if (!f["upg"].is_object()) f["upg"] = json::object();
		f["upg"][id] = lvl + 1;
		st.Touch();
		Rules::SyncGlobals(*cat, st);
		message = std::format("{} is now level {} ({}).", name, lvl + 1, EffectText(*u, lvl + 1));
		logger::info("forest progress: upgrade {} -> level {}", id, lvl + 1);
		return Buy::kOk;
	}

	json FeastPanel()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		std::scoped_lock l2(g_dLock);
		auto feast = D().value("feast", json::array());
		int  stage = FeastStage(st);
		json rows = json::array();
		for (auto& f : feast) {
			int s = f.value("stage", 0);
			bool known = Rules::RenownRank(*cat, st) >= f.value("rank", 99);
			std::string state = s <= stage ? "âœ“ delivered" : known ? std::format("{}+ stars", f.value("minStars", 3)) : std::format("recipe at renown rank {}", f.value("rank", 0));
			rows.push_back({ { "l", std::format("{}. {}", s, s <= stage || known ? f.value("name", std::string("?")) : std::string("???")) }, { "r", state } });
		}
		for (auto& f : feast)
			if (f.value("stage", 0) == stage + 1)
				if (auto rw = f.value("reward", json::object()); !rw.empty()) {
					std::string t;
					for (auto& [id, q] : rw.items()) t += (t.empty() ? "" : ", ") + std::format("{} {}", q.get<int>(), cat->ItemName(id));
					rows.push_back({ { "l", "Thornvale's thanks" }, { "r", t } });
				}
		std::string note = stage >= static_cast<int>(feast.size()) ? std::format("The feast is complete. Level cap now {} - further steps need dark stones.", Cap(st))
		                                                           : std::format("Each course is a milestone for the next level cap (now {}) and Thornvale thanks you with Radiant essence.", Cap(st));
		return { { "title", "Thornvale's feast" }, { "rows", rows }, { "note", note } };
	}

	Feast DeliverFeast(std::string& message)
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		std::scoped_lock l2(g_dLock);
		auto feast = D().value("feast", json::array());
		int  stage = FeastStage(st);
		if (stage >= static_cast<int>(feast.size())) {
			message = "The feast is complete.";
			return Feast::kDone;
		}
		auto& f = feast[stage];
		auto  dish = f.value("dish", std::string());
		if (Rules::RenownRank(*cat, st) < f.value("rank", 99)) {
			message = std::format("The recipe for the next course reveals itself at renown rank {}.", f.value("rank", 0));
			return Feast::kLocked;
		}
		int minS = f.value("minStars", 3), best = 0;
		if (auto it = st.dishes.find(dish); it != st.dishes.end())
			for (int s = kStars; s >= 1; --s)
				if (it->second[s - 1] > 0) {
					best = s;
					break;
				}
		if (best == 0) {
			message = std::format("Thornvale wants {} ({}+ stars) - cook it first.", f.value("name", dish), minS);
			return Feast::kMissing;
		}
		if (best < minS) {
			message = std::format("{} needs at least {} stars.", f.value("name", dish), minS);
			return Feast::kLowStar;
		}
		int use = minS;  // the lowest star that qualifies goes to Thornvale
		while (use < kStars && State::Count(st.dishes, dish, use) <= 0) ++use;
		State::Remove(st.dishes, dish, use, 1);
		State::Prune(st.dishes);
		Fw(st)["feast"] = stage + 1;
		auto reward = BookAll(*cat, st, f.value("reward", json::object()));
		st.Touch();
		message = std::format("Thornvale enjoyed the {} - level cap now {}.{}", f.value("name", dish), Cap(st), reward.empty() ? std::string() : " " + reward);
		logger::info("forest progress: feast stage {} delivered ({})", stage + 1, dish);
		return stage + 1 >= static_cast<int>(feast.size()) ? Feast::kLast : Feast::kOk;
	}

	std::string NextZoneHint(std::string& lineId)
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		std::scoped_lock l2(g_dLock);
		lineId = "TV_hint_06";
		for (auto& z : g_d.zones) {
			auto key = z.value("key", std::string());
			if (OpenZ(st, z)) {
				if (!Cleansed(st, key) && z.value("cleanseNeedsBoss", false)) break;   // C2b: roots / Nightshade - see below
				if (!Cleansed(st, key)) {
					lineId = "TV_hint_01";
					return std::format("The {} is still sick: {} of {} dark stones destroyed. Break the witch's stones there.", ZoneName(key), Stones(st, key), StonesNeeded(key));
				}
				continue;
			}
			auto r = PrereqReason(st, z);
			if (!r.empty()) {
				if (r.find("cleansed") != std::string::npos) lineId = "TV_hint_01";
				else if (r.find("tier") != std::string::npos) lineId = "TV_hint_02";
				else if (r.find("renown") != std::string::npos) lineId = "TV_hint_04";
				else if (r.find("Level") != std::string::npos) lineId = "TV_hint_03";
				return std::format("Next: the {}. {}", ZoneName(key), r);
			}
			auto f = z.value("final", json::object());
			auto u = f.value("upgrade", std::string());
			auto b = Bosses::Def(z.value("guardian", json::object()).value("boss", std::string()));
			bool bossFirst = b && !GuardianDone(st, z) && (u.empty() || b->value("requiresUpgrade", std::string()) != u || st.upgrades.contains(u));
			if (bossFirst) {   // C2b: the guardian fight is the missing step - Thornvale tells its story (sequence of his quest lines)
				std::string seq;
				for (auto& l : b->value("lines", json::object()).value("announce", json::array())) seq += (seq.empty() ? "" : ",") + l.get<std::string>();
				if (!seq.empty()) lineId = seq;
				return std::format("Next: the {}. {} - {} waits for you there ({}). It cannot be killed, only purified: beat it down and the "
				                   "witch's darkness leaves it. If it knocks you down, you wake at a safe place.",
					ZoneName(key), b->value("quest", std::string("Guardian")), b->value("name", std::string("the guardian")),
					b->value("night", false) ? "night forest, at night" : "day forest");
			}
			if (!u.empty()) {
				auto cat = Data::Get();
				auto up = cat->FindUpgrade(u);
				return std::format("Next: the {}. Everything is ready - {}.", ZoneName(key), up ? up->name : u);
			}
			return std::format("Next: the {}. Its guardian still waits.", ZoneName(key));
		}
		// C2b: the witch's clearing is open - the roots and Nightshade herself
		if (auto n4 = Zone("n4"); n4 && OpenZ(st, *n4) && !Witch(st)) {
			if (Stones(st, "n4") < StonesNeeded("n4")) {
				lineId = "TV_n4_03";
				return std::format("Break the black roots around her clearing first ({} / {}). Then she must face you.", (std::min)(Stones(st, "n4"), StonesNeeded("n4")), StonesNeeded("n4"));
			}
			lineId = "TV_n4_01,TV_n4_05,TV_n4_06";
			return "Nightshade waits in her clearing in the night forest. Take Lumi with you - she will come.";
		}
		return "Every part of the forest is open and clean.";
	}

	std::string ObstacleStrike(const std::string& id, RE::TESForm* weapon, bool power)
	{
		json ob;
		{
			std::scoped_lock l(g_dLock);
			ob = Sub("obstacles").value(id, json::object());
		}
		auto pc = RE::PlayerCharacter::GetSingleton();
		if (ob.empty()) return Gather::HitObstacle(id, Gather::ObstacleHitDamage(id));
		if (pc && Config::IsNightForest(pc)) return "This passage answers to the night - it opens another way.";
		auto reason = Gather::ObstacleBlockReason(id);
		if (!reason.empty()) return reason;
		std::string kind;
		int         tier = -1;
		auto w = weapon ? weapon->As<RE::TESObjectWEAP>() : nullptr;
		auto need = ob.value("tool", std::string("axe"));
		int  minT = ob.value("minTier", 1);
		if (!w || !Nodes::ToolOfWeapon(w, kind, tier) || kind != need || tier < minT)
			return Fill(ob.value("message", std::string("You need {need} or better.")), { { "need", std::format("{} (tier {})", ToolName(need, minT), minT) } });
		int wc;
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			wc = st.Level(Skill::kWoodcutting);
		}
		double dmg = JNum(ob, "damage", 50.0) * std::pow(2.0, tier - minT) * (1.0 + 0.02 * (wc - 1)) * (power ? 1.5 : 1.0);
		return Gather::HitObstacle(id, dmg);
	}

	std::string StatusText()
	{
		std::scoped_lock l(g_statusLock);
		return g_status;
	}

	// =========================================================================================== papyrus (DIS_Forest)
	namespace
	{
		using Tag = RE::StaticFunctionTag;
		using Str = RE::BSFixedString;
		std::string S(const Str& s) { return s.empty() ? std::string{} : Lower(std::string(s.c_str())); }

		Str P_Status(Tag*)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			std::scoped_lock l2(g_dLock);
			std::string out;
			for (auto& z : g_d.zones) {
				auto k = z.value("key", std::string());
				out += std::format("{}:{}{} {}/{} ", k, OpenZ(st, z) ? "open" : "closed", Cleansed(st, k) ? ",clean" : "", Stones(st, k), StonesNeeded(k));
			}
			out += std::format("| cap {} feast {} darkstones {} (remnants {}) | upg {}", Cap(st), FeastStage(st), DarkTotal(st), Remnants(st), UpgObj(st).dump());
			return out.c_str();
		}
		std::int32_t P_GetCorruption(Tag*, Str key)
		{
			auto k = S(key);
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			int need = StonesNeeded(k), done = (std::min)(Stones(st, k), need);
			return static_cast<std::int32_t>(std::round(100.0 * (need - done) / need));
		}
		std::int32_t P_GetStones(Tag*, Str key)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return Stones(st, S(key));
		}
		bool P_DebugDefeatFairy(Tag*, RE::Actor* a)   // 15.12. test hook: a fairy defeated by the player (dust heap path)
		{
			if (!a || !IsFairy(a) || a->IsDisabled()) return false;
			CleanseFairy(a, true);
			return true;
		}
		void P_DebugSetStones(Tag*, Str key, std::int32_t n)
		{
			auto k = S(key);
			SafeTask("forest debug", [k, n]() {
				{
					auto& st = State::Get();
					std::scoped_lock l(st.lock);
					auto& f = Fw(st);
					if (!f["stones"].is_object()) f["stones"] = json::object();
					f["stones"][k] = (std::max)(0, static_cast<int>(n));
				}
				Resync();
				g_sweep = true;
			});
		}
		Str P_BuyUpgrade(Tag*, Str id)
		{
			std::string m;
			auto r = BuyUpgrade(S(id), m);
			static const char* kNames[] = { "ok", "lack", "cap", "max", "locked", "unknown" };
			return std::format("{}: {}", kNames[static_cast<int>(r)], m).c_str();
		}
		std::int32_t P_GetUpgradeLevel(Tag*, Str id)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return UpgLevel(st, S(id));
		}
		void P_DebugSetUpgrade(Tag*, Str id, std::int32_t lvl)
		{
			auto i = S(id);
			SafeTask("forest debug", [i, lvl]() {
				{
					auto& st = State::Get();
					std::scoped_lock l(st.lock);
					auto& f = Fw(st);
					if (!f["upg"].is_object()) f["upg"] = json::object();
					f["upg"][i] = std::clamp(static_cast<int>(lvl), 0, 999);
				}
				Resync();
			});
		}
		std::int32_t P_GetFeastStage(Tag*)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return FeastStage(st);
		}
		void P_DebugSetFeast(Tag*, std::int32_t stage)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			Fw(st)["feast"] = std::clamp(static_cast<int>(stage), 0, static_cast<int>(D().value("feast", json::array()).size()));
			st.Touch();
		}
		void P_SetGuardianDone(Tag*, Str key, bool done)
		{
			auto k = S(key);
			SafeTask("forest guardian", [k, done]() { SetGuardian(k, done); });
		}
		// C2b tests: Nightshade defeated on/off (off = the corruption story is open again; n4 stays cleansed only with the flag)
		void P_DebugSetWitch(Tag*, bool on)
		{
			SafeTask("forest debug", [on]() {
				if (on) {
					DefeatWitch();
					return;
				}
				{
					auto& st = State::Get();
					std::scoped_lock l(st.lock);
					auto& f = Fw(st);
					f["witch"] = false;
					f.erase("wild");
					st.Touch();
				}
				Resync();
			});
		}
		// C2b tests: the next corrupted monolith comes now (as after a time skip); 0 hours = right away
		void P_DebugWildIn(Tag*, float hours)
		{
			SafeTask("forest debug", [hours]() {
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				auto& w = Fw(st)["wild"];
				if (!w.is_object()) w = json::object();
				w["next"] = Game::GameHours() + hours;
				st.Touch();
			});
		}
		Str P_WildInfo(Tag*)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			auto w = Fj(st).value("wild", json::object());
			return std::format("witch {} wild {} now {:.1f} spawns {} broken {}", Witch(st), w.dump(), Game::GameHours(), g_wildSpawns.size(), Fj(st).value("wildBroken", 0)).c_str();
		}
		RE::TESObjectREFR* P_WildRef(Tag*)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			auto id = WildRef(st);
			return id ? RE::TESForm::LookupByID<RE::TESObjectREFR>(id) : nullptr;
		}
		bool  P_ZoneOpen(Tag*, Str key) { return ZoneOpen(S(key)); }
		Str   P_ZoneInfo(Tag*, Str key)
		{
			auto k = S(key);
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			std::scoped_lock l2(g_dLock);
			auto z = Zone(k);
			if (!z) return "unknown zone";
			auto r = PrereqReason(st, *z);
			return std::format("{} {}: open {} cleansed {} stones {}/{} prereq '{}'", k, ZoneName(k), OpenZ(st, *z), Cleansed(st, k), Stones(st, k), StonesNeeded(k), r).c_str();
		}
		float P_GetGlobal(Tag*, Str edid)
		{
			auto f = EspIndex::Lookup(std::string(edid.c_str()));
			auto g = f ? f->As<RE::TESGlobal>() : nullptr;
			return g ? g->value : -1.0f;
		}
		Str P_ObstacleStrike(Tag*, Str id, RE::TESForm* weapon, bool power) { return ObstacleStrike(S(id), weapon, power).c_str(); }
		void P_StrikeDarkstone(Tag*, RE::TESObjectREFR* ref, std::int32_t strikes)
		{
			if (!ref) return;
			RE::ObjectRefHandle h = ref->CreateRefHandle();
			SafeTask("darkstone debug", [h, strikes]() {
				if (auto r = h.get()) StrikeDarkstone(r.get(), nullptr, (std::max)(1, static_cast<int>(strikes)));
			});
		}
		std::int32_t P_SpiritsNear(Tag*)
		{
			auto pl = RE::ProcessLists::GetSingleton();
			int n = 0;
			if (!pl) return 0;
			for (auto& h : pl->highActorHandles) {
				auto a = h.get();
				auto b = a ? a->GetActorBase() : nullptr;
				std::scoped_lock l(g_dLock);
				if (b && g_d.spirits.contains(b->GetFormID()) && !a->IsDead() && !a->IsDisabled()) ++n;
			}
			return n;
		}
		std::int32_t P_GetCap(Tag*)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			std::scoped_lock l2(g_dLock);
			return Cap(st);
		}
		std::int32_t P_GetDarkstonesTotal(Tag*)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			std::scoped_lock l2(g_dLock);
			return DarkTotal(st);
		}
		void P_DebugSetRemnants(Tag*, std::int32_t n)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			Fw(st)["remnants"] = (std::max)(0, static_cast<int>(n));
			st.Touch();
		}
		Str P_UpgradeCost(Tag*, Str id, std::int32_t level)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			std::scoped_lock l2(g_dLock);
			auto u = UpgDef(S(id));
			if (!u) return "unknown";
			return std::format("L{} cost {} effect {}", level, LevelCost(*u, level).dump(), EffectText(*u, level)).c_str();
		}
		bool P_IsRemnant(Tag*, RE::TESObjectREFR* ref)
		{
			if (!ref) return false;
			auto key = KeyOf(ref);
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			std::scoped_lock l2(g_dLock);
			return Cleansed(st, key) && RemnantsAllowed(st, key) && IsRemnantRef(ref->GetFormID());
		}
		void P_ReloadData(Tag*)
		{
			SafeTask("forest reload", []() {
				LoadData();
				Resync();
			});
		}
	}

	bool RegisterPapyrus(RE::BSScript::IVirtualMachine* vm)
	{
		constexpr auto C = "DIS_Forest"sv;
		if (TestMenu::NativeAllowed("Status")) vm->RegisterFunction("Status"sv, C, P_Status);
		if (TestMenu::NativeAllowed("GetCorruption")) vm->RegisterFunction("GetCorruption"sv, C, P_GetCorruption);
		if (TestMenu::NativeAllowed("GetStones")) vm->RegisterFunction("GetStones"sv, C, P_GetStones);
		if (TestMenu::NativeAllowed("DebugSetStones")) vm->RegisterFunction("DebugSetStones"sv, C, P_DebugSetStones);
		if (TestMenu::NativeAllowed("DebugDefeatFairy")) vm->RegisterFunction("DebugDefeatFairy"sv, C, P_DebugDefeatFairy);
		if (TestMenu::NativeAllowed("BuyUpgrade")) vm->RegisterFunction("BuyUpgrade"sv, C, P_BuyUpgrade);
		if (TestMenu::NativeAllowed("GetUpgradeLevel")) vm->RegisterFunction("GetUpgradeLevel"sv, C, P_GetUpgradeLevel);
		if (TestMenu::NativeAllowed("DebugSetUpgrade")) vm->RegisterFunction("DebugSetUpgrade"sv, C, P_DebugSetUpgrade);
		if (TestMenu::NativeAllowed("GetFeastStage")) vm->RegisterFunction("GetFeastStage"sv, C, P_GetFeastStage);
		if (TestMenu::NativeAllowed("DebugSetFeast")) vm->RegisterFunction("DebugSetFeast"sv, C, P_DebugSetFeast);
		if (TestMenu::NativeAllowed("SetGuardianDone")) vm->RegisterFunction("SetGuardianDone"sv, C, P_SetGuardianDone);
		if (TestMenu::NativeAllowed("ZoneOpen")) vm->RegisterFunction("ZoneOpen"sv, C, P_ZoneOpen);
		if (TestMenu::NativeAllowed("ZoneInfo")) vm->RegisterFunction("ZoneInfo"sv, C, P_ZoneInfo);
		if (TestMenu::NativeAllowed("GetGlobal")) vm->RegisterFunction("GetGlobal"sv, C, P_GetGlobal);
		if (TestMenu::NativeAllowed("ObstacleStrike")) vm->RegisterFunction("ObstacleStrike"sv, C, P_ObstacleStrike);
		if (TestMenu::NativeAllowed("StrikeDarkstone")) vm->RegisterFunction("StrikeDarkstone"sv, C, P_StrikeDarkstone);
		if (TestMenu::NativeAllowed("SpiritsNear")) vm->RegisterFunction("SpiritsNear"sv, C, P_SpiritsNear);
		if (TestMenu::NativeAllowed("ReloadData")) vm->RegisterFunction("ReloadData"sv, C, P_ReloadData);
		if (TestMenu::NativeAllowed("GetCap")) vm->RegisterFunction("GetCap"sv, C, P_GetCap);
		if (TestMenu::NativeAllowed("GetDarkstonesTotal")) vm->RegisterFunction("GetDarkstonesTotal"sv, C, P_GetDarkstonesTotal);
		if (TestMenu::NativeAllowed("DebugSetRemnants")) vm->RegisterFunction("DebugSetRemnants"sv, C, P_DebugSetRemnants);
		if (TestMenu::NativeAllowed("UpgradeCost")) vm->RegisterFunction("UpgradeCost"sv, C, P_UpgradeCost);
		if (TestMenu::NativeAllowed("IsRemnant")) vm->RegisterFunction("IsRemnant"sv, C, P_IsRemnant);
		if (TestMenu::NativeAllowed("DebugSetWitch")) vm->RegisterFunction("DebugSetWitch"sv, C, P_DebugSetWitch);
		if (TestMenu::NativeAllowed("DebugWildIn")) vm->RegisterFunction("DebugWildIn"sv, C, P_DebugWildIn);
		if (TestMenu::NativeAllowed("WildInfo")) vm->RegisterFunction("WildInfo"sv, C, P_WildInfo);
		if (TestMenu::NativeAllowed("WildRef")) vm->RegisterFunction("WildRef"sv, C, P_WildRef);
		Bosses::RegisterPapyrus(vm);   // C2b: Boss* natives on the same script
		logger::info("Papyrus natives registered (script DIS_Forest)");
		return true;
	}

	void OnDataLoaded()
	{
		LoadData();
		Bosses::OnDataLoaded();
		if (!g_sinksOn) {
			if (auto h = RE::ScriptEventSourceHolder::GetSingleton()) {
				h->AddEventSink<RE::TESHitEvent>(&g_sinks);
				h->AddEventSink<RE::TESDeathEvent>(&g_sinks);
				h->AddEventSink<RE::TESActivateEvent>(&g_sinks);
				h->AddEventSink<RE::TESObjectLoadedEvent>(&g_sinks);
				h->AddEventSink<RE::TESCellAttachDetachEvent>(&g_sinks);
				g_sinksOn = true;
			}
		}
		StartTicker();
	}

	void Frame(float dt)
	{
		if (!g_loaded || !g_d.ok) return;
		{ Perf::Scope p("forest.fairyFrame"); FairyFrame(dt); }
		{ Perf::Scope p("forest.fxFrame"); FxFrame(static_cast<float>(std::clamp(dt, 0.0f, 0.1f))); }
		{ Perf::Scope p("bosses.frame"); Bosses::Frame(dt); }
	}

	RE::TESObjectREFR* NearestDarkstone(const RE::NiPoint3& around, float radius)
	{
		auto pc = RE::PlayerCharacter::GetSingleton();
		if (!pc || !g_d.ok) return nullptr;
		auto& st = State::Get();
		RE::TESObjectREFR* best = nullptr;
		float bd = radius;
		const auto ppos = pc->GetPosition();
		ForCachedStones([&](RE::TESObjectREFR* r, const std::string& key) {   // 11.12.: cached stones (was a reference scan every 2 s)
			if (r->IsDisabled() || !r->Get3D() || r->GetPosition().GetDistance(ppos) > radius + 200.0f) return;
			{
				std::scoped_lock l(st.lock);
				if (key.empty() || !Open(st, key)) return;
				if (Cleansed(st, key) && (!RemnantsAllowed(st, key) || !IsRemnantRef(r->GetFormID()))) return;
			}
			float d = r->GetPosition().GetDistance(around);
			if (d < bd) {
				bd = d;
				best = r;
			}
		});
		return best;
	}

	void SetLumiFxAnchor(const RE::NiPoint3& p)
	{
		g_lumiAnchor = p;
		g_lumiAnchorOk = true;
	}

	void LumiChargeFx(double seconds)
	{
		if (!g_lumiAnchorOk || !g_d.ok) return;
		auto& C = LumiFxCfg();
		float dm = DayMult(g_lumiAnchor);
		if (auto orb = FxForm("orb", "EE_NightOrb_Gold")) FxAdd(orb, g_lumiAnchor, {}, seconds + 0.06, 0.12f, static_cast<float>(JNum(C, "chargeGlow", 0.95)) * dm, 2, 0.0f, 0.0f, true);
		if (auto light = FxForm("light", "EE_NightOrbLight_Gold")) FxAdd(light, g_lumiAnchor, {}, seconds + 0.06, 1.0f, 1.0f, 0, 0.0f, 0.0f, true);
	}

	double LumiBolt(RE::TESObjectREFR* stone, const RE::NiPoint3& from, RE::TESObjectREFR* lumiRef)
	{
		if (!stone || stone->IsDisabled() || !g_d.ok) return 0.0;
		auto& C = LumiFxCfg();
		BoltRt b;
		b.from = from;
		b.to = stone->GetPosition();
		b.to.z += static_cast<float>(JNum(C, "impactDz", 70.0));
		b.life = JNum(C, "boltSeconds", 0.3);
		b.scale = static_cast<float>(JNum(C, "boltScale", 2.2)) * DayMult(from);
		if (auto r = FxPlace(FxForm("boltHead", "EE_DIS_FreedFairyLight"), from, b.scale)) b.head = r->CreateRefHandle();
		// 11.12. user test: the glow orbs alone were not visible - a vanilla warm golden shock wave (Turn Undead Mass explosion: no damage,
		// no enchantment, small force) rings out from Lumi when she fires
		if (auto ex = FxSpec("ringExplosion", "0x08C1AC~Skyrim.esm")) {
			if (lumiRef) lumiRef->PlaceObjectAtMe(ex, false);   // explosions go off where they are placed (placing at the player + moving does not work)
			else FxPlace(ex, from, 0.0f);
		}
		// 11.12. user: Lumi sends out a visible "pulse ring" - a warm shock wave of glow orbs expanding from her (horizontal + tilted ring)
		if (auto orb = FxForm("orb", "EE_NightOrb_Gold")) {
			int   n = C.value("ringOrbs", 20);
			float sp = static_cast<float>(JNum(C, "ringSpeed", 520.0)), sc = static_cast<float>(JNum(C, "ringScale", 0.42)) * DayMult(from);
			for (int ring = 0; ring < 2; ++ring)
				for (int k = 0; k < n; ++k) {
					float a = 6.2831853f * k / n;
					RE::NiPoint3 dir = ring == 0 ? RE::NiPoint3{ std::cos(a), std::sin(a), 0.0f } : RE::NiPoint3{ std::cos(a) * 0.7f, std::sin(a) * 0.7f, std::sin(a + 1.57f) * 0.7f };
					FxAdd(orb, from + dir * 8.0f, dir * (ring == 0 ? sp : sp * 0.75f), JNum(C, "ringLife", 0.45), sc, sc * 0.15f, 0, 0.0f, 2.2f);
				}
		}
		if (auto r = FxPlace(FxForm("light", "EE_NightOrbLight_Gold"), from, 1.0f)) b.light = r->CreateRefHandle();
		g_bolts.push_back(b);
		return b.life;
	}

	int LumiPulse(RE::TESObjectREFR* stone, const RE::NiPoint3& from)
	{
		if (!stone || stone->IsDisabled() || !g_d.ok) return 0;
		auto at = stone->GetPosition();
		at.z += static_cast<float>(JNum(LumiFxCfg(), "impactDz", 70.0));
		// vanilla golden sun-burst impact placed AT the stone (before a break disables it); break: plus the ring wave
		if (auto ex = FxSpec("impactExplosion", "0x018F01~Dawnguard.esm")) stone->PlaceObjectAtMe(ex, false);
		int r = StrikeDarkstone(stone, nullptr, 1, true);
		if (r == 2)
			if (auto ex = FxSpec("ringExplosion", "0x08C1AC~Skyrim.esm")) stone->PlaceObjectAtMe(ex, false);
		if (r > 0) ImpactFx(at, r == 2);
		logger::info("forest progress: Lumi pulse at dark stone {:08X} from ({:.0f}, {:.0f}, {:.0f}) -> {}", stone->GetFormID(), from.x, from.y, from.z,
			r == 2 ? "destroyed" : r == 1 ? "hit" : "no effect");
		return r;
	}

	void OnGameLoaded()
	{
		g_loaded = false;
		g_strikes.clear();
		g_lastStrike.clear();
		g_shaded.clear();
		g_alphaFix.clear();
		g_seen.clear();
		g_dead.clear();
		g_fairies.clear();     // fairies in the loaded save are adopted again by FairyTick
		g_hazed.clear();      // temporary haze refs of the last session are not in the save as far as the DLL knows
		g_hazedIds.clear();   // ... they are found by the stone cache's cell scans and removed (orphans)
		ClearStoneCache();
		g_stoneNext.clear();
		g_freed.clear();
		g_fx.clear();
		g_bolts.clear();
		g_lumiAnchorOk = false;
		g_piles.clear();
		g_visit = {};
		g_lastWorld.clear();
		g_returnAt = -1.0;
		g_lastHud.clear();
		g_sweep = true;
		g_wildSpawns.clear();
		g_calmBeasts.clear();
		g_wildStrikes.clear();
		Bosses::OnGameLoaded();
		g_loaded = true;
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		// C2b one-time migration: zones already open under the old rule keep their guardian as done (guardianLegacy)
		if (!Fj(st).value("c2b", false)) {
			std::scoped_lock l2(g_dLock);
			auto& fw = Fw(st);
			for (auto& z : g_d.zones) {
				if (!z.value("guardian", json::object()).value("enforced", false) || !OpenZOld(st, z)) continue;
				if (!fw["guardianLegacy"].is_object()) fw["guardianLegacy"] = json::object();
				fw["guardianLegacy"][z.value("key", std::string())] = true;
				logger::info("forest progress: zone {} was open before the guardian fights - counts as done (legacy)", z.value("key", std::string()));
			}
			fw["c2b"] = true;
			st.Touch();
		}
		auto f = Fj(st);
		logger::info("forest progress: game loaded - stones {}, upgrades {}, feast {}", f.value("stones", json::object()).dump(), f.value("upg", json::object()).dump(),
			f.value("feast", 0));
	}
}
