Scriptname DIS_Station extends ObjectReference
{Delicious in Skyrim - cooking station (EE_Station_<id>). Activating opens the Prisma cooking menu filtered to the
 recipes of this station. Stations: hearth, board, mill, oven, churn, brew_kettle, smoker, cellar.}

String Property StationId = "hearth" Auto

Event OnActivate(ObjectReference akActionRef)
	If akActionRef == Game.GetPlayer()
		DIS.OpenCookingMenu(StationId)
	EndIf
EndEvent
