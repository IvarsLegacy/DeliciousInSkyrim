Scriptname DIS_Mq00 Hidden
{Delicious in Skyrim - start quest "Did You See the Fairy?" (23.12.2026). The DLL (story.cpp, Mq*) decides the stages; this
script only does what needs Papyrus: journal stage + objectives of the quest DIS_MQ00 and the lock of the inn door
EE_HouseExtDoor. Called by the DLL with DispatchStaticCall; the natives return the plugin's own forms.
Stages: 5 started (objective 10 find the fairy), 10 met (20 talk to Lumi), 20 lead (30 follow Lumi), 30 door open
(40 enter the inn), 100 entered (quest completed). Every call is idempotent and never lowers a stage.}

Quest Function QuestNative() Global Native
ObjectReference Function DoorNative() Global Native

Function Advance(Int stage) Global
	Quest q = QuestNative()
	If !q
		Return
	EndIf
	If q.IsCompleted()
		Return
	EndIf
	If !q.IsRunning()
		q.Start()
	EndIf
	If q.GetStage() >= stage && stage > 5
		Return
	EndIf
	q.SetStage(stage)
	If stage >= 5 && stage < 10
		q.SetObjectiveDisplayed(10, True)
	ElseIf stage >= 10 && stage < 20
		q.SetObjectiveCompleted(10, True)
		q.SetObjectiveDisplayed(20, True)
	ElseIf stage >= 20 && stage < 30
		q.SetObjectiveCompleted(10, True)
		q.SetObjectiveCompleted(20, True)
		q.SetObjectiveDisplayed(30, True)
	ElseIf stage >= 30 && stage < 100
		q.SetObjectiveCompleted(10, True)
		q.SetObjectiveCompleted(20, True)
		q.SetObjectiveCompleted(30, True)
		q.SetObjectiveDisplayed(40, True)
	ElseIf stage >= 100
		q.SetObjectiveCompleted(10, True)
		q.SetObjectiveCompleted(20, True)
		q.SetObjectiveCompleted(30, True)
		q.SetObjectiveCompleted(40, True)
	EndIf
EndFunction

; old saves (tutorial already running) and "skip": the quest is not shown at all, only the door is opened
Function Door(Bool locked) Global
	ObjectReference d = DoorNative()
	If !d
		Return
	EndIf
	If locked
		If !d.IsLocked() || d.GetLockLevel() != 255
			d.SetLockLevel(255)
			d.Lock(True)
		EndIf
	ElseIf d.IsLocked()
		d.Lock(False)
	EndIf
EndFunction
