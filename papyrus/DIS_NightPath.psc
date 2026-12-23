Scriptname DIS_NightPath extends ObjectReference
{Delicious in Skyrim - lantern path between the garden and the night forest (placed by gen_garden.py), also the return
 statues in both forests (Destination = EE_GardenReturnArrive). Activating it moves the player to Destination. With RequireUnlock
 set (garden side) it only works once the forest upgrade Night Lanterns is built (DeliciousCore unlock "night_forest").
 10.12.2026: the way INTO the night forest is open only at night (DIS_Story.NightPathBlock, hours in story.json nightForest).}

ObjectReference Property Destination Auto
String Property RequireUnlock = "" Auto
{"night_forest" on the garden side, empty on the way back}

Event OnActivate(ObjectReference akActionRef)
	Actor player = Game.GetPlayer()
	If akActionRef != player || !Destination
		Return
	EndIf
	If RequireUnlock != "" && !DIS.HasUnlock(RequireUnlock)
		DIS.Notify("The path into the night forest is pitch dark. Build the Night Lanterns (forest upgrade) first.")
		Return
	EndIf
	String blocked = DIS_Story.NightPathBlock(Destination)
	If blocked != ""
		DIS.Notify(blocked)
		Return
	EndIf
	player.MoveTo(Destination)
EndEvent
