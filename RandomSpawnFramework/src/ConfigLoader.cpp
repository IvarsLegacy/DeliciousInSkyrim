#include "ConfigLoader.h"
#include "FormResolver.h"
#include "Ini.h"
#include "Settings.h"

namespace RSF
{
	const char* ModeName(ProfileMode a_mode)
	{
		return a_mode == ProfileMode::kPersistent ? "Persistent" : "Temporary";
	}

	std::size_t SubProfile::MarkerCount() const
	{
		std::size_t n = 0;
		for (const auto& l : markerLists) n += l.markers.size();
		return n;
	}

	bool AutoTrigger::Matches(RE::TESObjectCELL* a_cell, RE::TESWorldSpace* a_world) const
	{
		if (!enabled) return false;
		if (a_cell && std::find(cells.begin(), cells.end(), a_cell->GetFormID()) != cells.end()) return true;
		if (a_world && std::find(worldspaces.begin(), worldspaces.end(), a_world->GetFormID()) != worldspaces.end()) return true;
		return false;
	}

	const SubProfile* Profile::FindSub(std::string_view a_name) const
	{
		auto want = Lower(a_name);
		for (const auto& s : subs)
			if (Lower(s.name) == want) return &s;
		return nullptr;
	}

	const GenEvent* Profile::FindEvent(std::string_view a_name) const
	{
		auto want = Lower(a_name);
		for (const auto& e : events)
			if (Lower(e.name) == want) return &e;
		return nullptr;
	}

	static RE::TESGlobal* ResolveGlobal(const std::string& a_spec, const std::string& a_ctx, const char* a_key);

	// [Event.<Name>] sections of config.ini
	static void LoadEvents(Profile& a_p, const Ini& a_ini)
	{
		for (auto sec : a_ini.WithPrefix("Event.")) {
			GenEvent e;
			e.name = sec->name.substr(std::string_view("Event.").size());
			auto ctx = a_p.name + "/Event." + e.name;
			e.chance = std::clamp(Ini::Float(*sec, "Chance", 0.0f), 0.0f, 100.0f);
			e.chanceGlobal = ResolveGlobal(Ini::Str(*sec, "ChanceGlobal"), ctx, "ChanceGlobal");
			e.message = Ini::Str(*sec, "Message");
			e.minLevel = Ini::Int(*sec, "MinLevel", 0);
			for (const auto& [k, v] : sec->keys) {
				if (k.starts_with("chance.")) {
					if (auto f = Ini::ParseFloat(v)) e.subChance[k.substr(7)] = *f;
				} else if (k.starts_with("maxbonus.")) {
					if (auto i = Ini::ParseInt(v)) e.subMaxBonus[k.substr(9)] = *i;
				} else if (k.starts_with("weight.")) {
					if (auto f = Ini::ParseFloat(v)) e.entryWeight[k.substr(7)] = *f;
				}
			}
			logger::info("[{}] event: Chance={}% MinLevel={} subprofile chance mults {} max bonuses {} entry weight mults {}{}", ctx, e.chance, e.minLevel,
				e.subChance.size(), e.subMaxBonus.size(), e.entryWeight.size(), e.message.empty() ? "" : " (with message)");
			a_p.events.push_back(std::move(e));
		}
	}

	ConfigLoader& ConfigLoader::Get()
	{
		static ConfigLoader c;
		return c;
	}

	std::shared_ptr<const Profile> ConfigLoader::Find(std::string_view a_name) const
	{
		std::scoped_lock l(_lock);
		auto             it = _profiles.find(Lower(a_name));
		return it == _profiles.end() ? nullptr : it->second;
	}

	std::vector<std::shared_ptr<const Profile>> ConfigLoader::All() const
	{
		std::scoped_lock                            l(_lock);
		std::vector<std::shared_ptr<const Profile>> out;
		for (auto& [k, p] : _profiles) out.push_back(p);
		return out;
	}

