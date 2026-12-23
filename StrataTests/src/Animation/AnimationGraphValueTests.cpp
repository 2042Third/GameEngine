#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/RuntimeGraphTestNodes.h"
#include "Strata/Animation/Graph/Easing.h"
#include "Strata/Animation/Graph/FloatNodes.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	using Json = nlohmann::json;

	// A graph of value nodes whose root is a chain of Test.ValueRecorder nodes, each recording one node's value.
	class ValueGraphBuilder
	{
	public:
		void Add(Json node) { m_Nodes.push_back(std::move(node)); }
		void Link(const std::string& from, const std::string& to, const std::string& pin) { m_Links.push_back(LinkJson(from, to, pin)); }
		void Parameter(const std::string& name, const std::string& type, Json defaultValue = Json())
		{
			Json parameter = { { "Name", name }, { "Type", type } };
			if (!defaultValue.is_null())
				parameter["Default"] = std::move(defaultValue);
			m_Parameters.push_back(std::move(parameter));
		}
		// Records `from` at the recorder's pin (Float, Bool, ID or Vector); returns the recorder's index.
		uint32_t Record(const std::string& from, const std::string& pin)
		{
			const std::string id = "Recorder" + std::to_string(m_Recorders);
			m_Nodes.push_back(NodeJson(id, "Test.ValueRecorder"));
			Link(from, id, pin);
			if (m_Recorders > 0)
				Link("Recorder" + std::to_string(m_Recorders - 1), id, "Input");
			return m_Recorders++;
		}
		Json GetContent() const
		{
			Json links = m_Links;
			links.push_back(LinkJson("Recorder" + std::to_string(m_Recorders - 1), "$Result", "Pose"));
			return GraphContentJson(m_Nodes, links, m_Parameters);
		}
	private:
		Json m_Nodes = Json::array();
		Json m_Links = Json::array();
		Json m_Parameters = Json::array();
		uint32_t m_Recorders = 0;
	};

	class ValueGraph
	{
	public:
		explicit ValueGraph(const ValueGraphBuilder& builder)
			: m_Harness(builder.GetContent(), CreateArmSkeleton(), GetRuntimeTestNodeRegistry())
		{
		}

		GraphTestHarness& GetHarness() { return m_Harness; }
		void Update(float deltaTime = 0.1f) { m_Harness.Update(deltaTime); }
		const TestValueRecorderNode::Values& Get(uint32_t recorder)
		{
			GraphNode* node = m_Harness.GetInstance().GetNode(m_Harness.GetDefinition().FindNode("Recorder" + std::to_string(recorder)));
			REQUIRE(node);
			return static_cast<TestValueRecorderNode*>(node)->GetValues();
		}
		bool IsActive(const std::string& id)
		{
			const GraphNodeIndex index = m_Harness.GetDefinition().FindNode(id);
			const std::span<const GraphNodeIndex> active = m_Harness.GetInstance().GetActiveNodes();
			return std::find(active.begin(), active.end(), index) != active.end();
		}
	private:
		GraphTestHarness m_Harness;
	};

	const AnimationNodePropertyDescriptor& FindProperty(const AnimationNodeDescriptor& descriptor, std::string_view name)
	{
		const int32_t index = descriptor.FindProperty(name);
		REQUIRE(index >= 0);
		return descriptor.Properties[static_cast<size_t>(index)];
	}

	// What a property's InactiveReason says for a node of the type whose other properties are their defaults but `changed`.
	std::string InactiveReasonOf(const AnimationNodeDescriptor& descriptor, std::string_view property, std::string_view changed, PropertyValue value)
	{
		std::vector<PropertyValue> values;
		for (const AnimationNodePropertyDescriptor& each : descriptor.Properties)
			values.push_back(each.Info.Name == changed ? value : each.Default);
		const AnimationNodePropertyDescriptor& target = FindProperty(descriptor, property);
		REQUIRE(target.InactiveReason);
		return target.InactiveReason(AnimationNodePropertyView { descriptor.Properties, values });
	}

}

