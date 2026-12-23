#pragma once

// Delicious in Skyrim - own message toasts (Prisma view "toast", 10.12.2026) instead of Skyrim's HUD notifications.
// Every Game::Notify / Game::NotifySystem / Papyrus DIS.Notify ends here. Slim dark strips that fade out quickly; up to
// ~4 stacked; gains of the same item merge ("Fieldstone +3 · Storage 268/300"), identical texts count up ("... x2").
// Without Prisma UI (or before the page loaded) the vanilla notification is used.
namespace DIS::Toast
{
	void Init();            // after kDataLoaded (no-op without Prisma)
	void RegisterEvents();  // after a game is loaded (menu open/close -> hide while vanilla menus are open)
	void SetGameLoaded(bool on);

	void Push(const std::string& text, bool system);  // any thread; '\n' separates several toasts
	void ApplyLayout(const json& layout);              // game thread: {x, y, scale, max, newestOnTop, preview}
	void SamplePush();                                 // test button: single, stacked, merged and storage-format toasts
}
