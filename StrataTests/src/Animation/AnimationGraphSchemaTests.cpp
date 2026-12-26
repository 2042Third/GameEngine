#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/TestGraphNodes.h"
#include "Strata/Animation/AnimationController.h"
#include "Strata/Animation/Graph/AnimationGraphData.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Asset/AssetDependencies.h"
#include "Strata/Core/JsonUtils.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	using Json = nlohmann::json;

	Json Array(std::initializer_list<Json> items)
	{
		Json array = Json::array();
		for (const Json& item : items)
			array.push_back(item);
		return array;
	}

	Json WithMembers(Json object, std::initializer_list<std::pair<const char*, Json>> members)
	{
		for (const auto& [key, value] : members)
			object[key] = value;
		return object;
	}

	// A document with every part of the schema: parameters of every type, a bone mask, a state machine with two states
	// (one reading a parameter, one using dynamic results) and transitions (from a state and from any state), a node with
	// dynamic inputs, a comment and a node the result does not reach.
	Json MakeFullContent()
	{
		const Json idle = FlowGraphJson(Array({ NodeJson("IdlePose", "ReferencePose") }), Array({ LinkJson("IdlePose", "$Result", "Pose") }));
		const Json walk = FlowGraphJson(
			Array({ NodeJson("WalkClock", "Test.Clock", { { "Duration", 0.8 }, { "Markers", 2 }, { "Clip", "00000000000000AB" } }),
				NodeJson("WalkOffset", "Test.Offset", { { "Distance", 0.5 } }), NodeJson("SpeedValue", "Test.Parameter", { { "Parameter", "Speed" } }) }),
			Array({ LinkJson("WalkClock", "WalkOffset", "Input"), LinkJson("SpeedValue", "WalkOffset", "Amount"), LinkJson("WalkOffset", "$Result", "Pose"),
				LinkJson("SpeedValue", "$Result", "Weight") }));
		const Json go = FlowGraphJson(Array({ NodeJson("Go", "Test.Bool", { { "Value", true } }) }), Array({ LinkJson("Go", "$Result", "Condition") }));
		const Json stop = FlowGraphJson(Array({ NodeJson("Stop", "Test.Bool") }), Array({ LinkJson("Stop", "$Result", "Condition") }));
		const Json machine = {
			{ "EntryState", "Idle" },
			{ "States", Array({ { { "Id", "Idle" }, { "Name", "Idle" }, { "Position", Array({ 0, 0 }) }, { "Properties", { { "Speed", 1.0 } } }, { "Graph", idle } },
				{ { "Id", "Walk" }, { "Name", "Walk" }, { "Properties", { { "Speed", 2.0 } } }, { "Graph", walk } } }) },
			{ "Transitions", Array({ { { "Id", "ToWalk" }, { "From", "Idle" }, { "To", "Walk" }, { "Properties", { { "Duration", 0.3 } } }, { "Graph", go } },
				{ { "Id", "AnyToIdle" }, { "AnyState", true }, { "To", "Idle" }, { "Graph", stop } } }) } };

		Json nodes = Array({ WithMembers(NodeJson("Locomotion", "Test.StateMachine", { { "Mask", "UpperBody" } }), { { "StateMachine", machine }, { "Position", Array({ 10, 20 }) },
			{ "Name", "Locomotion" } }),
			NodeJson("Rest", "ReferencePose"), NodeJson("Ticker", "Test.Clock", { { "Markers", 3 } }), WithMembers(NodeJson("Mix", "Test.Blend"), { { "DynamicInputs", 3 } }),
			NodeJson("Scratch", "Test.ConstFloat", { { "Value", 4.0 } }) });
		Json links = Array({ LinkJson("Locomotion", "Mix", "Source0"), LinkJson("Rest", "Mix", "Source1"), LinkJson("Ticker", "Mix", "Source2"), LinkJson("Mix", "$Result", "Pose") });
		const Json parameters = Array({ { { "Name", "Speed" }, { "Type", "Float" }, { "Default", 1.5 }, { "Group", "Locomotion" } },
			{ { "Name", "Grounded" }, { "Type", "Bool" }, { "Default", true } }, { { "Name", "Jump" }, { "Type", "Trigger" } },
			{ { "Name", "Style" }, { "Type", "ID" }, { "Default", "Calm" } }, { { "Name", "Aim" }, { "Type", "Vector" }, { "Default", Array({ 1, 2, 3 }) } },
			{ { "Name", "Look" }, { "Type", "Target" } } });
		const Json masks = Array({ { { "Name", "UpperBody" }, { "Default", 0.0 },
			{ "Weights", Array({ { { "Joint", "Elbow" }, { "Weight", 1.0 } }, { { "Joint", "Wrist" }, { "Weight", -1.0 } } }) } } });
		Json content = GraphContentJson(std::move(nodes), std::move(links), parameters, masks);
		content["Graph"]["Comments"] = Array({ { { "Id", "Note" }, { "Text", "Locomotion and rest" }, { "Position", Array({ 1, 2 }) }, { "Size", Array({ 100, 50 }) } } });
		content["Graph"]["ResultPosition"] = Array({ 400, 0 });
		return content;
	}

	// A root graph of one node linked to the result.
	Json Single(Json node, std::string pin = "Pose")
	{
		const std::string id = node["Id"].get<std::string>();
		return GraphContentJson(Array({ std::move(node) }), Array({ LinkJson(id, "$Result", std::move(pin)) }));
	}

	void CheckProblem(const Json& content, const std::string& path, const std::string& fragment)
	{
		const std::string problem = GraphTestHarness::GetProblem(content, GetTestNodeRegistry());
		INFO("Problem: ", problem);
		CHECK(problem.starts_with(path.empty() ? std::string() : path + ": "));
		CHECK(problem.find(fragment) != std::string::npos);
	}

	Json StateMachineContent(Json idleGraph, Json transitionGraph)
	{
		const Json machine = { { "EntryState", "Idle" }, { "States", Array({ { { "Id", "Idle" }, { "Name", "Idle" }, { "Graph", std::move(idleGraph) } } }) },
			{ "Transitions", Array({ { { "Id", "Again" }, { "From", "Idle" }, { "To", "Idle" }, { "Graph", std::move(transitionGraph) } } }) } };
		return Single(WithMembers(NodeJson("Machine", "Test.StateMachine"), { { "StateMachine", machine } }));
	}

}

