#include "keeneye.h"
#include "forestprog.h"
#include "skills.h"
#include "nodes.h"
#include "gathering.h"
#include "ui_story.h"
#include "espindex.h"
#include "config.h"
#include "util.h"
#include <unordered_set>

namespace DIS::KeenEye
{
	namespace
	{
		using json = nlohmann::json;

		struct Glint
		{
			RE::ObjectRefHandle ref;
			RE::FormID          target{ 0 };
			bool                animal{ false };
			float               phase{ 0.0f };   // fix 1211b: own twinkle phase
		};

		struct Rt
		{
			bool                                   resolved{ false };
			std::unordered_set<RE::FormID>         day, night, seedPods, track;   // base forms (track: block 7 Tracker, big game)
			std::unordered_set<RE::FormID>         forageAll;              // tutorial target: every forage base of both lists
			RE::TESBoundObject*                    glintBase{ nullptr };
			json                                   cfg;
			std::vector<Glint>                     pool;
			double                                 nextScan{ 0.0 }, nextFollow{ 0.0 }, nextTwinkle{ 0.0 };
			int                                    logs{ 0 };
		} g;

		double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

		void Resolve()
		{
			if (g.resolved) return;
			g.resolved = true;
			g.cfg = Skills::Values("keen_eye");   // block 7: Keen Eye lives in the skill tree now
			auto fill = [](const json& arr, std::unordered_set<RE::FormID>& out) {
				for (auto& e : arr)
					if (e.is_string())
						if (auto f = EspIndex::Lookup(e.get<std::string>())) {
							out.insert(f->GetFormID());
							if (e.get<std::string>().starts_with("EE_Forage_")) g.forageAll.insert(f->GetFormID());
							if (e.get<std::string>().find("seed_pod") != std::string::npos) g.seedPods.insert(f->GetFormID());
						}
			};
			fill(g.cfg.value("forms", json::array()), g.day);
			fill(g.cfg.value("nightForms", json::array()), g.night);
			for (auto& e : Skills::Values("tracker").value("forms", json::array()))
				if (e.is_string())
					if (auto f = EspIndex::Lookup(e.get<std::string>())) g.track.insert(f->GetFormID());
			if (auto f = EspIndex::Lookup(g.cfg.value("glint", std::string("EE_DIS_KeenEyeGlint")))) g.glintBase = f->As<RE::TESBoundObject>();
			logger::info("keen eye: {} day + {} night base form(s), glint {}", g.day.size(), g.night.size(), g.glintBase ? "ok" : "MISSING");
		}

		void ClearPool()
		{
			for (auto& gl : g.pool)
				if (auto r = gl.ref.get()) {
					r->Disable();
					r->SetDelete(true);
				}
			g.pool.clear();
		}

		bool Standing(RE::TESObjectREFR* r)
		{
			if (!r || r->IsDisabled() || r->IsDeleted() || (r->formFlags & RE::TESObjectREFR::RecordFlags::kHarvested) || !r->Is3DLoaded()) return false;
			if (auto a = r->As<RE::Actor>(); a && a->IsDead()) return false;
			return true;
		}

		RE::NiPoint3 GlintPos(RE::TESObjectREFR* r)
		{
			auto  p = r->GetPosition();
			float top = 30.0f;
			if (auto root = r->Get3D()) top = (root->worldBound.center.z + root->worldBound.radius * 0.6f) - p.z;
			top = std::clamp(top, 12.0f, 160.0f);
			p.z += top + static_cast<float>(g.cfg.value("aboveTop", 22.0));
			return p;
		}

