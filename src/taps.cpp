#include "taps.h"

namespace DIS::Taps
{
	namespace
	{
		json& List(State& st)
		{
			auto& j = st.flags["taps"];
			if (!j.is_array()) j = json::array();
			return j;
		}
	}

	bool IsCask(const Catalog& cat, const std::string& id)
	{
		auto d = cat.FindDish(id);
		return d && d->cask && d->outputIsDish;
	}

	int Portions(const Catalog& cat, const std::string& id)
	{
		auto d = cat.FindDish(id);
		return d && d->cask ? d->outputQty : 0;
	}

	int Built(const Effects& fx)
	{
		auto it = fx.numbers.find("tapCasks");
		return (std::max)(1, it != fx.numbers.end() ? static_cast<int>(it->second) : 1);
	}

	int Held(const State& st)
	{
		auto it = st.flags.find("taps");
		if (it == st.flags.end() || !it->is_array()) return 0;
		std::map<std::pair<std::string, int>, int> sum;
		for (auto& t : *it)
			if (t.is_object()) sum[{ t.value("id", std::string{}), t.value("star", 1) }] += (std::max)(0, t.value("left", 0));
		int n = 0;
		for (auto& [k, v] : sum) n += (std::min)(v, State::Count(st.dishes, k.first, k.second));
		return n;
	}

	namespace
	{
		json Reconciled(const State& st, bool& changed)   // copy of the cask list with served portions taken out
		{
			changed = false;
			auto it = st.flags.find("taps");
			if (it == st.flags.end() || !it->is_array()) return json::array();
			json L = *it;
			std::map<std::pair<std::string, int>, int> sum;
			for (auto& t : L) sum[{ t.value("id", std::string{}), t.value("star", 1) }] += (std::max)(0, t.value("left", 0));
			for (auto& [k, v] : sum) {
				int over = v - State::Count(st.dishes, k.first, k.second);   // served from the casks (loose portions went first)
				for (auto& t : L) {
					if (over <= 0) break;
					if (t.value("id", std::string{}) != k.first || t.value("star", 1) != k.second) continue;
					int l = t.value("left", 0), d = (std::min)(l, over);
					t["left"] = l - d; over -= d; changed = true;
				}
			}
			json keep = json::array();
			for (auto& t : L)
				if (t.value("left", 0) > 0) keep.push_back(t);
				else changed = true;
			return keep;
		}
	}

	void Reconcile(State& st)
	{
		bool changed = false;
		auto keep = Reconciled(st, changed);
		if (changed) { List(st) = keep; st.Touch(); }
	}

	int Busy(const Catalog& cat, const State& st)
	{
		bool changed = false;
		int n = static_cast<int>(Reconciled(st, changed).size());
		for (auto& e : st.aging)
			if (e.isDish && IsCask(cat, e.outputId)) {
				int per = (std::max)(1, Portions(cat, e.outputId));
				n += (e.qty + per - 1) / per;
			}
		return n;
	}

	int Free(const Catalog& cat, const State& st, const Effects& fx) { return (std::max)(0, Built(fx) - Busy(cat, st)); }
	void Fill(const Catalog& cat, State& st, const std::string& id, int star, int portions)
	{
		int per = (std::max)(1, Portions(cat, id));
		auto& L = List(st);
		while (portions > 0) {
			int n = (std::min)(per, portions);
			L.push_back({ { "id", id }, { "star", star }, { "left", n }, { "of", per } });
			portions -= n;
		}
		st.Touch();
	}

	json Json(const Catalog& cat, State& st, const Effects& fx)
	{
		Reconcile(st);
		json casks = json::array();
		for (auto& t : List(st)) {
			auto id = t.value("id", std::string{});
			casks.push_back({ { "id", id }, { "name", cat.ItemName(id) }, { "star", t.value("star", 1) }, { "left", t.value("left", 0) },
				{ "of", t.value("of", Portions(cat, id)) } });
		}
		int busy = Busy(cat, st);
		return { { "built", Built(fx) }, { "busy", busy }, { "free", (std::max)(0, Built(fx) - busy) }, { "casks", casks } };
	}
}
