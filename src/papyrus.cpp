#include <thread>
// Papyrus natives of DeliciousCore (script "DIS", all Global). Forest content scripts, stations and later the
// restaurant modules use these. Strings returned for notifications are English and may be empty.
#include "spoil.h"
#include "staff.h"
#include "carry.h"
#include "testmenu.h"
#include "papyrus.h"
#include "kitchen.h"
#include "restaurant.h"
#include "config.h"
#include "cooking.h"
#include "forest.h"
#include "garden.h"
#include "water.h"
#include "husbandry.h"
#include "gathering.h"
#include "nodes.h"
#include "processing.h"
#include "story.h"
#include "ui.h"
#include "ui_garden.h"
#include "toast.h"
#include "uisettings.h"
#include "util.h"

namespace DIS::Papyrus
{
	namespace
	{
		using VM = RE::BSScript::IVirtualMachine;
		using Tag = RE::StaticFunctionTag;
		using Str = RE::BSFixedString;

		// Ids from Papyrus. BSFixedString is a case-insensitive global string cache: "potato" can come back as "Potato"
		// (the item name already in the cache), "deer" as "Deer". All data ids are lower case, so ids are normalized here.
		std::string S(const Str& s) { return s.empty() ? std::string{} : Lower(std::string(s.c_str())); }
		// free text (notifications) keeps its case
		std::string Text(const Str& s) { return s.empty() ? std::string{} : std::string(s.c_str()); }

		std::optional<Skill> Sk(const Str& s)
		{
			auto k = ParseSkill(S(s));
			if (!k) logger::warn("Papyrus: unknown skill '{}'", S(s));
			return k;
		}

		void Changed()
		{
			{
				auto  cat = Data::Get();
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				Rules::SyncGlobals(*cat, st);
			}
			UI::RefreshIfOpen();
			GardenUI::RefreshIfOpen();
			Garden::QueueSync();  // upgrade markers (beds, orchard, greenhouse, stations) follow purchases
		}

		// ------------------------------------------------------------------------------------------- info
		std::int32_t GetApiVersion(Tag*) { return 2; }  // 2 = garden natives
		bool         IsDataLoaded(Tag*) { return !Data::Get()->dishes.empty(); }

		Str GetStatusText(Tag*)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			std::string s = std::format("Reputation {:.0f} ({})", st.reputation, Rules::RenownName(*cat, Rules::RenownRank(*cat, st)));
			for (int i = 0; i < kSkillCount; ++i) s += std::format("\n{} {}", SkillName(static_cast<Skill>(i)), st.skills[i].level);
			return s.c_str();
		}

