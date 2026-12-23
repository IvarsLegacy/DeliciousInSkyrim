#pragma once

// Plugin + local FormID resolution ("0x123~Plugin.esp"), marker list expansion and resolution of the
// configured spawn form (FormList / leveled item list) to the concrete base object that is placed.
namespace RSF
{
	class RandomEngine;

	namespace FormResolver
	{
		// "0x123~Plugin.esp" (local id, also for ESL/ESPFE) or "0x00012345" (full runtime id, e.g. Skyrim.esm forms).
		// a_error receives a readable reason when nullptr is returned.
		RE::TESForm* Resolve(std::string_view a_spec, std::string* a_error = nullptr);

		// A FormList with placed references, a single placed reference, or a FormList of FormLists.
		// Returns the FormIDs of all valid marker references (order of the lists).
		std::vector<RE::FormID> ExpandMarkers(RE::TESForm* a_form, std::string_view a_context);

		// Whether the configured form can act as a spawn source (bound object, leveled list or FormList).
		bool IsSpawnable(RE::TESForm* a_form);

		// Resolves the configured spawn form to the object that is passed to the engine:
		// FormList -> random element (recursive), TESLevItem -> rolled by level (own implementation, nested lists,
		// chance none), TESLevCharacter -> returned as is (the engine levels the actor like Papyrus PlaceAtMe).
		// nullptr = nothing (empty list, chance none).
		RE::TESBoundObject* PickConcrete(RE::TESForm* a_form, int a_level, RandomEngine& a_rng, int a_depth = 0);

		// Base types the player can pick up into an inventory (a missing ref of this type counts as consumed).
		bool IsInventoryItem(const RE::TESForm* a_base);

		std::string Describe(const RE::TESForm* a_form);  // "0xID (EditorID/Name, type)" for the log
	}
}
