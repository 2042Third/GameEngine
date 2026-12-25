#pragma once

#include <Strata/Core/Base.h>

#include <nlohmann/json_fwd.hpp>

#include <atomic>
#include <chrono>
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

	// Whose habits of installing programs Blender::GetInstallPlaces follows.
	enum class BlenderSystem : uint8_t
	{
		Windows = 0,
		MacOS,
		Linux
	};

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
		// Blender, or "" for the newest one found, "TakeEverySave": whether saves are taken by themselves }.
		SettingsSection MakeSettingsSection();
		// Whether every save in a window Strata opened is taken by itself (BlenderBridge); true until the person turns it off.
		bool TakesEverySave(const EditorPreferences& preferences);
		nlohmann::json MakePreferences(const std::string& program, bool takesEverySave); // The section's value

		std::string ToString(const BlenderVersion& version); // "4.5.18"
		// The version in what "blender --version" prints ("Blender 4.5.18 LTS").
		std::optional<BlenderVersion> ParseVersion(std::string_view output);

		// The program a path stands for: itself; blender.exe beside blender-launcher.exe (which starts it and ends, so nobody
		// could wait for it); the program in a folder that holds one, such as an unpacked download or macOS's Blender.app.
		// A bare name is looked up in PATH, never among the folders and programs of the current directory. Nothing, with the
		// reason, when there is no such program or it is a batch file.
		std::optional<std::filesystem::path> ResolveProgram(const std::filesystem::path& path, std::string* outError = nullptr);
		// What a person typed or pasted, without the spaces and the pair of quotes around it: Windows Explorer's Copy as Path
		// puts quotes round every path.
		std::string CleanProgram(std::string_view text);
		// Whether a path names the same program wherever Strata starts: a whole one, or a bare name (looked up in PATH). A
		// preference that names a program from the current directory would let the folder Strata starts in choose what runs.
		bool IsLastingProgram(const std::filesystem::path& path);

		// The program in a Linux desktop entry's Exec line; nothing for entries without an absolute path.
		std::optional<std::filesystem::path> ParseDesktopEntryProgram(std::string_view entry);
		// What a sandbox around the program means for Strata, by its path on Linux (Flatpak, Snap); empty for programs without one.
		std::string DescribeSandbox(const std::filesystem::path& program);
		// Where a system's installers put Blender below `roots`: Windows' "Program Files" folders; "/" on macOS and Linux, with the
		// person's home directory. Reads the file system; not every path exists.
		std::vector<std::filesystem::path> GetInstallPlaces(BlenderSystem system, const std::vector<std::filesystem::path>& roots,
			const std::optional<std::filesystem::path>& home);
		// Where Blender may be on this machine: the program registered for .blend files, the usual folders, PATH. Reads the
		// file system; not every path exists. STRATA_BLENDER_PLACES replaces them all.
		std::vector<std::filesystem::path> GetUsualPlaces();

		// Asks a program for its version by running it, for at most `limit` and until `cancelled`; it is ended then. Never on the
		// main thread.
		BlenderInstallation Inspect(const std::filesystem::path& program, const std::atomic<bool>& cancelled,
			std::chrono::milliseconds limit = std::chrono::seconds(20));
		// How a program is asked for its version: Inspect, unless a test describes another machine. `cancelled` turns true when
		// nobody waits for the answer any more (the editor closes).
		using InspectFunction = std::function<BlenderInstallation(const std::filesystem::path& program, const std::atomic<bool>& cancelled)>;
		// The Blenders among the candidates, each once and asked with `inspect`: usable ones first, those without a sandbox and
		// the newest first; no further ones are asked once it is cancelled. Never on the main thread.
		std::vector<BlenderInstallation> FindInstallations(const std::vector<std::filesystem::path>& candidates, const InspectFunction& inspect,
			const std::atomic<bool>& cancelled);

	}

	// Where a machine's Blenders may be and how one is asked: this machine's, unless a test describes another. Both are called
	// on jobs.
	struct BlenderMachine
	{
		std::function<std::vector<std::filesystem::path>()> GetPlaces = Blender::GetUsualPlaces;
		Blender::InspectFunction Inspect = [](const std::filesystem::path& program, const std::atomic<bool>& cancelled) { return Blender::Inspect(program, cancelled); };
	};

	// Which Blender the editor uses, and the search for the ones on this machine, which runs on an I/O job because it runs
	// each one it finds. Nothing is looked for before someone asks (Search). Main thread only.
	class BlenderPrograms
	{
	public:
		// The person's choice is the preferences' Editor.Blender section; `preferences` outlives this. Without a machine: this one.
		explicit BlenderPrograms(EditorPreferences& preferences, Ref<const BlenderMachine> machine = nullptr);
		// A search that still runs ends soon, whatever a program does: quitting waits for it.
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
		// Turns true when this is destroyed: for jobs that ask a program (BlenderMachine::Inspect).
		const Ref<const std::atomic<bool>>& GetCancelled() const { return m_CancelledView; }

		// The one Strata uses, and why that one. A named program that cannot be used is still the one, with its Problem: another
		// Blender in its place would surprise. Nothing for BlenderSource::None.
		std::optional<BlenderInstallation> GetProgram() const;
		BlenderSource GetSource() const;
		// What the preference names (empty: the newest one found).
		std::string GetUserProgram() const;
		// Sets the preference (empty: the newest one found). `program` is what the person named: it must resolve
		// (Blender::ResolveProgram) from everywhere (Blender::IsLastingProgram), and is kept clean (Blender::CleanProgram).
		// Whether it is a Blender Strata can use only running it tells: blender.setProgram asks first.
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
		Ref<std::atomic<bool>> m_Cancelled = CreateRef<std::atomic<bool>>(false); // Shared with the jobs, which outlive this
		Ref<const std::atomic<bool>> m_CancelledView = m_Cancelled;
		Ref<SearchState> m_Search;
		std::vector<BlenderInstallation> m_Found;
		std::string m_SearchedFor; // GetNamedProgram when the last search began
		bool m_Searched = false;
		uint64_t m_Version = 0;
		mutable std::optional<NamedProgram> m_Named;
	};

}
