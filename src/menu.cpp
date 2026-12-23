// Delicious page for SKSE Menu Framework: overview of levels and reputation, a stock browser and test tools.
#include "menu.h"
#include "testmenu.h"
#include "SKSEMenuFramework.h"
#include "cooking.h"
#include "gathering.h"
#include "story.h"
#include "toast.h"
#include "ui.h"
#include "uisettings.h"
#include "util.h"

namespace DIS::Menu
{
	namespace
	{
		using namespace ImGuiMCP;

		bool ContainsI(const std::string& hay, const char* needle)
		{
			if (!needle || !*needle) return true;
			return Lower(hay).find(Lower(needle)) != std::string::npos;
		}

		void AfterChange()
		{
			SafeTask("menu page", [] {
				auto  cat = Data::Get();
				auto& st = State::Get();
				{
					std::scoped_lock l(st.lock);
					Rules::SyncGlobals(*cat, st);
				}
				UI::RefreshIfOpen();
			});
		}

		// 11.12.2026 controller fix: a page without any navigable item (only Text/ProgressBar) makes Dear ImGui fall back to
		// "manual scroll with the nav direction" (font size x 100 px per second, NavUpdateCreateMoveRequest) - with the
		// controller's left stick the whole page then races up/down instead of moving line by line. Every display line of
		// the read-only pages is therefore a (non-clickable) Selectable row with a STABLE id (###row<n>, counted per page
		// render; the visible text may change every frame without changing the id, so the nav focus is kept).
		int g_navRow = 0;

		void Row(const std::string& text)
		{
			auto label = std::format("{}###row{}", text, g_navRow++);
			Selectable(label.c_str(), false);
		}

		template <class... Args>
		void RowF(std::format_string<Args...> fmt, Args&&... args)
		{
			Row(std::format(fmt, std::forward<Args>(args)...));
		}

		// wrapped paragraph as ONE navigable row: an empty Selectable with the wrapped text's height, text drawn on top
		void RowWrapped(const std::string& text)
		{
			float  w = GetContentRegionAvail().x;
			ImVec2 sz = CalcTextSize(text.c_str(), nullptr, false, w > 1.0f ? w : -1.0f);
			ImVec2 pos = GetCursorPos();
			auto   id = std::format("###row{}", g_navRow++);
			Selectable(id.c_str(), false, ImGuiSelectableFlags_AllowOverlap, ImVec2(0.0f, sz.y));
			ImVec2 after = GetCursorPos();
			SetCursorPos(pos);
			TextWrapped("%s", text.c_str());
			SetCursorPos(after);
		}

		void Progress(double cur, double need, const char* label)
		{
			float f = need > 0.0 ? static_cast<float>(std::clamp(cur / need, 0.0, 1.0)) : 1.0f;
			std::string ov = need > 0.0 ? std::format("{:.0f} / {:.0f} XP{}", cur, need, label) : std::string("max level");
			ProgressBar(f, ImVec2(-1.0f, 0.0f), ov.c_str());
		}

		// ------------------------------------------------------------------------------------------- overview
		// 11.12.2026 (user): "Skip tutorial" with a confirmation; the work runs on the game thread (Story::RequestSkipTutorial)
		bool g_skipConfirm = false;
		// 23.12.2026 start quest "Did You See the Fairy?": fallbacks while it is not done (exotic start mods / skip the walk)
		void StartQuestSection()
		{
			int q = Story::StartQuestStage();
			if (q < -1 || q >= 30) return;
			SeparatorText("Did You See the Fairy?");
			if (q < 0) {
				TextWrapped("The quest starts by itself a little while after you are outside in Skyrim. If a start mod keeps it from "
				            "starting, start it here.");
				if (Button("Start the quest now")) Story::RequestStartQuest(1);
			} else
				TextWrapped("Lumi waits at the crossroads south of Falkreath and leads you to Willa's inn.");
			if (Button("Skip the walk (Lumi waits at the open inn door)")) Story::RequestStartQuest(2);
		}

