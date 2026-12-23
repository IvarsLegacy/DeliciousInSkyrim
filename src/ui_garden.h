#pragma once

// Delicious in Skyrim - Prisma views of the garden: the garden menu (plant / water / weed / treat / fertilise / harvest,
// seed table, compost) and the watering-can HUD widget shown while the player is in EE_GardenWorld.
// Input comes from the shared input sink in ui.cpp (same controller layout as the cooking menu).
namespace DIS::GardenUI
{
	void Init();  // after kDataLoaded, after UI::Init
	bool IsOpen();
	// mode: "plots" (optionally focused on area/index), "seeds" (seed table), "compost"
	bool Open(const std::string& mode, const std::string& area = {}, int index = -1);
	void Close();
	void CloseNow();  // runde 4: game thread only - synchronous close
	void Input(const std::string& action, bool pressed, const std::string& device);  // game thread
	void RefreshIfOpen();
	void UpdateHud();        // queues a HUD refresh (visibility + can level)
	void ApplyLayout(const json& layout);  // shared widget slot {x, y, scale, preview} (game thread)
	void RegisterEvents();   // player cell changes and menu open/close (after a game is loaded)
}
