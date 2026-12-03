#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/BlendGraphTestNodes.h"
#include "Animation/CoreGraphTestNodes.h"
#include "Animation/GraphTestHarness.h"
#include "Strata/Animation/AnimationBlender.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/BoneMaskTask.h"
#include "Strata/Animation/Graph/LayerNodes.h"
#include "Strata/Animation/Graph/PoseTask.h"
#include "Strata/Animation/Graph/SampledEvents.h"
#include "Strata/Animation/Graph/StateMachineNode.h"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// A real state machine as a layer's input: what the layer gives (its connected weight and mask) and what the states give
// multiply and combine, transitions blend both, and a state at weight 0 drops the layer's tasks and probes.

namespace
{

	using Json = nlohmann::json;

	constexpr float c_Step = 0.05f;
	constexpr float c_OuterWeight = 0.5f;
	constexpr float c_WeightA = 0.8f;
	constexpr float c_WeightB = 0.4f;

	Json Parameter(std::string name, std::string type, Json value)
	{
		return { { "Name", std::move(name) }, { "Type", std::move(type) }, { "Default", std::move(value) } };
	}

	// Mask 0, "Upper": the shoulder out, the elbow feathered, the wrist in. Mask 1, "Elbow": the elbow in, the wrist half.
	Json Masks()
	{
		return JsonArray({ { { "Name", "Upper" },
							   { "Weights", JsonArray({ { { "Joint", "Shoulder" }, { "Weight", 0.0 } }, { { "Joint", "Elbow" }, { "Weight", -1.0 } },
												{ { "Joint", "Wrist" }, { "Weight", 1.0 } } }) } },
			{ { "Name", "Elbow" },
				{ "Weights", JsonArray({ { { "Joint", "Shoulder" }, { "Weight", 1.0 } }, { { "Joint", "Elbow" }, { "Weight", 1.0 } },
								 { { "Joint", "Wrist" }, { "Weight", 0.5 } } }) } } });
	}

	// A state playing pose variant 1 (with the event "<id>Event"), its layer weight the parameter W<id>, and with `mask` its
	// layer bone mask.
	Json LayerState(const std::string& id, const std::string& mask, bool probe)
	{
		Json pose = NodeJson(id + "Pose", "TestBlends.Pose", { { "Variant", 1 }, { "Duration", 1.0 }, { "Markers", 0 }, { "Event", id + "Event" }, { "Move", 0.0 } });
		pose["Properties"]["Probe"] = probe;
		Json nodes = JsonArray({ std::move(pose), NodeJson(id + "Weight", "FloatParameter", { { "Parameter", "W" + id } }) });
		Json links = JsonArray({ LinkJson(id + "Pose", "$Result", "Pose"), LinkJson(id + "Weight", "$Result", "LayerWeight") });
		if (!mask.empty())
		{
			nodes.push_back(NodeJson(id + "Mask", "BoneMask", { { "Mask", mask } }));
			links.push_back(LinkJson(id + "Mask", "$Result", "LayerBoneMask"));
		}
		return { { "Id", id }, { "Name", id }, { "Graph", FlowGraphJson(std::move(nodes), std::move(links)) } };
	}

	// Base (variant 0) with a layer whose input is a StateMachine of A (mask Elbow) and B (no mask), A to B on Go over
	// 0.4 s; the layer's Weight is the parameter Outer and its mask Upper.
	Json MachineLayerGraph(float weightA, bool probe = false)
	{
		const Json transition = { { "Id", "AB" }, { "From", "A" }, { "To", "B" }, { "Properties", { { "Duration", 0.4 } } },
			{ "Graph", FlowGraphJson(JsonArray({ NodeJson("GoCondition", "BoolParameter", { { "Parameter", "Go" } }) }), JsonArray({ LinkJson("GoCondition", "$Result", "Condition") })) } };
		Json machine = NodeJson("Machine", "StateMachine");
		machine["StateMachine"] = { { "EntryState", "A" }, { "States", JsonArray({ LayerState("A", "Elbow", probe), LayerState("B", "", false) }) },
			{ "Transitions", JsonArray({ transition }) } };
		const Json nodes = JsonArray({ NodeJson("Base", "TestBlends.Pose", { { "Variant", 0 } }), std::move(machine), NodeJson("Outer", "FloatParameter", { { "Parameter", "Outer" } }),
			NodeJson("UpperMask", "BoneMask", { { "Mask", "Upper" } }), NodeJson("Layer", "Layer"), NodeJson("Blend", "LayerBlend") });
		const Json links = JsonArray({ LinkJson("Machine", "Layer", "Input"), LinkJson("Outer", "Layer", "Weight"), LinkJson("UpperMask", "Layer", "BoneMask"),
			LinkJson("Base", "Blend", "Base"), LinkJson("Layer", "Blend", "Layer0"), LinkJson("Blend", "$Result", "Pose") });
		const Json parameters = JsonArray({ Parameter("Outer", "Float", c_OuterWeight), Parameter("WA", "Float", weightA), Parameter("WB", "Float", c_WeightB),
			Parameter("Go", "Bool", false) });
		return GraphContentJson(nodes, links, parameters, Masks());
	}

