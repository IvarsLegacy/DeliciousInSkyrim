Scriptname RSF_AreaTrigger extends ObjectReference
{Example trigger box: restore/generate a profile when the player enters, snapshot + cleanup when leaving.
 Alternative to the INI [AutoTrigger] section (use only one of both for the same profile).}

String Property ProfileName Auto
{Name of the profile folder, e.g. DeliciousForest}
Bool Property CleanupOnLeave = True Auto

Event OnTriggerEnter(ObjectReference akActionRef)
	If akActionRef == Game.GetPlayer()
		RandomSpawnFramework.RestoreOrGenerate(ProfileName)
	EndIf
EndEvent

Event OnTriggerLeave(ObjectReference akActionRef)
	If akActionRef == Game.GetPlayer() && CleanupOnLeave
		RandomSpawnFramework.SnapshotAndCleanup(ProfileName)
	EndIf
EndEvent
