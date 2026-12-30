// Delicious in Skyrim - story phase C1: Lumi, voice/subtitle player, tutorial engine, Thornvale, ambient comments.
// Everything runs on the game thread (frame hook on PlayerCharacter::Update + SKSE tasks); Emit() only queues.
// Save data: State::flags["story"] (JSON, part of the DSTA co-save record).
#include "addons.h"
#include "testmenu.h"
#include "perf.h"
#include "area.h"
#include "story.h"
#include "staff.h"
#include "eatanim.h"
#include "carry.h"
#include "restaurant.h"
#include "kitchen.h"
#include "swingdoor.h"
#include "keeneye.h"
#include "stores.h"
#include "skills.h"
#include "ui_skills.h"
#include "bosses.h"
#include "config.h"
#include "dungeon.h"
#include "espindex.h"
#include "forestprog.h"
#include "husbandry.h"
#include <unordered_set>
#include "garden.h"
#include "nodes.h"
#include "seasons.h"
#include "state.h"
#include "ui_garden.h"
#include "ui_story.h"
#include "uisettings.h"
#include "util.h"

namespace DIS::Story
{
	namespace
	{
		using Clock = std::chrono::steady_clock;
		double Now()
		{
			static const auto t0 = Clock::now();
			return std::chrono::duration<double>(Clock::now() - t0).count();
		}

		constexpr int kPrioHum = 0, kPrioAmbient = 1, kPrioBanter = 2, kPrioComment = 3, kPrioDamage = 5, kPrioTalk = 6, kPrioTutorial = 7, kPrioQuest = 8;

		// ------------------------------------------------------------------------------------------- data
		struct Line
		{
			std::string speaker, text;
			bool        placeholder{ false };
			bool        retired{ false };  // story fix 10.12.2026: voiced but no longer played (DESIGN/18 no. 4 / 21)
		};
		struct StoryData
		{
			std::unordered_map<std::string, Line> lines;
			json                                  voices = json::object(), tutorial = json::object(), story = json::object();
			std::vector<json>                     steps;
			std::unordered_map<std::string, int>  stepIdx;
			bool                                  ok{ false };
		} g_d;

		json LoadJson(const std::filesystem::path& p)
		{
			try {
				std::ifstream f(p, std::ios::binary);
				if (!f) {
					logger::warn("story: {} not found", p.string());
					return json::object();
				}
				auto j = json::parse(f, nullptr, true, true);
				Seasons::Adapt(j);
				Addons::Overlay(j, "story/" + p.filename().string());   // 27.12.2026 content add-ons
				return j;
			} catch (const std::exception& e) {
				logger::error("story: {} could not be read: {}", p.string(), e.what());
				return json::object();
			}
		}

		void LoadData()
		{
			const std::filesystem::path dir = "Data/SKSE/Plugins/Delicious/story";
			StoryData d;
			auto      lj = LoadJson(dir / "lines.json");
			if (auto it = lj.find("lines"); it != lj.end() && it->is_object())
				for (auto& [k, v] : it->items())
					if (v.is_object()) d.lines[k] = { v.value("speaker", std::string("Lumi")), v.value("text", std::string()), v.value("placeholder", false), v.value("retired", false) };
			d.voices = LoadJson(dir / "voices.json");
			d.tutorial = LoadJson(dir / "tutorial.json");
			d.story = LoadJson(dir / "story.json");
			if (auto it = d.tutorial.find("steps"); it != d.tutorial.end() && it->is_array())
				for (auto& s : *it)
					if (s.is_object() && s.contains("id")) {
						d.stepIdx[s["id"].get<std::string>()] = static_cast<int>(d.steps.size());
						d.steps.push_back(s);
					}
			int missing = 0;
			for (auto& s : d.steps)
				for (auto key : { "lines", "doneLines" })
					for (auto& l : s.value(key, json::array()))
						if (l.is_string() && !d.lines.contains(l.get<std::string>())) {
							++missing;
							logger::warn("story: step {} uses unknown line {}", s.value("id", ""), l.get<std::string>());
						}
			d.ok = !d.lines.empty() && !d.steps.empty();
			logger::info("story: {} lines, {} tutorial steps, {} ambient entries, {} unknown line reference(s)", d.lines.size(), d.steps.size(),
				d.story.value("ambient", json::array()).size(), missing);
			g_d = std::move(d);
		}

		const json& S() { return g_d.story; }
		const json& Sub(const char* k)
		{
			static const json empty = json::object();
			auto it = S().find(k);
			return it != S().end() && it->is_object() ? *it : empty;
		}
		// 11.12. perf 2: member of a JSON object by reference (value(k, json::object()) copies the whole sub-object; used per frame)
		const json& JObj(const json& o, const char* k)
		{
			static const json empty = json::object();
			if (!o.is_object()) return empty;
			auto it = o.find(k);
			return it != o.end() && it->is_object() ? *it : empty;
		}
		const json& JArr(const json& o, const std::string& k)
		{
			static const json empty = json::array();
			if (!o.is_object()) return empty;
			auto it = o.find(k);
			return it != o.end() && it->is_array() ? *it : empty;
		}

		// ------------------------------------------------------------------------------------------- forms
		RE::TESForm* Form(const std::string& edid) { return edid.empty() ? nullptr : EspIndex::Lookup(edid); }
		RE::TESObjectREFR* Ref(const std::string& edid)
		{
			auto f = Form(edid);
			return f ? f->As<RE::TESObjectREFR>() : nullptr;
		}
		std::string Hex(RE::FormID id) { return std::format("{:08X}", id); }

		RE::TESForm* ParseFormSpec(const std::string& spec)  // "0FE68D|Skyrim.esm" or EditorID
		{
			auto bar = spec.find('|');
			if (bar == std::string::npos) return Form(spec);
			try {
				auto id = static_cast<RE::FormID>(std::stoul(spec.substr(0, bar), nullptr, 16));
				if (auto dh = RE::TESDataHandler::GetSingleton()) return dh->LookupForm(id, spec.substr(bar + 1));
			} catch (...) {}
			return nullptr;
		}

		RE::PlayerCharacter* PC() { return RE::PlayerCharacter::GetSingleton(); }

		std::string WorldOf(RE::TESObjectREFR* r)
		{
			if (!r) return {};
			auto ws = r->GetWorldspace();
			if (!ws) {   // 14.12.2026 restaurant tutorial: the restaurant cell counts as its own world (player and whoever is in there with him)
				auto pc = PC();
				if (pc && Restaurant::World::PlayerInRestaurant() && r->GetParentCell() == pc->GetParentCell()) return "restaurant";
				return "interior";
			}
			std::string e = ws->GetFormEditorID() ? ws->GetFormEditorID() : "";
			e = Lower(e);
			if (e == "ee_gardenworld") return "garden";
			if (e == "ee_forestworld") return "forest";
			if (e == "ee_forestnightworld") return "night";
			return "skyrim";
		}

		bool HourIn(const json& range, double h)
		{
			if (!range.is_array() || range.size() != 2) return true;
			double a = range[0].get<double>(), b = range[1].get<double>();
			return a <= b ? (h >= a && h < b) : (h >= a || h < b);
		}

		// ------------------------------------------------------------------------------------------- save state
		json g_s = json::object();  // State::flags["story"] mirror (game thread)
		std::mutex g_statusLock;
		std::string g_status;

		void Persist()
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			st.flags["story"] = g_s;
			st.Touch();
		}
		json& Tut()
		{
			if (!g_s["tut"].is_object()) g_s["tut"] = json::object();
			return g_s["tut"];
		}
		json& Obj(const char* k)
		{
			if (!g_s[k].is_object()) g_s[k] = json::object();
			return g_s[k];
		}
		int QuestStage(const std::string& q) { return Obj("quests").value(q, -1); }
		void SetQuest(const std::string& q, int stage)
		{
			Obj("quests")[q] = stage;
			Persist();
			logger::info("story: quest {} -> stage {}", q, stage);
		}
		bool TvInGarden() { return Obj("thornvale").value("inGarden", false); }
		bool StepDone(const std::string& id) { return Tut().value("done", json::object()).value(id, false); }

		// ------------------------------------------------------------------------------------------- speech
		struct Pending
		{
			std::string id, ctx;
			int         prio{ 0 };
			bool        hasAt{ false };   // 10.12.: played at a fixed world position (corrupted fairies: the fairy may be gone soon)
			RE::NiPoint3 at{};
			double      expires{ 0.0 };   // > 0: dropped if it could not start until then
			RE::ObjectRefHandle src;      // C2b: the speaking actor (boss) - gone / disabled / dead at the start = line dropped
			bool        hasSrc{ false };
			double      preGap{ 0.0 };    // 19.12. (user): extra silence before this line starts (Lumi after Nightshade's last words)
		};
		struct Playing
		{
			std::string        id, speaker, ctx;
			int                prio{ 0 };
			double             start{ 0 }, end{ 0 };
			bool               audio{ false };
			bool               known{ false };   // 22.12.: audio length read from the file (AudioSeconds) - the line ends on time
			RE::BSSoundHandle  sound;
			// 11.12.2026 (user): voices get quieter with distance (the engine's 3D attenuation of BuildSoundDataFromFile sounds did not
			// work audibly) - SpeechTick sets the volume from the distance speaker <-> player (talk window lines stay full)
			bool               hasAt{ false };
			RE::NiPoint3       at{};
			double             nextVolLog{ 0.0 };
			float              lastVol{ -1.0f };
			bool               paused{ false };    // runde 4: a game menu (wait / sleep, inventory, map ...) is open - line on hold
			double             pausedAt{ 0.0 };
		};
		std::deque<Pending>                     g_queue;
		std::optional<Playing>                  g_play;
		std::atomic_bool                        g_storyBusy{ false };   // 18.12.2026 ticker pace (see StartTicker)
		double                                  g_nextStart = 0.0;
		double                                  g_bossLineEnd = -1e9;   // 19.12.: end of the last boss / story line (ambient keeps its distance)
		std::unordered_map<std::string, double> g_speakerFree;   // speaker -> real time of the end of their last line
		std::unordered_map<std::string, std::string> g_lastPick;  // ambient entry -> last line (no direct repeat)

		const json& SpeakerCfg(const std::string& speaker) { return JObj(Sub("speakers"), speaker.c_str()); }   // 11.12. perf 2: by reference

		std::string FindAudio(const std::string& id, const std::string& speaker)
		{
			auto& v = g_d.voices;
			if (auto mi = v.find("map"); mi != v.end() && mi->is_object() && mi->contains(id) && (*mi)[id].is_string()) {   // 11.12. perf 2: no copy of the whole map
				auto p = (*mi)[id].get<std::string>();
				if (std::filesystem::exists(std::filesystem::path("Data") / p)) return p;
			}
			auto folder = SpeakerCfg(speaker).value("folder", Lower(speaker));
			for (auto& pat : v.value("search", json::array({ "Sound\\Delicious\\Voice\\{folder}\\{id}" }))) {
				if (!pat.is_string()) continue;
				std::string base = pat.get<std::string>();
				for (auto [k, r] : { std::pair<std::string, std::string>{ "{folder}", folder }, { "{id}", id } })
					for (auto pos = base.find(k); pos != std::string::npos; pos = base.find(k)) base.replace(pos, k.size(), r);
				for (auto& ext : v.value("extensions", json::array({ ".xwm", ".wav" })))
					if (ext.is_string() && std::filesystem::exists(std::filesystem::path("Data") / (base + ext.get<std::string>()))) return base + ext.get<std::string>();
			}
			return {};
		}

		RE::TESObjectREFR* SpeakerRef(const std::string& speaker)
		{
			auto r = Ref(SpeakerCfg(speaker).value("ref", std::string()));
			return r ? r : PC();
		}

		// 22.12.2026: the real length of a voice file, read from its header (loose files under Data\). A sound built with
		// BuildSoundDataFromFile often keeps reporting IsPlaying() long after it ended, so a line waited for its 30 s cap
		// (Lumi's talk window opened ~30 s late). xWMA: last 'dpds' entry = decoded PCM bytes; WAV: data size / byte rate.
		// 0 = unknown (e.g. packed in a BSA) -> the old 30 s cap with the IsPlaying check stays.
		double AudioSeconds(const std::string& rel)
		{
			static std::unordered_map<std::string, double> cache;
			if (auto it = cache.find(rel); it != cache.end()) return it->second;
			double secs = 0.0;
			std::string path = "Data\\" + g_d.voices.value("pathPrefix", std::string("")) + rel;
			if (std::ifstream f(path, std::ios::binary); f) {
				auto rd = [&](void* p, std::size_t n) { return static_cast<bool>(f.read(static_cast<char*>(p), static_cast<std::streamsize>(n))); };
				char riff[4], kind[4];
				std::uint32_t sz = 0;
				if (rd(riff, 4) && rd(&sz, 4) && rd(kind, 4) && std::memcmp(riff, "RIFF", 4) == 0) {
					const bool xwma = std::memcmp(kind, "XWMA", 4) == 0;
					std::uint32_t rate = 0, byteRate = 0, dataSize = 0, pcmBytes = 0;
					std::uint16_t channels = 0, bits = 16;
					char id[4];
					while (rd(id, 4) && rd(&sz, 4)) {
						auto next = static_cast<std::streamoff>(f.tellg()) + sz + (sz & 1);
						if (std::memcmp(id, "fmt ", 4) == 0 && sz >= 16) {
							std::uint16_t tag;
							std::uint16_t align;
							rd(&tag, 2); rd(&channels, 2); rd(&rate, 4); rd(&byteRate, 4); rd(&align, 2); rd(&bits, 2);
						} else if (std::memcmp(id, "dpds", 4) == 0 && sz >= 4) {
							f.seekg(static_cast<std::streamoff>(sz) - 4, std::ios::cur);
							rd(&pcmBytes, 4);
						} else if (std::memcmp(id, "data", 4) == 0)
							dataSize = sz;
						f.seekg(next);
					}
					const double pcmRate = static_cast<double>(rate) * channels * ((bits ? bits : 16) / 8.0);
					if (xwma && pcmBytes && pcmRate > 0) secs = pcmBytes / pcmRate;
					else if (dataSize && byteRate) secs = static_cast<double>(dataSize) / byteRate;
				}
			}
			if (secs > 120.0) secs = 0.0;   // implausible header -> unknown
			cache[rel] = secs;
			return secs;
		}

		bool PlayFile(const std::string& rel, RE::TESObjectREFR* at, RE::BSSoundHandle& h, const RE::NiPoint3* atPos = nullptr)
		{
			auto am = RE::BSAudioManager::GetSingleton();
			if (!am) return false;
			auto& v = g_d.voices;
			RE::BSResource::ID rid;
			std::string path = v.value("pathPrefix", std::string("")) + rel;
			rid.GenerateFromPath(path.c_str());
			DisAV::SoundFromFile(am, h, rid, v.value("flags", 26u), v.value("priority", 1u));
			if (!h.IsValid()) {
				logger::warn("story: audio {} could not be built", path);
				return false;
			}
			h.SetVolume(static_cast<float>(JNum(v, "volume", 1.0)));
			if (atPos && v.value("positional", true)) h.SetPosition(*atPos);
			else if (at && v.value("positional", true))
				if (auto n = at->Get3D()) h.SetObjectToFollow(n);
			return h.Play();
		}

		bool IsSpeaking(const std::string& speaker) { return g_play && g_play->speaker == speaker; }
		bool CtxBusy(const std::string& ctx)
		{
			if (g_play && g_play->ctx == ctx) return true;
			return std::ranges::any_of(g_queue, [&](auto& p) { return p.ctx == ctx; });
		}

		void StopCurrent()
		{
			if (!g_play) return;
			if (g_play->audio) g_play->sound.Stop();
			g_speakerFree[g_play->speaker] = Now();
			g_play.reset();
			StoryUI::ClearSubtitle();
		}

		void Speak(const std::string& id, int prio, const std::string& ctx)
		{
			auto li = g_d.lines.find(id);
			if (li == g_d.lines.end()) {
				logger::warn("story: line {} unknown", id);
				return;
			}
			if (li->second.retired) {
				logger::warn("story: line {} is retired - not played", id);
				return;
			}
			if (prio < kPrioTutorial) {  // short lines: at most one waiting, older ones expire
				std::erase_if(g_queue, [&](auto& p) { return p.prio < kPrioTutorial && p.prio <= prio; });
				if (g_play && g_play->prio <= kPrioAmbient && prio > g_play->prio) StopCurrent();
			} else if (g_play && g_play->prio <= kPrioBanter) {
				StopCurrent();
			}
			Pending p{ id, ctx, prio };
			if (prio >= kPrioTutorial) {  // sequences keep their order but go before short comments
				auto it = std::ranges::find_if(g_queue, [](auto& q) { return q.prio < kPrioTutorial; });
				g_queue.insert(it, p);
				Area::Wake();   // 23.12.2026: tutorial / quest lines wake the sleeping ticker too
			} else {
				g_queue.push_back(p);
				Area::Wake();   // 18.12.2026: a line to say - the ticker runs at full pace again
			}
		}

		// short positional line from a world point (corrupted fairies): never queues behind more than one line, expires quickly
		bool SpeakAtPos(const std::string& id, const RE::NiPoint3& at, int prio, double maxWait)
		{
			if (!g_d.lines.contains(id)) return false;
			if (g_play && g_play->prio > prio) return false;   // something more important is talking: skip, no spam later
			if (std::ranges::any_of(g_queue, [](auto& q) { return q.hasAt; })) return false;
			Speak(id, prio, "fairy");
			if (!g_queue.empty() && g_queue.back().id == id) {
				g_queue.back().hasAt = true;
				g_queue.back().at = at;
				g_queue.back().expires = Now() + maxWait;
			}
			return true;
		}

		void ClearCtx(const std::string& ctx)
		{
			std::erase_if(g_queue, [&](auto& p) { return p.ctx == ctx; });
			if (g_play && g_play->ctx == ctx) StopCurrent();
		}

		void TalkLineChanged(const std::string& speaker, const std::string& text);  // forward

		// runde 4 (user): Lumi / Thornvale stay silent while the wait / sleep menu or another game menu is open and continue
		// afterwards. Our own Prisma talk window is no game menu (lines of the talk window keep playing there).
		bool GameMenuOpen()
		{
			auto ui = RE::UI::GetSingleton();
			if (!ui) return false;
			static const std::array<std::string_view, 20> kMenus{ RE::SleepWaitMenu::MENU_NAME, RE::InventoryMenu::MENU_NAME, RE::MagicMenu::MENU_NAME,
				RE::MapMenu::MENU_NAME, RE::JournalMenu::MENU_NAME, RE::StatsMenu::MENU_NAME, RE::TweenMenu::MENU_NAME, RE::ContainerMenu::MENU_NAME,
				RE::BarterMenu::MENU_NAME, RE::FavoritesMenu::MENU_NAME, RE::LockpickingMenu::MENU_NAME, RE::BookMenu::MENU_NAME,
				RE::DialogueMenu::MENU_NAME, RE::CraftingMenu::MENU_NAME, RE::LevelUpMenu::MENU_NAME, RE::Console::MENU_NAME,
				RE::LoadingMenu::MENU_NAME, RE::MainMenu::MENU_NAME, RE::GiftMenu::MENU_NAME, RE::TrainingMenu::MENU_NAME };
			for (auto m : kMenus)
				if (ui->IsMenuOpen(m)) return true;
			return false;
		}

		void SpeechTick()
		{
			double t = Now();
			const auto& sp = Sub("speech");
			{
				bool hold = GameMenuOpen() && !(g_play && g_play->ctx == "talk");
				if (hold) {
					if (g_play && !g_play->paused) {
						g_play->paused = true;
						g_play->pausedAt = t;
						if (g_play->audio) g_play->sound.Pause();
						static int n = 0;
						if (n++ < 10) logger::info("story: line {} paused - game menu open", g_play->id);
					}
					return;   // nothing new starts while a game menu is open
				}
				if (g_play && g_play->paused) {
					double held = t - g_play->pausedAt;
					g_play->paused = false;
					g_play->start += held;
					g_play->end += held;
					if (g_play->audio && !g_play->sound.Play()) g_play->end = t;   // resume; a sound that cannot resume ends the line
					auto name = SpeakerCfg(g_play->speaker).value("name", g_play->speaker);
					if (auto li = g_d.lines.find(g_play->id); li != g_d.lines.end())
						StoryUI::Subtitle(name, li->second.text, g_play->audio ? 0.0 : (std::max)(1.0, g_play->end - t));
				}
			}
			if (g_play && g_play->audio && g_play->ctx != "talk") {
				auto pc = PC();
				RE::NiPoint3 src = g_play->at;
				bool have = g_play->hasAt;
				if (!have)
					if (auto r = Ref(SpeakerCfg(g_play->speaker).value("ref", std::string())); r && r->Get3D()) {
						src = r->Get3D()->world.translate;
						have = true;
					}
				if (pc && have) {
					auto& V = g_d.voices;
					double d = src.GetDistance(pc->GetPosition());
					double full = JNum(V, "fullVolumeDist", 300.0), mx = JNum(sp, "maxDist", 3500.0), lo = JNum(V, "minVolumeAtMaxDist", 0.18);
					double f = d <= full ? 1.0 : std::clamp(1.0 - (1.0 - lo) * std::log(d / full) / std::log((std::max)(full * 1.01, mx) / full), lo * 0.5, 1.0);
					float  vol = static_cast<float>(JNum(V, "volume", 1.0) * f);
					if (std::abs(vol - g_play->lastVol) > 0.01f) {
						g_play->sound.SetVolume(vol);
						if (g_play->hasAt) g_play->sound.SetPosition(src);
						g_play->lastVol = vol;
					}
					if (t >= g_play->nextVolLog) {
						g_play->nextVolLog = t + 2.0;
						logger::info("story: voice {} volume {:.2f} at distance {:.0f}", g_play->id, vol, d);
					}
				}
			}
			if (g_play) {
				bool over = t >= g_play->end;
				if (g_play->audio && t - g_play->start > 0.6)   // 19.12.: a sound that keeps reporting "playing" ends at the latest at its end time (30 s) - the tutorial waited forever
					over = (!g_play->sound.IsPlaying() && t >= g_play->start + JNum(sp, "minSeconds", 2.0) * 0.5) || t >= g_play->end;
				if (over && g_play->audio && t >= g_play->end && g_play->sound.IsPlaying()) {
					g_play->sound.Stop();
					if (!g_play->known) logger::warn("story: line {} still reported playing after {:.0f} s - ended", g_play->id, t - g_play->start);
				}
				if (over) {
					g_speakerFree[g_play->speaker] = t;
					// 11.12. round 3 (user: tutorial lines still rattled off): tutorial lines (step:/done:) get their own, longer gap
					bool tut = g_play->ctx.starts_with("step:") || g_play->ctx.starts_with("done:");
					if (g_play->ctx == "boss") g_bossLineEnd = t;
					g_play.reset();
					StoryUI::ClearSubtitle();
					g_nextStart = t + (tut ? JNum(sp, "tutorialGapSeconds", 2.2) : JNum(sp, "gapSeconds", 0.35)) * UISettings::SpeechPauseScale();
				}
			}
			if (g_play || g_queue.empty() || t < g_nextStart) return;
			if (g_queue.front().preGap > 0.0) {   // 19.12.: the pause starts when the line before it has ended
				g_nextStart = t + g_queue.front().preGap * UISettings::SpeechPauseScale();
				logger::info("story: {} waits {:.1f} s before it starts", g_queue.front().id, g_queue.front().preGap);
				g_queue.front().preGap = 0.0;
				return;
			}
			if (g_queue.front().ctx.starts_with("ambient:")) {   // 19.12. (user: speech spacing): idle chatter never right after a boss scene
				double quiet = g_bossLineEnd + JNum(sp, "ambientAfterBossSeconds", 12.0) * UISettings::SpeechPauseScale();
				if (t < quiet) {   // other lines behind it may go first; the idle line waits
					auto it = std::ranges::find_if(g_queue, [](auto& q) { return !q.ctx.starts_with("ambient:"); });
					if (it == g_queue.end()) { g_nextStart = quiet; return; }
					auto other = *it;
					g_queue.erase(it);
					g_queue.push_front(other);
				}
			}
			auto p = g_queue.front();
			g_queue.pop_front();
			if (p.expires > 0.0 && t > p.expires) return;   // a fairy line that came too late
			auto& ln = g_d.lines[p.id];
			// 10.12. user: a character only speaks when it is near the player - checked when EVERY line starts (also queued ones);
			// a speaker that is gone (dead / purified and left / removed) never speaks again. Talk-window lines are face to face.
			if (auto pc = PC(); pc && p.ctx != "talk") {
				double       maxD = JNum(sp, "maxDist", 3500.0);
				RE::NiPoint3 where{};
				bool         have = false;
				std::string  why;
				if (p.hasSrc) {
					auto r = p.src.get();
					auto a = r ? r->As<RE::Actor>() : nullptr;
					if (!r || r->IsDisabled() || r->IsDeleted() || (a && a->IsDead()))
						why = "speaker gone";
					else {
						where = r->GetPosition();
						have = WorldOf(r.get()) == WorldOf(pc);
						if (!have) why = "speaker in another world";
					}
				} else if (p.hasAt) {
					where = p.at;
					have = true;
				} else if (auto r = Ref(SpeakerCfg(ln.speaker).value("ref", std::string()))) {
					if (r->IsDisabled() || WorldOf(r) != WorldOf(pc)) why = "speaker not here";
					else {
						where = r->GetPosition();
						have = true;
					}
				}
				if (why.empty() && have && where.GetDistance(pc->GetPosition()) > maxD) why = std::format("too far ({:.0f})", where.GetDistance(pc->GetPosition()));
				if (!why.empty()) {
					logger::info("story: line {} ({}) dropped - {}", p.id, ln.speaker, why);
					return;
				}
				if (p.hasSrc && !p.hasAt) {   // positional at the speaker
					p.hasAt = true;
					p.at = where;
				}
			}
			Playing pl;
			pl.id = p.id;
			pl.speaker = ln.speaker;
			pl.ctx = p.ctx;
			pl.prio = p.prio;
			pl.start = t;
			double secs = std::clamp(JNum(sp, "baseSeconds", 1.3) + JNum(sp, "secondsPerChar", 0.062) * static_cast<double>(ln.text.size()),
				JNum(sp, "minSeconds", 2.0), JNum(sp, "maxSeconds", 9.0));
			auto file = FindAudio(p.id, ln.speaker);
			if (!file.empty()) {
				pl.audio = PlayFile(file, SpeakerRef(ln.speaker), pl.sound, p.hasAt ? &p.at : nullptr);
				if (pl.audio) {
					double len = AudioSeconds(file);
					pl.known = len > 0.0;
					secs = pl.known ? len + JNum(sp, "audioTailSeconds", 0.35) : (std::max)(secs, 30.0);   // unknown length: ends when the sound stops, 30 s at most
				}
			}
			pl.end = t + secs;
			pl.hasAt = p.hasAt;
			pl.at = p.at;
			auto name = SpeakerCfg(ln.speaker).value("name", ln.speaker);
			StoryUI::Subtitle(name, ln.text, pl.audio ? 0.0 : secs);
			TalkLineChanged(ln.speaker, ln.text);
			logger::info("story: say {} ({}{}, prio {}, {})", p.id, ln.speaker, pl.audio ? ", audio " + file : std::string(", subtitle only"), p.prio, p.ctx);
			g_play = std::move(pl);
		}

		// ------------------------------------------------------------------------------------------- Lumi
		struct LumiRt
		{
			RE::FormID   id{ 0 };
			RE::NiPoint3 pos{}, legFrom{}, goal{};
			bool         havePos{ false }, waiting{ false };
			// 12.12. smooth flight: velocity, filtered ground height / arc, own phases for wings and swirl (no jumps when the speed changes)
			RE::NiPoint3 vel{};
			float        groundS{ -1e9f }, lift{ 0.0f }, wingPhase{ 0.0f }, swirlPhase{ 0.0f }, talkS{ 0.0f }, flyS{ 0.0f };
			bool         facingFlight{ false };
			bool         showUp{ false };    // 12.12.: this goal may be above chest height (she points at something tall)
			bool         stopOn{ false };    // something stands between her and a near goal: she stops in front of it
			RE::NiPoint3 stopAt{};
			int          besideIdx{ -2 };    // the spot beside a resting point is chosen once per visit
			RE::NiPoint3 besideDir{ 0, -1, 0 };
			bool         leading{ false };   // 12.12.: flies a few steps ahead of the player towards a far target
			float        heading{ 0.0f };
			double       t{ 0.0 }, waitUntil{ 0.0 };
			std::string  mode = "roam";   // roam | target | follow | home
			std::string  targetRef;
			float        targetDz{ 150.0f };
			int          roamIdx{ -1 };
			double       moveRequested{ 0.0 };
			RE::NiAVObject* root{ nullptr };
			RE::NiAVObject *body{ nullptr }, *wingL{ nullptr }, *wingR{ nullptr }, *spark[3]{}, *swirl{ nullptr };
			// 10.12. fix (user test: voice heard, Lumi never seen): outside the garden she roams loosely around the player
			RE::NiPoint3 wanderGoal{}, wanderCenter{};
			bool         wanderHave{ false };
			// 10.12. (user decision): forest companion on request - she flies to nearby dark stones and gives light pulses
			RE::FormID   pulseStone{ 0 };
			double       nextPulse{ 0.0 }, nextSearch{ 0.0 };
			std::string  lastWorld;
			// 11.12.2026: visible pulse = charge (she brightens) -> bolt in flight -> impact (LumiFrame drives it frame by frame)
			int          pulsePhase{ 0 };   // 0 idle, 1 charging, 2 bolt in flight
			RE::FormID   fxStone{ 0 };
			double       phaseAt{ 0.0 }, chargeStart{ 0.0 }, releaseAt{ -100.0 };
			RE::NiPoint3 fxPos{}, boltFrom{};
		} g_lumi;

		RE::TESObjectREFR* LumiRef() { return g_lumi.id ? RE::TESForm::LookupByID<RE::TESObjectREFR>(g_lumi.id) : nullptr; }

		// runde 4 (user): a directed message of Lumi (garden hints: weeds, water, pests, disease, frost, ripe; first-time news) -
		// she first flies to the player (in front of them, at a height that can be targeted), says it there and then goes back to
		// what she did before. Idle chatter stays where she is.
		struct LumiHint
		{
			bool        on{ false };
			int         phase{ 0 };   // 0 flying to the player, 1 speaking, 2 short linger
			std::string line, ctx, prevMode, prevRef;
			float       prevDz{ 150.0f };
			double      started{ 0.0 }, phaseAt{ 0.0 };
		} g_hint;

		void LumiTarget(const std::string& mode, const std::string& ref = {}, float dz = 150.0f)
		{
			if (g_lumi.mode != mode || g_lumi.targetRef != ref) g_lumi.waiting = false;
			g_lumi.mode = mode;
			g_lumi.targetRef = ref;
			g_lumi.targetDz = dz;
			g_lumi.legFrom = g_lumi.pos;
		}

		// 23.12.2026 start quest DIS_MQ00 (defined further down): Lumi on the road
		bool MqGoal(RE::NiPoint3& out);
		bool MqLumiWorld();

		RE::NiMatrix3 RotZ(float a)  // Skyrim heading (clockwise from north)
		{
			RE::NiMatrix3 m;
			float c = std::cos(a), s = std::sin(a);
			m.entry[0][0] = c; m.entry[0][1] = s; m.entry[0][2] = 0;
			m.entry[1][0] = -s; m.entry[1][1] = c; m.entry[1][2] = 0;
			m.entry[2][0] = 0; m.entry[2][1] = 0; m.entry[2][2] = 1;
			return m;
		}
		RE::NiMatrix3 RotY(float a)
		{
			RE::NiMatrix3 m;
			float c = std::cos(a), s = std::sin(a);
			m.entry[0][0] = c; m.entry[0][1] = 0; m.entry[0][2] = s;
			m.entry[1][0] = 0; m.entry[1][1] = 1; m.entry[1][2] = 0;
			m.entry[2][0] = -s; m.entry[2][1] = 0; m.entry[2][2] = c;
			return m;
		}

		// ---- 11.12. dynamic tutorial targets: "@darkstone" (nearest standing dark stone), "@fishspot" (nearest loaded fishing spot)
		std::vector<RE::ObjectRefHandle> g_fishSpots;   // registered by DIS_FishSpot OnLoad (DIS.FishSpotLoaded), no scans
		RE::FormID g_dynTarget = 0;
		double     g_dynNext = 0.0;
		void FishModelSync(RE::TESObjectREFR* r, bool atLoad)
		{
			auto n = r ? r->Get3D() : nullptr;
			if (!n) return;
			float dz = r->GetPositionZ() - n->world.translate.z;
			if (std::abs(dz) < 1.5f) return;
			r->Update3DPosition(true);
			bool hard = false;
			if (std::abs(r->GetPositionZ() - n->world.translate.z) > 1.5f) {
				hard = true;
				n->local.translate = r->GetPosition();
				RE::NiUpdateData ud;
				n->Update(ud);
			}
			static int logs = 0;
			if (logs++ < 12) logger::info("story: fishing spot {:08X} model moved to its position ({:+.0f}{}{}), now {:.0f}", r->GetFormID(), dz, atLoad ? ", at load" : ", later", hard ? ", direct" : "", n->world.translate.z);
		}
		RE::TESObjectREFR* NearestFishSpot(const RE::NiPoint3& p, float maxD)
		{
			RE::TESObjectREFR* best = nullptr;
			float bd = maxD;
			std::erase_if(g_fishSpots, [](auto& h) { auto r = h.get(); return !r || r->IsDisabled() || !r->Is3DLoaded(); });
			for (auto& h : g_fishSpots)
				if (auto r = h.get().get()) {
					float d = r->GetPosition().GetDistance(p);
					if (d < bd) bd = d, best = r;
				}
			return best;
		}
		RE::TESObjectREFR* DynRef(const std::string& t);
		RE::TESObjectREFR* TargetRef()
		{
			return DynRef(g_lumi.targetRef);
		}
		RE::TESObjectREFR* DynRef(const std::string& t)
		{
			if (t.empty() || t[0] != '@') return Ref(t);
			auto pc = PC();
			if (!pc) return nullptr;
			static std::string lastKind;
			if (lastKind != t) {
				lastKind = t;
				g_dynTarget = 0;
			}
			auto cur = g_dynTarget ? RE::TESForm::LookupByID<RE::TESObjectREFR>(g_dynTarget) : nullptr;
			if (cur && cur->IsDisabled()) cur = nullptr;
			if (!cur || Now() >= g_dynNext) {
				g_dynNext = Now() + 2.0;
				RE::TESObjectREFR* n = t == "@darkstone" ? ForestProg::NearestDarkstone(pc->GetPosition(), 6000.0f) : t == "@fishspot" ? NearestFishSpot(pc->GetPosition(), 9000.0f) :
				                       t == "@forage" ? KeenEye::NearestForage(pc->GetPosition(), 3500.0f) : nullptr;   // block 5: seed lesson
				if (n && (!cur || n == cur || !cur->Is3DLoaded())) cur = n;
				if (!cur && n) cur = n;
				g_dynTarget = cur ? cur->GetFormID() : 0;
			}
			return cur;
		}

