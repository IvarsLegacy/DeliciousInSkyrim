#include "FormResolver.h"
#include "RandomEngine.h"
#include "Settings.h"

namespace RSF::FormResolver
{
	RE::TESForm* Resolve(std::string_view a_spec, std::string* a_error)
	{
		auto fail = [&](std::string a_msg) -> RE::TESForm* {
			if (a_error) *a_error = std::move(a_msg);
			return nullptr;
		};
		auto spec = Trim(a_spec);
		if (spec.empty()) return fail("empty form");

		std::string idText = spec;
		std::string plugin;
		if (auto t = spec.find('~'); t != std::string::npos) {
			idText = Trim(spec.substr(0, t));
			plugin = Trim(spec.substr(t + 1));
		}
		std::uint32_t id = 0;
		try {
			std::size_t pos = 0;
			// base 16 for "0x..." and also for plain digits: FormIDs are always written in hex in xEdit/CK.
			// (The ItemMoving parser read plain numbers as decimal, which was a common pitfall.)
			id = static_cast<std::uint32_t>(std::stoul(idText, &pos, 16));
			if (pos != idText.size()) return fail(std::format("'{}' is not a hex FormID", idText));
		} catch (...) {
			return fail(std::format("'{}' is not a hex FormID", idText));
		}

		auto dh = RE::TESDataHandler::GetSingleton();
		if (!dh) return fail("TESDataHandler not available");
		RE::TESForm* form = nullptr;
		if (plugin.empty()) {
			form = RE::TESForm::LookupByID(id);
			if (!form) return fail(std::format("runtime FormID {} not found", Hex(id)));
		} else {
			if (!dh->LookupModByName(plugin)) return fail(std::format("plugin '{}' is not loaded", plugin));
			// only the local part counts; a leading load order byte typed by mistake is ignored
			form = dh->LookupForm(id & 0x00FFFFFF, plugin);
			if (!form) return fail(std::format("{}~{} not found (wrong local FormID?)", Hex(id & 0x00FFFFFF), plugin));
		}
		RSF_LOG(kResolve, "  resolved '{}' -> {}", spec, Describe(form));
		return form;
	}

	static void ExpandInto(RE::TESForm* a_form, std::string_view a_context, std::vector<RE::FormID>& a_out, int a_depth)
	{
		if (!a_form || a_depth > 4) return;
		if (auto list = a_form->As<RE::BGSListForm>()) {
			for (auto f : list->forms) ExpandInto(f, a_context, a_out, a_depth + 1);
			if (list->scriptAddedTempForms) {
				for (auto id : *list->scriptAddedTempForms) ExpandInto(RE::TESForm::LookupByID(id), a_context, a_out, a_depth + 1);
			}
			return;
		}
		auto ref = a_form->AsReference();
		if (!ref) {
			logger::warn("[{}] marker list entry {} is not a placed reference - ignored", a_context, Describe(a_form));
			return;
		}
		if (ref->IsDeleted()) {
			logger::warn("[{}] marker {} is deleted - ignored", a_context, Hex(ref->GetFormID()));
			return;
		}
		a_out.push_back(ref->GetFormID());
	}

	std::vector<RE::FormID> ExpandMarkers(RE::TESForm* a_form, std::string_view a_context)
	{
		std::vector<RE::FormID> out;
		ExpandInto(a_form, a_context, out, 0);
		// duplicates would spawn twice on the same marker
		std::vector<RE::FormID>        unique;
		std::unordered_set<RE::FormID> seen;
		for (auto id : out)
			if (seen.insert(id).second) unique.push_back(id);
		if (unique.size() != out.size())
			logger::warn("[{}] {} duplicate marker(s) removed", a_context, out.size() - unique.size());
		return unique;
	}

	bool IsSpawnable(RE::TESForm* a_form)
	{
		if (!a_form) return false;
		if (a_form->Is(RE::FormType::FormList)) return true;
		if (a_form->AsReference()) return false;
		return a_form->IsBoundObject();
	}

	static RE::TESBoundObject* RollLeveledItem(RE::TESLevItem* a_list, int a_level, RandomEngine& a_rng, int a_depth)
	{
		RE::TESLeveledList* ll = a_list;
		if (a_rng.Chance(static_cast<float>(ll->GetChanceNone()))) return nullptr;
		std::vector<const RE::LEVELED_OBJECT*> eligible;
		int                                    best = -1;
		for (std::uint32_t i = 0; i < ll->entries.size(); ++i) {
			const auto& e = ll->entries[i];
			if (!e.form || e.level > a_level) continue;
			eligible.push_back(&e);
			best = (std::max)(best, static_cast<int>(e.level));
		}
		if (eligible.empty()) return nullptr;
		std::vector<const RE::LEVELED_OBJECT*> pool;
		if (ll->llFlags & RE::TESLeveledList::kCalculateFromAllLevelsLTOrEqPCLevel) {
			pool = eligible;
		} else {
			for (auto e : eligible)
				if (e->level == best) pool.push_back(e);
		}
		auto pick = pool[static_cast<std::size_t>(a_rng.Range(0, static_cast<int>(pool.size()) - 1))];
		return PickConcrete(pick->form, a_level, a_rng, a_depth + 1);
	}

	RE::TESBoundObject* PickConcrete(RE::TESForm* a_form, int a_level, RandomEngine& a_rng, int a_depth)
	{
		if (!a_form || a_depth > 8) return nullptr;
		if (auto list = a_form->As<RE::BGSListForm>()) {
			std::vector<RE::TESForm*> items;
			for (auto f : list->forms)
				if (f) items.push_back(f);
			if (list->scriptAddedTempForms)
				for (auto id : *list->scriptAddedTempForms)
					if (auto f = RE::TESForm::LookupByID(id)) items.push_back(f);
			if (items.empty()) return nullptr;
			return PickConcrete(items[static_cast<std::size_t>(a_rng.Range(0, static_cast<int>(items.size()) - 1))], a_level, a_rng, a_depth + 1);
		}
		if (auto lev = a_form->As<RE::TESLevItem>()) return RollLeveledItem(lev, a_level, a_rng, a_depth);
		if (a_form->AsReference()) return nullptr;
		return a_form->IsBoundObject() ? static_cast<RE::TESBoundObject*>(a_form) : nullptr;
	}

	bool IsInventoryItem(const RE::TESForm* a_base)
	{
		if (!a_base) return false;
		switch (a_base->GetFormType()) {
		case RE::FormType::Weapon:
		case RE::FormType::Armor:
		case RE::FormType::Ammo:
		case RE::FormType::Misc:
		case RE::FormType::Book:
		case RE::FormType::Ingredient:
		case RE::FormType::AlchemyItem:
		case RE::FormType::Scroll:
		case RE::FormType::SoulGem:
		case RE::FormType::KeyMaster:
		case RE::FormType::Note:
			return true;
		default:
			return false;
		}
	}

	std::string Describe(const RE::TESForm* a_form)
	{
		if (!a_form) return "<none>";
		std::string name;
		if (auto edid = a_form->GetFormEditorID(); edid && edid[0]) name = edid;
		if (name.empty()) {
			if (auto n = a_form->GetName(); n && n[0]) name = n;
		}
		auto file = a_form->GetFile(0);
		return std::format("{} ({}{}{}, {})", Hex(a_form->GetFormID()), name.empty() ? "-" : name, file ? " @ " : "",
			file ? std::string(file->GetFilename()) : std::string(), RE::FormTypeToString(a_form->GetFormType()));
	}
}
