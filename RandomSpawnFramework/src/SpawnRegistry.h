#pragma once

// Runtime + saved state of every profile: generation, generation start time and one record per logical spawn.
// Identity of a spawn = (profile, subprofile, marker, spawn index). The dynamic reference is only a current
// "body" of that spawn and may change between restores. No raw pointers are kept.
namespace RSF
{
	enum class SpawnState : std::uint8_t
	{
		kPending = 0,   // logically present, no reference in the world (after snapshot, before restore)
		kActive = 1,    // reference placed and believed present
		kConsumed = 2,  // used up (MarkConsumed, killed, picked up, harvested, disabled ...)
		kLost = 3       // reference vanished without a consumption signal (engine cleanup); restored like Pending
	};
	const char* StateName(SpawnState a_state);

	struct SpawnRecord
	{
		std::string   sub;            // subprofile name (original spelling)
		RE::FormID    marker{ 0 };
		RE::FormID    base{ 0 };      // object that was passed to the engine (concrete item, NPC or leveled NPC)
		std::uint16_t index{ 0 };     // n-th spawn on this marker in this generation
		SpawnState    state{ SpawnState::kPending };
		RE::FormID    ref{ 0 };       // current dynamic reference, 0 = none. Kept until cleaned (re-lookup later).
		float         offX{ 0 }, offY{ 0 }, offZ{ 0 };
		float         angleZ{ 0 };     // absolute heading in radians
		// runtime only
		std::uint32_t handle{ 0 };     // native ObjectRefHandle for event matching
	};

	struct ProfileState
	{
		std::string              name;
		std::uint32_t            generation{ 0 };   // 0 = never generated
		float                    genStartHours{ -1.0f };  // game hours (GameDaysPassed * 24) at generation
		bool                     active{ false };   // references currently placed in the world
		std::string              activeEvent;       // generation event of the current generation ("" = none), saved
		std::vector<SpawnRecord> records;
		// runtime only
		int                      levelOverride{ -1 };
		std::atomic<int>         busy{ 0 };
		bool                     insideArea{ false };   // auto trigger bookkeeping
		std::uint64_t            enterTicket{ 0 };      // cancels outdated delayed enter tasks
	};

	class SpawnRegistry
	{
	public:
		static SpawnRegistry& Get();

		std::recursive_mutex lock;

		ProfileState& State(std::string_view a_profile);           // creates on demand
		ProfileState* FindState(std::string_view a_profile);
		std::vector<ProfileState*> AllStates();

		struct Hit
		{
			ProfileState* profile{ nullptr };
			SpawnRecord*  record{ nullptr };
			explicit operator bool() const { return record != nullptr; }
		};
		Hit FindByRef(RE::FormID a_ref);
		Hit FindByHandle(std::uint32_t a_handle);

		void RebuildIndex();      // after every structural change of a records vector
		void Clear();             // revert

		// co-save helpers
		void Save(SKSE::SerializationInterface* a_intfc);
		void Load(SKSE::SerializationInterface* a_intfc, std::uint32_t a_version, std::uint32_t a_length);

	private:
		std::map<std::string, std::unique_ptr<ProfileState>>                 _states;  // key lowercase
		std::unordered_map<RE::FormID, std::pair<ProfileState*, std::size_t>> _byRef;
		std::unordered_map<std::uint32_t, RE::FormID>                         _byHandle;
	};
}