		// 11.12. fix (user): Lumi hovered INSIDE tall targets (stump, cave). Small targets: above their 3D bound; big ones (radius >
		// lumi.bigTargetRadius 240): beside them, on the side the player came from (direction fixed per target).
		float        LumiUp() { return static_cast<float>(JNum(Sub("lumi"), "maxUp", 90.0)); }   // chest height of the player
		RE::FormID   g_boundsRef = 0;
		RE::NiPoint3 g_boundsDir{ 0, -1, 0 };
		void OutsideBounds(RE::TESObjectREFR* r, RE::NiPoint3& out, RE::Actor* pc)
		{
			auto root = r->Get3D();
			if (!root) return;
			auto  c = root->worldBound.center;
			float rad = root->worldBound.radius;
			if (rad < 1.0f || rad > 5000.0f) return;
			// 11.12. round 3 (user screenshot: Lumi waited metres away from the tutorial stump): the 3D bound SPHERE of nodes / stumps
			// is much larger than the object (roots, collision, effects) -> "big target" -> she went beside it. The object bounds
			// (OBND x scale) decide now: narrow objects -> above their top, only really wide ones -> beside them.
			{
				auto  bmin = r->GetBoundMin(), bmax = r->GetBoundMax();
				float sc = r->GetScale();
				float half = sc * (std::max)({ std::abs(bmin.x), std::abs(bmax.x), std::abs(bmin.y), std::abs(bmax.y) });
				float top = r->GetPositionZ() + sc * bmax.z;
				if (half > 1.0f && bmax.z > bmin.z) {
					const auto& L0 = Sub("lumi");
					if (half <= JNum(L0, "bigTargetRadius", 240.0)) {
						out.z = (std::max)(out.z, top + static_cast<float>(JNum(L0, "aboveBoundsDz", 45.0)));
						return;
					}
					rad = half;
					c = r->GetPosition();
				}
			}
			const auto& L = Sub("lumi");
			if (rad <= JNum(L, "bigTargetRadius", 240.0)) {
				out.z = (std::max)(out.z, c.z + rad * 0.85f + static_cast<float>(JNum(L, "aboveBoundsDz", 45.0)));
				return;
			}
			if (g_boundsRef != r->GetFormID()) {
				g_boundsRef = r->GetFormID();
				RE::NiPoint3 from = pc ? pc->GetPosition() : g_lumi.pos;
				RE::NiPoint3 d{ from.x - c.x, from.y - c.y, 0.0f };
				float l = std::hypot(d.x, d.y);
				g_boundsDir = l > 1.0f ? RE::NiPoint3{ d.x / l, d.y / l, 0.0f } : RE::NiPoint3{ 0.0f, -1.0f, 0.0f };
			}
			float k = rad * 0.9f + 60.0f;
			out.x = c.x + g_boundsDir.x * k;
			out.y = c.y + g_boundsDir.y * k;
		}

		// 12.12. (user: "Lumi flies way too high, at most chest height of the player"): she rests BESIDE things, not above them
		void BesideRef(RE::TESObjectREFR* r, int idx, RE::NiPoint3& out)
		{
			auto  c = r->GetPosition();
			auto  bmin = r->GetBoundMin(), bmax = r->GetBoundMax();
			float half = r->GetScale() * (std::max)({ std::abs(bmin.x), std::abs(bmax.x), std::abs(bmin.y), std::abs(bmax.y) });
			if (g_lumi.besideIdx != idx) {
				g_lumi.besideIdx = idx;
				RE::NiPoint3 d{ g_lumi.pos.x - c.x, g_lumi.pos.y - c.y, 0.0f };
				float        l = std::hypot(d.x, d.y);
				g_lumi.besideDir = l > 1.0f ? RE::NiPoint3{ d.x / l, d.y / l, 0.0f } : RE::NiPoint3{ 0.0f, -1.0f, 0.0f };
			}
			float k = std::clamp(half + 45.0f, 60.0f, 260.0f);
			out = { c.x + g_lumi.besideDir.x * k, c.y + g_lumi.besideDir.y * k, c.z + LumiUp() };
		}
		// line of sight against walls, rocks, furniture, trees (the layer the NPCs' sight uses); returns the free part 0..1
		float FreeWay(const RE::NiPoint3& a, const RE::NiPoint3& b)
		{
			auto tes = RE::TES::GetSingleton();
			if (!tes) return 1.0f;
			const float     k = RE::bhkWorld::GetWorldScale();
			RE::bhkPickData pick;
			pick.rayInput.from = RE::hkVector4(a.x * k, a.y * k, a.z * k, 0.0f);
			pick.rayInput.to = RE::hkVector4(b.x * k, b.y * k, b.z * k, 0.0f);
			DisAV::SetFilter(pick.rayInput.filterInfo, static_cast<std::uint32_t>(RE::COL_LAYER::kLOS));
			tes->Pick(pick);
			return pick.rayOutput.HasHit() ? std::clamp(pick.rayOutput.hitFraction, 0.0f, 1.0f) : 1.0f;
		}
		// ground height her chest-height limit counts from: the land under her, near the player also the floor he stands on
		float LumiBase()
		{
			float g = g_lumi.groundS;
			if (auto pc = PC()) {
				auto p = pc->GetPosition();
				bool close = std::hypot(p.x - g_lumi.pos.x, p.y - g_lumi.pos.y) < 500.0f;
				bool his = g_lumi.mode == "follow" || g_lumi.mode == "hint" || g_lumi.leading;
				if (g < -1e8f || (close && his)) return (std::max)(g, p.z);
				if (close && p.z > g && p.z - g < 90.0f) return p.z;
			}
			return g;
		}
		// 5x per second: is something in the way at chest height? Far goal -> rise only as much as needed; near goal -> stop before it
		void LumiObstacles(const RE::NiPoint3& goal)
		{
			float base = LumiBase(), h = LumiUp(), lift = 0.0f;
			g_lumi.stopOn = false;
			if (base < -1e8f) { g_lumi.lift = 0.0f; return; }
			auto  p = g_lumi.pos;
			float dx = goal.x - p.x, dy = goal.y - p.y, len = std::hypot(dx, dy);
			if (len > 15.0f) {
				float        look = (std::min)(len, 320.0f);
				RE::NiPoint3 e{ p.x + dx / len * look, p.y + dy / len * look, base };
				float        lh = 0.0f;
				if (auto tes = RE::TES::GetSingleton(); tes && tes->GetLandHeight({ e.x, e.y, p.z + 2000.0f }, lh)) e.z = (std::max)(base - 250.0f, lh);
				auto way = [&](float up) {
					float a = FreeWay({ p.x, p.y, base + h + up - 16.0f }, { e.x, e.y, e.z + h + up - 16.0f });
					return a < 1.0f ? a : FreeWay({ p.x, p.y, base + h + up + 12.0f }, { e.x, e.y, e.z + h + up + 12.0f });
				};
				if (float f = way(0.0f); f < 1.0f) {
					if (len <= 200.0f) {
						float k = (std::max)(0.0f, f * look - 30.0f);
						g_lumi.stopOn = true;
						g_lumi.stopAt = { p.x + dx / len * k, p.y + dy / len * k, 0.0f };
					} else {
						for (float up : { 40.0f, 80.0f, 130.0f, 190.0f, 260.0f })
							if (way(up) >= 1.0f) {
								lift = up;
								break;
							}
					}
				}
			}
			// still above something (well, shed): stay up until she is past it
			float top = p.z + 15.0f, low = base + 25.0f;
			if (top > base + h + 25.0f)
				if (float f = FreeWay({ p.x, p.y, top }, { p.x, p.y, low }); f < 1.0f) lift = (std::max)(lift, (std::min)(top - f * (top - low) + 35.0f - base - h, 260.0f));
			if (lift > 5.0f && g_lumi.lift <= 5.0f) {
				static int logs = 0;
				if (logs++ < 40) logger::info("story: Lumi rises {:.0f} over something at ({:.0f}, {:.0f})", lift, p.x, p.y);
			}
			g_lumi.lift = lift;
		}

		bool GoalFor(RE::NiPoint3& out)
		{
			auto pc = PC();
			const auto& L = Sub("lumi");
			g_lumi.showUp = false;
			// runde 4: directed hint - in front of the player (slightly to the side), around chest / head height so she can be seen
			// and targeted in first person too
			if (g_lumi.mode == "hint") {
				if (!pc) return false;
				const json& h = JObj(L, "hint");
				float a = pc->GetAngleZ();
				float fwd = static_cast<float>(JNum(h, "front", 110.0)), side = static_cast<float>(JNum(h, "side", 35.0));
				auto  p = pc->GetPosition();
				out = { p.x + std::sin(a) * fwd + std::cos(a) * side, p.y + std::cos(a) * fwd - std::sin(a) * side, p.z + static_cast<float>(JNum(h, "up", 95.0)) };
				return true;
			}
			if (g_lumi.mode == "mq00") return MqGoal(out);   // 23.12.2026 start quest: crossroads / leading / inn door
			if (g_lumi.mode == "follow" || (g_lumi.mode == "target" && g_lumi.targetRef.empty())) {
				if (!pc) return false;
				// runde 4 (user: in first person she flew too high / behind the camera to target): own offsets in first person
				auto cam = RE::PlayerCamera::GetSingleton();
				bool fp = cam && cam->IsInFirstPerson();
				const json& f = JObj(L, fp ? "follow1p" : "follow");
				float a = pc->GetAngleZ();
				float side = static_cast<float>(JNum(f, "side", 85.0)), back = static_cast<float>(JNum(f, "back", -30.0));
				float sway = static_cast<float>(std::sin(g_lumi.t * 0.35) * (fp ? 10.0 : 35.0));   // 11.12.: small sway in 1st person (stays in view)
				auto  p = pc->GetPosition();
				// 13.12. (user: she turned with the player as if glued to him): her place beside him is kept in WORLD direction - it
				// moves along when he walks, but not when he only turns. Only when it drifts too far from her usual side (fp: out
				// of view) does she fly back to it.
				// She goes back to her side in an ARC around him (a straight line would cross the player, and the obstacle check
				// stopped her in front of him).
				static float phi = 0.0f, phiTo = 0.0f, lastT = 0.0f;
				static bool  have = false, wasFp = false;
				float sx = std::cos(a) * side + std::sin(a) * back, sy = -std::sin(a) * side + std::cos(a) * back, rad = std::hypot(sx, sy);
				auto wrap = [](float v) { while (v > 3.14159265f) v -= 6.2831853f; while (v < -3.14159265f) v += 6.2831853f; return v; };
				float ideal = std::atan2(sx, sy);
				float lim = static_cast<float>(JNum(f, "turnLimit", fp ? 40.0 : 100.0)) * 0.0174533f;
				if (!have || fp != wasFp || g_lumi.t - lastT > 2.0f) { phi = phiTo = ideal; have = true; wasFp = fp; }
				else if (std::fabs(wrap(phiTo - ideal)) > lim) phiTo = ideal;
				float step = static_cast<float>(JNum(f, "arcSpeed", 150.0)) * 0.0174533f * (std::max)(0.0f, static_cast<float>(g_lumi.t - lastT));
				float dphi = wrap(phiTo - phi);
				phi = std::fabs(dphi) <= step ? phiTo : wrap(phi + (dphi > 0.0f ? step : -step));
				lastT = static_cast<float>(g_lumi.t);
				float ox = std::sin(phi) * rad, oy = std::cos(phi) * rad;
				float on = (std::max)(1.0f, std::hypot(ox, oy));   // the sway stays: in and out along her side
				out = { p.x + ox * (1.0f + sway / on), p.y + oy * (1.0f + sway / on), p.z + static_cast<float>(JNum(f, "up", 135.0)) };
				return true;
			}
			if (g_lumi.mode == "target" || g_lumi.mode == "home") {
				auto r = g_lumi.mode == "home" ? Ref(L.value("lantern", std::string())) : TargetRef();
				if (!r && g_lumi.mode == "target" && !g_lumi.targetRef.empty() && g_lumi.targetRef[0] == '@' && pc) {
					// dynamic target not found yet (no dark stone / fishing spot loaded): she stays with the player meanwhile
					const json& f = JObj(L, "follow");
					float a = pc->GetAngleZ(), side = static_cast<float>(JNum(f, "side", 85.0));
					auto  p = pc->GetPosition();
					out = { p.x + std::cos(a) * side, p.y - std::sin(a) * side, p.z + static_cast<float>(JNum(f, "up", 135.0)) };
					return true;
				}
				// 12.12.: target in another world (the player went home in the middle of "find Thornvale") -> she stays with the player
				if (g_lumi.mode == "target" && r && pc && r->GetWorldspace() != pc->GetWorldspace()) {
					const json& f = JObj(L, "follow");
					float a = pc->GetAngleZ(), side = static_cast<float>(JNum(f, "side", 85.0));
					auto  p = pc->GetPosition();
					out = { p.x + std::cos(a) * side, p.y - std::sin(a) * side, p.z + static_cast<float>(JNum(f, "up", 135.0)) };
					return true;
				}
				if (!r || (pc && r->GetWorldspace() != pc->GetWorldspace())) return false;
				// 12.12. (user: Thornvale hides deeper in the forest): far targets in the forest - she LEADS the player (a few steps
				// ahead of him in the direction of the target, waits when he stops) instead of flying off and out of sight
				if (g_lumi.mode == "target" && pc) {
					auto pw = WorldOf(pc);
					if (pw == "forest" || pw == "night") {
						const json& ld = JObj(L, "lead");
						auto  p = pc->GetPosition();
						auto  d = r->GetPosition() - p;
						float d2 = std::hypot(d.x, d.y);
						if (d2 > static_cast<float>(JNum(ld, "from", 1000.0))) {
							float k = static_cast<float>(JNum(ld, "ahead", 420.0)) / d2;
							out = { p.x + d.x * k, p.y + d.y * k, p.z + static_cast<float>(JNum(ld, "up", 150.0)) };
							g_lumi.leading = true;
							return true;
						}
					}
				}
				out = r->GetPosition();
				if (g_lumi.mode == "home") {
					BesideRef(r, -1, out);
					return true;
				}
				out.z += (std::min)(g_lumi.targetDz, LumiUp());
				g_lumi.showUp = true;   // above the thing she shows (its top + a little), chest height if it is low
				OutsideBounds(r, out, pc);
				// 12.12.: at Thornvale she waits BESIDE him (seen from the player), never in front of his face while he speaks
				if (g_lumi.mode == "target" && pc && r == Ref(Sub("thornvale").value("ref", std::string("EE_ThornvaleRef")))) {
					auto  d = r->GetPosition() - pc->GetPosition();
					float l = std::hypot(d.x, d.y);
					if (l > 1.0f) {
						float side = static_cast<float>(JNum(L, "besideThornvale", 210.0));
						g_lumi.showUp = false;
						out = { r->GetPositionX() - d.y / l * side, r->GetPositionY() + d.x / l * side, r->GetPositionZ() + static_cast<float>(JNum(L, "besideThornvaleUp", 170.0)) };
					}
				}
				return true;
			}
			// roam between the points of the current world
			auto w = WorldOf(LumiRef());
			const json& pts = JArr(JObj(L, "roam"), w);
			if (pts.empty()) {
				// forest / night forest (no roam points): she wanders around the player, waits, comments, picks a new spot
				if (!pc || w != WorldOf(pc)) return false;
				if (g_lumi.pulseStone) {   // companion: hovering above a dark stone, pulsing light at it
					if (auto s = RE::TESForm::LookupByID<RE::TESObjectREFR>(g_lumi.pulseStone); s && !s->IsDisabled()) {
						auto  sp = s->GetPosition();
						auto  mn = s->GetBoundMin(), mx = s->GetBoundMax();
						float half = s->GetScale() * (std::max)({ std::abs(mn.x), std::abs(mx.x), std::abs(mn.y), std::abs(mx.y) });
						float a = static_cast<float>(g_lumi.t * 0.6), k = std::clamp(half + 50.0f, 80.0f, 190.0f);   // around it, not on top
						out = { sp.x + std::cos(a) * k, sp.y + std::sin(a) * k, sp.z + LumiUp() };
						return true;
					}
					g_lumi.pulseStone = 0;
				}
				const json& wd = JObj(L, "wander");
				auto pp = pc->GetPosition();
				float rmin = static_cast<float>(JNum(wd, "minDist", 140.0)), rmax = static_cast<float>(JNum(wd, "maxDist", 420.0));
				if (!g_lumi.wanderHave || (pp - g_lumi.wanderCenter).Length() > rmax * 1.5f) {
					float a = static_cast<float>(Rng::Uniform() * 6.2831853);
					float r = rmin + static_cast<float>(Rng::Uniform()) * (rmax - rmin);
					g_lumi.wanderGoal = { pp.x + std::cos(a) * r, pp.y + std::sin(a) * r,
						pp.z + LumiUp() };
					g_lumi.wanderCenter = pp;
					g_lumi.wanderHave = true;
					g_lumi.waiting = false;
					g_lumi.legFrom = g_lumi.pos;
				}
				out = g_lumi.wanderGoal;
				return true;
			}
			if (g_lumi.roamIdx < 0 || g_lumi.roamIdx >= static_cast<int>(pts.size())) g_lumi.roamIdx = Rng::Range(0, static_cast<int>(pts.size()) - 1);
			const auto& pt = pts[g_lumi.roamIdx];
			auto  r = Ref(pt.value("ref", std::string()));
			if (!r) {
				g_lumi.roamIdx = -1;
				return false;
			}
			BesideRef(r, g_lumi.roamIdx, out);
			return true;
		}

		void LumiResolveNodes(RE::NiAVObject* root)
		{
			g_lumi.root = root;
			g_lumi.body = root->GetObjectByName("LumiBody");
			g_lumi.wingL = root->GetObjectByName("WingL");
			g_lumi.wingR = root->GetObjectByName("WingR");
			for (int k = 0; k < 3; ++k) g_lumi.spark[k] = root->GetObjectByName(std::format("Spark{}", k));
			g_lumi.swirl = root->GetObjectByName("LumiSwirlSpin");
			logger::info("story: Lumi 3D ready (body {} wings {}/{} swirl {})", g_lumi.body != nullptr, g_lumi.wingL != nullptr, g_lumi.wingR != nullptr,
				g_lumi.swirl != nullptr);
		}

		// ---- Lumi friendship (DESIGN/16 2.6, minimal version 10.12.2026): points in story flags lumi.friendship
		//  sources: daily talk at her lantern +5, end of the tutorial +50 (once, also retroactive), cleansed zone +10,
		//  forest help (dark stone destroyed / fairy freed) +1 each, at most forestPerDay (10) per game day.
		//  levels: story.json lumi.friendship.levels (0, 100, 250, 450, 700, 1000) -> level 0..5
		const json& FriendCfg() { static const json e = json::object(); auto& L = Sub("lumi"); auto it = L.find("friendship"); return it != L.end() && it->is_object() ? *it : e; }
		int FriendPoints() { return Obj("lumi").value("friendship", 0); }
		int FriendLevel()
		{
			auto lv = FriendCfg().value("levels", json::array({ 0, 100, 250, 450, 700, 1000 }));
			int p = FriendPoints(), l = 0;
			for (size_t i = 0; i < lv.size(); ++i)
				if (lv[i].is_number() && p >= lv[i].get<int>()) l = static_cast<int>(i);
			return l;
		}
		int FriendNext()
		{
			auto lv = FriendCfg().value("levels", json::array({ 0, 100, 250, 450, 700, 1000 }));
			int l = FriendLevel();
			return l + 1 < static_cast<int>(lv.size()) ? lv[l + 1].get<int>() : -1;
		}
		void AddFriend(int pts, const char* why, bool forestCapped = false)
		{
			auto& o = Obj("lumi");
			int day = static_cast<int>(Game::GameHours() / 24.0);
			if (forestCapped) {
				if (o.value("forestDay", -1) != day) {
					o["forestDay"] = day;
					o["forestPts"] = 0;
				}
				int cap = FriendCfg().value("forestPerDay", 10), had = o.value("forestPts", 0);
				pts = (std::min)(pts, cap - had);
				if (pts <= 0) return;
				o["forestPts"] = had + pts;
			}
			int before = FriendLevel();
			o["friendship"] = FriendPoints() + pts;
			Persist();
			int after = FriendLevel();
			logger::info("story: Lumi friendship +{} ({}) -> {} (level {})", pts, why, FriendPoints(), after);
			if (after > before) Emit("EV_FRIEND_UP", { { "who", "lumi" }, { "level", after } });
		}
		int  CompanionLevel() { return JObj(Sub("lumi"), "companion").value("minFriendLevel", 1); }
		bool CompanionWanted() { return Obj("lumi").value("companion", false); }
		bool CompanionOn() { return CompanionWanted() && FriendLevel() >= CompanionLevel(); }
		bool TutorialRunning()
		{
			auto& t = Tut();
			return t.value("enabled", true) && t.value("started", false) && !t.value("finishedChain", false);
		}

		bool g_bossLumi = false;   // C2b: bosses.cpp wants Lumi at the player's side (Nightshade's clearing)
		void LumiWorldCheck()
		{
			auto ref = LumiRef();
			auto pc = PC();
			if (!ref || !pc) return;
			if (MqLumiWorld()) return;   // 23.12.2026 start quest: she waits / leads on the road in Tamriel
			auto pw = WorldOf(pc), lw = WorldOf(ref);
			// 10.12. user decision (replaces "always comes along"): she comes into the forest only during the tutorial (following /
			// a tutorial target in the forest) or as the forest companion the player asked for (friendship level, toggle in her talk
			// window). Leaving the forest by any means (exit, teleport, waystone/statue, fast travel) -> back to her garden role;
			// she never follows into Skyrim.
			bool forestP = pw == "forest" || pw == "night";
			bool tut = g_lumi.mode == "follow" || (g_lumi.mode == "target" && pw == "forest");
			bool accompany = forestP && (tut || CompanionOn() || g_bossLumi);   // C2b: Lumi is always there for Nightshade
			// 14.12.2026: she also comes into the restaurant while a restaurant tutorial step runs (and goes home afterwards)
			if (pw == "restaurant" && (g_lumi.mode == "follow" || g_lumi.mode == "target")) accompany = true;
			// 23.12.2026: the mine passage between the inn and the garden belongs to the way - during a tutorial step she comes
			// along, and if she is still in the passage when the player reaches the garden she joins him (not her far lantern)
			auto passage = EspIndex::Lookup("EE_GrovePassage");
			auto inPassage = [&](RE::TESObjectREFR* r) { return passage && r->GetParentCell() == passage; };
			if (pw == "interior" && inPassage(pc) && (g_lumi.mode == "follow" || g_lumi.mode == "target")) accompany = true;
			std::string want;
			if (accompany && (lw != pw || (pw == "interior" && !inPassage(ref)))) want = "player";
			else if (!accompany && lw != "garden") want = (pw == "garden" && inPassage(ref)) ? "player" : "home";
			if (want == "home") g_lumi.pulseStone = 0;
			if (want.empty() || Now() - g_lumi.moveRequested < 3.0) return;
			g_lumi.moveRequested = Now();
			auto lantern = Ref(Sub("lumi").value("lantern", std::string()));
			RE::TESObjectREFR* to = want == "home" ? lantern : pc;
			if (!to) return;
			logger::info("story: Lumi moves to the {} ({} -> {})", want, lw, pw);
			ref->MoveTo(to);
			g_lumi.havePos = false;
			g_lumi.wanderHave = false;
			g_lumi.root = nullptr;
		}

		// companion in the forest (4 Hz): looks for a dark stone near the player, flies above it and pulses light at it
		// (lumi.companion: pulseEvery 4 s = one strike, the player still does most of the work; stones she breaks count normally)
		bool g_lumiTalk = false;   // 13.12. (user): talk window of Lumi open in the running world - she stays with the player
		void LumiCompanionTick()
		{
			auto pc = PC();
			auto ref = LumiRef();
			if (!pc || !ref) return;
			auto pw = WorldOf(pc), lw = WorldOf(ref);
			// "going home" line: back in the garden after a forest trip together
			if (pw != g_lumi.lastWorld) {
				if (pw == "garden" && (g_lumi.lastWorld == "forest" || g_lumi.lastWorld == "night") && CompanionOn()) {
					g_lumi.nextSearch = Now() + 6.0;
					Speak("LU_wald_home_01", kPrioComment, "comment");
				}
				g_lumi.lastWorld = pw;
			}
			const auto& C = JObj(Sub("lumi"), "companion");
			bool forestP = pw == "forest" || pw == "night";
			if ((g_lumiTalk && StoryUI::TalkOpen()) || !forestP || lw != pw || !CompanionOn() || !C.value("pulses", true)) {
				g_lumi.pulseStone = 0;
				return;
			}
			if (g_lumi.pulseStone) {
				auto s = RE::TESForm::LookupByID<RE::TESObjectREFR>(g_lumi.pulseStone);
				if (!s || s->IsDisabled() || s->GetPosition().GetDistance(pc->GetPosition()) > JNum(C, "range", 1600.0) * 1.4) {
					g_lumi.pulseStone = 0;
					g_lumi.nextSearch = Now() + 3.0;
					return;
				}
				auto lp = g_lumi.pos;
				auto sp = s->GetPosition();
				if (std::hypot(lp.x - sp.x, lp.y - sp.y) > 220.0f || Now() < g_lumi.nextPulse) return;
				if (g_lumi.pulsePhase) return;   // charging / bolt in flight
				g_lumi.nextPulse = Now() + JNum(C, "pulseEvery", 4.0);
				double cs = JNum(C, "chargeSeconds", 0.55);
				g_lumi.pulsePhase = 1;
				g_lumi.fxStone = s->GetFormID();
				g_lumi.chargeStart = Now();
				g_lumi.phaseAt = Now() + cs;
				ForestProg::LumiChargeFx(cs);
				return;
			}
			if (Now() < g_lumi.nextSearch) return;
			g_lumi.nextSearch = Now() + 2.0;
			if (auto s = ForestProg::NearestDarkstone(pc->GetPosition(), static_cast<float>(JNum(C, "range", 1600.0)))) {
				g_lumi.pulseStone = s->GetFormID();
				g_lumi.nextPulse = Now() + 1.5;
				g_lumi.legFrom = g_lumi.pos;
				g_lumi.waiting = false;
				logger::info("story: Lumi flies to dark stone {:08X}", g_lumi.pulseStone);
			}
		}

		// result of a pulse that reached its stone (lines, next stone)
		void LumiPulseResult(int r)
		{
			const auto& C = JObj(Sub("lumi"), "companion");
			{
				auto& o = Obj("lumi");
				if (r > 0 && !o.value("pulseSaid", false)) {   // first pulse ever
					o["pulseSaid"] = true;
					Persist();
					Speak(Rng::Chance(0.5) ? "LU_wald_pulse_01" : "LU_pulse_03", kPrioComment, "comment");
				} else if (r == 1) {
					// idle pack (DESIGN/20 6): 8 % a remark (60 s cooldown), a stone that holds >= 4 of her pulses -> LU_pulse_07 (120 s)
					static double nextRemark = 0.0, nextTough = 0.0;
					static RE::FormID toughStone = 0;
					static int        toughCount = 0;
					if (toughStone != g_lumi.fxStone) {
						toughStone = g_lumi.fxStone;
						toughCount = 0;
					}
					++toughCount;
					if (toughCount >= 4 && Now() >= nextTough && UISettings::TalkIntervalScale() > 0.0) {
						nextTough = Now() + 120.0;
						Speak("LU_pulse_07", kPrioAmbient, "ambient");
					} else if (Now() >= nextRemark && UISettings::TalkIntervalScale() > 0.0 && Rng::Chance(JNum(C, "pulseLineChance", 0.08) / (std::max)(0.5, UISettings::TalkIntervalScale()))) {
						nextRemark = Now() + 60.0;
						static const char* rem[] = { "LU_wald_pulse_02", "LU_pulse_04", "LU_pulse_05", "LU_pulse_06" };
						Speak(rem[Rng::Range(0, 3)], kPrioAmbient, "ambient");
					}
				}
				if (r == 2) {
					if (Rng::Chance(0.5)) {
						static const char* br[] = { "LU_wald_broken_01", "LU_broken_02", "LU_broken_03", "LU_broken_04" };
						Speak(br[Rng::Range(0, 3)], kPrioComment, "comment");
					}
					g_lumi.pulseStone = 0;
					g_lumi.nextSearch = Now() + JNum(C, "restAfterBreak", 8.0);
				}
				if (r <= 0) {   // sealed / not a valid stone
					g_lumi.pulseStone = 0;
					g_lumi.nextSearch = Now() + 10.0;
				}
			}
		}

		void LumiPulseFrame()
		{
			if (!g_lumi.pulsePhase) return;
			auto s = g_lumi.fxStone ? RE::TESForm::LookupByID<RE::TESObjectREFR>(g_lumi.fxStone) : nullptr;
			if (!s || s->IsDisabled() || g_lumi.pulseStone != g_lumi.fxStone) {   // stone gone / she was called away
				g_lumi.pulsePhase = 0;
				g_lumi.releaseAt = Now();
				return;
			}
			if (g_lumi.pulsePhase == 1 && Now() >= g_lumi.phaseAt) {
				g_lumi.boltFrom = g_lumi.fxPos;
				double fl = ForestProg::LumiBolt(s, g_lumi.boltFrom, LumiRef());
				g_lumi.pulsePhase = 2;
				g_lumi.releaseAt = Now();
				g_lumi.phaseAt = Now() + fl;
			} else if (g_lumi.pulsePhase == 2 && Now() >= g_lumi.phaseAt) {
				g_lumi.pulsePhase = 0;
				LumiPulseResult(ForestProg::LumiPulse(s, g_lumi.boltFrom));
			}
		}

