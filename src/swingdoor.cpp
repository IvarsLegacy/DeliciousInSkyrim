#include "swingdoor.h"
#include "espindex.h"
#include "util.h"

namespace DIS::SwingDoor
{
	namespace
	{
		constexpr float kOpen = 1.40f;       // ~80 degrees
		constexpr float kStiff = 38.0f;      // spring
		constexpr float kDamp = 7.5f;        // < critical (12.3): a gentle swing past closed, then it settles
		constexpr float kZoneX = 95.0f, kZoneY = 115.0f;   // around the opening centre, in door space

		std::unordered_map<RE::FormID, int> g_bases;   // base -> +1 L (leaf along +X), -1 R (leaf along -X)
		struct Leaf
		{
			RE::ObjectRefHandle h;
			int   side{ 1 };
			float rest{ 0.0f }, a{ 0.0f }, v{ 0.0f };
			int   dir{ 0 };            // +1 opens toward local +Y, -1 toward -Y, 0 closing
			bool  logged{ false };
		};
		std::unordered_map<RE::FormID, Leaf> g_leaves;   // by ref
		RE::TESObjectCELL* g_cell = nullptr;
		float              g_scan = 0.0f;

		void Scan(RE::TESObjectCELL* cell)
		{
			std::unordered_map<RE::FormID, Leaf> keep;
			if (cell)
				cell->ForEachReference([&](RE::TESObjectREFR* r) {
					auto b = r ? r->GetBaseObject() : nullptr;
					if (!b) return RE::BSContainer::ForEachResult::kContinue;
					auto it = g_bases.find(b->GetFormID());
					if (it == g_bases.end() || r->IsDisabled()) return RE::BSContainer::ForEachResult::kContinue;
					if (auto old = g_leaves.find(r->GetFormID()); old != g_leaves.end()) keep[r->GetFormID()] = old->second;
					else keep[r->GetFormID()] = Leaf{ r->GetHandle(), it->second, r->GetAngleZ(), 0.0f, 0.0f, 0, false };
					return RE::BSContainer::ForEachResult::kContinue;
				});
			if (keep.size() != g_leaves.size()) logger::info("swing door: {} leaf ref(s) in cell", keep.size());
			g_leaves.swap(keep);
		}

		// door space of a leaf: origin = opening centre, x along the wall, y through the opening
		bool Local(const Leaf& l, RE::TESObjectREFR* r, const RE::NiPoint3& p, float& lx, float& ly)
		{
			float c = std::cos(l.rest), s = std::sin(l.rest);
			RE::NiPoint3 ex{ c, -s, 0.0f }, ey{ s, c, 0.0f };          // Skyrim yaw: local +X, local +Y in world
			RE::NiPoint3 centre = r->GetPosition() + ex * (64.0f * static_cast<float>(l.side));
			RE::NiPoint3 d = p - centre;
			lx = d.x * ex.x + d.y * ex.y;
			ly = d.x * ey.x + d.y * ey.y;
			return std::abs(d.z) < 200.0f;
		}
	}

	void OnDataLoaded()
	{
		static const char* kWoods[] = { "Vanilla", "Normal", "Red", "Dark", "Elf", "Cherry", "Amber", "Sand", "Blackberry", "Mistblue", "Espresso", "Bogoak", "Ivory" };
		for (auto w : kWoods)
			for (int side : { 1, -1 })
				if (auto f = EspIndex::Lookup(std::format("EE_SwingDoor{}_{}", side > 0 ? "L" : "R", w))) g_bases[f->GetFormID()] = side;
		logger::info("swing door: {} leaf base(s)", g_bases.size());
	}

	void Frame(float dt)
	{
		if (g_bases.empty()) return;
		auto pc = RE::PlayerCharacter::GetSingleton();
		auto cell = pc ? pc->GetParentCell() : nullptr;
		if (!cell) return;
		dt = std::clamp(dt, 0.0f, 0.05f);
		g_scan -= dt;
		if (cell != g_cell || g_scan <= 0.0f) {
			g_cell = cell;
			g_scan = 1.0f;
			Scan(cell);
		}
		if (g_leaves.empty()) return;
		// who could walk through: the player and every loaded actor near
		std::vector<RE::NiPoint3> who{ pc->GetPosition() };
		if (auto pl = RE::ProcessLists::GetSingleton())
			for (auto& h : pl->highActorHandles)
				if (auto a = h.get(); a && a->GetParentCell() == cell && !a->IsDead()) who.push_back(a->GetPosition());
		for (auto& [id, l] : g_leaves) {
			auto r = l.h.get();
			if (!r || !r->Get3D()) continue;
			int   wantDir = 0;
			float best = 1e9f;
			for (auto& p : who) {
				float lx, ly;
				if (!Local(l, r.get(), p, lx, ly) || std::abs(lx) > kZoneX || std::abs(ly) > kZoneY) continue;
				// side is chosen when someone arrives and kept while they are in the zone (no slamming into them)
				int d = l.dir != 0 ? l.dir : (ly < 0.0f ? 1 : -1);
				if (std::abs(ly) < best) { best = std::abs(ly); wantDir = d; }
			}
			if (l.dir != 0 && wantDir == 0) logger::info("swing door: leaf {:08X} released at angle {:.2f}", r->GetFormID(), l.a);
			l.dir = wantDir;
			// L leaf along +X: opening toward +Y turns it counter-clockwise = smaller Skyrim yaw
			float target = wantDir == 0 ? 0.0f : -kOpen * static_cast<float>(wantDir * l.side);
			float acc = kStiff * (target - l.a) - kDamp * l.v;
			l.v += acc * dt;
			l.a += l.v * dt;
			if (wantDir == 0 && std::abs(l.a) < 0.002f && std::abs(l.v) < 0.01f) {
				if (l.logged && l.a != 0.0f) logger::info("swing door: leaf {:08X} back at rest", r->GetFormID());
				if (l.a != 0.0f) l.logged = false;
				l.a = 0.0f;
				l.v = 0.0f;
			}
			float z = l.rest + l.a;
			if (std::abs(r->GetAngleZ() - z) > 0.0005f) {
				auto ang = r->GetAngle();
				ang.z = z;
				r->SetAngle(ang);
				r->Update3DPosition(false);   // 13.12.: SetAngle alone left the visible leaf standing (user test) - push the new angle into the 3D
				if (!l.logged && std::abs(l.a) > 0.3f) {
					l.logged = true;
					logger::info("swing door: leaf {:08X} swings (angle {:.2f})", r->GetFormID(), l.a);
				}
			}
		}
	}
}
