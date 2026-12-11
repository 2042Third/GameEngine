#include <doctest/doctest.h>

#include "Animation/TestGraphNodes.h"

#include "Editor/AnimationGraphEdit.h"

#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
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


	// The test registry's Test.Parameter, and copies of Test.Layers and Test.StateMachine that name parameters in every place
	// a property can: Ref.Layers in its dynamic inputs' properties and its list's fields, Ref.Machine in its states' properties
	// and its transitions' lists.
	const AnimationNodeRegistry& GetReferenceRegistry()
	{
		static AnimationNodeRegistry s_Registry;
		static const bool s_Registered = []()
		{
			const AnimationNodeRegistry& tests = GetTestNodeRegistry();
			AnimationNodeDescriptor parameter = *tests.Find("Test.Parameter");
			AnimationNodeDescriptor layers = *tests.Find("Test.Layers");
			layers.Name = "Ref.Layers";
			layers.DynamicInputs->Properties.push_back(AnimationNodeProperty::Parameter("WeightParameter", GraphParameterTypeBit(GraphParameterType::Float), true,
				"A weight parameter"));
			layers.Lists[0].Fields.push_back(AnimationNodeProperty::Parameter("Parameter", c_AnyGraphParameterType, true, "A parameter"));
			AnimationNodeDescriptor machine = *tests.Find("Test.StateMachine");
			machine.Name = "Ref.Machine";
			machine.StateProperties.push_back(AnimationNodeProperty::Parameter("SpeedParameter", GraphParameterTypeBit(GraphParameterType::Float), true, "A speed"));
			machine.TransitionLists.push_back(AnimationNodeListDescriptor { "Conditions", "", "Conditions",
				{ AnimationNodeProperty::Parameter("Parameter", GraphParameterTypeBit(GraphParameterType::Bool), true, "A condition") }, 4 });
			std::string error;
			for (AnimationNodeDescriptor* descriptor : { &parameter, &layers, &machine })
			{
				if (!s_Registry.Register(*descriptor, &error))
					FAIL(error);
			}
			return true;
		}();
		(void)s_Registered;
		return s_Registry;
	}

	nlohmann::json EditWith(const AnimationNodeRegistry& registry, AnimationGraphData& data, std::string_view action, const nlohmann::json& parameters)
	{
		AnimationGraphEdit::Result result = AnimationGraphEdit::Apply(data, registry, action, parameters);
		REQUIRE_MESSAGE(result.Success, action, ": ", result.Error);
		data = std::move(*result.Data);
		return result.Value;
	}

	std::string RefuseWith(const AnimationNodeRegistry& registry, const AnimationGraphData& data, std::string_view action, const nlohmann::json& parameters)
	{
		const AnimationGraphEdit::Result result = AnimationGraphEdit::Apply(data, registry, action, parameters);
		REQUIRE_FALSE_MESSAGE(result.Success, action, " succeeded with ", parameters.dump());
		CHECK_FALSE(result.Data.has_value());
		return result.Error;
	}

	// The parameters Speed (Float) and Fast (Bool), named by: Param (a Test.Parameter: needs one), Layers' input Layer0 and
	// its event 0, the state State of Machine and the transition from State to Run.
	AnimationGraphData MakeReferenceDocument()
	{
		const AnimationNodeRegistry& registry = GetReferenceRegistry();
		const nlohmann::json content = { { "Parameters", { { { "Name", "Speed" }, { "Type", "Float" } }, { { "Name", "Fast" }, { "Type", "Bool" } } } },
			{ "BoneMasks", nlohmann::json::array() }, { "Graph", nlohmann::json::object() } };
		AnimationGraphProblem problem;
		std::optional<AnimationGraphData> data = AnimationGraphData::FromJson(content, registry, &problem);
		REQUIRE_MESSAGE(data.has_value(), problem.ToString());
		EditWith(registry, *data, "addNode", { { "type", "Test.Parameter" }, { "id", "Param" }, { "properties", { { "Parameter", "Speed" } } } });
		EditWith(registry, *data, "addNode", { { "type", "Ref.Layers" }, { "id", "Layers" }, { "dynamicInputs", nlohmann::json::array({ { { "WeightParameter", "Speed" } } }) },
			{ "properties", { { "Events", nlohmann::json::array({ { { "ID", "Step" }, { "Time", 0.5 }, { "Parameter", "Speed" } } }) } } } });
		EditWith(registry, *data, "addNode", { { "type", "Ref.Machine" }, { "id", "Machine" } });
		EditWith(registry, *data, "setNodeProperties", { { "node", "State" }, { "properties", { { "SpeedParameter", "Speed" } } } });
		EditWith(registry, *data, "addState", { { "machine", "Machine" }, { "name", "Run" }, { "id", "Run" } });
		EditWith(registry, *data, "addTransition", { { "machine", "Machine" }, { "from", "State" }, { "to", "Run" }, { "id", "ToRun" },
			{ "properties", { { "Conditions", nlohmann::json::array({ { { "Parameter", "Fast" } } }) } } } });
		return std::move(*data);
	}

	// The names the reference document's properties hold, in the order MakeReferenceDocument lists them.
	std::vector<std::string> GetReferenceNames(const AnimationGraphData& data)
	{
		const AnimationGraphNode* param = data.FindNode("Param");
		const AnimationGraphNode* layers = data.FindNode("Layers");
		REQUIRE(param != nullptr);
		REQUIRE(layers != nullptr);
		REQUIRE(data.StateMachines.size() == 1);
		const AnimationStateMachine& machine = data.StateMachines[0];
		REQUIRE(machine.States[0].Id == "State");
		REQUIRE(machine.Transitions.size() == 1);
		// Ref.Layers' input properties: Weight, Joint, WeightParameter; its event fields: ID, Time, Parameter.
		return { std::get<std::string>(param->Properties[0]), std::get<std::string>(layers->DynamicInputProperties[0][2]),
			std::get<std::string>(layers->Lists[0].Items[0][2]), std::get<std::string>(machine.States[0].Properties[1]),
			std::get<std::string>(machine.Transitions[0].Lists[0].Items[0][0]) };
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
		CHECK(AnimationGraphEdit::GetActions().size() == 17);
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

	TEST_CASE("A pasted node's link into the graph's result comes along and replaces the result's link")
	{
		AnimationGraphData data = MakeFlowDocument();
		Edit(data, "connect", { { "from", "Clock" }, { "to", "$Result" }, { "pin", "Pose" } });
		const nlohmann::json fragment = { { "Nodes", { { { "Id", "Clock" }, { "Type", "Test.Clock" }, { "Position", { 0, 0 } } } } },
			{ "Links", { { { "From", "Clock" }, { "To", "$Result" }, { "Pin", "Pose" } } } } };
		const nlohmann::json pasted = Edit(data, "paste", { { "data", fragment } })["ids"];
		CHECK(pasted["Clock"] == "Clock2");
		CHECK(HasLink(data, "Clock2", "$Result", "Pose"));
		CHECK_FALSE(HasLink(data, "Clock", "$Result", "Pose"));
		const std::vector<AnimationGraphLink>& links = data.Graphs[0].Links;
		CHECK(std::count_if(links.begin(), links.end(), [](const AnimationGraphLink& link) { return link.To == "$Result"; }) == 1);
		// A link into the result from a node that is not pasted is still left out.
		const nlohmann::json foreign = { { "Nodes", { { { "Id", "Other" }, { "Type", "Test.Clock" }, { "Position", { 0, 0 } } } } },
			{ "Links", { { { "From", "Clock" }, { "To", "$Result" }, { "Pin", "Pose" } } } } };
		Edit(data, "paste", { { "data", foreign } });
		CHECK(HasLink(data, "Clock2", "$Result", "Pose"));
		CHECK_FALSE(HasLink(data, "Clock", "$Result", "Pose"));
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

	TEST_CASE("FindReferences finds the properties naming a parameter in nodes, dynamic inputs, lists, states and transitions")
	{
		const AnimationNodeRegistry& registry = GetReferenceRegistry();
		const AnimationGraphData data = MakeReferenceDocument();
		CHECK(GetReferenceNames(data) == std::vector<std::string> { "Speed", "Speed", "Speed", "Speed", "Fast" });

		const std::vector<AnimationGraphEdit::Reference> speed = AnimationGraphEdit::FindReferences(data, registry, AnimationPropertyRole::Parameter, "Speed");
		REQUIRE(speed.size() == 4);
		CHECK(speed[0].Owner == "Param");
		CHECK(speed[0].Property == "Parameter");
		CHECK(speed[0].Required);
		CHECK(speed[1].Owner == "Layers");
		CHECK(speed[1].Property == "Layer0/WeightParameter");
		CHECK_FALSE(speed[1].Required);
		CHECK(speed[2].Property == "Events/0/Parameter");
		CHECK(speed[3].Owner == "State");
		CHECK(speed[3].Property == "SpeedParameter");
		const std::vector<AnimationGraphEdit::Reference> fast = AnimationGraphEdit::FindReferences(data, registry, AnimationPropertyRole::Parameter, "Fast");
		REQUIRE(fast.size() == 1);
		CHECK(fast[0].Owner == "ToRun");
		CHECK(fast[0].Property == "Conditions/0/Parameter");
		CHECK(AnimationGraphEdit::FindReferences(data, registry, AnimationPropertyRole::Parameter, "Missing").empty());
		CHECK(AnimationGraphEdit::FindReferences(data, registry, AnimationPropertyRole::BoneMask, "Speed").empty());
	}

	TEST_CASE("setParameters with renamed renames the properties naming a parameter, and clearUses clears those of parameters that go")
	{
		const AnimationNodeRegistry& registry = GetReferenceRegistry();
		AnimationGraphData data = MakeReferenceDocument();
		const nlohmann::json velocity = { { "Name", "Velocity" }, { "Type", "Float" } };
		const nlohmann::json fast = { { "Name", "Fast" }, { "Type", "Bool" } };
		const nlohmann::json running = { { "Name", "Running" }, { "Type", "Bool" } };
		const nlohmann::json other = { { "Name", "Other" }, { "Type", "Float" } };

		// Without renamed, the properties would name a parameter that went: refused, as before.
		RefuseWith(registry, data, "setParameters", { { "parameters", { velocity, fast } } });
		// renamed names parameters the graph has and the new list holds.
		CHECK(RefuseWith(registry, data, "setParameters", { { "parameters", { velocity, fast } }, { "renamed", { { "Slow", "Velocity" } } } }).find("'Slow'")
			!= std::string::npos);
		CHECK(RefuseWith(registry, data, "setParameters", { { "parameters", { velocity, fast } }, { "renamed", { { "Speed", "Pace" } } } }).find("'Pace'")
			!= std::string::npos);
		RefuseWith(registry, data, "setParameters", { { "parameters", { velocity, fast } }, { "renamed", { { "Speed", 3 } } } });
		RefuseWith(registry, data, "setParameters", { { "parameters", { velocity, fast } }, { "clearUses", "yes" } });

		const nlohmann::json renamed = EditWith(registry, data, "setParameters", { { "parameters", { velocity, running } },
			{ "renamed", { { "Speed", "Velocity" }, { "Fast", "Running" } } } });
		CHECK(renamed["changedUses"] == 5);
		CHECK(GetReferenceNames(data) == std::vector<std::string> { "Velocity", "Velocity", "Velocity", "Velocity", "Running" });
		CHECK(data.Parameters[0].Name == "Velocity");

		// Renames are applied once per property, so two names can swap.
		EditWith(registry, data, "setParameters", { { "parameters", { velocity, running, other } } });
		EditWith(registry, data, "setParameters", { { "parameters", { other, running, velocity } }, { "renamed", { { "Velocity", "Other" }, { "Other", "Velocity" } } } });
		CHECK(GetReferenceNames(data)[0] == "Other");

		// Running goes: clearUses clears the transition's condition (which may be empty).
		RefuseWith(registry, data, "setParameters", { { "parameters", nlohmann::json::array({ other }) } });
		const nlohmann::json cleared = EditWith(registry, data, "setParameters", { { "parameters", nlohmann::json::array({ other }) }, { "clearUses", true } });
		CHECK(cleared["changedUses"] == 1);
		CHECK(GetReferenceNames(data)[4].empty());

		// Other goes too: Param needs a parameter, so nothing is cleared and the reason names it.
		const AnimationGraphData before = data;
		const std::string reason = RefuseWith(registry, data, "setParameters", { { "parameters", nlohmann::json::array() }, { "clearUses", true } });
		CHECK(reason.find("'Param' needs the parameter 'Other'") != std::string::npos);
		CHECK(data == before);
	}

	TEST_CASE("renameBoneMask renames a mask with the properties naming it; removing a mask in use needs clearUses")
	{
		AnimationGraphData data = MakeDocument();
		Edit(data, "setBoneMask", { { "name", "Upper" }, { "mask", { { "Default", 1.0 } } } });
		Edit(data, "setBoneMask", { { "name", "Lower" }, { "mask", { { "Default", 0.0 } } } });
		Edit(data, "addNode", { { "type", "Test.Layers" }, { "id", "Layers" }, { "properties", { { "Mask", "Upper" } } } });
		Edit(data, "addNode", { { "type", "Test.StateMachine" }, { "id", "Machine" }, { "properties", { { "Mask", "Upper" } } } });
		CHECK(AnimationGraphEdit::FindReferences(data, GetTestNodeRegistry(), AnimationPropertyRole::BoneMask, "Upper").size() == 2);

		CHECK(Refuse(data, "renameBoneMask", { { "name", "Middle" }, { "newName", "Arms" } }).find("'Middle'") != std::string::npos);
		Refuse(data, "renameBoneMask", { { "name", "Upper" }, { "newName", "Upper" } });
		CHECK(Refuse(data, "renameBoneMask", { { "name", "Upper" }, { "newName", "Lower" } }).find("unique") != std::string::npos);
		Refuse(data, "renameBoneMask", { { "name", "Upper" }, { "newName", "" } });
		Refuse(data, "renameBoneMask", { { "name", "Upper" } });

		const nlohmann::json renamed = Edit(data, "renameBoneMask", { { "name", "Upper" }, { "newName", "Arms" } });
		CHECK(renamed["changedUses"] == 2);
		CHECK(data.BoneMasks[0].Name == "Arms");
		CHECK(data.BoneMasks[0].DefaultWeight == doctest::Approx(1.0f));
		CHECK(std::get<std::string>(data.FindNode("Layers")->Properties[0]) == "Arms");
		CHECK(std::get<std::string>(data.FindNode("Machine")->Properties[0]) == "Arms");

		// A mask in use goes only with clearUses, which clears what names it; clearUses goes with a removal only.
		CHECK(Refuse(data, "setBoneMask", { { "name", "Arms" }, { "mask", nullptr } }).find("clearUses") != std::string::npos);
		Refuse(data, "setBoneMask", { { "name", "Arms" }, { "mask", { { "Default", 0.5 } } }, { "clearUses", true } });
		const nlohmann::json removed = Edit(data, "setBoneMask", { { "name", "Arms" }, { "mask", nullptr }, { "clearUses", true } });
		CHECK(removed["changedUses"] == 2);
		REQUIRE(data.BoneMasks.size() == 1);
		CHECK(data.BoneMasks[0].Name == "Lower");
		CHECK(std::get<std::string>(data.FindNode("Layers")->Properties[0]).empty());
		// A mask nothing names goes without it.
		Edit(data, "setBoneMask", { { "name", "Lower" }, { "mask", nullptr } });
		CHECK(data.BoneMasks.empty());
	}

	TEST_CASE("setComment changes a comment's text and size")
	{
		AnimationGraphData data = MakeDocument();
		const std::string id = Edit(data, "addComment", { { "text", "Locomotion" }, { "position", { 10, 20 } } })["id"].get<std::string>();
		Edit(data, "setComment", { { "comment", id }, { "text", "Upper body\nWaves and points" } });
		REQUIRE(data.Graphs[0].Comments.size() == 1);
		CHECK(data.Graphs[0].Comments[0].Text == "Upper body\nWaves and points");
		CHECK(data.Graphs[0].Comments[0].Size == glm::vec2(240.0f, 120.0f));
		Edit(data, "setComment", { { "comment", id }, { "size", { 400, 300 } } });
		CHECK(data.Graphs[0].Comments[0].Size == glm::vec2(400.0f, 300.0f));
		CHECK(data.Graphs[0].Comments[0].Position == glm::vec2(10.0f, 20.0f));

		Refuse(data, "setComment", { { "comment", "Missing" }, { "text", "x" } });
		Refuse(data, "setComment", { { "comment", id } });
		Refuse(data, "setComment", { { "comment", id }, { "size", { -1, 10 } } });
		Refuse(data, "setComment", { { "comment", id }, { "text", 5 } });
	}

	TEST_CASE("addNode with connect links the new node in the same edit, as connect would, or refuses without a change")
	{
		AnimationGraphData data = MakeFlowDocument();
		const AnimationNodeRegistry& registry = GetTestNodeRegistry();
		// The input a dragged output goes into: the first fixed input of its type, else the first dynamic one.
		CHECK(AnimationGraphEdit::FindCompatibleInput(*registry.Find("Test.Offset"), GraphValueType::Float) == "Amount");
		CHECK(AnimationGraphEdit::FindCompatibleInput(*registry.Find("Test.Offset"), GraphValueType::Pose) == "Input");
		CHECK(AnimationGraphEdit::FindCompatibleInput(*registry.Find("Test.Blend"), GraphValueType::Pose) == "Source0");
		CHECK(AnimationGraphEdit::FindCompatibleInput(*registry.Find("Test.Layers"), GraphValueType::Layer) == "Layer0");
		CHECK_FALSE(AnimationGraphEdit::FindCompatibleInput(*registry.Find("Test.Clock"), GraphValueType::Pose).has_value());
		CHECK_FALSE(AnimationGraphEdit::FindCompatibleInput(*registry.Find("Test.Add"), GraphValueType::Unknown).has_value());

		// From a node's output into the new node's first input of its type.
		nlohmann::json answer = Edit(data, "addNode", { { "type", "Test.Add" }, { "id", "Sum2" }, { "connect", { { "from", "One" } } } });
		CHECK(answer["id"] == "Sum2");
		CHECK(answer["link"] == nlohmann::json({ { "From", "One" }, { "To", "Sum2" }, { "Pin", "A" } }));
		CHECK(HasLink(data, "One", "Sum2", "A"));
		// Into an input named.
		Edit(data, "addNode", { { "type", "Test.Add" }, { "id", "Sum3" }, { "connect", { { "from", "Two" }, { "pin", "B" } } } });
		CHECK(HasLink(data, "Two", "Sum3", "B"));
		// From the new node into an input, and into the graph's result.
		Edit(data, "addNode", { { "type", "Test.ConstFloat" }, { "id", "Three" }, { "connect", { { "to", "Offset" }, { "pin", "Amount" } } } });
		CHECK(HasLink(data, "Three", "Offset", "Amount"));
		Edit(data, "addNode", { { "type", "Test.Clock" }, { "id", "Clock2" }, { "connect", { { "to", "$Result" }, { "pin", "Pose" } } } });
		CHECK(HasLink(data, "Clock2", "$Result", "Pose"));
		// A pose output moves from the input it fed, as connect does: Clock2 now feeds a new Offset instead of the result.
		Edit(data, "addNode", { { "type", "Test.Offset" }, { "id", "Offset2" }, { "connect", { { "from", "Clock2" } } } });
		CHECK(HasLink(data, "Clock2", "Offset2", "Input"));
		CHECK_FALSE(HasLink(data, "Clock2", "$Result", "Pose"));

		// Dynamic inputs: a type that has none to begin with gets the one the link goes into.
		Edit(data, "addNode", { { "type", "Test.Layer" }, { "id", "Layer" } });
		Edit(data, "addNode", { { "type", "Test.Layers" }, { "id", "Layers" }, { "connect", { { "from", "Layer" } } } });
		CHECK(data.FindNode("Layers")->DynamicInputs == 1);
		CHECK(HasLink(data, "Layer", "Layers", "Layer0"));

		// Refused, with nothing added: both ends or neither, a missing pin, an unknown node, a type without a fitting input, a
		// wrong type, a node of another graph.
		const size_t nodes = data.Graphs[0].Nodes.size();
		Refuse(data, "addNode", { { "type", "Test.Add" }, { "connect", { { "from", "One" }, { "to", "Sum" }, { "pin", "A" } } } });
		Refuse(data, "addNode", { { "type", "Test.Add" }, { "connect", nlohmann::json::object() } });
		Refuse(data, "addNode", { { "type", "Test.Add" }, { "connect", { { "to", "Sum" } } } });
		Refuse(data, "addNode", { { "type", "Test.Add" }, { "connect", { { "from", "Missing" } } } });
		Refuse(data, "addNode", { { "type", "Test.Clock" }, { "connect", { { "from", "One" } } } });
		CHECK(Refuse(data, "addNode", { { "type", "Test.ConstFloat" }, { "connect", { { "to", "Offset" }, { "pin", "Input" } } } }).find("Float") != std::string::npos);
		Refuse(data, "addNode", { { "type", "Test.Add" }, { "connect", { { "from", "One" }, { "pin", "Missing" } } } });
		Refuse(data, "addNode", { { "type", "Test.Add" }, { "connect", { { "from", "One" }, { "extra", 1 } } } });
		Refuse(data, "addNode", { { "type", "Test.Add" }, { "connect", { { "from", 1 } } } });
		CHECK(data.Graphs[0].Nodes.size() == nodes);
	}

	TEST_CASE("addNode with connect refuses a link to or from a node of another graph, adding nothing to either")
	{
		AnimationGraphData data = MakeFlowDocument();
		Edit(data, "addNode", { { "type", "Test.StateMachine" }, { "id", "Machine" } });
		Edit(data, "addNode", { { "graph", "State" }, { "type", "Test.Clock" }, { "id", "StateClock" } });
		const uint32_t stateGraph = *AnimationGraphEdit::FindGraph(data, "State");
		const size_t rootNodes = data.Graphs[0].Nodes.size();
		const size_t stateNodes = data.Graphs[stateGraph].Nodes.size();
		// The node the link would come from, or go to, is in the root graph: the new node in the state's graph is not added.
		CHECK(Refuse(data, "addNode", { { "graph", "State" }, { "type", "Test.Offset" }, { "connect", { { "from", "Clock" } } } }).find("graph") != std::string::npos);
		Refuse(data, "addNode", { { "graph", "State" }, { "type", "Test.ConstFloat" }, { "connect", { { "to", "Offset" }, { "pin", "Amount" } } } });
		// And the other way: a root graph node linked with the state's.
		Refuse(data, "addNode", { { "type", "Test.Offset" }, { "connect", { { "from", "StateClock" } } } });
		CHECK(data.Graphs[0].Nodes.size() == rootNodes);
		CHECK(data.Graphs[stateGraph].Nodes.size() == stateNodes);
	}

	TEST_CASE("Nodes and states added without a position land clear of the others and of the graph's results")
	{
		const AnimationNodeRegistry& registry = GetTestNodeRegistry();
		struct Box
		{
			std::string Id;
			glm::vec2 Min;
			glm::vec2 Max;
		};
		// The boxes of a graph's nodes and results, as placement estimates them.
		auto boxes = [&registry](const AnimationGraphData& data, uint32_t graph)
		{
			std::vector<Box> result;
			for (const AnimationGraphNode& node : data.Graphs[graph].Nodes)
			{
				const AnimationNodeDescriptor* descriptor = registry.Find(node.Type);
				REQUIRE(descriptor);
				std::vector<std::string> inputs;
				for (uint32_t input = 0; input < descriptor->GetInputCount(node.DynamicInputs); input++)
					inputs.push_back(descriptor->GetInputName(input));
				result.push_back({ node.Id, node.Position, node.Position + AnimationGraphEdit::EstimateNodeSize(node.Name.empty() ? descriptor->DisplayName : node.Name, inputs) });
			}
			std::vector<std::string> results;
			for (const AnimationPinDescriptor& pin : AnimationGraphEdit::GetGraphResults(data, registry, graph))
				results.push_back(pin.Name);
			const glm::vec2 corner = data.Graphs[graph].ResultPosition;
			result.push_back({ "$Result", corner, corner + AnimationGraphEdit::EstimateNodeSize("Result", results) });
			return result;
		};
		auto checkApart = [](const std::vector<Box>& list)
		{
			for (size_t a = 0; a < list.size(); a++)
			{
				for (size_t b = a + 1; b < list.size(); b++)
				{
					CAPTURE(list[a].Id);
					CAPTURE(list[b].Id);
					const bool overlap = list[a].Min.x < list[b].Max.x && list[a].Max.x > list[b].Min.x && list[a].Min.y < list[b].Max.y && list[a].Max.y > list[b].Min.y;
					CHECK_FALSE(overlap);
				}
			}
		};
		auto find = [](const std::vector<Box>& list, std::string_view id) { return *std::find_if(list.begin(), list.end(), [id](const Box& box) { return box.Id == id; }); };

		// A graph built as agents build one, without positions: its results start at the origin.
		AnimationGraphData data = MakeDocument();
		Edit(data, "addNode", { { "type", "Test.Clock" }, { "id", "Clock" } });
		Edit(data, "addNode", { { "type", "Test.Offset" }, { "id", "Offset" }, { "connect", { { "from", "Clock" } } } });
		Edit(data, "connect", { { "from", "Offset" }, { "to", "$Result" }, { "pin", "Pose" } });
		Edit(data, "addNode", { { "type", "Test.ConstFloat" }, { "id", "Amount" }, { "connect", { { "to", "Offset" }, { "pin", "Amount" } } } });
		for (const char* id : { "Sum", "Sum2", "Sum3" })
			Edit(data, "addNode", { { "type", "Test.Add" }, { "id", id } });
		Edit(data, "addNode", { { "type", "Test.Blend" }, { "id", "Blend" }, { "dynamicInputs", 4 } });
		std::vector<Box> root = boxes(data, 0);
		checkApart(root);
		// The flow reads left to right: what feeds a node is left of it, the results right of what they show.
		CHECK(find(root, "Clock").Max.x < find(root, "Offset").Min.x);
		CHECK(find(root, "Amount").Max.x < find(root, "Offset").Min.x);
		CHECK(find(root, "Offset").Max.x < find(root, "$Result").Min.x);

		// Results under a node when the first link into them is made move right of the node linked; later links leave them.
		AnimationGraphData covered = MakeDocument();
		Edit(covered, "addNode", { { "type", "Test.Clock" }, { "id", "Clock" }, { "position", { 0, 0 } } });
		const nlohmann::json moved = Edit(covered, "connect", { { "from", "Clock" }, { "to", "$Result" }, { "pin", "Pose" } });
		REQUIRE(moved.contains("resultPosition"));
		checkApart(boxes(covered, 0));
		CHECK(find(boxes(covered, 0), "Clock").Max.x < covered.Graphs[0].ResultPosition.x);
		Edit(covered, "moveNodes", { { "positions", { { "$Result", { 0, 0 } } } } });
		Edit(covered, "addNode", { { "type", "Test.Clock" }, { "id", "Clock2" }, { "position", { 400, 400 } } });
		CHECK_FALSE(Edit(covered, "connect", { { "from", "Clock2" }, { "to", "$Result" }, { "pin", "Pose" } }).contains("resultPosition"));
		CHECK(covered.Graphs[0].ResultPosition == glm::vec2(0.0f));
		// Given a position, a node goes there, overlapping or not.
		Edit(covered, "addNode", { { "type", "Test.Clock" }, { "id", "Clock3" }, { "position", { 0, 0 } } });
		CHECK(covered.FindNode("Clock3")->Position == glm::vec2(0.0f));

		// A state's graph: the node goes left of its results.
		Edit(data, "addNode", { { "type", "Test.StateMachine" }, { "id", "Machine" } });
		Edit(data, "addNode", { { "graph", "State" }, { "type", "Test.Clock" }, { "id", "StateClock" } });
		Edit(data, "connect", { { "from", "StateClock" }, { "to", "$Result" }, { "pin", "Pose" } });
		const uint32_t stateGraph = *AnimationGraphEdit::FindGraph(data, "State");
		checkApart(boxes(data, stateGraph));
		checkApart(boxes(data, 0));

		// States: in a row right of the machine's states, none on another.
		for (const char* name : { "Walk", "Run", "A state with a long name", "Jump" })
			Edit(data, "addState", { { "machine", "Machine" }, { "name", name } });
		const AnimationStateMachine& machine = data.StateMachines[*AnimationGraphEdit::FindStateMachine(data, "Machine")];
		REQUIRE(machine.States.size() == 5);
		for (size_t a = 0; a < machine.States.size(); a++)
		{
			for (size_t b = a + 1; b < machine.States.size(); b++)
			{
				const glm::vec2 minA = machine.States[a].Position;
				const glm::vec2 maxA = minA + AnimationGraphEdit::EstimateStateSize(machine.States[a].Name);
				const glm::vec2 minB = machine.States[b].Position;
				const glm::vec2 maxB = minB + AnimationGraphEdit::EstimateStateSize(machine.States[b].Name);
				CAPTURE(machine.States[a].Name);
				CAPTURE(machine.States[b].Name);
				CHECK_FALSE((minA.x < maxB.x && maxA.x > minB.x && minA.y < maxB.y && maxA.y > minB.y));
			}
		}
		CHECK(machine.States[1].Position.x > machine.States[0].Position.x);
		CHECK(machine.States[1].Position.y == machine.States[0].Position.y);
	}

	TEST_CASE("layout puts the action audit's knight in reading order: a jump's start before the air, a hit beside the state it leads to")
	{
		// The knight's Locomotion machine as the action audit built it (ANY: transitions from any state). Before, the states
		// only any-state transitions reach went after the last column, so the jump ran backwards across the machine.
		AnimationGraphData data = MakeDocument();
		Edit(data, "addNode", { { "type", "Test.StateMachine" }, { "id", "Locomotion" } });
		float x = 200.0f;
		for (const char* name : { "JumpStart", "Air", "Land", "Attack", "Hit", "Death" })
		{
			Edit(data, "addState", { { "machine", "Locomotion" }, { "name", name }, { "id", name }, { "position", { x, 0 } } });
			x += 200.0f;
		}
		for (const auto& [from, to] : { std::pair("JumpStart", "Air"), std::pair("State", "Air"), std::pair("Air", "Land"), std::pair("Land", "State"),
				 std::pair("State", "Attack"), std::pair("Attack", "State"), std::pair("Hit", "State") })
			Edit(data, "addTransition", { { "machine", "Locomotion" }, { "from", from }, { "to", to } });
		for (const char* to : { "JumpStart", "Hit", "Death" })
			Edit(data, "addTransition", { { "machine", "Locomotion" }, { "anyState", true }, { "to", to } });

		Edit(data, "layout", { { "machine", "Locomotion" } });
		const AnimationStateMachine& machine = data.StateMachines[0];
		auto at = [&machine](std::string_view id)
		{
			const auto state = std::find_if(machine.States.begin(), machine.States.end(), [id](const AnimationGraphState& item) { return item.Id == id; });
			REQUIRE(state != machine.States.end());
			return state->Position;
		};
		// The flow reads left to right: State and JumpStart, then Air and Attack, then Land.
		CHECK(at("JumpStart").x == at("State").x);
		CHECK(at("JumpStart").x < at("Air").x);
		CHECK(at("Air").x < at("Land").x);
		CHECK(at("Attack").x == at("Air").x);
		CHECK(at("Hit").x == at("State").x);
		CHECK(at("Death").x > at("Land").x);
		// Rows by the states each shares transitions with: JumpStart, which leads to Air, sits level with it.
		CHECK(at("JumpStart").y == at("Air").y);
		CHECK(at("State").y < at("JumpStart").y);
		CHECK(at("JumpStart").y < at("Hit").y);
	}

	TEST_CASE("layout puts a machine's states in columns from its entry state, and a graph's nodes in columns left of its results")
	{
		// A machine built by commands in one row, as the action audit's knight was: Move, its jump cycle, an attack and two
		// states only transitions from any state go to.
		AnimationGraphData data = MakeDocument();
		Edit(data, "addNode", { { "type", "Test.StateMachine" }, { "id", "Locomotion" } });
		float x = 200.0f;
		for (const char* name : { "Jump", "Air", "Land", "Attack", "Hit", "Death" })
		{
			Edit(data, "addState", { { "machine", "Locomotion" }, { "name", name }, { "id", name }, { "position", { x, 0 } } });
			x += 200.0f;
		}
		for (const auto& [from, to] : { std::pair("State", "Jump"), std::pair("Jump", "Air"), std::pair("Air", "Land"), std::pair("Land", "State"),
				 std::pair("State", "Attack"), std::pair("Attack", "State"), std::pair("Hit", "State") })
			Edit(data, "addTransition", { { "machine", "Locomotion" }, { "from", from }, { "to", to } });
		Edit(data, "addTransition", { { "machine", "Locomotion" }, { "anyState", true }, { "to", "Hit" } });
		Edit(data, "addTransition", { { "machine", "Locomotion" }, { "anyState", true }, { "to", "Death" } });
		glm::vec2 corner(std::numeric_limits<float>::max());
		for (const AnimationGraphState& state : data.StateMachines[0].States)
			corner = glm::min(corner, state.Position);

		const nlohmann::json value = Edit(data, "layout", { { "machine", "Locomotion" } });
		const AnimationStateMachine& machine = data.StateMachines[0];
		auto at = [&machine](std::string_view id)
		{
			const auto state = std::find_if(machine.States.begin(), machine.States.end(), [id](const AnimationGraphState& item) { return item.Id == id; });
			REQUIRE(state != machine.States.end());
			return state->Position;
		};
		CHECK(value["positions"].size() == 7);
		CHECK(value["positions"]["Hit"] == nlohmann::json::array({ at("Hit").x, at("Hit").y }));
		// The entry state keeps the corner; a column per step from it, the states of a step stacked in the order reached.
		CHECK(at("State") == corner);
		CHECK(at("Jump").x > at("State").x);
		CHECK(at("Attack").x == at("Jump").x);
		CHECK(at("Attack").y > at("Jump").y);
		CHECK(at("Air").x > at("Jump").x);
		CHECK(at("Land").x > at("Air").x);
		for (std::string_view id : { "Jump", "Air", "Land" })
			CHECK(at(id).y == corner.y);
		// Hit, reached from no state, goes a column before the state it leads to (the first: below the entry state), so its
		// arrow does not run back across the machine; Death, which leads nowhere, after the others.
		CHECK(at("Hit").x == at("State").x);
		CHECK(at("Hit").y > at("State").y);
		CHECK(at("Death").x > at("Land").x);
		CHECK(at("Death").y == corner.y);
		// No two states overlap, by the sizes placement estimates.
		for (const AnimationGraphState& first : machine.States)
		{
			for (const AnimationGraphState& second : machine.States)
			{
				if (&first == &second)
					continue;
				const glm::vec2 firstMax = first.Position + AnimationGraphEdit::EstimateStateSize(first.Name);
				const glm::vec2 secondMax = second.Position + AnimationGraphEdit::EstimateStateSize(second.Name);
				const bool overlaps = first.Position.x < secondMax.x && second.Position.x < firstMax.x && first.Position.y < secondMax.y
					&& second.Position.y < firstMax.y;
				CHECK_FALSE_MESSAGE(overlaps, first.Id, " overlaps ", second.Id);
			}
		}
		// Tidy is tidy: again, nothing moves.
		const nlohmann::json tidied = Content(data);
		Edit(data, "layout", { { "machine", "Locomotion" } });
		CHECK(Content(data) == tidied);

		Refuse(data, "layout", { { "machine", "Locomotion" }, { "graph", "" } });

		// Edge cases: an entry state that names no state starts from the first one; a ring the entry state does not reach, which
		// leads nowhere else, goes after the others from its first state; a machine without states lays out nothing.
		AnimationStateMachine edge;
		for (const char* id : { "A", "B", "C", "D" })
		{
			AnimationGraphState state;
			state.Id = id;
			state.Name = id;
			state.Position = glm::vec2(500.0f, 300.0f);
			edge.States.push_back(state);
		}
		edge.EntryState = "Missing";
		for (const auto& [from, to] : { std::pair("A", "B"), std::pair("C", "D"), std::pair("D", "C") })
		{
			AnimationGraphTransition transition;
			transition.From = from;
			transition.To = to;
			edge.Transitions.push_back(transition);
		}
		const std::vector<glm::vec2> edgePlaced = AnimationGraphEdit::LayOutStateMachine(edge);
		REQUIRE(edgePlaced.size() == 4);
		CHECK(edgePlaced[0] == glm::vec2(500.0f, 300.0f));
		CHECK(edgePlaced[1].x > edgePlaced[0].x);
		CHECK(edgePlaced[2].x > edgePlaced[1].x);
		CHECK(edgePlaced[3].x > edgePlaced[2].x);
		CHECK(AnimationGraphEdit::LayOutStateMachine(AnimationStateMachine()).empty());
		Refuse(data, "layout", { { "machine", "Missing" } });
		Refuse(data, "layout", { { "graph", "Missing" } });

		// A graph: clocks into a blend into the results, and a node that feeds nothing.
		AnimationGraphData flow = MakeDocument();
		Edit(flow, "addNode", { { "type", "Test.Blend" }, { "id", "Blend" }, { "position", { 0, 0 } } });
		Edit(flow, "addNode", { { "type", "Test.Clock" }, { "id", "A" }, { "position", { 0, 0 } } });
		Edit(flow, "addNode", { { "type", "Test.Clock" }, { "id", "B" }, { "position", { 0, 0 } } });
		Edit(flow, "addNode", { { "type", "Test.ConstFloat" }, { "id", "Loose" }, { "position", { 0, 0 } } });
		Edit(flow, "connect", { { "from", "A" }, { "to", "Blend" }, { "pin", "Source0" } });
		Edit(flow, "connect", { { "from", "B" }, { "to", "Blend" }, { "pin", "Source1" } });
		Edit(flow, "connect", { { "from", "Blend" }, { "to", "$Result" }, { "pin", "Pose" } });
		const glm::vec2 results = flow.Graphs[0].ResultPosition;
		Edit(flow, "layout", nlohmann::json::object());
		auto node = [&flow](std::string_view id)
		{
			const AnimationGraphNode* found = flow.FindNode(id);
			REQUIRE(found);
			return found->Position;
		};
		CHECK(flow.Graphs[0].ResultPosition == results);
		CHECK(node("Blend").x < results.x);
		CHECK(node("A").x < node("Blend").x);
		CHECK(node("B").x == node("A").x);
		CHECK(node("B").y > node("A").y);
		CHECK(node("Loose").x < node("A").x);
		const nlohmann::json graphTidied = Content(flow);
		Edit(flow, "layout", { { "graph", "" } });
		CHECK(Content(flow) == graphTidied);
	}
}
