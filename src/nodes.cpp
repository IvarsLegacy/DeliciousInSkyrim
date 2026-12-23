#include "nodes.h"
#include "craft.h"
#include "skills.h"
#include "forestprog.h"
#include "story.h"
#include "config.h"
#include "espindex.h"
#include "garden.h"
#include "gathering.h"
#include "ui_story.h"
#include "util.h"

namespace DIS::Nodes
{
	namespace
	{
		struct Resolved
		{
			std::unordered_map<RE::FormID, std::string> nodeOfBase;  // ACTI base -> node id
			std::map<std::string, RE::BGSSoundDescriptorForm*> sounds;
			RE::TESBoundObject* rockBurst{ nullptr };
			RE::TESBoundObject* woodBurst{ nullptr };
			struct Fallback
			{
				std::vector<RE::FormID>   forms;
				std::vector<std::string>  keywords;
				std::vector<std::string>  nameHints, modelHints;  // lower case
				std::string               tierRule;  // "axeUpgrade" or a number
			};
			std::map<std::string, Fallback> fallback;  // axe / pickaxe (vanilla - only for messages unless vanillaToolFallback)
			std::map<std::string, std::vector<std::pair<RE::TESObjectWEAP*, int>>> tools;  // phase B: kind -> (WEAP, tier)
		};
		Resolved   g_r;
		std::mutex g_lock;

