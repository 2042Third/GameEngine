#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorPreferences.h"
#include "Editor/HarnessEditor.h"
#include "Editor/SceneRecovery.h"
#include "Editor/SettingsFileWriter.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Project/Project.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneSerializer.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// No silent data loss: every command that replaces the edited scene refuses to discard its unsaved changes unless told to
// (force), and says when it did.

using namespace Strata;

namespace
{

	// Job threads for a test that holds a settings file's write on its job (without them, a write runs where it is submitted).
	struct WriterJobSystem
	{
		WriterJobSystem()
		{
			JobSystemSpecification specification;
			specification.WorkerThreadCount = 2;
			specification.IOThreadCount = 2;
			specification.BackgroundThreadCount = 1;
			JobSystem::Init(specification);
		}

		~WriterJobSystem()
		{
			JobSystem::Shutdown();
		}

		WriterJobSystem(const WriterJobSystem&) = delete;
		WriterJobSystem& operator=(const WriterJobSystem&) = delete;
	};

	struct SafetyHarness
	{
		std::filesystem::path Root;
		EditorContext Context;
		EditorCommandRegistry Commands;

		explicit SafetyHarness(const std::string& name)
			: Root(Tests::CreateTemporaryDirectory(name)), Context(MakeSpecification(Root))
		{
			Run("project.create", { { "directory", FileSystem::ToUTF8(Root / "Game") }, { "name", "Game" }, { "template", "basic3d" } });
			REQUIRE(Context.GetSceneHandle().IsValid());
			REQUIRE_FALSE(Context.IsSceneModified());
			// Another project to open, and a copy of a sample to open (only Tetris: not every sample of the repository).
			REQUIRE(Project::Create(Root / "Other", "Other") != nullptr);
			std::string error;
			REQUIRE_MESSAGE(Tests::CopySamples(Root / "Samples", { "Tetris" }, &error), error);
		}

		static EditorContextSpecification MakeSpecification(const std::filesystem::path& root)
		{
			EditorContextSpecification specification;
			specification.WatchAssetFiles = false;
			specification.HotReloadScripts = false;
			specification.SamplesDirectory = root / "Samples";
			return specification;
		}

		// Commands that open scenes and projects answer once the scene is open (scene streaming): run to completion.
		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return Tests::RunCommandToCompletion(Context, Commands, name, parameters);
		}

		EditorCommandResult Execute(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return Tests::CompleteCommand(Context, Commands.Execute(Context, name, parameters));
		}
	};

	// What a refused command must leave as it was: the scene, its undo history and the open project.
	struct EditorState
	{
		nlohmann::json Scene;
		AssetHandle SceneHandle = UUID::Null();
		std::vector<std::string> History;
		size_t Position = 0;
		bool Modified = false;
		std::string Project;

		bool operator==(const EditorState& other) const = default;
	};

	EditorState CaptureState(EditorContext& context)
	{
		EditorState state;
		state.Scene = SceneSerializer::Serialize(*context.GetEditScene());
		state.SceneHandle = context.GetSceneHandle();
		state.History = context.GetUndoStack().GetHistory();
		state.Position = context.GetUndoStack().GetPosition();
		state.Modified = context.IsSceneModified();
		state.Project = context.HasProject() ? FileSystem::ToUTF8(context.GetProject()->GetProjectFile()) : std::string();
		return state;
	}

	// The commands that replace the edited scene.
	constexpr const char* c_DiscardingCommands[] = { "scene.open", "scene.new", "project.open", "project.create", "project.close", "project.openSample" };

	// One of them with parameters that work in a SafetyHarness rooted at `root`.
	struct DiscardingCommand
	{
		nlohmann::json Parameters;
		std::filesystem::path Created; // What the command makes on disk (it must not exist after a refusal)
	};

	DiscardingCommand MakeDiscardingCommand(std::string_view name, const std::filesystem::path& root)
	{
		if (name == "scene.open")
			return { { { "scene", "Scenes/Main.stscene" } }, {} };
		if (name == "scene.new")
			return { { { "name", "Fresh" } }, {} };
		if (name == "project.open")
			return { { { "path", FileSystem::ToUTF8(root / "Other") } }, {} };
		if (name == "project.create")
			return { { { "directory", FileSystem::ToUTF8(root / "Created") }, { "name", "Created" } }, root / "Created" };
		if (name == "project.openSample")
			return { { { "sample", "Tetris" }, { "directory", FileSystem::ToUTF8(root / "Tetris") } }, root / "Tetris" };
		return { nlohmann::json::object(), {} };
	}

	nlohmann::json WithForce(nlohmann::json parameters)
	{
		parameters["force"] = true;
		return parameters;
	}

	// Ctrl+Shift+S: Save Scene As.
	void AskForName(Tests::HarnessEditor& editor)
	{
		for (const bool down : { true, false })
		{
			editor.Harness.SetKey(ImGuiMod_Ctrl, down);
			editor.Harness.SetKey(ImGuiMod_Shift, down);
			editor.Harness.SetKey(ImGuiKey_S, down);
			editor.Frames(1);
		}
	}

	// Recovery files of a project marked discarded for a scene (SceneRecovery).
	size_t CountDiscardedRecoveries(const std::filesystem::path& project, const std::string& sceneName)
	{
		size_t count = 0;
		std::error_code error;
		for (std::filesystem::directory_iterator it(project / ".strata" / SceneRecovery::c_DirectoryName, error), end; !error && it != end; it.increment(error))
		{
			const std::optional<std::string> text = FileSystem::ReadText(it->path());
			const std::optional<nlohmann::json> header = text ? JsonUtils::Parse(std::string_view(*text).substr(0, text->find('\n'))) : std::nullopt;
			if (header && header->value("Discarded", false) && header->value("SceneName", "") == sceneName)
				count++;
		}
		return count;
	}

}

