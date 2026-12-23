#pragma once
// Delicious in Skyrim - visible carrying (15.12.2026, checklist 47 A "Trage-Animation"): the real plate / cup model is attached to
// the hand node of the carrying actor (player, servers, cooks) and a vanilla carry offset pose plays (Skyrim.esm IDLE
// OffsetCarryMQ201DrinkTray = tray in front, OffsetCarryMQ201DrinkR = drink in the right hand, OffsetStop ends it).
// Game thread only. Nothing is an inventory item; the attached model is a pure visual (removed again on Detach / unload).
#include "pch.h"

namespace DIS::Carry
{
	struct Spot
	{
		RE::NiPoint3 pos{};          // local offset at the node
		RE::NiPoint3 rotDeg{};       // local rotation (degrees, x y z)
		float        scale{ 1.0f };
	};
	// model = path as in TESModel (relative to Meshes\); node = skeleton node name
	bool Attach(RE::Actor* a, const std::string& model, const std::string& node, const Spot& spot, const char* slot = "DIS_Carry");
	// 15.12.2026 (user): plate WITH the food on it plus the cup - several models under one node (models are vessel-relative,
	// origin = vessel centre on the table, so plate + food stack by themselves); offsets in the set's own space
	struct Part { std::string model; RE::NiPoint3 at{}; };
	bool AttachSet(RE::Actor* a, const std::vector<Part>& parts, const std::string& node, const char* slot = "DIS_Carry");
	void Detach(RE::Actor* a, const char* slot = "DIS_Carry");
	bool Pose(RE::Actor* a, const char* animEvent);   // "OffsetCarryMQ201DrinkTray", "OffsetCarryMQ201DrinkR", "OffsetStop"
	std::string ModelOf(RE::TESForm* base);
	// the vanilla carry poses load their own prop (tray with goblets, cup ...) at an "AnimObject*" node: hide every child there
	// that is not ours. Returns the names found (log). Call a little after Pose (the prop is loaded asynchronously).
	std::string HideVanillaProps(RE::Actor* a, const char* slot = "DIS_Carry");
	// every frame (story.cpp frame hook): carried sets stay level in the world while the pose / walk moves the hand,
	// the pose's own props stay hidden
	void Frame();
	void Reset();   // 20.12.2026: forget carried sets before a save is loaded
	bool Hidden();   // 16.12.: player chose "food vanishes and reappears on the table" (no set, no pose)
	bool Has(RE::Actor* a, const char* slot = "DIS_Carry");   // the set is still attached (a drawn weapon / ended pose removes the tray)         // TESModel path of a base form ("" if none)
}
