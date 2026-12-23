#pragma once
#include "pch.h"

// 16.12.2026 (user: "wir brauchen ja auch noch die Essensanimationen ... Loeffel in die Hand ... zum Mund fuehren ... vom Teller"):
// seated guests eat from their REAL plate on the table. No extra animation files / mods: after the normal animation update the
// right arm is bent by a two-bone IK (upper arm + forearm) towards the plate, then to the mouth, a pause, again. The cutlery
// (own model) is held in the right hand. Tuning: Data\SKSE\Plugins\Delicious\EatAnim.json (read every 2 s).
namespace DIS::EatAnim
{
	// plate = world position of the plate centre on the table; cutlery = "spoon" | "fork" | "none"; cup = world position of
	// the guest's cup on the table (0,0,0 = no cup)
	void Start(RE::Actor* a, const RE::NiPoint3& plate, const std::string& cutlery, const RE::NiPoint3& cup = {});
	void Stop(RE::Actor* a);
	bool Active(RE::Actor* a);
	void Frame(RE::Actor* a, float dt);   // from the Character::Update hook (story.cpp), after the animation update
	void Config(float dt);                // main thread, every frame: time step + config reload
}
