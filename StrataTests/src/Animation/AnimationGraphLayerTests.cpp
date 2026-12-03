#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/BlendGraphTestNodes.h"
#include "Animation/CoreGraphTestNodes.h"
#include "Animation/GraphTestHarness.h"
#include "Strata/Animation/AnimationBlender.h"
#include "Strata/Animation/Graph/AnimationGraphBinding.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/BoneMaskNodes.h"
#include "Strata/Animation/Graph/BoneMaskTask.h"
#include "Strata/Animation/Graph/ClipReferenceNode.h"
#include "Strata/Animation/Graph/LayerNodes.h"
#include "Strata/Animation/Graph/PoseTask.h"
#include "Strata/Animation/Graph/SampledEvents.h"
#include "Strata/Animation/Graph/SelectorNodes.h"
#include "Strata/Animation/Graph/SpeedScaleNodes.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	using Json = nlohmann::json;

	Json PoseJson(std::string id, int variant, float duration = 1.0f, int markers = 0, std::string event = std::string(), float move = 0.0f)
	{
		return NodeJson(std::move(id), "TestBlends.Pose", { { "Variant", variant }, { "Duration", duration }, { "Markers", markers }, { "Event", event }, { "Move", move } });
	}

	Json Parameter(std::string name, std::string type, Json value)
	{
		return { { "Name", std::move(name) }, { "Type", std::move(type) }, { "Default", std::move(value) } };
	}

	// "Upper": the shoulder out, the wrist in, the elbow feathered between them (0.5).
	Json UpperMask()
	{
		return JsonArray({ { { "Name", "Upper" },
			{ "Weights", JsonArray({ { { "Joint", "Shoulder" }, { "Weight", 0.0 } }, { { "Joint", "Elbow" }, { "Weight", -1.0 } }, { { "Joint", "Wrist" }, { "Weight", 1.0 } } }) } } });
	}

	// Base (variant 0) with one layer (variant 1 unless `layerPose` is given) laid over it; the layer's weight is the
	// Weight parameter and its mask the Upper mask when `masked`.
	Json LayerGraph(Json layerProperties, bool masked, float weight, Json basePose = PoseJson("Base", 0), Json layerPose = PoseJson("Over", 1),
		Json blendProperties = Json::object())
	{
		Json nodes = JsonArray({ std::move(basePose), std::move(layerPose), NodeJson("Weight", "FloatParameter", { { "Parameter", "Weight" } }),
			NodeJson("Layer", "Layer", std::move(layerProperties)), NodeJson("Blend", "LayerBlend", std::move(blendProperties)) });
		Json links = JsonArray({ LinkJson("Over", "Layer", "Input"), LinkJson("Weight", "Layer", "Weight"), LinkJson("Base", "Blend", "Base"),
			LinkJson("Layer", "Blend", "Layer0"), LinkJson("Blend", "$Result", "Pose") });
		if (masked)
		{
			nodes.push_back(NodeJson("Mask", "BoneMask", { { "Mask", "Upper" } }));
			links.push_back(LinkJson("Mask", "Layer", "BoneMask"));
		}
		return GraphContentJson(std::move(nodes), std::move(links), JsonArray({ Parameter("Weight", "Float", weight) }), UpperMask());
	}

	std::vector<JointPose> Overlay(const std::vector<JointPose>& base, const std::vector<JointPose>& layer, float weight, const BoneMaskWeights* mask)
	{
		std::vector<JointPose> result(base.size());
		AnimationBlender::OverlayBlend(base, layer, weight, mask, result);
		return result;
	}

	std::vector<JointPose> PoseOf(GraphTestHarness& harness)
	{
		return std::vector<JointPose>(harness.GetPose().begin(), harness.GetPose().end());
	}

	std::vector<float> MaskWeights(const BoneMaskTaskList& list, const AnimationGraphBinding& binding)
	{
		const BoneMaskWeights weights(list, &binding);
		REQUIRE(weights.IsValid());
		return { weights.GetWeight(0), weights.GetWeight(1), weights.GetWeight(2) };
	}

	const SampledEvent* FindEvent(GraphTestHarness& harness, std::string_view name)
	{
		for (const SampledEvent& event : harness.GetInstance().GetSampledEvents().GetEvents())
		{
			if (event.Name == name)
				return &event;
		}
		return nullptr;
	}

	struct RollbackAnyTask
	{
		static constexpr const char* c_Name = "RollbackAny";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;
		static bool Execute(const RollbackAnyTask&, PoseTaskExecution& execution) { return execution.GetNewPoseBuffer() != nullptr; }
	};

	struct RollbackPostTask
	{
		static constexpr const char* c_Name = "RollbackPost";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::PostPhysics;
		static bool Execute(const RollbackPostTask&, PoseTaskExecution& execution) { return execution.GetNewPoseBuffer() != nullptr; }
	};

	Json WithMachine(Json node, Json machine)
	{
		node["StateMachine"] = std::move(machine);
		return node;
	}

	struct StateMachineLayerOptions
	{
		Json LayerProperties = Json::object();
		float LayerWeight = -1.0f; // The layer's Weight input (the parameter Outer); below 0: unconnected
		bool Probe = false;        // The state's pose requests a probe
		bool MachineMask = true;   // The machine gives the Upper mask
	};

	// A LayerBlend over Base whose layer is a state machine of one state playing variant 1, with that state's LayerWeight
	// (the parameter Weight) and the Upper mask given by the machine.
	Json StateMachineLayerGraph(float stateWeight, const StateMachineLayerOptions& options = StateMachineLayerOptions())
	{
		Json statePose = PoseJson("StatePose", 1, 1.0f, 0, "State");
		statePose["Properties"]["Probe"] = options.Probe;
		const Json state = FlowGraphJson(JsonArray({ std::move(statePose), NodeJson("StateWeight", "FloatParameter", { { "Parameter", "Weight" } }) }),
			JsonArray({ LinkJson("StatePose", "$Result", "Pose"), LinkJson("StateWeight", "$Result", "LayerWeight") }));
		const Json machine = { { "EntryState", "Act" }, { "States", JsonArray({ { { "Id", "Act" }, { "Name", "Act" }, { "Graph", state } } }) },
			{ "Transitions", Json::array() } };
		const Json machineProperties = options.MachineMask ? Json { { "Mask", "Upper" } } : Json::object();
		Json nodes = JsonArray({ PoseJson("Base", 0, 1.0f, 0, "Base"), WithMachine(NodeJson("Machine", "TestBlends.LayerMachine", machineProperties), machine),
			NodeJson("Layer", "Layer", options.LayerProperties), NodeJson("Blend", "LayerBlend") });
		Json links = JsonArray({ LinkJson("Machine", "Layer", "Input"), LinkJson("Base", "Blend", "Base"), LinkJson("Layer", "Blend", "Layer0"),
			LinkJson("Blend", "$Result", "Pose") });
		Json parameters = JsonArray({ Parameter("Weight", "Float", stateWeight) });
		if (options.LayerWeight >= 0.0f)
		{
			nodes.push_back(NodeJson("Outer", "FloatParameter", { { "Parameter", "Outer" } }));
			links.push_back(LinkJson("Outer", "Layer", "Weight"));
			parameters.push_back(Parameter("Outer", "Float", options.LayerWeight));
		}
		return GraphContentJson(std::move(nodes), std::move(links), std::move(parameters), UpperMask());
	}

}