		// fix 11.12. b (user: glints invisible by day): the glint mesh is a small golden star sparkle now (alpha blended, not additive);
		// it twinkles gently here (20 Hz): slow breathing of its size plus a short brighter flare now and then, each glint with its own phase.
		void Twinkle(double now)
		{
			if (g.pool.empty() || now < g.nextTwinkle) return;
			g.nextTwinkle = now + 0.045;
			float  amp = static_cast<float>(g.cfg.value("twinkleAmp", 0.18)), flareAmp = static_cast<float>(g.cfg.value("flareAmp", 0.45));
			double hz = g.cfg.value("twinkleHz", 0.8), flareHz = g.cfg.value("flareHz", 0.21);
			for (auto& gl : g.pool) {
				if (!gl.target) continue;
				auto r = gl.ref.get();
				if (!r || r->IsDisabled()) continue;
				auto root = r->Get3D();
				if (!root) continue;
				float t = static_cast<float>(now);
				float br = std::sin(t * 6.2831853f * static_cast<float>(hz) + gl.phase);
				float fl = std::sin(t * 6.2831853f * static_cast<float>(flareHz) + gl.phase * 1.7f);
				fl = fl > 0.0f ? std::pow(fl, 12.0f) : 0.0f;
				root->local.scale = (std::max)(0.2f, 1.0f + amp * br + flareAmp * fl);
				RE::NiUpdateData ud;
				root->Update(ud);
			}
		}
	}

	// ---------------------------------------------------------------- block 7: look info of the skills Herbal Lore (forage),
	// Forester's Eye + Bark Reader (stumps), Stone Sense (rocks), River Sense (fishing spots, from afar). Candidates collected once per
	// second (one range scan), the one nearest to the view direction (player heading / pitch) every 0.25 s; text only on a change.
	namespace
	{
		struct Look
		{
			std::vector<RE::ObjectRefHandle> cand;
			double         nextScan{ 0.0 }, nextPick{ 0.0 };
			RE::FormID     shown{ 0 };
			bool           any{ false };
			std::unordered_set<RE::FormID> fishBases;
			bool           fishResolved{ false };
		} g_look;

		std::string LikelyStar(double mu)
		{
			auto cat = DIS::Data::Get();
			auto d = Rng::StarDistribution(mu, cat ? cat->gather.sigma : 0.85);
			int  b = 0;
			for (int i = 1; i < kStars; ++i)
				if (d[i] > d[b]) b = i;
			return std::format("most likely {}★", b + 1);
		}

		std::string InfoFor(RE::TESObjectREFR* r, std::string& title)
		{
			auto cat = DIS::Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			auto b = r->GetBaseObject();
			const char* nm = r->GetDisplayFullName();
			title = nm && *nm ? nm : "";
			int  zone = Config::IsInForest(r) || Config::IsNightForest(r) ? Config::ZoneOf(r) : 1;
			bool night = Config::IsNightForest(r);
			int  z = std::clamp(zone, 1, 4);
			if (b && g.forageAll.contains(b->GetFormID()) && Skills::RankOf(st, "herbal_lore") > 0) {
				auto fx = Rules::ComputeEffects(*cat, st);
				double extra = night && Skills::RankOf(st, "night_forager") > 0 ? Skills::Val("night_forager", "mu", 0.5) : 0.0;
				return LikelyStar(Gather::QualityMu(*cat, st, fx, Skill::kForaging, "common", zone, night, extra));
			}
			if (b && g_look.fishBases.contains(b->GetFormID()) && Skills::RankOf(st, "river_sense") > 0) {
				auto fs = st.flags.find("fishSpots");
				if (fs != st.flags.end() && fs->is_object())
					if (auto e = fs->find(std::format("{:08X}", r->GetFormID())); e != fs->end() && e->is_object()) {
						auto sp = e->value("s", std::string());
						if (auto f = cat->fish.find(sp); f != cat->fish.end()) {
							title = "Fishing spot";
							return f->second.name;
						}
					}
				return {};
			}
			if (auto n = Nodes::NodeDefOf(r)) {
				bool stump = n->kind != "rock";
				bool eye = stump ? Skills::RankOf(st, "forester_eye") > 0 : Skills::RankOf(st, "stone_sense") > 0;
				bool bark = stump && Skills::RankOf(st, "bark_reader") > 0;
				if (!eye && !bark) return {};
				std::string t;
				if (eye) {
					int lvl = st.Level(stump ? Skill::kWoodcutting : Skill::kMining);
					double mu = 1.0 + 0.15 * (lvl - 1) + cat->gather.zoneBonus[z - 1] + (night ? cat->gather.nightBonus : 0.0);
					if (!stump && Skills::RankOf(st, "deep_seam") > 0) mu += Skills::Val("deep_seam", "mu", 0.5);
					title = cat->ItemName(n->item) + (n->rich ? " (rich vein)" : "");
					auto item = cat->FindItem(n->item);
					t = item && item->noStars ? std::string("no stars") : LikelyStar(mu);
				}
				if (bark) {
					auto fx = Rules::ComputeEffects(*cat, st);
					double cut = 0.0;
					if (auto it = fx.numbers.find("tvRegenCut"); it != fx.numbers.end()) cut = it->second;
					t += std::format("{}the forest grows fresh wood every {:.0f} h", t.empty() ? "" : " - ", (std::max)(1.0, fx.regenDays * 24.0 - cut));
				}
				return t;
			}
			return {};
		}

