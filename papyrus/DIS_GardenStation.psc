Scriptname DIS_GardenStation extends ObjectReference
{Delicious in Skyrim - garden station: seed table (Mode "seeds") and compost heap (Mode "compost"), or any activator
 that should open the garden overview (Mode "plots").}

String Property Mode = "plots" Auto

Event OnActivate(ObjectReference akActionRef)
	If akActionRef == Game.GetPlayer()
		DIS.OpenGardenMenu(Mode)
	EndIf
EndEvent