	void ConfigLoader::LoadAll()
	{
		std::map<std::string, std::shared_ptr<const Profile>> loaded;
		std::filesystem::path                                 root = std::filesystem::path(kRootDir) / "Profiles";
		logger::info("=== loading profiles from {} ===", root.string());
		std::error_code ec;
		if (!std::filesystem::is_directory(root, ec)) {
			logger::warn("profile folder {} does not exist - no profiles loaded", root.string());
		} else {
			std::vector<std::filesystem::path> dirs;
			for (auto& e : std::filesystem::directory_iterator(root, ec))
				if (e.is_directory()) dirs.push_back(e.path());
			std::sort(dirs.begin(), dirs.end());
			for (auto& d : dirs) {
				auto p = LoadProfile(d);
				if (!p) continue;
				auto key = Lower(p->name);
				if (loaded.contains(key)) {
					logger::warn("profile '{}' exists twice (case-insensitive) - second one ignored", p->name);
					continue;
				}
				loaded.emplace(key, std::move(p));
			}
		}
		std::size_t valid = 0;
		for (auto& [k, p] : loaded)
			if (p->valid) ++valid;
		{
			std::scoped_lock l(_lock);
			_profiles = std::move(loaded);
		}
		logger::info("=== {} profile(s) loaded, {} valid ===", _profiles.size(), valid);
	}

	static std::vector<RE::FormID> ResolveIdList(const std::string& a_csv, RE::FormType a_type, std::string_view a_ctx, std::string_view a_key)
	{
		std::vector<RE::FormID> out;
		for (auto& spec : SplitCsv(a_csv)) {
			std::string err;
			auto        f = FormResolver::Resolve(spec, &err);
			if (!f) {
				logger::warn("[{}] {}: {}", a_ctx, a_key, err);
				continue;
			}
			if (f->GetFormType() != a_type) {
				logger::warn("[{}] {}: {} has type {}, expected {}", a_ctx, a_key, FormResolver::Describe(f), RE::FormTypeToString(f->GetFormType()), RE::FormTypeToString(a_type));
				continue;
			}
			out.push_back(f->GetFormID());
		}
		return out;
	}

