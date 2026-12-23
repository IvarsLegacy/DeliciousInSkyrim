Scriptname DIS_GuestCtl Hidden
{Delicious in Skyrim - guest AI helper, called by DeliciousCore.dll (DispatchStaticCall). Uses the quest
 DIS_GuestQuest in deliciousinskyrim.esp (aliases 0-31 sit, 32-39 wait, 40-55 walk; staff walks: DIS_StaffWalkQuest 0-3; vanilla packages) and the DLL's own
 Link() for the package targets (15.12.2026: no PO3 Papyrus Extender, no second plugin).}

Quest Function GuestQuestNative() Global Native
Function Link(ObjectReference akRef, ObjectReference akTarget, Keyword akKeyword) Global Native

Quest Function GuestQuest() Global
	Quest q = GuestQuestNative()
	If q && !q.IsRunning()
		q.Start()
	EndIf
	Return q
EndFunction

Function ClearFrom(Quest q, Actor akGuest) Global
	If !q
		Return
	EndIf
	Int i = 0
	While i < 56
		ReferenceAlias a = q.GetAlias(i) as ReferenceAlias
		If a && a.GetReference() == akGuest
			a.Clear()
		EndIf
		i += 1
	EndWhile
EndFunction

; walk to the chair and sit (linked ref without keyword = chair, LinkCustom01 = exit for later)
Function Seat(Actor akGuest, ObjectReference akChair, ObjectReference akExit, Int aiSlot) Global
	If akGuest
		akGuest.SetDontMove(False)
	EndIf
	If !akGuest
		Return
	EndIf
	Quest q = GuestQuest()
	Link(akGuest, akChair, None)
	If akExit
		Link(akGuest, akExit, Game.GetForm(0x0005D5E6) as Keyword)
	EndIf
	If q
		ReferenceAlias a = q.GetAlias(aiSlot) as ReferenceAlias
		If a
			a.ForceRefTo(akGuest)
		EndIf
	EndIf
	akGuest.SetActorValue("Aggression", 0)
	akGuest.EvaluatePackage()
EndFunction

; leave alias (40-55): walk to the exit marker (linked ref LinkCustom01)
Function Leave(Actor akGuest, Int aiAlias) Global
	If !akGuest
		Return
	EndIf
	Quest q = GuestQuest()
	ClearFrom(q, akGuest)
	If q
		ReferenceAlias a = q.GetAlias(aiAlias) as ReferenceAlias
		If a
			a.ForceRefTo(akGuest)
		EndIf
	EndIf
	akGuest.EvaluatePackage()
EndFunction

; fallback when the sit package does not start: re-evaluate and let the chair seat the guest
Function SitNow(Actor akGuest, ObjectReference akChair) Global
	If !akGuest || !akChair
		Return
	EndIf
	Link(akGuest, akChair, None)
	akGuest.EvaluatePackage()
	If akGuest.GetSitState() == 0
		akChair.Activate(akGuest, true)
	EndIf
EndFunction

; eating idle while seated
Function Eat(Actor akGuest) Global
	If akGuest && akGuest.GetSitState() == 3
		akGuest.PlayIdle(Game.GetForm(0x00065D06) as Idle)
	EndIf
EndFunction

; 16.12.2026: Skyrim's soup scene at the table (spooning from a bowl on the table) - tried for our guests
Function EatSoup(Actor akGuest) Global
	If akGuest && akGuest.GetSitState() == 3
		akGuest.PlayIdle(Game.GetForm(0x00102EBF) as Idle)
	EndIf
EndFunction

Function Remove(Actor akGuest) Global
	If !akGuest
		Return
	EndIf
	ClearFrom(GuestQuest(), akGuest)
	akGuest.Disable()
	akGuest.Delete()
EndFunction

; 16.12.2026 (user: guests do not even try to walk): chairs are cut out of the navmesh with clearance, the sit package finds no
; path - the guest first walks visibly to a point beside the chair that lies on the navmesh, then sits down from there
Function Approach(Actor akGuest, ObjectReference akSpot, ObjectReference akChair) Global
	If !akGuest || !akSpot
		Return
	EndIf
	akGuest.PathToReference(akSpot, 0.6)
	If akChair && akGuest.GetSitState() == 0
		Link(akGuest, akChair, None)
		akGuest.EvaluatePackage()
		akChair.Activate(akGuest, true)
	EndIf
EndFunction

