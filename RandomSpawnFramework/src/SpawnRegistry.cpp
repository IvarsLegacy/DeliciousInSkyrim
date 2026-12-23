#include "SpawnRegistry.h"
#include "Settings.h"

namespace RSF
{
	const char* StateName(SpawnState a_state)
	{
		switch (a_state) {
		case SpawnState::kPending: return "Pending";
		case SpawnState::kActive: return "Active";
		case SpawnState::kConsumed: return "Consumed";
		case SpawnState::kLost: return "Lost";
		}
		return "?";
	}

	SpawnRegistry& SpawnRegistry::Get()
	{
		static SpawnRegistry r;
		return r;
	}

	ProfileState& SpawnRegistry::State(std::string_view a_profile)
	{
		std::scoped_lock l(lock);
		auto             key = Lower(a_profile);
		auto&            slot = _states[key];
		if (!slot) {
			slot = std::make_unique<ProfileState>();
			slot->name = std::string(a_profile);
		}
		return *slot;
	}

	ProfileState* SpawnRegistry::FindState(std::string_view a_profile)
	{
		std::scoped_lock l(lock);
		auto             it = _states.find(Lower(a_profile));
		return it == _states.end() ? nullptr : it->second.get();
	}

	std::vector<ProfileState*> SpawnRegistry::AllStates()
	{
		std::scoped_lock           l(lock);
		std::vector<ProfileState*> out;
		for (auto& [k, s] : _states) out.push_back(s.get());
		return out;
	}

	SpawnRegistry::Hit SpawnRegistry::FindByRef(RE::FormID a_ref)
	{
		std::scoped_lock l(lock);
		if (!a_ref) return {};
		auto it = _byRef.find(a_ref);
		if (it == _byRef.end()) return {};
		auto [ps, idx] = it->second;
		if (idx >= ps->records.size() || ps->records[idx].ref != a_ref) return {};  // stale index
		return { ps, &ps->records[idx] };
	}

	SpawnRegistry::Hit SpawnRegistry::FindByHandle(std::uint32_t a_handle)
	{
		std::scoped_lock l(lock);
		if (!a_handle) return {};
		auto it = _byHandle.find(a_handle);
		return it == _byHandle.end() ? Hit{} : FindByRef(it->second);
	}

	void SpawnRegistry::RebuildIndex()
	{
		std::scoped_lock l(lock);
		_byRef.clear();
		_byHandle.clear();
		for (auto& [k, s] : _states) {
			for (std::size_t i = 0; i < s->records.size(); ++i) {
				auto& r = s->records[i];
				if (!r.ref) continue;
				_byRef[r.ref] = { s.get(), i };
				if (r.handle) _byHandle[r.handle] = r.ref;
			}
		}
	}

	void SpawnRegistry::Clear()
	{
		std::scoped_lock l(lock);
		_states.clear();
		_byRef.clear();
		_byHandle.clear();
	}
}
