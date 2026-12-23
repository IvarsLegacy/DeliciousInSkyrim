#include "forest.h"
#include "nodes.h"
#include "forestprog.h"
#include "config.h"
#include "espindex.h"
#include "gathering.h"
#include "skills.h"
#include "util.h"

namespace DIS::Forest
{
	namespace
	{
		struct Own
		{
			std::string id, skill;
			bool        night{ false };
		};
		std::unordered_map<RE::TESBoundObject*, Own> g_items;
		std::mutex                                  g_lock;

		struct Pickup
		{
			int  count{ 0 };
			int  zone{ 1 };
			bool night{ false };
		};
		std::map<std::string, std::deque<Pickup>> g_pickups;  // session memory of where items were picked up

		class Sink : public RE::BSTEventSink<RE::TESContainerChangedEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESContainerChangedEvent* e, RE::BSTEventSource<RE::TESContainerChangedEvent>*) override
			{
				if (!e || e->newContainer != 0x14 || e->itemCount <= 0) return RE::BSEventNotifyControl::kContinue;
				auto obj = RE::TESForm::LookupByID<RE::TESBoundObject>(e->baseObj);
				std::string id;
				{
					std::scoped_lock l(g_lock);
					auto it = g_items.find(obj);
					if (it == g_items.end()) return RE::BSEventNotifyControl::kContinue;
					id = it->second.id;
				}
				auto pc = RE::PlayerCharacter::GetSingleton();
				int  zone = Config::IsInForest(pc) ? Config::ZoneOf(pc) : 1;
				bool night = Config::IsNightForest(pc);
				{
					std::scoped_lock l(g_lock);
					auto& q = g_pickups[id];
					q.push_back({ e->itemCount, zone, night });
					while (q.size() > 64) q.pop_front();
				}
				// phase A (user 09.12.2026): everything gathered books straight into the VIRTUAL stores - no inventory items except
				// real tools. The picked-up own item is taken out of the inventory again and booked with stars (store full = lost).
				RE::FormID baseId = e->baseObj;
				int        n = e->itemCount;
				SafeTask("forest pickup", [baseId, n]() { BookPickup(baseId, n); });
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_sink;
		bool g_registered = false;

		std::optional<Skill> SkillOf(const std::string& s) { return ParseSkill(s); }

		// books n units of an own forest item into the virtual stores (stars from skill/zone/night), returns the notification
		// text with the store fill level ("+2 Forest Loam (1x 2-star, 1x 1-star) (5/40)")
		std::string BookVirtual(const Own& own, int n, int zone, bool night)
		{
			auto skill = SkillOf(own.skill).value_or(Skill::kForaging);
			std::vector<std::string> msgs;
			if (own.id.starts_with("seed_random")) {
				for (int k = 0; k < n; ++k) {
					auto seed = Gather::RandomSeed(own.id == "seed_random_night" || night);
					if (!seed.empty()) msgs.push_back(Gather::GatherItem(Skill::kForaging, seed, 1, zone, night, 0.0, 1.0, 0.5));
				}
			} else {
				// GatherItem's gain line carries the store fill ("Moonberry +2 (3-star) · Storage 120/300")
				// block 7 skills: Gentle Hands (+1 now and then), Night Forager (better stars at night) - foraging finds only
				double extraMu = 0.0;
				if (skill == Skill::kForaging) {
					if (Skills::Rank("gentle_hands") > 0 && Rng::Chance(Skills::Val("gentle_hands", "chance", 0.2))) ++n;
					if (night && Skills::Rank("night_forager") > 0) extraMu += Skills::Val("night_forager", "mu", 0.5);
				}
				msgs.push_back(Gather::GatherItem(skill, own.id, n, zone, night, extraMu, 1.0 * n, 0.5 * n));
				msgs.push_back(Gather::ForageSeedDrop(own.id, zone, night));   // block 5: wild thyme / mint / berries ... -> seeds now and then
			}
			std::string out;
			for (auto& m : msgs)
				if (!m.empty()) out += (out.empty() ? "" : "\n") + m;
			return out;
		}

		// ---- harvesting own flora / bushes WITHOUT any inventory item (user 09.12.2026: everything gathered is virtual).
		// TESFlora::Activate / TESObjectTREE::Activate are replaced for floras whose produce (PFIG, leveled lists resolved) consists
		// only of own Delicious items: the yield is booked straight into the stores, the ref is marked harvested (RSF counts it as
		// consumed); FLOR refs vanish, bushes reload their 3D in the harvested state. No vanilla "added" message, no item.
		struct ProduceEntry
		{
			RE::TESBoundObject* item{ nullptr };
			int                 count{ 1 };
		};
		std::unordered_map<RE::FormID, std::vector<ProduceEntry>> g_produce;  // flora / tree base -> possible yields

