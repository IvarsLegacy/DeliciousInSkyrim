Scriptname DIS_Restaurant Hidden
{Delicious in Skyrim - restaurant natives of DeliciousCore.dll (all Global). Guests, ledger menu, builds, design.
 The restaurant layout is found by EditorID conventions (RESTAURANT-CK-ANLEITUNG.md); no properties needed.}

; opens the Prisma Restaurant Ledger: "orders", "menu", "furnish", "design", "build", "staff" ("" = orders)
Bool Function OpenLedger(String asTab) Global Native
Bool Function IsLedgerOpen() Global Native
; for activator scripts: opens the ledger with the tab that fits the activated ref (asMode "" = by EditorID)
Bool Function ActivateRef(ObjectReference akRef, String asMode = "") Global Native

; debug / test: spawn guests now (player must be inside the restaurant; ignores opening hours and demand)
Function ForceGuests(Int aiCount = 1) Global Native
Function ForceGroup(Int aiCount = 3) Global Native
; debug / test: every waiting guest is served at once from the warming pass
Function ServeAll() Global Native
; finishes all carpenter builds now (also while the player is inside)
Function FinishBuilds() Global Native
; buys an upgrade of upgrades.json (expansion, kitchen, staff, design unlock ...); returns a message
String Function BuyUpgrade(String asUpgradeId) Global Native
; design slot ("wood", "walls", ...) -> variant ("normal", "red", "darkelf", "elven", ...); must be unlocked
String Function SetDesign(String asSlot, String asVariant) Global Native
Function SetOpen(Bool abOpen) Global Native
Bool Function IsOpenNow() Global Native
String Function GetStatus() Global Native
; re-applies all enable parents (stages, slots, items, design)
Function Resync() Global Native
; debug: per guest phase, current package (defaultSitLinkedRefNoConv = 000ECEEB), linked ref, chair, distance, sit state (also in the log)
String Function DebugGuests() Global Native
; pays eating guests, removes all guests
Function DismissGuests() Global Native