TEST_SUITE("Animation.Graph.Values")
{
	TEST_CASE("The value node types are registered in the process registry")
	{
		for (const char* name : { "ConstBool", "ConstFloat", "ConstID", "ConstVector", "And", "Or", "Not", "FloatCompare", "FloatRangeCompare", "FloatMath",
				 "FloatRemap", "FloatClamp", "FloatEase", "FloatSwitch", "IDCompare" })
		{
			CAPTURE(name);
			const AnimationNodeDescriptor* descriptor = AnimationNodeRegistry::GetProcessRegistry().Find(name);
			REQUIRE(descriptor);
			CHECK(descriptor->Output != GraphValueType::Pose);
			CHECK(descriptor->MaxTasksPerUpdate == 0);
		}
	}

	TEST_CASE("Constant nodes output their Value")
	{
		ValueGraphBuilder builder;
		builder.Add(NodeJson("F", "ConstFloat", { { "Value", 2.5 } }));
		builder.Add(NodeJson("B", "ConstBool", { { "Value", true } }));
		builder.Add(NodeJson("I", "ConstID", { { "Value", "Crouch" } }));
		builder.Add(NodeJson("V", "ConstVector", { { "Value", { 1.0, 2.0, 3.0 } } }));
		builder.Add(NodeJson("Empty", "ConstID"));
		builder.Record("F", "Float");
		builder.Link("B", "Recorder0", "Bool");
		builder.Link("I", "Recorder0", "ID");
		builder.Link("V", "Recorder0", "Vector");
		builder.Record("Empty", "ID");
		ValueGraph graph(builder);
		graph.Update();
		CHECK(graph.Get(0).Float == 2.5f);
		CHECK(graph.Get(0).Bool);
		CHECK(graph.Get(0).ID == MakeAnimationID("Crouch"));
		CHECK(graph.Get(0).Vector == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(graph.Get(1).ID == c_NoAnimationID);
	}

	TEST_CASE("And, Or and Not follow their truth tables over any number of inputs")
	{
		ValueGraphBuilder builder;
		for (const char* name : { "A", "B", "C" })
		{
			builder.Parameter(name, "Bool");
			builder.Add(NodeJson(std::string("Read") + name, "BoolParameter", { { "Parameter", name } }));
		}
		Json andNode = NodeJson("All", "And");
		andNode["DynamicInputs"] = 3;
		Json orNode = NodeJson("Any", "Or");
		orNode["DynamicInputs"] = 3;
		builder.Add(andNode);
		builder.Add(orNode);
		builder.Add(NodeJson("NotA", "Not"));
		for (int input = 0; input < 3; input++)
		{
			const std::string from = std::string("Read") + static_cast<char>('A' + input);
			builder.Link(from, "All", "Input" + std::to_string(input));
			builder.Link(from, "Any", "Input" + std::to_string(input));
		}
		builder.Link("ReadA", "NotA", "Input");
		builder.Record("All", "Bool");
		builder.Record("Any", "Bool");
		builder.Record("NotA", "Bool");
		ValueGraph graph(builder);
		for (int bits = 0; bits < 8; bits++)
		{
			const bool a = (bits & 1) != 0, b = (bits & 2) != 0, c = (bits & 4) != 0;
			CAPTURE(bits);
			graph.GetHarness().SetBool("A", a);
			graph.GetHarness().SetBool("B", b);
			graph.GetHarness().SetBool("C", c);
			graph.Update();
			CHECK(graph.Get(0).Bool == (a && b && c));
			CHECK(graph.Get(1).Bool == (a || b || c));
			CHECK(graph.Get(2).Bool == !a);
		}
		// And and Or take 2 to 16 inputs.
		ValueGraphBuilder one;
		Json single = NodeJson("All", "And");
		single["DynamicInputs"] = 1;
		one.Add(single);
		one.Record("All", "Bool");
		CHECK_FALSE(GraphTestHarness::GetProblem(one.GetContent(), GetRuntimeTestNodeRegistry()).empty());
	}

	TEST_CASE("FloatCompare compares with its Comparand input or its Value, and NearEqual within Epsilon")
	{
		ValueGraphBuilder builder;
		builder.Parameter("X", "Float");
		builder.Parameter("Y", "Float");
		builder.Add(NodeJson("ReadX", "FloatParameter", { { "Parameter", "X" } }));
		builder.Add(NodeJson("ReadY", "FloatParameter", { { "Parameter", "Y" } }));
		const char* comparisons[] = { "GreaterOrEqual", "LessOrEqual", "NearEqual", "Greater", "Less" };
		for (const char* comparison : comparisons)
		{
			builder.Add(NodeJson(std::string("Value") + comparison, "FloatCompare", { { "Comparison", comparison }, { "Value", 1.0 }, { "Epsilon", 0.25 } }));
			builder.Link("ReadX", std::string("Value") + comparison, "Input");
			builder.Record(std::string("Value") + comparison, "Bool");
		}
		builder.Add(NodeJson("WithComparand", "FloatCompare", { { "Comparison", "Less" }, { "Value", 100.0 } }));
		builder.Link("ReadX", "WithComparand", "Input");
		builder.Link("ReadY", "WithComparand", "Comparand");
		builder.Record("WithComparand", "Bool");
		ValueGraph graph(builder);
		for (const float x : { 0.5f, 0.8f, 1.0f, 1.2f, 2.0f })
		{
			CAPTURE(x);
			graph.GetHarness().SetFloat("X", x);
			graph.GetHarness().SetFloat("Y", 1.1f);
			graph.Update();
			CHECK(graph.Get(0).Bool == (x >= 1.0f));
			CHECK(graph.Get(1).Bool == (x <= 1.0f));
			CHECK(graph.Get(2).Bool == (std::abs(x - 1.0f) <= 0.25f));
			CHECK(graph.Get(3).Bool == (x > 1.0f));
			CHECK(graph.Get(4).Bool == (x < 1.0f));
			CHECK(graph.Get(5).Bool == (x < 1.1f));
		}
		const AnimationNodeDescriptor& descriptor = *AnimationNodeRegistry::GetProcessRegistry().Find("FloatCompare");
		CHECK_FALSE(InactiveReasonOf(descriptor, "Epsilon", "Comparison", int32_t(0)).empty());
		CHECK(InactiveReasonOf(descriptor, "Epsilon", "Comparison", int32_t(2)).empty());
	}

	TEST_CASE("FloatRangeCompare tests a closed or an open range")
	{
		ValueGraphBuilder builder;
		builder.Parameter("X", "Float");
		builder.Add(NodeJson("ReadX", "FloatParameter", { { "Parameter", "X" } }));
		builder.Add(NodeJson("Closed", "FloatRangeCompare", { { "Min", -1.0 }, { "Max", 2.0 } }));
		builder.Add(NodeJson("Open", "FloatRangeCompare", { { "Min", -1.0 }, { "Max", 2.0 }, { "Inclusive", false } }));
		builder.Link("ReadX", "Closed", "Input");
		builder.Link("ReadX", "Open", "Input");
		builder.Record("Closed", "Bool");
		builder.Record("Open", "Bool");
		ValueGraph graph(builder);
		for (const float x : { -2.0f, -1.0f, 0.0f, 2.0f, 2.5f })
		{
			CAPTURE(x);
			graph.GetHarness().SetFloat("X", x);
			graph.Update();
			CHECK(graph.Get(0).Bool == (x >= -1.0f && x <= 2.0f));
			CHECK(graph.Get(1).Bool == (x > -1.0f && x < 2.0f));
		}
	}

	TEST_CASE("FloatMath computes A op B, unary operators on A alone, and gives 0 for division by zero and overflows")
	{
		using Op = FloatMathNode::Operator;
		CHECK(FloatMathNode::Compute(Op::Add, 3.0f, 2.0f) == 5.0f);
		CHECK(FloatMathNode::Compute(Op::Subtract, 3.0f, 2.0f) == 1.0f);
		CHECK(FloatMathNode::Compute(Op::Multiply, 3.0f, 2.0f) == 6.0f);
		CHECK(FloatMathNode::Compute(Op::Divide, 3.0f, 2.0f) == 1.5f);
		CHECK(FloatMathNode::Compute(Op::Divide, 3.0f, 0.0f) == 0.0f);
		CHECK(FloatMathNode::Compute(Op::Divide, 3.0f, -1.0e-7f) == 0.0f);
		CHECK(FloatMathNode::Compute(Op::Modulo, 7.5f, 2.0f) == 1.5f);
		CHECK(FloatMathNode::Compute(Op::Modulo, -7.5f, 2.0f) == -1.5f);
		CHECK(FloatMathNode::Compute(Op::Modulo, 7.5f, 1.0e-7f) == 0.0f);
		CHECK(FloatMathNode::Compute(Op::Abs, -3.0f, 9.0f) == 3.0f);
		CHECK(FloatMathNode::Compute(Op::Negate, 3.0f, 9.0f) == -3.0f);
		CHECK(FloatMathNode::Compute(Op::Floor, -1.5f, 0.0f) == -2.0f);
		CHECK(FloatMathNode::Compute(Op::Ceiling, -1.5f, 0.0f) == -1.0f);
		CHECK(FloatMathNode::Compute(Op::IntegerPart, -1.5f, 0.0f) == -2.0f);
		CHECK(FloatMathNode::Compute(Op::FractionalPart, 2.25f, 0.0f) == 0.25f);
		CHECK(FloatMathNode::Compute(Op::FractionalPart, -2.25f, 0.0f) == -0.25f);
		CHECK(FloatMathNode::Compute(Op::InverseFractionalPart, 2.25f, 0.0f) == 0.75f);

		ValueGraphBuilder builder;
		builder.Parameter("X", "Float");
		builder.Parameter("Y", "Float");
		builder.Parameter("Z", "Float");
		builder.Add(NodeJson("ReadX", "FloatParameter", { { "Parameter", "X" } }));
		builder.Add(NodeJson("ReadY", "FloatParameter", { { "Parameter", "Y" } }));
		builder.Add(NodeJson("ReadZ", "FloatParameter", { { "Parameter", "Z" } }));
		builder.Add(NodeJson("MinusThree", "FloatMath", { { "Operator", "Subtract" }, { "ValueB", 3.0 } }));
		builder.Add(NodeJson("NegatedAbsolute", "FloatMath", { { "Operator", "Subtract" }, { "ValueB", 3.0 }, { "ReturnAbsolute", true }, { "ReturnNegated", true } }));
		builder.Add(NodeJson("Over", "FloatMath", { { "Operator", "Divide" } }));
		builder.Add(NodeJson("Huge", "FloatMath", { { "Operator", "Multiply" }, { "ValueB", 1.0e30 } }));
		builder.Add(NodeJson("Floor", "FloatMath", { { "Operator", "Floor" } }));
		for (const char* node : { "MinusThree", "NegatedAbsolute", "Over", "Huge", "Floor" })
		{
			builder.Link("ReadX", node, "A");
			builder.Record(node, "Float");
		}
		builder.Link("ReadY", "Over", "B");
		builder.Link("ReadZ", "Floor", "B");
		ValueGraph graph(builder);
		graph.GetHarness().SetFloat("X", 1.5f);
		graph.GetHarness().SetFloat("Y", 0.5f);
		graph.Update();
		CHECK(graph.Get(0).Float == -1.5f);
		CHECK(graph.Get(1).Float == -1.5f);
		CHECK(graph.Get(2).Float == 3.0f);
		CHECK(graph.Get(3).Float == 1.5f * 1.0e30f);
		CHECK(graph.Get(4).Float == 1.0f);
		// Floor reads A alone: its B input is not read.
		CHECK_FALSE(graph.IsActive("ReadZ"));
		CHECK(graph.IsActive("ReadY"));
		graph.GetHarness().SetFloat("X", 1.0e10f);
		graph.GetHarness().SetFloat("Y", 0.0f);
		graph.Update();
		CHECK(graph.Get(2).Float == 0.0f);
		// 1e10 * 1e30 overflows: not finite, so 0.
		CHECK(graph.Get(3).Float == 0.0f);

		const AnimationNodeDescriptor& descriptor = *AnimationNodeRegistry::GetProcessRegistry().Find("FloatMath");
		CHECK(InactiveReasonOf(descriptor, "ValueB", "Operator", int32_t(0)).empty());
		CHECK_FALSE(InactiveReasonOf(descriptor, "ValueB", "Operator", int32_t(static_cast<int32_t>(FloatMathNode::Operator::Abs))).empty());
	}

	TEST_CASE("FloatRemap carries a value between ranges, clamped, either way round; FloatClamp clamps")
	{
		CHECK(FloatRemapNode::Remap(3.0f, 2.0f, 4.0f, 10.0f, 0.0f) == 5.0f);
		CHECK(FloatRemapNode::Remap(1.0f, 2.0f, 4.0f, 10.0f, 0.0f) == 10.0f);
		CHECK(FloatRemapNode::Remap(5.0f, 2.0f, 4.0f, 10.0f, 0.0f) == 0.0f);
		CHECK(FloatRemapNode::Remap(3.5f, 4.0f, 2.0f, 0.0f, 1.0f) == 0.25f);
		// An input range of no length is a step at its start.
		CHECK(FloatRemapNode::Remap(1.9f, 2.0f, 2.0f, -1.0f, 1.0f) == -1.0f);
		CHECK(FloatRemapNode::Remap(2.0f, 2.0f, 2.0f, -1.0f, 1.0f) == 1.0f);
		CHECK(FloatRemapNode::Remap(1.0f, 0.0f, 1.0f, -std::numeric_limits<float>::max(), std::numeric_limits<float>::max()) == 0.0f);

		ValueGraphBuilder builder;
		builder.Parameter("X", "Float");
		builder.Add(NodeJson("ReadX", "FloatParameter", { { "Parameter", "X" } }));
		builder.Add(NodeJson("Remap", "FloatRemap", { { "InputBegin", 2.0 }, { "InputEnd", 4.0 }, { "OutputBegin", 10.0 }, { "OutputEnd", 0.0 } }));
		builder.Add(NodeJson("Clamp", "FloatClamp", { { "Min", 5.0 }, { "Max", -1.0 } }));
		builder.Link("ReadX", "Remap", "Input");
		builder.Link("ReadX", "Clamp", "Input");
		builder.Record("Remap", "Float");
		builder.Record("Clamp", "Float");
		ValueGraph graph(builder);
		for (const float x : { -3.0f, 2.5f, 3.0f, 9.0f })
		{
			CAPTURE(x);
			graph.GetHarness().SetFloat("X", x);
			graph.Update();
			CHECK(graph.Get(0).Float == FloatRemapNode::Remap(x, 2.0f, 4.0f, 10.0f, 0.0f));
			CHECK(graph.Get(1).Float == std::clamp(x, -1.0f, 5.0f));
		}
	}

	TEST_CASE("Easing curves start at 0, end at 1 and follow Esoterica's formulas")
	{
		for (uint32_t index = 0; index < Easing::c_OperationCount; index++)
		{
			const EasingOperation operation = static_cast<EasingOperation>(index);
			CAPTURE(Easing::GetNames()[index]);
			// Esoterica's Expo curves are off by 0.001 at one end.
			CHECK(std::abs(Easing::Evaluate(operation, 0.0f)) <= 2.0e-3f);
			CHECK(std::abs(Easing::Evaluate(operation, 1.0f) - 1.0f) <= 2.0e-3f);
			// Outside [0, 1] the fraction is clamped.
			CHECK(Easing::Evaluate(operation, -1.0f) == Easing::Evaluate(operation, 0.0f));
			CHECK(Easing::Evaluate(operation, 2.0f) == Easing::Evaluate(operation, 1.0f));
		}
		CHECK(Easing::Evaluate(EasingOperation::Linear, 0.3f) == 0.3f);
		CHECK(Easing::Evaluate(EasingOperation::InQuad, 0.5f) == 0.25f);
		CHECK(Easing::Evaluate(EasingOperation::OutQuad, 0.5f) == 0.75f);
		CHECK(Easing::Evaluate(EasingOperation::InOutCubic, 0.25f) == 0.0625f);
		CHECK(Easing::Evaluate(EasingOperation::InOutCubic, 0.75f) == 0.9375f);
		CHECK(Easing::Evaluate(EasingOperation::InSine, 0.5f) == doctest::Approx(1.0f - std::cos(glm::quarter_pi<float>())));
		CHECK(Easing::Evaluate(EasingOperation::InExpo, 0.5f) == doctest::Approx(std::pow(2.0f, -5.0f) - 0.001f));
		CHECK(Easing::Evaluate(EasingOperation::OutCirc, 0.5f) == doctest::Approx(std::sqrt(0.75f)));
		CHECK(Easing::Evaluate(EasingOperation::Linear, std::numeric_limits<float>::quiet_NaN()) == 0.0f);
		CHECK(Easing::Evaluate(static_cast<EasingOperation>(200), 0.4f) == 0.4f);
	}

	TEST_CASE("FloatEase follows its input over EaseTime, starting over when the input changes, computed once per update")
	{
		ValueGraphBuilder builder;
		builder.Parameter("X", "Float");
		builder.Add(NodeJson("ReadX", "FloatParameter", { { "Parameter", "X" } }));
		builder.Add(NodeJson("Ease", "FloatEase", { { "EaseTime", 1.0 } }));
		builder.Add(NodeJson("Instant", "FloatEase", { { "EaseTime", 0.0 } }));
		builder.Add(NodeJson("FromStart", "FloatEase", { { "EaseTime", 2.0 }, { "UseStartValue", true }, { "StartValue", 4.0 }, { "Easing", "OutQuad" } }));
		for (const char* node : { "Ease", "Instant", "FromStart" })
			builder.Link("ReadX", node, "Input");
		builder.Record("Ease", "Float");
		builder.Record("Instant", "Float");
		builder.Record("FromStart", "Float");
		// A second reader of Ease: it moves once per update however many read it.
		builder.Record("Ease", "Float");
		ValueGraph graph(builder);

		graph.Update(0.25f);
		CHECK(graph.Get(0).Float == 0.0f);
		CHECK(graph.Get(1).Float == 0.0f);
		// From 4 towards 0 for 0.25 of 2 seconds along OutQuad.
		CHECK(graph.Get(2).Float == doctest::Approx(4.0f + Easing::Evaluate(EasingOperation::OutQuad, 0.125f) * -4.0f));

		graph.GetHarness().SetFloat("X", 1.0f);
		graph.Update(0.25f);
		CHECK(graph.Get(0).Float == 0.25f);
		CHECK(graph.Get(3).Float == 0.25f);
		CHECK(graph.Get(1).Float == 1.0f);
		graph.Update(0.25f);
		CHECK(graph.Get(0).Float == 0.5f);
		// A new target eases from where the value is.
		graph.GetHarness().SetFloat("X", 0.0f);
		graph.Update(0.25f);
		CHECK(graph.Get(0).Float == 0.375f);
		graph.Update(10.0f);
		CHECK(graph.Get(0).Float == 0.0f);
		// Within 0.01 of its input it snaps to it.
		graph.GetHarness().SetFloat("X", 0.005f);
		graph.Update(0.0f);
		CHECK(graph.Get(0).Float == 0.005f);

		const AnimationNodeDescriptor& descriptor = *AnimationNodeRegistry::GetProcessRegistry().Find("FloatEase");
		CHECK_FALSE(InactiveReasonOf(descriptor, "StartValue", "UseStartValue", false).empty());
		CHECK(InactiveReasonOf(descriptor, "StartValue", "UseStartValue", true).empty());

		// A clip matched to the ground takes its rate from there.
		const AnimationNodeDescriptor& clip = *AnimationNodeRegistry::GetProcessRegistry().Find("Clip");
		CHECK(InactiveReasonOf(clip, "Speed", "MatchGroundSpeed", 0.0f).empty());
		CHECK_FALSE(InactiveReasonOf(clip, "Speed", "MatchGroundSpeed", 1.4f).empty());
	}

	TEST_CASE("FloatSwitch outputs the chosen input or value, reading only the chosen input")
	{
		ValueGraphBuilder builder;
		builder.Parameter("S", "Bool");
		builder.Add(NodeJson("ReadS", "BoolParameter", { { "Parameter", "S" } }));
		builder.Add(NodeJson("Seven", "ConstFloat", { { "Value", 7.0 } }));
		builder.Add(NodeJson("Switch", "FloatSwitch", { { "FalseValue", -2.0 } }));
		builder.Link("ReadS", "Switch", "Switch");
		builder.Link("Seven", "Switch", "True");
		builder.Record("Switch", "Float");
		ValueGraph graph(builder);
		graph.Update();
		CHECK(graph.Get(0).Float == -2.0f);
		CHECK_FALSE(graph.IsActive("Seven"));
		graph.GetHarness().SetBool("S", true);
		graph.Update();
		CHECK(graph.Get(0).Float == 7.0f);
		CHECK(graph.IsActive("Seven"));
	}

	TEST_CASE("IDCompare matches listed ids, none of them, or no id with an empty list")
	{
		ValueGraphBuilder builder;
		builder.Parameter("Stance", "ID");
		builder.Add(NodeJson("ReadStance", "IDParameter", { { "Parameter", "Stance" } }));
		builder.Add(NodeJson("Low", "IDCompare", { { "IDs", { { { "ID", "Crouch" } }, { { "ID", "Prone" } } } } }));
		builder.Add(NodeJson("NotCrouch", "IDCompare", { { "Comparison", "DoesNotMatch" }, { "IDs", { { { "ID", "Crouch" } } } } }));
		builder.Add(NodeJson("Unset", "IDCompare"));
		for (const char* node : { "Low", "NotCrouch", "Unset" })
		{
			builder.Link("ReadStance", node, "Input");
			builder.Record(node, "Bool");
		}
		ValueGraph graph(builder);
		graph.Update();
		CHECK_FALSE(graph.Get(0).Bool);
		CHECK(graph.Get(1).Bool);
		CHECK(graph.Get(2).Bool);
		graph.GetHarness().SetID("Stance", "Prone");
		graph.Update();
		CHECK(graph.Get(0).Bool);
		CHECK(graph.Get(1).Bool);
		CHECK_FALSE(graph.Get(2).Bool);
		graph.GetHarness().SetID("Stance", "Crouch");
		graph.Update();
		CHECK(graph.Get(0).Bool);
		CHECK_FALSE(graph.Get(1).Bool);
	}

	TEST_CASE("Node types are titled as people read them: a blend's dimension is one word")
	{
		// PascalCaseToDisplayName splits before a capital after a digit ("Blend1 D", the F2 shots).
		const AnimationNodeRegistry& registry = AnimationNodeRegistry::GetProcessRegistry();
		REQUIRE(registry.Find("Blend1D"));
		REQUIRE(registry.Find("Blend2D"));
		CHECK(registry.Find("Blend1D")->DisplayName == "Blend 1D");
		CHECK(registry.Find("Blend2D")->DisplayName == "Blend 2D");
	}
}
