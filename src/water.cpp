#include "pch.h"
#include "water.h"
#include "data.h"
#include "state.h"
#include "economy.h"
#include "garden.h"
#include "seasons.h"
#include "espindex.h"
#include "story.h"
#include "util.h"

namespace DIS::Water
{
	namespace
	{
		constexpr double kBucketBase = 10.0, kTankBase = 40.0, kBarrelBase = 30.0, kWellCap = 30.0, kWellPerHour = 30.0 / 24.0;
		constexpr double kRainPerHour = 4.0;      // while it rains in the garden
		constexpr double kAwayRainPerHour = 0.5;  // average while nobody looks (Skyrim rains now and then)

		double Num(const Effects& fx, const char* k, double def)
		{
			auto it = fx.numbers.find(k);
			return it != fx.numbers.end() && it->second > 0.0 ? it->second : def;
		}
		json& W(State& st)
		{
			auto& w = st.flags["water"];
			if (!w.is_object()) w = json::object();
			return w;
		}
		double D(const json& w, const char* k, double def) { auto it = w.find(k); return it != w.end() && it->is_number() ? it->get<double>() : def; }
		bool   Frozen(const Catalog& cat, double at)
		{
			auto s = Seasons::At(at);
			return !s.empty() && cat.garden.frostSeasons.contains(s);
		}
		bool   RainingInGarden()
		{
			auto sky = RE::Sky::GetSingleton();
			return Garden::PlayerInGarden() && sky && sky->currentWeather && sky->currentWeather->data.flags.any(RE::TESWeather::WeatherDataFlag::kRainy);
		}
		RE::FormID BaseId(const char* edid)
		{
			auto f = EspIndex::Lookup(edid);
			return f ? f->GetFormID() : 0;
		}
		// first use: the kitchen cask starts full, the bucket empty, the well full, every barrel half full
		void Init(const Catalog& cat, State& st, const Effects& fx)
		{
			auto& w = W(st);
			if (w.value("init", false)) return;
			w["init"] = true;
			w["bucket"] = 0.0;
			w["well"] = kWellCap;
			w["at"] = Game::GameHours();
			w["barrels"] = json::object();
			int have = State::Count(st.stock, "water", kStar);
			int cap = static_cast<int>(Num(fx, "waterTankCap", kTankBase));
			if (have < cap) State::Add(st.stock, "water", kStar, cap - have);
			(void)cat;
		}
		void Advance(const Catalog& cat, State& st, const Effects& fx, double now)
		{
			auto&  w = W(st);
			double at = D(w, "at", now), h = now - at;
			if (h <= 0.0) { w["at"] = now; return; }
			h = (std::min)(h, 24.0 * 30.0);
			w["at"] = now;
			w["well"] = (std::min)(kWellCap, D(w, "well", kWellCap) + h * kWellPerHour);
			double barrelCap = Num(fx, "rainBarrelCap", kBarrelBase), mult = Num(fx, "rainFillMult", 1.0);
			if (!Frozen(cat, now)) {
				double rate = (RainingInGarden() ? kRainPerHour : kAwayRainPerHour) * mult;
				auto&  b = w["barrels"];
				if (!b.is_object()) b = json::object();
				for (auto& [k, v] : b.items()) v = (std::min)(barrelCap, (v.is_number() ? v.get<double>() : 0.0) + h * rate);
			}
			if (double spring = Num(fx, "waterSpringPerDay", 0.0); spring > 0.0) {   // spring-fed cistern fills itself
				double acc = D(w, "springAcc", 0.0) + spring * h / 24.0;
				int    add = static_cast<int>(acc);
				w["springAcc"] = acc - add;
				if (add > 0) {
					int cap = static_cast<int>(Num(fx, "waterTankCap", kTankBase)), have = State::Count(st.stock, "water", kStar);
					if (have < cap) State::Add(st.stock, "water", kStar, (std::min)(add, cap - have));
				}
			}
		}
	}

