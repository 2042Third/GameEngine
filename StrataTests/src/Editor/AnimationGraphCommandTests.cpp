#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#include "Editor/AnimationGraphEdit.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"

#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// The feature project's graph controller (FeatureTest/Assets/Animations/ArmGraph.stanimator): its node "Clip" feeding
	// the result, a ReferencePose node "Rest" (the first node, unlinked), parameter nodes, a comment "Note", the bone mask
	// Forearm and a parameter of each type.
	constexpr const char* c_ArmGraph = "F7A0000000000013";
	constexpr const char* c_ArmController = "F7A000000000000C"; // Version 1
	constexpr const char* c_WaveClip = "149C5DE55254DA1F";

	struct GraphHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;

		GraphHarness()
		{
			const std::filesystem::path projectFile = CopyFeatureProject(CreateTemporaryDirectory("EditorAnimationGraph") / "Project");
			Run("project.open", { { "path", FileSystem::ToUTF8(projectFile) } });
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return RunCommandToCompletion(Context, Commands, name, parameters);
		}

		EditorCommandResult Fail(std::string_view name, const nlohmann::json& parameters)
		{
			EditorCommandResult result = CompleteCommand(Context, Commands.Execute(Context, name, parameters));
			CHECK_FALSE_MESSAGE(result.Success, name, " succeeded with ", parameters.dump());
			return result;
		}

		std::string ReadFile(std::string_view controller)
		{
			const std::optional<UUID> handle = UUIDFromJson(nlohmann::json(controller));
			REQUIRE(handle);
			// Edits save their files in the background: the file once they are written.
			Context.GetDocumentSaver().FinishAll();
			std::ifstream file(Context.GetAssetManager()->GetAbsolutePath(*handle), std::ios::binary);
			REQUIRE(file);
			return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
		}

		size_t GetHistory() { return Context.GetUndoStack().GetHistory().size(); }
	};

	nlohmann::json With(nlohmann::json parameters, std::string_view controller = c_ArmGraph)
	{
		parameters["controller"] = controller;
		return parameters;
	}

}