		void LumiFrame(float dt)
		{
			auto ref = LumiRef();
			if (!ref || ref->IsDisabled()) return;
			auto root = ref->Get3D();
			if (!root) {
				g_lumi.root = nullptr;
				return;
			}
			if (root != g_lumi.root) LumiResolveNodes(root);
			const auto& L = Sub("lumi");
			dt = std::clamp(dt, 0.0f, 0.1f);
			g_lumi.t += dt;
			static double groundNext = 0.0;
			static float  groundZ = -1e9f;
			if (!g_lumi.havePos) {
				g_lumi.pos = ref->GetPosition();
				g_lumi.legFrom = g_lumi.pos;
				g_lumi.havePos = true;
				groundNext = 0.0;   // new world / teleport / respawn: check the ground right away
				g_lumi.vel = {};
				g_lumi.groundS = -1e9f;
				g_lumi.lift = 0.0f;
				g_lumi.stopOn = false;
				g_lumi.besideIdx = -2;
			}
			RE::NiPoint3 goal;
			g_lumi.leading = false;
			bool haveGoal = GoalFor(goal);
			{
				static bool         held = false;
				static RE::NiPoint3 at;
				auto                pl = PC();
				bool talk = g_lumiTalk && StoryUI::TalkOpen() && pl && ref->GetWorldspace() == pl->GetWorldspace() && ref->GetParentCell();
				if (talk) {
					if (!held) {   // close by: she hovers where she is; farther away: in front of the player
						auto pp = pl->GetPosition();
						auto d = g_lumi.pos - pp;
						at = g_lumi.pos;
						if (std::hypot(d.x, d.y) > 260.0f || std::hypot(d.x, d.y) < 60.0f) {
							float h = pl->GetAngleZ();
							at = { pp.x + std::sin(h) * 130.0f, pp.y + std::cos(h) * 130.0f, pp.z + 100.0f };
						}
						g_lumi.stopOn = false;
					}
					goal = at;
					haveGoal = true;
					g_lumi.leading = false;
				}
				held = talk;
			}
			const auto rawGoal = goal;
			float speed = static_cast<float>(JNum(L, "speed", 300.0));
			if (g_lumi.leading) speed = static_cast<float>(JNum(JObj(L, "lead"), "speed", 720.0));   // keeps ahead of a sprinting player
			// 12.12. (user: "she flies jerkily"): critically damped follow (soft start, soft stop, no speed steps). The ground limit used to be
			// applied 5x per second as a hard step; now it is filtered and already part of the goal.
			const float minAbove = static_cast<float>(JNum(L, "minAboveGround", 70.0));
			RE::NiPoint3 vel{};
			if (haveGoal) {
				// 12.12.: chest height is the limit; higher only for something she shows or has to cross
				if (g_lumi.stopOn && !g_lumi.showUp) {
					goal.x = g_lumi.stopAt.x;
					goal.y = g_lumi.stopAt.y;
				}
				if (float base = LumiBase(); base > -1e8f) {
					float top = base + LumiUp();
					if (!g_lumi.showUp) goal.z = (std::min)(goal.z, top);
					goal.z = (std::max)(goal.z, top + g_lumi.lift - (g_lumi.lift > 5.0f ? 0.0f : 20.0f));
				}
				if (g_lumi.groundS > -1e8f) goal.z = (std::max)(goal.z, g_lumi.groundS + minAbove);
				if ((goal - g_lumi.goal).Length() > 60.0f) g_lumi.legFrom = g_lumi.pos;
				g_lumi.goal = goal;
				float st = (std::max)(0.08f, static_cast<float>(JNum(L, "smoothTime", 0.42)));
				float om = 2.0f / st, x = om * dt, ex = 1.0f / (1.0f + x + 0.48f * x * x + 0.235f * x * x * x);
				auto  ch = g_lumi.pos - goal;
				float len = ch.Length(), maxCh = speed * st;
				if (len > maxCh) ch = ch * (maxCh / len);
				auto target = g_lumi.pos - ch;
				auto tmp = (g_lumi.vel + ch * om) * dt;
				auto wantV = (g_lumi.vel - tmp * om) * ex;
				auto np = target + (ch + tmp) * ex;
				vel = np - g_lumi.pos;
				g_lumi.vel = wantV;
				g_lumi.pos = np;
				float dist = (goal - np).Length();
				if (dist > 12.0f) g_lumi.waiting = false;
				else if (g_lumi.mode == "roam" && !g_lumi.waiting) {
					g_lumi.waiting = true;
					auto w = L.value("roamWait", json::array({ 4.0, 9.0 }));
					g_lumi.waitUntil = Now() + w[0].get<double>() + Rng::Uniform() * (w[1].get<double>() - w[0].get<double>());
				}
				if (g_lumi.mode == "roam" && g_lumi.waiting && Now() > g_lumi.waitUntil) {
					g_lumi.roamIdx = -1;  // next point
					g_lumi.besideIdx = -2;
					g_lumi.wanderHave = false;
					g_lumi.waiting = false;
					g_lumi.legFrom = g_lumi.pos;
				}
			}
			bool  speaking = IsSpeaking("Lumi");
			g_lumi.talkS += ((speaking ? 1.0f : 0.0f) - g_lumi.talkS) * (1.0f - std::exp(-5.0f * dt));
			float bob = static_cast<float>(std::sin(g_lumi.t * 2.1) * JNum(L, "hoverBob", 3.5) + std::sin(g_lumi.t * 7.0) * 1.5 * g_lumi.talkS);
			float vxy = std::hypot(vel.x, vel.y);
			auto  pc = PC();
			float wantHead = g_lumi.heading;
			float vps = dt > 0.0f ? vxy / dt : 0.0f;
			if (vps > 60.0f) g_lumi.facingFlight = true;
			else if (vps < 25.0f) g_lumi.facingFlight = false;
			g_lumi.flyS += ((g_lumi.facingFlight ? 1.0f : 0.0f) - g_lumi.flyS) * (1.0f - std::exp(-4.0f * dt));
			if (g_lumi.facingFlight) wantHead = std::atan2(vel.x, vel.y);
			else if (pc) {
				auto d = pc->GetPosition() - g_lumi.pos;
				if (std::hypot(d.x, d.y) > 10.0f) wantHead = std::atan2(d.x, d.y);  // faces the player while waiting
			}
			float dh = std::remainder(wantHead - g_lumi.heading, 6.2831853f);
			g_lumi.heading += dh * (1.0f - std::exp(-5.0f * dt));

			// 11.12. fix (user: after death/respawn she was stuck in the ground): never below the terrain + lumi.minAboveGround
			// (land height sampled 5x per second, not every frame)
			if (Now() >= groundNext) {
				groundNext = Now() + 0.2;
				if (haveGoal) LumiObstacles(rawGoal);
				float h = 0.0f;
				auto  tes = RE::TES::GetSingleton();
				groundZ = tes && tes->GetLandHeight({ g_lumi.pos.x, g_lumi.pos.y, g_lumi.pos.z + 2000.0f }, h) ? h : -1e9f;
				if (tes && groundZ > -1e8f) {   // a little ahead too: she rises before the slope, not on it
					auto q = g_lumi.pos + g_lumi.vel * 0.45f;
					if (tes->GetLandHeight({ q.x, q.y, q.z + 2000.0f }, h)) groundZ = (std::max)(groundZ, h);
				}
			}
			if (groundZ < -1e8f) g_lumi.groundS = -1e9f;
			else if (g_lumi.groundS < -1e8f) g_lumi.groundS = groundZ;
			else g_lumi.groundS += (groundZ - g_lumi.groundS) * (1.0f - std::exp(-5.0f * dt));
			if (g_lumi.groundS > -1e8f) {
				float minZ = g_lumi.groundS + minAbove * 0.6f;       // hard floor (after a respawn inside the ground); normally the goal keeps her above
				if (g_lumi.pos.z < minZ) {
					if (minZ - g_lumi.pos.z > 40.0f) logger::info("story: Lumi lifted out of the ground ({:.0f} -> {:.0f})", g_lumi.pos.z, minZ);
					g_lumi.pos.z = minZ;
					g_lumi.vel.z = (std::max)(g_lumi.vel.z, 0.0f);
				}
			}
			ref->data.location = g_lumi.pos;
			RE::NiPoint3  want{ g_lumi.pos.x, g_lumi.pos.y, g_lumi.pos.z + bob };
			g_lumi.fxPos = want;
			ForestProg::SetLumiFxAnchor(want);
			RE::NiMatrix3 rot = RotZ(g_lumi.heading);
			if (auto par = root->parent) {  // the 3D root may hang under a positioned node (light / cell): set it relative to that
				auto inv = par->world.Invert();
				want = inv * want;
				rot = inv.rotate * rot;
				static bool logged = false;
				if (!logged) {
					logged = true;
					logger::info("story: Lumi 3D parent '{}' at ({:.0f}, {:.0f}, {:.0f}), root world ({:.0f}, {:.0f}, {:.0f})", par->name.c_str(),
						par->world.translate.x, par->world.translate.y, par->world.translate.z, root->world.translate.x, root->world.translate.y, root->world.translate.z);
				}
			}
			root->local.translate = want;
			root->local.rotate = rot;
			float flapHz = static_cast<float>(JNum(L, "wingFlapHz", 4.6)) * (1.0f + 0.35f * g_lumi.flyS);
			g_lumi.wingPhase = std::fmod(g_lumi.wingPhase + flapHz * dt * 6.2831853f, 6.2831853f);
			g_lumi.swirlPhase = std::fmod(g_lumi.swirlPhase + (0.9f + 1.3f * g_lumi.talkS) * dt, 6.2831853f);
			float flap = static_cast<float>(JNum(L, "wingAngle", 0.55)) * std::sin(g_lumi.wingPhase) + 0.22f;
			if (g_lumi.wingL) g_lumi.wingL->local.rotate = RotY(-flap);
			if (g_lumi.wingR) g_lumi.wingR->local.rotate = RotY(flap);
			if (g_lumi.body) {
				float pulse = speaking ? static_cast<float>(JNum(L, "pulse", 0.16)) * (0.5f + 0.5f * std::sin(static_cast<float>(g_lumi.t) * 9.0f)) : 0.04f * std::sin(static_cast<float>(g_lumi.t) * 1.7f);
				// 11.12.: she brightens / swells while charging a pulse and relaxes after the release
				float boost = static_cast<float>(JNum(JObj(L, "companion"), "chargeBoost", 0.8)), cm = 1.0f;
				if (g_lumi.pulsePhase == 1) {
					float k = std::clamp(static_cast<float>((Now() - g_lumi.chargeStart) / (std::max)(0.05, g_lumi.phaseAt - g_lumi.chargeStart)), 0.0f, 1.0f);
					cm = 1.0f + boost * k * k + 0.08f * std::sin(static_cast<float>(g_lumi.t) * 40.0f) * k;
				} else if (Now() - g_lumi.releaseAt < 0.35) {
					cm = 1.0f + boost * static_cast<float>(1.0 - (Now() - g_lumi.releaseAt) / 0.35);
				}
				g_lumi.body->local.scale = (1.0f + pulse) * cm;
			}
			for (int k = 0; k < 3; ++k)
				if (g_lumi.spark[k]) {
					float a = static_cast<float>(g_lumi.t) * 1.4f + 2.094f * k;
					float r = 7.5f + 1.5f * std::sin(static_cast<float>(g_lumi.t) * 2.3f + k);
					g_lumi.spark[k]->local.translate = { r * std::cos(a), r * std::sin(a), 2.5f * std::sin(static_cast<float>(g_lumi.t) * 1.9f + k * 1.3f) };
				}
			if (g_lumi.swirl) g_lumi.swirl->local.rotate = RotZ(g_lumi.swirlPhase);  // swirl sprite in the billboard
			RE::NiUpdateData ud;
			root->Update(ud);
			LumiPulseFrame();
		}

		// ESP round 4 (11.12.2026, user): Lumi herself can be activated ("Talk"). EE_LumiTalkRef (ACTI DIS_LumiTalk) has no visible
		// mesh, only a small NONCOLLIDABLE box (hit by the crosshair pick, not by the player / actors / projectiles / camera) and
		// follows her: SetPosition at most 15x per second and only when she moved > 5 units; other world -> MoveTo (1x per second).
		RE::FormID g_lumiPick{ 0 };
		void LumiPickTick()
		{
			static double next = 0.0, lastMove = 0.0;
			if (!g_lumiPick || Now() < next) return;
			next = Now() + 1.0 / 15.0;
			auto pick = RE::TESForm::LookupByID<RE::TESObjectREFR>(g_lumiPick);
			auto ref = LumiRef();
			if (!pick || !ref) return;
			// 12.12. (user: the prompt only when the crosshair points at her): other mods pick this box up by mere nearness -> off; the aim
			// check in LumiNearTick is the one and only prompt
			if (!Sub("lumi").value("usePickBox", false) || ref->IsDisabled() || !ref->Get3D() || !g_lumi.havePos) {
				if (!pick->IsDisabled()) pick->Disable();
				return;
			}
			if (pick->IsDisabled()) pick->Enable(false);
			if (pick->GetWorldspace() != ref->GetWorldspace() || (!ref->GetWorldspace() && pick->GetParentCell() != ref->GetParentCell())) {
				if (Now() - lastMove > 1.0) {
					lastMove = Now();
					pick->MoveTo(ref);
					logger::info("story: Lumi's talk activator follows her into {}", WorldOf(ref));
				}
				return;
			}
			auto want = g_lumi.fxPos;
			if (pick->GetPosition().GetDistance(want) > 5.0f) pick->SetPosition(want);
		}

		// 11.12. late (user: "Lumi still cannot be talked to"): the NONCOLLIDABLE pick box is not hit by the crosshair in practice.
		// Own aim check instead: the crosshair (camera ray) has to point at her, she is in reach, not behind something, and nothing
		// else is targeted -> prompt "Lumi / Activate: Talk", the Activate key opens her talk window (LumiInput sink).
		// 12.12. (user): it used to appear as soon as he stood near her and faced roughly her way (40 deg) - annoying.
		bool AimsAtLumi(bool already)
		{
			auto cam = RE::PlayerCamera::GetSingleton();
			auto root = cam && cam->cameraRoot ? cam->cameraRoot.get() : nullptr;
			if (!root) return false;
			const auto&  from = root->world.translate;
			const auto&  m = root->world.rotate;
			RE::NiPoint3 fwd{ m.entry[0][1], m.entry[1][1], m.entry[2][1] };
			auto         d = g_lumi.fxPos - from;
			float        along = d.x * fwd.x + d.y * fwd.y + d.z * fwd.z;
			if (along < 10.0f) return false;
			float off = (d - fwd * along).Length();
			const json& T = JObj(Sub("lumi"), "talkAim");
			float lim = static_cast<float>(already ? JNum(T, "radiusKeep", 26.0) : JNum(T, "radius", 18.0));   // a little wider once shown: she bobs
			if (off > lim) return false;
			return FreeWay(from, from + d * 0.93f) >= 1.0f;
		}
		void OpenLumiTalk(bool hello);
		std::atomic_bool g_lumiNear{ false };
		// 13.12. (user: "which pig is which?"): aiming at a farm animal shows its name and state, Activate opens its stable page
		std::atomic_bool g_animalNear{ false };
		std::string      g_animalHousing;   // game thread only
		void AnimalNearTick(bool lumiShown)
		{
			static double next = 0.0;
			static bool   shown = false;
			if (Now() < next) return;
			next = Now() + 0.12;
			std::string title, text, housing;
			bool on = false;
			auto pc = RE::PlayerCharacter::GetSingleton();
			auto ui = RE::UI::GetSingleton();
			auto cam = RE::PlayerCamera::GetSingleton();
			auto root = cam && cam->cameraRoot ? cam->cameraRoot.get() : nullptr;
			if (!lumiShown && pc && root && Garden::PlayerInGarden() && !pc->IsInCombat() && !(ui && ui->GameIsPaused()) && !StoryUI::TalkOpen()) {
				auto cp = RE::CrosshairPickData::GetSingleton();
				auto t = cp ? cp->target.get() : nullptr;
				const auto& m = root->world.rotate;
				if (!t || t->Is(RE::FormType::ActorCharacter))
					on = Husbandry::AimedAnimal(root->world.translate, { m.entry[0][1], m.entry[1][1], m.entry[2][1] }, 210.0f, shown, title, text, housing);   // 13.12. (user): only up close, like activating a door (was 420)
			}
			g_animalNear = on;
			if (on) g_animalHousing = housing;
			if (on || (shown && !lumiShown)) StoryUI::LookInfo(title, text);
			if (on && !shown) {
				static int logs = 0;
				if (logs++ < 60) logger::info("story: animal name shown: {} | {}", title, text);
			}
			shown = on;
		}
		// 13.12. (user): rabbits are caught in the forest - walk (better: sneak) right up to a wild hare, Activate = try to catch it.
		// Only up close (arm's length), never from afar. A carrot from the pantry is used as bait when there is one (better chance).
		std::atomic_bool                   g_catchNear{ false };
		RE::ObjectRefHandle                g_catchRef;              // game thread
		std::unordered_map<RE::FormID, int> g_catchFails;           // skill Soft Hands: a second try on the same hare
		std::unordered_set<RE::FormID>     g_catchEscaped;          // hares that already slipped away once (no second try on the same one)
		struct CatchKind { int coat; bool rare; bool legendary; const char* name; };
		const CatchKind* CatchKindOf(RE::Actor* a)
		{
			static const std::map<std::string, CatchKind, std::less<>> k{
				{ "EE_Animal_hare", { 0, false, false, "Hare" } }, { "EE_Animal_hare_Brown", { 1, false, false, "Brown Hare" } },
				{ "EE_Animal_hare_Ginger", { 2, false, false, "Ginger Hare" } }, { "EE_Animal_hare_Black", { 3, false, false, "Black Hare" } },
				{ "EE_Animal_hare_White", { 4, false, false, "White Hare" } }, { "EE_Animal_hare_Pied", { 5, false, false, "Spotted Hare" } },
				{ "EE_Animal_hare_Moonfur", { 0, true, false, "Moonfur Hare" } }, { "EE_Animal_hare_Starfur", { 0, false, true, "Starfur Hare" } } };
			auto b = a ? a->GetActorBase() : nullptr;
			const char* ed = b ? b->GetFormEditorID() : nullptr;
			std::string e = ed ? ed : "";
			if (e.empty() && b) for (auto& [n, v] : k) if (EspIndex::Lookup(n) == b) { e = n; break; }
			auto it = k.find(e);
			return it == k.end() ? nullptr : &it->second;
		}
		double CatchChance(RE::Actor* hare, const CatchKind& kind, bool& bait)
		{
			auto pc = RE::PlayerCharacter::GetSingleton();
			double c = 0.35;
			if (pc && pc->IsSneaking()) c += 0.30;
			if (hare->IsRunning() || hare->IsInCombat()) c -= 0.20;
			if (kind.rare) c -= 0.10;
			if (kind.legendary) c -= 0.20;
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			int carrots = 0;
			for (int k = 1; k <= 5; ++k) carrots += State::Count(st.stock, "carrot", k);
			bait = carrots > 0;
			if (bait) c += 0.20;
			if (Skills::RankOf(st, "soft_hands") > 0) c += Skills::Val("soft_hands", "chance", 0.15);   // 13.12. skill
			return std::clamp(c, 0.10, 0.90);
		}
		void CatchNearTick(bool otherShown)
		{
			static double next = 0.0;
			static bool   shown = false;
			if (Now() < next) return;
			next = Now() + 0.12;
			bool on = false;
			std::string title, text;
			auto pc = RE::PlayerCharacter::GetSingleton();
			auto ui = RE::UI::GetSingleton();
			if (!otherShown && pc && Config::IsInForest(pc) && !pc->IsInCombat() && !(ui && ui->GameIsPaused()) && !StoryUI::TalkOpen()) {
				auto cp = RE::CrosshairPickData::GetSingleton();
				auto t = cp ? cp->target.get() : nullptr;
				auto a = t ? t->As<RE::Actor>() : nullptr;
				const CatchKind* k = a && !a->IsDead() && !a->IsDisabled() ? CatchKindOf(a) : nullptr;
				if (k && !g_catchEscaped.contains(a->GetFormID()) && a->GetPosition().GetDistance(pc->GetPosition()) < 150.0f) {   // really close
					bool bait = false;
					int pct = static_cast<int>(std::round(CatchChance(a, *k, bait) * 100.0));
					title = k->name;
					text = std::format("Activate: Catch ({}%{})", pct, bait ? ", carrot as bait" : "");
					on = true;
					g_catchRef = a->CreateRefHandle();
				}
			}
			g_catchNear = on;
			if (on || shown) StoryUI::LookInfo(on ? title : "", on ? text : "");
			shown = on;
		}
		void TryCatch()
		{
			auto r = g_catchRef.get();
			auto a = r ? r->As<RE::Actor>() : nullptr;
			const CatchKind* k = a ? CatchKindOf(a) : nullptr;
			if (!a || !k) return;
			bool bait = false;
			double ch = CatchChance(a, *k, bait);
			if (bait) {
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				for (int s = 1; s <= 5; ++s) if (State::Remove(st.stock, "carrot", s, 1)) break;   // the cheapest carrot
				st.Touch();
			}
			bool ok = Rng::Chance(ch);
			logger::info("catch: {} chance {:.2f} bait {} -> {}", k->name, ch, bait, ok ? "caught" : "escaped");
			if (!ok) {
				int tries = 1;
				{
					auto& st = State::Get();
					std::scoped_lock l(st.lock);
					if (Skills::RankOf(st, "soft_hands") > 0) tries = static_cast<int>(Skills::Val("soft_hands", "tries", 2.0));
				}
				if (++g_catchFails[a->GetFormID()] < tries) {
					Game::Notify(std::format("The {} wriggles free - but freezes for a moment. Try again!", k->name));
					return;
				}
				g_catchEscaped.insert(a->GetFormID());
				Game::Notify(std::format("The {} slipped through your fingers.", k->name));
				// 13.12. (user: the escaped one was still standing there): it bolts and is gone after a moment (fades out)
				RE::ObjectRefHandle h = a->CreateRefHandle();
				std::thread([h]() {
					std::this_thread::sleep_for(std::chrono::milliseconds(3500));   // time to run off first
					for (int i = 9; i >= 0; --i) {
						SafeTask("catch fade", [h, i]() { if (auto x = h.get(); x && x->Is(RE::FormType::ActorCharacter)) x->As<RE::Actor>()->SetAlpha(i / 10.0f); });
						std::this_thread::sleep_for(std::chrono::milliseconds(90));
					}
					SafeTask("catch gone", [h]() {
						if (auto x = h.get()) {
							x->Disable();
							logger::info("catch: escaped animal faded out");
						}
					});
				}).detach();
				return;
			}
			auto res = Husbandry::CatchWild("rabbit", k->coat, k->rare, k->legendary);
			for (auto& m : res["messages"]) if (m.is_string()) Game::Notify(m.get<std::string>());
			if (res.value("ok", false)) {
				RE::ObjectRefHandle h = a->CreateRefHandle();
				a->Disable();
				std::thread([h]() { std::this_thread::sleep_for(std::chrono::milliseconds(3000)); SafeTask("catch remove", [h]() { if (auto x = h.get(); x && x->IsDisabled()) x->SetDelete(true); }); }).detach();
			} else g_catchEscaped.insert(a->GetFormID());   // no room: let it go
		}
		void LumiNearTick()
		{
			static double next = 0.0;
			static bool shown = false;
			if (Now() < next) return;
			next = Now() + 0.05;
			bool isNearLumi = false;
			auto pc = RE::PlayerCharacter::GetSingleton();
			auto ref = LumiRef();
			auto ui = RE::UI::GetSingleton();
			if (pc && ref && g_lumi.havePos && !ref->IsDisabled() && ref->GetWorldspace() == pc->GetWorldspace() &&
				!(ui && ui->GameIsPaused()) && !StoryUI::TalkOpen()) {
				auto d = g_lumi.fxPos - pc->GetPosition();
				float d2 = std::hypot(d.x, d.y);
				if (d2 < static_cast<float>(JNum(JObj(Sub("lumi"), "talkAim"), "reach", 340.0)) && std::fabs(d.z) < 300.0f && AimsAtLumi(shown)) {
					bool otherTarget = false;
					if (auto cp = RE::CrosshairPickData::GetSingleton()) {
						auto t = cp->target.get();
						otherTarget = t && t->GetFormID() != g_lumiPick;
					}
					isNearLumi = !otherTarget;
				}
			}
			g_lumiNear = isNearLumi;
			if (isNearLumi != shown) {
				shown = isNearLumi;
				StoryUI::LookInfo(isNearLumi ? "Lumi" : "", isNearLumi ? "Activate: Talk" : "");
				static int logs = 0;
				if (logs++ < 200) logger::info("story: Lumi talk prompt {}", isNearLumi ? "on" : "off");
			}
		}

