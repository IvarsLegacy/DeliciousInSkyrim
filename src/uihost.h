#pragma once
// 22.12.2026: one UI host for all Delicious views - PrismaUI or Magelight UI, whichever is installed.
// Every view file keeps talking to the PrismaUI interface (IVPrismaUI1). With Magelight UI the calls go
// through an adapter that implements that interface on top of Magelight's C API (MagelightUI_API.h).
// Rule ("auto", the default): Magelight UI when it is installed and new enough, otherwise PrismaUI.
// DeliciousCore.json "uiHost": "auto" | "prisma" | "magelight" overrides it.
#include "PrismaUI_API.h"

namespace DIS::UIHost
{
	// The interface every view uses; nullptr when neither host is installed. Safe to call repeatedly.
	PRISMA_UI_API::IVPrismaUI1* Acquire();

	// "PrismaUI", "Magelight UI" or "none" (after Acquire)
	const char* Name();
}
