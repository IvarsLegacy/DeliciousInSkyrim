// Delicious in Skyrim - visible carrying (see carry.h)
#include "carry.h"

#include "uisettings.h"

namespace DIS::Carry
{
	// 16.12.2026 (user): optional "food vanishes at the pass and appears on the table" - nothing is attached, no pose plays
	bool Hidden() { return UISettings::Get().serveStyle == 1; }

	namespace
	{
		struct Held
		{
			RE::ObjectRefHandle who;
			std::string         slot;
			RE::NiPoint3        good{};          // 16.12.: last good set position relative to the body (body yaw frame)
			bool                hasGood{ false };
			RE::NiPoint3        up{ 0.0f, 0.0f, 1.0f };   // 16.12. (Griff): tray normal in body space, follows the platter tilt
			float               trayScale{ 1.0f };
			bool                gripLogged{ false };
			std::chrono::steady_clock::time_point since{};
			std::chrono::steady_clock::time_point repose{};
		};
		std::vector<Held> g_held;
		bool               g_offKnown = false;
		RE::NiPoint3       g_off{};   // tray centre relative to the right hand (learned from the vanilla platter once)
		void Remember(RE::Actor* a, const char* slot)
		{
			auto h = a->CreateRefHandle();
			for (auto& x : g_held) if (x.who == h && x.slot == slot) return;
			g_held.push_back({ h, slot });
		}
		RE::NiMatrix3 Rot(const RE::NiPoint3& d)
		{
			constexpr float k = 3.14159265f / 180.0f;
			RE::NiMatrix3 m;
			m.SetEulerAnglesXYZ(d.x * k, d.y * k, d.z * k);
			return m;
		}
		// 15.12.2026 crash 21:20:59: CreateDeepCopy dies on havok (bhk) blocks -> only our collision-free carry copies
		// (Claude-Delicious meshes-src/carry/make_carry_meshes.py: Delicious\Dishes\Carry\<name>.nif) are ever loaded
		std::string CarryPath(const std::string& model)
		{
			std::string m = model;
			for (auto& c : m) if (c == '/') c = '\\';
			auto low = m;
			for (auto& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			if (low.starts_with("meshes\\")) { m = m.substr(7); low = low.substr(7); }
			if (!low.starts_with("delicious\\dishes\\")) return {};
			auto slash = m.find_last_of('\\');
			return "Delicious\\Dishes\\Carry\\" + m.substr(slash + 1);
		}
		RE::NiNode* Load(const std::string& model0)
		{
			auto model = CarryPath(model0);
			if (model.empty()) { logger::warn("carry: {} is not a dish model - not attached", model0); return nullptr; }
			RE::BSModelDB::DBTraits::ArgsType args{};
			for (auto path : { model, "Meshes\\" + model }) {
				RE::NiPointer<RE::NiNode> m;
				auto err = RE::BSModelDB::Demand(path.c_str(), m, args);
				if (err != RE::BSResource::ErrorCode::kNone || !m) continue;
				RE::NiPointer<RE::NiObject> c;
				m->CreateDeepCopy(c);
				if (auto n = c ? c->AsNode() : nullptr) {
					n->IncRefCount();   // owned by the parent after AttachChild (the smart pointer releases its own reference below)
					return n;
				}
			}
			logger::warn("carry: model {} not loaded", model);
			return nullptr;
		}
	}

	std::string ModelOf(RE::TESForm* base)
	{
		auto m = base ? base->As<RE::TESModel>() : nullptr;
		return m && m->GetModel() ? std::string(m->GetModel()) : std::string();
	}

	bool Attach(RE::Actor* a, const std::string& model, const std::string& node, const Spot& spot, const char* slot)
	{
		if (Hidden()) return true;
		if (!a || model.empty()) return false;
		Detach(a, slot);
		auto root = a->Get3D(false);
		auto hand = root ? root->GetObjectByName(RE::BSFixedString(node.c_str())) : nullptr;
		auto parent = hand ? hand->AsNode() : nullptr;
		if (!parent) { logger::warn("carry: node {} not found on {}", node, a->GetDisplayFullName()); return false; }
		auto n = Load(model);
		if (!n) return false;
		n->name = slot;
		n->local.translate = spot.pos;
		n->local.rotate = Rot(spot.rotDeg);
		n->local.scale = spot.scale;
		parent->AttachChild(n, true);
		n->DecRefCount();
		RE::NiUpdateData u;
		n->Update(u);
		Remember(a, slot);
		return true;
	}

