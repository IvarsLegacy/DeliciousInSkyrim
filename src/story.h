#pragma once

// Delicious in Skyrim - story phase C1 (10.12.2026, DESIGN/16_Story-Drehbuch.md, 15_Wald-Fortschrittsplan.md, 14_Spieltest):
//  - Lumi: a small glowing orb with fluttering wings (LIGH DIS_LumiOrb with own model, ref EE_LumiRef). The DLL moves the
//    reference every frame (fly to targets, wait, bob, roam between points, accompany the first forest visit), flutters the
//    wings, pulses while she speaks. Not a follower, no AI; talked to through "Lumi's Lantern" (EE_LumiLanternRef).
//  - Voice / subtitle player: every line has an ID (DESIGN/16_*.csv). Audio is optional: story/voices.json maps IDs to files
//    (default search Sound\Delicious\Voice\<speaker>\<ID>.xwm|.wav); without a file the subtitle stays for a time based on
//    the text length. Subtitles look like Skyrim's (Prisma story view).
//  - Tutorial engine: data driven (story/tutorial.json): step = lines + Lumi target + Prisma card + completion event +
//    next step; deferred steps wait for their condition; switch off / restart (setting + natives).
//  - Thornvale: spirit stag actor (EE_ThornvaleRef, essential + invulnerable, ghost shader), first meeting in forest zone T1
//    (DIS_MQ02), afterwards at the forest cave in the garden; activation opens his Prisma window.
//  - Ambient comments / banter with cooldowns from story/story.json.
// Events come from the gameplay modules through Emit() (any thread; processed on the game thread).
namespace DIS::Story
{
	void OnDataLoaded();  // after EspIndex::Build and the Prisma views
	void DropEvents();    // revert (load / new game): events of the old session
	void OnPreLoad();     // another save is about to be loaded: stop and drop waiting events
	void OnGameLoaded();  // after the co-save state is loaded (new game / load)
	void Emit(const std::string& ev, const json& detail = json::object());  // thread safe
	bool OwnsStarterTools();  // true: Lumi hands out the starter tools (Nodes::Tick does not give them on garden entry)
	bool RegisterPapyrus(RE::BSScript::IVirtualMachine* vm);  // script DIS_Story
	std::string StatusText();
	// 10.12.2026: short positional line from a world point (corrupted fairies); game thread; false = skipped (busy / unknown id)
	bool SayAt(const std::string& id, const RE::NiPoint3& at, int prio = -1, double maxWait = 1.5);
	bool LumiCompanionActive();  // Lumi accompanies the player into the forests (friendship level + her talk window toggle)
	// 10.12.2026 (user died in the tutorial): -1 = not known yet (no game loaded / story tick not run), otherwise bit 0 = tutorial
	// running (started, not finished), bit 1 = tutorial enabled and not finished (also before it was started). Any thread.
	int TutorialSpiritGate();
	// 11.12.2026 "Skip tutorial": -1 unknown, 10000 finished, 20000 finished by skipping, otherwise done * 100 + total (chain steps). Any thread.
	int  TutorialProgress();
	void RequestSkipTutorial(const char* src);   // any thread (queued to the game thread); src = static string for the log
	// 23.12.2026 start quest DIS_MQ00 "Did You See the Fairy?": -2 no game, -1 not started, 5..30 running, 100 done (any thread);
	// RequestStartQuest(1) = start now (exotic start mods), 2 = skip the walk (Lumi waits at the open inn door)
	int  StartQuestStage();
	void RequestStartQuest(int what);
	// C2b (10.12.2026) - guardian fights (bosses.cpp), game thread:
	// quest = sequence priority; at = play there; src = the speaking actor (line dropped when it is gone at the start of the line).
	// Every line (also queued ones) is checked against the player's distance when it starts (story.json speech.maxDist).
	void SayLine(const std::string& id, bool quest, const RE::NiPoint3* at = nullptr, RE::TESObjectREFR* src = nullptr);
	void PauseBefore(const std::string& id, double seconds);   // 19.12.: silence before a queued line (after the line in front of it)
	std::string SpeakerOf(const std::string& id);
	int  DropSpeaker(const std::string& speaker, const char* why);   // queued lines of that speaker removed, a running one stopped
	bool SpeakerBusy(const std::string& speaker);                    // speaking or something queued
	void QueueThornvale(const std::vector<std::string>& ids);   // said the next time the player talks to Thornvale (before his greeting)
	void QueueLumi(const std::vector<std::string>& ids);        // story fix 10.12.: said the next time the player opens Lumi's lantern window (instead of hello)
	bool LumiWithPlayer(float maxDist);
	// dungeon block 11.12.2026: story flags (State::flags["story"]["flags"]) - keyFound, sealKnown, crystals, crystalsPlaced (game thread)
	void SetFlag(const std::string& k, const json& v);
	json GetFlag(const std::string& k);                         // Lumi in the player's world and near
	void SetBossLumi(bool on);                                  // Lumi comes along into the forest (Nightshade)
	void FishSpotLoaded(RE::TESObjectREFR* spot);   // 11.12.: DIS_FishSpot OnLoad - registers the spot (tutorial target) and lifts it to the water surface
	bool PlaySfx(const std::string& rel, const RE::NiPoint3& at, float volume = 1.0f);  // 11.12.: positional sound file (path below Data), game thread
	// 15.12.2026 staff talk (staff.cpp): model {speaker, role, line, panel{title, rows[{l,r}], note}, choices[{id,label}]}; game thread.
	// Calling it again while open updates the window. onClose runs when the player leaves the window (not after CloseExternalTalk).
	void ExternalTalk(const json& model, std::function<void(const std::string&)> onChoice, std::function<void()> onClose);
	void CloseExternalTalk();
	bool ExternalTalkOpen();
}
