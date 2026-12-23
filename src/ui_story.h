#pragma once

// Delicious in Skyrim - Prisma view of the story (phase C1, 10.12.2026): Skyrim-style subtitles, the tutorial card
// ("what to do next, where in the menu") and the talk window of Lumi / Thornvale. One view, never focused except while
// the talk window is open. Input of the talk window comes from the shared input sink in ui.cpp.
namespace DIS::StoryUI
{
	void Init();   // after kDataLoaded (after UI::Init); no-op without Prisma
	bool Ready();
	bool HudAllowedNow();                 // game loaded and no vanilla menu / loading screen open (toasts use the same rule)
	void ApplyLayout(const json& layout);  // shared widget slot {x, y, scale, preview} -> corruption bar (game thread)
	void ApplySettings(const json& s);  // tutorialX/Y, offsets, subtitleBottom, subtitleSpeaker

	void Subtitle(const std::string& speaker, const std::string& text, double seconds);  // seconds <= 0: until ClearSubtitle
	void ClearSubtitle();
	void Tutorial(const json& card);
	void SetCardAway(bool away);   // 11.12.: hide the tutorial card outside our worlds  // {visible, title, text, where, step, total, progress, done}

	// phase C2a: corruption bar of the current forest zone (HUD part, only while in the forest):
	// {visible, zone, world, pct, done, need, state corrupted|cleansed|sealed, hud{x, y, offsetX, offsetY, width}}
	void Corruption(const json& model);
	// phase C2b: boss bar (only during a guardian / Nightshade fight): {visible, name, pct 0..100, phase, phases, shield, note}
	void Boss(const json& model);
	// runde 4 / 11.12. hpbar (user): small health bar of a struck node (dark stone / monolith / shadow remnant / rock / stump) -
	// remaining 0..1, corrupt = violet bar (corrupted objects) else stone-coloured. WORLD-ANCHORED: every struck object gets its own
	// bar above its top (object bounds); NodeBarsFrame projects the points to the screen ~30 Hz while at least one bar lives; a bar
	// fades ~4 s after the last hit (0.7 s after breaking). Any thread.
	void NodeHealth(RE::TESObjectREFR* ref, const std::string& name, double remaining, bool corrupt, float maxHeight = 0.0f);   // maxHeight > 0: cap above the origin (stump ACTI bounds are ~2.5x the visible stump)
	void NodeBarsFrame();   // every rendered frame (story.cpp Frame) - returns at once while no bar is active
	void LookInfo(const std::string& title, const std::string& text);   // block 7: skill look info under the crosshair ("" = hide)

	bool TalkOpen();
	void Talk(const json& model);  // {open:true, speaker, role, line, panel{title, rows[{l,r}], note}, choices[{id,label}]}
	void CloseTalk();
	void Input(const std::string& action, bool pressed, const std::string& device);  // game thread

	// callbacks into the story module (set by story.cpp)
	void SetHandlers(std::function<void(const std::string&)> onChoice, std::function<void()> onClose);
	void RegisterEvents();
	void SetGameLoaded(bool on);  // kPostLoadGame / kNewGame: before that the view never shows (no flashes during intro / main menu)  // menu open/close -> hide the HUD part while vanilla menus are open
}