	namespace
	{
		RE::NiNode* BuildSet(const std::vector<Part>& parts, const char* slot)
		{
			auto set = RE::NiNode::Create(static_cast<std::uint16_t>(parts.size()));
			if (!set) return nullptr;
			set->name = slot;
			// 16.12. (Tablett-Test): Teller + Becher zusammen -> Teller etwas nach links, Becher rechts daneben auf dem Tablett
			// (vorher stand der Becher 19 vor dem Teller und ueberlappte ihn). Tablett-Radius ~23.
			bool hasPlate = false, hasCup = false;
			for (auto& p : parts) (p.at.x == 0.0f && p.at.y == 0.0f ? hasPlate : hasCup) = true;
			// 16.12. late (user: "ein kleines bisschen Luft dazwischen, als wuerde das drueber schweben"): the flat plate stands on a
			// foot ring, its rim is 0.6..1.3 above the tray - plate + food sink by 0.6, the cup stays
			bool flat = false;
			for (auto& p : parts) if (p.model.find("EE_Plate01_") != std::string::npos) flat = true;
			int n = 0;
			for (auto& p : parts) {
				auto m = Load(p.model);
				if (!m) continue;
				m->local.translate = p.at;
				if (hasPlate && hasCup) m->local.translate = (p.at.x == 0.0f && p.at.y == 0.0f) ? RE::NiPoint3{ -6.0f, -1.0f, 0.0f } : RE::NiPoint3{ 13.0f, 3.0f, p.at.z };
				if (flat && p.at.x == 0.0f && p.at.y == 0.0f) m->local.translate.z -= 0.6f;
				set->AttachChild(m, true);
				m->DecRefCount();
				++n;
			}
			if (!n) { set->IncRefCount(); set->DecRefCount(); return nullptr; }
			// 16.12.2026 (user: nothing vanilla in the hands): our own wooden tray under plate + cup (top surface = set origin);
			// the vanilla silver platter of the pose is hidden in TrayMount and only serves as the invisible reference
			if (auto t = Load("Delicious\\Dishes\\EE_CarryTray01.nif")) {
				t->name = "DIS_OwnTray";
				set->AttachChild(t, true);
				t->DecRefCount();
			}
			return set;
		}
	}

	bool AttachSet(RE::Actor* a, const std::vector<Part>& parts, const std::string& node, const char* slot)
	{
		if (Hidden()) return true;
		if (!a || parts.empty()) return false;
		Detach(a, slot);
		auto root = a->Get3D(false);
		auto hand = root ? root->GetObjectByName(RE::BSFixedString(node.c_str())) : nullptr;
		auto parent = hand ? hand->AsNode() : nullptr;
		if (!parent) { logger::warn("carry: node {} not found on {}", node, a->GetDisplayFullName()); return false; }
		auto set = BuildSet(parts, slot);
		if (!set) return false;
		if (g_offKnown) set->local.translate = g_off;
		parent->AttachChild(set, true);
		RE::NiUpdateData u;
		set->Update(u);
		// 16.12.2026 (user: does it work in first person?): the first-person body is its own skeleton - with the weapon
		// sheathed its arms are not drawn. A second copy hangs at the first-person root, level and low in front of the
		// player (seen when looking down, like a tray held at the stomach).
		if (a->IsPlayerRef()) {
			if (auto r1 = a->Get3D(true); r1 && r1->AsNode()) {
				std::string s1 = std::string(slot) + "_1st";
				if (auto set1 = BuildSet(parts, s1.c_str())) {
					set1->local.translate = { 0.0f, 34.0f, 92.0f };
					r1->AsNode()->AttachChild(set1, true);
					set1->Update(u);
				}
			}
		}
		Remember(a, slot);
		return true;
	}

