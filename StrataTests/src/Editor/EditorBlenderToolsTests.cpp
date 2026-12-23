#include <doctest/doctest.h>

#include "Editor/Blender/BlenderJob.h"
#include "Editor/Blender/BlenderProgram.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorPreferences.h"
#include "TestHelpers.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Platform.h>
#include <Strata/Core/SettingsRegistry.h>
#include <Strata/Core/Timestep.h>

#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using namespace Strata;

namespace
{

#if defined(ST_PLATFORM_WINDOWS)
	constexpr const char* c_ProgramName = "blender.exe";
#else
	constexpr const char* c_ProgramName = "blender";
#endif

	// A file that stands for a Blender of a version: InspectFile reads the version in it, nothing runs it.
	std::filesystem::path MakeProgram(const std::filesystem::path& path, const std::string& contents)
	{
		std::error_code error;
		std::filesystem::create_directories(path.parent_path(), error);
		REQUIRE_FALSE(error);
		REQUIRE(FileSystem::WriteText(path, contents));
		std::filesystem::permissions(path, std::filesystem::perms::owner_exec, std::filesystem::perm_options::add, error);
		REQUIRE_FALSE(error);
		return path;
	}

	BlenderInstallation InspectFile(const std::filesystem::path& program)
	{
		BlenderInstallation installation;
		installation.Program = program;
		installation.Version = Blender::ParseVersion(FileSystem::ReadText(program).value_or(std::string()));
		if (!installation.Version)
			installation.Problem = "It did not tell its version. Is it Blender?";
		else if (*installation.Version < Blender::c_OldestVersion)
			installation.Problem = "Strata needs Blender 4.5 or newer.";
		return installation;
	}

	Ref<const BlenderMachine> MakeMachine(std::vector<std::filesystem::path> programs)
	{
		return CreateRef<const BlenderMachine>(BlenderMachine { [programs = std::move(programs)]() { return programs; }, InspectFile });
	}

	bool IsSameFile(const std::filesystem::path& a, const std::filesystem::path& b)
	{
		std::error_code error;
		return std::filesystem::equivalent(a, b, error);
	}

	// An editor without UI on a machine with these Blenders.
	struct BlenderEditor
	{
		EditorContext Context;
		EditorCommandRegistry Commands;

		explicit BlenderEditor(Ref<const BlenderMachine> machine)
			: Context(MakeSpecification(std::move(machine)))
		{
		}

		static EditorContextSpecification MakeSpecification(Ref<const BlenderMachine> machine)
		{
			EditorContextSpecification specification;
			specification.WatchAssetFiles = false;
			specification.HotReloadScripts = false;
			specification.Blenders = std::move(machine);
			return specification;
		}

		EditorCommandResult Execute(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return Tests::CompleteCommand(Context, Commands.Execute(Context, name, parameters));
		}
	};

	// Jobs that run the test executable as Blender (STRATA_TEST_FAKE_BLENDER, see TestMain.cpp).
	struct FakeJobs
	{
		Tests::ScopedEnvironmentVariable Fake { "STRATA_TEST_FAKE_BLENDER", "5.3.1" };
		std::filesystem::path Directory = Tests::CreateTemporaryDirectory("BlenderJobs");
		std::filesystem::path Script = Directory / FileSystem::FromUTF8("Skripte f\xC3\xBCr Blender") / "strata_export.py";
		std::filesystem::path UserResources = Directory / FileSystem::FromUTF8("Einstellungen \xE5\x90\x8D");
		BlenderJobs Jobs { UserResources };
		std::vector<BlenderJobResult> Finished;
		// Of the last finished job, read while its folder is there.
		std::string FinishedFile;

		FakeJobs()
		{
			std::error_code error;
			std::filesystem::create_directories(Script.parent_path(), error);
			REQUIRE(FileSystem::WriteText(Script, "# Never run: the test executable stands in for Blender\n"));
		}

		BlenderJob MakeJob(const std::string& fake, const std::string& key = {})
		{
			BlenderJob job;
			job.Name = "Job " + fake;
			job.Key = key;
			job.Program = Tests::GetTestExecutablePath();
			job.Script = Script;
			job.Parameters = { { "fake", fake }, { "until", FileSystem::ToUTF8(Directory / "go") } };
			job.OnFinished = [this](const BlenderJobResult& result)
			{
				FinishedFile.clear();
				if (result.Outcome == BlenderJobOutcome::Succeeded)
					FinishedFile = FileSystem::ReadText(FileSystem::FromUTF8(result.Result["clips"][0]["file"].get<std::string>())).value_or("unreadable");
				Finished.push_back(result);
			};
			return job;
		}

