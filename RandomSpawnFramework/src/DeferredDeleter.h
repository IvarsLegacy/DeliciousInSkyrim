#pragma once

// Engine-safe removal of the framework's own dynamic references.
//
// Disable + SetDelete directly during a cell transition crashed (AI/movement job thread still updating a
// spawned actor, SkyrimSE ID 40691). Removal is therefore a small state machine pumped on the game thread:
//   1. queued      - nothing happens while a loading screen is open; settle time after queueing
//   2. Disable()   - outside loading screens only, limited number per frame
//   3. SetDelete() - only after a delay, when the reference has no 3D anymore; actors additionally must not be
//                    in combat, not in the high AI process and their cell must no longer be attached.
//                    Otherwise the entry simply waits (a disabled leftover is harmless; nothing is forced).
// Pending entries are stored in the co-save, so removal continues after saving/loading.
namespace RSF::DeferredDeleter
{
	void        Start();  // kDataLoaded: starts the pump timer thread
	void        Enqueue(RE::FormID a_ref, RE::FormID a_base);  // game thread
	std::size_t Pending();
	bool        IsLoading();  // a loading screen is open (no engine object work then)

	void Save(SKSE::SerializationInterface* a_intfc);
	void Load(SKSE::SerializationInterface* a_intfc, std::uint32_t a_version);
	void Revert();
}
