// Delicious in Skyrim - restaurant world discovery (layout-agnostic, see RESTAURANT-CK-ANLEITUNG.md).
// Reads the EditorIDs of REFR / FLST / CELL records of the restaurant plugins once after kDataLoaded (SE drops most
// EditorIDs at runtime) and maps the naming conventions to groups, seats and markers. Forms are kept as runtime FormIDs
// computed from the plugin's load index, so references in a cell that is not loaded yet still resolve later.
#include "restaurant.h"
#include "config.h"
#include "util.h"

#include <functional>

namespace DIS::Restaurant::World
{
	namespace
	{
		struct Rec
		{
			char                    sig[5]{};
			RE::FormID              id{ 0 };   // runtime FormID (0 if the plugin is not loaded)
			std::vector<RE::FormID> members;   // FLST entries (runtime FormIDs)
		};

		Info                                 g_info;
		std::unordered_map<std::string, Rec> g_recs;  // lower-case EditorID -> record
		std::vector<Seat>                    g_seats; // current seats (game thread)

		RE::FormID RuntimeId(const std::string& plugin, std::uint32_t local)
		{
			auto dh = RE::TESDataHandler::GetSingleton();
			if (!dh) return 0;
			auto file = dh->LookupModByName(plugin);
			if (!file) return 0;
			if (file->IsLight()) return 0xFE000000u | (static_cast<std::uint32_t>(file->GetSmallFileCompileIndex()) << 12) | (local & 0xFFF);
			if (file->GetCompileIndex() == 0xFF) return 0;
			return (static_cast<std::uint32_t>(file->GetCompileIndex()) << 24) | (local & 0x00FFFFFF);
		}

		// reads one plugin; masters map the high byte of FormIDs inside the file
		int ReadPlugin(const std::string& plugin, int& skippedCompressed)
		{
			std::ifstream f(std::filesystem::path("Data") / plugin, std::ios::binary);
			if (!f) return -1;
			std::vector<char> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
			if (d.size() < 24 || std::memcmp(d.data(), "TES4", 4) != 0) return -1;
			std::uint32_t hs;
			std::memcpy(&hs, d.data() + 4, 4);
			std::vector<std::string> masters;
			for (std::size_t q = 24; q + 6 <= 24 + hs && q + 6 <= d.size();) {
				std::uint16_t n;
				std::memcpy(&n, d.data() + q + 4, 2);
				if (std::memcmp(d.data() + q, "MAST", 4) == 0 && n > 1) masters.emplace_back(d.data() + q + 6, n - 1);
				q += 6 + n;
			}
			auto toRuntime = [&](std::uint32_t fileId) -> RE::FormID {
				std::uint32_t hi = fileId >> 24;
				const std::string& owner = hi < masters.size() ? masters[hi] : plugin;
				return RuntimeId(owner, fileId & 0x00FFFFFF);
			};
			int found = 0;
			std::function<void(std::size_t, std::size_t)> walk = [&](std::size_t a, std::size_t b) {
				std::size_t i = a;
				while (i + 24 <= b) {
					const char* sig = d.data() + i;
					std::uint32_t size;
					std::memcpy(&size, sig + 4, 4);
					if (std::memcmp(sig, "GRUP", 4) == 0) {
						if (size < 24 || i + size > b) return;
						walk(i + 24, i + size);
						i += size;
						continue;
					}
					std::uint32_t flags, fid;
					std::memcpy(&flags, sig + 8, 4);
					std::memcpy(&fid, sig + 12, 4);
					std::size_t data = i + 24, end = data + size;
					if (end > b) return;
					bool want = std::memcmp(sig, "REFR", 4) == 0 || std::memcmp(sig, "FLST", 4) == 0 || std::memcmp(sig, "CELL", 4) == 0 || std::memcmp(sig, "ACHR", 4) == 0 ||
					            std::memcmp(sig, "STAT", 4) == 0;
					if (want && (flags & 0x40000)) ++skippedCompressed;
					else if (want) {
						std::string edid;
						std::vector<RE::FormID> members;
						for (std::size_t q = data; q + 6 <= end;) {
							std::uint16_t n;
							std::memcpy(&n, d.data() + q + 4, 2);
							if (q + 6 + n > end) break;
							if (std::memcmp(d.data() + q, "EDID", 4) == 0 && n > 1) edid.assign(d.data() + q + 6, n - 1);
							else if (std::memcmp(d.data() + q, "LNAM", 4) == 0 && n == 4) {
								std::uint32_t m;
								std::memcpy(&m, d.data() + q + 6, 4);
								members.push_back(toRuntime(m));
							}
							q += 6 + n;
						}
						if (!edid.empty()) {
							Rec r;
							std::memcpy(r.sig, sig, 4);
							r.id = toRuntime(fid);
							r.members = std::move(members);
							g_recs[Lower(edid)] = std::move(r);  // later plugins win
							++found;
						}
					}
					i = end;
				}
			};
			walk(24 + hs, d.size());
			return found;
		}

		bool Starts(const std::string& s, std::string_view p) { return s.starts_with(p); }
		bool Ends(const std::string& s, std::string_view p) { return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }

		std::vector<std::string> Split(const std::string& s)
		{
			std::vector<std::string> out;
			std::string cur;
			for (char c : s) {
				if (c == '_') {
					if (!cur.empty()) out.push_back(cur);
					cur.clear();
				} else cur += c;
			}
			if (!cur.empty()) out.push_back(cur);
			return out;
		}

