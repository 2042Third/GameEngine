#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#include "Editor/ClipSetupEdit.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"

#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// The feature project's arm clips (FeatureTest/Assets/Models/Arm.gltf, one second each) and the Swing clip's setup.
	constexpr const char* c_WaveClip = "149C5DE55254DA1F";
	constexpr const char* c_SwingClip = "B24808E5B27B99CD";
	constexpr const char* c_ArmSkeleton = "03B1B955BE45291A";
	constexpr const char* c_SwingSetup = "F7A0000000000014";

	// An editor with a copy of the feature project open.
	struct ClipHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;

		ClipHarness()
		{
			const std::filesystem::path projectFile = CopyFeatureProject(CreateTemporaryDirectory("EditorClip") / "Project");
			Run("project.open", { { "path", FileSystem::ToUTF8(projectFile) } });
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return RunCommandToCompletion(Context, Commands, name, parameters);
		}

		// The command fails with InvalidParameters, recording no undo step and changing no setup.
		void Refuse(std::string_view name, const nlohmann::json& parameters, std::string_view expected = {})
		{
			CAPTURE(parameters.dump());
			const size_t history = Context.GetUndoStack().GetHistory().size();
			const nlohmann::json before = Run("clip.info", { { "clip", c_SwingSetup } });
			const EditorCommandResult result = CompleteCommand(Context, Commands.Execute(Context, name, parameters));
			CHECK_FALSE(result.Success);
			CHECK(result.ErrorKind == EditorCommandError::InvalidParameters);
			CHECK_MESSAGE(result.Error.find(expected) != std::string::npos, result.Error);
			CHECK(Context.GetUndoStack().GetHistory().size() == history);
			CHECK(Run("clip.info", { { "clip", c_SwingSetup } }) == before);
		}

		size_t GetHistorySize() { return Context.GetUndoStack().GetHistory().size(); }

		Ref<AnimationClipSetup> GetLoaded(const char* handle)
		{
			return AssetManager::GetAsset<AnimationClipSetup>(*UUIDFromJson(nlohmann::json(handle)));
		}
	};

	nlohmann::json FindTrack(const nlohmann::json& described, std::string_view name)
	{
		for (const nlohmann::json& track : described["setup"]["Tracks"])
		{
			if (track["Name"] == name)
				return track;
		}
		return nullptr;
	}

}

