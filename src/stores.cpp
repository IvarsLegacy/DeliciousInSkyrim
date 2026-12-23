#include "stores.h"
#include "craft.h"
#include "data.h"
#include "economy.h"
#include "espindex.h"
#include "processing.h"
#include "state.h"
#include "util.h"

namespace DIS::Stores
{
	namespace
	{
		constexpr int    kStages = 5;
		constexpr double kFullTypes = 3.0;   // "full" = as much as three kinds at their limit (nobody owns all kinds early)

		struct Kind
		{
			const char* base;
			const char* upgrade;
			const char* model;
			int         tiers;
			bool        wood;
			RE::TESBoundObject* form{ nullptr };
			RE::TESBoundObject* snow{ nullptr };   // EE_WinterSpot_*: empty placeholder, Seasons of Skyrim shows the snow of the same load there
			int         tier{ 0 };    // model on the base form
			int         stage{ 0 };
		};
		Kind g_kinds[] = {
			{ "EE_WoodStore", "woodshed_", "Delicious\\Stores\\EE_WoodStore", 5, true },
			{ "EE_StoneStore", "stone_yard_", "Delicious\\Stores\\EE_StoneStore", 4, false },
			// 12.12.2026 work yard: one size each, only the material changes with the upgrade / with the chosen terrace stone
			{ "EE_Station_smelter", "smelter_", "Delicious\\Yard\\EE_Smelter", 4, false },
			{ "EE_Station_stonemason", "stonemason_", "Delicious\\Yard\\EE_Stonemason", 4, false },
			{ "EE_GardenShed", "", "", 1, false },   // open tool shed: one place per craftable tool at its back wall
			{ "EE_GardenCompostHeap", "", "", 1, false },   // compost bin: left chamber = still rotting, right chamber = finished
			{ "EE_Terrace", "", "Delicious\\Yard\\EE_Terrace_", 6, false },
		};
		constexpr int kKinds = static_cast<int>(std::size(g_kinds));
		constexpr int kTerrace = kKinds - 1;
		constexpr int kSmelter = 2;
		constexpr int kShed = 4;
		constexpr int kCompost = 5;
		int           g_compostDone = 0;   // fill stage of the right chamber
		const char* const g_fireRefs[] = { "EE_SmelterFireRef", "EE_SmelterSmokeRef", "EE_SmelterLightRef" };   // vanilla fire, chimney smoke, light
		struct Placed
		{
			RE::ObjectRefHandle ref;
			int                 kind{ 0 };
		};
		std::map<RE::FormID, Placed> g_placed;
		std::mutex                   g_lock;
		std::vector<RE::FormID>      g_queue;   // loaded refs, filled by the event sink
		RE::TESObjectCELL*           g_cell{ nullptr };
		std::uint64_t                g_rev{ ~0ull };
		std::chrono::steady_clock::time_point g_next{};

		int KindOf(RE::TESObjectREFR* r)
		{
			auto b = r ? r->GetBaseObject() : nullptr;
			if (b)
				for (int i = 0; i < kKinds; ++i)
					if (g_kinds[i].form == b || g_kinds[i].snow == b) return i;
			return -1;
		}

