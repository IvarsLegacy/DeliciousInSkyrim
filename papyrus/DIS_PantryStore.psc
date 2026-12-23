Scriptname DIS_PantryStore extends ObjectReference
{Delicious in Skyrim - pantry chest / store activator. Activating moves the satchel into the stores where there is room.
 Closed economy (user rule 09.12.2026): vanilla foods are NOT taken over - only Delicious' own ingredients count.
 Own forest goods carried as real items (berries, mushrooms, meat, hides, fish, soils, seed pouches) are booked in too.}

Event OnActivate(ObjectReference akActionRef)
	If akActionRef != Game.GetPlayer()
		Return
	EndIf
	DIS.StoreForestItems(akActionRef)
	Int moved = DIS.MoveSatchelToStores()
	If moved > 0
		DIS.Notify(moved + " item(s) moved from your satchel into the stores.")
	EndIf
EndEvent
