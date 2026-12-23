#include "perf.h"
#include "config.h"

namespace DIS::Perf
{
	namespace
	{
		struct Stat
		{
			double max{ 0.0 }, sum{ 0.0 };
			int    n{ 0 }, slow{ 0 };
		};
		std::mutex                    g_lock;
		std::unordered_map<const char*, Stat> g_stats;   // 11.12. perf 2: keyed by the literal's address (no string per call), merged by name in the summary
		std::atomic_bool              g_dbg{ false };
		std::atomic<std::int64_t>     g_dbgAt{ 0 };
		std::chrono::steady_clock::time_point g_windowStart = std::chrono::steady_clock::now();
		std::chrono::steady_clock::time_point g_logWindow = std::chrono::steady_clock::now();
		int                           g_logged = 0;
	}

	void Note(const char* section, double ms)
	{
		if (!section) return;
		// Config::Get() once every 5 s instead of per call
		auto        nowTicks = std::chrono::steady_clock::now().time_since_epoch().count();
		if (nowTicks - g_dbgAt.load(std::memory_order_relaxed) > 5'000'000'000LL) {
			g_dbgAt.store(nowTicks, std::memory_order_relaxed);
			g_dbg.store(Config::Get().debugLog, std::memory_order_relaxed);
		}
		const bool  dbg = g_dbg.load(std::memory_order_relaxed);
		const double thr = dbg ? 1.0 : 4.0;
		auto        now = std::chrono::steady_clock::now();
		std::string summary;
		bool        logNow = false;
		{
			std::scoped_lock l(g_lock);
			auto& s = g_stats[section];
			s.max = (std::max)(s.max, ms);
			s.sum += ms;
			++s.n;
			if (ms > thr) {
				++s.slow;
				if (now - g_logWindow > std::chrono::seconds(1)) {
					g_logWindow = now;
					g_logged = 0;
				}
				logNow = g_logged++ < 12;   // at most 12 single lines per second (the summary still counts all)
			}
			if (now - g_windowStart >= std::chrono::seconds(60)) {
				g_windowStart = now;
				std::map<std::string, Stat> byName;
				for (auto& [k, st] : g_stats) {
					if (st.n == 0) continue;
					auto& m = byName[k];
					m.max = (std::max)(m.max, st.max);
					m.sum += st.sum;
					m.n += st.n;
					m.slow += st.slow;
				}
				std::vector<std::pair<std::string, Stat>> v(byName.begin(), byName.end());
				std::ranges::sort(v, [](auto& a, auto& b) { return a.second.max > b.second.max; });
				for (auto& [k, st] : v) {
					if (!dbg && st.max < 1.0) continue;
					summary += std::format("{}{} max {:.1f} avg {:.2f} n {} slow {}", summary.empty() ? "" : "; ", k, st.max, st.n ? st.sum / st.n : 0.0, st.n, st.slow);
				}
				if (summary.empty()) summary = "all sections below 1 ms";
				for (auto& [k, st] : g_stats) st = {};   // keep the buckets (no rehash/allocation next minute)
			}
		}
		if (logNow) logger::info("perf: {} {:.1f} ms", section, ms);
		if (!summary.empty()) logger::info("perf summary 60 s: {}", summary);
	}
}
