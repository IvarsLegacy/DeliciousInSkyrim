#pragma once

#include "data.h"

namespace DIS
{
	// all star rolls of the design use the same mechanic: mean mu, spread sigma, discrete normal distribution over 1..cap
	namespace Rng
	{
		double                      Uniform();                // [0,1)
		int                         Range(int lo, int hi);    // inclusive
		bool                        Chance(double p);
		int                         RandomRound(double x);    // 2.6 -> 3 with 60 %, 2 with 40 %
		std::array<double, kStars>  StarDistribution(double mu, double sigma, int cap = kStars);
		int                         RollStar(double mu, double sigma, int cap = kStars);
		int                         Weighted(const std::vector<double>& weights);  // -1 if all zero
	}

	namespace Game
	{
		double GameHours();                 // hours passed since the start of the game
		double GameHourOfDay();
		bool   IsNightHour(int nightStart, int nightEnd);
		void   AdvanceMinutes(double minutes);  // moves the clock forward (GameHour + GameDaysPassed)
		// all Delicious messages go through the own Prisma toasts (toast.cpp; vanilla notification without Prisma UI).
		// several lines in one text (newline) become several toasts. System/debug messages only show with the
		// "System messages" setting (SKSE Menu Framework > Delicious > Interface).
		void   Notify(const std::string& text);
		void   NotifySystem(const std::string& text);
		void   PlayUISound(const char* editorId);
		int    PlayerGold();
		bool   RemovePlayerGold(int amount);
		RE::TESBoundObject* ResolveVanilla(const VanillaRef& v);
		RE::TESGlobal*      FindGlobal(const char* editorId, std::uint32_t fallbackLocalId = 0, const char* fallbackPlugin = nullptr);
	}

	// json number that never throws (wrong type or missing key -> default)
	inline double JNum(const json& j, const char* key, double def)
	{
		if (!j.is_object()) return def;
		auto it = j.find(key);
		return (it != j.end() && it->is_number()) ? it->get<double>() : def;
	}

	// queues work on the game thread; an exception must never escape into the game's task queue (it terminates Skyrim)
	template <class F>
	void SafeTask(const char* what, F f)
	{
		SKSE::GetTaskInterface()->AddTask([what, f]() mutable {
			try {
				f();
			} catch (const std::exception& e) {
				logger::error("task '{}' failed: {}", what, e.what());
			} catch (...) {
				logger::error("task '{}' failed (unknown exception)", what);
			}
		});
	}

	inline constexpr const char* kDot = " \xC2\xB7 ";  // separator of toast lines: space, UTF-8 middle dot (U+00B7), space

	std::string Stars(int n);           // "3*" style text for notifications
	std::string Lower(std::string s);
}