		struct Sink final : RE::BSTEventSink<RE::TESObjectLoadedEvent>
		{
			RE::BSEventNotifyControl ProcessEvent(const RE::TESObjectLoadedEvent* e, RE::BSTEventSource<RE::TESObjectLoadedEvent>*) override
			{
				if (e && e->loaded)
					if (auto f = RE::TESForm::LookupByID(e->formID); KindOf(f ? f->AsReference() : nullptr) >= 0) {
						std::scoped_lock l(g_lock);
						g_queue.push_back(e->formID);
					}
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_sink;

		// tier and stage of both stores from the saved state
		void Measure(int (&tier)[kKinds], int (&stage)[kKinds], std::string& stone)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			auto   fx = Rules::ComputeEffects(*cat, st);
			double sum[2]{};
			for (auto& [id, row] : st.stock) {
				auto s = Rules::StoreOf(*cat, id);
				int  k = s == Store::kWood ? 0 : (s == Store::kStone || s == Store::kBlock) ? 1 : -1;
				if (k < 0) continue;
				sum[k] += static_cast<double>(State::Total(st.stock, id)) / (std::max)(1, Rules::StoreCapacity(fx, *cat, id));
			}
			{
				int rot = 0, done = State::Total(st.stock, "compost");
				for (auto& b : st.compost) (b.readyAt > Game::GameHours() ? rot : done) += b.qty;
				stage[kCompost] = std::clamp((rot + 1) / 2, 0, kStages);   // two portions = one level, full at ten
				g_compostDone = std::clamp((done + 1) / 2, 0, kStages);
			}
			if (auto t = Rules::Terrace(*cat, st)) stone = t->id;
			for (int k = 0; k < kKinds; ++k) {
				tier[k] = 1;
				if (k == kTerrace) {
					for (std::size_t i = 0; i < cat->terraceStones.size(); ++i)
						if (cat->terraceStones[i].id == stone) tier[k] = static_cast<int>(i) + 1;
					continue;
				}
				for (int t = 2; t <= g_kinds[k].tiers; ++t)
					if (st.upgrades.contains(g_kinds[k].upgrade + std::to_string(t))) tier[k] = t;
				if (k < 2) stage[k] = sum[k] <= 0.0 ? 0 : std::clamp(static_cast<int>(std::ceil(sum[k] / kFullTypes * kStages)), 1, kStages);
			}
		}

		void SetTier(Kind& k, int tier, std::string stone)
		{
			if (!k.model[0]) {
				k.tier = tier;
				return;
			}
			auto m = k.form ? k.form->As<RE::TESModel>() : nullptr;
			if (!m) return;
			if (!stone.empty()) stone[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(stone[0])));
			m->SetModel((std::string(k.model) + (&k == &g_kinds[kTerrace] ? (stone.empty() ? std::string("Fieldstone") : stone) : std::to_string(tier)) + ".nif").c_str());
			if (&k == &g_kinds[0] || &k == &g_kinds[1])   // the snow on both stores (winter with Seasons of Skyrim) has the shape of the same stage
				if (auto w = EspIndex::Lookup(&k == &g_kinds[0] ? "EE_Winter_WoodStore" : "EE_Winter_StoneStore"))
					if (auto wm = w->As<RE::TESModel>())
						wm->SetModel(std::format("Delicious\\Winter\\EE_Snow_{}{}.nif", &k == &g_kinds[0] ? "WoodStore" : "StoneStore", tier).c_str());
			bool first = k.tier == 0;
			k.tier = tier;
			if (first && tier == 1) return;   // the plugin already holds the model of the first stage
			for (auto& [id, p] : g_placed)
				if (&g_kinds[p.kind] == &k)
					if (auto r = p.ref.get(); r && r->Is3DLoaded() && !r->IsDisabled()) {
						r->Disable();
						r->Enable(false);   // loads the 3D again, now with the new model
					}
			logger::info("stores: {} shows stage {} of its upgrade", k.base, tier);
		}

		void ShowFill(RE::TESObjectREFR* r, int stage, int done = -1)
		{
			auto root = r->Get3D();
			if (!root) return;
			static const RE::BSFixedString names[kStages * 2] = { "Fill1", "Fill2", "Fill3", "Fill4", "Fill5", "Fill1E", "Fill2E", "Fill3E", "Fill4E", "Fill5E" };   // E = cut faces of the logs
			for (int i = 0; i < kStages * 2; ++i)
				if (auto o = root->GetObjectByName(names[i]))
					if (bool hide = i % kStages >= stage; o->GetFlags().any(RE::NiAVObject::Flag::kHidden) != hide) o->SetAppCulled(hide);
			if (done < 0) return;
			static const RE::BSFixedString right[kStages] = { "Done1", "Done2", "Done3", "Done4", "Done5" };
			for (int i = 0; i < kStages; ++i)
				if (auto o = root->GetObjectByName(right[i]))
					if (bool hide = i >= done; o->GetFlags().any(RE::NiAVObject::Flag::kHidden) != hide) o->SetAppCulled(hide);
		}
	}

