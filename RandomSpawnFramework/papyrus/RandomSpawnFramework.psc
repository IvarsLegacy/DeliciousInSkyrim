Scriptname RandomSpawnFramework Hidden
{RandomSpawnFramework - global native functions of RandomSpawnFramework.dll.
 Actions are queued and executed on the game thread. True only means "accepted and queued".
 When a queued action has finished, the mod event "RSF_Done" is sent:
   strArg = "<Profile>|<Action>|<SubProfile>", numArg = references placed or removed.
 Use IsProfileBusy() or the mod event before relying on the result.}

; ---------------------------------------------------------------------------------------------- actions
; New generation for all subprofiles. Own previous spawns of the profile are removed first.
Bool Function SpawnProfile(String asProfile) Global Native
; Re-roll one subprofile inside the current generation (its old spawns are removed first).
Bool Function SpawnSubProfile(String asProfile, String asSubProfile) Global Native
; Remove all spawned references of the profile and forget its logical state.
Bool Function CleanupProfile(String asProfile) Global Native
; Remove references and records of a single subprofile.
Bool Function CleanupSubProfile(String asProfile, String asSubProfile) Global Native
; Persistent: remember which spawns are left (unconsumed), then remove the references.
; Temporary: same as CleanupProfile.
Bool Function SnapshotAndCleanup(String asProfile) Global Native
; Persistent: restore the remaining spawns while the generation is younger than RegenerateHours, otherwise
; roll a new generation. Temporary: always a new generation. Already active: re-associates, never doubles.
Bool Function RestoreOrGenerate(String asProfile) Global Native
; Drop the logical state. If the profile is active (spawned), a new generation is generated right away.
Bool Function ForceRegenerate(String asProfile) Global Native
; Report that a spawned reference was used up (tree felled, fish caught ...). False if it is not a framework spawn.
Bool Function MarkConsumed(ObjectReference akRef) Global Native
; Re-read RandomSpawnFramework.ini and all profile INIs (queued on the game thread).
Function ReloadConfig() Global Native
; Use this level instead of LevelGlobal / player level for the next generations (-1 = off). Not saved.
Function SetLevelOverride(String asProfile, Int aiLevel) Global Native

; ---------------------------------------------------------------------------------------------- queries
; Profile exists and has at least one usable subprofile.
Bool Function IsProfileLoaded(String asProfile) Global Native
; References of the profile are currently placed in the world.
Bool Function IsProfileActive(String asProfile) Global Native
; An action for this profile is queued or running.
Bool Function IsProfileBusy(String asProfile) Global Native
; Game hours since the current generation was rolled, -1.0 if there is none.
Float Function GetGenerationAgeHours(String asProfile) Global Native
; name of the lucky generation event of the current generation ("" = none), see [Event.*] in config.ini
String Function GetActiveEvent(String asProfile) Global Native
; Counter of rolled generations (0 = never generated).
Int Function GetGeneration(String asProfile) Global Native
; Spawns with a placed reference.
Int Function GetActiveCount(String asProfile) Global Native
; Spawns that are not consumed (placed, waiting for restore or lost).
Int Function GetRemainingCount(String asProfile) Global Native
; Spawns that are consumed in the current generation.
Int Function GetConsumedCount(String asProfile) Global Native
; Currently placed references (asSubProfile "" = all subprofiles).
ObjectReference[] Function GetSpawnedRefs(String asProfile, String asSubProfile = "") Global Native
Bool Function IsSpawnedRef(ObjectReference akRef) Global Native
String Function GetRefProfile(ObjectReference akRef) Global Native
String Function GetRefSubProfile(ObjectReference akRef) Global Native
ObjectReference Function GetRefMarker(ObjectReference akRef) Global Native
String[] Function GetProfileNames() Global Native
Int Function GetApiVersion() Global Native

; ---------------------------------------------------------------------------------------------- helpers
; Queue an action and wait (max afTimeout real seconds) until it has finished. Returns False on timeout or
; when the action was not accepted. Use only from scripts that may wait (e.g. during a fade to black).
Bool Function RestoreOrGenerateAndWait(String asProfile, Float afTimeout = 10.0) Global
	If !RestoreOrGenerate(asProfile)
		Return False
	EndIf
	Return WaitUntilIdle(asProfile, afTimeout)
EndFunction

Bool Function SpawnProfileAndWait(String asProfile, Float afTimeout = 10.0) Global
	If !SpawnProfile(asProfile)
		Return False
	EndIf
	Return WaitUntilIdle(asProfile, afTimeout)
EndFunction

Bool Function WaitUntilIdle(String asProfile, Float afTimeout = 10.0) Global
	Float waited = 0.0
	While IsProfileBusy(asProfile) && waited < afTimeout
		Utility.WaitMenuMode(0.1)
		waited += 0.1
	EndWhile
	Return !IsProfileBusy(asProfile)
EndFunction
