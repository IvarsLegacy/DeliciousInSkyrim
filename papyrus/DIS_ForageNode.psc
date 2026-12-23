Scriptname DIS_ForageNode extends ObjectReference
{Delicious in Skyrim - forage node (attach to the BASE activator EE_Forage_<node>). Activating harvests the node:
 DIS.HarvestForageNode rolls amount, stars (foraging skill, basket, zone, night) and XP; the spawn is reported to
 the Random Spawn Framework and the node disappears.}

String Property NodeId Auto
{node id of forest_spawn_tables.json, e.g. wild_garlic_patch, porcini_patch, wild_seed_pod}
Int Property Zone = 0 Auto
{0 = automatic (nearest zone marker), 1-4 = fixed}
Sound Property PickSound Auto
Bool Property ReportToSpawnFramework = True Auto

Bool used = False

Event OnActivate(ObjectReference akActionRef)
	If used || akActionRef != Game.GetPlayer()
		Return
	EndIf
	If !DIS.HasStorageRoom(NodeId, 1)
		DIS.Notify("Your pantry and satchel are full.")
		Return
	EndIf
	used = True
	If PickSound
		PickSound.Play(Self)
	EndIf
	Int zoneNow = Zone
	If zoneNow <= 0
		zoneNow = DIS.GetZone(Self)
	EndIf
	DIS.Notify(DIS.HarvestForageNode(NodeId, zoneNow, DIS.IsNightForest(Self)))
	If ReportToSpawnFramework
		RandomSpawnFramework.MarkConsumed(Self)
	EndIf
	Disable(True)
EndEvent
