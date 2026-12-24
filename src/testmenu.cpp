// Test page of the Delicious section (SKSE Menu Framework): jumps that a tester needs to reach every part of the mod
// without playing hours first. Hidden unless DeliciousTest.ini [Test] TestMenu=1. Everything runs through the same
// Papyrus natives the automated tests use, so the game rules stay the same.
#include "testmenu.h"
#include "SKSEMenuFramework.h"
#include "garden.h"
#include "husbandry.h"
#include "seasons.h"
#include "story.h"
#include "util.h"

namespace DIS::TestMenu
{
	namespace
	{
		using namespace ImGuiMCP;

		std::mutex  g_lock;
		std::string g_msg;
		void Msg(std::string m)
		{
			std::scoped_lock l(g_lock);
			g_msg = std::move(m);
		}

		template <class... Args>
		void Pap(const char* script, const char* fn, Args... args)
		{
			auto vm = RE::SkyrimVM::GetSingleton();
			if (!vm || !DisAV::VMImpl(vm)) return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
			auto a = RE::MakeFunctionArguments(std::move(args)...);
			DisAV::VMImpl(vm)->DispatchStaticCall(script, fn, a, cb);
		}

		void Console(std::string cmd)
		{
			SafeTask("test menu console", [cmd] {
				auto factory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::Script>();
				auto script = factory ? factory->Create() : nullptr;
				if (!script) return;
				script->SetCommand(cmd);
				script->CompileAndRun(RE::PlayerCharacter::GetSingleton());
				delete script;
			});
		}

		void Gold(int n)
		{
			SafeTask("test menu gold", [n] {
				auto g = RE::TESForm::LookupByID<RE::TESBoundObject>(0xF);
				if (auto pc = RE::PlayerCharacter::GetSingleton(); pc && g) pc->AddObjectToContainer(g, nullptr, n, nullptr);
			});
			Msg(std::format("+{} gold", n));
		}

		// Seasons: the garden reads the calendar month, Seasons of Skyrim its override (visible after the next cell change)
		void Season(const char* name, int sosIndex)
		{
			std::string want = name;
			SafeTask("test menu season", [want, sosIndex] {
				auto c = RE::Calendar::GetSingleton();
				if (!c || !c->gameMonth) return;
				float old = c->gameMonth->value;
				bool  found = false;
				for (int m = 0; m < 12 && !found; ++m) {
					c->gameMonth->value = static_cast<float>(m);
					found = Seasons::Now() == want;
				}
				if (!found) c->gameMonth->value = old;
				Pap("SeasonsOfSkyrim", "SetSeasonOverride", static_cast<std::int32_t>(sosIndex));
				Msg(found ? std::format("Season: {} (month {}). Change the cell once to see it.", want, static_cast<int>(c->gameMonth->value) + 1)
				          : std::string("Seasons are off (DeliciousGarden.ini) - nothing changed."));
			});
		}

		int  g_friend = 300, g_clears = 3, g_crystals = 4, g_days = 1, g_animal = 0, g_sex = 0, g_grade = 0;
		char g_genes[48] = "";
	}

	bool NativeAllowed(std::string_view n)
	{
		static const std::set<std::string_view> kGate{ "AddDishStock", "AddGoldEarned", "AddReputation", "AddSkillXP", "AddStock", "BossAbort", "BossDamage", "BossDown", "BossMove", "BossStart", "BossTeleport", "DismissGuests", "EnterDungeon", "FinishBuilds", "ForceGroup", "ForceGuests", "GiveStarterTools", "GrantUpgrade", "ReloadData", "RemoveDishStock", "RemoveStock", "Reroll", "ServeAll", "SetGuardianDone", "SetQuestStage", "SetSkillLevel", "SetToolTier", "SkipStep", "SpendReputation", "UITestToasts" };
		if (Enabled()) return true;
		return n.find("Debug") == std::string_view::npos && !kGate.contains(n);
	}

	bool Enabled()
	{
		static const bool on = GetPrivateProfileIntA("Test", "TestMenu", 0, "Data\\SKSE\\Plugins\\Delicious\\DeliciousTest.ini") != 0;
		return on;
	}

