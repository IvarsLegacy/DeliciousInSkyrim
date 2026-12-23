Scriptname DIS Hidden
{Delicious in Skyrim - native functions of DeliciousCore.dll (all Global).
 Item ids, recipe ids, upgrade ids and skill names are the ids of Data/SKSE/Plugins/Delicious/data/*.json.
 Skills: "cooking", "garden", "forest", "fishing", "hunting", "foraging", "woodcutting".
 Star arguments are 1-5; 0 means "all stars" in the Get functions.
 Functions returning a String give an English text for a notification ("" = nothing to say).}

; ------------------------------------------------------------------------------------------- info
Int Function GetApiVersion() Global Native
Bool Function IsDataLoaded() Global Native
String Function GetStatusText() Global Native
; message toast (own Prisma toast, vanilla notification without Prisma UI); respects the "notifications" switch of DeliciousCore.json
Function Notify(String asText) Global Native
; system/debug message: only shown with "System messages" on (SKSE Menu Framework > Delicious > Interface)
Function NotifySystem(String asText) Global Native
; interface settings (normally SKSE Menu Framework > Delicious > Interface; saved to Delicious/DeliciousUI.json)
Function UISetPreview(Bool abOn) Global Native
Function UISetSystemMessages(Bool abOn) Global Native
; shared widget spot (corruption bar / garden HUD / carry panel): top-left corner in % of the screen + scale
Function UISetSlot(Float afX, Float afY, Float afScale) Global Native
; "Position widgets individually" and the own place of one widget ("cor", "garden", "carry"; same units)
Function UISetIndividual(Bool abOn) Global Native
Function UISetWidget(String asWidget, Float afX, Float afY, Float afScale) Global Native
Function UISetToast(Float afX, Float afY, Float afScale) Global Native
Function UITestToasts() Global Native
Bool Function ReloadData() Global Native

; ------------------------------------------------------------------------------------------- stock (per item and star)
Int Function GetStock(String asItem, Int aiStar = 0) Global Native
Int Function GetDishStock(String asDish, Int aiStar = 0) Global Native
; negative counts remove (clamped); AddStock respects store capacity (overflow goes to the satchel)
Function AddStock(String asItem, Int aiStar, Int aiCount) Global Native
Bool Function RemoveStock(String asItem, Int aiStar, Int aiCount) Global Native
Function AddDishStock(String asDish, Int aiStar, Int aiCount) Global Native
Bool Function RemoveDishStock(String asDish, Int aiStar, Int aiCount) Global Native
; True when the store of the item (or the satchel) has room. Also accepts forage node, fish and animal ids.
Bool Function HasStorageRoom(String asId, Int aiCount = 1) Global Native
Int Function MoveSatchelToStores() Global Native
Int Function GetSatchelCount() Global Native
String Function GetItemName(String asId) Global Native
; DISABLED (closed economy): vanilla items are never stored - always reports that vanilla food cannot be used
Bool Function StoreVanillaItems(ObjectReference akSource) Global Native
; own forest goods of deliciousinskyrim.esp (berries, mushrooms, meat, hides, fish, soils, seed pouches) -> Delicious stock
; (stars by pickup zone/night and skill); vanilla items stay in the inventory. Works on the game thread, notifies itself.
Bool Function StoreForestItems(ObjectReference akSource) Global Native
; debug (farm test): buy an animal without gold ("chicken", "goat", "cow", ... - the stable must be built), simulate n farm days
String Function DebugBuyAnimal(String asType) Global Native
String Function DebugFarmDays(Int aiDays) Global Native
String Function DebugFarmAdd(String asType, String asSex, Int aiGrade, String asGenes) Global Native
Bool Function DebugKitchenJob(String asRecipe, Int aiMinutes) Global Native
Function DebugWarmFire(Bool abOn) Global Native
String Function DebugLedger(String asRequestJson) Global Native            ; 15.12. test: same request as the ledger view (op ...)
String Function DebugLedgerState() Global Native
String Function DebugCookInit(String asStation) Global Native
String Function DebugCook(String asStation, String asRequestJson) Global Native   ; 15.12. test: same request as the cooking view
String Function DebugFarmDrover(Bool abOn) Global Native

; ------------------------------------------------------------------------------------------- skills
Int Function GetSkillLevel(String asSkill) Global Native
Float Function GetSkillXP(String asSkill) Global Native
Float Function GetSkillXPToNext(String asSkill) Global Native
Function AddSkillXP(String asSkill, Float afXP) Global Native
Function SetSkillLevel(String asSkill, Int aiLevel) Global Native

; ------------------------------------------------------------------------------------------- reputation (spendable) and renown
Float Function GetReputation() Global Native
Float Function GetLifetimeReputation() Global Native
Function AddReputation(Float afAmount) Global Native
Bool Function SpendReputation(Float afAmount) Global Native
Int Function GetRenownRank() Global Native
String Function GetRenownName() Global Native
Function AddGoldEarned(Int aiGold) Global Native
Int Function GetGoldEarned() Global Native

; ------------------------------------------------------------------------------------------- recipes and upgrades
Function UnlockRecipe(String asRecipe) Global Native
Bool Function IsRecipeUnlocked(String asRecipe) Global Native
Bool Function CanCookRecipe(String asRecipe) Global Native
Bool Function HasUpgrade(String asUpgrade) Global Native
String Function GetUpgradeBlockReason(String asUpgrade) Global Native
; spends reputation, gold and materials; returns the result text
String Function PurchaseUpgrade(String asUpgrade) Global Native
Function GrantUpgrade(String asUpgrade) Global Native
; effective value of an upgrade effect key (e.g. "axeDamage", "batchMax", "fishingCatchBonus")
Float Function GetEffect(String asKey) Global Native
Int Function GetAxeTier() Global Native
; "night_forest", "dungeon_hatch", a station id, an "enables" value ...
Bool Function HasUnlock(String asKey) Global Native

; ------------------------------------------------------------------------------------------- cooking menu
; asStation: hearth, board, mill, oven, churn, brew_kettle, smoker, cellar - or "" for all stations
Bool Function OpenCookingMenu(String asStation = "") Global Native
Bool Function IsCookingMenuOpen() Global Native
Int Function CollectAging() Global Native
Int Function DebugAgeHours(Float afHours) Global Native   ; 19.12. test: ageing time passes

; ------------------------------------------------------------------------------------------- forest
; zone 1-4 of a spawned resource (nearest zone marker), night forest worldspace check
Int Function GetZone(ObjectReference akRef) Global Native
Bool Function IsNightForest(ObjectReference akRef) Global Native
Bool Function IsInForest(ObjectReference akRef) Global Native
Bool Function IsNight() Global Native

; generic: aiCount units of asItem, every unit rolls its stars with asSkill (+ tools, zone, night, rarity, afExtraMu)
String Function Gather(String asSkill, String asItem, Int aiCount, Int aiZone = 1, Bool abNight = False, Float afExtraMu = 0.0, Float afSkillXP = 0.0, Float afForestXP = 0.0) Global Native
; forage node ids of forest_spawn_tables.json (wild_garlic_patch, porcini_patch, wild_seed_pod ...)
String Function HarvestForageNode(String asNode, Int aiZone = 1, Bool abNight = False) Global Native

; woodcutting (wood ids: wood_normal, wood_elven, wood_red, wood_darkelf, wood_ancient, wood_moon)
Bool Function CanFellTree(String asWood) Global Native
String Function GetFellBlockReason(String asWood) Global Native
Float Function GetAxeHitDamage() Global Native
Float Function GetTreeHP(String asWood) Global Native
Int Function GetTreeHitsNeeded(String asWood) Global Native
String Function FellTree(String asWood, Int aiZone = 1, Bool abNight = False) Global Native

; fishing by hand: species = PickFish -> roll GetFishCatchChance -> LandFish
String Function PickFish(String asWater, Int aiZone = 1, Bool abNight = False) Global Native
; asWater "any" = river + pond species; asMinRarity "" / "rare" / "epic" / "legendary" (legendary fishing spots)
String Function PickFishEx(String asWater, Int aiZone = 1, Bool abNight = False, String asMinRarity = "") Global Native
Float Function GetFishCatchChance(String asSpecies) Global Native
String Function LandFish(String asSpecies, Int aiZone = 1, Bool abNight = False) Global Native
String Function GetFishName(String asSpecies) Global Native
Int Function RollSpotCatches() Global Native
Bool Function RollSpotFlees() Global Native

; hunting (animal ids of animals.json; abCleanKill = sneak attack or one hit)
String Function ButcherAnimal(String asAnimal, Int aiZone = 1, Bool abNight = False, Bool abCleanKill = False) Global Native

; obstacles: obstacle_trunk, obstacle_boulder, obstacle_thorns
String Function GetObstacleBlockReason(String asObstacle) Global Native
Float Function GetObstacleHitDamage(String asObstacle) Global Native
Float Function GetObstacleProgress(String asObstacle) Global Native
String Function HitObstacle(String asObstacle, Float afDamage) Global Native
Bool Function IsObstacleCleared(String asObstacle) Global Native

; ------------------------------------------------------------------------------------------- garden (API version 2)
; areas: "bed", "orchard", "greenhouse"; plot = 0-based plot number (order of EE_GardenBeds / EE_OrchardPlots / EE_GreenhouseBeds)
; menu modes: "plots", "seeds" (seed table), "compost"
Bool Function OpenGardenMenu(String asMode = "plots") Global Native
Bool Function IsGardenMenuOpen() Global Native
; a plot or one of its plant visuals was activated: opens the garden menu on that plot
Bool Function GardenActivate(ObjectReference akRef) Global Native
; a plot reference loaded its 3D: plant visuals and upgrade markers are synced
Function GardenPlotLoaded(ObjectReference akRef) Global Native
; 11.12.2026: fishing spot loaded - registers it (Lumi's fishing lesson) and lifts it 4 units under the water surface (bubbles / rings visible)
Function FishSpotLoaded(ObjectReference akRef) Global Native
; block 6 (11.12.2026): one fish species per spot, fixed when it appears; a try = one fish or nothing (2 = empty, spot stays once more)
String Function FishSpotAppear(ObjectReference akSpot, String asWater, Bool abLegendary) Global Native
Int Function FishSpotTry(ObjectReference akSpot, String asWater, Bool abLegendary) Global Native
Function FishSpotGone(ObjectReference akSpot) Global Native
Function GardenSync() Global Native
; watering can (HUD widget in the garden)
String Function GardenRefillCan() Global Native
String Function GardenWaterSource(ObjectReference src) Global Native   ; 14.12.2026 watering can + water bucket (well / rain barrel)
Float Function GetGardenWater() Global Native
; actions without menu (return a notification text)
String Function GardenPlant(String asArea, Int aiPlot, String asCrop, Int aiStar, Int aiPlants, String asFertiliser = "") Global Native
; aiPlot -1 = every ripe plot
String Function GardenHarvest(String asArea, Int aiPlot) Global Native
; aiPlot -1 = every plot that needs water
String Function GardenWater(String asArea, Int aiPlot) Global Native
; problems: "weeds", "pests", "disease"
String Function GardenCure(String asArea, Int aiPlot, String asProblem) Global Native
String Function GardenFertilise(String asArea, Int aiPlot, String asFertiliser = "compost") Global Native
String Function GardenClear(String asArea, Int aiPlot) Global Native
String Function GardenMakeSeeds(String asCrop, Int aiStar, Int aiBatches = 1) Global Native
String Function GardenMakeCompost(String asSource, Int aiBatches = 1) Global Native
String Function GetGardenPlotInfo(String asArea, Int aiPlot) Global Native
; test helpers
String Function GardenDebugGrow(Float afHours, Bool abWatered = True) Global Native
Function GardenDebugAddProblem(String asArea, Int aiPlot, String asProblem) Global Native
; test (garden stages 10.12.2026): build a plot without materials (abBuild) and/or set its growth 0..1 (-1 = keep) -> stage models / fruits
String Function GardenDebugSetPlot(String asArea, Int aiPlot, Float afProgress, Bool abBuild) Global Native
; garden block 2 (bed slots, 10.12.2026): slot 0..5, -1 = every free / ripe slot or the whole bed
String Function GardenPlantSlot(String asArea, Int aiPlot, Int aiSlot, String asCrop, Int aiStar) Global Native
String Function GardenHarvestSlot(String asArea, Int aiPlot, Int aiSlot) Global Native
String Function GardenClearSlot(String asArea, Int aiPlot, Int aiSlot) Global Native
String Function GardenDebugSetSlot(String asArea, Int aiPlot, Int aiSlot, Float afProgress) Global Native
String Function GardenDebugLegacyBed(Int aiPlot, String asCrop, Int aiPlants, Float afProgress) Global Native
String Function GardenDebugLegacyPlot(String asArea, Int aiPlot, String asCrop, Int aiPlants, Float afProgress, String asBorder) Global Native

; ---- forest economy, phase A (09.12.2026): hit nodes, smelter / stonemason queues, stores
; strike a rock / stump node as the player would with a tool ("axe" / "pickaxe", tier 0..8) - test helper, returns the text
String Function StrikeNode(ObjectReference akNode, String asTool, Int aiTier, Bool abPower = False) Global Native
; force the tier of a tool kind (test helper; phase B: -1 = automatic from the weapon again, 0..8 = forced)
Function SetToolTier(String asTool, Int aiTier) Global Native
; phase B (09.12.2026): real tools EE_Tool_Pickaxe0..8 / EE_Tool_Axe0..8
; "pickaxe 3 Azurite Pickaxe" / "vanilla pickaxe (does not count)" / "none"
String Function ToolInfo(Form akWeapon) Global Native
; best tool tier of a kind ("axe" / "pickaxe") in the player's inventory, -1 = none
Int Function BestToolTier(String asKind) Global Native
; Lumi's Pick + Lumi's Hatchet once per save (story hook for Lumi; abForce = again)
String Function GiveStarterTools(Bool abForce = False) Global Native
String Function NodeInfo(ObjectReference akNode) Global Native
; stations "smelter" / "stonemason" / "toolbench", recipes "smelt_<ore>" / "cut_<stone>" / "tool_pickaxe_<n>" / "tool_axe_<n>"
String Function ProcessingAdd(String asStation, String asRecipe, Int aiQty) Global Native
String Function ProcessingCancel(String asStation, Int aiOrder) Global Native
String Function ProcessingStatus(String asStation) Global Native
String Function ProcessingDebugAdvance(Float afHours) Global Native
; leather still needed for the storage upgrades (<= 0: leather stops dropping)
Int Function LeatherNeeded() Global Native
; "<id> used/capacity (store)"
String Function StoreInfo(String asItem) Global Native
Function CloseGardenMenu() Global Native
