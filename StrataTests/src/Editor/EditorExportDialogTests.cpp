#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Editor/GameExport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ScriptBuild.h"
#include "Editor/TestPEImage.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "Scripting/ScriptTestUtils.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Platform.h>
#include <Strata/Project/GameManifest.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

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

namespace
{

	std::string TextOf(std::string_view key)
	{
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
		return item ? item->Text : std::string();
	}

	// A project with a saved start scene.
	void CreateGame(HarnessEditor& editor, const std::filesystem::path& directory, const char* name = "Game")
	{
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", name } });
		editor.Run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		editor.Run("project.setStartScene", { { "scene", "Scenes/Main.stscene" } });
		editor.Frames(2);
	}

	// Opens the dialog for an export of the game's data into `output` (the test executable has no runtime beside it to copy).
	void OpenExport(HarnessEditor& editor, const std::filesystem::path& output)
	{
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		REQUIRE(editor.ReplaceText("Export.Directory", FileSystem::ToUTF8(output)));
		if (TextOf("Export.IncludeRuntime") == "Checked")
			REQUIRE(editor.Click("Export.IncludeRuntime"));
		editor.Frames(1);
	}

	void PressEscape(HarnessEditor& editor)
	{
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(2);
	}

	// Script builds that run the test executable as CMake (STRATA_TEST_FAKE_CMAKE, see TestMain.cpp).
	EditorOptions WithStandInBuild()
	{
		EditorOptions options;
		ScriptBuildSettings settings = ScriptBuildSettings::GetEngineDefaults();
		settings.CMake = GetTestExecutablePath();
		options.ScriptBuild = settings;
		return options;
	}

}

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
		CHECK(TextOf("Export.Caption") == "The open scene has no file yet, and an export packs files: cancel, save it (File > Save Scene), then export.");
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
		CHECK(TextOf("Export.Export") == "Save and Export");
		CHECK(TextOf("Export.Caption").starts_with("Writes the game to "));
		REQUIRE(editor.Click("Export.Export"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Export.OpenFolder").has_value(); }));
		CHECK_FALSE(editor.Context().IsSceneModified());
		CHECK(FileSystem::IsRegularFile(directory / "Exported" / "Game.stpak"));
		const std::optional<std::string> saved = FileSystem::ReadText(directory / "Game" / "Assets" / "Scenes" / "Main.stscene");
		REQUIRE(saved);
		CHECK(saved->find("Late Box") != std::string::npos);
		// Escape closes what is over, as it cancels the form.
		PressEscape(editor);
		CHECK_FALSE(editor.Layer->GetExportDialog().IsOpen());
	}

	TEST_CASE("The Export dialog says what an export would refuse before it is pressed: a playing game, a prefab's changes, those of the scene behind it")
	{
		HarnessEditor editor;
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportRefusals");
		CreateGame(editor, directory / "Game");
		const auto check = [&](std::string_view caption)
		{
			CAPTURE(std::string(caption));
			CHECK_MESSAGE(TextOf("Export.Caption").find(caption) == 0, TextOf("Export.Caption"));
			REQUIRE(UI::ItemProbe::Find("Export.Export"));
			CHECK_FALSE(UI::ItemProbe::Find("Export.Export")->Enabled);
			// The command agrees: it would refuse.
			const EditorCommandResult refused = editor.Layer->GetCommands().Execute(editor.Context(), "project.export",
				{ { "directory", FileSystem::ToUTF8(directory / "Refused") }, { "includeRuntime", false } });
			CHECK_FALSE(refused.IsPending());
			CHECK_FALSE(refused.Success);
		};
		OpenExport(editor, directory / "Exported");
		CHECK(UI::ItemProbe::Find("Export.Export")->Enabled);
		CHECK(TextOf("Export.Export") == "Export");

		// An agent starts the game, and edits a prefab, while the form is open.
		editor.Run("play.start", { { "build", false } });
		editor.Frames(2);
		check("Stop the game before exporting it.");
		editor.Run("play.stop");
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Export.Export")->Enabled);

		const nlohmann::json box = editor.Run("entity.create", { { "name", "Box" } });
		editor.Run("prefab.create", { { "entities", { box["id"] } }, { "path", "Prefabs/Box.stprefab" } });
		editor.Run("scene.save");
		editor.RunToCompletion("prefab.edit", { { "prefab", "Prefabs/Box.stprefab" } });
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Export.Export")->Enabled);
		editor.Run("entity.create", { { "name", "Late" }, { "parent", UUIDToJson(editor.Context().GetEditScene()->FindEntityByName("Box").GetUUID()) } });
		editor.Frames(2);
		REQUIRE(editor.Context().IsEditingPrefab());
		REQUIRE(editor.Context().IsSceneModified());
		check("The prefab being edited has unsaved changes");
		editor.RunToCompletion("prefab.endEdit", { { "force", true } });

		editor.Run("entity.create", { { "name", "Unsaved" } });
		editor.RunToCompletion("prefab.edit", { { "prefab", "Prefabs/Box.stprefab" } });
		editor.Frames(2);
		REQUIRE(editor.Context().IsParkedSceneModified());
		check("The scene behind the prefab has unsaved changes");
	}

	TEST_CASE("A save that fails keeps the export from starting with the old file: the dialog says why, and Back leads to its form")
	{
		HarnessEditor editor;
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportFailedSave");
		CreateGame(editor, directory / "Game");
		editor.Run("entity.create", { { "name", "Late Box" } });
		OpenExport(editor, directory / "Exported");
		REQUIRE(TextOf("Export.Export") == "Save and Export");
		// The scene's folder is a file by the time the save writes.
		const std::filesystem::path scenes = directory / "Game" / "Assets" / "Scenes";
		const std::filesystem::path moved = directory / "Moved";
		std::error_code error;
		std::filesystem::rename(scenes, moved, error);
		REQUIRE_FALSE(error);
		REQUIRE(FileSystem::WriteText(scenes, "not a folder"));
		REQUIRE(editor.Click("Export.Export"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Export.Back").has_value(); }));
		CHECK_FALSE(UI::ItemProbe::Find("Export.Outcome")->Enabled); // A failure
		CHECK_MESSAGE(TextOf("Export.Outcome").find("save") != std::string::npos, TextOf("Export.Outcome"));
		CHECK_FALSE(FileSystem::Exists(directory / "Exported" / "Game.stpak"));
		CHECK(editor.Context().IsSceneModified());

		// Put right, Back and once more.
		REQUIRE(FileSystem::Remove(scenes));
		std::filesystem::rename(moved, scenes, error);
		REQUIRE_FALSE(error);
		REQUIRE(editor.Click("Export.Back"));
		editor.Frames(2);
		REQUIRE(editor.Click("Export.Export"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Export.OpenFolder").has_value(); }));
		CHECK(FileSystem::IsRegularFile(directory / "Exported" / "Game.stpak"));
	}

	TEST_CASE("Why an export failed is gone once the dialog opens again, and in another project")
	{
		HarnessEditor editor;
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportOldError");
		CreateGame(editor, directory / "Game");
		OpenExport(editor, directory / "Exported");
		// Something stands where the pack goes.
		REQUIRE(FileSystem::CreateDirectories(directory / "Exported" / "Game.stpak" / "In the way"));
		REQUIRE(editor.Click("Export.Export"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Export.Back").has_value(); }));
		const std::string failure = TextOf("Export.Outcome");
		CHECK_FALSE(failure.empty());
		REQUIRE(editor.Click("Export.Back"));
		editor.Frames(2);
		CHECK(TextOf("Export.Caption") == failure); // Beside what may be changed about it
		REQUIRE(editor.Click("Export.Cancel"));
		editor.Frames(2);
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		CHECK(TextOf("Export.Caption").starts_with("Writes the game to "));
		REQUIRE(editor.Click("Export.Export"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Export.Back").has_value(); }));
		REQUIRE(editor.Click("Export.Close"));
		editor.Frames(2);
		CreateGame(editor, directory / "Other", "Other");
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Export.Directory"));
		CHECK(TextOf("Export.Caption").starts_with("Writes the game to "));
	}

	TEST_CASE("The Export dialog builds the scripts it needs in the same click, and says why when that fails")
	{
		ScopedEnvironmentVariable fakeCMake("STRATA_TEST_FAKE_CMAKE", "succeed");
		HarnessEditor editor({}, WithStandInBuild());
		editor.Frames(1);
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportBuild");
		CreateGame(editor, directory / "Game");
		const ScriptBuilder& builder = editor.Context().GetScriptBuilder();

		// Scripts that changed after they were built.
		WriteOutdatedModule(editor.Context().GetProject()->GetScriptModulePath());
		editor.Run("script.reload");
		REQUIRE(editor.Context().GetPlayBuildReason());
		const uint64_t builds = builder.GetLastResult().ID;
		OpenExport(editor, directory / "Exported");
		CHECK(TextOf("Export.Export") == "Build and Export");
		CHECK(TextOf("Export.Caption").find("and its scripts, which it builds first.") != std::string::npos);
		REQUIRE(editor.Click("Export.Export"));
		CHECK(editor.Layer->GetExportDialog().IsExporting());
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Export.OpenFolder").has_value(); }, std::chrono::seconds(60)));
		CHECK(builder.GetLastResult().ID == builds + 1);
		CHECK(FileSystem::IsRegularFile(directory / "Exported" / "Game.stpak"));
		REQUIRE(editor.Click("Export.Close"));
		editor.Frames(2);

		// Built, the button only exports; with changes of the scene and of the scripts it does all three.
		OpenExport(editor, directory / "Exported");
		CHECK(TextOf("Export.Export") == "Export");
		REQUIRE(editor.Click("Export.Cancel"));
		editor.Frames(2);
		editor.Run("entity.create", { { "name", "Box" } });
		const std::filesystem::path source = editor.Context().GetProject()->GetScriptSourceDirectory() / "Spinner.cpp";
		REQUIRE(FileSystem::WriteText(source, *FileSystem::ReadText(source) + "// Changed\n"));
		ScopedEnvironmentVariable failing("STRATA_TEST_FAKE_CMAKE", "fail");
		OpenExport(editor, directory / "Exported");
		CHECK(TextOf("Export.Export") == "Save, Build and Export");
		REQUIRE(editor.Click("Export.Export"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Export.Back").has_value(); }, std::chrono::seconds(60)));
		CHECK_MESSAGE(TextOf("Export.Outcome").find("The scripts must be built before exporting, and the build failed") == 0, TextOf("Export.Outcome"));
		CHECK_FALSE(editor.Context().IsSceneModified()); // Saved all the same
	}

	TEST_CASE("Scripts a scene uses that were never built are built by the export, not refused by it")
	{
		// The stand-in for CMake builds nothing: what is checked is that the export asked for a build, and says what came of it.
		ScopedEnvironmentVariable fakeCMake("STRATA_TEST_FAKE_CMAKE", "succeed");
		HarnessEditor editor({}, WithStandInBuild());
		editor.Frames(1);
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportNeverBuilt");
		CreateGame(editor, directory / "Game");
		editor.Run("entity.create", { { "name", "Scripted" }, { "components", { { "Script", nlohmann::json::object() } } } });
		editor.Run("scene.save");
		const uint64_t builds = editor.Context().GetScriptBuilder().GetLastResult().ID;
		OpenExport(editor, directory / "Exported");
		CHECK(TextOf("Export.Export") == "Build and Export");
		REQUIRE(editor.Click("Export.Export"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Export.Back").has_value(); }, std::chrono::seconds(60)));
		CHECK(editor.Context().GetScriptBuilder().GetLastResult().ID == builds + 1);
		CHECK_MESSAGE(TextOf("Export.Outcome").find("The scripts must be built before exporting, and the build failed: The build succeeded but produced no") == 0, TextOf("Export.Outcome"));
	}

	TEST_CASE("Escape closes the loading scene's open list first, then the Export dialog")
	{
		HarnessEditor editor;
		CreateGame(editor, CreateTemporaryDirectory("EditorExportEscape") / "Game");
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		REQUIRE(editor.Click("Export.LoadingScene"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Export.LoadingScene.None"));
		PressEscape(editor);
		CHECK_FALSE(UI::ItemProbe::Find("Export.LoadingScene.None"));
		CHECK(editor.Layer->GetExportDialog().IsOpen());
		PressEscape(editor);
		CHECK_FALSE(editor.Layer->GetExportDialog().IsOpen());
	}

	TEST_CASE("A finished export says which file starts the game and what to give to players, and offers its folder first")
	{
		HarnessEditor editor;
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportSentence");
		CreateGame(editor, directory / "Game");
		// Any file stands in for the runtime (on Windows an executable, which the export stamps), with its notices beside it.
		const std::filesystem::path runtime = directory / "Runtime" / "FakeRuntime.bin";
		REQUIRE(FileSystem::CreateDirectories(runtime.parent_path()));
#if defined(ST_PLATFORM_WINDOWS)
		REQUIRE(FileSystem::WriteBytes(runtime, BuildTestPEImage()));
#else
		REQUIRE(FileSystem::WriteText(runtime, "runtime"));
#endif
		REQUIRE(FileSystem::WriteText(runtime.parent_path() / "ThirdPartyNotices.md", "notices"));
		const std::string program = GetExecutableFileName("Game");
		const std::string sentence = fmt::format("Start '{}' there to play it. To give the game to someone, give them the whole folder (zip it).", program);

		// An agent's export, which the open dialog follows.
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		editor.Layer->GetCommandRunner().Run(editor.Context(), editor.Layer->GetCommands(), "project.export",
			{ { "directory", FileSystem::ToUTF8(directory / "Exported") }, { "runtime", FileSystem::ToUTF8(runtime) } }, {});
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Export.OpenFolder").has_value(); }));
		CHECK_MESSAGE(TextOf("Export.Outcome").find(sentence) != std::string::npos, TextOf("Export.Outcome"));
		REQUIRE(UI::ItemProbe::Find("Export.Close"));
		// Where the primary button of every dialog is.
		CHECK(UI::ItemProbe::Find("Export.Close")->Max.x < UI::ItemProbe::Find("Export.OpenFolder")->Min.x);

		// The notification that remains when the dialog was hidden says the same, and leads to the folder.
		const EditorNotification* told = nullptr;
		for (const EditorNotification& notification : editor.Context().GetNotifications().GetActive())
			told = notification.Title == "Game exported" ? &notification : told;
		REQUIRE(told);
		CHECK(told->Message == fmt::format("Start '{}' in the folder 'Exported' to play it. Players need the whole folder.", program));
		CHECK(told->Folder == directory / "Exported");
		REQUIRE(editor.Click("Export.Close"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Toast.0.Folder").has_value(); }));

		// The dialog's own export hears of the program through its command's answer. The runtime is looked for beside the running
		// program: where the tests were built with it, the real one.
		const std::filesystem::path beside = Platform::GetExecutableDirectory() / GetExecutableFileName("StrataRuntime");
		if (!FileSystem::IsRegularFile(beside) || !FileSystem::IsRegularFile(beside.parent_path() / "ThirdPartyNotices.md"))
		{
			MESSAGE("skipped: no runtime beside the tests to export with the dialog");
			return;
		}
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		REQUIRE(editor.ReplaceText("Export.Directory", FileSystem::ToUTF8(directory / "Own")));
		editor.Frames(1);
		REQUIRE(TextOf("Export.IncludeRuntime") == "Checked");
		REQUIRE(editor.Click("Export.Export"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Export.OpenFolder").has_value(); }, std::chrono::seconds(60)));
		CHECK_MESSAGE(TextOf("Export.Outcome").find(sentence) != std::string::npos, TextOf("Export.Outcome"));
	}

	TEST_CASE("The Export dialog's fields start as project.export's defaults, except what players get: fullscreen, and no debug symbols")
	{
		HarnessEditor editor;
		const std::filesystem::path directory = CreateTemporaryDirectory("EditorExportDialogDefaults");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Defaults Game" } });
		editor.Frames(2);
		REQUIRE(editor.Click("Toolbar.Export"));
		editor.Frames(2);
		REQUIRE(editor.Layer->GetExportDialog().IsOpen());

		// What the dialog sends unless changed is what the command does without the parameters.
		const GameExportOptions defaults;
		auto shown = [](std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key), " in the last frame");
			return item->Text;
		};
		auto checked = [](bool value) { return std::string(value ? "Checked" : "Unchecked"); };
		CHECK(shown("Export.IncludeScriptSymbols") == checked(false));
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
