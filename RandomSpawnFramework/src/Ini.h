#pragma once

// Minimal INI reader. Own parser instead of GetPrivateProfileString: no Windows-directory lookup for relative
// paths, works the same under Mod Organizer's virtual file system, and keeps section order (needed for
// [Spawn.*] and [Markers.*] sections).
namespace RSF
{
	class Ini
	{
	public:
		struct Section
		{
			std::string                                      name;  // original spelling
			std::vector<std::pair<std::string, std::string>> keys;  // key lowercase, value trimmed
		};

		bool Load(const std::filesystem::path& a_path);

		[[nodiscard]] const Section*              Find(std::string_view a_section) const;
		[[nodiscard]] std::vector<const Section*> WithPrefix(std::string_view a_prefix) const;  // "Spawn." -> all [Spawn.*]
		[[nodiscard]] const std::vector<Section>& Sections() const { return _sections; }

		[[nodiscard]] std::optional<std::string> Raw(std::string_view a_section, std::string_view a_key) const;
		[[nodiscard]] std::string                Str(std::string_view a_section, std::string_view a_key, std::string_view a_def = "") const;
		[[nodiscard]] int                        Int(std::string_view a_section, std::string_view a_key, int a_def) const;
		[[nodiscard]] float                      Float(std::string_view a_section, std::string_view a_key, float a_def) const;
		[[nodiscard]] bool                       Bool(std::string_view a_section, std::string_view a_key, bool a_def) const;

		static std::optional<std::string> Raw(const Section& a_section, std::string_view a_key);
		static std::string                Str(const Section& a_section, std::string_view a_key, std::string_view a_def = "");
		static int                        Int(const Section& a_section, std::string_view a_key, int a_def);
		static float                      Float(const Section& a_section, std::string_view a_key, float a_def);
		static bool                       Bool(const Section& a_section, std::string_view a_key, bool a_def);

		static std::optional<int>   ParseInt(std::string_view a_text);
		static std::optional<float> ParseFloat(std::string_view a_text);

	private:
		std::vector<Section> _sections;
	};
}
