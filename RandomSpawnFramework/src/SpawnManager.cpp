#include "SpawnManager.h"
#include "CleanupManager.h"
#include "DeferredDeleter.h"
#include "FormResolver.h"
#include "RandomEngine.h"
#include "Settings.h"

namespace RSF::SpawnManager
{
	const char* ActionName(Action a_action)
	{
		switch (a_action) {
		case Action::kSpawnProfile: return "SpawnProfile";
		case Action::kSpawnSubProfile: return "SpawnSubProfile";
		case Action::kCleanupProfile: return "CleanupProfile";
		case Action::kCleanupSubProfile: return "CleanupSubProfile";
		case Action::kSnapshotAndCleanup: return "SnapshotAndCleanup";
		case Action::kRestoreOrGenerate: return "RestoreOrGenerate";
		case Action::kForceRegenerate: return "ForceRegenerate";
		case Action::kRevalidate: return "Revalidate";
		}
		return "?";
	}

	float NowHours()
	{
		auto cal = RE::Calendar::GetSingleton();
		return cal ? cal->GetDaysPassed() * 24.0f : 0.0f;
	}

	int CurrentLevel(const Profile& a_profile, const ProfileState& a_state)
	{
		if (a_state.levelOverride >= 0) return a_state.levelOverride;
		if (a_profile.levelGlobal) return static_cast<int>(a_profile.levelGlobal->value);
		if (auto player = RE::PlayerCharacter::GetSingleton()) return player->GetLevel();
		return a_profile.defaultLevel;
	}

	bool IsNight(const Profile& a_profile)
	{
		auto  cal = RE::Calendar::GetSingleton();
		float h = cal ? cal->GetHour() : 12.0f;
		float s = a_profile.nightStart, e = a_profile.nightEnd;
		if (s == e) return false;
		return s > e ? (h >= s || h < e) : (h >= s && h < e);
	}

	static const SubProfileRules& RulesFor(const Profile* a_profile, std::string_view a_sub)
	{
		static const SubProfileRules kDefault{};
		if (a_profile)
			if (auto s = a_profile->FindSub(a_sub)) return s->rules;
		return kDefault;
	}

	// --------------------------------------------------------------------------------------------- placement
	static bool Place(SpawnRecord& a_rec, const SubProfileRules& a_rules, std::string_view a_ctx)
	{
		auto marker = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_rec.marker);
		if (!marker || marker->IsDeleted()) {
			logger::warn("[{}] marker {} not found or deleted - spawn skipped", a_ctx, Hex(a_rec.marker));
			return false;
		}
		auto baseForm = RE::TESForm::LookupByID(a_rec.base);
		auto base = baseForm && baseForm->IsBoundObject() ? static_cast<RE::TESBoundObject*>(baseForm) : nullptr;
		if (!base) {
			logger::warn("[{}] base {} not found or not a bound object - spawn skipped", a_ctx, Hex(a_rec.base));
			return false;
		}
		auto cell = marker->GetParentCell();
		auto world = marker->GetWorldspace();
		if (!cell && !world) {
			logger::warn("[{}] marker {} has neither cell nor worldspace - spawn skipped", a_ctx, Hex(a_rec.marker));
			return false;
		}
		RE::NiPoint3 pos = marker->GetPosition();
		pos.x += a_rec.offX;
		pos.y += a_rec.offY;
		pos.z += a_rec.offZ;
		RE::NiPoint3 angle = marker->GetAngle();
		angle.z = a_rec.angleZ;

