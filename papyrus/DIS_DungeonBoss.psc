Scriptname DIS_DungeonBoss extends Actor
{Delicious in Skyrim - food dungeon boss (EE_DngBoss_<id>): own boss music during the fight, clear on death.}

Bool bMusic = False

Event OnCombatStateChanged(Actor akTarget, Int aeCombatState)
	If aeCombatState == 1 && !bMusic && !IsDead()
		MusicType m = DIS_Dungeon.BossMusic()
		If m
			m.Add()
			bMusic = True
		EndIf
	ElseIf aeCombatState == 0
		StopMusic()
	EndIf
EndEvent

Event OnDeath(Actor akKiller)
	StopMusic()
	DIS_Dungeon.BossKilled(Self)
EndEvent

Event OnUnload()
	StopMusic()
EndEvent

Function StopMusic()
	If bMusic
		MusicType m = DIS_Dungeon.BossMusic()
		If m
			m.Remove()
		EndIf
		bMusic = False
	EndIf
EndFunction
