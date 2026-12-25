#pragma once

#pragma warning(push)
#include <RE/Skyrim.h>
#include <REL/Relocation.h>
#include <SKSE/SKSE.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <spdlog/sinks/basic_file_sink.h>
#pragma warning(pop)

using namespace std::literals;

namespace logger = SKSE::log;

// 25.12.2026: Skyrim 1.7 beta build (RSF_BUILD17, alandtse's CommonLibSSE-NG 22.x, tools/build17.ps1).
// That library has no RE::DebugNotification; same game function and IDs as the SE/AE library. SE/AE build unchanged.
#ifdef RSF_BUILD17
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