		void LookTick(double now)
		{
			if (now < g_look.nextPick) return;
			g_look.nextPick = now + 0.25;
			auto pc = RE::PlayerCharacter::GetSingleton();
			int  lore = Skills::Rank("herbal_lore"), fe = Skills::Rank("forester_eye"), br = Skills::Rank("bark_reader"), ss = Skills::Rank("stone_sense"), rs = Skills::Rank("river_sense");
			bool forest = pc && (Config::IsInForest(pc) || Config::IsNightForest(pc));
			if (!forest || !(lore || fe || br || ss || rs)) {
				if (g_look.any) StoryUI::LookInfo("", "");
				g_look.any = false;
				g_look.shown = 0;
				return;
			}
			if (!g_look.fishResolved) {
				g_look.fishResolved = true;
				for (auto e : { "EE_fishspotforest", "EE_fishspotforest_legendary" })
					if (auto f = EspIndex::Lookup(e)) g_look.fishBases.insert(f->GetFormID());
			}
			float rangeShort = static_cast<float>((std::max)({ Skills::Val("herbal_lore", "range", 700.0), Skills::Val("forester_eye", "range", 900.0), Skills::Val("stone_sense", "range", 900.0) }));
			float rangeFish = rs ? static_cast<float>(Skills::Val("river_sense", "range", 3000.0)) : 0.0f;
			if (now >= g_look.nextScan) {
				g_look.nextScan = now + 1.0;
				g_look.cand.clear();
				if (auto tes = RE::TES::GetSingleton())
					tes->ForEachReferenceInRange(pc, (std::max)(rangeShort, rangeFish), [&](RE::TESObjectREFR* r) {
						auto b = r ? r->GetBaseObject() : nullptr;
						if (!b || r->IsDisabled() || !r->Is3DLoaded()) return RE::BSContainer::ForEachResult::kContinue;
						auto id = b->GetFormID();
						float d = r->GetPosition().GetDistance(pc->GetPosition());
						bool fish = rs && g_look.fishBases.contains(id);
						bool closeBy = d <= rangeShort && ((lore && g.forageAll.contains(id)) || ((fe || br || ss) && Nodes::NodeDefOf(r)));
						if (fish || closeBy) g_look.cand.push_back(r->CreateRefHandle());
						return RE::BSContainer::ForEachResult::kContinue;
					});
			}
			// view direction from the player's heading and pitch
			float yaw = pc->GetAngleZ(), pitch = pc->GetAngleX();
			RE::NiPoint3 dir{ std::sin(yaw) * std::cos(pitch), std::cos(yaw) * std::cos(pitch), -std::sin(pitch) };
			RE::NiPoint3 eye = pc->GetPosition();
			eye.z += 120.0f;
			RE::TESObjectREFR* best = nullptr;
			float bestA = 1e9f;
			for (auto& h : g_look.cand) {
				auto r = h.get().get();
				if (!r || r->IsDisabled() || (r->formFlags & RE::TESObjectREFR::RecordFlags::kHarvested)) continue;
				auto c = r->GetPosition();
				if (auto root = r->Get3D()) c = root->worldBound.center;
				auto v = c - eye;
				float d = v.Length();
				if (d < 1.0f) continue;
				float cosA = (v.x * dir.x + v.y * dir.y + v.z * dir.z) / d;
				float ang = std::acos(std::clamp(cosA, -1.0f, 1.0f));
				float tol = (std::max)(0.05f, std::atan2(60.0f, d));   // ~60 units around the object
				if (ang > tol) continue;
				if (ang / tol < bestA) bestA = ang / tol, best = r;
			}
			if (!best) {
				if (g_look.any) StoryUI::LookInfo("", "");
				g_look.any = false;
				g_look.shown = 0;
				return;
			}
			if (best->GetFormID() == g_look.shown) return;
			std::string title, text = InfoFor(best, title);
			g_look.shown = best->GetFormID();
			if (text.empty()) {
				if (g_look.any) StoryUI::LookInfo("", "");
				g_look.any = false;
				return;
			}
			StoryUI::LookInfo(title.empty() ? "Find" : title, text);
			g_look.any = true;
		}
	}

