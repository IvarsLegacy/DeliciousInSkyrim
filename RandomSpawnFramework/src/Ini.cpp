#include "Ini.h"
#include "Settings.h"

namespace RSF
{
	// cut a trailing comment: ';' or '#' at the start or after whitespace (so "0x12~A.esp" stays intact)
	static std::string StripComment(const std::string& a_line)
	{
		for (std::size_t i = 0; i < a_line.size(); ++i) {
			char c = a_line[i];
			if ((c == ';' || c == '#') && (i == 0 || a_line[i - 1] == ' ' || a_line[i - 1] == '\t'))
				return a_line.substr(0, i);
		}
		return a_line;
	}

	bool Ini::Load(const std::filesystem::path& a_path)
	{
		_sections.clear();
		std::ifstream in(a_path, std::ios::binary);
		if (!in) return false;
		std::string line;
		bool        first = true;
		while (std::getline(in, line)) {
			if (first) {  // UTF-8 BOM
				if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF && static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF)
					line = line.substr(3);
				first = false;
			}
			auto t = Trim(StripComment(line));
			if (t.empty()) continue;
			if (t.front() == '[') {
				auto end = t.find(']');
				Section s;
				s.name = Trim(t.substr(1, end == std::string::npos ? std::string::npos : end - 1));
				_sections.push_back(std::move(s));
				continue;
			}
			auto eq = t.find('=');
			if (eq == std::string::npos) continue;
			if (_sections.empty()) _sections.push_back(Section{});  // keys before the first section
			_sections.back().keys.emplace_back(Lower(Trim(t.substr(0, eq))), Trim(t.substr(eq + 1)));
		}
		return true;
	}

	const Ini::Section* Ini::Find(std::string_view a_section) const
	{
		auto want = Lower(a_section);
		for (const auto& s : _sections)
			if (Lower(s.name) == want) return &s;
		return nullptr;
	}

	std::vector<const Ini::Section*> Ini::WithPrefix(std::string_view a_prefix) const
	{
		std::vector<const Section*> out;
		auto                        p = Lower(a_prefix);
		for (const auto& s : _sections) {
			auto n = Lower(s.name);
			if (n.size() > p.size() && n.compare(0, p.size(), p) == 0) out.push_back(&s);
		}
		return out;
	}

	std::optional<std::string> Ini::Raw(const Section& a_section, std::string_view a_key)
	{
		auto k = Lower(a_key);
		// the last occurrence wins, like the Windows profile API
		for (auto it = a_section.keys.rbegin(); it != a_section.keys.rend(); ++it)
			if (it->first == k) return it->second;
		return std::nullopt;
	}

	std::optional<std::string> Ini::Raw(std::string_view a_section, std::string_view a_key) const
	{
		auto s = Find(a_section);
		return s ? Raw(*s, a_key) : std::nullopt;
	}

	std::optional<int> Ini::ParseInt(std::string_view a_text)
	{
		auto t = Trim(a_text);
		if (t.empty()) return std::nullopt;
		try {
			std::size_t pos = 0;
			int         v = 0;
			if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X'))
				v = static_cast<int>(std::stoul(t.substr(2), &pos, 16)), pos += 2;
			else
				v = std::stoi(t, &pos, 10);
			return v;
		} catch (...) {
			return std::nullopt;
		}
	}

	std::optional<float> Ini::ParseFloat(std::string_view a_text)
	{
		auto t = Trim(a_text);
		if (t.empty()) return std::nullopt;
		if (t.back() == '%') t.pop_back();
		std::replace(t.begin(), t.end(), ',', '.');
		try {
			return std::stof(t);
		} catch (...) {
			return std::nullopt;
		}
	}

	std::string Ini::Str(const Section& a_section, std::string_view a_key, std::string_view a_def)
	{
		auto v = Raw(a_section, a_key);
		return v ? *v : std::string(a_def);
	}
	int Ini::Int(const Section& a_section, std::string_view a_key, int a_def)
	{
		auto v = Raw(a_section, a_key);
		auto p = v ? ParseInt(*v) : std::nullopt;
		return p ? *p : a_def;
	}
	float Ini::Float(const Section& a_section, std::string_view a_key, float a_def)
	{
		auto v = Raw(a_section, a_key);
		auto p = v ? ParseFloat(*v) : std::nullopt;
		return p ? *p : a_def;
	}
	bool Ini::Bool(const Section& a_section, std::string_view a_key, bool a_def)
	{
		auto v = Raw(a_section, a_key);
		if (!v) return a_def;
		auto l = Lower(*v);
		if (l == "1" || l == "true" || l == "yes" || l == "on" || l == "ja") return true;
		if (l == "0" || l == "false" || l == "no" || l == "off" || l == "nein") return false;
		return a_def;
	}

	std::string Ini::Str(std::string_view a_section, std::string_view a_key, std::string_view a_def) const
	{
		auto s = Find(a_section);
		return s ? Str(*s, a_key, a_def) : std::string(a_def);
	}
	int Ini::Int(std::string_view a_section, std::string_view a_key, int a_def) const
	{
		auto s = Find(a_section);
		return s ? Int(*s, a_key, a_def) : a_def;
	}
	float Ini::Float(std::string_view a_section, std::string_view a_key, float a_def) const
	{
		auto s = Find(a_section);
		return s ? Float(*s, a_key, a_def) : a_def;
	}
	bool Ini::Bool(std::string_view a_section, std::string_view a_key, bool a_def) const
	{
		auto s = Find(a_section);
		return s ? Bool(*s, a_key, a_def) : a_def;
	}
}
