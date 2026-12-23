Scriptname DIS_Dungeon Hidden
{Delicious in Skyrim - food dungeon natives (DeliciousCore dungeon.cpp). Console: cgf "DIS_Dungeon.GetStatus"}

Function BossKilled(Actor akBoss) Global Native
MusicType Function BossMusic() Global Native
Function DoLeave(Bool abEscape) Global Native
Bool Function EnterDungeon(String asId) Global Native
String Function GetNextDungeon() Global Native
Function Reroll() Global Native
Int Function GetClears(String asId) Global Native
String Function GetStatus() Global Native
String Function GetSpawnedList() Global Native
; dungeon block 11.12.2026 (test helpers): what = "keyquest" | "key" | "crystals" (n) | "pedestals" | "place" (n = 1..4) | "rescue"
Function DebugSet(String asWhat, Int aiN) Global Native
String Function GetQuestStatus() Global Native
String Function GetRouteStatus() Global Native
Int Function RunLootCount() Global Native
Message Function LeaveConfirmMessage() Global Native
