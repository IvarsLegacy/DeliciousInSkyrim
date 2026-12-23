#include "util.h"
#include "toast.h"

#ifdef PlaySound
#	undef PlaySound  // windows.h macro would turn RE::PlaySound into RE::PlaySoundA
#endif

namespace DIS
{
	namespace Rng
	{
		namespace
		{
			std::mt19937& Engine()
			{
				static std::mt19937 e{ std::random_device{}() };
				return e;
			}
			std::mutex g_rngLock;
		}

		double Uniform()
		{
			std::scoped_lock l(g_rngLock);
			return std::uniform_real_distribution<double>(0.0, 1.0)(Engine());
		}

		int Range(int lo, int hi)
		{
			if (hi < lo) std::swap(lo, hi);
			std::scoped_lock l(g_rngLock);
			return std::uniform_int_distribution<int>(lo, hi)(Engine());
		}

		bool Chance(double p)
		{
			if (p <= 0.0) return false;
			if (p >= 1.0) return true;
			return Uniform() < p;
		}

		int RandomRound(double x)
		{
			double f = std::floor(x);
			return static_cast<int>(f) + (Chance(x - f) ? 1 : 0);
		}

		std::array<double, kStars> StarDistribution(double mu, double sigma, int cap)
		{
			cap = std::clamp(cap, 1, kStars);
			sigma = (std::max)(0.05, sigma);
			std::array<double, kStars> p{};
			double sum = 0.0;
			for (int s = 1; s <= cap; ++s) {
				double d = s - mu;
				p[s - 1] = std::exp(-(d * d) / (2.0 * sigma * sigma));
				sum += p[s - 1];
			}
			if (sum <= 0.0) {  // mu far outside: everything on the nearest end
				p.fill(0.0);
				p[mu >= cap ? cap - 1 : 0] = 1.0;
				return p;
			}
			for (auto& v : p) v /= sum;
			return p;
		}

		int RollStar(double mu, double sigma, int cap)
		{
			auto p = StarDistribution(mu, sigma, cap);
			double r = Uniform(), acc = 0.0;
			for (int s = 1; s <= kStars; ++s) {
				acc += p[s - 1];
				if (r < acc) return s;
			}
			for (int s = kStars; s >= 1; --s)
				if (p[s - 1] > 0.0) return s;
			return 1;
		}

		int Weighted(const std::vector<double>& w)
		{
			double sum = 0.0;
			for (auto v : w) sum += (std::max)(0.0, v);
			if (sum <= 0.0) return -1;
			double r = Uniform() * sum, acc = 0.0;
			for (std::size_t i = 0; i < w.size(); ++i) {
				acc += (std::max)(0.0, w[i]);
				if (r < acc) return static_cast<int>(i);
			}
			for (std::size_t i = w.size(); i-- > 0;)
				if (w[i] > 0.0) return static_cast<int>(i);
			return -1;
		}
	}

	namespace Game
	{
		double GameHours()
		{
			auto c = RE::Calendar::GetSingleton();
			return c ? c->GetHoursPassed() : 0.0;
		}

		double GameHourOfDay()
		{
			auto c = RE::Calendar::GetSingleton();
			return (c && c->gameHour) ? c->gameHour->value : 12.0;
		}

		bool IsNightHour(int nightStart, int nightEnd)
		{
			double h = GameHourOfDay();
			if (nightStart > nightEnd) return h >= nightStart || h < nightEnd;
			return h >= nightStart && h < nightEnd;
		}

		void AdvanceMinutes(double minutes)
		{
			if (minutes <= 0.0) return;
			auto c = RE::Calendar::GetSingleton();
			if (!c || !c->gameHour || !c->gameDaysPassed) return;
			double hours = minutes / 60.0;
			// the calendar wraps GameHour past 24 into the next day itself; GameDaysPassed is a separate counter
			c->gameHour->value += static_cast<float>(hours);
			c->gameDaysPassed->value += static_cast<float>(hours / 24.0);
		}

		void Notify(const std::string& text)
		{
			if (!text.empty()) Toast::Push(text, false);
		}

		void NotifySystem(const std::string& text)
		{
			if (!text.empty()) Toast::Push(text, true);
		}

		void PlayUISound(const char* editorId)
		{
			if (editorId && *editorId) RE::PlaySound(editorId);
		}

		int PlayerGold()
		{
			auto player = RE::PlayerCharacter::GetSingleton();
			auto gold = RE::TESForm::LookupByID<RE::TESBoundObject>(0x0000000F);
			if (!player || !gold) return 0;
			auto counts = player->GetInventoryCounts([gold](RE::TESBoundObject& o) { return &o == gold; });
			auto it = counts.find(gold);
			return it != counts.end() ? it->second : 0;
		}

		bool RemovePlayerGold(int amount)
		{
			if (amount <= 0) return true;
			auto player = RE::PlayerCharacter::GetSingleton();
			auto gold = RE::TESForm::LookupByID<RE::TESBoundObject>(0x0000000F);
			if (!player || !gold || PlayerGold() < amount) return false;
			player->RemoveItem(gold, amount, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
			return true;
		}

		RE::TESBoundObject* ResolveVanilla(const VanillaRef& v)
		{
			auto dh = RE::TESDataHandler::GetSingleton();
			RE::TESForm* f = nullptr;
			if (dh && v.formId && !v.master.empty()) f = dh->LookupForm(v.formId & 0x00FFFFFF, v.master);
			if (!f && !v.editorId.empty()) f = RE::TESForm::LookupByEditorID(v.editorId);
			return f ? f->As<RE::TESBoundObject>() : nullptr;
		}

		RE::TESGlobal* FindGlobal(const char* editorId, std::uint32_t fallbackLocalId, const char* fallbackPlugin)
		{
			auto g = RE::TESForm::LookupByEditorID<RE::TESGlobal>(editorId);
			if (!g && fallbackLocalId && fallbackPlugin) {
				if (auto dh = RE::TESDataHandler::GetSingleton()) {
					auto f = dh->LookupForm(fallbackLocalId, fallbackPlugin);
					// only accept the fallback if it really is the global we expect (the plugin may have changed)
					if (f && f->Is(RE::FormType::Global)) {
						auto cand = f->As<RE::TESGlobal>();
						const char* eid = cand->GetFormEditorID();
						if (!eid || !*eid || _stricmp(eid, editorId) == 0) g = cand;
					}
				}
			}
			return g;
		}
	}

	std::string Stars(int n) { return std::format("{}-star", std::clamp(n, 1, kStars)); }

	std::string Lower(std::string s)
	{
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}
}
