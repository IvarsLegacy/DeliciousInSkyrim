#pragma once

// Delicious in Skyrim - Prisma "Restaurant Ledger": open orders / tray, menu board, expansions and furniture,
// design (slot -> wood type / style), staff and builds. Same house style and controller layout as the cooking menu
// (no Y, no D-pad left/right, no shoulder buttons or triggers; keyboard Insert = back). Own input sink.
namespace DIS::LedgerUI
{
	void Init();  // after kDataLoaded (needs Prisma UI)
	bool IsOpen();
	bool Open(const std::string& tab);  // "orders" | "menu" | "build" | "design" | "staff" ("" = orders)
	void Close();
	void RefreshIfOpen();
}