	void Detach(RE::Actor* a, const char* slot)
	{
		if (!a) return;
		{
			auto h = a->CreateRefHandle();
			std::erase_if(g_held, [&](const Held& x) { return x.who == h && x.slot == slot; });
		}
		if (a->IsPlayerRef())
			if (auto r1 = a->Get3D(true)) {
				std::string s1 = std::string(slot) + "_1st";
				for (int i = 0; i < 4; ++i) {
					auto o = r1->GetObjectByName(RE::BSFixedString(s1.c_str()));
					if (!o || !o->parent) break;
					o->parent->DetachChild(o);
				}
			}
		auto root = a->Get3D(false);
		if (!root) return;
		for (int i = 0; i < 4; ++i) {   // all copies (also if attached twice by a race)
			auto o = root->GetObjectByName(RE::BSFixedString(slot));
			if (!o || !o->parent) break;
			o->parent->DetachChild(o);
		}
	}

	bool Pose(RE::Actor* a, const char* animEvent)
	{
		if (Hidden() && std::string_view(animEvent) != "OffsetStop") return a != nullptr;
		return a && a->NotifyAnimationGraph(RE::BSFixedString(animEvent));
	}

	std::string HideVanillaProps(RE::Actor* a, const char* slot)
	{
		// the pose props hang directly at the hand as "<Model>_Parent" (SilverPlatter01IdleCups_Parent, SilverGoblet02_Parent):
		// hidden, and our model takes the prop's place (same local transform = flat on the hand like the platter)
		std::string out;
		auto root = a ? a->Get3D(false) : nullptr;
		if (!root) return out;
		for (auto hn : { "NPC R Hand [RHnd]", "NPC L Hand [LHnd]" }) {
			auto h = root->GetObjectByName(RE::BSFixedString(hn));
			auto hand = h ? h->AsNode() : nullptr;
			if (!hand) continue;
			RE::NiAVObject* ours = nullptr;
			RE::NiAVObject* fresh = nullptr;   // a prop seen for the first time (its world position is the prop's real place)
			for (auto& c : hand->GetChildren()) {
				if (!c || !c->name.c_str()) continue;
				std::string nm = c->name.c_str();
				if (nm == slot) ours = c.get();
				else if (nm.ends_with("_Parent") && nm.find("SilverPlatter") == std::string::npos && !c->GetAppCulled()) {   // the tray stays (TrayMount)
					// the prop's geometry centre (first geometry below it) = where the platter / goblet really is
					RE::NiPoint3 at = c->world.translate;
					if (c->worldBound.radius > 0.0f) at = c->worldBound.center;
					c->SetAppCulled(true);
					out += nm + " ";
					if (!fresh) { fresh = c.get(); fresh->world.translate = at; }
				}
			}
			if (ours && fresh) {
				// our model upright in the world (plate flat, cup standing) at the prop's place, expressed relative to the hand;
				// the offset pose keeps the hand still, so this stays right while walking
				auto  hr = hand->world.rotate.Transpose();
				float hs = hand->world.scale > 0.0f ? hand->world.scale : 1.0f;
				RE::NiMatrix3 yaw;
				yaw.SetEulerAnglesXYZ(0.0f, 0.0f, -a->GetAngleZ());
				ours->local.rotate = hr * yaw;
				ours->local.translate = (hr * (fresh->world.translate - RE::NiPoint3{ 0.0f, 0.0f, 3.0f } - hand->world.translate)) / hs;   // 3 units lower: rests on the palms
				if (std::string(hn) == "NPC R Hand [RHnd]" && !g_offKnown) { g_off = ours->local.translate; g_offKnown = true; }
				ours->local.scale = 1.0f / hs;
				RE::NiUpdateData u;
				ours->Update(u);
				auto& w = ours->world.rotate.entry;
				logger::info("carry: aligned {} at prop {} - world up ({:.2f} {:.2f} {:.2f}) pos {:.0f},{:.0f},{:.0f} hand scale {:.2f}", ours->name.c_str(),
					fresh->name.c_str(), w[0][2], w[1][2], w[2][2], ours->world.translate.x, ours->world.translate.y, ours->world.translate.z, hs);
			} else if (fresh)
				logger::info("carry: prop {} hidden, our model not found at {}", fresh->name.c_str(), hn);
		}
		return out;
	}