; 16.12.2026: the sit package is given only AFTER the walk - given at once it found no path to the cut-out chair and kept the
; guest standing at the door (the PathToReference did not get through)
Function ApproachSeat(Actor akGuest, ObjectReference akSpot, ObjectReference akChair, ObjectReference akExit, Int aiSlot) Global
	If !akGuest
		Return
	EndIf
	If akSpot && akGuest.GetSitState() == 0
		akGuest.PathToReference(akSpot, 0.6)
	EndIf
	; 16.12.2026 review: never leave without the sit alias - a guest who already sat down somewhere (default AI) would otherwise
	; keep no package that holds him; the DLL then checks which chair he really uses
	Seat(akGuest, akChair, akExit, aiSlot)
	If akChair && akGuest.GetSitState() == 0
		akChair.Activate(akGuest, true)
	EndIf
EndFunction

; 16.12.2026 (idea of the user and a modder friend: walk fixed ways instead of a free path search): from the door first to the
; front in front of the pass, then along the middle aisle to the table, only then to the chair
Function ApproachVia(Actor akGuest, ObjectReference akWay1, ObjectReference akWay2, ObjectReference akWay3, ObjectReference akWay4, ObjectReference akSpot, ObjectReference akChair, ObjectReference akExit, Int aiSlot) Global
	If akGuest
		akGuest.SetDontMove(False)
	EndIf
	If !akGuest
		Return
	EndIf
	; 16.12.2026: every leg is a free straight line (checked against the navmesh). A leg is skipped once the guest sits or
	; already stands at the chair (user: a guest who was already seated got up into the table and sat down on another chair -
	; the remaining legs of this walk had kept running)
	If akWay1 && WalkOn(akGuest, akChair)
		akGuest.PathToReference(akWay1, 0.6)
	EndIf
	If akWay2 && WalkOn(akGuest, akChair)
		akGuest.PathToReference(akWay2, 0.6)
	EndIf
	If akWay3 && WalkOn(akGuest, akChair)
		akGuest.PathToReference(akWay3, 0.6)
	EndIf
	If akWay4 && WalkOn(akGuest, akChair)
		akGuest.PathToReference(akWay4, 0.6)
	EndIf
	If akGuest.GetSitState() == 0
		If WalkOn(akGuest, akChair)
			ApproachSeat(akGuest, akSpot, akChair, akExit, aiSlot)
		Else
			ApproachSeat(akGuest, None, akChair, akExit, aiSlot)   ; already at the chair: only the sit package
		EndIf
	EndIf
EndFunction

Bool Function WalkOn(Actor akGuest, ObjectReference akChair) Global
	If akGuest.GetSitState() != 0
		Return False
	EndIf
	If akChair && akGuest.GetDistance(akChair) < 150.0
		Return False
	EndIf
	Return True
EndFunction

; 16.12.2026: route step - the guest's alias package walks to its linked ref; the DLL moves that link from way point to way point
Function WalkTo(Actor akGuest, ObjectReference akTarget) Global
	If !akGuest || !akTarget
		Return
	EndIf
	Link(akGuest, akTarget, None)
	akGuest.EvaluatePackage()
EndFunction

; 16.12.2026 marker network (user + modder friend). The walk package of the leave aliases is vanilla DefaultMoveToCustom01:
; it walks to the linked ref LinkCustom01. The DLL moves that link from network point to network point.
; ORDER MATTERS (review 16.12.): link first, then the alias, no loop over all 56 aliases (that took 1-2 s and overwrote the
; next point the DLL had set meanwhile - the guests did not start walking).
Function ClearAlias(Quest q, Actor akGuest, Int aiAlias) Global
	If q && aiAlias >= 0
		ReferenceAlias a = q.GetAlias(aiAlias) as ReferenceAlias
		If a && a.GetReference() == akGuest
			a.Clear()
		EndIf
	EndIf
EndFunction

ObjectReference Function NetPoint(Actor akGuest, Int aiIndex) Global Native
Function NetArrived(Actor akGuest) Global Native

