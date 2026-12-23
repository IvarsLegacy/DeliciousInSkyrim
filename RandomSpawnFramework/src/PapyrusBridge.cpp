#include "PapyrusBridge.h"
#include "ConfigLoader.h"
#include "Settings.h"
#include "SpawnManager.h"
#include "SpawnRegistry.h"

namespace RSF::PapyrusBridge
{
	using Tag = RE::StaticFunctionTag;
	using A = SpawnManager::Action;

	namespace
	{
		SpawnRegistry& Reg() { return SpawnRegistry::Get(); }

		bool Q(A a_action, const RE::BSFixedString& a_profile, std::string_view a_sub = {})
		{
			if (a_profile.empty()) {
				logger::error("{}: empty profile name", SpawnManager::ActionName(a_action));
				return false;
			}
			return SpawnManager::Queue(a_action, a_profile.c_str(), a_sub);
		}

		// -------------------------------------------------------------------------------------- actions
		bool SpawnProfile(Tag*, RE::BSFixedString a_profile) { return Q(A::kSpawnProfile, a_profile); }
		bool SpawnSubProfile(Tag*, RE::BSFixedString a_profile, RE::BSFixedString a_sub) { return Q(A::kSpawnSubProfile, a_profile, a_sub.c_str()); }
		bool CleanupProfile(Tag*, RE::BSFixedString a_profile) { return Q(A::kCleanupProfile, a_profile); }
		bool CleanupSubProfile(Tag*, RE::BSFixedString a_profile, RE::BSFixedString a_sub) { return Q(A::kCleanupSubProfile, a_profile, a_sub.c_str()); }
		bool SnapshotAndCleanup(Tag*, RE::BSFixedString a_profile) { return Q(A::kSnapshotAndCleanup, a_profile); }
		bool RestoreOrGenerate(Tag*, RE::BSFixedString a_profile) { return Q(A::kRestoreOrGenerate, a_profile); }
		bool ForceRegenerate(Tag*, RE::BSFixedString a_profile) { return Q(A::kForceRegenerate, a_profile); }

		bool MarkConsumed(Tag*, RE::TESObjectREFR* a_ref)
		{
			if (!a_ref) return false;
			std::scoped_lock l(Reg().lock);
			auto             hit = Reg().FindByRef(a_ref->GetFormID());
			if (!hit) {
				RSF_LOG(kEvents, "MarkConsumed({}): not a framework spawn", Hex(a_ref->GetFormID()));
				return false;
			}
			if (hit.record->state != SpawnState::kConsumed) {
				hit.record->state = SpawnState::kConsumed;
				RSF_LOG(kEvents, "[{}/{}] MarkConsumed ref {} (marker {} #{})", hit.profile->name, hit.record->sub, Hex(hit.record->ref), Hex(hit.record->marker), hit.record->index);
			}
			return true;
		}

		void ReloadConfig(Tag*)
		{
			SKSE::GetTaskInterface()->AddTask([]() { SpawnManager::ReloadConfig(); });
		}

		void SetLevelOverride(Tag*, RE::BSFixedString a_profile, std::int32_t a_level)
		{
			std::scoped_lock l(Reg().lock);
			auto             cfg = ConfigLoader::Get().Find(a_profile.c_str());
			Reg().State(cfg ? cfg->name : std::string(a_profile.c_str())).levelOverride = a_level < 0 ? -1 : a_level;
			RSF_LOG(kGeneral, "[{}] level override = {}", a_profile.c_str(), a_level);
		}

		// -------------------------------------------------------------------------------------- queries
		bool IsProfileLoaded(Tag*, RE::BSFixedString a_profile)
		{
			auto p = ConfigLoader::Get().Find(a_profile.c_str());
			return p && p->valid;
		}

		bool IsProfileActive(Tag*, RE::BSFixedString a_profile)
		{
			std::scoped_lock l(Reg().lock);
			auto             st = Reg().FindState(a_profile.c_str());
			return st && st->active;
		}

		bool IsProfileBusy(Tag*, RE::BSFixedString a_profile)
		{
			std::scoped_lock l(Reg().lock);
			auto             st = Reg().FindState(a_profile.c_str());
			return st && st->busy.load() > 0;
		}

		float GetGenerationAgeHours(Tag*, RE::BSFixedString a_profile)
		{
			std::scoped_lock l(Reg().lock);
			auto             st = Reg().FindState(a_profile.c_str());
			if (!st || st->genStartHours < 0.0f) return -1.0f;
			return SpawnManager::NowHours() - st->genStartHours;
		}

		RE::BSFixedString GetActiveEvent(Tag*, RE::BSFixedString a_profile)
		{
			std::scoped_lock l(Reg().lock);
			auto             st = Reg().FindState(a_profile.c_str());
			return st ? RE::BSFixedString(st->activeEvent.c_str()) : RE::BSFixedString("");
		}

		std::int32_t GetGeneration(Tag*, RE::BSFixedString a_profile)
		{
			std::scoped_lock l(Reg().lock);
			auto             st = Reg().FindState(a_profile.c_str());
			return st ? static_cast<std::int32_t>(st->generation) : 0;
		}

		std::int32_t CountStates(const RE::BSFixedString& a_profile, std::initializer_list<SpawnState> a_states)
		{
			std::scoped_lock l(Reg().lock);
			auto             st = Reg().FindState(a_profile.c_str());
			if (!st) return 0;
			std::int32_t n = 0;
			for (auto& r : st->records)
				if (std::find(a_states.begin(), a_states.end(), r.state) != a_states.end()) ++n;
			return n;
		}

