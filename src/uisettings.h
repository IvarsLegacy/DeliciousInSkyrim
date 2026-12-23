#pragma once

// Delicious in Skyrim - interface settings of the player (10.12.2026): system-message switch, ONE shared spot for the
// alternating HUD widgets (corruption bar in the forest, garden HUD / watering can, carried plate or fertiliser) - optionally
// each widget at its own place - and an own place for the message toasts. Stored in Data/SKSE/Plugins/Delicious/DeliciousUI.json
// (not in the save, never shipped in dist, so an update keeps the player's layout). Edited on the SKSE Menu Framework page
// "Delicious > Interface".
namespace DIS::UISettings
{
	// widget place: TOP-LEFT corner in % of the screen (x = width, y = height) + scale (scales from the top-left corner)
	struct Slot
	{
		float x{ 2.2f };   // left side, clear of the vanilla notifications (top left), compass / enemy bar (top centre),
		float y{ 40.0f };  // subtitles / toasts (centre); the stack grows downwards to ~58 % at most
		float scale{ 1.0f };
	};

	struct ToastPlace
	{
		float x{ 50.0f };     // horizontal CENTRE in % of the screen width (10.12.: toasts sit centred, away from the vanilla notifications)
		float y{ 62.0f };     // top edge in % of the screen height (below the crosshair / sneak eye, above the subtitles)
		float scale{ 1.0f };
		int   max{ 4 };       // visible toasts at once
		bool  newestOnTop{ true };
	};

	struct Settings
	{
		bool       systemMessages{ false };  // loaded / data reloaded / forest respawned / debug actions (default OFF for players)
		Slot       slot;                     // shared spot: all three widgets at the same place (stacked when two show at once)
		bool       individual{ false };      // "Position widgets individually": cor / garden / carry use their own places
		bool       individualSet{ false };   // own places initialised (first switch-on copies the shared spot as a stack)
		Slot       cor, garden, carry;       // own places (only used with individual = true)
		ToastPlace toast;
		int        talkFrequency{ 2 };
		int        serveStyle{ 0 };          // 16.12. (user): 0 = carried visibly (tray pose; own animation with Open Animation Replacer), 1 = food vanishes at the pass and appears on the table
		int        speechPace{ 1 };          // 12.12. (user): pauses between spoken lines / lesson steps - 0 short, 1 normal, 2 long       // runde 4: idle chatter of Lumi / Thornvale - 0 off, 1 rare, 2 normal, 3 often
	};

	// approximate heights (% screen height at scale 1) of the widgets, used to initialise the individual places as a stack
	inline constexpr float kCorH = 6.4f, kCarryH = 5.8f, kGap = 0.8f;
	void InitIndividualFromShared(Settings& s);

	void     Load();  // startup (file optional; missing / broken -> defaults; old offset-only files are migrated)
	void     Save();
	Settings Get();
	void     Set(const Settings& s, bool saveNow);  // applies to all views (queued on the game thread)
	bool     SystemMessages();
	// runde 4: factor on the idle-chatter intervals (story.json idle.<speaker>.intervalSec): 0 = off (no idle chatter at all;
	// directed hints and story lines still play), rare 2.0, normal 1.0, often 0.5
	double   TalkIntervalScale();
	double   SpeechPauseScale();   // 12.12.: factor on speech gaps and tutorial step pauses (0.5 / 1 / 1.8)
	const char* TalkFrequencyName(int f);

	json SlotJson();   // {individual, shared{x,y,scale}, cor{..}, garden{..}, carry{..}, corH, preview} for the widget views
	json ToastJson();  // {x, y, scale, max, newestOnTop, preview}

	// shared-spot stacking across views: the story view reports the visible (scaled) height of the corruption bar in % screen
	// height (0 = hidden); the garden HUD view then starts below it
	void NoteCorruptionHeight(float vh);

	// preview / move mode: all affected widgets show sample content at their configured place, also while menus are open
	bool Preview();
	void SetPreview(bool on);
	void Apply();  // pushes the layout to the toast, story and garden HUD views
}
