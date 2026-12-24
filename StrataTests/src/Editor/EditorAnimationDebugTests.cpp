#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#include "Editor/AnimationDebugger.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationSystem.h>
#include <Strata/Animation/Graph/AnimationGraphInstance.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// The graph debugger's commands: animation.setParameter, animation.record and animation.debug.
namespace
{

	// The feature scene's animators: one of the ArmGraph controller (an animation graph), one of a version 1 controller.
	constexpr const char* c_GraphRig = "F7E0000000000093";
	constexpr const char* c_ArmRig = "F7E0000000000060";

	// An editor with a copy of the feature project open, its scene loaded and its assets in.
	struct DebugHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;

		DebugHarness()
		{
			const std::filesystem::path projectFile = CopyFeatureProject(CreateTemporaryDirectory("EditorAnimationDebug") / "Project");
			Run("project.open", { { "path", FileSystem::ToUTF8(projectFile) } });
			Run("scene.open", { { "scene", "Scenes/Feature.stscene" } });
			LoadAllAssets(*Context.GetAssetManager());
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return RunCommandToCompletion(Context, Commands, name, parameters);
		}

		EditorCommandResult Fail(std::string_view name, const nlohmann::json& parameters)
		{
			EditorCommandResult result = CompleteCommand(Context, Commands.Execute(Context, name, parameters));
			CHECK_FALSE(result.Success);
			return result;
		}

		void Play()
		{
			Run("play.start");
			Run("editor.wait", { { "frames", 3 } });
		}
	};

	// An animator the game makes while it runs (as a script spawning a character would): a copy of the graph rig's.
	nlohmann::json Spawn(DebugHarness& harness, const std::string& name)
	{
		Scene& scene = *harness.Context.GetActiveScene();
		const Entity rig = scene.GetEntityByUUID(*UUIDFromJson(nlohmann::json(c_GraphRig)));
		REQUIRE(rig);
		Entity spawned = scene.CreateEntity(name);
		spawned.AddComponent<AnimatorComponent>(rig.GetComponent<AnimatorComponent>());
		return UUIDToJson(spawned.GetUUID());
	}

	bool HasNode(const nlohmann::json& snapshot, std::string_view path)
	{
		return std::any_of(snapshot["nodes"].begin(), snapshot["nodes"].end(), [path](const nlohmann::json& node) { return node["path"] == path; });
	}

	const nlohmann::json& FindNode(const nlohmann::json& snapshot, std::string_view path)
	{
		const auto node = std::find_if(snapshot["nodes"].begin(), snapshot["nodes"].end(), [path](const nlohmann::json& item) { return item["path"] == path; });
		REQUIRE_MESSAGE(node != snapshot["nodes"].end(), "No active node ", std::string(path));
		return *node;
	}

}