; 16.12.2026: walk the network route point by point. Tests: PathToReference does nothing for freshly spawned guests, and a
; running move package keeps its first target. What works is a FRESH package start - so at every point: new target, walk
; alias off, package evaluated (default AI for 0.1 s), alias on again = the move package starts anew towards the new target.
; The next point is given 140 before the current one (the package would stop at 128) - no stop at the points.
Function Restart(Actor akGuest, Int aiAlias) Global
	Quest q = GuestQuest()
	If !q || aiAlias < 0
		akGuest.EvaluatePackage()
		Return
	EndIf
	ReferenceAlias a = q.GetAlias(aiAlias) as ReferenceAlias
	If !a
		Return
	EndIf
	If a.GetReference() == akGuest
		a.Clear()
		akGuest.EvaluatePackage()
		Utility.Wait(0.1)
	EndIf
	a.ForceRefTo(akGuest)
	akGuest.EvaluatePackage()
EndFunction

Function NetWalk(Actor akGuest, Int aiAlias) Global
	If !akGuest
		Return
	EndIf
	Keyword kw = Game.GetForm(0x0005D5E6) as Keyword
	Int i = 0
	ObjectReference t = NetPoint(akGuest, 0)
	While t
		Link(akGuest, t, kw)
		If i > 0
			Restart(akGuest, aiAlias)   ; not used any more: the DLL gives one target only (see restaurant.cpp)
		EndIf
		; the last point (beside the chair / the exit) is walked to exactly, the others are passed 140 before (no stop)
		Float reach = 140.0
		If !NetPoint(akGuest, i + 1)
			reach = 40.0
		EndIf
		Float waited = 0.0
		While waited < 25.0 && akGuest.GetDistance(t) > reach && akGuest.GetSitState() == 0 && NetPoint(akGuest, i) == t
			Utility.Wait(0.25)
			waited += 0.25
		EndWhile
		i += 1
		t = NetPoint(akGuest, i)
	EndWhile
	NetArrived(akGuest)
EndFunction

Function NetStart(Actor akGuest, ObjectReference akTarget, Int aiAlias) Global
	If akGuest
		akGuest.SetDontMove(False)
	EndIf
	If !akGuest || !akTarget
		Return
	EndIf
	; 16.12.2026 late: one travel target (vanilla defaultTravelToLinkCustom01, radius 0) - the entry side of his chair
	Link(akGuest, akTarget, Game.GetForm(0x0005D5E6) as Keyword)
	Quest q = GuestQuest()
	If q
		ReferenceAlias a = q.GetAlias(aiAlias) as ReferenceAlias
		If a
			a.ForceRefTo(akGuest)
		EndIf
	EndIf
	akGuest.SetActorValue("Aggression", 0)
	akGuest.EvaluatePackage()
EndFunction

; 16.12.2026 (test: every guest walked to the first network corner and stood there): a running move package keeps the target it
; started with - a new linked ref only counts after the package restarts. The walk alias is cleared and set again for that.
Function NetNext(Actor akGuest, ObjectReference akTarget, Int aiAlias) Global
	If !akGuest || !akTarget
		Return
	EndIf
	Link(akGuest, akTarget, Game.GetForm(0x0005D5E6) as Keyword)
	Quest q = GuestQuest()
	ReferenceAlias a = None
	If q && aiAlias >= 0
		a = q.GetAlias(aiAlias) as ReferenceAlias
	EndIf
	If a && a.GetReference() == akGuest
		a.Clear()
		a.ForceRefTo(akGuest)
	EndIf
	akGuest.EvaluatePackage()
EndFunction

; end of the walk at the chair: links (chair / exit) first, then sit alias on, walk alias off, then sit down
Function NetSit(Actor akGuest, ObjectReference akChair, ObjectReference akExit, Int aiSlot, Int aiWalkAlias, ObjectReference akSpot) Global
	If akGuest
		akGuest.SetDontMove(False)
	EndIf
	If !akGuest
		Return
	EndIf
	; the walk package stops within 128 of its target - the last bit to the chair side is walked exactly
	If akSpot && akGuest.GetSitState() == 0 && akGuest.GetDistance(akSpot) > 40.0
		akGuest.PathToReference(akSpot, 0.6)
	EndIf
	Quest q = GuestQuest()
	Link(akGuest, akChair, None)
	If akExit
		Link(akGuest, akExit, Game.GetForm(0x0005D5E6) as Keyword)
	EndIf
	If q
		ReferenceAlias a = q.GetAlias(aiSlot) as ReferenceAlias
		If a
			a.ForceRefTo(akGuest)
		EndIf
	EndIf
	ClearAlias(q, akGuest, aiWalkAlias)
	akGuest.EvaluatePackage()
	If akChair && akGuest.GetSitState() == 0
		akChair.Activate(akGuest, true)
	EndIf
