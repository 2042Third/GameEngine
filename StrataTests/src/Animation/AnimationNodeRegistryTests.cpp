#include <doctest/doctest.h>

#include "Animation/JsonSchemaCheck.h"
#include "Animation/TestGraphNodes.h"
#include "Strata/Animation/Graph/AnimationGraphData.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/ReferencePoseNode.h"
#include "Strata/Reflection/PropertyJson.h"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	AnimationNodeDescriptor MakeValid(std::string name)
	{
		AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<ReferencePoseNode>(std::move(name), "Test", GraphValueType::Pose, "A pose");
		descriptor.MaxTasksPerUpdate = 1;
		return descriptor;
	}

	// Registers a variation of a valid descriptor in a fresh registry; the error, or "" when it registered.
	std::string RegisterError(AnimationNodeDescriptor descriptor)
	{
		AnimationNodeRegistry registry;
		std::string error;
		return registry.Register(std::move(descriptor), &error) ? std::string() : error;
	}

	// The node object of a node made with its type's defaults, in the document's canonical form.
	nlohmann::json DefaultNodeJson(const AnimationNodeRegistry& registry, const AnimationNodeDescriptor& descriptor)
	{
		AnimationGraphData data;
		std::optional<AnimationGraphNode> node = AnimationGraphData::MakeNode(registry, "Node", descriptor.Name);
		REQUIRE(node);
		const AnimationNodeDescriptor* machine = descriptor.IsStateMachine ? &descriptor : nullptr;
		if (machine)
		{
			// A machine needs a state.
			node->StateMachine = 0;
			AnimationStateMachine stateMachine;
			stateMachine.Node = "Node";
			stateMachine.EntryState = "State";
			AnimationGraphState state;
			state.Id = "State";
			state.Name = "State";
			for (const AnimationNodePropertyDescriptor& property : descriptor.StateProperties)
				state.Properties.push_back(property.Default);
			state.Graph = 1;
			stateMachine.States.push_back(state);
			data.StateMachines.push_back(stateMachine);
			AnimationFlowGraph stateGraph;
			stateGraph.Role = AnimationGraphRole::State;
			stateGraph.StateMachine = 0;
			data.Graphs.push_back(stateGraph);
		}
		// (References stay empty, as a new node's do: the document form is what matters here, not its validity.)
		data.Graphs[0].Nodes.push_back(*node);
		return data.ToJson(registry)["Graph"]["Nodes"][0];
	}

}