TEST_SUITE("Animation.Graph.Schema")
{
	TEST_CASE("A document round-trips through the data in its canonical form")
	{
		const AnimationNodeRegistry& registry = GetTestNodeRegistry();
		AnimationGraphProblem problem;
		const std::optional<AnimationGraphData> data = AnimationGraphData::FromJson(MakeFullContent(), registry, &problem);
		REQUIRE_MESSAGE(data.has_value(), problem.ToString());

		CHECK(data->Parameters.size() == 6);
		CHECK(data->Parameters[0].DefaultFloat == 1.5f);
		CHECK(data->Parameters[0].Group == "Locomotion");
		CHECK(data->Parameters[4].DefaultVector == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(data->BoneMasks[0].Weights[1].Weight == AnimationGraphBoneMaskWeight::c_Feather);
		REQUIRE(data->StateMachines.size() == 1);
		CHECK(data->StateMachines[0].Node == "Locomotion");
		CHECK(data->StateMachines[0].Transitions[1].From.empty());
		// The root graph, two state graphs and two transition graphs, flattened.
		CHECK(data->Graphs.size() == 5);
		CHECK(data->GetNodeCount() == 11);
		uint32_t graph = 0;
		const AnimationGraphNode* offset = data->FindNode("WalkOffset", &graph);
		REQUIRE(offset);
		CHECK(data->Graphs[graph].Role == AnimationGraphRole::State);
		// Properties the document leaves out have their defaults.
		CHECK(std::get<bool>(offset->Properties[0]) == true);
		CHECK(std::get<float>(offset->Properties[1]) == 0.5f);
		CHECK(data->FindNode("Mix")->DynamicInputs == 3);
		CHECK(data->FindParameter("Aim") == 4);
		CHECK(data->FindBoneMask("UpperBody") == 0);
		CHECK(data->CollectReferences(registry) == std::vector<AssetHandle> { UUID(0xAB) });

		const Json canonical = data->ToJson(registry);
		const std::optional<AnimationGraphData> again = AnimationGraphData::FromJson(canonical, registry, &problem);
		REQUIRE_MESSAGE(again.has_value(), problem.ToString());
		CHECK(*again == *data);
		CHECK(again->ToJson(registry) == canonical);
		// The canonical form writes every property and the members a reader may leave out.
		const Json& mix = canonical["Graph"]["Nodes"][3];
		CHECK(mix["Properties"] == Json::object());
		CHECK(mix["DynamicInputs"] == 3);
		const Json& walkOffset = canonical["Graph"]["Nodes"][0]["StateMachine"]["States"][1]["Graph"]["Nodes"][1];
		CHECK(walkOffset["Properties"]["Enabled"] == true);
		CHECK(walkOffset["Properties"]["Joint"] == "");
		CHECK(walkOffset["Properties"]["Axis"] == "X");
		CHECK(canonical["Graph"]["Nodes"][0]["StateMachine"]["Transitions"][1]["AnyState"] == true);
		CHECK_FALSE(canonical["Graph"]["Nodes"][0]["StateMachine"]["Transitions"][1].contains("From"));
		CHECK_FALSE(canonical["Parameters"][2].contains("Default"));
		CHECK(canonical["Graph"]["Comments"][0]["Size"] == Array({ 100, 50 }));
	}

	TEST_CASE("Data built in code validates by the same rules, and nodes start at their defaults")
	{
		const AnimationNodeRegistry& registry = GetTestNodeRegistry();
		AnimationGraphData data;
		std::optional<AnimationGraphNode> node = AnimationGraphData::MakeNode(registry, "Mix", "Test.Blend");
		REQUIRE(node);
		CHECK(node->DynamicInputs == 2);
		CHECK_FALSE(AnimationGraphData::MakeNode(registry, "X", "Nope"));
		data.Graphs[0].Nodes.push_back(*node);
		data.Graphs[0].Nodes.push_back(*AnimationGraphData::MakeNode(registry, "A", "ReferencePose"));
		data.Graphs[0].Nodes.push_back(*AnimationGraphData::MakeNode(registry, "B", "ReferencePose"));
		data.Graphs[0].Links = { { "A", "Mix", "Source0" }, { "B", "Mix", "Source1" }, { "Mix", std::string(AnimationGraphData::c_ResultNode), "Pose" } };
		AnimationGraphProblem problem;
		CHECK_MESSAGE(data.Validate(registry, &problem), problem.ToString());
		CHECK(AnimationGraphDefinition::Compile(data, registry, &problem));

		// Property values of the wrong type or count are refused.
		data.Graphs[0].Nodes[0].Properties.push_back(1.0f);
		CHECK_FALSE(data.Validate(registry, &problem));
		CHECK(problem.ToString() == "Mix: has 1 property values for 0 properties");
		data.Graphs[0].Nodes[0].Properties.clear();
		data.Graphs[0].Nodes.push_back(*AnimationGraphData::MakeNode(registry, "C", "Test.Clock"));
		data.Graphs[0].Nodes.back().Properties[0] = std::string("fast");
		CHECK_FALSE(data.Validate(registry, &problem));
		CHECK(problem.ToString() == "C: property 'Duration' must be a Float");
		// A graph that no state or transition owns.
		data.Graphs[0].Nodes.pop_back();
		data.Graphs.emplace_back();
		CHECK_FALSE(data.Validate(registry, &problem));
		CHECK(problem.ToString() == "graph 1 belongs to no state or transition");
	}

	TEST_CASE("Documents with unknown parts are refused with the path of the node")
	{
		CheckProblem(Json::array(), "", "the content must be an object");
		CheckProblem(Json::object(), "", "needs a \"Graph\" object");
		CheckProblem(Single(NodeJson("a", "Nope")), "a", "unknown node type 'Nope'");
		CheckProblem(Single(WithMembers(NodeJson("a", "ReferencePose"), { { "Bogus", 1 } })), "", "A node has an unknown member \"Bogus\"");
		CheckProblem(WithMembers(Single(NodeJson("a", "ReferencePose")), { { "Extra", 1 } }), "", "The graph document has an unknown member \"Extra\"");
		CheckProblem(Single(NodeJson("o", "Test.Offset", { { "Speed", 1 } })), "o", "A Test.Offset node has no property \"Speed\" (its properties: Enabled, Distance, Joint, Axis)");
		CheckProblem(Single(NodeJson("o", "Test.Offset", { { "Distance", 20 } })), "o", "property 'Distance' must be between -10 and 10, not 20");
		CheckProblem(Single(NodeJson("o", "Test.Offset", { { "Axis", "W" } })), "o", "'Axis'");
		CheckProblem(Single(WithMembers(NodeJson("r", "ReferencePose"), { { "DynamicInputs", 2 } })), "r", "a ReferencePose node has no dynamic inputs");
		CheckProblem(Single(WithMembers(NodeJson("m", "Test.Blend"), { { "DynamicInputs", 5 } })), "m", "a Test.Blend node has 2 to 4 'Source' inputs, not 5");
		CheckProblem(Single(WithMembers(NodeJson("r", "ReferencePose"), { { "StateMachine", Json::object() } })), "r", "a ReferencePose node is no state machine");
		CheckProblem(Single(NodeJson("m", "Test.StateMachine")), "m", "needs a \"StateMachine\" object");
		CheckProblem(Single(NodeJson("bad id", "ReferencePose")), "bad id", "the node id 'bad id' must have 1 to 64 letters, digits, '_' and '-'");
		CheckProblem(Single(WithMembers(NodeJson("r", "ReferencePose"), { { "Position", Array({ 1 }) } })), "r", "\"Position\" must be an array of 2 numbers");
	}

	TEST_CASE("Links must connect existing pins of matching types, once, without cycles")
	{
		// Pin type mismatch.
		CheckProblem(GraphContentJson(Array({ NodeJson("c", "Test.ConstFloat"), NodeJson("o", "Test.Offset") }),
			Array({ LinkJson("c", "o", "Input"), LinkJson("o", "$Result", "Pose") })), "o", "'Input' takes a Pose, but 'c' gives a Float");
		CheckProblem(Single(NodeJson("c", "Test.ConstFloat")), "$Result", "'Pose' takes a Pose, but 'c' gives a Float");
		// Dangling links: from or to nodes that do not exist, to pins or results that do not exist.
		CheckProblem(GraphContentJson(Array({ NodeJson("r", "ReferencePose") }), Array({ LinkJson("ghost", "$Result", "Pose") })), "$Result",
			"comes from 'ghost', which is no node of this graph");
		CheckProblem(GraphContentJson(Array({ NodeJson("r", "ReferencePose") }), Array({ LinkJson("r", "ghost", "Input") })), "ghost",
			"goes to 'ghost', which is no node of this graph");
		CheckProblem(GraphContentJson(Array({ NodeJson("r", "ReferencePose"), NodeJson("o", "Test.Offset") }), Array({ LinkJson("r", "o", "Nope") })), "o",
			"a Test.Offset node has no input 'Nope'");
		CheckProblem(GraphContentJson(Array({ NodeJson("r", "ReferencePose"), WithMembers(NodeJson("m", "Test.Blend"), { { "DynamicInputs", 2 } }) }),
			Array({ LinkJson("r", "m", "Source2") })), "m", "has no input 'Source2'");
		CheckProblem(Single(NodeJson("r", "ReferencePose"), "Nope"), "$Result", "the graph has no result 'Nope'");
		// Two links into one input; one pose into two inputs.
		CheckProblem(GraphContentJson(Array({ NodeJson("a", "Test.ConstFloat"), NodeJson("b", "Test.ConstFloat"), NodeJson("s", "Test.Add") }),
			Array({ LinkJson("a", "s", "A"), LinkJson("b", "s", "A") })), "s", "'A' has two links");
		CheckProblem(GraphContentJson(Array({ NodeJson("r", "ReferencePose"), WithMembers(NodeJson("m", "Test.Blend"), { { "DynamicInputs", 2 } }) }),
			Array({ LinkJson("r", "m", "Source0"), LinkJson("r", "m", "Source1") })), "r", "a pose feeds one input only");
		// Values may feed several inputs.
		CHECK(GraphTestHarness::GetProblem(GraphContentJson(Array({ NodeJson("a", "Test.ConstFloat"), NodeJson("s", "Test.Add"), NodeJson("r", "ReferencePose"),
			NodeJson("o", "Test.Offset") }), Array({ LinkJson("a", "s", "A"), LinkJson("a", "s", "B"), LinkJson("s", "o", "Amount"), LinkJson("r", "o", "Input"),
			LinkJson("o", "$Result", "Pose") })), GetTestNodeRegistry()).empty());
		// A cycle.
		CheckProblem(GraphContentJson(Array({ NodeJson("x", "Test.Add"), NodeJson("y", "Test.Add") }), Array({ LinkJson("x", "y", "A"), LinkJson("y", "x", "A") })), "x",
			"the node is part of a cycle of links");
		// Ids are unique in the whole document, also across graphs.
		CheckProblem(GraphContentJson(Array({ NodeJson("a", "ReferencePose"), NodeJson("a", "ReferencePose") }), Json::array()), "a", "the id 'a' is used twice");
		CheckProblem(StateMachineContent(FlowGraphJson(Array({ NodeJson("Machine", "ReferencePose") }), Json::array()), FlowGraphJson(Json::array(), Json::array())),
			"Machine/Idle/Machine", "the id 'Machine' is used twice");
	}

	TEST_CASE("References name parameters and bone masks of the document, of accepted types")
	{
		const Json floatParameter = Array({ { { "Name", "Speed" }, { "Type", "Float" } }, { { "Name", "Grounded" }, { "Type", "Bool" } } });
		auto withParameter = [&](Json properties)
		{
			Json content = Single(NodeJson("o", "Test.Offset"));
			content["Graph"]["Nodes"].push_back(NodeJson("p", "Test.Parameter", std::move(properties)));
			content["Graph"]["Links"].push_back(LinkJson("p", "o", "Amount"));
			content["Graph"]["Nodes"].push_back(NodeJson("r", "ReferencePose"));
			content["Graph"]["Links"].push_back(LinkJson("r", "o", "Input"));
			content["Parameters"] = floatParameter;
			return content;
		};
		CHECK(GraphTestHarness::GetProblem(withParameter({ { "Parameter", "Speed" } }), GetTestNodeRegistry()).empty());
		CheckProblem(withParameter({ { "Parameter", "Run" } }), "p", "property 'Parameter' names the parameter 'Run', which the graph does not have");
		CheckProblem(withParameter({ { "Parameter", "Grounded" } }), "p", "property 'Parameter' names 'Grounded', a Bool parameter, which it does not take");
		CheckProblem(withParameter(Json::object()), "p", "property 'Parameter' must name a parameter");

		Json mask = Single(WithMembers(NodeJson("m", "Test.StateMachine", { { "Mask", "Upper" } }), { { "StateMachine", { { "EntryState", "S" },
			{ "States", Array({ { { "Id", "S" }, { "Name", "S" }, { "Graph", FlowGraphJson(Array({ NodeJson("r", "ReferencePose") }), Array({ LinkJson("r", "$Result", "Pose") })) } } }) } } } }));
		CheckProblem(mask, "m", "property 'Mask' names the bone mask 'Upper', which the graph does not have");
		mask["BoneMasks"] = Array({ { { "Name", "Upper" }, { "Weights", Array({ { { "Joint", "Elbow" }, { "Weight", 1.0 } } }) } } });
		CHECK(GraphTestHarness::GetProblem(mask, GetTestNodeRegistry()).empty());
		mask["BoneMasks"][0]["Weights"][0]["Weight"] = 1.5;
		CheckProblem(mask, "BoneMasks/Upper", "joint 'Elbow' needs a weight between 0 and 1, or -1 to feather");
		mask["BoneMasks"][0]["Weights"] = Array({ { { "Joint", "Elbow" }, { "Weight", 1.0 } }, { { "Joint", "Elbow" }, { "Weight", 0.5 } } });
		CheckProblem(mask, "BoneMasks/Upper", "joint 'Elbow' is weighted twice");
	}

	TEST_CASE("Parameters and bone masks are checked")
	{
		const Json root = Single(NodeJson("r", "ReferencePose"));
		auto withParameters = [&](Json parameters) { return WithMembers(root, { { "Parameters", std::move(parameters) } }); };
		CheckProblem(withParameters(Array({ { { "Name", "Jump" }, { "Type", "Trigger" }, { "Default", false } } })), "Parameters/Jump", "a trigger has no \"Default\"");
		CheckProblem(withParameters(Array({ { { "Name", "Mood" }, { "Type", "Colour" } } })), "Parameters/Mood", "\"Colour\" is no parameter type");
		CheckProblem(withParameters(Array({ { { "Name", "Side" }, { "Type", "Float" }, { "Fill", "Upwards" } } })), "Parameters/Side", "\"Upwards\" is nothing");
		CheckProblem(withParameters(Array({ { { "Name", "Side" }, { "Type", "Bool" }, { "Fill", "SidewaysSpeed" } } })), "Parameters/Side", "only a Float parameter");
		CheckProblem(withParameters(Array({ { { "Name", "Speed" }, { "Type", "Float" } }, { { "Name", "Speed" }, { "Type", "Bool" } } })), "Parameters/Speed",
			"the parameter name is used twice");
		CheckProblem(withParameters(Array({ { { "Name", "Speed" }, { "Type", "Float" }, { "Default", "fast" } } })), "Parameters/Speed", "\"Default\" must be a number");
		CheckProblem(withParameters(Array({ { { "Name", "" }, { "Type", "Float" } } })), "Parameters/0", "a parameter needs a name");
		Json many = Json::array();
		for (int index = 0; index < 257; index++)
			many.push_back({ { "Name", "P" + std::to_string(index) }, { "Type", "Float" } });
		CheckProblem(withParameters(many), "Parameters", "a graph has at most 256 parameters");
		CheckProblem(WithMembers(root, { { "BoneMasks", Array({ { { "Name", "M" }, { "Default", 2.0 } } }) } }), "BoneMasks/M", "the default weight must be between 0 and 1");
	}

	TEST_CASE("State machines name their states, and their graphs have the machine's results")
	{
		const Json idle = FlowGraphJson(Array({ NodeJson("r", "ReferencePose") }), Array({ LinkJson("r", "$Result", "Pose") }));
		const Json condition = FlowGraphJson(Array({ NodeJson("b", "Test.Bool") }), Array({ LinkJson("b", "$Result", "Condition") }));
		CHECK(GraphTestHarness::GetProblem(StateMachineContent(idle, condition), GetTestNodeRegistry()).empty());

		Json content = StateMachineContent(idle, condition);
		content["Graph"]["Nodes"][0]["StateMachine"]["EntryState"] = "Run";
		CheckProblem(content, "Machine", "the entry state 'Run' is no state of the machine");
		content = StateMachineContent(idle, condition);
		content["Graph"]["Nodes"][0]["StateMachine"]["Transitions"][0]["To"] = "Run";
		CheckProblem(content, "Machine/Again", "the transition goes to 'Run', which is no state of the machine");
		content = StateMachineContent(idle, condition);
		content["Graph"]["Nodes"][0]["StateMachine"]["Transitions"][0]["From"] = "Run";
		CheckProblem(content, "Machine/Again", "the transition leaves 'Run'");
		content = StateMachineContent(idle, condition);
		content["Graph"]["Nodes"][0]["StateMachine"]["Transitions"][0]["AnyState"] = true;
		CheckProblem(content, "Machine/Again", "a transition from any state has no \"From\"");
		content = StateMachineContent(idle, condition);
		content["Graph"]["Nodes"][0]["StateMachine"]["States"].push_back({ { "Id", "Other" }, { "Name", "Idle" }, { "Graph", FlowGraphJson(Json::array(), Json::array()) } });
		CheckProblem(content, "Machine/Other", "the state name 'Idle' is used twice in the machine");
		content = StateMachineContent(idle, condition);
		content["Graph"]["Nodes"][0]["StateMachine"]["States"][0]["Properties"] = { { "Speed", 20 } };
		CheckProblem(content, "Machine/Idle", "property 'Speed' must be between 0 and 10, not 20");
		// A state's graph has the machine's state results; a transition's its transition results.
		CheckProblem(StateMachineContent(FlowGraphJson(Array({ NodeJson("r", "ReferencePose") }), Array({ LinkJson("r", "$Result", "Condition") })), condition),
			"Machine/Idle/$Result", "the graph has no result 'Condition'");
		CheckProblem(StateMachineContent(idle, FlowGraphJson(Array({ NodeJson("c", "Test.ConstFloat") }), Array({ LinkJson("c", "$Result", "Condition") }))),
			"Machine/Again/$Result", "'Condition' takes a Bool, but 'c' gives a Float");
		// Links stay within their graph.
		CheckProblem(StateMachineContent(FlowGraphJson(Json::array(), Array({ LinkJson("Machine", "$Result", "Pose") })), condition), "Machine/Idle/$Result",
			"comes from 'Machine', which is no node of this graph");
		// Compiling needs the required results.
		CheckProblem(StateMachineContent(FlowGraphJson(Array({ NodeJson("r", "ReferencePose") }), Json::array()), condition), "Machine/Idle/$Result",
			"the result 'Pose' is not connected");
		CheckProblem(StateMachineContent(idle, FlowGraphJson(Json::array(), Json::array())), "Machine/Again/$Result", "the result 'Condition' is not connected");
	}

	TEST_CASE("Documents past the limits are refused")
	{
		// 4,097 nodes.
		Json nodes = Json::array();
		for (int index = 0; index < 4097; index++)
			nodes.push_back(NodeJson("n" + std::to_string(index), "Test.ConstFloat"));
		CheckProblem(GraphContentJson(std::move(nodes), Json::array()), "", "a document has at most 4096 nodes");

		// State machines nested 17 deep.
		Json graph = FlowGraphJson(Array({ NodeJson("leaf", "ReferencePose") }), Array({ LinkJson("leaf", "$Result", "Pose") }));
		for (int depth = 0; depth < 17; depth++)
		{
			const std::string id = "m" + std::to_string(depth);
			const Json machine = { { "EntryState", "s" + std::to_string(depth) }, { "States", Array({ { { "Id", "s" + std::to_string(depth) }, { "Name", "S" }, { "Graph", graph } } }) } };
			graph = FlowGraphJson(Array({ WithMembers(NodeJson(id, "Test.StateMachine"), { { "StateMachine", machine } }) }), Array({ LinkJson(id, "$Result", "Pose") }));
		}
		Json content = GraphContentJson(Json::array(), Json::array());
		content["Graph"] = graph;
		CheckProblem(content, "", "state machines nest at most 16 deep");

		// A chain of 4,000 value nodes compiles without recursion.
		Json chain = Array({ NodeJson("v0", "Test.ConstFloat", { { "Value", 1.0 } }) });
		Json links = Json::array();
		for (int index = 1; index < 4000; index++)
		{
			chain.push_back(NodeJson("v" + std::to_string(index), "Test.Add"));
			links.push_back(LinkJson("v" + std::to_string(index - 1), "v" + std::to_string(index), "A"));
		}
		chain.push_back(NodeJson("r", "ReferencePose"));
		chain.push_back(NodeJson("o", "Test.Offset"));
		links.push_back(LinkJson("v3999", "o", "Amount"));
		links.push_back(LinkJson("r", "o", "Input"));
		links.push_back(LinkJson("o", "$Result", "Pose"));
		const Ref<const AnimationGraphDefinition> definition = GraphTestHarness::Compile(GraphContentJson(chain, links), GetTestNodeRegistry());
		CHECK(definition->GetNodes().size() == 4002);
	}

	TEST_CASE("Compiling refuses unconnected results and inputs, and failed preparations")
	{
		CheckProblem(GraphContentJson(Array({ NodeJson("r", "ReferencePose") }), Json::array()), "$Result", "the graph's Pose result is not connected");
		CheckProblem(Single(NodeJson("o", "Test.Offset")), "o", "the input 'Input' is not connected");
		CheckProblem(Single(WithMembers(NodeJson("m", "Test.Blend"), { { "DynamicInputs", 2 } })), "m", "the input 'Source0' is not connected");
		CheckProblem(Single(NodeJson("p", "Test.Prepared", { { "Fail", true } })), "p", "the node was asked to fail");
		// What the result does not reach is not compiled, so it may be incomplete.
		Json content = Single(NodeJson("r", "ReferencePose"));
		content["Graph"]["Nodes"].push_back(NodeJson("scratch", "Test.Offset"));
		const Ref<const AnimationGraphDefinition> definition = GraphTestHarness::Compile(content, GetTestNodeRegistry());
		CHECK(definition->GetNodes().size() == 1);
		CHECK(definition->FindNode("scratch") == c_NoGraphNode);
	}

	TEST_CASE("Version 2 controllers load as graphs; version 1 keeps its path")
	{
		// Version 1, as before.
		std::string error;
		const Json version1 = { { "Strata", { { "Format", "AnimationController" }, { "Version", 1 } } },
			{ "AnimationController", { { "Parameters", Json::array() }, { "States", Array({ { { "Name", "Rest" }, { "Clip", nullptr } } }) }, { "Transitions", Json::array() } } } };
		const Ref<AnimationController> legacy = AnimationController::FromJson(version1, &error);
		REQUIRE_MESSAGE(legacy, error);
		CHECK_FALSE(legacy->IsGraph());
		CHECK(legacy->GetFormatVersion() == 1);
		CHECK(legacy->GetStates().size() == 1);
		CHECK(legacy->Serialize()["Strata"]["Version"] == 1);

		// Version 2 against the process registry.
		const Json content = Single(NodeJson("Rest", "ReferencePose"));
		const Json document = GraphControllerJson(content);
		const std::string text = JsonUtils::Dump(document);
		const std::vector<uint8_t> bytes(text.begin(), text.end());
		const Ref<AnimationController> graph = AnimationController::Deserialize(bytes, &error);
		REQUIRE_MESSAGE(graph, error);
		CHECK(graph->IsGraph());
		CHECK(graph->GetFormatVersion() == 2);
		CHECK(graph->GetStates().empty());
		CHECK(graph->GetGraph()->GetNodes().size() == 1);
		CHECK(graph->GetMemoryUsage().Cpu > 0);
		const Json serialized = graph->Serialize();
		CHECK(serialized["Strata"]["Version"] == 2);
		CHECK(serialized["AnimationController"] == graph->GetGraph()->GetData().ToJson(AnimationNodeRegistry::GetProcessRegistry()));
		CHECK(AnimationController::FromJson(serialized, &error));

		// Node types the process does not register are unknown there.
		CHECK_FALSE(AnimationController::FromJson(GraphControllerJson(Single(NodeJson("c", "Test.Clock"))), &error));
		CHECK(error == "c: unknown node type 'Test.Clock'");
		CHECK(AnimationController::FromJson(GraphControllerJson(Single(NodeJson("c", "Test.Clock"))), GetTestNodeRegistry(), &error));
		Json version3 = document;
		version3["Strata"]["Version"] = 3;
		CHECK_FALSE(AnimationController::FromJson(version3, &error));
		CHECK(error == "Unsupported animation controller version 3");

		// References: a version 2 document's scan reads its graph.
		std::vector<AssetHandle> references;
		CHECK(AssetDependencies::Scan(AssetType::AnimationController, bytes, references, &error));
		CHECK(references.empty());
		CHECK(AnimationController::CollectReferences(version1, references, &error));
		std::vector<uint8_t> broken = bytes;
		broken.resize(bytes.size() / 2);
		CHECK_FALSE(AssetDependencies::Scan(AssetType::AnimationController, broken, references, &error));
	}

	TEST_CASE("Damaged version 2 documents are refused without crashing")
	{
		const Json document = GraphControllerJson(MakeFullContent());
		const std::string text = JsonUtils::Dump(document, 1, '\t');
		std::string error;
		CHECK(AnimationController::FromJson(document, GetTestNodeRegistry(), &error));
		// Every 7th prefix, and single bytes changed, of the whole document.
		for (size_t length = 0; length < text.size(); length += 7)
		{
			const std::vector<uint8_t> prefix(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(length));
			CHECK_FALSE(AnimationController::Deserialize(prefix, &error));
		}
		std::string mutated = text;
		uint32_t state = 12345;
		for (int iteration = 0; iteration < 300; iteration++)
		{
			state = state * 1664525u + 1013904223u;
			const size_t position = state % mutated.size();
			const char original = mutated[position];
			mutated[position] = static_cast<char>("{}[]\":,0a-$"[state % 11]);
			const std::optional<Json> parsed = JsonUtils::Parse(mutated);
			if (parsed)
				AnimationController::FromJson(*parsed, GetTestNodeRegistry(), &error);
			mutated[position] = original;
		}
	}
}

TEST_SUITE("Animation.Graph.Schema")
{
	TEST_CASE("Per-input properties, lists and layer inputs round-trip and are checked")
	{
		const AnimationNodeRegistry& registry = GetTestNodeRegistry();
		Json layers = NodeJson("Layers", "Test.Layers", { { "Events", Array({ { { "ID", "Step" }, { "Time", 0.5 } } }) } });
		layers["DynamicInputs"] = Array({ { { "Weight", 0.25 }, { "Joint", "Elbow" } }, { { "Weight", 0.75 } } });
		const Json content = GraphContentJson(Array({ NodeJson("Base", "ReferencePose"), NodeJson("Over", "ReferencePose"), NodeJson("Layer", "Test.Layer"), layers }),
			Array({ LinkJson("Over", "Layer", "Input"), LinkJson("Base", "Layers", "Base"), LinkJson("Layer", "Layers", "Layer0"), LinkJson("Layers", "$Result", "Pose") }));
		AnimationGraphProblem problem;
		const std::optional<AnimationGraphData> data = AnimationGraphData::FromJson(content, registry, &problem);
		REQUIRE_MESSAGE(data, problem.ToString());
		const AnimationGraphNode& node = data->Graphs[0].Nodes[3];
		CHECK(node.DynamicInputs == 2);
		REQUIRE(node.DynamicInputProperties.size() == 2);
		CHECK(node.DynamicInputProperties[0] == std::vector<PropertyValue> { 0.25f, std::string("Elbow") });
		// What an input leaves out takes the default.
		CHECK(node.DynamicInputProperties[1] == std::vector<PropertyValue> { 0.75f, std::string() });
		REQUIRE(node.Lists.size() == 1);
		REQUIRE(node.Lists[0].Items.size() == 1);
		CHECK(node.Lists[0].Items[0] == std::vector<PropertyValue> { std::string("Step"), 0.5f });

		const Json written = data->ToJson(registry);
		CHECK(written["Graph"]["Nodes"][3]["DynamicInputs"].size() == 2);
		CHECK(written["Graph"]["Nodes"][3]["Properties"]["Events"][0]["ID"] == "Step");
		const std::optional<AnimationGraphData> again = AnimationGraphData::FromJson(written, registry, &problem);
		REQUIRE_MESSAGE(again, problem.ToString());
		CHECK(*again == *data);
		CHECK(again->ToJson(registry) == written);

		// A count gives every input the defaults; dynamic inputs of a type without properties stay a count.
		Json counted = content;
		counted["Graph"]["Nodes"][3]["DynamicInputs"] = 1;
		counted["Graph"]["Links"] = Array({ LinkJson("Base", "Layers", "Base"), LinkJson("Layers", "$Result", "Pose") });
		const std::optional<AnimationGraphData> defaults = AnimationGraphData::FromJson(counted, registry, &problem);
		REQUIRE_MESSAGE(defaults, problem.ToString());
		CHECK(defaults->Graphs[0].Nodes[3].DynamicInputProperties == std::vector<std::vector<PropertyValue>> { { 1.0f, std::string() } });
		CHECK(GraphTestHarness::GetProblem(counted, registry).empty());

		// Wrong per-input values, unknown members, too many list items and a layer read twice are refused.
		Json wrongValue = content;
		wrongValue["Graph"]["Nodes"][3]["DynamicInputs"][1]["Weight"] = 2.0;
		CheckProblem(wrongValue, "Layers/Layer1", "property 'Weight' must be between 0 and 1, not 2");
		Json unknownInputMember = content;
		unknownInputMember["Graph"]["Nodes"][3]["DynamicInputs"][0]["Speed"] = 1.0;
		CheckProblem(unknownInputMember, "Layers", "Speed");
		Json unknownField = content;
		unknownField["Graph"]["Nodes"][3]["Properties"]["Events"][0]["Bogus"] = 1;
		CheckProblem(unknownField, "Layers", "Bogus");
		Json longList = content;
		for (int item = 0; item < 4; item++)
			longList["Graph"]["Nodes"][3]["Properties"]["Events"].push_back({ { "ID", "Step" }, { "Time", 0.5 } });
		CheckProblem(longList, "Layers", "list 'Events' has at most 4 items");
		Json notAList = content;
		notAList["Graph"]["Nodes"][3]["Properties"]["Events"] = 3;
		CheckProblem(notAList, "Layers", "list 'Events' must be an array");
		Json twice = content;
		twice["Graph"]["Nodes"][3]["DynamicInputs"] = 2;
		twice["Graph"]["Links"].push_back(LinkJson("Layer", "Layers", "Layer1"));
		CheckProblem(twice, "Layer", "a layer feeds one input only");
		// A layer is no pose: it does not link to pose inputs.
		Json mismatch = content;
		mismatch["Graph"]["Links"] = Array({ LinkJson("Over", "Layer", "Input"), LinkJson("Layer", "Layers", "Base"), LinkJson("Layers", "$Result", "Pose") });
		CHECK_FALSE(GraphTestHarness::GetProblem(mismatch, registry).empty());

		// The registry describes per-input properties and lists to agents.
		const AnimationNodeDescriptor* descriptor = registry.Find("Test.Layers");
		REQUIRE(descriptor);
		CHECK(descriptor->FindList("Events") == 0);
		CHECK(descriptor->FindDynamicInputProperty("Weight") == 0);
		CHECK(descriptor->FindDynamicInputProperty("Speed") == -1);
	}

	TEST_CASE("Graphs that do not compile still load, keeping their data and the problem")
	{
		std::string error;
		// The result is left unconnected while the graph is edited.
		const Json open = GraphContentJson(Array({ NodeJson("Rest", "ReferencePose") }), Json::array());
		const Ref<AnimationController> controller = AnimationController::FromJson(GraphControllerJson(open), &error);
		REQUIRE_MESSAGE(controller, error);
		CHECK(controller->IsGraph());
		CHECK(controller->GetFormatVersion() == 2);
		REQUIRE(controller->GetGraphData());
		CHECK(controller->GetGraphData()->GetNodeCount() == 1);
		CHECK_FALSE(controller->GetGraph());
		CHECK(controller->GetGraphProblem() == "$Result: the graph's Pose result is not connected");
		CHECK(controller->Serialize()["AnimationController"] == controller->GetGraphData()->ToJson(AnimationNodeRegistry::GetProcessRegistry()));
		CHECK(controller->GetMemoryUsage().Cpu > 0);

		// A node type's Prepare refusing the graph is kept the same way.
		const Json refused = Single(NodeJson("p", "Test.Prepared", { { "Fail", true } }));
		const Ref<AnimationController> prepared = AnimationController::FromJson(GraphControllerJson(refused), GetTestNodeRegistry(), &error);
		REQUIRE_MESSAGE(prepared, error);
		CHECK_FALSE(prepared->GetGraph());
		CHECK(prepared->GetGraphProblem().find("the node was asked to fail") != std::string::npos);

		// Data that does not validate is still refused.
		CHECK_FALSE(AnimationController::FromJson(GraphControllerJson(Single(NodeJson("a", "Nope"))), &error));
		CHECK(error == "a: unknown node type 'Nope'");
	}
}