		void CollectProduce(RE::TESForm* f, int count, std::vector<ProduceEntry>& out, bool& foreign, int depth)
		{
			if (!f || depth > 5) return;
			if (auto ll = f->As<RE::TESLevItem>()) {
				for (auto& e : ll->entries) CollectProduce(e.form, (std::max)(1, static_cast<int>(e.count)), out, foreign, depth + 1);
				return;
			}
			auto b = f->As<RE::TESBoundObject>();
			if (!b || !g_items.contains(b)) {
				foreign = true;
				return;
			}
			out.push_back({ b, count });
		}

		void PlaySound(RE::BGSSoundDescriptorForm* d, RE::TESObjectREFR* at)
		{
			auto am = RE::BSAudioManager::GetSingleton();
			if (!d || !am || !at) return;
			RE::BSSoundHandle h;
			am->BuildSoundDataFromDescriptor(h, d);
			h.SetPosition(at->GetPosition());
			h.Play();
		}

		bool HarvestVirtual(RE::TESBoundObject* base, RE::BGSSoundDescriptorForm* sound, RE::TESObjectREFR* ref, RE::TESObjectREFR* act, bool bush)
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			if (!base || !ref || !pc || act != pc) return false;
			if ((ref->formFlags & RE::TESObjectREFR::RecordFlags::kHarvested) || ref->IsDisabled()) return false;
			ProduceEntry pick;
			Own          own;
			{
				std::scoped_lock l(g_lock);
				auto it = g_produce.find(base->GetFormID());
				if (it == g_produce.end() || it->second.empty()) return false;
				pick = it->second[static_cast<std::size_t>(Rng::Range(0, static_cast<int>(it->second.size()) - 1))];
				auto o = g_items.find(pick.item);
				if (o == g_items.end()) return false;
				own = o->second;
			}
			int  zone = Config::IsInForest(ref) ? Config::ZoneOf(ref) : 1;
			bool night = Config::IsNightForest(ref) || own.night;
			auto out = BookVirtual(own, pick.count + ForestProg::YieldExtra(pick.count), zone, night);  // phase C2a: Bountiful Gathering
			ref->formFlags |= RE::TESObjectREFR::RecordFlags::kHarvested;
			ref->AddChange(RE::TESForm::ChangeFlags::kFlags);
			PlaySound(sound, ref);
			RE::ObjectRefHandle h = ref->CreateRefHandle();
			std::thread([h, bush]() {
				std::this_thread::sleep_for(std::chrono::milliseconds(150));
				SafeTask("harvest visual", [h, bush]() {
					auto r = h.get();
					if (!r || r->IsDisabled()) return;
					r->Disable();
					if (bush) r->Enable(false);  // 3D reloads in the harvested state (berries gone)
				});
			}).detach();
			if (!out.empty()) Game::Notify(out);
			logger::info("forest harvest booked (no item): {} x{} from {:08X} (zone {}{}) -> {}", own.id, pick.count, ref->GetFormID(), zone,
				night ? " night" : "", out);
			return true;
		}

		struct FloraHook
		{
			static bool Thunk(RE::TESFlora* self, RE::TESObjectREFR* ref, RE::TESObjectREFR* act, std::uint8_t a3, RE::TESBoundObject* obj, std::int32_t cnt)
			{
				if (HarvestVirtual(self, self->harvestSound, ref, act, false)) return true;
				return func(self, ref, act, a3, obj, cnt);
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};
		struct TreeHook
		{
			static bool Thunk(RE::TESObjectTREE* self, RE::TESObjectREFR* ref, RE::TESObjectREFR* act, std::uint8_t a3, RE::TESBoundObject* obj, std::int32_t cnt)
			{
				if (HarvestVirtual(self, self->harvestSound, ref, act, true)) return true;
				return func(self, ref, act, a3, obj, cnt);
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};
		bool g_hooked = false;

