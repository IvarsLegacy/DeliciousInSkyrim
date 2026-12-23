#pragma once

// Delicious in Skyrim - 12.12.2026 (user): the wood and stone storage show what is in them. ONE placed activator each (EE_WoodStore /
// EE_StoneStore, anywhere, any number); this module gives it the model of the bought upgrade (woodshed_1..5, stone_yard_1..4 =
// bigger bin out of better material) and shows the shapes Fill1..Fill5 of that model up to the current stock.
namespace DIS::Stores
{
	void OnDataLoaded();
	void OnGameLoaded();
	void Tick();   // story.cpp 20 Hz tick (game thread), throttled inside
}