	std::shared_ptr<Profile> ConfigLoader::LoadProfile(const std::filesystem::path& a_dir)
	{
		auto p = std::make_shared<Profile>();
		p->name = a_dir.filename().string();
		p->dir = a_dir;
		auto cfgPath = a_dir / "config.ini";
		Ini  ini;
		if (!ini.Load(cfgPath)) {
			logger::warn("profile '{}': {} missing - skipped", p->name, cfgPath.string());
			return nullptr;
		}
		logger::info("profile '{}': reading {}", p->name, cfgPath.string());
		const auto& S = Settings::Get();

		auto mode = Lower(ini.Str("General", "Mode", "Temporary"));
		if (mode == "persistent")
			p->mode = ProfileMode::kPersistent;
		else if (mode == "temporary")
			p->mode = ProfileMode::kTemporary;
		else
			logger::warn("profile '{}': unknown Mode '{}' - using Temporary", p->name, mode);
		p->regenerateHours = (std::max)(0.0f, ini.Float("General", "RegenerateHours", 72.0f));
		p->regenerateHoursGlobal = ResolveGlobal(ini.Str("General", "RegenerateHoursGlobal"), p->name, "RegenerateHoursGlobal");
		p->defaultLevel = ini.Int("General", "DefaultLevel", 1);
		p->maxTotal = ini.Int("General", "MaxTotal", -1);
		p->seed = static_cast<std::uint32_t>(ini.Int("General", "Seed", 0));
		p->nightStart = ini.Float("General", "NightStart", S.nightStart);
		p->nightEnd = ini.Float("General", "NightEnd", S.nightEnd);
		if (auto lg = ini.Str("General", "LevelGlobal"); !lg.empty()) {
			std::string err;
			auto        f = FormResolver::Resolve(lg, &err);
			if (!f)
				logger::warn("profile '{}': LevelGlobal: {} - falling back to player level", p->name, err);
			else if (!(p->levelGlobal = f->As<RE::TESGlobal>()))
				logger::warn("profile '{}': LevelGlobal {} is not a GlobalVariable - falling back to player level", p->name, FormResolver::Describe(f));
		}

		// [AutoTrigger]
		p->trigger.enabled = ini.Bool("AutoTrigger", "Enabled", false);
		p->trigger.enterDelayMs = std::clamp(ini.Int("AutoTrigger", "EnterDelayMs", 1500), 0, 60000);
		p->trigger.worldspaces = ResolveIdList(ini.Str("AutoTrigger", "Worldspaces"), RE::FormType::WorldSpace, p->name, "Worldspaces");
		p->trigger.cells = ResolveIdList(ini.Str("AutoTrigger", "Cells"), RE::FormType::Cell, p->name, "Cells");
		if (p->trigger.enabled && p->trigger.worldspaces.empty() && p->trigger.cells.empty()) {
			logger::warn("profile '{}': AutoTrigger enabled but no valid Worldspaces/Cells - disabled", p->name);
			p->trigger.enabled = false;
		}

		LoadEvents(*p, ini);

		// subprofiles: explicit list, otherwise every *.ini next to config.ini
		std::vector<std::string> names = SplitCsv(ini.Str("General", "SubProfiles"));
		if (names.empty()) {
			std::error_code ec;
			for (auto& e : std::filesystem::directory_iterator(a_dir, ec)) {
				if (!e.is_regular_file() || Lower(e.path().extension().string()) != ".ini") continue;
				if (Lower(e.path().filename().string()) == "config.ini") continue;
				names.push_back(e.path().stem().string());
			}
			std::sort(names.begin(), names.end());
		}
		for (auto& n : names) {
			SubProfile sub;
			sub.name = n;
			sub.file = a_dir / (n + ".ini");
			if (p->FindSub(n)) {
				logger::warn("profile '{}': subprofile '{}' listed twice - ignored", p->name, n);
				continue;
			}
			sub.valid = LoadSub(*p, sub);
			p->subs.push_back(std::move(sub));
		}
		std::size_t validSubs = 0;
		for (auto& s : p->subs)
			if (s.valid && s.enabled) ++validSubs;
		p->valid = validSubs > 0;

		logger::info("profile '{}': Mode={} RegenerateHours={} LevelGlobal={} MaxTotal={} Seed={} Night={}-{} AutoTrigger={} (worlds {}, cells {}, delay {} ms) -> {} of {} subprofile(s) usable{}",
			p->name, ModeName(p->mode), p->regenerateHours, p->levelGlobal ? Hex(p->levelGlobal->GetFormID()) : "player level", p->maxTotal, p->seed,
			p->nightStart, p->nightEnd, p->trigger.enabled, p->trigger.worldspaces.size(), p->trigger.cells.size(), p->trigger.enterDelayMs,
			validSubs, p->subs.size(), p->valid ? "" : " - PROFILE INVALID");
		return p;
	}

	// optional GlobalVariable reference (upgrade hooks); empty spec = none, errors are logged and ignored
	static RE::TESGlobal* ResolveGlobal(const std::string& a_spec, const std::string& a_ctx, const char* a_key)
	{
		if (a_spec.empty()) return nullptr;
		std::string err;
		auto        f = FormResolver::Resolve(a_spec, &err);
		if (!f) {
			logger::warn("[{}] {}: {} - ignored", a_ctx, a_key, err);
			return nullptr;
		}
		auto g = f->As<RE::TESGlobal>();
		if (!g) logger::warn("[{}] {}: {} is not a GlobalVariable - ignored", a_ctx, a_key, FormResolver::Describe(f));
		return g;
	}

	static void AddMarkerList(SubProfile& a_sub, const std::string& a_ctx, const std::string& a_name, const std::string& a_csv, const std::string& a_zone, int a_bonus,
		RE::TESGlobal* a_require = nullptr, float a_requireMin = 1.0f)
	{
		for (auto& spec : SplitCsv(a_csv)) {
			std::string err;
			auto        f = FormResolver::Resolve(spec, &err);
			if (!f) {
				logger::warn("[{}] marker list {}: {}", a_ctx, spec, err);
				continue;
			}
			MarkerList ml;
			ml.name = a_name.empty() ? spec : a_name + ":" + spec;
			ml.zone = Lower(a_zone);
			ml.levelBonus = a_bonus;
			ml.requireGlobal = a_require;
			ml.requireMin = a_requireMin;
			ml.markers = FormResolver::ExpandMarkers(f, a_ctx);
			logger::info("[{}] marker list {} zone '{}' level bonus {}: {} marker(s)", a_ctx, ml.name, ml.zone, ml.levelBonus, ml.markers.size());
			if (ml.markers.empty())
				logger::warn("[{}] marker list {} contains no usable placed references", a_ctx, ml.name);
			else
				a_sub.markerLists.push_back(std::move(ml));
		}
	}

