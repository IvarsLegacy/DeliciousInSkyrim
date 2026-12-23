#include "RandomEngine.h"

namespace RSF
{
	RandomEngine::RandomEngine() :
		_gen(std::random_device{}() ^ (static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) << 1))
	{}

	RandomEngine::RandomEngine(std::uint64_t a_seed) :
		_gen(a_seed)
	{}

	bool RandomEngine::Chance(float a_percent)
	{
		if (a_percent <= 0.0f) return false;
		if (a_percent >= 100.0f) return true;
		return Real(0.0f, 100.0f) < a_percent;
	}

	int RandomEngine::Range(int a_min, int a_max)
	{
		if (a_max <= a_min) return a_min;
		return std::uniform_int_distribution<int>(a_min, a_max)(_gen);
	}

	float RandomEngine::Real(float a_min, float a_max)
	{
		if (a_max <= a_min) return a_min;
		return std::uniform_real_distribution<float>(a_min, a_max)(_gen);
	}

	int RandomEngine::WeightedIndex(const std::vector<float>& a_weights)
	{
		double total = 0.0;
		for (auto w : a_weights)
			if (w > 0.0f) total += w;
		if (total <= 0.0) return -1;
		double r = std::uniform_real_distribution<double>(0.0, total)(_gen);
		for (std::size_t i = 0; i < a_weights.size(); ++i) {
			if (a_weights[i] <= 0.0f) continue;
			r -= a_weights[i];
			if (r < 0.0) return static_cast<int>(i);
		}
		// rounding: last positive entry
		for (std::size_t i = a_weights.size(); i-- > 0;)
			if (a_weights[i] > 0.0f) return static_cast<int>(i);
		return -1;
	}

	std::uint64_t RandomEngine::MakeSeed(std::uint32_t a_baseSeed, std::uint32_t a_generation, std::string_view a_salt)
	{
		// FNV-1a over the salt, mixed with seed and generation
		std::uint64_t h = 1469598103934665603ull;
		for (unsigned char c : a_salt) {
			h ^= c;
			h *= 1099511628211ull;
		}
		h ^= (static_cast<std::uint64_t>(a_baseSeed) << 32) | a_generation;
		h *= 1099511628211ull;
		return h;
	}

	RandomEngine& GlobalRng()
	{
		static RandomEngine rng;
		return rng;
	}
}
