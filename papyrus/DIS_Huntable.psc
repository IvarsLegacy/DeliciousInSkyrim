Scriptname DIS_Huntable extends Actor
{Delicious in Skyrim - huntable forest animal (attach to the actor base EE_Animal_<id>, no vanilla death item).
 A sneak attack or a kill with the first hit counts as a clean kill (+0.3 star mean). After death the corpse is
 activated to butcher it: DIS.ButcherAnimal books the meat per star (hunting skill, knife, zone, night) and gives pelts
 as normal items; the corpse disappears.}

String Property AnimalId Auto
{animal id of animals.json: hare, fox, pheasant, deer, boar, elk, mudcrab, wolf, black_bear, sabre_cat, luminous_hare, moonlit_deer, shadow_wolf}
Int Property Zone = 0 Auto
{0 = automatic (nearest zone marker), 1-4 = fixed}
Bool Property ReportToSpawnFramework = True Auto

Int playerHits = 0
Bool sneakHit = False
Bool cleanKill = False
Bool butchered = False

Event OnHit(ObjectReference akAggressor, Form akSource, Projectile akProjectile, Bool abPowerAttack, Bool abSneakAttack, Bool abBashAttack, Bool abHitBlocked)
	If akAggressor == Game.GetPlayer() && !IsDead()
		playerHits += 1
		If abSneakAttack
			sneakHit = True
		EndIf
	EndIf
EndEvent

Event OnDeath(Actor akKiller)
	cleanKill = akKiller == Game.GetPlayer() && (sneakHit || playerHits <= 1)
	BlockActivation(True) ; activation butchers instead of opening the loot
EndEvent

Event OnActivate(ObjectReference akActionRef)
	If butchered || !IsDead() || akActionRef != Game.GetPlayer()
		Return
	EndIf
	If !DIS.HasStorageRoom(AnimalId, 1)
		DIS.Notify("Your pantry and satchel are full.")
		Return
	EndIf
	butchered = True
	Int zoneNow = Zone
	If zoneNow <= 0
		zoneNow = DIS.GetZone(Self)
	EndIf
	DIS.Notify(DIS.ButcherAnimal(AnimalId, zoneNow, DIS.IsNightForest(Self), cleanKill))
	If ReportToSpawnFramework
		RandomSpawnFramework.MarkConsumed(Self)
	EndIf
	Disable(True)
EndEvent