TEST_SUITE("Animation.Graph.Layers")
{
	TEST_CASE("A masked overlay layer keeps the joints its mask leaves out bit for bit and feathers the others")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		for (const float weight : { 1.0f, 0.6f, 0.25f })
		{
			CAPTURE(weight);
			GraphTestHarness harness(LayerGraph({ { "BlendMode", "Overlay" } }, true, weight), skeleton, GetBlendTestNodeRegistry());
			harness.Update(0.1f);
			const std::vector<JointPose> pose = PoseOf(harness);
			const std::vector<JointPose> base = GetFixedPose(0);
			const std::vector<JointPose> layer = GetFixedPose(1);
			// The shoulder is out of the mask: the base's, bit for bit.
			CHECK(pose[0] == base[0]);
			const BoneMaskTaskList list(BoneMaskTask::MakeMask(0));
			const BoneMaskWeights mask(list, &harness.GetInstance().GetBinding());
			CHECK(mask.GetWeight(1) == doctest::Approx(0.5f));
			CHECK(pose == Overlay(base, layer, weight, &mask));
			// The feathered elbow is halfway (its scale goes from 1 to 3 along X); the wrist fully the layer's at weight 1.
			CHECK(pose[1].Scale.x == doctest::Approx(1.0f + 2.0f * 0.5f * weight));
			CHECK(pose[2].Translation.y == doctest::Approx(1.0f + weight));
			CHECK(pose[2].Scale.x == doctest::Approx(1.0f - 0.5f * weight));
			CHECK(FindGraphNode<LayerBlendNode>(harness, "Blend").GetLayerWeight(0) == weight);
		}
		// Unmasked, the layer reaches every joint.
		GraphTestHarness unmasked(LayerGraph({ { "BlendMode", "Overlay" } }, false, 0.6f), skeleton, GetBlendTestNodeRegistry());
		unmasked.Update(0.1f);
		CHECK(PoseOf(unmasked) == Overlay(GetFixedPose(0), GetFixedPose(1), 0.6f, nullptr));
	}

	TEST_CASE("An additive layer adds onto a reference pose, and a source without a pose inside it stands as the zero pose")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const std::vector<JointPose>& rest = skeleton->GetRestPose();
		{
			GraphTestHarness harness(LayerGraph({ { "BlendMode", "Additive" } }, false, 0.5f, NodeJson("Base", "ReferencePose"), PoseJson("Over", 2)), skeleton,
				GetBlendTestNodeRegistry());
			harness.Update(0.1f);
			std::vector<JointPose> expected(rest.size());
			AnimationBlender::AdditiveBlend(rest, GetFixedPose(2), 0.5f, nullptr, expected);
			CHECK(PoseOf(harness) == expected);
			CHECK(harness.GetPose()[0].Translation.x == doctest::Approx(0.5f));
		}
		{
			// Masked: the shoulder keeps the rest pose bit for bit.
			GraphTestHarness harness(LayerGraph({ { "BlendMode", "Additive" } }, true, 1.0f, NodeJson("Base", "ReferencePose"), PoseJson("Over", 2)), skeleton,
				GetBlendTestNodeRegistry());
			harness.Update(0.1f);
			CHECK(harness.GetPose()[0] == rest[0]);
			CHECK(harness.GetPose()[1].Scale.y == doctest::Approx(1.5f));
		}
		{
			// A Blend1D in the additive layer, half way between a source without a pose and the additive pose: the missing
			// source is the zero pose, so half the additive pose is added (the elbow grows by 0.5 along Y, not 1 along X too).
			const Json content = GraphContentJson(
				JsonArray({ NodeJson("Base", "ReferencePose"), PoseJson("None", -1), PoseJson("Add", 2), NodeJson("Half", "FloatParameter", { { "Parameter", "Half" } }),
					{ { "Id", "Mix" }, { "Type", "Blend1D" }, { "DynamicInputs", JsonArray({ { { "Value", 0.0 } }, { { "Value", 1.0 } } }) } },
					NodeJson("Layer", "Layer", { { "BlendMode", "Additive" } }), NodeJson("Blend", "LayerBlend") }),
				JsonArray({ LinkJson("Half", "Mix", "Parameter"), LinkJson("None", "Mix", "Source0"), LinkJson("Add", "Mix", "Source1"), LinkJson("Mix", "Layer", "Input"),
					LinkJson("Base", "Blend", "Base"), LinkJson("Layer", "Blend", "Layer0"), LinkJson("Blend", "$Result", "Pose") }),
				JsonArray({ Parameter("Half", "Float", 0.5) }));
			GraphTestHarness harness(content, skeleton, GetBlendTestNodeRegistry());
			harness.Update(0.1f);
			CHECK(harness.GetPose()[1].Scale.x == doctest::Approx(1.0f));
			CHECK(harness.GetPose()[1].Scale.y == doctest::Approx(1.5f));
			CHECK(harness.GetPose()[0].Translation.x == doctest::Approx(0.5f));
		}
	}

	TEST_CASE("Layer events are weighted by the layer and ignored when the layer ignores events")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		for (const bool ignore : { false, true })
		{
			CAPTURE(ignore);
			GraphTestHarness harness(LayerGraph({ { "IgnoreEvents", ignore } }, false, 0.4f, PoseJson("Base", 0, 1.0f, 0, "BaseStep"), PoseJson("Over", 1, 1.0f, 0, "Wave")),
				skeleton, GetBlendTestNodeRegistry());
			harness.Update(0.1f);
			const SampledEvent* base = FindEvent(harness, "BaseStep");
			const SampledEvent* wave = FindEvent(harness, "Wave");
			REQUIRE(base);
			REQUIRE(wave);
			CHECK(base->Weight == 1.0f);
			CHECK_FALSE(base->IsIgnored);
			CHECK(wave->Weight == doctest::Approx(0.4f));
			CHECK(wave->IsIgnored == ignore);
			// The blend's range holds both.
			CHECK(harness.GetInstance().GetLastResult().Events.GetLength() == 2);
		}
	}

	TEST_CASE("A layer at weight 0 does not play; a state machine layer plays and its states multiply into its weight and mask")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		{
			GraphTestHarness harness(LayerGraph(Json::object(), false, 0.0f, PoseJson("Base", 0), PoseJson("Over", 1, 1.0f, 0, "Wave")), skeleton, GetBlendTestNodeRegistry());
			harness.Update(0.1f);
			CHECK(PoseOf(harness) == GetFixedPose(0));
			CHECK(harness.GetInstance().GetTaskList().GetCount() == 1);
			CHECK(FindEvent(harness, "Wave") == nullptr);
		}
		{
			// The machine's state sets weight 0: the layer played (its event is there, ignored) but its tasks and the probe
			// its pose requested are dropped.
			StateMachineLayerOptions options;
			options.Probe = true;
			GraphTestHarness harness(StateMachineLayerGraph(0.0f, options), skeleton, GetBlendTestNodeRegistry());
			harness.Update(0.1f);
			CHECK(PoseOf(harness) == GetFixedPose(0));
			CHECK(harness.GetInstance().GetTaskList().GetCount() == 1);
			CHECK(harness.GetInstance().GetProbeRequests().empty());
			CHECK(harness.GetInstance().GetProbes().GetRefusedCount() == 0);
			const SampledEvent* state = FindEvent(harness, "State");
			REQUIRE(state);
			CHECK(state->IsIgnored);
			CHECK(state->Weight == 0.0f);
		}
		{
			// Weight 0.7 and the Upper mask, both from the machine; the probe of a layer that plays stays.
			StateMachineLayerOptions options;
			options.Probe = true;
			GraphTestHarness harness(StateMachineLayerGraph(0.7f, options), skeleton, GetBlendTestNodeRegistry());
			harness.Update(0.1f);
			CHECK(harness.GetInstance().GetProbeRequests().size() == 1);
			const BoneMaskTaskList list(BoneMaskTask::MakeMask(0));
			const BoneMaskWeights mask(list, &harness.GetInstance().GetBinding());
			CHECK(PoseOf(harness) == Overlay(GetFixedPose(0), GetFixedPose(1), 0.7f, &mask));
			CHECK(FindGraphNode<LayerBlendNode>(harness, "Blend").GetLayerWeight(0) == doctest::Approx(0.7f));
			const SampledEvent* state = FindEvent(harness, "State");
			REQUIRE(state);
			CHECK_FALSE(state->IsIgnored);
			CHECK(state->Weight == doctest::Approx(0.7f));
			CHECK(FindGraphNode<PoseLayerNode>(harness, "Layer").IsStateMachineLayer());
		}
		{
			// A connected Weight scales what the states give: 0.5 times the state's 0.7.
			StateMachineLayerOptions options;
			options.LayerWeight = 0.5f;
			GraphTestHarness harness(StateMachineLayerGraph(0.7f, options), skeleton, GetBlendTestNodeRegistry());
			harness.Update(0.1f);
			const BoneMaskTaskList list(BoneMaskTask::MakeMask(0));
			const BoneMaskWeights mask(list, &harness.GetInstance().GetBinding());
			CHECK(FindGraphNode<LayerBlendNode>(harness, "Blend").GetLayerWeight(0) == doctest::Approx(0.35f));
			CHECK(PoseOf(harness) == Overlay(GetFixedPose(0), GetFixedPose(1), 0.5f * 0.7f, &mask));
			// At 0 the machine still plays (its transitions run), and the layer is dropped.
			harness.SetFloat("Outer", 0.0f);
			harness.Update(0.1f);
			CHECK(PoseOf(harness) == GetFixedPose(0));
			const std::span<const GraphNodeIndex> active = harness.GetInstance().GetActiveNodes();
			CHECK(std::find(active.begin(), active.end(), harness.GetDefinition().FindNode("Machine")) != active.end());
		}
	}

	TEST_CASE("Rolling a task list back drops the tasks and refusals after the marker, and their post-physics stage")
	{
		PoseTaskList tasks(3);
		const PoseTaskIndex base = tasks.Register(0, RollbackAnyTask {});
		const PoseTaskList::Marker marker = tasks.GetMarker();
		tasks.Register(1, RollbackAnyTask {});
		tasks.Register(1, RollbackPostTask {});
		// Full: refused and counted.
		CHECK(tasks.Register(1, RollbackAnyTask {}) == c_NoPoseTask);
		CHECK(tasks.GetRefusedCount() == 1);
		CHECK(tasks.HasPostPhysicsTasks());
		tasks.Rollback(marker);
		CHECK(tasks.GetCount() == 1);
		CHECK(tasks.GetRefusedCount() == 0);
		CHECK_FALSE(tasks.HasPostPhysicsTasks());
		// Tasks registered after the rollback take the freed places and may depend on what was kept.
		CHECK(tasks.Register(2, RollbackPostTask {}, { base }) == 1);
		CHECK(tasks.HasPostPhysicsTasks());
		// A marker at or past the count changes nothing.
		tasks.Rollback(PoseTaskList::Marker { 5, 0 });
		CHECK(tasks.GetCount() == 2);
		CHECK(tasks.HasPostPhysicsTasks());
		tasks.Rollback(PoseTaskList::Marker());
		CHECK(tasks.GetCount() == 0);
	}

	TEST_CASE("Rolling a probe buffer back drops the requests and refusals after the marker")
	{
		GraphProbeBuffer probes(2);
		CHECK(probes.Request(GraphProbeRequest()) == 0);
		const GraphProbeBuffer::Marker marker = probes.GetMarker();
		CHECK(probes.Request(GraphProbeRequest()) == 1);
		CHECK(probes.Request(GraphProbeRequest()) == c_NoGraphProbe);
		CHECK(probes.GetRefusedCount() == 1);
		probes.Rollback(marker);
		CHECK(probes.GetRequests().size() == 1);
		CHECK(probes.GetResults().size() == 1);
		CHECK(probes.GetRefusedCount() == 0);
		// The freed place is requested again.
		CHECK(probes.Request(GraphProbeRequest()) == 1);
		probes.Rollback(GraphProbeBuffer::Marker { 5, 0 });
		CHECK(probes.GetRequests().size() == 2);
	}

	TEST_CASE("A synchronized layer follows the base's sync track; an unsynchronized one its own time")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		for (const bool synchronized : { true, false })
		{
			CAPTURE(synchronized);
			GraphTestHarness harness(LayerGraph({ { "IsSynchronized", synchronized } }, false, 0.5f, PoseJson("Base", 0, 2.0f, 4), PoseJson("Over", 1, 0.7f, 2)),
				skeleton, GetBlendTestNodeRegistry());
			const PoseNode& base = FindGraphNode<PoseNode>(harness, "Base");
			const PoseNode& over = FindGraphNode<PoseNode>(harness, "Over");
			const LayerBlendNode& blend = FindGraphNode<LayerBlendNode>(harness, "Blend");
			float ownTime = 0.0f;
			for (const float step : { 0.1f, 0.33f, 0.05f, 1.2f, 0.4f })
			{
				harness.Update(step);
				CHECK(blend.GetCurrentTime() == base.GetCurrentTime());
				CHECK(blend.GetDuration() == base.GetDuration());
				ownTime = std::fmod(ownTime + step / 0.7f, 1.0f);
				if (synchronized)
				{
					const SyncTrackTime baseTime = base.GetSyncTrack().GetTime(base.GetCurrentTime());
					const SyncTrackTime overTime = over.GetSyncTrack().GetTime(over.GetCurrentTime());
					CHECK(over.GetSyncTrack().GetEventID(overTime.EventIndex) == base.GetSyncTrack().GetEventID(baseTime.EventIndex));
					CHECK(overTime.PercentageThrough == doctest::Approx(baseTime.PercentageThrough).epsilon(1.0e-3));
				}
				else
				{
					CHECK(over.GetCurrentTime() == doctest::Approx(ownTime).epsilon(1.0e-3));
				}
			}
		}
	}

	TEST_CASE("Root motion is the base's, or blends in each layer's by its weight times its root motion weight")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		struct Case
		{
			const char* Mode;
			bool OnlyBase;
			float Expected;
		};
		// Base moves 1, the layer 3, at weight 0.5 and root motion weight 0.5 (a share of 0.25).
		for (const Case& test : { Case { "Overlay", true, 1.0f }, Case { "Overlay", false, 1.5f }, Case { "Additive", false, 1.75f } })
		{
			CAPTURE(test.Mode);
			CAPTURE(test.OnlyBase);
			const int layerVariant = std::string_view(test.Mode) == "Additive" ? 2 : 1;
			Json content = LayerGraph({ { "BlendMode", test.Mode } }, false, 0.5f, PoseJson("Base", 0, 1.0f, 0, "", 1.0f), PoseJson("Over", layerVariant, 1.0f, 0, "", 3.0f),
				{ { "OnlySampleBaseRootMotion", test.OnlyBase } });
			content["Graph"]["Nodes"].push_back(NodeJson("RootWeight", "FloatParameter", { { "Parameter", "RootWeight" } }));
			content["Graph"]["Links"].push_back(LinkJson("RootWeight", "Layer", "RootMotionWeight"));
			content["Parameters"].push_back(Parameter("RootWeight", "Float", 0.5));
			GraphTestHarness harness(content, skeleton, GetBlendTestNodeRegistry());
			const PoseNodeResult result = harness.Update(0.1f);
			CHECK(result.RootMotionDelta.Translation.x == doctest::Approx(test.Expected));
		}
	}

	TEST_CASE("A model-space layer keeps the masked joints' orientation in the model and needs a mask")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		{
			GraphTestHarness harness(LayerGraph({ { "BlendMode", "ModelSpace" } }, true, 0.8f), skeleton, GetBlendTestNodeRegistry());
			harness.Update(0.1f);
			const BoneMaskTaskList list(BoneMaskTask::MakeMask(0));
			const BoneMaskWeights mask(list, &harness.GetInstance().GetBinding());
			std::vector<JointPose> expected(3);
			std::vector<JointPose> scratch0(3);
			std::vector<JointPose> scratch1(3);
			AnimationBlender::ModelSpaceBlend(skeleton->GetParents(), GetFixedPose(0), GetFixedPose(1), 0.8f, &mask, expected, scratch0, scratch1);
			CHECK(PoseOf(harness) == expected);
			CHECK(harness.GetPose()[0] == GetFixedPose(0)[0]);
		}
		// Without a mask the graph does not compile, but a state machine layer may get its mask from its states: one whose
		// states give none is an overlay (as Esoterica's falls back).
		const std::string problem = GraphTestHarness::GetProblem(LayerGraph({ { "BlendMode", "ModelSpace" } }, false, 0.8f), GetBlendTestNodeRegistry());
		CHECK(problem.find("needs a bone mask") != std::string::npos);
		StateMachineLayerOptions options;
		options.LayerProperties = { { "BlendMode", "ModelSpace" } };
		options.MachineMask = false;
		GraphTestHarness unmasked(StateMachineLayerGraph(0.8f, options), skeleton, GetBlendTestNodeRegistry());
		unmasked.Update(0.1f);
		CHECK(PoseOf(unmasked) == Overlay(GetFixedPose(0), GetFixedPose(1), 0.8f, nullptr));
	}

	TEST_CASE("Layers stack in order, and a layer blend inside a layer gives the outer layer its context back")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		// Inner: variant 1 over variant 0 at 0.5; outer: the inner blend over variant 0, masked, at weight 0.6; then an additive
		// layer on top.
		const Json content = GraphContentJson(
			JsonArray({ PoseJson("Base", 0), PoseJson("InnerBase", 0), PoseJson("InnerOver", 1), PoseJson("Add", 2),
				NodeJson("InnerLayer", "Layer"), NodeJson("Inner", "LayerBlend"), NodeJson("OuterLayer", "Layer"), NodeJson("AddLayer", "Layer", { { "BlendMode", "Additive" } }),
				NodeJson("Mask", "BoneMask", { { "Mask", "Upper" } }), NodeJson("Half", "FloatParameter", { { "Parameter", "Half" } }),
				NodeJson("Outer", "FloatParameter", { { "Parameter", "Outer" } }), { { "Id", "Blend" }, { "Type", "LayerBlend" }, { "DynamicInputs", 2 } } }),
			JsonArray({ LinkJson("InnerOver", "InnerLayer", "Input"), LinkJson("Half", "InnerLayer", "Weight"), LinkJson("InnerBase", "Inner", "Base"),
				LinkJson("InnerLayer", "Inner", "Layer0"), LinkJson("Inner", "OuterLayer", "Input"), LinkJson("Outer", "OuterLayer", "Weight"),
				LinkJson("Mask", "OuterLayer", "BoneMask"), LinkJson("Add", "AddLayer", "Input"), LinkJson("Base", "Blend", "Base"),
				LinkJson("OuterLayer", "Blend", "Layer0"), LinkJson("AddLayer", "Blend", "Layer1"), LinkJson("Blend", "$Result", "Pose") }),
			JsonArray({ Parameter("Half", "Float", 0.5), Parameter("Outer", "Float", 0.6) }), UpperMask());
		GraphTestHarness harness(content, skeleton, GetBlendTestNodeRegistry());
		harness.Update(0.1f);
		const BoneMaskTaskList list(BoneMaskTask::MakeMask(0));
		const BoneMaskWeights mask(list, &harness.GetInstance().GetBinding());
		const std::vector<JointPose> inner = Overlay(GetFixedPose(0), GetFixedPose(1), 0.5f, nullptr);
		const std::vector<JointPose> outer = Overlay(GetFixedPose(0), inner, 0.6f, &mask);
		std::vector<JointPose> expected(3);
		AnimationBlender::AdditiveBlend(outer, GetFixedPose(2), 1.0f, nullptr, expected);
		CHECK(PoseOf(harness) == expected);
		CHECK(harness.GetInstance().GetTaskList().GetCount() == 7);
	}
}

