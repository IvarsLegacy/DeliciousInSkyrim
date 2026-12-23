#include "CleanupManager.h"
#include "DeferredDeleter.h"
#include "FormResolver.h"
#include "Settings.h"

namespace RSF::CleanupManager
{
	RE::TESObjectREFR* LookupOwn(RE::FormID a_ref, RE::FormID a_base)
	{
		if (!a_ref) return nullptr;
		auto form = RE::TESForm::LookupByID(a_ref);
		if (!form) return nullptr;
		auto ref = form->AsReference();
		if (!ref || ref->IsDeleted() || ref->IsMarkedForDeletion()) return nullptr;
		if (!ref->IsDynamicForm()) return nullptr;  // never touch CK placed references
		auto base = ref->GetBaseObject();
		if (!base) return nullptr;
		if (base->GetFormID() == a_base) return ref;
		// leveled NPCs get a generated base; accept any actor when the record's base is a leveled character
		auto recBase = RE::TESForm::LookupByID(a_base);
		if (recBase && recBase->Is(RE::FormType::LeveledNPC) && ref->Is(RE::FormType::ActorCharacter)) return ref;
		return nullptr;
	}

	RE::TESObjectREFR* LookupOwnRef(const SpawnRecord& a_rec)
	{
		return LookupOwn(a_rec.ref, a_rec.base);
	}

	SpawnState Evaluate(SpawnRecord& a_rec, const SubProfileRules& a_rules, std::string_view a_ctx)
	{
		if (a_rec.state != SpawnState::kActive) return a_rec.state;
		auto        base = RE::TESForm::LookupByID(a_rec.base);
		bool        item = FormResolver::IsInventoryItem(base);
		auto        ref = LookupOwnRef(a_rec);
		const char* why = nullptr;
		SpawnState  next = SpawnState::kActive;

		if (!ref) {
			if (item) {
				next = SpawnState::kConsumed, why = "missing item (picked up)";
			} else if (a_rules.missingIsConsumed) {
				next = SpawnState::kConsumed, why = "missing (MissingIsConsumed=1)";
			} else {
				next = SpawnState::kLost, why = "missing without consumption signal";
			}
		} else if (auto actor = ref->As<RE::Actor>(); actor && actor->IsDead()) {
			next = SpawnState::kConsumed, why = "dead";
		} else if ((ref->formFlags & RE::TESObjectREFR::RecordFlags::kHarvested) &&
				   (ref->GetBaseObject()->Is(RE::FormType::Flora) || ref->GetBaseObject()->Is(RE::FormType::Tree))) {
			next = SpawnState::kConsumed, why = "harvested";
		} else if (item && !ref->GetParentCell()) {
			next = SpawnState::kConsumed, why = "in an inventory";
		} else if (ref->IsDisabled()) {
			if (a_rules.disabledIsConsumed)
				next = SpawnState::kConsumed, why = "disabled (DisabledIsConsumed=1)";
			else
				why = "disabled but DisabledIsConsumed=0 - kept";
		}
		if (next != a_rec.state || why)
			RSF_LOG(kCleanup, "[{}] evaluate marker {} #{} ref {}: {} -> {}", a_ctx, Hex(a_rec.marker), a_rec.index, Hex(a_rec.ref), why ? why : "present", StateName(next));
		a_rec.state = next;
		return next;
	}

	bool RemoveRef(SpawnRecord& a_rec, std::string_view a_ctx)
	{
		if (!a_rec.ref) return false;
		auto ref = LookupOwnRef(a_rec);
		bool removed = false;
		if (ref && !ref->GetParentCell()) {
			// in an inventory or in limbo: not a world object anymore, never delete it from there
			RSF_LOG(kCleanup, "[{}] ref {} has no parent cell (picked up?) - released, not deleted", a_ctx, Hex(a_rec.ref));
		} else if (ref) {
			// never Disable/SetDelete synchronously: AI/movement job threads may still process the actor and the
			// cleanup often runs during a cell transition. The deferred deleter disables and deletes engine-safely.
			RSF_LOG(kCleanup, "[{}] release ref {} base {} (marker {} #{}, state {}) -> deferred removal", a_ctx, Hex(a_rec.ref), Hex(a_rec.base), Hex(a_rec.marker), a_rec.index, StateName(a_rec.state));
			DeferredDeleter::Enqueue(a_rec.ref, a_rec.base);
			removed = true;
		} else {
			RSF_LOG(kCleanup, "[{}] ref {} (marker {} #{}) already gone or no longer ours - nothing to remove", a_ctx, Hex(a_rec.ref), Hex(a_rec.marker), a_rec.index);
		}
		a_rec.ref = 0;
		a_rec.handle = 0;
		return removed;
	}

	int RemoveAll(ProfileState& a_state, std::string_view a_subFilter)
	{
		auto filter = Lower(a_subFilter);
		int  n = 0;
		for (auto& r : a_state.records) {
			if (!filter.empty() && Lower(r.sub) != filter) continue;
			if (RemoveRef(r, a_state.name + "/" + r.sub)) ++n;
		}
		return n;
	}
}
