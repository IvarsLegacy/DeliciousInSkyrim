Scriptname DIS_DungeonFx Hidden
{Delicious in Skyrim - food dungeon effects called by DeliciousCore: leave with a short fade (lesser power or forced escape),
section gates (fade out the barrier, unlock + open a real door), lock state of the garden entrance.}

Function Leave(Bool abEscape) Global
	Game.FadeOutGame(True, True, 0.1, 0.5)
	Utility.Wait(0.6)
	DIS_Dungeon.DoLeave(abEscape)
	Utility.Wait(1.2)
	Game.FadeOutGame(False, True, 0.1, 0.8)
EndFunction

; akGate = invisible collision box with the visible gate pieces as enable-state children (portcullis / roots / web curtain)
; akDoor = optional vanilla door of the dungeon that belongs to this gate (closed + "requires key" while the gate is shut)
Function SetGate(ObjectReference akGate, ObjectReference akDoor, Bool abOpen) Global
	If abOpen
		If akGate
			akGate.Disable(True)
		EndIf
		If akDoor
			akDoor.Lock(False)
			akDoor.SetOpen(True)
		EndIf
	Else
		If akGate
			akGate.Enable(False)
		EndIf
		If akDoor
			akDoor.SetOpen(False)
			akDoor.SetLockLevel(255)
			akDoor.Lock(True)
		EndIf
	EndIf
EndFunction

; garden entrance (load door): locked ("requires key") while no food dungeon is unlocked
Function SetEntranceLocked(ObjectReference akDoor, Bool abLocked) Global
	If !akDoor
		Return
	EndIf
	If abLocked
		akDoor.SetLockLevel(255)
		akDoor.Lock(True)
	Else
		akDoor.Lock(False)
	EndIf
EndFunction