		class LumiInput : public RE::BSTEventSink<RE::InputEvent*>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* ev, RE::BSTEventSource<RE::InputEvent*>*) override
			{
				if (!ev || (!g_lumiNear && !g_animalNear && !g_catchNear)) return RE::BSEventNotifyControl::kContinue;
				auto ue = RE::UserEvents::GetSingleton();
				for (auto e = *ev; e; e = e->next) {
					auto b = e->AsButtonEvent();
					if (!b || !b->IsDown() || !ue || b->QUserEvent() != ue->activate) continue;
					if (!g_lumiNear && g_catchNear) {
						g_catchNear = false;
						SafeTask("catch rabbit", [] { TryCatch(); });
						break;
					}
					if (!g_lumiNear) {
						g_animalNear = false;
						SafeTask("animal page", [] { GardenUI::Open("animals:" + g_animalHousing); });
						break;
					}
					g_lumiNear = false;
					SafeTask("lumi proximity talk", [] { logger::info("story: Lumi talked to (crosshair)"); OpenLumiTalk(true); });
					break;
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_lumiInput;

		// ------------------------------------------------------------------------------------------- Thornvale
		struct TvRt
		{
			RE::FormID      id{ 0 };
			int             combats{ 0 };   // 12.12.: must stay 0 (he is completely passive)
			RE::NiAVObject* shaderOn{ nullptr };
			double          nextIdle{ 0.0 };
			int             idleIdx{ 0 };
			std::deque<double> hits;
			double          lastDamageLine{ 0.0 };
			int             hitsTotal{ 0 };
			double          moveRequested{ 0.0 };
			bool            seenSent{ false };
			double          talkUntil{ 0.0 };
			bool            aiOn{ false };
			int             idleLogs{ 0 };
			// ESP round 4 (11.12.2026, user): he wanders slowly in the garden (ESP package EE_DIS_ThornvaleGardenWander, runs only
			// while the global EE_DIS_ThornvaleWander = 1) and stops + turns to the player for talks, his lines, banter with Lumi
			// and when the player walks up to him
			bool            engaged{ false };
			double          engagedUntil{ 0.0 };
			float           wanderSet{ -1.0f };
			// fix 11.12. b (user: the sandbox moved him only 30 units in 90 s): the ESP package is now a Travel package to the marker
			// EE_ThornvaleWalkGoal; the DLL moves that marker to the next random point of his walk (arrived + short pause, or timeout)
			double          walkSetAt{ 0.0 };
			double          walkPauseUntil{ 0.0 };
			int             walkLogs{ 0 };
		} g_tv;

		RE::Actor* TvActor() { return g_tv.id ? RE::TESForm::LookupByID<RE::Actor>(g_tv.id) : nullptr; }
		bool       TvTalkWindowOpen();   // defined with the talk window below

		bool TvWanders(const json& T) { return T.value("wander", true) && TvInGarden(); }
		// where he belongs: forest marker (dusk meeting), garden marker, or - wandering - the centre of his garden walk
		RE::TESObjectREFR* TvHome(const json& T)
		{
			if (!TvInGarden()) return Ref(T.value("forestMarker", std::string()));
			if (TvWanders(T))
				if (auto c = Ref(T.value("wanderCenter", std::string("EE_ThornvaleWanderCenter")))) return c;
			return Ref(T.value("gardenMarker", std::string()));
		}
		double TvHomeRadius(const json& T)
		{
			double r = JNum(T, "placeRadius", 300.0);
			return TvWanders(T) ? r + JNum(T, "wanderRadius", 400.0) * (std::max)(1.0, JNum(T, "wanderStretchX", 1.0)) : r;
		}

		// Papyrus Actor method (latent-free natives like SetRestrained / SetDontMove), dispatched on the VM
		template <class... Args>
		void ActorCallT(RE::Actor* a, const char* fn, Args... v)
		{
			auto vm = RE::SkyrimVM::GetSingleton();
			if (!vm || !DisAV::VMImpl(vm) || !a) return;
			auto policy = DisAV::VMImpl(vm)->GetObjectHandlePolicy();
			if (!policy) return;
			auto h = policy->GetHandleForObject(RE::Actor::FORMTYPE, a);
			if (h == policy->EmptyHandle()) return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
			auto args = RE::MakeFunctionArguments(std::move(v)...);
			DisAV::VMImpl(vm)->DispatchMethodCall(h, "Actor"sv, fn, args, cb);
		}
		void ActorCall(RE::Actor* a, const char* fn, bool v) { ActorCallT(a, fn, std::move(v)); }

		// Thornvale never moves away, flees or fights: restrained + don't move (Papyrus), movement / attack / cast blocked,
		// out of combat. AI stays on, so his normal idles and the talk head idles play.
		void TvPacify(RE::Actor* a, bool log)
		{
			if (!a) return;
			// 11.12. round 3b (user: "the elk goes berserk"): no more Restrained / DontMove / movement block - fighting the deer AI made
			// him twitch. Calm AI instead: ESP AIDT unaggressive / foolhardy / helps nobody, no package (stands and plays his idles),
			// player ally (no combat), no creature sounds (CSCR removed); only a big drift (> thornvale.placeRadius 300) puts him back.
			ActorCall(a, "SetRestrained", false);
			ActorCall(a, "SetDontMove", false);
			auto& rt = a->GetActorRuntimeData();
			rt.boolFlags.reset(RE::Actor::BOOL_FLAGS::kMovementBlocked);
			rt.boolFlags.set(RE::Actor::BOOL_FLAGS::kAttackingDisabled, RE::Actor::BOOL_FLAGS::kCastingDisabled);
			// 11.12. round 3 (user: still twitching + constant elk sounds; DebugNG: 226 combat starts Thornvale -> player in 12 min,
			// every 1-2 s, each one ended by our StopCombat): the deer combat AI (flee/aggro reflex) restarted combat right after every stop
			// -> twitching and the combat/aware vocalisations. Now he is the player's ally (relationship rank 4 both ways) and
			// unaggressive + foolhardy (no flee reflex), not shown on the stealth meter; combat is not even considered any more.
			if (auto pc = RE::PlayerCharacter::GetSingleton()) {
				ActorCallT(a, "SetRelationshipRank", static_cast<RE::Actor*>(pc), static_cast<std::int32_t>(4));
			}
			if (auto av = a->AsActorValueOwner()) {
				av->SetActorValue(RE::ActorValue::kAggression, 0.0f);
				av->SetActorValue(RE::ActorValue::kConfidence, 4.0f);
			}
			rt.boolFlags.set(RE::Actor::BOOL_FLAGS::kDoNotShowOnStealthMeter);
			if (a->IsInCombat()) a->StopCombat();
			if (log) logger::info("story: Thornvale calmed (player ally, no attacks, AI on, free to stand / idle)");
		}

		// fix 11.12. b: his garden walk. The Travel package (EE_DIS_ThornvaleGardenWander, runs while the wander global = 1) walks him to the
		// goal marker; when he arrived he grazes / looks around for walkPause seconds, then the marker jumps to a new random point within
		// wanderRadius of the wander centre (open garden middle, beds / pond / fence outside), at least walkMinStep away from him.
		// The package is re-evaluated through the global (0 -> 1) so the travel procedure takes the new target.
		void TvWalkTick(RE::Actor* a, const json& T)
		{
			auto goal = Ref(T.value("walkGoal", std::string("EE_ThornvaleWalkGoal")));
			auto ctr = Ref(T.value("wanderCenter", std::string("EE_ThornvaleWanderCenter")));
			if (!goal || !ctr || goal->GetWorldspace() != a->GetWorldspace()) {
				if (g_tv.walkLogs < 1) {
					++g_tv.walkLogs;
					logger::warn("story: Thornvale walk - goal / centre marker missing or in another world (ESP fix 1211b missing?)");
				}
				return;
			}
			double now = Now();
			auto   p = a->GetPosition(), gp = goal->GetPosition();
			float  d = std::hypot(p.x - gp.x, p.y - gp.y);
			if (g_tv.walkSetAt > 0.0 && g_tv.walkPauseUntil == 0.0 && d < JNum(T, "walkArriveRadius", 90.0)) {
				auto pz = T.value("walkPause", json::array({ 4.0, 9.0 }));
				double lo = pz.size() == 2 ? pz[0].get<double>() : 4.0, hi = pz.size() == 2 ? pz[1].get<double>() : 9.0;
				g_tv.walkPauseUntil = now + lo + Rng::Uniform() * (hi - lo);
			}
			bool pauseOver = g_tv.walkPauseUntil > 0.0 && now >= g_tv.walkPauseUntil;
			bool timeout = g_tv.walkSetAt > 0.0 && now - g_tv.walkSetAt > JNum(T, "walkTimeout", 30.0);
			if (g_tv.walkSetAt > 0.0 && !pauseOver && !timeout) return;
			auto  c = ctr->GetPosition();
			float R = static_cast<float>(JNum(T, "wanderRadius", 400.0) * 0.95), minStep = static_cast<float>(JNum(T, "walkMinStep", 180.0));
			float        sx = static_cast<float>(JNum(T, "wanderStretchX", 1.0));   // garden v8: a long walk along the cross path instead of a circle
			RE::NiPoint3 q = c;
			for (int k = 0; k < 16; ++k) {
				float ang = static_cast<float>(Rng::Uniform() * 6.2831853), r = R * std::sqrt(static_cast<float>(Rng::Uniform()));
				q = { c.x + std::cos(ang) * r * sx, c.y + std::sin(ang) * r, c.z };
				if (std::hypot(q.x - p.x, q.y - p.y) >= minStep) break;
			}
			goal->SetPosition(q);
			g_tv.walkSetAt = now;
			g_tv.walkPauseUntil = 0.0;
			if (auto g = Form(T.value("wanderGlobal", std::string("EE_DIS_ThornvaleWander"))))
				if (auto gl = g->As<RE::TESGlobal>()) {
					gl->value = 0.0f;
					a->EvaluatePackage(true, false);
					gl->value = 1.0f;
				}
			a->EvaluatePackage(true, false);
			if (g_tv.walkLogs < 30) {
				++g_tv.walkLogs;
				logger::info("story: Thornvale walks to ({:.0f}, {:.0f}){}", q.x, q.y, timeout ? " (timeout, last goal not reached)" : "");
			}
		}

		bool TvShouldBeVisible()
		{
			if (TvInGarden()) return true;
			int st = QuestStage("DIS_MQ02");
			if (st < 10 || st >= 100) return false;
			const auto& T = Sub("thornvale");
			if (T.value("ignoreDusk", false)) return true;
			return HourIn(T.value("dusk", json::array({ 18, 21 })), Game::GameHourOfDay());
		}

		void TvTick()
		{
			auto a = TvActor();
			auto pc = PC();
			if (!a || !pc) return;
			const auto& T = Sub("thornvale");
			bool want = TvShouldBeVisible();
			if (want && a->IsDisabled()) a->Enable(false);
			else if (!want && !a->IsDisabled()) a->Disable();
			if (!want) return;
			// after his first quest he lives at the forest cave in the garden (moved while the player is elsewhere)
			if (TvInGarden() && WorldOf(a) != "garden" && WorldOf(pc) != WorldOf(a) && Now() - g_tv.moveRequested > 3.0) {
				if (auto m = TvHome(T)) {
					g_tv.moveRequested = Now();
					a->MoveTo(m);
					logger::info("story: Thornvale moves to the garden");
				}
			}
			auto root = a->Get3D();
			if (root && root != g_tv.shaderOn) {
				if (auto efsh = ParseFormSpec(T.value("shader", std::string("03B6CB|Skyrim.esm")))) {
					if (auto es = efsh->As<RE::TESEffectShader>()) a->ApplyEffectShader(es, -1.0f);
				}
				g_tv.shaderOn = root;
				// 11.12. fix (user playtest): AI on + snap-back = violent twitching (deer flee reflex vs. position reset) and, with
				// "foolhardy", he even attacked the player. Now: AI on (idles play), restrained + don't-move (Papyrus Actor.SetRestrained /
				// SetDontMove: no walking, no fleeing, no combat), attacking/casting disabled, aggression 0, confidence average.
				// He is placed at his marker ONCE when his 3D loads (only if he is far off), never snapped back every tick.
				if (auto m = TvHome(T);
					m && m->GetWorldspace() == a->GetWorldspace() && a->GetPosition().GetDistance(m->GetPosition()) > (TvWanders(T) ? TvHomeRadius(T) : JNum(T, "placeAtLoadRadius", 40.0))) {   // 12.12.: he stood 240 beside his marker, in a bush
					a->SetPosition(m->GetPosition(), true);
					a->SetAngle(m->GetAngle());
					logger::info("story: Thornvale placed at his marker (3D load)");
				}
				if (!T.value("wander", true))   // 12.12.: an older save may still hold the wander global at 1 (= walk package)
					if (auto g = Form(T.value("wanderGlobal", std::string("EE_DIS_ThornvaleWander"))))
						if (auto gl = g->As<RE::TESGlobal>(); gl && gl->value != 0.0f) {
							gl->value = 0.0f;
							a->EvaluatePackage(true, false);
							logger::info("story: Thornvale wander switch was still on - off now");
						}
				TvPacify(a, true);
				g_tv.wanderSet = -1.0f;   // new 3D: set the wander switch + evaluate his package again
				g_tv.walkSetAt = 0.0;     // fix 1211b: and pick a fresh walk goal
			}
			// ESP round 4: stop and face the player while he is part of a talk (window, his lines, banter with Lumi nearby) or the
			// player stands right next to him; otherwise (garden only) the wander package runs.
			if (root && T.value("wander", true)) {   // 12.12.: wander off = nothing of this touches him
				bool tvTalk = TvTalkWindowOpen() || IsSpeaking("Thornvale");
				float dPc = a->GetPosition().GetDistance(pc->GetPosition());
				bool banter = false;
				if (IsSpeaking("Lumi") && dPc < JNum(T, "banterPlayerRadius", 1500.0))
					if (auto l = LumiRef(); l && l->GetWorldspace() == a->GetWorldspace())
						banter = g_lumi.pos.GetDistance(a->GetPosition()) < JNum(T, "banterRadius", 900.0);
				if (tvTalk || banter) g_tv.engagedUntil = (std::max)(g_tv.engagedUntil, Now() + JNum(T, "talkHoldSeconds", 4.0));
				else if (dPc < JNum(T, "engageRadius", 280.0) && WorldOf(pc) == WorldOf(a))
					g_tv.engagedUntil = (std::max)(g_tv.engagedUntil, Now() + JNum(T, "engageHoldSeconds", 1.5));
				bool eng = Now() < g_tv.engagedUntil;
				if (eng != g_tv.engaged) {
					g_tv.engaged = eng;
					static int engLogs = 0;
					if (engLogs < 40) {
						++engLogs;
						logger::info("story: Thornvale {}", eng ? "stops and turns to the player" : "resumes his walk");
					}
				}
				float wantWander = (TvWanders(T) && WorldOf(a) == "garden" && !eng) ? 1.0f : 0.0f;
				if (wantWander != g_tv.wanderSet) {
					if (auto g = Form(T.value("wanderGlobal", std::string("EE_DIS_ThornvaleWander")))) {
						if (auto gl = g->As<RE::TESGlobal>()) {
							gl->value = wantWander;
							a->EvaluatePackage(true, false);
							g_tv.wanderSet = wantWander;
							g_tv.walkSetAt = 0.0;   // fix 1211b: after a stop he walks on to a new point
						}
					} else if (g_tv.wanderSet != -2.0f) {
						g_tv.wanderSet = -2.0f;
						logger::warn("story: global EE_DIS_ThornvaleWander not found (ESP round 4 missing) - Thornvale stands");
					}
				}
				if (g_tv.wanderSet == 1.0f && T.value("walk", true)) TvWalkTick(a, T);
			}
			if (root && !g_tv.seenSent && a->GetPosition().GetDistance(pc->GetPosition()) < JNum(T, "seenRadius", 1400.0)) {
				g_tv.seenSent = true;
				Emit("EV_STAG_SEEN");
			}
			// head movement while he talks (no lips): random deer look idles.
			// 10.12. fix: with AI off (EnableAI(false) at 3D load, so he never walks or flees) the actor's animation graph is not
			// updated at all - the idles were accepted but never played. While he speaks his AI is switched on (no packages, foolhardy,
			// position held at the marker), and off again a moment after the last line.
			bool talking = IsSpeaking("Thornvale");
			if (talking) g_tv.talkUntil = Now() + JNum(T, "talkAiHoldSeconds", 2.5);
			bool wantAi = root && (T.value("aiAlways", true) || Now() < g_tv.talkUntil);
			if (wantAi != g_tv.aiOn) {
				a->EnableAI(wantAi);
				g_tv.aiOn = wantAi;
				if (!wantAi) g_tv.nextIdle = 0.0;
			}
			if (g_tv.aiOn && root) {
				// 12.12. ROOT CAUSE of his twitching head + the hitches (log: "combat stopped (target Forest Hare)" every 1-2 s): he belonged
				// to no faction, so every animal nearby was a stranger to him; a frightened hare started a combat, our StopCombat reset his
				// animation graph, the hare started again ... Now: ESP faction EE_ThornvaleFaction = ally of all animal / farm / spirit
				// factions and the player (patch_tvpassiv.py), so no combat starts at all. Safety net for creatures of other mods: whoever
				// still gets into a combat with him joins his faction ONCE (= ally from then on) - a loop is impossible.
				// (3) 12.12. test with a bandit: StopCombat itself resets his animation graph, 27 times in 35 s. He carries the vanilla
				// "is ghost" flag now (ESP): nobody can choose him as a combat target. Should it happen anyway, StopCombat at most once
				// per 30 s - a visible loop is impossible.
				// 19.12. (Vogel-Mods: Rotkehlchen, Kraehe, Spatz, Star) neu erscheinende Voegel zogen ihn alle 30 s in einen Kampf; jedes StopCombat
				// setzt seinen Animationsgraphen zurueck. Darum VORBEUGEND: Kreaturen (kein ActorTypeNPC) in seiner Naehe treten seiner Fraktion bei,
				// bevor ein Kampf entsteht. Nur Kreaturen, damit Menschen-NPCs keine neuen Verbuendeten bekommen. Alle 3 s, nur nahe Akteure.
				{
					static RE::TESFaction* preFac = [] { auto f = EspIndex::Lookup("EE_ThornvaleFaction"); return f ? f->As<RE::TESFaction>() : nullptr; }();
					static auto* kwNPC = RE::TESForm::LookupByID<RE::BGSKeyword>(0x13794);
					static double lastScan = -100.0;
					auto pl = RE::ProcessLists::GetSingleton();
					if (preFac && pl && Now() - lastScan > 3.0) {
						lastScan = Now();
						for (auto& h : pl->highActorHandles) {
							auto o = h.get();
							if (!o || o.get() == a || o->IsPlayerRef() || o->IsDead() || (kwNPC && o->HasKeyword(kwNPC))) continue;
							if (o->GetPosition().GetDistance(a->GetPosition()) > 4000.0f || o->IsInFaction(preFac)) continue;
							o->AddToFaction(preFac, 0);
							logger::info("story: {} {:08X} joined Thornvale's faction in advance", o->GetName(), o->GetFormID());
						}
					}
				}
				if (a->IsInCombat()) {
					static double lastStop = -100.0;
					if (Now() - lastStop > 30.0) {
						lastStop = Now();
						++g_tv.combats;
						auto tgt = a->GetActorRuntimeData().currentCombatTarget.get();
						logger::warn("story: Thornvale was drawn into a combat (no. {}, with {} {:08X}, world {})", g_tv.combats, tgt ? tgt->GetName() : "none",
							tgt ? tgt->GetFormID() : 0u, WorldOf(a));
						// 19.12.: the safety net described above was missing - the opponent joins EE_ThornvaleFaction once (ally from then on),
						// so the same creature (log: a robin, 6 times) cannot pull him into a combat again
						static RE::TESFaction* tvFac = [] { auto f = EspIndex::Lookup("EE_ThornvaleFaction"); return f ? f->As<RE::TESFaction>() : nullptr; }();
						if (tgt && tvFac && !tgt->IsPlayerRef() && !tgt->IsInFaction(tvFac)) {
							tgt->AddToFaction(tvFac, 0);
							tgt->StopCombat();
							logger::info("story: {} {:08X} joined Thornvale's faction (no more fights with him)", tgt->GetName(), tgt->GetFormID());
						}
						a->StopCombat();
					}
				}
				// keep the flags (other mods / the engine may reset them), cheap bit checks only
				auto& rt = a->GetActorRuntimeData();
				if (!rt.boolFlags.all(RE::Actor::BOOL_FLAGS::kAttackingDisabled)) TvPacify(a, false);
				// big drift only (fled / pushed away): back to the marker, at most every 10 s
				static double lastBack = 0.0;
				if (Now() - lastBack > 10.0 && !g_tv.engaged)
					if (auto m = TvHome(T);
						m && m->GetWorldspace() == a->GetWorldspace() && (a->GetPosition().GetDistance(m->GetPosition()) > TvHomeRadius(T) || (TvInGarden() && a->GetPositionZ() < m->GetPositionZ() - 45.0f))) {   // 12.12. (user): never in the pond
						lastBack = Now();
						a->SetPosition(m->GetPosition(), true);
						a->SetAngle(m->GetAngle());
						logger::info("story: Thornvale drifted away - put back at his marker");
					}
			}
			if (talking && g_tv.aiOn && Now() > g_tv.nextIdle) {
				auto idles = T.value("talkIdles", json::array());
				if (!idles.empty()) {
					g_tv.idleIdx = (g_tv.idleIdx + 1 + Rng::Range(0, 1)) % static_cast<int>(idles.size());
					auto ev = idles[g_tv.idleIdx].get<std::string>();
					bool ok = a->NotifyAnimationGraph(ev.c_str());
					if (g_tv.idleLogs < 6) {
						++g_tv.idleLogs;
						logger::info("story: Thornvale talk idle {} -> {}", ev, ok ? "played" : "rejected");
					}
				}
				g_tv.nextIdle = Now() + JNum(T, "talkIdleSeconds", 2.4);
			}
		}

		// ESP round 4: while engaged he turns towards the player (20 Hz tick, limited turn rate, nothing while far / in other worlds)
		void TvFaceTick(float dt)
		{
			if (!g_tv.engaged || !Sub("thornvale").value("faceTurn", true)) return;   // 11.12.: switchable (combat loop test)
			auto a = TvActor();
			auto pc = PC();
			if (!a || !pc || a->IsDisabled() || !a->Get3D() || a->GetWorldspace() != pc->GetWorldspace()) return;
			auto d = pc->GetPosition() - a->GetPosition();
			if (std::hypot(d.x, d.y) < 40.0f || std::hypot(d.x, d.y) > 2500.0f) return;
			float cur = a->GetAngleZ();
			float diff = std::remainder(std::atan2(d.x, d.y) - cur, 6.2831853f);
			if (std::fabs(diff) < 0.05f) return;
			float step = static_cast<float>(JNum(Sub("thornvale"), "turnDegPerSec", 150.0) * 0.0174533) * dt;
			a->SetHeading(cur + std::clamp(diff, -step, step));
		}

		// ------------------------------------------------------------------------------------------- Lumi: directed hints (runde 4)
		// directed = a message FOR the player (garden hints, first-time news) - "hint": true in story.json, or the id families
		// lumi_hint_* / lumi_first_*; only Lumi entries, no banter
		bool IsDirected(const json& e)
		{
			if (e.value("banter", false)) return false;
			if (e.contains("speaker") && e.value("speaker", std::string()) != "Lumi") return false;
			if (e.value("hint", false)) return true;
			auto id = e.value("id", std::string());
			return id.starts_with("lumi_hint") || id.starts_with("lumi_first");
		}

		bool StartLumiHint(const std::string& line, const std::string& id)
		{
			auto ref = LumiRef();
			auto pc = PC();
			if (!ref || !pc || ref->IsDisabled() || WorldOf(ref) != WorldOf(pc) || g_hint.on) return false;
			if (g_lumi.mode == "target" || g_lumi.mode == "hint") return false;   // a lesson target keeps her - she speaks from there
			if (!JObj(Sub("lumi"), "hint").value("flyToPlayer", true)) return false;
			g_hint = {};
			g_hint.on = true;
			g_hint.line = line;
			g_hint.ctx = "hint:" + id;
			g_hint.prevMode = g_lumi.mode;
			g_hint.prevRef = g_lumi.targetRef;
			g_hint.prevDz = g_lumi.targetDz;
			g_hint.started = g_hint.phaseAt = Now();
			g_lumi.pulseStone = 0;
			LumiTarget("hint");
			logger::info("story: Lumi flies to the player for {} ({})", id, line);
			return true;
		}

		void EndLumiHint(const char* why)
		{
			if (!g_hint.on) return;
			g_hint.on = false;
			if (g_lumi.mode == "hint") LumiTarget(g_hint.prevMode.empty() ? "roam" : g_hint.prevMode, g_hint.prevRef, g_hint.prevDz);
			logger::info("story: Lumi hint {} over ({}) -> back to {}", g_hint.ctx, why, g_lumi.mode);
		}

		void LumiHintTick()
		{
			if (!g_hint.on) return;
			auto pc = PC();
			auto ref = LumiRef();
			if (!pc || !ref || WorldOf(ref) != WorldOf(pc) || g_lumi.mode != "hint") {
				ClearCtx(g_hint.ctx);
				EndLumiHint("interrupted");
				return;
			}
			double t = Now();
			const json& h = JObj(Sub("lumi"), "hint");
			if (g_hint.phase == 0) {
				bool there = (g_lumi.goal - g_lumi.pos).Length() < static_cast<float>(JNum(h, "arriveDist", 140.0));
				if (there || t - g_hint.started > JNum(h, "maxFlySec", 12.0)) {
					Speak(g_hint.line, kPrioComment, g_hint.ctx);
					g_hint.phase = 1;
					g_hint.phaseAt = t;
				}
			} else if (g_hint.phase == 1) {
				if (!CtxBusy(g_hint.ctx) && t - g_hint.phaseAt > 0.5) {
					g_hint.phase = 2;
					g_hint.phaseAt = t;
				} else if (t - g_hint.phaseAt > 40.0) {
					EndLumiHint("timeout");
				}
			} else if (t - g_hint.phaseAt > JNum(h, "lingerSec", 2.0)) {
				EndLumiHint("said");
			}
		}

		// ------------------------------------------------------------------------------------------- talk window
		struct TalkRt
		{
			std::string who;      // lumi | thornvale | step
			std::string stepId;   // dialog step
			std::string speaker, role, line;
			json        choices = json::array(), panel;
			std::string ctx;
		} g_talk;
		bool g_talkOpen = false;
		std::function<void(const std::string&)> g_extChoice;   // 15.12.2026 external talk window (staff)
		std::function<void()>                   g_extClose;
		bool TvTalkWindowOpen()
		{
			return g_talkOpen && (g_talk.who.starts_with("thornvale") || g_talk.who.starts_with("tv_") || g_talk.speaker == "Thornvale");
		}

		// 12.12. (user): an open talk window freezes the world - so he / she TALKS FIRST in the running world (voice + subtitles) and the
		// window opens only after the last line. Applies to every opening and to the story dialogs (Thornvale's first meeting, Lumi's
		// question); inside an open menu (upgrades ...) the window stays open while a line plays.
		bool   g_talkHeld = false;
		double g_talkHeldSince = 0.0;
		bool TalkSpeechBusy()
		{
			if (g_play && g_play->prio >= 5) return true;
			return std::ranges::any_of(g_queue, [](auto& q) { return q.prio >= 5; });
		}
		bool TalkIsStory() { return g_talk.who == "step" || g_talk.who == "thornvale_intro" || g_talk.who == "mq00"; }
		void PushTalk(bool resetSel = true)
		{
			if (TalkSpeechBusy() && (!StoryUI::TalkOpen() || TalkIsStory())) {
				if (!g_talkHeld) {
					g_talkHeldSince = Now();
					logger::info("story: talk window waits until {} has finished speaking", g_talk.speaker);
				}
				g_talkHeld = true;
				g_talkOpen = true;
				if (StoryUI::TalkOpen()) StoryUI::CloseTalk();
				return;
			}
			if (g_talkHeld) logger::info("story: talk window opens after {:.1f} s of speech", Now() - g_talkHeldSince);
			g_talkHeld = false;
			json m{ { "speaker", g_talk.speaker }, { "role", g_talk.role }, { "line", g_talk.line }, { "choices", g_talk.choices }, { "resetSel", resetSel } };
			if (!g_talk.panel.is_null()) m["panel"] = g_talk.panel;
			g_lumiTalk = g_talk.speaker == "Lumi";
			StoryUI::Talk(m);
			g_talkOpen = true;
		}
		void OnTalkClosed();
		void TalkHeldTick()
		{
			static double free = -1.0;
			// 13.12.: the world runs on behind the talk window - an attack ends the talk, so nobody is beaten up while choosing an answer
			if (g_talkOpen && !g_talkHeld && StoryUI::TalkOpen())
				if (auto pl = RE::PlayerCharacter::GetSingleton(); pl && (pl->IsInCombat() || pl->IsDead())) {
					logger::info("story: talk window closed - the player is attacked");
					OnTalkClosed();
					return;
				}
			if (!g_talkOpen || !g_talkHeld) { free = -1.0; return; }
			// walked away from Thornvale while he speaks: the talk is over (the first meeting can be started again)
			if (g_talk.speaker == "Thornvale") {
				auto a = Ref(Sub("thornvale").value("ref", std::string("EE_ThornvaleRef")));
				auto pc = PC();
				if (a && pc && (a->GetWorldspace() != pc->GetWorldspace() || a->GetPosition().GetDistance(pc->GetPosition()) > 1100.0f)) {
					logger::info("story: player left while Thornvale was speaking - talk ends");
					OnTalkClosed();
					return;
				}
			}
			if (TalkSpeechBusy() && Now() - g_talkHeldSince < 150.0) { free = -1.0; return; }
			if (GameMenuOpen()) return;
			if (free < 0.0) { free = Now(); return; }
			if (Now() - free < 0.35) return;
			free = -1.0;
			PushTalk(true);
		}
		void TalkLineChanged(const std::string& speaker, const std::string& text)
		{
			if (!g_talkOpen) return;
			auto name = SpeakerCfg(speaker).value("name", speaker);
			if (name != g_talk.speaker) return;
			g_talk.line = text;
			if (g_talkHeld) return;   // 12.12.: the last line just left the queue and is about to start - the window stays closed until it is over
			PushTalk(false);
		}
		void CloseTalk()
		{
			if (!g_talkOpen) return;
			g_talkOpen = false;
			g_talkHeld = false;
			g_lumiTalk = false;
			StoryUI::CloseTalk();
		}

		// ------------------------------------------------------------------------------------------- tutorial
		struct TutRt
		{
			std::string running;
			double      started{ 0 };
			std::set<std::string> progressDone;  // "progress index" / comment ids fired in this step
			bool        linesQueued{ false };
			// 15.12.2026 restaurant playthrough: the player often does the next thing before Lumi asks for it (e.g. opens the
			// restaurant while she still talks about plating) - the step then waited forever. Recent events are kept with their
			// time; a starting step whose completion event already happened after its prerequisite step finished is done at once.
			std::deque<std::tuple<double, std::string, json>> recent;
			std::map<std::string, double>                      doneAt;
			bool                                               earlyHit{ false };
		} g_t;

		const json* StepById(const std::string& id)
		{
			auto it = g_d.stepIdx.find(id);
			return it == g_d.stepIdx.end() ? nullptr : &g_d.steps[it->second];
		}

		std::string MatchValue(const json& v)
		{
			if (v.is_string()) {
				auto s = v.get<std::string>();
				auto l = Lower(s);
				if (l.starts_with("ee_") || l.starts_with("dis_"))
					if (auto f = Form(s)) return Lower(Hex(f->GetFormID()));
				return l;
			}
			if (v.is_number_integer()) return std::to_string(v.get<long long>());
			if (v.is_boolean()) return v.get<bool>() ? "true" : "false";
			return v.dump();
		}

		bool Matches(const json& cond, const std::string& ev, const json& detail)
		{
			bool evOk = false;
			if (cond.contains("event") && cond["event"].is_string()) evOk = cond["event"].get<std::string>() == ev;
			if (auto es = cond.find("events"); es != cond.end() && es->is_array())
				for (auto& e : *es) evOk |= e.is_string() && e.get<std::string>() == ev;
			if (!evOk) return false;
			if (auto m = cond.find("match"); m != cond.end() && m->is_object())
				for (auto& [k, v] : m->items()) {
					auto it = detail.find(k);
					if (it == detail.end()) return false;
					if (MatchValue(v) != MatchValue(*it)) return false;
				}
			double h = Game::GameHourOfDay();
			if (cond.contains("hours") && !HourIn(cond["hours"], h)) return false;
			if (cond.contains("notHours") && HourIn(cond["notHours"], h)) return false;
			return true;
		}

		std::string RipePlotRef()
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			for (auto& [k, p] : st.plots) {
				if (!Garden::PlotRipe(p)) continue;
				std::string area;
				int         idx = -1;
				if (Garden::ParseKey(k, area, idx)) return std::format("EE_GardenPlot_{}_{:02}", area, idx);
			}
			return {};
		}

		bool RequiresObjOk(const json& r);
		bool RequiresOk(const json& s) { return RequiresObjOk(JObj(s, "requires")); }   // 11.12. perf 2: no copy of the requires block
		bool RequiresObjOk(const json& r)
		{
			auto pc = PC();
			if (auto w = r.value("world", std::string()); !w.empty() && WorldOf(pc) != w) return false;
			if (auto u = r.value("upgrade", std::string()); !u.empty()) {
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				if (!st.upgrades.contains(u)) return false;
			}
			if (auto it = r.find("anyUpgrade"); it != r.end() && it->is_array()) {   // 18.12.2026 tutorial 5: e.g. any stable built
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				bool any = false;
				for (auto& u : *it) any = any || (u.is_string() && st.upgrades.contains(u.get<std::string>()));
				if (!any) return false;
			}
			if (r.value("skillPoints", false) && Skills::FreePoints() <= 0) return false;
			if (r.value("plotRipe", false) && RipePlotRef().empty()) return false;
			if (auto d = r.value("stepDone", std::string()); !d.empty() && !StepDone(d)) return false;
			if (auto q = r.value("quest", json::object()); !q.empty() && QuestStage(q.value("id", std::string())) < q.value("minStage", 0)) return false;
			if (r.value("thornvaleInGarden", false) && !TvInGarden()) return false;
			if (r.value("carryingCup", false) && Kitchen::CarriedCups() <= 0) return false;   // 15.12.2026: cup lesson only with a cup in hand
			// 17.12.2026 (Gesamtpruefung): staff come from the applicant pool since 15.12. - the old upgrades hire_server /
			// hire_cook_apprentice no longer exist, so the staff lessons never started. "hired": "server" | "cook" = at least one hired
			if (auto hr = r.value("hired", std::string()); !hr.empty() && (hr == "cook" ? Staff::CookCount() : Staff::ServerCount()) <= 0) return false;
			if (r.contains("hours") && !HourIn(r["hours"], Game::GameHourOfDay())) return false;  // story fix: e.g. the night-forest lesson only in the evening
			return true;
		}

		int ChainPos(const json& s, int& total)
		{
			auto chain = s.value("chain", std::string());
			int  pos = 0, n = 0;
			for (auto& x : g_d.steps) {
				if (x.value("deferred", false) || x.value("stub", false) || x.value("chain", std::string()) != chain) continue;
				++n;
				if (x.value("id", std::string()) == s.value("id", std::string())) pos = n;
			}
			total = n;
			return pos;
		}

		// block 5 (11.12.2026, user: "Willa's tools and seeds" vanished after ~1 s): every lesson card stays at least
		// speech.tutorialCardMinSec (8 s) on screen. Updates of the shown step (progress, done) replace it at once; the card of the
		// NEXT step waits in a queue until the current one had its time (CardTick, 20 Hz). A done card hides itself only after the
		// rest of its minimum time (hideAfter >= 3 s).
		struct QueuedCard
		{
			json        card;
			std::string step;
		};
		std::deque<QueuedCard> g_cardQ;
		std::string            g_cardStep;
		double                 g_cardSince{ 0.0 };
		double CardMinSec() { return JNum(Sub("speech"), "tutorialCardMinSec", 8.0); }
		void   ShowCardNow(json card, const std::string& step)
		{
			if (step != g_cardStep) {
				g_cardStep = step;
				g_cardSince = Now();
			}
			if (card.value("done", false)) card["hideAfter"] = (std::max)(3.0, CardMinSec() - (Now() - g_cardSince));
			StoryUI::Tutorial(card);
		}
		void PushCard(const json& card, const std::string& step)
		{
			if (step == g_cardStep || (g_cardQ.empty() && (g_cardStep.empty() || Now() - g_cardSince >= CardMinSec()))) {
				ShowCardNow(card, step);
				return;
			}
			for (auto& q : g_cardQ)
				if (q.step == step) {
					q.card = card;   // newer state of a waiting card (e.g. it is already done)
					return;
				}
			g_cardQ.push_back({ card, step });
			logger::info("story: lesson card '{}' waits until '{}' was readable", step, g_cardStep);
		}
		void CardTick()
		{
			if (g_cardQ.empty() || Now() - g_cardSince < CardMinSec()) return;
			auto q = std::move(g_cardQ.front());
			g_cardQ.pop_front();
			ShowCardNow(q.card, q.step);
		}

		void ShowCard(const json& s, bool done, double progress = 0.0)
		{
			auto c = s.value("card", json::object());
			int  total = 0, pos = ChainPos(s, total);
			json card{ { "visible", true }, { "label", g_d.tutorial.value("cardLabel", std::string("Lumi's lesson")) }, { "title", c.value("title", std::string()) },
				{ "text", c.value("text", std::string()) }, { "where", c.value("where", std::string()) }, { "step", pos }, { "total", total },
				{ "progress", done ? 1.0 : progress }, { "done", done }, { "offHint", g_d.tutorial.value("offHint", std::string()) } };
			PushCard(card, s.value("id", std::string()));
		}
		void HideCard()
		{
			g_cardQ.clear();
			g_cardStep.clear();
			StoryUI::Tutorial(json{ { "visible", false } });
		}

		// runde 4 (user: soft lock): seeds handed out by the tutorial must be plantable NOW. A seed whose crop is out of season
		// (seasons mode) is swapped for an in-season bed seed of the player's garden level (first in data order, not one already
		// handed out by this tutorial); with seasons off / in season the id stays.
		std::string SeasonSeedFor(const std::string& id)
		{
			auto cat = Data::Get();
			if (!cat) return id;
			double gh = Game::GameHours();
			const Crop* own = nullptr;
			for (auto& [cid, c] : cat->crops)
				if (c.seedId == id) own = &c;
			if (!own || Garden::InSeason(*own, gh)) return id;
			int level;
			{
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				level = st.Level(Skill::kGarden);
			}
			auto& given = Tut()["seedSwap"];
			if (!given.is_object()) given = json::object();
			std::string first;
			for (auto& cid : cat->cropOrder) {
				auto it = cat->crops.find(cid);
				if (it == cat->crops.end()) continue;
				auto& c = it->second;
				if (c.seedId.empty() || c.plot != "bed" || c.minGardenLevel > level || !c.plantable || !Garden::InSeason(c, gh) || !cat->FindItem(c.seedId)) continue;
				if (first.empty()) first = c.seedId;
				bool used = false;
				for (auto& [k, v] : given.items()) used |= v.is_string() && v.get<std::string>() == c.seedId && k != id;
				if (used) continue;
				given[id] = c.seedId;
				Persist();
				logger::info("story: tutorial seed {} is out of season - {} given instead", id, c.seedId);
				return c.seedId;
			}
			return first.empty() ? id : first;
		}

		void RunActions(const json& acts)
		{
			if (!acts.is_array()) return;
			for (auto& a : acts) {
				auto what = a.value("do", std::string());
				if (what == "giveStarterTools") {
					auto msg = Nodes::GiveStarterTools(false);
					logger::info("story: starter tools: {}", msg);
				} else if (what == "giveStock") {
					auto  id = a.value("id", std::string());
					if (id.starts_with("seed_")) id = SeasonSeedFor(id);   // runde 4
					int   star = a.value("star", 1), n = a.value("n", 1);
					auto  cat = Data::Get();
					auto& st = State::Get();
					{
						std::scoped_lock l(st.lock);
						State::Add(st.stock, id, std::clamp(star, 1, 5), n);
						st.Touch();
					}
					Game::Notify(std::format("Lumi gave you {} {} ({}).", n, cat ? cat->ItemName(id) : id, Stars(star)));
				} else if (what == "ensureStock") {   // 11.12. round 3: top a stock item up to n (all stars count), optional message
					auto  id = a.value("id", std::string());
					if (id.starts_with("seed_")) id = SeasonSeedFor(id);   // runde 4
					int   star = std::clamp(a.value("star", 1), 1, 5), n = a.value("n", 1), have = 0;
					auto  cat = Data::Get();
					auto& st = State::Get();
					{
						std::scoped_lock l(st.lock);
						for (int k = 1; k <= 5; ++k) have += State::Count(st.stock, id, k);
						if (have < n) {
							State::Add(st.stock, id, star, n - have);
							st.Touch();
						}
					}
					if (have < n)
						if (auto m = a.value("msg", std::string()); !m.empty()) {
							for (auto [k, v] : std::initializer_list<std::pair<std::string, std::string>>{ { "{n}", std::to_string(n - have) },
									 { "{total}", std::to_string(n) }, { "{item}", cat ? std::string(cat->ItemName(id)) : id } })
								for (auto pos = m.find(k); pos != std::string::npos; pos = m.find(k, pos + v.size())) m.replace(pos, k.size(), v);
							Game::Notify(m);
						}
				} else if (what == "ensureGold") {
					// economy block 11.12.2026: Delicious never costs gold any more - old tutorial data is ignored
					logger::info("story: ensureGold ignored (closed economy)");
				} else if (what == "ensureReputation") {
					// economy block 11.12.2026: tutorial builds are paid with reputation - top the SPENDABLE reputation up to n
					// (no lifetime reputation, so the renown rank is not changed)
					auto   cat = Data::Get();
					auto&  st = State::Get();
					std::scoped_lock sl(st.lock);
					double need = a.value("n", 0.0);
					if (st.reputation + 1e-6 < need) {
						double add = need - st.reputation;
						st.reputation = need;
						st.Touch();
						if (cat) Rules::SyncGlobals(*cat, st);
						logger::info("story: ensureReputation {:.0f} (+{:.0f})", need, add);
						if (auto m = a.value("msg", std::string()); !m.empty()) {
							auto pos = m.find("{n}");
							if (pos != std::string::npos) m.replace(pos, 3, std::format("{:.0f}", add));
							Game::Notify(m);
						}
					}
				} else if (what == "quest") {
					SetQuest(a.value("id", std::string()), a.value("stage", 0));
				} else if (what == "thornvaleToGarden") {
					Obj("thornvale")["inGarden"] = true;
					Persist();
				} else if (what == "lumiHome") {
					LumiTarget("roam");
				}
			}
		}

		void ApplyTarget(const json& s)
		{
			auto t = s.value("target", json::object());
			float dz = static_cast<float>(JNum(t, "dz", 150.0));
			if (t.value("follow", false) || t.value("player", false)) LumiTarget("follow");
			else if (t.value("ripePlot", false)) LumiTarget("target", RipePlotRef(), dz);
			else if (auto r = t.value("ref", std::string()); !r.empty()) LumiTarget("target", r, dz);
		}

		double g_lumiWaitSince = 0.0;
		bool   StepHasLumiLine(const json& s)
		{
			for (auto& l : s.value("lines", json::array()))
				if (l.is_string())
					if (auto it = g_d.lines.find(l.get<std::string>()); it != g_d.lines.end() && it->second.speaker == "Lumi") return true;
			return false;
		}
		bool LumiNearPlayer()
		{
			auto r = LumiRef();
			auto pc = PC();
			if (!r || !pc || r->IsDisabled()) return false;
			return WorldOf(r) == WorldOf(pc) && r->GetPosition().GetDistance(pc->GetPosition()) < JNum(Sub("speech"), "maxDist", 3500.0);
		}
		void StartStep(const json& s)
		{
			auto id = s.value("id", std::string());
			g_t.running = id;
			g_t.started = Now();
			g_t.progressDone.clear();
			g_t.earlyHit = false;
			{
				auto  c = s.value("complete", json::object());
				auto  req = s.value("requires", json::object()).value("stepDone", std::string());
				double since = -1.0;
				if (!req.empty() && g_t.doneAt.contains(req)) since = g_t.doneAt[req];
				if (since >= 0.0 && (c.contains("event") || c.contains("events")))
					for (auto& [tm, ev, det] : g_t.recent)
						if (tm >= since && Matches(c, ev, det)) {
							g_t.earlyHit = true;
							logger::info("story: step {} - its event {} happened already, done after its lines", id, ev);
							break;
						}
			}
			Tut()["running"] = id;
			if (!Tut()["began"].is_object()) Tut()["began"] = json::object();
			Tut()["began"][id] = true;   // 11.12.: SkipTutorial does not hand out the start actions of a step that already ran them
			Persist();
			logger::info("story: tutorial step {} started", id);
			RunActions(s.value("actions", json::array()));
			// 23.12.2026: first-meeting lines only when Lumi was not met on the road (start quest skipped / old saves)
			if (!Obj("lumi").value("roadMet", false))
				for (auto& l : s.value("linesIfNew", json::array()))
					if (l.is_string()) Speak(l.get<std::string>(), kPrioTutorial, "step:" + id);
			for (auto& l : s.value("lines", json::array()))
				if (l.is_string()) Speak(l.get<std::string>(), kPrioTutorial, "step:" + id);
			ApplyTarget(s);
			ShowCard(s, false);
			if (auto tk = s.find("talk"); tk != s.end() && tk->is_object()) {  // dialog step: window with choices
				g_talk = {};
				g_talk.who = "step";
				g_talk.stepId = id;
				g_talk.speaker = SpeakerCfg(tk->value("speaker", std::string("Lumi"))).value("name", tk->value("speaker", std::string("Lumi")));
				g_talk.role = tk->value("role", std::string());
				g_talk.choices = json::array();
				for (auto& c : tk->value("choices", json::array())) g_talk.choices.push_back({ { "id", c.value("id", std::string()) }, { "label", c.value("label", std::string()) } });
				PushTalk();
			}
			Emit("EV_TUT_STEP_START", { { "id", id } });
		}

		double      g_stepPauseUntil = 0.0;  // 11.12. (user): pause between tutorial steps (story.json speech.tutorialStepPauseSec)
		std::string g_lastDoneCtx;           // 11.12. round 3: the pause counts from the END of the done lines, not from the step end
		void FinishStep(const json& s)
		{
			auto id = s.value("id", std::string());
			g_t.doneAt[id] = Now();
			g_t.earlyHit = false;
			g_stepPauseUntil = Now() + JNum(Sub("speech"), "tutorialStepPauseSec", 7.0) * UISettings::SpeechPauseScale();
			g_lastDoneCtx = "done:" + id;
			for (auto& l : s.value("doneLines", json::array()))
				if (l.is_string()) Speak(l.get<std::string>(), kPrioTutorial, "done:" + id);
			RunActions(s.value("doneActions", json::array()));
			auto& t = Tut();
			if (!t["done"].is_object()) t["done"] = json::object();
			t["done"][id] = true;
			t["running"] = "";
			if (t.value("cursor", std::string()) == id) t["cursor"] = s.value("next", std::string());
			if (t.value("cursor", std::string()).empty() && !s.value("deferred", false)) t["finishedChain"] = true;
			Persist();
			g_t.running.clear();
			// 11.12. fix (user): Lumi stayed in target mode over the last target (Thornvale) after the tutorial / a deferred lesson.
			// A finished step releases her: next chain step pending -> she follows the player; end of the chain / deferred step -> roam.
			if (g_lumi.mode == "target") {
				bool more = !t.value("cursor", std::string()).empty() && !s.value("deferred", false);
				LumiTarget(more ? "follow" : "roam");
				logger::info("story: Lumi released after step {} -> {}", id, more ? "follow" : "roam");
			}
			ShowCard(s, true);
			if (g_talkOpen && g_talk.who == "step" && g_talk.stepId == id) CloseTalk();
			logger::info("story: tutorial step {} done -> next {}", id, Tut().value("cursor", std::string()));
			Emit("EV_TUT_STEP_DONE", { { "id", id } });
		}

		void TutorialTick()
		{
			auto& t = Tut();
			if (!t.value("enabled", true) || !t.value("started", false)) return;
			if (!g_t.running.empty()) {
				auto s = StepById(g_t.running);
				if (!s) {
					g_t.running.clear();
					return;
				}
				auto c = s->value("complete", json::object());
				// deferred lessons wait (maybe for days): Lumi shows the target, then goes back to her own round (the card stays)
				if (g_lumi.mode == "target" && s->value("deferred", false) && Now() - g_t.started > JNum(*s, "lumiReleaseSec", 45.0)) {
					LumiTarget("roam");
					logger::info("story: Lumi released from the waiting lesson {} (card stays)", g_t.running);
				}
				// 11.12. round 3 (harness + user screenshot "Lumi not at the stump"): with the new step pause the player often enters the
				// forest BEFORE forest_go starts - its EV_ENTER_FOREST was missed, the step waited forever and node_stump never came.
				// complete.world: done as soon as the player IS in that world.
				if (auto cw = c.value("world", std::string()); !cw.empty() && WorldOf(PC()) == cw && Now() - g_t.started > 1.0) FinishStep(*s);
				else if (auto q = c.find("quest"); q != c.end() && q->is_object() && QuestStage(q->value("id", std::string())) >= q->value("minStage", 0)) FinishStep(*s);
				else if (c.value("after", std::string()) == "lines" && !CtxBusy("step:" + g_t.running) && Now() - g_t.started > 0.5) FinishStep(*s);
				else if (g_t.earlyHit && !CtxBusy("step:" + g_t.running) && Now() - g_t.started > 1.5) FinishStep(*s);
				else if (auto nr = c.find("near"); nr != c.end() && nr->is_object()) {
					auto r = DynRef(nr->value("ref", std::string()));
					auto pc = PC();
					if (r && pc && r->GetWorldspace() == pc->GetWorldspace() && r->GetPosition().GetDistance(pc->GetPosition()) < JNum(*nr, "radius", 300.0)) FinishStep(*s);
				}
				return;
			}
			if (t.value("snoozed", false) || CtxBusy("talk")) return;
			if (!g_lastDoneCtx.empty() && CtxBusy(g_lastDoneCtx)) {   // done lines still queued / playing: the pause starts after them
				g_stepPauseUntil = (std::max)(g_stepPauseUntil, Now() + JNum(Sub("speech"), "tutorialStepPauseSec", 7.0) * UISettings::SpeechPauseScale());
				return;
			}
			if (Now() < g_stepPauseUntil) return;  // breathing room after the previous step (and its done lines)
			// next step: the chain cursor (if its condition holds), otherwise a ready deferred step
			std::vector<const json*> cand;
			if (auto cur = t.value("cursor", std::string()); !cur.empty())
				if (auto s = StepById(cur)) cand.push_back(s);
			for (auto& s : g_d.steps)
				if (s.value("deferred", false) && !s.value("stub", false) && !StepDone(s.value("id", std::string()))) cand.push_back(&s);
			for (auto s : cand) {
				if (s->value("stub", false) || StepDone(s->value("id", std::string()))) continue;
				// 11.12. round 3: a chain step that teaches building X is skipped silently when X already exists (old saves, skip/restart)
				if (auto su = s->value("skipIfUpgrade", std::string()); !su.empty()) {
					bool have;
					{
						auto& st = State::Get();
						std::scoped_lock l(st.lock);
						have = st.upgrades.contains(su);
					}
					if (have) {
						auto sid = s->value("id", std::string());
						if (!t["done"].is_object()) t["done"] = json::object();
						t["done"][sid] = true;
						if (t.value("cursor", std::string()) == sid) t["cursor"] = s->value("next", std::string());
						Persist();
						logger::info("story: tutorial step {} skipped ({} already built)", sid, su);
						return;
					}
				}
				if (!RequiresOk(*s)) continue;
				if (g_play && g_play->prio >= kPrioTutorial) return;  // previous step still speaking
				// 17.12.2026 (Gesamtpruefung): a lesson whose lines Lumi speaks started while she was still in the garden -> every line
				// was dropped ("speaker not here") and the step counted as done unheard (e.g. hiring the first cook). Fetch her first
				// and start once she is here (at most 20 s waiting, then as before).
				if (StepHasLumiLine(*s) && !LumiNearPlayer()) {
					if (g_lumiWaitSince <= 0.0) g_lumiWaitSince = Now();
					if (Now() - g_lumiWaitSince < 20.0) {
						if (g_lumi.mode != "follow" && g_lumi.mode != "target") g_lumi.mode = "follow";
						LumiWorldCheck();
						return;
					}
					logger::info("story: step {} - Lumi did not arrive in 20 s, starting anyway", s->value("id", std::string()));
				}
				g_lumiWaitSince = 0.0;
				if (std::ranges::any_of(g_queue, [](auto& q) { return q.ctx.starts_with("done:"); })) return;
				StartStep(*s);
				return;
			}
		}

		void TutorialEvent(const std::string& ev, const json& detail)
		{
			auto& t = Tut();
			g_t.recent.emplace_back(Now(), ev, detail);
			if (g_t.recent.size() > 48) g_t.recent.pop_front();
			if (!t.value("enabled", true) || !t.value("started", false) || g_t.running.empty()) return;
			auto s = StepById(g_t.running);
			if (!s) return;
			auto id = g_t.running;
			// progress comments ("not much more ...") and situation comments while the step runs
			auto prog = s->value("progress", json::array());
			for (size_t i = 0; i < prog.size(); ++i) {
				auto key = std::format("p{}", i);
				if (g_t.progressDone.contains(key) || !Matches(prog[i], ev, detail)) continue;
				if (JNum(detail, "fraction", 0.0) + 1e-6 < JNum(prog[i], "minFraction", 0.0)) continue;
				g_t.progressDone.insert(key);
				for (auto& l : prog[i].value("lines", json::array())) Speak(l.get<std::string>(), kPrioComment + 1, "step:" + id);
				ShowCard(*s, false, JNum(detail, "fraction", 0.0));
			}
			if (ev == "EV_NODE_HIT") {
				auto c = s->value("complete", json::object());
				if (Matches(json{ { "event", "EV_NODE_HIT" }, { "match", c.value("match", json::object()) } }, ev, detail)) ShowCard(*s, false, JNum(detail, "fraction", 0.0));
			}
			if (auto pe = s->value("progressEvent", std::string()); !pe.empty() && pe == ev) ShowCard(*s, false, JNum(detail, "fraction", 0.0));   // 11.12. e.g. EV_STONE_HIT
			auto com = s->value("comments", json::array());
			for (size_t i = 0; i < com.size(); ++i) {
				auto key = std::format("c{}", i);
				if (!Matches(com[i], ev, detail)) continue;
				if (com[i].value("once", false)) {
					if (g_t.progressDone.contains(key)) continue;
					g_t.progressDone.insert(key);
				}
				for (auto& l : com[i].value("lines", json::array())) Speak(l.get<std::string>(), kPrioComment + 1, "step:" + id);
			}
			if (Matches(s->value("complete", json::object()), ev, detail)) FinishStep(*s);
		}

		void StartTutorial(bool restart)
		{
			auto& t = Tut();
			if (restart) {
				t["done"] = json::object();
				t["running"] = "";
				t["finishedChain"] = false;
				g_t.running.clear();
			}
			t["enabled"] = true;
			t["started"] = true;
			t["snoozed"] = false;
			if (restart || t.value("cursor", std::string()).empty()) t["cursor"] = g_d.tutorial.value("start", std::string("story_intro"));
			Persist();
			logger::info("story: tutorial {} (cursor {})", restart ? "restarted" : "started", t.value("cursor", std::string()));
		}

		void SetTutorialEnabled(bool on)
		{
			auto& t = Tut();
			bool was = t.value("enabled", true);
			t["enabled"] = on;
			Persist();
			if (!on && was) {
				if (!g_t.running.empty()) ClearCtx("step:" + g_t.running);
				g_t.running.clear();
				t["running"] = "";
				HideCard();
				if (g_talkOpen && g_talk.who == "step") CloseTalk();
				Speak("LU_tut_off_01", kPrioTalk, "talk");
				LumiTarget("roam");
				Persist();
			}
			if (on && !t.value("started", false)) StartTutorial(false);
			logger::info("story: tutorial {}", on ? "on" : "off");
		}

		// 11.12.2026 (user): "Skip tutorial" (SKSE Menu Framework page, Lumi's lantern, DIS_Story.SkipTutorial). Leaves the save in
		// the state of a finished tutorial: every lesson done, everything the lessons would hand out given once (only for steps
		// that are not done yet - a step that is running already got its start actions), quests and Thornvale as after his first
		// quest, the spirit gate open (TutorialSpiritGate follows finishedChain), Lumi free, friendship bonus once (tutBonus).
		// Pressing it twice or after partial progress grants nothing twice. Game thread.
		void MqLegacyCheck();   // 23.12.2026 start quest (defined further down)
		std::string SkipTutorial(const char* src)
		{
			auto& t = Tut();
			if (!t["done"].is_object()) t["done"] = json::object();
			// 11.12. abends (user): skipped before ever meeting Lumi -> she hands tools / seeds / starting items over when the
			// player meets her (near her or first talk, GiveSkipGifts); met her before -> granted on skip as before
			const bool metLumi = Obj("lumi").value("met", false) || t.value("started", false);
			json deferred = json::array();
			std::vector<std::string> granted;
			int marked = 0;
			for (auto& s : g_d.steps) {
				auto id = s.value("id", std::string());
				if (id.empty() || StepDone(id)) continue;
				const bool stub = s.value("stub", false);
				json acts = json::array();
				const bool began = g_t.running == id || t.value("began", json::object()).value(id, false);
				if (!stub && !began)   // a step that was started already got its start actions
					for (auto& a : s.value("actions", json::array())) acts.push_back(a);
				if (!stub)
					for (auto& a : s.value("doneActions", json::array())) acts.push_back(a);
				for (auto& a : acts) {
					auto what = a.value("do", std::string());
					if (what == "quest") {   // never lowers a stage the player already reached
						auto q = a.value("id", std::string());
						if (!q.empty() && QuestStage(q) < a.value("stage", 0)) SetQuest(q, a.value("stage", 0));
					} else if (what != "lumiHome") {   // Lumi: released below
						if (!metLumi) deferred.push_back(a);
						else RunActions(json::array({ a }));
						granted.push_back(what == "giveStock" ? std::format("{} x{}", a.value("id", std::string()), a.value("n", 1)) : what);
					}
				}
				t["done"][id] = true;
				++marked;
			}
			// Thornvale: first meeting + "yes" as after the talk choice in stag_help (DIS_MQ02 100, lives at the forest cave in the
			// garden; TvTick moves him there while the player is in another world)
			if (QuestStage("DIS_MQ02") < 100) SetQuest("DIS_MQ02", 100);
			if (QuestStage("DIS_MQ01") < 100) SetQuest("DIS_MQ01", 100);
			Obj("thornvale")["inGarden"] = true;
			Obj("thornvale")["met"] = true;
			MqLegacyCheck();   // 23.12.2026: the start quest counts as done too (inn door open; a running journal quest is completed)
			// starter tools in any case (GiveStarterTools keeps its own once-flag)
			{
				bool given;
				{
					auto& st = State::Get();
					std::scoped_lock l(st.lock);
					given = st.flags.value("starterTools", false);
				}
				if (!given && !metLumi) {
					if (!std::ranges::any_of(deferred, [](auto& a) { return a.value("do", std::string()) == "giveStarterTools"; }))
						deferred.push_back({ { "do", "giveStarterTools" } });
				} else if (!given) {
					auto msg = Nodes::GiveStarterTools(false);
					granted.push_back("starter tools");
					logger::info("story: starter tools: {}", msg);
				}
			}
			// stop whatever the tutorial was saying / showing
			std::erase_if(g_queue, [](auto& q) { return q.ctx.starts_with("step:") || q.ctx.starts_with("done:"); });
			if (g_play && (g_play->ctx.starts_with("step:") || g_play->ctx.starts_with("done:"))) StopCurrent();
			if (g_talkOpen && (g_talk.who == "step" || g_talk.who == "lumi_skip")) CloseTalk();
			g_t.running.clear();
			g_t.progressDone.clear();
			t["enabled"] = true;
			t["started"] = true;
			t["snoozed"] = false;
			t["running"] = "";
			t["cursor"] = "";
			t["finishedChain"] = true;
			t["skipped"] = true;
			HideCard();
			LumiTarget("roam");
			bool bonus = false;
			if (!Obj("lumi").value("tutBonus", false)) {
				Obj("lumi")["tutBonus"] = true;
				AddFriend(FriendCfg().value("tutorialEnd", 50), "tutorial finished (skipped)");
				bonus = true;
			}
			if (!deferred.empty()) {
				auto& pend = Obj("lumi")["skipGifts"];
				if (!pend.is_array()) pend = json::array();
				for (auto& a : deferred) pend.push_back(a);
				granted.push_back(std::format("{} item(s) wait for the first meeting with Lumi", deferred.size()));
			}
			Persist();
			std::string list;
			for (auto& g : granted) list += (list.empty() ? "" : ", ") + g;
			logger::info("story: tutorial skipped ({}): {} step(s) marked done, granted [{}], friendship bonus {}", src ? src : "?", marked, list,
				bonus ? "given" : "already had");
			Emit("EV_TUT_SKIPPED", { { "steps", marked } });
			std::string msg = marked > 0 ? std::string("Tutorial skipped - all of Lumi's lessons are marked as done.") : std::string("The tutorial is already complete.");
			Game::Notify(msg);
			return msg;
		}

		// 11.12. abends: starting items of a skipped tutorial, handed over by Lumi at the first meeting (near her / first talk)
		void GiveSkipGifts(const char* why)
		{
			auto& lu = Obj("lumi");
			lu["met"] = true;
			auto it = lu.find("skipGifts");
			if (it == lu.end()) return;
			json acts = it->is_array() ? *it : json::array();
			lu.erase("skipGifts");
			Persist();
			if (acts.empty()) return;
			RunActions(acts);
			Speak("LU_story_10", kPrioTalk, "talk");
			Game::Notify("Lumi hands you Willa's tools, a few seeds and starting supplies.");
			logger::info("story: Lumi handed over {} starting item action(s) of the skipped tutorial ({})", acts.size(), why);
		}

		// ------------------------------------------------------------------------------------------- talk: choices
		void OpenLumiTalk(bool hello = true);
		void OpenThornvaleTalk();
		void OpenTvUpgrades(bool speak);
		void OpenTvFeast(bool speak);

		// a random line of a forest_progress.json line group (no direct repeat)
		void SpeakFrom(const std::string& key, int prio)
		{
			auto lines = ForestProg::LinesFor(key);
			std::erase_if(lines, [](const std::string& l) { return !g_d.lines.contains(l); });
			if (lines.empty()) return;
			auto& last = g_lastPick["tvwin:" + key];
			std::string pick = lines[Rng::Range(0, static_cast<int>(lines.size()) - 1)];
			if (lines.size() > 1 && pick == last) pick = lines[(std::find(lines.begin(), lines.end(), pick) - lines.begin() + 1) % lines.size()];
			last = pick;
			Speak(pick, prio, "talk");
		}

		bool MqTalk();                          // 23.12.2026 start quest (defined further down)
		void MqChoice(const std::string& id);
		void OnChoice(const std::string& id)
		{
			if (!g_talkOpen) return;
			if (g_talk.who == "ext") {
				if (auto cb = g_extChoice) cb(id);
				return;
			}
			if (g_talk.who == "mq00") {   // 23.12.2026 start quest: crossroads talk
				MqChoice(id);
				return;
			}
			if (g_talk.who == "step") {
				auto s = StepById(g_talk.stepId);
				if (!s) return;
				json ch;
				for (auto& c : s->value("talk", json::object()).value("choices", json::array()))
					if (c.value("id", std::string()) == id) ch = c;
				if (ch.is_null()) return;
				ClearCtx("step:" + g_talk.stepId);
				for (auto& l : ch.value("lines", json::array())) Speak(l.get<std::string>(), kPrioTutorial, "done:" + g_talk.stepId);
				if (ch.value("complete", false)) {
					FinishStep(*s);
				} else if (ch.value("snooze", false)) {
					Tut()["snoozed"] = true;
					Tut()["running"] = "";
					g_t.running.clear();
					Persist();
					HideCard();
					CloseTalk();
					LumiTarget("roam");
				}
				return;
			}
			if (g_talk.who == "lumi") {
				if (id == "learn") {   // block 7: skill tree - Lumi's line depends on the free points, the tree opens anyway
					bool pts = Skills::FreePoints() > 0;
					CloseTalk();
					if (auto l = Skills::OpenLine(pts); !l.empty()) Speak(l, kPrioTalk, "talk");
					SkillsUI::Open(true);
					return;
				}
				if (id == "advice") {
					Speak(Rng::Chance(0.5) ? "LU_adv_01" : "LU_adv_02", kPrioTalk, "talk");
					if (auto s = StepById(Tut().value("cursor", std::string())); s && Tut().value("enabled", true)) {
						auto c = s->value("card", json::object());
						g_talk.panel = { { "title", "Next: " + c.value("title", std::string()) }, { "rows", json::array() }, { "note", c.value("text", std::string()) + " " + c.value("where", std::string()) } };
					} else if (Dungeon::KeyQuestOpen() && g_d.lines.contains("LU_key_hint_01")) {   // hpbar block: Willa's key
						ClearCtx("talk");
						Speak("LU_key_hint_01", kPrioTalk, "talk");
						g_talk.panel = { { "title", "Willa's cellar key" }, { "rows", json::array() },
							{ "note", "Willa's key is hidden somewhere in the forest. Ask Thornvale - he knows where things hide." } };
					} else {
						g_talk.panel = { { "title", "Lumi's advice" }, { "rows", json::array() }, { "note", "Tend your beds, explore the forest, and visit Thornvale - he wanders in the middle of the garden." } };
					}
					PushTalk(false);
				} else if (id == "companion") {
					ClearCtx("talk");
					auto& o = Obj("lumi");
					if (o.value("companion", false)) {
						o["companion"] = false;
						Speak("LU_wald_stay_01", kPrioTalk, "talk");
					} else if (FriendLevel() >= CompanionLevel()) {
						o["companion"] = true;
						Speak("LU_wald_ask_01", kPrioTalk, "talk");
					} else {
						Speak("LU_wald_notyet_01", kPrioTalk, "talk");
					}
					Persist();
					logger::info("story: Lumi companion {} (friendship {} level {}, needs {})", o.value("companion", false) ? "on" : "off", FriendPoints(), FriendLevel(), CompanionLevel());
					Emit("EV_LUMI_COMPANION", { { "on", o.value("companion", false) } });
					OpenLumiTalk(false);
				} else if (id == "tut_toggle") {
					SetTutorialEnabled(!Tut().value("enabled", true));
					OpenLumiTalk();
				} else if (id == "tut_restart") {
					StartTutorial(true);
					CloseTalk();
				} else if (id == "tut_skip") {   // 11.12.: confirmation first
					g_talk.who = "lumi_skip";
					g_talk.choices = json::array({ { { "id", "skip_yes" }, { "label", "Yes, skip all lessons." } }, { { "id", "skip_no" }, { "label", "No, keep the lessons." } } });
					g_talk.panel = { { "title", "Skip the tutorial?" }, { "rows", json::array() },
						{ "note", "All of Lumi's lessons are marked as done. You keep everything the lessons give (Willa's tools, seeds, wood), "
						          "Thornvale now wanders in the middle of the garden, and corrupted animals appear in the forest. "
						          "You can still restart the lessons here later." } };
					PushTalk();
				} else if (id == "story") {
					CloseTalk();
					Tut()["snoozed"] = false;
					Persist();
				} else {
					CloseTalk();
				}
				return;
			}
			if (g_talk.who == "lumi_skip") {   // 11.12.
				if (id == "skip_yes") {
					SkipTutorial("lantern");
					CloseTalk();
				} else {
					OpenLumiTalk(false);
				}
				return;
			}
			if (g_talk.who == "thornvale_intro") {
				ClearCtx("talk");
				if (id == "yes") {
					Speak("TV_intro_10", kPrioQuest, "talk");
					SetQuest("DIS_MQ02", 100);
					Obj("thornvale")["inGarden"] = true;
					Obj("thornvale")["met"] = true;
					Persist();
					CloseTalk();   // 12.12.: he answers in the running world
					Emit("EV_STAG_HELP");
				} else if (id == "later") {
					Speak("TV_intro_11", kPrioQuest, "talk");
					SetQuest("DIS_MQ02", 30);
					CloseTalk();
				} else {
					CloseTalk();
				}
				return;
			}
			if (g_talk.who == "thornvale") {
				if (id == "upgrades") {
					OpenTvUpgrades(true);
				} else if (id == "hint" && Dungeon::KeyQuestOpen() && g_d.lines.contains("TV_key_hint_01")) {   // hpbar block: Willa's key first
					Speak("TV_key_hint_01", kPrioTalk, "talk");
					g_talk.panel = { { "title", "Willa's cellar key" }, { "rows", json::array() },
						{ "note", "The key only shows itself at night: search the Glowworm Edge in the night forest for a blue glow." } };
					PushTalk(false);
				} else if (id == "hint") {
					std::string line;
					auto        txt = ForestProg::NextZoneHint(line);   // phase C2a: what the next zone still needs
					if (Dungeon::PedestalsWaiting() && line.find(',') == std::string::npos && g_d.lines.contains("TV_ped_missing_01")) {
						// hpbar block: the Thornheart pedestals wait for Willa's heartlight crystals (one per food dungeon boss)
						line = "TV_ped_missing_01";
						txt = std::format("Willa's heartlight crystals belong on the pedestals in the Thornheart ({} / 4 placed, {} found). "
						                  "Each food dungeon's master leaves one behind.\n", Dungeon::CrystalsPlaced(), Dungeon::CrystalsFound()) + txt;
					}
					if (line.find(',') != std::string::npos) {   // C2b: a guardian's story = several of Thornvale's quest lines in a row
						ClearCtx("talk");
						for (size_t a = 0, b; a < line.size(); a = b + 1) {
							b = line.find(',', a);
							if (b == std::string::npos) b = line.size();
							Speak(line.substr(a, b - a), kPrioQuest, "talk");
						}
					} else
						Speak(line, kPrioTalk, "talk");
					g_talk.panel = { { "title", "What the forest needs" }, { "rows", json::array() }, { "note", txt } };
					PushTalk(false);
				} else {
					SpeakFrom("close", kPrioTalk);
					CloseTalk();
				}
				return;
			}
			// ---- phase C2a: Thornvale's forest upgrades (forest_progress.json, forestprog.cpp)
			if (g_talk.who == "tv_upg") {
				if (id == "back") {
					OpenThornvaleTalk();
				} else if (id == "feast") {
					OpenTvFeast(true);
				} else if (id == "info") {   // correction 10.12.: essence, lifetime dark stones, level cap and its next milestones
					g_talk.choices = ForestProg::UpgradeChoices();
					g_talk.panel = ForestProg::OverviewPanel();
					PushTalk(false);
				} else if (id.starts_with("u:")) {
					std::string msg;
					auto        r = ForestProg::BuyUpgrade(id.substr(2), msg);
					using B = ForestProg::Buy;
					ClearCtx("talk");
					SpeakFrom(r == B::kOk ? "buy" : r == B::kCap ? ForestProg::CapLine() : r == B::kMax ? "max" : r == B::kLocked ? "locked" : "lack", kPrioTalk);
					Emit(r == B::kOk ? "EV_UPG_BUY" : r == B::kCap ? "EV_UPG_CAP" : r == B::kMax ? "EV_UPG_MAX" : r == B::kLocked ? "EV_UPG_LOCKED" : "EV_UPG_LACK",
						{ { "id", id.substr(2) } });
					Game::Notify(msg);
					g_talk.choices = ForestProg::UpgradeChoices();
					g_talk.panel = { { "title", "Forest upgrades" }, { "rows", json::array() }, { "note", msg } };
					PushTalk(false);
				}
				return;
			}
			if (g_talk.who == "tv_feast") {
				if (id == "deliver") {
					std::string msg;
					auto        r = ForestProg::DeliverFeast(msg);
					using F = ForestProg::Feast;
					ClearCtx("talk");
					if (r == F::kOk || r == F::kLast) {
						SpeakFrom("dishDeliver", kPrioQuest);
						if (r == F::kLast) SpeakFrom("dishLast", kPrioQuest);
						Emit("EV_DISH_DELIVER", { { "last", r == F::kLast } });
						Emit("EV_FEAST_DONE", { { "last", r == F::kLast } });   // 21.12.2026: banter BAN_feast_01 listened for it, nobody sent it
					} else {
						SpeakFrom(r == F::kLocked ? "dishLocked" : r == F::kLowStar ? "dishLowStar" : r == F::kDone ? "max" : "feastMissing", kPrioTalk);
					}
					Game::Notify(msg);
					OpenTvFeast(false);
				} else {
					OpenTvUpgrades(false);
				}
				return;
			}
		}

		void OpenTvUpgrades(bool speak)
		{
			bool fresh = g_talk.who != "tv_upg";
			g_talk.who = "tv_upg";
			g_talk.speaker = "Thornvale";
			g_talk.role = "Forest upgrades";
			g_talk.choices = ForestProg::UpgradeChoices();
			g_talk.panel = { { "title", "Forest upgrades" }, { "rows", json::array() },
				{ "note", "Pick an upgrade: the panel shows its level, effect and the cost of the next level. A buys the next level." } };
			if (speak) SpeakFrom("open", kPrioTalk);
			PushTalk(fresh);
			Emit("EV_UPG_OPEN");
		}

		void OpenTvFeast(bool speak)
		{
			g_talk.who = "tv_feast";
			g_talk.role = "Thornvale's feast";
			g_talk.panel = ForestProg::FeastPanel();
			g_talk.choices = json::array({ { { "id", "deliver" }, { "label", "Serve Thornvale the next course" } }, { { "id", "back" }, { "label", "Back to the upgrades" } } });
			if (speak) SpeakFrom("feastOpen", kPrioTalk);
			PushTalk(true);
		}

		void OnTalkClosed()
		{
			if (!g_talkOpen) return;
			if (g_talk.who == "ext") {   // 15.12.2026 staff talk window (staff.cpp)
				auto cb = g_extClose;
				CloseTalk();
				if (cb) cb();
				return;
			}
			if (g_talk.who == "step" || g_talk.who == "mq00") {  // leaving the story window = "later"
				OnChoice("later");
				return;
			}
			if (g_talk.who == "thornvale_intro" && QuestStage("DIS_MQ02") < 100) {
				ClearCtx("talk");
				SetQuest("DIS_MQ02", 30);
			}
			if ((g_talk.who == "thornvale" || g_talk.who == "tv_upg" || g_talk.who == "tv_feast") && Rng::Chance(0.5)) SpeakFrom("close", kPrioTalk);
			CloseTalk();
		}

		void OpenLumiTalk(bool hello)
		{
			if (g_talkOpen && g_talkHeld) {   // 12.12.: still speaking - story talks must be heard, a plain greeting can be cut short
				if (!TalkIsStory()) ClearCtx("talk");
				return;
			}
			GiveSkipGifts("talk");
			if (MqTalk()) return;   // 23.12.2026 start quest: at the crossroads she asks the player to follow her
			auto& t = Tut();
			if (t.value("snoozed", false)) {  // the story question is still open
				t["snoozed"] = false;
				Persist();
				if (auto s = StepById(t.value("cursor", std::string()))) StartStep(*s);
				return;
			}
			// 12.12. (user): talked to during a running lesson -> "Not yet!" (no menu; the tutorial can still be skipped in the
			// SKSE Menu Framework page)
			if (hello && TutorialRunning()) {
				static int alt = 0;
				Speak((alt++ % 2) ? "LUI_tut_notyet_02" : "LUI_tut_notyet_01", kPrioComment, "comment");
				logger::info("story: Lumi talked to during the tutorial - 'not yet'");
				return;
			}
			g_talk = {};
			g_talk.who = "lumi";
			g_talk.speaker = "Lumi";
			g_talk.role = "Fairy of Willa's garden";
			bool on = t.value("enabled", true);
			// daily talk = friendship +5 (once per game day)
			int day = static_cast<int>(Game::GameHours() / 24.0);
			if (Obj("lumi").value("talkDay", -1) != day) {
				Obj("lumi")["talkDay"] = day;
				AddFriend(FriendCfg().value("dailyTalk", 5), "daily talk");
			}
			g_talk.choices = json::array({ { { "id", "advice" }, { "label", "What should I do next?" } }, { { "id", "learn" }, { "label", "I want to learn something." } },
				{ { "id", "companion" }, { "label", CompanionWanted() ? "You can stay in the garden from now on." : "Come with me to the forest?" } },
				{ { "id", "tut_toggle" }, { "label", on ? "No more lessons, please." : "Please show me the lessons again." } },
				{ { "id", "tut_restart" }, { "label", "Start the lessons from the beginning." } } });
			if (!t.value("finishedChain", false)) g_talk.choices.push_back({ { "id", "tut_skip" }, { "label", "Skip the tutorial." } });   // 11.12.
			g_talk.choices.push_back({ { "id", "bye" }, { "label", "Goodbye, Lumi." } });
			{
				int lv = FriendLevel(), nx = FriendNext();
				std::string note = nx > 0 ? std::format("Friendship {} ({} / {})", lv, FriendPoints(), nx) : std::format("Friendship {} (max)", lv);
				note += CompanionWanted() ? " - Lumi comes along into the forest." : (lv >= CompanionLevel() ? " - Lumi would come along into the forest." : "");
				g_talk.panel = { { "title", "Lumi" }, { "rows", json::array() }, { "note", note } };
			}
			PushTalk(hello);
			if (!hello) return;
			// story fix 10.12.2026: news Lumi kept for the player (QueueLumi, e.g. after a guardian she did not see) - said once, instead of hello
			if (auto pend = g_s.value("lumiPending", json::array()); pend.is_array() && !pend.empty()) {
				for (auto& l : pend)
					if (l.is_string()) Speak(l.get<std::string>(), kPrioQuest, "talk");
				g_s["lumiPending"] = json::array();
				Persist();
				Emit("EV_LANTERN");
				return;
			}
			static const char* kHello[] = { "LU_hello_01", "LU_hello_02", "LU_hello_03", "LU_hello_04" };
			Speak(kHello[Rng::Range(0, 3)], kPrioTalk, "talk");
			Emit("EV_LANTERN");
		}

		void OpenThornvaleTalk()
		{
			if (g_talkOpen && g_talkHeld) {   // 12.12.: still speaking - story talks must be heard, a plain greeting can be cut short
				if (!TalkIsStory()) ClearCtx("talk");
				return;
			}
			int st = QuestStage("DIS_MQ02");
			g_talk = {};
			g_talk.speaker = "Thornvale";
			g_talk.role = "Spirit of the forest";
			if (!TvInGarden() && st >= 10 && st < 100) {
				g_talk.who = "thornvale_intro";
				if (st < 30) SetQuest("DIS_MQ02", 30);
				Emit("EV_STAG_MET");
				for (int i = 1; i <= 9; ++i) Speak(std::format("TV_intro_{:02}", i), kPrioQuest, "talk");
				g_talk.choices = json::array({ { { "id", "yes" }, { "label", "I will help you." } }, { { "id", "later" }, { "label", "Not now." } } });
				PushTalk();
				return;
			}
			g_talk.who = "thornvale";
			// C2b: news first (a new guardian task, thanks after a purification) - queued by bosses.cpp, said once
			auto pend = g_s.value("tvPending", json::array());
			if (pend.is_array() && !pend.empty()) {
				for (auto& l : pend)
					if (l.is_string()) Speak(l.get<std::string>(), kPrioQuest, "talk");
				g_s["tvPending"] = json::array();
				Persist();
			} else {
				double h = Game::GameHourOfDay();
				std::string hello = h >= 5 && h < 10 ? "TV_hello_08" : (h >= 22 || h < 5) ? "TV_hello_07" : std::format("TV_hello_0{}", Rng::Range(1, 4));
				Speak(hello, kPrioTalk, "talk");
			}
			g_talk.choices = json::array({ { { "id", "upgrades" }, { "label", "Forest upgrades" } }, { { "id", "hint" }, { "label", "What should I do next?" } },
				{ { "id", "bye" }, { "label", "Goodbye." } } });
			PushTalk();
		}

		// ------------------------------------------------------------------------------------------- ambient
		// 11.12.2026 (user + DESIGN/20_Integration-Idle.md): no fixed order any more. AmbientTick collects ALL currently eligible entries
		// and picks one at random, weighted ("weight", else 1 + number of specific conditions). Pace per speaker (story.json idle.<speaker>.
		// intervalSec), first comment after loading after idle.firstDelaySec, after entering the garden idle.gardenEnterDelaySec. Recently
		// spoken lines: ring buffer per speaker (idle.recentPerSpeaker 80) + game time per line (idle.lineCooldownGameHours 72) in the co-save
		// (story flags "amb"); a line is free again only when it left the buffer AND its cooldown is over; an entry without a free line is no
		// candidate. Banter counts as one pick (both speakers near), its lines go into the buffers too.
		// Conditions: world (string or list), zone, hours, season, weather, garden{state, crop|family}, nearRef, friendship, requires{...};
		// optional gift (max one per game day via its group), setFlag, queue "garden" (event banter waits for the next garden moment).
		std::unordered_map<std::string, double> g_ambNext;  // entry id -> real time it may fire again
		std::unordered_map<std::string, double> g_spkNext;  // speaker -> real time of the next idle comment
		double      g_ambCheck = 0.0;
		double      g_ambGlobalNext = -1.0;  // < 0: not set since loading (first delay is rolled on the first tick)
		int         g_ambPicksSinceLoad = 0;
		std::string g_ambWorld;

		const json& AmbPace() { static const json e = json::object(); auto it = S().find("ambientPacing"); return it != S().end() && it->is_object() ? *it : e; }
		const json& IdleCfg() { static const json e = json::object(); auto it = S().find("idle"); return it != S().end() && it->is_object() ? *it : e; }
		double RandIn(const json& a, double lo, double hi)
		{
			if (a.is_array() && a.size() == 2 && a[0].is_number() && a[1].is_number()) {
				lo = a[0].get<double>();
				hi = a[1].get<double>();
			}
			return lo + Rng::Uniform() * (std::max)(0.0, hi - lo);
		}
		std::string SpeakerOfLine(const std::string& id)
		{
			auto it = g_d.lines.find(id);
			return it != g_d.lines.end() ? it->second.speaker : std::string("Lumi");
		}
		json& AmbRecent(const std::string& speaker)
		{
			auto& m = Obj("amb");
			if (!m["recent"].is_object()) m["recent"] = json::object();
			auto& r = m["recent"][Lower(speaker)];
			if (!r.is_array()) r = json::array();
			return r;
		}
		bool LineBlocked(const std::string& line)
		{
			auto& r = AmbRecent(SpeakerOfLine(line));
			for (auto& x : r)
				if (x.is_string() && x.get<std::string>() == line) return true;
			auto& am = Obj("amb");
			double said = am.contains("said") && am["said"].is_object() ? am["said"].value(line, -1e9) : -1e9;
			return Game::GameHours() < said + JNum(IdleCfg(), "lineCooldownGameHours", 72.0);
		}
		void Remember(const std::vector<std::string>& lines)
		{
			auto& m = Obj("amb");
			if (!m["said"].is_object()) m["said"] = json::object();
			double gh = Game::GameHours();
			int    mx = IdleCfg().value("recentPerSpeaker", 80);
			for (auto& l : lines) {
				auto& r = AmbRecent(SpeakerOfLine(l));
				for (auto it = r.begin(); it != r.end(); ++it)
					if (it->is_string() && it->get<std::string>() == l) {
						r.erase(it);
						break;
					}
				r.push_back(l);
				while (static_cast<int>(r.size()) > (std::max)(1, mx)) r.erase(r.begin());
				m["said"][l] = gh;
			}
			// the per-line times only matter while the cooldown runs: drop old ones (keeps the co-save small)
			double keep = JNum(IdleCfg(), "lineCooldownGameHours", 72.0);
			for (auto it = m["said"].begin(); it != m["said"].end();)
				if (it->is_number() && it->get<double>() + keep < gh) it = m["said"].erase(it);
				else ++it;
		}
		std::vector<std::string> LinesOfEntry(const json& e)
		{
			std::vector<std::string> v;
			for (auto& l : e.value("lines", json::array()))
				if (l.is_string()) v.push_back(l.get<std::string>());
			return v;
		}
		std::vector<std::string> SpeakersOfEntry(const json& e)
		{
			std::vector<std::string> sp;
			if (e.value("banter", false)) {
				for (auto& l : LinesOfEntry(e))
					if (auto s = SpeakerOfLine(l); std::ranges::find(sp, s) == sp.end()) sp.push_back(s);
			} else
				sp.push_back(e.value("speaker", std::string("Lumi")));
			return sp;
		}
		// an entry is a candidate only with a free line (banter: its own cooldown decides, see cooldownGameHours)
		bool EntryHasFreeLine(const json& e)
		{
			if (e.value("banter", false)) return true;
			auto v = LinesOfEntry(e);
			return std::ranges::any_of(v, [](auto& l) { return !LineBlocked(l); });
		}

		std::string PickLine(const json& e)
		{
			auto id = e.value("id", std::string());
			auto rare = e.value("rare", json::object());
			for (auto& [rid, p] : rare.items())
				if (p.is_number() && !LineBlocked(rid) && Rng::Chance(p.get<double>())) return rid;
			auto lines = LinesOfEntry(e);
			if (lines.empty()) return {};
			std::vector<std::string> fresh;
			for (auto& l : lines)
				if (!LineBlocked(l)) fresh.push_back(l);
			if (!fresh.empty()) return fresh[Rng::Range(0, static_cast<int>(fresh.size()) - 1)];
			return e.contains("event") ? lines[Rng::Range(0, static_cast<int>(lines.size()) - 1)] : std::string();   // events always speak
		}

		bool OneOf(const json& want, const std::string& have)   // "x" or ["x", "y"], case-insensitive
		{
			auto L = Lower(have);
			if (want.is_string()) return Lower(want.get<std::string>()) == L;
			if (want.is_array())
				for (auto& w : want)
					if (w.is_string() && Lower(w.get<std::string>()) == L) return true;
			return false;
		}
		std::string SeasonNow()
		{
			auto s = Seasons::Now();
			if (!s.empty()) return s;
			int m = Seasons::MonthAt(Game::GameHours());   // seasons mode off: Skyrim calendar
			return m == 11 || m <= 1 ? "winter" : m <= 4 ? "spring" : m <= 7 ? "summer" : "autumn";
		}
		// rain / snow / storm / fog / cloudy / clear. storm + fog by the weather's editor id (needs editor ids loaded, e.g. po3 Tweaks;
		// without them storm counts as rain and fog never matches)
		std::vector<std::string> WeatherNow()
		{
			std::vector<std::string> out;
			auto sky = RE::Sky::GetSingleton();
			auto w = sky ? sky->currentWeather : nullptr;
			if (!w) return { "clear" };
			std::string ed = w->GetFormEditorID() ? Lower(w->GetFormEditorID()) : "";
			auto f = w->data.flags;
			bool rain = f.any(RE::TESWeather::WeatherDataFlag::kRainy), snow = f.any(RE::TESWeather::WeatherDataFlag::kSnow);
			if (snow) out.push_back("snow");
			if (rain) out.push_back("rain");
			if (rain && (ed.find("storm") != std::string::npos || ed.find("thunder") != std::string::npos)) out.push_back("storm");
			if (ed.find("fog") != std::string::npos) out.push_back("fog");
			if (!rain && !snow) {
				out.push_back(f.any(RE::TESWeather::WeatherDataFlag::kCloudy) ? "cloudy" : "clear");
				if (f.any(RE::TESWeather::WeatherDataFlag::kCloudy)) out.push_back("clear");   // "clear" = no rain / snow
			}
			return out;
		}
		bool ZoneOk(const json& want, RE::TESObjectREFR* pc)   // "d1".."n4", or 1..4 (day or night), or an array of those
		{
			auto key = ForestProg::ZoneKeyOf(pc);
			if (key.empty()) return false;
			auto one = [&](const json& z) {
				if (z.is_number_integer()) return key.size() == 2 && key[1] - '0' == z.get<int>();
				if (z.is_string()) return Lower(z.get<std::string>()) == key;
				return false;
			};
			if (want.is_array()) return std::ranges::any_of(want, one);
			return one(want);
		}
		// garden summary (only in the garden, cached 5 s): {state, crop} pairs - state "" = planted at all, ripe, dry, dead, weeds
		std::vector<std::pair<std::string, std::string>> g_gsum;
		double g_gsumAt = -100.0;
		const std::vector<std::pair<std::string, std::string>>& GardenSummary()
		{
			if (Now() - g_gsumAt < 5.0) return g_gsum;
			g_gsumAt = Now();
			g_gsum.clear();
			auto& st = State::Get();
			double gh = Game::GameHours();
			std::scoped_lock l(st.lock);
			bool frostSoon = false;
			if (Skills::RankOf(st, "weather_wise") > 0) {
				int fd = Garden::FrostInDays(static_cast<int>(Skills::Val("weather_wise", "warnDays", 3)));
				frostSoon = fd > 0;
			}
			for (auto& [k, p] : st.plots) {
				bool weeds = p.problemSince.contains("weeds");
				bool pests = p.problemSince.contains("pests"), disease = p.problemSince.contains("disease");
				bool dry = gh >= p.wateredUntil && Garden::FrostInDays(0) != 0;   // 13.12.: the snow waters the beds in winter
				auto add = [&](const PlotState& u) {
					if (u.crop.empty() || u.partOf >= 0) return;
					g_gsum.push_back({ "", u.crop });
					bool ripe = Garden::PlotRipe(u);
					if (ripe) g_gsum.push_back({ "ripe", u.crop });
					if (u.withered || p.withered || u.plants < u.plantsStart) g_gsum.push_back({ "dead", u.crop });
					if (weeds) g_gsum.push_back({ "weeds", u.crop });
					if (pests && !u.withered) g_gsum.push_back({ "pests", u.crop });       // runde 4
					if (disease && !u.withered) g_gsum.push_back({ "disease", u.crop });   // runde 4
					if (u.frostNext > 0.0 && !u.withered) g_gsum.push_back({ "frost", u.crop });   // runde 4: frost is killing it right now
					else if (frostSoon && !u.withered)   // block 7: Weather Wise - Lumi warns before the frost season
						if (auto cat = Data::Get(); cat)
							if (auto cr = cat->FindCrop(u.crop); cr && !cr->hardy) g_gsum.push_back({ "frost", u.crop });
					if (dry && !ripe && !u.withered) g_gsum.push_back({ "dry", u.crop });
				};
				if (p.slots.empty()) add(p);
				else
					for (auto& u : p.slots) add(u);
			}
			// 11.12.2026 husbandry block: farm states for Lumi's hints ("farm_hungry", "farm_produce", ...; crop = "")
			if (auto cat = Data::Get(); cat)
				for (auto& fs : Husbandry::HintStates(*cat, st, gh)) g_gsum.push_back({ fs, "" });
			return g_gsum;
		}
		bool CropMatches(const std::string& crop, const std::string& want)
		{
			if (crop == want) return true;
			auto fam = S().value("cropFamilies", json::object()).value(want, json::array());
			return std::ranges::any_of(fam, [&](auto& x) { return x.is_string() && x.get<std::string>() == crop; });
		}
		bool GardenOk(const json& g, RE::TESObjectREFR* pc)
		{
			if (WorldOf(pc) != "garden") return false;
			auto state = g.value("state", std::string()), crop = g.value("crop", std::string());
			for (auto& [s, c] : GardenSummary())
				if (s == state && (crop.empty() || CropMatches(c, crop))) return true;
			return false;
		}
		bool NearRefOk(const json& want, RE::TESObjectREFR* pc)
		{
			const json& refs = JObj(S(), "nearRefs");
			double d = JNum(IdleCfg(), "nearRefDist", 1200.0);
			auto names = want.is_array() ? want : json::array({ want });
			for (auto& n : names) {
				if (!n.is_string()) continue;
				for (auto& ed : JArr(refs, n.get<std::string>()))
					if (ed.is_string())
						if (auto r = Ref(ed.get<std::string>()); r && !r->IsDisabled() && r->GetWorldspace() == pc->GetWorldspace() && r->GetPosition().GetDistance(pc->GetPosition()) <= d)
							return true;
			}
			return false;
		}
		// requires keys of the idle pack beyond RequiresOk; a key the DLL does not know yet -> not eligible (logged once)
		bool IdleRequiresOk(const json& r, const std::string& id)
		{
			static std::set<std::string> warned;
			auto pc = PC();
			auto& fl = Obj("flags");
			for (auto& [k, v] : r.items()) {
				bool ok = true;
				if (k == "world" || k == "upgrade" || k == "plotRipe" || k == "stepDone" || k == "quest" || k == "hours" || k == "hired" || k == "anyUpgrade" || k == "skillPoints") continue;   // RequiresOk
				else if (k == "thornvaleInGarden") ok = v.is_boolean() && v.get<bool>() == TvInGarden();
				else if (k == "lumiFriendMin" || k == "tvFriendMin") ok = v.is_number() && FriendLevel() >= v.get<int>();   // Thornvale: = Lumi level
				else if (k == "witchDefeated") ok = v.is_boolean() && v.get<bool>() == ForestProg::WitchDefeated();
				else if (k == "tvMet") ok = v.is_boolean() && v.get<bool>() == (QuestStage("DIS_MQ02") >= 10 || TvInGarden());
				else if (k == "fairyIntro") ok = v.is_boolean() && v.get<bool>() == (fl.value("fairyIntro", false) || Obj("seen").value("lumi_fairy_first", false));
				else if (k == "wrenFound" || k == "keyFound" || k == "sealKnown" || k == "forgeBuilt") ok = v.is_boolean() && v.get<bool>() == fl.value(k, false);
				else if (k == "fairiesFreedMin") ok = v.is_number() && fl.value("fairiesFreed", 0) >= v.get<int>();
				else if (k == "crystalsPlacedMin") ok = v.is_number() && Dungeon::CrystalsPlaced() >= v.get<int>();   // set into the Thornheart, not only found
				else if (k == "crystalsMin") ok = v.is_number() && fl.value("crystals", 0) >= v.get<int>();
				else if (k == "zoneOpen") ok = std::ranges::all_of(v.is_array() ? v : json::array({ v }), [](auto& z) { return z.is_string() && ForestProg::ZoneOpen(z.get<std::string>()); });
				else if (k == "guardian" || k == "guardiansMin") {
					int done = 0;
					bool all = true;
					auto want = k == "guardian" ? (v.is_array() ? v : json::array({ v })) : json::array();
					for (auto& b : want) {
						auto d = b.is_string() ? Bosses::Def(b.get<std::string>()) : nullptr;
						all = all && d && ForestProg::GuardianIsDone(d->value("zone", std::string()));
					}
					for (auto z : { "n1", "d3", "n2", "d4", "n3" }) done += ForestProg::GuardianIsDone(z) ? 1 : 0;
					ok = k == "guardian" ? all : (v.is_number() && done >= v.get<int>());
				} else if (k == "zoneCleansed") {   // 15.12.2026: true = the zone the player stands in; ["n1", ...] = these zones
					if (v.is_boolean()) ok = v.get<bool>() == ForestProg::ZoneCleansed(ForestProg::ZoneKeyOf(pc));
					else ok = v.is_array() && std::ranges::all_of(v, [](auto& z) { return z.is_string() && ForestProg::ZoneCleansed(z.get<std::string>()); });
				} else if (k == "playerIdleMin") {   // 15.12.2026: the player has not moved for N seconds
					static RE::NiPoint3 lastPos{};
					static double       stillSince = Now();
					if (pc) {
						if (pc->GetPosition().GetDistance(lastPos) > 40.0f) { lastPos = pc->GetPosition(); stillSince = Now(); }
					}
					ok = v.is_number() && Now() - stillSince >= v.get<double>();
				} else if (k == "tablesMin") {   // 15.12.2026: tables in use in the restaurant (distinct tables of the usable seats)
					std::set<RE::FormID> t;
					for (auto& s : Restaurant::World::Seats()) if (s.table) t.insert(s.table);
					ok = v.is_number() && static_cast<int>(t.size()) >= v.get<int>();
				} else if (k == "guests") ok = v.is_number() && Restaurant::GuestsPresent() == v.get<int>();   // 15.12.2026
				else if (k == "guestsMin") ok = v.is_number() && Restaurant::GuestsPresent() >= v.get<int>();
				else if (k == "dishesServedMin") {
					auto& st = State::Get();
					std::scoped_lock l(st.lock);
					ok = v.is_number() && st.stats.portionsSold >= v.get<std::int64_t>();
				} else if (k == "stoneNear" || k == "stonesStanding") {
					bool isNear = pc && ForestProg::NearestDarkstone(pc->GetPosition(), k == "stoneNear" ? 1600.0f : 6000.0f) != nullptr;
					ok = v.is_boolean() && v.get<bool>() == isNear;
				} else {
					if (warned.insert(k).second) logger::info("story: ambient requires '{}' not supported yet - entries with it stay silent (first: {})", k, id);
					ok = false;
				}
				if (!ok) return false;
			}
			return true;
		}

		// 11.12. perf 2: world / season / weather / hour once per check round (AmbientTick tests ~280 entries every second)
		struct AmbCtx
		{
			double                   at{ -100.0 };
			std::string              world, season;
			std::vector<std::string> weather;
			double                   hour{ 0.0 };
			bool                     weatherOk{ false };
		} g_ambCtx;
		const AmbCtx& AmbientCtx(RE::TESObjectREFR* pc)
		{
			if (Now() - g_ambCtx.at > 0.25) {
				g_ambCtx.at = Now();
				g_ambCtx.world = WorldOf(pc);
				g_ambCtx.season = SeasonNow();
				g_ambCtx.hour = Game::GameHourOfDay();
				g_ambCtx.weatherOk = false;   // weather only when an entry asks for it
			}
			return g_ambCtx;
		}
		const std::vector<std::string>& AmbientWeather()
		{
			if (!g_ambCtx.weatherOk) {
				g_ambCtx.weather = WeatherNow();
				g_ambCtx.weatherOk = true;
			}
			return g_ambCtx.weather;
		}

		bool AmbientConditions(const json& e, bool fromEvent)
		{
			if (!e.value("enabled", true)) return false;
			auto pc = PC();
			if (!pc) return false;
			auto id = e.value("id", std::string());
			if (e.value("once", false) && Obj("seen").value(id, false)) return false;
			if (!fromEvent) {   // cheap timers first
				if (auto it = g_ambNext.find(id); it != g_ambNext.end() && Now() < it->second) return false;
			}
			const auto& cx = AmbientCtx(pc);
			if (e.contains("world") && !OneOf(e["world"], cx.world)) return false;
			if (e.contains("hours") && !HourIn(e["hours"], cx.hour)) return false;
			if (e.contains("season") && (!Seasons::Active() || !OneOf(e["season"], cx.season))) return false;   // 13.12.: no season talk without seasons
			if (e.contains("weather")) {
				const auto& wn = AmbientWeather();
				if (std::ranges::none_of(wn, [&](auto& w) { return OneOf(e["weather"], w); })) return false;
			}
			if (e.contains("friendshipMin") && FriendLevel() < e.value("friendshipMin", 0)) return false;
			if (e.contains("friendshipPointsMin") && FriendPoints() < e.value("friendshipPointsMin", 0)) return false;
			if (e.contains("zone") && !ZoneOk(e["zone"], pc)) return false;
			if (e.contains("garden") && !GardenOk(e["garden"], pc)) return false;
			if (e.contains("nearRef") && !NearRefOk(e["nearRef"], pc)) return false;
			const json& rq = JObj(e, "requires");
			if (!RequiresObjOk(rq) || !IdleRequiresOk(rq, id)) return false;
			double gh = Game::GameHours();
			auto&  cd = Obj("cd");
			if (e.contains("cooldownGameHours") && gh < cd.value(id, -1e9) + JNum(e, "cooldownGameHours", 0.0)) return false;
			if (auto g = e.value("group", std::string()); !g.empty() && e.contains("groupGameHours") && gh < cd.value("group:" + g, -1e9) + JNum(e, "groupGameHours", 0.0)) return false;
			if (!fromEvent && Now() < g_ambNext[id]) return false;
			if (!fromEvent && !EntryHasFreeLine(e)) return false;
			// every speaker of the entry must be loaded and near the player (banter: both)
			// runde 4: a directed Lumi hint flies to the player first - no distance rule, no idle pace (own cooldowns only)
			bool directed = IsDirected(e);
			double sg = JNum(Sub("speech"), "speakerGapSeconds", 4.0);
			for (auto& sp : SpeakersOfEntry(e)) {
				auto r = SpeakerRef(sp);
				if (!r || r == pc) return false;
				if (r->IsDisabled() || !r->Get3D() || r->GetWorldspace() != pc->GetWorldspace()) return false;
				if (!directed && r->GetPosition().GetDistance(pc->GetPosition()) > JNum(e, "near", 700.0)) return false;
				if (Now() < g_speakerFree[sp] + sg || IsSpeaking(sp)) return false;
				if (!fromEvent && !directed && Now() < g_spkNext[sp]) return false;
			}
			if (fromEvent && e.contains("chance") && !Rng::Chance(JNum(e, "chance", 1.0))) return false;
			return true;
		}

		// "gift": "item xN" | "seed:random" | "berry:wild xN" | "mushroom:forest xN" | "random:rare" or {item, count, star, prefix}.
		// Booked into the stores through the normal economy path (Rules::AddGathered), toast "Lumi gave you: ...".
		std::string RandomSeasonSeed(const Catalog& cat, int level)
		{
			std::vector<std::string> ok;
			double gh = Game::GameHours();
			for (auto& id : cat.cropOrder) {
				auto it = cat.crops.find(id);
				if (it == cat.crops.end() || it->second.seedId.empty() || it->second.minGardenLevel > level || !Garden::InSeason(it->second, gh)) continue;
				if (!cat.FindItem(it->second.seedId) || it->second.plot != "bed") continue;
				ok.push_back(it->second.seedId);
			}
			return ok.empty() ? std::string() : ok[Rng::Range(0, static_cast<int>(ok.size()) - 1)];
		}
		void GiveAmbientGift(const json& e)
		{
			auto cat = Data::Get();
			if (!cat) return;
			std::string item, spec;
			int         n = 1, star = 1;
			std::string prefix = e.value("speaker", std::string("Lumi")) + " gave you: ";
			auto& g = e["gift"];
			if (g.is_object()) {
				item = g.value("item", std::string());
				n = g.value("count", 1);
				star = g.value("star", 1);
				prefix = g.value("prefix", prefix);
			} else if (g.is_string()) {
				spec = Lower(g.get<std::string>());
				if (auto x = spec.rfind(" x"); x != std::string::npos) {
					n = (std::max)(1, std::atoi(spec.c_str() + x + 2));
					spec = spec.substr(0, x);
				}
				int level;
				{
					auto& st = State::Get();
					std::scoped_lock l(st.lock);
					level = st.Level(Skill::kGarden);
				}
				auto season = SeasonNow();
				if (spec == "random:rare") {
					int k = Rng::Weighted({ 2.0, 2.0, 1.0 });
					spec = k == 0 ? "fairy_dust" : k == 1 ? "seed:random" : "forest_essence_radiant";
					n = 1;
					if (k == 1) star = 2;
				}
				if (spec == "seed:random") {
					item = RandomSeasonSeed(*cat, level);
					n = 2;
				} else if (spec == "berry:wild")
					item = season == "spring" ? "strawberry" : season == "summer" ? "raspberry" : "blueberry";
				else if (spec == "mushroom:forest") {
					static const char* m[] = { "chanterelle", "field_mushroom", "oyster_mushroom" };
					item = m[Rng::Range(0, 2)];
				} else
					item = spec;
			}
			star = std::clamp(star, 1, kStars);
			if (item.empty() || n <= 0 || !cat->FindItem(item)) {
				logger::warn("story: ambient {} - gift '{}' could not be resolved", e.value("id", std::string()), g.dump());
				return;
			}
			std::string msg;
			{
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				auto r = Rules::AddGathered(*cat, st, item, star, n);
				StarCounts by{};
				by[star - 1] = r.stored + r.physical;
				msg = DescribeGain(*cat, item, by, &st);
				if (r.lost > 0) msg += std::format("\nStorage full: {} lost.", r.lost);
				st.Touch();
			}
			Game::Notify(prefix + msg);
			logger::info("story: ambient {} gift {} x{} ({}-star)", e.value("id", std::string()), item, n, star);
		}

		void FireAmbient(const json& e)
		{
			auto id = e.value("id", std::string());
			std::vector<std::string> said;
			std::string line;
			if (e.value("banter", false)) said = LinesOfEntry(e);
			else {
				line = PickLine(e);
				if (line.empty()) return;
				said.push_back(line);
			}
			double gh = Game::GameHours();
			auto&  cd = Obj("cd");
			cd[id] = gh;
			if (auto g = e.value("group", std::string()); !g.empty()) cd["group:" + g] = gh;
			if (e.value("once", false)) Obj("seen")[id] = true;
			if (auto f = e.value("setFlag", std::string()); !f.empty()) Obj("flags")[f] = true;
			if (auto c = e.find("cooldownSec"); c != e.end() && c->is_array() && c->size() == 2)
				g_ambNext[id] = Now() + (*c)[0].get<double>() + Rng::Uniform() * ((*c)[1].get<double>() - (*c)[0].get<double>());
			if (auto& am = Obj("amb"); am.contains("pending") && am["pending"].is_object()) am["pending"].erase(id);
			Remember(said);
			bool directed = IsDirected(e);
			if (!directed)   // runde 4: directed hints do not push back the idle chatter (and are not scaled by the talk frequency)
				for (auto& sp : SpeakersOfEntry(e)) {
					auto iv = IdleCfg().value(Lower(sp), json::object()).value("intervalSec", AmbPace().value("gapSec", json::array({ 35, 100 })));
					// block 7: Lumi's Blessing - Lumi comments (tips) more often
					double bless = sp == "Lumi" && Skills::Rank("lumis_blessing") > 0 ? 1.0 / (std::max)(1.0, Skills::Val("lumis_blessing", "lumiTipMult", 1.5)) : 1.0;
					g_spkNext[sp] = Now() + RandIn(iv, 35.0, 100.0) * (std::max)(0.25, UISettings::TalkIntervalScale()) * bless;
				}
			Persist();
			if (e.value("banter", false)) {
				for (auto& l : said) Speak(l, kPrioTutorial, "banter:" + id);  // a sequence
			} else {
				bool hum = id.find("hum") != std::string::npos;
				if (!(directed && StartLumiHint(line, id)))
					Speak(line, e.contains("event") || directed ? kPrioComment : (hum ? kPrioHum : kPrioAmbient), "ambient:" + id);
			}
			if (e.contains("gift")) GiveAmbientGift(e);
			logger::info("story: ambient pick {} -> {} (pick {} since load)", id, e.value("banter", false) ? std::format("banter, {} line(s)", said.size()) : line,
				++g_ambPicksSinceLoad);
		}

		double EntryWeight(const json& e)
		{
			if (e.contains("weight")) return (std::max)(0.0, JNum(e, "weight", 1.0));
			double w = 1.0;
			for (auto k : { "garden", "zone", "weather", "season", "nearRef" })
				if (e.contains(k)) w += 1.0;
			if (e.contains("event")) w += 3.0;
			return w;
		}

		// runde 4: directed garden hints (story.json "hint": true / lumi_hint_*) - checked every second, own cooldowns only
		bool HintTick(RE::TESObjectREFR* pc)
		{
			auto a = pc ? pc->As<RE::Actor>() : nullptr;
			if (!a || a->IsInCombat() || Bosses::FightActive()) return false;
			if (auto ui = RE::UI::GetSingleton(); (ui && ui->GameIsPaused()) || StoryUI::TalkOpen()) return false;
			if (!g_t.running.empty()) {   // a lesson that is speaking / a dialog step keeps priority
				auto s = StepById(g_t.running);
				if (!s || s->contains("talk") || CtxBusy("step:" + g_t.running) || Now() - g_t.started < 8.0) return false;
			}
			static const json noAmb = json::array();
			auto        ait = S().find("ambient");
			const json& amb = ait != S().end() && ait->is_array() ? *ait : noAmb;
			std::vector<const json*> ok;
			for (auto& e : amb)
				if (IsDirected(e) && !e.contains("event") && !e.contains("queue") && AmbientConditions(e, false)) ok.push_back(&e);
			if (ok.empty()) return false;
			std::vector<double> wts;
			for (auto* e : ok) wts.push_back(EntryWeight(*e));
			int k = Rng::Weighted(wts);
			if (k < 0) return false;
			json pick = *ok[k];
			FireAmbient(pick);
			return true;
		}

		void AmbientTick()
		{
			if (Now() < g_ambCheck) return;
			g_ambCheck = Now() + 1.0;
			auto pc = PC();
			if (!pc) return;
			auto& I = IdleCfg();
			auto  w = WorldOf(pc);
			if (g_ambGlobalNext < 0.0) {
				double d = RandIn(I.value("firstDelaySec", AmbPace().value("firstDelaySec", json::array())), 45.0, 120.0);
				g_ambGlobalNext = Now() + d;
				g_ambWorld = w;
				logger::info("story: ambient - first comment in {:.0f} s at the earliest", d);
				return;
			}
			if (w != g_ambWorld) {
				g_ambWorld = w;
				if (w == "garden") g_ambGlobalNext = (std::max)(g_ambGlobalNext, Now() + RandIn(I.value("gardenEnterDelaySec", json::array()), 20.0, 60.0));
			}
			if (g_play || !g_queue.empty() || g_talkOpen || g_hint.on || GameMenuOpen()) return;
			if (HintTick(pc)) return;   // runde 4: directed garden hints - not tied to the idle pace / talk frequency
			if (Now() < g_ambGlobalNext) return;
			if (UISettings::TalkIntervalScale() <= 0.0) return;   // runde 4: idle chatter switched off in the interface settings
			// 11.12. (user): idles also during steps that only wait for the player (e.g. "find Thornvale at dusk") - paused only
			// while the tutorial itself speaks (its lines, done lines, a dialog step) and for a moment after a step started
			if (!g_t.running.empty()) {
				auto s = StepById(g_t.running);
				bool dialog = s && s->contains("talk");
				double quiet = s ? JNum(*s, "idleAfterSec", 20.0) : 20.0;
				if (!s || dialog || CtxBusy("step:" + g_t.running) || Now() - g_t.started < quiet) return;
				if (std::ranges::any_of(g_queue, [](auto& q) { return q.ctx.starts_with("done:") || q.ctx.starts_with("step:"); })) return;
			}
			if (pc->IsInCombat() || Bosses::FightActive()) return;
			if (auto ui = RE::UI::GetSingleton(); (ui && ui->GameIsPaused()) || StoryUI::TalkOpen()) return;
			std::vector<const json*> ok;
			// 11.12. performance: no copy of all ~280 entries every second - the pointers stay valid within this call (nothing below
			// reloads the story data before the pick is copied)
			static const json noAmb = json::array();
			auto        ait = S().find("ambient");
			const json& amb = ait != S().end() && ait->is_array() ? *ait : noAmb;
			json pend = json::object();
			if (auto& am = Obj("amb"); am.contains("pending") && am["pending"].is_object()) pend = am["pending"];
			for (auto& e : amb) {
				if (IsDirected(e) && !e.contains("event")) continue;   // runde 4: handled by HintTick
				if (e.contains("queue") && e.value("queue", std::string()) != "garden") continue;
				bool pending = pend.value(e.value("id", std::string()), false);
				if (e.contains("event") && !pending) continue;
				if (AmbientConditions(e, false)) ok.push_back(&e);
			}
			if (ok.empty()) return;
			std::vector<double> wts;
			for (auto* e : ok) wts.push_back(EntryWeight(*e));
			int k = Rng::Weighted(wts);
			if (k < 0) return;
			json pick = *ok[k];   // copy: S() may be reloaded by Speak/events
			FireAmbient(pick);
		}

		// story fix 10.12.2026: an event entry with "queue": "thornvale" | "lumi" does not speak now - its lines wait for the next talk
		// window of that character (Thornvale before his greeting, Lumi before her hello); "once" as usual, "requires" checked, no distance rule
		void QueueEntry(const json& e, const std::string& ev)
		{
			auto id = e.value("id", std::string());
			if (e.value("once", false) && Obj("seen").value(id, false)) return;
			if (!RequiresOk(json{ { "requires", e.value("requires", json::object()) } })) return;
			std::vector<std::string> ids;
			for (auto& l : e.value("lines", json::array()))
				if (l.is_string()) ids.push_back(l.get<std::string>());
			if (ids.empty()) return;
			if (e.value("once", false)) Obj("seen")[id] = true;
			auto who = e.value("queue", std::string());
			if (who == "lumi") QueueLumi(ids);
			else QueueThornvale(ids);
			logger::info("story: {} queued {} line(s) for {} ({})", id, ids.size(), who, ev);
		}

		void AmbientEvent(const std::string& ev, const json& detail)
		{
			for (auto& e : S().value("ambient", json::array()))   // queued entries first - they never block a spoken one
				if (e.value("event", std::string()) == ev && e.contains("queue") && e.value("enabled", true) &&
					Matches(json{ { "event", ev }, { "match", e.value("match", json::object()) } }, ev, detail)) {
					if (e.value("queue", std::string()) == "garden") {   // idle pack: banter for the next moment together in the garden
						auto id = e.value("id", std::string());
						if (e.value("once", false) && Obj("seen").value(id, false)) continue;
						if (!Obj("amb")["pending"].is_object()) Obj("amb")["pending"] = json::object();
						Obj("amb")["pending"][id] = true;
						Persist();
						logger::info("story: {} waits for the next garden moment ({})", id, ev);
					} else
						QueueEntry(e, ev);
				}
			for (auto& e : S().value("ambient", json::array())) {
				if (e.value("event", std::string()) != ev || e.contains("queue")) continue;
				if (!IsDirected(e) && UISettings::TalkIntervalScale() <= 0.0) continue;   // runde 4: chatter off
				if (!Matches(json{ { "event", ev }, { "match", e.value("match", json::object()) } }, ev, detail)) continue;
				if (!AmbientConditions(e, true)) continue;
				FireAmbient(e);
				return;
			}
		}

		// ------------------------------------------------------------------------------------------- events
		std::mutex                                      g_evLock;
		std::deque<std::pair<std::string, json>>        g_events;
		std::string                                     g_lastWorld;
		double                                          g_slowTick = 0.0;
		std::atomic_int                                 g_tutGate{ -1 };   // TutorialSpiritGate() (set in SlowTick)
		std::atomic_int                                 g_tutProg{ -1 };   // TutorialProgress() (set in SlowTick)
		std::set<std::string>                           g_ripeSent;

		void HandleEvent(const std::string& ev, const json& detail)
		{
			if (Config::Get().debugLog || ev.rfind("EV_TUT", 0) != 0) logger::info("story: event {} {}", ev, detail.dump());
			auto& t = Tut();
			if (ev == "EV_ENTER_GARDEN" && !t.value("started", false) && t.value("enabled", true) && S().value("startTrigger", std::string("gardenEntry")) == "gardenEntry")
				StartTutorial(false);
			if (ev == "EV_ENTER_GARDEN" && t.value("snoozed", false) && detail.value("again", false)) {
				t["snoozed"] = false;
				Persist();
			}
			TutorialEvent(ev, detail);
			AmbientEvent(ev, detail);
			// Lumi friendship (forest help)
			if (ev == "EV_ZONE_CLEANSED") AddFriend(FriendCfg().value("zoneCleansed", 10), "zone cleansed");
			else if (ev == "EV_STONE_DESTROYED") AddFriend(FriendCfg().value("forestHelp", 1), "dark stone", true);
			else if (ev == "EV_FAIRY_FREED" && detail.value("defeated", false)) {
				AddFriend(FriendCfg().value("forestHelp", 1), "fairy freed", true);
				auto& fl = Obj("flags");
				fl["fairiesFreed"] = fl.value("fairiesFreed", 0) + 1;   // idle pack: requires.fairiesFreedMin
				Persist();
			}
		}

		// ---- night forest rules (10.12.2026): open only at night (story.json nightForest open/close = the night hours of the forest
		// data, NIGHT_START_HOUR 20 / NIGHT_END_HOUR 5), warning shortly before dawn, at dawn fade out -> garden arrival point
		// (waits while a menu is open or the player is in combat). Sleep/Wait is blocked there (menu sink below).
		const json& NightCfg() { static const json e = json::object(); auto it = S().find("nightForest"); return it != S().end() && it->is_object() ? *it : e; }
		bool NightOpenNow()
		{
			auto& N = NightCfg();
			return HourIn(json::array({ JNum(N, "open", 20.0), JNum(N, "close", 5.0) }), Game::GameHourOfDay());
		}
		std::string NightMsg(const char* k, const char* def) { return NightCfg().value("messages", json::object()).value(k, std::string(def)); }
		RE::TESImageSpaceModifier* Imod(const char* key, RE::FormID def)
		{
			auto spec = NightCfg().value(key, std::string());
			auto f = spec.empty() ? nullptr : ParseFormSpec(spec);
			if (!f) f = RE::TESForm::LookupByID(def);
			return f ? f->As<RE::TESImageSpaceModifier>() : nullptr;
		}
		int    g_dawn = 0;
		double g_dawnT = 0.0;
		bool   g_dawnWarned = false;
		void NightRulesTick()
		{
			auto pc = PC();
			if (!pc) return;
			auto& N = NightCfg();
			if (!N.value("enabled", true)) return;
			auto w = WorldOf(pc);
			if (g_dawn == 1) {
				if (Now() < g_dawnT) return;
				if (auto hold = Imod("holdImod", 0x000F756E)) RE::ImageSpaceModifierInstanceForm::Trigger(hold, 1.0f, nullptr);
				auto to = Ref(N.value("arrive", std::string("EE_GardenReturnArrive")));
				if (to) pc->MoveTo(to);
				logger::info("story: night forest - dawn, player moved to the garden ({})", to ? "ok" : "arrival marker missing");
				g_dawn = 2;
				g_dawnT = Now() + 25.0;
				return;
			}
			if (g_dawn == 2) {
				if ((w == "garden" && pc->Get3D()) || Now() > g_dawnT) {
					if (auto f = Imod("fadeImod", 0x000F756D)) RE::ImageSpaceModifierInstanceForm::Stop(f);
					if (auto hold = Imod("holdImod", 0x000F756E)) RE::ImageSpaceModifierInstanceForm::Stop(hold);
					if (auto back = Imod("backImod", 0x000F756F)) RE::ImageSpaceModifierInstanceForm::Trigger(back, 1.0f, nullptr);
					g_dawn = 0;
				}
				return;
			}
			if (w != "night") {
				g_dawnWarned = false;
				return;
			}
			// 11.12.2026 (user): game time stands still during a guardian fight (bosses.cpp); dawn never interrupts one. After the
			// fight (epilogue lines included) a short pause, and the fade waits while a line is still playing (at most 15 s).
			static double fightEndAt = -100.0;
			if (Bosses::FightActive()) {
				fightEndAt = Now();
				return;
			}
			if (!NightOpenNow()) {
				double since = Now() - fightEndAt;
				if (since < JNum(N, "afterFightPause", 3.5)) return;
				if (since < 15.0 && (g_play || !g_queue.empty())) return;
				auto ui = RE::UI::GetSingleton();
				if ((ui && ui->GameIsPaused()) || pc->IsInCombat()) return;   // right after the menu / the fight
				Game::Notify(NightMsg("dawn", "Dawn breaks. The night forest fades away..."));
				if (auto f = Imod("fadeImod", 0x000F756D)) RE::ImageSpaceModifierInstanceForm::Trigger(f, 1.0f, nullptr);
				g_dawn = 1;
				g_dawnT = Now() + JNum(N, "fadeSeconds", 1.8);
				return;
			}
			double h = Game::GameHourOfDay();
			if (!g_dawnWarned && HourIn(json::array({ JNum(N, "warnHour", 4.5), JNum(N, "close", 5.0) }), h)) {
				g_dawnWarned = true;
				if (WorldOf(LumiRef()) == "night") Speak(N.value("warnLine", std::string("LU_wald_dawn_01")), kPrioTalk, "night");
				else Game::Notify(NightMsg("warn", "The sky is getting lighter. The night forest fades at dawn (5 AM)."));
				logger::info("story: night forest - dawn warning at {:.2f}", h);
			}
		}

		// ------------------------------------------------------------------------------------------- start quest DIS_MQ00
		// 23.12.2026 (user): "Did You See the Fairy?" - Lumi waits at the crossroads south of Falkreath, a good stretch away from the
		// inn, speaks to the player, leads him along the road and unlocks the inn door (locked until then, requires a key). Entering the
		// inn completes the journal quest and starts the tutorial (inn_arrive). Data: story.json mq00, journal: QUST DIS_MQ00 + script
		// DIS_Mq00 (stages / objectives / door lock). Internal stages: -1 not started, 5 waiting, 10 met, 20 leading, 25 at the door
		// (unlocking), 30 door open, 100 done. Old saves (tutorial started / MQ01 begun / skipped) count as done: door open, no journal.
		std::atomic_int g_mqStage{ -1 };   // menu thread: last known stage
		struct MqRt
		{
			int          wp{ 1 };
			double       next{ 0.0 }, calmSince{ -1.0 }, lineAt{ -100.0 }, msgAt{ -100.0 }, phaseAt{ 0.0 }, idleSince{ -1.0 };
			bool         doorSynced{ false }, busy{ false }, offRoad{ false }, goHome{ false }, noticedSaid{ false };
			int          phase{ 0 };   // stage 25: 0 lines queued, 1 unlocked
			RE::NiPoint3 lastPc{};
		} g_mq;

		const json& MqCfg() { return Sub("mq00"); }
		int  MqStage() { return QuestStage(MqCfg().value("quest", std::string("DIS_MQ00"))); }
		bool InTamriel(RE::TESObjectREFR* r)
		{
			auto ws = r ? r->GetWorldspace() : nullptr;
			return ws && ws->GetFormID() == 0x0000003C;
		}
		template <class... Args>
		void MqPapyrus(const char* fn, Args... args)
		{
			auto vm = RE::SkyrimVM::GetSingleton();
			if (!vm || !DisAV::VMImpl(vm)) return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> cb;
			auto a = RE::MakeFunctionArguments(std::move(args)...);
			DisAV::VMImpl(vm)->DispatchStaticCall("DIS_Mq00"sv, fn, a, cb);
		}
		void MqDoor(bool locked)
		{
			MqPapyrus("Door", locked);
			logger::info("story: start quest - inn door {}", locked ? "locked (requires a key)" : "unlocked");
		}
		RE::SpellItem* FairyPower();          // 28.12.2026 Fairy Path (defined after MqEnteredInn)
		void           FairyGrant(const char* why);
		// journal = false: old saves / skip - only the internal stage, the quest never shows up in the journal
		void MqSet(int s, bool journal = true)
		{
			if (MqStage() >= s) return;
			SetQuest(MqCfg().value("quest", std::string("DIS_MQ00")), s);
			if (journal && s != 25) MqPapyrus("Advance", s);
			g_mq.phaseAt = Now();
			g_mq.phase = 0;
			if (s >= 30 && s < 100) MqDoor(false);
			Area::SetCellWake(s < 100);
		}
		std::vector<RE::NiPoint3> MqPath()
		{
			std::vector<RE::NiPoint3> v;
			for (auto& p : JArr(MqCfg(), "path"))
				if (p.is_array() && p.size() >= 3) v.push_back({ p[0].get<float>(), p[1].get<float>(), p[2].get<float>() });
			return v;
		}
		float D2(const RE::NiPoint3& a, const RE::NiPoint3& b) { return std::hypot(a.x - b.x, a.y - b.y); }

		// Lumi's goal while the quest has her (frame by frame, from LumiFrame/GoalFor)
		bool MqGoal(RE::NiPoint3& out)
		{
			auto pc = PC();
			auto ref = LumiRef();
			int  s = MqStage();
			if (!pc || !ref || ref->GetWorldspace() != pc->GetWorldspace()) return false;
			const auto& C = MqCfg();
			auto p = pc->GetPosition();
			if (s < 10 || (s < 20 && g_mq.goHome)) {   // at the crossroads, above the big rock by the road
				auto m = Ref(C.value("waitRef", std::string()));
				if (!m) return false;
				out = m->GetPosition();
				out.z += static_cast<float>(JNum(C, "waitUp", 140.0));
				return true;
			}
			if (s < 20) {   // noticed: in front of the player, at a height that can be targeted
				float a = pc->GetAngleZ();
				out = { p.x + std::sin(a) * 150.0f + std::cos(a) * 40.0f, p.y + std::cos(a) * 150.0f - std::sin(a) * 40.0f, p.z + 100.0f };
				return true;
			}
			if (s < 100 && s >= 25) {   // at the inn door: between the door and its arrival point, above the lock
				auto d = Ref(C.value("doorRef", std::string()));
				auto path = MqPath();
				if (!d || path.empty()) return false;
				auto dp = d->GetPosition(), a = path.back();
				out = { dp.x + (a.x - dp.x) * 0.45f, dp.y + (a.y - dp.y) * 0.45f, dp.z + 125.0f };
				return true;
			}
			// leading along the road: towards the next path point, a little ahead of the player
			auto path = MqPath();
			if (path.empty()) return false;
			int   i = std::clamp(g_mq.wp, 0, static_cast<int>(path.size()) - 1);
			auto  w = path[i];
			float up = static_cast<float>(JNum(C, "leadUp", 150.0)), ahead = static_cast<float>(JNum(C, "leadAhead", 520.0));
			if (g_mq.offRoad) {   // the player left the road: she waits on the road at the point nearest to him
				out = { w.x, w.y, (std::max)(w.z, p.z) + up };
				return true;
			}
			float d = D2(p, w);
			if (d > ahead) {
				float k = ahead / d;
				out = { p.x + (w.x - p.x) * k, p.y + (w.y - p.y) * k, (std::max)(w.z, p.z) + up };
				g_lumi.leading = true;
			} else
				out = { w.x, w.y, (std::max)(w.z, p.z) + up };
			return true;
		}

		// Lumi belongs on the road while the quest runs: true = the quest decides her world (LumiWorldCheck does nothing else)
		bool MqLumiWorld()
		{
			int s = MqStage();
			if (!MqCfg().value("enabled", true) || s < 5 || s >= 100) return false;
			auto ref = LumiRef();
			auto pc = PC();
			if (!ref || !pc) return true;
			if (g_lumi.mode != "mq00") LumiTarget("mq00");
			RE::TESObjectREFR* to = nullptr;
			if (!InTamriel(ref)) to = Ref(MqCfg().value(s >= 25 ? "doorRef" : "waitRef", std::string()));
			// leading: the player fast-travelled / rode far away from her - she comes after him (only near the road)
			else if (s >= 10 && s < 25 && !g_mq.goHome && InTamriel(pc) && ref->GetPosition().GetDistance(pc->GetPosition()) > 4500.0f) {
				auto path = MqPath();
				bool onRoad = std::ranges::any_of(path, [&](auto& q) { return D2(q, pc->GetPosition()) < 2500.0f; });
				if (onRoad) to = pc;
			}
			if (!to || Now() - g_lumi.moveRequested < 3.0) return true;
			g_lumi.moveRequested = Now();
			logger::info("story: start quest - Lumi moves to {:08X} (stage {})", to->GetFormID(), s);
			ref->MoveTo(to);
			g_lumi.havePos = false;
			g_lumi.wanderHave = false;
			g_lumi.root = nullptr;
			return true;
		}

		void MqLegacyCheck()
		{
			int s = MqStage();
			if (s >= 100) return;
			auto& t = Tut();
			if (t.value("started", false) || t.value("skipped", false) || QuestStage("DIS_MQ01") >= 0) {
				SetQuest(MqCfg().value("quest", std::string("DIS_MQ00")), 100);
				if (s >= 5) MqPapyrus("Advance", 100);   // the journal quest was running already: it is completed, not left open
				MqDoor(false);
				Area::SetCellWake(false);
				logger::info("story: start quest - save already past the start (tutorial / MQ01), counted as done (stage was {})", s);
				if (g_lumi.mode == "mq00") LumiTarget("roam");
			}
		}

		// talk window at the crossroads (stage 5..19): true = handled (OpenLumiTalk does nothing else)
		bool MqTalk()
		{
			int s = MqStage();
			if (!MqCfg().value("enabled", true) || s < 5 || s >= 20) return false;
			auto& lu = Obj("lumi");
			if (s < 10) MqSet(10);
			g_mq.goHome = false;
			g_talk = {};
			g_talk.who = "mq00";
			g_talk.speaker = "Lumi";
			g_talk.role = "A tiny glowing fairy";
			if (!lu.value("roadMet", false)) {
				for (auto id : { "LU_story_00a", "LU_story_00b", "LU_story_00c", "LU_story_00d", "LU_start_03" }) Speak(id, kPrioQuest, "talk");
				lu["roadMet"] = true;
				lu["met"] = true;
				Persist();
			}
			auto sp = FairyPower();
			if (auto pc = PC(); sp && pc && !pc->HasSpell(sp)) {   // 28.12.2026: Lumi hands over the Fairy Path at the first talk
				Speak("LU_path_01", kPrioQuest, "talk");
				Speak("LU_path_02", kPrioQuest, "talk");
				FairyGrant("Lumi at the crossroads");
			}
			Speak("LU_start_04", kPrioQuest, "talk");
			g_talk.choices = json::array({ { { "id", "yes" }, { "label", "Show me the way, Lumi." } },
										   { { "id", "path" }, { "label", "Can't we just take the fairy path?" } },
										   { { "id", "later" }, { "label", "Not now." } } });
			PushTalk();
			logger::info("story: start quest - talk at the crossroads");
			return true;
		}
		void MqChoice(const std::string& id)
		{
			CloseTalk();
			if (id == "yes") {
				Speak("LU_start_06", kPrioQuest, "mq00");
				// leading starts at the path point nearest to the player (he may have walked on already)
				auto path = MqPath();
				auto pc = PC();
				int best = 1;
				if (pc && !path.empty()) {
					float bd = 1e30f;
					for (int i = 0; i < static_cast<int>(path.size()); ++i)
						if (float d = D2(path[i], pc->GetPosition()); d < bd) { bd = d; best = i; }
					best = (std::min)(best + 1, static_cast<int>(path.size()) - 1);
				}
				g_mq.wp = best;
				g_mq.lineAt = Now();
				MqSet(20);
			} else if (id == "path") {   // 28.12.2026: she waits inside; the jump itself sets the stage (FairyPathCast)
				FairyGrant("Lumi, fairy path choice");
				Speak("LU_path_03", kPrioQuest, "mq00");
				g_mq.goHome = true;
			} else {
				Speak("LU_start_05", kPrioQuest, "mq00");
				g_mq.goHome = true;   // back to her rock; talking to her again asks once more
			}
		}

		// fallbacks from our menu (exotic start mods, or the player wants to skip the walk)
		void MqForceStart()
		{
			if (MqStage() >= 5) return;
			MqSet(5);
			Game::Notify(MqCfg().value("startMsg", std::string()));
			logger::info("story: start quest started from the menu");
		}
		void MqSkipRoad()
		{
			int s = MqStage();
			if (s >= 30) return;
			if (s < 5) MqSet(5);
			Obj("lumi")["roadMet"] = true;
			Obj("lumi")["met"] = true;
			MqSet(30);
			Game::Notify("Lumi waits at the door of Willa's inn, by the road south of Falkreath. The door is open.");
			logger::info("story: start quest - road skipped from the menu");
		}

		void MqTick()
		{
			const auto& C = MqCfg();
			if (!C.value("enabled", true) || Now() < g_mq.next) return;
			g_mq.next = Now() + 0.25;
			auto pc = PC();
			if (!pc) return;
			MqLegacyCheck();
			int s = MqStage();
			g_mqStage = s;
			// 28.12.2026: everybody gets the Fairy Path (normally Lumi at the first talk; skipped road / tutorial, old saves: here)
			if (s >= 30 || (s >= 10 && Obj("lumi").value("roadMet", false))) FairyGrant(s >= 100 ? "start done / skipped / old save" : "start quest");
			if (!g_mq.doorSynced) {   // once per load: the lock follows the stage (old saves, a door a player picked open by console)
				g_mq.doorSynced = true;
				MqDoor(s < 30);
				Area::SetCellWake(s < 100);
			}
			g_mq.busy = false;
			if (s >= 100) return;
			auto ui = RE::UI::GetSingleton();
			const bool paused = ui && ui->GameIsPaused();
			auto door = Ref(C.value("doorRef", std::string()));
			const bool atDoor = door && pc->GetWorldspace() == door->GetWorldspace() && door->GetPosition().GetDistance(pc->GetPosition()) < 330.0f;
			// standing at the still locked door
			if (atDoor && s < 20 && Now() - g_mq.msgAt > 45.0) {
				g_mq.msgAt = Now();
				if (s < 5) {   // found the inn before the quest started: it starts right here
					MqSet(5);
					Game::Notify(C.value("startMsg", std::string()));
				} else if (s >= 10) {   // she knows him already: she followed him, appears and opens
					MqSet(20);
				} else
					Game::Notify(C.value("lockedMsg", std::string()));
				s = MqStage();
			}
			if (s < 5) {
				// start condition (any start mod): outside in Tamriel, controls free, no character creation, MQ101 not running, then calm
				bool ok = InTamriel(pc) && !pc->IsInCombat() && !pc->IsDead();
				if (ok) {
					auto cm = RE::ControlMap::GetSingleton();
					if (cm && !cm->IsMovementControlsEnabled()) ok = false;
					if (ui && (ui->IsMenuOpen(RE::RaceSexMenu::MENU_NAME) || ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME))) ok = false;
					auto mq101 = RE::TESForm::LookupByID<RE::TESQuest>(0x0003372B), mq102 = RE::TESForm::LookupByID<RE::TESQuest>(0x0004E50D);
					if (mq101 && mq101->IsRunning() && !(mq102 && mq102->IsRunning())) ok = false;
				}
				if (!ok) {
					if (!paused) g_mq.calmSince = -1.0;
					return;
				}
				if (g_mq.calmSince < 0.0) g_mq.calmSince = Now();
				g_mq.busy = true;   // the ticker keeps running until the quest started (~30 s)
				if (paused || Now() - g_mq.calmSince < JNum(C, "calmSec", 30.0)) return;
				MqSet(5);
				Game::Notify(C.value("startMsg", std::string()));
				logger::info("story: start quest started (outside in Tamriel, calm {:.0f} s)", Now() - g_mq.calmSince);
				return;
			}
			auto ref = LumiRef();
			MqLumiWorld();
			if (!ref || !InTamriel(pc) || !InTamriel(ref)) return;
			auto p = pc->GetPosition();
			float dLumi = ref->GetPosition().GetDistance(p);
			g_mq.busy = dLumi < JNum(C, "areaRadius", 16000.0) || (door && door->GetPosition().GetDistance(p) < JNum(C, "areaRadius", 16000.0));
			if (paused) return;
			if (s < 10) {   // she notices him
				if (dLumi < JNum(C, "noticeRadius", 1300.0)) {
					Speak("LU_start_01", kPrioQuest, "mq00");
					Speak("LU_start_02", kPrioQuest, "mq00");
					MqSet(10);
					Game::Notify(C.value("talkHint", std::string()));
				}
				return;
			}
			if (s < 20) {
				if (auto m = Ref(C.value("waitRef", std::string())); !g_mq.goHome && m && D2(m->GetPosition(), p) > 2500.0f) g_mq.goHome = true;   // walked on without her
				if (g_mq.goHome && dLumi < 600.0f && Now() - g_mq.lineAt > 20.0) g_mq.goHome = false;   // came back to her: she flies over again
				return;
			}
			auto path = MqPath();
			if (s < 25) {   // leading
				if (path.empty()) return;
				int last = static_cast<int>(path.size()) - 1;
				// next point: reached ones are passed; a player who ran ahead pulls her index along
				int nearest = 0;
				float bd = 1e30f;
				for (int i = 0; i <= last; ++i)
					if (float d = D2(path[i], p); d < bd) { bd = d; nearest = i; }
				while (g_mq.wp < last && D2(path[g_mq.wp], p) < JNum(C, "leadReach", 420.0)) ++g_mq.wp;
				if (nearest >= g_mq.wp && nearest < last) g_mq.wp = nearest + 1;
				bool off = bd > 1500.0f;
				if (off != g_mq.offRoad) {
					g_mq.offRoad = off;
					if (Now() - g_mq.lineAt > 8.0) {
						Speak(off ? "LU_guide_04" : "LU_start_11", kPrioComment + 1, "mq00");
						g_mq.lineAt = Now();
					}
				}
				// the player hangs back (far behind her, or stands still for a while)
				bool moved = (p - g_mq.lastPc).Length() > 40.0f;
				g_mq.lastPc = p;
				if (moved) g_mq.idleSince = -1.0;
				else if (g_mq.idleSince < 0.0) g_mq.idleSince = Now();
				double slow = JNum(C, "slowLineSec", 40.0);
				if (!off && Now() - g_mq.lineAt > slow) {
					if (dLumi > JNum(C, "leadWaitDist", 1100.0)) {
						Speak("LU_start_10", kPrioComment + 1, "mq00");
						g_mq.lineAt = Now();
					} else if (g_mq.idleSince > 0.0 && Now() - g_mq.idleSince > 30.0) {
						Speak("LU_guide_05", kPrioComment + 1, "mq00");
						g_mq.lineAt = Now();
						g_mq.idleSince = Now();
					} else if (g_mq.wp >= last - 2 && Now() - g_mq.lineAt > slow * 1.5) {
						Speak("LU_guide_03", kPrioComment + 1, "mq00");
						g_mq.lineAt = Now() + 600.0;   // once
					}
				}
				if (door && door->GetPosition().GetDistance(p) < JNum(C, "doorRadius", 650.0)) {
					MqSet(25);
					Speak("LU_start_07", kPrioQuest, "mq00door");
					Speak("LU_start_07b", kPrioQuest, "mq00door");
					Speak("LU_start_12", kPrioQuest, "mq00door");
					logger::info("story: start quest - arrived at the inn");
				}
				return;
			}
			if (s < 30) {   // at the door: she unlocks it after her lines
				if (Now() - g_mq.phaseAt > 1.5 && (!CtxBusy("mq00door") || Now() - g_mq.phaseAt > 40.0)) {
					MqSet(30);
					Game::Notify(C.value("unlockMsg", std::string()));
					Speak("LU_start_09", kPrioQuest, "mq00");
				}
				return;
			}
		}

		// the player entered the inn (game thread, from SlowTick's world change)
		void MqEnteredInn()
		{
			int s = MqStage();
			if (s < 30 || s >= 100) return;
			MqSet(100);
			auto& t = Tut();
			LumiTarget("follow");
			if (t.value("enabled", true) && !t.value("started", false)) StartTutorial(false);
			logger::info("story: start quest done - player entered the inn, tutorial {}", t.value("started", false) ? "started" : "off");
		}

		// ------------------------------------------------------------------------------------------- lesser power "Fairy Path"
		// 28.12.2026 (user, after a Nexus comment: another mod's cliff covers the roadside inn - no spot in Skyrim is conflict-free):
		// EE_DIS_FairyPathPower takes the player to a fixed point inside the inn (EE_FairyPathArrive). Used at home (inn, grove
		// passage, garden, forest) it takes him back to where he last used it outside (EE_FairyPathReturn, moved to him at that moment).
		// Everybody gets it: Lumi hands it over at the first meeting; skipped road / tutorial and old saves get it from MqTick.
		// During the start quest the jump counts as "Lumi opened the door" -> entering the inn completes the quest as usual.
		RE::SpellItem* FairyPower()
		{
			auto f = EspIndex::Lookup("EE_DIS_FairyPathPower");
			return f ? f->As<RE::SpellItem>() : nullptr;
		}
		void FairyGrant(const char* why)
		{
			auto pc = PC();
			auto sp = FairyPower();
			if (!pc || !sp || pc->HasSpell(sp)) return;
			pc->AddSpell(sp);
			Game::Notify("You learned the power Fairy Path: it takes you to Willa's inn, and from there back to where you were.");
			logger::info("story: power Fairy Path granted ({})", why);
		}
		bool FairyAtHome(RE::PlayerCharacter* pc, std::string& cellId)
		{
			auto w = WorldOf(pc);
			if (w == "restaurant" || w == "garden" || w == "forest") return true;
			auto cell = pc->GetParentCell();
			cellId = cell && cell->GetFormEditorID() ? Lower(cell->GetFormEditorID()) : std::string();
			return cell && cell->IsInteriorCell() && cellId.starts_with("ee_") && !cellId.starts_with("ee_dng");
		}
		void FairyPathCast()
		{
			auto pc = PC();
			if (!pc) return;
			if (pc->IsInCombat()) {
				Game::Notify("The fairy path will not open while you are fighting.");
				logger::info("story: Fairy Path - refused (combat)");
				return;
			}
			std::string cellId;
			const bool home = FairyAtHome(pc, cellId);
			const auto w = WorldOf(pc);
			if (w == "night") {
				Game::Notify("The night forest holds you until dawn.");
				logger::info("story: Fairy Path - refused (night forest)");
				return;
			}
			if (cellId.starts_with("ee_dng")) {
				Game::Notify("Not from here - a food dungeon has its own way out.");
				logger::info("story: Fairy Path - refused (food dungeon)");
				return;
			}
			auto ret = Ref("EE_FairyPathReturn");
			auto arrive = Ref("EE_FairyPathArrive");
			auto& fp = Obj("fairyPath");
			if (home) {
				if (!ret || !fp.value("haveReturn", false)) {
					Game::Notify("The fairy path has nowhere to take you back to yet. Use it outside first.");
					logger::info("story: Fairy Path - at home, no way back stored yet");
					return;
				}
				logger::info("story: Fairy Path - back to {:.0f},{:.0f},{:.0f}", ret->GetPositionX(), ret->GetPositionY(), ret->GetPositionZ());
				pc->MoveTo(ret);
				return;
			}
			if (!arrive || !ret) {
				logger::error("story: Fairy Path - marker missing (arrive {}, return {})", arrive != nullptr, ret != nullptr);
				return;
			}
			ret->MoveTo(pc);   // where he stands now: the way back
			fp["haveReturn"] = true;
			Persist();
			// start quest: as if Lumi had led him and opened the door - also before it started (test 28.12.: a jump from an interior
			// before the 30 s start delay left the quest at -1, so Lumi would have waited at the crossroads with the player inside)
			if (int s = MqStage(); s < 30 && MqCfg().value("enabled", true)) {
				Obj("lumi")["roadMet"] = true;
				Obj("lumi")["met"] = true;
				MqSet(30, false);
				logger::info("story: Fairy Path during the start quest (stage {}) - door open, quest completes inside", s);
			}
			logger::info("story: Fairy Path - to the inn (from {} {:.0f},{:.0f})", w, pc->GetPositionX(), pc->GetPositionY());
			pc->MoveTo(arrive);
		}
		// test 28.12.: a power cast by script (Spell.Cast) sends no TESSpellCastEvent -> react to the effect landing on the player
		// (TESMagicEffectApplyEvent: key press and script cast alike); 1 s debounce against a double event
		class FairySink : public RE::BSTEventSink<RE::TESMagicEffectApplyEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESMagicEffectApplyEvent* e, RE::BSTEventSource<RE::TESMagicEffectApplyEvent>*) override
			{
				if (!e || !e->target || !e->target->IsPlayerRef()) return RE::BSEventNotifyControl::kContinue;
				static RE::FormID mgef = 0;
				if (!mgef)   // EspIndex has no MGEF type (test 28.12.): take the effect from the power itself
					if (auto sp = FairyPower(); sp && !sp->effects.empty() && sp->effects[0] && sp->effects[0]->baseEffect)
						mgef = sp->effects[0]->baseEffect->GetFormID();
				if (!mgef || e->magicEffect != mgef) return RE::BSEventNotifyControl::kContinue;
				static double last = -100.0;
				if (Now() - last < 1.0) return RE::BSEventNotifyControl::kContinue;
				last = Now();
				SafeTask("fairy path", [] { FairyPathCast(); });
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_fairySink;

		void SlowTick()  // 4 Hz
		{
			auto pc = PC();
			if (!pc) return;
			if (Obj("lumi").contains("skipGifts") && LumiWithPlayer(450.0f)) GiveSkipGifts("near");
			auto w = WorldOf(pc);
			if (w != g_lastWorld) {
				bool again = !g_lastWorld.empty();
				g_lastWorld = w;
				if (w == "restaurant") MqEnteredInn();   // 23.12.2026 start quest: through the door Lumi opened
				if (w == "garden") Emit("EV_ENTER_GARDEN", { { "again", again } });
				else if (w == "forest") Emit("EV_ENTER_FOREST");
				else if (w == "night") Emit("EV_ENTER_NIGHTFOREST");
				g_tv.seenSent = false;
			}
			// ripe plots (garden growth is simulated lazily; checked when the plots were updated)
			if (w == "garden") {
				auto& st = State::Get();
				std::vector<std::string> fresh;
				{
					std::scoped_lock l(st.lock);
					for (auto& [k, p] : st.plots) {
						bool ripe = Garden::PlotRipe(p);
						if (ripe && !g_ripeSent.contains(k)) fresh.push_back(k);
						if (!ripe) g_ripeSent.erase(k);
					}
				}
				for (auto& k : fresh) {
					g_ripeSent.insert(k);
					Emit("EV_PLOT_RIPE", { { "plot", k } });
				}
			}
			// starter tools when the tutorial is off (otherwise Lumi hands them over in step "tools")
			bool given;
			{
				auto& st = State::Get();
				std::scoped_lock l(st.lock);
				given = st.flags.value("starterTools", false);
			}
			static double triedAt = -100.0;
			if (!given && w == "garden" && (!Tut().value("enabled", true) || StepDone("tools")) && Now() - triedAt > 60.0) {
				triedAt = Now();
				Nodes::GiveStarterTools(false);
			}
			if (Tut().value("finishedChain", false) && !Obj("lumi").value("tutBonus", false)) {
				Obj("lumi")["tutBonus"] = true;
				AddFriend(FriendCfg().value("tutorialEnd", 50), "tutorial finished");
			}
			{ Perf::Scope p("story.lumiWorld"); LumiWorldCheck(); }
			{ Perf::Scope p("story.lumiCompanion"); LumiCompanionTick(); }
			LumiHintTick();           // runde 4
			Garden::PeriodicSync();   // runde 4: plant stages / weeds / wet soil follow game time while the player is in the garden
			{   // block 7: Green Thumb / Weather Wise lines in the garden HUD (every 10 s in the garden; identical models are not resent)
				static double hudAt = 0.0;
				if (WorldOf(PC()) == "garden" && Now() - hudAt > 10.0 && (Skills::Rank("green_thumb") > 0 || Skills::Rank("weather_wise") > 0)) {
					hudAt = Now();
					GardenUI::UpdateHud();
				}
			}
			{   // block 7: Silent Step - sneak +20 while the player is in Willa's forests (taken back outside)
				// the applied amount is stored with the save (co-save) - the actor value modifier is saved with the game, too
				auto& stS = State::Get();
				std::scoped_lock lS(stS.lock);
				float applied = static_cast<float>(stS.flags.value("silentStepSneak", 0.0));
				auto  pcx = PC();
				float want = pcx && (WorldOf(pcx) == "forest" || WorldOf(pcx) == "night") && Skills::Rank("silent_step") > 0 ? static_cast<float>(Skills::Val("silent_step", "sneak", 20.0)) : 0.0f;
				if (pcx && want != applied) {
					DisAV::Mod(pcx->AsActorValueOwner(), RE::ActorValue::kSneak, want - applied);
					stS.flags["silentStepSneak"] = want;
					stS.Touch();
				}
			}
			{ Perf::Scope p("story.nightRules"); NightRulesTick(); }
			{ Perf::Scope p("story.thornvale"); TvTick(); }
			{ Perf::Scope p("story.tutorial"); TutorialTick(); }
			{
				// 11.12. round 3 (user): the tutorial card only in our worlds (garden, forests, restaurant / our interiors "EE...")
				bool ours = w == "garden" || w == "forest" || w == "night" || w == "restaurant";
				if (!ours && w == "interior")
					if (auto pc = PC(); pc && pc->GetParentCell()) {
						const char* e = pc->GetParentCell()->GetFormEditorID();
						ours = e && (e[0] == 'E' || e[0] == 'e') && (e[1] == 'E' || e[1] == 'e');
					}
				StoryUI::SetCardAway(!ours && !w.empty());
			}
			{
				// 10.12.2026: gate for the corrupted animals (forestprog.cpp: no spirits while the tutorial runs / in d1 until it is done)
				auto& t = Tut();
				bool unfinished = t.value("enabled", true) && !t.value("finishedChain", false);
				g_tutGate.store((TutorialRunning() ? 1 : 0) | (unfinished ? 2 : 0));
				static double progAt = -100.0;
				int done = 0, total = 0;
				if (Now() - progAt > 2.0 || g_tutProg.load() < 0)
				for (auto& s : g_d.steps)
					if (!s.value("stub", false) && !s.value("deferred", false)) {
						++total;
						if (StepDone(s.value("id", std::string()))) ++done;
					}
				if (total > 0 || t.value("finishedChain", false)) {
					progAt = Now();
					g_tutProg.store(t.value("finishedChain", false) ? (t.value("skipped", false) ? 20000 : 10000) : done * 100 + (std::min)(total, 99));
				}
			}
			{ Perf::Scope p("story.ambient"); AmbientTick(); }
			// 11.12. perf: the status text (only read by DIS_Story.Status / tests) every 2 s instead of 4 Hz
			static double statusAt = -100.0;
			if (Now() - statusAt < 2.0) return;
			statusAt = Now();
			std::scoped_lock l(g_statusLock);
			auto& t = Tut();
			g_status = std::format("friendship {} (L{}) companion {}/{} pulse {:08X} | ", FriendPoints(), FriendLevel(), CompanionWanted(), CompanionOn(), g_lumi.pulseStone) +
			           std::format("tutorial {} started {} cursor '{}' running '{}' done {} | MQ01 {} MQ02 {} | Thornvale garden {} | Lumi {} @ {} | speaking {}",
				t.value("enabled", true) ? "on" : "off", t.value("started", false), t.value("cursor", std::string()), g_t.running,
				t.value("done", json::object()).size(), QuestStage("DIS_MQ01"), QuestStage("DIS_MQ02"), TvInGarden(), g_lumi.mode, WorldOf(LumiRef()),
				g_play ? g_play->id : std::string("-"));
		}

		std::atomic_bool g_loaded{ false }, g_tickPending{ false };

		// 20 Hz on the game thread through SKSE tasks: runs also while the game is paused (talk window, menus)
		void Tick()
		{
			if (!g_d.ok || !g_loaded) return;
			std::deque<std::pair<std::string, json>> evs;
			{
				std::scoped_lock l(g_evLock);
				evs.swap(g_events);
			}
			Perf::Scope all("story.tick");
			{
				Perf::Scope p("story.events");
				for (auto& [e, d] : evs) HandleEvent(e, d);
			}
			{ Perf::Scope p("story.speech"); SpeechTick(); TalkHeldTick(); }
			{
				static double last = 0.0;
				double n = Now();
				float dt = static_cast<float>(std::clamp(n - last, 0.0, 0.1));
				last = n;
				TvFaceTick(dt);   // ESP round 4
				CardTick();       // block 5: queued lesson cards
				Stores::Tick();   // 12.12.: fill level / upgrade look of the wood and stone storage
				KeenEye::Tick();  // block 5: Keen Eye glints (throttled inside)
			}
			{ Perf::Scope p("story.mq00"); MqTick(); }   // 23.12.2026 start quest on the road (throttled to 4 Hz inside)
			if (Now() >= g_slowTick) {
				g_slowTick = Now() + 0.25;
				Perf::Scope p("story.slow");
				SlowTick();
			}
			// 18.12.2026: busy = something to say or show -> the ticker keeps its fast pace even away from the Delicious area
			// 23.12.2026: the ticker thread may have gone back to sleep before this tick ran (it loops faster than a frame) - when the
			// story just became busy, wake it again, or a held talk window waited until the player came home (~30 s in a foreign cell)
			const bool busy = g_play.has_value() || !g_queue.empty() || g_talkOpen || g_talkHeld || g_mq.busy;   // 23.12.: start quest on the road
			if (busy && !g_storyBusy.exchange(busy)) Area::Wake();
			else g_storyBusy = busy;
		}

		void StartTicker()
		{
			static std::atomic_bool started{ false };
			if (started.exchange(true)) return;
			std::thread([] {
				for (;;) {
					// 18.12.2026 (user: no polling): 20 Hz only in the Delicious area or while Lumi speaks / a window is open;
					// elsewhere it sleeps until an Emit, a queued line or the arrival in the Delicious area wakes it (no timeout)
					if (Area::Ours() || g_storyBusy.load()) std::this_thread::sleep_for(std::chrono::milliseconds(50));
					else Area::WaitOursOrWake();
					if (!g_loaded || g_tickPending.exchange(true)) continue;
					SKSE::GetTaskInterface()->AddTask([] {
						g_tickPending = false;
						try {
							Tick();
						} catch (const std::exception& e) {
							static int n = 0;
							if (n++ < 20) logger::error("story tick failed: {}", e.what());
						}
					});
				}
			}).detach();
		}

		// every rendered frame (not while paused): Lumi's flight, wings, pulse
		// 12.12. ROOT CAUSE of "nothing visible at the fishing spots": SetPosition while the reference is just being loaded changes only
		// its data (-4); the 3D stayed at the old height (-39 = inside the stream bed). Move the model too, and check once per second
		// near the player (an engine reload of the 3D may happen later).
		void FishModelTick()
		{
			static double next = 0.0;
			if (Now() < next) return;
			next = Now() + 1.0;
			auto pc = PC();
			if (!pc) return;
			for (auto& h : g_fishSpots)
				if (auto r = h.get(); r && !r->IsDisabled() && r->GetPosition().GetDistance(pc->GetPosition()) < 9000.0f) FishModelSync(r.get(), false);
		}

		// 12.12. (user idea): Thornvale moves his mouth while he speaks. Only the jaw bone, written AFTER the engine applied his animation
		// (Character::Update); his AI, walk, head and idles stay untouched. Axis and width come from his own grazing animation.
		std::atomic<std::uint32_t> g_jawId{ 0 };
		std::atomic_bool           g_jawTalk{ false };
		std::atomic<float>         g_jawDeg{ 0.0f }, g_jawAx{ -1.0f }, g_jawAy{ 0.0f }, g_jawAz{ 0.0f };
		std::atomic<float>         g_jawDt{ 0.0f };   // Character::Update gets 0 as time step for him: take the frame's
		void TvJawConfig(float dt)   // game thread, every frame
		{
			g_jawDt = dt;
			try { DIS::EatAnim::Config(dt); } catch (const std::exception& e) { static int n = 0; if (n++ < 5) logger::error("eat config failed: {}", e.what()); }   // never takes the rest of the frame down
			static double next = 0.0;
			static bool   on = false;
			if (Now() > next) {
				next = Now() + 2.0;
				auto j = Sub("thornvale").value("jaw", json::object());
				on = j.value("enabled", false);
				g_jawDeg = static_cast<float>(JNum(j, "degrees", 12.0));
				auto ax = j.value("axis", json::array({ -1.0, 0.0, 0.0 }));
				if (ax.size() == 3) { g_jawAx = ax[0].get<float>(); g_jawAy = ax[1].get<float>(); g_jawAz = ax[2].get<float>(); }
				g_jawId = on ? g_tv.id : 0;
			}
			g_jawTalk = on && IsSpeaking("Thornvale");
		}
		void JawFrame(RE::Actor* a, float dt)
		{
			static const void*   lastJaw = nullptr;   // compared only, never followed: his model is rebuilt on every load
			static RE::NiMatrix3 base, wrote;
			static bool          haveWrote = false;
			static float         open = 0.0f, t = 0.0f;
			if (!g_jawTalk && open <= 0.0f) return;   // silent: nothing to look up, nothing to write
			auto root = a->Get3D();
			auto jaw = root ? root->GetObjectByName("ElkJaw") : nullptr;
			if (!jaw) { open = 0.0f; haveWrote = false; return; }
			if (jaw != lastJaw) { lastJaw = jaw; haveWrote = false; }
			auto same = [](const RE::NiMatrix3& x, const RE::NiMatrix3& y) {
				for (int i = 0; i < 3; ++i) for (int k = 0; k < 3; ++k) if (std::abs(x.entry[i][k] - y.entry[i][k]) > 1e-6f) return false;
				return true;
			};
			// an animation without jaw track leaves our last value in place: start from the untouched pose again, never add up
			if (!haveWrote || !same(jaw->local.rotate, wrote)) base = jaw->local.rotate;
			haveWrote = false;
			t += dt;
			float want = 0.0f;
			if (g_jawTalk) {   // uneven syllables with short rests
				float syl = 0.62f * std::sin(t * 17.0f) + 0.38f * std::sin(t * 25.7f + 1.3f), rest = std::sin(t * 2.3f) + 0.7f * std::sin(t * 3.9f + 0.6f);
				want = rest < -0.75f ? 0.05f : std::clamp(0.42f + 0.55f * syl, 0.0f, 1.0f);
			}
			open += (want - open) * (1.0f - std::exp(-18.0f * dt));
			if (open < 0.01f && !g_jawTalk) {
				open = 0.0f;
				if (!same(jaw->local.rotate, base)) jaw->local.rotate = base;
				return;
			}
			float x = g_jawAx, y = g_jawAy, z = g_jawAz, l = std::sqrt(x * x + y * y + z * z);
			if (l < 0.01f) return;
			x /= l; y /= l; z /= l;
			float an = open * g_jawDeg * 0.0174533f, c = std::cos(an), sn = std::sin(an), k = 1.0f - c;
			RE::NiMatrix3 r;
			r.entry[0][0] = c + x * x * k;      r.entry[0][1] = x * y * k - z * sn; r.entry[0][2] = x * z * k + y * sn;
			r.entry[1][0] = y * x * k + z * sn; r.entry[1][1] = c + y * y * k;      r.entry[1][2] = y * z * k - x * sn;
			r.entry[2][0] = z * x * k - y * sn; r.entry[2][1] = z * y * k + x * sn; r.entry[2][2] = c + z * z * k;
			wrote = base * r;
			jaw->local.rotate = wrote;
			haveWrote = true;
			RE::NiUpdateData ud;
			jaw->UpdateDownwardPass(ud, 0);
		}
		// 16.12.2026 (test: with the free camera ON the player's Update is not called - trays vanished, cutlery never attached):
		// the frame work runs from the player's Update; while that is silent for > 0.1 s, the first NPC update on the SAME
		// (main) thread drives it instead, at most once per ~16 ms. On other threads nothing happens.
		std::thread::id                       g_mainTid{};
		std::chrono::steady_clock::time_point g_lastPlayerFrame{}, g_lastFallback{};
		void Frame(float dt);
		void FallbackFrame(bool a_mainThread = false)
		{
			if (!a_mainThread && (g_mainTid == std::thread::id{} || std::this_thread::get_id() != g_mainTid)) return;
			auto now = std::chrono::steady_clock::now();
			if (now - g_lastPlayerFrame < std::chrono::milliseconds(100) || now - g_lastFallback < std::chrono::milliseconds(16)) return;
			float dt = g_lastFallback.time_since_epoch().count() ? std::chrono::duration<float>(now - g_lastFallback).count() : 0.016f;
			if (dt > 0.1f) {
				static int n = 0;
				if (n++ < 5) logger::info("story: player update silent (free camera?) - frame work driven by NPC updates");
				dt = 0.016f;
			}
			g_lastFallback = now;
			try { Frame(dt); } catch (const std::exception& e) { static int k = 0; if (k++ < 5) logger::error("story fallback frame failed: {}", e.what()); }
		}
		// 16.12. (Test d: NPC updates are not on the main thread - the fallback above never ran): the free camera's own Update
		// runs on the main thread every frame while it is active - it drives the frame work then
		struct FreeCamUpdate
		{
			static void Thunk(RE::TESCameraState* a_this, RE::BSTSmartPointer<RE::TESCameraState>& a_next)
			{
				func(a_this, a_next);
				FallbackFrame(true);
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};
		struct CharacterUpdate
		{
			static void Thunk(RE::Character* a, float dt)
			{
				func(a, dt);
				if (auto id = g_jawId.load(std::memory_order_relaxed); id && a && a->GetFormID() == id) {
					JawFrame(a, g_jawDt.load());
				}
				DIS::EatAnim::Frame(a, dt);   // 16.12.2026: guests eating (arm IK after the animation update)
				FallbackFrame();
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};
		void Frame(float dt)
		{
			if (!g_d.ok || !g_loaded) return;
			Perf::Scope all("frame.total");
			TvJawConfig(dt);
			FishModelTick();
			{ Perf::Scope p("story.lumiFrame"); LumiFrame(dt); LumiPickTick();
			LumiNearTick();
			AnimalNearTick(g_lumiNear);
			CatchNearTick(g_lumiNear); }
			ForestProg::Frame(dt);  // corrupted fairies (wings, upright art), freed fairy lights
			Carry::Frame();         // 15.12.2026: carried plates / cups stay level
			SwingDoor::Frame(dt);   // 13.12.: kitchen swing door leaves
			StoryUI::NodeBarsFrame();   // 11.12. hpbar: world-anchored node health bars (~30 Hz, only while a bar lives)
		}

		struct PlayerUpdate
		{
			static void Thunk(RE::PlayerCharacter* a, float dt)
			{
				func(a, dt);
				g_mainTid = std::this_thread::get_id();
				g_lastPlayerFrame = std::chrono::steady_clock::now();
				try {
					Frame(dt);
				} catch (const std::exception& e) {
					static int n = 0;
					if (n++ < 20) logger::error("story frame failed: {}", e.what());
				}
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};

		// ------------------------------------------------------------------------------------------- game event sinks
		class Sinks : public RE::BSTEventSink<RE::TESActivateEvent>, public RE::BSTEventSink<RE::TESHitEvent>, public RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESActivateEvent* e, RE::BSTEventSource<RE::TESActivateEvent>*) override
			{
				if (!e || !e->objectActivated || e->actionRef.get() != RE::PlayerCharacter::GetSingleton()) return RE::BSEventNotifyControl::kContinue;
				auto id = e->objectActivated->GetFormID();
				SafeTask("story activate", [id] {
					auto lantern = Ref(Sub("lumi").value("lantern", std::string()));
					if (std::ranges::any_of(g_fishSpots, [id](auto& h) { auto r = h.get(); return r && r->GetFormID() == id; })) Emit("EV_FISH_TRY");
					if ((lantern && lantern->GetFormID() == id) || (g_lumiPick && id == g_lumiPick)) OpenLumiTalk();   // ESP round 4: Lumi herself
					else if (id == g_tv.id) {
						Emit("EV_TALK_STAG");
						OpenThornvaleTalk();
					}
				});
				return RE::BSEventNotifyControl::kContinue;
			}
			RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent* e, RE::BSTEventSource<RE::TESHitEvent>*) override
			{
				if (!e || !e->target || !g_tv.id || e->target->GetFormID() != g_tv.id) return RE::BSEventNotifyControl::kContinue;
				bool byPlayer = e->cause && e->cause.get() == RE::PlayerCharacter::GetSingleton();
				auto src = e->source;
				SafeTask("story stag hit", [byPlayer, src] {
					auto a = TvActor();
					if (!a) return;
					DisAV::Restore(a->AsActorValueOwner(), RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, 100000.0f);
					a->StopCombat();
					if (!byPlayer) return;
					double t = Now();
					g_tv.hits.push_back(t);
					while (!g_tv.hits.empty() && t - g_tv.hits.front() > 60.0) g_tv.hits.pop_front();
					++g_tv.hitsTotal;
					auto spell = RE::TESForm::LookupByID<RE::SpellItem>(src);
					Emit("EV_HIT_STAG", { { "count", static_cast<int>(g_tv.hits.size()) }, { "spell", spell != nullptr } });
					if (t - g_tv.lastDamageLine < JNum(Sub("thornvale"), "damageCooldownSec", 3.0)) return;
					g_tv.lastDamageLine = t;
					int n = static_cast<int>(g_tv.hits.size());
					std::string line = n == 1 ? "TV_dmg_01" : n == 3 ? "TV_dmg_04" : n == 5 ? "TV_dmg_05" : n >= 8 ? "TV_dmg_07" : spell ? "TV_dmg_06" : (Rng::Chance(0.5) ? "TV_dmg_02" : "TV_dmg_03");
					Speak(line, kPrioDamage, "damage");
				});
				return RE::BSEventNotifyControl::kContinue;
			}
			RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* e, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				// 10.12.: no waiting / sleeping inside the night forest
				if (e && e->opening && e->menuName == RE::SleepWaitMenu::MENU_NAME && NightCfg().value("blockWait", true) &&
					Config::IsNightForest(RE::PlayerCharacter::GetSingleton())) {
					if (auto q = RE::UIMessageQueue::GetSingleton()) q->AddMessage(RE::SleepWaitMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kHide, nullptr);
					SafeTask("night wait", [] { Game::Notify(NightMsg("noWait", "You cannot rest in the night forest.")); });
					logger::info("story: night forest - Sleep/Wait menu closed");
					return RE::BSEventNotifyControl::kContinue;
				}
				// Thornvale has "Allow PC dialogue" for the activation prompt only: his window is the Prisma talk window
				if (!e || !e->opening || e->menuName != RE::DialogueMenu::MENU_NAME) return RE::BSEventNotifyControl::kContinue;
				auto mtm = RE::MenuTopicManager::GetSingleton();
				auto who = mtm ? mtm->speaker.get() : RE::NiPointer<RE::TESObjectREFR>{};
				if (who && g_tv.id && who->GetFormID() == g_tv.id)
					if (auto q = RE::UIMessageQueue::GetSingleton()) q->AddMessage(RE::DialogueMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kHide, nullptr);
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_sinks;
		bool g_hooked = false, g_sinksOn = false;

		// ------------------------------------------------------------------------------------------- papyrus
		void P_StartTutorial(RE::StaticFunctionTag*) { SafeTask("story", [] { StartTutorial(false); }); }
		void P_SkipTutorial(RE::StaticFunctionTag*) { SafeTask("story skip", [] { SkipTutorial("papyrus"); }); }
		void P_RestartTutorial(RE::StaticFunctionTag*) { SafeTask("story", [] { StartTutorial(true); }); }
		void P_SetTutorialEnabled(RE::StaticFunctionTag*, bool on) { SafeTask("story", [on] { SetTutorialEnabled(on); }); }
		bool P_IsTutorialEnabled(RE::StaticFunctionTag*)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return st.flags.value("story", json::object()).value("tut", json::object()).value("enabled", true);
		}
		RE::BSFixedString P_Status(RE::StaticFunctionTag*)
		{
			std::scoped_lock l(g_statusLock);
			return g_status.c_str();
		}
		void P_Say(RE::StaticFunctionTag*, RE::BSFixedString id)
		{
			std::string s = id.c_str();
			SafeTask("story", [s] {
				// Papyrus folds the case of strings: find the line case-insensitively
				for (auto& [k, v] : g_d.lines)
					if (Lower(k) == Lower(s)) {
						Speak(k, kPrioTalk, "papyrus");
						return;
					}
				logger::warn("story: Say({}) - unknown line", s);
			});
		}
		void P_Event(RE::StaticFunctionTag*, RE::BSFixedString ev, RE::BSFixedString detail)
		{
			std::string e = ev.c_str(), d = detail.c_str();
			json j = json::object();
			try {
				if (!d.empty()) j = json::parse(d);
			} catch (...) {}
			std::ranges::transform(e, e.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
			Emit(e, j);
		}
		void P_Choose(RE::StaticFunctionTag*, RE::BSFixedString id)
		{
			std::string s = Lower(id.c_str());
			SafeTask("story", [s] { OnChoice(s); });
		}
		void P_CloseTalk(RE::StaticFunctionTag*) { SafeTask("story", [] { OnTalkClosed(); }); }
		void P_TalkTo(RE::StaticFunctionTag*, RE::BSFixedString who)
		{
			std::string w = Lower(who.c_str());
			SafeTask("story", [w] {
				if (w == "lumi") OpenLumiTalk();
				else OpenThornvaleTalk();
			});
		}
		void P_LumiFlyTo(RE::StaticFunctionTag*, RE::BSFixedString edid)
		{
			std::string e = edid.c_str();
			SafeTask("story", [e] {
				auto l = Lower(e);
				if (l.empty() || l == "roam") LumiTarget("roam");
				else if (l == "follow" || l == "player") LumiTarget("follow");
				else if (l == "home") LumiTarget("home");
				else LumiTarget("target", e, 160.0f);
			});
		}
		void P_SetQuestStage(RE::StaticFunctionTag*, RE::BSFixedString q, std::int32_t stage)
		{
			std::string s = q.c_str();
			std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
			SafeTask("story", [s, stage] {
				SetQuest(s, stage);
				if (s == "DIS_MQ02" && stage >= 100) {
					Obj("thornvale")["inGarden"] = true;
					Persist();
				}
			});
		}
		std::int32_t P_GetQuestStage(RE::StaticFunctionTag*, RE::BSFixedString q)
		{
			std::string s = q.c_str();
			std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return st.flags.value("story", json::object()).value("quests", json::object()).value(s, -1);
		}
		void P_ThornvaleToGarden(RE::StaticFunctionTag*, bool on)
		{
			SafeTask("story", [on] {
				Obj("thornvale")["inGarden"] = on;
				Persist();
			});
		}
		void P_PlayFile(RE::StaticFunctionTag*, RE::BSFixedString path)
		{
			std::string p = path.c_str();
			SafeTask("story", [p] {
				static RE::BSSoundHandle h;
				if (h.IsValid()) h.Stop();
				bool ok = PlayFile(p, PC(), h);
				logger::info("story: PlayFile({}) -> {} (valid {})", p, ok, h.IsValid());
			});
		}
		void P_SkipStep(RE::StaticFunctionTag*)
		{
			SafeTask("story", [] {
				if (auto s = StepById(g_t.running)) {
					ClearCtx("step:" + g_t.running);
					FinishStep(*s);
				}
			});
		}
		// 15.12.2026 test harness: forget tutorial steps by id prefix (e.g. "rt_") so a chain can be played again after SkipTutorial
		void P_DebugUndoSteps(RE::StaticFunctionTag*, RE::BSFixedString prefix)
		{
			std::string pre = prefix.c_str();
			// 17.12.: Papyrus interns strings case-insensitively ("night" can arrive as "Night") - step ids are lower case
			std::ranges::transform(pre, pre.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			SafeTask("story", [pre] {
				auto& t = Tut();
				int n = 0;
				for (auto key : { "done", "began" })
					if (t.contains(key) && t[key].is_object())
						for (auto it = t[key].begin(); it != t[key].end();) {
							if (!pre.empty() && it.key().starts_with(pre)) it = t[key].erase(it), ++n;
							else ++it;
						}
				if (g_t.running.starts_with(pre)) g_t.running.clear();
				Persist();
				logger::info("story: debug - {} step mark(s) with prefix '{}' forgotten", n, pre);
			});
		}
		void P_ReloadData(RE::StaticFunctionTag*)
		{
			SafeTask("story", [] {
				LoadData();
				StoryUI::ApplySettings(Sub("ui"));
			});
		}
		// 10.12.: lantern path into the night forest - "" = open, otherwise the message (closed by day)
		RE::BSFixedString P_NightPathBlock(RE::StaticFunctionTag*, RE::TESObjectREFR* dest)
		{
			if (!dest || WorldOf(dest) != "night" || WorldOf(PC()) == "night" || !NightCfg().value("enabled", true) || NightOpenNow()) return "";
			return NightMsg("closed", "The lantern path lies dark. The night forest opens at 8 PM.").c_str();
		}
		// Lumi friendship / companion (tests + later quests)
		std::int32_t P_GetFriendship(RE::StaticFunctionTag*)
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			return st.flags.value("story", json::object()).value("lumi", json::object()).value("friendship", 0);
		}
		void P_DebugSetFriendship(RE::StaticFunctionTag*, std::int32_t pts)
		{
			SafeTask("story", [pts] {
				Obj("lumi")["friendship"] = pts;
				Persist();
				logger::info("story: Lumi friendship set to {} (level {})", pts, FriendLevel());
			});
		}
		void P_SetLumiCompanion(RE::StaticFunctionTag*, bool on)
		{
			SafeTask("story", [on] {
				Obj("lumi")["companion"] = on;
				Persist();
				logger::info("story: Lumi companion wanted {} (active {})", on, CompanionOn());
			});
		}
	}

	bool SayAt(const std::string& id, const RE::NiPoint3& at, int prio, double maxWait)
	{
		if (!g_d.ok || !g_loaded) return false;
		return SpeakAtPos(id, at, prio < 0 ? kPrioComment : prio, maxWait);
	}

	bool LumiCompanionActive() { return g_d.ok && CompanionOn(); }
	int  TutorialSpiritGate() { return g_loaded ? g_tutGate.load() : -1; }
	int  TutorialProgress() { return g_loaded ? g_tutProg.load() : -1; }
	void RequestSkipTutorial(const char* src)
	{
		SafeTask("story skip", [src] {
			if (!g_loaded) {
				logger::info("story: tutorial skip ignored - no game loaded");
				return;
			}
			SkipTutorial(src);
		});
	}
	int  StartQuestStage() { return g_loaded ? g_mqStage.load() : -2; }
	void RequestStartQuest(int what)
	{
		SafeTask("story start quest", [what] {
			if (!g_loaded) return;
			if (what == 1) MqForceStart();
			else if (what == 2) MqSkipRoad();
		});
	}

	// ---- C2b (bosses.cpp, game thread)
	void SayLine(const std::string& id, bool quest, const RE::NiPoint3* at, RE::TESObjectREFR* src)
	{
		if (!g_d.ok || !g_loaded || id.empty()) return;
		Speak(id, quest ? kPrioQuest : kPrioComment, quest ? "boss" : "comment");
		auto it = std::find_if(g_queue.rbegin(), g_queue.rend(), [&](auto& q) { return q.id == id; });
		if (it == g_queue.rend()) return;
		if (src) {
			it->src = src->CreateRefHandle();
			it->hasSrc = true;
		} else if (at) {
			it->hasAt = true;
			it->at = *at;
		}
	}
	void PauseBefore(const std::string& id, double seconds)
	{
		auto it = std::find_if(g_queue.rbegin(), g_queue.rend(), [&](auto& q) { return q.id == id; });
		if (it != g_queue.rend()) it->preGap = (std::max)(0.0, seconds);
	}
	std::string SpeakerOf(const std::string& id)
	{
		auto it = g_d.lines.find(id);
		return it == g_d.lines.end() ? std::string() : it->second.speaker;
	}
	int DropSpeaker(const std::string& speaker, const char* why)
	{
		if (speaker.empty()) return 0;
		int n = 0;
		std::erase_if(g_queue, [&](auto& q) {
			auto it = g_d.lines.find(q.id);
			bool hit = it != g_d.lines.end() && it->second.speaker == speaker;
			if (hit) {
				++n;
				logger::info("story: line {} ({}) dropped - {}", q.id, speaker, why);
			}
			return hit;
		});
		if (g_play && g_play->speaker == speaker) {
			logger::info("story: line {} ({}) stopped - {}", g_play->id, speaker, why);
			StopCurrent();
			++n;
		}
		return n;
	}
	bool SpeakerBusy(const std::string& speaker)
	{
		if (g_play && g_play->speaker == speaker) return true;
		return std::ranges::any_of(g_queue, [&](auto& q) { auto it = g_d.lines.find(q.id); return it != g_d.lines.end() && it->second.speaker == speaker; });
	}
	void QueueThornvale(const std::vector<std::string>& ids)
	{
		if (!g_d.ok) return;
		auto& p = g_s["tvPending"];
		if (!p.is_array()) p = json::array();
		for (auto& i : ids) p.push_back(i);
		Persist();
	}
	void QueueLumi(const std::vector<std::string>& ids)
	{
		if (!g_d.ok) return;
		auto& p = g_s["lumiPending"];
		if (!p.is_array()) p = json::array();
		for (auto& i : ids) p.push_back(i);
		Persist();
	}
	// 11.12.2026: short positional sound effect from a file (Lumi's pulse chimes); game thread
	bool PlaySfx(const std::string& rel, const RE::NiPoint3& at, float volume)
	{
		auto am = RE::BSAudioManager::GetSingleton();
		if (!am || rel.empty() || !std::filesystem::exists(std::filesystem::path("Data") / rel)) return false;
		RE::BSSoundHandle    h;
		RE::BSResource::ID   rid;
		rid.GenerateFromPath(rel.c_str());
		DisAV::SoundFromFile(am, h, rid, g_d.voices.value("flags", 26u), g_d.voices.value("priority", 1u));
		if (!h.IsValid()) return false;
		h.SetVolume(volume);
		h.SetPosition(at);
		return h.Play();
	}

	void FishSpotLoaded(RE::TESObjectREFR* spot)
	{
		if (!spot) return;
		auto h = spot->CreateRefHandle();
		SafeTask("fish spot", [h] {
			auto r = h.get();
			if (!r) return;
			bool known = std::ranges::any_of(g_fishSpots, [&](auto& x) { return x == h; });
			if (!known) g_fishSpots.push_back(h);
			// the spot meshes (make_water_fx.py) draw their rings at +4 and let bubbles pop there: the marker sits 4 under the surface
			auto  cell = r->GetParentCell();
			auto  p = r->GetPosition();
			float wh = 0.0f;
			if (!cell || !cell->GetWaterHeight(p, wh) || wh > 1e6f || wh < -1e6f) return;
			float want = wh - static_cast<float>(JNum(Sub("fishing"), "surfaceDepth", 4.0));
			float dz = want - p.z;
			if (std::abs(dz) < 1.5f || std::abs(dz) > 250.0f) return;
			r->SetPosition(p.x, p.y, want);
			FishModelSync(r.get(), true);
			static int n = 0;
			if (n++ < 8) logger::info("story: fishing spot {:08X} moved to the water surface ({:+.0f}, water {:.0f})", r->GetFormID(), dz, wh);
		});
	}

	void SetFlag(const std::string& k, const json& v)
	{
		auto& f = Obj("flags");
		if (f.contains(k) && f[k] == v) return;
		f[k] = v;
		Persist();
	}
	json GetFlag(const std::string& k)
	{
		auto& f = Obj("flags");
		return f.contains(k) ? f[k] : json();
	}

	bool LumiWithPlayer(float maxDist)
	{
		auto ref = LumiRef();
		auto pc = PC();
		return ref && pc && WorldOf(ref) == WorldOf(pc) && ref->GetPosition().GetDistance(pc->GetPosition()) <= maxDist;
	}
	void SetBossLumi(bool on)
	{
		if (g_bossLumi == on) return;
		g_bossLumi = on;
		logger::info("story: Lumi {} the boss fight", on ? "joins" : "leaves");
	}

	void Emit(const std::string& ev, const json& detail)
	{
		std::scoped_lock l(g_evLock);
		if (g_events.size() < 256) g_events.emplace_back(ev, detail.is_object() ? detail : json::object());
		Area::Wake();   // 18.12.2026: the story ticker sleeps away from home - handle the event now
	}

	bool OwnsStarterTools() { return g_d.ok; }

	std::string StatusText()
	{
		std::scoped_lock l(g_statusLock);
		return g_status;
	}

	void OnDataLoaded()
	{
		LoadData();
		StoryUI::SetHandlers([](const std::string& id) { OnChoice(id); }, [] { OnTalkClosed(); });
		StoryUI::ApplySettings(Sub("ui"));
		if (!g_hooked) {
			REL::Relocation<std::uintptr_t> vt{ RE::VTABLE_PlayerCharacter[0] };
			PlayerUpdate::func = vt.write_vfunc(0xAD, PlayerUpdate::Thunk);
			REL::Relocation<std::uintptr_t> vc{ RE::VTABLE_Character[0] };
			CharacterUpdate::func = vc.write_vfunc(0xAD, CharacterUpdate::Thunk);
			REL::Relocation<std::uintptr_t> vf{ RE::VTABLE_FreeCameraState[0] };
			FreeCamUpdate::func = vf.write_vfunc(0x3, FreeCamUpdate::Thunk);
			g_hooked = true;
			logger::info("story: frame hook installed");
			if (auto src = RE::ScriptEventSourceHolder::GetSingleton()) src->AddEventSink<RE::TESMagicEffectApplyEvent>(&g_fairySink);   // 28.12.2026 Fairy Path
		}
		StartTicker();
	}

	void OnPreLoad()
	{
		g_loaded = false;
		DropEvents();
	}
	void DropEvents()
	{
		std::scoped_lock l(g_evLock);
		g_events.clear();
	}

	void OnGameLoaded()
	{
		g_loaded = false;
		{
			auto& st = State::Get();
			std::scoped_lock l(st.lock);
			g_s = st.flags.value("story", json::object());
			if (!g_s.is_object()) g_s = json::object();
		}
		auto& t = Tut();
		if (!t.contains("enabled")) t["enabled"] = S().value("tutorialEnabledDefault", true);
		g_t = {};
		g_t.running.clear();
		t["running"] = "";  // a step that was running is restarted (its lines/target/card) by TutorialTick
		g_queue.clear();
		if (g_play) StopCurrent();
		g_play.reset();
		g_lastWorld.clear();
		g_ripeSent.clear();
		g_ambNext.clear();
		g_ambGlobalNext = -1.0;
		g_ambPicksSinceLoad = 0;
		g_spkNext.clear();
		g_ambWorld.clear();
		g_gsumAt = -100.0;
		g_lumi = {};
		g_tv = {};
		g_mq = {};   // 23.12.2026 start quest: door lock is synced again on the first tick
		Area::SetCellWake(true);   // until the first tick knows the stage (it switches this off once the quest is done)
		if (g_dawn) {
			if (auto hold = Imod("holdImod", 0x000F756E)) RE::ImageSpaceModifierInstanceForm::Stop(hold);
			g_dawn = 0;
		}
		g_dawnWarned = false;
		if (auto r = Ref(Sub("lumi").value("ref", std::string()))) g_lumi.id = r->GetFormID();
		if (auto r = Ref(Sub("thornvale").value("ref", std::string()))) g_tv.id = r->GetFormID();
		// ESP round 4: Lumi's talk activator; Thornvale's wander switch is set again on the next tick
		g_lumiPick = 0;
		if (auto r = Ref(Sub("lumi").value("talkRef", std::string("EE_LumiTalkRef")))) g_lumiPick = r->GetFormID();
		else logger::warn("story: EE_LumiTalkRef not found (ESP round 4 missing) - Lumi is talked to at her lantern only");
		g_tv.wanderSet = -1.0f;
		Stores::OnGameLoaded();
		KeenEye::OnGameLoaded();   // block 5
		g_cardQ.clear();
		g_cardStep.clear();
		g_tv.engaged = false;
		g_tv.engagedUntil = 0.0;
		g_talkOpen = false;
		StoryUI::CloseTalk();
		HideCard();
		StoryUI::ClearSubtitle();
		StoryUI::RegisterEvents();
		if (auto im = RE::BSInputDeviceManager::GetSingleton()) im->AddEventSink<RE::InputEvent*>(&g_lumiInput);   // 11.12.: Lumi proximity talk
		if (!g_sinksOn) {
			if (auto h = RE::ScriptEventSourceHolder::GetSingleton()) {
				h->AddEventSink<RE::TESActivateEvent>(&g_sinks);
				h->AddEventSink<RE::TESHitEvent>(&g_sinks);
			}
			if (auto ui = RE::UI::GetSingleton()) ui->AddEventSink<RE::MenuOpenCloseEvent>(&g_sinks);
			g_sinksOn = true;
		}
		g_loaded = true;
		Area::Wake();   // 23.12.2026: one tick right after loading (start quest stage, inn door lock) even away from home
		logger::info("story: game loaded - Lumi {:08X}, Thornvale {:08X}, tutorial {} (started {}, cursor '{}')", g_lumi.id, g_tv.id,
			t.value("enabled", true) ? "on" : "off", t.value("started", false), t.value("cursor", std::string()));
		if (!g_lumi.id) logger::warn("story: EE_LumiRef not found in deliciousinskyrim.esp (patch_phaseC1.py) - Lumi is not shown");
		if (!g_tv.id) logger::warn("story: EE_ThornvaleRef not found in deliciousinskyrim.esp (patch_phaseC1.py)");
	}

	bool RegisterPapyrus(RE::BSScript::IVirtualMachine* vm)
	{
		constexpr auto C = "DIS_Story"sv;
		if (TestMenu::NativeAllowed("StartTutorial")) vm->RegisterFunction("StartTutorial"sv, C, P_StartTutorial);
		if (TestMenu::NativeAllowed("SkipTutorial")) vm->RegisterFunction("SkipTutorial"sv, C, P_SkipTutorial);
		if (TestMenu::NativeAllowed("RestartTutorial")) vm->RegisterFunction("RestartTutorial"sv, C, P_RestartTutorial);
		if (TestMenu::NativeAllowed("SetTutorialEnabled")) vm->RegisterFunction("SetTutorialEnabled"sv, C, P_SetTutorialEnabled);
		if (TestMenu::NativeAllowed("IsTutorialEnabled")) vm->RegisterFunction("IsTutorialEnabled"sv, C, P_IsTutorialEnabled);
		if (TestMenu::NativeAllowed("Status")) vm->RegisterFunction("Status"sv, C, P_Status);
		if (TestMenu::NativeAllowed("Say")) vm->RegisterFunction("Say"sv, C, P_Say);
		if (TestMenu::NativeAllowed("SendEvent")) vm->RegisterFunction("SendEvent"sv, C, P_Event);
		if (TestMenu::NativeAllowed("Choose")) vm->RegisterFunction("Choose"sv, C, P_Choose);
		if (TestMenu::NativeAllowed("CloseTalk")) vm->RegisterFunction("CloseTalk"sv, C, P_CloseTalk);
		if (TestMenu::NativeAllowed("TalkTo")) vm->RegisterFunction("TalkTo"sv, C, P_TalkTo);
		if (TestMenu::NativeAllowed("LumiFlyTo")) vm->RegisterFunction("LumiFlyTo"sv, C, P_LumiFlyTo);
		if (TestMenu::NativeAllowed("NightPathBlock")) vm->RegisterFunction("NightPathBlock"sv, C, P_NightPathBlock);
		if (TestMenu::NativeAllowed("GetFriendship")) vm->RegisterFunction("GetFriendship"sv, C, P_GetFriendship);
		if (TestMenu::NativeAllowed("DebugSetFriendship")) vm->RegisterFunction("DebugSetFriendship"sv, C, P_DebugSetFriendship);
		if (TestMenu::NativeAllowed("SetLumiCompanion")) vm->RegisterFunction("SetLumiCompanion"sv, C, P_SetLumiCompanion);
		if (TestMenu::NativeAllowed("SetQuestStage")) vm->RegisterFunction("SetQuestStage"sv, C, P_SetQuestStage);
		if (TestMenu::NativeAllowed("GetQuestStage")) vm->RegisterFunction("GetQuestStage"sv, C, P_GetQuestStage);
		if (TestMenu::NativeAllowed("ThornvaleToGarden")) vm->RegisterFunction("ThornvaleToGarden"sv, C, P_ThornvaleToGarden);
		if (TestMenu::NativeAllowed("PlayFile")) vm->RegisterFunction("PlayFile"sv, C, P_PlayFile);
		if (TestMenu::NativeAllowed("SkipStep")) vm->RegisterFunction("SkipStep"sv, C, P_SkipStep);
		if (TestMenu::NativeAllowed("DebugUndoSteps")) vm->RegisterFunction("DebugUndoSteps"sv, C, P_DebugUndoSteps);
		if (TestMenu::NativeAllowed("ReloadData")) vm->RegisterFunction("ReloadData"sv, C, P_ReloadData);
		// 23.12.2026 start quest: DIS_Mq00 gets its quest and the inn door from the DLL (no forms in script properties)
		vm->RegisterFunction("QuestNative"sv, "DIS_Mq00"sv, +[](RE::StaticFunctionTag*) -> RE::TESQuest* {
			auto f = EspIndex::Lookup(MqCfg().value("quest", std::string("DIS_MQ00")));
			return f ? f->As<RE::TESQuest>() : nullptr;
		});
		vm->RegisterFunction("DoorNative"sv, "DIS_Mq00"sv, +[](RE::StaticFunctionTag*) -> RE::TESObjectREFR* { return Ref(MqCfg().value("doorRef", std::string())); });
		logger::info("Papyrus natives registered (script DIS_Story)");
		return true;
	}

	// 15.12.2026 (user: staff never open the vanilla dialogue): our talk window for other modules, game thread
	void ExternalTalk(const json& model, std::function<void(const std::string&)> onChoice, std::function<void()> onClose)
	{
		if (g_talkOpen && g_talk.who != "ext") CloseTalk();
		g_talk = {};
		g_talk.who = "ext";
		g_talk.speaker = model.value("speaker", std::string());
		g_talk.role = model.value("role", std::string());
		g_talk.line = model.value("line", std::string());
		g_talk.choices = model.value("choices", json::array());
		if (model.contains("panel")) g_talk.panel = model["panel"];
		g_extChoice = std::move(onChoice);
		g_extClose = std::move(onClose);
		PushTalk(!g_talkOpen);
	}
	void CloseExternalTalk()
	{
		if (g_talkOpen && g_talk.who == "ext") CloseTalk();
		g_extChoice = nullptr;
		g_extClose = nullptr;
	}
	bool ExternalTalkOpen() { return g_talkOpen && g_talk.who == "ext"; }
}
