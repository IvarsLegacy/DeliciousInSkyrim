#pragma once

// 13.12.2026 (user): kitchen swing door - the two leaves EE_SwingDoorL_<wood> / EE_SwingDoorR_<wood> (statics, hinge = origin,
// leaf along local +X (L) / -X (R), no collision) swing away from whoever walks through, both ways, with a soft spring.
// Placement in the CK: inside WRIntFreeWallStrDoor01/02(Pass) at (-64, 0, 0) and (+64, 0, 0), same rotation as the wall.
namespace DIS::SwingDoor
{
	void OnDataLoaded();
	void Frame(float dt);   // game thread, every frame (story.cpp frame hook)
}
