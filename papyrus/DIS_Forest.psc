Scriptname DIS_Forest Hidden
{Delicious in Skyrim - story phase C2a (DeliciousCore forestprog.cpp): corruption per forest zone, the witch's dark stones, spirit
 creatures, Thornvale's forest upgrades and the zone gates (order T1 T2 N1 T3 N2 T4 N3 N4). Zone keys: d1..d4 (day), n1..n4 (night).
 All functions are Global natives; Debug* are for tests.}

String Function Status() Global Native
Int Function GetCorruption(String asZone) Global Native          ; percent left (100 = untouched, 0 = cleansed)
Int Function GetStones(String asZone) Global Native              ; destroyed dark stones
Function DebugSetStones(String asZone, Int aiCount) Global Native
String Function BuyUpgrade(String asUpgrade) Global Native       ; "ok: ..." / "lack: ..." / "cap: ..." / "max: ..." / "locked: ..."
Int Function GetUpgradeLevel(String asUpgrade) Global Native
Function DebugSetUpgrade(String asUpgrade, Int aiLevel) Global Native
Int Function GetFeastStage() Global Native
Function DebugSetFeast(Int aiStage) Global Native
Function SetGuardianDone(String asZone, Bool abDone) Global Native   ; phase C2b hook (guardian quests)
Bool Function ZoneOpen(String asZone) Global Native
String Function ZoneInfo(String asZone) Global Native
Float Function GetGlobal(String asEditorId) Global Native
String Function ObstacleStrike(String asObstacle, Form akWeapon, Bool abPower) Global Native
Function StrikeDarkstone(ObjectReference akStone, Int aiStrikes) Global Native
Int Function SpiritsNear() Global Native
Function ReloadData() Global Native
; correction 10.12.2026: essence-only upgrades, open-ended levels, caps by milestones, shadow remnants
Int Function GetCap() Global Native                              ; current level cap of all forest upgrades (5, 10, 15, ...)
Int Function GetDarkstonesTotal() Global Native                  ; lifetime destroyed dark stones (zones + shadow remnants)
Function DebugSetRemnants(Int aiCount) Global Native
String Function UpgradeCost(String asUpgrade, Int aiLevel) Global Native   ; "L<n> cost {...} effect ..."
Bool Function IsRemnant(ObjectReference akStone) Global Native   ; dark stone in a cleansed zone that stays as a shadow remnant
; phase C2b (10.12.2026): guardian fights / Nightshade (bosses.cpp) and the corrupted monoliths after her defeat - mainly for tests
Bool Function BossStart(String asBossOrZone, Bool abForce) Global Native   ; "moths"/"n1", "mossback"/"d3", "wisp"/"n2", "briar"/"d4", "bog"/"n3", "nightshade"/"n4"
Function BossTeleport(String asBossOrZone) Global Native                   ; player to the arena approach (just outside the trigger range)
String Function BossStatus() Global Native
Function BossDamage(Float afFraction) Global Native                        ; damage the boss by a fraction of its health (moths: free that share)
Function BossMove(String asMove) Global Native                             ; run a special move of the current boss now
Function BossAbort() Global Native
Function BossDown() Global Native                                          ; test the "knocked down" flow
Actor Function BossActor() Global Native
Int Function BossStoneCount() Global Native
ObjectReference Function BossStone(Int aiIndex) Global Native
Bool Function GuardianAvailable(String asZone) Global Native
Function DebugSetWitch(Bool abDefeated) Global Native                      ; Nightshade defeated on/off
Function DebugWildIn(Float afHours) Global Native                          ; next corrupted monolith in n game hours
String Function WildInfo() Global Native
ObjectReference Function WildRef() Global Native
Bool Function DebugDefeatFairy(Actor akFairy) Global Native                ; 15.12. test: defeated by the player (dust heap)
