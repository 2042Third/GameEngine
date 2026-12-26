#include "Editor/Blender/BlenderProgram.h"

#include "Editor/EditorPreferences.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Platform.h>
#include <Strata/Core/Process.h>
#include <Strata/Core/SettingsRegistry.h>
#include <Strata/Core/StringUtils.h>

#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <thread>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr const char* c_ProgramKey = "Program"; // The section's members
		constexpr const char* c_TakeEverySaveKey = "TakeEverySave";
		constexpr size_t c_MaxProgramLength = 4096;
#if defined(ST_PLATFORM_WINDOWS)
		constexpr const char* c_ProgramName = "blender.exe";
		constexpr char c_PathSeparator = ';';
#else
		constexpr const char* c_ProgramName = "blender";
		constexpr char c_PathSeparator = ':';
#endif

		bool Fail(std::string* outError, std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		}

		// The folders in `parent` whose names begin with `prefix`, without case. Empty when there is no such folder.
		std::vector<std::filesystem::path> ListFolders(const std::filesystem::path& parent, std::string_view prefix)
		{
			std::vector<std::filesystem::path> folders;
			std::error_code error;
			for (std::filesystem::directory_iterator entry(parent, std::filesystem::directory_options::skip_permission_denied, error), end;
				!error && entry != end; entry.increment(error))
			{
				std::error_code entryError;
				if (entry->is_directory(entryError) && StringUtils::ToLower(FileSystem::ToUTF8(entry->path().filename())).starts_with(prefix))
					folders.push_back(entry->path());
			}
			std::sort(folders.begin(), folders.end());
			return folders;
		}

	}

	const char* BlenderSourceToString(BlenderSource source)
	{
		switch (source)
		{
			case BlenderSource::None:        return "none";
			case BlenderSource::Environment: return "environment";
			case BlenderSource::User:        return "user";
			case BlenderSource::Found:       return "found";
		}
		return "none";
	}

	namespace Blender
	{

		bool TakesEverySave(const EditorPreferences& preferences)
		{
			const nlohmann::json* value = preferences.FindSection(c_SettingsSection);
			return !value || !value->is_object() || JsonUtils::GetBool(*value, c_TakeEverySaveKey, true);
		}

		nlohmann::json MakePreferences(const std::string& program, bool takesEverySave)
		{
			return { { c_ProgramKey, program }, { c_TakeEverySaveKey, takesEverySave } };
		}

		SettingsSection MakeSettingsSection()
		{
			SettingsSection section;
			section.Id = c_SettingsSection;
			section.Title = "Blender";
			section.Category = "Tools";
			section.Description = "The Blender that Strata opens your characters in, to change their animations and take back what you save there. "
				"Blender 4.5 or newer works.";
			section.Scope = SettingsScope::User;
			section.Schema = {
				{ "type", "object" },
				{ "properties", { { c_ProgramKey, { { "type", "string" }, { "maxLength", c_MaxProgramLength },
					{ "description", "Blender's path (blender.exe, Blender.app or the folder that holds it), or \"\" for the newest one found on this "
						"machine (blender.status); STRATA_BLENDER wins over it" } } },
					{ c_TakeEverySaveKey, { { "type", "boolean" }, { "description", "Whether every save in a Blender window that Strata opened reaches the "
						"project by itself (default true); without it a save waits for Bring In (blender.sync)" } } } } },
				{ "required", { c_ProgramKey } },
				{ "additionalProperties", false } };
			section.MakeDefault = []() { return nlohmann::json { { c_ProgramKey, "" }, { c_TakeEverySaveKey, true } }; };
			section.Read = [](const nlohmann::json& value, uint32_t, std::string* outError) -> std::optional<nlohmann::json>
			{
				const nlohmann::json* program = value.is_object() ? JsonUtils::Find(value, c_ProgramKey) : nullptr;
				// Absent from preferences written before there was the choice.
				const nlohmann::json* takeEverySave = value.is_object() ? JsonUtils::Find(value, c_TakeEverySaveKey) : nullptr;
				if (!program || !program->is_string() || (takeEverySave && !takeEverySave->is_boolean()) || value.size() != (takeEverySave ? 2 : 1))
				{
					Fail(outError, "the value must be { \"Program\": Blender's path or \"\", \"TakeEverySave\": true or false }");
					return std::nullopt;
				}
				const std::string& path = program->get_ref<const std::string&>();
				if (path.size() > c_MaxProgramLength || path.find_first_of(std::string_view("\0\r\n", 3)) != std::string::npos)
				{
					Fail(outError, fmt::format("Program: a path has at most {} characters, and no line break or null character", c_MaxProgramLength));
					return std::nullopt;
				}
				if (!IsLastingProgram(FileSystem::FromUTF8(path)))
				{
					Fail(outError, "Program: a whole path, a name that is looked up in PATH, or \"\"");
					return std::nullopt;
				}
				return value;
			};
			return section;
		}

		std::string ToString(const BlenderVersion& version)
		{
			return fmt::format("{}.{}.{}", version.Major, version.Minor, version.Patch);
		}

		std::optional<BlenderVersion> ParseVersion(std::string_view output)
		{
			// Its line may follow others (a driver's or an add-on's).
			constexpr std::string_view c_Name = "Blender ";
			for (size_t start = 0; start < output.size();)
			{
				const size_t end = std::min(output.find('\n', start), output.size());
				const std::string_view line = output.substr(start, end - start);
				start = end + 1;
				if (!line.starts_with(c_Name))
					continue;
				const char* position = line.data() + c_Name.size();
				const char* const last = line.data() + line.size();
				uint32_t numbers[3] = {};
				size_t count = 0;
				while (count < 3)
				{
					const auto [next, error] = std::from_chars(position, last, numbers[count]);
					if (error != std::errc())
						break;
					count++;
					position = next;
					if (position == last || *position != '.')
						break;
					position++;
				}
				if (count >= 2)
					return BlenderVersion { numbers[0], numbers[1], numbers[2] };
			}
			return std::nullopt;
		}

		std::optional<std::filesystem::path> ResolveProgram(const std::filesystem::path& path, std::string* outError)
		{
			const std::string name = FileSystem::ToUTF8(path);
			if (name.empty())
			{
				Fail(outError, "no program is named");
				return std::nullopt;
			}
			std::filesystem::path program = path;
			std::error_code error;
			// A bare name is a program in PATH, though a folder of the current directory may be called so ("Blender" beside the editor is).
			if (path.has_parent_path() && std::filesystem::is_directory(program, error))
			{
				const std::filesystem::path inside[] = { program / c_ProgramName, program / "Contents" / "MacOS" / "Blender",
					program / "Blender.app" / "Contents" / "MacOS" / "Blender" };
				const auto found = std::find_if(std::begin(inside), std::end(inside), [](const std::filesystem::path& file) { return FileSystem::IsRegularFile(file); });
				if (found == std::end(inside))
				{
					Fail(outError, fmt::format("the folder '{}' holds no Blender", name));
					return std::nullopt;
				}
				program = *found;
			}
			const std::optional<std::filesystem::path> file = Platform::FindProgram(FileSystem::ToUTF8(program));
			if (!file)
			{
				Fail(outError, fmt::format("there is no program '{}'", name));
				return std::nullopt;
			}
			const std::string extension = StringUtils::ToLower(FileSystem::ToUTF8(file->extension()));
			if (extension == ".cmd" || extension == ".bat")
			{
				Fail(outError, fmt::format("'{}' is a batch file; name the Blender program it starts", FileSystem::ToUTF8(*file)));
				return std::nullopt;
			}
			if (StringUtils::ToLower(FileSystem::ToUTF8(file->filename())) == "blender-launcher.exe")
			{
				const std::filesystem::path beside = file->parent_path() / c_ProgramName;
				if (FileSystem::IsRegularFile(beside))
					return beside;
			}
			return file;
		}

		std::string CleanProgram(std::string_view text)
		{
			constexpr std::string_view c_Spaces = " \t\r\n";
			const auto trim = [&text, c_Spaces]()
			{
				const size_t first = text.find_first_not_of(c_Spaces);
				text = first == std::string_view::npos ? std::string_view() : text.substr(first, text.find_last_not_of(c_Spaces) - first + 1);
			};
			trim();
			if (text.size() >= 2 && (text.front() == '"' || text.front() == '\'') && text.back() == text.front())
			{
				text = text.substr(1, text.size() - 2);
				trim();
			}
			return std::string(text);
		}

		bool IsLastingProgram(const std::filesystem::path& path)
		{
			return path.is_absolute() || !path.has_parent_path();
		}

		std::optional<std::filesystem::path> ParseDesktopEntryProgram(std::string_view entry)
		{
			for (size_t start = 0; start < entry.size();)
			{
				const size_t end = std::min(entry.find('\n', start), entry.size());
				std::string_view line = entry.substr(start, end - start);
				start = end + 1;
				if (!line.starts_with("Exec="))
					continue;
				line.remove_prefix(5);
				if (!line.empty() && line.back() == '\r')
					line.remove_suffix(1);
				std::string program;
				if (!line.empty() && line.front() == '"')
				{
					for (size_t index = 1; index < line.size() && line[index] != '"'; index++)
					{
						if (line[index] == '\\' && index + 1 < line.size())
							index++;
						program += line[index];
					}
				}
				else
				{
					program = line.substr(0, line.find(' '));
				}
				// A bare name is found in PATH anyway, and "/usr/bin/flatpak run ..." is no Blender.
				if (!program.starts_with('/') || StringUtils::ToLower(program).find("blender") == std::string::npos)
					return std::nullopt;
				return FileSystem::FromUTF8(program);
			}
			return std::nullopt;
		}

		std::string DescribeSandbox(const std::filesystem::path& program)
		{
			const std::string path = FileSystem::ToUTF8(program);
			const char* sandbox = path.find("/flatpak/") != std::string::npos || path.ends_with("org.blender.Blender") ? "Flatpak"
				: path.starts_with("/snap/") || path.starts_with("/var/lib/snapd/snap/") ? "Snap" : nullptr;
			if (!sandbox)
				return {};
			return fmt::format("This Blender is a {}, whose sandbox may keep it from the project's files and Strata's scripts. The download from "
				"blender.org has none.", sandbox);
		}

		std::vector<std::filesystem::path> GetInstallPlaces(BlenderSystem system, const std::vector<std::filesystem::path>& roots,
			const std::optional<std::filesystem::path>& home)
		{
			std::vector<std::filesystem::path> places;
			switch (system)
			{
				case BlenderSystem::Windows:
				{
					for (const std::filesystem::path& programs : roots)
					{
						for (const std::filesystem::path& installation : ListFolders(programs / "Blender Foundation", "blender"))
							places.push_back(installation / "blender.exe");
						places.push_back(programs / "Steam" / "steamapps" / "common" / "Blender" / "blender.exe");
					}
					break;
				}
				case BlenderSystem::MacOS:
				{
					std::vector<std::filesystem::path> above = roots;
					if (home)
						above.push_back(*home);
					for (const std::filesystem::path& folder : above)
					{
						const std::vector<std::filesystem::path> applications = ListFolders(folder / "Applications", "blender");
						places.insert(places.end(), applications.begin(), applications.end());
					}
					break;
				}
				case BlenderSystem::Linux:
				{
					std::vector<std::filesystem::path> data;
					std::vector<std::filesystem::path> flatpaks;
					if (home)
						data.push_back(*home / ".local" / "share");
					for (const std::filesystem::path& root : roots)
					{
						data.push_back(root / "usr" / "local" / "share");
						data.push_back(root / "usr" / "share");
						flatpaks.push_back(root / "var" / "lib" / "flatpak");
					}
					if (home)
						flatpaks.push_back(*home / ".local" / "share" / "flatpak");
					for (const std::filesystem::path& folder : data)
					{
						// Written by "blender --register" for a download unpacked anywhere.
						if (const std::optional<std::string> entry = FileSystem::ReadText(folder / "applications" / "blender.desktop"))
						{
							if (const std::optional<std::filesystem::path> program = ParseDesktopEntryProgram(*entry))
								places.push_back(*program);
						}
					}
					for (const std::filesystem::path& root : roots)
					{
						for (const std::filesystem::path& installation : ListFolders(root / "opt", "blender"))
							places.push_back(installation / "blender");
					}
					for (const std::filesystem::path& folder : flatpaks)
						places.push_back(folder / "exports" / "bin" / "org.blender.Blender");
					for (const std::filesystem::path& root : roots)
						places.push_back(root / "snap" / "bin" / "blender");
					break;
				}
			}
			return places;
		}

		std::vector<std::filesystem::path> GetUsualPlaces()
		{
			std::vector<std::filesystem::path> places;
			if (const std::optional<std::string> named = Platform::GetEnvVar(c_PlacesVariable); named && !named->empty())
			{
				for (size_t start = 0; start <= named->size();)
				{
					const size_t end = std::min(named->find(c_PathSeparator, start), named->size());
					if (end > start)
						places.push_back(FileSystem::FromUTF8(named->substr(start, end - start)));
					start = end + 1;
				}
				return places;
			}
			if (const std::optional<std::filesystem::path> associated = Platform::FindAssociatedProgram(".blend"))
				places.push_back(*associated);
			if (const std::optional<std::filesystem::path> inPath = Platform::FindProgram("blender"))
				places.push_back(*inPath);
			std::vector<std::filesystem::path> installed;
#if defined(ST_PLATFORM_WINDOWS)
			std::vector<std::filesystem::path> roots;
			for (const char* variable : { "ProgramFiles", "ProgramW6432", "ProgramFiles(x86)" })
			{
				if (const std::optional<std::string> folder = Platform::GetEnvVar(variable); folder && !folder->empty())
					roots.push_back(FileSystem::FromUTF8(*folder));
			}
			installed = GetInstallPlaces(BlenderSystem::Windows, roots, std::nullopt);
#elif defined(ST_PLATFORM_MACOS)
			installed = GetInstallPlaces(BlenderSystem::MacOS, { "/" }, Platform::FindHomeDirectory());
#else
			installed = GetInstallPlaces(BlenderSystem::Linux, { "/" }, Platform::FindHomeDirectory());
#endif
			places.insert(places.end(), installed.begin(), installed.end());
			return places;
		}

		BlenderInstallation Inspect(const std::filesystem::path& program, const std::atomic<bool>& cancelled, std::chrono::milliseconds limit)
		{
			// How often a program that takes long is looked at, and how long its output may take after it ended.
			constexpr std::chrono::milliseconds c_Step(25);
			constexpr std::chrono::seconds c_OutputLimit(2);

			BlenderInstallation installation;
			installation.Program = program;
#if defined(ST_PLATFORM_LINUX)
			installation.Warning = DescribeSandbox(program);
#endif
			ProcessSpecification specification;
			specification.Executable = program;
			specification.Arguments = { "--version" };
			specification.TerminateTree = true;
			Process process;
			if (!process.Start(specification))
			{
				installation.Problem = fmt::format("It does not start: {}", process.GetLastError());
				return installation;
			}
			const auto started = std::chrono::steady_clock::now();
			std::optional<int> exitCode = process.Wait(c_Step);
			while (!exitCode && !cancelled && std::chrono::steady_clock::now() - started < limit)
				exitCode = process.Wait(c_Step);
			if (!exitCode)
			{
				process.Terminate();
				installation.Problem = cancelled ? std::string("It was not waited for.")
					: fmt::format("It did not tell its version within {:g} seconds. Is it Blender?", std::chrono::duration<double>(limit).count());
				return installation;
			}
			const auto ended = std::chrono::steady_clock::now();
			while (!process.IsOutputFinished() && !cancelled && std::chrono::steady_clock::now() - ended < c_OutputLimit)
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
			installation.Version = ParseVersion(process.TakeOutput());
			if (!installation.Version)
				installation.Problem = "It did not tell its version. Is it Blender?";
			else if (*installation.Version < c_OldestVersion)
				installation.Problem = fmt::format("Strata needs Blender {}.{} or newer.", c_OldestVersion.Major, c_OldestVersion.Minor);
			return installation;
		}

		std::vector<BlenderInstallation> FindInstallations(const std::vector<std::filesystem::path>& candidates, const InspectFunction& inspect,
			const std::atomic<bool>& cancelled)
		{
			std::vector<std::filesystem::path> seen;
			std::vector<BlenderInstallation> found;
			for (const std::filesystem::path& candidate : candidates)
			{
				if (cancelled)
					break;
				const std::optional<std::filesystem::path> program = ResolveProgram(candidate);
				if (!program)
					continue;
				// One Blender is reached in several ways (its file association, PATH, a link).
				std::error_code error;
				std::filesystem::path file = std::filesystem::weakly_canonical(*program, error);
				if (error)
					file = *program;
				if (std::find(seen.begin(), seen.end(), file) != seen.end())
					continue;
				seen.push_back(std::move(file));
				found.push_back(inspect(*program, cancelled));
			}
			std::stable_sort(found.begin(), found.end(), [](const BlenderInstallation& a, const BlenderInstallation& b)
			{
				if (a.IsUsable() != b.IsUsable())
					return a.IsUsable();
				// Without a sandbox first, whatever the version: it works.
				if (a.Warning.empty() != b.Warning.empty())
					return a.Warning.empty();
				return a.Version.value_or(BlenderVersion()) > b.Version.value_or(BlenderVersion());
			});
			return found;
		}

	}

	// Filled by the search's job; read by the main thread once Done.
	struct BlenderPrograms::SearchState
	{
		std::atomic<bool> Done = false;
		std::vector<BlenderInstallation> Found;
	};

	BlenderPrograms::BlenderPrograms(EditorPreferences& preferences, Ref<const BlenderMachine> machine)
		: m_Preferences(preferences), m_Machine(machine ? std::move(machine) : CreateRef<const BlenderMachine>())
	{
	}

	BlenderPrograms::~BlenderPrograms()
	{
		m_Cancelled->store(true);
	}

	void BlenderPrograms::Search()
	{
		if (m_Search)
			return; // Update searches again when the choice changed meanwhile
		m_SearchedFor = GetNamedProgram();
		m_Search = CreateRef<SearchState>();
		JobSystem::SubmitIO([state = m_Search, machine = m_Machine, cancelled = m_CancelledView, named = m_SearchedFor]()
		{
			std::vector<std::filesystem::path> candidates;
			if (!named.empty())
				candidates.push_back(FileSystem::FromUTF8(named));
			const std::vector<std::filesystem::path> usual = machine->GetPlaces();
			candidates.insert(candidates.end(), usual.begin(), usual.end());
			state->Found = Blender::FindInstallations(candidates, machine->Inspect, *cancelled);
			state->Done.store(true, std::memory_order_release);
		});
	}

	void BlenderPrograms::Update()
	{
		if (m_Search && m_Search->Done.load(std::memory_order_acquire))
		{
			m_Found = std::move(m_Search->Found);
			m_Search.reset();
			m_Searched = true;
			m_Version++;
		}
		if (m_Searched && !m_Search && m_SearchedFor != GetNamedProgram())
			Search();
	}

	std::string BlenderPrograms::GetNamedProgram() const
	{
		if (std::string environment = Blender::CleanProgram(Platform::GetEnvVar(Blender::c_EnvironmentVariable).value_or(std::string())); !environment.empty())
			return environment;
		return GetUserProgram();
	}

	BlenderSource BlenderPrograms::GetSource() const
	{
		if (!Blender::CleanProgram(Platform::GetEnvVar(Blender::c_EnvironmentVariable).value_or(std::string())).empty())
			return BlenderSource::Environment;
		if (!GetUserProgram().empty())
			return BlenderSource::User;
		return !m_Found.empty() && m_Found.front().IsUsable() ? BlenderSource::Found : BlenderSource::None;
	}

	std::optional<BlenderInstallation> BlenderPrograms::GetProgram() const
	{
		const std::string named = GetNamedProgram();
		if (named.empty())
			return !m_Found.empty() && m_Found.front().IsUsable() ? std::optional<BlenderInstallation>(m_Found.front()) : std::nullopt;
		if (m_Named && m_Named->Name == named && m_Named->Version == m_Version)
			return m_Named->Installation;
		m_Named = NamedProgram { named, m_Version, {} };
		BlenderInstallation& installation = m_Named->Installation;
		std::string problem;
		const std::optional<std::filesystem::path> program = Blender::ResolveProgram(FileSystem::FromUTF8(named), &problem);
		if (!program)
		{
			installation.Program = FileSystem::FromUTF8(named);
			installation.Problem = fmt::format("Strata cannot start it: {}.", problem);
			return installation;
		}
		std::error_code error;
		const auto found = std::find_if(m_Found.begin(), m_Found.end(), [&program, &error](const BlenderInstallation& other)
		{
			return other.Program == *program || std::filesystem::equivalent(other.Program, *program, error);
		});
		if (found != m_Found.end())
			installation = *found;
		else
			installation.Program = *program;
		return installation;
	}

	std::string BlenderPrograms::GetUserProgram() const
	{
		const nlohmann::json* value = m_Preferences.FindSection(Blender::c_SettingsSection);
		const nlohmann::json* program = value ? JsonUtils::Find(*value, c_ProgramKey) : nullptr;
		return program && program->is_string() ? program->get<std::string>() : std::string();
	}

	bool BlenderPrograms::SetUserProgram(const std::string& program, std::string* outError)
	{
		std::string error;
		const std::string named = Blender::CleanProgram(program);
		const std::filesystem::path path = FileSystem::FromUTF8(named);
		if (!Blender::IsLastingProgram(path))
			return Fail(outError, fmt::format("Strata cannot use this Blender: '{}' is only part of a path", named));
		if (!named.empty() && !Blender::ResolveProgram(path, &error))
			return Fail(outError, fmt::format("Strata cannot use this Blender: {}", error));
		if (!m_Preferences.Set(Blender::c_SettingsSection, Blender::MakePreferences(named, Blender::TakesEverySave(m_Preferences)), &error))
			return Fail(outError, fmt::format("The choice of Blender cannot be kept in the preferences: {}", error));
		return true;
	}

}
