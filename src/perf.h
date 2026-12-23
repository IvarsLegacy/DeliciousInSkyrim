#pragma once

// Delicious in Skyrim - lightweight timing of the periodic work (11.12.2026 performance fix).
// A section that takes longer than 4 ms (debugLog: 1 ms) is logged at once ("perf: <section> 7.3 ms"), rate limited;
// once a minute one summary line lists the slowest sections ("perf summary 60 s: ..."). Main thread only.
namespace DIS::Perf
{
	void Note(const char* section, double ms);

	struct Scope
	{
		const char*                           name;
		std::chrono::steady_clock::time_point t0{ std::chrono::steady_clock::now() };
		explicit Scope(const char* n) : name(n) {}
		~Scope() { Note(name, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count()); }
		Scope(const Scope&) = delete;
		Scope& operator=(const Scope&) = delete;
	};
}