		// "<slot>_<variant>" | "<variant>" (slot wood) | "" -> slot/variant
		void VariantSpec(const std::vector<std::string>& tok, std::size_t from, Group& g)
		{
			if (tok.size() <= from) return;
			if (tok.size() == from + 1) {
				g.slot = "wood";
				g.variant = NormVariant(tok[from]);
				return;
			}
			g.slot = tok[from];
			std::string v;
			for (std::size_t i = from + 1; i < tok.size(); ++i) v += (v.empty() ? "" : "_") + tok[i];
			g.variant = NormVariant(v);
		}

		std::vector<RE::FormID> RefsOf(const Rec& r)
		{
			if (std::memcmp(r.sig, "FLST", 4) == 0) return r.members;
			return r.id ? std::vector<RE::FormID>{ r.id } : std::vector<RE::FormID>{};
		}

		// 15.12.2026: pulls one stage condition token (kstage2, kuntil3, kshell1, hstage2, huntil3, hshell2) out of a token list
		void TakeCond(std::vector<std::string>& tok, Group& g)
		{
			if (auto nd = std::ranges::find(tok, std::string("need")); nd != tok.end()) {   // ..._Need_<upgrade id> (always the last part)
				for (auto it = nd + 1; it != tok.end(); ++it) g.needItem += (g.needItem.empty() ? "" : "_") + *it;
				tok.erase(nd, tok.end());
			}
			for (auto it = tok.begin(); it != tok.end(); ++it) {
				const std::string& t = *it;
				if (t.size() < 6 || (t[0] != 'k' && t[0] != 'h')) continue;
				std::string rest = t.substr(1);
				Kind k;
				std::size_t n;
				if (rest.starts_with("stage")) k = Kind::kStage, n = 5;
				else if (rest.starts_with("until")) k = Kind::kUntil, n = 5;
				else if (rest.starts_with("shell")) k = Kind::kShell, n = 5;
				else continue;
				if (rest.size() <= n || !std::all_of(rest.begin() + n, rest.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; })) continue;
				g.condKind = k;
				g.condStage = std::atoi(rest.c_str() + n);
				g.condKitchen = t[0] == 'k';
				tok.erase(it);
				return;
			}
		}