	void __stdcall Render()
	{
		TextWrapped("Tester shortcuts. Players do not see this page (DeliciousTest.ini, TestMenu=0). "
		            "Items and stock: see the Debug page. Close the menu after a jump.");
		{
			std::scoped_lock l(g_lock);
			if (!g_msg.empty()) TextWrapped("%s", g_msg.c_str());
		}

		SeparatorText("Travel");
		if (Button("Garden")) Console("coc EEGardenEntrance");
		SameLine();
		if (Button("Forest (day)")) Console("coc EEForestEntrance");
		SameLine();
		if (Button("Restaurant")) Console("coc EEKitchenConcept");
		SameLine();
		if (Button("Riverwood")) Console("coc Riverwood");

		SeparatorText("Gold");
		if (Button("+1,000 gold")) Gold(1000);
		SameLine();
		if (Button("+10,000 gold")) Gold(10000);

		SeparatorText("Story");
		SetNextItemWidth(160.0f);
		InputInt("Lumi friendship points", &g_friend);
		SameLine();
		if (Button("Set##friend")) {
			Pap("DIS", "DebugSetFriendship", static_cast<std::int32_t>(g_friend));
			Msg(std::format("Lumi friendship = {}", g_friend));
		}
		TextDisabled("Guardians purified (in story order):");
		static const std::pair<const char*, const char*> kGuard[] = { { "n1", "Lantern Moths" }, { "d3", "Mossback" }, { "n2", "Wisp of the Mire" },
			{ "d4", "Briar Mother" }, { "n3", "Bog Guardian" } };
		for (auto& [k, n] : kGuard) {
			if (Button(std::format("{}##g{}", n, k).c_str())) {
				Pap("DIS_Forest", "SetGuardianDone", RE::BSFixedString(k), true);
				Msg(std::format("{} purified", n));
			}
			SameLine();
		}
		NewLine();
		if (Button("Nightshade defeated")) {
			Pap("DIS_Forest", "DebugSetWitch", true);
			Msg("Nightshade defeated");
		}
		SameLine();
		if (Button("Nightshade back")) {
			Pap("DIS_Forest", "DebugSetWitch", false);
			Msg("Nightshade story open again");
		}

		SeparatorText("Food dungeons");
		if (Button("Start Willa's key quest")) Pap("DIS_Dungeon", "DebugSet", RE::BSFixedString("keyquest"), 0);
		SameLine();
		if (Button("Give Willa's key")) {
			Pap("DIS_Dungeon", "DebugSet", RE::BSFixedString("key"), 0);
			Msg("Willa's key added - the cellar door in the garden is open");
		}
		SetNextItemWidth(120.0f);
		InputInt("Finished runs", &g_clears);
		SameLine();
		if (Button("Set##clears")) {
			Pap("DIS_Dungeon", "DebugSet", RE::BSFixedString("clears"), static_cast<std::int32_t>(g_clears));
			Msg(std::format("Finished runs = {} (Salt Mine 1, Crypt 2, Icebox 3 + Delving level 3)", g_clears));
		}
		SetNextItemWidth(120.0f);
		SliderInt("Heartlight crystals", &g_crystals, 1, 4);
		SameLine();
		if (Button("Give##cry")) Pap("DIS_Dungeon", "DebugSet", RE::BSFixedString("crystals"), static_cast<std::int32_t>(g_crystals));
		if (Button("Show the Thornheart pedestals")) Pap("DIS_Dungeon", "DebugSet", RE::BSFixedString("pedestals"), 0);
		SameLine();
		if (Button("Rescue me (leave run)")) Pap("DIS_Dungeon", "DebugSet", RE::BSFixedString("rescue"), 0);
		if (Button("Fill the chests here")) Pap("DIS_Dungeon", "DebugSet", RE::BSFixedString("fillchests"), 0);
		SameLine();
		if (Button("Open a secret room here")) Pap("DIS_Dungeon", "DebugSet", RE::BSFixedString("secret"), 1);

		SeparatorText("Garden");
		if (Button("Grow all beds 24 h (watered)")) SafeTask("test grow", [] { Msg(Garden::DebugGrow(24.0, true)); });
		SameLine();
		if (Button("Grow 24 h (dry)")) SafeTask("test grow", [] { Msg(Garden::DebugGrow(24.0, false)); });

		SeparatorText("Animals");
		if (Button("Build rabbit hutch (free)")) Pap("DIS", "GrantUpgrade", RE::BSFixedString("hutch_1"));   // 13.12.: rabbits are caught in the forest, not bought
		static const char* kAnimals[] = { "chicken", "cow", "goat", "pig", "beehive", "rabbit" };
		static const char* kSex[] = { "female", "male" };
		SetNextItemWidth(140.0f);
		Combo("Animal", &g_animal, kAnimals, 6);
		SameLine();
		SetNextItemWidth(110.0f);
		Combo("Sex", &g_sex, kSex, 2);
		SetNextItemWidth(120.0f);
		SliderInt("Grade (0 = random)", &g_grade, 0, 5);
		SetNextItemWidth(200.0f);
		InputText("Genes/talents (e.g. q2 y1)", g_genes, sizeof(g_genes));
		if (Button("Add animal (free, needs a stable)")) {
			std::string t = kAnimals[g_animal], s = kSex[g_sex], ge = g_genes;
			int gr = g_grade;
			SafeTask("test animal", [t, s, gr, ge] { Msg(Husbandry::DebugAdd(t, s, gr, ge)); });
		}
		SetNextItemWidth(120.0f);
		SliderInt("Days", &g_days, 1, 30);
		SameLine();
		if (Button("Let the days pass (feed, grow, products, births)")) {
			int d = g_days;
			SafeTask("test days", [d] { Msg(Husbandry::DebugDays(d)); });
		}
		if (Button("Drover visits now")) SafeTask("test drover", [] { Msg(Husbandry::DebugDrover(true)); });

		SeparatorText("Season (only with Seasons of Skyrim)");
		if (Button("Spring")) Season("spring", 2);
		SameLine();
		if (Button("Summer")) Season("summer", 3);
		SameLine();
		if (Button("Autumn")) Season("autumn", 4);
		SameLine();
		if (Button("Winter")) Season("winter", 1);
	}
}
