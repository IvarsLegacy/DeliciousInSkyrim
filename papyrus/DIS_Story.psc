Scriptname DIS_Story Hidden
{Delicious in Skyrim - story natives of DeliciousCore.dll (phase C1, all Global): Lumi, the interactive tutorial, Thornvale.
 Line IDs = DESIGN/16_*.csv (Papyrus folds the case of strings - the DLL compares case-insensitively).}

; starts the tutorial at its first step (the later Skyrim intro "A Light Beneath the Mountain" calls this; for now the first
; visit of the garden starts it automatically)
Function StartTutorial() Global Native
; 11.12.2026: finish the tutorial at once (all lessons done, their items given once, Thornvale in the garden, spirit gate open)
Function SkipTutorial() Global Native
; forgets all finished steps and starts again from the first step (also switches the tutorial on)
Function RestartTutorial() Global Native
; tutorial on/off (also in Lumi's Lantern); off: Lumi says goodbye to the lessons, no more cards
Function SetTutorialEnabled(Bool abOn) Global Native
Bool Function IsTutorialEnabled() Global Native
; one-line status: tutorial cursor/running step, quest stages, Thornvale, Lumi mode, current line
String Function Status() Global Native

; plays/shows one line (subtitle; audio if a file exists for the ID)
Function Say(String asLineId) Global Native
; sends a story event, e.g. SendEvent("EV_PLANT", "") or SendEvent("EV_NODE_BROKEN", "{\"ref\":\"EE_TutNode_Stump\"}")
Function SendEvent(String asEvent, String asDetailJson = "") Global Native
; answers the open talk window (choice id, e.g. "yes", "later", "advice", "upgrades", "bye") / closes it
Function Choose(String asChoiceId) Global Native
Function CloseTalk() Global Native
; opens the talk window of "lumi" or "thornvale" (as if activated)
Function TalkTo(String asWho) Global Native
; Lumi: fly to an EditorID reference, or "roam", "follow", "home"
Function LumiFlyTo(String asTarget) Global Native

; DLL quests (no QUST records yet): DIS_MQ01, DIS_MQ02 ... stage -1 = not started
Function SetQuestStage(String asQuest, Int aiStage) Global Native
Int Function GetQuestStage(String asQuest) Global Native
; Thornvale lives at the forest cave in the garden (true) or in the forest (false)
Function ThornvaleToGarden(Bool abInGarden) Global Native

; test helpers
Function PlayFile(String asDataRelativePath) Global Native
Function SkipStep() Global Native
Function DebugUndoSteps(String asPrefix) Global Native
Function ReloadData() Global Native

; 10.12.2026: night forest rules - "" when the path to akDestination is open, else the message (night forest closed by day)
String Function NightPathBlock(ObjectReference akDestination) Global Native
; Lumi friendship points (levels in story.json lumi.friendship) and the forest companion toggle (her talk window)
Int Function GetFriendship() Global Native
Function DebugSetFriendship(Int aiPoints) Global Native
Function SetLumiCompanion(Bool abOn) Global Native
