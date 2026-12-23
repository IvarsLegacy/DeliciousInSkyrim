#pragma once

#include "ConfigLoader.h"
#include "SpawnRegistry.h"

// Consumption detection and safe removal of the framework's own dynamic references. Game thread only.
namespace RSF::CleanupManager
{
	// The record's reference if it still exists, is not deleted and still is "ours" (dynamic FormID, matching base).
	// Dynamic FormIDs are recycled by the engine, so the base check guards against deleting a foreign reference.
	RE::TESObjectREFR* LookupOwnRef(const SpawnRecord& a_rec);
	RE::TESObjectREFR* LookupOwn(RE::FormID a_ref, RE::FormID a_base);

	// Updates an Active record (Active / Consumed / Lost) from the reference state. Returns the new state.
	SpawnState Evaluate(SpawnRecord& a_rec, const SubProfileRules& a_rules, std::string_view a_ctx);

	// Detaches the record's reference and hands it to the DeferredDeleter (Disable later, SetDelete when the
	// engine no longer processes it). Dynamic refs only. Clears ref/handle.
	bool RemoveRef(SpawnRecord& a_rec, std::string_view a_ctx);

	// Removes all references of a profile (optionally only one subprofile). Returns the number of removed refs.
	int RemoveAll(ProfileState& a_state, std::string_view a_subFilter);
}
