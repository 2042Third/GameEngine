#pragma once

#include <Strata/Core/Base.h>

#include <compare>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorPreferences;
	struct SettingsSection;

	struct BlenderVersion
	{
		uint32_t Major = 0;
		uint32_t Minor = 0;
		uint32_t Patch = 0;

		auto operator<=>(const BlenderVersion&) const = default;
	};

	// A Blender on this machine, as it told about itself when it was run with --version.
	struct BlenderInstallation
	{
		std::filesystem::path Program;
		std::optional<BlenderVersion> Version; // Nothing: not asked yet, or it did not tell
		std::string Problem; // Why Strata cannot use it, a sentence; empty when it can
		std::string Warning; // What may go wrong with it, a sentence or two (a Flatpak's or Snap's sandbox); empty for none

		// Asked, and new enough.
		bool IsUsable() const { return Version && Problem.empty(); }
	};

	// Which Blender Strata uses, in the order they win.
	enum class BlenderSource : uint8_t
	{
		None = 0,    // No Blender that Strata can use was found, or nobody looked yet
		Environment, // STRATA_BLENDER
		User,        // The person's preference (Editor.Blender: blender.setProgram, Preferences > Blender)
		Found        // The newest one found on this machine
	};

	const char* BlenderSourceToString(BlenderSource source);

	// The person's Blender, which makes and changes animations of the project's characters (Blender/ holds the scripts it runs).
	// It is always the person's program: named by STRATA_BLENDER, by their preference, or the newest found where installers put
	// it. A project cannot name one, because a project may come from someone else and opening it must not choose what runs.
	namespace Blender
	{

		// The preference section that keeps the person's choice.
		inline constexpr const char* c_SettingsSection = "Editor.Blender";
		inline constexpr const char* c_EnvironmentVariable = "STRATA_BLENDER";
		// Paths, separated as PATH's are, looked at in place of this machine's usual places: for scripted editors and tests, which
		// must not run what happens to be installed.
		inline constexpr const char* c_PlacesVariable = "STRATA_BLENDER_PLACES";
		// Blender 4.5 LTS: actions have slots and layers since 4.4, which Blender/'s scripts read.
		inline constexpr BlenderVersion c_OldestVersion = { 4, 5, 0 };

		// The preference section (a user section, registered by EditorPreferences::RegisterSections): { "Program": the path of
		// Blender, or "" for the newest one found }.
		SettingsSection MakeSettingsSection();

		std::string ToString(const BlenderVersion& version); // "4.5.18"
		// The version in what "blender --version" prints ("Blender 4.5.18 LTS").
		std::optional<BlenderVersion> ParseVersion(std::string_view output);

		// The program a path stands for: itself; blender.exe beside blender-launcher.exe (which starts it and ends, so nobody
		// could wait for it); the program in a folder that holds one, such as an unpacked download or macOS's Blender.app.
		// A bare name is looked up in PATH. Nothing, with the reason, when there is no such program or it is a batch file.
		std::optional<std::filesystem::path> ResolveProgram(const std::filesystem::path& path, std::string* outError = nullptr);

		// The program in a Linux desktop entry's Exec line; nothing for entries without an absolute path.
		std::optional<std::filesystem::path> ParseDesktopEntryProgram(std::string_view entry);
		// Where Blender may be on this machine: the program registered for .blend files, the usual folders, PATH. Reads the
		// file system; not every path exists. STRATA_BLENDER_PLACES replaces them all.
		std::vector<std::filesystem::path> GetUsualPlaces();

		// Asks a program for its version by running it, for at most 20 seconds. Never on the main thread.
		BlenderInstallation Inspect(const std::filesystem::path& program);
		// The Blenders among the candidates, each once and asked with `inspect`: usable ones first, those without a sandbox and
		// the newest first. Never on the main thread.
		std::vector<BlenderInstallation> FindInstallations(const std::vector<std::filesystem::path>& candidates,
			const std::function<BlenderInstallation(const std::filesystem::path& program)>& inspect = Inspect);

	}

	// Where a machine's Blenders may be and how one is asked: this machine's, unless a test describes another. Both are called
	// on jobs.
	struct BlenderMachine
	{
		std::function<std::vector<std::filesystem::path>()> GetPlaces = Blender::GetUsualPlaces;
		std::function<BlenderInstallation(const std::filesystem::path& program)> Inspect = Blender::Inspect;
	};

	// Which Blender the editor uses, and the search for the ones on this machine, which runs on an I/O job because it runs
	// each one it finds. Nothing is looked for before someone asks (Search). Main thread only.
	class BlenderPrograms
	{
	public:
		// The person's choice is the preferences' Editor.Blender section; `preferences` outlives this. Without a machine: this one.
		explicit BlenderPrograms(EditorPreferences& preferences, Ref<const BlenderMachine> machine = nullptr);
		~BlenderPrograms();

		BlenderPrograms(const BlenderPrograms&) = delete;
		BlenderPrograms& operator=(const BlenderPrograms&) = delete;

		// Looks for Blenders in the background, those that STRATA_BLENDER and the preference name included. While a search
		// runs, another one follows it only when the choice changed since.
		void Search();
		// Once per frame: takes a finished search, and asks a newly chosen program for its version.
		void Update();
		bool IsSearching() const { return m_Search != nullptr; }
		bool HasSearched() const { return m_Searched; }
		// What the last search found: usable ones first, the newest first.
		const std::vector<BlenderInstallation>& GetFound() const { return m_Found; }
		// Changes with every finished search.
		uint64_t GetVersion() const { return m_Version; }
		const Ref<const BlenderMachine>& GetMachine() const { return m_Machine; }

		// The one Strata uses, and why that one. A named program that cannot be used is still the one, with its Problem: another
		// Blender in its place would surprise. Nothing for BlenderSource::None.
		std::optional<BlenderInstallation> GetProgram() const;
		BlenderSource GetSource() const;
		// What the preference names (empty: the newest one found).
		std::string GetUserProgram() const;
		// Sets the preference (empty: the newest one found). `program` is what the person named: it must resolve
		// (Blender::ResolveProgram). Whether it is a Blender Strata can use only running it tells: blender.setProgram asks first.
		bool SetUserProgram(const std::string& program, std::string* outError = nullptr);
	private:
		struct SearchState;
		// GetProgram's answer for a named program, which looks at the disk: kept until the name or the search changes, since the
		// Preferences page asks every frame.
		struct NamedProgram
		{
			std::string Name;
			uint64_t Version = 0;
			BlenderInstallation Installation;
		};

		// The path STRATA_BLENDER or the preference names; empty for neither.
		std::string GetNamedProgram() const;
	private:
		EditorPreferences& m_Preferences;
		Ref<const BlenderMachine> m_Machine;
		Ref<SearchState> m_Search;
		std::vector<BlenderInstallation> m_Found;
		std::string m_SearchedFor; // GetNamedProgram when the last search began
		bool m_Searched = false;
		uint64_t m_Version = 0;
		mutable std::optional<NamedProgram> m_Named;
	};

}