		void TutorialSection()
		{
			StartQuestSection();
			SeparatorText("Lumi's lessons (tutorial)");
			int p = Story::TutorialProgress();
			if (p < 0) {
				TextDisabled("Load a game to see the tutorial state.");
				g_skipConfirm = false;
				return;
			}
			if (p >= 10000) {
				Row(p >= 20000 ? "Tutorial complete (skipped)." : "Tutorial complete.");
				g_skipConfirm = false;
				return;
			}
			RowF("Lessons done: {} / {}", p / 100, p % 100);
			if (!g_skipConfirm) {
				if (Button("Skip tutorial")) g_skipConfirm = true;
				SameLine();
				TextDisabled("(marks all lessons as done)");
				return;
			}
			TextWrapped("Skip the tutorial? All of Lumi's lessons are marked as done. You keep everything the lessons give once "
			            "(Willa's tools, seeds, wood), Thornvale waits at the forest cave in the garden, Lumi roams freely and "
			            "corrupted animals appear in the forest.");
			if (Button("Yes, skip the tutorial")) {
				g_skipConfirm = false;
				Story::RequestSkipTutorial("menu");
			}
			SameLine();
			if (Button("Cancel##skiptut")) g_skipConfirm = false;
		}

		void __stdcall RenderOverview()
		{
			g_navRow = 0;
			TutorialSection();
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			// 11.12. perf: the page is drawn every frame while open - effects/rank refreshed twice a second instead of every frame
			static Effects        fx;
			static int            rank = 0;
			static auto           fxAt = std::chrono::steady_clock::time_point{};
			if (auto now = std::chrono::steady_clock::now(); now - fxAt > std::chrono::milliseconds(500)) {
				fxAt = now;
				fx = Rules::ComputeEffects(*cat, st);
				rank = Rules::RenownRank(*cat, st);
			}
			SeparatorText("Restaurant");
			RowF("Reputation: {:.0f} to spend   (lifetime {:.0f})", st.reputation, st.lifetimeReputation);
			RowF("Renown rank {}: {}", rank, Rules::RenownName(*cat, rank));
			for (auto& r : cat->renown)
				if (r.rank == rank + 1) {
					RowF("Next rank at {:.0f} lifetime reputation ({})", r.lifetime, r.name);
					break;
				}
			RowF("Gold earned {}, spent on upgrades {}", static_cast<long long>(st.stats.goldEarned), static_cast<long long>(st.stats.goldSpent));
			RowF("Cooked {} batches ({} failed), {} portions", static_cast<long long>(st.stats.cookRuns), static_cast<long long>(st.stats.failedRuns),
				static_cast<long long>(st.stats.portionsCooked));
			RowF("Gathered {} units, {} fish, {} trees, {} animals", static_cast<long long>(st.stats.gatheredUnits), static_cast<long long>(st.stats.fishCaught),
				static_cast<long long>(st.stats.treesFelled), static_cast<long long>(st.stats.animalsButchered));

			SeparatorText("Levels and skills");
			for (int i = 0; i < kSkillCount; ++i) {
				auto s = static_cast<Skill>(i);
				RowF("{}  {} / {}", SkillName(s), st.skills[i].level, Rules::MaxLevel(*cat, s));
				Progress(st.skills[i].xp, Rules::XpToNext(*cat, s, st.skills[i].level), "");
			}

			SeparatorText("Kitchen and tools");
			std::string stations;
			for (auto& s : fx.stations) stations += (stations.empty() ? "" : ", ") + cat->StationName(s);
			RowWrapped(std::format("Stations: {}", stations.empty() ? "none" : stations));
			RowF("Batches per run: {}   Kitchen quality +{:.2f}   Fail chance x{:.2f}", fx.batchMax, fx.kitchenQualityBonus, fx.failChanceMult);
			RowF("Pantry {} / {}   Warming pass {} / {}   Satchel {} / {}", Rules::PantryUsed(*cat, st), fx.pantryCapacity, Rules::DishUsed(st), fx.dishCapacity,
				Rules::SatchelUsed(st), kSatchelCapacity);
			RowF("Axe tier {} (damage {:.0f})   Forest zones open: {}", fx.axeTier, fx.axeDamage, fx.zonesUnlocked);
			RowWrapped(std::format("Tool bonus: fishing +{:.2f}, hunting +{:.2f}, foraging +{:.2f}, woodcutting +{:.2f}", fx.fishingQualityBonus,
				fx.huntingQualityBonus, fx.foragingQualityBonus, fx.woodcuttingQualityBonus));

			if (!st.aging.empty()) {
				SeparatorText("Aging");
				double now = Game::GameHours();
				for (auto& a : st.aging) {
					double left = a.readyAt - now;
					RowF("{} x {} ({}-star) at {}: {}", a.qty, cat->ItemName(a.outputId), a.stars, cat->StationName(a.station),
						left <= 0.0 ? std::string("ready") : std::format("{:.1f} h left", left));
				}
			}
			if (cat->errors || cat->warnings) {
				SeparatorText("Data");
				RowF("Data loaded with {} error(s) and {} warning(s) - see DeliciousCore.log", cat->errors, cat->warnings);
			}
		}

