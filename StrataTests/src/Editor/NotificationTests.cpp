#include <doctest/doctest.h>

#include "Editor/CommandJournal.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorNotifications.h"
#include "Editor/HarnessEditor.h"
#include "Panels/ActivityPanel.h"
#include "Panels/ConsolePanel.h"
#include "TestHelpers.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/EditorActions.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Timestep.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Notifications (EditorNotifications) and their toasts (UI/Notifications).

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	EditorNotification Make(NotificationLevel level, std::string title, std::string message = {})
	{
		EditorNotification notification;
		notification.Level = level;
		notification.Title = std::move(title);
		notification.Message = std::move(message);
		return notification;
	}

}

TEST_SUITE("Editor.Notifications")
{
	TEST_CASE("Notifications merge repeats, keep the newest few and expire by their level")
	{
		EditorNotifications notifications;
		CHECK(notifications.IsEmpty());
		const uint64_t first = notifications.Post(Make(NotificationLevel::Error, "entity.rename failed", "No entity"));
		const uint64_t version = notifications.GetVersion();
		// The same again: one notification, counted, pointing at the newer journal entry.
		EditorNotification again = Make(NotificationLevel::Error, "entity.rename failed", "No entity");
		again.JournalEntry = 42;
		CHECK(notifications.Post(again) == first);
		REQUIRE(notifications.GetActive().size() == 1);
		CHECK(notifications.GetActive()[0].Count == 2);
		CHECK(notifications.GetActive()[0].JournalEntry == 42);
		CHECK(notifications.GetVersion() > version);
		// Another message is another notification.
		notifications.Post(Make(NotificationLevel::Error, "entity.rename failed", "Other"));
		CHECK(notifications.GetActive().size() == 2);

		// At most c_MaxActive: the oldest go.
		for (int index = 0; index < 6; index++)
			notifications.Post(Make(NotificationLevel::Info, fmt::format("Info {}", index)));
		REQUIRE(notifications.GetActive().size() == EditorNotifications::c_MaxActive);
		CHECK(notifications.GetActive().back().Title == "Info 5");
		CHECK(notifications.GetActive().front().Title == "Info 2");

		// Lifetimes: information goes first, errors last; a notification someone looks at stays.
		notifications.Clear();
		const uint64_t info = notifications.Post(Make(NotificationLevel::Success, "Scripts built"));
		const uint64_t error = notifications.Post(Make(NotificationLevel::Error, "Export failed"));
		const uint64_t kept = notifications.Post(Make(NotificationLevel::Info, "Looked at"));
		const auto now = std::chrono::steady_clock::now();
		notifications.KeepAlive(kept, EditorNotifications::c_ErrorLifetime * 2);
		notifications.Expire(now + EditorNotifications::c_InfoLifetime + std::chrono::milliseconds(100));
		REQUIRE(notifications.GetActive().size() == 2);
		CHECK(notifications.GetActive()[0].Id == error);
		CHECK(notifications.GetActive()[1].Id == kept);
		notifications.Expire(now + EditorNotifications::c_ErrorLifetime + std::chrono::milliseconds(100));
		REQUIRE(notifications.GetActive().size() == 1);
		CHECK(notifications.GetActive()[0].Id == kept);
		notifications.Dismiss(kept);
		CHECK(notifications.IsEmpty());
		notifications.Dismiss(info); // Gone already: nothing happens
		CHECK(notifications.IsEmpty());
	}

	TEST_CASE("A notification that waits for the person keeps its time while the editor is not in front")
	{
		EditorNotifications notifications;
		EditorNotification taken = Make(NotificationLevel::Success, "StrafeLeft is in the project");
		taken.WaitsForPerson = true;
		const uint64_t waiting = notifications.Post(taken);
		notifications.Post(Make(NotificationLevel::Info, "Saved"));
		const auto start = std::chrono::steady_clock::now();
		const auto step = EditorNotifications::c_InfoLifetime / 2;
		// The person poses in Blender for a long while.
		for (int index = 1; index <= 10; index++)
			notifications.Expire(start + step * index, false);
		REQUIRE(notifications.GetActive().size() == 1);
		CHECK(notifications.GetActive()[0].Id == waiting);
		// Back in the editor it stays as long as any other.
		notifications.Expire(start + step * 11, true);
		CHECK(notifications.GetActive().size() == 1);
		notifications.Expire(start + step * 13, true);
		CHECK(notifications.IsEmpty());
	}

	TEST_CASE("Replace shows a notification in the place of another, and posts it when that one is gone")
	{
		EditorNotifications notifications;
		const uint64_t first = notifications.Post(Make(NotificationLevel::Info, "First"));
		const uint64_t building = notifications.Post(Make(NotificationLevel::Info, "Building scripts"));
		const uint64_t last = notifications.Post(Make(NotificationLevel::Warning, "Last"));
		const auto before = notifications.GetActive()[1].Expires;
		const uint64_t version = notifications.GetVersion();

		CHECK(notifications.Replace(building, Make(NotificationLevel::Success, "Scripts built")) == building);
		REQUIRE(notifications.GetActive().size() == 3);
		const EditorNotification& replaced = notifications.GetActive()[1];
		CHECK(replaced.Id == building);
		CHECK(replaced.Title == "Scripts built");
		CHECK(replaced.Level == NotificationLevel::Success);
		CHECK(replaced.Expires >= before);
		CHECK(notifications.GetVersion() != version);
		CHECK(notifications.GetActive()[0].Id == first);
		CHECK(notifications.GetActive()[2].Id == last);

		// Gone (dismissed, expired): posted as a new one.
		notifications.Dismiss(building);
		const uint64_t posted = notifications.Replace(building, Make(NotificationLevel::Error, "Script build failed"));
		CHECK(posted != building);
		REQUIRE(notifications.GetActive().size() == 3);
		CHECK(notifications.GetActive().back().Id == posted);
		CHECK(notifications.Replace(0, Make(NotificationLevel::Info, "Again")) != 0);
	}

	TEST_CASE("Notifications of a group merge into one that shows the latest and counts them all")
	{
		EditorNotifications notifications;
		EditorNotification first = Make(NotificationLevel::Error, "Import failed", "A.png: broken");
		first.Group = "AssetImport";
		first.Asset = UUID(1);
		const uint64_t id = notifications.Post(first);
		// A post may stand for several occurrences.
		EditorNotification batch = Make(NotificationLevel::Error, "Import failed", "B.png: broken too");
		batch.Group = "AssetImport";
		batch.Asset = UUID(2);
		batch.Count = 3;
		CHECK(notifications.Post(batch) == id);
		REQUIRE(notifications.GetActive().size() == 1);
		const EditorNotification& merged = notifications.GetActive()[0];
		CHECK(merged.Count == 4);
		CHECK(merged.Message == "B.png: broken too");
		CHECK(merged.Asset == UUID(2));
		// Outside the group, the same text is another notification.
		notifications.Post(Make(NotificationLevel::Error, "Import failed", "B.png: broken too"));
		CHECK(notifications.GetActive().size() == 2);
	}

	TEST_CASE("Imports that fail without a caller waiting post one toast that counts them; requested ones post none")
	{
		const std::filesystem::path root = CreateTemporaryDirectory("NotificationImports");
		EditorContextSpecification specification;
		specification.WatchAssetFiles = false;
		specification.HotReloadScripts = false;
		EditorContext context(specification);
		EditorCommandRegistry commands;
		REQUIRE(commands.Execute(context, "project.create", { { "directory", FileSystem::ToUTF8(root / "Game") }, { "name", "Game" } }).Success);
		REQUIRE(FileSystem::WriteBytes(root / "Game" / "Assets" / "First.png", std::vector<uint8_t> { 1, 2, 3, 4 }));
		REQUIRE(FileSystem::WriteBytes(root / "Game" / "Assets" / "Second.png", std::vector<uint8_t> { 5, 6, 7, 8 }));
		REQUIRE(commands.Execute(context, "project.close").Success);
		// The scan of the project as it opens imports the broken files.
		REQUIRE(commands.Execute(context, "project.open", { { "path", FileSystem::ToUTF8(root / "Game") } }).Success);
		context.Update(Timestep(1.0f / 60.0f));
		EditorNotifications& notifications = context.GetNotifications();
		REQUIRE(notifications.GetActive().size() == 1);
		const EditorNotification& toast = notifications.GetActive()[0];
		CHECK(toast.Level == NotificationLevel::Error);
		CHECK(toast.Title == "Import failed");
		CHECK(toast.Count == 2);
		CHECK(toast.ShowConsole);
		REQUIRE(toast.Asset.IsValid());
		const std::optional<AssetMetadata> metadata = context.GetAssetManager()->GetMetadata(toast.Asset);
		REQUIRE(metadata.has_value());
		CHECK(toast.Message.rfind(metadata->Path + ": ", 0) == 0);
		// Named once, although the importer's error names the file too.
		CHECK(toast.Message.find(metadata->Path, 1) == std::string::npos);
		// editor.status counts them until the project closes.
		const EditorCommandResult status = commands.Execute(context, "editor.status");
		REQUIRE(status.Success);
		CHECK(status.Value["errors"]["importFailures"] == 2);
		CHECK(context.GetAssetManager()->GetImportInfo(toast.Asset).Error.rfind(metadata->Path + ": ", 0) == 0);

		// A re-import asked for by a command reports its failure to the command (and, from the UI, through its toast).
		notifications.Clear();
		const EditorCommandResult reimport = Tests::CompleteCommand(context, commands.Execute(context, "asset.reimport", { { "asset", "First.png" } }));
		CHECK_FALSE(reimport.Success);
		context.Update(Timestep(1.0f / 60.0f));
		CHECK(notifications.IsEmpty());
		// The command was told, so the failure is not counted as one nobody heard of.
		CHECK(commands.Execute(context, "editor.status").Value["errors"]["importFailures"] == 2);
		REQUIRE(commands.Execute(context, "project.close").Success);
		CHECK(commands.Execute(context, "editor.status").Value["errors"]["importFailures"] == 0);
	}

	TEST_CASE("Assets an agent or a command script moves to the trash are announced with who did it; the person's own deletes are not")
	{
		const std::filesystem::path root = CreateTemporaryDirectory("NotificationTrash");
		EditorContextSpecification specification;
		specification.WatchAssetFiles = false;
		specification.HotReloadScripts = false;
		EditorContext context(specification);
		EditorCommandRegistry commands;
		REQUIRE(commands.Execute(context, "project.create", { { "directory", FileSystem::ToUTF8(root / "Game") }, { "name", "Game" }, { "template", "basic3d" } }).Success);
		for (const char* name : { "Materials/Mine.stmat", "Materials/Theirs.stmat", "Old/Kept.stmat", "Old/Also.stmat" })
			REQUIRE(commands.Execute(context, "material.create", { { "path", name } }).Success);
		EditorNotifications& notifications = context.GetNotifications();
		notifications.Clear();

		// The person's own delete (the Content Browser's, through RunEditorCommand): they saw it go.
		CHECK_FALSE(RunEditorCommand(context, commands, "asset.delete", { { "asset", "Materials/Mine.stmat" } }).is_null());
		CHECK(notifications.IsEmpty());

		// An agent's: named, pointing at its journal entry (Show in Activity, where Undo to here is), saying that undo restores it.
		REQUIRE(commands.Execute(context, "asset.delete", { { "asset", "Materials/Theirs.stmat" } }, CommandOrigin { CommandSource::Automation, "Claude" }).Success);
		REQUIRE(notifications.GetActive().size() == 1);
		const EditorNotification& deleted = notifications.GetActive()[0];
		CHECK(deleted.Level == NotificationLevel::Info);
		CHECK(deleted.Title == "Claude deleted an asset");
		CHECK(deleted.Message == "'Materials/Theirs.stmat' went to the project's trash; Undo restores it while this scene stays open (the trash keeps "
			"it 30 days).");
		CHECK(deleted.JournalEntry == context.GetJournal().GetLatestId());
		CHECK(context.GetJournal().Find(deleted.JournalEntry)->UndoStep == "Delete Materials/Theirs.stmat");

		// One the scene uses, forced: a warning that references were left missing.
		notifications.Clear();
		REQUIRE(commands.Execute(context, "asset.delete", { { "asset", "Materials/Ground.stmat" }, { "force", true } }, CommandOrigin { CommandSource::Automation }).Success);
		REQUIRE(notifications.GetActive().size() == 1);
		CHECK(notifications.GetActive()[0].Level == NotificationLevel::Warning);
		CHECK(notifications.GetActive()[0].Title == "An agent deleted an asset");
		CHECK(notifications.GetActive()[0].Message.find("leaving references to it missing") != std::string::npos);

		// A command script's folder.
		notifications.Clear();
		REQUIRE(commands.Execute(context, "asset.deleteFolder", { { "path", "Old" } }, CommandOrigin { CommandSource::CommandScript }).Success);
		REQUIRE(notifications.GetActive().size() == 1);
		CHECK(notifications.GetActive()[0].Title == "A command script deleted a folder");
		CHECK(notifications.GetActive()[0].Message == "'Old' and its 2 assets went to the project's trash; Undo restores them while this scene stays "
			"open (the trash keeps them 30 days).");
	}

	TEST_CASE("Commands the person runs post their failures and warnings; others do not")
	{
		EditorContext context { EditorContextSpecification { false } };
		EditorCommandRegistry commands;
		EditorCommandRunner runner;
		EditorNotifications& notifications = context.GetNotifications();

		// A failure from the UI: an error pointing at the command's journal entry.
		CHECK(RunEditorCommand(context, commands, "entity.rename", { { "entity", "00000000000BAD00" }, { "name", "X" } }).is_null());
		REQUIRE(notifications.GetActive().size() == 1);
		const EditorNotification& failure = notifications.GetActive().back();
		CHECK(failure.Level == NotificationLevel::Error);
		CHECK(failure.Title == "entity.rename failed");
		CHECK_FALSE(failure.Message.empty());
		CHECK(failure.JournalEntry == context.GetJournal().GetLatestId());
		CHECK(context.GetJournal().Find(failure.JournalEntry)->Command == "entity.rename");

		// Successes post nothing; neither do commands of tools and scripts (they get their errors as answers).
		notifications.Clear();
		CHECK_FALSE(RunEditorCommand(context, commands, "entity.create", { { "name", "Fine" } }).is_null());
		CHECK(commands.Execute(context, "entity.rename", { { "entity", "00000000000BAD00" }, { "name", "X" } }).ErrorKind == EditorCommandError::InvalidParameters);
		runner.Run(context, commands, "entity.rename", { { "entity", "00000000000BAD00" }, { "name", "X" } }, nullptr, CommandOrigin { CommandSource::Automation, "Agent" });
		CHECK(notifications.IsEmpty());

		// The runner, for the person: a deferred command's failure when it ends, a warning of an edit of the running game.
		runner.Run(context, commands, "editor.wait", { { "frames", 0 } }, nullptr, CommandOrigin { CommandSource::UI });
		CHECK(notifications.GetActive().size() == 1); // editor.wait refuses 0 frames at once
		notifications.Clear();
		REQUIRE(context.Play());
		runner.Run(context, commands, "entity.create", { { "name", "WhilePlaying" } }, nullptr, CommandOrigin { CommandSource::UI });
		REQUIRE(notifications.GetActive().size() == 1);
		CHECK(notifications.GetActive()[0].Level == NotificationLevel::Warning);
		CHECK(notifications.GetActive()[0].Title == "entity.create");
		context.Stop();
	}
}