		// damage dealt per node ref lives in State::nodeHits (saved in the co-save: a partly struck node keeps its damage over
		// save/load and is reset by loading an older save)
		std::string HitKey(RE::FormID id) { return std::format("{:08X}", id); }
		double GetHits(RE::FormID id)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			auto it = st.nodeHits.find(HitKey(id));
			return it != st.nodeHits.end() && it->is_number() ? it->get<double>() : 0.0;
		}
		void SetHits(RE::FormID id, double v)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			if (!st.nodeHits.is_object()) st.nodeHits = json::object();
			if (v <= 0.0) st.nodeHits.erase(HitKey(id));
			else {
				if (st.nodeHits.size() > 300 && !st.nodeHits.contains(HitKey(id))) st.nodeHits.erase(st.nodeHits.begin());  // stale refs of old generations
				st.nodeHits[HitKey(id)] = v;
			}
			st.Touch();
		}
		std::unordered_map<RE::FormID, std::chrono::steady_clock::time_point>  g_lastHit;  // node ref -> last counted strike
		std::chrono::steady_clock::time_point                                  g_lastHint{};
		std::map<std::string, int>                                             g_override; // tool -> forced tier (>= 0)
		std::atomic_int                                                        g_ownedAxe{ -1 }, g_ownedPick{ -1 };  // best owned tool tier (-1 none)
		std::recursive_mutex                                                   g_hitLock;  // g_hits / g_lastHit (game thread + Papyrus test natives)

		// zone from the forest layout (gen_forest.py: wavy ridges between the four zones, south -> north), same in both forests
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

		double MNum(const char* k, double def) { return JNum(Data::Get()->mining, k, def); }

		void Hint(const std::string& text)
		{
			auto now = std::chrono::steady_clock::now();
			if (now - g_lastHint < std::chrono::milliseconds(2500)) return;
			g_lastHint = now;
			Game::Notify(text);
		}

		void Play(const std::string& key, RE::TESObjectREFR* at)
		{
			RE::BGSSoundDescriptorForm* d = nullptr;
			{
				std::scoped_lock l(g_lock);
				auto it = g_r.sounds.find(key);
				if (it != g_r.sounds.end()) d = it->second;
			}
			auto am = RE::BSAudioManager::GetSingleton();
			if (!d || !am || !at) return;
			RE::BSSoundHandle h;
			am->BuildSoundDataFromDescriptor(h, d);
			h.SetPosition(at->GetPosition());
			if (auto n = at->Get3D()) h.SetObjectToFollow(n);
			h.Play();
		}

		int TierMin() { return static_cast<int>(JNum(Data::Get()->mining, "toolTierMin", 0.0)); }
		int TierMax() { return static_cast<int>(JNum(Data::Get()->mining, "toolTierMax", 8.0)); }

		struct ToolHit
		{
			std::string kind;     // "axe" / "pickaxe" ("" = no Delicious tool)
			int         tier{ 0 };
			std::string vanilla;  // kind of a vanilla / foreign axe or pickaxe that does NOT count (closed economy)
		};

		// tool kind + tier of a weapon (phase B): Delicious tools carry DIS_ToolAxe / DIS_ToolPickaxe + DIS_ToolTier0..8.
		// Vanilla Woodcutter's Axe / war axes / pickaxes only count with DeliciousCore.json "vanillaToolFallback": true (tier 0, tests);
		// otherwise they are only recognised for the message "<weapon> does not work here".
		ToolHit ToolOf(RE::TESObjectWEAP* w)
		{
			ToolHit out;
			if (!w) return out;
			auto kw = Data::Get()->mining.value("toolKeywords", json::object());
			std::string kAxe = kw.value("axe", std::string("DIS_ToolAxe")), kPick = kw.value("pickaxe", std::string("DIS_ToolPickaxe"));
			std::string pre = kw.value("tierPrefix", std::string("DIS_ToolTier"));
			if (w->HasKeywordString(kAxe)) out.kind = "axe";
			else if (w->HasKeywordString(kPick)) out.kind = "pickaxe";
			if (!out.kind.empty()) {
				out.tier = TierMin();
				for (int t = TierMax(); t >= TierMin(); --t)
					if (w->HasKeywordString(pre + std::to_string(t))) {
						out.tier = t;
						break;
					}
				return out;
			}
			std::string vk;
			int         vt = 0;
			{
				std::scoped_lock l(g_lock);
				auto tierOf = [](const Resolved::Fallback& fb) -> int { return (std::max)(0, std::atoi(fb.tierRule.c_str())); };
				// exact forms first: the vanilla Pickaxe carries WeapTypeWarAxe and would otherwise count as an axe
				for (auto& [k, fb] : g_r.fallback)
					if (vk.empty() && std::find(fb.forms.begin(), fb.forms.end(), w->GetFormID()) != fb.forms.end()) {
						vk = k;
						vt = tierOf(fb);
					}
				// then name / model hints (other pickaxes - DLC, mods - are war axes by keyword too): "pick" in the name, "pickaxe" in the model
				std::string nm = Lower(std::string(w->GetName() ? w->GetName() : ""));
				std::string md = Lower(std::string(w->GetModel() ? w->GetModel() : ""));
				for (auto& [k, fb] : g_r.fallback) {
					if (!vk.empty()) break;
					bool hit = false;
					for (auto& x : fb.nameHints) hit = hit || (!x.empty() && nm.find(x) != std::string::npos);
					for (auto& x : fb.modelHints) hit = hit || (!x.empty() && md.find(x) != std::string::npos);
					if (hit) {
						vk = k;
						vt = tierOf(fb);
					}
				}
				for (auto& [k, fb] : g_r.fallback)
					for (auto& x : fb.keywords)
						if (vk.empty() && w->HasKeywordString(x)) {
							vk = k;
							vt = tierOf(fb);
						}
			}
			if (vk.empty()) return out;
			if (Config::Get().vanillaToolFallback) {
				out.kind = vk;
				out.tier = vt;
			} else
				out.vanilla = vk;
			return out;
		}

		std::string ToolName(const std::string& tool) { return tool == "axe" ? "axe" : "pickaxe"; }

		// tool names per tier from economy.json mining.toolNames (plan 4.2 / 4.3: tier names follow the ingot tiers)
		std::string TierToolName(const std::string& kind, int tier)
		{
			auto names = Data::Get()->mining.value("toolNames", json::object()).value(kind, json::array());
			if (names.is_array() && tier >= 0 && tier < static_cast<int>(names.size()) && names[tier].is_string()) return names[tier].get<std::string>();
			return std::format("{} (tier {})", kind == "axe" ? "Axe" : "Pickaxe", tier);
		}
		// "a Copper Pickaxe", "an Azure Forester's Axe", "Fennel's Pick" (possessive names without article)
		std::string WithArticle(const std::string& name)
		{
			if (name.empty() || name.find("'s ") != std::string::npos) return name;
			char c = static_cast<char>(std::tolower(static_cast<unsigned char>(name[0])));
			return (std::string("aeiou").find(c) != std::string::npos ? "an " : "a ") + name;
		}
		std::string Fill(std::string t, const std::map<std::string, std::string>& v)
		{
			for (auto& [k, x] : v)
				for (auto p = t.find("{" + k + "}"); p != std::string::npos; p = t.find("{" + k + "}", p + x.size())) t.replace(p, k.size() + 2, x);
			return t;
		}
		std::string Msg(const char* key, const char* def) { return Data::Get()->mining.value("messages", json::object()).value(key, std::string(def)); }
		std::map<std::string, std::string> MsgVars(const NodeDef& n, const std::string& toolName)
		{
			auto need = TierToolName(n.tool, (std::max)(0, n.minTool));
			return { { "kind", ToolName(n.tool) }, { "a_kind", WithArticle(ToolName(n.tool)) }, { "target", n.kind == "rock" ? "rock" : "stump" },
				{ "need", need }, { "a_need", WithArticle(need) }, { "tier", std::to_string((std::max)(0, n.minTool)) },
				{ "tool", toolName.empty() ? ToolName(n.tool) : toolName } };
		}

		struct StrikeResult
		{
			std::string message;
			std::string hint;  // refused strike (wrong / too weak tool)
			bool        broke{ false };
		};

		// the node yield (rocks): ore / raw stone with stars (stones without), rich x2, ore by-catch stone, mining perks, XP
		std::string BreakRock(const NodeDef& n, int zone, bool night, int tier, const Craft::Mats& mats)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			Rules::EnsureStarted(*cat, st);
			auto& M = cat->mining;
			int lvl = st.Level(Skill::kMining);
			int count = Rng::Range(n.yieldMin, n.yieldMax);
			bool isStone = !n.ore;
			double extraStone = 0.0, doubleOre = 0.0;
			if (auto p = M.find("perks"); p != M.end() && p->is_array())
				for (auto& k : *p) {
					if (!k.is_object() || k.value("level", 99) > lvl) continue;
					extraStone += k.value("extraStone", 0.0);
					doubleOre += k.value("doubleOreChance", 0.0);
				}
			if (isStone) count += static_cast<int>(extraStone);
			if (n.rich) count = static_cast<int>(std::round(count * JNum(M, "richYieldMult", 2.0)));
			count += ForestProg::YieldExtra(count);  // phase C2a: Thornvale's "Bountiful Gathering"
			// user 12.12.: level perk + skill (Vein Reader) + tool material are added up and rolled once
			count = Craft::Extra(st, mats, night, isStone ? 0.0 : doubleOre, Skills::RankOf(st, "vein_reader") > 0 ? Skills::Val("vein_reader", "chance", 0.15) : 0.0, count);
			int up = Rng::Chance(Craft::P(st, mats, "star")) ? 1 : 0;
			auto fx = Rules::ComputeEffects(*cat, st);
			auto item = cat->FindItem(n.item);
			auto rs = cat->gather.rarityShift.find(n.rarity);
			int  z = std::clamp(zone, 1, 4);
			double mu = 1.0 + 0.15 * (lvl - 1) + JNum(M, "toolStarBonusPerTier", 0.075) * (std::max)(0, tier) + cat->gather.zoneBonus[z - 1] + (night ? cat->gather.nightBonus : 0.0) +
			            (rs != cat->gather.rarityShift.end() ? rs->second : 0.0);
			if (Skills::RankOf(st, "deep_seam") > 0) mu += Skills::Val("deep_seam", "mu", 0.5);   // block 7 (adjusted: stars, not regrowth)
			std::vector<std::string> parts;
			int lost = 0;
			auto book = [&](const std::string& id, int units, bool stars, int up = 0) {
				const Item* it = cat->FindItem(id);
				if (!it || units <= 0) return;
				StarCounts by{};
				for (int i = 0; i < units; ++i) by[(stars && !it->noStars ? (std::min)(kStars, Rng::RollStar(mu, cat->gather.sigma) + up) : 1) - 1]++;
				int stored = 0;
				for (int s = 1; s <= kStars; ++s)
					if (by[s - 1] > 0) {
						auto r = Rules::AddGathered(*cat, st, id, s, by[s - 1]);
						stored += r.stored;
						lost += r.lost;
					}
				st.stats.gatheredUnits += units;
				parts.push_back(DescribeGain(*cat, id, by, &st));  // "Fieldstone +1 · Storage 266/300" (no stars for stones)
			};
			book(n.item, count, true, up);
			// ore veins: 25 % one raw stone of the zone on top
			if (!isStone && Rng::Chance(JNum(M, "oreStoneChance", 0.25))) {
				auto zs = M.value("zoneStone", json::object()).value(night ? "night" : "day", json::array());
				if (zs.is_array() && zs.size() >= static_cast<std::size_t>(z) && zs[z - 1].is_string()) book("stone_" + zs[z - 1].get<std::string>(), 1, false);
			}
			// block 7: Gem Glint - no gems exist in the economy, a pinch of fairy dust instead
			bool glint = Skills::RankOf(st, "gem_glint") > 0;
			for (auto& [id, k] : Craft::Finds(st, mats, night, glint ? Skills::Val("gem_glint", "chance", 0.03) : 0.0, glint ? static_cast<int>(Skills::Val("gem_glint", "max", 2)) : 1)) book(id, k, true);
			double xp = n.xp * (n.rich ? 1.5 : 1.0);
			bool notify = Config::Get().notifications;
			Rules::AddXP(*cat, st, Skill::kMining, xp * Rules::GatherXpMult() * (1.0 + Craft::P(st, mats, "xp")), notify);
			Rules::AddXP(*cat, st, Skill::kForest, xp * JNum(M, "forestXpFactor", 0.5), notify);
			Rules::SyncGlobals(*cat, st);
			std::string text;
			for (auto& p : parts) text += (text.empty() ? "" : "\n") + p;  // one toast per gain
			if (lost > 0) text += std::format("\nStorage full: {} lost.", lost);
			if (!item) text = "Unknown node item - see DeliciousCore.log.";
			return text;
		}

		std::string BreakStump(const NodeDef& n, int zone, bool night, int tier, const Craft::Mats& mats)
		{
			// FellTree's gain lines already carry the wood shed fill ("Oak Log +2 (3-star) · Storage 27/60")
			return Gather::FellTree(n.item, zone, night, JNum(Data::Get()->mining, "toolStarBonusPerTier", 0.075) * (std::max)(0, tier), mats);
		}

		void DisableLater(RE::TESObjectREFR* ref)
		{
			RE::ObjectRefHandle h = ref->CreateRefHandle();
			std::thread([h]() {
				std::this_thread::sleep_for(std::chrono::milliseconds(200));
				SafeTask("node disable", [h]() {
					if (auto r = h.get()) {
						if (!r->IsDisabled()) r->Disable();
					}
				});
			}).detach();
		}

		StrikeResult Strike(RE::TESObjectREFR* ref, const NodeDef& n, const std::string& tool, int tier, bool power, bool ignoreCooldown,
			const std::string& toolName, const Craft::Mats& mats)
		{
			StrikeResult res;
			if (!ref || ref->IsDisabled()) return res;
			auto  cat = Data::Get();
			auto& M = cat->mining;
			auto  id = ref->GetFormID();
			auto  now = std::chrono::steady_clock::now();
			std::unique_lock hl(g_hitLock);
			if (!ignoreCooldown) {
				auto it = g_lastHit.find(id);
				if (it != g_lastHit.end() && now - it->second < std::chrono::milliseconds(static_cast<int>(1000.0 * JNum(M, "cooldownSeconds", 1.0)))) return res;
			}
			if (tool != n.tool) {
				Story::Emit("EV_TOOL_WRONG", { { "ref", std::format("{:08X}", id) }, { "node", n.id } });
				res.hint = Fill(Msg("wrongTool", "Use {a_kind} on this {target}."), MsgVars(n, toolName));
				Hint(res.hint);
				return res;
			}
			if (tier < n.minTool) {
				Story::Emit("EV_TOOL_WEAK", { { "ref", std::format("{:08X}", id) }, { "node", n.id } });
				res.hint = Fill(Msg("weak", "Your {tool} is too weak - you need at least {a_need} (tier {tier})."), MsgVars(n, toolName));
				Hint(res.hint);
				return res;
			}
			g_lastHit[id] = now;
			bool   rock = n.kind == "rock";
			int    lvl;
			double critExtra = 0.0, instant = 0.0;
			bool   twice = false, keep = false;
			{
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				lvl = st.Level(rock ? Skill::kMining : Skill::kWoodcutting);
				// material effects of the tool (craft.cpp): Espresso, Azurite (added to the skill below), Starsteel
				twice = Rng::Chance(Craft::P(st, mats, "twice"));
				instant = Craft::P(st, mats, "instant");
				keep = Rng::Chance(Craft::P(st, mats, "keep"));
				if (rock)
					if (auto p = M.find("perks"); p != M.end() && p->is_array())
						for (auto& k : *p)
							if (k.is_object() && k.value("level", 99) <= lvl) critExtra += k.value("critBonus", 0.0);
			}
			// tool power per tier (economy.json mining.toolPower, user correction 09.12.: tier-1 pickaxe on tier-1 ore >= 20 strikes)
			// phase B: index = tier 0..8 (power 1, 2, 4 ... 256)
			double power0 = std::pow(2.0, (std::max)(0, tier));
			if (auto tp = M.find("toolPower"); tp != M.end() && tp->is_array() && tier >= 0 && tier < static_cast<int>(tp->size()) && (*tp)[tier].is_number())
				power0 = (*tp)[tier].get<double>();
			double dmg = power0 * (1.0 + JNum(M, "damagePerLevel", 0.05) * (lvl - 1));
			if (power) dmg *= JNum(M, "powerAttackMult", 1.5);
			if (twice) dmg *= 2.0;
			bool crit = false;
			if (rock) {
				double toolCrit = 0.0;
				if (auto tc = M.find("toolCritBonus"); tc != M.end() && tc->is_array() && tier >= 0 && tier < static_cast<int>(tc->size()) && (*tc)[tier].is_number()) toolCrit = (*tc)[tier].get<double>();
				double p = JNum(M, "critBase", 0.05) + JNum(M, "critPerLevel", 0.01) * lvl + toolCrit + critExtra;
				if (Rng::Chance(std::clamp(p, 0.0, 0.9))) {
					crit = true;
					dmg *= JNum(M, "critMult", 2.0);
				}
			}
			double hp = n.hp * (n.rich ? JNum(M, "richHpMult", 1.5) : 1.0);
			double done = GetHits(id) + dmg;
			// block 7 skills: Lucky Strike (rocks) / Old Growth (stumps) - the node breaks with this strike now and then
			if (auto sk = rock ? "lucky_strike" : "old_growth"; done + 1e-6 < hp && Rng::Chance(instant + (Skills::Rank(sk) > 0 ? Skills::Val(sk, "chance", 0.05) : 0.0))) {
				done = hp;
				res.message = rock ? "Lucky strike!" : "Old growth - one clean blow!";
			}
			SetHits(id, done);
			if (crit) Story::Emit("EV_CRIT", { { "ref", std::format("{:08X}", id) }, { "node", n.id } });
			if (done + 1e-6 < hp) {
				Story::Emit("EV_NODE_HIT", { { "ref", std::format("{:08X}", id) }, { "node", n.id }, { "kind", rock ? "rock" : "stump" }, { "fraction", hp > 0 ? done / hp : 1.0 } });
				Play(rock ? (crit ? "rockCrit" : "rockHit") : "woodHit", ref);
				{   // runde 4: small health bar of the struck rock / stump (hpbar 11.12.: also for the debug strike native)
					const char* nm = ref->GetDisplayFullName();
					StoryUI::NodeHealth(ref, nm && *nm ? nm : (rock ? "Rock" : "Stump"), hp > 0 ? 1.0 - done / hp : 0.0, false, rock ? 0.0f : 175.0f);
				}
				if (Config::Get().debugLog) logger::info("node {} {:08X}: {:.1f}/{:.0f}{}", n.id, id, done, hp, crit ? " crit" : "");
				return res;
			}
			// broken
			{   // 11.12. late (user: the bar kept one point after the break): show the empty bar on the breaking strike
				const char* nm = ref->GetDisplayFullName();
				StoryUI::NodeHealth(ref, nm && *nm ? nm : (rock ? "Rock" : "Stump"), 0.0, false, rock ? 0.0f : 175.0f);
			}
			SetHits(id, 0.0);
			g_lastHit.erase(id);
			hl.unlock();
			Play(rock ? "rockBreak" : "woodBreak", ref);
			RE::TESBoundObject* burst;
			{
				std::scoped_lock l(g_lock);
				burst = rock ? g_r.rockBurst : g_r.woodBurst;
			}
			if (burst) ref->PlaceObjectAtMe(burst, false);
			int  zone = ZoneFromPos(ref->GetPosition());
			bool night = Config::IsNightForest(ref);
			res.message = (res.message.empty() ? std::string() : res.message + "\n") + (rock ? BreakRock(n, zone, night, tier, mats) : BreakStump(n, zone, night, tier, mats));
			res.broke = true;
			Story::Emit("EV_NODE_BROKEN", { { "ref", std::format("{:08X}", id) }, { "node", n.id }, { "kind", rock ? (n.ore ? "ore" : "stone") : "wood" }, { "fraction", 1.0 } });
			if (keep) res.message += rock ? "\nThe rock still holds - strike it again!" : "\nThe stump still stands - strike it again!";
			else DisableLater(ref);
			logger::info("node broken: {} {:08X} zone {}{} tier {} -> {}", n.id, id, zone, night ? " night" : "", tier, res.message);
			return res;
		}

		const NodeDef* NodeOf(RE::TESObjectREFR* ref)
		{
			if (!ref) return nullptr;
			auto base = ref->GetBaseObject();
			if (!base) return nullptr;
			std::string nid;
			{
				std::scoped_lock l(g_lock);
				auto it = g_r.nodeOfBase.find(base->GetFormID());
				if (it == g_r.nodeOfBase.end()) return nullptr;
				nid = it->second;
			}
			return Data::Get()->FindNode(nid);
		}

		class Sinks : public RE::BSTEventSink<RE::TESHitEvent>, public RE::BSTEventSink<RE::TESActivateEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent* e, RE::BSTEventSource<RE::TESHitEvent>*) override
			{
				if (!e || !e->target || !e->cause) return RE::BSEventNotifyControl::kContinue;
				auto pc = RE::PlayerCharacter::GetSingleton();
				if (e->cause.get() != pc) return RE::BSEventNotifyControl::kContinue;
				auto node = NodeOf(e->target.get());
				if (!node) return RE::BSEventNotifyControl::kContinue;
				RE::ObjectRefHandle h = e->target->CreateRefHandle();
				std::string nid = node->id;
				RE::FormID src = e->source;
				bool power = e->flags.any(RE::TESHitEvent::Flag::kPowerAttack);
				SafeTask("node hit", [h, nid, src, power]() {
					auto ref = h.get();
					auto cat = Data::Get();
					auto n = cat->FindNode(nid);
					if (!ref || !n) return;
					auto pc = RE::PlayerCharacter::GetSingleton();
					auto w = RE::TESForm::LookupByID<RE::TESObjectWEAP>(src);
					auto th = ToolOf(w);
					std::string tool = th.kind;
					int         tier = th.tier;
					{
						std::scoped_lock l(g_lock);
						if (auto o = g_override.find(tool); !tool.empty() && o != g_override.end() && o->second >= 0) tier = o->second;
					}
					std::string wname = w && w->GetName() ? std::string(w->GetName()) : std::string();
					if (tool.empty()) {
						// closed economy (phase B): vanilla tools do not count - the message names the exact Delicious tool needed
						if (!th.vanilla.empty() && th.vanilla == n->tool)
							Hint(Fill(Msg("notDelicious", "{tool} does not work here - you need {a_need} (tier {tier}) or better."), MsgVars(*n, wname)));
						else if (!th.vanilla.empty())
							Hint(Fill(Msg("wrongTool", "Use {a_kind} on this {target}."), MsgVars(*n, wname)));
						else
							Hint(Fill(Msg("noTool", "You need {a_need} (tier {tier}) for this {target}."), MsgVars(*n, wname)));
						return;
					}
					NoteTool(w);   // 18.12.2026: a Delicious tool really used counts as owned (bought, found, given back by a mod)
					if (pc && pc->AsActorState() && !pc->AsActorState()->IsWeaponDrawn()) {
						Story::Emit("EV_TOOL_SHEATHED", { { "ref", std::format("{:08X}", ref->GetFormID()) } });
						Hint(Fill(Msg("draw", "Draw your {tool} first."), MsgVars(*n, wname)));
						return;
					}
					auto r = Strike(ref.get(), *n, tool, tier, power, false, wname, Craft::Of(w));
					if (!r.message.empty()) Game::Notify(r.message);
				});
				return RE::BSEventNotifyControl::kContinue;
			}

			RE::BSEventNotifyControl ProcessEvent(const RE::TESActivateEvent* e, RE::BSTEventSource<RE::TESActivateEvent>*) override
			{
				if (!e || !e->objectActivated || e->actionRef.get() != RE::PlayerCharacter::GetSingleton()) return RE::BSEventNotifyControl::kContinue;
				if (auto n = NodeOf(e->objectActivated.get()))
					Hint(n->kind == "rock" ? "Strike the rock with your pickaxe to mine it." : "Strike the stump with your axe to chop it.");
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_sinks;
		bool g_registered = false;
	}

	void Resolve()
	{
		auto     cat = Data::Get();
		Resolved r;
		int      missing = 0;
		for (auto& n : cat->nodes) {
			auto f = EspIndex::Lookup(n.record);
			if (!f) {
				++missing;
				continue;
			}
			r.nodeOfBase[f->GetFormID()] = n.id;
		}
		for (auto& [key, edid] : cat->mining.value("sounds", json::object()).items()) {
			if (!edid.is_string()) continue;
			auto f = EspIndex::Lookup(edid.get<std::string>());
			RE::BGSSoundDescriptorForm* d = nullptr;
			if (f) {
				if (auto s = f->As<RE::TESSound>()) d = s->descriptor;
				else d = f->As<RE::BGSSoundDescriptorForm>();
			}
			if (d) r.sounds[key] = d;
			else logger::warn("nodes: sound {} ({}) not found", key, edid.get<std::string>());
		}
		auto bound = [](RE::TESForm* f) { return f ? f->As<RE::TESBoundObject>() : nullptr; };
		auto debris = cat->mining.value("debris", json::object());
		{   // block 5: an EditorID of the plugin (EE_DIS_RockBurst: quieter stone chunks) or FormID~plugin; vanilla burst as fallback
			std::string spec = debris.value("rock", std::string("0x0E7722~Skyrim.esm"));
			r.rockBurst = bound(spec.find('~') != std::string::npos ? Config::ParseFormSpec(spec) : EspIndex::Lookup(spec));
			if (!r.rockBurst) r.rockBurst = bound(Config::ParseFormSpec("0x0E7722~Skyrim.esm"));
		}
		// wood burst: economy.json debris.wood (EditorID of the plugin or FormID~plugin); EE_DIS_WoodChipBurst only as fallback
		{
			std::string spec = debris.value("wood", std::string("EE_DIS_WoodChipBurst"));
			r.woodBurst = bound(spec.find('~') != std::string::npos ? Config::ParseFormSpec(spec) : EspIndex::Lookup(spec));
			if (!r.woodBurst) {
				logger::warn("nodes: wood burst '{}' not found - using EE_DIS_WoodChipBurst", spec);
				r.woodBurst = bound(EspIndex::Lookup("EE_DIS_WoodChipBurst"));
			}
		}
		for (auto& [kind, fb] : cat->mining.value("fallbackTools", json::object()).items()) {
			Resolved::Fallback x;
			for (auto& s : fb.value("forms", json::array()))
				if (s.is_string())
					if (auto f = Config::ParseFormSpec(s.get<std::string>())) x.forms.push_back(f->GetFormID());
			for (auto& s : fb.value("keywords", json::array()))
				if (s.is_string()) x.keywords.push_back(s.get<std::string>());
			for (auto& s : fb.value("nameContains", json::array()))
				if (s.is_string()) x.nameHints.push_back(Lower(s.get<std::string>()));
			for (auto& s : fb.value("modelContains", json::array()))
				if (s.is_string()) x.modelHints.push_back(Lower(s.get<std::string>()));
			auto t = fb.find("tier");
			x.tierRule = t == fb.end() ? "0" : t->is_string() ? t->get<std::string>() : std::to_string(t->get<int>());
			r.fallback[kind] = std::move(x);
		}
		// phase B tool forms (EE_Tool_Pickaxe0..8 / EE_Tool_Axe0..8)
		for (auto& [kind, arr] : cat->mining.value("toolForms", json::object()).items()) {
			if (!arr.is_array()) continue;
			for (std::size_t t = 0; t < arr.size(); ++t) {
				if (!arr[t].is_string()) continue;
				auto f = EspIndex::Lookup(arr[t].get<std::string>());
				if (auto wf = f ? f->As<RE::TESObjectWEAP>() : nullptr) {
					r.tools[kind].push_back({ wf, static_cast<int>(t) });
					// story fix 10.12.2026: the item name follows economy.json toolNames (tier 0 = "Willa's Pick / Willa's Hatchet", DESIGN/18
					// no. 17) - the plugin still carries the older names, so the runtime name is set here (no ESP change)
					auto nm = TierToolName(kind, static_cast<int>(t));
					if (!nm.empty() && nm.find("(tier") == std::string::npos && wf->GetFullName() != nm) wf->fullName = nm;
				}
				else logger::warn("nodes: tool {} ({}) not found in the plugin", arr[t].get<std::string>(), kind);
			}
		}
		logger::info("nodes: {} node base(s) mapped ({} missing), {} sound(s), bursts rock {} wood {}, fallback hints {} (vanilla tools count: {}), tools axe {} pickaxe {}",
			r.nodeOfBase.size(), missing, r.sounds.size(), r.rockBurst ? "ok" : "MISSING", r.woodBurst ? "ok" : "MISSING", r.fallback.size(),
			Config::Get().vanillaToolFallback ? "yes (debug)" : "no", r.tools["axe"].size(), r.tools["pickaxe"].size());
		std::scoped_lock l(g_lock);
		g_r = std::move(r);
	}

	void RefreshOwned()   // game load: best tiers from the saved flags
	{
		int before = g_ownedAxe.load();
		UpdateOwned();
		if (g_ownedAxe.load() != before) {  // EE_forestaxetier follows the best owned axe (RSF stump spawns)
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			Rules::SyncGlobals(*cat, st);
		}
	}


	void RegisterEvents()
	{
		if (g_registered) return;
		if (auto src = RE::ScriptEventSourceHolder::GetSingleton()) {
			src->AddEventSink<RE::TESHitEvent>(&g_sinks);
			src->AddEventSink<RE::TESActivateEvent>(&g_sinks);
			g_registered = true;
			logger::info("nodes: hit/activate sinks registered");
		}
	}

	std::string DebugStrike(RE::TESObjectREFR* node, const std::string& tool, int tier, bool power)
	{
		if (tool.starts_with("craft:")) return Craft::Debug(Lower(tool.substr(6)));   // tests only
		auto n = NodeOf(node);
		if (!n) return "Not a Delicious node.";
		auto m = tool.find(':') != std::string::npos ? Craft::Parse(Lower(tool)) : Craft::OfTool(Lower(tool), tier);   // "pickaxe:starsteel:wood_sand"
		auto r = Strike(node, *n, m.kind, tier, power, true, {}, m);
		if (r.message.empty() && !r.hint.empty()) return r.hint;
		if (r.message.empty()) {
			return std::format("{}: {:.1f}/{:.0f}", n->id, GetHits(node->GetFormID()), n->hp * (n->rich ? JNum(Data::Get()->mining, "richHpMult", 1.5) : 1.0));
		}
		return r.message;
	}

	void SetToolOverride(const std::string& tool, int tier)
	{
		std::scoped_lock l(g_lock);
		if (tier < 0) g_override.erase(Lower(tool));  // phase B: tier 0 is a real tier, -1 = automatic again
		else g_override[Lower(tool)] = tier;
	}

	int BestOwnedTier(const std::string& kind) { return Lower(kind) == "axe" ? g_ownedAxe.load() : g_ownedPick.load(); }

	// 18.12.2026 (user): Delicious never reads the inventory. Owned tools are what Delicious handed over (GiveItem: starter tools,
	// tool bench, custom tools, Willa's bow) plus every Delicious tool the player really strikes a node with (hit event) - like
	// the Star Mine scripts, which only look at the tool that hits. Saved in flags "toolsOwned" (A3, P2, B1 ...) and "toolsBest".
	void UpdateOwned()
	{
		int best[2] = { -1, -1 };
		{
			auto&            st = State::Get();
			std::scoped_lock l(st.lock);
			auto b = st.flags.value("toolsBest", json::array());
			for (int i = 0; i < 2 && i < static_cast<int>(b.size()); ++i)
				if (b[i].is_number_integer()) best[i] = b[i].get<int>();
			for (auto& x : st.flags.value("toolsOwned", json::array()))
				if (x.is_string() && x.get<std::string>().size() >= 2) {
					auto c = x.get<std::string>();
					int  t = std::atoi(c.c_str() + 1);
					if (c[0] == 'A') best[0] = (std::max)(best[0], t);
					if (c[0] == 'P') best[1] = (std::max)(best[1], t);
				}
		}
		g_ownedAxe = best[0];
		g_ownedPick = best[1];
	}

	// game thread: one weapon Delicious gave or the player struck with - remembered as owned
	void NoteTool(RE::TESForm* obj)
	{
		if (!obj || !obj->IsWeapon()) return;
		static std::vector<std::pair<RE::TESForm*, int>> s_bows;   // resolved once, no string lookups per call
		static bool                                      s_bowsDone = false;
		if (!s_bowsDone) {
			s_bowsDone = true;
			for (auto& b : Data::Get()->craft.value("bows", json::array()))
				if (auto f = EspIndex::Lookup(b.value("form", std::string()))) s_bows.emplace_back(f, b.value("tier", 0));
		}
		std::vector<std::pair<RE::TESObjectWEAP*, int>> axes, picks;
		{
			std::scoped_lock l(g_lock);
			if (auto it = g_r.tools.find("axe"); it != g_r.tools.end()) axes = it->second;
			if (auto it = g_r.tools.find("pickaxe"); it != g_r.tools.end()) picks = it->second;
		}
		std::string code;
		int         kind = -1, tier = -1;
		if (auto m = Craft::Of(obj); m.custom) kind = m.kind == "axe" ? 0 : 1, tier = TierMax();
		else if (m.kind == "bow") {
			for (auto& [f, t] : s_bows)
				if (obj == f) code = std::format("B{}", t);
		}
		for (auto& [w, t] : axes)
			if (obj == w) kind = 0, tier = t, code = std::format("A{}", t);
		for (auto& [w, t] : picks)
			if (obj == w) kind = 1, tier = t, code = std::format("P{}", t);
		if (code.empty() && kind < 0) return;
		int before = g_ownedAxe.load();
		{
			auto&            st = State::Get();
			std::scoped_lock l(st.lock);
			bool changed = false;
			if (!code.empty()) {
				auto owned = st.flags.value("toolsOwned", json::array());
				if (std::find(owned.begin(), owned.end(), json(code)) == owned.end()) {
					owned.push_back(code);
					st.flags["toolsOwned"] = owned;
					changed = true;
				}
			}
			if (kind >= 0) {
				auto b = st.flags.value("toolsBest", json::array({ -1, -1 }));
				while (b.size() < 2) b.push_back(-1);
				if (!b[kind].is_number_integer() || b[kind].get<int>() < tier) {
					b[kind] = tier;
					st.flags["toolsBest"] = b;
					changed = true;
				}
			}
			if (changed) st.Touch();
			else return;
		}
		UpdateOwned();
		if (g_ownedAxe.load() != before) {  // EE_forestaxetier follows the best owned axe (RSF stump spawns)
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			Rules::SyncGlobals(*cat, st);
		}
	}

	bool GiveItem(const std::string& editorId, int count, bool silent)
	{
		auto pc = RE::PlayerCharacter::GetSingleton();
		auto f = EspIndex::Lookup(editorId);
		auto b = f ? f->As<RE::TESBoundObject>() : nullptr;
		if (!pc || !b || count <= 0) {
			logger::warn("nodes: cannot give {} x{} ({})", editorId, count, b ? "no player" : "form not found");
			return false;
		}
		pc->AddObjectToContainer(b, nullptr, count, nullptr);
		if (b->IsWeapon()) NoteTool(b);   // 18.12.2026: owned tools = what Delicious hands over (no inventory scan)
		if (!silent) Game::Notify(std::format("{} added.", b->GetName() ? b->GetName() : editorId.c_str()));
		logger::info("nodes: gave {} x{} to the player", editorId, count);
		return true;
	}

	std::string GiveStarterTools(bool force)
	{
		auto  cat = Data::Get();
		auto  cfg = cat->mining.value("starterTools", json::object());
		auto& st = State::Get();
		{
			std::scoped_lock l(st.lock);
			if (!force && st.flags.value("starterTools", false)) return "Starter tools were already given in this save.";
		}
		int n = 0;
		for (auto& it : cfg.value("items", json::array()))
			if (it.is_string() && GiveItem(it.get<std::string>(), 1, true)) ++n;
		if (n > 0) {  // only a successful hand-over counts (a missing record must not use up the one-time gift)
			std::scoped_lock l(st.lock);
			st.flags["starterTools"] = true;
			st.Touch();
		}
		auto msg = cfg.value("message", std::string("You received your first tools."));
		if (n > 0) Game::Notify(msg);
		UpdateOwned();
		logger::info("nodes: starter tools given ({} item(s){})", n, force ? ", forced" : "");
		return n > 0 ? msg : std::string("Starter tools not found in the plugin (see DeliciousCore.log).");
	}

	void Tick()
	{
		Craft::Tick();   // 18.12.2026: owned tools no longer here - RefreshOwned() on inventory changes (InvSink) and game load
		// starter tools: for now on the first visit of the garden (trigger "gardenEntry"); trigger "story" = only DIS.GiveStarterTools()
		auto cfg = Data::Get()->mining.value("starterTools", json::object());
		if (cfg.value("trigger", std::string("gardenEntry")) != "gardenEntry") return;
		if (Story::OwnsStarterTools()) return;  // phase C1: Lumi hands them over (tutorial step "tools"; story.cpp gives them when the tutorial is off)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			if (st.flags.value("starterTools", false)) return;
		}
		if (Garden::PlayerInGarden()) GiveStarterTools(false);
	}

	std::string ToolInfo(RE::TESForm* form)
	{
		auto w = form ? form->As<RE::TESObjectWEAP>() : nullptr;
		if (!w) return "not a weapon";
		auto th = ToolOf(w);
		if (th.kind.empty()) return th.vanilla.empty() ? std::string("none") : "vanilla " + th.vanilla + " (does not count)";
		return std::format("{} {} {}", th.kind, th.tier, TierToolName(th.kind, th.tier));
	}

	bool ToolOfWeapon(RE::TESObjectWEAP* w, std::string& kind, int& tier)
	{
		auto th = ToolOf(w);
		if (th.kind.empty()) return false;
		kind = th.kind;
		tier = th.tier;
		std::scoped_lock l(g_lock);
		if (auto o = g_override.find(kind); o != g_override.end() && o->second >= 0) tier = o->second;
		return true;
	}

	std::string ToolTierName(const std::string& kind, int tier) { return TierToolName(kind, tier); }

	const NodeDef* NodeDefOf(RE::TESObjectREFR* node) { return node ? NodeOf(node) : nullptr; }

	std::string Describe(RE::TESObjectREFR* node)
	{
		auto n = NodeOf(node);
		if (!n) return {};
		return std::format("{} {:.1f}/{:.0f}", n->id, GetHits(node->GetFormID()), n->hp * (n->rich ? JNum(Data::Get()->mining, "richHpMult", 1.5) : 1.0));
	}
}
