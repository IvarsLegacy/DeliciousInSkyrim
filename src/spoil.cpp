#include "addons.h"
#include "spoil.h"
#include "story.h"
#include <fstream>

namespace DIS::Spoil
{
	namespace
	{
		struct Cfg
		{
			bool                          loaded{ false };
			std::map<std::string, double> cats, items, dishCats;
			double                        dishDefault{ 48.0 }, coldDish{ 96.0 }, iceMult{ 2.0 }, iceMultFresh{ 3.0 };
			std::set<std::string>         freshCats;
		} g_c;

		void Load()
		{
			if (g_c.loaded) return;
			g_c.loaded = true;
			try {
				std::ifstream f(Data::Directory() / "spoilage.json");
				if (!f) {
					logger::warn("spoil: spoilage.json missing - nothing spoils");
					return;
				}
				json j = json::parse(f, nullptr, true, true);
				Addons::Overlay(j, "data/spoilage.json");
				for (auto& [k, v] : j.value("categories", json::object()).items())
					if (v.is_number()) g_c.cats[k] = v.get<double>();
				for (auto& [k, v] : j.value("items", json::object()).items())
					if (v.is_number()) g_c.items[k] = v.get<double>();
				auto d = j.value("dishes", json::object());
				g_c.dishDefault = d.value("default", 48.0);
				g_c.coldDish = d.value("cold", 96.0);
				for (auto& [k, v] : d.value("categories", json::object()).items())
					if (v.is_number()) g_c.dishCats[k] = v.get<double>();
				auto ic = j.value("iceCellar", json::object());
				g_c.iceMult = ic.value("mult", 2.0);
				g_c.iceMultFresh = ic.value("multFresh", 3.0);
				for (auto& c : ic.value("freshCategories", json::array()))
					if (c.is_string()) g_c.freshCats.insert(c.get<std::string>());
				logger::info("spoil: {} categories, {} item overrides", g_c.cats.size(), g_c.items.size());
			} catch (const std::exception& e) {
				logger::error("spoil: spoilage.json: {}", e.what());
			}
		}

		std::string Key(char src, const std::string& id, int star) { return std::format("{}|{}|{}", src, id, star); }

		std::string Name(const Catalog& cat, const std::string& id, bool dish)
		{
			if (dish)
				if (auto d = cat.FindDish(id)) return d->name;
			return cat.ItemName(id);
		}
	}

	double ShelfHours(const Catalog& cat, const std::string& id, bool dish, bool iceCellar)
	{
		Load();
		if (dish) {
			auto d = cat.FindDish(id);
			if (!d) return 0.0;
			if (d->station == "icebarrel") return g_c.coldDish;   // ice cream etc. live on the cold shelves of the ice cellar
			auto it = g_c.dishCats.find(d->category);
			double h = it != g_c.dishCats.end() ? it->second : g_c.dishDefault;
			return h > 0.0 && iceCellar ? h * g_c.iceMult : h;
		}
		double h = 0.0;
		std::string catg;
		if (auto it = g_c.items.find(id); it != g_c.items.end()) h = it->second;
		if (auto item = cat.FindItem(id)) {
			catg = item->category;
			if (!g_c.items.contains(id))
				if (auto c = g_c.cats.find(catg); c != g_c.cats.end()) h = c->second;
		}
		if (h <= 0.0) return 0.0;
		if (iceCellar) h *= g_c.freshCats.contains(catg) ? g_c.iceMultFresh : g_c.iceMult;
		return h;
	}

	std::vector<std::string> Tick(const Catalog& cat, State& st, const Effects&, double now, bool iceCellar)
	{
		Load();
		std::vector<std::string> out;
		auto& lots = st.flags["spoil"];
		if (!lots.is_object()) lots = json::object();
		std::map<std::string, int> gone;   // name -> spoiled count (one message per item)
		std::set<std::string>      seen;
		bool                       changed = false;

		auto run = [&](StockMap& m, char src, bool dish) {
			for (auto& [id, row] : m) {
				double life = ShelfHours(cat, id, dish, iceCellar);
				if (life <= 0.0) continue;
				for (int s = 1; s <= kStars; ++s) {
					int  have = row[s - 1];
					auto key = Key(src, id, s);
					seen.insert(key);
					auto& arr = lots[key];
					if (!arr.is_array()) arr = json::array();
					int sum = 0;
					for (auto& l : arr) sum += l[1].get<int>();
					if (have > sum) {   // new food came in
						arr.push_back({ now + life, have - sum });
						changed = true;
					} else if (have < sum) {   // food was used: oldest first
						int take = sum - have;
						while (take > 0 && !arr.empty()) {
							int q = arr[0][1].get<int>();
							if (q <= take) take -= q, arr.erase(arr.begin());
							else arr[0][1] = q - take, take = 0;
						}
						changed = true;
					}
					// expiry
					int spoiled = 0;
					while (!arr.empty() && arr[0][0].get<double>() <= now) {
						spoiled += arr[0][1].get<int>();
						arr.erase(arr.begin());
					}
					if (spoiled > 0) {
						State::Remove(m, id, s, (std::min)(spoiled, row[s - 1]));
						gone[Name(cat, id, dish)] += spoiled;
						changed = true;
					}
				}
			}
		};
		run(st.stock, 's', false);
		run(st.dishes, 'd', true);
		// lots of items that left the stock entirely
		for (auto it = lots.begin(); it != lots.end();) {
			if (!seen.contains(it.key()) || !it->is_array() || it->empty()) {
				it = lots.erase(it);
				changed = true;
			} else ++it;
		}
		if (!gone.empty()) {
			State::Prune(st.stock);
			State::Prune(st.dishes);
			std::string list;
			for (auto& [n, q] : gone) list += std::format("{}{} {}", list.empty() ? "" : ", ", q, n);
			out.push_back(std::format("Spoiled and thrown away: {}.", list));
			logger::info("spoil: {}", list);
			Story::Emit("EV_SPOILED", { { "items", static_cast<int>(gone.size()) } });   // 18.12.: Lumi explains spoiling once
		}
		if (changed) st.Touch();
		return out;
	}

	Next NextFor(const State& st, const std::string& id, bool dish, double now)
	{
		Next n;
		auto it = st.flags.find("spoil");
		if (it == st.flags.end() || !it->is_object()) return n;
		double best = -1.0;
		int    qty = 0;
		for (int s = 1; s <= kStars; ++s) {
			auto k = it->find(Key(dish ? 'd' : 's', id, s));
			if (k == it->end() || !k->is_array() || k->empty()) continue;
			double t = (*k)[0][0].get<double>();
			int    q = (*k)[0][1].get<int>();
			if (best < 0.0 || t < best - 0.01) best = t, qty = q;
			else if (std::abs(t - best) <= 0.01) qty += q;
		}
		if (best >= 0.0) n.hours = (std::max)(0.0, best - now), n.qty = qty;
		return n;
	}

	void DebugAge(State& st, double hours)
	{
		auto it = st.flags.find("spoil");
		if (it == st.flags.end() || !it->is_object()) return;
		for (auto& [k, arr] : it->items())
			if (arr.is_array())
				for (auto& lot : arr)
					if (lot.is_array() && !lot.empty() && lot[0].is_number()) lot[0] = lot[0].get<double>() - hours;
		st.Touch();
	}
}
