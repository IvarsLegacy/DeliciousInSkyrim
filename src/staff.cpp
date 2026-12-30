// Delicious in Skyrim - hireable staff (see staff.h, DESIGN/45_Personal-Plan.md).
#include "addons.h"
#include "staff.h"
#include <set>
#include "data.h"
#include "espindex.h"
#include "util.h"
#include "story.h"
#include "carry.h"
#include "kitchen.h"
#include "restaurant.h"

#include <fstream>
#include <thread>

namespace DIS::Staff
{
	namespace
	{
		struct Person
		{
			std::string                id, role, rank, name, race, sex, voice, bio, trait;
			std::map<std::string, int> stars;
			double                     wage{ 0.0 };   // gold per working hour
			int                        hireGold{ 0 };
			int Star(const std::string& k) const
			{
				auto it = stars.find(k);
				return it != stars.end() ? it->second : 0;
			}
		};
		struct Rank { std::string name; double weight{ 1.0 }; int minHouse{ 3 }; std::string needsKitchen; };

		std::vector<Person>                         g_people;
		std::map<std::string, Rank>                 g_ranks;
		std::map<std::string, std::vector<std::string>> g_familyStations;   // family -> station ids
		int                                         g_applicantsPerDay{ 3 };
		std::map<std::string, std::string>          g_skillNames;   // star key -> "Speed" (staff.json skills)

		// runtime (co-save through the restaurant record)
		std::vector<std::string> g_hired;
		std::vector<std::string> g_applicants;
		bool                     g_open{ false };   // 17.12.2026 (user): applicants only come while the restaurant is closed
		bool                     g_away{ false };   // 18.12.2026: player not in the restaurant - applicants are not seated
		int                      g_applicantDay{ -1 };
		std::int64_t             g_paid{ 0 };
		double                   g_owed{ 0.0 };   // wages not yet paid (cash box was empty) - they keep working

		const Person* Find(const std::string& id)
		{
			for (auto& p : g_people)
				if (p.id == id) return &p;
			return nullptr;
		}
		bool Contains(const std::vector<std::string>& v, const std::string& x) { return std::ranges::find(v, x) != v.end(); }
		int  Stage(const State& st, const char* family)
		{
			int best = 0;
			for (auto& u : st.upgrades)
				if (u.starts_with(family)) best = (std::max)(best, std::atoi(u.c_str() + std::strlen(family)));
			return best;
		}
		int CookSlots(const State& st) { int k = Stage(st, "kitchen_"); return k >= 2 ? 2 : k >= 1 ? 1 : 0; }
		int ServerSlots(const State& st) { return Stage(st, "house_") >= 1 ? 2 : 0; }   // 18.12.2026 (user): servers from house 1 (was house 4)
		std::vector<const Person*> Hired(const char* role)
		{
			std::vector<const Person*> out;
			for (auto& id : g_hired)
				if (auto p = Find(id); p && p->role == role) out.push_back(p);
			return out;
		}
		template <class F>
		int Best(const char* role, F f)
		{
			int b = 0;
			for (auto p : Hired(role)) b = (std::max)(b, f(*p));
			return b;
		}
		bool HasTrait(const char* id) { return Contains(g_hired, id); }

		// ---------------------------------------------------------------- world: applicants wait in the dining room
		// refs "EE_StaffRef_<id>" (disabled by default), "EE_StaffApplicantMarker_<n>", "EE_StaffWorkMarker_<cook|server>_<n>"
		// 18.12.2026 crash 11:38 (Brenna in the sit procedure of our Sit alias): applicants who stop being applicants (new day,
		// opening, hired) were disabled / moved while the sit package still held them in the chair, and seated applicants were
		// moved and seated again at every sync. Now: out of the furniture (native) and out of the alias first, seat only once.
		std::set<RE::FormID> g_seatedApplicants;   // game thread
		void Release(RE::Actor* a)
		{
			if (!a || (a->IsDisabled() && !g_seatedApplicants.contains(a->GetFormID()))) return;   // never placed this session
			if (!a->IsDisabled() && a->Is3DLoaded()) a->StopInteractingQuick(true);
			if (auto vm = RE::SkyrimVM::GetSingleton(); vm && DisAV::VMImpl(vm)) {
				RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
				auto args = RE::MakeFunctionArguments(static_cast<RE::Actor*>(a));
				DisAV::VMImpl(vm)->DispatchStaticCall("DIS_GuestCtl"sv, "Unseat"sv, args, cb);
			}
			g_seatedApplicants.erase(a->GetFormID());
			DIS::Restaurant::ApplicantUnseated(a->GetFormID());
		}

		void SyncWorld()
		{
			auto list = (g_open || g_away) ? std::vector<std::string>{} : g_applicants; auto hired = g_hired;   // open / player away: applicants are gone
			SKSE::GetTaskInterface()->AddTask([list, hired]() {
				try {
					// 15.12.2026: the dialogue quest must run for the staff topics (a plugin added to an old save)
					if (auto qf = EspIndex::Lookup("EEStaff"); auto q = qf ? qf->As<RE::TESQuest>() : nullptr) {
						if (!q->IsRunning()) { bool ok = false; q->EnsureQuestStarted(ok, false); logger::info("staff: dialogue quest started: {}", ok); }
					}
					int na = 0;
					std::map<std::string, int> nw;
					std::vector<RE::Actor*> seat;   // 18.12.: applicants sit down at the tables like guests
					for (auto& p : g_people) {
						auto ref = EspIndex::Lookup("EE_StaffRef_" + p.id);
						auto r = ref ? ref->As<RE::TESObjectREFR>() : nullptr;
						if (!r) continue;
						RE::TESObjectREFR* at = nullptr;
						if (Contains(hired, p.id)) {
							auto m = EspIndex::Lookup(std::format("EE_StaffWorkMarker_{}_{}", p.role, ++nw[p.role]));
							at = m ? m->As<RE::TESObjectREFR>() : nullptr;
						} else if (Contains(list, p.id)) {
							auto m = EspIndex::Lookup(std::format("EE_StaffApplicantMarker_{}", ++na));
							at = m ? m->As<RE::TESObjectREFR>() : nullptr;
						}
						bool applicant = at && !Contains(hired, p.id);
						if (!applicant) Release(r->As<RE::Actor>());   // hired / gone: never keep the sit alias (also after a load)
						if (applicant && g_seatedApplicants.contains(r->GetFormID()) && !r->IsDisabled()) continue;   // already seated
						if (at) {
							if (r->IsDisabled()) r->Enable(false);
							// dialogue conditions: rank 0 = applicant (about / hire / decline), 1 = staff (idle lines / fire)
							if (auto a = r->As<RE::Actor>()) {
								auto fe = EspIndex::Lookup("EE_StaffFaction");
								if (auto fac = fe ? fe->As<RE::TESFaction>() : nullptr) a->AddToFaction(fac, Contains(hired, p.id) ? 1 : 0);
							}
							r->MoveTo(at);
							if (applicant)
								if (auto a = r->As<RE::Actor>()) seat.push_back(a), g_seatedApplicants.insert(a->GetFormID());
						} else if (!r->IsDisabled()) r->Disable();
					}
					if (!seat.empty()) DIS::Restaurant::SeatApplicants(seat);
				} catch (...) {
					logger::warn("staff: world sync failed");
				}
			});
		}

