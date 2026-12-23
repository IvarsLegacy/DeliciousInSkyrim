#pragma once

// SKSE co-save: one record 'RSFS' with all profile states. FormIDs are resolved through SKSE on load so a
// changed load order keeps working; records of removed plugins are dropped.
namespace RSF::Serialization
{
	inline constexpr std::uint32_t kUniqueID = 'RSPF';
	inline constexpr std::uint32_t kRecordStates = 'RSFS';
	inline constexpr std::uint32_t kRecordDeferred = 'RSFD';  // pending deferred removals
	inline constexpr std::uint32_t kVersion = 2;  // 2: + active generation event name per profile (1 still readable)

	void Install();
}