		auto dh = RE::TESDataHandler::GetSingleton();
		// same engine call as TESObjectREFR::PlaceObjectAtMe (Papyrus PlaceAtMe), but with our own offset/heading
		auto handle = dh->CreateReferenceAtLocation(base, pos, angle, cell, world, nullptr, nullptr, RE::ObjectRefHandle(), a_rules.forcePersist, true);
		auto ref = handle.get();
		if (!ref) {
			logger::error("[{}] engine did not create a reference for {} at marker {}", a_ctx, FormResolver::Describe(base), Hex(a_rec.marker));
			return false;
		}
		a_rec.ref = ref->GetFormID();
		a_rec.handle = handle.native_handle();
		a_rec.state = SpawnState::kActive;
		RSF_LOG(kSpawns, "[{}] spawned {} base {} at marker {} #{} pos ({:.0f},{:.0f},{:.0f}) cell {} persist {}", a_ctx, Hex(a_rec.ref),
			FormResolver::Describe(base), Hex(a_rec.marker), a_rec.index, pos.x, pos.y, pos.z, cell ? Hex(cell->GetFormID()) : "-", a_rules.forcePersist);
		return true;
	}

	// --------------------------------------------------------------------------------------------- generation
	static float EntryWeight(const SpawnEntry& a_e, int a_level, bool a_night, const std::string& a_zone)
	{
		if (a_e.time == TimeFilter::kDay && a_night) return 0.0f;
		if (a_e.time == TimeFilter::kNight && !a_night) return 0.0f;
		if (a_level < a_e.minLevel) return 0.0f;
		if (a_e.maxLevel > 0 && a_level > a_e.maxLevel) return 0.0f;
		float w = a_e.weight + a_e.weightPerLevel * static_cast<float>(a_level - a_e.minLevel);
		if (auto it = a_e.zoneMult.find(a_zone); it != a_e.zoneMult.end()) w *= it->second;
		if (a_e.requireGlobal && a_e.requireGlobal->value < a_e.requireMin) return 0.0f;
		if (a_e.weightGlobal) w *= a_e.weightGlobal->value;
		return (std::max)(0.0f, w);
	}

	static int GenerateSub(const Profile& a_p, const SubProfile& a_s, ProfileState& a_st, RandomEngine& a_rng, int& a_profileBudget)
	{
		auto ctx = a_p.name + "/" + a_s.name;
		if (!a_s.valid || !a_s.enabled) {
			logger::info("[{}] skipped ({})", ctx, a_s.valid ? "disabled" : "invalid");
			return 0;
		}
		// upgrade hooks: the rules are copied so globals can scale them for this generation only
		SubProfileRules r = a_s.rules;
		if (r.chanceMultGlobal) {
			float m = (std::max)(0.0f, r.chanceMultGlobal->value);
			r.spawnChance = std::clamp(r.spawnChance * m, 0.0f, 100.0f);
			r.extraChance = std::clamp(r.extraChance * m, 0.0f, 100.0f);
		}
		if (r.maxPerMarkerBonusGlobal)
			r.maxPerMarker = std::clamp(r.maxPerMarker + static_cast<int>(std::lround(r.maxPerMarkerBonusGlobal->value)), 1, 50);
		// generation event of this generation (lucky forest event)
		const GenEvent*    ev = a_st.activeEvent.empty() ? nullptr : a_p.FindEvent(a_st.activeEvent);
		std::vector<float> eventMult(a_s.entries.size(), 1.0f);
		if (ev) {
			auto subKey = Lower(a_s.name);
			if (auto it = ev->subChance.find(subKey); it != ev->subChance.end()) {
				r.spawnChance = std::clamp(r.spawnChance * it->second, 0.0f, 100.0f);
				r.extraChance = std::clamp(r.extraChance * it->second, 0.0f, 100.0f);
			}
			if (auto it = ev->subMaxBonus.find(subKey); it != ev->subMaxBonus.end()) r.maxPerMarker = std::clamp(r.maxPerMarker + it->second, 1, 50);
			auto all = ev->entryWeight.find(subKey + ".*");
			for (std::size_t i = 0; i < a_s.entries.size(); ++i) {
				if (all != ev->entryWeight.end()) eventMult[i] *= all->second;
				if (auto it = ev->entryWeight.find(subKey + "." + Lower(a_s.entries[i].name)); it != ev->entryWeight.end()) eventMult[i] *= it->second;
			}
		}
		int         level = CurrentLevel(a_p, a_st);
		bool        night = IsNight(a_p);
		logger::info("[{}] generating: level {} night {} markers {} entries {} chance {}/{} max/marker {} event '{}'", ctx, level, night, a_s.MarkerCount(), a_s.entries.size(),
			r.spawnChance, r.extraChance, r.maxPerMarker, ev ? ev->name : "");

		struct Slot
		{
			RE::FormID        marker;
			const MarkerList* list;
		};
		std::vector<Slot> slots;
		for (const auto& ml : a_s.markerLists) {
			if (ml.requireGlobal && ml.requireGlobal->value < ml.requireMin) {
				RSF_LOG(kRolls, "[{}] marker list {} locked (global {} = {} < {})", ctx, ml.name, Hex(ml.requireGlobal->GetFormID()), ml.requireGlobal->value, ml.requireMin);
				continue;
			}
			for (auto m : ml.markers) slots.push_back({ m, &ml });
		}
		a_rng.Shuffle(slots);  // fair distribution when a cap is reached

		// spacing: positions of markers already used in this generation (same subprofile / other subprofiles)
		std::vector<std::pair<RE::FormID, RE::NiPoint3>> usedSame, usedOther;
		if (r.minDistance > 0.0f || r.minDistanceOther > 0.0f)
			for (const auto& rec : a_st.records)
				if (auto m = RE::TESForm::LookupByID<RE::TESObjectREFR>(rec.marker)) (Lower(rec.sub) == Lower(a_s.name) ? usedSame : usedOther).emplace_back(rec.marker, m->GetPosition());
		auto tooClose = [](const auto& a_used, RE::FormID a_marker, const RE::NiPoint3& a_pos, float a_min) {
			if (a_min <= 0.0f) return false;
			for (const auto& [id, p] : a_used)
				if (id != a_marker && p.GetSquaredDistance(a_pos) < a_min * a_min) return true;
			return false;
		};

		int placedSub = 0;
		int nothing = 0, skippedMarkers = 0, crowded = 0;
		for (const auto& slot : slots) {
			if (r.maxTotal >= 0 && placedSub >= r.maxTotal) {
				RSF_LOG(kRolls, "[{}] MaxTotal {} reached", ctx, r.maxTotal);
				break;
			}
			if (a_profileBudget == 0) {
				RSF_LOG(kRolls, "[{}] profile MaxTotal reached", ctx);
				break;
			}
			auto marker = RE::TESForm::LookupByID<RE::TESObjectREFR>(slot.marker);
			if (!marker || marker->IsDeleted()) {
				++skippedMarkers;
				logger::warn("[{}] marker {} missing/deleted - skipped", ctx, Hex(slot.marker));
				continue;
			}
			int                effLevel = level + slot.list->levelBonus;
			std::vector<float> weights;
			weights.reserve(a_s.entries.size());
			for (std::size_t i = 0; i < a_s.entries.size(); ++i) weights.push_back(EntryWeight(a_s.entries[i], effLevel, night, slot.list->zone) * eventMult[i]);

			int           used = 0;  // spawn slots used on this marker (refs and "nothing" results)
			std::uint16_t index = 0;
			for (const auto& rec : a_st.records)
				if (rec.marker == slot.marker && Lower(rec.sub) == Lower(a_s.name)) index = (std::max)(index, static_cast<std::uint16_t>(rec.index + 1));
			bool first = true;
			while (used < r.maxPerMarker) {
				float chance = first ? r.spawnChance : r.extraChance;
				bool  hit = a_rng.Chance(chance);
				RSF_LOG(kRolls, "[{}] marker {} zone '{}' level {}: {} roll {}% -> {}", ctx, Hex(slot.marker), slot.list->zone, effLevel, first ? "spawn" : "extra", chance, hit ? "yes" : "no");
				if (!hit) break;
				if (first && (tooClose(usedSame, slot.marker, marker->GetPosition(), r.minDistance) || tooClose(usedOther, slot.marker, marker->GetPosition(), r.minDistanceOther))) {
					RSF_LOG(kRolls, "[{}] marker {}: too close to another spawn", ctx, Hex(slot.marker));
					++crowded;
					break;
				}
				first = false;
				int idx = a_rng.WeightedIndex(weights);
				if (idx < 0) {
					RSF_LOG(kRolls, "[{}] marker {}: no eligible entry (level/time/zone filters)", ctx, Hex(slot.marker));
					break;
				}
				const auto& e = a_s.entries[static_cast<std::size_t>(idx)];
				if (r.uniquePerMarker) weights[static_cast<std::size_t>(idx)] = 0.0f;
				if (e.isNothing) {
					RSF_LOG(kRolls, "[{}] marker {}: picked '{}' = nothing", ctx, Hex(slot.marker), e.name);
					++nothing;
					++used;
					continue;
				}
				int count = a_rng.Range(e.countMin, e.countMax);
				count = (std::min)(count, r.maxPerMarker - used);
				RSF_LOG(kRolls, "[{}] marker {}: picked '{}' x{}", ctx, Hex(slot.marker), e.name, count);
				for (int c = 0; c < count; ++c) {
					if (r.maxTotal >= 0 && placedSub >= r.maxTotal) break;
					if (a_profileBudget == 0) break;
					++used;
					auto concrete = FormResolver::PickConcrete(e.form, effLevel, a_rng);
					if (!concrete) {
						RSF_LOG(kRolls, "[{}] marker {}: '{}' resolved to nothing (empty list / chance none)", ctx, Hex(slot.marker), e.name);
						++nothing;
						continue;
					}
					SpawnRecord rec;
					rec.sub = a_s.name;
					rec.marker = slot.marker;
					rec.base = concrete->GetFormID();
					rec.index = index++;
					if (r.scatter > 0.0f) {
						float ang = a_rng.Real(0.0f, 6.2831853f);
						float dist = r.scatter * std::sqrt(a_rng.Real(0.0f, 1.0f));
						rec.offX = std::cos(ang) * dist;
						rec.offY = std::sin(ang) * dist;
					}
					rec.angleZ = r.randomRotation ? a_rng.Real(0.0f, 6.2831853f) : marker->GetAngle().z;
					if (Place(rec, r, ctx)) {
						a_st.records.push_back(rec);
						if (usedSame.empty() || usedSame.back().first != slot.marker) usedSame.emplace_back(slot.marker, marker->GetPosition());
						++placedSub;
						if (a_profileBudget > 0) --a_profileBudget;
					}
				}
			}
		}
		logger::info("[{}] generation {}: {} reference(s) placed, {} empty result(s), {} marker(s) skipped, {} too close", ctx, a_st.generation, placedSub, nothing, skippedMarkers, crowded);
		return placedSub;
	}

	static RandomEngine MakeRng(const Profile& a_p, const ProfileState& a_st, std::string_view a_salt)
	{
		if (a_p.seed == 0) return RandomEngine();
		return RandomEngine(RandomEngine::MakeSeed(a_p.seed, a_st.generation, a_salt));
	}

	static int NewGeneration(const Profile& a_p, ProfileState& a_st)
	{
		int removed = CleanupManager::RemoveAll(a_st, {});
		if (removed) logger::info("[{}] {} old reference(s) queued for deferred removal before new generation", a_p.name, removed);
		a_st.records.clear();
		a_st.generation++;
		a_st.genStartHours = NowHours();
		logger::info("[{}] === new generation {} at game hour {:.2f} (mode {}) ===", a_p.name, a_st.generation, a_st.genStartHours, ModeName(a_p.mode));
		auto rng = MakeRng(a_p, a_st, a_p.name);
		// lucky generation event: rolled in file order, the first hit wins and stays for this generation (co-save)
		a_st.activeEvent.clear();
		{
			int level = CurrentLevel(a_p, a_st);
			for (const auto& e : a_p.events) {
				if (level < e.minLevel) continue;
				float chance = e.chance * (e.chanceGlobal ? (std::max)(0.0f, e.chanceGlobal->value) : 1.0f);
				if (chance > 0.0f && rng.Chance((std::min)(chance, 100.0f))) {
					a_st.activeEvent = e.name;
					logger::info("[{}] generation event '{}' ({}%)", a_p.name, e.name, chance);
					if (!e.message.empty()) RE::DebugNotification(e.message.c_str());
					break;
				}
			}
		}
		int  budget = a_p.maxTotal;
		int  placed = 0;
		for (const auto& s : a_p.subs) placed += GenerateSub(a_p, s, a_st, rng, budget);
		a_st.active = true;
		return placed;
	}

	static int Restore(const Profile& a_p, ProfileState& a_st)
	{
		int placed = 0, consumed = 0, dropped = 0;
		for (auto& rec : a_st.records) {
			auto ctx = a_p.name + "/" + rec.sub;
			if (rec.state == SpawnState::kConsumed) {
				++consumed;
				continue;
			}
			if (rec.state == SpawnState::kActive && CleanupManager::LookupOwnRef(rec)) continue;  // still there
			auto sub = a_p.FindSub(rec.sub);
			if (!sub) {
				logger::warn("[{}] subprofile no longer configured - record marker {} #{} dropped", ctx, Hex(rec.marker), rec.index);
				rec.state = SpawnState::kConsumed;
				++dropped;
				continue;
			}
			if (rec.ref) CleanupManager::RemoveRef(rec, ctx);  // stale body, should not happen
			if (Place(rec, sub->rules, ctx))
				++placed;
			else {
				rec.state = SpawnState::kConsumed;
				++dropped;
			}
		}
		a_st.active = true;
		logger::info("[{}] restored generation {}: {} reference(s) placed, {} consumed spawn(s) stay away, {} dropped", a_p.name, a_st.generation, placed, consumed, dropped);
		return placed;
	}

	// re-associate the references of an active profile; optionally respawn lost ones
	static int Revalidate(const Profile* a_p, ProfileState& a_st, bool a_afterLoad)
	{
		int ok = 0, consumed = 0, lost = 0, respawned = 0;
		for (auto& rec : a_st.records) {
			auto ctx = a_st.name + "/" + rec.sub;
			if (rec.state == SpawnState::kActive) {
				if (auto ref = CleanupManager::LookupOwnRef(rec)) {
					if (a_afterLoad) rec.handle = ref->GetHandle().native_handle();
				}
				CleanupManager::Evaluate(rec, RulesFor(a_p, rec.sub), ctx);
			}
			switch (rec.state) {
			case SpawnState::kActive: ++ok; break;
			case SpawnState::kConsumed: ++consumed; break;
			case SpawnState::kLost:
				{
					const auto& rules = RulesFor(a_p, rec.sub);
					if (a_p && a_st.active && rules.respawnLostOnLoad) {
						if (rec.ref) {  // keep the old id out of the index; it may reappear later
							rec.ref = 0;
							rec.handle = 0;
						}
						if (Place(rec, rules, ctx)) {
							++respawned;
							break;
						}
					}
					++lost;
					break;
				}
			case SpawnState::kPending: break;
			}
		}
		logger::info("[{}] revalidate{}: {} present, {} consumed, {} lost (kept for restore), {} respawned", a_st.name, a_afterLoad ? " after load" : "", ok, consumed, lost, respawned);
		return respawned;
	}

	static int Snapshot(const Profile* a_p, ProfileState& a_st)
	{
		if (!a_st.active) {
			logger::info("[{}] snapshot: profile not active - nothing to do", a_st.name);
			return 0;
		}
		for (auto& rec : a_st.records) CleanupManager::Evaluate(rec, RulesFor(a_p, rec.sub), a_st.name + "/" + rec.sub);
		int removed = CleanupManager::RemoveAll(a_st, {});
		int remaining = 0, consumed = 0;
		for (auto& rec : a_st.records) {
			if (rec.state == SpawnState::kActive || rec.state == SpawnState::kLost) rec.state = SpawnState::kPending;
			if (rec.state == SpawnState::kPending)
				++remaining;
			else
				++consumed;
		}
		a_st.active = false;
		logger::info("[{}] snapshot generation {} (age {:.1f} h): {} remaining, {} consumed, {} reference(s) queued for deferred removal", a_st.name, a_st.generation,
			a_st.genStartHours >= 0 ? NowHours() - a_st.genStartHours : -1.0f, remaining, consumed, removed);
		return removed;
	}

	static int ForgetAll(ProfileState& a_st)
	{
		int removed = CleanupManager::RemoveAll(a_st, {});
		a_st.records.clear();
		a_st.active = false;
		a_st.genStartHours = -1.0f;
		return removed;
	}

	// ---------------------------------------------------------------------------------------------- dispatch
	static int Execute(Action a_action, const Profile* a_p, ProfileState& a_st, const std::string& a_sub)
	{
		const bool persistent = a_p && a_p->mode == ProfileMode::kPersistent;
		switch (a_action) {
		case Action::kSpawnProfile:
			if (!a_p) return 0;
			return NewGeneration(*a_p, a_st);
		case Action::kSpawnSubProfile:
			{
				if (!a_p) return 0;
				auto sub = a_p->FindSub(a_sub);
				if (!sub) return 0;
				if (a_st.genStartHours < 0.0f) {
					a_st.generation++;
					a_st.genStartHours = NowHours();
					logger::info("[{}] === generation {} started by SpawnSubProfile ===", a_p->name, a_st.generation);
				}
				int removed = CleanupManager::RemoveAll(a_st, a_sub);
				std::erase_if(a_st.records, [&](const SpawnRecord& r) { return Lower(r.sub) == Lower(a_sub); });
				if (removed) logger::info("[{}/{}] {} old reference(s) queued for deferred removal", a_p->name, sub->name, removed);
				auto rng = MakeRng(*a_p, a_st, a_p->name + "/" + sub->name);
				int  budget = a_p->maxTotal;
				if (budget >= 0) {
					for (auto& r : a_st.records)
						if (r.state == SpawnState::kActive) --budget;
					budget = (std::max)(0, budget);
				}
				int placed = GenerateSub(*a_p, *sub, a_st, rng, budget);
				a_st.active = true;
				return placed;
			}
		case Action::kCleanupProfile:
			{
				int removed = ForgetAll(a_st);
				logger::info("[{}] cleanup: {} reference(s) queued for deferred removal, logical state discarded", a_st.name, removed);
				return removed;
			}
		case Action::kCleanupSubProfile:
			{
				int removed = CleanupManager::RemoveAll(a_st, a_sub);
				std::erase_if(a_st.records, [&](const SpawnRecord& r) { return Lower(r.sub) == Lower(a_sub); });
				if (a_st.records.empty()) a_st.active = false;
				logger::info("[{}/{}] cleanup: {} reference(s) queued for deferred removal", a_st.name, a_sub, removed);
				return removed;
			}
		case Action::kSnapshotAndCleanup:
			if (!persistent) {
				int removed = ForgetAll(a_st);
				logger::info("[{}] temporary profile left: {} reference(s) queued for deferred removal", a_st.name, removed);
				return removed;
			}
			return Snapshot(a_p, a_st);
		case Action::kRestoreOrGenerate:
			{
				if (!a_p) return 0;
				if (a_st.active) {
					logger::info("[{}] RestoreOrGenerate: already active - re-associating instead of spawning again", a_p->name);
					return Revalidate(a_p, a_st, false);
				}
				if (!persistent) return NewGeneration(*a_p, a_st);
				float age = a_st.genStartHours >= 0.0f ? NowHours() - a_st.genStartHours : -1.0f;
				if (a_st.genStartHours >= 0.0f && age >= 0.0f && age < a_p->RegenHours()) {
					logger::info("[{}] generation {} is {:.1f} h old (< {} h) - restoring", a_p->name, a_st.generation, age, a_p->RegenHours());
					return Restore(*a_p, a_st);
				}
				if (a_st.genStartHours < 0.0f)
					logger::info("[{}] no generation yet - generating", a_p->name);
				else
					logger::info("[{}] generation {} is {:.1f} h old (>= {} h, or clock went back) - re-rolling", a_p->name, a_st.generation, age, a_p->RegenHours());
				return NewGeneration(*a_p, a_st);
			}
		case Action::kForceRegenerate:
			{
				bool wasActive = a_st.active;
				int  removed = ForgetAll(a_st);
				logger::info("[{}] ForceRegenerate: {} reference(s) queued for deferred removal, state discarded", a_st.name, removed);
				if (wasActive && a_p) return NewGeneration(*a_p, a_st);
				return removed;
			}
		case Action::kRevalidate:
			return Revalidate(a_p, a_st, true);
		}
		return 0;
	}

	static void SendDone(const std::string& a_profile, Action a_action, const std::string& a_sub, int a_count)
	{
		auto src = SKSE::GetModCallbackEventSource();
		if (!src) return;
		SKSE::ModCallbackEvent ev{ RE::BSFixedString(kModEventDone), RE::BSFixedString(std::format("{}|{}|{}", a_profile, ActionName(a_action), a_sub)), static_cast<float>(a_count), nullptr };
		src->SendEvent(&ev);
	}

	static void Run(Action a_action, const std::string& a_profile, const std::string& a_sub, std::uint64_t a_ticket)
	{
		// no spawning, evaluation or cleanup while a loading screen is open (cell transition, coc, door):
		// the engine is attaching/detaching cells and job threads are busy. Try again shortly.
		auto player = RE::PlayerCharacter::GetSingleton();
		if (DeferredDeleter::IsLoading() || !player || !player->GetParentCell()) {
			RSF_LOG(kGeneral, "[{}] {} postponed: loading screen / cell transition in progress", a_profile, ActionName(a_action));
			std::thread([a_action, a_profile, a_sub, a_ticket]() {
				std::this_thread::sleep_for(std::chrono::milliseconds(250));
				SKSE::GetTaskInterface()->AddTask([a_action, a_profile, a_sub, a_ticket]() { Run(a_action, a_profile, a_sub, a_ticket); });
			}).detach();
			return;
		}
		auto& reg = SpawnRegistry::Get();
		auto  cfg = ConfigLoader::Get().Find(a_profile);
		int   count = 0;
		{
			std::scoped_lock l(reg.lock);
			auto&            st = reg.State(cfg ? cfg->name : a_profile);
			if (a_ticket && a_ticket != st.enterTicket) {
				logger::info("[{}] {} skipped: area was left again before the delayed task ran", st.name, ActionName(a_action));
				if (st.busy.load() > 0) st.busy--;  // a revert in between may have reset the counter
				return;
			}
			auto t0 = std::chrono::steady_clock::now();
			logger::info("[{}] >>> {}{}{}", st.name, ActionName(a_action), a_sub.empty() ? "" : " ", a_sub);
			try {
				count = Execute(a_action, cfg.get(), st, a_sub);
			} catch (const std::exception& ex) {
				logger::error("[{}] {} failed: {}", st.name, ActionName(a_action), ex.what());
			}
			reg.RebuildIndex();
			auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
			logger::info("[{}] <<< {} done in {} ms (result {}, active {}, records {})", st.name, ActionName(a_action), ms, count, st.active, st.records.size());
			if (st.busy.load() > 0) st.busy--;  // a revert in between may have reset the counter
		}
		if (Settings::Get().notifications)
			RE::DebugNotification(std::format("RSF: {} {} ({})", a_profile, ActionName(a_action), count).c_str());
		SendDone(cfg ? cfg->name : a_profile, a_action, a_sub, count);
	}

	bool Queue(Action a_action, std::string_view a_profile, std::string_view a_sub, int a_delayMs, std::uint64_t a_ticket)
	{
		auto cfg = ConfigLoader::Get().Find(a_profile);
		bool cleanupLike = a_action == Action::kCleanupProfile || a_action == Action::kCleanupSubProfile || a_action == Action::kSnapshotAndCleanup || a_action == Action::kRevalidate;
		auto& reg = SpawnRegistry::Get();
		if (!cfg) {
			// a saved state without config (profile folder removed) may still be cleaned up
			if (!(cleanupLike && reg.FindState(a_profile))) {
				logger::error("{}('{}'): unknown profile", ActionName(a_action), a_profile);
				return false;
			}
			logger::warn("{}('{}'): profile not configured anymore - only removing its saved references", ActionName(a_action), a_profile);
		} else if (!cfg->valid && !cleanupLike) {
			logger::error("{}('{}'): profile is invalid (see load log) - not executed", ActionName(a_action), a_profile);
			return false;
		}
		std::string sub(a_sub);
		if (a_action == Action::kSpawnSubProfile || a_action == Action::kCleanupSubProfile) {
			const SubProfile* s = cfg ? cfg->FindSub(sub) : nullptr;
			if (!s && a_action == Action::kSpawnSubProfile) {
				logger::error("{}('{}', '{}'): unknown subprofile", ActionName(a_action), a_profile, a_sub);
				return false;
			}
			if (s) sub = s->name;
		}
		std::string name = cfg ? cfg->name : std::string(a_profile);
		{
			std::scoped_lock l(reg.lock);
			reg.State(name).busy++;
		}
		auto task = [a_action, name, sub, a_ticket]() { Run(a_action, name, sub, a_ticket); };
		RSF_LOG(kGeneral, "[{}] queued {}{}{} (delay {} ms)", name, ActionName(a_action), sub.empty() ? "" : " ", sub, a_delayMs);
		if (a_delayMs > 0) {
			std::thread([task, a_delayMs]() {
				std::this_thread::sleep_for(std::chrono::milliseconds(a_delayMs));
				SKSE::GetTaskInterface()->AddTask(task);
			}).detach();
		} else {
			SKSE::GetTaskInterface()->AddTask(task);
		}
		return true;
	}

	void OnGameLoaded()
	{
		auto& reg = SpawnRegistry::Get();
		std::scoped_lock l(reg.lock);
		for (auto st : reg.AllStates()) {
			auto cfg = ConfigLoader::Get().Find(st->name);
			if (!cfg) {
				logger::warn("[{}] saved state found but the profile is not configured anymore - removing its references", st->name);
				ForgetAll(*st);
				continue;
			}
			if (st->active) {
				Revalidate(cfg.get(), *st, true);
			} else {
				// inactive: references were cleaned before saving; drop leftovers defensively
				int removed = CleanupManager::RemoveAll(*st, {});
				if (removed) logger::warn("[{}] inactive profile still had {} reference(s) in the save - removed", st->name, removed);
			}
		}
		reg.RebuildIndex();
	}

	void ReloadConfig()
	{
		Settings::Get().Load();
		ConfigLoader::Get().LoadAll();
	}
}