	float LargestDifference(std::span<const JointPose> a, std::span<const JointPose> b)
	{
		REQUIRE(a.size() == b.size());
		float largest = 0.0f;
		for (size_t joint = 0; joint < a.size(); joint++)
		{
			largest = std::max(largest, glm::length(a[joint].Translation - b[joint].Translation));
			largest = std::max(largest, glm::length(a[joint].Scale - b[joint].Scale));
			largest = std::max(largest, glm::length(glm::vec4(a[joint].Rotation.x, a[joint].Rotation.y, a[joint].Rotation.z, a[joint].Rotation.w) -
				glm::vec4(b[joint].Rotation.x, b[joint].Rotation.y, b[joint].Rotation.z, b[joint].Rotation.w)));
		}
		return largest;
	}

	// The base laid over by variant 1 at `weight` through `mask`.
	std::vector<JointPose> Expected(GraphTestHarness& harness, float weight, const BoneMaskTaskList& mask)
	{
		const BoneMaskWeights weights(mask, &harness.GetInstance().GetBinding());
		REQUIRE(weights.IsValid());
		const std::vector<JointPose> base = GetFixedPose(0);
		std::vector<JointPose> result(base.size());
		AnimationBlender::OverlayBlend(base, GetFixedPose(1), weight, &weights, result);
		return result;
	}

	BoneMaskTaskList Combined(int8_t first, int8_t second)
	{
		BoneMaskTaskList list(BoneMaskTask::MakeMask(first));
		REQUIRE(list.CombineWith(BoneMaskTaskList(BoneMaskTask::MakeMask(second))));
		return list;
	}

	StateMachineNode& MachineOf(GraphTestHarness& harness)
	{
		return FindGraphNode<StateMachineNode>(harness, "Machine");
	}

}