TEST_SUITE("Animation.Graph.BoneMasks")
{
	TEST_CASE("Bone mask, fixed weight and blended masks give per-joint weights")
	{
		const Json content = GraphContentJson(
			JsonArray({ PoseJson("Pose", 0), NodeJson("Upper", "BoneMask", { { "Mask", "Upper" } }), NodeJson("Fixed", "FixedWeightBoneMask", { { "Weight", 0.3 } }),
				NodeJson("Mix", "BoneMaskBlend"), NodeJson("Weight", "FloatParameter", { { "Parameter", "Weight" } }), NodeJson("SinkUpper", "TestBlends.MaskSink"),
				NodeJson("SinkFixed", "TestBlends.MaskSink"), NodeJson("SinkMix", "TestBlends.MaskSink") }),
			JsonArray({ LinkJson("Pose", "SinkUpper", "Input"), LinkJson("Upper", "SinkUpper", "Mask"), LinkJson("SinkUpper", "SinkFixed", "Input"),
				LinkJson("Fixed", "SinkFixed", "Mask"), LinkJson("SinkFixed", "SinkMix", "Input"), LinkJson("Upper", "Mix", "Source"), LinkJson("Fixed", "Mix", "Target"),
				LinkJson("Weight", "Mix", "Weight"), LinkJson("Mix", "SinkMix", "Mask"), LinkJson("SinkMix", "$Result", "Pose") }),
			JsonArray({ Parameter("Weight", "Float", 0.25) }), UpperMask());
		GraphTestHarness harness(content, CreateArmSkeleton(), GetBlendTestNodeRegistry());
		const AnimationGraphBinding& binding = harness.GetInstance().GetBinding();
		for (const float weight : { 0.25f, 0.0f, 1.0f, 0.5f, -3.0f, 7.0f })
		{
			CAPTURE(weight);
			harness.SetFloat("Weight", weight);
			harness.Update(0.1f);
			const std::vector<float> upper = MaskWeights(FindGraphNode<TestMaskSinkNode>(harness, "SinkUpper").GetList(), binding);
			CHECK(upper == std::vector<float> { 0.0f, 0.5f, 1.0f });
			const std::vector<float> fixed = MaskWeights(FindGraphNode<TestMaskSinkNode>(harness, "SinkFixed").GetList(), binding);
			CHECK(fixed == std::vector<float> { 0.3f, 0.3f, 0.3f });
			const float clamped = std::clamp(weight, 0.0f, 1.0f);
			const std::vector<float> mixed = MaskWeights(FindGraphNode<TestMaskSinkNode>(harness, "SinkMix").GetList(), binding);
			for (size_t joint = 0; joint < 3; joint++)
				CHECK(mixed[joint] == doctest::Approx(upper[joint] + (0.3f - upper[joint]) * clamped));
		}
	}

	TEST_CASE("The bone mask selector and switch choose by parameter, when they start or dynamically with a blend")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		for (const bool dynamic : { false, true })
		{
			CAPTURE(dynamic);
			Json selector = NodeJson("Select", "BoneMaskSelector", { { "SwitchDynamically", dynamic }, { "BlendTime", 0.2 } });
			selector["DynamicInputs"] = JsonArray({ { { "ID", "Arm" } }, { { "ID", "Half" } } });
			const Json content = GraphContentJson(
				JsonArray({ PoseJson("Pose", 0), NodeJson("Upper", "BoneMask", { { "Mask", "Upper" } }), NodeJson("Half", "FixedWeightBoneMask", { { "Weight", 0.5 } }),
					NodeJson("None", "FixedWeightBoneMask", { { "Weight", 0.0 } }), NodeJson("Choice", "IDParameter", { { "Parameter", "Choice" } }), selector,
					NodeJson("Flag", "BoolParameter", { { "Parameter", "Flag" } }),
					NodeJson("Switch", "BoneMaskSwitch", { { "SwitchDynamically", dynamic }, { "BlendTime", 0.0 } }), NodeJson("SinkSelect", "TestBlends.MaskSink"),
					NodeJson("SinkSwitch", "TestBlends.MaskSink") }),
				JsonArray({ LinkJson("Choice", "Select", "Parameter"), LinkJson("None", "Select", "Default"), LinkJson("Upper", "Select", "Option0"),
					LinkJson("Half", "Select", "Option1"), LinkJson("Flag", "Switch", "Switch"), LinkJson("Upper", "Switch", "True"), LinkJson("Half", "Switch", "False"),
					LinkJson("Pose", "SinkSelect", "Input"), LinkJson("Select", "SinkSelect", "Mask"), LinkJson("SinkSelect", "SinkSwitch", "Input"),
					LinkJson("Switch", "SinkSwitch", "Mask"), LinkJson("SinkSwitch", "$Result", "Pose") }),
				JsonArray({ Parameter("Choice", "ID", "Arm"), Parameter("Flag", "Bool", true) }), UpperMask());
			GraphTestHarness harness(content, skeleton, GetBlendTestNodeRegistry());
			const AnimationGraphBinding& binding = harness.GetInstance().GetBinding();
			const BoneMaskSelectorNode& select = FindGraphNode<BoneMaskSelectorNode>(harness, "Select");
			auto selected = [&]() { return MaskWeights(FindGraphNode<TestMaskSinkNode>(harness, "SinkSelect").GetList(), binding); };
			auto switched = [&]() { return MaskWeights(FindGraphNode<TestMaskSinkNode>(harness, "SinkSwitch").GetList(), binding); };

			harness.Update(0.1f);
			CHECK(select.GetSelectedOption() == 0);
			CHECK(selected() == std::vector<float> { 0.0f, 0.5f, 1.0f });
			CHECK(switched() == std::vector<float> { 0.0f, 0.5f, 1.0f });

			harness.SetID("Choice", "Half");
			harness.SetBool("Flag", false);
			harness.Update(0.1f);
			if (!dynamic)
			{
				// Chosen when they started: the parameters change nothing.
				CHECK(select.GetSelectedOption() == 0);
				CHECK(selected() == std::vector<float> { 0.0f, 0.5f, 1.0f });
				CHECK(switched() == std::vector<float> { 0.0f, 0.5f, 1.0f });
				continue;
			}
			// The selector blends over 0.2 seconds (half way after 0.1), the switch at once (BlendTime 0).
			CHECK(select.IsBlending());
			std::vector<float> weights = selected();
			CHECK(weights[0] == doctest::Approx(0.25f));
			CHECK(weights[1] == doctest::Approx(0.5f));
			CHECK(weights[2] == doctest::Approx(0.75f));
			CHECK(switched() == std::vector<float> { 0.5f, 0.5f, 0.5f });
			harness.Update(0.1f);
			CHECK_FALSE(select.IsBlending());
			CHECK(select.GetSelectedOption() == 1);
			CHECK(selected() == std::vector<float> { 0.5f, 0.5f, 0.5f });
			// No option's ID: the Default mask.
			harness.SetID("Choice", "Missing");
			harness.Update(0.1f);
			harness.Update(0.15f);
			CHECK(select.GetSelectedOption() == -1);
			CHECK(selected() == std::vector<float> { 0.0f, 0.0f, 0.0f });
		}
	}
}

