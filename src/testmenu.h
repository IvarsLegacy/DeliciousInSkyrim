#pragma once

// 13.12.2026 (user): test shortcuts for testers only. Data/SKSE/Plugins/Delicious/DeliciousTest.ini
//   [Test]
//   TestMenu=1      ; 1 = show the "Debug" and "Test" pages in SKSE Menu Framework, 0 (default) = hidden for players
namespace DIS::TestMenu
{
	bool Enabled();            // read once at startup
	void __stdcall Render();   // SKSE Menu Framework page "Test"
	// 21.12.2026 (release 1.0): cheat/test natives (Debug*, AddStock, GrantUpgrade ...) are only registered for testers,
	// so players cannot call them with the console (cgf). Our own game scripts never call them (checked).
	bool NativeAllowed(std::string_view name);
}