TEST_SUITE("Editor.DataSafety")
{
	TEST_CASE("Commands that replace a modified scene refuse without force, change nothing, and report a forced discard")
	{
		for (const std::string name : c_DiscardingCommands)
		{
			CAPTURE(name);
			SafetyHarness harness("DataSafety");
			const DiscardingCommand current = MakeDiscardingCommand(name, harness.Root);

			harness.Run("entity.create", { { "name", "Unsaved" } });
			REQUIRE(harness.Context.IsSceneModified());
			const EditorState before = CaptureState(harness.Context);

			const EditorCommandResult refused = harness.Execute(name, current.Parameters);
			CHECK_FALSE(refused.Success);
			CHECK(refused.ErrorKind == EditorCommandError::Failed);
			CHECK(refused.Error.find("'Main'") != std::string::npos);
			CHECK(refused.Error.find("scene.save") != std::string::npos);
			CHECK(refused.Error.find("force: true") != std::string::npos);
			CHECK(CaptureState(harness.Context) == before);
			if (!current.Created.empty())
				CHECK_FALSE(FileSystem::Exists(current.Created));

			const nlohmann::json forced = harness.Run(name, WithForce(current.Parameters));
			CHECK(forced["discardedChanges"] == true);
			CHECK_FALSE(harness.Context.GetEditScene()->FindEntityByName("Unsaved"));

			// Nothing is lost even then: the discarded changes are recovery data of the project they were made in.
			harness.Context.GetRecovery().Wait();
			CHECK(CountDiscardedRecoveries(harness.Root / "Game", "Main") == 1);
		}
	}

	TEST_CASE("Without unsaved changes the commands need no force and discard nothing")
	{
		for (const std::string name : c_DiscardingCommands)
		{
			CAPTURE(name);
			SafetyHarness harness("DataSafetyClean");
			CHECK(harness.Run(name, MakeDiscardingCommand(name, harness.Root).Parameters)["discardedChanges"] == false);
		}
	}

	TEST_CASE("The guard holds while a copy of the scene plays, and saving lifts it")
	{
		SafetyHarness harness("DataSafetyPlaying");
		harness.Run("entity.create", { { "name", "Unsaved" } });
		harness.Run("play.start");
		// The running copy is not what is at stake: the edited scene with its unsaved changes is.
		const EditorCommandResult refused = harness.Execute("scene.open", { { "scene", "Scenes/Main.stscene" } });
		CHECK_FALSE(refused.Success);
		CHECK(harness.Context.IsPlaying());
		CHECK(harness.Context.GetEditScene()->FindEntityByName("Unsaved"));

		harness.Run("play.stop");
		harness.Run("scene.save");
		CHECK(harness.Run("scene.open", { { "scene", "Scenes/Main.stscene" } })["discardedChanges"] == false);
		CHECK(harness.Context.GetEditScene()->FindEntityByName("Unsaved"));
	}

	TEST_CASE("A scene without a project can only be discarded with force")
	{
		EditorContext context { EditorContextSpecification { false } };
		EditorCommandRegistry commands;
		REQUIRE(commands.Execute(context, "entity.create", { { "name", "Unsaved" } }).Success);
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("DataSafetyNoProject") / "Game";
		const EditorCommandResult refused = commands.Execute(context, "project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		CHECK_FALSE(refused.Success);
		CHECK(refused.Error.find("without a project") != std::string::npos);
		CHECK_FALSE(FileSystem::Exists(directory));
		// project.close without a project replaces nothing.
		const EditorCommandResult close = commands.Execute(context, "project.close");
		REQUIRE(close.Success);
		CHECK(close.Value["closed"] == false);
		CHECK(context.GetEditScene()->FindEntityByName("Unsaved"));
	}

	TEST_CASE("The UI still asks about unsaved changes, and its answer discards them")
	{
		Tests::HarnessEditor editor({}, Tests::WithFeatureProject("DataSafetyUI"));
		editor.Frames(2);
		REQUIRE(editor.Context().HasProject());
		editor.Run("entity.create", { { "name", "Unsaved" } });
		REQUIRE(editor.Context().IsSceneModified());
		const std::string sceneName = editor.Context().GetEditScene()->GetName();

		// File > New Scene asks first; Cancel keeps everything.
		REQUIRE(editor.Click("Menu.File"));
		editor.Frames(1);
		REQUIRE(editor.Click("Menu.File.NewScene"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("UnsavedChanges.Cancel").has_value());
		CHECK(editor.Context().GetEditScene()->FindEntityByName("Unsaved"));
		REQUIRE(editor.Click("UnsavedChanges.Cancel"));
		editor.Frames(1);
		CHECK(editor.Context().GetEditScene()->GetName() == sceneName);
		CHECK(editor.Context().IsSceneModified());

		// Don't Save discards them: the command runs with force.
		REQUIRE(editor.Click("Menu.File"));
		editor.Frames(1);
		REQUIRE(editor.Click("Menu.File.NewScene"));
		editor.Frames(2);
		REQUIRE(editor.Click("UnsavedChanges.DontSave"));
		editor.Frames(1);
		CHECK(editor.Context().GetEditScene()->GetName() == "Untitled");
		CHECK_FALSE(editor.Context().GetEditScene()->FindEntityByName("Unsaved"));
		CHECK_FALSE(editor.Context().IsSceneModified());
		// It starts lit, on a ground and with a camera, as a new project does; New Empty Scene with nothing.
		for (const char* name : { "Main Camera", "Sun", "Sky", "Ground" })
			CHECK_MESSAGE(editor.Context().GetEditScene()->FindEntityByName(name), name);
		REQUIRE(editor.Click("Menu.File"));
		editor.Frames(1);
		REQUIRE(editor.Click("Menu.File.NewEmptyScene"));
		editor.Frames(2);
		CHECK(editor.Context().GetEditScene()->GetEntityCount() == 0);
	}

	TEST_CASE("Saving a scene that has no file asks for its name in the editor, in the project's Scenes")
	{
		Tests::HarnessEditor editor({}, Tests::WithFeatureProject("DataSafetySaveAs"));
		editor.Frames(2);
		editor.RunToCompletion("scene.new", { { "force", true } });
		editor.Run("entity.create", { { "name", "First" } });
		const auto openFileMenu = [&editor](std::string_view item)
		{
			REQUIRE(editor.Click("Menu.File"));
			editor.Frames(1);
			REQUIRE(editor.Click(item));
			editor.Frames(2);
		};
		const std::filesystem::path scenes = editor.Context().GetProject()->GetAssetDirectory() / "Scenes";

		openFileMenu("Menu.File.SaveScene");
		REQUIRE(UI::ItemProbe::Find("SaveScene.Name").has_value());
		CHECK(UI::ItemProbe::Find("SaveScene.Name")->Text == "Untitled");
		CHECK(UI::ItemProbe::Find("SaveScene.Folder")->Text == "Assets/Scenes");
		// Cancel saves nothing.
		REQUIRE(editor.Click("SaveScene.Cancel"));
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Name").has_value());
		CHECK_FALSE(editor.Context().GetSceneHandle().IsValid());

		// Names no file can have are refused with the reason.
		openFileMenu("Menu.File.SaveScene");
		REQUIRE(editor.ReplaceText("SaveScene.Name", "My/Level"));
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Save")->Enabled);
		CHECK(UI::ItemProbe::Find("SaveScene.Caption")->Text.find("The scene's name cannot hold") == 0);
		REQUIRE(editor.ReplaceText("SaveScene.Name", "My Level"));
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("SaveScene.Caption")->Text == "Saves the scene as Assets/Scenes/My Level.stscene.");
		REQUIRE(editor.Click("SaveScene.Save"));
		REQUIRE(editor.FramesUntil([&editor]() { return !editor.Context().HasSavesInFlight() && !editor.Context().IsSceneModified(); }));
		CHECK(FileSystem::IsRegularFile(scenes / "My Level.stscene"));
		CHECK(editor.Context().GetEditScene()->GetName() == "My Level");

		// The unsaved changes question's Save asks the same way, says that the name is taken, and goes on once it is saved.
		editor.RunToCompletion("scene.new", { { "force", true } });
		editor.Run("entity.create", { { "name", "Second" } });
		openFileMenu("Menu.File.NewEmptyScene");
		REQUIRE(editor.Click("UnsavedChanges.Save"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("SaveScene.Name").has_value(); }));
		editor.Frames(2);
		REQUIRE(editor.ReplaceText("SaveScene.Name", "My Level"));
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Save")->Enabled);
		CHECK(UI::ItemProbe::Find("SaveScene.Caption")->Text.find("There is a 'My Level' in Assets/Scenes already") == 0);
		REQUIRE(editor.ReplaceText("SaveScene.Name", "Another"));
		editor.Frames(2);
		REQUIRE(editor.Click("SaveScene.Save"));
		REQUIRE(editor.FramesUntil([&editor]() { return editor.Context().GetEditScene()->GetEntityCount() == 0; }));
		CHECK(FileSystem::IsRegularFile(scenes / "Another.stscene"));
	}

	TEST_CASE("Cancel in Save Scene As drops what the unsaved changes question was asked for, and keeps the changes")
	{
		Tests::HarnessEditor editor({}, Tests::WithFeatureProject("DataSafetySaveCancel"));
		editor.Frames(2);
		editor.RunToCompletion("scene.new", { { "force", true } });
		editor.Run("entity.create", { { "name", "Kept" } });
		REQUIRE(editor.Click("Menu.File"));
		editor.Frames(1);
		REQUIRE(editor.Click("Menu.File.NewEmptyScene"));
		editor.Frames(2);
		REQUIRE(editor.Click("UnsavedChanges.Save"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("SaveScene.Cancel").has_value(); }));
		editor.Frames(2);
		REQUIRE(editor.Click("SaveScene.Cancel"));
		editor.Frames(5);
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Name").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("UnsavedChanges.Save").has_value());
		CHECK(editor.Context().GetEditScene()->FindEntityByName("Kept"));
		CHECK(editor.Context().IsSceneModified());
		CHECK_FALSE(editor.Context().GetSceneHandle().IsValid());
		// Saved later, the scene is saved and nothing else: New Empty Scene was dropped for good.
		editor.Run("scene.saveAs", { { "path", "Scenes/Later.stscene" } });
		editor.Frames(5);
		CHECK(editor.Context().GetEditScene()->FindEntityByName("Kept"));
	}

	TEST_CASE("Save Scene As closes, saving nothing, when an agent opens another scene or starts the game under it")
	{
		Tests::HarnessEditor editor({}, Tests::WithFeatureProject("DataSafetySaveOther"));
		editor.Frames(2);
		const auto open = [&editor]()
		{
			AskForName(editor);
			editor.Frames(3);
			REQUIRE(UI::ItemProbe::Find("SaveScene.Name").has_value());
		};
		editor.RunToCompletion("scene.new", { { "force", true } });
		open();
		REQUIRE(editor.ReplaceText("SaveScene.Name", "Typed for the other scene"));
		editor.RunToCompletion("scene.new", { { "force", true }, { "name", "Another" } });
		editor.Frames(3);
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Name").has_value());
		CHECK_FALSE(editor.Context().GetSceneHandle().IsValid());

		open();
		editor.Run("play.start", { { "build", false } });
		editor.Frames(3);
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Name").has_value());
		// Asked for while the game plays, it says what to do instead of nothing.
		editor.Context().GetNotifications().Clear();
		AskForName(editor);
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Name").has_value());
		REQUIRE(editor.Context().GetNotifications().GetActive().size() == 1);
		CHECK(editor.Context().GetNotifications().GetActive().front().Title == "Stop the game to save the scene");
		editor.Run("play.stop");
	}

	TEST_CASE("Save Scene As offers a free name beside the scene it copies, and the project's folders")
	{
		Tests::HarnessEditor editor({}, Tests::WithFeatureProject("DataSafetySaveCopy"));
		editor.Frames(2);
		editor.RunToCompletion("scene.new", { { "force", true } });
		editor.Run("scene.saveAs", { { "path", "Levels/Deep/Cave.stscene" } });
		const auto open = [&editor]()
		{
			AskForName(editor);
			editor.Frames(3);
		};
		const auto textOf = [](std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			return item ? item->Text : std::string("<not drawn>");
		};
		open();
		CHECK(textOf("SaveScene.Name") == "Cave 2");
		CHECK(textOf("SaveScene.Folder") == "Assets/Levels/Deep");
		REQUIRE(editor.Click("SaveScene.Save"));
		REQUIRE(editor.FramesUntil([&editor]() { return !editor.Context().HasSavesInFlight() && editor.Context().GetEditScene()->GetName() == "Cave 2"; }));
		const std::filesystem::path assets = editor.Context().GetProject()->GetAssetDirectory();
		CHECK(FileSystem::IsRegularFile(assets / "Levels" / "Deep" / "Cave.stscene"));
		CHECK(FileSystem::IsRegularFile(assets / "Levels" / "Deep" / "Cave 2.stscene"));

		// The list puts the folders with scenes first; Escape closes it, and only then the dialog.
		open();
		CHECK(textOf("SaveScene.Name") == "Cave 3");
		const auto escape = [&editor]()
		{
			editor.Harness.SetKey(ImGuiKey_Escape, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_Escape, false);
			editor.Frames(2);
		};
		REQUIRE(editor.Click("SaveScene.Folder"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("SaveScene.Folder.Scenes"));
		REQUIRE(UI::ItemProbe::Find("SaveScene.Folder.Levels/Deep"));
		REQUIRE(UI::ItemProbe::Find("SaveScene.Folder.Animations"));
		CHECK(UI::ItemProbe::Find("SaveScene.Folder.Levels/Deep")->Min.y < UI::ItemProbe::Find("SaveScene.Folder.Animations")->Min.y);
		escape();
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Folder.Scenes"));
		REQUIRE(UI::ItemProbe::Find("SaveScene.Name"));
		REQUIRE(editor.Click("SaveScene.Folder"));
		editor.Frames(2);
		REQUIRE(editor.Click("SaveScene.Folder.Scenes"));
		editor.Frames(2);
		CHECK(textOf("SaveScene.Caption") == "Saves the scene as Assets/Scenes/Cave 3.stscene.");
		escape();
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Name"));
		CHECK_FALSE(FileSystem::Exists(assets / "Scenes" / "Cave 3.stscene"));
	}

	TEST_CASE("Save Scene As is typed into at once, and Enter saves or gives the name back to be typed anew")
	{
		Tests::HarnessEditor editor({}, Tests::WithFeatureProject("DataSafetySaveKeys"));
		editor.Frames(2);
		editor.RunToCompletion("scene.new", { { "force", true } });
		editor.Run("scene.saveAs", { { "path", "Scenes/Taken.stscene" } });
		editor.RunToCompletion("scene.new", { { "force", true } });
		const auto enter = [&editor]()
		{
			editor.Harness.SetKey(ImGuiKey_Enter, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_Enter, false);
			editor.Frames(3);
		};
		// No click: the field has the keyboard and its text is selected.
		AskForName(editor);
		editor.Frames(3);
		for (const auto& [name, reason] : { std::pair("Taken", "There is a 'Taken' in Assets/Scenes already"), std::pair("nul", "Windows keeps the name 'nul' for a device"),
			std::pair("COM1.old", "Windows keeps the name 'COM1.old' for a device"), std::pair("a:b", "The scene's name cannot hold") })
		{
			CAPTURE(std::string(name));
			editor.Harness.TypeText(name);
			editor.Frames(1);
			enter();
			REQUIRE(UI::ItemProbe::Find("SaveScene.Name"));
			CHECK(UI::ItemProbe::Find("SaveScene.Name")->Text == name);
			CHECK_MESSAGE(UI::ItemProbe::Find("SaveScene.Caption")->Text.find(reason) == 0, UI::ItemProbe::Find("SaveScene.Caption")->Text);
			CHECK_FALSE(editor.Context().GetSceneHandle().IsValid());
		}
		editor.Harness.TypeText("Free");
		editor.Frames(1);
		enter();
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Name"));
		REQUIRE(editor.FramesUntil([&editor]() { return !editor.Context().HasSavesInFlight() && editor.Context().GetEditScene()->GetName() == "Free"; }));
		CHECK(FileSystem::IsRegularFile(editor.Context().GetProject()->GetAssetDirectory() / "Scenes" / "Free.stscene"));
		// Agents are told the same.
		const EditorCommandResult device = Tests::CompleteCommand(editor.Context(), editor.Layer->GetCommands().Execute(editor.Context(), "scene.saveAs", { { "path", "Scenes/aux.stscene" } }));
		CHECK_FALSE(device.Success);
		CHECK_MESSAGE(device.Error.find("keeps the name 'aux.stscene' for a device") != std::string::npos, device.Error);
	}

	TEST_CASE("Save Scene As saves into a new folder of the chosen one, made only by the save")
	{
		Tests::HarnessEditor editor({}, Tests::WithFeatureProject("DataSafetySaveNewFolder"));
		editor.Frames(2);
		editor.RunToCompletion("scene.new", { { "force", true } });
		const std::filesystem::path assets = editor.Context().GetProject()->GetAssetDirectory();
		const auto captionOf = []()
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find("SaveScene.Caption");
			return item ? item->Text : std::string("<not drawn>");
		};
		const auto press = [&editor](ImGuiKey key)
		{
			editor.Harness.SetKey(key, true);
			editor.Frames(1);
			editor.Harness.SetKey(key, false);
			editor.Frames(3);
		};
		const auto openWithNewFolder = [&editor]()
		{
			AskForName(editor);
			editor.Frames(3);
			editor.Harness.TypeText("Cave");
			editor.Frames(1);
			CHECK_FALSE(UI::ItemProbe::Find("SaveScene.NewFolderName"));
			REQUIRE(editor.Click("SaveScene.NewFolder"));
			editor.Frames(3);
			REQUIRE(UI::ItemProbe::Find("SaveScene.NewFolderName"));
		};
		// The field has the keyboard at once; without a name, or with one that cannot be, Enter gives it back.
		openWithNewFolder();
		CHECK(captionOf() == "Type a name for the folder.");
		CHECK(UI::ItemProbe::Find("SaveScene.Caption")->Enabled); // What to do, no mistake yet
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Save")->Enabled);
		press(ImGuiKey_Enter);
		CHECK(captionOf() == "Type a name for the folder.");
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Caption")->Enabled);
		for (const auto& [name, reason] : { std::pair("a:b", "The folder's name cannot hold"), std::pair("nul", "Windows keeps the name 'nul' for a device: type another name for the folder.") })
		{
			CAPTURE(std::string(name));
			editor.Harness.TypeText(name);
			editor.Frames(1);
			press(ImGuiKey_Enter);
			CHECK_MESSAGE(captionOf().find(reason) == 0, captionOf());
			REQUIRE(UI::ItemProbe::Find("SaveScene.NewFolderName"));
		}
		editor.Harness.TypeText("Levels");
		editor.Frames(2);
		CHECK(captionOf() == "Saves the scene as Assets/Scenes/Levels/Cave.stscene.");
		// Cancel makes nothing, and the next time asks for no folder.
		REQUIRE(editor.Click("SaveScene.Cancel"));
		editor.Frames(2);
		CHECK_FALSE(FileSystem::Exists(assets / "Scenes" / "Levels"));

		openWithNewFolder();
		// The button again takes the folder back.
		REQUIRE(editor.Click("SaveScene.NewFolder"));
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.NewFolderName"));
		CHECK(captionOf() == "Saves the scene as Assets/Scenes/Cave.stscene.");
		REQUIRE(editor.Click("SaveScene.NewFolder"));
		editor.Frames(3);
		editor.Harness.TypeText("Levels");
		editor.Frames(1);
		press(ImGuiKey_Enter);
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Name"));
		REQUIRE(editor.FramesUntil([&editor]() { return !editor.Context().HasSavesInFlight() && editor.Context().GetEditScene()->GetName() == "Cave"; }));
		CHECK(FileSystem::IsRegularFile(assets / "Scenes" / "Levels" / "Cave.stscene"));

		// A folder that is there already: its scenes' names are taken, others are saved beside them.
		editor.RunToCompletion("scene.new", { { "force", true } });
		openWithNewFolder();
		editor.Harness.TypeText("Levels");
		editor.Frames(2);
		CHECK(captionOf() == "There is a 'Cave' in Assets/Scenes/Levels already: type another name.");
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Save")->Enabled);
		REQUIRE(editor.ReplaceText("SaveScene.Name", "Cellar"));
		editor.Frames(2);
		CHECK(captionOf() == "Saves the scene as Assets/Scenes/Levels/Cellar.stscene, in the folder that is there already.");
		// Spelled otherwise it is the same folder where the file system says so: one asset, known by the folder's name.
		REQUIRE(editor.ReplaceText("SaveScene.NewFolderName", "levels"));
		editor.Frames(2);
		const bool sameFolder = FileSystem::IsDirectory(assets / "Scenes" / "levels");
		CHECK(captionOf() == (sameFolder ? "Saves the scene as Assets/Scenes/Levels/Cellar.stscene, in the folder that is there already." : "Saves the scene as Assets/Scenes/levels/Cellar.stscene."));
		REQUIRE(editor.Click("SaveScene.Save"));
		REQUIRE(editor.FramesUntil([&editor]() { return !editor.Context().HasSavesInFlight() && editor.Context().GetEditScene()->GetName() == "Cellar"; }));
		const AssetHandle cellar = editor.Context().GetSceneHandle();
		// Opened again, the project's folders are read from the disk.
		const std::string projectFile = FileSystem::ToUTF8(editor.Context().GetProject()->GetProjectFile());
		editor.RunToCompletion("project.close", { { "force", true } });
		editor.RunToCompletion("project.open", { { "path", projectFile } });
		size_t cellars = 0;
		for (const AssetMetadata& asset : editor.Context().GetAssetManager()->GetAllMetadata(AssetType::Scene))
			cellars += asset.Path.find("Cellar") != std::string::npos ? 1 : 0;
		CHECK(cellars == 1);
		REQUIRE(editor.Context().GetAssetManager()->GetMetadata(cellar));
		CHECK(editor.Context().GetAssetManager()->GetMetadata(cellar)->Path == (sameFolder ? "Scenes/Levels/Cellar.stscene" : "Scenes/levels/Cellar.stscene"));

		// A file has the name.
		REQUIRE(FileSystem::WriteText(assets / "Scenes" / "Notes", "A file\n"));
		editor.RunToCompletion("scene.new", { { "force", true } });
		openWithNewFolder();
		editor.Harness.TypeText("Notes");
		editor.Frames(1);
		press(ImGuiKey_Enter);
		CHECK(captionOf() == "There is a file 'Notes' in Assets/Scenes: type another name for the folder.");
		CHECK_FALSE(UI::ItemProbe::Find("SaveScene.Save")->Enabled);
		CHECK_FALSE(editor.Context().GetSceneHandle().IsValid());

		// A new folder directly in Assets.
		REQUIRE(editor.Click("SaveScene.Folder"));
		editor.Frames(2);
		REQUIRE(editor.Click("SaveScene.Folder."));
		editor.Frames(2);
		REQUIRE(editor.ReplaceText("SaveScene.NewFolderName", "Caves"));
		editor.Frames(2);
		CHECK(captionOf() == "Saves the scene as Assets/Caves/Cave.stscene.");
		REQUIRE(editor.Click("SaveScene.Save"));
		REQUIRE(editor.FramesUntil([&editor]() { return !editor.Context().HasSavesInFlight() && editor.Context().GetSceneHandle().IsValid(); }));
		CHECK(FileSystem::IsRegularFile(assets / "Caves" / "Cave.stscene"));
	}

	TEST_CASE("Closing the project after a failed project file write asks about it, and Retry writes it first")
	{
		Tests::HarnessEditor editor;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("DataSafetyUnwrittenSettings") / "Game";
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" }, { "template", "basic3d" } });
		REQUIRE(editor.FramesUntil([&editor]() { return editor.Context().GetProjectFileState() != SettingsFileState::Writing; }));
		const std::filesystem::path projectFile = editor.Context().GetProject()->GetProjectFile();
		// A directory in the project file's place makes its writes fail.
		REQUIRE(FileSystem::Remove(projectFile));
		REQUIRE(FileSystem::CreateDirectories(projectFile));
		editor.Run("project.setExportSettings", { { "alwaysInclude", { "Scenes" } } });
		REQUIRE(editor.FramesUntil([&editor]() { return editor.Context().HasUnwrittenProjectSettings(); }));
		REQUIRE_FALSE(editor.Context().IsSceneModified());

		// File > Close Project asks; Cancel keeps the project open.
		REQUIRE(editor.Click("Menu.File"));
		editor.Frames(1);
		REQUIRE(editor.Click("Menu.File.CloseProject"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("UnwrittenSettings.Dialog").has_value());
		REQUIRE(editor.Click("UnwrittenSettings.Cancel"));
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("UnwrittenSettings.Dialog").has_value());
		CHECK(editor.Context().HasProject());

		// Retry writes the file once its cause is gone, and the project closes after it.
		REQUIRE(editor.Click("Menu.File"));
		editor.Frames(1);
		REQUIRE(editor.Click("Menu.File.CloseProject"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("UnwrittenSettings.Dialog").has_value());
		REQUIRE(FileSystem::Remove(projectFile));
		REQUIRE(editor.Click("UnwrittenSettings.Retry"));
		REQUIRE(editor.FramesUntil([&editor]() { return !editor.Context().HasProject(); }));
		std::string error;
		const Ref<Project> written = Project::Load(projectFile, &error);
		REQUIRE(written);
		CHECK(written->GetConfig().Export.AlwaysInclude == std::vector<std::string> { "Scenes" });
	}

	TEST_CASE("Quitting after a failed preferences write asks about it, and Retry writes it first")
	{
		// A directory in the preferences file's place makes its writes fail.
		const std::filesystem::path file = Tests::CreateTemporaryDirectory("DataSafetyUnwrittenPreferences") / "Preferences.json";
		REQUIRE(FileSystem::CreateDirectories(file));
		EditorOptions options;
		options.PreferencesFile = file;
		Tests::HarnessEditor editor({}, options);
		editor.Run("preferences.set", { { "section", "Editor.ExternalEditor" }, { "value", { { "Command", "code {file}" } } } });
		REQUIRE(editor.FramesUntil([&editor]() { return editor.Context().HasUnwrittenPreferences(); }));

		// File > Exit asks; Cancel keeps the editor running.
		REQUIRE(editor.Click("Menu.File"));
		editor.Frames(1);
		REQUIRE(editor.Click("Menu.File.Exit"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("UnwrittenPreferences.Dialog").has_value());
		REQUIRE(editor.Click("UnwrittenPreferences.Cancel"));
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("UnwrittenPreferences.Dialog").has_value());
		CHECK(editor.Host->Running);

		// Retry writes the file once its cause is gone, and the editor closes after it.
		REQUIRE(editor.Click("Menu.File"));
		editor.Frames(1);
		REQUIRE(editor.Click("Menu.File.Exit"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("UnwrittenPreferences.Dialog").has_value());
		REQUIRE(FileSystem::Remove(file));
		REQUIRE(editor.Click("UnwrittenPreferences.Retry"));
		REQUIRE(editor.FramesUntil([&editor]() { return !editor.Host->Running; }));
		const std::optional<nlohmann::json> written = JsonUtils::Parse(FileSystem::ReadText(file).value_or(""));
		REQUIRE(written);
		CHECK((*written)["Settings"]["Editor.ExternalEditor"]["Value"]["Command"] == "code {file}");
	}

	TEST_CASE("Quitting waits for a preferences write in flight, naming it")
	{
		const std::filesystem::path file = Tests::CreateTemporaryDirectory("DataSafetyPreferencesInFlight") / "Preferences.json";
		EditorOptions options;
		options.PreferencesFile = file;
		WriterJobSystem jobs; // Before the editor, which it outlives
		Tests::HarnessEditor editor({}, options);
		editor.Frames(1);
		// The write is held on its job until the test lets it go.
		auto release = std::make_shared<std::atomic<bool>>(false);
		editor.Context().GetPreferences().GetWriter().SetTestHook([release]()
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			while (!release->load() && std::chrono::steady_clock::now() < deadline)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
		});
		editor.Run("preferences.set", { { "section", "Editor.ExternalEditor" }, { "value", { { "Command", "code {file}" } } } });
		REQUIRE(editor.Context().GetPreferences().IsWriting());

		// File > Exit waits in the Saving dialog, which says what it waits for.
		REQUIRE(editor.Click("Menu.File"));
		editor.Frames(1);
		REQUIRE(editor.Click("Menu.File.Exit"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Saving.Preferences").has_value(); }));
		CHECK(UI::ItemProbe::Find("Saving.Preferences")->Text == "Writing 'Preferences.json'...");
		CHECK(editor.Host->Running);
		release->store(true);
		REQUIRE(editor.FramesUntil([&editor]() { return !editor.Host->Running; }));
		CHECK(FileSystem::Exists(file));
	}

	TEST_CASE("Scene changes made while the unwritten settings question waits are asked about before the project closes")
	{
		Tests::HarnessEditor editor;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("DataSafetyUnwrittenMeanwhile") / "Game";
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" }, { "template", "basic3d" } });
		REQUIRE(editor.FramesUntil([&editor]() { return editor.Context().GetProjectFileState() != SettingsFileState::Writing; }));
		const std::filesystem::path projectFile = editor.Context().GetProject()->GetProjectFile();
		REQUIRE(FileSystem::Remove(projectFile));
		REQUIRE(FileSystem::CreateDirectories(projectFile));
		editor.Run("project.setExportSettings", { { "alwaysInclude", { "Scenes" } } });
		REQUIRE(editor.FramesUntil([&editor]() { return editor.Context().HasUnwrittenProjectSettings(); }));
		REQUIRE_FALSE(editor.Context().IsSceneModified());

		REQUIRE(editor.Click("Menu.File"));
		editor.Frames(1);
		REQUIRE(editor.Click("Menu.File.CloseProject"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("UnwrittenSettings.Dialog").has_value());
		// An agent edits the scene while the person reads the question.
		editor.Run("entity.create", { { "name", "Meanwhile" } });
		REQUIRE(editor.Context().IsSceneModified());

		// Don't Save answers for the settings: the scene's new changes are asked about, and Cancel keeps them and the project.
		REQUIRE(editor.Click("UnwrittenSettings.Discard"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("UnsavedChanges.Cancel").has_value());
		CHECK(editor.Context().HasProject());
		REQUIRE(editor.Click("UnsavedChanges.Cancel"));
		editor.Frames(2);
		CHECK(editor.Context().HasProject());
		CHECK(editor.Context().GetEditScene()->FindEntityByName("Meanwhile"));
		CHECK(editor.Context().HasUnwrittenProjectSettings());
	}

	TEST_CASE("File > Open Scene asks about unsaved changes, then opens a scene file of the asset directory")
	{
		Tests::HarnessEditor editor;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("DataSafetyOpenScene") / "Game";
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" }, { "template", "basic3d" } });
		editor.Frames(2);
		const std::filesystem::path assets = editor.Context().GetProject()->GetAssetDirectory();
		const AssetHandle main = editor.Context().GetSceneHandle();
		REQUIRE(main.IsValid());
		editor.Run("scene.saveAs", { { "path", "Scenes/Other.stscene" } });
		REQUIRE(editor.Context().GetSceneHandle() != main);
		editor.Run("entity.create", { { "name", "Unsaved" } });

		// The menu offers it with a project; Ctrl+O is its shortcut.
		REQUIRE(editor.Click("Menu.File"));
		editor.Frames(1);
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find("Menu.File.OpenScene");
		REQUIRE(item.has_value());
		CHECK(item->Enabled);
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(1);

		// A file outside the asset directory is refused without a question.
		CHECK_FALSE(editor.Layer->OpenSceneFile(directory.parent_path() / "Elsewhere.stscene"));
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("UnsavedChanges.DontSave").has_value());

		// The chosen file opens once the person answered the question about the unsaved changes.
		REQUIRE(editor.Layer->OpenSceneFile(assets / "Scenes" / "Main.stscene"));
		editor.Frames(2);
		REQUIRE(editor.Click("UnsavedChanges.DontSave"));
		REQUIRE(editor.FramesUntil([&editor, main]() { return editor.Context().GetSceneHandle() == main && !editor.Context().IsSceneLoading(); }));
		CHECK_FALSE(editor.Context().GetEditScene()->FindEntityByName("Unsaved"));
		CHECK_FALSE(editor.Context().IsSceneModified());

		// Not while playing.
		editor.Run("play.start", { { "build", false } });
		REQUIRE(editor.Context().IsPlaying());
		CHECK_FALSE(editor.Layer->OpenSceneFile(assets / "Scenes" / "Other.stscene"));
		editor.Run("play.stop");
	}

	TEST_CASE("Don't Save asks again when an agent changed the scene while the question was open")
	{
		Tests::HarnessEditor editor({}, Tests::WithFeatureProject("DataSafetyAgentEdit"));
		editor.Frames(2);
		REQUIRE(editor.Context().HasProject());
		editor.Run("entity.create", { { "name", "Unsaved" } });
		const std::string sceneName = editor.Context().GetEditScene()->GetName();

		// The person picks File > New Scene; while the question waits, an agent adds an entity.
		REQUIRE(editor.Click("Menu.File"));
		editor.Frames(1);
		REQUIRE(editor.Click("Menu.File.NewScene"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("UnsavedChanges.DontSave").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("UnsavedChanges.Changed").has_value());
		editor.Run("entity.create", { { "name", "FromAgent" } });

		// Don't Save answered for the person's changes only: the question stays and says why.
		REQUIRE(editor.Click("UnsavedChanges.DontSave"));
		editor.Frames(2);
		CHECK(editor.Context().GetEditScene()->GetName() == sceneName);
		CHECK(editor.Context().GetEditScene()->FindEntityByName("FromAgent"));
		CHECK(editor.Context().GetEditScene()->FindEntityByName("Unsaved"));
		REQUIRE(UI::ItemProbe::Find("UnsavedChanges.DontSave").has_value());
		CHECK(UI::ItemProbe::Find("UnsavedChanges.Changed").has_value());

		// Asked again, with nothing changed since, Don't Save discards both.
		REQUIRE(editor.Click("UnsavedChanges.DontSave"));
		editor.Frames(2);
		CHECK(editor.Context().GetEditScene()->GetName() == "Untitled");
		CHECK_FALSE(editor.Context().GetEditScene()->FindEntityByName("FromAgent"));
		CHECK_FALSE(UI::ItemProbe::Find("UnsavedChanges.DontSave").has_value());
	}
}