TEST_SUITE("Animation.Graph.SpeedScale")
{
	TEST_CASE("SpeedScale and DurationScale play their input faster or slower")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		struct Case
		{
			const char* Type;
			const char* Pin;
			float Value;
			float Multiplier;
		};
		// The input lasts 2 seconds.
		for (const Case& test : { Case { "SpeedScale", "Scale", 2.0f, 2.0f }, Case { "SpeedScale", "Scale", 0.0f, 0.0f }, Case { "DurationScale", "Duration", 0.5f, 4.0f },
				 Case { "DurationScale", "Duration", 8.0f, 0.25f }, Case { "SpeedScale", "Scale", -1.0f, 0.0f } })
		{
			CAPTURE(test.Type);
			CAPTURE(test.Value);
			const Json content = GraphContentJson(JsonArray({ PoseJson("Input", 1, 2.0f), NodeJson("Value", "FloatParameter", { { "Parameter", "Value" } }), NodeJson("Scale", test.Type) }),
				JsonArray({ LinkJson("Input", "Scale", "Input"), LinkJson("Value", "Scale", test.Pin), LinkJson("Scale", "$Result", "Pose") }),
				JsonArray({ Parameter("Value", "Float", test.Value) }));
			GraphTestHarness harness(content, skeleton, GetBlendTestNodeRegistry());
			const SpeedScaleBaseNode& scale = FindGraphNode<SpeedScaleBaseNode>(harness, "Scale");
			const PoseNode& input = FindGraphNode<PoseNode>(harness, "Input");
			harness.Update(0.1f);
			CHECK(scale.GetSpeedMultiplier() == doctest::Approx(test.Multiplier));
			CHECK(input.GetCurrentTime() == doctest::Approx(0.1f * test.Multiplier / 2.0f));
			CHECK(scale.GetCurrentTime() == input.GetCurrentTime());
			CHECK(scale.GetDuration() == doctest::Approx(test.Multiplier > 0.0f ? 2.0f / test.Multiplier : 0.0f));
			CHECK(PoseOf(harness) == GetFixedPose(1));
		}
		// Unconnected, the default property is the value.
		GraphTestHarness unconnected(GraphContentJson(JsonArray({ PoseJson("Input", 1, 2.0f), NodeJson("Scale", "SpeedScale", { { "DefaultScale", 3.0 } }) }),
										 JsonArray({ LinkJson("Input", "Scale", "Input"), LinkJson("Scale", "$Result", "Pose") })),
			skeleton, GetBlendTestNodeRegistry());
		unconnected.Update(0.1f);
		CHECK(FindGraphNode<PoseNode>(unconnected, "Input").GetCurrentTime() == doctest::Approx(0.15f));
	}

	TEST_CASE("VelocityBasedSpeedScale plays a clip at the rate that moves its root at the desired velocity")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		// 3 units in 2 seconds: 1.5 units per second.
		const Ref<AnimationClip> walk = CreateWaveClip(2.0f, 3.0f, "Walk");
		const std::vector<Ref<Asset>> resources { walk };
		for (const float desired : { 3.0f, 0.75f, 0.0f })
		{
			CAPTURE(desired);
			const Json content = GraphContentJson(
				JsonArray({ NodeJson("Clip", "Clip", { { "Clip", "00000000000000C2" } }), NodeJson("Desired", "FloatParameter", { { "Parameter", "Desired" } }),
					NodeJson("Scale", "VelocityBasedSpeedScale") }),
				JsonArray({ LinkJson("Clip", "Scale", "Input"), LinkJson("Desired", "Scale", "DesiredVelocity"), LinkJson("Scale", "$Result", "Pose") }),
				JsonArray({ Parameter("Desired", "Float", desired) }));
			GraphTestHarness harness(GraphTestHarness::Compile(content, GetBlendTestNodeRegistry()), skeleton, resources);
			const SpeedScaleBaseNode& scale = FindGraphNode<SpeedScaleBaseNode>(harness, "Scale");
			harness.Update(0.2f);
			CHECK(scale.GetSpeedMultiplier() == doctest::Approx(desired / 1.5f));
			CHECK(FindGraphNode<PoseNode>(harness, "Clip").GetCurrentTime() == doctest::Approx(0.2f * desired / 1.5f / 2.0f));
		}
		// An input that does not play one clip has no root velocity to read: the graph does not compile.
		const Json content = GraphContentJson(JsonArray({ PoseJson("Input", 1, 2.0f), NodeJson("Scale", "VelocityBasedSpeedScale", { { "DefaultVelocity", 5.0 } }) }),
			JsonArray({ LinkJson("Input", "Scale", "Input"), LinkJson("Scale", "$Result", "Pose") }));
		CHECK(GraphTestHarness::GetProblem(content, GetBlendTestNodeRegistry()).find("must play one clip") != std::string::npos);
	}
}

