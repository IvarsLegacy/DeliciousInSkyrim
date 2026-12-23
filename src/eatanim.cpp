// Delicious in Skyrim - guests eating from their real plate (see eatanim.h)
#include "eatanim.h"

#include <fstream>
#include <mutex>
#include <random>

namespace DIS::EatAnim
{
	namespace
	{
		struct Eater
		{
			RE::NiPoint3 plate{}, cup{};
			std::string  cutlery;
			float        t{ 0.0f };       // time in the current cycle
			float        pause{ 2.0f };   // rest after the cycle
			float        w{ 0.0f };       // IK weight (smoothed)
			int          cycle{ 0 };
			bool         attached{ false };
			bool         stopping{ false };
		};
		std::mutex                         g_lock;
		std::map<RE::FormID, Eater>        g_eat;
		std::atomic<int>                   g_count{ 0 };
		std::atomic<float>                 g_dt{ 0.016f };
		std::mt19937                       g_rng{ 1216u };
		std::atomic_bool                   g_cfgEnabled{ false };
		std::map<std::uint64_t, std::pair<RE::NiMatrix3, RE::NiMatrix3>> g_fingerBase;   // per actor+joint: base pose, our last write

		// tuning (EatAnim.json)
		struct Cfg
		{
			float reach = 0.8f, toMouth = 1.1f, atMouth = 0.9f, back = 0.9f, pauseMin = 1.5f, pauseMax = 4.5f;
			// targets are for the WRIST (hand bone); the cutlery reaches ~10 further
			float plateUp = 9.0f, plateBack = 4.0f;      // above the plate, towards the guest (test e: 8/9 never reached it)
			float mouthFwd = 17.0f, mouthUp = -14.0f;   // wrist target: the spoon tip (pointing up from the fist) reaches the mouth (test g: hand at the cheek)
			float elbowBack = 18.0f, elbowSide = 15.0f, elbowUp = 2.5f;   // user: "mit dem Arm im Essen" - elbow at the table edge, beside the plate   // elbow rest on the table edge (from the plate)
			float curl0 = 55.0f, curl1 = 70.0f, curl2 = 50.0f, curlThumb = 25.0f;   // fist around the handle (degrees per joint)     // from the head bone: forward (body direction) / up
			RE::NiPoint3 pole{ 0.6f, -0.5f, -1.0f };    // elbow direction in body space: x right, y forward, z up
			RE::NiPoint3 cutPos{ 0.0f, 0.0f, 0.0f };    // cutlery in hand space
			RE::NiPoint3 cutRot{ 0.0f, 0.0f, 0.0f };    // degrees x y z
			float cutScale = 1.0f;
			float drinkEvery = 3.0f;                    // every n-th cycle the cup (if any)
			// 16.12. (user: "Arm komplett ausgestreckt ... Hand verdreht ... flackern staendig ... so funktioniert das nicht"):
			// the bone-bending arm is OFF by default. The guests play Skyrim's own seated eating animation; its vanilla props
			// are swapped for ours in Config (see SwapProps). "enabled": true brings the old arm IK back for experiments.
			bool  enabled = false;
		} g_cfg;

		RE::NiPoint3 V(const json& j, const char* k, RE::NiPoint3 d)
		{
			auto a = j.value(k, json::array());
			return a.size() == 3 ? RE::NiPoint3{ a[0].get<float>(), a[1].get<float>(), a[2].get<float>() } : d;
		}
		void LoadCfg()
		{
			std::ifstream f("Data/SKSE/Plugins/Delicious/EatAnim.json");
			if (!f) return;
			auto j = json::parse(f, nullptr, false);
			if (j.is_discarded()) return;
			Cfg c;
			c.reach = j.value("reach", c.reach); c.toMouth = j.value("toMouth", c.toMouth); c.atMouth = j.value("atMouth", c.atMouth);
			c.back = j.value("back", c.back); c.pauseMin = j.value("pauseMin", c.pauseMin); c.pauseMax = j.value("pauseMax", c.pauseMax);
			c.plateUp = j.value("plateUp", c.plateUp); c.plateBack = j.value("plateBack", c.plateBack); c.mouthFwd = j.value("mouthFwd", c.mouthFwd); c.mouthUp = j.value("mouthUp", c.mouthUp);
			c.pole = V(j, "pole", c.pole); c.cutPos = V(j, "cutPos", c.cutPos); c.cutRot = V(j, "cutRot", c.cutRot);
			c.cutScale = j.value("cutScale", c.cutScale);
			c.elbowBack = j.value("elbowBack", c.elbowBack); c.elbowSide = j.value("elbowSide", c.elbowSide); c.elbowUp = j.value("elbowUp", c.elbowUp);
			c.curl0 = j.value("curl0", c.curl0); c.curl1 = j.value("curl1", c.curl1); c.curl2 = j.value("curl2", c.curl2); c.curlThumb = j.value("curlThumb", c.curlThumb); c.drinkEvery = j.value("drinkEvery", c.drinkEvery); c.enabled = j.value("enabled", c.enabled);
			std::scoped_lock l(g_lock);
			g_cfg = c;
			g_cfgEnabled = c.enabled;
		}