TEST_SUITE("Editor.UI.Notifications")
{
	TEST_CASE("A toast that waits for the person is still there when they come back from another program")
	{
		HarnessEditor editor({}, WithFeatureProject("NotificationFocus"));
		editor.Frames(3);
		EditorNotifications& notifications = editor.Context().GetNotifications();
		notifications.Clear();
		editor.Host->WindowFocused = false;
		EditorNotification taken = Make(NotificationLevel::Info, "Wave changed.");
		taken.WaitsForPerson = true;
		notifications.Post(taken);
		notifications.Post(Make(NotificationLevel::Info, "Saved"));
		const auto shows = [&notifications](std::string_view title)
		{
			return std::any_of(notifications.GetActive().begin(), notifications.GetActive().end(), [title](const EditorNotification& notification) { return notification.Title == title; });
		};
		// The other one's time runs out as always.
		REQUIRE(editor.FramesUntil([&]() { return !shows("Saved"); }, std::chrono::seconds(30)));
		CHECK(shows("Wave changed."));
		editor.Host->WindowFocused = true;
		editor.Frames(3);
		CHECK(shows("Wave changed."));
	}

	TEST_CASE("A failing UI command shows a toast and a Console entry; the toast leads to the Activity panel")
	{
		HarnessEditor editor({}, WithFeatureProject("NotificationToasts"));
		editor.Frames(2);
		REQUIRE(editor.Context().HasProject());
		CHECK_FALSE(UI::ItemProbe::Find("Toast.0").has_value());

		CHECK(RunEditorCommand(editor.Context(), editor.Layer->GetCommands(), "entity.rename", { { "entity", "00000000000BAD00" }, { "name", "X" } }).is_null());
		const uint64_t entry = editor.Context().GetJournal().GetLatestId();
		editor.Frames(2);
		const std::optional<UI::ItemProbe::Item> toast = UI::ItemProbe::Find("Toast.0");
		REQUIRE(toast.has_value());
		CHECK(toast->Text.find("entity.rename failed") == 0);
		CHECK(toast->Color == UI::ToColorU32(UI::GetThemeColors().Error));
		// The Console has the error too.
		ConsolePanel* console = editor.Layer->GetPanels().Get<ConsolePanel>(EditorPanels::c_Console);
		REQUIRE(console);
		CHECK(console->GetUnreadErrors() >= 1);
		// The toast does not take the keyboard focus.
		CHECK_FALSE(ImGui::GetIO().WantTextInput);

		// Show in Activity: the panel, with the command's entry selected; the toast goes.
		REQUIRE(editor.Click("Toast.0.Activity"));
		editor.Frames(2);
		ActivityPanel* activity = editor.Layer->GetPanels().Get<ActivityPanel>(EditorPanels::c_Activity);
		REQUIRE(activity);
		CHECK(editor.Layer->GetPanels().IsOpen(EditorPanels::c_Activity));
		CHECK(activity->GetSelected() == entry);
		CHECK_FALSE(UI::ItemProbe::Find("Toast.0").has_value());

		// Toasts stack, and close.
		RunEditorCommand(editor.Context(), editor.Layer->GetCommands(), "entity.rename", { { "entity", "00000000000BAD00" }, { "name", "Y" } });
		RunEditorCommand(editor.Context(), editor.Layer->GetCommands(), "scene.open", { { "scene", "Scenes/Missing.stscene" } });
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Toast.1").has_value());
		CHECK(UI::ItemProbe::Find("Toast.0")->Max.y <= UI::ItemProbe::Find("Toast.1")->Min.y);
		REQUIRE(editor.Click("Toast.1.Close"));
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Toast.0").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Toast.1").has_value());
		REQUIRE(editor.Click("Toast.0.Console"));
		editor.Frames(2);
		CHECK(editor.Layer->GetPanels().IsOpen(EditorPanels::c_Console));
		CHECK_FALSE(UI::ItemProbe::Find("Toast.0").has_value());
		CHECK(editor.Context().GetNotifications().IsEmpty());
	}

	TEST_CASE("An import that fails as the project opens shows a toast that leads to the asset")
	{
		EditorOptions options = WithFeatureProject("NotificationImportToast");
		REQUIRE(FileSystem::WriteBytes(options.ProjectPath.parent_path() / "Assets" / "Broken.png", std::vector<uint8_t> { 1, 2, 3, 4 }));
		HarnessEditor editor({}, options);
		editor.Frames(2);
		REQUIRE(editor.Context().HasProject());
		const std::optional<UI::ItemProbe::Item> toast = UI::ItemProbe::Find("Toast.0");
		REQUIRE(toast.has_value());
		CHECK(toast->Text.rfind("Import failed\nBroken.png: ", 0) == 0);
		CHECK(toast->Color == UI::ToColorU32(UI::GetThemeColors().Error));
		const AssetHandle broken = editor.Context().GetAssetManager()->FindAssetByPath("Broken.png");
		REQUIRE(broken.IsValid());

		// Show Asset: the Asset tab inspects it (with its import error); the toast goes.
		REQUIRE(editor.Click("Toast.0.Asset"));
		editor.Frames(2);
		CHECK(editor.Context().GetInspectedAsset() == broken);
		CHECK_FALSE(UI::ItemProbe::Find("Toast.0").has_value());
		// The Asset tab says why first, above the settings that may fix it.
		const std::optional<UI::ItemProbe::Item> reason = UI::ItemProbe::Find("AssetInspector.ImportError");
		REQUIRE(reason.has_value());
		CHECK(reason->Text == editor.Context().GetAssetManager()->GetImportInfo(broken).Error);
		const std::optional<UI::ItemProbe::Item> header = UI::ItemProbe::Find("AssetInspector.Header");
		REQUIRE(header.has_value());
		CHECK(reason->Min.y > header->Max.y);
	}

	TEST_CASE("Toasts show at the bottom right of the Scene or Game view, clear of the Inspector's Add Component button")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f });
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("NotificationPlace") / "Game") }, { "name", "Game" },
			{ "template", "basic3d" } });
		editor.Context().Select(editor.Context().GetEditScene()->FindEntityByName("Main Camera").GetUUID());
		editor.Context().GetNotifications().Clear();
		for (int index = 0; index < static_cast<int>(EditorNotifications::c_MaxActive); index++)
		{
			EditorNotification notification;
			notification.Level = NotificationLevel::Warning;
			notification.Title = fmt::format("Warning {}", index);
			notification.Message = "A message long enough to take a few lines in the toast, so that the stack of toasts grows tall.";
			editor.Context().GetNotifications().Post(std::move(notification));
		}
		auto checkPlace = [&editor](const char* panel)
		{
			editor.Frames(3);
			const std::optional<EditorPanelRegistry::WindowRect> view = editor.Layer->GetPanels().GetShownWindowRect(panel);
			REQUIRE(view.has_value());
			const std::optional<UI::ItemProbe::Item> button = UI::ItemProbe::Find("Inspector.AddComponent");
			REQUIRE(button.has_value());
			for (size_t index = 0; index < EditorNotifications::c_MaxActive; index++)
			{
				const std::optional<UI::ItemProbe::Item> toast = UI::ItemProbe::Find(fmt::format("Toast.{}", index));
				REQUIRE(toast.has_value());
				CAPTURE(index);
				CHECK(toast->Min.x >= view->Min.x);
				CHECK(toast->Max.x <= view->Max.x);
				CHECK(toast->Max.y <= view->Max.y);
				const bool overlaps = toast->Min.x < button->Max.x && toast->Max.x > button->Min.x && toast->Min.y < button->Max.y && toast->Max.y > button->Min.y;
				CHECK_FALSE(overlaps);
			}
		};
		checkPlace(EditorPanels::c_Viewport);
		// The Game view in front (as while playing): its node, which is the same place.
		editor.Layer->GetPanels().Focus(EditorPanels::c_Game);
		checkPlace(EditorPanels::c_Game);
		CHECK_FALSE(editor.Layer->GetPanels().GetShownWindowRect(EditorPanels::c_Viewport).has_value());
	}

	TEST_CASE("A toast's title and count stay clear of its close button")
	{
		// At 150%, where a long title fills the line.
		ImGuiHarness::Specification specification;
		specification.ContentScale = 1.5f;
		HarnessEditor editor(specification);
		editor.Layer->DismissLauncher();
		editor.Frames(2);
		auto post = [&editor](std::string title, std::string message)
		{
			EditorNotification notification;
			notification.Level = NotificationLevel::Warning;
			notification.Title = std::move(title);
			notification.Message = std::move(message);
			editor.Context().GetNotifications().Post(notification);
		};
		auto checkClear = [](const std::string& key)
		{
			const std::optional<UI::ItemProbe::Item> close = UI::ItemProbe::Find(key + ".Close");
			const std::optional<UI::ItemProbe::Item> title = UI::ItemProbe::Find(key + ".Title");
			REQUIRE(close.has_value());
			REQUIRE(title.has_value());
			CHECK(title->Max.x <= close->Min.x);
			if (const std::optional<UI::ItemProbe::Item> count = UI::ItemProbe::Find(key + ".Count"))
				CHECK(count->Max.x <= close->Min.x);
		};

		// A short title keeps its count beside it.
		post("Export failed", "The directory is not writable.");
		post("Export failed", "The directory is not writable.");
		editor.Frames(2);
		checkClear("Toast.0");
		REQUIRE(UI::ItemProbe::Find("Toast.0.Count").has_value());
		CHECK(UI::ItemProbe::Find("Toast.0.Count")->Text == "x2");

		// A long one wraps before the close button, and its count leads the message.
		editor.Context().GetNotifications().Clear();
		const std::string longTitle = "A command script discarded unsaved changes of a scene with a long name";
		for (int index = 0; index < 5; index++)
			post(longTitle, "scene.open replaced the scene 'Main'. Its changes are kept as recovery data.");
		editor.Frames(2);
		checkClear("Toast.0");
		CHECK_FALSE(UI::ItemProbe::Find("Toast.0.Count").has_value());
		const std::optional<UI::ItemProbe::Item> toast = UI::ItemProbe::Find("Toast.0");
		REQUIRE(toast.has_value());
		CHECK(toast->Max.y - toast->Min.y > 0.0f);
	}
}