		// ---------------------------------------------------------------- talking (15.12.2026, user): staff NEVER open the vanilla
		// dialogue (whatever other mods add there) - activating one closes it at once and opens our talk window; the voiced lines
		// (topics EEStfAbout/Hire/Decline/Fire/Idle of quest EEStaff, not in any dialogue branch) are said through ObjectReference.Say.
		std::string g_talkWith;   // person id of the open staff talk window

		const Person* PersonOfRef(RE::FormID id)
		{
			for (auto& p : g_people)
				if (auto f = EspIndex::Lookup("EE_StaffRef_" + p.id); f && f->GetFormID() == id) return &p;
			return nullptr;
		}
		RE::Actor* ActorOf(const std::string& pid)
		{
			auto f = EspIndex::Lookup("EE_StaffRef_" + pid);
			return f ? f->As<RE::Actor>() : nullptr;
		}
		void Say(const std::string& pid, const char* topic)   // game thread
		{
			auto a = ActorOf(pid);
			auto tf = EspIndex::Lookup(topic);
			auto t = tf ? tf->As<RE::TESTopic>() : nullptr;
			auto vm = RE::SkyrimVM::GetSingleton();
			if (!a || !t || !vm || !DisAV::VMImpl(vm)) { logger::warn("staff: cannot say {} for {}", topic, pid); return; }
			auto policy = DisAV::VMImpl(vm)->GetObjectHandlePolicy();
			if (!policy) return;
			auto h = policy->GetHandleForObject(RE::Actor::FORMTYPE, a);
			if (h == policy->EmptyHandle()) return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
			RE::Actor* none = nullptr;
			auto args = RE::MakeFunctionArguments(std::move(t), std::move(none), false);
			DisAV::VMImpl(vm)->DispatchMethodCall(h, "ObjectReference"sv, "Say"sv, args, cb);
			// check once that the line really plays (voice file found -> the actor is speaking)
			auto fid = a->GetFormID();
			std::string tn = topic;
			std::thread([fid, tn]() {
				std::this_thread::sleep_for(std::chrono::milliseconds(1200));
				SKSE::GetTaskInterface()->AddTask([fid, tn]() {
					if (auto x = RE::TESForm::LookupByID<RE::Actor>(fid)) {
						auto hp = x->GetHighProcess();
						logger::info("staff: {} says {} - speaking {} voice state {} elapsed {:.1f}", x->GetDisplayFullName(), tn, !x->QSpeakingDone(),
							hp ? hp->voiceState.underlying() : 0u, hp ? hp->voiceTimeElapsed : -1.0f);
					}
				});
			}).detach();
		}
		std::string StarText(int n) { std::string s; for (int i = 0; i < 5; ++i) s += i < n ? "\xE2\x98\x85" : "\xE2\x98\x86"; return s; }   // UTF-8 stars (MSVC narrows \u to ?)

		void OpenTalk(const std::string& pid, const std::string& line);
		void OnTalkChoice(const std::string& choice)
		{
			auto pid = g_talkWith;
			auto p = Find(pid);
			if (!p) { Story::CloseExternalTalk(); g_talkWith.clear(); return; }
			if (choice == "bye") { Story::CloseExternalTalk(); g_talkWith.clear(); return; }
			if (choice == "about") { Say(pid, "EEStfAbout"); OpenTalk(pid, p->bio); return; }
			if (choice == "work") { Say(pid, "EEStfIdle"); return; }
			std::string msg;
			{
				auto& st = State::Get();
				std::scoped_lock lk(st.lock);
				if (choice == "hire") {
					msg = Hire(st, pid);
					if (!Contains(g_hired, pid)) { Game::Notify(msg); OpenTalk(pid, msg); return; }   // no room / not enough gold: stay
				} else if (choice == "decline") msg = Decline(pid);
				else if (choice == "fire") msg = Fire(pid);
				else return;
			}
			Say(pid, choice == "hire" ? "EEStfHire" : choice == "decline" ? "EEStfDecline" : "EEStfFire");
			if (!msg.empty()) Game::Notify(msg);
			Story::CloseExternalTalk();
			g_talkWith.clear();
		}
		void OpenTalk(const std::string& pid, const std::string& line)
		{
			auto p = Find(pid);
			if (!p) return;
			bool hired = Contains(g_hired, pid);
			json rows = json::array();
			auto rk = g_ranks.find(p->rank);
			rows.push_back({ { "l", p->role == "cook" ? "Cook" : "Server" }, { "r", rk != g_ranks.end() ? rk->second.name : p->rank } });
			for (auto& [k, v] : p->stars) {
				auto n = g_skillNames.find(k);
				rows.push_back({ { "l", n != g_skillNames.end() ? n->second : k }, { "r", StarText(v) } });
			}
			rows.push_back({ { "l", "Wage" }, { "r", std::format("{:.0f} gold per working hour", p->wage) } });
			json choices = json::array();
			if (hired) {
				choices.push_back({ { "id", "work" }, { "label", "How is work?" } });
				choices.push_back({ { "id", "fire" }, { "label", "I have to let you go." } });
			} else {
				rows.push_back({ { "l", "To hire" }, { "r", std::format("{} gold", p->hireGold) } });
				choices.push_back({ { "id", "about" }, { "label", "Tell me about yourself." } });
				choices.push_back({ { "id", "hire" }, { "label", std::format("You're hired. ({} gold)", p->hireGold) } });
				choices.push_back({ { "id", "decline" }, { "label", "Not today, sorry." } });
			}
			choices.push_back({ { "id", "bye" }, { "label", "Goodbye." } });
			json m{ { "speaker", p->name }, { "role", hired ? (p->role == "cook" ? "Your cook" : "Your server") : "Looking for work" }, { "line", line },
				{ "panel", { { "title", "" }, { "rows", rows }, { "note", line.empty() ? p->bio : std::string() } } }, { "choices", choices } };
			g_talkWith = pid;
			Story::ExternalTalk(m, [](const std::string& c) {
				try { OnTalkChoice(c); } catch (...) { logger::warn("staff: talk choice {} failed", c); Story::CloseExternalTalk(); g_talkWith.clear(); }
			}, [] { g_talkWith.clear(); });
		}