	void OnGameLoaded()
	{
		g.pool.clear();   // temporary refs of the previous session are gone with the load
		g.resolved = false;
		g.nextScan = g.nextFollow = 0.0;
	}

	RE::TESObjectREFR* NearestForage(const RE::NiPoint3& around, float radius)
	{
		Resolve();
		auto tes = RE::TES::GetSingleton();
		auto pc = RE::PlayerCharacter::GetSingleton();
		if (!tes || !pc) return nullptr;
		RE::TESObjectREFR *best = nullptr, *bestPod = nullptr;
		float bd = radius, bp = radius;
		tes->ForEachReferenceInRange(pc, radius, [&](RE::TESObjectREFR* r) {
			auto b = r ? r->GetBaseObject() : nullptr;
			if (!b || !g.forageAll.contains(b->GetFormID()) || !Standing(r)) return RE::BSContainer::ForEachResult::kContinue;
			float d = r->GetPosition().GetDistance(around);
			if (g.seedPods.contains(b->GetFormID()) && d < bp) bp = d, bestPod = r;
			if (d < bd) bd = d, best = r;
			return RE::BSContainer::ForEachResult::kContinue;
		});
		return bestPod ? bestPod : best;
	}

	void Tick()
	{
		double now = Now();
		LookTick(now);   // block 7
		Twinkle(now);    // fix 1211b
		if (now < g.nextFollow) return;
		auto pc = RE::PlayerCharacter::GetSingleton();
		bool forest = pc && (Config::IsInForest(pc) || Config::IsNightForest(pc));
		int  rank = forest ? (std::min)(3, Skills::Rank("keen_eye")) : 0;
		bool track = forest && Skills::Rank("tracker") > 0;
		if (rank <= 0 && !track) {
			if (!g.pool.empty()) ClearPool();
			g.nextFollow = now + 1.0;
			return;
		}
		Resolve();
		g.nextFollow = now + g.cfg.value("animalSec", 0.25);
		// follow moving animals between the scans
		if (now < g.nextScan) {
			for (auto& gl : g.pool)
				if (gl.animal && gl.target)
					if (auto r = gl.ref.get())
						if (auto t = RE::TESForm::LookupByID<RE::TESObjectREFR>(gl.target); t && Standing(t)) r->SetPosition(GlintPos(t));
			return;
		}
		g.nextScan = now + g.cfg.value("scanSec", 1.0);
		if (!g.glintBase) return;
		auto  rad = g.cfg.value("radius", json::array());
		float radius = rank > 0 && rank < static_cast<int>(rad.size()) ? rad[rank].get<float>() : 0.0f;
		float trackR = track ? static_cast<float>(Skills::Val("tracker", "radius", 2500.0)) : 0.0f;
		bool  nightToo = rank >= g.cfg.value("nightRank", 3);
		auto  tes = RE::TES::GetSingleton();
		if (!tes) return;
		struct Hit
		{
			RE::TESObjectREFR* r;
			float              d;
			bool               animal;
		};
		std::vector<Hit> hits;
		std::vector<RE::TESObjectREFR*> orphans;   // glints of an earlier session saved with the game
		std::unordered_set<RE::FormID> mine;
		for (auto& gl : g.pool)
			if (auto r = gl.ref.get()) mine.insert(r->GetFormID());
		auto ppos = pc->GetPosition();
		tes->ForEachReferenceInRange(pc, (std::max)({ radius, trackR, 2500.0f }), [&](RE::TESObjectREFR* r) {
			auto b = r ? r->GetBaseObject() : nullptr;
			if (!b) return RE::BSContainer::ForEachResult::kContinue;
			if (b == g.glintBase) {
				if (!mine.contains(r->GetFormID()) && !r->IsDeleted()) orphans.push_back(r);
				return RE::BSContainer::ForEachResult::kContinue;
			}
			auto id = b->GetFormID();
			float dist = r->GetPosition().GetDistance(ppos);
			if (track && dist <= trackR && g.track.contains(id) && Standing(r)) {
				hits.push_back({ r, dist, true });
				return RE::BSContainer::ForEachResult::kContinue;
			}
			if (dist > radius) return RE::BSContainer::ForEachResult::kContinue;
			if (!(g.day.contains(id) || (nightToo && g.night.contains(id))) || !Standing(r)) return RE::BSContainer::ForEachResult::kContinue;
			hits.push_back({ r, r->GetPosition().GetDistance(ppos), r->Is(RE::FormType::ActorCharacter) });
			return RE::BSContainer::ForEachResult::kContinue;
		});
		for (auto o : orphans) {
			o->Disable();
			o->SetDelete(true);
		}
		std::sort(hits.begin(), hits.end(), [](auto& a, auto& b) { return a.d < b.d; });
		std::size_t maxG = g.cfg.value("maxGlints", 24);
		if (hits.size() > maxG) hits.resize(maxG);
		// keep glints that still point at a hit, reassign the rest
		std::unordered_set<RE::FormID> want;
		for (auto& h : hits) want.insert(h.r->GetFormID());
		std::unordered_set<RE::FormID> covered;
		for (auto& gl : g.pool) {
			auto r = gl.ref.get();
			if (!r) { gl.target = 0; continue; }
			if (gl.target && want.contains(gl.target) && !covered.contains(gl.target)) covered.insert(gl.target);
			else gl.target = 0;
		}
		std::erase_if(g.pool, [](auto& gl) { return !gl.ref.get(); });
		std::size_t free = 0;
		for (auto& h : hits) {
			if (covered.contains(h.r->GetFormID())) continue;
			while (free < g.pool.size() && g.pool[free].target) ++free;
			if (free >= g.pool.size()) {
				auto nr = pc->PlaceObjectAtMe(g.glintBase, false);
				if (!nr) break;
				g.pool.push_back({ nr->CreateRefHandle(), 0, false, static_cast<float>(Rng::Uniform() * 6.2831853) });
			}
			auto& gl = g.pool[free];
			gl.target = h.r->GetFormID();
			gl.animal = h.animal;
		}
		int shown = 0;
		for (auto& gl : g.pool) {
			auto r = gl.ref.get();
			if (!r) continue;
			auto t = gl.target ? RE::TESForm::LookupByID<RE::TESObjectREFR>(gl.target) : nullptr;
			if (!t) {
				if (!r->IsDisabled()) r->Disable();
				continue;
			}
			if (r->IsDisabled()) r->Enable(false);
			auto p = GlintPos(t);
			if (r->GetPosition().GetDistance(p) > 3.0f) r->SetPosition(p);
			++shown;
		}
		if (g.logs < 8 && shown) {
			++g.logs;
			logger::info("keen eye: rank {} radius {:.0f} - {} glint(s), pool {}", rank, radius, shown, g.pool.size());
		}
	}
}
