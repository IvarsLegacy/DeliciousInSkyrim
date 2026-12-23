Scriptname DIS_RestaurantActivator extends ObjectReference
{Delicious in Skyrim - optional script for the ledger / serving pass / menu board activators. Not needed when the
 placed reference has an EditorID that starts with EE_RestLedger, EE_RestServingPass or EE_RestMenuBoard
 (DeliciousCore opens the ledger on activation by itself). Do not use both on the same reference.
 Mode: "build" (ledger), "orders" (serving pass), "menu" (menu board), "furnish", "design", "staff".}

String Property Mode = "build" Auto

Event OnActivate(ObjectReference akActionRef)
	If akActionRef == Game.GetPlayer()
		DIS_Restaurant.OpenLedger(Mode)
	EndIf
EndEvent