		// ------------------------------------------------------------------------------------------- stock browser
		char g_filter[64] = "";
		int  g_stockTab = 0;

		void StockTable(const Catalog& cat, const StockMap& m, bool dishes, std::function<bool(const std::string&)> include)
		{
			if (!BeginTable("stock", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_SizingStretchProp)) return;
			TableSetupColumn("Item");
			for (int s = 1; s <= kStars; ++s) TableSetupColumn(std::format("{}-star", s).c_str());
			TableSetupColumn("Total");
			TableHeadersRow();
			int rows = 0;
			for (auto& [id, row] : m) {
				std::string name = dishes ? cat.ItemName(id) : cat.ItemName(id);
				if (!include(id) || !ContainsI(name, g_filter)) continue;
				int total = 0;
				for (auto v : row) total += v;
				if (total == 0) continue;
				TableNextRow();
				TableNextColumn();
				// navigable row (controller: line by line), id from the item id = stable while counts change
				Selectable(std::format("{}###stock_{}", name, id).c_str(), false, ImGuiSelectableFlags_SpanAllColumns);
				for (int s = 0; s < kStars; ++s) {
					TableNextColumn();
					if (row[s]) Text("%d", row[s]);
				}
				TableNextColumn();
				Text("%d", total);
				++rows;
			}
			EndTable();
			if (!rows) TextUnformatted("Nothing here.");
		}

		void __stdcall RenderStock()
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			SetNextItemWidth(260.0f);
			InputText("Filter", g_filter, sizeof(g_filter));
			const char* tabs[] = { "Pantry", "Wood & materials", "Dishes", "Satchel" };
			for (int i = 0; i < 4; ++i) {
				if (i) SameLine();
				if (Selectable(tabs[i], g_stockTab == i, 0, ImVec2(140.0f, 0.0f))) g_stockTab = i;
			}
			Separator();
			std::scoped_lock l(st.lock);
			switch (g_stockTab) {
			case 0:
				StockTable(*cat, st.stock, false, [&](const std::string& id) { return Rules::StoreOf(*cat, id) == Store::kPantry; });
				break;
			case 1:
				StockTable(*cat, st.stock, false, [&](const std::string& id) {
					auto k = Rules::StoreOf(*cat, id);
					return k == Store::kWood || k == Store::kMaterial || k == Store::kNone;
				});
				break;
			case 2:
				StockTable(*cat, st.dishes, true, [](const std::string&) { return true; });
				break;
			default:
				StockTable(*cat, st.satchel, false, [](const std::string&) { return true; });
				if (!st.satchel.empty() && Button("Move satchel into the stores")) {
					Rules::MoveSatchelToStores(*cat, st);
					AfterChange();
				}
				break;
			}
		}

		// ------------------------------------------------------------------------------------------- debug
		char g_itemFilter[64] = "";
		int  g_itemIndex = 0, g_star = 3, g_count = 10, g_skill = 0, g_level = 5;
		float g_xp = 100.0f, g_rep = 500.0f;
		char g_upgradeFilter[64] = "";
		std::mutex  g_msgLock;
		std::string g_lastMessageText;
		struct MessageSlot
		{
			MessageSlot& operator=(std::string m)
			{
				std::scoped_lock l(g_msgLock);
				g_lastMessageText = std::move(m);
				return *this;
			}
			std::string Get()
			{
				std::scoped_lock l(g_msgLock);
				return g_lastMessageText;
			}
		} g_lastMessage;

		// forest actions without world objects: runs the same code as the Papyrus scripts (on the game thread)
		int  g_zone = 1, g_node = 0, g_wood = 0, g_water = 0, g_animal = 0, g_obstacle = 0;
		bool g_night = false, g_clean = false;

