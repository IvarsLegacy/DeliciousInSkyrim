Scriptname DIS_TreeFelling extends ObjectReference
{Delicious in Skyrim - fellable tree (attach to the BASE activator, e.g. EE_treenormal, instead of EE_forestwoodspawn).
 Every axe hit of the player deals DIS.GetAxeHitDamage() (axe upgrade x woodcutting skill). When the damage reaches the
 tree HP of wood.json the wood is booked by DIS.FellTree (stars, yield, XP), the spawn is reported to the
 Random Spawn Framework and the tree disappears (optionally leaving a stump).}

String Property WoodId = "wood_normal" Auto
{wood id of wood.json: wood_normal, wood_elven, wood_red, wood_darkelf, wood_ancient, wood_moon}
Weapon Property WoodcutterAxe Auto
{Skyrim.esm Axe01 "Woodcutter's Axe"}
Keyword Property ForesterAxeKeyword Auto
{optional: EE_KW_ForesterAxe on the forester axes}
Bool Property AnyWarAxe = False Auto
{True = every war axe works (design question C5, default only woodcutting axes)}
Int Property Zone = 0 Auto
{0 = automatic (nearest zone marker), 1-4 = fixed}
Static Property StumpBase Auto
{optional: EE_TreeStump placed where the tree stood}
Sound Property HitSound Auto
Sound Property FellSound Auto
Explosion Property FellFX Auto
Bool Property ReportToSpawnFramework = True Auto

Float damageDone = 0.0
Bool felled = False
Float lastHit = 0.0
Float lastMessage = -100.0

Bool Function IsValidAxe(Form akSource)
	Weapon w = akSource as Weapon
	If !w
		Return False
	EndIf
	If WoodcutterAxe && w == WoodcutterAxe
		Return True
	EndIf
	If ForesterAxeKeyword && w.HasKeyword(ForesterAxeKeyword)
		Return True
	EndIf
	Return AnyWarAxe && w.IsWarAxe()
EndFunction

Function Message(String asText)
	Float now = Utility.GetCurrentRealTime()
	If now - lastMessage > 3.0
		lastMessage = now
		DIS.Notify(asText)
	EndIf
EndFunction

Event OnHit(ObjectReference akAggressor, Form akSource, Projectile akProjectile, Bool abPowerAttack, Bool abSneakAttack, Bool abBashAttack, Bool abHitBlocked)
	If felled || akAggressor != Game.GetPlayer() || abBashAttack
		Return
	EndIf
	If !IsValidAxe(akSource)
		Message("You need a woodcutting axe to fell this tree.")
		Return
	EndIf
	If !DIS.CanFellTree(WoodId)
		Message(DIS.GetFellBlockReason(WoodId))
		Return
	EndIf
	Float now = Utility.GetCurrentRealTime()
	If now - lastHit < 0.25
		Return ; one swing can report more than one hit
	EndIf
	lastHit = now
	damageDone += DIS.GetAxeHitDamage()
	If damageDone < DIS.GetTreeHP(WoodId)
		If HitSound
			HitSound.Play(Self)
		EndIf
		Return
	EndIf
	If !DIS.HasStorageRoom(WoodId, 1)
		Message("Your wood shed and satchel are full.")
		Return
	EndIf
	felled = True
	If FellSound
		FellSound.Play(Self)
	EndIf
	If FellFX
		PlaceAtMe(FellFX)
	EndIf
	Int zoneNow = Zone
	If zoneNow <= 0
		zoneNow = DIS.GetZone(Self)
	EndIf
	DIS.Notify(DIS.FellTree(WoodId, zoneNow, DIS.IsNightForest(Self)))
	If StumpBase
		PlaceAtMe(StumpBase)
	EndIf
	If ReportToSpawnFramework
		RandomSpawnFramework.MarkConsumed(Self)
	EndIf
	Disable(True)
EndEvent