TEST_SUITE("Animation.Graph.Registry")
{
	TEST_CASE("The engine registers its node types in the process registry, frozen after registration")
	{
		AnimationNodeRegistry& registry = AnimationNodeRegistry::GetProcessRegistry();
		CHECK(registry.IsFrozen());
		const AnimationNodeDescriptor* reference = registry.Find("ReferencePose");
		REQUIRE(reference);
		CHECK(reference->Output == GraphValueType::Pose);
		CHECK(reference->Category == "Pose");
		CHECK(reference->DisplayName == "Reference Pose");
		CHECK(reference->MaxTasksPerUpdate == 1);
		CHECK_FALSE(registry.Find("Nope"));
		std::string error;
		CHECK_FALSE(registry.Register(MakeValid("Late"), &error));
		CHECK(error == "Animation node type 'Late': the registry is frozen (node types register while the engine's modules register)");
	}

	TEST_CASE("Every registered node type has a valid JSON Schema its default node satisfies")
	{
		for (const AnimationNodeRegistry* registry : { &AnimationNodeRegistry::GetProcessRegistry(), &GetTestNodeRegistry() })
		{
			REQUIRE_FALSE(registry->GetAll().empty());
			for (const AnimationNodeDescriptor* descriptor : registry->GetAll())
			{
				CAPTURE(descriptor->Name);
				std::string error;
				CHECK_MESSAGE(CheckJsonSchema(descriptor->Schema, &error), error);
				CHECK_MESSAGE(CheckJsonSchema(descriptor->PropertiesSchema, &error), error);
				CHECK(descriptor->Schema["properties"]["Type"]["enum"] == nlohmann::json::array({ descriptor->Name }));
				const nlohmann::json node = DefaultNodeJson(*registry, *descriptor);
				CHECK_MESSAGE(ValidateJsonSchema(descriptor->Schema, node, &error), error);
				for (const AnimationNodePropertyDescriptor& property : descriptor->Properties)
					CHECK(descriptor->PropertiesSchema["properties"][property.Info.Name]["default"] == PropertyValueToJson(property.Info, property.Default));
			}
			std::string error;
			CHECK_MESSAGE(CheckJsonSchema(registry->GetNodeSchema(), &error), error);
		}

		// The schemas refuse what documents refuse.
		const AnimationNodeDescriptor& offset = *GetTestNodeRegistry().Find("Test.Offset");
		CHECK_FALSE(ValidateJsonSchema(offset.PropertiesSchema, { { "Distance", 20 } }));
		CHECK_FALSE(ValidateJsonSchema(offset.PropertiesSchema, { { "Speed", 1 } }));
		CHECK_FALSE(ValidateJsonSchema(offset.PropertiesSchema, { { "Axis", "W" } }));
		CHECK(ValidateJsonSchema(offset.PropertiesSchema, { { "Distance", -2.5 }, { "Axis", "Z" } }));
		CHECK(offset.PropertiesSchema["properties"]["Distance"]["minimum"] == -10.0);
		CHECK(offset.PropertiesSchema["properties"]["Joint"]["description"].get<std::string>().find("joint of the skeleton") != std::string::npos);
		const AnimationNodeDescriptor& clock = *GetTestNodeRegistry().Find("Test.Clock");
		CHECK(ValidateJsonSchema(clock.PropertiesSchema, { { "Clip", nullptr } }));
		CHECK(ValidateJsonSchema(clock.PropertiesSchema, { { "Clip", "00000000000000AB" } }));
		const AnimationNodeDescriptor& blend = *GetTestNodeRegistry().Find("Test.Blend");
		CHECK_FALSE(ValidateJsonSchema(blend.Schema, { { "Id", "b" }, { "Type", "Test.Blend" }, { "DynamicInputs", 5 } }));
		CHECK_FALSE(ValidateJsonSchema(blend.Schema, { { "Id", "b" }, { "Type", "Test.Offset" } }));
		const AnimationNodeDescriptor& parameter = *GetTestNodeRegistry().Find("Test.Parameter");
		CHECK(parameter.PropertiesSchema["properties"]["Parameter"]["description"].get<std::string>().find("Float parameter") != std::string::npos);
		const AnimationNodeDescriptor& machine = *GetTestNodeRegistry().Find("Test.StateMachine");
		CHECK(machine.Schema["required"] == nlohmann::json::array({ "Id", "Type", "StateMachine" }));
		CHECK(machine.Schema["properties"]["StateMachine"]["properties"]["States"]["items"]["properties"]["Properties"]["properties"].contains("Speed"));
	}

	TEST_CASE("Descriptors that contradict themselves are refused")
	{
		CHECK(RegisterError(MakeValid("Fine")).empty());
		CHECK(RegisterError(MakeValid("Bad Name")).find("a type name has") != std::string::npos);
		CHECK(RegisterError(MakeValid("")).find("a type name has") != std::string::npos);
		{
			AnimationNodeRegistry registry;
			CHECK(registry.Register(MakeValid("Twice")));
			std::string error;
			CHECK_FALSE(registry.Register(MakeValid("Twice"), &error));
			CHECK(error == "Animation node type 'Twice': the name is taken");
			CHECK(registry.GetAll().size() == 1);
		}
		AnimationNodeDescriptor descriptor = MakeValid("X");
		descriptor.Output = GraphValueType::Unknown;
		CHECK(RegisterError(descriptor).find("it needs an output type") != std::string::npos);
		descriptor = MakeValid("X");
		descriptor.Instantiate = nullptr;
		CHECK(RegisterError(descriptor).find("it needs an instantiate function") != std::string::npos);
		descriptor = MakeValid("X");
		descriptor.InstanceAlignment = 3;
		CHECK(RegisterError(descriptor).find("alignment must be a power of two") != std::string::npos);
		descriptor = MakeValid("X");
		descriptor.Category.clear();
		CHECK(RegisterError(descriptor).find("it needs a category") != std::string::npos);
		descriptor = MakeValid("X");
		descriptor.MaxTasksPerUpdate = 17;
		CHECK(RegisterError(descriptor).find("at most 16 tasks") != std::string::npos);
		descriptor = MakeValid("X");
		descriptor.Inputs = { { "Input", GraphValueType::Pose, true, "" }, { "Input", GraphValueType::Float, true, "" } };
		CHECK(RegisterError(descriptor).find("input 'Input' is declared twice") != std::string::npos);
		descriptor = MakeValid("X");
		descriptor.Inputs = { { "Input", GraphValueType::Unknown, true, "" } };
		CHECK(RegisterError(descriptor).find("input 'Input' has no type") != std::string::npos);
		descriptor = MakeValid("X");
		descriptor.Inputs = { { "Source", GraphValueType::Pose, true, "" } };
		descriptor.DynamicInputs = AnimationDynamicPins { "Source", GraphValueType::Pose, 1, 4, "" };
		CHECK(RegisterError(descriptor).find("starts with the dynamic inputs' prefix") != std::string::npos);
		descriptor = MakeValid("X");
		descriptor.DynamicInputs = AnimationDynamicPins { "Source", GraphValueType::Pose, 5, 4, "" };
		CHECK(RegisterError(descriptor).find("Min <= Max") != std::string::npos);
		descriptor = MakeValid("X");
		descriptor.Properties = { AnimationNodeProperty::Float("Speed", 20.0f, 0.0f, 10.0f, "") };
		CHECK(RegisterError(descriptor).find("property 'Speed': its default must be between 0 and 10, not 20") != std::string::npos);
		descriptor = MakeValid("X");
		AnimationNodePropertyDescriptor named = AnimationNodeProperty::Parameter("Speed", GraphParameterTypeBit(GraphParameterType::Float), true, "");
		named.Default = std::string("Speed");
		descriptor.Properties = { named };
		CHECK(RegisterError(descriptor).find("names something by default") != std::string::npos);
		descriptor = MakeValid("X");
		descriptor.Properties = { AnimationNodeProperty::Parameter("Speed", 0, true, "") };
		CHECK(RegisterError(descriptor).find("accepts no parameter type") != std::string::npos);
		descriptor = MakeValid("X");
		descriptor.StateProperties = { AnimationNodeProperty::Bool("Loop", true, "") };
		CHECK(RegisterError(descriptor).find("only state machines") != std::string::npos);
		descriptor = MakeValid("X");
		descriptor.IsStateMachine = true;
		descriptor.StateResults = { { "Weight", GraphValueType::Float, true, "" } };
		CHECK(RegisterError(descriptor).find("a state's graph needs a required Pose result") != std::string::npos);
		descriptor = MakeAnimationNodeDescriptor<TestConstFloatNode>("X", "Test", GraphValueType::Float, "");
		descriptor.MaxTasksPerUpdate = 1;
		CHECK(RegisterError(descriptor).find("only pose nodes register pose tasks") != std::string::npos);
	}

	TEST_CASE("Dynamic pins resolve by name, and properties work as editors use them")
	{
		const AnimationNodeDescriptor& blend = *GetTestNodeRegistry().Find("Test.Blend");
		CHECK(blend.GetInputCount(3) == 3);
		CHECK(blend.GetInputName(2) == "Source2");
		const std::optional<AnimationNodeDescriptor::ResolvedPin> pin = blend.FindInput("Source2", 3);
		REQUIRE(pin);
		CHECK(pin->Index == 2);
		CHECK(pin->Type == GraphValueType::Pose);
		CHECK_FALSE(blend.FindInput("Source3", 3));
		CHECK_FALSE(blend.FindInput("Source01", 3));
		CHECK_FALSE(blend.FindInput("Source", 3));
		CHECK_FALSE(blend.FindInput("Sourcex", 3));

		const AnimationNodeDescriptor& offset = *GetTestNodeRegistry().Find("Test.Offset");
		CHECK(offset.FindInput("Amount", 0)->Required == false);
		CHECK(offset.FindProperty("Distance") == 1);
		CHECK(offset.FindProperty("Nope") == -1);
		// The property's getter and setter index the node's values; the inactive reason reads them by name.
		const PropertyInfo& distance = offset.Properties[1].Info;
		std::vector<PropertyValue> values = { false, 2.0f, std::string(), int32_t(0) };
		CHECK(std::get<float>(distance.GetValue(&values)) == 2.0f);
		distance.Setter(&values, PropertyValue(3.0f));
		CHECK(std::get<float>(values[1]) == 3.0f);
		AnimationNodePropertyView view { offset.Properties, values };
		CHECK(distance.GetInactiveReason(&view) == "Enabled is off");
		values[0] = true;
		CHECK(distance.GetInactiveReason(&view).empty());
		CHECK(offset.Properties[0].Info.GetInactiveReason(&view).empty());
		CHECK(view.Get<float>("Distance", 0.0f) == 3.0f);
		CHECK(view.Get<float>("Enabled", -1.0f) == -1.0f);
		CHECK(offset.Properties[1].Info.DisplayName == "Distance");
	}
}