		// parses one EditorID into a group; false if it is not a group name
		std::vector<RE::FormID> g_retired;   // refs of retired table places (always disabled)
		bool ParseGroup(const std::string& e, const Catalog& cat, Group& g)
		{
			std::string body;
			if (Ends(e, "_parent")) body = e.substr(0, e.size() - 7);
			else if (Ends(e, "_list")) body = e.substr(0, e.size() - 5);
			else return false;
			auto num = [](const std::string& s, std::size_t at, std::size_t& endPos) {
				int n = 0;
				endPos = at;
				while (endPos < s.size() && std::isdigit(static_cast<unsigned char>(s[endPos]))) n = n * 10 + (s[endPos++] - '0');
				return n;
			};
			std::size_t p = 0;
			g.upper = e.find("upper") != std::string::npos;
			for (auto [pre, kind] : { std::pair{ "ee_restkstage", Kind::kStage }, std::pair{ "ee_restkuntil", Kind::kUntil }, std::pair{ "ee_restkshell", Kind::kShell },
					 std::pair{ "ee_reststage", Kind::kStage }, std::pair{ "ee_restuntil", Kind::kUntil }, std::pair{ "ee_restshell", Kind::kShell } }) {
				if (!Starts(body, pre)) continue;
				g.kind = kind;
				g.kitchen = std::strlen(pre) == 13;  // ee_restk...
				g.stage = num(body, std::strlen(pre), p);
				if (g.stage < 1 || g.stage > 99) return false;
				auto tok = Split(body.substr(p));
				std::erase(tok, "upper");
				VariantSpec(tok, 0, g);
				return true;
			}
			if (Starts(body, "ee_restslot_")) {
				// EE_RestSlot_<stage>_<SlotId>_<furnishType>[_<wood> | _<designSlot>_<variant>]
				auto tok = Split(body.substr(12));
				TakeCond(tok, g);
				if (tok.size() < 3) return false;
				g.kind = Kind::kSlot;
				g.stage = std::atoi(tok[0].c_str());
				if (g.stage < 1) return false;
				g.slotId = tok[1];
				for (std::size_t n = tok.size(); n >= 3; --n) {
					std::string id;
					for (std::size_t i = 2; i < n; ++i) id += (i > 2 ? "_" : "") + tok[i];
					auto u = cat.FindUpgrade(id);
					if (u || n == 3) {
						if (!u) {  // unknown type: first token is the type, rest = wood / design
							g.furnish = tok[2];
							VariantSpec(tok, 3, g);
						} else {
							g.furnish = id;
							VariantSpec(tok, n, g);
						}
						return true;
					}
				}
				return false;
			}
			if (Starts(body, "ee_restitem_") || Starts(body, "ee_restupg_")) {
				auto tok = Split(body.substr(Starts(body, "ee_restitem_") ? 12 : 11));
				TakeCond(tok, g);
				// longest prefix of tokens that is a known upgrade id ("dining_table_3", "station_oven")
				for (std::size_t n = tok.size(); n >= 1; --n) {
					std::string id;
					for (std::size_t i = 0; i < n; ++i) id += (i ? "_" : "") + tok[i];
					if (cat.FindUpgrade(id)) {
						g.kind = Kind::kItem;
						g.item = id;
						std::vector<std::string> rest(tok.begin() + n, tok.end());
						std::erase(rest, "upper");
						VariantSpec(rest, 0, g);
						return true;
					}
				}
				logger::warn("restaurant: {} names no known upgrade id - ignored", e);
				return false;
			}
			if (Starts(body, "ee_restfill_")) {   // EE_RestFill_<store>_<pct>: pantry wood ore stone ice cold dishes crockery sink
				auto tok = Split(body.substr(12));
				if (tok.size() < 2) return false;
				g.kind = Kind::kFill;
				g.item = tok[0];
				g.stage = std::atoi(tok[1].c_str());
				return g.stage >= 0 && g.stage <= 100;
			}
			if (Starts(body, "ee_resttier_")) {   // EE_RestTier_<family>_<n>[_<cond>][_<slot>_<variant>]
				auto tok = Split(body.substr(12));
				TakeCond(tok, g);
				std::size_t i = 1;
				while (i < tok.size() && !std::all_of(tok[i].begin(), tok[i].end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; })) ++i;
				if (i >= tok.size()) return false;
				g.kind = Kind::kTier;
				for (std::size_t j = 0; j < i; ++j) g.item += (j ? "_" : "") + tok[j];
				g.stage = std::atoi(tok[i].c_str());
				VariantSpec(tok, i + 1, g);
				return true;
			}
			if (Starts(body, "ee_design_")) {
				auto tok = Split(body.substr(10));
				TakeCond(tok, g);
				if (tok.size() < 2) return false;
				g.kind = Kind::kDesign;
				VariantSpec(tok, 0, g);
				return true;
			}
			if (Starts(body, "ee_restwood_") || Starts(body, "ee_reststyle_")) {  // generated test sandbox
				g.kind = Kind::kDesign;
				g.slot = Starts(body, "ee_restwood_") ? "wood" : "style";
				g.variant = NormVariant(body.substr(Starts(body, "ee_restwood_") ? 12 : 13));
				return !g.variant.empty();
			}
			return false;
		}

		// "stage:2", "stage:2:wood:red", "item:dining_table_3:red", "design:walls:red", "shell:1"
		bool ParseSpec(const std::string& spec, Group& g)
		{
			std::vector<std::string> t;
			std::string cur;
			for (char c : Lower(spec)) {
				if (c == ':') {
					t.push_back(cur);
					cur.clear();
				} else cur += c;
			}
			t.push_back(cur);
			if (t.size() < 2) return false;
			std::size_t next = 2;
			if (t[0] == "slot") {  // slot:<stage>:<slotId>:<type>[:<wood> | :<designSlot>:<variant>]
				if (t.size() < 4) return false;
				g.kind = Kind::kSlot;
				g.stage = std::atoi(t[1].c_str());
				g.slotId = t[2];
				g.furnish = t[3];
				next = 4;
			} else if (t[0] == "stage" || t[0] == "shell" || t[0] == "until") {
				g.kind = t[0] == "stage" ? Kind::kStage : t[0] == "shell" ? Kind::kShell : Kind::kUntil;
				g.stage = std::atoi(t[1].c_str());
				if (g.stage < 1) return false;
			} else if (t[0] == "item") {
				g.kind = Kind::kItem;
				g.item = t[1];
			} else if (t[0] == "design") {
				g.kind = Kind::kDesign;
				next = 1;
			} else return false;
			if (t.size() == next + 1) {
				g.slot = "wood";
				g.variant = NormVariant(t[next]);
			} else if (t.size() >= next + 2) {
				g.slot = t[next];
				g.variant = NormVariant(t[next + 1]);
			}
			return g.kind != Kind::kDesign || !g.variant.empty();
		}

		std::string Suffix(const std::string& e, std::initializer_list<std::string_view> prefixes)
		{
			for (auto p : prefixes)
				if (Starts(e, p)) return e.substr(p.size());
			return {};
		}
	}

	std::string NormVariant(std::string v)
	{
		v = Lower(v);
		if (v.starts_with("wood_")) v = v.substr(5);
		if (v == "dark" || v == "dunmer") return "darkelf";
		if (v == "pine" || v == "default" || v == "standard") return "normal";
		if (v == "elf" || v == "elfwood" || v == "birch") return "elven";
		if (v == "oak" || v == "ancientoak") return "ancient";
		if (v == "moonwood") return "moon";
		if (v == "redwood") return "red";
		return v;
	}

	const Info& Get() { return g_info; }

	RE::TESObjectREFR* Ref(RE::FormID id)
	{
		if (!id) return nullptr;
		auto f = RE::TESForm::LookupByID(id);
		return f ? f->AsReference() : nullptr;
	}

	void Discover(const json& s, const Catalog& catRef)
	{
		g_info = Info{};
		g_recs.clear();
		g_seats.clear();
		auto* cat = &catRef;
		std::vector<std::string> plugins{ "deliciousinskyrim.esp" };
		if (auto it = s.find("plugins"); it != s.end() && it->is_array()) {
			plugins.clear();
			for (auto& p : *it)
				if (p.is_string()) plugins.push_back(p.get<std::string>());
		}
		int skipped = 0, total = 0;
		for (auto& p : plugins) {
			int n = ReadPlugin(p, skipped);
			if (n < 0) logger::warn("restaurant: plugin {} not readable", p);
			else {
				total += n;
				g_info.plugins.push_back(p);
			}
		}
		if (skipped) logger::warn("restaurant: {} compressed REFR/FLST record(s) skipped (save the plugin uncompressed if names are missing)", skipped);

		auto byName = [&](const char* e) -> RE::FormID {
			auto it = g_recs.find(e);
			return it != g_recs.end() ? it->second.id : 0;
		};
		auto spec = [&](const char* key, const char* def) -> RE::FormID {
			std::string v = s.contains(key) && s[key].is_string() ? s[key].get<std::string>() : def;
			if (v.empty()) return 0;
			if (auto id = byName(Lower(v).c_str())) return id;
			auto f = Config::ParseFormSpec(v);
			return f ? f->GetFormID() : 0;
		};
		g_info.entry = spec("guestEntry", "EE_RestGuestEntryMarker");
		g_info.exit = spec("guestExit", "EE_RestGuestExitMarker");
		if (!g_info.exit) g_info.exit = g_info.entry;
		g_info.cashBox = spec("cashBox", "EE_RestCashBox");
		g_info.cell = spec("cell", "");

		// ---- groups from names
		g_retired.clear();
		for (auto& [e, r] : g_recs) {
			// 16.12.2026 (user: free middle aisle from the door): retired table places EEKC_RestSlot_* stay hidden for good
			if (Starts(e, "eekc_restslot_")) {
				for (auto id : RefsOf(r)) g_retired.push_back(id);
				continue;
			}
			Group g;
			if (!ParseGroup(e, *cat, g)) continue;
			g.source = e;
			g.refs = RefsOf(r);
			if (g.refs.empty()) continue;
			g_info.groups.push_back(std::move(g));
		}
		// ---- groups from settings ("groups": {"<EditorID or 0xID~Plugin>": "stage:2:red"})
		if (auto it = s.find("groups"); it != s.end() && it->is_object()) {
			for (auto& [k, v] : it->items()) {
				if (!v.is_string()) continue;
				Group g;
				if (!ParseSpec(v.get<std::string>(), g)) {
					logger::warn("restaurant: settings group '{}' -> '{}' not understood", k, v.get<std::string>());
					continue;
				}
				auto rit = g_recs.find(Lower(k));
				if (rit != g_recs.end()) g.refs = RefsOf(rit->second);
				else if (auto f = Config::ParseFormSpec(k)) g.refs = { f->GetFormID() };
				if (g.refs.empty()) {
					logger::warn("restaurant: settings group '{}' not found", k);
					continue;
				}
				g.source = k;
				g_info.groups.push_back(std::move(g));
			}
		}
		for (auto& g : g_info.groups) {
			if (!g.variant.empty()) g_info.slots[g.slot].insert(g.variant);
			if (g.kind == Kind::kStage || g.kind == Kind::kShell || g.kind == Kind::kUntil) {
				auto& m = g.kitchen ? g_info.maxKitchenStage : g_info.maxStage;
				m = (std::max)(m, g.stage);
			}
			if (g.condKind == Kind::kStage || g.condKind == Kind::kShell || g.condKind == Kind::kUntil) {
				auto& m = g.condKitchen ? g_info.maxKitchenStage : g_info.maxStage;
				m = (std::max)(m, g.condStage);
			}
			if (g.kind == Kind::kSlot) {
				auto& si = g_info.tableSlots[g.slotId];
				si.stage = g.stage;
				si.upper = si.upper || g.upper;
				si.deco = g.slotId.starts_with("d");
				// 17.12.2026 (user: "vor der Tuer darf immer nur ein Einzeltisch sein, also auf der linken Seite ... damit auch der
				// Durchgang frei bleibt"): T05 stands left of the free door area - only the small table, never the long bench table
				if (g.slotId == "T05" && g.furnish != "table_square" && g.furnish != "table_start" && g.furnish != "table_small") continue;
				si.variants.insert(g.furnish);
			}
		}

		// ---- seats and plates
		std::set<RE::FormID> seen;
		std::map<std::string, std::vector<RE::FormID>> plateLists;  // suffix -> plates in order
		std::map<std::string, RE::FormID> plateRefs;               // suffix -> plate
		for (auto& [e, r] : g_recs) {
			bool isList = std::memcmp(r.sig, "FLST", 4) == 0;
			if (isList && Starts(e, "ee_plates")) plateLists[e.substr(9)] = r.members;
			else if (!isList) {
				auto sfx = Suffix(e, { "ee_restplate", "ee_plate" });
				if (!sfx.empty()) plateRefs[sfx] = r.id;
			}
		}
		auto addSeat = [&](RE::FormID id, RE::FormID plate, bool staff, const std::string& label) {
			if (!id || !seen.insert(id).second) return;
			g_info.namedSeats.push_back({ id, 0, plate, 0, staff, label });
		};
		for (auto& [e, r] : g_recs) {
			if (std::memcmp(r.sig, "FLST", 4) != 0 || !Starts(e, "ee_seats")) continue;
			std::string sfx = e.substr(8);
			bool staff = e.find("upper") != std::string::npos || e.find("staff") != std::string::npos;
			auto& plates = plateLists[sfx];
			for (std::size_t i = 0; i < r.members.size(); ++i)
				addSeat(r.members[i], i < plates.size() ? plates[i] : 0, staff, std::format("{} #{}", sfx.empty() ? "seat" : sfx, i + 1));
		}
		for (auto& [e, r] : g_recs) {
			if (std::memcmp(r.sig, "FLST", 4) == 0) continue;
			auto sfx = Suffix(e, { "ee_restseat", "ee_seat" });
			if (sfx.empty() || Starts(e, "ee_seats")) continue;
			bool staff = e.find("upper") != std::string::npos || e.find("staff") != std::string::npos;
			auto pit = plateRefs.find(sfx);
			addSeat(r.id, pit != plateRefs.end() ? pit->second : 0, staff, sfx);
		}
		// fill missing plates of FLST seats from same-named plate refs (EE_RestSeat01A <-> EE_RestPlate01A)
		for (auto& [e, r] : g_recs) {
			auto sfx = Suffix(e, { "ee_restseat", "ee_seat" });
			if (sfx.empty() || Starts(e, "ee_seats")) continue;
			auto pit = plateRefs.find(sfx);
			if (pit == plateRefs.end()) continue;
			for (auto& st : g_info.namedSeats)
				if (st.chair == r.id && !st.plate) st.plate = pit->second;
		}

		// ---- markers and activators
		for (auto& [e, r] : g_recs) {
			if (std::memcmp(r.sig, "FLST", 4) == 0 || !r.id) continue;
			if (Starts(e, "ee_restguestwaitmarker")) g_info.wait.push_back(r.id);
			else if (Starts(e, "ee_restledger")) g_info.ledgers.insert(r.id);
			else if (Starts(e, "ee_restservingpass")) g_info.passes.insert(r.id);
			else if (Starts(e, "ee_restmenuboard")) g_info.boards.insert(r.id);
			else if (Starts(e, "ee_restbarsink")) g_info.barSinks.insert(r.id);   // 14.12.2026 cups
			else if (Starts(e, "ee_restsink")) g_info.sinks.insert(r.id);
			else if (Starts(e, "ee_restarchitect")) g_info.architects.insert(r.id);
			else if (Starts(e, "ee_restcellararchitect")) g_info.cellarArchitects.insert(r.id);   // 14.12.2026 architect's table in the cellar
			else if (Starts(e, "ee_restdesign")) g_info.designs.insert(r.id);             // 14.12.2026 design table (designs + decorations)
			else if (Starts(e, "ee_restsupplier")) g_info.suppliers.insert(r.id);         // drinks delivery by the cellar door
			else if (Starts(e, "ee_restplating")) g_info.platings.insert(r.id);
			else if (Starts(e, "ee_restwarmtable")) g_info.warmTables.insert(r.id);
			else if (Starts(e, "ee_resticecellar")) g_info.iceCellars.insert(r.id);
			else if (Starts(e, "ee_restwatercask")) g_info.waterCasks.insert(r.id);   // 14.12.2026 water cask (pour the bucket)
		}
		// 15.12.2026 working stations and their fire parents: EE_RestGrill_K1_1 <-> EE_RestFire_grill_K1_1 (also hearth, oven, warmtable)
		for (auto [pre, kind, station] : { std::tuple{ "ee_restgrill_", "grill", "grill" }, std::tuple{ "ee_resthearth_", "hearth", "hearth" },
				 std::tuple{ "ee_restoven_", "oven", "oven" }, std::tuple{ "ee_restwarmtable_", "warmtable", "warm" } }) {
			std::vector<std::pair<std::string, std::pair<RE::FormID, RE::FormID>>> found;
			for (auto& [e, r] : g_recs) {
				if (std::memcmp(r.sig, "FLST", 4) == 0 || !r.id || !Starts(e, pre)) continue;
				auto sfx = e.substr(std::strlen(pre));
				auto f = g_recs.find(std::string("ee_restfire_") + kind + "_" + sfx);
				if (f == g_recs.end())   // 15.12.2026 material tiers EE_RestHearth_K3_1_T2 share the fire of EE_RestHearth_K3_1
					if (auto t = sfx.rfind("_t"); t != std::string::npos && t + 2 < sfx.size() &&
						std::all_of(sfx.begin() + t + 2, sfx.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }))
						f = g_recs.find(std::string("ee_restfire_") + kind + "_" + sfx.substr(0, t));
				found.push_back({ sfx, { r.id, f != g_recs.end() ? f->second.id : 0 } });
			}
			std::ranges::sort(found);   // stable order: K<stage>_<n>
			for (auto& x : found) g_info.fires[station].push_back(x.second);
		}
		// ---- 13.12.: per kitchen stage positions. EE_RestAnchor_<TargetEditorID>_K<n> (an XMarkerHeading): from kitchen stage n on
		// the ref <TargetEditorID> stands at the anchor (the highest n <= stage wins). Stations keep one ref, the room grows behind them.
		for (auto& [e, r] : g_recs) {
			if (std::memcmp(r.sig, "FLST", 4) == 0 || !r.id || !Starts(e, "ee_restanchor_")) continue;
			auto k = e.rfind("_k");
			if (k == std::string::npos || k <= 14) continue;
			int st = std::atoi(e.c_str() + k + 2);
			if (st < 1) continue;
			auto t = g_recs.find(e.substr(14, k - 14));
			if (t == g_recs.end() || !t->second.id) {
				logger::warn("restaurant: anchor {} names no known reference", e);
				continue;
			}
			g_info.anchors.push_back({ t->second.id, r.id, st });
		}
		if (auto it = s.find("ledgers"); it != s.end() && it->is_array())
			for (auto& x : *it)
				if (x.is_string())
					if (auto f = Config::ParseFormSpec(x.get<std::string>())) g_info.ledgers.insert(f->GetFormID());

		// served plate / dish visuals (statics: nothing on a table can be taken - closed economy)
		g_info.servedPlate = byName("ee_servedplate");
		for (auto& [e, r] : g_recs)
			if (Starts(e, "ee_servedfood_") && std::memcmp(r.sig, "STAT", 4) == 0) g_info.servedFood[e.substr(14)] = r.id;
		if (!g_info.entry) g_info.problem = "no guest entry marker (EE_RestGuestEntryMarker) found";
		else if (g_info.namedSeats.empty() && g_info.groups.empty()) g_info.problem = "no seats and no groups found (chairs under EE_RestSlot_/EE_RestStage parents, or EE_Seats... lists)";
		g_info.ready = g_info.entry != 0;
		logger::info("restaurant world: {} EditorIDs in {} plugin(s) | entry {:08X} exit {:08X} cash box {:08X} | {} group(s), max stage {}, {} design slot(s), {} table/deco slot(s) | {} named seat(s) ({} with plate) | ledger {} pass {} board {}{}",
			total, g_info.plugins.size(), g_info.entry, g_info.exit, g_info.cashBox, g_info.groups.size(), g_info.maxStage, g_info.slots.size(), g_info.tableSlots.size(),
			g_info.namedSeats.size(), std::count_if(g_info.namedSeats.begin(), g_info.namedSeats.end(), [](const Seat& x) { return x.plate != 0; }),
			g_info.ledgers.size(), g_info.passes.size(), g_info.boards.size(), g_info.problem.empty() ? "" : " | PROBLEM: " + g_info.problem);
		for (auto& [slot, vars] : g_info.slots) {
			std::string v;
			for (auto& x : vars) v += (v.empty() ? "" : ", ") + x;
			logger::info("restaurant design slot '{}': {}", slot, v);
		}
	}

	bool PlayerInRestaurant()
	{
		auto pc = RE::PlayerCharacter::GetSingleton();
		auto cell = pc ? pc->GetParentCell() : nullptr;
		if (!cell) return false;
		if (g_info.cell) return cell->GetFormID() == g_info.cell;
		auto e = Ref(g_info.entry);
		return e && e->GetParentCell() == cell;
	}

	bool GroupOn(const Group& g, const Wanted& w)
	{
		bool on = false;
		int  fam = g.kitchen ? w.kitchenStage : w.houseStage;
		switch (g.kind) {
		case Kind::kStage: on = g.stage <= fam; break;
		case Kind::kUntil: on = fam < g.stage; break;
		case Kind::kShell: on = g.stage == (std::min)(fam, (std::max)(1, g.kitchen ? g_info.maxKitchenStage : g_info.maxStage)); break;
		case Kind::kItem: on = w.owned && w.owned->contains(g.item); break;
		case Kind::kSlot:
			{
				on = g.stage <= w.houseStage;
				if (on && w.slotChoice) {
					auto it = w.slotChoice->find(g.slotId);
					on = it != w.slotChoice->end() && it->second == g.furnish;
				} else on = false;
				break;
			}
		case Kind::kDesign: on = true; break;
		case Kind::kTier:
			{
				int best = 0;
				if (w.owned)
					for (auto& u : *w.owned)
						if (u.size() > g.item.size() + 1 && u.starts_with(g.item) && u[g.item.size()] == '_') {
							auto t = u.substr(g.item.size() + 1);
							if (!t.empty() && std::all_of(t.begin(), t.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }))
								best = (std::max)(best, std::atoi(t.c_str()));
						}
				on = best == g.stage;
				break;
			}
		case Kind::kFill:
			{
				int pct = 0;
				if (w.fill)
					if (auto it = w.fill->find(g.item); it != w.fill->end()) pct = it->second;
				on = g.stage == 0 ? pct > 0 : pct >= g.stage;
				break;
			}
		}
		if (on && !g.needItem.empty()) on = w.owned && w.owned->contains(g.needItem);
		if (on && g.condKind != Kind::kDesign) {   // 15.12.2026 extra stage condition
			int f = g.condKitchen ? w.kitchenStage : w.houseStage;
			int mx = (std::max)(1, g.condKitchen ? g_info.maxKitchenStage : g_info.maxStage);
			switch (g.condKind) {
			case Kind::kStage: on = g.condStage <= f; break;
			case Kind::kUntil: on = f < g.condStage; break;
			case Kind::kShell: on = g.condStage == (std::min)(f, mx); break;
			default: break;
			}
		}
		if (on && !g.variant.empty()) {
			if (!w.design) return false;
			auto it = w.design->find(g.slot);
			on = it != w.design->end() && it->second == g.variant;
		}
		return on;
	}

	namespace
	{
		std::string ModelOf(RE::TESObjectREFR* r)
		{
			auto b = r ? r->GetBaseObject() : nullptr;
			auto m = b ? b->As<RE::TESModel>() : nullptr;
			return m && m->GetModel() ? Lower(m->GetModel()) : std::string{};
		}

		// enable-state children of a parent marker (chained parents up to depth 3)
		void Children(RE::TESObjectREFR* parent, std::vector<RE::TESObjectREFR*>& out, int depth)
		{
			if (!parent || depth > 3) return;
			auto x = parent->extraList.GetByType<RE::ExtraEnableStateChildren>();
			if (!x) return;
			for (auto& h : x->children) {
				auto c = h.get();
				if (!c) continue;
				out.push_back(c.get());
				Children(c.get(), out, depth + 1);
			}
		}

		int SitMarkers(RE::TESObjectREFR* r)
		{
			auto f = r && r->GetBaseObject() ? r->GetBaseObject()->As<RE::TESFurniture>() : nullptr;
			if (!f) return 0;
			auto flags = f->furnFlags.underlying();
			if (!(flags & static_cast<std::uint32_t>(RE::TESFurniture::ActiveMarker::kCanSit))) return 0;
			if (flags & static_cast<std::uint32_t>(RE::TESFurniture::ActiveMarker::kCanSleep)) return 0;
			if (f->workBenchData.benchType.get() != RE::TESFurniture::WorkBenchData::BenchType::kNone) return 0;
			int n = 0;
			for (int i = 0; i < 24; ++i)
				if (flags & (1u << i)) ++n;
			return (std::max)(1, (std::min)(n, 6));
		}
	}

	const std::vector<Seat>& Seats() { return g_seats; }

	// 15.12.2026 (user): our guest chairs are for the guests - no "Sit" prompt and no sitting for the player.
	// NPCs (guest packages, SitNow fallback) are not affected: only the player activator is refused.
	namespace
	{
		std::set<RE::FormID>              g_guestChairs;   // every chair that was ever a seat (game thread)
		std::map<RE::FormID, std::string> g_tableNames;    // table ref -> "Table N" (current numbering)
		bool IsGuestChair(const RE::TESObjectREFR* r) { return r && g_guestChairs.contains(r->GetFormID()); }
		const std::string* TableName(const RE::TESObjectREFR* r)
		{
			if (!r) return nullptr;
			auto it = g_tableNames.find(r->GetFormID());
			return it == g_tableNames.end() ? nullptr : &it->second;
		}
		struct ChairText
		{
			static bool Thunk(RE::TESFurniture* self, RE::TESObjectREFR* ref, RE::BSString& dst)
			{
				// a table with benches (one furniture) names its table; plain guest chairs/benches show nothing
				if (auto n = TableName(ref)) {
					dst = n->c_str();
					return true;
				}
				if (IsGuestChair(ref)) return false;
				return func(self, ref, dst);
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};
		struct ChairUse
		{
			static bool Thunk(RE::TESFurniture* self, RE::TESObjectREFR* ref, RE::TESObjectREFR* act, std::uint8_t a3, RE::TESBoundObject* obj, std::int32_t cnt)
			{
				if (act && act->IsPlayerRef() && IsGuestChair(ref)) return false;
				return func(self, ref, act, a3, obj, cnt);
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};
		struct TableText   // square / stone tables are activators (ESP): only the name, nothing to activate
		{
			static bool Thunk(RE::TESObjectACTI* self, RE::TESObjectREFR* ref, RE::BSString& dst)
			{
				if (auto n = TableName(ref)) {
					dst = n->c_str();
					return true;
				}
				return func(self, ref, dst);
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};
		struct TableUse
		{
			static bool Thunk(RE::TESObjectACTI* self, RE::TESObjectREFR* ref, RE::TESObjectREFR* act, std::uint8_t a3, RE::TESBoundObject* obj, std::int32_t cnt)
			{
				if (act && act->IsPlayerRef() && TableName(ref)) return false;
				return func(self, ref, act, a3, obj, cnt);
			}
			static inline REL::Relocation<decltype(Thunk)> func;
		};
		void InstallChairHooks()
		{
			static bool done = false;
			if (done) return;
			done = true;
			REL::Relocation<std::uintptr_t> vt{ RE::VTABLE_TESFurniture[0] };
			ChairText::func = vt.write_vfunc(0x4C, ChairText::Thunk);
			ChairUse::func = vt.write_vfunc(0x37, ChairUse::Thunk);
			REL::Relocation<std::uintptr_t> va{ RE::VTABLE_TESObjectACTI[0] };
			TableText::func = va.write_vfunc(0x4C, TableText::Thunk);
			TableUse::func = va.write_vfunc(0x37, TableUse::Thunk);
			logger::info("restaurant: guest chair hooks installed (no player prompt / sitting)");
		}
	}

	void RefreshSeats(const Wanted& w)
	{
		std::vector<Seat> seats;
		std::set<RE::FormID> seen;
		std::vector<std::pair<RE::TESObjectREFR*, const Group*>> pieces;
		for (auto& g : g_info.groups) {
			if (!GroupOn(g, w)) continue;
			for (auto id : g.refs) {
				auto r = Ref(id);
				if (!r) continue;
				pieces.emplace_back(r, &g);  // FormList members can be the furniture itself
				std::vector<RE::TESObjectREFR*> kids;
				Children(r, kids, 0);
				for (auto k : kids) pieces.emplace_back(k, &g);
			}
		}
		std::vector<RE::TESObjectREFR*> tables;
		for (auto& [r, g] : pieces)
			if (!r->IsDisabled()) {
				auto m = ModelOf(r);  // tables and bar counters carry plates (not barrels/stools)
				if (m.find("table") != std::string::npos ||
					((m.find("bar") != std::string::npos || m.find("counter") != std::string::npos) && m.find("barrel") == std::string::npos && m.find("stool") == std::string::npos))
					tables.push_back(r);
			}
		for (auto& [r, g] : pieces) {
			if (r->IsDisabled() || seen.contains(r->GetFormID())) continue;
			int n = SitMarkers(r);
			if (n <= 0) continue;
			seen.insert(r->GetFormID());
			RE::TESObjectREFR* best = nullptr;
			float bestD = 260.0f;
			for (auto t : tables) {
				float d = t->GetPosition().GetDistance(r->GetPosition());
				if (d < bestD) bestD = d, best = t;
			}
			// 15.12.2026 (user): "Table 1", not "Table t01" (slot digits; other seats are numbered per table below)
			std::string label = g->kind == Kind::kSlot ? "#" + g->slotId : g->kind == Kind::kItem ? g->item : std::format("Stage {}", g->stage);
			for (int i = 0; i < n; ++i)
				seats.push_back({ r->GetFormID(), i, 0, best ? best->GetFormID() : 0, g->upper, label });
		}
		// named / listed seats (EE_Seats... FormLists, EE_Seat... refs) that are not under an active group already
		int named = 0;
		for (auto& s : g_info.namedSeats) {
			auto r = Ref(s.chair);
			if (!r || r->IsDisabled() || !seen.insert(s.chair).second) continue;
			int n = (std::max)(1, SitMarkers(r));
			RE::TESObjectREFR* best = nullptr;
			float bestD = 260.0f;
			for (auto t : tables) {
				float d = t->GetPosition().GetDistance(r->GetPosition());
				if (d < bestD) bestD = d, best = t;
			}
			for (int i = 0; i < n; ++i) {
				Seat x = s;
				x.marker = i;
				if (!x.table && best) x.table = best->GetFormID();
				seats.push_back(x);
			}
			++named;
		}
		if (seats.size() != g_seats.size())
			logger::info("restaurant world: {} seat(s) usable ({} from listed seats, {} pieces under active groups, {} listed in total)", seats.size(), named,
				pieces.size(), g_info.namedSeats.size());
		{   // 15.12.2026 (user): tables are numbered 1..N without gaps over the tables that stand NOW (slot order first, then the
			// other seats by their physical table) - one table = one number, however many guests sit there
			std::vector<std::string> keys;
			auto key = [](const Seat& x) { return x.label.starts_with("#") ? x.label : std::format("~{:08X}", x.table ? x.table : x.chair); };
			for (auto& x : seats)
				if (auto k = key(x); std::find(keys.begin(), keys.end(), k) == keys.end()) keys.push_back(k);
			std::sort(keys.begin(), keys.end());   // "#t01".."#t10" before "~..." (ASCII)
			std::map<std::string, std::string> name;
			for (std::size_t i = 0; i < keys.size(); ++i) name[keys[i]] = std::format("Table {}", i + 1);
			for (auto& x : seats) x.label = name[key(x)];
		}
		InstallChairHooks();
		g_tableNames.clear();
		for (auto& x : seats) {
			g_guestChairs.insert(x.chair);
			if (x.table) g_tableNames[x.table] = x.label;
		}
		for (auto& x : seats)   // table with benches: the furniture itself is the table
			if (!x.table)
				if (auto r = Ref(x.chair); r && ModelOf(r).find("table") != std::string::npos) g_tableNames[x.chair] = x.label;
		g_seats = std::move(seats);
	}

	int Apply(const Wanted& w)
	{
		int changed = 0, missing = 0;
		std::unordered_map<RE::FormID, bool> want;  // a ref in several groups: visible if any group wants it
		for (auto& g : g_info.groups) {
			bool on = GroupOn(g, w);
			for (auto id : g.refs) {
				auto [it, fresh] = want.try_emplace(id, on);
				if (!fresh) it->second = it->second || on;
			}
		}
		for (auto id : g_retired) want[id] = false;
		for (auto& [id, on] : want) {
			auto r = Ref(id);
			if (!r) {
				++missing;
				continue;
			}
			if (on && r->IsDisabled()) {
				r->Enable(false);
				++changed;
			} else if (!on && !r->IsDisabled()) {
				r->Disable();
				++changed;
			}
		}
		// anchors: move every anchored ref to the anchor of the highest kitchen stage <= the current one
		std::unordered_map<RE::FormID, const Info::Anchor*> pick;
		for (auto& a : g_info.anchors) {
			if (a.stage > w.kitchenStage) continue;
			auto& cur = pick[a.target];
			if (!cur || a.stage > cur->stage) cur = &a;
		}
		int moved = 0;
		for (auto& [t, a] : pick) {
			auto r = Ref(t);
			auto m = Ref(a->anchor);
			if (!r || !m) continue;
			auto to = m->GetPosition();
			if (r->GetPosition().GetDistance(to) < 1.0f && std::abs(r->GetAngleZ() - m->GetAngleZ()) < 0.01f) continue;
			r->SetPosition(to);
			r->SetAngle({ r->GetAngleX(), r->GetAngleY(), m->GetAngleZ() });
			++moved;
		}
		if (changed || missing || moved) logger::info("restaurant world: applied stage {} / kitchen {} - {} ref(s) switched, {} moved to anchors, {} not loaded", w.houseStage, w.kitchenStage, changed, moved, missing);
		RefreshSeats(w);
		return changed;
	}
}