	// the smelter burns only while it works: fire, smoke and light are own references, the glowing coals a second shape of the model
	void Burn(bool on)
	{
		static const RE::NiPoint3 local[] = { { 0.0f, -23.0f, 13.3f }, { 0.0f, 8.0f, 150.0f }, { 0.0f, -62.0f, 34.0f } };   // from the origin of the smelter model (front = -Y)
		auto sf = EspIndex::Lookup("EE_StationRef_smelter");
		auto sm = sf ? sf->AsReference() : nullptr;
		for (int i = 0; i < 3; ++i) {
			auto f = EspIndex::Lookup(g_fireRefs[i]);
			auto r = f ? f->AsReference() : nullptr;
			if (!r || r->IsDisabled() != on) continue;
			if (!on) {
				r->Disable();
				continue;
			}
			if (sm) {   // the smelter may be moved in the CK: fire, smoke and light follow it
				float c = std::cos(sm->GetAngleZ()), s = std::sin(sm->GetAngleZ()), k = sm->GetScale();
				auto& l = local[i];
				r->SetPosition(sm->GetPosition() + RE::NiPoint3(l.x * c + l.y * s, -l.x * s + l.y * c, l.z) * k);
			}
			r->Enable(false);
		}
	}

	void ShowCoals(RE::TESObjectREFR* r, bool on)
	{
		auto root = r->Get3D();
		if (!root) return;
		static const RE::BSFixedString cold("Coal"), hot("CoalGlow");
		if (auto o = root->GetObjectByName(cold)) o->SetAppCulled(on);
		if (auto o = root->GetObjectByName(hot)) o->SetAppCulled(!on);
	}

	// every tool the player has ever owned hangs at its place (shapes Tool_P0..8 / Tool_A0..8, "b" = band of the pickaxes)
	void ShowTools(RE::TESObjectREFR* r)
	{
		auto root = r->Get3D();
		if (!root) return;
		static const auto names = [] {
			std::vector<std::pair<std::string, std::array<RE::BSFixedString, 2>>> v;
			for (char k : { 'P', 'A', 'B' })
				for (int t = 0; t <= 8; ++t) {
					auto id = std::format("{}{}", k, t);
					v.push_back({ id, { RE::BSFixedString(("Tool_" + id).c_str()), RE::BSFixedString(("Tool_" + id + "b").c_str()) } });
				}
			return v;
		}();
		json owned;
		{
			auto&            st = State::Get();
			std::scoped_lock l(st.lock);
			owned = st.flags.value("toolsOwned", json::array());
		}
		for (auto& [id, shapes] : names) {
			bool hide = std::find(owned.begin(), owned.end(), json(id)) == owned.end();
			for (auto& n : shapes)
				if (auto o = root->GetObjectByName(n); o && o->GetFlags().any(RE::NiAVObject::Flag::kHidden) != hide) o->SetAppCulled(hide);
		}
	}

	// the newest custom tool of each kind lies on its own pegs high in the gable: one static per kind whose base gets the model of the tool
	// (pegs and places measured by meshes-src/yard/build_shed.py "HONOUR"); the place follows the shed if it is moved in the CK
	void ShowCustom()
	{
		struct Place { const char *kind, *base, *ref; RE::NiPoint3 at; float turn, scale; std::string shown; };
		static Place places[] = { { "pickaxe", "EE_CustomShowP", "EE_CustomShowPRef", { 191.96f, -12.99f, 213.96f }, RE::NI_HALF_PI, 0.95f, {} },
			{ "axe", "EE_CustomShowA", "EE_CustomShowARef", { -196.60f, -3.17f, 213.82f }, -RE::NI_HALF_PI, 0.92f, {} } };
		auto sf = EspIndex::Lookup("EE_GardenShedRef");
		auto shed = sf ? sf->AsReference() : nullptr;
		for (auto& p : places) {
			auto f = EspIndex::Lookup(p.ref), b = EspIndex::Lookup(p.base);
			auto r = f ? f->AsReference() : nullptr;
			auto m = b ? b->As<RE::TESModel>() : nullptr;
			if (!r || !m || !shed) continue;
			auto form = Craft::LastCustom(p.kind);
			if (form.empty()) {
				if (!r->IsDisabled()) r->Disable();
				p.shown.clear();
				continue;
			}
			if (p.shown == form && !r->IsDisabled()) continue;
			if (!r->IsDisabled()) r->Disable();
			m->SetModel(std::format("Delicious\\Tools\\Custom\\{}.nif", form).c_str());
			float a = shed->GetAngleZ(), c = std::cos(a), s = std::sin(a), k = shed->GetScale();
			r->SetPosition(shed->GetPosition() + RE::NiPoint3(p.at.x * c + p.at.y * s, -p.at.x * s + p.at.y * c, p.at.z) * k);
			// engine order is Rx*Ry*Rz; wanted is Rz(a)*Ry(turn) (turned upright first, then with the shed)
			float ct = std::cos(p.turn), st = std::sin(p.turn), sy = std::clamp(c * st, -1.0f, 1.0f);
			if (std::abs(sy) < 0.9999f) r->data.angle = { std::atan2(s * st, ct), std::asin(sy), std::atan2(s, c * ct) };
			else r->data.angle = { 0.0f, std::asin(sy), std::atan2(s * ct, c) };
			r->SetScale(p.scale * k);
			r->Enable(false);
			p.shown = form;
			logger::info("stores: {} has its place of honour in the shed", form);
		}
	}