TEST_SUITE("Editor.Animation.Debug")
{
	TEST_CASE("A number too small to matter is written as 0")
	{
		std::array<char, 32> text {};
		const auto format = [&text](float number)
		{
			GraphParameterValue value;
			value.Float = number;
			return std::string(FormatGraphValue(GraphValueType::Float, value, text));
		};
		CHECK(format(7.15e-8f) == "0");
		CHECK(format(-3.7e-16f) == "0");
		CHECK(format(0.0f) == "0");
		CHECK(format(0.002f) == "0.002");
		CHECK(format(-1.92f) == "-1.92");
	}

	TEST_CASE("The debugger's commands have complete schemas, kinds and descriptions")
	{
		EditorCommandRegistry registry;
		const EditorCommand* setParameter = registry.Find("animation.setParameter");
		const EditorCommand* record = registry.Find("animation.record");
		const EditorCommand* debug = registry.Find("animation.debug");
		REQUIRE(setParameter);
		REQUIRE(record);
		REQUIRE(debug);
		CHECK(setParameter->Kind == EditorCommandKind::Session);
		CHECK(record->Kind == EditorCommandKind::Session);
		CHECK(debug->Kind == EditorCommandKind::Query);
		CHECK(debug->Results == EditorCommandResults::Session);
		CHECK(setParameter->Parameters["required"] == nlohmann::json::array({ "entity", "parameter", "value" }));
		CHECK(setParameter->Parameters["properties"]["value"]["type"].size() == 6);
		CHECK(record->Parameters["required"] == nlohmann::json::array({ "entity", "action" }));
		CHECK(record->Parameters["properties"]["action"]["enum"] == nlohmann::json::array({ "start", "stop" }));
		CHECK(record->Parameters["properties"]["updates"]["type"] == "integer");
		CHECK(record->Parameters["properties"]["updates"]["minimum"] == 1);
		CHECK(record->Parameters["properties"]["updates"]["maximum"] == AnimationGraphRecording::c_MaxCapacity);
		CHECK(debug->Parameters["required"] == nlohmann::json::array({ "entity" }));
		CHECK(debug->Parameters["properties"]["update"]["type"] == "integer");
		CHECK(debug->Parameters["properties"]["update"]["minimum"] == -static_cast<int64_t>(AnimationGraphRecording::c_MaxCapacity));
		for (const EditorCommand* command : { setParameter, record, debug })
		{
			CHECK(command->Parameters["type"] == "object");
			CHECK(command->Parameters["additionalProperties"] == false);
			CHECK(command->Description.size() > 100);
		}
	}

	TEST_CASE("animation.setParameter sets an animator's parameters of every type in the running game")
	{
		DebugHarness harness;
		// Parameters are the running game's.
		CHECK(harness.Fail("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Speed" }, { "value", 1.0 } }).ErrorKind
			== EditorCommandError::Failed);
		harness.Play();

		CHECK(harness.Run("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Speed" }, { "value", 0.25 } })["value"] == 0.25);
		CHECK(harness.Run("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Raised" }, { "value", false } })["value"] == false);
		const nlohmann::json trigger = harness.Run("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Swing" }, { "value", true } });
		CHECK(trigger["type"] == "Trigger");
		CHECK(trigger["value"] == true);
		const nlohmann::json stance = harness.Run("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Stance" }, { "value", "Crouch" } });
		CHECK(stance["value"] == fmt::format("#{:016X}", MakeAnimationID("Crouch")));
		// An id as animation.debug and animation.info report it is taken back as that id, not as a name.
		const std::string standHash = fmt::format("#{:016x}", MakeAnimationID("Stand"));
		CHECK(harness.Run("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Stance" }, { "value", standHash } })["value"]
			== fmt::format("#{:016X}", MakeAnimationID("Stand")));
		CHECK(harness.Run("animation.info", { { "entity", c_GraphRig } })["parameters"]["Stance"] == fmt::format("#{:016X}", MakeAnimationID("Stand")));
		CHECK(harness.Run("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Stance" }, { "value", "Crouch" } })["value"]
			== fmt::format("#{:016X}", MakeAnimationID("Crouch")));
		CHECK(harness.Run("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Heading" }, { "value", { 1.0, 2.0, 3.0 } } })["value"]
			== nlohmann::json::array({ 1.0, 2.0, 3.0 }));
		const nlohmann::json target = harness.Run("animation.setParameter",
			{ { "entity", c_GraphRig }, { "parameter", "LookAt" }, { "value", { { "position", { 0.0, 1.0, 2.0 } } } } });
		CHECK(target["value"]["position"] == nlohmann::json::array({ 0.0, 1.0, 2.0 }));
		const nlohmann::json described = harness.Run("animation.info", { { "entity", c_GraphRig } });
		CHECK(described["parameters"]["Speed"] == 0.25);
		CHECK(described["parameters"]["Raised"] == false);
		CHECK(described["parameters"]["Heading"] == nlohmann::json::array({ 1.0, 2.0, 3.0 }));
		CHECK(harness.Run("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "LookAt" }, { "value", nullptr } })["value"].is_null());

		// Values of another form, parameters the graph lacks, entities without an animator.
		const EditorCommandResult wrong = harness.Fail("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Speed" }, { "value", "fast" } });
		CHECK(wrong.ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(wrong.Error.find("'Speed' is a Float: give a number") != std::string::npos);
		CHECK(harness.Fail("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Heading" }, { "value", { 1.0, 2.0 } } }).ErrorKind
			== EditorCommandError::InvalidParameters);
		// Numbers beyond a float's range would arrive infinite: refused, the values kept.
		const EditorCommandResult infinite = harness.Fail("animation.setParameter",
			{ { "entity", c_GraphRig }, { "parameter", "LookAt" }, { "value", { { "position", { 0.0, 1e39, 2.0 } } } } });
		CHECK(infinite.ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(infinite.Error.find("give a target") != std::string::npos);
		CHECK(harness.Fail("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Heading" }, { "value", { 1e39, 2.0, 3.0 } } }).ErrorKind
			== EditorCommandError::InvalidParameters);
		CHECK(harness.Fail("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Speed" }, { "value", -1e39 } }).ErrorKind
			== EditorCommandError::InvalidParameters);
		const nlohmann::json kept = harness.Run("animation.info", { { "entity", c_GraphRig } });
		CHECK(kept["parameters"]["Speed"] == 0.25);
		CHECK(kept["parameters"]["Heading"] == nlohmann::json::array({ 1.0, 2.0, 3.0 }));
		CHECK(harness.Fail("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Missing" }, { "value", 1.0 } }).Error.find("no parameter 'Missing'")
			!= std::string::npos);
		CHECK(harness.Fail("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Speed" } }).ErrorKind == EditorCommandError::InvalidParameters);
		const std::string camera = harness.Run("entity.find", { { "name", "Main Camera" } })["entities"][0].get<std::string>();
		CHECK(harness.Fail("animation.setParameter", { { "entity", camera }, { "parameter", "Speed" }, { "value", 1.0 } }).ErrorKind
			== EditorCommandError::InvalidParameters);

		// A state machine of version 1 takes its own parameters' types.
		CHECK(harness.Run("animation.setParameter", { { "entity", c_ArmRig }, { "parameter", "Speed" }, { "value", 0.75 } })["type"] == "Float");
		CHECK(harness.Run("animation.setParameter", { { "entity", c_ArmRig }, { "parameter", "Raised" }, { "value", true } })["value"] == true);
		CHECK(harness.Run("animation.info", { { "entity", c_ArmRig } })["parameters"]["Raised"] == true);
		CHECK(harness.Fail("animation.setParameter", { { "entity", c_ArmRig }, { "parameter", "Raised" }, { "value", 1.0 } }).ErrorKind
			== EditorCommandError::InvalidParameters);
		CHECK(harness.Fail("animation.setParameter", { { "entity", c_ArmRig }, { "parameter", "Speed" }, { "value", 1e39 } }).ErrorKind
			== EditorCommandError::InvalidParameters);
		harness.Run("play.stop");
	}

	TEST_CASE("animation.record keeps an animator's updates and animation.debug describes them, live or recorded, after play too")
	{
		DebugHarness harness;
		CHECK(harness.Fail("animation.debug", { { "entity", c_GraphRig } }).ErrorKind == EditorCommandError::Failed);
		CHECK(harness.Fail("animation.debug", { { "entity", c_GraphRig }, { "update", -1 } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.Fail("animation.record", { { "entity", c_GraphRig }, { "action", "start" } }).ErrorKind == EditorCommandError::Failed);
		harness.Play();

		// The latest update, asked once: the clip runs with the whole pose, the parameter Raised feeds it.
		const nlohmann::json live = harness.Run("animation.debug", { { "entity", c_GraphRig } });
		CHECK(live["entity"] == c_GraphRig);
		CHECK(live["update"].get<uint64_t>() > 0);
		CHECK(FindNode(live, "Clip")["weight"] == 1.0);
		CHECK(FindNode(live, "Clip")["duration"].get<double>() > 0.0);
		CHECK(FindNode(live, "Clip")["id"] == "Clip");
		CHECK(FindNode(live, "Clip")["syncTime"].contains("percent"));
		CHECK(live["rootMotion"]["translation"].size() == 3);
		CHECK(live["rootMotion"]["rotation"].size() == 4);
		CHECK(live["worldTransform"]["translation"].size() == 3);
		CHECK(live["consumedTriggers"].is_array());
		CHECK(live["currentUpdate"].get<uint64_t>() >= live["update"].get<uint64_t>());
		CHECK(FindNode(live, "Raised")["value"] == true);
		CHECK_FALSE(HasNode(live, "Rest"));
		CHECK(live["parameters"]["Raised"] == true);
		CHECK_FALSE(live["tasks"].empty());
		CHECK(live["tasks"][0]["node"] == "Clip");
		CHECK(live["stateMachines"].empty());

		// A recording of four updates, as the game goes on: the last four, oldest first.
		CHECK(harness.Fail("animation.record", { { "entity", c_GraphRig }, { "action", "pause" } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.Fail("animation.record", { { "entity", c_ArmRig }, { "action", "start" } }).Error.find("plays no animation graph") != std::string::npos);
		const nlohmann::json started = harness.Run("animation.record", { { "entity", c_GraphRig }, { "action", "start" }, { "updates", 4 } });
		CHECK(started["recording"] == true);
		CHECK(started["capacity"] == 4);
		harness.Run("animation.setParameter", { { "entity", c_GraphRig }, { "parameter", "Raised" }, { "value", false } });
		harness.Run("editor.wait", { { "frames", 6 } });
		const nlohmann::json stopped = harness.Run("animation.record", { { "entity", c_GraphRig }, { "action", "stop" } });
		CHECK(stopped["recording"] == false);
		CHECK(stopped["updates"] == 4);
		CHECK(stopped["recorded"].get<uint64_t>() >= 6);
		const nlohmann::json oldest = harness.Run("animation.debug", { { "entity", c_GraphRig }, { "update", 0 } });
		const nlohmann::json newest = harness.Run("animation.debug", { { "entity", c_GraphRig }, { "update", -1 } });
		CHECK(oldest["recording"]["index"] == 0);
		CHECK(newest["recording"]["index"] == 3);
		CHECK(newest["recording"]["count"] == 4);
		CHECK(newest["recording"]["active"] == false);
		CHECK(newest["update"].get<uint64_t>() == oldest["update"].get<uint64_t>() + 3);
		CHECK(newest["parameters"]["Raised"] == false);
		CHECK(FindNode(newest, "Raised")["value"] == false);
		CHECK(harness.Fail("animation.debug", { { "entity", c_GraphRig }, { "update", 4 } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.Fail("animation.debug", { { "entity", c_GraphRig }, { "update", -5 } }).ErrorKind == EditorCommandError::InvalidParameters);

		// Recording again, then play stops: the recording ends with the game and stays to be read.
		harness.Run("animation.record", { { "entity", c_GraphRig }, { "action", "start" }, { "updates", 8 } });
		harness.Run("editor.wait", { { "frames", 2 } });
		harness.Run("play.stop");
		const Ref<AnimationGraphRecording> recording = harness.Context.GetAnimationDebugger().FindRecording(*UUIDFromJson(nlohmann::json(c_GraphRig)));
		REQUIRE(recording);
		CHECK_FALSE(recording->IsActive());
		const nlohmann::json kept = harness.Run("animation.debug", { { "entity", c_GraphRig }, { "update", -1 } });
		CHECK(kept["recording"]["active"] == false);
		CHECK(kept["recording"]["count"].get<uint32_t>() == recording->GetCount());
		CHECK(harness.Run("animation.record", { { "entity", c_GraphRig }, { "action", "stop" } })["updates"] == recording->GetCount());
		CHECK(harness.Fail("animation.debug", { { "entity", c_GraphRig } }).ErrorKind == EditorCommandError::Failed);
	}

	TEST_CASE("The debugger keeps the graph editor's animator debugged while it is shown, and only then")
	{
		DebugHarness harness;
		harness.Play();
		AnimationDebugger& debugger = harness.Context.GetAnimationDebugger();
		const UUID rig = *UUIDFromJson(nlohmann::json(c_GraphRig));
		Scene& scene = *harness.Context.GetActiveScene();
		AnimationSystem* system = scene.GetSystem<AnimationSystem>();
		REQUIRE(system);
		const Entity entity = scene.GetEntityByUUID(rig);
		CHECK_FALSE(system->IsGraphDebugging(entity));

		// Shown every frame: debugged, snapshotted at each update.
		for (int frame = 0; frame < 3; frame++)
		{
			debugger.SetTarget(rig);
			harness.Context.Update(1.0f / 60.0f);
		}
		CHECK(system->IsGraphDebugging(entity));
		const AnimationGraphSnapshot* snapshot = system->FindGraphSnapshot(entity);
		REQUIRE(snapshot);
		CHECK(snapshot->Update == system->GetUpdateIndex());
		CHECK(system->FindGraphInstance(entity)->GetTaskList().IsTimed());

		// No longer shown: let go after a frame.
		harness.Context.Update(1.0f / 60.0f);
		harness.Context.Update(1.0f / 60.0f);
		CHECK(debugger.GetTarget() == UUID::Null());
		CHECK_FALSE(system->IsGraphDebugging(entity));
		CHECK_FALSE(system->FindGraphSnapshot(entity));
		harness.Run("play.stop");
	}

	TEST_CASE("Recordings of animators the game spawned stay readable after play stops, and recordings share a budget")
	{
		DebugHarness harness;
		AnimationDebugger& debugger = harness.Context.GetAnimationDebugger();
		harness.Play();
		const nlohmann::json spawned = Spawn(harness, "Spawned");
		harness.Run("editor.wait", { { "frames", 3 } });
		const nlohmann::json started = harness.Run("animation.record", { { "entity", spawned }, { "action", "start" }, { "updates", 5 } });
		CHECK(started["capacity"] == 5);
		CHECK(started["bytes"].get<uint64_t>() > 0);
		CHECK(started["allRecordingsBytes"].get<uint64_t>() >= started["bytes"].get<uint64_t>());
		harness.Run("editor.wait", { { "frames", 4 } });
		harness.Run("play.stop");

		// Gone with the game: its recording is read by its id.
		CHECK_FALSE(harness.Context.GetActiveScene()->GetEntityByUUID(*UUIDFromJson(spawned)));
		const nlohmann::json newest = harness.Run("animation.debug", { { "entity", spawned }, { "update", -1 } });
		CHECK(newest["entity"] == spawned);
		CHECK(newest["recording"]["active"] == false);
		CHECK(newest["recording"]["count"].get<uint32_t>() > 0);
		CHECK(HasNode(newest, "Clip"));
		CHECK(harness.Run("animation.debug", { { "entity", spawned }, { "update", 0 } })["recording"]["index"] == 0);
		CHECK(harness.Run("animation.record", { { "entity", spawned }, { "action", "stop" } })["updates"] == newest["recording"]["count"]);
		// Only recorded updates are read of it, and only of animators with a recording.
		CHECK(harness.Fail("animation.debug", { { "entity", spawned } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.Fail("animation.debug", { { "entity", "00000000000000AB" }, { "update", -1 } }).ErrorKind == EditorCommandError::InvalidParameters);

		// Eight recordings under way at once: a ninth is refused until one stops, and a stopped one makes room.
		harness.Play();
		std::vector<nlohmann::json> rigs;
		for (int rig = 0; rig < 9; rig++)
			rigs.push_back(Spawn(harness, fmt::format("Rig {}", rig)));
		harness.Run("editor.wait", { { "frames", 3 } });
		for (size_t rig = 0; rig < AnimationDebugger::c_MaxRecordings; rig++)
			harness.Run("animation.record", { { "entity", rigs[rig] }, { "action", "start" }, { "updates", 2 } });
		// The first play's recording was stopped: it went for the eighth.
		CHECK_FALSE(debugger.FindRecording(*UUIDFromJson(spawned)));
		CHECK(debugger.GetRecordings().size() == AnimationDebugger::c_MaxRecordings);
		const EditorCommandResult refused = harness.Fail("animation.record", { { "entity", rigs[8] }, { "action", "start" } });
		CHECK(refused.ErrorKind == EditorCommandError::Failed);
		CHECK(refused.Error.find("being recorded") != std::string::npos);
		harness.Run("animation.record", { { "entity", rigs[0] }, { "action", "stop" } });
		harness.Run("animation.record", { { "entity", rigs[8] }, { "action", "start" }, { "updates", 2 } });
		CHECK_FALSE(debugger.FindRecording(*UUIDFromJson(rigs[0])));
		CHECK(debugger.FindRecording(*UUIDFromJson(rigs[1])));
		CHECK(debugger.FindRecording(*UUIDFromJson(rigs[8])));
		CHECK(debugger.GetRecordings().size() == AnimationDebugger::c_MaxRecordings);
		CHECK(debugger.GetMemoryBytes() <= AnimationDebugger::c_MaxBytes);
		harness.Run("play.stop");
	}
}
