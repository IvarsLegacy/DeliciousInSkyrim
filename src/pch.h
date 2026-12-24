#pragma once

#pragma warning(push)
#include <RE/Skyrim.h>
#include <REL/Relocation.h>
#include <SKSE/SKSE.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#ifdef NDEBUG
#	include <spdlog/sinks/basic_file_sink.h>
#else
#	include <spdlog/sinks/msvc_sink.h>
#endif
#pragma warning(pop)

using namespace std::literals;

namespace logger = SKSE::log;
using json = nlohmann::json;

#define DLLEXPORT __declspec(dllexport)

// 24.12.2026: Skyrim 1.7 beta build (DIS_BUILD17, alandtse's CommonLibSSE-NG 22.x, tools/build17.ps1). The newer library renamed a
// few functions (same game functions underneath); these wrappers keep one source for both builds. SE/AE build unchanged.
#ifdef DIS_BUILD17
// alandtse's CommonLibSSE-NG 22.x has no RE::DebugNotification; same game function and IDs as the SE/AE library (as in BondedSteeds).
namespace RE
{
	inline void DebugNotification(const char* a_notification, const char* a_soundToPlay = nullptr, bool a_cancelIfAlreadyQueued = true)
	{
		using func_t = void(const char*, const char*, bool);
		static REL::Relocation<func_t> func{ RELOCATION_ID(52050, 52933) };
		func(a_notification, a_soundToPlay, a_cancelIfAlreadyQueued);
	}
}
#endif
namespace DisAV
{
	inline void Restore(RE::ActorValueOwner* a_avo, RE::ACTOR_VALUE_MODIFIER a_mod, RE::ActorValue a_av, float a_value)
	{
#ifdef DIS_BUILD17
		a_avo->ModActorValue(a_mod, a_av, a_value);
#else
		a_avo->RestoreActorValue(a_mod, a_av, a_value);
#endif
	}
	inline void Mod(RE::ActorValueOwner* a_avo, RE::ActorValue a_av, float a_value)
	{
#ifdef DIS_BUILD17
		a_avo->ModBaseActorValue(a_av, a_value);
#else
		a_avo->ModActorValue(a_av, a_value);
#endif
	}
	inline bool SoundFromDescriptor(RE::BSAudioManager* a_am, RE::BSSoundHandle& a_handle, RE::BSISoundDescriptor* a_desc)
	{
#ifdef DIS_BUILD17
		return a_am->GetSoundHandle(a_handle, a_desc);
#else
		return a_am->BuildSoundDataFromDescriptor(a_handle, a_desc);
#endif
	}
	inline void SoundFromFile(RE::BSAudioManager* a_am, RE::BSSoundHandle& a_handle, const RE::BSResource::ID& a_file, std::uint32_t a_flags, std::uint32_t a_priority)
	{
#ifdef DIS_BUILD17
		a_am->GetSoundHandleByFile(a_handle, a_file, a_flags, a_priority);
#else
		a_am->BuildSoundDataFromFile(a_handle, a_file, a_flags, a_priority);
#endif
	}
	// ray casts: the 1.7 library wraps the collision filter word in RE::CFilter
	template <class T>
	inline void SetFilter(T& a_info, std::uint32_t a_value)
	{
#ifdef DIS_BUILD17
		a_info.filter = a_value;
#else
		a_info = a_value;
#endif
	}
	inline RE::BSScript::IVirtualMachine* VMImpl(RE::SkyrimVM* a_vm)
	{
#ifdef DIS_BUILD17
		(void)a_vm;
		return RE::BSScript::Internal::VirtualMachine::GetSingleton();
#else
		return a_vm ? a_vm->impl.get() : nullptr;
#endif
	}
}