	void OnDataLoaded()
	{
		for (auto& k : g_kinds) {
			auto f = EspIndex::Lookup(k.base);
			k.form = f ? f->As<RE::TESBoundObject>() : nullptr;
			std::string_view n{ k.base };
			auto w = n == "EE_WoodStore" ? "EE_WinterSpot_WoodStore" : n == "EE_StoneStore" ? "EE_WinterSpot_StoneStore" : n == "EE_GardenCompostHeap" ? "EE_WinterSpot_Compost" : nullptr;
			auto wf = w ? EspIndex::Lookup(w) : nullptr;
			k.snow = wf ? wf->As<RE::TESBoundObject>() : nullptr;
			if (!k.form) logger::warn("stores: {} is missing in the plugin", k.base);
		}
		if (auto h = RE::ScriptEventSourceHolder::GetSingleton()) h->AddEventSink<RE::TESObjectLoadedEvent>(&g_sink);
	}

	void OnGameLoaded()
	{
		g_placed.clear();
		g_cell = nullptr;
		g_rev = ~0ull;
	}

	void Tick()
	{
		auto now = std::chrono::steady_clock::now();
		if (now < g_next) return;
		g_next = now + std::chrono::milliseconds(400);
		auto pc = RE::PlayerCharacter::GetSingleton();
		if (!pc) return;
		auto add = [](RE::TESObjectREFR* r) {
			if (int k = KindOf(r); k >= 0) g_placed[r->GetFormID()] = { r->CreateRefHandle(), k };
		};
		std::vector<RE::FormID> q;
		{
			std::scoped_lock l(g_lock);
			q.swap(g_queue);
		}
		for (auto id : q)
			if (auto f = RE::TESForm::LookupByID(id)) add(f->AsReference());
		if (auto c = pc->GetParentCell(); c && c != g_cell) {   // refs that were loaded before the game state was ready
			g_cell = c;
			c->ForEachReference([&](RE::TESObjectREFR* r) {
				add(r);
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}
		if (auto rev = static_cast<std::uint64_t>(State::Get().revision.load()); rev != g_rev) {
			g_rev = rev;
			int         tier[kKinds]{}, stage[kKinds]{};
			std::string stone;
			Measure(tier, stage, stone);
			for (int i = 0; i < kKinds; ++i) {
				g_kinds[i].stage = i == kSmelter ? Processing::Working("smelter") : stage[i];
				if (tier[i] != g_kinds[i].tier) SetTier(g_kinds[i], tier[i], stone);
			}
		}
		Burn(g_kinds[kSmelter].stage != 0);
		Craft::Ammo();
		if (pc->GetParentCell() && pc->GetParentCell()->IsExteriorCell()) ShowCustom();
		for (auto it = g_placed.begin(); it != g_placed.end();) {
			auto r = it->second.ref.get();
			if (!r || r->IsDeleted()) {
				it = g_placed.erase(it);
				continue;
			}
			if (it->second.kind == kSmelter) ShowCoals(r.get(), g_kinds[kSmelter].stage != 0);
			if (it->second.kind == kShed) ShowTools(r.get());
			if (it->second.kind < 2) ShowFill(r.get(), g_kinds[it->second.kind].stage);
			if (it->second.kind == kCompost) ShowFill(r.get(), g_kinds[kCompost].stage, g_compostDone);
			++it;
		}
	}
}