		void RunTask(std::function<std::string()> fn)
		{
			SafeTask("menu page", [fn] {
				auto msg = fn();
				if (msg.empty()) msg = "(no message)";
				g_lastMessage = msg;
				Game::NotifySystem(msg);  // debug page result (also shown on the page)
				AfterChange();
			});
		}

		bool ComboIds(const char* label, int* idx, const std::vector<std::string>& ids)
		{
			if (ids.empty()) return false;
			*idx = std::clamp(*idx, 0, static_cast<int>(ids.size()) - 1);
			bool changed = false;
			SetNextItemWidth(240.0f);
			if (BeginCombo(label, ids[*idx].c_str())) {
				for (int i = 0; i < static_cast<int>(ids.size()); ++i)
					if (Selectable(ids[i].c_str(), i == *idx)) {
						*idx = i;
						changed = true;
					}
				EndCombo();
			}
			return changed;
		}

		void RenderForestTest(const Catalog& cat)
		{
			SeparatorText("Forest test (same code as the forest scripts)");
			SetNextItemWidth(160.0f);
			SliderInt("Zone", &g_zone, 1, 4);
			SameLine();
			Checkbox("Night forest", &g_night);
			std::vector<std::string> nodes, woods, animals;
			for (auto* t : { "forage_ground", "forage_bush", "forage_special" }) {
				auto it = cat.tables.find(t);
				if (it != cat.tables.end())
					for (auto& e : it->second) nodes.push_back(e.id);
			}
			for (auto& [id, w] : cat.woods) woods.push_back(id);
			for (auto& [id, a] : cat.animals) animals.push_back(id);
			std::sort(woods.begin(), woods.end());
			std::sort(animals.begin(), animals.end());
			static const std::vector<std::string> waters{ "river", "pond" };
			static const std::vector<std::string> obstacles{ "obstacle_trunk", "obstacle_boulder", "obstacle_thorns" };
			int z = g_zone;
			bool n = g_night;

			PushID("forage");
			ComboIds("Forage node", &g_node, nodes);
			SameLine();
			if (!nodes.empty() && Button("Harvest")) {
				auto id = nodes[g_node];
				RunTask([id, z, n] { return Gather::HarvestForageNode(id, z, n); });
			}
			PopID();

			PushID("wood");
			ComboIds("Tree", &g_wood, woods);
			SameLine();
			if (!woods.empty() && Button("Fell")) {
				auto id = woods[g_wood];
				RunTask([id, z, n] {
					std::string reason;
					if (!Gather::CanFell(id, reason)) return reason;
					return std::format("({} hits) {}", Gather::TreeHitsNeeded(id), Gather::FellTree(id, z, n));
				});
			}
			PopID();

			PushID("fish");
			ComboIds("Water", &g_water, waters);
			SameLine();
			if (Button("Grab a fish")) {
				auto water = waters[g_water];
				RunTask([water, z, n] {
					auto sp = Gather::PickFish(water, z, n);
					if (sp.empty()) return std::string("Nothing moves in the water.");
					double p = Gather::FishCatchChance(sp);
					if (Rng::Chance(p)) return Gather::LandFish(sp, z, n);
					return std::format("Missed a {} (catch chance {:.0f}%)", sp, p * 100.0);
				});
			}
			PopID();

			PushID("hunt");
			ComboIds("Animal", &g_animal, animals);
			SameLine();
			Checkbox("Clean kill", &g_clean);
			SameLine();
			if (!animals.empty() && Button("Butcher")) {
				auto id = animals[g_animal];
				bool clean = g_clean;
				RunTask([id, z, n, clean] { return Gather::ButcherAnimal(id, z, n, clean); });
			}
			PopID();

			PushID("obstacle");
			ComboIds("Obstacle", &g_obstacle, obstacles);
			SameLine();
			if (Button("Hit x10")) {
				auto id = obstacles[g_obstacle];
				RunTask([id] {
					std::string last;
					for (int i = 0; i < 10; ++i) {
						last = Gather::HitObstacle(id, Gather::ObstacleHitDamage(id));
						if (!last.empty()) break;
					}
					return last.empty() ? std::format("{:.0f}% cleared", Gather::ObstacleProgress(id) * 100.0) : last;
				});
			}
			PopID();
		}