	namespace
	{
		void Geoms(RE::NiAVObject* o, RE::NiAVObject* skip, std::vector<RE::NiAVObject*>& out)
		{
			if (!o || o == skip) return;
			if (o->AsGeometry()) { out.push_back(o); return; }
			if (auto n = o->AsNode())
				for (auto& c : n->GetChildren()) Geoms(c.get(), skip, out);
		}

		// 16.12.2026 (user: the plate floated beside the hands): the tray pose holds a real silver tray in both hands. The tray
		// stays, only the vanilla goblets on it are hidden, and our set (plate + food + cup) is put ON the tray - it moves with
		// the tray exactly like the vanilla goblets did. Returns false when no tray is there (then the set is kept level).
		// 16.12.2026 (user: "in der Vanilla ... der Daumen ist auf dem Tablett, die Finger sind drunter ... bei uns gehen die Haende
		// durch das Tablett"): the grip is measured from the finger bones in the platter's own plane every frame:
		//   surface = just below the thumb tips, tray edge = a little outside the thumb tips, tilt = the platter's normal.
		struct Grip
		{
			RE::NiPoint3 n{ 0.0f, 0.0f, 1.0f };   // world normal of the platter
			float thumbH{ 0.0f }, fingerH{ 0.0f }, thumbR{ 0.0f };
			bool  ok{ false };
		};
		bool TrayMount(RE::Actor*, RE::NiAVObject* root, RE::NiAVObject* o, RE::NiPoint3& a_top, Grip* a_grip = nullptr)
		{
			auto p = root->GetObjectByName(RE::BSFixedString("SilverPlatter01IdleCups_Parent"));
			auto prop = p ? p->AsNode() : nullptr;
			if (!prop) return false;
			if (prop->GetAppCulled()) prop->SetAppCulled(false);   // an older build hid the whole tray
			std::vector<RE::NiAVObject*> gs;
			Geoms(prop, o, gs);
			if (gs.empty()) return false;
			auto tray = *std::max_element(gs.begin(), gs.end(), [](auto x, auto y) { return x->worldBound.radius < y->worldBound.radius; });
			// 16.12.2026: the silver platter is hidden too (our wooden tray replaces it). Its centre in the prop's own space is
			// learned once while it is still visible (culled geometry may stop updating its bound); afterwards the centre comes
			// from the prop node's world transform, which keeps following the hand.
			static bool         s_cKnown = false;
			static RE::NiPoint3 s_cLocal{}, s_nLocal{ 0.0f, 0.0f, 1.0f };
			if (!s_cKnown && !tray->GetAppCulled() && tray->worldBound.radius > 1.0f) {
				float ps = prop->world.scale > 0.0f ? prop->world.scale : 1.0f;
				s_cLocal = (prop->world.rotate.Transpose() * (tray->worldBound.center - prop->world.translate)) / ps;
				// the platter's normal in prop space: test 16.12. showed its own z is NOT up (80 deg). The platter is the flattest
				// direction of its bound - taken as the axis of the platter geometry that points most nearly up while the pose
				// holds it level (learned once, in the carried pose)
				RE::NiPoint3 best{ 0.0f, 0.0f, 1.0f };
				float        bz = -1.0f;
				for (int k = 0; k < 3; ++k) {
					RE::NiPoint3 col{ tray->world.rotate.entry[0][k], tray->world.rotate.entry[1][k], tray->world.rotate.entry[2][k] };
					if (std::abs(col.z) > bz) { bz = std::abs(col.z); best = col.z < 0.0f ? col * -1.0f : col; }
				}
				s_nLocal = prop->world.rotate.Transpose() * best;
				logger::info("carry: platter normal in prop space {:.2f} {:.2f} {:.2f} (world up part {:.2f})", s_nLocal.x, s_nLocal.y, s_nLocal.z, bz);
				s_cKnown = true;
				logger::info("carry: platter centre in prop space {:.1f} {:.1f} {:.1f}", s_cLocal.x, s_cLocal.y, s_cLocal.z);
			}
			if (!s_cKnown) return false;
			std::string hidden;
			for (auto g : gs)
				if (!g->GetAppCulled()) { g->SetAppCulled(true); hidden += (g->name.c_str() ? g->name.c_str() : "?") + std::string(" "); }
			// 16.12. (Test: erstes Frontfoto nach Kamerasprung zeigte den Satz 90 Grad gekippt): der Satz haengt NICHT am Tablett
			// (das dreht mit der Handanimation, die bei Abstand seltener gerechnet wird), sondern am Koerper-Wurzelknoten, der nur
			// mit der Blickrichtung dreht. Jeden Frame wird er nur auf die Tablettmitte gesetzt -> kippt nie.
			float ps = prop->world.scale > 0.0f ? prop->world.scale : 1.0f;
			RE::NiPoint3 c = prop->world.translate + prop->world.rotate * (s_cLocal * ps);
			a_top = c + RE::NiPoint3{ 0.0f, 0.0f, 1.2f };   // Tablett ~2 dick: auf die Oberseite (fallback without finger bones)
			if (a_grip) {
				Grip g;
				g.n = prop->world.rotate * s_nLocal;
				float nl = std::sqrt(g.n.x * g.n.x + g.n.y * g.n.y + g.n.z * g.n.z);
				if (nl > 0.1f) g.n = g.n / nl;
				if (g.n.z < 0.0f) g.n = g.n * -1.0f;   // the side facing up
				auto h = [&](const RE::NiPoint3& p) { auto d = p - c; return d.x * g.n.x + d.y * g.n.y + d.z * g.n.z; };
				auto r = [&](const RE::NiPoint3& p) { auto d = p - c; float hh = h(p); auto q = d - g.n * hh; return std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z); };
				float tH = 1e9f, fH = -1e9f, tR = 0.0f;
				int   nt = 0, nf = 0;
				for (const char* nm : { "NPC L Finger02 [LF02]", "NPC R Finger02 [RF02]" })
					if (auto b = root->GetObjectByName(RE::BSFixedString(nm))) { tH = (std::min)(tH, h(b->world.translate)); tR += r(b->world.translate); ++nt; }
				for (const char* nm : { "NPC L Finger12 [LF12]", "NPC R Finger12 [RF12]", "NPC L Finger22 [LF22]", "NPC R Finger22 [RF22]", "NPC L Finger32 [LF32]", "NPC R Finger32 [RF32]" })
					if (auto b = root->GetObjectByName(RE::BSFixedString(nm))) { fH = (std::max)(fH, h(b->world.translate)); ++nf; }
				if (nt == 2 && nf >= 2) { g.thumbH = tH; g.fingerH = fH; g.thumbR = tR / 2.0f; g.ok = true; }
				*a_grip = g;
			}
			if (!hidden.empty()) logger::info("carry: {} put on the tray (tray radius {:.1f}, hidden: {})", o->name.c_str(), tray->worldBound.radius, hidden);
			return true;
		}
	}

