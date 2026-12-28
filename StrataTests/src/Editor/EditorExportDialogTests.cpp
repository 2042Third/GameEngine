#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Editor/GameExport.h"
#include "Editor/HarnessEditor.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Project/GameManifest.h>
#include <Strata/Project/Project.h>

#include <spdlog/fmt/fmt.h>

#include <atomic>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

TEST_SUITE("Editor.ExportDialog")
{
	TEST_CASE("The Export dialog exports the open project, showing its progress, and leads to the folder")
	{
		ScopedJobSystem jobs(8, 2);
		HarnessEditor editor;
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportDialog");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Dialog Game" } });
		editor.Run("entity.create", { { "name", "Box" }, { "components", { { "MeshRenderer", { { "Mesh", "0000000000000001" } } } } } });
		editor.Run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		// A large file, so that the export takes frames.
		std::vector<uint8_t> noise(48u << 20);
		uint32_t state = 777;
		for (uint8_t& byte : noise)
		{
			state = state * 1664525u + 1013904223u;
			byte = static_cast<uint8_t>(state >> 24);
		}
		REQUIRE(FileSystem::WriteBytes(directory / "Game" / "Assets" / "Large.ttf", noise));
		editor.Run("project.open", { { "path", FileSystem::ToUTF8(directory / "Game") } });
		editor.Run("project.setStartScene", { { "scene", "Scenes/Main.stscene" } });
		editor.Frames(3);

		// The toolbar's Export button opens the dialog, which suggests a directory next to the project.
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		REQUIRE(editor.Layer->GetExportDialog().IsOpen());
		REQUIRE(UI::ItemProbe::Find("Export.Directory").has_value());
		const std::filesystem::path output = directory / "Exported";
		REQUIRE(editor.ReplaceText("Export.Directory", FileSystem::ToUTF8(output)));
		REQUIRE(editor.Click("Export.IncludeRuntime")); // The test executable has no runtime beside it to copy
		REQUIRE(editor.Click("Export.Export"));
		CHECK(editor.Layer->GetExportDialog().IsExporting());

		// While it runs the editor keeps drawing frames, the dialog its progress and the toolbar the share done.
		std::vector<std::string> labels;
		REQUIRE(editor.FramesUntil([&]()
		{
			if (const std::optional<UI::ItemProbe::Item> bar = UI::ItemProbe::Find("Export.Progress"))
				labels.push_back(bar->Text);
			return UI::ItemProbe::Find("Export.OpenFolder").has_value();
		}));
		REQUIRE_FALSE(labels.empty());
		CHECK(labels.front().find('%') != std::string::npos);
		CHECK(labels.back() == "Done");
		CHECK_FALSE(editor.Layer->GetExportDialog().IsExporting());
		CHECK(FileSystem::IsRegularFile(output / "Dialog Game.stpak"));
		CHECK(FileSystem::IsRegularFile(output / "Dialog Game.stgame"));
		CHECK_FALSE(FileSystem::Exists(output / GetExecutableFileName("Dialog Game")));
		// A person's game starts in fullscreen, unless they said otherwise.
		const std::optional<GameManifest> manifest = GameManifest::Load(output / "Dialog Game.stgame");
		REQUIRE(manifest.has_value());
		CHECK(manifest->Fullscreen);

		// Where the game is, what the folder is for and how large it is, in that order.
		REQUIRE(UI::ItemProbe::Find("Export.Outcome").has_value());
		const std::string outcome = UI::ItemProbe::Find("Export.Outcome")->Text;
		CHECK(outcome.starts_with("The game is in "));
		CHECK(outcome.find("It holds the game's data without the program that plays it.") != std::string::npos);
		CHECK(outcome.find(" assets in ") != std::string::npos);

		REQUIRE(editor.Click("Export.Close"));
		editor.Frames(2);
		CHECK_FALSE(editor.Layer->GetExportDialog().IsOpen());
	}

	TEST_CASE("The Export dialog saves a changed scene with the export, says when it cannot, and closes with Escape")
	{
		HarnessEditor editor;
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportUnsaved");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Game" } });
		editor.Run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		editor.Run("project.setStartScene", { { "scene", "Scenes/Main.stscene" } });
		editor.Run("scene.new", { { "force", true } });
		editor.Run("entity.create", { { "name", "Untold" } });
		editor.Frames(2);
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		// A scene that was never saved is in no export: said before anything is pressed.
		CHECK_FALSE(UI::ItemProbe::Find("Export.Export")->Enabled);
		REQUIRE(editor.Click("Export.Cancel"));
		editor.Frames(2);

		editor.RunToCompletion("scene.open", { { "scene", "Scenes/Main.stscene" }, { "force", true } });
		editor.Run("entity.create", { { "name", "Late Box" } });
		CHECK(editor.Context().IsSceneModified());
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		REQUIRE(editor.ReplaceText("Export.Directory", FileSystem::ToUTF8(directory / "Exported")));
		REQUIRE(editor.Click("Export.IncludeRuntime"));
		REQUIRE(UI::ItemProbe::Find("Export.Export")->Enabled);
		REQUIRE(editor.Click("Export.Export"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Export.OpenFolder").has_value(); }));
		CHECK_FALSE(editor.Context().IsSceneModified());
		CHECK(FileSystem::IsRegularFile(directory / "Exported" / "Game.stpak"));
		const std::optional<std::string> saved = FileSystem::ReadText(directory / "Game" / "Assets" / "Scenes" / "Main.stscene");
		REQUIRE(saved);
		CHECK(saved->find("Late Box") != std::string::npos);
		// Escape closes what is over, as it cancels the form.
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(2);
		CHECK_FALSE(editor.Layer->GetExportDialog().IsOpen());
	}

	TEST_CASE("The Export dialog's fields start as project.export's defaults, except that a person's game starts in fullscreen")
	{
		HarnessEditor editor;
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportDialogDefaults");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Defaults Game" } });
		editor.Frames(2);
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		REQUIRE(editor.Layer->GetExportDialog().IsOpen());

		// What the dialog sends unless changed is what the command does without the parameters, e.g. no script symbols in
		// Dist editors.
		const GameExportOptions defaults;
		auto shown = [](std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key), " in the last frame");
			return item->Text;
		};
		auto checked = [](bool value) { return std::string(value ? "Checked" : "Unchecked"); };
		CHECK(shown("Export.IncludeScriptSymbols") == checked(defaults.IncludeScriptSymbols));
		CHECK(shown("Export.IncludeRuntime") == checked(defaults.IncludeRuntime));
		CHECK(shown("Export.Fullscreen") == checked(true));
		CHECK(shown("Export.Prune") == checked(defaults.Prune));
		CHECK(shown("Export.Width") == std::to_string(defaults.WindowWidth));
		CHECK(shown("Export.Height") == std::to_string(defaults.WindowHeight));
		// The window's size matters once the game starts in one.
		CHECK_FALSE(UI::ItemProbe::Find("Export.Width")->Enabled);
		REQUIRE(editor.Click("Export.Fullscreen"));
		editor.Frames(1);
		CHECK(UI::ItemProbe::Find("Export.Width")->Enabled);
		CHECK(UI::ItemProbe::Find("Export.Height")->Enabled);
	}

	TEST_CASE("The Export dialog says what leaving out the unused assets saves, counting again only when something changed")
	{
		HarnessEditor editor;
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportDialogSavings");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Savings Game" } });
		editor.Run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		editor.Run("project.setStartScene", { { "scene", "Scenes/Main.stscene" } });
		const EditorAssetManager& assets = *editor.Context().GetAssetManager();
		auto shown = []()
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find("Export.Savings");
			return item ? item->Text : std::string();
		};
		auto open = [&]()
		{
			editor.Frames(3);
			REQUIRE(editor.Click("Toolbar.Export"));
			REQUIRE(editor.FramesUntil([&]() { return !shown().empty() && shown().find("imported") == std::string::npos; }));
		};
		open();
		CHECK(shown() == "Saves nothing now: the scenes use every asset.");
		REQUIRE(editor.Click("Export.Cancel"));
		editor.Frames(2);
		editor.Run("scene.new");
		editor.Run("scene.saveAs", { { "path", "Scenes/Other.stscene" } });

		// Another scene is no waste; a sound no scene plays is.
		REQUIRE(FileSystem::WriteBytes(directory / "Unused.wav", CreateSineWav(1.0f)));
		editor.RunToCompletion("asset.import", { { "file", FileSystem::ToUTF8(directory / "Unused.wav") } });
		REQUIRE(editor.FramesUntil([&]() { return assets.FindAssetByPath("Unused.wav").IsValid() && !assets.HasPendingImports(); }));
		const uint64_t plans = assets.GetPackPlanCount();
		open();
		CHECK(shown().starts_with("Saves about "));
		CHECK(shown().find(": 1 of 3 assets are used by no scene.") != std::string::npos);
		CHECK(shown().ends_with("in Project Settings > Export first."));
		editor.Frames(5);
		CHECK(assets.GetPackPlanCount() == plans + 1);

		// As the pruned export finds it.
		const std::optional<GameExportSavings> savings = FindExportSavings(editor.Context());
		REQUIRE(savings);
		CHECK(savings->UnusedAssets == 1);
		CHECK(savings->Assets == 3);
		AssetPackBuildOptions options;
		options.Prune = true;
		options.StartScene = editor.Context().GetProject()->GetConfig().StartScene;
		AssetPackBuildPlan pruned;
		std::string error;
		REQUIRE_MESSAGE(assets.PlanAssetPack(options, pruned, &error), error);
		REQUIRE(pruned.Excluded.size() == 1);
		CHECK(pruned.Excluded[0].Path == "Unused.wav");
		CHECK(savings->UnusedBytes > 0);
		CHECK(savings->UnusedBytes < savings->Bytes);

		// Listed as an asset scripts load, it is no waste; gone from the project, the list's entry is why the export would fail.
		editor.Run("project.setExportSettings", { { "alwaysInclude", nlohmann::json::array({ "Unused.wav" }) } });
		editor.Frames(2);
		CHECK(shown() == "Saves nothing now: the scenes use every asset.");
		editor.RunToCompletion("asset.delete", { { "asset", "Unused.wav" } });
		REQUIRE(editor.FramesUntil([&]() { return shown().find("Unused.wav") != std::string::npos; }));
		CHECK_FALSE(shown().starts_with("Saves"));
	}

	TEST_CASE("The Export dialog counts what a scene uses once its save is written, and says when it counts the last saved one")
	{
		ScopedJobSystem jobs(2, 1);
		HarnessEditor editor;
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportDialogSaving");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Saving Game" } });
		editor.Run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		editor.Run("project.setStartScene", { { "scene", "Scenes/Main.stscene" } });
		const nlohmann::json material = editor.Run("material.create", { { "path", "Paint.stmat" } });
		editor.Frames(3);
		auto shown = []()
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find("Export.Savings");
			return item ? item->Text : std::string();
		};
		editor.Run("entity.create", { { "name", "Box" }, { "components", { { "MeshRenderer", { { "Mesh", "0000000000000001" }, { "Material", material["asset"] } } } } } });
		REQUIRE(editor.Context().IsSceneModified());
		editor.Frames(1);
		REQUIRE(editor.Click("Toolbar.Export"));
		REQUIRE(editor.FramesUntil([&]() { return shown().starts_with("Saves"); }));
		CHECK(shown().find("1 of 2 assets are used by no scene (as last saved).") != std::string::npos);

		// Saved with the dialog open, the background threads (which write saves) held busy so that the save takes frames: nothing
		// is counted from the old file while the new one is written.
		std::atomic<bool> release = false;
		std::atomic<uint32_t> holding = 0;
		std::vector<JobHandle> blockers;
		for (uint32_t index = 0; index < JobSystem::GetBackgroundThreadCount(); index++)
		{
			blockers.push_back(JobSystem::Submit([&release, &holding]()
			{
				holding++;
				while (!release)
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}, JobPriority::Background));
		}
		while (holding < blockers.size())
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		bool finished = false;
		const bool started = editor.Layer->GetCommandRunner().Run(editor.Context(), editor.Layer->GetCommands(), "scene.save", nlohmann::json::object(),
			[&finished](const EditorCommandResult& result) { finished = result.Success; });
		editor.Frames(3);
		CHECK(started);
		CHECK_FALSE(finished);
		CHECK(editor.Context().HasSavesInFlight());
		CHECK(shown() == "What this saves shows once the project's assets are imported and saved.");
		release = true;
		for (const JobHandle& blocker : blockers)
			blocker.Wait();
		REQUIRE(editor.FramesUntil([&]() { return finished && shown() == "Saves nothing now: the scenes use every asset."; }));
	}

	TEST_CASE("The Export dialog sets the project's loading scene among its other scenes")
	{
		HarnessEditor editor;
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportDialogLoadingScene");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Loading Game" } });
		editor.Run("entity.create", { { "name", "Box" }, { "components", { { "MeshRenderer", { { "Mesh", "0000000000000001" } } } } } });
		editor.Run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		editor.Run("project.setStartScene", { { "scene", "Scenes/Main.stscene" } });
		editor.Run("entity.create", { { "name", "Spinner" } });
		editor.Run("scene.saveAs", { { "path", "Scenes/Loading.stscene" } });
		editor.Frames(3);
		const Ref<Project> project = editor.Context().GetProject();
		REQUIRE(project);
		const AssetHandle loading = editor.Context().GetAssetManager()->FindAssetByPath("Scenes/Loading.stscene");
		REQUIRE(loading.IsValid());

		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		REQUIRE(editor.Layer->GetExportDialog().IsOpen());
		REQUIRE(UI::ItemProbe::Find("Export.LoadingScene"));
		CHECK(UI::ItemProbe::Find("Export.LoadingScene")->Text == "None");

		// The list offers none and the scenes but the start scene.
		REQUIRE(editor.Click("Export.LoadingScene"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Export.LoadingScene.None"));
		REQUIRE(UI::ItemProbe::Find("Export.LoadingScene.0"));
		CHECK(UI::ItemProbe::Find("Export.LoadingScene.0")->Text == "Scenes/Loading.stscene");
		CHECK_FALSE(UI::ItemProbe::Find("Export.LoadingScene.1"));
		const uint64_t plans = editor.Context().GetAssetManager()->GetPackPlanCount();
		REQUIRE(editor.Click("Export.LoadingScene.0"));
		editor.Frames(2);
		// Picked, it is the project's setting, saved in the project file, and the dialog stays open.
		CHECK(project->GetConfig().Export.LoadingScene == loading);
		const std::optional<std::string> projectFile = FileSystem::ReadText(project->GetProjectFile());
		REQUIRE(projectFile);
		CHECK(projectFile->find(loading.ToString()) != std::string::npos);
		CHECK(editor.Layer->GetExportDialog().IsOpen());
		REQUIRE(UI::ItemProbe::Find("Export.LoadingScene"));
		CHECK(UI::ItemProbe::Find("Export.LoadingScene")->Text == "Scenes/Loading.stscene");
		// What it uses is in use: counted again.
		CHECK(editor.Context().GetAssetManager()->GetPackPlanCount() > plans);

		// None takes it back.
		REQUIRE(editor.Click("Export.LoadingScene"));
		editor.Frames(2);
		REQUIRE(editor.Click("Export.LoadingScene.None"));
		editor.Frames(2);
		CHECK_FALSE(project->GetConfig().Export.LoadingScene.IsValid());
		CHECK(UI::ItemProbe::Find("Export.LoadingScene")->Text == "None");
	}

	TEST_CASE("The Export dialog shows an export a command started and cancels it")
	{
		// One I/O thread, held busy until the export was cancelled: the export cannot end before.
		ScopedJobSystem jobs(2, 1);
		HarnessEditor editor;
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportDialogWatch");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Watched Game" } });
		editor.Run("entity.create", { { "name", "Box" }, { "components", { { "MeshRenderer", { { "Mesh", "0000000000000001" } } } } } });
		editor.Run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		editor.Run("project.setStartScene", { { "scene", "Scenes/Main.stscene" } });
		editor.Frames(3);

		std::atomic<bool> release = false;
		std::atomic<bool> holding = false;
		const JobHandle blocker = JobSystem::SubmitIO([&]()
		{
			holding = true;
			while (!release)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
		});
		while (!holding)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));

		// An agent exports (automation runs commands through the runner, like command scripts).
		std::vector<EditorCommandResult> results;
		auto exportTo = [&](const char* name)
		{
			return editor.Layer->GetCommandRunner().Run(editor.Context(), editor.Layer->GetCommands(), "project.export",
				{ { "directory", FileSystem::ToUTF8(directory / name) }, { "includeRuntime", false } },
				[&results](const EditorCommandResult& result) { results.push_back(result); });
		};
		REQUIRE(exportTo("Cancelled"));

		// The toolbar's button shows the export running: clicking it shows its progress, not a form to start another.
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(1);
		REQUIRE(editor.Layer->GetExportDialog().IsOpen());
		CHECK(UI::ItemProbe::Find("Export.Progress").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Export.Directory").has_value());
		CHECK_FALSE(editor.Layer->GetExportDialog().IsExporting()); // The dialog did not start it

		// Cancel Export stops it: the agent's command fails as cancelled, and the dialog says how it ended.
		const uint64_t beforeCancel = Log::GetBuffer().GetLatestSequence();
		REQUIRE(editor.Click("Export.Cancel"));
		release = true;
		blocker.Wait();
		REQUIRE(editor.FramesUntil([&]() { return !results.empty(); }));
		CHECK(results[0].ErrorKind == EditorCommandError::Cancelled);
		editor.Frames(1);
		CHECK(UI::ItemProbe::Find("Export.Back").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Export.Progress").has_value());
		for (const LogEntry& entry : Log::GetBuffer().GetEntries(beforeCancel))
			CHECK_MESSAGE(entry.Message.find("project.cancelExport") == std::string::npos, entry.Message); // The command succeeded

		// An export an agent starts while the dialog is open is followed to its end.
		REQUIRE(exportTo("Exported"));
		std::vector<std::string> labels;
		const bool followed = editor.FramesUntil([&]()
		{
			if (const std::optional<UI::ItemProbe::Item> bar = UI::ItemProbe::Find("Export.Progress"))
				labels.push_back(bar->Text);
			return UI::ItemProbe::Find("Export.OpenFolder").has_value();
		});
		if (!followed)
		{
			// Where the export and the dialog stood: one macOS CI run timed out here, which no other run reproduced.
			const Ref<GameExport>& latest = editor.Context().GetGameExport();
			MESSAGE(fmt::format("export: {}, stage '{}', error '{}'; command results: {} (last error '{}'); progress labels seen: {}; "
				"Back shown: {}", latest ? GameExportStateToString(latest->GetState()) : "none", latest ? latest->GetStage() : std::string(),
				latest ? latest->GetError() : std::string(), results.size(), results.empty() ? std::string() : results.back().Error,
				labels.size(), UI::ItemProbe::Find("Export.Back").has_value()));
		}
		REQUIRE(followed);
		REQUIRE(results.size() == 2);
		CHECK(results[1].Success);
		REQUIRE_FALSE(labels.empty());
		CHECK(labels.back() == "Done");
		CHECK(FileSystem::IsRegularFile(directory / "Exported" / "Watched Game.stpak"));
		REQUIRE(editor.Click("Export.Close"));
		editor.Frames(2);
		CHECK_FALSE(editor.Layer->GetExportDialog().IsOpen());
	}

	TEST_CASE("The Export dialog shows the outcome of an agent's export that started and ended between two of its frames")
	{
		// A small export can start and end before the dialog draws again (one macOS CI run did): the dialog then never saw it
		// running, and must still show how it ended rather than what it showed before.
		ScopedJobSystem jobs(2, 1);
		HarnessEditor editor;
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportDialogQuick");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Quick Game" } });
		editor.Run("entity.create", { { "name", "Box" }, { "components", { { "MeshRenderer", { { "Mesh", "0000000000000001" } } } } } });
		editor.Run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		editor.Run("project.setStartScene", { { "scene", "Scenes/Main.stscene" } });
		editor.Frames(3);
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Export.Directory").has_value());

		std::vector<EditorCommandResult> results;
		REQUIRE(editor.Layer->GetCommandRunner().Run(editor.Context(), editor.Layer->GetCommands(), "project.export",
			{ { "directory", FileSystem::ToUTF8(directory / "Exported") }, { "includeRuntime", false } },
			[&results](const EditorCommandResult& result) { results.push_back(result); }));
		const Ref<GameExport> exporter = editor.Context().GetGameExport();
		REQUIRE(exporter);

		// The export runs to its end with no frame drawn: the main thread's steps (Update) until it writes, then its I/O job.
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while ((exporter->GetState() == GameExportState::WaitingForImports || exporter->GetState() == GameExportState::CookingWorlds) &&
			!exporter->IsFinished() && std::chrono::steady_clock::now() < deadline)
		{
			exporter->Update();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		exporter->Wait();
		REQUIRE(exporter->IsFinished());
		REQUIRE(exporter->GetState() == GameExportState::Succeeded);

		editor.Frames(1);
		const std::optional<UI::ItemProbe::Item> bar = UI::ItemProbe::Find("Export.Progress");
		REQUIRE(bar.has_value());
		CHECK(bar->Text == "Done");
		CHECK(UI::ItemProbe::Find("Export.OpenFolder").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Export.Directory").has_value());
		REQUIRE(editor.FramesUntil([&]() { return !results.empty(); }));
		CHECK(results[0].Success);

		// Once closed and opened again, the dialog shows its form: an export that ended before it opened is not followed.
		REQUIRE(editor.Click("Export.Close"));
		editor.Frames(2);
		REQUIRE_FALSE(editor.Layer->GetExportDialog().IsOpen());
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Export.Directory").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Export.OpenFolder").has_value());
	}

	TEST_CASE("The Export dialog checks its directory when the text changes or it opens and not every frame")
	{
		HarnessEditor editor;
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportDialogCheck");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Checked Game" } });
		editor.Frames(2);
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		auto exportEnabled = []()
		{
			const std::optional<UI::ItemProbe::Item> button = UI::ItemProbe::Find("Export.Export");
			REQUIRE(button.has_value());
			return button->Enabled;
		};
		const std::filesystem::path output = directory / "Output";
		REQUIRE(editor.ReplaceText("Export.Directory", FileSystem::ToUTF8(output)));
		editor.Frames(1);
		CHECK(exportEnabled());

		// A file appears where the game would go. The check asks the file system, which can block on a drive that went
		// away, so it does not run again for the same text in later frames.
		REQUIRE(FileSystem::WriteText(output, "not a directory"));
		editor.Frames(3);
		CHECK(exportEnabled());

		// It runs again when the dialog opens again,
		REQUIRE(editor.Click("Export.Cancel"));
		editor.Frames(2);
		REQUIRE_FALSE(editor.Layer->GetExportDialog().IsOpen());
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		CHECK_FALSE(exportEnabled());

		// and when the text changes.
		REQUIRE(editor.ReplaceText("Export.Directory", FileSystem::ToUTF8(directory / "Elsewhere")));
		editor.Frames(1);
		CHECK(exportEnabled());
	}
}