		// ------------------------------------------------------------------------------------------- stock
		std::int32_t CountIn(const StockMap& m, const std::string& id, std::int32_t star)
		{
			return star <= 0 ? State::Total(m, id) : State::Count(m, id, star);
		}
		std::int32_t GetStock(Tag*, Str id, std::int32_t star)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return CountIn(st.stock, S(id), star);
		}
		std::int32_t GetDishStock(Tag*, Str id, std::int32_t star)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return CountIn(st.dishes, S(id), star);
		}
		void AddStock(Tag*, Str id, std::int32_t star, std::int32_t count)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			{
				std::scoped_lock l(st.lock);
				if (!cat->FindItem(S(id))) {
					logger::warn("AddStock: unknown item '{}'", S(id));
					return;
				}
				if (count >= 0) Rules::AddGathered(*cat, st, S(id), std::clamp(star, 1, kStars), count);
				else State::Remove(st.stock, S(id), std::clamp(star, 1, kStars), (std::min)(-count, State::Count(st.stock, S(id), std::clamp(star, 1, kStars))));
				State::Prune(st.stock);
				st.Touch();
			}
			Changed();
		}
		bool RemoveStock(Tag*, Str id, std::int32_t star, std::int32_t count)
		{
			auto& st = State::Get();
			bool  ok;
			{
				std::scoped_lock l(st.lock);
				ok = State::Remove(st.stock, S(id), star, count);
				State::Prune(st.stock);
				if (ok) st.Touch();
			}
			if (ok) Changed();
			return ok;
		}
		void AddDishStock(Tag*, Str id, std::int32_t star, std::int32_t count)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			{
				std::scoped_lock l(st.lock);
				if (!cat->FindDish(S(id)) && !cat->FindItem(S(id))) {
					logger::warn("AddDishStock: unknown dish '{}'", S(id));
					return;
				}
				int s = std::clamp(star, 1, kStars);
				if (count >= 0) State::Add(st.dishes, S(id), s, count);
				else State::Remove(st.dishes, S(id), s, (std::min)(-count, State::Count(st.dishes, S(id), s)));
				State::Prune(st.dishes);
				st.Touch();
			}
			Changed();
		}
		bool RemoveDishStock(Tag*, Str id, std::int32_t star, std::int32_t count)
		{
			auto& st = State::Get();
			bool  ok;
			{
				std::scoped_lock l(st.lock);
				ok = State::Remove(st.dishes, S(id), star, count);
				State::Prune(st.dishes);
				if (ok) st.Touch();
			}
			if (ok) Changed();
			return ok;
		}
		bool         HasStorageRoom(Tag*, Str id, std::int32_t count) { return Gather::HasStorageRoom(S(id), count); }
		std::int32_t MoveSatchelToStores(Tag*)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			int   n;
			{
				std::scoped_lock l(st.lock);
				n = Rules::MoveSatchelToStores(*cat, st);
			}
			Changed();
			return n;
		}
		std::int32_t GetSatchelCount(Tag*)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return Rules::SatchelUsed(st);
		}
		Str  GetItemName(Tag*, Str id) { return Data::Get()->ItemName(S(id)).c_str(); }
		bool StoreVanillaItems(Tag*, RE::TESObjectREFR* from)
		{
			if (!from) return false;
			auto handle = from->CreateRefHandle();
			SafeTask("papyrus", [handle] {
				auto ref = handle.get();
				if (!ref) return;
				std::string msg;
				{
					auto  cat = Data::Get();
					auto& st = State::Get();
					std::scoped_lock l(st.lock);
					Rules::StoreVanillaItems(*cat, st, ref.get(), msg);
				}
				Game::Notify(msg);
				UI::RefreshIfOpen();
			});
			return true;
		}
		// own forest goods (berries, mushrooms, meat, hides, fish, soils, seed pouches) from the inventory into the stock
		bool StoreForestItems(Tag*, RE::TESObjectREFR* from)
		{
			if (!from) return false;
			auto handle = from->CreateRefHandle();
			SafeTask("papyrus forest store", [handle] {
				auto ref = handle.get();
				if (!ref) return;
				auto msg = Forest::StoreOwnItems(ref.get());
				if (!msg.empty()) Game::Notify(msg);
				UI::RefreshIfOpen();
			});
			return true;
		}

		// debug (farm test loop): buy an animal without gold (stable must be built), simulate n farm days
		Str DebugBuyAnimal(Tag*, Str id)
		{
			auto r = Husbandry::Buy(Lower(S(id)), true);
			std::string msg;
			for (auto& m : r.value("messages", json::array()))
				if (m.is_string()) msg += (msg.empty() ? "" : " ") + m.get<std::string>();
			return msg.c_str();
		}
		Str DebugFarmDays(Tag*, std::int32_t days) { return Husbandry::DebugDays(days).c_str(); }
		// 11.12.2026 husbandry block: add an animal at once (genes e.g. "QQ YY RR aa ss", "" = random; grade 0 = random), force the drover
		// 15.12.2026 test hooks: a running cooking job at a kitchen station (fire + grill food) and the warming table fire
		bool DebugKitchenJob(Tag*, Str recipe, std::int32_t minutes)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			auto d = cat->FindDish(S(recipe));
			if (!d) return false;
			std::uint32_t id = 0;
			for (auto& e : st.aging) id = (std::max)(id, e.job);
			st.aging.push_back({ d->id, d->outputId, d->outputIsDish, 1, 1, d->station, Game::GameHours() + minutes / 60.0, id + 1 });
			return true;
		}
		void DebugWarmFire(Tag*, bool on) { Kitchen::DebugSetFire(on, Game::GameHours()); }
		// 15.12. playthrough test hooks: the same JSON requests the ledger / cooking views send
		std::string DebugLedger(Tag*, Str req)
		{
			if (!TestMenu::Enabled()) return std::string("{\"ok\":false,\"error\":\"test functions are off (DeliciousTest.ini TestMenu=1)\"}");   // 15.12.2026 release
			try {
				auto j = json::parse(std::string(req.c_str()));
				if (j.value("op", "") == "spoilage_age") {   // 15.12.2026 test hook: age stored batches
					auto& st = State::Get();
					std::scoped_lock l(st.lock);
					Spoil::DebugAge(st, j.value("hours", 0.0));
					return std::string("{\"ok\":true}");
				}
				if (j.value("op", "") == "staff_applicants") {   // 15.12.2026 test hook: put people into the dining room as applicants
					std::vector<std::string> ids;
					for (auto& x : j.value("ids", json::array())) if (x.is_string()) ids.push_back(x.get<std::string>());
					auto& st = State::Get();
					std::scoped_lock l(st.lock);
					Staff::DebugApplicants(ids);
					return std::string("{\"ok\":true}");
				}
				if (j.value("op", "") == "carry_test") {   // 15.12.2026 test hook: carry pose + model at a hand node
					SKSE::GetTaskInterface()->AddTask([j]() {
						try {
							RE::Actor* a = j.value("player", false) ? RE::PlayerCharacter::GetSingleton() :
								RE::TESForm::LookupByID<RE::Actor>(static_cast<RE::FormID>(std::stoul(j.value("ref", std::string("0")), nullptr, 0)));
							if (!a) return;
							if (j.value("detach", false)) { Carry::Detach(a); Carry::Pose(a, "OffsetStop"); return; }
							std::string model = j.value("model", std::string());
							if (model.empty() && j.contains("dish")) model = Carry::ModelOf(Kitchen::FoodBase(j.value("dish", std::string())));
							if (model.empty()) model = Carry::ModelOf(Kitchen::VesselBase(j.value("shape", std::string("plate")), j.value("mat", std::string())));
							Carry::Spot s;
							auto v = [&](const char* k, RE::NiPoint3& o) { if (j.contains(k) && j[k].is_array() && j[k].size() == 3) o = { j[k][0].get<float>(), j[k][1].get<float>(), j[k][2].get<float>() }; };
							v("pos", s.pos); v("rot", s.rotDeg); s.scale = j.value("scale", 1.0f);
							bool ok = false;
							if (j.value("set", false)) {   // plate + food + cup like a server carries it
								std::vector<Carry::Part> parts{ { Carry::ModelOf(Kitchen::VesselBase(j.value("shape", std::string("flat")), j.value("mat", std::string("clay")))), {} } };
								if (j.contains("dish")) parts.push_back({ Carry::ModelOf(Kitchen::FoodBase(j.value("dish", std::string()))), {} });
								if (j.contains("cupmat")) parts.push_back({ Carry::ModelOf(Kitchen::VesselBase("cup", j.value("cupmat", std::string()))), { 0.0f, 19.0f, 0.0f } });
								ok = Carry::AttachSet(a, parts, j.value("node", std::string("NPC R Hand [RHnd]")));
							} else ok = Carry::Attach(a, model, j.value("node", std::string("NPC R Hand [RHnd]")), s);
							bool po = Carry::Pose(a, j.value("anim", std::string("OffsetCarryMQ201DrinkTray")).c_str());
							logger::info("carry test: {} model {} attached {} pose {}", a->GetDisplayFullName(), model, ok, po);
							auto h = a->CreateRefHandle();
							std::thread([h]() {
								std::this_thread::sleep_for(std::chrono::milliseconds(1500));
								SKSE::GetTaskInterface()->AddTask([h]() {
									auto a2 = h.get();
									auto ac = a2 ? a2->As<RE::Actor>() : nullptr;
									if (!ac) return;
									std::string nodes;
									if (auto root = ac->Get3D(false)) {
										std::function<void(RE::NiAVObject*, int)> w = [&](RE::NiAVObject* o, int d) {
											if (!o) return;
											std::string nm = o->name.c_str() ? o->name.c_str() : "";
											std::string low = nm; for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
											std::string pn = o->parent && o->parent->name.c_str() ? o->parent->name.c_str() : "";
											if (d <= 1 || pn.find("Hand") != std::string::npos || low.find("tray") != std::string::npos || low.find("goblet") != std::string::npos || low.find("anim") != std::string::npos || low.find(".nif") != std::string::npos) {
												nodes += nm + "(" + (o->parent && o->parent->name.c_str() ? o->parent->name.c_str() : "") + ") ";
											}
											if (auto n = o->AsNode()) for (auto& c : n->GetChildren()) w(c.get(), d + 1);
										};
										w(root, 0);
									}
									logger::info("carry test nodes: {}", nodes);
									logger::info("carry test hidden: {}", Carry::HideVanillaProps(ac));
								});
							}).detach();
						} catch (const std::exception& e) { logger::warn("carry test failed: {}", e.what()); }
					});
					return std::string("{\"ok\":true}");
				}
				if (j.value("op", "") == "staff_hire") {   // 15.12.2026 test hook: same call as the "You're hired." dialogue line
					auto& st = State::Get();
					std::scoped_lock l(st.lock);
					return json{ { "msg", Staff::Hire(st, j.value("id", "")) } }.dump();
				}
				auto res = Restaurant::LedgerAction(j);
				return res.dump();
			} catch (const std::exception& e) { return std::string("{\"error\":\"") + e.what() + "\"}"; }
		}
		std::string DebugCookInit(Tag*, Str station) { try { return Cooking::BuildInit(S(station), "").dump(); } catch (const std::exception& e) { return e.what(); } }
		std::string DebugLedgerState(Tag*) { try { return Restaurant::BuildLedgerState().dump(); } catch (const std::exception& e) { return e.what(); } }
		std::string DebugCook(Tag*, Str station, Str req)
		{
			try {
				bool ok = false;
				auto res = Cooking::Cook(Cooking::ParseRequest(json::parse(std::string(req.c_str()))), S(station), ok);
				res["_ok"] = ok;
				return res.dump();
			} catch (const std::exception& e) { return std::string("{\"error\":\"") + e.what() + "\"}"; }
		}
		Str DebugFarmAdd(Tag*, Str type, Str sex, std::int32_t grade, Str genes) { return Husbandry::DebugAdd(S(type), S(sex), grade, genes.empty() ? std::string{} : std::string(genes.c_str())).c_str(); }
		Str DebugFarmDrover(Tag*, bool on) { return Husbandry::DebugDrover(on).c_str(); }

		// ------------------------------------------------------------------------------------------- skills
		std::int32_t GetSkillLevel(Tag*, Str skill)
		{
			auto k = Sk(skill);
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return k ? st.Level(*k) : 0;
		}
		float GetSkillXP(Tag*, Str skill)
		{
			auto k = Sk(skill);
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return k ? static_cast<float>(st.SkillOf(*k).xp) : 0.0f;
		}
		float GetSkillXPToNext(Tag*, Str skill)
		{
			auto k = Sk(skill);
			auto cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return k ? static_cast<float>(Rules::XpToNext(*cat, *k, st.Level(*k))) : 0.0f;
		}
		void AddSkillXP(Tag*, Str skill, float xp)
		{
			auto k = Sk(skill);
			if (!k) return;
			{
				auto  cat = Data::Get();
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				Rules::AddXP(*cat, st, *k, xp, Config::Get().notifications);
			}
			Changed();
		}
		void SetSkillLevel(Tag*, Str skill, std::int32_t level)
		{
			auto k = Sk(skill);
			if (!k) return;
			{
				auto  cat = Data::Get();
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				Rules::SetLevel(*cat, st, *k, level);
			}
			Changed();
		}

		// ------------------------------------------------------------------------------------------- reputation
		float GetReputation(Tag*)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return static_cast<float>(st.reputation);
		}
		float GetLifetimeReputation(Tag*)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return static_cast<float>(st.lifetimeReputation);
		}
		void AddReputation(Tag*, float amount)
		{
			{
				auto  cat = Data::Get();
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				Rules::AddReputation(*cat, st, amount, Config::Get().notifications);
			}
			Changed();
		}
		bool SpendReputation(Tag*, float amount)
		{
			bool ok;
			{
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				ok = Rules::SpendReputation(st, amount);
			}
			if (ok) Changed();
			return ok;
		}
		std::int32_t GetRenownRank(Tag*)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return Rules::RenownRank(*cat, st);
		}
		Str GetRenownName(Tag*)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return Rules::RenownName(*cat, Rules::RenownRank(*cat, st)).c_str();
		}
		void AddGoldEarned(Tag*, std::int32_t gold)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			st.stats.goldEarned += gold;
			st.Touch();
		}
		std::int32_t GetGoldEarned(Tag*)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return static_cast<std::int32_t>((std::min)(st.stats.goldEarned, static_cast<std::int64_t>(INT32_MAX)));
		}

		// ------------------------------------------------------------------------------------------- recipes / upgrades
		void UnlockRecipe(Tag*, Str id)
		{
			auto cat = Data::Get();
			auto d = cat->FindDish(S(id));
			if (!d) {
				logger::warn("UnlockRecipe: unknown recipe '{}'", S(id));
				return;
			}
			bool fresh;
			{
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				fresh = st.recipesUnlocked.insert(d->id).second;
				st.Touch();
			}
			if (fresh) Game::Notify(std::format("New recipe learned: {}", d->name));
			Changed();
		}
		bool IsRecipeUnlocked(Tag*, Str id)
		{
			auto cat = Data::Get();
			auto d = cat->FindDish(S(id));
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return d && Rules::RecipeKnown(st, *d);
		}
		bool CanCookRecipe(Tag*, Str id)
		{
			auto cat = Data::Get();
			auto d = cat->FindDish(S(id));
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			if (!d) return false;
			auto fx = Rules::ComputeEffects(*cat, st);
			return Rules::RecipeLockReason(*cat, st, fx, *d, {}).empty();
		}
		bool HasUpgrade(Tag*, Str id)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return st.upgrades.contains(S(id));
		}
		Str GetUpgradeBlockReason(Tag*, Str id)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			auto u = cat->FindUpgrade(S(id));
			if (!u) return "Unknown upgrade.";
			auto fx = Rules::ComputeEffects(*cat, st);
			return Rules::UpgradeBlockReason(*cat, st, *u, fx, true).c_str();
		}
		Str PurchaseUpgrade(Tag*, Str id)
		{
			std::string msg;
			{
				auto  cat = Data::Get();
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				Rules::Purchase(*cat, st, S(id), msg);
			}
			Changed();
			return msg.c_str();
		}
		void GrantUpgrade(Tag*, Str id)
		{
			auto cat = Data::Get();
			if (!cat->FindUpgrade(S(id))) {
				logger::warn("GrantUpgrade: unknown upgrade '{}'", S(id));
				return;
			}
			{
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				Rules::Grant(st, S(id));
			}
			Changed();
		}
		float GetEffect(Tag*, Str key)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			auto fx = Rules::ComputeEffects(*cat, st);
			auto k = S(key);
			if (k == "axeTier") return static_cast<float>(fx.axeTier);
			if (k == "axeDamage") return static_cast<float>(fx.axeDamage);
			if (k == "batchMax") return static_cast<float>(fx.batchMax);
			if (k == "houseStage") return static_cast<float>(fx.houseStage);
			if (k == "zonesUnlocked") return static_cast<float>(fx.zonesUnlocked);
			if (k == "regenDays") return static_cast<float>(fx.regenDays);
			auto it = fx.numbers.find(k);
			return it != fx.numbers.end() ? static_cast<float>(it->second) : 0.0f;
		}
		std::int32_t GetAxeTier(Tag*)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return Rules::ComputeEffects(*cat, st).axeTier;
		}
		bool HasUnlock(Tag*, Str key)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			auto fx = Rules::ComputeEffects(*cat, st);
			return fx.unlocks.contains(S(key)) || fx.enables.contains(S(key)) || fx.stations.contains(S(key));
		}

		// ------------------------------------------------------------------------------------------- menu
		bool OpenCookingMenu(Tag*, Str station)
		{
			if (UI::Open(S(station))) return true;
			Game::Notify("The cooking menu needs Prisma UI or Magelight UI.");
			return false;
		}
		bool         IsCookingMenuOpen(Tag*) { return UI::IsOpen(); }
		std::int32_t CollectAging(Tag*)
		{
			std::vector<std::string> msgs;
			int n;
			{
				auto  cat = Data::Get();
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				n = Cooking::CollectAging(*cat, st, -1, &msgs, "-");
			}
			for (auto& m : msgs) Game::Notify(m);
			Changed();
			return n;
		}

		// 19.12. test: let the given game hours pass for everything ageing in the cellar (like the SKSE menu button, but partial)
		std::int32_t DebugAgeHours(Tag*, float h)
		{
			std::int32_t n = 0;
			{
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				for (auto& a : st.aging) { a.readyAt -= h; ++n; }
				st.Touch();
			}
			Changed();
			return n;
		}

		// ------------------------------------------------------------------------------------------- forest
		std::int32_t GetZone(Tag*, RE::TESObjectREFR* ref) { return Config::ZoneOf(ref); }
		bool         IsNightForest(Tag*, RE::TESObjectREFR* ref) { return Config::IsNightForest(ref); }
		bool         IsInForest(Tag*, RE::TESObjectREFR* ref) { return Config::IsInForest(ref); }
		bool         IsNight(Tag*)
		{
			auto cat = Data::Get();
			return Game::IsNightHour(cat->gather.nightStart, cat->gather.nightEnd);
		}
		Str Gather(Tag*, Str skill, Str item, std::int32_t count, std::int32_t zone, bool night, float extraMu, float skillXp, float forestXp)
		{
			auto k = Sk(skill);
			if (!k) return "";
			auto r = Gather::GatherItem(*k, S(item), count, zone, night, extraMu, skillXp, forestXp);
			UI::RefreshIfOpen();
			return r.c_str();
		}
		Str HarvestForageNode(Tag*, Str node, std::int32_t zone, bool night)
		{
			auto r = Gather::HarvestForageNode(S(node), zone, night);
			UI::RefreshIfOpen();
			return r.c_str();
		}
		bool CanFellTree(Tag*, Str wood)
		{
			std::string reason;
			return Gather::CanFell(S(wood), reason);
		}
		Str GetFellBlockReason(Tag*, Str wood)
		{
			std::string reason;
			Gather::CanFell(S(wood), reason);
			return reason.c_str();
		}
		float        GetAxeHitDamage(Tag*) { return static_cast<float>(Gather::AxeHitDamage()); }
		float        GetTreeHP(Tag*, Str wood) { return static_cast<float>(Gather::TreeHP(S(wood))); }
		std::int32_t GetTreeHitsNeeded(Tag*, Str wood) { return Gather::TreeHitsNeeded(S(wood)); }
		Str          FellTree(Tag*, Str wood, std::int32_t zone, bool night)
		{
			auto r = Gather::FellTree(S(wood), zone, night);
			UI::RefreshIfOpen();
			return r.c_str();
		}
		Str   PickFish(Tag*, Str water, std::int32_t zone, bool night) { return Gather::PickFish(S(water), zone, night).c_str(); }
		// water "any" = river + pond species; minRarity "" / "rare" / "epic" / "legendary" (legendary fishing spots)
		Str   PickFishEx(Tag*, Str water, std::int32_t zone, bool night, Str minRarity) { return Gather::PickFishEx(S(water), zone, night, S(minRarity)).c_str(); }
		float GetFishCatchChance(Tag*, Str species) { return static_cast<float>(Gather::FishCatchChance(S(species))); }
		Str   LandFish(Tag*, Str species, std::int32_t zone, bool night)
		{
			auto r = Gather::LandFish(S(species), zone, night);
			UI::RefreshIfOpen();
			return r.c_str();
		}
		Str GetFishName(Tag*, Str species)
		{
			auto cat = Data::Get();
			auto it = cat->fish.find(S(species));
			return it != cat->fish.end() ? it->second.name.c_str() : "";
		}
		// block 6: one species per fishing spot (DIS_FishSpot: OnLoad -> FishSpotAppear, OnActivate -> FishSpotTry)
		Str FishSpotAppear(Tag*, RE::TESObjectREFR* spot, Str water, bool legendary)
		{
			static thread_local std::string keep;
			keep = Gather::FishSpotSpecies(spot, S(water), legendary);
			return keep.c_str();
		}
		std::int32_t FishSpotTry(Tag*, RE::TESObjectREFR* spot, Str water, bool legendary)
		{
			std::string msg;
			int r = Gather::FishSpotTry(spot, S(water), legendary, msg);
			if (!msg.empty()) Game::Notify(msg);
			UI::RefreshIfOpen();
			return r;
		}
		void FishSpotGone(Tag*, RE::TESObjectREFR* spot) { Gather::FishSpotGone(spot); }
		std::int32_t RollSpotCatches(Tag*) { return Gather::RollSpotCatches(); }
		bool         RollSpotFlees(Tag*) { return Gather::SpotFleesOnMiss(); }
		Str          ButcherAnimal(Tag*, Str animal, std::int32_t zone, bool night, bool cleanKill)
		{
			auto r = Gather::ButcherAnimal(S(animal), zone, night, cleanKill);
			UI::RefreshIfOpen();
			return r.c_str();
		}
		Str   GetObstacleBlockReason(Tag*, Str id) { return Gather::ObstacleBlockReason(S(id)).c_str(); }
		float GetObstacleHitDamage(Tag*, Str id) { return static_cast<float>(Gather::ObstacleHitDamage(S(id))); }
		float GetObstacleProgress(Tag*, Str id) { return static_cast<float>(Gather::ObstacleProgress(S(id))); }
		Str   HitObstacle(Tag*, Str id, float damage) { return Gather::HitObstacle(S(id), damage).c_str(); }
		bool  IsObstacleCleared(Tag*, Str id)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return st.upgrades.contains(S(id));
		}

		// ------------------------------------------------------------------------------------------- garden
		std::string Text(const json& r)
		{
			std::string out;
			for (auto& m : r.value("messages", json::array()))
				if (m.is_string()) out += (out.empty() ? "" : " ") + m.get<std::string>();
			return out;
		}
		Str AfterGarden(const json& r)
		{
			double minutes = r.value("minutes", 0.0);
			(void)minutes;
			UI::RefreshIfOpen();
			GardenUI::RefreshIfOpen();
			GardenUI::UpdateHud();
			return Text(r).c_str();
		}
		bool OpenGardenMenu(Tag*, Str mode)
		{
			if (S(mode) == "compost") {  // compost heap: take a portion along to a bed / put it back; menu only when there is none
				auto m = Garden::ToggleCarryFertiliser();
				if (!m.empty()) {
					Game::Notify(m);
					GardenUI::UpdateHud();
					return true;
				}
			}
			if (GardenUI::Open(S(mode))) return true;
			Game::Notify("The garden menu needs Prisma UI or Magelight UI.");
			return false;
		}
		bool IsGardenMenuOpen(Tag*) { return GardenUI::IsOpen(); }
		bool GardenActivate(Tag*, RE::TESObjectREFR* ref)
		{
			std::string area;
			int         idx = -1;
			if (!Garden::PlotOfRef(ref, area, idx)) return false;
			// direct work at the bed first: carried fertiliser, harvest, water - the menu only for everything else
			if (auto fert = Garden::CarriedFertiliser(); !fert.empty()) {
				auto r = Garden::Fertilise(area, idx, fert);
				if (r.value("ok", false)) Garden::ClearCarriedFertiliser();
				Game::Notify(Text(r));
				AfterGarden(r);
				return true;
			}
			// runde 4 (user): weeds are pulled directly on activation (like watering), then the usual quick work follows
			bool weeded = false;
			if (Garden::HasWeeds(area, idx)) {
				auto r = Garden::Cure(area, idx, "weeds");
				if (r.value("ok", false)) {
					weeded = true;
					Game::Notify("You pulled the weeds.");
					AfterGarden(r);
				}
			}
			auto q = Garden::QuickState(area, idx);
			if (q == "harvest" || q == "water") {
				auto r = q == "harvest" ? Garden::Harvest(area, idx) : Garden::Water(area, idx);
				Game::Notify(Text(r));
				AfterGarden(r);
				return true;
			}
			if (weeded) return true;
			if (q == "dry") {
				Game::Notify("Your watering can is empty. Fill it at the well or at a rain barrel.");
				return true;
			}
			if (GardenUI::Open("plots", area, idx)) return true;
			Game::Notify("The garden menu needs Prisma UI or Magelight UI.");
			return false;
		}
		void GardenPlotLoaded(Tag*, RE::TESObjectREFR* ref) { Garden::SyncPlotRef(ref); }
		void FishSpotLoaded(Tag*, RE::TESObjectREFR* ref) { Story::FishSpotLoaded(ref); }
		void GardenSync(Tag*) { Garden::QueueSync(); }
		Str  GardenRefillCan(Tag*)
		{
			auto r = Garden::RefillCan();
			GardenUI::UpdateHud();
			GardenUI::RefreshIfOpen();
			return r.c_str();
		}
		float GetGardenWater(Tag*) { return static_cast<float>(Garden::CanWater()); }
		// 14.12.2026: well / rain barrel / pond - watering can and water bucket in one go
		Str  GardenWaterSource(Tag*, RE::TESObjectREFR* src)
		{
			auto r = Water::FromSource(src);
			GardenUI::UpdateHud();
			GardenUI::RefreshIfOpen();
			return r.c_str();
		}
		Str   GardenPlant(Tag*, Str area, std::int32_t plot, Str crop, std::int32_t star, std::int32_t plants, Str fertiliser)
		{
			return AfterGarden(Garden::Plant(S(area), { plot }, S(crop), star, plants, S(fertiliser)));
		}
		Str GardenHarvest(Tag*, Str area, std::int32_t plot) { return AfterGarden(Garden::Harvest(S(area), plot)); }
		// garden block 2 (bed slots): plant / harvest / clear one slot (slot -1 = every free / ripe slot, the whole bed)
		Str GardenPlantSlot(Tag*, Str area, std::int32_t plot, std::int32_t slot, Str crop, std::int32_t star)
		{
			return AfterGarden(Garden::PlantSlot(S(area), plot, slot, S(crop), star));
		}
		Str GardenHarvestSlot(Tag*, Str area, std::int32_t plot, std::int32_t slot) { return AfterGarden(Garden::Harvest(S(area), plot, slot)); }
		Str GardenClearSlot(Tag*, Str area, std::int32_t plot, std::int32_t slot) { return AfterGarden(Garden::Clear(S(area), plot, slot)); }
		Str GardenWater(Tag*, Str area, std::int32_t plot) { return AfterGarden(Garden::Water(S(area), plot)); }
		Str GardenCure(Tag*, Str area, std::int32_t plot, Str problem) { return AfterGarden(Garden::Cure(S(area), plot, S(problem))); }
		Str GardenFertilise(Tag*, Str area, std::int32_t plot, Str fert) { return AfterGarden(Garden::Fertilise(S(area), plot, S(fert))); }
		Str GardenClear(Tag*, Str area, std::int32_t plot) { return AfterGarden(Garden::Clear(S(area), plot)); }
		Str GardenMakeSeeds(Tag*, Str crop, std::int32_t star, std::int32_t batches) { return AfterGarden(Garden::MakeSeeds(S(crop), star, batches)); }
		Str GardenMakeCompost(Tag*, Str source, std::int32_t batches) { return AfterGarden(Garden::MakeCompost(S(source), batches)); }
		Str GetGardenPlotInfo(Tag*, Str area, std::int32_t plot)
		{
			auto st = Garden::BuildState();
			std::string out;
			for (auto& p : st["plots"]) {
				if (p.value("area", "") != S(area) || p.value("index", -1) != plot) continue;
				if (p.value("locked", false)) return "locked";
				std::string probs;
				if (p.contains("problems"))
					for (auto& x : p["problems"]) probs += " " + x.value("id", "");
				if (p.value("slotted", false)) {  // garden block 2: one entry per slot
					out = std::format("moisture {:.0f}%{}:", p.value("moisture", 0.0) * 100.0, probs.empty() ? "" : " problems:" + probs);
					for (auto& s : p["slots"]) {
						int k = s.value("slot", 0) + 1;
						if (s.contains("partOf")) out += std::format(" [{}=part of {}]", k, s.value("partOf", 0) + 1);
						else if (!s.contains("crop")) out += std::format(" [{} free]", k);
						else
							out += std::format(" [{} {} {}* x{}/{} {} {:.0f}% h{}{}{}]", k, s.value("crop", ""), s.value("seedStar", 1), s.value("plants", 0), s.value("plantsStart", 0),
								s.value("stage", ""), s.value("progress", 0.0) * 100.0, s.value("harvestsDone", 0), s.value("dormant", false) ? " resting" : "",
								s.value("fertiliser", "").empty() ? "" : " fert");
					}
					return out.c_str();
				}
				if (!p.contains("crop")) return "empty";
				out = std::format("{} {}* x{}/{} {} {:.0f}% moisture {:.0f}% mu {:.2f}{}{}", p.value("crop", ""), p.value("seedStar", 1), p.value("plants", 0),
					p.value("plantsStart", 0), p.value("stage", ""), p.value("progress", 0.0) * 100.0, p.value("moisture", 0.0) * 100.0, p.value("mu", 0.0),
					p.value("fertiliser", "").empty() ? "" : " fertilised", probs.empty() ? "" : " problems:" + probs);
				return out.c_str();
			}
			return "no such plot";
		}
		// test helper: lets hours pass for all plots (watered = soil kept moist the whole time)
		Str GardenDebugGrow(Tag*, float hours, bool watered)
		{
			auto r = Garden::DebugGrow(hours, watered);
			Garden::QueueSync();
			GardenUI::RefreshIfOpen();
			return r.c_str();
		}
		Str GardenDebugSetSlot(Tag*, Str area, std::int32_t plot, std::int32_t slot, float progress)
		{
			auto r = Garden::DebugSetPlot(S(area), plot, progress, false, slot);
			Garden::QueueSync();
			GardenUI::RefreshIfOpen();
			return r.c_str();
		}
		Str GardenDebugLegacyPlot(Tag*, Str area, std::int32_t plot, Str crop, std::int32_t plants, float progress, Str border)
		{
			auto r = Garden::DebugLegacyPlot(S(area), plot, S(crop), plants, progress, S(border));
			Garden::QueueSync();
			GardenUI::RefreshIfOpen();
			return r.c_str();
		}
		Str GardenDebugLegacyBed(Tag*, std::int32_t plot, Str crop, std::int32_t plants, float progress)
		{
			auto r = Garden::DebugLegacyBed(plot, S(crop), plants, progress);
			Garden::QueueSync();
			GardenUI::RefreshIfOpen();
			return r.c_str();
		}
		Str GardenDebugSetPlot(Tag*, Str area, std::int32_t plot, float progress, bool build)
		{
			auto r = Garden::DebugSetPlot(S(area), plot, progress, build);
			Garden::QueueSync();
			GardenUI::RefreshIfOpen();
			return r.c_str();
		}
		void GardenDebugAddProblem(Tag*, Str area, std::int32_t plot, Str problem)
		{
			{
				auto  cat = Data::Get();
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				auto it = st.plots.find(Garden::Key(S(area), plot));
				if (it == st.plots.end() || !Garden::PlotHasCrop(it->second) || !cat->garden.FindProblem(S(problem))) return;
				it->second.problemSince[S(problem)] = Game::GameHours();
				st.Touch();
			}
			Garden::QueueSync();
			GardenUI::RefreshIfOpen();
		}

		void Notify(Tag*, Str text)
		{
			if (!Config::Get().notifications) return;
			auto t = Text(text);
			// all current script messages are gameplay messages; a "Delicious:" / "RSF:" prefix marks a system/debug message
			if (t.starts_with("Delicious:") || t.starts_with("RSF:")) Game::NotifySystem(t);
			else Game::Notify(t);
		}
		void NotifySystem(Tag*, Str text)
		{
			if (Config::Get().notifications) Game::NotifySystem(Text(text));
		}
		// interface settings (normally the SKSE Menu Framework page "Delicious > Interface"; these are for tests / own scripts)
		void UISetPreview(Tag*, bool on) { UISettings::SetPreview(on); }
		void UISetSystemMessages(Tag*, bool on)
		{
			auto s = UISettings::Get();
			s.systemMessages = on;
			UISettings::Set(s, true);
		}
		void UISetSlot(Tag*, float x, float y, float scale)
		{
			auto s = UISettings::Get();
			s.slot = { x, y, scale };
			UISettings::Set(s, true);
		}
		void UISetIndividual(Tag*, bool on)
		{
			auto s = UISettings::Get();
			s.individual = on;
			UISettings::Set(s, true);  // first switch-on initialises the own places from the shared spot
		}
		void UISetWidget(Tag*, Str widget, float x, float y, float scale)
		{
			auto s = UISettings::Get();
			if (!s.individualSet) UISettings::InitIndividualFromShared(s);
			auto w = S(widget);
			UISettings::Slot p{ x, y, scale };
			if (w == "cor" || w == "corruption") s.cor = p;
			else if (w == "garden") s.garden = p;
			else if (w == "carry") s.carry = p;
			else return;
			UISettings::Set(s, true);
		}
		void UISetToast(Tag*, float x, float y, float scale)
		{
			auto s = UISettings::Get();
			s.toast.x = x;
			s.toast.y = y;
			s.toast.scale = scale;
			UISettings::Set(s, true);
		}
		void UITestToasts(Tag*) { Toast::SamplePush(); }
		// ---- forest economy, phase A (nodes.cpp, processing.cpp)
		Str StrikeNode(Tag*, RE::TESObjectREFR* node, Str tool, std::int32_t tier, bool power) { return Nodes::DebugStrike(node, S(tool), tier, power).c_str(); }
		void SetToolTier(Tag*, Str tool, std::int32_t tier) { Nodes::SetToolOverride(S(tool), tier); }
		Str NodeInfo(Tag*, RE::TESObjectREFR* node) { return Nodes::Describe(node).c_str(); }
		// ---- phase B: real tools
		Str ToolInfo(Tag*, RE::TESForm* weapon) { return Nodes::ToolInfo(weapon).c_str(); }
		std::int32_t BestToolTier(Tag*, Str kind) { return Nodes::BestOwnedTier(S(kind)); }
		Str GiveStarterTools(Tag*, bool force)
		{
			{
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				if (!force && st.flags.value("starterTools", false)) return "Starter tools were already given in this save.";
			}
			SafeTask("starter tools", [force]() { Nodes::GiveStarterTools(force); });
			return "Starter tools queued.";
		}
		Str ProcessingAdd(Tag*, Str station, Str recipe, std::int32_t qty)
		{
			auto r = Processing::AddOrder(S(station), S(recipe), qty);
			std::string m;
			for (auto& x : r.value("messages", json::array())) m += (m.empty() ? "" : " ") + x.get<std::string>();
			return m.c_str();
		}
		Str ProcessingCancel(Tag*, Str station, std::int32_t uid)
		{
			auto r = Processing::CancelOrder(S(station), uid);
			std::string m;
			for (auto& x : r.value("messages", json::array())) m += (m.empty() ? "" : " ") + x.get<std::string>();
			return m.c_str();
		}
		void CloseGardenMenu(Tag*) { GardenUI::Close(); }
		Str ProcessingStatus(Tag*, Str station) { return Processing::Status(S(station)).c_str(); }
		Str ProcessingDebugAdvance(Tag*, float hours) { return Processing::DebugAdvance(hours).c_str(); }
		std::int32_t LeatherNeeded(Tag*)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return Rules::LeatherStillNeeded(*cat, st);
		}
		Str StoreInfo(Tag*, Str id)
		{
			auto  cat = Data::Get();
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			auto fx = Rules::ComputeEffects(*cat, st);
			auto i = S(id);
			return std::format("{} {}/{} ({})", i, Rules::StoreUsed(*cat, st, i), Rules::StoreCapacity(fx, *cat, i), Rules::StoreName(Rules::StoreOf(*cat, i))).c_str();
		}

		bool ReloadData(Tag*)
		{
			bool ok = Data::Load();
			Game::NotifySystem(ok ? "Delicious: data reloaded." : "Delicious: data reload had errors - see DeliciousCore.log.");
			Changed();
			return ok;
		}
	}

	bool Register(VM* vm)
	{
		constexpr auto C = "DIS"sv;
		if (TestMenu::NativeAllowed("GetApiVersion")) vm->RegisterFunction("GetApiVersion"sv, C, GetApiVersion, true);
		if (TestMenu::NativeAllowed("IsDataLoaded")) vm->RegisterFunction("IsDataLoaded"sv, C, IsDataLoaded, true);
		if (TestMenu::NativeAllowed("GetStatusText")) vm->RegisterFunction("GetStatusText"sv, C, GetStatusText);
		if (TestMenu::NativeAllowed("GetStock")) vm->RegisterFunction("GetStock"sv, C, GetStock);
		if (TestMenu::NativeAllowed("GetDishStock")) vm->RegisterFunction("GetDishStock"sv, C, GetDishStock);
		if (TestMenu::NativeAllowed("AddStock")) vm->RegisterFunction("AddStock"sv, C, AddStock);
		if (TestMenu::NativeAllowed("RemoveStock")) vm->RegisterFunction("RemoveStock"sv, C, RemoveStock);
		if (TestMenu::NativeAllowed("AddDishStock")) vm->RegisterFunction("AddDishStock"sv, C, AddDishStock);
		if (TestMenu::NativeAllowed("RemoveDishStock")) vm->RegisterFunction("RemoveDishStock"sv, C, RemoveDishStock);
		if (TestMenu::NativeAllowed("HasStorageRoom")) vm->RegisterFunction("HasStorageRoom"sv, C, HasStorageRoom);
		if (TestMenu::NativeAllowed("MoveSatchelToStores")) vm->RegisterFunction("MoveSatchelToStores"sv, C, MoveSatchelToStores);
		if (TestMenu::NativeAllowed("GetSatchelCount")) vm->RegisterFunction("GetSatchelCount"sv, C, GetSatchelCount);
		if (TestMenu::NativeAllowed("GetItemName")) vm->RegisterFunction("GetItemName"sv, C, GetItemName);
		if (TestMenu::NativeAllowed("StoreVanillaItems")) vm->RegisterFunction("StoreVanillaItems"sv, C, StoreVanillaItems);
		if (TestMenu::NativeAllowed("StoreForestItems")) vm->RegisterFunction("StoreForestItems"sv, C, StoreForestItems);
		if (TestMenu::NativeAllowed("DebugBuyAnimal")) vm->RegisterFunction("DebugBuyAnimal"sv, C, DebugBuyAnimal);
		if (TestMenu::NativeAllowed("DebugFarmDays")) vm->RegisterFunction("DebugFarmDays"sv, C, DebugFarmDays);
		if (TestMenu::NativeAllowed("DebugFarmAdd")) vm->RegisterFunction("DebugFarmAdd"sv, C, DebugFarmAdd);
		if (TestMenu::NativeAllowed("DebugKitchenJob")) vm->RegisterFunction("DebugKitchenJob"sv, C, DebugKitchenJob);
		if (TestMenu::NativeAllowed("DebugWarmFire")) vm->RegisterFunction("DebugWarmFire"sv, C, DebugWarmFire);
		if (TestMenu::NativeAllowed("DebugLedger")) vm->RegisterFunction("DebugLedger"sv, C, DebugLedger);
		if (TestMenu::NativeAllowed("DebugLedgerState")) vm->RegisterFunction("DebugLedgerState"sv, C, DebugLedgerState);
		if (TestMenu::NativeAllowed("DebugCook")) vm->RegisterFunction("DebugCook"sv, C, DebugCook);
		if (TestMenu::NativeAllowed("DebugCookInit")) vm->RegisterFunction("DebugCookInit"sv, C, DebugCookInit);
		if (TestMenu::NativeAllowed("DebugFarmDrover")) vm->RegisterFunction("DebugFarmDrover"sv, C, DebugFarmDrover);
		if (TestMenu::NativeAllowed("GetSkillLevel")) vm->RegisterFunction("GetSkillLevel"sv, C, GetSkillLevel);
		if (TestMenu::NativeAllowed("GetSkillXP")) vm->RegisterFunction("GetSkillXP"sv, C, GetSkillXP);
		if (TestMenu::NativeAllowed("GetSkillXPToNext")) vm->RegisterFunction("GetSkillXPToNext"sv, C, GetSkillXPToNext);
		if (TestMenu::NativeAllowed("AddSkillXP")) vm->RegisterFunction("AddSkillXP"sv, C, AddSkillXP);
		if (TestMenu::NativeAllowed("SetSkillLevel")) vm->RegisterFunction("SetSkillLevel"sv, C, SetSkillLevel);
		if (TestMenu::NativeAllowed("GetReputation")) vm->RegisterFunction("GetReputation"sv, C, GetReputation);
		if (TestMenu::NativeAllowed("GetLifetimeReputation")) vm->RegisterFunction("GetLifetimeReputation"sv, C, GetLifetimeReputation);
		if (TestMenu::NativeAllowed("AddReputation")) vm->RegisterFunction("AddReputation"sv, C, AddReputation);
		if (TestMenu::NativeAllowed("SpendReputation")) vm->RegisterFunction("SpendReputation"sv, C, SpendReputation);
		if (TestMenu::NativeAllowed("GetRenownRank")) vm->RegisterFunction("GetRenownRank"sv, C, GetRenownRank);
		if (TestMenu::NativeAllowed("GetRenownName")) vm->RegisterFunction("GetRenownName"sv, C, GetRenownName);
		if (TestMenu::NativeAllowed("AddGoldEarned")) vm->RegisterFunction("AddGoldEarned"sv, C, AddGoldEarned);
		if (TestMenu::NativeAllowed("GetGoldEarned")) vm->RegisterFunction("GetGoldEarned"sv, C, GetGoldEarned);
		if (TestMenu::NativeAllowed("UnlockRecipe")) vm->RegisterFunction("UnlockRecipe"sv, C, UnlockRecipe);
		if (TestMenu::NativeAllowed("IsRecipeUnlocked")) vm->RegisterFunction("IsRecipeUnlocked"sv, C, IsRecipeUnlocked);
		if (TestMenu::NativeAllowed("CanCookRecipe")) vm->RegisterFunction("CanCookRecipe"sv, C, CanCookRecipe);
		if (TestMenu::NativeAllowed("HasUpgrade")) vm->RegisterFunction("HasUpgrade"sv, C, HasUpgrade);
		if (TestMenu::NativeAllowed("GetUpgradeBlockReason")) vm->RegisterFunction("GetUpgradeBlockReason"sv, C, GetUpgradeBlockReason);
		if (TestMenu::NativeAllowed("PurchaseUpgrade")) vm->RegisterFunction("PurchaseUpgrade"sv, C, PurchaseUpgrade);
		if (TestMenu::NativeAllowed("GrantUpgrade")) vm->RegisterFunction("GrantUpgrade"sv, C, GrantUpgrade);
		if (TestMenu::NativeAllowed("GetEffect")) vm->RegisterFunction("GetEffect"sv, C, GetEffect);
		if (TestMenu::NativeAllowed("GetAxeTier")) vm->RegisterFunction("GetAxeTier"sv, C, GetAxeTier);
		if (TestMenu::NativeAllowed("HasUnlock")) vm->RegisterFunction("HasUnlock"sv, C, HasUnlock);
		if (TestMenu::NativeAllowed("OpenCookingMenu")) vm->RegisterFunction("OpenCookingMenu"sv, C, OpenCookingMenu);
		if (TestMenu::NativeAllowed("IsCookingMenuOpen")) vm->RegisterFunction("IsCookingMenuOpen"sv, C, IsCookingMenuOpen);
		if (TestMenu::NativeAllowed("CollectAging")) vm->RegisterFunction("CollectAging"sv, C, CollectAging);
		if (TestMenu::NativeAllowed("DebugAgeHours")) vm->RegisterFunction("DebugAgeHours"sv, C, DebugAgeHours);
		if (TestMenu::NativeAllowed("GetZone")) vm->RegisterFunction("GetZone"sv, C, GetZone);
		if (TestMenu::NativeAllowed("IsNightForest")) vm->RegisterFunction("IsNightForest"sv, C, IsNightForest);
		if (TestMenu::NativeAllowed("IsInForest")) vm->RegisterFunction("IsInForest"sv, C, IsInForest);
		if (TestMenu::NativeAllowed("IsNight")) vm->RegisterFunction("IsNight"sv, C, IsNight);
		if (TestMenu::NativeAllowed("Gather")) vm->RegisterFunction("Gather"sv, C, Gather);
		if (TestMenu::NativeAllowed("HarvestForageNode")) vm->RegisterFunction("HarvestForageNode"sv, C, HarvestForageNode);
		if (TestMenu::NativeAllowed("CanFellTree")) vm->RegisterFunction("CanFellTree"sv, C, CanFellTree);
		if (TestMenu::NativeAllowed("GetFellBlockReason")) vm->RegisterFunction("GetFellBlockReason"sv, C, GetFellBlockReason);
		if (TestMenu::NativeAllowed("GetAxeHitDamage")) vm->RegisterFunction("GetAxeHitDamage"sv, C, GetAxeHitDamage);
		if (TestMenu::NativeAllowed("GetTreeHP")) vm->RegisterFunction("GetTreeHP"sv, C, GetTreeHP);
		if (TestMenu::NativeAllowed("GetTreeHitsNeeded")) vm->RegisterFunction("GetTreeHitsNeeded"sv, C, GetTreeHitsNeeded);
		if (TestMenu::NativeAllowed("FellTree")) vm->RegisterFunction("FellTree"sv, C, FellTree);
		if (TestMenu::NativeAllowed("PickFish")) vm->RegisterFunction("PickFish"sv, C, PickFish);
		if (TestMenu::NativeAllowed("PickFishEx")) vm->RegisterFunction("PickFishEx"sv, C, PickFishEx);
		if (TestMenu::NativeAllowed("GetFishCatchChance")) vm->RegisterFunction("GetFishCatchChance"sv, C, GetFishCatchChance);
		if (TestMenu::NativeAllowed("LandFish")) vm->RegisterFunction("LandFish"sv, C, LandFish);
		if (TestMenu::NativeAllowed("GetFishName")) vm->RegisterFunction("GetFishName"sv, C, GetFishName);
		if (TestMenu::NativeAllowed("RollSpotCatches")) vm->RegisterFunction("RollSpotCatches"sv, C, RollSpotCatches);
		if (TestMenu::NativeAllowed("FishSpotAppear")) vm->RegisterFunction("FishSpotAppear"sv, C, FishSpotAppear);
		if (TestMenu::NativeAllowed("FishSpotTry")) vm->RegisterFunction("FishSpotTry"sv, C, FishSpotTry);
		if (TestMenu::NativeAllowed("FishSpotGone")) vm->RegisterFunction("FishSpotGone"sv, C, FishSpotGone);
		if (TestMenu::NativeAllowed("RollSpotFlees")) vm->RegisterFunction("RollSpotFlees"sv, C, RollSpotFlees);
		if (TestMenu::NativeAllowed("ButcherAnimal")) vm->RegisterFunction("ButcherAnimal"sv, C, ButcherAnimal);
		if (TestMenu::NativeAllowed("GetObstacleBlockReason")) vm->RegisterFunction("GetObstacleBlockReason"sv, C, GetObstacleBlockReason);
		if (TestMenu::NativeAllowed("GetObstacleHitDamage")) vm->RegisterFunction("GetObstacleHitDamage"sv, C, GetObstacleHitDamage);
		if (TestMenu::NativeAllowed("GetObstacleProgress")) vm->RegisterFunction("GetObstacleProgress"sv, C, GetObstacleProgress);
		if (TestMenu::NativeAllowed("HitObstacle")) vm->RegisterFunction("HitObstacle"sv, C, HitObstacle);
		if (TestMenu::NativeAllowed("IsObstacleCleared")) vm->RegisterFunction("IsObstacleCleared"sv, C, IsObstacleCleared);
		if (TestMenu::NativeAllowed("Notify")) vm->RegisterFunction("Notify"sv, C, Notify);
		if (TestMenu::NativeAllowed("NotifySystem")) vm->RegisterFunction("NotifySystem"sv, C, NotifySystem);
		if (TestMenu::NativeAllowed("UISetPreview")) vm->RegisterFunction("UISetPreview"sv, C, UISetPreview);
		if (TestMenu::NativeAllowed("UISetSystemMessages")) vm->RegisterFunction("UISetSystemMessages"sv, C, UISetSystemMessages);
		if (TestMenu::NativeAllowed("UISetSlot")) vm->RegisterFunction("UISetSlot"sv, C, UISetSlot);
		if (TestMenu::NativeAllowed("UISetToast")) vm->RegisterFunction("UISetToast"sv, C, UISetToast);
		if (TestMenu::NativeAllowed("UISetIndividual")) vm->RegisterFunction("UISetIndividual"sv, C, UISetIndividual);
		if (TestMenu::NativeAllowed("UISetWidget")) vm->RegisterFunction("UISetWidget"sv, C, UISetWidget);
		if (TestMenu::NativeAllowed("UITestToasts")) vm->RegisterFunction("UITestToasts"sv, C, UITestToasts);
		if (TestMenu::NativeAllowed("OpenGardenMenu")) vm->RegisterFunction("OpenGardenMenu"sv, C, OpenGardenMenu);
		if (TestMenu::NativeAllowed("IsGardenMenuOpen")) vm->RegisterFunction("IsGardenMenuOpen"sv, C, IsGardenMenuOpen);
		if (TestMenu::NativeAllowed("GardenActivate")) vm->RegisterFunction("GardenActivate"sv, C, GardenActivate);
		if (TestMenu::NativeAllowed("GardenPlotLoaded")) vm->RegisterFunction("GardenPlotLoaded"sv, C, GardenPlotLoaded);
		if (TestMenu::NativeAllowed("FishSpotLoaded")) vm->RegisterFunction("FishSpotLoaded"sv, C, FishSpotLoaded);
		if (TestMenu::NativeAllowed("GardenSync")) vm->RegisterFunction("GardenSync"sv, C, GardenSync);
		if (TestMenu::NativeAllowed("GardenRefillCan")) vm->RegisterFunction("GardenRefillCan"sv, C, GardenRefillCan);
		if (TestMenu::NativeAllowed("GetGardenWater")) vm->RegisterFunction("GetGardenWater"sv, C, GetGardenWater);
		if (TestMenu::NativeAllowed("GardenWaterSource")) vm->RegisterFunction("GardenWaterSource"sv, C, GardenWaterSource);
		if (TestMenu::NativeAllowed("GardenPlant")) vm->RegisterFunction("GardenPlant"sv, C, GardenPlant);
		if (TestMenu::NativeAllowed("GardenHarvest")) vm->RegisterFunction("GardenHarvest"sv, C, GardenHarvest);
		if (TestMenu::NativeAllowed("GardenWater")) vm->RegisterFunction("GardenWater"sv, C, GardenWater);
		if (TestMenu::NativeAllowed("GardenCure")) vm->RegisterFunction("GardenCure"sv, C, GardenCure);
		if (TestMenu::NativeAllowed("GardenFertilise")) vm->RegisterFunction("GardenFertilise"sv, C, GardenFertilise);
		if (TestMenu::NativeAllowed("GardenClear")) vm->RegisterFunction("GardenClear"sv, C, GardenClear);
		if (TestMenu::NativeAllowed("GardenMakeSeeds")) vm->RegisterFunction("GardenMakeSeeds"sv, C, GardenMakeSeeds);
		if (TestMenu::NativeAllowed("GardenMakeCompost")) vm->RegisterFunction("GardenMakeCompost"sv, C, GardenMakeCompost);
		if (TestMenu::NativeAllowed("GetGardenPlotInfo")) vm->RegisterFunction("GetGardenPlotInfo"sv, C, GetGardenPlotInfo);
		if (TestMenu::NativeAllowed("GardenDebugGrow")) vm->RegisterFunction("GardenDebugGrow"sv, C, GardenDebugGrow);
		if (TestMenu::NativeAllowed("GardenDebugSetPlot")) vm->RegisterFunction("GardenDebugSetPlot"sv, C, GardenDebugSetPlot);
		if (TestMenu::NativeAllowed("GardenDebugSetSlot")) vm->RegisterFunction("GardenDebugSetSlot"sv, C, GardenDebugSetSlot);
		if (TestMenu::NativeAllowed("GardenDebugLegacyBed")) vm->RegisterFunction("GardenDebugLegacyBed"sv, C, GardenDebugLegacyBed);
		if (TestMenu::NativeAllowed("GardenDebugLegacyPlot")) vm->RegisterFunction("GardenDebugLegacyPlot"sv, C, GardenDebugLegacyPlot);
		if (TestMenu::NativeAllowed("GardenPlantSlot")) vm->RegisterFunction("GardenPlantSlot"sv, C, GardenPlantSlot);
		if (TestMenu::NativeAllowed("GardenHarvestSlot")) vm->RegisterFunction("GardenHarvestSlot"sv, C, GardenHarvestSlot);
		if (TestMenu::NativeAllowed("GardenClearSlot")) vm->RegisterFunction("GardenClearSlot"sv, C, GardenClearSlot);
		if (TestMenu::NativeAllowed("GardenDebugAddProblem")) vm->RegisterFunction("GardenDebugAddProblem"sv, C, GardenDebugAddProblem);
		if (TestMenu::NativeAllowed("ReloadData")) vm->RegisterFunction("ReloadData"sv, C, ReloadData);
		if (TestMenu::NativeAllowed("StrikeNode")) vm->RegisterFunction("StrikeNode"sv, C, StrikeNode);
		if (TestMenu::NativeAllowed("SetToolTier")) vm->RegisterFunction("SetToolTier"sv, C, SetToolTier);
		if (TestMenu::NativeAllowed("ToolInfo")) vm->RegisterFunction("ToolInfo"sv, C, ToolInfo);
		if (TestMenu::NativeAllowed("BestToolTier")) vm->RegisterFunction("BestToolTier"sv, C, BestToolTier);
		if (TestMenu::NativeAllowed("GiveStarterTools")) vm->RegisterFunction("GiveStarterTools"sv, C, GiveStarterTools);
		if (TestMenu::NativeAllowed("NodeInfo")) vm->RegisterFunction("NodeInfo"sv, C, NodeInfo);
		if (TestMenu::NativeAllowed("ProcessingAdd")) vm->RegisterFunction("ProcessingAdd"sv, C, ProcessingAdd);
		if (TestMenu::NativeAllowed("ProcessingCancel")) vm->RegisterFunction("ProcessingCancel"sv, C, ProcessingCancel);
		if (TestMenu::NativeAllowed("ProcessingStatus")) vm->RegisterFunction("ProcessingStatus"sv, C, ProcessingStatus);
		if (TestMenu::NativeAllowed("ProcessingDebugAdvance")) vm->RegisterFunction("ProcessingDebugAdvance"sv, C, ProcessingDebugAdvance);
		if (TestMenu::NativeAllowed("LeatherNeeded")) vm->RegisterFunction("LeatherNeeded"sv, C, LeatherNeeded);
		if (TestMenu::NativeAllowed("StoreInfo")) vm->RegisterFunction("StoreInfo"sv, C, StoreInfo);
		if (TestMenu::NativeAllowed("CloseGardenMenu")) vm->RegisterFunction("CloseGardenMenu"sv, C, CloseGardenMenu);
		logger::info("Papyrus natives registered (script DIS)");
		return true;
	}
}