TEST_SUITE("Animation.Graph.Layers")
{
	TEST_CASE("A state machine layer multiplies the layer's weight by its states' and combines the layer's mask with theirs")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		GraphTestHarness harness(MachineLayerGraph(c_WeightA), skeleton, GetBlendTestNodeRegistry());
		harness.Update(c_Step);
		CHECK(FindGraphNode<PoseLayerNode>(harness, "Layer").IsStateMachineLayer());
		CHECK(FindGraphNode<LayerBlendNode>(harness, "Blend").GetLayerWeight(0) == doctest::Approx(c_OuterWeight * c_WeightA));
		CHECK(LargestDifference(harness.GetPose(), Expected(harness, c_OuterWeight * c_WeightA, Combined(0, 1))) < 1.0e-5f);
		const SampledEvent* event = nullptr;
		for (const SampledEvent& each : harness.GetInstance().GetSampledEvents().GetEvents())
		{
			if (each.Name == "AEvent")
				event = &each;
		}
		REQUIRE(event);
		CHECK(event->Weight == doctest::Approx(c_OuterWeight * c_WeightA));
	}

	TEST_CASE("A transition in a state machine layer blends both states' weights and masks, each on top of what the layer gives")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		GraphTestHarness harness(MachineLayerGraph(c_WeightA), skeleton, GetBlendTestNodeRegistry());
		harness.Update(c_Step);
		harness.SetBool("Go", true);
		bool sawBlend = false;
		for (int frame = 0; frame < 12; frame++)
		{
			harness.Update(c_Step);
			const StateMachineTransition* transition = MachineOf(harness).GetActiveTransition();
			if (!transition)
				break;
			const float blend = transition->GetBlendWeight();
			CAPTURE(blend);
			sawBlend = sawBlend || (blend > 0.2f && blend < 0.8f);
			// The source: Outer times A's weight, Upper times A's Elbow mask. The target: Outer times B's, Upper alone.
			const float sourceWeight = c_OuterWeight * c_WeightA;
			const float targetWeight = c_OuterWeight * c_WeightB;
			const float weight = sourceWeight + (targetWeight - sourceWeight) * blend;
			CHECK(FindGraphNode<LayerBlendNode>(harness, "Blend").GetLayerWeight(0) == doctest::Approx(weight));
			BoneMaskTaskList mask = Combined(0, 1);
			REQUIRE(mask.BlendTo(BoneMaskTaskList(BoneMaskTask::MakeMask(0)), blend));
			CHECK(LargestDifference(harness.GetPose(), Expected(harness, weight, mask)) < 1.0e-4f);
		}
		CHECK(sawBlend);
		for (int frame = 0; frame < 12; frame++)
			harness.Update(c_Step);
		REQUIRE_FALSE(MachineOf(harness).IsInTransition());
		CHECK(FindGraphNode<LayerBlendNode>(harness, "Blend").GetLayerWeight(0) == doctest::Approx(c_OuterWeight * c_WeightB));
		CHECK(LargestDifference(harness.GetPose(), Expected(harness, c_OuterWeight * c_WeightB, BoneMaskTaskList(BoneMaskTask::MakeMask(0)))) < 1.0e-5f);
	}

	TEST_CASE("A state machine layer keeps a cached pose's weights and mask while it fades out, and a cut gives them once")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		GraphTestHarness harness(MachineLayerGraph(c_WeightA), skeleton, GetBlendTestNodeRegistry());
		harness.Update(c_Step);
		// Forcing A while A plays: the restarted A fades in from a cached pose of A, both with A's weight and mask.
		REQUIRE(AnimationGraphStates::Request(harness.GetInstance(), "A", 0.4f));
		harness.Update(c_Step);
		REQUIRE(MachineOf(harness).IsInTransition());
		REQUIRE(MachineOf(harness).GetActiveTransition()->IsSourceACachedPose());
		for (int frame = 0; frame < 5; frame++)
		{
			CHECK(FindGraphNode<LayerBlendNode>(harness, "Blend").GetLayerWeight(0) == doctest::Approx(c_OuterWeight * c_WeightA));
			harness.Update(c_Step);
		}
		// A cut: the dropped update's weights and mask go with it; the restarted state's apply once.
		REQUIRE(AnimationGraphStates::Request(harness.GetInstance(), "A", 0.0f));
		harness.Update(c_Step);
		CHECK_FALSE(MachineOf(harness).IsInTransition());
		CHECK(FindGraphNode<LayerBlendNode>(harness, "Blend").GetLayerWeight(0) == doctest::Approx(c_OuterWeight * c_WeightA));
		CHECK(LargestDifference(harness.GetPose(), Expected(harness, c_OuterWeight * c_WeightA, Combined(0, 1))) < 1.0e-5f);
	}

	TEST_CASE("The state queries answer for the base's machine before a layer's, whatever order the document lists them in")
	{
		// The layer graph with a machine of one state, Walk, as the blend's base, listed after the layer's machine.
		Json content = MachineLayerGraph(c_WeightA);
		Json& nodes = content["Graph"]["Nodes"];
		nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [](const Json& node) { return node["Id"] == "Base"; }), nodes.end());
		const Json walk = { { "Id", "Walk" }, { "Name", "Walk" },
			{ "Graph", FlowGraphJson(JsonArray({ NodeJson("WalkPose", "TestBlends.Pose", { { "Variant", 0 } }) }), JsonArray({ LinkJson("WalkPose", "$Result", "Pose") })) } };
		Json baseMachine = NodeJson("BaseMachine", "StateMachine");
		baseMachine["StateMachine"] = { { "EntryState", "Walk" }, { "States", JsonArray({ walk }) }, { "Transitions", Json::array() } };
		nodes.push_back(std::move(baseMachine));
		for (Json& link : content["Graph"]["Links"])
		{
			if (link["From"] == "Base")
				link["From"] = "BaseMachine";
		}

		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		GraphTestHarness harness(content, skeleton, GetBlendTestNodeRegistry());
		harness.Update(c_Step);
		REQUIRE(MachineOf(harness).GetActiveState() >= 0);
		// The compiled machines follow the result's inputs in pin order: the blend's Base before its layers.
		const AnimationGraphDefinition& definition = harness.GetDefinition();
		REQUIRE(definition.GetStateMachines().size() == 2);
		CHECK(definition.GetNode(definition.GetStateMachines()[0].Node).Id == "BaseMachine");
		const std::optional<AnimationGraphStates::Info> current = AnimationGraphStates::GetCurrent(harness.GetInstance());
		REQUIRE(current);
		CHECK(current->State == "Walk");
		// The layer's machine answers by its qualified names and in the held states.
		CHECK(AnimationGraphStates::FindMachine(harness.GetInstance(), "Machine/A", nullptr, nullptr) == &MachineOf(harness));
		const std::vector<AnimationGraphStates::HeldState> held = AnimationGraphStates::GetHeldStates(harness.GetInstance());
		REQUIRE(held.size() == 2);
		CHECK(held[0].State == "BaseMachine/Walk");
		CHECK(held[1].State == "Machine/A");
	}

	TEST_CASE("A state machine layer whose state gives weight 0 drops the layer's tasks and probes")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		GraphTestHarness harness(MachineLayerGraph(0.0f, true), skeleton, GetBlendTestNodeRegistry());
		harness.Update(c_Step);
		CHECK(LargestDifference(harness.GetPose(), GetFixedPose(0)) == 0.0f);
		CHECK(harness.GetInstance().GetTaskList().GetCount() == 1);
		CHECK(harness.GetInstance().GetProbeRequests().empty());
		CHECK(harness.GetInstance().GetProbes().GetRefusedCount() == 0);
		// At a weight above 0 the layer plays, with its probe.
		harness.SetFloat("WA", 0.6f);
		harness.Update(c_Step);
		CHECK(harness.GetInstance().GetTaskList().GetCount() > 1);
		CHECK(harness.GetInstance().GetProbeRequests().size() == 1);
	}
}
