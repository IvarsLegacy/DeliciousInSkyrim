#pragma once

// Delicious in Skyrim - Prisma UI cooking menu (09_Prisma_Kochmenue_UI.md).
// The view is created once at startup and stays hidden; OpenCookingMenu shows and focuses it.
// The JS page owns the screen flow; the DLL translates controller/keyboard input into abstract actions,
// answers dis_* listener calls and is the only truth for stocks and rolls.
namespace DIS::UI
{
	void Init();        // after kDataLoaded (does nothing without Prisma UI)
	bool Available();   // Prisma present and the page has loaded
	bool Open(const std::string& station);
	bool IsOpen();
	void Close();
	void CloseNow();  // runde 4: game thread only - closes synchronously (used when another Delicious menu opens in the same task)
	void RefreshIfOpen();  // stock changed from outside (debug page, Papyrus)
	// 11.12. (user: brief movement lock after closing some menus): after any Delicious menu closed - 120 ms later the module's
	// own view must not hold Prisma focus any more (released again if it does, logged); 700 ms later a one-line log of the input
	// state (pause, movement controls, Prisma focus, open menus) if something still blocks the player
	void AfterMenuClose(const char* who, std::function<void()> releaseOwn);
	// 11.12. (SKSE Menu Framework controller fast-scroll report): while the Menu Framework window is open our input sinks pass
	// every event on untouched and do nothing (set from menu.cpp's framework open/close event). Any thread.
	void SetMenuFrameworkOpen(bool open);
	bool MenuFrameworkOpen();
}