		void __stdcall RenderDebug()
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			TextWrapped("Test tools. Changes apply immediately to the current save.");
			if (auto msg = g_lastMessage.Get(); !msg.empty()) TextWrapped("> %s", msg.c_str());

			SeparatorText("Items");
			SetNextItemWidth(200.0f);
			InputText("Search##item", g_itemFilter, sizeof(g_itemFilter));
			std::vector<const std::string*> list;
			for (auto& id : cat->itemOrder)
				if (ContainsI(cat->items.at(id).name, g_itemFilter) || ContainsI(id, g_itemFilter)) list.push_back(&id);
			for (auto& id : cat->dishOrder)
				if (cat->dishes.at(id).outputIsDish && (ContainsI(cat->dishes.at(id).name, g_itemFilter) || ContainsI(id, g_itemFilter))) list.push_back(&id);
			if (g_itemIndex >= static_cast<int>(list.size())) g_itemIndex = 0;
			std::string preview = list.empty() ? std::string("(no match)") : std::format("{} [{}]", cat->ItemName(*list[g_itemIndex]), *list[g_itemIndex]);
			SetNextItemWidth(320.0f);
			if (BeginCombo("Item", preview.c_str())) {
				for (int i = 0; i < static_cast<int>(list.size()) && i < 400; ++i) {
					auto label = std::format("{} [{}]##{}", cat->ItemName(*list[i]), *list[i], i);
					if (Selectable(label.c_str(), i == g_itemIndex)) g_itemIndex = i;
				}
				EndCombo();
			}
			SetNextItemWidth(160.0f);
			SliderInt("Stars", &g_star, 1, 5);
			SetNextItemWidth(160.0f);
			InputInt("Count", &g_count);
			g_count = std::clamp(g_count, 1, 9999);
			if (!list.empty()) {
				const std::string& id = *list[g_itemIndex];
				bool isDish = !cat->FindItem(id);
				if (Button("Add")) {
					std::scoped_lock l(st.lock);
					if (isDish) State::Add(st.dishes, id, g_star, g_count);
					else State::Add(st.stock, id, g_star, g_count);  // debug: ignores capacities
					st.Touch();
					g_lastMessage = std::format("+{} {} ({}-star)", g_count, cat->ItemName(id), g_star);
					AfterChange();
				}
				SameLine();
				if (Button("Remove")) {
					std::scoped_lock l(st.lock);
					auto& m = isDish ? st.dishes : st.stock;
					State::Remove(m, id, g_star, (std::min)(g_count, State::Count(m, id, g_star)));
					State::Prune(m);
					st.Touch();
					AfterChange();
				}
			}
			if (Button("Give 10 of every ingredient (3-star)")) {
				std::scoped_lock l(st.lock);
				for (auto& id : cat->itemOrder)
					if (cat->items.at(id).kind == ItemKind::kIngredient) State::Add(st.stock, id, 3, 10);
				st.Touch();
				g_lastMessage = "Every ingredient +10 (3-star). Capacity is ignored by this button.";
				AfterChange();
			}
			SameLine();
			if (Button("Give mixed stars (1-5, 4 each)")) {
				std::scoped_lock l(st.lock);
				for (auto& id : cat->itemOrder)
					if (cat->items.at(id).kind == ItemKind::kIngredient)
						for (int s = 1; s <= kStars; ++s) State::Add(st.stock, id, s, 4);
				st.Touch();
				g_lastMessage = "Every ingredient +4 per star.";
				AfterChange();
			}
			if (Button("Clear all stock and dishes")) {
				std::scoped_lock l(st.lock);
				st.stock.clear();
				st.dishes.clear();
				st.satchel.clear();
				st.Touch();
				g_lastMessage = "All stock cleared.";
				AfterChange();
			}

