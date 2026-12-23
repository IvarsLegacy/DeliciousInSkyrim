Scriptname DIS_DungeonLeaveEffect extends ActiveMagicEffect
{Delicious in Skyrim - lesser power "Leave Food Dungeon" (EE_DngLeavePower). 11.12.2026: with loot in the run pool the player is
asked first (EE_DngLeaveConfirm: 0 = leave and lose the run loot, 1 = stay) - only a return stone secures the loot.}

Event OnEffectStart(Actor akTarget, Actor akCaster)
	If DIS_Dungeon.RunLootCount() > 0
		Message m = DIS_Dungeon.LeaveConfirmMessage()
		If m && m.Show() != 0
			Return
		EndIf
	EndIf
	DIS_DungeonFx.Leave(False)
EndEvent
