Scriptname DIS_Obstacle extends ObjectReference
{Delicious in Skyrim - forest obstacle (Fallen Giant, Great Boulder, Thorn Wall). Attach to the placed obstacle.
 Hits with the right Delicious tool remove HP (phase C2a: DIS_Forest.ObstacleStrike - tool kind/tier and zone gate checked by the
 DLL); when the HP of upgrades.json are gone the obstacle
 counts as cleared for good (co-save), yields are booked and the reference (and its twin in the other forest world)
 is disabled. Without the tool or forest level an activation tells the player what is missing.}

String Property ObstacleId = "obstacle_trunk" Auto
{obstacle_trunk, obstacle_boulder, obstacle_thorns}
Weapon Property WoodcutterAxe Auto
{Fallen Giant: Skyrim.esm Axe01 (forester axes via the keyword)}
Weapon Property RequiredTool Auto
{Boulder: EE_QuarryHammer, Thorn Wall: EE_BrushHook (empty for the trunk)}
Keyword Property ToolKeyword Auto
{weapon type that works (gen_forest: trunk WeapTypeWarAxe, boulder WeapTypeWarhammer, thorns WeapTypeSword)}
Keyword Property ToolKeyword2 Auto
{second weapon type (trunk WeapTypeBattleaxe, boulder WeapTypeMace, thorns WeapTypeWarAxe)}
ObjectReference Property Twin Auto
{the same obstacle in the other worldspace (day / night forest)}
Sound Property HitSound Auto

Float lastHit = 0.0
Float lastMessage = -100.0

Function Message(String asText)
	Float now = Utility.GetCurrentRealTime()
	If asText != "" && now - lastMessage > 2.5
		lastMessage = now
		DIS.Notify(asText)
	EndIf
EndFunction

Function Vanish()
	Disable(True)
	If Twin
		Twin.Disable()
	EndIf
EndFunction

Bool Function IsTool(Form akSource)
	Weapon w = akSource as Weapon
	If !w
		Return False
	EndIf
	If ToolKeyword && w.HasKeyword(ToolKeyword)
		Return True
	EndIf
	If ToolKeyword2 && w.HasKeyword(ToolKeyword2)
		Return True
	EndIf
	If RequiredTool && w == RequiredTool
		Return True
	EndIf
	Return WoodcutterAxe && w == WoodcutterAxe
EndFunction

Event OnLoad()
	If DIS.IsObstacleCleared(ObstacleId)
		Vanish()
	EndIf
EndEvent

Event OnActivate(ObjectReference akActionRef)
	If akActionRef != Game.GetPlayer()
		Return
	EndIf
	String reason = DIS.GetObstacleBlockReason(ObstacleId)
	If reason != ""
		DIS.Notify(reason)
	Else
		Int pct = (DIS.GetObstacleProgress(ObstacleId) * 100.0) as Int
		DIS.Notify(pct + "% cleared. Keep working with your tool.")
	EndIf
EndEvent

Event OnHit(ObjectReference akAggressor, Form akSource, Projectile akProjectile, Bool abPowerAttack, Bool abSneakAttack, Bool abBashAttack, Bool abHitBlocked)
	If akAggressor != Game.GetPlayer() || abBashAttack
		Return
	EndIf
	Float now = Utility.GetCurrentRealTime()
	If now - lastHit < 0.25
		Return
	EndIf
	lastHit = now
	; phase C2a: the DLL checks the Delicious tool (kind + tier) and the zone gate (forest level, rank, previous zone cleansed);
	; damage doubles per tool tier above the minimum. The old axe upgrades / quarry hammer / brush hook are gone.
	String msg = DIS_Forest.ObstacleStrike(ObstacleId, akSource, abPowerAttack)
	If DIS.IsObstacleCleared(ObstacleId)
		DIS.Notify(msg)
		Vanish()
		Return
	EndIf
	Message(msg)
	If msg == "" && HitSound
		HitSound.Play(Self)
	EndIf
EndEvent
