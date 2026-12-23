Scriptname DIS_GardenWater extends ObjectReference
{Delicious in Skyrim - water source in the garden (well, rain barrel, pond): fills the watering can and (well, rain barrel) the water bucket.}

Sound Property FillSound Auto

Event OnActivate(ObjectReference akActionRef)
	If akActionRef == Game.GetPlayer()
		String msg = DIS.GardenWaterSource(Self)
		If FillSound && DIS.GetGardenWater() > 0.0 ; in winter the water is frozen
			FillSound.Play(Self)
		EndIf
		DIS.Notify(msg)
	EndIf
EndEvent
