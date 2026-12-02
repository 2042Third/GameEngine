#include <doctest/doctest.h>

#include "Animation/TestGraphNodes.h"

#include "Editor/AnimationGraphEdit.h"

#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// A document of the test registry's types with the root graph `graph` (its JSON form).
	AnimationGraphData MakeDocument(const nlohmann::json& graph = nlohmann::json::object())
	{
		const nlohmann::json content = { { "Parameters", { { { "Name", "Speed" }, { "Type", "Float" }, { "Default", 0.0 } } } },
			{ "BoneMasks", nlohmann::json::array() }, { "Graph", graph } };
		AnimationGraphProblem problem;
		std::optional<AnimationGraphData> data = AnimationGraphData::FromJson(content, GetTestNodeRegistry(), &problem);
		REQUIRE_MESSAGE(data.has_value(), problem.ToString());
		return std::move(*data);
	}

	// Applies an edit that must succeed, replacing the document; returns what it answered.
	nlohmann::json Edit(AnimationGraphData& data, std::string_view action, const nlohmann::json& parameters)
	{
		AnimationGraphEdit::Result result = AnimationGraphEdit::Apply(data, GetTestNodeRegistry(), action, parameters);
		REQUIRE_MESSAGE(result.Success, action, ": ", result.Error);
		REQUIRE(result.Data.has_value());
		CHECK_FALSE(result.Description.empty());
		data = std::move(*result.Data);
		return result.Value;
	}

	// Applies an edit that must fail: the reason (the document is a const reference, so nothing can change).
	std::string Refuse(const AnimationGraphData& data, std::string_view action, const nlohmann::json& parameters)
	{
		const AnimationGraphEdit::Result result = AnimationGraphEdit::Apply(data, GetTestNodeRegistry(), action, parameters);
		REQUIRE_FALSE_MESSAGE(result.Success, action, " succeeded with ", parameters.dump());
		CHECK(result.ErrorKind == EditorCommandError::InvalidParameters);
		CHECK_FALSE(result.Error.empty());
		CHECK_FALSE(result.Data.has_value());
		return result.Error;
	}

	nlohmann::json Content(const AnimationGraphData& data)
	{
		return data.ToJson(GetTestNodeRegistry());
	}

	nlohmann::json Links(const AnimationGraphData& data, uint32_t graph = 0)
	{
		nlohmann::json links = nlohmann::json::array();
		for (const AnimationGraphLink& link : data.Graphs[graph].Links)
			links.push_back({ { "From", link.From }, { "To", link.To }, { "Pin", link.Pin } });
		return links;
	}

	bool HasLink(const AnimationGraphData& data, std::string_view from, std::string_view to, std::string_view pin, uint32_t graph = 0)
	{
		const std::vector<AnimationGraphLink>& links = data.Graphs[graph].Links;
		return std::any_of(links.begin(), links.end(), [&](const AnimationGraphLink& link) { return link.From == from && link.To == to && link.Pin == pin; });
	}

	// Clock (pose), Offset (pose: Input, Amount), two constants (float) and an adder (float: A, B).
	AnimationGraphData MakeFlowDocument()
	{
		AnimationGraphData data = MakeDocument();
		Edit(data, "addNode", { { "type", "Test.Clock" }, { "id", "Clock" } });
		Edit(data, "addNode", { { "type", "Test.Offset" }, { "id", "Offset" }, { "position", { 300, 0 } } });
		Edit(data, "addNode", { { "type", "Test.ConstFloat" }, { "id", "One" } });
		Edit(data, "addNode", { { "type", "Test.ConstFloat" }, { "id", "Two" } });
		Edit(data, "addNode", { { "type", "Test.Add" }, { "id", "Sum" } });
		return data;
	}

}