			SeparatorText("Skills and reputation");
			const char* skills[kSkillCount];
			for (int i = 0; i < kSkillCount; ++i) skills[i] = SkillName(static_cast<Skill>(i));
			SetNextItemWidth(200.0f);
			Combo("Skill", &g_skill, skills, kSkillCount);
			SetNextItemWidth(160.0f);
			InputFloat("XP", &g_xp, 10.0f, 100.0f, "%.0f");
			SameLine();
			if (Button("Add XP")) {
				std::scoped_lock l(st.lock);
				Rules::AddXP(*cat, st, static_cast<Skill>(g_skill), g_xp, true);
				AfterChange();
			}
			SetNextItemWidth(160.0f);
			InputInt("Level", &g_level);
			SameLine();
			if (Button("Set level")) {
				std::scoped_lock l(st.lock);
				Rules::SetLevel(*cat, st, static_cast<Skill>(g_skill), g_level);
				AfterChange();
			}
			SetNextItemWidth(160.0f);
			InputFloat("Reputation", &g_rep, 50.0f, 500.0f, "%.0f");
			SameLine();
			if (Button("Add reputation")) {
				std::scoped_lock l(st.lock);
				Rules::AddReputation(*cat, st, g_rep, true);
				AfterChange();
			}

			SeparatorText("Recipes and aging");
			if (Button("Learn all recipe scrolls")) {
				std::scoped_lock l(st.lock);
				for (auto& [id, d] : cat->dishes)
					if (d.requiresScroll) st.recipesUnlocked.insert(id);
				st.Touch();
				g_lastMessage = "All legendary recipes learned.";
				AfterChange();
			}
			SameLine();
			if (Button("Finish all aging now")) {
				std::scoped_lock l(st.lock);
				double now = Game::GameHours();
				for (auto& a : st.aging) a.readyAt = (std::min)(a.readyAt, now);
				std::vector<std::string> msgs;
				Cooking::CollectAging(*cat, st, -1, &msgs);
				g_lastMessage = msgs.empty() ? "Nothing was aging." : msgs.front();
				AfterChange();
			}
			if (Button("Open cooking menu (all stations)")) UI::Open("");
			SameLine();
			if (Button("Reload data files")) {
				bool ok = Data::Load();
				g_lastMessage = ok ? "Data reloaded." : "Data reload had errors - see DeliciousCore.log.";
				AfterChange();
			}

			RenderForestTest(*cat);