TEST_SUITE("Editor.AnimationGraph")
{
	TEST_CASE("Every animgraph command is registered with a schema from the registry that names the controller")
	{
		EditorCommandRegistry commands;
		const char* names[] = { "animgraph.create", "animgraph.addNode", "animgraph.removeNodes", "animgraph.setNodeProperties", "animgraph.connect",
			"animgraph.disconnect", "animgraph.moveNodes", "animgraph.addState", "animgraph.addTransition", "animgraph.setTransition",
			"animgraph.setEntryState", "animgraph.setParameters", "animgraph.setBoneMask", "animgraph.addComment", "animgraph.paste", "animgraph.info" };
		for (const char* name : names)
		{
			CAPTURE(name);
			const EditorCommand* command = commands.Find(name);
			REQUIRE(command != nullptr);
			CHECK(command->Parameters["type"] == "object");
			CHECK(command->Description.size() > 60);
			const std::string_view action = std::string_view(name).substr(std::string_view("animgraph.").size());
			if (AnimationGraphEdit::FindAction(action))
			{
				CHECK(command->Kind == EditorCommandKind::Edit);
				const nlohmann::json& required = command->Parameters["required"];
				CHECK(std::find(required.begin(), required.end(), "controller") != required.end());
			}
		}
		CHECK(commands.Find("animgraph.info")->Kind == EditorCommandKind::Query);
		CHECK(commands.Find("animgraph.info")->WaitsForAssets);
		const nlohmann::json types = commands.Find("animgraph.addNode")->Parameters["properties"]["type"]["enum"];
		CHECK(types.size() == AnimationNodeRegistry::GetProcessRegistry().GetAll().size());
		CHECK(std::find(types.begin(), types.end(), "ReferencePose") != types.end());
	}

	TEST_CASE("animgraph edits write the controller, replace the loaded one and record one undo step each")
	{
		GraphHarness harness;
		const std::string original = harness.ReadFile(c_ArmGraph);
		const size_t history = harness.GetHistory();
		const size_t nodeCount = harness.Run("animgraph.info", { { "controller", c_ArmGraph } })["nodeCount"].get<size_t>();

		const nlohmann::json added = harness.Run("animgraph.addNode", With({ { "type", "ReferencePose" }, { "name", "Bind" }, { "position", { 0, 120 } } }));
		CHECK(added["id"] == "ReferencePose");
		CHECK(added["compiles"] == true);
		CHECK(added["nodeCount"] == nodeCount + 1);
		CHECK(harness.GetHistory() == history + 1);
		CHECK(harness.Context.GetUndoStack().GetHistory().back().find("Add node 'Bind'") != std::string::npos);
		CHECK(harness.ReadFile(c_ArmGraph) != original);
		Ref<AnimationController> loaded = AssetManager::GetAsset<AnimationController>(*UUIDFromJson(nlohmann::json(c_ArmGraph)));
		REQUIRE(loaded);
		CHECK(loaded->GetGraphData()->FindNode("ReferencePose") != nullptr);
		CHECK_FALSE(harness.Context.IsSceneModified());

		// The new node takes over the result: the link from Clip is replaced.
		const nlohmann::json connected = harness.Run("animgraph.connect", With({ { "from", "ReferencePose" }, { "to", "$Result" }, { "pin", "Pose" } }));
		CHECK(connected["replaced"] == nlohmann::json::array({ { { "From", "Clip" }, { "To", "$Result" }, { "Pin", "Pose" } } }));
		CHECK(harness.GetHistory() == history + 2);

		harness.Run("edit.undo");
		harness.Run("edit.undo");
		CHECK(harness.ReadFile(c_ArmGraph) == original);
		CHECK(AssetManager::GetAsset<AnimationController>(*UUIDFromJson(nlohmann::json(c_ArmGraph)))->GetGraphData()->FindNode("ReferencePose") == nullptr);
		harness.Run("edit.redo");
		CHECK(harness.Run("animgraph.info", { { "controller", c_ArmGraph } })["nodeCount"] == nodeCount + 1);

		// An edit that changes nothing records nothing.
		const size_t settled = harness.GetHistory();
		const glm::vec2 rest = AssetManager::GetAsset<AnimationController>(*UUIDFromJson(nlohmann::json(c_ArmGraph)))->GetGraphData()->FindNode("Rest")->Position;
		harness.Run("animgraph.moveNodes", With({ { "positions", { { "Rest", { rest.x, rest.y } } } } }));
		CHECK(harness.GetHistory() == settled);
	}

	TEST_CASE("While the game plays, an animgraph edit is undone and redone at once: the loaded controller follows")
	{
		GraphHarness harness;
		const std::string original = harness.ReadFile(c_ArmGraph);
		harness.Run("play.start", { { "build", false } });
		REQUIRE(harness.Context.IsPlaying());
		harness.Run("animgraph.addNode", With({ { "type", "ReferencePose" }, { "name", "Bind" }, { "position", { 0, 120 } } }));
		const std::string edited = harness.ReadFile(c_ArmGraph);
		CHECK(edited != original);
		auto hasNode = []() { return AssetManager::GetAsset<AnimationController>(*UUIDFromJson(nlohmann::json(c_ArmGraph)))->GetGraphData()->FindNode("ReferencePose") != nullptr; };
		CHECK(hasNode());

		// The running game's animators play the loaded controller: undo and redo replace it while the game runs.
		CHECK(harness.Context.CanUndo());
		harness.Run("edit.undo");
		CHECK_FALSE(hasNode());
		CHECK(harness.ReadFile(c_ArmGraph) == original);
		CHECK(harness.Context.CanRedo());
		harness.Run("edit.redo");
		CHECK(hasNode());
		CHECK(harness.ReadFile(c_ArmGraph) == edited);
		CHECK_FALSE(harness.Context.IsSceneModified());
		harness.Run("play.stop");
	}

	TEST_CASE("animgraph.layout records one undo step that restores the file byte for byte, and none when nothing moves")
	{
		GraphHarness harness;
		// Out of place first, so that the layout moves it.
		harness.Run("animgraph.moveNodes", With({ { "positions", { { "Rest", { 4321, -987 } } } } }));
		const std::string moved = harness.ReadFile(c_ArmGraph);
		const size_t history = harness.GetHistory();

		const nlohmann::json tidied = harness.Run("animgraph.layout", With(nlohmann::json::object()));
		CHECK(tidied["positions"].contains("Rest"));
		CHECK(harness.GetHistory() == history + 1);
		CHECK(harness.Context.GetUndoStack().GetHistory().back().find("Tidy the graph") != std::string::npos);
		const std::string laidOut = harness.ReadFile(c_ArmGraph);
		CHECK(laidOut != moved);

		harness.Run("edit.undo");
		CHECK(harness.ReadFile(c_ArmGraph) == moved);
		harness.Run("edit.redo");
		CHECK(harness.ReadFile(c_ArmGraph) == laidOut);

		// Tidy again: nothing moves, nothing is recorded.
		harness.Run("animgraph.layout", With({ { "graph", "" } }));
		CHECK(harness.GetHistory() == history + 1);
		CHECK(harness.ReadFile(c_ArmGraph) == laidOut);
	}

	TEST_CASE("animgraph commands refuse invalid input without writing or recording anything")
	{
		GraphHarness harness;
		const std::string original = harness.ReadFile(c_ArmGraph);
		const size_t history = harness.GetHistory();
		auto refuse = [&](std::string_view name, const nlohmann::json& parameters, EditorCommandError kind = EditorCommandError::InvalidParameters)
		{
			CAPTURE(name);
			CAPTURE(parameters.dump());
			CHECK(harness.Fail(name, parameters).ErrorKind == kind);
		};
		refuse("animgraph.addNode", With({ { "type", "Test.Missing" } }));
		refuse("animgraph.addNode", With({ { "type", "ReferencePose" }, { "id", "Rest" } }));
		refuse("animgraph.addNode", With({ { "type", "ReferencePose" }, { "colour", "red" } }));
		refuse("animgraph.addNode", { { "type", "ReferencePose" } });
		refuse("animgraph.addNode", With({ { "type", "ReferencePose" } }, c_ArmController));
		refuse("animgraph.addNode", With({ { "type", "ReferencePose" } }, c_WaveClip));
		refuse("animgraph.connect", With({ { "from", "Rest" }, { "to", "$Result" }, { "pin", "Weight" } }));
		refuse("animgraph.connect", With({ { "from", "Rest" }, { "to", "Rest" }, { "pin", "Pose" } }));
		refuse("animgraph.disconnect", With({ { "to", "Rest" }, { "pin", "Pose" } }));
		refuse("animgraph.removeNodes", With({ { "nodes", { "Rest", "Missing" } } }));
		refuse("animgraph.setNodeProperties", With({ { "node", "Rest" }, { "dynamicInputs", 2 } }));
		refuse("animgraph.moveNodes", With({ { "positions", { { "Rest", { "x", 0 } } } } }));
		refuse("animgraph.addState", With({ { "machine", "Rest" }, { "name", "Idle" } }));
		refuse("animgraph.addTransition", With({ { "machine", "Rest" }, { "anyState", true }, { "to", "Idle" } }));
		refuse("animgraph.setTransition", With({ { "transition", "Missing" } }));
		refuse("animgraph.setEntryState", With({ { "state", "Missing" } }));
		refuse("animgraph.setParameters", With({ { "parameters", { { { "Name", "Speed" }, { "Type", "Colour" } } } } }));
		refuse("animgraph.setBoneMask", With({ { "name", "Missing" }, { "mask", nullptr } }));
		refuse("animgraph.addComment", With({ { "text", "x" }, { "graph", "Missing" } }));
		refuse("animgraph.renameBoneMask", With({ { "name", "Missing" }, { "newName", "Arm" } }));
		refuse("animgraph.setComment", With({ { "comment", "Note" } }));
		refuse("animgraph.info", { { "nodeType", "Test.Missing" } });
		refuse("animgraph.paste", With({ { "data", { { "Nodes", "x" } } } }));
		refuse("animgraph.info", nlohmann::json::object());
		refuse("animgraph.info", { { "controller", c_ArmGraph }, { "graph", "Missing" } });
		refuse("animgraph.create", { { "path", "Animations/Bad.stanimator" }, { "parameters", { { { "Name", "" }, { "Type", "Float" } } } } });
		CHECK(harness.ReadFile(c_ArmGraph) == original);
		CHECK(harness.GetHistory() == history);
		CHECK_FALSE(std::filesystem::exists(harness.Context.GetAssetManager()->GetAssetDirectory() / "Animations" / "Bad.stanimator"));
	}

	TEST_CASE("animgraph.create makes a graph controller that the other commands build")
	{
		GraphHarness harness;
		const nlohmann::json created = harness.Run("animgraph.create", { { "path", "Animations/Hero.stanimator" },
			{ "parameters", { { { "Name", "Speed" }, { "Type", "Float" }, { "Default", 1.0 } } } } });
		const std::string controller = created["controller"].get<std::string>();
		CHECK(created["compiles"] == false);
		CHECK(harness.Context.GetAssetManager()->GetMetadata(*UUIDFromJson(created["controller"]))->Type == AssetType::AnimationController);

		harness.Run("animgraph.addNode", With({ { "type", "ReferencePose" }, { "id", "Pose" } }, controller));
		CHECK(harness.Run("animgraph.connect", With({ { "from", "Pose" }, { "to", "$Result" }, { "pin", "Pose" } }, controller))["compiles"] == true);
		harness.Run("animgraph.setNodeProperties", With({ { "node", "Pose" }, { "name", "Rest pose" } }, controller));
		CHECK(harness.Run("animgraph.addComment", With({ { "text", "Start here" } }, controller))["id"] == "Comment");
		harness.Run("animgraph.setParameters", With({ { "parameters", { { { "Name", "Jump" }, { "Type", "Trigger" } } } } }, controller));
		harness.Run("animgraph.setBoneMask", With({ { "name", "Upper" }, { "mask", { { "Default", 0.0 } } } }, controller));
		harness.Run("animgraph.moveNodes", With({ { "positions", { { "$Result", { 400, 0 } }, { "Comment", { 0, -100 } } } } }, controller));

		const nlohmann::json info = harness.Run("animgraph.info", { { "controller", controller }, { "graph", "" } });
		CHECK(info["compiles"] == true);
		CHECK(info["document"]["Parameters"][0]["Name"] == "Jump");
		CHECK(info["document"]["BoneMasks"][0]["Name"] == "Upper");
		CHECK(info["graph"]["nodes"][0]["name"] == "Rest pose");
		CHECK(info["graph"]["results"][0]["from"] == "Pose");
		CHECK(info["graph"]["resultPosition"] == nlohmann::json({ 400.0, 0.0 }));
		CHECK(info["graph"]["comments"] == 1);

		// Copied nodes paste with new ids.
		Ref<AnimationController> loaded = AssetManager::GetAsset<AnimationController>(*UUIDFromJson(created["controller"]));
		REQUIRE(loaded);
		const std::vector<std::string> ids = { "Pose" };
		const nlohmann::json fragment = AnimationGraphEdit::Copy(*loaded->GetGraphData(), AnimationNodeRegistry::GetProcessRegistry(), 0, ids);
		CHECK(harness.Run("animgraph.paste", With({ { "data", fragment }, { "position", { 0, 200 } } }, controller))["ids"]["Pose"] == "Pose2");
		harness.Run("animgraph.removeNodes", With({ { "nodes", { "Pose2", "Comment" } } }, controller));
		harness.Run("animgraph.disconnect", With({ { "to", "$Result" }, { "pin", "Pose" } }, controller));
		CHECK(harness.Run("animgraph.info", { { "controller", controller } })["compiles"] == false);

		// A controller exists at the path already.
		CHECK(harness.Fail("animgraph.create", { { "path", "Animations/Hero.stanimator" } }).ErrorKind != EditorCommandError::None);
	}

	TEST_CASE("animgraph.info describes the graph and the registry's node types")
	{
		GraphHarness harness;
		const nlohmann::json info = harness.Run("animgraph.info", { { "controller", c_ArmGraph }, { "graph", "" }, { "nodeTypes", true } });
		CHECK(info["compiles"] == true);
		CHECK(info["problem"] == "");
		CHECK(info["graph"]["role"] == "Root");
		CHECK(info["graph"]["owner"] == "");
		CHECK(info["graph"]["nodes"][0]["id"] == "Rest");
		CHECK(info["graph"]["nodes"][0]["output"] == "Pose");
		CHECK(info["graph"]["results"][0]["pin"] == "Pose");
		CHECK(info["graph"]["results"][0]["from"] == "Clip");
		CHECK(info["document"]["Graph"]["Comments"][0]["Id"] == "Note");
		const nlohmann::json& types = info["nodeTypes"];
		const auto reference = std::find_if(types.begin(), types.end(), [](const nlohmann::json& type) { return type["name"] == "ReferencePose"; });
		REQUIRE(reference != types.end());
		CHECK((*reference)["output"] == "Pose");
		CHECK((*reference)["inputs"].empty());
		CHECK_FALSE((*reference)["category"].get<std::string>().empty());

		// Only the node types, without a controller.
		const nlohmann::json typesOnly = harness.Run("animgraph.info", { { "nodeTypes", true } });
		CHECK_FALSE(typesOnly.contains("controller"));
		CHECK(typesOnly["nodeTypes"] == types);
	}

	TEST_CASE("animgraph.renameBoneMask and setComment are one undo step each; animgraph.info describes one node type")
	{
		GraphHarness harness;
		const std::string original = harness.ReadFile(c_ArmGraph);
		const size_t history = harness.GetHistory();
		const nlohmann::json renamed = harness.Run("animgraph.renameBoneMask", With({ { "name", "Forearm" }, { "newName", "Lower arm" } }));
		CHECK(renamed["changedUses"] == 0);
		harness.Run("animgraph.setComment", With({ { "comment", "Note" }, { "text", "The arm" }, { "size", { 300, 80 } } }));
		CHECK(harness.GetHistory() == history + 2);
		CHECK(harness.Context.GetUndoStack().GetHistory()[history].find("Rename bone mask 'Forearm' to 'Lower arm'") != std::string::npos);
		const nlohmann::json document = harness.Run("animgraph.info", { { "controller", c_ArmGraph } })["document"];
		CHECK(document["BoneMasks"][0]["Name"] == "Lower arm");
		CHECK(document["Graph"]["Comments"][0]["Text"] == "The arm");
		harness.Run("edit.undo");
		harness.Run("edit.undo");
		CHECK(harness.ReadFile(c_ArmGraph) == original);

		const nlohmann::json type = harness.Run("animgraph.info", { { "nodeType", "ReferencePose" } });
		REQUIRE(type["nodeTypes"].size() == 1);
		CHECK(type["nodeTypes"][0]["name"] == "ReferencePose");
		CHECK(type["nodeTypes"][0]["output"] == "Pose");
	}
}