TEST_SUITE("Editor.Clip")
{
	TEST_CASE("clip.info describes a setup, its source clip and the sync track it makes")
	{
		ClipHarness harness;
		const nlohmann::json info = harness.Run("clip.info", { { "clip", "Animations/Swing.stclip" } });
		CHECK(info["type"] == "AnimationClipSetup");
		CHECK(info["asset"] == c_SwingSetup);
		CHECK(info["setup"]["Clip"] == c_SwingClip);
		CHECK(info["setup"]["RootMotion"] == false);
		CHECK(info["setup"]["Tracks"].size() == 4);
		CHECK(info["clip"]["loaded"] == true);
		CHECK(info["clip"]["name"] == "Swing");
		CHECK(info["clip"]["duration"].get<double>() == doctest::Approx(1.0));
		CHECK(info["droppedEvents"] == 0);
		REQUIRE(info["syncTrack"].size() == 2);
		CHECK(info["syncTrack"][0]["id"] == "LeftFootDown");
		CHECK(info["syncTrack"][1]["id"] == "RightFootDown");
		CHECK(info["syncTrack"][1]["start"].get<double>() == doctest::Approx(0.5));

		CHECK_FALSE(CompleteCommand(harness.Context, harness.Commands.Execute(harness.Context, "clip.info", { { "clip", c_SwingClip } })).Success);
		CHECK_FALSE(CompleteCommand(harness.Context, harness.Commands.Execute(harness.Context, "clip.info", { { "clip", "Nowhere.stclip" } })).Success);
	}

	TEST_CASE("clip.create makes a setup of a clip, refusing invalid content without a file")
	{
		ClipHarness harness;
		const nlohmann::json created = harness.Run("clip.create", { { "path", "Animations/Wave.stclip" }, { "source", c_WaveClip }, { "loop", false },
			{ "tracks", { { { "Name", "Hits" }, { "Events", { { { "Start", 0.5 }, { "ID", "Top" } } } } } } } });
		const std::optional<UUID> handle = UUIDFromJson(created["asset"]);
		REQUIRE(handle);
		CHECK(created["setup"]["Loop"] == false);
		CHECK(created["setup"]["RootMotion"] == true);
		CHECK(created["setup"]["Tracks"][0]["Kind"] == "Immediate");
		CHECK(created["clip"]["name"] == "Wave");
		// No sync track: one sync event over the clip.
		CHECK(created["syncTrack"].size() == 1);
		EditorAssetManager& assets = *harness.Context.GetAssetManager();
		CHECK(std::filesystem::exists(assets.GetAbsolutePath(*handle)));
		CHECK(assets.GetMetadata(*handle)->Type == AssetType::AnimationClipSetup);
		// What the setup references is recorded: the clip.
		const std::vector<AssetHandle> referencers = assets.GetReferencers(*UUIDFromJson(nlohmann::json(c_WaveClip)));
		CHECK(std::find(referencers.begin(), referencers.end(), *handle) != referencers.end());

		const size_t count = assets.GetAllMetadata(AssetType::AnimationClipSetup).size();
		const auto refuse = [&harness](const nlohmann::json& parameters, std::string_view expected)
		{
			CAPTURE(parameters.dump());
			const EditorCommandResult result = CompleteCommand(harness.Context, harness.Commands.Execute(harness.Context, "clip.create", parameters));
			CHECK_FALSE(result.Success);
			CHECK(result.ErrorKind == EditorCommandError::InvalidParameters);
			CHECK_MESSAGE(result.Error.find(expected) != std::string::npos, result.Error);
		};
		refuse({ { "path", "Animations/Bad.stanimator" }, { "source", c_WaveClip } }, "must end in .stclip");
		refuse({ { "path", "Animations/Bad.stclip" }, { "source", c_ArmSkeleton } }, "not a AnimationClip");
		refuse({ { "path", "Animations/Bad.stclip" }, { "source", c_WaveClip }, { "loop", "yes" } }, "'loop' must be true or false");
		refuse({ { "path", "Animations/Bad.stclip" }, { "source", c_WaveClip }, { "tracks", { { { "Name", "Hits" }, { "Events", { { { "Start", 1.5 },
			{ "ID", "Late" } } } } } } } }, "after the clip's end");
		refuse({ { "path", "Animations/Bad.stclip" }, { "source", c_WaveClip }, { "tracks", { { { "Name", "Feet" }, { "Type", "Foot" },
			{ "Kind", "Immediate" } } } } }, "Foot tracks hold duration events");
		refuse({ { "path", "Animations/Bad.stclip" }, { "source", c_WaveClip }, { "tracks", "none" } }, "'tracks' must be an array");
		refuse({ { "path", "Animations/Bad.stclip" }, { "source", c_WaveClip }, { "unknown", 1 } }, "Unknown parameter 'unknown'");
		CHECK(assets.GetAllMetadata(AssetType::AnimationClipSetup).size() == count);
		CHECK_FALSE(std::filesystem::exists(assets.GetAssetDirectory() / "Animations" / "Bad.stclip"));
	}

	TEST_CASE("clip.setEvents and clip.setOptions replace content in one undo step each, which undo restores")
	{
		ClipHarness harness;
		const nlohmann::json before = harness.Run("clip.info", { { "clip", c_SwingSetup } });
		const size_t history = harness.GetHistorySize();

		const nlohmann::json changed = harness.Run("clip.setEvents", { { "clip", c_SwingSetup }, { "tracks", { { { "Name", "Steps" },
			{ "Events", { { { "Start", 0.9 }, { "ID", "Late" } }, { { "Start", 0.1 }, { "ID", "Early" } } } } } } } });
		REQUIRE(changed["setup"]["Tracks"].size() == 1);
		CHECK(changed["setup"]["Tracks"][0]["Events"][0]["ID"] == "Early");
		CHECK(changed["syncTrack"].size() == 1);
		CHECK(harness.GetHistorySize() == history + 1);
		// The loaded setup is the new one at once, and the scene is not marked unsaved.
		REQUIRE(harness.GetLoaded(c_SwingSetup));
		CHECK(harness.GetLoaded(c_SwingSetup)->GetTracks().size() == 1);
		CHECK_FALSE(harness.Context.IsSceneModified());

		const nlohmann::json options = harness.Run("clip.setOptions", { { "clip", c_SwingSetup }, { "loop", false }, { "rootMotion", true },
			{ "source", c_WaveClip } });
		CHECK(options["setup"]["Loop"] == false);
		CHECK(options["setup"]["RootMotion"] == true);
		CHECK(options["setup"]["Clip"] == c_WaveClip);
		CHECK(harness.GetHistorySize() == history + 2);

		harness.Run("edit.undo");
		harness.Run("edit.undo");
		CHECK(harness.Run("clip.info", { { "clip", c_SwingSetup } }) == before);
		CHECK(harness.GetLoaded(c_SwingSetup)->GetTracks().size() == 4);
		harness.Run("edit.redo");
		CHECK(harness.Run("clip.info", { { "clip", c_SwingSetup } })["setup"]["Tracks"].size() == 1);
		harness.Run("edit.undo");

		// Setting what is there records nothing (the undone steps stay redoable).
		harness.Run("clip.setEvents", { { "clip", c_SwingSetup }, { "tracks", before["setup"]["Tracks"] } });
		CHECK(harness.GetHistorySize() == history + 2);
		CHECK(harness.Context.GetUndoStack().CanRedo());

		harness.Refuse("clip.setEvents", { { "clip", c_SwingSetup }, { "tracks", { { { "Name", "A" } }, { { "Name", "A" } } } } }, "Two tracks are named 'A'");
		harness.Refuse("clip.setEvents", { { "clip", c_SwingClip }, { "tracks", nlohmann::json::array() } }, "not a AnimationClipSetup");
		harness.Refuse("clip.setOptions", { { "clip", c_SwingSetup }, { "source", c_ArmSkeleton } }, "not a AnimationClip");
		harness.Refuse("clip.setOptions", { { "clip", c_SwingSetup }, { "rootMotion", 1 } }, "'rootMotion' must be true or false");
	}

	TEST_CASE("While the game plays, a clip setup's edit is undone and redone at once: the loaded setup follows")
	{
		ClipHarness harness;
		harness.Run("play.start", { { "build", false } });
		REQUIRE(harness.Context.IsPlaying());
		const size_t history = harness.GetHistorySize();
		const std::filesystem::path file = harness.Context.GetAssetManager()->GetAbsolutePath(*UUIDFromJson(nlohmann::json(c_SwingSetup)));
		auto read = [&harness, &file]()
		{
			harness.Context.GetDocumentSaver().FinishAll();
			const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(file);
			REQUIRE(bytes);
			return *bytes;
		};
		const std::vector<uint8_t> before = read();
		harness.Run("clip.moveEvent", { { "clip", c_SwingSetup }, { "track", "Swoosh" }, { "event", 0 }, { "start", 0.5 } });
		CHECK(harness.GetHistorySize() == history + 1);
		CHECK(harness.Context.GetUndoStack().GetUndoName() == "Move event in Swing");
		auto start = [&harness]() { return harness.GetLoaded(c_SwingSetup)->GetData().FindTrack("Swoosh")->Events[0].StartTime; };
		CHECK(start() == doctest::Approx(0.5f));
		const std::vector<uint8_t> after = read();
		CHECK(after != before);

		// Animators of the running game read the loaded setup: undo and redo replace it while the game runs, and its file follows.
		CHECK(harness.Context.CanUndo());
		harness.Run("edit.undo");
		CHECK(start() == doctest::Approx(0.3f));
		CHECK(read() == before);
		CHECK(harness.Context.CanRedo());
		harness.Run("edit.redo");
		CHECK(start() == doctest::Approx(0.5f));
		CHECK(read() == after);
		CHECK_FALSE(harness.Context.IsSceneModified());
		harness.Run("play.stop");
		CHECK(start() == doctest::Approx(0.5f));
	}

	TEST_CASE("clip.addEvent, moveEvent and removeEvent edit events in one undo step each and refuse what does not fit")
	{
		ClipHarness harness;
		const nlohmann::json before = harness.Run("clip.info", { { "clip", c_SwingSetup } });
		const size_t history = harness.GetHistorySize();

		// Into an existing track, sorted by start.
		nlohmann::json added = harness.Run("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "Steps" }, { "start", 0.5 }, { "id", "Mid" } });
		CHECK(added["event"] == 1);
		CHECK(FindTrack(added, "Steps")["Events"][1]["ID"] == "Mid");
		CHECK(harness.GetHistorySize() == history + 1);
		// A new track: its type from trackType, its kind from the duration.
		added = harness.Run("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "Rules" }, { "trackType", "Transition" }, { "start", 0.1 },
			{ "duration", 0.3 }, { "rule", "ConditionallyAllowTransition" } });
		CHECK(added["event"] == 0);
		CHECK(FindTrack(added, "Rules")["Type"] == "Transition");
		CHECK(FindTrack(added, "Rules")["Kind"] == "Duration");
		CHECK(FindTrack(added, "Rules")["Events"][0]["Rule"] == "ConditionallyAllowTransition");
		added = harness.Run("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "Hits" }, { "start", 0.0 }, { "id", "Hit" } });
		CHECK(FindTrack(added, "Hits")["Kind"] == "Immediate");
		CHECK(harness.GetHistorySize() == history + 3);

		harness.Refuse("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "Steps" }, { "start", 0.5 }, { "foot", "LeftFootDown" } }, "applies to Foot tracks");
		harness.Refuse("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "Steps" }, { "start", 0.5 }, { "duration", 0.1 }, { "id", "X" } }, "no duration");
		harness.Refuse("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "Steps" }, { "start", 0.5 } }, "the ID must be");
		harness.Refuse("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "Feet" }, { "start", 0.25 }, { "foot", "RightFootPassing" } }, "'duration'");
		harness.Refuse("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "Feet" }, { "start", 0.25 }, { "duration", 0.25 }, { "foot", "Sideways" } },
			"unknown phase 'Sideways'");
		// The sync track's events must not start together.
		harness.Refuse("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "Feet" }, { "start", 0.5 }, { "duration", 0.25 } }, "two events starting at");
		harness.Refuse("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "Steps" }, { "start", 2.0 }, { "id", "Late" } }, "after the clip's end");
		harness.Refuse("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "Steps" }, { "start", -1.0 }, { "id", "Early" } }, "'start' must be a number");
		harness.Refuse("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "Steps" }, { "trackType", "Foot" }, { "start", 0.1 }, { "id", "A" } },
			"exists and is a ID track");
		harness.Refuse("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "New" }, { "trackType", "Ragdoll" }, { "start", 0.1 } }, "unknown type 'Ragdoll'");

		// Moving: a new start reorders; another track of the same type and kind takes it.
		nlohmann::json moved = harness.Run("clip.moveEvent", { { "clip", c_SwingSetup }, { "track", "Steps" }, { "event", 0 }, { "start", 0.95 } });
		CHECK(moved["event"] == 2);
		CHECK(FindTrack(moved, "Steps")["Events"][2]["Start"].get<double>() == doctest::Approx(0.95));
		moved = harness.Run("clip.moveEvent", { { "clip", c_SwingSetup }, { "track", "Steps" }, { "event", 0 }, { "toTrack", "Hits" }, { "start", 0.4 } });
		CHECK(moved["track"] == "Hits");
		CHECK(moved["event"] == 1);
		CHECK(FindTrack(moved, "Steps")["Events"].size() == 2);
		CHECK(FindTrack(moved, "Hits")["Events"].size() == 2);
		moved = harness.Run("clip.moveEvent", { { "clip", c_SwingSetup }, { "track", "Swoosh" }, { "event", 0 }, { "duration", 0.5 } });
		CHECK(FindTrack(moved, "Swoosh")["Events"][0]["Duration"].get<double>() == doctest::Approx(0.5));
		CHECK(harness.GetHistorySize() == history + 6);

		harness.Refuse("clip.moveEvent", { { "clip", c_SwingSetup }, { "track", "Steps" }, { "event", 5 }, { "start", 0.1 } }, "has 2 events");
		harness.Refuse("clip.moveEvent", { { "clip", c_SwingSetup }, { "track", "Nope" }, { "event", 0 }, { "start", 0.1 } }, "no track 'Nope'");
		harness.Refuse("clip.moveEvent", { { "clip", c_SwingSetup }, { "track", "Steps" }, { "event", 0 }, { "toTrack", "Swoosh" } }, "holds Duration ID events");
		harness.Refuse("clip.moveEvent", { { "clip", c_SwingSetup }, { "track", "Steps" }, { "event", 0 }, { "duration", 0.2 } }, "no duration");
		harness.Refuse("clip.moveEvent", { { "clip", c_SwingSetup }, { "track", "Swoosh" }, { "event", 0 }, { "start", 0.9 } }, "after the clip's end");

		// Removing.
		const nlohmann::json removed = harness.Run("clip.removeEvent", { { "clip", c_SwingSetup }, { "track", "Hits" }, { "event", 0 } });
		CHECK(FindTrack(removed, "Hits")["Events"].size() == 1);
		CHECK(harness.GetHistorySize() == history + 7);
		harness.Refuse("clip.removeEvent", { { "clip", c_SwingSetup }, { "track", "Hits" }, { "event", 1 } }, "has 1 events");
		harness.Refuse("clip.removeEvent", { { "clip", c_SwingSetup }, { "track", "Hits" }, { "event", -1 } }, "'event'");

		// Every step undoes back to the committed setup.
		for (int step = 0; step < 7; step++)
			harness.Run("edit.undo");
		CHECK(harness.Run("clip.info", { { "clip", c_SwingSetup } }) == before);
	}

	TEST_CASE("clip.setSyncTrack chooses the sync track, fills gaps of duration events, or clears it")
	{
		ClipHarness harness;
		const size_t history = harness.GetHistorySize();
		nlohmann::json result = harness.Run("clip.setSyncTrack", { { "clip", c_SwingSetup }, { "track", "Steps" } });
		CHECK(FindTrack(result, "Steps")["Sync"] == true);
		CHECK(FindTrack(result, "Feet")["Sync"] == false);
		REQUIRE(result["syncTrack"].size() == 2);
		CHECK(result["syncTrack"][0]["id"] == "Step");
		CHECK(result["syncTrack"][0]["start"].get<double>() == doctest::Approx(0.25));

		// Foot phases tiling the clip: each stretched to the next one's start, the last to the clip's end.
		harness.Run("clip.setEvents", { { "clip", c_SwingSetup }, { "tracks", { { { "Name", "Feet" }, { "Type", "Foot" }, { "Events", {
			{ { "Start", 0.1 }, { "Duration", 0.1 }, { "Foot", "LeftFootDown" } }, { { "Start", 0.6 }, { "Duration", 0.1 }, { "Foot", "RightFootDown" } } } } } } } });
		result = harness.Run("clip.setSyncTrack", { { "clip", c_SwingSetup }, { "track", "Feet" }, { "fillGaps", true } });
		const nlohmann::json feet = FindTrack(result, "Feet");
		CHECK(feet["Sync"] == true);
		CHECK(feet["Events"][0]["Duration"].get<double>() == doctest::Approx(0.5));
		CHECK(feet["Events"][1]["Duration"].get<double>() == doctest::Approx(0.4));
		REQUIRE(result["syncTrack"].size() == 2);
		CHECK(result["syncTrack"][1]["duration"].get<double>() == doctest::Approx(0.5));

		result = harness.Run("clip.setSyncTrack", { { "clip", c_SwingSetup }, { "track", nullptr } });
		CHECK(FindTrack(result, "Feet")["Sync"] == false);
		CHECK(result["syncTrack"].size() == 1);
		CHECK(harness.GetHistorySize() == history + 4);

		harness.Refuse("clip.setSyncTrack", { { "clip", c_SwingSetup }, { "track", "Nope" } }, "no track 'Nope'");
		harness.Refuse("clip.setSyncTrack", { { "clip", c_SwingSetup }, { "track", nullptr }, { "fillGaps", true } }, "needs a track of duration events");
		harness.Refuse("clip.setSyncTrack", { { "clip", c_SwingSetup } }, "Missing parameter 'track'");
	}

	TEST_CASE("Timeline edits merge into one step and previews publish without a step")
	{
		ClipHarness harness;
		const AssetHandle handle = *UUIDFromJson(nlohmann::json(c_SwingSetup));
		std::string error;
		std::optional<AnimationClipSetupData> data = ClipSetupEdit::GetData(harness.Context, handle, &error);
		REQUIRE_MESSAGE(data, error);
		const AnimationClipSetupData original = *data;
		const size_t history = harness.GetHistorySize();

		// A drag: previews change the loaded setup only; commits with one merge key are one step.
		data->Tracks[1].Events[0].StartTime = 0.3f;
		REQUIRE(ClipSetupEdit::PreviewData(harness.Context, handle, *data, &error));
		CHECK(harness.GetLoaded(c_SwingSetup)->GetTracks()[1].Events[0].StartTime == 0.3f);
		CHECK(harness.GetHistorySize() == history);
		REQUIRE(ClipSetupEdit::SetData(harness.Context, handle, *data, "Drag", "drag-1", &error));
		data->Tracks[1].Events[0].StartTime = 0.35f;
		REQUIRE(ClipSetupEdit::SetData(harness.Context, handle, *data, "Drag", "drag-1", &error));
		CHECK(harness.GetHistorySize() == history + 1);
		harness.Run("edit.undo");
		CHECK(harness.GetLoaded(c_SwingSetup)->GetData() == original);

		// A preview that is not committed goes away when the same data is set again.
		data = original;
		data->Loop = false;
		REQUIRE(ClipSetupEdit::PreviewData(harness.Context, handle, *data, &error));
		CHECK_FALSE(harness.GetLoaded(c_SwingSetup)->IsLooping());
		// Commands edit what is saved, never a preview (an edit made during a drag would save the drag): GetData reads the
		// file.
		const std::optional<AnimationClipSetupData> saved = ClipSetupEdit::GetData(harness.Context, handle, &error);
		REQUIRE_MESSAGE(saved, error);
		CHECK(*saved == original);
		REQUIRE(ClipSetupEdit::SetData(harness.Context, handle, original, "Drag", {}, &error));
		CHECK(harness.GetLoaded(c_SwingSetup)->IsLooping());
		// No step: the undone drag is still there to redo.
		CHECK(harness.GetHistorySize() == history + 1);
		CHECK(harness.Context.GetUndoStack().CanRedo());

		// Invalid data and other assets change nothing.
		data = original;
		data->Tracks[0].IsSyncTrack = true;
		data->Tracks[1].IsSyncTrack = true;
		EditorCommandError kind = EditorCommandError::None;
		CHECK_FALSE(ClipSetupEdit::SetData(harness.Context, handle, *data, "Bad", {}, &error, &kind));
		CHECK(kind == EditorCommandError::InvalidParameters);
		CHECK_FALSE(ClipSetupEdit::PreviewData(harness.Context, handle, *data, &error));
		CHECK_FALSE(ClipSetupEdit::SetData(harness.Context, *UUIDFromJson(nlohmann::json(c_SwingClip)), original, "Bad", {}, &error, &kind));
		CHECK(kind == EditorCommandError::InvalidParameters);
		CHECK(harness.GetLoaded(c_SwingSetup)->GetData() == original);
	}
}
