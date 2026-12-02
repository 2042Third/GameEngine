#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/CoreGraphTestNodes.h"
#include "Animation/GraphTestHarness.h"
#include "Strata/Animation/Graph/ParameterNodes.h"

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

	// Two value sinks over the rest pose reading every parameter node: the first Float, Bool, ID, Vector and Target, the
	// second the trigger.
	Json ParameterGraph()
	{
		return GraphContentJson(
			Array({ NodeJson("Rest", "ReferencePose"), NodeJson("Sink", "Test.ValueSink"), NodeJson("TriggerSink", "Test.ValueSink"),
				NodeJson("Speed", "FloatParameter", { { "Parameter", "Speed" } }), NodeJson("Crouch", "BoolParameter", { { "Parameter", "Crouch" } }),
				NodeJson("Jump", "TriggerParameter", { { "Parameter", "Jump" } }), NodeJson("Stance", "IDParameter", { { "Parameter", "Stance" } }),
				NodeJson("Heading", "VectorParameter", { { "Parameter", "Heading" } }), NodeJson("LookAt", "TargetParameter", { { "Parameter", "LookAt" } }) }),
			Array({ LinkJson("Rest", "Sink", "Input"), LinkJson("Sink", "TriggerSink", "Input"), LinkJson("TriggerSink", "$Result", "Pose"),
				LinkJson("Speed", "Sink", "Float"), LinkJson("Crouch", "Sink", "Bool"), LinkJson("Stance", "Sink", "ID"), LinkJson("Heading", "Sink", "Vector"),
				LinkJson("LookAt", "Sink", "Target"), LinkJson("Jump", "TriggerSink", "Bool") }),
			Array({ { { "Name", "Speed" }, { "Type", "Float" }, { "Default", 1.5 } }, { { "Name", "Crouch" }, { "Type", "Bool" } },
				{ { "Name", "Jump" }, { "Type", "Trigger" } }, { { "Name", "Stance" }, { "Type", "ID" } }, { { "Name", "Heading" }, { "Type", "Vector" } },
				{ { "Name", "LookAt" }, { "Type", "Target" } } }));
	}

	template<typename T>
	T& GetNode(GraphTestHarness& harness, std::string_view id)
	{
		GraphNode* node = harness.GetInstance().GetNode(harness.GetDefinition().FindNode(id));
		REQUIRE(node);
		return *static_cast<T*>(node);
	}

}

TEST_SUITE("Animation.Graph.Parameters")
{
	TEST_CASE("Parameter nodes output the current value of the parameter they name, each of its type")
	{
		GraphTestHarness harness(ParameterGraph(), CreateArmSkeleton(), GetCoreTestNodeRegistry());
		const TestValueSinkNode& sink = GetNode<TestValueSinkNode>(harness, "Sink");
		const TestValueSinkNode& triggerSink = GetNode<TestValueSinkNode>(harness, "TriggerSink");
		CHECK(GetNode<FloatParameterNode>(harness, "Speed").GetParameterIndex() == harness.GetInstance().FindParameter("Speed"));
		CHECK(GetNode<TargetParameterNode>(harness, "LookAt").GetParameterIndex() == harness.GetInstance().FindParameter("LookAt"));

		// The defaults first.
		harness.Update(0.1f);
		CHECK(sink.GetValues().Float == 1.5f);
		CHECK_FALSE(sink.GetValues().Bool);
		CHECK(sink.GetValues().ID == c_NoAnimationID);
		CHECK(sink.GetValues().Vector == glm::vec3(0.0f));
		CHECK_FALSE(sink.GetValues().Target.IsSet());
		CHECK_FALSE(triggerSink.GetValues().Bool);

		AnimationTarget target;
		target.TargetKind = AnimationTarget::Kind::Joint;
		target.Joint = MakeAnimationID("Wrist");
		harness.SetFloat("Speed", -2.0f);
		harness.SetBool("Crouch", true);
		harness.SetBool("Jump", true);
		harness.SetID("Stance", "Guard");
		harness.SetVector("Heading", glm::vec3(1.0f, 2.0f, 3.0f));
		REQUIRE(harness.GetInstance().SetTarget(static_cast<uint32_t>(harness.GetInstance().FindParameter("LookAt")), target));
		harness.Update(0.1f);
		CHECK(sink.GetValues().Float == -2.0f);
		CHECK(sink.GetValues().Bool);
		CHECK(sink.GetValues().ID == MakeAnimationID("Guard"));
		CHECK(sink.GetValues().Vector == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(sink.GetValues().Target == target);
		CHECK(triggerSink.GetValues().Bool);
		// Reading does not consume a trigger: it stays set until a node acting on it consumes it.
		harness.Update(0.1f);
		CHECK(triggerSink.GetValues().Bool);
	}

	TEST_CASE("A trigger reads true until it is consumed")
	{
		GraphTestHarness harness(ParameterGraph(), CreateArmSkeleton(), GetCoreTestNodeRegistry());
		harness.SetBool("Jump", true);
		const TriggerParameterNode& trigger = GetNode<TriggerParameterNode>(harness, "Jump");
		std::vector<GraphParameterValue> values(harness.GetInstance().GetParameters().begin(), harness.GetInstance().GetParameters().end());
		GraphContext context;
		context.Parameters = values;
		context.UpdateID = 1;
		const size_t jump = static_cast<size_t>(trigger.GetParameterIndex());
		REQUIRE(jump < values.size());
		CHECK(values[jump].Bool);
		trigger.Consume(context);
		CHECK_FALSE(values[jump].Bool);
		// Other parameters are left as they were.
		CHECK(values[static_cast<size_t>(harness.GetInstance().FindParameter("Speed"))].Float == 1.5f);
		// Without parameters (an index past them) there is nothing to consume.
		GraphContext empty;
		trigger.Consume(empty);
	}

	TEST_CASE("Parameter nodes refuse parameters of other types")
	{
		const Json content = GraphContentJson(Array({ NodeJson("Rest", "ReferencePose"), NodeJson("Sink", "Test.ValueSink"), NodeJson("Speed", "BoolParameter", { { "Parameter", "Speed" } }) }),
			Array({ LinkJson("Rest", "Sink", "Input"), LinkJson("Speed", "Sink", "Bool"), LinkJson("Sink", "$Result", "Pose") }),
			Array({ { { "Name", "Speed" }, { "Type", "Float" } } }));
		CHECK_FALSE(GraphTestHarness::GetProblem(content, GetCoreTestNodeRegistry()).empty());
		const Json trigger = GraphContentJson(Array({ NodeJson("Rest", "ReferencePose"), NodeJson("Sink", "Test.ValueSink"), NodeJson("Jump", "BoolParameter", { { "Parameter", "Jump" } }) }),
			Array({ LinkJson("Rest", "Sink", "Input"), LinkJson("Jump", "Sink", "Bool"), LinkJson("Sink", "$Result", "Pose") }),
			Array({ { { "Name", "Jump" }, { "Type", "Trigger" } } }));
		CHECK_FALSE(GraphTestHarness::GetProblem(trigger, GetCoreTestNodeRegistry()).empty());
	}
}