		std::int32_t GetActiveCount(Tag*, RE::BSFixedString a_profile) { return CountStates(a_profile, { SpawnState::kActive }); }
		std::int32_t GetRemainingCount(Tag*, RE::BSFixedString a_profile) { return CountStates(a_profile, { SpawnState::kActive, SpawnState::kPending, SpawnState::kLost }); }
		std::int32_t GetConsumedCount(Tag*, RE::BSFixedString a_profile) { return CountStates(a_profile, { SpawnState::kConsumed }); }

		std::vector<RE::TESObjectREFR*> GetSpawnedRefs(Tag*, RE::BSFixedString a_profile, RE::BSFixedString a_sub)
		{
			std::vector<RE::TESObjectREFR*> out;
			std::scoped_lock                l(Reg().lock);
			auto                            st = Reg().FindState(a_profile.c_str());
			if (!st) return out;
			auto filter = Lower(a_sub.c_str());
			for (auto& r : st->records) {
				if (!r.ref || (!filter.empty() && Lower(r.sub) != filter)) continue;
				if (auto ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(r.ref); ref && !ref->IsDeleted()) out.push_back(ref);
			}
			return out;
		}

		bool IsSpawnedRef(Tag*, RE::TESObjectREFR* a_ref)
		{
			if (!a_ref) return false;
			std::scoped_lock l(Reg().lock);
			return static_cast<bool>(Reg().FindByRef(a_ref->GetFormID()));
		}

		RE::BSFixedString GetRefProfile(Tag*, RE::TESObjectREFR* a_ref)
		{
			if (!a_ref) return "";
			std::scoped_lock l(Reg().lock);
			auto             hit = Reg().FindByRef(a_ref->GetFormID());
			return hit ? hit.profile->name.c_str() : "";
		}

		RE::BSFixedString GetRefSubProfile(Tag*, RE::TESObjectREFR* a_ref)
		{
			if (!a_ref) return "";
			std::scoped_lock l(Reg().lock);
			auto             hit = Reg().FindByRef(a_ref->GetFormID());
			return hit ? hit.record->sub.c_str() : "";
		}

		RE::TESObjectREFR* GetRefMarker(Tag*, RE::TESObjectREFR* a_ref)
		{
			if (!a_ref) return nullptr;
			std::scoped_lock l(Reg().lock);
			auto             hit = Reg().FindByRef(a_ref->GetFormID());
			return hit ? RE::TESForm::LookupByID<RE::TESObjectREFR>(hit.record->marker) : nullptr;
		}

		std::vector<RE::BSFixedString> GetProfileNames(Tag*)
		{
			std::vector<RE::BSFixedString> out;
			for (auto& p : ConfigLoader::Get().All()) out.emplace_back(p->name.c_str());
			return out;
		}

		std::int32_t GetApiVersion(Tag*) { return kApiVersion; }
	}

	bool Register(RE::BSScript::IVirtualMachine* a_vm)
	{
		constexpr auto C = "RandomSpawnFramework"sv;
		a_vm->RegisterFunction("SpawnProfile"sv, C, SpawnProfile);
		a_vm->RegisterFunction("SpawnSubProfile"sv, C, SpawnSubProfile);
		a_vm->RegisterFunction("CleanupProfile"sv, C, CleanupProfile);
		a_vm->RegisterFunction("CleanupSubProfile"sv, C, CleanupSubProfile);
		a_vm->RegisterFunction("SnapshotAndCleanup"sv, C, SnapshotAndCleanup);
		a_vm->RegisterFunction("RestoreOrGenerate"sv, C, RestoreOrGenerate);
		a_vm->RegisterFunction("ForceRegenerate"sv, C, ForceRegenerate);
		a_vm->RegisterFunction("MarkConsumed"sv, C, MarkConsumed);
		a_vm->RegisterFunction("ReloadConfig"sv, C, ReloadConfig);
		a_vm->RegisterFunction("SetLevelOverride"sv, C, SetLevelOverride);
		a_vm->RegisterFunction("IsProfileLoaded"sv, C, IsProfileLoaded);
		a_vm->RegisterFunction("IsProfileActive"sv, C, IsProfileActive);
		a_vm->RegisterFunction("IsProfileBusy"sv, C, IsProfileBusy);
		a_vm->RegisterFunction("GetGenerationAgeHours"sv, C, GetGenerationAgeHours);
		a_vm->RegisterFunction("GetActiveEvent"sv, C, GetActiveEvent);
		a_vm->RegisterFunction("GetGeneration"sv, C, GetGeneration);
		a_vm->RegisterFunction("GetActiveCount"sv, C, GetActiveCount);
		a_vm->RegisterFunction("GetRemainingCount"sv, C, GetRemainingCount);
		a_vm->RegisterFunction("GetConsumedCount"sv, C, GetConsumedCount);
		a_vm->RegisterFunction("GetSpawnedRefs"sv, C, GetSpawnedRefs);
		a_vm->RegisterFunction("IsSpawnedRef"sv, C, IsSpawnedRef);
		a_vm->RegisterFunction("GetRefProfile"sv, C, GetRefProfile);
		a_vm->RegisterFunction("GetRefSubProfile"sv, C, GetRefSubProfile);
		a_vm->RegisterFunction("GetRefMarker"sv, C, GetRefMarker);
		a_vm->RegisterFunction("GetProfileNames"sv, C, GetProfileNames);
		a_vm->RegisterFunction("GetApiVersion"sv, C, GetApiVersion);
		logger::info("Papyrus: {} natives registered on script RandomSpawnFramework", 25);
		return true;
	}
}