	bool Has(RE::Actor* a, const char* slot)
	{
		if (Hidden()) return true;   // nothing is shown on purpose - callers must not re-attach every tick
		auto root = a ? a->Get3D(false) : nullptr;
		auto o = root ? root->GetObjectByName(RE::BSFixedString(slot)) : nullptr;
		return o && o->parent;
	}

	// 16.12.2026 (user: "wenn die sich drehen ... hing das Ding einfach in der Luft"): other animations (head tracking,
	// greetings, reactions) end the tray pose. The set now always hangs at the body root and is placed every frame:
	//  - pose running (platter prop there and both hands together): on the platter, and that place is remembered
	//    relative to the body (body yaw frame);
	//  - pose interrupted: at the remembered place in front of the chest (turns with the body, never floats away) and
	//    the pose is started again (at most every 0.7 s).
	// 20.12.2026 (release check): nothing of the old game may be touched while the next save loads
	void Reset() { g_held.clear(); }

	void Frame()
	{
		if (g_held.empty()) return;
		auto now = std::chrono::steady_clock::now();
		for (auto it = g_held.begin(); it != g_held.end();) {
			auto r = it->who.get();
			auto a = r ? r->As<RE::Actor>() : nullptr;
			auto root = a ? a->Get3D(false) : nullptr;
			auto o = root ? root->GetObjectByName(RE::BSFixedString(it->slot.c_str())) : nullptr;
			if (!a) { it = g_held.erase(it); continue; }
			if (!o || !o->parent) { ++it; continue; }   // 3D not loaded right now: keep the entry
			HideVanillaProps(a, it->slot.c_str());       // goblet props of other poses
			// 16.12. (user: "doppelt da, einmal in der Hand und einmal darueber"): with a true-first-person camera mod (Improved
			// Camera ...) the third-person body is drawn in first person too and already holds the set - then the extra
			// first-person copy is hidden. Vanilla first person culls the third-person body -> the copy is shown.
			if (a->IsPlayerRef())
				if (auto r1 = a->Get3D(true)) {
					std::string s1 = it->slot + "_1st";
					if (auto o1 = r1->GetObjectByName(RE::BSFixedString(s1.c_str()))) {
						auto cam = RE::PlayerCamera::GetSingleton();
						bool fp = cam && cam->IsInFirstPerson();
						bool bodyDrawn = !root->GetAppCulled();
						bool show1 = fp && !bodyDrawn;
						static int s_last = -1;
						if (int k = fp * 2 + bodyDrawn; k != s_last) { s_last = k; logger::info("carry: first person {} - third-person body drawn {} -> first-person copy {}", fp, bodyDrawn, show1); }
						if (o1->GetAppCulled() == show1) o1->SetAppCulled(!show1);
					}
				}
			auto body = root->AsNode();
			if (!body) { ++it; continue; }
			if (o->parent != body) {
				RE::NiPointer<RE::NiAVObject> keep(o);
				o->parent->DetachChild(o);
				body->AttachChild(o, true);
			}
			// 16.12. (user: "sobald die sich drehen, bleibt das Ding stehen in der Luft"): everything in the body root's OWN
			// frame - the actor's heading angle lags the turning model, the root node does not. The set is a rigid child of
			// the body: when the body turns, the set turns with it in the same frame.
			auto  lh = root->GetObjectByName(RE::BSFixedString("NPC L Hand [LHnd]"));
			auto  rh = root->GetObjectByName(RE::BSFixedString("NPC R Hand [RHnd]"));
			bool  together = lh && rh && lh->world.translate.GetDistance(rh->world.translate) < 45.0f;
			float bs = body->world.scale > 0.0f ? body->world.scale : 1.0f;
			auto  br = body->world.rotate.Transpose();
			auto  toBody = [&](const RE::NiPoint3& w) { return (br * (w - body->world.translate)) / bs; };
			RE::NiPoint3 top{};
			Grip grip;
			bool posed = TrayMount(a, root, o, top, &grip) && together;
			// our tray (EE_CarryTray01): surface at 0, bottom -1.6, rim up to +1.3 from radius 20.4 to 22.3. The thumb has to rest
			// on the surface inside the rim, the fingers under the bottom.
			// 16.12. (Tests e-g: the tilt/radius measurement was unreliable - thumb radius 28..35 on a tray of 22, tilt up to 39 deg):
			// kept simple. Position across = the platter centre (proven), height = the thumbs: the surface lies just under them.
			float wantScale = 1.0f;
			RE::NiPoint3 upW{ 0.0f, 0.0f, 1.0f };
			if (posed) {
				auto lt = root->GetObjectByName(RE::BSFixedString("NPC L Finger02 [LF02]"));
				auto rt = root->GetObjectByName(RE::BSFixedString("NPC R Finger02 [RF02]"));
				if (lt && rt) {
					float tz = 0.5f * (lt->world.translate.z + rt->world.translate.z) - 0.8f;
					if (std::abs(tz - top.z) < 10.0f) top.z = tz;   // a wild value keeps the platter height
					if (!it->gripLogged) {
						it->gripLogged = true;
						logger::info("carry: {} grip - surface under the thumbs at {:.1f} (platter top {:.1f})", a->GetDisplayFullName(), tz, top.z);
					}
				}
			}
			RE::NiPoint3 rel = toBody(top);
			// 16.12. (user: "das Tablett ... in ihrer Huefte drinne, fuer einen Moment"): while the pose blends in from hanging
			// arms the platter passes the hip. Only a place between 55 % and 90 % of the head height counts as carried.
			auto  head = root->GetObjectByName(RE::BSFixedString("NPC Head [Head]"));
			float hh = head ? toBody(head->world.translate).z : 120.0f;
			// (user 16.12.: "ganz oft laufen die mit ihren Haenden rum, aber ohne dass das Tablett drauf ist"): carried places lay at
			// 66..72 with the old lower limit 65 - widened, and after 1 s without any valid place the set is shown at a standard place
			// (Test i: 0.45 let the blend-in pose through - tray at the hip, 55 of 120, only 1..12 in front): at least half the
			// head height AND clearly in front of the body; the 1-s standard place keeps it from vanishing
			if (posed && !(rel.z > 0.5f * hh && rel.z < 0.95f * hh && rel.y > 18.0f)) posed = false;
			// the tray pose holds the hands still relative to the body: a big jump means a stale hand (animation of distant
			// actors is updated less often) or a half-blended pose - then the remembered place is used
			bool jump = posed && it->hasGood && rel.GetDistance(it->good) > 14.0f;
			if (posed && !jump) {
				auto upB = br * upW;
				if (upB.z > 0.9f) it->up = upB;   // at most ~25 degrees tilt
				it->trayScale = wantScale;
				if (!it->hasGood) logger::info("carry: {} carried place {:.0f} {:.0f} {:.0f} (head height {:.0f})", a->GetDisplayFullName(), rel.x, rel.y, rel.z, hh);
				it->good = rel;
				it->hasGood = true;
			} else if (jump) {
				it->good = it->good * 0.92f + rel * 0.08f;   // a lasting change (new pose blend) is taken over within ~0.5 s
			} else if (!Hidden() && now - it->repose > std::chrono::milliseconds(700)) {
				it->repose = now;   // pose interrupted by another animation: start it again
				a->NotifyAnimationGraph(RE::BSFixedString("OffsetCarryMQ201DrinkTray"));
			}
			// no carried place seen yet (pose still blending in): show nothing rather than a set inside the body
			if (!it->hasGood) {
				if (it->since.time_since_epoch().count() == 0) it->since = now;
				else if (now - it->since > std::chrono::milliseconds(400)) {   // test j: 1 s still showed empty hands
					it->good = { 0.0f, 30.0f, 0.62f * hh };
					it->hasGood = true;
					logger::info("carry: {} - no carried place within 1 s, standard place used", a->GetDisplayFullName());
				}
			}
			bool show = it->hasGood;
			if (o->GetAppCulled() == show) o->SetAppCulled(!show);
			{   // tilt like the platter in the hands (rotation taking z onto the measured normal; no yaw)
				auto  u = it->up;
				float ul = std::sqrt(u.x * u.x + u.y * u.y + u.z * u.z);
				RE::NiMatrix3 m;
				if (ul > 0.5f) {
					u = u / ul;
					RE::NiPoint3 ax{ -u.y, u.x, 0.0f };   // z x u
					float s = std::sqrt(ax.x * ax.x + ax.y * ax.y), cA = u.z;
					if (s > 1e-4f) {
						ax = ax / s;
						float k = 1.0f - cA, x = ax.x, y = ax.y;
						m.entry[0][0] = cA + x * x * k; m.entry[0][1] = x * y * k;      m.entry[0][2] = y * s;
						m.entry[1][0] = y * x * k;      m.entry[1][1] = cA + y * y * k; m.entry[1][2] = -x * s;
						m.entry[2][0] = -y * s;         m.entry[2][1] = x * s;          m.entry[2][2] = cA;
					}
				}
				o->local.rotate = m;
			}
			if (auto t = o->GetObjectByName(RE::BSFixedString("DIS_OwnTray")); t && std::abs(t->local.scale - it->trayScale) > 0.005f) t->local.scale = it->trayScale;
			o->local.translate = it->good;
			o->local.scale = 1.0f;
			RE::NiUpdateData u;
			o->Update(u);
			++it;
		}
	}
}