	int BucketCap()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		return static_cast<int>(Num(Rules::ComputeEffects(*cat, st), "bucketCap", kBucketBase));
	}
	int TankCap()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		return static_cast<int>(Num(Rules::ComputeEffects(*cat, st), "waterTankCap", kTankBase));
	}
	int Tank()
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		return State::Count(st.stock, "water", kStar);
	}
	double Bucket()
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto it = st.flags.find("water");
		return it != st.flags.end() && it->is_object() ? D(*it, "bucket", 0.0) : 0.0;
	}
	bool HasBucket()
	{
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto it = st.flags.find("water");
		return it != st.flags.end() && it->is_object() && it->value("carry", false);
	}

	void Tick()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		if (!cat || cat->dishes.empty()) return;
		auto fx = Rules::ComputeEffects(*cat, st);
		Init(*cat, st, fx);
		Advance(*cat, st, fx, Game::GameHours());
		auto& w = W(st);
		int   tank = State::Count(st.stock, "water", kStar);
		if (tank < 5 && !w.value("lowSaid", false)) {   // Lumi warns once per empty cask
			w["lowSaid"] = true;
			Story::Emit("EV_WATER_LOW", { { "tank", tank } });
		} else if (tank >= 10 && w.value("lowSaid", false))
			w["lowSaid"] = false;
	}

	std::string FromSource(RE::TESObjectREFR* src)
	{
		auto msg = Garden::RefillCan();   // the watering can as before (frozen in winter)
		if (!src) return msg;
		auto  cat = Data::Get();
		auto& st = State::Get();
		auto  base = src->GetBaseObject();
		auto  bid = base ? base->GetFormID() : 0;
		bool  barrel = bid && bid == BaseId("EE_GardenRainBarrel"), well = bid && bid == BaseId("EE_GardenWell");
		if (!barrel && !well) return msg;   // pond: only the watering can
		std::scoped_lock l(st.lock);
		if (!W(st).value("carry", false)) return msg;   // 14.12.2026 (user): only a bucket you took along is filled
		auto fx = Rules::ComputeEffects(*cat, st);
		Init(*cat, st, fx);
		double now = Game::GameHours();
		Advance(*cat, st, fx, now);
		auto&  w = W(st);
		double cap = Num(fx, "bucketCap", kBucketBase), have = D(w, "bucket", 0.0), room = cap - have;
		if (room < 0.5) return msg + std::format("\nYour bucket is already full ({:.0f}/{:.0f}). Pour it into the water cask in the kitchen.", have, cap);
		if (Frozen(*cat, now)) return msg;
		double  got = 0.0, left = 0.0;
		std::string what;
		if (barrel) {
			auto& b = w["barrels"];
			if (!b.is_object()) b = json::object();
			auto key = std::format("{:08X}", src->GetFormID());
			if (!b.contains(key)) b[key] = Num(fx, "rainBarrelCap", kBarrelBase) * 0.5;
			double in = b[key].get<double>();
			got = (std::min)(room, std::floor(in));
			b[key] = in - got;
			left = in - got;
			what = "rain barrel";
		} else {
			double in = D(w, "well", kWellCap);
			got = (std::min)(room, std::floor(in));
			w["well"] = in - got;
			left = in - got;
			what = "well";
		}
		st.Touch();
		if (got < 1.0)
			return msg + (barrel ? std::string("\nThe rain barrel is empty. Wait for rain.") : std::string("\nThe well needs time to fill up again."));
		w["bucket"] = have + got;
		Story::Emit("EV_BUCKET_FILLED", { { "source", what } });
		return msg + std::format("\nBucket: {:.0f}/{:.0f} water from the {} ({:.0f} left in it). Carry it to the water cask in the kitchen.", have + got, cap, what, left);
	}

	std::string Pour()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto fx = Rules::ComputeEffects(*cat, st);
		Init(*cat, st, fx);
		auto& w = W(st);
		int   cap = static_cast<int>(Num(fx, "waterTankCap", kTankBase)), have = State::Count(st.stock, "water", kStar);
		double b = D(w, "bucket", 0.0);
		// 14.12.2026 (user): the bucket is taken along on purpose - take it here, pour it here, put the empty one back here
		if (!w.value("carry", false)) {
			w["carry"] = true;
			w["bucket"] = 0.0;
			st.Touch();
			return std::format("You take the water bucket (holds {:.0f}). Fill it at the well or a rain barrel in the garden. Water cask: {}/{}.", Num(fx, "bucketCap", kBucketBase), have, cap);
		}
		if (b < 0.5) {
			w["carry"] = false;
			st.Touch();
			return std::format("You put the empty bucket back. Water cask: {}/{}.", have, cap);
		}
		int put = (std::min)(static_cast<int>(b + 0.01), cap - have);
		if (put <= 0) return std::format("The water cask is full ({}/{}).", have, cap);
		State::Add(st.stock, "water", kStar, put);
		w["bucket"] = (std::max)(0.0, b - put);
		st.Touch();
		Story::Emit("EV_WATER_POURED", { { "amount", put } });
		double rest = D(w, "bucket", 0.0);
		return std::format("You pour {} water into the cask ({}/{}).{}", put, have + put, cap, rest >= 0.5 ? std::format(" {:.0f} is still in your bucket - the cask is full.", rest) : std::string(" Activate the cask again to put the bucket away."));
	}

	json HudJson()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto fx = Rules::ComputeEffects(*cat, st);
		auto it = st.flags.find("water");
		double b = it != st.flags.end() && it->is_object() ? D(*it, "bucket", 0.0) : 0.0;
		bool carry = it != st.flags.end() && it->is_object() && it->value("carry", false);
		return { { "carry", carry }, { "bucket", b }, { "bucketCap", Num(fx, "bucketCap", kBucketBase) }, { "tank", State::Count(st.stock, "water", kStar) }, { "tankCap", Num(fx, "waterTankCap", kTankBase) } };
	}

	json PageJson()
	{
		auto  cat = Data::Get();
		auto& st = State::Get();
		std::scoped_lock l(st.lock);
		auto fx = Rules::ComputeEffects(*cat, st);
		auto it = st.flags.find("water");
		json w = it != st.flags.end() && it->is_object() ? *it : json::object();
		json barrels = json::array();
		if (auto b = w.find("barrels"); b != w.end() && b->is_object())
			for (auto& [k, v] : b->items()) barrels.push_back(v.is_number() ? std::floor(v.get<double>()) : 0.0);
		return { { "carry", w.value("carry", false) }, { "bucket", D(w, "bucket", 0.0) }, { "bucketCap", Num(fx, "bucketCap", kBucketBase) }, { "tank", State::Count(st.stock, "water", kStar) },
			{ "tankCap", Num(fx, "waterTankCap", kTankBase) }, { "well", std::floor(D(w, "well", kWellCap)) }, { "wellCap", kWellCap },
			{ "barrels", barrels }, { "barrelCap", Num(fx, "rainBarrelCap", kBarrelBase) } };
	}
}