		struct Sinks : RE::BSTEventSink<RE::TESActivateEvent>, RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
			RE::BSEventNotifyControl ProcessEvent(const RE::TESActivateEvent* e, RE::BSTEventSource<RE::TESActivateEvent>*) override
			{
				if (!e || !e->objectActivated || !e->actionRef || !e->actionRef->IsPlayerRef()) return RE::BSEventNotifyControl::kContinue;
				auto id = e->objectActivated->GetFormID();
				SKSE::GetTaskInterface()->AddTask([id]() {
					try {
						if (auto p = PersonOfRef(id)) OpenTalk(p->id, "");
					} catch (...) { logger::warn("staff: talk window failed"); }
				});
				return RE::BSEventNotifyControl::kContinue;
			}
			RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* e, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				if (!e || !e->opening || e->menuName != RE::DialogueMenu::MENU_NAME) return RE::BSEventNotifyControl::kContinue;
				auto mtm = RE::MenuTopicManager::GetSingleton();
				auto who = mtm ? mtm->speaker.get() : RE::NiPointer<RE::TESObjectREFR>{};
				if (!who) return RE::BSEventNotifyControl::kContinue;
				auto id = who->GetFormID();
				SKSE::GetTaskInterface()->AddTask([id]() {
					if (PersonOfRef(id))
						if (auto q = RE::UIMessageQueue::GetSingleton()) q->AddMessage(RE::DialogueMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kHide, nullptr);
				});
				return RE::BSEventNotifyControl::kContinue;
			}
		};
	}

	bool LoadData()
	{
		g_people.clear(); g_ranks.clear(); g_familyStations.clear();
		auto path = Data::Directory() / "staff.json";
		std::ifstream f(path);
		if (!f) { logger::warn("staff: {} missing - no hireable staff", path.string()); return false; }
		json j;
		try { j = json::parse(f, nullptr, true, true); } catch (const std::exception& e) {
			logger::error("staff: staff.json broken: {}", e.what());
			return false;
		}
		Addons::Overlay(j, "data/staff.json");
		g_applicantsPerDay = j.value("applicantsPerDay", 3);
		g_skillNames.clear();
		for (auto& [role, v] : j.value("skills", json::object()).items())
			if (v.is_object())
				for (auto& [k, sk] : v.items())
					if (sk.is_object()) g_skillNames[k] = sk.value("name", k);
		for (auto& [k, v] : j.value("ranks", json::object()).items())
			g_ranks[k] = { v.value("name", k), JNum(v, "weight", 1.0), v.value("minHouse", 3), v.value("needsKitchen", std::string{}) };
		for (auto& [k, v] : j.value("families", json::object()).items())
			for (auto& s : v.value("stations", json::array()))
				if (s.is_string()) g_familyStations[k].push_back(s.get<std::string>());
		for (auto& p : j.value("people", json::array())) {
			Person x{ p.value("id", ""), p.value("role", ""), p.value("rank", ""), p.value("name", ""), p.value("race", ""), p.value("sex", ""),
				p.value("voice", ""), p.value("bio", ""), p.value("trait", "") };
			for (auto& [k, v] : p.value("stars", json::object()).items())
				if (v.is_number()) x.stars[k] = (std::clamp)(v.get<int>(), 0, 5);
			x.wage = JNum(p, "wagePerHour", 5.0);
			x.hireGold = p.value("hireGold", 0);
			if (!x.id.empty()) g_people.push_back(std::move(x));
		}
		logger::info("staff: {} people in the pool", g_people.size());
		return true;
	}

	void RegisterEvents()
	{
		static Sinks sinks;
		static bool  done = false;
		if (!done) {
			if (auto src = RE::ScriptEventSourceHolder::GetSingleton()) src->AddEventSink<RE::TESActivateEvent>(&sinks);
			if (auto ui = RE::UI::GetSingleton()) ui->AddEventSink<RE::MenuOpenCloseEvent>(&sinks);
			done = true;
		}
		int refs = 0;
		for (auto& p : g_people) refs += EspIndex::Lookup("EE_StaffRef_" + p.id) ? 1 : 0;
		logger::info("staff: {} of {} staff refs in the plugin, talk window instead of the vanilla dialogue", refs, g_people.size());
	}

	void ApplyEffects(const State&, Effects& fx)
	{
		auto cooks = Hired("cook");
		auto servers = Hired("server");
		auto add = [&](const char* k, double v) { fx.numbers[k] += v; };
		if (!cooks.empty()) {
			double pph = 0.0;
			for (auto p : cooks) pph += 3.0 + p->Star("speed");
			fx.numbers["portionsPerHour"] = pph;
			fx.numbers["cookLevelOffset"] = -6.0 + Best("cook", [](const Person& p) { return p.Star("skill"); });
			if (HasTrait("cook_hjalgrim")) fx.kitchenQualityBonus += 0.3;           // legendary: about 10 % more +1 star
			if (HasTrait("cook_varenne")) add("patienceBonus", 0.2), add("goldTipBonus", 0.1);
		}
		if (!servers.empty()) {
			int tables = 0;
			double charm = 0.0, upsell = 0.0;
			for (auto p : servers) {
				tables += p->id == "srv_rorik" ? 3 : p->Star("memory") >= 4 ? 2 : 1;
				charm = (std::max)(charm, static_cast<double>(p->Star("charm")));
				upsell = (std::max)(upsell, static_cast<double>(p->Star("upsell")));
			}
			fx.numbers["servers"] = tables;        // one "server slot" = one table at a time
			// 21.12.2026: no longer overwrites "serversMax" (the house cap) - it made that cap meaningless
			add("goldTipBonus", 0.05 * charm);
			add("patienceBonus", 0.06 * charm + (HasTrait("srv_selene") ? 1.0 : 0.0));
			add("staffExtraChance", 0.04 * upsell);
			add("staffSpeedMult", 0.06 * Best("server", [](const Person& p) { return p.Star("pace"); }));
		}
	}

	int    CookCount() { return static_cast<int>(Hired("cook").size()); }
	int    ServerCount() { return static_cast<int>(Hired("server").size()); }
	double WagePerHour()
	{
		double s = 0.0;
		for (auto& id : g_hired)
			if (auto p = Find(id)) s += p->wage;
		return s;
	}
	int Work(double hours)
	{
		if (hours > 0.0) g_owed += WagePerHour() * hours;
		return static_cast<int>(std::floor(g_owed));
	}
	void Paid(int gold)
	{
		g_owed = (std::max)(0.0, g_owed - gold);
		g_paid += gold;
	}
	double StationBonus(const std::string& station)
	{
		int best = 0;
		for (auto p : Hired("cook"))
			for (auto& [fam, sts] : g_familyStations)
				if (Contains(sts, station)) best = (std::max)(best, p->Star("st_" + fam));
		return 0.10 * best;
	}
	double ThriftChance() { return 0.03 * Best("cook", [](const Person& p) { return p.Star("thrift"); }); }
	double BreakReduce() { return 0.15 * Best("server", [](const Person& p) { return p.Star("hands"); }); }

	void SetOpen(bool open)
	{
		if (open == g_open) return;
		g_open = open;
		SyncWorld();   // opening: the applicants leave; closing: today's applicants are back
	}
	// 18.12.2026 crash 19:52 (Marcus + Ilsa, 11:38 Brenna): seated applicants stayed in the sit procedure of our Sit alias while the
	// player was in the garden / a food dungeon; coming back the engine crashed in that procedure. Guests are removed when the player
	// leaves - the applicants now too (same path as opening: out of the chair + alias, disabled), seated again when he comes back.
	void SetPlayerAway(bool away)
	{
		if (away == g_away) return;
		g_away = away;
		logger::info("staff: player {} the restaurant - applicants {}", away ? "left" : "is back in", away ? "leave their seats" : "sit down again");
		SyncWorld();
	}

	void DailyApplicants(const State& st, double now)
	{
		int day = static_cast<int>(std::floor(now / 24.0));
		if (day == g_applicantDay) return;
		g_applicantDay = day;
		g_applicants.clear();
		int house = Stage(st, "house_");
		std::vector<const Person*> pool;
		std::vector<double>        w;
		for (auto& p : g_people) {
			if (Contains(g_hired, p.id)) continue;
			auto rk = g_ranks.find(p.rank);
			if (rk != g_ranks.end()) {
				if (house < rk->second.minHouse) continue;
				if (!rk->second.needsKitchen.empty() && !st.upgrades.contains(rk->second.needsKitchen)) continue;
			}
			if (p.role == "server" && ServerSlots(st) <= 0) continue;   // nobody applies for a job that does not exist yet
			if (p.role == "cook" && CookSlots(st) <= 0) continue;
			pool.push_back(&p);
			w.push_back(rk != g_ranks.end() ? rk->second.weight : 1.0);
		}
		for (int i = 0; i < g_applicantsPerDay && !pool.empty(); ++i) {
			int k = Rng::Weighted(w);
			if (k < 0) break;
			g_applicants.push_back(pool[k]->id);
			pool.erase(pool.begin() + k);
			w.erase(w.begin() + k);
		}
		logger::info("staff: day {} applicants: {}", day, g_applicants.size());
		SyncWorld();
	}

	std::string Hire(State& st, const std::string& id)
	{
		auto p = Find(id);
		if (!p) return "Unknown person.";
		if (Contains(g_hired, id)) return std::format("{} already works for you.", p->name);
		if (!Contains(g_applicants, id)) return std::format("{} is not looking for work today.", p->name);
		// 17.12.2026 (user): nobody is hired while the restaurant is open - a new hand cannot start in the middle of service
		if (g_open) return "Not while the restaurant is open - close it first. New staff start with the next opening.";
		int slots = p->role == "cook" ? CookSlots(st) : ServerSlots(st);
		if (static_cast<int>(Hired(p->role.c_str()).size()) >= slots)
			return p->role == "cook" ? "There is no room for another cook in this kitchen." : "There is no room for another server.";
		if (p->hireGold > 0 && !Game::RemovePlayerGold(p->hireGold)) return std::format("Hiring {} costs {} gold.", p->name, p->hireGold);
		st.stats.goldSpent += p->hireGold;
		g_hired.push_back(id);
		std::erase(g_applicants, id);
		st.Touch();
		logger::info("staff: hired {} ({} gold, {} gold/h)", id, p->hireGold, p->wage);
		SyncWorld();
		return std::format("{} now works for you ({:.0f} gold per working hour, paid from the cash box).", p->name, p->wage);
	}

	void ReleaseWalk(const std::string& id);
	std::string Fire(const std::string& id)
	{
		auto p = Find(id);
		if (!p || !Contains(g_hired, id)) return "Nobody to dismiss.";
		std::erase(g_hired, id);
		ReleaseWalk(id);   // 16.12. late: out of the travel alias, back to her own AI
		logger::info("staff: dismissed {}", id);
		SyncWorld();
		return std::format("{} has left your service.", p->name);
	}

	std::string Decline(const std::string& id)
	{
		auto p = Find(id);
		if (!p || !Contains(g_applicants, id)) return {};
		std::erase(g_applicants, id);
		SyncWorld();
		return {};
	}

	void DebugApplicants(const std::vector<std::string>& ids)   // 15.12.2026 test hook (papyrus DebugLedger op staff_applicants)
	{
		g_applicants.clear();
		for (auto& id : ids) if (Find(id) && !Contains(g_hired, id)) g_applicants.push_back(id);
		SyncWorld();
	}

	json ToJson() { return { { "hired", g_hired }, { "applicants", g_applicants }, { "day", g_applicantDay }, { "paid", g_paid }, { "owed", g_owed } }; }
	void FromJson(const json& j)
	{
		Revert();
		for (auto& x : j.value("hired", json::array()))
			if (x.is_string() && Find(x.get<std::string>())) g_hired.push_back(x.get<std::string>());
		for (auto& x : j.value("applicants", json::array()))
			if (x.is_string() && Find(x.get<std::string>())) g_applicants.push_back(x.get<std::string>());
		g_applicantDay = j.value("day", -1);
		g_paid = j.value("paid", std::int64_t{ 0 });
		g_owed = JNum(j, "owed", 0.0);
		SyncWorld();
	}
	void Revert()
	{
		g_hired.clear();
		g_applicants.clear();
		g_applicantDay = -1;
		g_paid = 0;
		g_owed = 0.0;
		// 18.12.2026: a loaded save has its own seated applicants - forget this session's (game thread, before the SyncWorld task)
		if (auto ti = SKSE::GetTaskInterface()) ti->AddTask([]() { g_seatedApplicants.clear(); DIS::Restaurant::ApplicantUnseated(0); });
	}

	json StatusJson(const State& st)
	{
		auto one = [](const Person& p) {
			return json{ { "id", p.id }, { "name", p.name }, { "role", p.role }, { "rank", p.rank }, { "race", p.race }, { "stars", p.stars },
				{ "wagePerHour", p.wage }, { "hireGold", p.hireGold }, { "bio", p.bio }, { "trait", p.trait } };
		};
		json j{ { "cookSlots", CookSlots(st) }, { "serverSlots", ServerSlots(st) }, { "wagePerHour", WagePerHour() }, { "paid", g_paid }, { "owed", static_cast<int>(g_owed) }, { "hired", json::array() }, { "applicants", json::array() } };
		for (auto& id : g_hired)
			if (auto p = Find(id)) j["hired"].push_back(one(*p));
		for (auto& id : g_applicants)
			if (auto p = Find(id)) j["applicants"].push_back(one(*p));
		return j;
	}

	// ---------------------------------------------------------------- visible servers (15.12.2026)
	namespace
	{
		struct Leg { RE::FormID target{ 0 }; int act{ 0 }; float wait{ 0.0f }; };   // act at arrival: 1 pick up, 2 set down; wait = stay (s)
		struct Run
		{
			std::vector<Leg> legs;
			std::size_t      i{ 0 };
			bool             issued{ false };
			std::chrono::steady_clock::time_point legStart{}, stillSince{};
			RE::NiPoint3     last{};
			int              reissued{ 0 };
			float            floorZ{ 0.0f };   // 16.12.: floor height where the walk started (table-climb check)
			bool             carrying{ false };
			bool             arrived{ false };
			std::chrono::steady_clock::time_point arrivedAt{};
			std::vector<Carry::Part> carry;
			int              kind{ 0 };
			int              slot{ -1 };
			int              token{ 0 };       // 16.12.: done when the table leg is reached
			RE::FormID       table{ 0 };
			long long        path{ 0 };        // 16.12.: id of the running PathToReference (PathDone)
			bool             yielding{ false };   // 16.12. late: standing aside, someone with right of way passes
			bool             side{ false };
			bool             lingering{ false };  // 17.12.: waits 1.5 s at the table before the walk home
			std::chrono::steady_clock::time_point lingerEnd{};       // 17.12.: the yielding is a step to the right (keep right), not a stop
			std::chrono::steady_clock::time_point yieldSince{}, yieldEnd{}, clearSince{};
		};
		std::set<int> g_doneTokens;
		void MarkDone(int& token) { if (token) { g_doneTokens.insert(token); token = 0; } }
		std::map<std::string, Run> g_runs;
		std::map<std::string, std::vector<Run>> g_queue;   // 16.12.: errands waiting for a busy server

		// 16.12.2026 (user: other animations break the tray pose): no head tracking while carrying - turning the head to
		// every guest blends the upper body away from the tray pose
		void HeadTrack(RE::Actor* a, bool on)
		{
			auto vm = RE::SkyrimVM::GetSingleton();
			if (!vm || !DisAV::VMImpl(vm) || !a) return;
			auto policy = DisAV::VMImpl(vm)->GetObjectHandlePolicy();
			if (!policy) return;
			auto h = policy->GetHandleForObject(RE::Actor::FORMTYPE, a);
			if (h == policy->EmptyHandle()) return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
			auto args = RE::MakeFunctionArguments(std::move(on));
			DisAV::VMImpl(vm)->DispatchMethodCall(h, "Actor"sv, "SetHeadTracking"sv, args, cb);
		}
		// 16.12.2026 (user: a server took an order and then stood and looked around before walking on): arriving used to be
		// guessed from the distance (a serving spot at the navmesh edge only counted after standing still there for 2 s). Now the
		// end of Papyrus' PathToReference reports back - the next leg starts at once
		std::mutex          g_pathLock;
		std::set<long long> g_pathDone;
		long long           g_pathSerial = 0;
		class PathDone : public RE::BSScript::IStackCallbackFunctor
		{
		public:
			explicit PathDone(long long id) : _id(id) {}
			void operator()(RE::BSScript::Variable) override { std::scoped_lock l(g_pathLock); g_pathDone.insert(_id); }
			void SetObject(const RE::BSTSmartPointer<RE::BSScript::Object>&) override {}
		private:
			long long _id;
		};
		bool PathFinished(long long id)
		{
			std::scoped_lock l(g_pathLock);
			return id && g_pathDone.erase(id) > 0;
		}
		long long PathTo(RE::Actor* a, RE::TESObjectREFR* t)
		{
			auto vm = RE::SkyrimVM::GetSingleton();
			if (!vm || !DisAV::VMImpl(vm) || !a || !t) return 0;
			auto policy = DisAV::VMImpl(vm)->GetObjectHandlePolicy();
			if (!policy) return 0;
			auto h = policy->GetHandleForObject(RE::Actor::FORMTYPE, a);
			if (h == policy->EmptyHandle()) return 0;
			long long id = ++g_pathSerial;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb(new PathDone(id));
			RE::TESObjectREFR* tt = t;
			auto args = RE::MakeFunctionArguments(std::move(tt), 1.0f);
			DisAV::VMImpl(vm)->DispatchMethodCall(h, "Actor"sv, "PathToReference"sv, args, cb);
			return id;
		}
		// 16.12.2026 late (user: servers ran into each other and then walked in circles): the guests' travel package works -
		// PathToReference breaks off at every touch and was restarted again and again. Staff now walk with the same vanilla
		// travel package (defaultTravelToLinkCustom01 in DIS_GuestQuest aliases 56-59, linked ref LinkCustom01 = target).
		std::map<std::string, int> g_aliasOf;   // person id -> 0..3 (alias 56 + n)
		int AliasOf(const std::string& pid)
		{
			if (auto f = g_aliasOf.find(pid); f != g_aliasOf.end()) return f->second;
			for (int n = 0; n < 4; ++n) {
				bool used = false;
				for (auto& [k, v] : g_aliasOf) if (v == n) used = true;
				if (!used) { g_aliasOf[pid] = n; return n; }
			}
			return -1;
		}
		template <class... Args>
		void GuestCtl(const char* fn, Args... args)
		{
			auto vm = RE::SkyrimVM::GetSingleton();
			if (!vm || !DisAV::VMImpl(vm)) return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
			auto a = RE::MakeFunctionArguments(std::move(args)...);
			DisAV::VMImpl(vm)->DispatchStaticCall("DIS_GuestCtl"sv, fn, a, cb);
		}
		long long Go(const std::string& pid, RE::Actor* a, RE::TESObjectREFR* t)
		{
			int n = AliasOf(pid);
			if (n < 0 || !a || !t) return PathTo(a, t);
			GuestCtl("ServerGo", a, t, static_cast<std::int32_t>(n));   // 17.12.: alias n of DIS_StaffWalkQuest
			return 0;
		}
		// standing aside = travelling to an XMarker right where she stands (one per person, moved each time)
		std::map<std::string, RE::FormID> g_stand;
		void Stand(const std::string& pid, RE::Actor* a, const RE::NiPoint3& to)
		{
			RE::TESObjectREFR* m = nullptr;
			if (auto f = g_stand.find(pid); f != g_stand.end()) m = RE::TESForm::LookupByID<RE::TESObjectREFR>(f->second);
			if (!m || m->IsDeleted()) {
				auto xm = RE::TESForm::LookupByID<RE::TESBoundObject>(0x34);
				auto r = xm ? a->PlaceObjectAtMe(xm, false) : nullptr;
				if (!r) return;
				m = r.get();
				g_stand[pid] = m->GetFormID();
			}
			// 17.12. (user: "anstatt geradeaus weiter dreht sie um mit dem Tablett"): the spot right where she stood lay behind
			// her once the call arrived - she turned back. It lies 25 ahead in her walking direction now: she stops facing on.
			// (her heading = the direction she really walks on the path; the target only if she has none)
			auto p = a->GetPosition();
			float h = a->GetAngleZ();
			(void)to;
			p.x += std::sin(h) * 25.0f; p.y += std::cos(h) * 25.0f;
			m->SetPosition(p);
			Go(pid, a, m);
		}
		// right of way (user: "da muesste wenigstens einer stehen bleiben und den anderen laufen lassen"): someone moving within
		// 130 units ahead of her (60-degree cone towards her target) - guests and the player always, another server only if she
		// carries and this one does not (same state: the lower person id goes first)
		// 0 = free, 1 = stand still (someone with right of way), 2 = keep right (another server coming towards her)
		int Blocked(const std::string& pid, RE::Actor* a, const RE::NiPoint3& to, bool carrying)
		{
			auto pl = RE::ProcessLists::GetSingleton();
			if (!pl) return 0;
			auto p = a->GetPosition();
			if (std::hypot(to.x - p.x, to.y - p.y) < 60.0f) return 0;
			// 17.12. (user: both servers dodged to the same side and kept bumping): the check runs once a second - at 130 two
			// servers walking towards each other were already touching at the next check. Now: her heading (the way she really
			// walks, not the line to the target) and 250 for a server coming towards her, 130 for everyone else
			float hd = a->GetAngleZ(), dx = std::sin(hd), dy = std::cos(hd);
			auto check = [&](RE::Actor* b) -> int {
				if (!b || b == a || b->IsDead() || b->IsDisabled() || !b->Is3DLoaded()) return 0;
				auto q = b->GetPosition();
				float vx = q.x - p.x, vy = q.y - p.y, d = std::hypot(vx, vy);
				bool staffB = false;
				for (auto& id : g_hired) if (ActorOf(id) == b) staffB = true;
				if (d > (staffB ? 250.0f : 130.0f) || d < 1.0f || std::abs(q.z - p.z) > 80.0f) return 0;
				if ((vx * dx + vy * dy) < 0.5f * d) return 0;   // not ahead
				if (!b->IsMoving()) return 0;                     // standing / sitting people are walked around by the engine
				std::string other;
				for (auto& id : g_hired) if (ActorOf(id) == b) other = id;
				if (other.empty()) return 1;                       // guest / player: always first
				// 17.12. (user: "auf der rechten Seite laeuft man in die eine Richtung, auf der linken in die andere"): two servers
				// coming towards each other both step to their right and pass - nobody stops
				float hb = b->GetAngleZ();
				// only on a real collision course: already 50 apart sideways means they pass anyway (user: "zu krass" - stuck in chairs)
				if (std::sin(hb) * dx + std::cos(hb) * dy < -0.5f) return std::abs(vx * dy - vy * dx) < 50.0f ? 2 : 0;
				bool oc = false;
				if (auto f = g_runs.find(other); f != g_runs.end()) { if (f->second.yielding) return 0; oc = f->second.carrying; }
				if (oc != carrying) return oc ? 1 : 0;
				return other < pid ? 1 : 0;
			};
			int res = check(RE::PlayerCharacter::GetSingleton());
			for (auto& h : pl->highActorHandles)
				if (auto b = h.get(); b && res == 0) res = check(b.get());
			return res;
		}
		// keep right: a point 70 ahead and 35 to her right (17.12.: 90/70 was too wide, they ran into chairs)
		void Side(const std::string& pid, RE::Actor* a)
		{
			RE::TESObjectREFR* m = nullptr;
			if (auto f = g_stand.find(pid); f != g_stand.end()) m = RE::TESForm::LookupByID<RE::TESObjectREFR>(f->second);
			if (!m || m->IsDeleted()) {
				auto xm = RE::TESForm::LookupByID<RE::TESBoundObject>(0x34);
				auto r = xm ? a->PlaceObjectAtMe(xm, false) : nullptr;
				if (!r) return;
				m = r.get();
				g_stand[pid] = m->GetFormID();
			}
			auto p = a->GetPosition();
			float h = a->GetAngleZ(), fx = std::sin(h), fy = std::cos(h);
			p.x += fx * 70.0f + fy * 35.0f;
			p.y += fy * 70.0f - fx * 35.0f;
			m->SetPosition(p);
			Go(pid, a, m);
		}
		RE::TESObjectREFR* HomeOf(const std::string& pid)
		{
			auto p = Find(pid);
			if (!p) return nullptr;
			int n = 0;
			for (auto& id : g_hired) {
				auto q = Find(id);
				if (!q || q->role != p->role) continue;
				++n;
				if (id == pid) break;
			}
			auto m = EspIndex::Lookup(std::format("EE_StaffWorkMarker_{}_{}", p->role, n));
			return m ? m->As<RE::TESObjectREFR>() : nullptr;
		}
		// 16.12.2026 (user: "dreht sich ... nach rechts, nach links ... und dann wird er zurueckgesetzt"): the pass target is the
		// platter ON the counter, far from any navmesh - the path search failed. Servers pick up at their own work marker, which
		// stands on the floor right in front of the pass.
		RE::FormID PickupAt(const std::string& pid, RE::FormID pass)
		{
			auto home = HomeOf(pid);
			auto pr = RE::TESForm::LookupByID<RE::TESObjectREFR>(pass);
			if (home && (!pr || home->GetPosition().GetDistance(pr->GetPosition()) < 400.0f)) return home->GetFormID();
			return pass;
		}
		// 16.12.2026 (user: with the empty plate he walked to the far end of the room and got stuck in a dead end between the
		// tables): every walk goes over the middle aisle at the table's height - the free path search only has straight pieces
		std::vector<Leg> Legs(const std::string& pid, int kind, RE::FormID table, RE::FormID via, RE::FormID aisle)
		{
			std::vector<Leg> l;
			if (kind == 1 && via) l.push_back({ PickupAt(pid, via), 1 });
			if (aisle) l.push_back({ aisle, 0 });
			l.push_back({ table, kind == 1 && via ? 2 : kind == 2 && via ? 1 : 0 });
			if (aisle) l.push_back({ aisle, 0 });
			if (kind == 2 && via) l.push_back({ PickupAt(pid, via), 2 });
			return l;
		}

	}

	bool Busy(int slot)
	{
		std::vector<std::string> servers;
		for (auto& id : g_hired) if (auto p = Find(id); p && p->role == "server") servers.push_back(id);
		if (slot < 0 || slot >= static_cast<int>(servers.size())) return false;
		auto& pid = servers[static_cast<std::size_t>(slot)];
		if (auto q = g_queue.find(pid); q != g_queue.end() && !q->second.empty()) return true;
		auto r = g_runs.find(pid);
		if (r == g_runs.end()) return false;
		// 16.12.2026 review: the token is zeroed at the table, but she may still carry dishes to the sink - busy is every errand leg
		// before the walk home (an idle walk home has one leg only = free)
		return r->second.carrying || r->second.i + 1 < r->second.legs.size();
	}

	bool TokenDone(int token)
	{
		// 16.12.: not erased any more - several guests of one table share the token of one walk
		return g_doneTokens.count(token) > 0;
	}

	void Errand(int slot, int kind, RE::FormID table, RE::FormID via, const std::vector<Carry::Part>& carry, int token, RE::FormID aisle)
	{
		try {
			std::vector<std::string> servers;
			for (auto& id : g_hired) if (auto p = Find(id); p && p->role == "server") servers.push_back(id);
			if (slot < 0 || slot >= static_cast<int>(servers.size()) || !table) { DIS::Kitchen::PassPicked(slot); MarkDone(token); return; }
			auto pid = servers[static_cast<std::size_t>(slot)];
			auto a = ActorOf(pid);
			if (!a || a->IsDisabled()) { DIS::Kitchen::PassPicked(slot); MarkDone(token); return; }
			// 16.12. (user: "Sie hat die Haende, als wuerde sie was tragen, aber sie traegt nichts"): a new errand used to replace a
			// running delivery - the set was taken away, the carry pose stayed. Now a busy server finishes the current errand first
			// (only the walk home may be cut short), the new one waits in her queue.
			if (auto cur = g_runs.find(pid); cur != g_runs.end()) {
				auto& c = cur->second;
				bool homeLeg = c.i + 1 >= c.legs.size();
				if (c.carrying || !homeLeg) {
					Run q; q.carry = carry; q.kind = kind; q.slot = slot; q.token = token; q.table = table;
					q.legs = Legs(pid, kind, table, via, aisle);
					if (auto home = HomeOf(pid)) q.legs.push_back({ home->GetFormID(), 0 });
					g_queue[pid].push_back(std::move(q));
					logger::info("staff: errand {} kind {} parts {} queued (busy)", pid, kind, carry.size());
					return;
				}
			}
			Carry::Detach(a);
			Carry::Pose(a, "OffsetStop");
			Run r;
			r.carry = carry;
			r.kind = kind;
			r.slot = slot;
			r.token = token;
			r.table = table;
			r.legs = Legs(pid, kind, table, via, aisle);
			if (auto home = HomeOf(pid)) r.legs.push_back({ home->GetFormID(), 0 });
			logger::info("staff: errand {} kind {} parts {}", pid, kind, carry.size());
			g_runs[pid] = std::move(r);
		} catch (...) { logger::warn("staff: errand failed"); }
	}

	void Tick()
	{
		auto now = std::chrono::steady_clock::now();
		for (auto it = g_runs.begin(); it != g_runs.end();) {
			auto& [pid, r] = *it;
			auto a = ActorOf(pid);
			// 16.12. late (user: servers stand at the counter a long time before they look after the guests): a waiting errand
			// starts as soon as only the walk home is left - she no longer walks home first
			bool nextWaits = false;
			if (auto q = g_queue.find(pid); q != g_queue.end() && !q->second.empty()) nextWaits = true;
			if (!a || a->IsDisabled() || r.i >= r.legs.size() || (nextWaits && r.i > 0 && r.i + 1 == r.legs.size() && !r.carrying)) {
				if (a) { Carry::Detach(a); Carry::Pose(a, "OffsetStop"); if (r.carrying) HeadTrack(a, true); }
				if (r.kind == 1) DIS::Kitchen::PassPicked(r.slot);   // never left standing on the pass
				MarkDone(r.token);
				auto key = pid;
				it = g_runs.erase(it);
				if (auto q = g_queue.find(key); q != g_queue.end() && !q->second.empty()) {   // next waiting errand
					auto nx = std::move(q->second.front());
					q->second.erase(q->second.begin());
					if (a && !a->IsDisabled()) { logger::info("staff: {} takes the next waiting errand (kind {})", key, nx.kind); g_runs[key] = std::move(nx); }
					else { if (nx.kind == 1) DIS::Kitchen::PassPicked(nx.slot); MarkDone(nx.token); }
				}
				continue;
			}
			if (r.carrying) Carry::HideVanillaProps(a);
			auto& leg = r.legs[r.i];
			auto t = RE::TESForm::LookupByID<RE::TESObjectREFR>(leg.target);
			if (!t) { ++r.i; r.issued = false; continue; }
			// 17.12. (user: the servers first turn the opposite way, then turn round and walk to the table): the walk home was
			// issued at once and the next errand came a tick later - she turned towards home and back. Now she waits 1.5 s at the
			// table first; a queued errand ends the run before she turns
			if (!r.issued && r.i > 0 && r.i + 1 == r.legs.size() && !r.carrying) {
				if (!r.lingering) { r.lingering = true; r.lingerEnd = now + std::chrono::milliseconds(1500); ++it; continue; }
				if (now < r.lingerEnd) { ++it; continue; }
			}
			// 18.12. (user: the two servers walk into each other a lot - better not both leave at the same moment, a bit staggered):
			// a new errand starts at least 1.5 s after the other server set off on hers
			static std::string s_lastDepPid;
			static auto        s_lastDep = now - std::chrono::seconds(10);
			if (!r.issued && r.i == 0 && r.table) {
				if (s_lastDepPid != pid && now - s_lastDep < std::chrono::milliseconds(1500)) { ++it; continue; }
				s_lastDepPid = pid;
				s_lastDep = now;
			}
			if (!r.issued) { r.path = Go(pid, a, t); r.yielding = false; r.issued = true; r.legStart = r.stillSince = now; r.last = a->GetPosition(); r.reissued = 0; r.floorZ = r.last.z; ++it; continue; }
			auto  p = a->GetPosition();
			// 16.12.: the table-climb reset was removed again - it also fired on the raised floors of the house (user: "die werden mehr
			// zurueckgesetzt, als dass sie laufen"); the tables are cut out of the navmesh now
			// 16.12.: distance on the floor - the pass target is the platter ON the counter (z 97), the 3D distance kept servers
			// standing at the counter "not arrived" until the 30-s teleport (user: "zurueckgesetzt, wenn sie direkt am Bar-Counter stehen")
			auto  tp = t->GetPosition();
			float d = std::hypot(p.x - tp.x, p.y - tp.y);
			// tables / sinks / the pass cannot be stood in: arriving means standing at their edge
			auto  tb = t->GetBaseObject();
			bool  marker = tb && (tb->GetFormID() == 0x34 || tb->GetFormID() == 0x3B);   // XMarker / XMarkerHeading: a floor spot
			float reach = marker ? 45.0f : tb && tb->Is(RE::FormType::Furniture) ? 110.0f :
			              tb && tb->Is(RE::FormType::Static, RE::FormType::Activator) ? 190.0f : 120.0f;
			// 16.12. late: right of way - stand still until the other one has passed (at most 4 s, then 2 s without yielding)
			if (d >= reach + 40.0f) {
				int blk = Blocked(pid, a, tp, r.carrying);
				if (!r.yielding && blk && now - r.yieldEnd > std::chrono::seconds(2)) {
					r.yielding = true;
					r.side = blk == 2;
					r.yieldSince = r.clearSince = now;
					if (r.side) Side(pid, a); else Stand(pid, a, tp);
					if (r.side) logger::info("staff: {} keeps right - a server comes towards her", pid);
					else logger::info("staff: {} stops and lets someone pass", pid);
				} else if (r.yielding) {
					if (blk == 1 && !r.side) r.clearSince = now;
					bool sideDone = false;
					if (r.side) {
						auto sm = g_stand.count(pid) ? RE::TESForm::LookupByID<RE::TESObjectREFR>(g_stand[pid]) : nullptr;
						sideDone = !sm || std::hypot(p.x - sm->GetPosition().x, p.y - sm->GetPosition().y) < 40.0f ||
						           (now - r.yieldSince > std::chrono::milliseconds(1500) && p.GetDistance(r.last) < 10.0f);
					}
					if (sideDone || (!r.side && now - r.clearSince > std::chrono::milliseconds(500)) || now - r.yieldSince > std::chrono::seconds(r.side ? 3 : 4)) {
						r.yielding = false;
						r.yieldEnd = now;
						r.legStart += now - r.yieldSince;   // waiting does not count towards the walk timeout
						r.path = Go(pid, a, t);
						r.stillSince = now;
						r.last = p;
					}
				}
			} else if (r.yielding) { r.yielding = false; r.yieldEnd = now; r.path = Go(pid, a, t); }
			if (r.yielding) { r.stillSince = now; r.last = p; ++it; continue; }
			if (p.GetDistance(r.last) > 15.0f) { r.last = p; r.stillSince = now; }
			else if (d >= reach && now - r.stillSince > std::chrono::milliseconds(2500) && r.reissued < 5) {
				// 16.12.: the teleport-aside step was removed again - with the tables cut out of the navmesh the pathing goes around them
				r.path = Go(pid, a, t);   // the walk ended short (blocked by someone / a chair): walk on
				++r.reissued;
				r.stillSince = now;
			}
			// 16.12. (test: 4 moves at 220..1850 away while she was still walking, e.g. from the bar sink): only someone who has
			// stood still for 4 s after 30 s is stuck; still walking she gets up to 75 s
			bool late = (now - r.legStart > std::chrono::seconds(30) && now - r.stillSince > std::chrono::seconds(4)) ||
			            now - r.legStart > std::chrono::seconds(75);
			// 16.12. (test: 24 x standing 31..41 away from a serving point for the full 30 s): the point lies at the navmesh
			// edge - standing still close to it for 2 s counts as arrived
			// 17.12. (user: "das Abgeben ist immer noch von zu weit weg"): with the travel package she walks right onto the point -
			// standing still counts as arrived only within 40 (was 90 from the PathToReference times; up to ~200 from the table)
			// 18.12. (user: she stood a long time with the empty plate on her tray; log: 13 x "near the target after 30 s (45..50)"):
			// the navmesh ends 45..50 from the sink / serving markers - she cannot get closer and waited the full 30 s. 60 now
			bool closeStill = d < (marker ? 60.0f : 90.0f) && now - r.stillSince > std::chrono::milliseconds(2000);
			// 16.12.2026: the walk reported its end - close enough = arrived at once (no standing around); too far = walk on
			bool pathEnd = PathFinished(r.path);
			if (pathEnd && d >= reach + 60.0f && r.reissued < 5) { r.path = Go(pid, a, t); ++r.reissued; r.stillSince = now; pathEnd = false; }
			if (d < reach || late || closeStill || pathEnd) {
				r.path = 0;
				if (late && d >= reach) {
					if (d < 200.0f) logger::info("staff: {} near the target after 30 s ({:.0f}) - counts as arrived, not moved", pid, d);
					else { logger::info("staff: {} did not reach the target {:08X} (leg {} of errand kind {}) in time ({:.0f} away, at {:.0f} {:.0f}) - moved", pid, leg.target, r.i, r.kind, d, p.x, p.y); a->MoveTo(t); }
				}
				if (leg.wait > 0.0f) {   // working at a station: face it and stay a moment
					if (!r.arrived) {
						r.arrived = true;
						r.arrivedAt = now;
						auto dv = t->GetPosition() - a->GetPosition();
						a->SetAngle({ 0.0f, 0.0f, std::atan2(dv.x, dv.y) });
					}
					if (now - r.arrivedAt < std::chrono::milliseconds(static_cast<int>(leg.wait * 1000.0f))) { ++it; continue; }
					r.arrived = false;
				}
				if (leg.target == r.table && r.token) {   // 16.12.: at the table - now the order / plate / clearing really happens
					logger::info("staff: {} reached the table (errand kind {})", pid, r.kind);
					MarkDone(r.token);
				}
				if (leg.act == 1 && !r.carry.empty()) {
					if (r.kind == 1) DIS::Kitchen::PassPicked(r.slot);   // 16.12.: the plate leaves the pass into the server's hands
					Carry::AttachSet(a, r.carry, "NPC R Hand [RHnd]");
					logger::info("staff: {} picks up the order ({} parts)", pid, r.carry.size());
					Carry::Pose(a, "OffsetCarryMQ201DrinkTray");
					HeadTrack(a, false);
					r.carrying = true;
				} else if (leg.act == 2) {
					r.carrying = false;
					Carry::Detach(a);
					Carry::Pose(a, "OffsetStop");
					HeadTrack(a, true);
				}
				++r.i;
				r.issued = false;
			}
			++it;
		}
		// 16.12.2026 (user: servers have no business in the kitchen; test: an idle server drifted to the bar sink at x 1023 and
		// her next walk to a table failed): a server without an errand goes back to her spot in front of the pass and waits there
		static auto s_lastHome = now;
		if (now - s_lastHome > std::chrono::seconds(3)) {
			s_lastHome = now;
			for (auto& id : g_hired) {
				auto p = Find(id);
				if (!p || p->role != "server" || g_runs.count(id)) continue;
				auto a = ActorOf(id);
				auto home = HomeOf(id);
				if (!a || a->IsDisabled() || !home) continue;
				auto ap = a->GetPosition(), hp = home->GetPosition();
				if (std::hypot(ap.x - hp.x, ap.y - hp.y) < 120.0f) continue;
				Run r;
				r.legs = { { home->GetFormID(), 0 } };
				g_runs[id] = std::move(r);
			}
		}
	}

	void ReleaseWalk(const std::string& id)
	{
		if (auto f = g_aliasOf.find(id); f != g_aliasOf.end()) {
			if (auto a = ActorOf(id)) GuestCtl("ServerFree", a, static_cast<std::int32_t>(f->second));
			g_aliasOf.erase(f);
		}
	}

	void CookErrand(RE::FormID station)
	{
		try {
			if (!station) return;
			for (auto& id : g_hired) {
				auto p = Find(id);
				if (!p || p->role != "cook") continue;
				if (g_runs.contains(id)) return;   // still on the way / working
				auto a = ActorOf(id);
				if (!a || a->IsDisabled()) return;
				Run r;
				r.legs = { { station, 0, 10.0f } };
				if (auto home = HomeOf(id)) r.legs.push_back({ home->GetFormID(), 0 });
				g_runs[id] = std::move(r);
				return;
			}
		} catch (...) { logger::warn("staff: cook errand failed"); }
	}
}
