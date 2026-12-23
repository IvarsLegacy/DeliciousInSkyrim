Scriptname RSF_ConsumeOnActivate extends ObjectReference
{Example: attach to the BASE form of a spawnable activator (e.g. a fellable tree or fishing spot).
 When the player uses it, the spawn is reported as consumed and (optionally) disabled.}

Bool Property DisableOnUse = True Auto
{Disable the reference after use. The framework removes it on the next cleanup anyway.}

Event OnActivate(ObjectReference akActionRef)
	If akActionRef == Game.GetPlayer()
		RandomSpawnFramework.MarkConsumed(Self)
		If DisableOnUse
			Disable(True)
		EndIf
	EndIf
EndEvent