	bool ConfigLoader::LoadSub(Profile& a_profile, SubProfile& a_sub)
	{
		auto ctx = a_profile.name + "/" + a_sub.name;
		Ini  ini;
		if (!ini.Load(a_sub.file)) {
			logger::error("[{}] file {} not found", ctx, a_sub.file.string());
			return false;
		}
		a_sub.enabled = ini.Bool("General", "Enabled", true);

		// markers: [Markers] Lists=... and/or [Markers.<Zone>] List=... Zone=... LevelBonus=...
		if (auto m = ini.Find("Markers")) {
			auto csv = Ini::Str(*m, "Lists", Ini::Str(*m, "List"));
			AddMarkerList(a_sub, ctx, "", csv, Ini::Str(*m, "Zone"), Ini::Int(*m, "LevelBonus", 0));
		}
		for (auto sec : ini.WithPrefix("Markers.")) {
			auto suffix = sec->name.substr(std::string_view("Markers.").size());
			auto csv = Ini::Str(*sec, "Lists", Ini::Str(*sec, "List"));
			AddMarkerList(a_sub, ctx, sec->name, csv, Ini::Str(*sec, "Zone", suffix), Ini::Int(*sec, "LevelBonus", 0),
				ResolveGlobal(Ini::Str(*sec, "RequireGlobal"), ctx, "RequireGlobal"), Ini::Float(*sec, "RequireMin", 1.0f));
		}

		// rules
		auto& r = a_sub.rules;
		r.spawnChance = std::clamp(ini.Float("Rules", "SpawnChance", r.spawnChance), 0.0f, 100.0f);
		r.extraChance = std::clamp(ini.Float("Rules", "ExtraChance", r.extraChance), 0.0f, 100.0f);
		r.maxPerMarker = (std::max)(1, ini.Int("Rules", "MaxPerMarker", r.maxPerMarker));
		r.maxTotal = ini.Int("Rules", "MaxTotal", r.maxTotal);
		r.uniquePerMarker = ini.Bool("Rules", "UniquePerMarker", r.uniquePerMarker);
		r.scatter = (std::max)(0.0f, ini.Float("Rules", "Scatter", r.scatter));
		r.minDistance = (std::max)(0.0f, ini.Float("Rules", "MinDistance", r.minDistance));
		r.minDistanceOther = (std::max)(0.0f, ini.Float("Rules", "MinDistanceOther", r.minDistanceOther));
		r.randomRotation = ini.Bool("Rules", "RandomRotation", r.randomRotation);
		r.forcePersist = ini.Bool("Rules", "ForcePersist", r.forcePersist);
		r.disabledIsConsumed = ini.Bool("Rules", "DisabledIsConsumed", r.disabledIsConsumed);
		r.missingIsConsumed = ini.Bool("Rules", "MissingIsConsumed", r.missingIsConsumed);
		r.respawnLostOnLoad = ini.Bool("Rules", "RespawnLostOnLoad", r.respawnLostOnLoad);
		r.chanceMultGlobal = ResolveGlobal(ini.Str("Rules", "ChanceMultGlobal"), ctx, "ChanceMultGlobal");
		r.maxPerMarkerBonusGlobal = ResolveGlobal(ini.Str("Rules", "MaxPerMarkerBonusGlobal"), ctx, "MaxPerMarkerBonusGlobal");
		if (r.extraChance >= 100.0f && r.maxPerMarker > 50) {
			logger::warn("[{}] ExtraChance=100 with MaxPerMarker {} - clamped to 50", ctx, r.maxPerMarker);
			r.maxPerMarker = 50;
		}

		// spawn table
		int usable = 0;
		for (auto sec : ini.WithPrefix("Spawn.")) {
			SpawnEntry e;
			e.name = sec->name.substr(std::string_view("Spawn.").size());
			e.formSpec = Ini::Str(*sec, "Form");
			e.weight = Ini::Float(*sec, "Weight", 1.0f);
			e.weightPerLevel = Ini::Float(*sec, "WeightPerLevel", 0.0f);
			e.minLevel = Ini::Int(*sec, "MinLevel", 0);
			e.maxLevel = Ini::Int(*sec, "MaxLevel", 0);
			auto time = Lower(Ini::Str(*sec, "Time", "Any"));
			if (time == "day")
				e.time = TimeFilter::kDay;
			else if (time == "night")
				e.time = TimeFilter::kNight;
			else if (time != "any")
				logger::warn("[{}] Spawn.{}: unknown Time '{}' - using Any", ctx, e.name, time);
			auto count = Ini::Str(*sec, "Count", "1");
			if (auto dash = count.find('-'); dash != std::string::npos && dash > 0) {
				e.countMin = Ini::ParseInt(count.substr(0, dash)).value_or(1);
				e.countMax = Ini::ParseInt(count.substr(dash + 1)).value_or(e.countMin);
			} else {
				e.countMin = e.countMax = Ini::ParseInt(count).value_or(1);
			}
			e.countMin = (std::max)(1, e.countMin);
			e.countMax = (std::max)(e.countMin, e.countMax);
			for (auto& z : SplitCsv(Ini::Str(*sec, "Zones"))) {
				auto colon = z.find(':');
				if (colon == std::string::npos) {
					logger::warn("[{}] Spawn.{}: zone entry '{}' needs Zone:Multiplier", ctx, e.name, z);
					continue;
				}
				auto mult = Ini::ParseFloat(z.substr(colon + 1));
				if (!mult) {
					logger::warn("[{}] Spawn.{}: zone entry '{}' has no valid multiplier", ctx, e.name, z);
					continue;
				}
				e.zoneMult[Lower(Trim(z.substr(0, colon)))] = *mult;
			}
			e.requireGlobal = ResolveGlobal(Ini::Str(*sec, "RequireGlobal"), ctx, "RequireGlobal");
			e.requireMin = Ini::Float(*sec, "RequireMin", 1.0f);
			e.weightGlobal = ResolveGlobal(Ini::Str(*sec, "WeightGlobal"), ctx, "WeightGlobal");

			auto lf = Lower(e.formSpec);
			if (lf == "none" || lf == "nothing") {
				e.isNothing = true;
			} else {
				std::string err;
				e.form = FormResolver::Resolve(e.formSpec, &err);
				if (!e.form) {
					logger::warn("[{}] Spawn.{}: {} - entry skipped", ctx, e.name, err);
					continue;
				}
				if (!FormResolver::IsSpawnable(e.form)) {
					logger::warn("[{}] Spawn.{}: {} is not a spawnable base form (bound object, leveled list or FormList) - entry skipped", ctx, e.name, FormResolver::Describe(e.form));
					continue;
				}
				++usable;
			}
			logger::info("[{}] Spawn.{}: {} Weight={} PerLevel={} Level={}..{} Time={} Count={}-{} Zones={}",
				ctx, e.name, e.isNothing ? std::string("NONE") : FormResolver::Describe(e.form), e.weight, e.weightPerLevel, e.minLevel,
				e.maxLevel > 0 ? std::to_string(e.maxLevel) : std::string("any"), time, e.countMin, e.countMax, e.zoneMult.size());
			a_sub.entries.push_back(std::move(e));
		}

		bool ok = usable > 0 && !a_sub.markerLists.empty();
		logger::info("[{}] Enabled={} markers={} entries={} (usable {}) SpawnChance={} ExtraChance={} MaxPerMarker={} MaxTotal={} Unique={} Scatter={} RandomRotation={} ForcePersist={} DisabledIsConsumed={} MissingIsConsumed={} RespawnLostOnLoad={} -> {}",
			ctx, a_sub.enabled, a_sub.MarkerCount(), a_sub.entries.size(), usable, r.spawnChance, r.extraChance, r.maxPerMarker, r.maxTotal,
			r.uniquePerMarker, r.scatter, r.randomRotation, r.forcePersist, r.disabledIsConsumed, r.missingIsConsumed, r.respawnLostOnLoad,
			ok ? "OK" : "INVALID (needs at least one marker and one spawnable entry)");
		return ok;
	}
}