		float Len(const RE::NiPoint3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
		RE::NiPoint3 Norm(const RE::NiPoint3& v) { float l = Len(v); return l > 1e-5f ? v / l : RE::NiPoint3{ 0.0f, 0.0f, 1.0f }; }
		float Dot(const RE::NiPoint3& a, const RE::NiPoint3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
		RE::NiPoint3 Cross(const RE::NiPoint3& a, const RE::NiPoint3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
		RE::NiMatrix3 AxisAngle(RE::NiPoint3 ax, float an)
		{
			ax = Norm(ax);
			float c = std::cos(an), s = std::sin(an), k = 1.0f - c, x = ax.x, y = ax.y, z = ax.z;
			RE::NiMatrix3 r;
			r.entry[0][0] = c + x * x * k;     r.entry[0][1] = x * y * k - z * s; r.entry[0][2] = x * z * k + y * s;
			r.entry[1][0] = y * x * k + z * s; r.entry[1][1] = c + y * y * k;     r.entry[1][2] = y * z * k - x * s;
			r.entry[2][0] = z * x * k - y * s; r.entry[2][1] = z * y * k + x * s; r.entry[2][2] = c + z * z * k;
			return r;
		}
		// world rotation taking direction u onto v
		RE::NiMatrix3 FromTo(const RE::NiPoint3& u0, const RE::NiPoint3& v0)
		{
			auto u = Norm(u0), v = Norm(v0);
			float d = std::clamp(Dot(u, v), -1.0f, 1.0f);
			auto ax = Cross(u, v);
			if (Len(ax) < 1e-5f) return RE::NiMatrix3();
			return AxisAngle(ax, std::acos(d));
		}
		// turn bone b (world) by world rotation r around its own position; children follow
		void TurnWorld(RE::NiAVObject* b, const RE::NiMatrix3& r)
		{
			auto par = b->parent;
			if (!par) return;
			auto nw = r * b->world.rotate;
			b->local.rotate = par->world.rotate.Transpose() * nw;
			RE::NiUpdateData ud;
			b->UpdateDownwardPass(ud, 0);
		}
		float Smooth(float x) { x = std::clamp(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); }
		RE::NiPoint3 Lerp(const RE::NiPoint3& a, const RE::NiPoint3& b, float t) { return a + (b - a) * t; }

		RE::NiNode* LoadCutlery(const std::string& kind)
		{
			std::string m = kind == "spoon" ? "Delicious\\Dishes\\Cutlery\\EE_Spoon01.nif" : kind == "fork" ? "Delicious\\Dishes\\Cutlery\\EE_Fork01.nif" : "";
			if (m.empty()) return nullptr;
			RE::BSModelDB::DBTraits::ArgsType args{};
			for (auto path : { m, "Meshes\\" + m }) {
				RE::NiPointer<RE::NiNode> n;
				if (RE::BSModelDB::Demand(path.c_str(), n, args) != RE::BSResource::ErrorCode::kNone || !n) continue;
				RE::NiPointer<RE::NiObject> c;
				n->CreateDeepCopy(c);   // our cutlery has no havok blocks (CreateDeepCopy dies on them, see carry.cpp)
				if (auto nn = c ? c->AsNode() : nullptr) { nn->IncRefCount(); return nn; }
			}
			logger::warn("eat: cutlery model {} not loaded", m);
			return nullptr;
		}
		void Attach(RE::Actor* a, Eater& e)
		{
			auto root = a->Get3D(false);
			auto hand = root ? root->GetObjectByName(RE::BSFixedString("NPC R Hand [RHnd]")) : nullptr;
			auto hn = hand ? hand->AsNode() : nullptr;
			if (!hn) return;
			if (root->GetObjectByName(RE::BSFixedString("DIS_Cutlery"))) { e.attached = true; return; }
			auto n = LoadCutlery(e.cutlery);
			if (!n) { e.attached = true; return; }   // nothing to hold: eat with the hand (bread etc.)
			n->name = "DIS_Cutlery";
			Cfg c;
			{ std::scoped_lock l(g_lock); c = g_cfg; }
			constexpr float k = 3.14159265f / 180.0f;
			n->local.translate = c.cutPos;
			n->local.rotate.SetEulerAnglesXYZ(c.cutRot.x * k, c.cutRot.y * k, c.cutRot.z * k);
			// grip from the finger bones (hand space): the handle runs through the fist from the little finger to the index
			// finger, tilted a little towards the finger tips; the cutlery's +Y (tip) leaves on the index/thumb side.
			// cutPos / cutRot in EatAnim.json are applied on top (fine tuning).
			auto F = [&](const char* nm, RE::NiPoint3& out) {
				auto b = root->GetObjectByName(RE::BSFixedString(nm));
				if (!b) return false;
				float hs = hn->world.scale > 0.0f ? hn->world.scale : 1.0f;
				out = (hn->world.rotate.Transpose() * (b->world.translate - hn->world.translate)) / hs;
				return true;
			};
			RE::NiPoint3 i0, p0, m0, t2;
			if (F("NPC R Finger10 [RF10]", i0) && F("NPC R Finger40 [RF40]", p0) && F("NPC R Finger20 [RF20]", m0) && F("NPC R Finger02 [RF02]", t2)) {
				RE::NiPoint3 ax = Norm(i0 - p0), fw = Norm(m0);
				// palm side: the thumb tip's part that is neither along the fingers nor across the knuckles
				RE::NiPoint3 palm = t2 - fw * Dot(t2, fw) - ax * Dot(t2, ax);
				palm = Len(palm) > 0.3f ? Norm(palm) : Norm(Cross(fw, ax));
				RE::NiPoint3 y = Norm(ax + fw * 0.35f);              // handle through the fist, tip out on the index side
				RE::NiPoint3 td = Norm(t2);
				RE::NiPoint3 z = Norm(td - y * Dot(td, y));          // bowl opening / fork face towards the thumb (up in the fist)
				RE::NiPoint3 x = Norm(Cross(y, z));
				z = Norm(Cross(x, y));
				// user 16.12. (Test h): "der Loeffel ist falsch rum" - turned half round its long axis (bowl opening the other way)
				x = x * -1.0f;
				z = z * -1.0f;
				RE::NiMatrix3 m;   // columns = cutlery axes in hand space
				m.entry[0][0] = x.x; m.entry[0][1] = y.x; m.entry[0][2] = z.x;
				m.entry[1][0] = x.y; m.entry[1][1] = y.y; m.entry[1][2] = z.y;
				m.entry[2][0] = x.z; m.entry[2][1] = y.z; m.entry[2][2] = z.z;
				n->local.rotate = m * n->local.rotate;
				// grip point: in the fist, a bit in front of the knuckles towards the palm
				n->local.translate = (i0 + p0) * 0.5f * 0.8f + palm * 2.0f + c.cutPos;   // inside the closed fist
				logger::info("eat: cutlery grip - fingers {:.1f} {:.1f} {:.1f}, handle axis {:.2f} {:.2f} {:.2f}", fw.x, fw.y, fw.z, y.x, y.y, y.z);
			}
			n->local.scale = c.cutScale;
			hn->AttachChild(n, true);
			n->DecRefCount();
			RE::NiUpdateData ud;
			n->Update(ud);
			e.attached = true;
		}
		// the vanilla eating animation brings its own props (AnimObject...). Their geometry is hidden and our cutlery hangs at the
		// spoon prop's node, so it follows the animated hand exactly. Logs the prop names once (to know what to swap).
		void SwapProps(RE::Actor* a)
		{
			auto root = a->Get3D(false);
			auto rn = root ? root->AsNode() : nullptr;
			if (!rn) return;
			static std::set<std::string> s_seen;
			std::vector<RE::NiAVObject*> props;
			std::function<void(RE::NiAVObject*)> walk = [&](RE::NiAVObject* o) {
				if (!o) return;
				std::string nm = o->name.c_str() ? o->name.c_str() : "";
				if (nm.find("AnimObject") != std::string::npos && nm.ends_with("_Parent") == false && o->AsNode()) props.push_back(o);
				else if (nm.find("AnimObject") != std::string::npos && o->AsNode()) props.push_back(o);
				if (auto n = o->AsNode())
					for (auto& c : n->GetChildren()) walk(c.get());
			};
			walk(rn);
			for (auto p : props) {
				std::string nm = p->name.c_str();
				if (s_seen.insert(nm).second) logger::info("eat: vanilla prop node '{}' (parent '{}')", nm, p->parent && p->parent->name.c_str() ? p->parent->name.c_str() : "?");
				// test i: the props hang at generic nodes - AnimObjectR (right hand: spoon), AnimObjectL (left hand: bowl)
				if (auto pn0 = p->AsNode(); pn0 && s_seen.insert(nm + "/kids").second)
					for (auto& c : pn0->GetChildren()) if (c) logger::info("eat:   child of {}: '{}'", nm, c->name.c_str() ? c->name.c_str() : "?");
				bool spoon = nm.find("Spoon") != std::string::npos || nm == "AnimObjectR";
				if (!spoon) {
					// test m: the soup scene sets Skyrim's own silver bowl on the table (AnimObjectA/B under the root) or in the
					// left hand - our real ordered dish is already on the table, so every other vanilla prop stays hidden
					if (auto pn2 = p->AsNode())
						for (auto& c : pn2->GetChildren())
							if (c && !c->GetAppCulled()) c->SetAppCulled(true);
					continue;
				}
				// 16.12. (user: "halten anscheinend 2 Loeffel ... alle beide in ihren Armen"): our spoon hung at AnimObjectR AND at
				// AnimObjectSoupSpoon with fixed offsets that do not fit these nodes. Now Skyrim's own spoon stays - exactly one, held
				// by the animation itself; an attached copy of ours from an older build is removed
				if (auto pn = p->AsNode()) {
					if (auto old = pn->GetObjectByName(RE::BSFixedString("DIS_Cutlery")); old && old->parent) old->parent->DetachChild(old);
					// 17.12. (user: "das ist Brot ... die falschen Animationen"): our guests play Skyrim's soup animations through
					// OAR (OpenAnimationReplacer/Delicious/SoupEating) in place of the seated bread/cup eating. The right hand then
					// holds Skyrim's bread - it is hidden and Skyrim's soup spoon (AnimObjectSoupSpoon.nif) is hung in its place
					bool has = false;
					for (auto& c : pn->GetChildren()) {
						if (!c) continue;
						std::string cn = c->name.c_str() ? c->name.c_str() : "";
						if (cn == "DIS_Spoon" || cn.find("Spoon") != std::string::npos) { has = true; if (c->GetAppCulled()) c->SetAppCulled(false); }
						else if (!c->GetAppCulled()) c->SetAppCulled(true);
					}
					if (!has) {
						RE::BSModelDB::DBTraits::ArgsType args{};
						RE::NiPointer<RE::NiNode> m;
						if (RE::BSModelDB::Demand("AnimObjects\\AnimObjectSoupSpoon.nif", m, args) == RE::BSResource::ErrorCode::kNone && m) {
							RE::NiPointer<RE::NiObject> c;
							m->CreateDeepCopy(c);
							if (auto sn = c ? c->AsNode() : nullptr) {
								sn->name = "DIS_Spoon";
								pn->AttachChild(sn, true);
								RE::NiUpdateData ud{};
								sn->Update(ud);
								logger::info("eat: soup spoon hung at {}", nm);
							}
						} else logger::warn("eat: AnimObjectSoupSpoon.nif not loaded");
					}
				}
			}
		}
		void Detach(RE::Actor* a)
		{
			auto root = a ? a->Get3D(false) : nullptr;
			if (!root) return;
			for (int i = 0; i < 3; ++i) {
				auto o = root->GetObjectByName(RE::BSFixedString("DIS_Cutlery"));
				if (!o || !o->parent) break;
				o->parent->DetachChild(o);
			}
		}
	}

	void Start(RE::Actor* a, const RE::NiPoint3& plate, const std::string& cutlery, const RE::NiPoint3& cup)
	{
		if (!a) return;
		std::scoped_lock l(g_lock);
		auto& e = g_eat[a->GetFormID()];
		bool fresh = e.cutlery.empty() && !e.attached;
		e.plate = plate;
		e.cup = cup;
		if (e.cutlery != cutlery) { e.cutlery = cutlery; e.attached = false; }
		e.stopping = false;
		if (fresh) {
			std::uniform_real_distribution<float> d(0.0f, 3.0f);
			e.t = -d(g_rng);   // guests at one table do not move in step
		}
		g_count = static_cast<int>(g_eat.size());
	}
	void Stop(RE::Actor* a)
	{
		if (!a) return;
		std::scoped_lock l(g_lock);
		if (auto it = g_eat.find(a->GetFormID()); it != g_eat.end()) it->second.stopping = true;
	}
	bool Active(RE::Actor* a)
	{
		if (!a) return false;
		std::scoped_lock l(g_lock);
		auto it = g_eat.find(a->GetFormID());
		return it != g_eat.end() && !it->second.stopping;
	}

	void Config(float dt)
	{
		g_dt = dt > 0.0f && dt < 0.25f ? dt : 0.016f;
		static auto next = std::chrono::steady_clock::now();
		if (std::chrono::steady_clock::now() > next) {
			next = std::chrono::steady_clock::now() + std::chrono::seconds(2);
			LoadCfg();
		}
		// cutlery attach / detach on the main thread
		if (!g_count.load()) return;
		static auto s_nextSwap = std::chrono::steady_clock::now();
		bool        swapNow = std::chrono::steady_clock::now() > s_nextSwap;
		if (swapNow) s_nextSwap = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
		std::vector<std::pair<RE::FormID, bool>> todo;
		{
			std::scoped_lock l(g_lock);
			for (auto& [id, e] : g_eat) todo.push_back({ id, e.stopping && e.w <= 0.01f });
		}
		for (auto& [id, gone] : todo) {
			auto a = RE::TESForm::LookupByID<RE::Actor>(id);
			if (!a || gone) {
				if (a) Detach(a);
				std::scoped_lock l(g_lock);
				g_eat.erase(id);
				g_count = static_cast<int>(g_eat.size());
				continue;
			}
			if (!g_cfgEnabled.load()) { if (swapNow) SwapProps(a); continue; }
			// 16.12. (Test c: "resource deadlock would occur"): Attach takes g_lock itself - never call it while holding it
			Eater copy;
			{
				std::scoped_lock l(g_lock);
				auto it = g_eat.find(id);
				if (it == g_eat.end() || it->second.attached) continue;
				copy = it->second;
			}
			if (!a->Is3DLoaded()) continue;
			Attach(a, copy);
			std::scoped_lock l(g_lock);
			if (auto it = g_eat.find(id); it != g_eat.end() && it->second.cutlery == copy.cutlery) it->second.attached = copy.attached;
		}
	}

	void Frame(RE::Actor* a, float)
	{
		if (!g_count.load() || !a) return;
		Eater e;
		Cfg   c;
		{
			std::scoped_lock l(g_lock);
			auto it = g_eat.find(a->GetFormID());
			if (it == g_eat.end()) return;
			e = it->second;
			c = g_cfg;
		}
		auto root = a->Get3D(false);
		if (!root || !c.enabled || a->AsActorState()->GetSitSleepState() != RE::SIT_SLEEP_STATE::kIsSitting) {
			// not sitting (yet): no arm work, keep the cycle at its start
			return;
		}
		auto sh = root->GetObjectByName(RE::BSFixedString("NPC R UpperArm [RUar]"));
		auto el = root->GetObjectByName(RE::BSFixedString("NPC R Forearm [RLar]"));
		auto hd = root->GetObjectByName(RE::BSFixedString("NPC R Hand [RHnd]"));
		auto head = root->GetObjectByName(RE::BSFixedString("NPC Head [Head]"));
		if (!sh || !el || !hd || !head) return;
		float dt = g_dt.load();
		// 16.12.2026 (user: "Haende und Arme gehen durch den Tisch ... mit dem Ellenbogen auf den Tisch abstuetzen ... dann nur eine
		// Bewegung des Unterarms und der Hand, vom Essen zum Mund und zurueck"): while eating the elbow rests on the table edge
		// beside the plate (upper arm still), only forearm + hand swing between plate and mouth.
		// cycle: scoop at the plate -> to the mouth -> hold -> back -> rest at the plate
		float T1 = c.reach, T2 = T1 + c.toMouth, T3 = T2 + c.atMouth, T4 = T3 + c.back, T5 = T4 + e.pause;
		if (e.t >= 0.0f || e.w > 0.5f) e.t += dt; else e.t += dt;
		if (e.t >= T5) {
			e.t = 0.0f;
			++e.cycle;
			std::uniform_real_distribution<float> d(c.pauseMin, c.pauseMax);
			std::scoped_lock l(g_lock);
			e.pause = d(g_rng);
		}
		bool drink = c.drinkEvery > 0.0f && (e.cup.x != 0.0f || e.cup.y != 0.0f) && e.cycle % static_cast<int>(c.drinkEvery) == static_cast<int>(c.drinkEvery) - 1;
		float yaw = a->GetAngleZ();
		RE::NiPoint3 fwd{ std::sin(yaw), std::cos(yaw), 0.0f }, right{ std::cos(yaw), -std::sin(yaw), 0.0f };
		RE::NiPoint3 mouth = head->world.translate + fwd * c.mouthFwd + RE::NiPoint3{ 0.0f, 0.0f, c.mouthUp };
		RE::NiPoint3 dish = drink ? e.cup + RE::NiPoint3{ 0.0f, 0.0f, 8.0f } : e.plate + RE::NiPoint3{ 0.0f, 0.0f, c.plateUp };
		float p = 0.0f;   // 0 = at the plate, 1 = at the mouth
		float scoop = 0.0f;
		if (e.t < 0.0f) p = 0.0f;
		else if (e.t < T1) { p = 0.0f; scoop = std::sin(e.t / T1 * 3.14159f); }
		else if (e.t < T2) p = Smooth((e.t - T1) / c.toMouth);
		else if (e.t < T3) p = 1.0f;
		else if (e.t < T4) p = 1.0f - Smooth((e.t - T3) / c.back);
		RE::NiPoint3 target = Lerp(dish + RE::NiPoint3{ 0.0f, 0.0f, 1.5f * scoop } - fwd * (1.5f * scoop), mouth, p);
		float want = e.stopping ? 0.0f : 1.0f;   // the arm rests on the table for the whole meal
		e.w += (want - e.w) * (1.0f - std::exp(-4.0f * dt));
		{
			std::scoped_lock l(g_lock);
			if (auto it = g_eat.find(a->GetFormID()); it != g_eat.end()) { it->second.t = e.t; it->second.w = e.w; it->second.cycle = e.cycle; }
		}
		if (e.w < 0.01f) return;
		RE::NiPoint3 natural = hd->world.translate;
		static std::set<RE::FormID> s_logged;
		bool first = false;
		if (e.w > 0.9f) { std::scoped_lock l(g_lock); first = s_logged.insert(a->GetFormID()).second; }
		RE::NiPoint3 s = sh->world.translate, el0 = el->world.translate, h0 = hd->world.translate;
		float la = Len(el0 - s), lb = Len(h0 - el0);
		if (la < 1.0f || lb < 1.0f) return;
		// elbow on the table edge (the plate stands ~14 inside the edge), a little to the right of the plate, just above the top
		float tableZ = e.plate.z;
		RE::NiPoint3 want_el = e.plate - fwd * c.elbowBack + right * c.elbowSide;
		want_el.z = tableZ + c.elbowUp;
		RE::NiPoint3 dEl = Norm(want_el - s);
		if (s.z + dEl.z * la < tableZ + c.elbowUp) {   // the upper arm is too short to reach that low: lift it, never into the table
			float dz = std::clamp((tableZ + c.elbowUp - s.z) / la, -0.99f, 0.99f);
			float hl = std::sqrt(dEl.x * dEl.x + dEl.y * dEl.y), k = hl > 1e-4f ? std::sqrt(1.0f - dz * dz) / hl : 0.0f;
			dEl = { dEl.x * k, dEl.y * k, dz };
		}
		RE::NiPoint3 elw = s + dEl * la;
		TurnWorld(sh, FromTo(el0 - s, Lerp(el0, elw, e.w) - s));
		RE::NiPoint3 el1 = el->world.translate, h1 = hd->world.translate;
		RE::NiPoint3 fdir = Norm(target - el1);
		if (el1.z + fdir.z * lb < tableZ + 3.0f) {   // the hand never dips into the table
			float dz = std::clamp((tableZ + 3.0f - el1.z) / lb, -0.99f, 0.99f);
			float hl = std::sqrt(fdir.x * fdir.x + fdir.y * fdir.y), k = hl > 1e-4f ? std::sqrt(1.0f - dz * dz) / hl : 0.0f;
			fdir = { fdir.x * k, fdir.y * k, dz };
		}
		RE::NiPoint3 goal = Lerp(h1, el1 + fdir * lb, e.w);
		if (first)
			logger::info("eat: {} rests the elbow (table {:.0f}, elbow {:.0f} {:.0f} {:.0f}) and eats with the {} - upper arm {:.0f}, forearm {:.0f}", a->GetDisplayFullName(), tableZ, elw.x, elw.y, elw.z, e.cutlery, la, lb);
		TurnWorld(el, FromTo(h1 - el1, goal - el1));
		(void)natural;
		// fist: the fingers close around the handle (test e: open hand, spoon loose on the back of the hand). Each frame from the
		// pose the animation gave - a joint still holding our last value (no finger track) starts from its remembered base.
		{
			auto B = [&](const char* nm) { return root->GetObjectByName(RE::BSFixedString(nm)); };
			auto f1 = B("NPC R Finger10 [RF10]"), f2 = B("NPC R Finger20 [RF20]"), f4 = B("NPC R Finger40 [RF40]"), th = B("NPC R Finger02 [RF02]");
			if (f1 && f2 && f4 && th) {
				auto hw = hd->world.translate;
				auto fw = Norm(f2->world.translate - hw), ax = Norm(f1->world.translate - f4->world.translate);
				auto t2 = th->world.translate - hw;
				auto palm = t2 - fw * Dot(t2, fw) - ax * Dot(t2, ax);
				palm = Len(palm) > 0.3f ? Norm(palm) : Norm(Cross(fw, ax));
				auto bend = Norm(Cross(palm, fw));   // test g: Cross(fw, palm) stretched the fingers backwards - this closes the fist
				static const char* kF[4][3] = {
					{ "NPC R Finger10 [RF10]", "NPC R Finger11 [RF11]", "NPC R Finger12 [RF12]" },
					{ "NPC R Finger20 [RF20]", "NPC R Finger21 [RF21]", "NPC R Finger22 [RF22]" },
					{ "NPC R Finger30 [RF30]", "NPC R Finger31 [RF31]", "NPC R Finger32 [RF32]" },
					{ "NPC R Finger40 [RF40]", "NPC R Finger41 [RF41]", "NPC R Finger42 [RF42]" } };
				const float deg = 0.0174533f * e.w, cj[3] = { c.curl0, c.curl1, c.curl2 };
				auto same = [](const RE::NiMatrix3& x, const RE::NiMatrix3& y) {
					for (int i = 0; i < 3; ++i) for (int k = 0; k < 3; ++k) if (std::abs(x.entry[i][k] - y.entry[i][k]) > 1e-5f) return false;
					return true;
				};
				auto turnFromBase = [&](RE::NiAVObject* b, int key, const RE::NiPoint3& axisW, float ang) {
					if (!b || !b->parent) return;
					RE::NiMatrix3 base = b->local.rotate;
					{
						std::scoped_lock l(g_lock);
						auto& m = g_fingerBase[(static_cast<std::uint64_t>(a->GetFormID()) << 8) | static_cast<std::uint64_t>(key)];
						if (m.second.entry[0][0] != 0.0f || m.second.entry[1][1] != 0.0f)
							if (same(b->local.rotate, m.second)) base = m.first;
						m.first = base;
					}
					b->local.rotate = base;
					RE::NiUpdateData ud;
					b->UpdateDownwardPass(ud, 0);
					TurnWorld(b, AxisAngle(axisW, ang));
					std::scoped_lock l(g_lock);
					g_fingerBase[(static_cast<std::uint64_t>(a->GetFormID()) << 8) | static_cast<std::uint64_t>(key)].second = b->local.rotate;
				};
				for (int f = 0; f < 4; ++f)
					for (int j = 0; j < 3; ++j) turnFromBase(B(kF[f][j]), f * 3 + j, bend, cj[j] * deg);
				turnFromBase(B("NPC R Finger01 [RF01]"), 20, bend, c.curlThumb * deg);
			}
		}
	}
}
