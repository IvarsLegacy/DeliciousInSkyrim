#pragma once

// Engine events: consumption detection (death, pick-up) and the optional automatic area triggers
// (player cell change / loading screen closed -> RestoreOrGenerate on enter, SnapshotAndCleanup on leave).
namespace RSF::Events
{
	void Install();         // kDataLoaded
	void OnGameLoaded();    // kPostLoadGame, after SpawnManager::OnGameLoaded
	void CheckArea(RE::TESObjectCELL* a_cell);  // game thread; nullptr = player's current cell
}
