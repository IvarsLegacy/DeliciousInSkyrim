Scriptname DIS_RecipeScroll extends ObjectReference
{Delicious in Skyrim - legendary recipe scroll (BOOK EE_RecipeScroll_<recipe>). Reading it unlocks the recipe.}

String Property RecipeId Auto
{recipe id of dishes.json, e.g. dragon_pepper_steak}

Event OnRead()
	If !DIS.IsRecipeUnlocked(RecipeId)
		DIS.UnlockRecipe(RecipeId)
	EndIf
EndEvent