		// Updates until `count` jobs finished.
		void Finish(size_t count)
		{
			REQUIRE(Tests::WaitUntil([&]()
			{
				Jobs.Update();
				return Finished.size() >= count;
			}, std::chrono::minutes(1)));
		}

		BlenderJobResult RunOne(BlenderJob job)
		{
			Finished.clear();
			Jobs.Submit(std::move(job));
			Finish(1);
			return Finished.back();
		}
	};

}

TEST_SUITE("Editor.BlenderTools")
{
	TEST_CASE("The version is read from what Blender prints")
	{
		CHECK(Blender::ParseVersion("Blender 4.5.18 LTS\n\tbuild date: 2025-11-18\n") == BlenderVersion { 4, 5, 18 });
		CHECK(Blender::ParseVersion("Blender 5.3.1") == BlenderVersion { 5, 3, 1 });
		CHECK(Blender::ParseVersion("AL lib: a warning\r\nBlender 5.0.0 Alpha\r\n") == BlenderVersion { 5, 0, 0 });
		CHECK(Blender::ParseVersion("Blender 5.1") == BlenderVersion { 5, 1, 0 });
		for (const char* other : { "", "Blender", "Blender five", "Blender 5", "[doctest] doctest version is \"2.5.3\"", "xBlender 5.3.1", "Blender 99999999999999.1.1" })
		{
			CAPTURE(other);
			CHECK_FALSE(Blender::ParseVersion(other).has_value());
		}
		CHECK(Blender::ToString({ 4, 5, 18 }) == "4.5.18");
		CHECK(BlenderVersion { 5, 0, 0 } > BlenderVersion { 4, 5, 18 });
	}

	TEST_CASE("A path stands for the Blender program at it, in its folder or beside its launcher")
	{
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("BlenderPrograms");
		const std::filesystem::path program = MakeProgram(root / "Blender 5.3" / c_ProgramName, "Blender 5.3.1");
		const std::filesystem::path application = MakeProgram(root / "Blender.app" / "Contents" / "MacOS" / "Blender", "Blender 5.3.1");
		const auto resolves = [](const std::filesystem::path& path, const std::filesystem::path& expected)
		{
			std::string error;
			const std::optional<std::filesystem::path> resolved = Blender::ResolveProgram(path, &error);
			INFO(FileSystem::ToUTF8(path), ": ", error);
			REQUIRE(resolved.has_value());
			CHECK(IsSameFile(*resolved, expected));
		};
		resolves(program, program);
		resolves(program.parent_path(), program);
		resolves(root / "Blender.app", application);
		resolves(root, application); // The folder that holds Blender.app
#if defined(ST_PLATFORM_WINDOWS)
		// The launcher starts Blender and ends at once: the program beside it does the work. Alone it is left as it is.
		resolves(MakeProgram(program.parent_path() / "blender-launcher.exe", "launcher"), program);
		const std::filesystem::path alone = MakeProgram(root / "Alone" / "blender-launcher.exe", "launcher");
		resolves(alone, alone);
#endif

		const auto refuses = [](const std::filesystem::path& path, std::string_view reason)
		{
			std::string error;
			CHECK_FALSE(Blender::ResolveProgram(path, &error).has_value());
			CHECK_MESSAGE(error.find(reason) != std::string::npos, error);
		};
		refuses({}, "no program is named");
		refuses(root / "Missing" / c_ProgramName, "there is no program");
		std::error_code error;
		std::filesystem::create_directories(root / "Empty", error);
		refuses(root / "Empty", "holds no Blender");
		refuses(MakeProgram(root / "Batch" / "blender.cmd", "@echo off\n"), "batch file");
	}

	TEST_CASE("A desktop entry names the program its Exec line starts")
	{
		CHECK(Blender::ParseDesktopEntryProgram("[Desktop Entry]\nName=Blender\nExec=/home/someone/blender-5.3.1/blender %f\n") == std::filesystem::path("/home/someone/blender-5.3.1/blender"));
		CHECK(Blender::ParseDesktopEntryProgram("Exec=\"/opt/my \\\"tools\\\"/blender\" %f\r\n") == std::filesystem::path("/opt/my \"tools\"/blender"));
		// In PATH anyway, no Blender, or no Exec line.
		CHECK_FALSE(Blender::ParseDesktopEntryProgram("Exec=blender %f\n").has_value());
		CHECK_FALSE(Blender::ParseDesktopEntryProgram("Exec=/usr/bin/flatpak run org.example.App\n").has_value());
		CHECK_FALSE(Blender::ParseDesktopEntryProgram("TryExec=/usr/bin/blender\n").has_value());
		CHECK_FALSE(Blender::ParseDesktopEntryProgram("Exec=").has_value());
	}

	TEST_CASE("Found Blenders are listed once each, usable ones and the newest first")
	{
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("BlenderFound");
		const std::filesystem::path old = MakeProgram(root / "4.2" / c_ProgramName, "Blender 4.2.9 LTS");
		const std::filesystem::path lts = MakeProgram(root / "4.5" / c_ProgramName, "Blender 4.5.18 LTS");
		const std::filesystem::path newest = MakeProgram(root / "5.3" / c_ProgramName, "Blender 5.3.1");
		const std::filesystem::path other = MakeProgram(root / "Other" / c_ProgramName, "a program that is no Blender");
		const std::vector<BlenderInstallation> found = Blender::FindInstallations(
			{ other, old, lts, root / "Missing" / c_ProgramName, newest, lts.parent_path(), newest.parent_path() / "." / c_ProgramName }, InspectFile);
		REQUIRE(found.size() == 4);
		CHECK(IsSameFile(found[0].Program, newest));
		CHECK(IsSameFile(found[1].Program, lts));
		CHECK(IsSameFile(found[2].Program, old));
		CHECK_FALSE(found[2].IsUsable());
		CHECK(IsSameFile(found[3].Program, other));

		// One with a sandbox comes after those without, whatever its version.
		const std::vector<BlenderInstallation> sandboxed = Blender::FindInstallations({ newest, lts }, [&newest](const std::filesystem::path& program)
		{
			BlenderInstallation installation = InspectFile(program);
			if (IsSameFile(program, newest))
				installation.Warning = "This Blender is a Snap.";
			return installation;
		});
		REQUIRE(sandboxed.size() == 2);
		CHECK(IsSameFile(sandboxed[0].Program, lts));

	}

	TEST_CASE("The usual places are the machine's, or those STRATA_BLENDER_PLACES names")
	{
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("BlenderPlaces");
#if defined(ST_PLATFORM_WINDOWS)
		const std::string separator = ";";
#else
		const std::string separator = ":";
#endif
		// The test process names one that is not there: no test runs the Blender that is installed.
		CHECK(Blender::GetUsualPlaces().size() == 1);
		CHECK(Blender::FindInstallations(Blender::GetUsualPlaces()).empty());
		{
			Tests::ScopedEnvironmentVariable places(Blender::c_PlacesVariable, FileSystem::ToUTF8(root / "a b") + separator + separator + FileSystem::ToUTF8(root / "c") + separator);
			CHECK(Blender::GetUsualPlaces() == std::vector<std::filesystem::path> { root / "a b", root / "c" });
		}
		// The machine's own can be read anywhere; what is there is its business.
		Tests::ScopedEnvironmentVariable own(Blender::c_PlacesVariable, "");
		for (const std::filesystem::path& place : Blender::GetUsualPlaces())
			CHECK_FALSE(place.empty());
	}

	TEST_CASE("A program is asked for its version by running it")
	{
		{
			Tests::ScopedEnvironmentVariable fake("STRATA_TEST_FAKE_BLENDER", "5.3.1");
			const BlenderInstallation installation = Blender::Inspect(Tests::GetTestExecutablePath());
			CHECK(installation.IsUsable());
			CHECK(installation.Version == BlenderVersion { 5, 3, 1 });
			CHECK(installation.Problem.empty());
		}
		{
			Tests::ScopedEnvironmentVariable fake("STRATA_TEST_FAKE_BLENDER", "4.4.3");
			const BlenderInstallation installation = Blender::Inspect(Tests::GetTestExecutablePath());
			CHECK_FALSE(installation.IsUsable());
			CHECK(installation.Version == BlenderVersion { 4, 4, 3 });
			CHECK(installation.Problem == "Strata needs Blender 4.5 or newer.");
		}
		// The test executable as itself prints doctest's version.
		const BlenderInstallation other = Blender::Inspect(Tests::GetTestExecutablePath());
		CHECK_FALSE(other.IsUsable());
		CHECK_FALSE(other.Version.has_value());
		CHECK(other.Problem.find("Is it Blender?") != std::string::npos);
		const BlenderInstallation missing = Blender::Inspect(Tests::CreateTemporaryDirectory("NoBlender") / c_ProgramName);
		CHECK_FALSE(missing.IsUsable());
		CHECK(missing.Problem.find("It does not start") != std::string::npos);
	}

	TEST_CASE("The environment wins over the person's Blender, which wins over the newest one found")
	{
		Tests::ScopedEnvironmentVariable noOverride(Blender::c_EnvironmentVariable, "");
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("BlenderChoice");
		const std::filesystem::path lts = MakeProgram(root / "4.5" / c_ProgramName, "Blender 4.5.18 LTS");
		const std::filesystem::path newest = MakeProgram(root / "5.3" / c_ProgramName, "Blender 5.3.1");
		const std::filesystem::path elsewhere = MakeProgram(root / FileSystem::FromUTF8("Anderswo \xC3\xBC") / c_ProgramName, "Blender 5.0.2");
		BlenderEditor editor(MakeMachine({ lts, newest }));
		BlenderPrograms& programs = editor.Context.GetBlenderPrograms();
		const auto search = [&editor, &programs]()
		{
			programs.Search();
			REQUIRE(Tests::WaitUntil([&]() { editor.Context.Update(Timestep(1.0f / 60.0f)); return !programs.IsSearching(); }, std::chrono::seconds(30)));
		};

		// Nothing is looked for unasked.
		editor.Context.Update(Timestep(1.0f / 60.0f));
		CHECK_FALSE(programs.IsSearching());
		CHECK_FALSE(programs.HasSearched());
		CHECK(programs.GetSource() == BlenderSource::None);
		CHECK_FALSE(programs.GetProgram().has_value());

		search();
		CHECK(programs.HasSearched());
		CHECK(programs.GetFound().size() == 2);
		CHECK(programs.GetSource() == BlenderSource::Found);
		CHECK(IsSameFile(programs.GetProgram()->Program, newest));

		// The person's, which no search finds by itself: the choice starts a search that asks it.
		std::string error;
		REQUIRE_MESSAGE(programs.SetUserProgram(FileSystem::ToUTF8(elsewhere), &error), error);
		CHECK(programs.GetSource() == BlenderSource::User);
		CHECK(IsSameFile(programs.GetProgram()->Program, elsewhere));
		CHECK_FALSE(programs.GetProgram()->Version.has_value());
		editor.Context.Update(Timestep(1.0f / 60.0f));
		CHECK(programs.IsSearching());
		REQUIRE(Tests::WaitUntil([&]() { editor.Context.Update(Timestep(1.0f / 60.0f)); return !programs.IsSearching(); }, std::chrono::seconds(30)));
		CHECK(programs.GetProgram()->Version == BlenderVersion { 5, 0, 2 });
		CHECK(programs.GetFound().size() == 3);

		{
			Tests::ScopedEnvironmentVariable environment(Blender::c_EnvironmentVariable, FileSystem::ToUTF8(lts));
			CHECK(programs.GetSource() == BlenderSource::Environment);
			CHECK(IsSameFile(programs.GetProgram()->Program, lts));
			CHECK(programs.GetUserProgram() == FileSystem::ToUTF8(elsewhere));
		}

		// A program that went away is still the person's: it says why it does not work, and no other takes its place.
		std::error_code removeError;
		std::filesystem::remove(elsewhere, removeError);
		REQUIRE_FALSE(removeError);
		search();
		CHECK(programs.GetSource() == BlenderSource::User);
		CHECK_FALSE(programs.GetProgram()->IsUsable());
		CHECK(programs.GetProgram()->Problem.find("there is no program") != std::string::npos);
		CHECK_FALSE(programs.SetUserProgram(FileSystem::ToUTF8(elsewhere), &error));
		CHECK(error.find("there is no program") != std::string::npos);
		REQUIRE(programs.SetUserProgram(""));
		CHECK(programs.GetSource() == BlenderSource::Found);
	}

	TEST_CASE("The preference section takes a path or nothing")
	{
		const SettingsSection section = Blender::MakeSettingsSection();
		CHECK(section.Scope == SettingsScope::User);
		CHECK(section.MakeDefault() == nlohmann::json { { "Program", "" } });
		std::string error;
		CHECK(section.Read({ { "Program", "C:/Blender/blender.exe" } }, 1, &error).has_value());
		for (const nlohmann::json& bad : { nlohmann::json(nullptr), nlohmann::json::object(), nlohmann::json { { "Program", 5 } }, nlohmann::json { { "Program", "a\nb" } },
			nlohmann::json { { "Program", std::string("a\0b", 3) } }, nlohmann::json { { "Program", std::string(5000, 'x') } }, nlohmann::json { { "Program", "" }, { "Other", 1 } } })
		{
			CAPTURE(bad.dump().substr(0, 60));
			error.clear();
			CHECK_FALSE(section.Read(bad, 1, &error).has_value());
			CHECK_FALSE(error.empty());
		}
	}

	TEST_CASE("blender.status and blender.setProgram")
	{
		Tests::ScopedEnvironmentVariable noOverride(Blender::c_EnvironmentVariable, "");
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("BlenderCommands");
		const std::filesystem::path lts = MakeProgram(root / "4.5" / c_ProgramName, "Blender 4.5.18 LTS");
		const std::filesystem::path newest = MakeProgram(root / "5.3" / c_ProgramName, "Blender 5.3.1");
		const std::filesystem::path old = MakeProgram(root / "4.2" / c_ProgramName, "Blender 4.2.9 LTS");
		const std::filesystem::path other = MakeProgram(root / "Other" / c_ProgramName, "no Blender");
		BlenderEditor editor(MakeMachine({ lts, newest, old }));

		// The first call looks and answers once it did, without a project.
		EditorCommandResult status = editor.Execute("blender.status");
		REQUIRE_MESSAGE(status.Success, status.Error);
		CHECK(status.Value["source"] == "found");
		CHECK(status.Value["blender"]["version"] == "5.3.1");
		CHECK(status.Value["blender"]["usable"] == true);
		CHECK(status.Value["blender"]["problem"].is_null());
		CHECK(status.Value["userProgram"] == "");
		CHECK(status.Value["oldestVersion"] == "4.5");
		CHECK(status.Value["running"].is_null());
		CHECK(status.Value["waiting"] == 0);
		REQUIRE(status.Value["found"].size() == 3);
		CHECK(status.Value["found"][2]["usable"] == false);
		// The next one answers at once, unless it is asked to look again.
		CHECK_FALSE(editor.Commands.Execute(editor.Context, "blender.status", nlohmann::json::object()).IsPending());
		CHECK(Tests::CompleteCommand(editor.Context, editor.Commands.Execute(editor.Context, "blender.status", { { "search", true } })).Success);

		EditorCommandResult set = editor.Execute("blender.setProgram", { { "program", FileSystem::ToUTF8(lts.parent_path()) } });
		REQUIRE_MESSAGE(set.Success, set.Error);
		CHECK(set.Value["source"] == "user");
		CHECK(set.Value["blender"]["version"] == "4.5.18");
		CHECK(set.Value["userProgram"] == FileSystem::ToUTF8(lts.parent_path()));

		// Refused ones change nothing.
		const auto refuse = [&](const nlohmann::json& parameters, std::string_view reason)
		{
			CAPTURE(parameters.dump());
			const EditorCommandResult refused = editor.Execute("blender.setProgram", parameters);
			CHECK_FALSE(refused.Success);
			CHECK_MESSAGE(refused.Error.find(reason) != std::string::npos, refused.Error);
			CHECK(editor.Context.GetBlenderPrograms().GetUserProgram() == FileSystem::ToUTF8(lts.parent_path()));
		};
		refuse({ { "program", FileSystem::ToUTF8(old) } }, "is Blender 4.2.9: Strata needs Blender 4.5 or newer.");
		refuse({ { "program", FileSystem::ToUTF8(other) } }, "Is it Blender?");
		refuse({ { "program", FileSystem::ToUTF8(root / "Missing") } }, "there is no program");
		refuse(nlohmann::json::object(), "program");
		refuse({ { "program", 5 } }, "program");

		set = editor.Execute("blender.setProgram", { { "program", "" } });
		REQUIRE_MESSAGE(set.Success, set.Error);
		CHECK(set.Value["source"] == "found");
		CHECK(set.Value["blender"]["version"] == "5.3.1");

		// A machine without Blender.
		BlenderEditor bare(MakeMachine({}));
		status = bare.Execute("blender.status");
		REQUIRE(status.Success);
		CHECK(status.Value["source"] == "none");
		CHECK(status.Value["blender"].is_null());
		CHECK(status.Value["found"].empty());
	}

	TEST_CASE("Blender's arguments keep its settings, the network and a file's scripts out of a run")
	{
		const std::vector<std::string> background = Blender::MakeBackgroundArguments("Scripts/strata_export.py", "Jobs/job.json");
		for (const char* argument : { "--background", "--factory-startup", "--disable-autoexec", "--offline-mode", "--python-exit-code" })
			CHECK_MESSAGE(std::find(background.begin(), background.end(), argument) != background.end(), argument);
		// The script comes after what holds for it, and the job after "--", where Blender stops reading.
		const auto script = std::find(background.begin(), background.end(), "--python");
		REQUIRE(background.end() - script == 4);
		CHECK(script[1] == "Scripts/strata_export.py");
		CHECK(script[2] == "--");
		CHECK(script[3] == "Jobs/job.json");
		CHECK(std::find(background.begin(), background.end(), "--python-exit-code") < script);

		// The person's window has their settings and add-ons, and still runs nothing of the file's by itself.
		const std::vector<std::string> window = Blender::MakeWindowArguments("Robot.blend", "Scripts/strata_session.py", "Jobs/job.json");
		CHECK(window == std::vector<std::string> { "--disable-autoexec", "Robot.blend", "--python", "Scripts/strata_session.py", "--", "Jobs/job.json" });
	}

	TEST_CASE("Results, failures and files are read from a run's output")
	{
		CHECK(Blender::FindResult("Blender 5.3.1\r\nSTRATA-RESULT {\"rate\": 24}\r\nBlender quit\r\n") == nlohmann::json { { "rate", 24 } });
		CHECK(Blender::FindResult("STRATA-RESULT {\"rate\": 24}\nSTRATA-RESULT {\"rate\": 30}") == nlohmann::json { { "rate", 30 } });
		for (const char* none : { "", "Blender quit\n", "STRATA-RESULT ", "STRATA-RESULT {\"rate\": ", "STRATA-RESULT 5", "x STRATA-RESULT {}" })
		{
			CAPTURE(none);
			CHECK_FALSE(Blender::FindResult(none).has_value());
		}

		CHECK(Blender::FindFailure("Traceback (most recent call last):\n  File \"a.py\", line 1\n    x()\nValueError: first\n"
			"Traceback (most recent call last):\n  File \"b.py\", line 2\nKeyError: 'Armature'\nBlender quit\n") == "KeyError: 'Armature'");
		CHECK(Blender::FindFailure("Error: Cannot read file\nBlender quit\n") == "Error: Cannot read file");
		CHECK(Blender::FindFailure("Blender quit\n").empty());

		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("BlenderFiles");
		REQUIRE(FileSystem::WriteText(directory / "a.glb", "12345"));
		const std::string file = FileSystem::ToUTF8(directory / "a.glb");
		CHECK_FALSE(Blender::CheckFiles({ { "clips", { { { "file", file }, { "bytes", 5 } }, { { "action", "Idle" } } } } }).has_value());
		CHECK(Blender::CheckFiles({ { "clips", { { { "file", file }, { "bytes", 6 } } } } }).value_or("nothing").find("not whole") != std::string::npos);
		CHECK(Blender::CheckFiles({ { "export", { { "file", file + "x" }, { "bytes", 5 } } } }).value_or("nothing").find("did not write") != std::string::npos);
	}

	TEST_CASE("A job runs Blender with its own settings folder and hands over what the script wrote")
	{
		FakeJobs fake;
		BlenderJob job = fake.MakeJob("succeed");
		job.Parameters["source"] = "R\xC3\xB6" "boter \"1\".blend";
		job.Parameters["export"] = nlohmann::json::object();
		const uint64_t id = fake.Jobs.Submit(job);
		CHECK(fake.Jobs.GetRunningID() == 0);
		CHECK(fake.Jobs.GetWaitingCount() == 1);
		fake.Jobs.Update();
		CHECK(fake.Jobs.GetRunningID() == id);
		CHECK(fake.Jobs.GetRunningName() == "Job succeed");
		CHECK(fake.Jobs.GetWaitingCount() == 0);
		fake.Finish(1);

		const BlenderJobResult& result = fake.Finished[0];
		INFO(result.Message, "\n", result.LogTail);
		REQUIRE(result.Outcome == BlenderJobOutcome::Succeeded);
		CHECK(result.ID == id);
		CHECK(result.Message.empty());
		CHECK(result.LogTail.find("Blender quit") != std::string::npos);
		// Paths with spaces and letters outside ASCII arrive whole.
		CHECK(result.Result["arguments"] == nlohmann::json(Blender::MakeBackgroundArguments(fake.Script, result.Folder / "job.json")));
		CHECK(result.Result["userResources"] == FileSystem::ToUTF8(fake.UserResources));
		CHECK(std::filesystem::is_directory(fake.UserResources));
		CHECK(result.Result["job"]["source"] == "R\xC3\xB6" "boter \"1\".blend");
		// The job's folder is filled in, and gone once the job was handed over.
		CHECK(result.Result["job"]["folder"] == FileSystem::ToUTF8(result.Folder));
		CHECK(result.Result["job"]["export"]["folder"] == FileSystem::ToUTF8(result.Folder));
		CHECK(fake.FinishedFile == "a clip");
		CHECK_FALSE(std::filesystem::exists(result.Folder));
		CHECK(fake.Jobs.GetRunningID() == 0);
	}

	TEST_CASE("A job only succeeds with exit code 0, an answer and whole files")
	{
		FakeJobs fake;
		const auto expect = [&fake](BlenderJob job, BlenderJobOutcome outcome, std::string_view message)
		{
			const BlenderJobResult result = fake.RunOne(std::move(job));
			CAPTURE(result.Name);
			CHECK(std::string_view(BlenderJobOutcomeToString(result.Outcome)) == BlenderJobOutcomeToString(outcome));
			CHECK_MESSAGE(result.Message.find(message) != std::string::npos, result.Message);
			CHECK(result.Result.is_null());
			CHECK((result.Folder.empty() || !std::filesystem::exists(result.Folder)));
		};
		Tests::ScopedLogLevel quiet(LogLevel::Critical); // Failures warn with Blender's output
		expect(fake.MakeJob("refuse"), BlenderJobOutcome::Refused, "The file has no armature.");
		expect(fake.MakeJob("fail"), BlenderJobOutcome::Failed, "Blender ended with an error (code 1): KeyError: 'Armature'");
		expect(fake.MakeJob("noAnswer"), BlenderJobOutcome::Failed, "without an answer");
		expect(fake.MakeJob("half"), BlenderJobOutcome::Failed, "is not whole: 3 of 6 bytes");
		expect(fake.MakeJob("noFile"), BlenderJobOutcome::Failed, "did not write");
		BlenderJob hanging = fake.MakeJob("hang");
		hanging.TimeLimit = std::chrono::milliseconds(300);
		expect(std::move(hanging), BlenderJobOutcome::TimedOut, "did not finish within 0.3 seconds");
		BlenderJob missing = fake.MakeJob("succeed");
		missing.Program = fake.Directory / "no-blender";
		expect(std::move(missing), BlenderJobOutcome::Failed, "Blender did not start");
		BlenderJob scriptless = fake.MakeJob("succeed");
		scriptless.Script = fake.Directory / "missing.py";
		expect(std::move(scriptless), BlenderJobOutcome::Failed, "script for Blender is missing");
	}

	TEST_CASE("One job runs at a time, and a newer one takes the place of a waiting one about the same thing")
	{
		FakeJobs fake;
		const uint64_t running = fake.Jobs.Submit(fake.MakeJob("wait", "Robot.blend"));
		fake.Jobs.Update();
		REQUIRE(fake.Jobs.GetRunningID() == running);
		const uint64_t replaced = fake.Jobs.Submit(fake.MakeJob("succeed", "Robot.blend"));
		const uint64_t other = fake.Jobs.Submit(fake.MakeJob("succeed", "Fox.blend"));
		CHECK(fake.Finished.empty());
		const uint64_t newest = fake.Jobs.Submit(fake.MakeJob("succeed", "Robot.blend"));
		REQUIRE(fake.Finished.size() == 1);
		CHECK(fake.Finished[0].ID == replaced);
		CHECK(fake.Finished[0].Outcome == BlenderJobOutcome::Replaced);
		// The running one goes on: its file may be older, and the newer job reads it again.
		fake.Jobs.Update();
		CHECK(fake.Jobs.GetRunningID() == running);
		CHECK(fake.Jobs.GetWaitingCount() == 2);

		REQUIRE(FileSystem::WriteText(fake.Directory / "go", ""));
		fake.Finish(4);
		CHECK(fake.Finished[1].ID == running);
		CHECK(fake.Finished[2].ID == other);
		CHECK(fake.Finished[3].ID == newest);
		for (size_t index = 1; index < fake.Finished.size(); index++)
			CHECK(fake.Finished[index].Outcome == BlenderJobOutcome::Succeeded);

		// Jobs without a key are never replaced.
		fake.Finished.clear();
		fake.Jobs.Submit(fake.MakeJob("succeed"));
		fake.Jobs.Submit(fake.MakeJob("succeed"));
		CHECK(fake.Jobs.GetWaitingCount() == 2);
		fake.Finish(2);
	}

	TEST_CASE("Cancelling ends the running job and drops the waiting ones")
	{
		FakeJobs fake;
		const uint64_t running = fake.Jobs.Submit(fake.MakeJob("hang", "a"));
		const uint64_t waiting = fake.Jobs.Submit(fake.MakeJob("succeed", "b"));
		fake.Jobs.Update();
		REQUIRE(fake.Jobs.GetRunningID() == running);
		CHECK(fake.Jobs.Cancel(waiting));
		CHECK_FALSE(fake.Jobs.Cancel(waiting));
		REQUIRE(fake.Finished.size() == 1);
		CHECK(fake.Finished[0].Outcome == BlenderJobOutcome::Cancelled);
		CHECK(fake.Jobs.GetRunningID() == running);
		CHECK(fake.Jobs.Cancel(running));
		REQUIRE(fake.Finished.size() == 2);
		CHECK(fake.Finished[1].Outcome == BlenderJobOutcome::Cancelled);
		CHECK_FALSE(std::filesystem::exists(fake.Finished[1].Folder));
		CHECK(fake.Jobs.GetRunningID() == 0);

		// All of them; a job submitted while they are told is a new one and stays.
		fake.Finished.clear();
		BlenderJob resubmitting = fake.MakeJob("hang");
		resubmitting.OnFinished = [&fake](const BlenderJobResult& result)
		{
			fake.Finished.push_back(result);
			fake.Jobs.Submit(fake.MakeJob("succeed"));
		};
		fake.Jobs.Submit(std::move(resubmitting));
		fake.Jobs.Submit(fake.MakeJob("succeed"));
		fake.Jobs.Update();
		fake.Jobs.CancelAll();
		CHECK(fake.Finished.size() == 2);
		CHECK(fake.Jobs.GetRunningID() == 0);
		CHECK(fake.Jobs.GetWaitingCount() == 1);
		fake.Finish(3);
		CHECK(fake.Finished[2].Outcome == BlenderJobOutcome::Succeeded);
	}

	TEST_CASE("Closing the project cancels its Blender jobs")
	{
		Tests::ScopedEnvironmentVariable version("STRATA_TEST_FAKE_BLENDER", "5.3.1");
		Tests::ScopedEnvironmentVariable session("STRATA_SESSION_DIR", FileSystem::ToUTF8(Tests::CreateTemporaryDirectory("BlenderSession")));
		BlenderEditor editor(MakeMachine({}));
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("BlenderProject");
		const EditorCommandResult created = editor.Execute("project.create", { { "directory", FileSystem::ToUTF8(root / "Robots") }, { "name", "Robots" } });
		REQUIRE_MESSAGE(created.Success, created.Error);
		REQUIRE(FileSystem::WriteText(root / "strata_export.py", "#\n"));
		std::optional<BlenderJobResult> result;
		BlenderJob job;
		job.Name = "Exporting Robot";
		job.Program = Tests::GetTestExecutablePath();
		job.Script = root / "strata_export.py";
		job.Parameters = { { "fake", "hang" } };
		job.OnFinished = [&result](const BlenderJobResult& finished) { result = finished; };
		editor.Context.GetBlenderJobs().Submit(std::move(job));
		editor.Context.Update(Timestep(1.0f / 60.0f));
		const EditorCommandResult status = editor.Execute("blender.status");
		REQUIRE(status.Success);
		CHECK(status.Value["running"]["name"] == "Exporting Robot");
		CHECK_FALSE(result.has_value());

		const EditorCommandResult closed = editor.Execute("project.close", { { "force", true } });
		REQUIRE_MESSAGE(closed.Success, closed.Error);
		REQUIRE(result.has_value());
		CHECK(result->Outcome == BlenderJobOutcome::Cancelled);
		CHECK(editor.Context.GetBlenderJobs().GetRunningID() == 0);
	}

	TEST_CASE("The scripts are beside the editor, and Blender's settings folder is Strata's own")
	{
		BlenderEditor editor(MakeMachine({}));
		const std::filesystem::path scripts = editor.Context.GetBlenderScriptsDirectory();
		CHECK(scripts == EditorContext::GetDefaultBlenderScriptsDirectory());
		for (const char* file : { "strata_prepare.py", "strata_export.py", "strata_session.py", "strata_blender.py", "strata_gltf.py", "strata_rules.py", "README.md", "LICENSE" })
			CHECK_MESSAGE(FileSystem::IsRegularFile(scripts / file), file);

		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("BlenderResources");
		Tests::ScopedEnvironmentVariable session("STRATA_SESSION_DIR", FileSystem::ToUTF8(directory));
		CHECK(Blender::GetUserResourcesDirectory() == directory / "Blender");
	}
}