EndFunction

; a guest who sits (on the chair the DLL now counts as his): sit package onto THAT chair, walk alias off - no re-evaluation,
; he is sitting already
Function Settle(Actor akGuest, ObjectReference akChair, Int aiSlot, Int aiWalkAlias) Global
	If !akGuest || !akChair
		Return
	EndIf
	Quest q = GuestQuest()
	Link(akGuest, akChair, None)
	If q
		ReferenceAlias a = q.GetAlias(aiSlot) as ReferenceAlias
		If a && a.GetReference() != akGuest
			a.ForceRefTo(akGuest)
		EndIf
	EndIf
	ClearAlias(q, akGuest, aiWalkAlias)
EndFunction

; getting up and leaving: first point of the way out (or the exit) as target, walk alias on, sit alias off - and only THEN
; out of the chair to the free side spot (review: the move used to come first, the sit package then sat him down again and he
; stood up into the table)
Function LeaveNet(Actor akGuest, Int aiAlias, Int aiSitSlot, ObjectReference akSpot, ObjectReference akFirst) Global
	If !akGuest
		Return
	EndIf
	Quest q = GuestQuest()
	If akFirst
		Link(akGuest, akFirst, Game.GetForm(0x0005D5E6) as Keyword)   ; one travel target: the exit
	EndIf
	If q
		ReferenceAlias a = q.GetAlias(aiAlias) as ReferenceAlias
		If a
			a.ForceRefTo(akGuest)
		EndIf
	EndIf
	ClearAlias(q, akGuest, aiSitSlot)
	If akSpot && akGuest.GetSitState() != 0
		akGuest.MoveTo(akSpot)
	EndIf
	akGuest.EvaluatePackage()
EndFunction

; 16.12.2026 (user: a seated guest got up after ordering and walked to another table): when a guest sits down on another chair
; than assigned, the sit package must point at THAT chair - otherwise the next package evaluation sends him back to the old one
Function Relink(Actor akGuest, ObjectReference akChair) Global
	If akGuest && akChair
		Link(akGuest, akChair, None)
	EndIf
EndFunction

; 16.12.2026 late: a guest waiting at the door for his turn to walk stands still (no default AI sitting him on the nearest chair)
Function Hold(Actor akGuest) Global
	If akGuest
		akGuest.SetDontMove(True)
	EndIf
EndFunction

; 16.12.2026 late (user: servers bumped into each other and walked in circles): staff walk with the guests' travel package -
; aliases 0-3 of the own quest DIS_StaffWalkQuest (vanilla defaultTravelToLinkCustom01). 17.12.: an own quest - four more aliases
; in the running DIS_GuestQuest went with crashes / hangs right after loading. A new target: alias cleared, linked ref set,
; filled again (a running travel package keeps the target it started with).
Quest Function StaffQuest() Global
	Quest q = Game.GetFormFromFile(0x00067D71, "deliciousinskyrim.esp") as Quest
	If q && !q.IsRunning()
		q.Start()
	EndIf
	Return q
EndFunction

Function ServerGo(Actor akServer, ObjectReference akTarget, Int aiAlias) Global
	If !akServer || !akTarget
		Return
	EndIf
	Quest q = StaffQuest()
	ReferenceAlias a = None
	If q
		a = q.GetAlias(aiAlias) as ReferenceAlias
	EndIf
	If a
		a.Clear()
	EndIf
	Link(akServer, akTarget, Game.GetForm(0x0005D5E6) as Keyword)
	If a
		a.ForceRefTo(akServer)
	EndIf
	akServer.EvaluatePackage()
EndFunction

; dismissed: out of the travel alias, back to her own AI
Function ServerFree(Actor akServer, Int aiAlias) Global
	If !akServer
		Return
	EndIf
	Quest q = StaffQuest()
	If q
		ReferenceAlias a = q.GetAlias(aiAlias) as ReferenceAlias
		If a && a.GetReference() == akServer
			a.Clear()
		EndIf
	EndIf
	akServer.EvaluatePackage()
EndFunction

; 18.12.2026: an applicant who sat at a table like a guest is hired (or the restaurant opens) - out of every guest alias,
; no sit link any more, his own AI again
Function Unseat(Actor akGuest) Global
	If !akGuest
		Return
	EndIf
	ClearFrom(GuestQuest(), akGuest)
	Link(akGuest, None, None)
	akGuest.EvaluatePackage()
EndFunction