TEST_SUITE("Animation.Graph.Selectors")
{
	TEST_CASE("The parameterized selector's pick counts through the options by weight")
	{
		const std::vector<uint8_t> weights = { 1, 0, 2, 1 };
		CHECK(ParameterizedSelectorNode::PickOption(weights, 0.0f) == 0);
		CHECK(ParameterizedSelectorNode::PickOption(weights, 1.0f) == 2);
		CHECK(ParameterizedSelectorNode::PickOption(weights, 2.9f) == 2);
		CHECK(ParameterizedSelectorNode::PickOption(weights, 3.0f) == 3);
		CHECK(ParameterizedSelectorNode::PickOption(weights, 4.0f) == 0);
		CHECK(ParameterizedSelectorNode::PickOption(weights, -5.5f) == 2);
		CHECK(ParameterizedSelectorNode::PickOption(weights, std::numeric_limits<float>::quiet_NaN()) == 0);
		CHECK(ParameterizedSelectorNode::PickOption(weights, 1.0e20f) == 0);
		CHECK(ParameterizedSelectorNode::PickOption(std::vector<uint8_t> { 0, 0 }, 1.0f) == -1);
		CHECK(ParameterizedSelectorNode::PickOption(std::vector<uint8_t> {}, 1.0f) == -1);
	}

	TEST_CASE("Selectors play the option chosen when they start and leave the others stopped")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		for (const int choice : { 0, 1, 2 })
		{
			CAPTURE(choice);
			Json selector = NodeJson("Select", "Selector");
			selector["DynamicInputs"] = 2;
			const Json content = GraphContentJson(
				JsonArray({ PoseJson("A", 0, 1.0f, 0, "A"), PoseJson("B", 1, 1.0f, 0, "B"), NodeJson("First", "BoolParameter", { { "Parameter", "First" } }),
					NodeJson("Second", "BoolParameter", { { "Parameter", "Second" } }), selector }),
				JsonArray({ LinkJson("First", "Select", "Condition0"), LinkJson("Second", "Select", "Condition1"), LinkJson("A", "Select", "Option0"),
					LinkJson("B", "Select", "Option1"), LinkJson("Select", "$Result", "Pose") }),
				JsonArray({ Parameter("First", "Bool", choice == 0), Parameter("Second", "Bool", choice >= 0 && choice <= 1) }));
			GraphTestHarness harness(content, skeleton, GetBlendTestNodeRegistry());
			harness.Update(0.1f);
			const SelectorNode& select = FindGraphNode<SelectorNode>(harness, "Select");
			CHECK(select.GetSelectedOption() == (choice == 2 ? -1 : choice));
			if (choice == 2)
			{
				// No condition holds: nothing plays, the rest pose stands.
				CHECK(PoseOf(harness) == skeleton->GetRestPose());
				continue;
			}
			CHECK(PoseOf(harness) == GetFixedPose(choice));
			CHECK(FindEvent(harness, choice == 0 ? "A" : "B"));
			CHECK_FALSE(FindEvent(harness, choice == 0 ? "B" : "A"));
			CHECK_FALSE(FindGraphNode<PoseNode>(harness, choice == 0 ? "B" : "A").IsInitialized());
			// The conditions are read only at the start.
			harness.SetBool("First", choice != 0);
			harness.SetBool("Second", true);
			harness.Update(0.1f);
			CHECK(select.GetSelectedOption() == choice);
		}

		// Every option needs its condition, and only options have one.
		Json selector = NodeJson("Select", "Selector");
		selector["DynamicInputs"] = 2;
		const Json missing = GraphContentJson(JsonArray({ PoseJson("A", 0), PoseJson("B", 1), NodeJson("First", "BoolParameter", { { "Parameter", "First" } }), selector }),
			JsonArray({ LinkJson("First", "Select", "Condition0"), LinkJson("A", "Select", "Option0"), LinkJson("B", "Select", "Option1"), LinkJson("Select", "$Result", "Pose") }),
			JsonArray({ Parameter("First", "Bool", true) }));
		CHECK(GraphTestHarness::GetProblem(missing, GetBlendTestNodeRegistry()).find("Condition1") != std::string::npos);
	}

	TEST_CASE("The parameterized selector plays the option its parameter picks, leaving out options without a clip when asked")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const Ref<AnimationClip> wave = CreateWaveClip(1.0f);
		for (const bool ignoreInvalid : { false, true })
		{
			CAPTURE(ignoreInvalid);
			for (const float pick : { 0.0f, 1.0f, 2.0f, 3.0f })
			{
				CAPTURE(pick);
				// Option 0 is a clip node without its clip, option 1 weighs 2, option 2 weighs 1.
				Json selector = NodeJson("Select", "ParameterizedSelector", { { "IgnoreInvalidOptions", ignoreInvalid } });
				selector["DynamicInputs"] = JsonArray({ { { "Weight", 1 } }, { { "Weight", 2 } }, { { "Weight", 1 } } });
				const Json content = GraphContentJson(
					JsonArray({ NodeJson("Missing", "Clip", { { "Clip", "00000000000000C3" } }), PoseJson("B", 1), PoseJson("C", 2),
						NodeJson("Pick", "FloatParameter", { { "Parameter", "Pick" } }), selector }),
					JsonArray({ LinkJson("Pick", "Select", "Parameter"), LinkJson("Missing", "Select", "Option0"), LinkJson("B", "Select", "Option1"),
						LinkJson("C", "Select", "Option2"), LinkJson("Select", "$Result", "Pose") }),
					JsonArray({ Parameter("Pick", "Float", pick) }));
				const std::vector<Ref<Asset>> resources { Ref<Asset>() };
				GraphTestHarness harness(GraphTestHarness::Compile(content, GetBlendTestNodeRegistry()), skeleton, resources);
				harness.Update(0.1f);
				const int32_t expected = ignoreInvalid ? (static_cast<int>(pick) % 3 < 2 ? 1 : 2) : (pick == 0.0f ? 0 : pick == 3.0f ? 2 : 1);
				CHECK(FindGraphNode<ParameterizedSelectorNode>(harness, "Select").GetSelectedOption() == expected);
			}
		}
	}

	TEST_CASE("A clip selector plays the clip its conditions choose and answers for that clip")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		// Walk: 3 units in 2 seconds (1.5 per second); Run: 4 units in 1 second.
		const std::vector<Ref<Asset>> resources { CreateWaveClip(2.0f, 3.0f, "Walk"), CreateWaveClip(1.0f, 4.0f, "Run") };
		for (const bool running : { false, true })
		{
			CAPTURE(running);
			// A VelocityBasedSpeedScale moving the root at 6 units per second reads the chosen clip's speed through it.
			Json selector = NodeJson("Select", "ClipSelector");
			selector["DynamicInputs"] = 2;
			const Json content = GraphContentJson(
				JsonArray({ NodeJson("Walk", "Clip", { { "Clip", "00000000000000C2" } }), NodeJson("Run", "Clip", { { "Clip", "00000000000000C4" } }),
					NodeJson("Walking", "BoolParameter", { { "Parameter", "Walking" } }), NodeJson("Always", "BoolParameter", { { "Parameter", "Always" } }), selector,
					NodeJson("Scale", "VelocityBasedSpeedScale", { { "DefaultVelocity", 6.0 } }) }),
				JsonArray({ LinkJson("Walking", "Select", "Condition0"), LinkJson("Always", "Select", "Condition1"), LinkJson("Walk", "Select", "Option0"),
					LinkJson("Run", "Select", "Option1"), LinkJson("Select", "Scale", "Input"), LinkJson("Scale", "$Result", "Pose") }),
				JsonArray({ Parameter("Walking", "Bool", !running), Parameter("Always", "Bool", true) }));
			GraphTestHarness harness(GraphTestHarness::Compile(content, GetBlendTestNodeRegistry()), skeleton, resources);
			harness.Update(0.1f);
			const ClipSelectorNode& select = FindGraphNode<ClipSelectorNode>(harness, "Select");
			CHECK(select.GetSelectedOption() == (running ? 1 : 0));
			CHECK(select.HasClip());
			CHECK(select.GetClip() == FindGraphNode<ClipReferenceNode>(harness, running ? "Run" : "Walk").GetClip());
			CHECK(select.IsLooping());
			CHECK(FindGraphNode<SpeedScaleBaseNode>(harness, "Scale").GetSpeedMultiplier() == doctest::Approx(running ? 6.0f / 4.0f : 6.0f / 1.5f));
			CHECK_FALSE(FindGraphNode<PoseNode>(harness, running ? "Walk" : "Run").IsInitialized());
		}

		// Its options must play one clip.
		Json selector = NodeJson("Select", "ClipSelector");
		selector["DynamicInputs"] = 1;
		const Json content = GraphContentJson(JsonArray({ PoseJson("A", 0), NodeJson("Always", "BoolParameter", { { "Parameter", "Always" } }), selector }),
			JsonArray({ LinkJson("Always", "Select", "Condition0"), LinkJson("A", "Select", "Option0"), LinkJson("Select", "$Result", "Pose") }),
			JsonArray({ Parameter("Always", "Bool", true) }));
		CHECK(GraphTestHarness::GetProblem(content, GetBlendTestNodeRegistry()).find("Option0 must play one clip") != std::string::npos);
	}

	TEST_CASE("A parameterized clip selector picks among clips, leaves out options without a clip when asked and lets go of one it chose")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		// Option 0 is a clip node without its clip; option 1 a clip selector choosing Walk (it has a clip only once started).
		const std::vector<Ref<Asset>> resources { Ref<Asset>(), CreateWaveClip(2.0f, 3.0f, "Walk") };
		for (const bool ignoreInvalid : { false, true })
		{
			CAPTURE(ignoreInvalid);
			Json inner = NodeJson("Inner", "ClipSelector");
			inner["DynamicInputs"] = 1;
			Json picker = NodeJson("Pick", "ParameterizedClipSelector", { { "IgnoreInvalidOptions", ignoreInvalid } });
			picker["DynamicInputs"] = JsonArray({ { { "Weight", 1 } }, { { "Weight", 1 } } });
			const Json content = GraphContentJson(
				JsonArray({ NodeJson("Missing", "Clip", { { "Clip", "00000000000000C3" } }), NodeJson("Walk", "Clip", { { "Clip", "00000000000000C2" } }),
					NodeJson("Always", "BoolParameter", { { "Parameter", "Always" } }), inner, NodeJson("Choice", "FloatParameter", { { "Parameter", "Choice" } }), picker }),
				JsonArray({ LinkJson("Always", "Inner", "Condition0"), LinkJson("Walk", "Inner", "Option0"), LinkJson("Choice", "Pick", "Parameter"),
					LinkJson("Missing", "Pick", "Option0"), LinkJson("Inner", "Pick", "Option1"), LinkJson("Pick", "$Result", "Pose") }),
				JsonArray({ Parameter("Always", "Bool", true), Parameter("Choice", "Float", 0.0f) }));
			GraphTestHarness harness(GraphTestHarness::Compile(content, GetBlendTestNodeRegistry()), skeleton, resources);
			harness.Update(0.1f);
			const ParameterizedClipSelectorNode& pick = FindGraphNode<ParameterizedClipSelectorNode>(harness, "Pick");
			if (ignoreInvalid)
			{
				// The missing clip is left out: the count lands on the clip selector, started to see that it has a clip.
				CHECK(pick.GetSelectedOption() == 1);
				CHECK(pick.HasClip());
				CHECK(FindGraphNode<ClipSelectorNode>(harness, "Inner").GetSelectedOption() == 0);
				CHECK(harness.GetInstance().GetTaskList().GetCount() > 0);
			}
			else
			{
				// The count lands on the missing clip, which the selector lets go: nothing plays.
				CHECK(pick.GetSelectedOption() == -1);
				CHECK_FALSE(pick.HasClip());
				CHECK_FALSE(FindGraphNode<PoseNode>(harness, "Missing").IsInitialized());
				CHECK(PoseOf(harness) == skeleton->GetRestPose());
			}
			CHECK_FALSE(FindGraphNode<PoseNode>(harness, ignoreInvalid ? "Missing" : "Inner").IsInitialized());
		}
	}
}