			// 11.12. controller: the ~100-row upgrade table made the page much taller than the window; with the left stick
			// Dear ImGui itself scrolls a scrollable nav window at font size x 100 px/s (NavUpdate "manual scroll with LStick"),
			// so long pages race. Collapsed by default keeps the Debug page within one screen.
			if (!CollapsingHeader("Upgrades (all, with Buy / Grant)")) return;
			SetNextItemWidth(200.0f);
			InputText("Search##upg", g_upgradeFilter, sizeof(g_upgradeFilter));
			if (BeginTable("upgrades", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_SizingStretchProp)) {
				TableSetupColumn("Upgrade");
				TableSetupColumn("State");
				TableSetupColumn("Purchase");
				TableSetupColumn("Grant");
				TableHeadersRow();
				std::scoped_lock l(st.lock);
				auto fx = Rules::ComputeEffects(*cat, st);
				int  row = 0;
				for (auto& id : cat->upgradeOrder) {
					auto& u = cat->upgrades.at(id);
					if (!ContainsI(u.name, g_upgradeFilter) && !ContainsI(id, g_upgradeFilter) && !ContainsI(u.category, g_upgradeFilter)) continue;
					PushID(row++);
					TableNextRow();
					TableNextColumn();
					Text("%s [%s]", u.name.c_str(), id.c_str());
					TableNextColumn();
					bool owned = st.upgrades.contains(id);
					auto reason = owned ? std::string("owned") : Rules::UpgradeBlockReason(*cat, st, u, fx, true);
					TextUnformatted(reason.empty() ? std::format("can buy ({:.0f} reputation)", u.costReputation).c_str() : reason.c_str());
					TableNextColumn();
					if (!owned && reason.empty() && SmallButton("Buy")) {
						std::string msg;
						Rules::Purchase(*cat, st, id, msg);
						g_lastMessage = msg;
						AfterChange();
					}
					TableNextColumn();
					if (!owned && SmallButton("Grant")) {
						Rules::Grant(st, id);
						g_lastMessage = std::format("{} granted.", u.name);
						AfterChange();
					} else if (owned && SmallButton("Remove")) {
						st.upgrades.erase(id);
						st.Touch();
						AfterChange();
					}
					PopID();
				}
				EndTable();
			}
		}

		// ------------------------------------------------------------------------------------------- interface (10.12.2026)
		// system-message switch, ONE shared spot for the alternating HUD widgets (optionally own places), own place for the toasts, preview
		UISettings::Settings g_ui;
		bool                 g_uiLoaded = false, g_uiDirty = false;
		std::chrono::steady_clock::time_point g_uiChanged;
		std::atomic_int      g_closeGen{ 0 };

		void UiChanged(bool saveNow)
		{
			UISettings::Set(g_ui, saveNow);
			g_uiDirty = !saveNow;
			g_uiChanged = std::chrono::steady_clock::now();
		}

		void __stdcall RenderInterface()
		{
			if (!g_uiLoaded) {
				g_ui = UISettings::Get();
				g_uiLoaded = true;
			}
			bool preview = UISettings::Preview();

			SeparatorText("Talk");
			{   // runde 4: how often Lumi and Thornvale chat on their own (idle comments); hints and story lines always play
				static const char* kFreq[] = { "Off", "Rare", "Normal", "Often" };
				SetNextItemWidth(320.0f);
				if (Combo("Idle chatter (Lumi / Thornvale)", &g_ui.talkFrequency, kFreq, 4)) UiChanged(true);
				TextDisabled("Off: no idle comments. Rare: half as often. Often: twice as often. Hints, lessons and talks always play.");
				static const char* kPace[] = { "Short", "Normal", "Long" };
				SetNextItemWidth(320.0f);
				if (Combo("Pauses between lines", &g_ui.speechPace, kPace, 3)) UiChanged(true);
				TextDisabled("How long Lumi and Thornvale pause between sentences and between lesson steps.");
			}

			SeparatorText("Serving");
			{   // 16.12.2026 (user): own serving animation optional (Open Animation Replacer), else vanish / reappear
				static const char* kServe[] = { "Carry the order visibly", "Food vanishes and appears on the table" };
				SetNextItemWidth(320.0f);
				if (Combo("Serving look", &g_ui.serveStyle, kServe, 2)) UiChanged(true);
				static const bool oar = GetModuleHandleA("OpenAnimationReplacer.dll") != nullptr;
				TextDisabled(oar ? "Open Animation Replacer found: staff and you hold the tray level with both hands (own animation)."
				                 : "Without Open Animation Replacer the vanilla tray pose is used. Install it for the own serving animation.");
				TextDisabled("Vanishing: nothing is carried - the dish leaves the pass and is on the table when the server arrives.");
			}

			SeparatorText("Messages");
			if (Checkbox("System messages", &g_ui.systemMessages)) UiChanged(true);
			TextDisabled("Loaded, data reloaded, forest spawns regenerated, debug-page results. Off for normal play.");
			TextDisabled("Gameplay messages (gains, tool too weak, dark stone destroyed, build finished ...) always show.");

			SeparatorText("Preview / move mode");
			if (Checkbox("Show all widgets with sample content", &preview)) UISettings::SetPreview(preview);
			TextDisabled("Shows the HUD widgets and the toast area with dashed outlines and labels, also while this window is open.");
			TextDisabled("Move this window aside if it covers them. Turns off 10 s after the menu closes.");

			SeparatorText("HUD widgets");
			TextWrapped("Corruption bar (forest), garden HUD / watering can and the carried plate / fertiliser take turns, so by default they "
						"all appear at ONE spot (if two show at once they stack there). X/Y = top-left corner in % of the screen.");
			auto place = [](const char* id, UISettings::Slot& p) {
				PushID(id);
				SetNextItemWidth(320.0f);
				if (SliderFloat("X (% screen width)", &p.x, 0.0f, 90.0f, "%.1f")) UiChanged(false);
				if (IsItemDeactivatedAfterEdit()) UiChanged(true);
				SetNextItemWidth(320.0f);
				if (SliderFloat("Y (% screen height)", &p.y, 0.0f, 92.0f, "%.1f")) UiChanged(false);
				if (IsItemDeactivatedAfterEdit()) UiChanged(true);
				SetNextItemWidth(320.0f);
				if (SliderFloat("Scale", &p.scale, 0.5f, 2.0f, "%.2f")) UiChanged(false);
				if (IsItemDeactivatedAfterEdit()) UiChanged(true);
				PopID();
			};
			if (Checkbox("Position widgets individually", &g_ui.individual)) {
				if (g_ui.individual && !g_ui.individualSet) UISettings::InitIndividualFromShared(g_ui);  // start from the shared spot
				UiChanged(true);
			}
			if (!g_ui.individual) {
				TextDisabled("Shared spot (all three widgets)");
				place("shared", g_ui.slot);
				if (Button("Reset spot")) {
					g_ui.slot = {};
					UiChanged(true);
				}
			} else {
				TextDisabled("Corruption bar (forest)");
				place("cor", g_ui.cor);
				TextDisabled("Garden HUD / watering can");
				place("garden", g_ui.garden);
				TextDisabled("Carried plate / fertiliser");
				place("carry", g_ui.carry);
				if (Button("Copy from shared spot")) {
					UISettings::InitIndividualFromShared(g_ui);
					UiChanged(true);
				}
				TextDisabled("Own places start below each other at the shared spot; the shared spot stays stored for switching back.");
			}

			SeparatorText("Message toasts");
			SetNextItemWidth(320.0f);
			if (SliderFloat("Toast X (centre, % screen width)", &g_ui.toast.x, 5.0f, 95.0f, "%.1f")) UiChanged(false);
			if (IsItemDeactivatedAfterEdit()) UiChanged(true);
			SetNextItemWidth(320.0f);
			if (SliderFloat("Toast Y (% screen height)", &g_ui.toast.y, 0.0f, 92.0f, "%.1f")) UiChanged(false);
			if (IsItemDeactivatedAfterEdit()) UiChanged(true);
			SetNextItemWidth(320.0f);
			if (SliderFloat("Toast scale", &g_ui.toast.scale, 0.5f, 2.0f, "%.2f")) UiChanged(false);
			if (IsItemDeactivatedAfterEdit()) UiChanged(true);
			SetNextItemWidth(320.0f);
			if (SliderInt("Visible at once", &g_ui.toast.max, 1, 6)) UiChanged(false);
			if (IsItemDeactivatedAfterEdit()) UiChanged(true);
			if (Checkbox("Newest on top", &g_ui.toast.newestOnTop)) UiChanged(true);
			if (Button("Reset toasts")) {
				g_ui.toast = {};
				UiChanged(true);
			}
			SameLine();
			if (Button("Send test messages")) Toast::SamplePush();

			if (g_uiDirty && std::chrono::steady_clock::now() - g_uiChanged > std::chrono::milliseconds(800)) UiChanged(true);
		}

		void __stdcall OnMenuEvent(SKSEMenuFramework::Model::EventType t)
		{
			if (t == SKSEMenuFramework::Model::kOpenMenu) {
				UI::SetMenuFrameworkOpen(true);
				++g_closeGen;
				g_ui = UISettings::Get();
			} else if (t == SKSEMenuFramework::Model::kCloseMenu) {
				UI::SetMenuFrameworkOpen(false);
				if (g_uiDirty) UiChanged(true);
				int gen = ++g_closeGen;
				if (UISettings::Preview())
					std::thread([gen] {
						std::this_thread::sleep_for(std::chrono::seconds(10));
						if (g_closeGen.load() == gen) UISettings::SetPreview(false);
					}).detach();
			}
		}
	}

	void Register()
	{
		if (!SKSEMenuFramework::IsInstalled()) {
			logger::info("SKSE Menu Framework not installed, no menu page");
			return;
		}
		SKSEMenuFramework::SetSection("Delicious");
		SKSEMenuFramework::AddSectionItem("Overview", RenderOverview);
		SKSEMenuFramework::AddSectionItem("Stock", RenderStock);
		SKSEMenuFramework::AddSectionItem("Interface", RenderInterface);
		// 13.12. (user): debug and test pages only for testers, DeliciousTest.ini [Test] TestMenu=1 (default off)
		logger::info("menu: test pages {}", TestMenu::Enabled() ? "on (DeliciousTest.ini TestMenu=1)" : "off");
		if (TestMenu::Enabled()) {
			SKSEMenuFramework::AddSectionItem("Debug", RenderDebug);
			SKSEMenuFramework::AddSectionItem("Test", TestMenu::Render);
		}
		SKSEMenuFramework::AddEvent(OnMenuEvent, 0.0f);
	}
}