		void InstallHarvestHooks()
		{
			if (g_hooked) return;
			REL::Relocation<std::uintptr_t> vf{ RE::VTABLE_TESFlora[0] };
			FloraHook::func = vf.write_vfunc(0x37, FloraHook::Thunk);
			REL::Relocation<std::uintptr_t> vt{ RE::VTABLE_TESObjectTREE[0] };
			TreeHook::func = vt.write_vfunc(0x37, TreeHook::Thunk);
			g_hooked = true;
			logger::info("forest: harvest hooks installed (own floras/bushes book virtually, no inventory items)");
		}
	}

	void BookPickup(RE::FormID baseId, int count)
	{
		auto pc = RE::PlayerCharacter::GetSingleton();
		auto obj = RE::TESForm::LookupByID<RE::TESBoundObject>(baseId);
		if (!pc || !obj || count <= 0) return;
		Own own;
		{
			std::scoped_lock l(g_lock);
			auto it = g_items.find(obj);
			if (it == g_items.end()) return;
			own = it->second;
		}
		auto have = pc->GetInventoryCounts([obj](RE::TESBoundObject& o) { return &o == obj; });
		int  n = (std::min)(count, have.contains(obj) ? have.at(obj) : 0);
		if (n <= 0) return;
		pc->RemoveItem(obj, n, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
		Pickup p{ n, 1, own.night };
		{
			std::scoped_lock l(g_lock);
			auto& q = g_pickups[own.id];
			if (!q.empty()) {  // the pickup just recorded by the sink (zone / night of the find)
				p.zone = q.back().zone;
				p.night = q.back().night || own.night;
				q.back().count -= (std::min)(q.back().count, n);
				if (q.back().count <= 0) q.pop_back();
			}
		}
		auto out = BookVirtual(own, n, p.zone, p.night);
		if (!out.empty()) Game::Notify(out);
		logger::info("forest pickup booked: {} x{} (zone {}{}) -> {}", own.id, n, p.zone, p.night ? " night" : "", out);
	}

	void Resolve()
	{
		auto cat = Data::Get();
		std::unordered_map<RE::TESBoundObject*, Own> m;
		int missing = 0;
		for (auto& e : cat->espItems) {
			auto f = EspIndex::Lookup(e.editorId);
			auto b = f ? f->As<RE::TESBoundObject>() : nullptr;
			if (!b) {
				++missing;
				continue;
			}
			m[b] = { e.id, e.skill, e.nightOnly };
		}
		logger::info("forest items: {} own items mapped ({} not found in the plugin)", m.size(), missing);
		std::scoped_lock l(g_lock);
		g_items = std::move(m);
		// floras / bushes whose whole produce is own items -> harvested virtually (no inventory item)
		g_produce.clear();
		int flora = 0, trees = 0, foreign = 0;
		auto collect = [&](RE::TESBoundObject* b, RE::TESBoundObject* produce, int& counter) {
			if (!b || !produce) return;
			std::vector<ProduceEntry> out;
			bool                      bad = false;
			CollectProduce(produce, 1, out, bad, 0);
			if (out.empty()) return;
			if (bad) {
				++foreign;
				return;
			}
			g_produce[b->GetFormID()] = std::move(out);
			++counter;
		};
		if (auto dh = RE::TESDataHandler::GetSingleton()) {
			for (auto f : dh->GetFormArray<RE::TESFlora>()) collect(f, f ? f->produceItem : nullptr, flora);
			for (auto t : dh->GetFormArray<RE::TESObjectTREE>()) collect(t, t ? t->produceItem : nullptr, trees);
		}
		logger::info("forest: {} flora + {} bush base(s) harvest virtually ({} with foreign produce left to the engine)", flora, trees, foreign);
		InstallHarvestHooks();
	}

	void RegisterEvents()
	{
		if (g_registered) return;
		if (auto src = RE::ScriptEventSourceHolder::GetSingleton()) {
			src->AddEventSink<RE::TESContainerChangedEvent>(&g_sink);
			g_registered = true;
		}
	}

	bool IsOwnItem(RE::TESBoundObject* obj)
	{
		std::scoped_lock l(g_lock);
		return g_items.contains(obj);
	}

	std::string StoreOwnItems(RE::TESObjectREFR* from)
	{
		if (!from) return {};
		std::vector<std::pair<RE::TESBoundObject*, Own>> mine;
		{
			std::scoped_lock l(g_lock);
			for (auto& [b, o] : g_items) mine.emplace_back(b, o);
		}
		auto counts = from->GetInventoryCounts([&](RE::TESBoundObject& o) {
			std::scoped_lock l(g_lock);
			return g_items.contains(&o);
		});
		std::vector<std::string> msgs;
		int total = 0, vanillaFood = 0;
		for (auto& [obj, n] : counts) {
			if (n <= 0) continue;
			Own own;
			{
				std::scoped_lock l(g_lock);
				own = g_items.at(obj);
			}
			auto skill = SkillOf(own.skill).value_or(Skill::kForaging);
			from->RemoveItem(obj, n, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
			int left = n;
			while (left > 0) {
				Pickup p{ left, 1, own.night };
				{
					std::scoped_lock l(g_lock);
					auto& q = g_pickups[own.id];
					if (!q.empty()) {
						p = q.front();
						p.count = (std::min)(p.count, left);
						q.front().count -= p.count;
						if (q.front().count <= 0) q.pop_front();
					}
				}
				p.night = p.night || own.night;
				if (own.id.starts_with("seed_random")) {  // a pouch opens into one wild seed each
					for (int k = 0; k < p.count; ++k) {
						auto seed = Gather::RandomSeed(own.id == "seed_random_night" || p.night);
						if (!seed.empty()) msgs.push_back(Gather::GatherItem(Skill::kForaging, seed, 1, p.zone, p.night, 0.0, 1.0, 0.5));
					}
				} else {
					msgs.push_back(Gather::GatherItem(skill, own.id, p.count, p.zone, p.night, 0.0, 1.0 * p.count, 0.5 * p.count));
				}
				left -= p.count;
			}
			total += n;
		}
		// vanilla food is refused (closed economy) - just tell the player once
		auto vanilla = from->GetInventoryCounts([](RE::TESBoundObject& o) { return o.Is(RE::FormType::Ingredient) || o.Is(RE::FormType::AlchemyItem); });
		for (auto& [obj, n] : vanilla)
			if (n > 0 && !IsOwnItem(obj) && obj->GetFile(0) && Lower(std::string(obj->GetFile(0)->GetFilename())) != "deliciousinskyrim.esp") vanillaFood += n;
		std::string out;
		if (total) out = std::format("Stored {} forest item(s).", total);
		for (auto& m : msgs)
			if (!m.empty() && msgs.size() <= 4) out += " " + m;
		if (vanillaFood && !total) out = "Only Delicious' own forest goods can be stored - Skyrim food stays in your bag.";
		return out;
	}

	void ApplyGlobals(const Catalog& cat, const Effects& fx)
	{
		auto& fg = cat.forestGlobals;
		if (!fg.is_object()) return;
		auto setG = [](const std::string& edid, float v) {
			auto f = EspIndex::Lookup(edid);
			if (auto g = f ? f->As<RE::TESGlobal>() : nullptr) g->value = v;
		};
		auto num = [&](const std::string& k) -> double {
			if (k == "axeTier") return fx.axeTier;
			if (k == "zonesUnlocked") return fx.zonesUnlocked;
			if (k == "regenDays") return fx.regenDays;
			if (k == "markerFillBonus") return fx.markerFillBonus;
			if (k == "fishingCatchBonus") return fx.fishingCatchBonus;
			if (k == "forageYieldBonus") return fx.forageYieldBonus;
			auto it = fx.numbers.find(k);
			return it != fx.numbers.end() ? it->second : 0.0;
		};
		// EE_forestaxetier (RSF: better stumps) = best Delicious axe tier the player owns (phase C2a: the old axe upgrades axe_2..4 are
		// gone - tools replaced them; without any Delicious axe 0)
		if (auto at = fg.find("axeTier"); at != fg.end() && at->is_string())
			setG(at->get<std::string>(), static_cast<float>((std::max)(0, Nodes::BestOwnedTier("axe"))));
		if (auto vals = fg.find("values"); vals != fg.end() && vals->is_array())
			for (auto& v : *vals) {
				if (!v.is_object()) continue;
				double x = v.value("base", 0.0);
				for (auto& [k, c] : v.value("terms", json::object()).items())
					if (c.is_number()) x += k == "_offset" ? c.get<double>() : num(k) * c.get<double>();
				setG(v.value("global", std::string()), static_cast<float>((std::max)(0.0, x)));
			}
		// phase C2a: zone-open globals (day EE_forestzone<z>open, night EE_nightzone<z>open), corruption globals EE_corrupt_<zone> and
		// the day / night gate groups follow the zone gates of forest_progress.json (order T1 T2 N1 T3 N2 T4 N3 N4)
		ForestProg::ApplyZoneGlobals(State::Get());
	}
}
