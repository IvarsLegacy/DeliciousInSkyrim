Scriptname DIS_GardenPlot extends ObjectReference
{Delicious in Skyrim - garden plot (base activators EE_GardenBed / EE_OrchardPlot / EE_GreenhouseBed) and the plant,
 seeded-soil and problem visuals DeliciousCore places on a plot (EE_Plant_*, EE_GardenFx_*). Activating opens the garden
 menu on that plot (plant, water, weed, treat, fertilise, harvest). OnLoad lets the DLL put the right plant models up.}

Event OnLoad()
	DIS.GardenPlotLoaded(Self)
EndEvent

Event OnActivate(ObjectReference akActionRef)
	If akActionRef == Game.GetPlayer()
		DIS.GardenActivate(Self)
	EndIf
EndEvent
