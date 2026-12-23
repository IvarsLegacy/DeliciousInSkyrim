#pragma once

#include "ConfigLoader.h"
#include "SpawnRegistry.h"

// Generation, restoration and placement of spawns. Public entry points are thread-safe and queue the actual
// work as an SKSE task on the game thread. When a task has finished, the mod event "RSF_Done" is sent
// (strArg "<Profile>|<Action>|<SubProfile>", numArg = number of references placed or removed).
//
// Extension point for later run managers (roguelike): a RunManager can drive rooms through Queue() with
// kSpawnProfile / kCleanupProfile and set a per-profile level via SetLevelOverride(); room data, completion
// and safety logic stay outside of this module.
namespace RSF::SpawnManager
{
	enum class Action
	{
		kSpawnProfile,        // new generation for all subprofiles (own previous spawns removed first)
		kSpawnSubProfile,     // re-roll one subprofile inside the current generation
		kCleanupProfile,      // remove all refs and forget the logical state
		kCleanupSubProfile,   // remove refs + records of one subprofile
		kSnapshotAndCleanup,  // Persistent: remember what is left, then remove refs. Temporary: = cleanup
		kRestoreOrGenerate,   // Persistent: restore until RegenerateHours, then re-roll. Temporary: generate
		kForceRegenerate,     // drop the logical state; generate immediately when the profile is active
		kRevalidate           // re-associate refs of an active profile (after loading a save)
	};
	const char* ActionName(Action a_action);

	// Thread-safe. false when the profile (or subprofile) is unknown or invalid; nothing is queued then.
	// a_enterTicket != 0: the task is skipped if the profile's enterTicket changed meanwhile (auto trigger).
	bool Queue(Action a_action, std::string_view a_profile, std::string_view a_sub = {}, int a_delayMs = 0, std::uint64_t a_enterTicket = 0);

	// Game thread. Called at kPostLoadGame after the co-save has been read.
	void OnGameLoaded();

	// Game thread. Reloads all profile INIs.
	void ReloadConfig();

	float NowHours();
	int   CurrentLevel(const Profile& a_profile, const ProfileState& a_state);
	bool  IsNight(const Profile& a_profile);
}
