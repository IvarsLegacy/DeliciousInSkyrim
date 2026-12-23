Scriptname DIS_FishSpot extends ObjectReference
{Delicious in Skyrim - fishing by hand (attach to the BASE activator EE_fishspotforest instead of EE_fishingspot).
 Block 6 (11.12.2026, user decision DESIGN/21_Skillbaum.md 7): every spot holds exactly ONE fish species, chosen by the DLL when the
 spot appears (zone, day / night, rarity; legendary spots epic and better). The player wades to the spot and activates it: one fish
 of that species or nothing (chance from fishing skill, wading boots, fisher gloves). Afterwards the spot is gone - with the skill
 Second Chance an empty try leaves it for exactly one more try.}

String Property Water = "river" Auto
{"river", "pond" or "any" (river + pond species) - set per placed reference or per base form}
Bool Property Legendary = False Auto
{legendary spot (EE_fishspotforest_legendary): only epic and legendary species of the zone}
Int Property Zone = 0 Auto
{unused since block 6 (the DLL reads the zone of the spot)}
Float Property MaxDistance = 260.0 Auto
{the player has to stand this close (wading in the water)}
Sound Property CatchSound Auto
Sound Property SplashSound Auto
Bool Property ReportToSpawnFramework = True Auto

Bool used = False
Bool busy = False

Function UseUp()
	used = True
	DIS.FishSpotGone(Self)
	If ReportToSpawnFramework
		RandomSpawnFramework.MarkConsumed(Self)
	EndIf
	Disable(True)
EndFunction

Event OnLoad()
	DIS.FishSpotLoaded(Self)
	If !used
		DIS.FishSpotAppear(Self, Water, Legendary)
	EndIf
EndEvent

Event OnActivate(ObjectReference akActionRef)
	Actor player = Game.GetPlayer()
	If akActionRef != player || busy
		Return
	EndIf
	If used
		DIS.Notify("The fish here are gone.")
		Return
	EndIf
	If player.GetDistance(Self) > MaxDistance
		DIS.Notify("Wade closer to grab a fish.")
		Return
	EndIf
	busy = True
	String species = DIS.FishSpotAppear(Self, Water, Legendary)
	If species == ""
		DIS.Notify("Nothing moves in the water right now.")
		busy = False
		Return
	EndIf
	If !DIS.HasStorageRoom(species, 1)
		DIS.Notify("Your pantry and satchel are full.")
		busy = False
		Return
	EndIf
	Int r = DIS.FishSpotTry(Self, Water, Legendary)
	If r == 1
		If CatchSound
			CatchSound.Play(Self)
		EndIf
	ElseIf SplashSound
		SplashSound.Play(Self)
	EndIf
	If r != 2
		UseUp()
	EndIf
	busy = False
EndEvent
