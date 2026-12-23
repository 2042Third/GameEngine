#include "Perf/FirstPersonDemo.h"

#include "TestHelpers.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Platform.h>
#include <Strata/Core/Process.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <utility>
#include <vector>

namespace Strata::Tests
{

	namespace
	{

		constexpr const char* c_LevelScene = "Scenes/Level.stscene";

		// The import of the kit's assets, the script build and two exports, on a slow machine too.
		constexpr std::chrono::minutes c_ExportTimeout(20);

#if defined(ST_PLATFORM_WINDOWS)
		constexpr std::string_view c_ExecutableSuffix = ".exe";
#else
		constexpr std::string_view c_ExecutableSuffix = "";
#endif

		std::filesystem::path GetEditorPath()
		{
			if (const std::optional<std::string> path = Platform::GetEnvVar("STRATA_TEST_EDITOR_PATH"); path && !path->empty())
				return FileSystem::FromUTF8(*path);
			return Platform::GetExecutableDirectory() / FileSystem::FromUTF8("StrataEditor" + std::string(c_ExecutableSuffix));
		}

		nlohmann::json Command(const char* name, nlohmann::json parameters = nlohmann::json::object())
		{
			return { { "command", name }, { "parameters", std::move(parameters) } };
		}

		// The entity of the edited scene with this name, bound to `reference` for the commands after it.
		nlohmann::json FindEntity(const char* name, const char* reference)
		{
			nlohmann::json command = Command("entity.find", { { "name", name } });
			command["bind"] = { { reference, "/entities/0" } };
			return command;
		}

		nlohmann::json Export(const std::filesystem::path& directory)
		{
			return Command("project.export", { { "directory", FileSystem::ToUTF8(directory) }, { "fullscreen", true } });
		}

		// The editor's work on the copy: the level starts the game, with the test's script on an entity of its own.
		nlohmann::json MakeExportCommands(const std::filesystem::path& build, const std::filesystem::path& buildGlobalIllumination)
		{
			nlohmann::json scriptBuild = Command("script.build");
			scriptBuild["expect"] = { { "/success", { { "equals", true } } } };
			nlohmann::json imported = Command("editor.status", { { "sections", { "assets" } } });
			imported["expect"] = { { "/assets/importing", { { "equals", 0 } } }, { "/assets/scanning", { { "equals", nullptr } } } };
			imported["until"] = { { "seconds", 900 } };
			nlohmann::json create = Command("entity.create", { { "name", "Perf Demo" } });
			create["bind"] = { { "perfDemo", "/id" } };
			const nlohmann::json entity = { { "$ref", "perfDemo" } };
			const nlohmann::json postProcess = { { "$ref", "postProcess" } };
			return nlohmann::json::array({
				std::move(scriptBuild), std::move(imported),
				Command("project.setStartScene", { { "scene", c_LevelScene } }),
				Command("scene.open", { { "scene", c_LevelScene } }),
				std::move(create),
				Command("script.add", { { "entity", entity }, { "class", "PerfDemo" },
					{ "fields", { { "SettleSeconds", c_FirstPersonDemoSettleSeconds }, { "DemoSeconds", c_FirstPersonDemoSeconds } } } }),
				Command("scene.save"), Export(build),
				FindEntity("Post Process", "postProcess"),
				Command("component.set", { { "entity", postProcess }, { "component", "PostProcess" }, { "values", { { "GlobalIllumination", true } } } }),
				Command("scene.save"), Export(buildGlobalIllumination) });
		}

	}

	std::optional<FirstPersonDemoGames> ExportFirstPersonDemo(std::string& error)
	{
		const std::filesystem::path editor = GetEditorPath();
		if (!FileSystem::IsRegularFile(editor))
		{
			error = "the export needs the built StrataEditor: " + FileSystem::ToUTF8(editor);
			return std::nullopt;
		}
		const std::filesystem::path project = CopySampleProject("FirstPerson", &error);
		if (project.empty())
			return std::nullopt;
		const std::filesystem::path script = FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "StrataTests" / "Perf" / "FirstPersonDemo" / "PerfDemo.cpp";
		const std::optional<std::string> source = FileSystem::ReadText(script);
		if (!source || !FileSystem::WriteText(project / "Scripts" / "PerfDemo.cpp", *source))
		{
			error = "the demo's script could not be copied from " + FileSystem::ToUTF8(script);
			return std::nullopt;
		}
		const std::filesystem::path directory = CreateTemporaryDirectory("FirstPersonDemo");
		const std::filesystem::path build = directory / "Build";
		const std::filesystem::path buildGlobalIllumination = directory / "BuildGlobalIllumination";
		const std::filesystem::path commands = directory / "Commands.json";
		if (!FileSystem::WriteText(commands, MakeExportCommands(build, buildGlobalIllumination).dump(1, '\t') + "\n"))
		{
			error = "the export's commands could not be written";
			return std::nullopt;
		}

		ProcessSpecification process;
		process.Executable = editor;
		// --quit-after-commands ends the run; the frames (15 minutes headless) bound a command that never answers.
		process.Arguments = { "--no-gpu", "--no-automation", "--quit-after-commands", "--frames", "54000", "--project", FileSystem::ToUTF8(project),
			"--commands", FileSystem::ToUTF8(commands) };
		const Process::RunResult run = Process::Run(process, c_ExportTimeout);
		if (!run.Started || run.TimedOut || run.ExitCode != 0)
		{
			error = (!run.Started ? run.Error : run.TimedOut ? std::string("the editor did not finish the export") : std::string("the editor failed the export"))
				+ "\nEditor output:\n" + run.Output;
			return std::nullopt;
		}
		// A fresh copy has never built its scripts: opening its scene says so.
		if (const std::vector<std::string> messages = FindUnexpectedMessages(run.Output, { "The scripts of 'FirstPerson' are not built yet" }); !messages.empty())
		{
			error = "the export logged messages it should not:";
			for (const std::string& message : messages)
				error += "\n" + message;
			return std::nullopt;
		}
		const std::filesystem::path game = FileSystem::FromUTF8("FirstPerson" + std::string(c_ExecutableSuffix));
		FirstPersonDemoGames games { build / game, buildGlobalIllumination / game };
		if (!FileSystem::IsRegularFile(games.Game) || !FileSystem::IsRegularFile(games.GameGlobalIllumination))
		{
			error = "the export left no game in " + FileSystem::ToUTF8(directory);
			return std::nullopt;
		}
		return games;
	}

}
