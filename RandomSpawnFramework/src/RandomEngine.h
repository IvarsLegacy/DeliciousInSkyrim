#pragma once

// Random numbers, chance rolls and weighted selection.
namespace RSF
{
	class RandomEngine
	{
	public:
		RandomEngine();                       // random seed
		explicit RandomEngine(std::uint64_t a_seed);

		bool  Chance(float a_percent);        // 0..100
		int   Range(int a_min, int a_max);    // inclusive
		float Real(float a_min, float a_max);
		// index into a_weights (weights <= 0 are never chosen), -1 when nothing has a positive weight
		int   WeightedIndex(const std::vector<float>& a_weights);

		template <class T>
		void Shuffle(std::vector<T>& a_items) { std::shuffle(a_items.begin(), a_items.end(), _gen); }

		static std::uint64_t MakeSeed(std::uint32_t a_baseSeed, std::uint32_t a_generation, std::string_view a_salt);

	private:
		std::mt19937_64 _gen;
	};

	// Shared engine for everything that is not seeded per profile.
	RandomEngine& GlobalRng();
}