TEST_SUITE("Editor.AnimationGraphEdit")
{
	TEST_CASE("Every action has a schema naming its parameters, with the registry's node types")
	{
		const AnimationNodeRegistry& registry = GetTestNodeRegistry();
		CHECK(AnimationGraphEdit::GetActions().size() == 14);
		for (const AnimationGraphEdit::Action& action : AnimationGraphEdit::GetActions())
		{
			CAPTURE(action.Name);
			CHECK(AnimationGraphEdit::FindAction(action.Name) == &action);
			const nlohmann::json schema = AnimationGraphEdit::GetParameterSchema(action.Name, registry);
			CHECK(schema["type"] == "object");
			CHECK(schema["additionalProperties"] == false);
			CHECK_FALSE(schema["properties"].empty());
			CHECK(std::string(action.Description).size() > 40);
		}
		CHECK(AnimationGraphEdit::FindAction("explode") == nullptr);
		CHECK(AnimationGraphEdit::GetParameterSchema("explode", registry).is_null());
		const nlohmann::json types = AnimationGraphEdit::GetParameterSchema("addNode", registry)["properties"]["type"]["enum"];
		CHECK(std::find(types.begin(), types.end(), "Test.StateMachine") != types.end());
		CHECK(std::find(types.begin(), types.end(), "ReferencePose") != types.end());
		CHECK(types.size() == registry.GetAll().size());
	}

	TEST_CASE("addNode makes ids from the type and refuses unknown types, taken ids and unknown parameters")
	{
		AnimationGraphData data = MakeDocument();
		CHECK(Edit(data, "addNode", { { "type", "Test.ConstFloat" }, { "position", { 40, -20 } }, { "properties", { { "Value", 2.5 } } } })["id"]
			== "Test_ConstFloat");
		CHECK(Edit(data, "addNode", { { "type", "Test.ConstFloat" }, { "name", "Second" } })["id"] == "Test_ConstFloat2");
		CHECK(Edit(data, "addNode", { { "type", "Test.Blend" }, { "id", "Blend" }, { "dynamicInputs", 3 } })["id"] == "Blend");
		const nlohmann::json nodes = Content(data)["Graph"]["Nodes"];
		REQUIRE(nodes.size() == 3);
		CHECK(nodes[0]["Position"] == nlohmann::json({ 40.0, -20.0 }));
		CHECK(nodes[0]["Properties"]["Value"].get<double>() == doctest::Approx(2.5));
		CHECK(nodes[1]["Name"] == "Second");
		CHECK(data.FindNode("Blend")->DynamicInputs == 3);

		Refuse(data, "addNode", { { "type", "Test.Missing" } });
		Refuse(data, "addNode", { { "type", "Test.ConstFloat" }, { "id", "Blend" } });
		Refuse(data, "addNode", { { "type", "Test.ConstFloat" }, { "id", "bad id" } });
		Refuse(data, "addNode", { { "type", "Test.ConstFloat" }, { "color", "red" } });
		Refuse(data, "addNode", { { "position", { 0, 0 } } });
		Refuse(data, "addNode", { { "type", "Test.ConstFloat" }, { "dynamicInputs", 2 } });
		Refuse(data, "addNode", { { "type", "Test.Blend" }, { "dynamicInputs", 9 } });
		Refuse(data, "addNode", { { "type", "Test.ConstFloat" }, { "properties", { { "Value", "high" } } } });
		Refuse(data, "addNode", { { "type", "Test.ConstFloat" }, { "position", { 0, "up" } } });
		Refuse(data, "addNode", { { "type", "Test.ConstFloat" }, { "graph", "NoState" } });
		CHECK(Refuse(data, "explode", nlohmann::json::object()).find("explode") != std::string::npos);
		CHECK(data.GetNodeCount() == 3);
	}

	TEST_CASE("connect follows Esoterica's rules: same types, no self links, no cycles, an input takes one link, a pose output feeds one input")
	{
		AnimationGraphData data = MakeFlowDocument();
		// A float output cannot feed a pose input, and a node does not link to itself.
		CHECK(Refuse(data, "connect", { { "from", "One" }, { "to", "Offset" }, { "pin", "Input" } }).find("Float") != std::string::npos);
		Refuse(data, "connect", { { "from", "Sum" }, { "to", "Sum" }, { "pin", "A" } });
		Refuse(data, "connect", { { "from", "Clock" }, { "to", "Offset" }, { "pin", "Missing" } });
		Refuse(data, "connect", { { "from", "Missing" }, { "to", "Offset" }, { "pin", "Input" } });
		Refuse(data, "connect", { { "from", "One" }, { "to", "$Result" }, { "pin", "Pose" } });
		Refuse(data, "connect", { { "from", "Clock" }, { "to", "$Result" }, { "pin", "Weight" } });

		Edit(data, "connect", { { "from", "Clock" }, { "to", "Offset" }, { "pin", "Input" } });
		Edit(data, "connect", { { "from", "One" }, { "to", "Sum" }, { "pin", "A" } });
		Edit(data, "connect", { { "from", "Sum" }, { "to", "Offset" }, { "pin", "Amount" } });
		// A float output feeds many inputs.
		Edit(data, "connect", { { "from", "One" }, { "to", "Sum" }, { "pin", "B" } });
		CHECK(HasLink(data, "One", "Sum", "A"));
		CHECK(HasLink(data, "One", "Sum", "B"));
		// The input's link is replaced.
		const nlohmann::json replaced = Edit(data, "connect", { { "from", "Two" }, { "to", "Sum" }, { "pin", "B" } })["replaced"];
		CHECK(replaced == nlohmann::json::array({ { { "From", "One" }, { "To", "Sum" }, { "Pin", "B" } } }));
		CHECK(HasLink(data, "Two", "Sum", "B"));
		CHECK_FALSE(HasLink(data, "One", "Sum", "B"));

		// A pose output moves from the input it fed.
		Edit(data, "connect", { { "from", "Offset" }, { "to", "$Result" }, { "pin", "Pose" } });
		const nlohmann::json moved = Edit(data, "connect", { { "from", "Clock" }, { "to", "$Result" }, { "pin", "Pose" } })["replaced"];
		CHECK(moved.size() == 2);
		CHECK(HasLink(data, "Clock", "$Result", "Pose"));
		CHECK_FALSE(HasLink(data, "Clock", "Offset", "Input"));
		CHECK_FALSE(HasLink(data, "Offset", "$Result", "Pose"));

		// Cycles: Offset's Amount is fed by Sum; Sum fed by Offset would close one (with a second adder to type-match).
		Edit(data, "addNode", { { "type", "Test.Add" }, { "id", "Sum2" } });
		Edit(data, "connect", { { "from", "Sum" }, { "to", "Sum2" }, { "pin", "A" } });
		CHECK(Refuse(data, "connect", { { "from", "Sum2" }, { "to", "Sum" }, { "pin", "A" } }).find("cycle") != std::string::npos);
		CHECK(AnimationGraphEdit::CheckLink(data, GetTestNodeRegistry(), 0, "Sum2", "Sum", "A").has_value());
		CHECK_FALSE(AnimationGraphEdit::CheckLink(data, GetTestNodeRegistry(), 0, "Two", "Sum2", "B").has_value());

		// The same link again changes nothing.
		const nlohmann::json before = Links(data);
		CHECK(Edit(data, "connect", { { "from", "Two" }, { "to", "Sum" }, { "pin", "B" } })["replaced"].empty());
		CHECK(Links(data) == before);
	}

	TEST_CASE("disconnect removes the link into an input or a result, and refuses inputs without one")
	{
		AnimationGraphData data = MakeFlowDocument();
		Edit(data, "connect", { { "from", "Clock" }, { "to", "Offset" }, { "pin", "Input" } });
		Edit(data, "connect", { { "from", "Offset" }, { "to", "$Result" }, { "pin", "Pose" } });
		CHECK(Edit(data, "disconnect", { { "to", "Offset" }, { "pin", "Input" } })["removed"].size() == 1);
		Edit(data, "disconnect", { { "to", "$Result" }, { "pin", "Pose" } });
		CHECK(data.Graphs[0].Links.empty());
		Refuse(data, "disconnect", { { "to", "Offset" }, { "pin", "Input" } });
		Refuse(data, "disconnect", { { "to", "Missing" }, { "pin", "Input" } });
		Refuse(data, "disconnect", { { "to", "$Result" }, { "pin", "Pose" }, { "graph", "NoState" } });
	}

	TEST_CASE("removeNodes takes the nodes' links with them and refuses lists naming what does not exist")
	{
		AnimationGraphData data = MakeFlowDocument();
		Edit(data, "connect", { { "from", "Clock" }, { "to", "Offset" }, { "pin", "Input" } });
		Edit(data, "connect", { { "from", "Offset" }, { "to", "$Result" }, { "pin", "Pose" } });
		Edit(data, "connect", { { "from", "One" }, { "to", "Sum" }, { "pin", "A" } });
		Edit(data, "addComment", { { "text", "Look here" }, { "id", "Note" } });

		Refuse(data, "removeNodes", { { "nodes", { "Offset", "Missing" } } });
		Refuse(data, "removeNodes", { { "nodes", nlohmann::json::array() } });
		CHECK(data.GetNodeCount() == 5);

		CHECK(Edit(data, "removeNodes", { { "nodes", { "Offset", "Note" } } })["removed"] == nlohmann::json({ "Offset", "Note" }));
		CHECK(data.FindNode("Offset") == nullptr);
		CHECK(data.Graphs[0].Comments.empty());
		CHECK(Links(data) == nlohmann::json::array({ { { "From", "One" }, { "To", "Sum" }, { "Pin", "A" } } }));
	}

	TEST_CASE("setNodeProperties merges properties, renames, and drops the links of dynamic inputs it removes")
	{
		AnimationGraphData data = MakeFlowDocument();
		Edit(data, "addNode", { { "type", "Test.Blend" }, { "id", "Blend" }, { "dynamicInputs", 4 } });
		Edit(data, "connect", { { "from", "Clock" }, { "to", "Blend" }, { "pin", "Source0" } });
		Edit(data, "connect", { { "from", "Offset" }, { "to", "Blend" }, { "pin", "Source3" } });

		Edit(data, "setNodeProperties", { { "node", "Offset" }, { "name", "Lift" }, { "properties", { { "Distance", 1.5 } } } });
		Edit(data, "setNodeProperties", { { "node", "Offset" }, { "properties", { { "Enabled", false } } } });
		const nlohmann::json offset = Content(data)["Graph"]["Nodes"][1];
		CHECK(offset["Name"] == "Lift");
		CHECK(offset["Properties"]["Distance"].get<double>() == doctest::Approx(1.5));
		CHECK(offset["Properties"]["Enabled"] == false);

		Edit(data, "setNodeProperties", { { "node", "Blend" }, { "dynamicInputs", 2 } });
		CHECK(data.FindNode("Blend")->DynamicInputs == 2);
		CHECK(HasLink(data, "Clock", "Blend", "Source0"));
		CHECK_FALSE(HasLink(data, "Offset", "Blend", "Source3"));

		Refuse(data, "setNodeProperties", { { "node", "Blend" }, { "dynamicInputs", 1 } });
		Refuse(data, "setNodeProperties", { { "node", "Offset" }, { "dynamicInputs", 2 } });
		Refuse(data, "setNodeProperties", { { "node", "Offset" }, { "properties", { { "Distance", "far" } } } });
		Refuse(data, "setNodeProperties", { { "node", "Missing" }, { "name", "X" } });
	}

	TEST_CASE("moveNodes moves nodes, comments and a graph's results; addComment adds a box")
	{
		AnimationGraphData data = MakeFlowDocument();
		CHECK(Edit(data, "addComment", { { "text", "Locomotion" }, { "position", { 10, 10 } }, { "size", { 300, 200 } } })["id"] == "Comment");
		Edit(data, "moveNodes", { { "positions", { { "Clock", { -50, 25 } }, { "Comment", { 5, 6 } }, { "$Result", { 700, 0 } } } } });
		CHECK(data.FindNode("Clock")->Position == glm::vec2(-50.0f, 25.0f));
		CHECK(data.Graphs[0].Comments[0].Position == glm::vec2(5.0f, 6.0f));
		CHECK(data.Graphs[0].Comments[0].Size == glm::vec2(300.0f, 200.0f));
		CHECK(data.Graphs[0].ResultPosition == glm::vec2(700.0f, 0.0f));
		Refuse(data, "moveNodes", { { "positions", { { "Missing", { 0, 0 } } } } });
		Refuse(data, "moveNodes", { { "positions", { { "Clock", { 0, 1e12 } } } } });
		Refuse(data, "moveNodes", { { "positions", nlohmann::json::object() } });
		Refuse(data, "addComment", { { "text", "Bad" }, { "size", { -1, 5 } } });
	}

	TEST_CASE("State machines: states, transitions by Esoterica's rules, entry states, and the graphs they own")
	{
		AnimationGraphData data = MakeDocument();
		const nlohmann::json machine = Edit(data, "addNode", { { "type", "Test.StateMachine" }, { "id", "Locomotion" } });
		CHECK(machine["entryState"] == "State");
		CHECK(Edit(data, "addState", { { "machine", "Locomotion" }, { "name", "Run" }, { "position", { 200, 0 } }, { "properties", { { "Speed", 2.0 } } } })["id"]
			== "Run");
		CHECK(Edit(data, "addState", { { "machine", "Locomotion" }, { "name", "Jump" }, { "id", "Jump" } })["id"] == "Jump");
		CHECK(Edit(data, "addTransition", { { "machine", "Locomotion" }, { "from", "State" }, { "to", "Run" } })["id"] == "StateToRun");
		CHECK(Edit(data, "addTransition", { { "machine", "Locomotion" }, { "anyState", true }, { "to", "Jump" }, { "properties", { { "Duration", 0.5 } } } })["id"]
			== "AnyToJump");

		// None to the state it leaves, one per pair, and the ends must be states of the machine.
		Refuse(data, "addTransition", { { "machine", "Locomotion" }, { "from", "Run" }, { "to", "Run" } });
		Refuse(data, "addTransition", { { "machine", "Locomotion" }, { "from", "State" }, { "to", "Run" } });
		Refuse(data, "addTransition", { { "machine", "Locomotion" }, { "anyState", true }, { "to", "Jump" } });
		Refuse(data, "addTransition", { { "machine", "Locomotion" }, { "from", "State" }, { "anyState", true }, { "to", "Jump" } });
		Refuse(data, "addTransition", { { "machine", "Locomotion" }, { "to", "Jump" } });
		Refuse(data, "addTransition", { { "machine", "Locomotion" }, { "from", "Nowhere" }, { "to", "Jump" } });
		Refuse(data, "addState", { { "machine", "Missing" }, { "name", "Walk" } });
		Refuse(data, "addState", { { "machine", "Locomotion" }, { "name", "Walk" }, { "id", "Run" } });

		Edit(data, "setTransition", { { "transition", "StateToRun" }, { "from", "Jump" }, { "properties", { { "Blend", false } } } });
		Refuse(data, "setTransition", { { "transition", "StateToRun" }, { "to", "Jump" } });
		Refuse(data, "setTransition", { { "transition", "Missing" }, { "to", "Jump" } });
		Edit(data, "setEntryState", { { "state", "Run" } });
		Refuse(data, "setEntryState", { { "state", "Missing" } });

		const AnimationStateMachine& stateMachine = data.StateMachines[0];
		REQUIRE(stateMachine.States.size() == 3);
		CHECK(stateMachine.EntryState == "Run");
		REQUIRE(stateMachine.Transitions.size() == 2);
		CHECK(stateMachine.Transitions[0].From == "Jump");

		// A state's graph is addressed by the state's id: nodes there link to its results, never across graphs.
		const std::optional<uint32_t> runGraph = AnimationGraphEdit::FindGraph(data, "Run");
		REQUIRE(runGraph.has_value());
		CHECK(AnimationGraphEdit::GetGraphOwner(data, *runGraph) == "Run");
		CHECK(AnimationGraphEdit::GetGraphResults(data, GetTestNodeRegistry(), *runGraph).size() == 2);
		Edit(data, "addNode", { { "type", "Test.Clock" }, { "id", "RunClock" }, { "graph", "Run" } });
		Edit(data, "connect", { { "from", "RunClock" }, { "to", "$Result" }, { "pin", "Pose" } });
		CHECK(HasLink(data, "RunClock", "$Result", "Pose", *runGraph));
		Edit(data, "addNode", { { "type", "Test.Clock" }, { "id", "RootClock" } });
		CHECK(Refuse(data, "connect", { { "from", "RootClock" }, { "to", "RunClock" }, { "pin", "Input" } }).find("graph") != std::string::npos);
		const std::optional<uint32_t> transitionGraph = AnimationGraphEdit::FindGraph(data, "AnyToJump");
		REQUIRE(transitionGraph.has_value());
		CHECK(AnimationGraphEdit::GetGraphResults(data, GetTestNodeRegistry(), *transitionGraph)[0].Name == "Condition");
		Edit(data, "addNode", { { "type", "Test.Bool" }, { "id", "Always" }, { "graph", "AnyToJump" }, { "properties", { { "Value", true } } } });
		Edit(data, "connect", { { "from", "Always" }, { "to", "$Result" }, { "pin", "Condition" } });
		Edit(data, "moveNodes", { { "graph", "AnyToJump" }, { "positions", { { "$Result", { 90, 0 } } } } });
		CHECK(data.Graphs[*transitionGraph].ResultPosition == glm::vec2(90.0f, 0.0f));

		// Removing the entry state takes its transitions and its graph, and the machine enters its first remaining state.
		Edit(data, "removeNodes", { { "nodes", { "Run" } } });
		REQUIRE(data.StateMachines[0].States.size() == 2);
		CHECK(data.StateMachines[0].EntryState == "State");
		CHECK(data.StateMachines[0].Transitions.size() == 1);
		CHECK(data.FindNode("RunClock") == nullptr);
		CHECK_FALSE(AnimationGraphEdit::FindGraph(data, "Run").has_value());
		Edit(data, "removeNodes", { { "nodes", { "AnyToJump" } } });
		CHECK(data.StateMachines[0].Transitions.empty());
		CHECK(data.FindNode("Always") == nullptr);
		// A machine keeps at least one state.
		Edit(data, "removeNodes", { { "nodes", { "Jump" } } });
		Refuse(data, "removeNodes", { { "nodes", { "State" } } });
		// Removing the machine takes everything it holds.
		Edit(data, "removeNodes", { { "nodes", { "Locomotion" } } });
		CHECK(data.StateMachines.empty());
		CHECK(data.Graphs.size() == 1);
		Refuse(data, "addState", { { "machine", "RootClock" }, { "name", "Walk" } });
	}

	TEST_CASE("setParameters replaces the parameters and setBoneMask adds, replaces and removes masks")
	{
		AnimationGraphData data = MakeDocument();
		Edit(data, "setParameters", { { "parameters", { { { "Name", "Speed" }, { "Type", "Float" }, { "Default", 1.0 } }, { { "Name", "Jump" }, { "Type", "Trigger" } } } } });
		REQUIRE(data.Parameters.size() == 2);
		CHECK(data.Parameters[1].Name == "Jump");
		Refuse(data, "setParameters", { { "parameters", { { { "Name", "Speed" }, { "Type", "Sound" } } } } });
		Refuse(data, "setParameters", { { "parameters", { { { "Name", "Twin" }, { "Type", "Float" } }, { { "Name", "Twin" }, { "Type", "Bool" } } } } });

		Edit(data, "setBoneMask", { { "name", "Upper" }, { "mask", { { "Default", 0.0 }, { "Weights", { { { "Joint", "Spine" }, { "Weight", 1.0 } } } } } } });
		Edit(data, "setBoneMask", { { "name", "Upper" }, { "mask", { { "Default", 0.5 } } } });
		REQUIRE(data.BoneMasks.size() == 1);
		CHECK(data.BoneMasks[0].DefaultWeight == doctest::Approx(0.5f));
		Refuse(data, "setBoneMask", { { "name", "Upper" }, { "mask", { { "Name", "Other" } } } });
		Refuse(data, "setBoneMask", { { "name", "Lower" }, { "mask", nullptr } });
		Refuse(data, "setBoneMask", { { "name", "Upper" } });
		Edit(data, "setBoneMask", { { "name", "Upper" }, { "mask", nullptr } });
		CHECK(data.BoneMasks.empty());
	}

	TEST_CASE("Copy takes nodes with the links among them; paste gives everything new ids and lands at the position")
	{
		AnimationGraphData data = MakeFlowDocument();
		Edit(data, "moveNodes", { { "positions", { { "Clock", { 100, 100 } }, { "Offset", { 300, 140 } } } } });
		Edit(data, "connect", { { "from", "Clock" }, { "to", "Offset" }, { "pin", "Input" } });
		Edit(data, "connect", { { "from", "Sum" }, { "to", "Offset" }, { "pin", "Amount" } });
		Edit(data, "addNode", { { "type", "Test.StateMachine" }, { "id", "Machine" }, { "position", { 150, 120 } } });
		Edit(data, "addTransition", { { "machine", "Machine" }, { "anyState", true }, { "to", "State" } });

		const std::vector<std::string> ids = { "Clock", "Offset", "Machine", "Missing" };
		const nlohmann::json fragment = AnimationGraphEdit::Copy(data, GetTestNodeRegistry(), 0, ids);
		CHECK(fragment["Nodes"].size() == 3);
		// Sum is not copied, so its link into Offset is left out.
		CHECK(fragment["Links"] == nlohmann::json::array({ { { "From", "Clock" }, { "To", "Offset" }, { "Pin", "Input" } } }));

		const nlohmann::json pasted = Edit(data, "paste", { { "data", fragment }, { "position", { 1000, 1000 } } })["ids"];
		CHECK(pasted["Clock"] == "Clock2");
		CHECK(pasted["Offset"] == "Offset2");
		CHECK(pasted["Machine"] == "Machine2");
		CHECK(pasted["State"] == "State2");
		CHECK(pasted["AnyToState"] == "AnyToState2");
		CHECK(HasLink(data, "Clock2", "Offset2", "Input"));
		CHECK(data.FindNode("Clock2")->Position == glm::vec2(1000.0f, 1000.0f));
		CHECK(data.FindNode("Offset2")->Position == glm::vec2(1200.0f, 1040.0f));
		CHECK(data.StateMachines.size() == 2);
		CHECK(data.StateMachines[1].EntryState == "State2");

		// Links into nodes that are not pasted are left out; malformed data is refused.
		nlohmann::json dangling = fragment;
		dangling["Links"].push_back({ { "From", "Clock" }, { "To", "Sum" }, { "Pin", "A" } });
		Edit(data, "paste", { { "data", dangling } });
		CHECK(data.Graphs[0].Links.size() == 4);
		Refuse(data, "paste", { { "data", nlohmann::json::object() } });
		Refuse(data, "paste", { { "data", { { "Nodes", "many" } } } });
		Refuse(data, "paste", { { "data", { { "Wires", nlohmann::json::array() } } } });
		Refuse(data, "paste", { { "data", { { "Nodes", { { { "Id", "A" }, { "Type", "Test.Missing" } } } } } } });
		Refuse(data, "paste", { { "data", { { "Nodes", { { { "Id", "A" }, { "Type", "Test.Bool" } }, { { "Id", "A" }, { "Type", "Test.Bool" } } } } } } });
	}

	TEST_CASE("MakeUniqueId replaces what ids may not hold and numbers taken ids")
	{
		AnimationGraphData data = MakeFlowDocument();
		CHECK(AnimationGraphEdit::MakeUniqueId(data, "Walk") == "Walk");
		CHECK(AnimationGraphEdit::MakeUniqueId(data, "Clock") == "Clock2");
		CHECK(AnimationGraphEdit::MakeUniqueId(data, "Run fast!") == "Run_fast_");
		CHECK(AnimationGraphEdit::MakeUniqueId(data, "") == "Node");
		CHECK(AnimationGraphEdit::MakeUniqueId(data, std::string(200, 'x')).size() <= AnimationGraphData::c_MaxIdLength);
	}
}
