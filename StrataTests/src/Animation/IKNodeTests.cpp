#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/IKTestUtils.h"
#include "Animation/TestGraphNodes.h"
#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationClipSetup.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/AnimationGraphNodes.h"
#include "Strata/Animation/Graph/FootIKNode.h"
#include "Strata/Animation/Graph/TwoBoneIKNode.h"
#include "Strata/Animation/IK/TwoBoneIK.h"
#include "Strata/Core/JobSystem.h"

#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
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

	// Test value nodes reading parameters (the engine's parameter nodes come with another stream), and a pose node emitting
	// Foot events.
	class IKTargetParameterNode : public TargetValueNode
	{
	public:
		explicit IKTargetParameterNode(const AnimationNodeInstantiation& instantiation)
			: TargetValueNode(instantiation), m_Parameter(instantiation.Node.GetReference(0))
		{
		}
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override
		{
			MarkNodeActive(context);
			*static_cast<AnimationTarget*>(outValue) = m_Parameter >= 0 ? context.Parameters[static_cast<size_t>(m_Parameter)].Target : AnimationTarget();
		}
	private:
		int32_t m_Parameter = -1;
	};

	class IKBoolParameterNode : public BoolValueNode
	{
	public:
		explicit IKBoolParameterNode(const AnimationNodeInstantiation& instantiation)
			: BoolValueNode(instantiation), m_Parameter(instantiation.Node.GetReference(0))
		{
		}
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override
		{
			MarkNodeActive(context);
			*static_cast<bool*>(outValue) = m_Parameter >= 0 && context.Parameters[static_cast<size_t>(m_Parameter)].Bool;
		}
	private:
		int32_t m_Parameter = -1;
	};

	// Passes its Input through and emits a Foot event with the phase the Float parameter "Phase" names (below 0: none).
	class IKFootEventsNode : public PoseNode
	{
	public:
		explicit IKFootEventsNode(const AnimationNodeInstantiation& instantiation)
			: PoseNode(instantiation), m_Input(instantiation.GetInput<PoseNode>(0)), m_Parameter(instantiation.Node.GetReference(0))
		{
		}
		const SyncTrack& GetSyncTrack() const override { return m_Input->GetSyncTrack(); }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override
		{
			MarkNodeActive(context);
			PoseNodeResult result = m_Input->Update(context, updateRange);
			const uint16_t start = result.Events.IsEmpty() ? context.GetEmptySampledEventRange().Start : result.Events.Start;
			const float phase = m_Parameter >= 0 ? context.Parameters[static_cast<size_t>(m_Parameter)].Float : -1.0f;
			if (phase >= 0.0f)
			{
				SampledEvent event;
				event.SourceNode = GetNodeIndex();
				event.EventType = AnimationEventType::Foot;
				event.Foot = static_cast<FootPhase>(static_cast<int>(phase));
				context.Events->Add(event);
			}
			result.Events = SampledEventRange { start, static_cast<uint16_t>(context.Events->GetCount()) };
			return result;
		}
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override
		{
			PoseNode::InitializePoseInternal(context, initialTime);
			m_Input->Initialize(context, initialTime);
		}
		void ShutdownInternal(GraphContext& context) override
		{
			m_Input->Shutdown(context);
			PoseNode::ShutdownInternal(context);
		}
	private:
		PoseNode* m_Input = nullptr;
		int32_t m_Parameter = -1;
	};

	const AnimationNodeRegistry& GetIKTestRegistry()
	{
		static AnimationNodeRegistry s_Registry;
		static const bool s_Filled = []()
		{
			RegisterAnimationGraphNodes(s_Registry);
			RegisterTestGraphNodes(s_Registry);
			AnimationNodeDescriptor target = MakeAnimationNodeDescriptor<IKTargetParameterNode>("Test.IK.Target", "Test", GraphValueType::Target, "A Target parameter");
			target.Properties.push_back(AnimationNodeProperty::Parameter("Parameter", GraphParameterTypeBit(GraphParameterType::Target), false, "The parameter"));
			REQUIRE(s_Registry.Register(std::move(target)));
			AnimationNodeDescriptor boolean = MakeAnimationNodeDescriptor<IKBoolParameterNode>("Test.IK.Bool", "Test", GraphValueType::Bool, "A Bool parameter");
			boolean.Properties.push_back(AnimationNodeProperty::Parameter("Parameter", GraphParameterTypeBit(GraphParameterType::Bool), false, "The parameter"));
			REQUIRE(s_Registry.Register(std::move(boolean)));
			AnimationNodeDescriptor feet = MakeAnimationNodeDescriptor<IKFootEventsNode>("Test.IK.FootEvents", "Test", GraphValueType::Pose, "Foot events");
			feet.Inputs = { { "Input", GraphValueType::Pose, true, "" } };
			feet.Properties.push_back(AnimationNodeProperty::Parameter("Phase", GraphParameterTypeBit(GraphParameterType::Float), false, "The phase"));
			REQUIRE(s_Registry.Register(std::move(feet)));
			s_Registry.Freeze();
			return true;
		}();
		(void)s_Filled;
		return s_Registry;
	}

	// CreateArmSkeleton's arm under a root, beside a marker joint moved to (0.5, 1, 0.3) and turned 90 degrees about Z: joint
	// targets and offsets in its space differ from those in the character's.
	Ref<Skeleton> CreateMarkedArmSkeleton()
	{
		std::vector<JointPose> rest(5);
		rest[2].Translation = glm::vec3(0.0f, 1.0f, 0.0f);
		rest[3].Translation = glm::vec3(0.0f, 1.0f, 0.0f);
		rest[4].Translation = glm::vec3(0.5f, 1.0f, 0.3f);
		rest[4].Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		std::string error;
		Ref<Skeleton> skeleton = Skeleton::Create({ "Root", "Shoulder", "Elbow", "Wrist", "Marker" }, { c_NoJoint, 0, 1, 2, 0 }, rest, c_NoJoint, &error);
		REQUIRE_MESSAGE(skeleton, error);
		return skeleton;
	}

	constexpr JointIndex c_MarkedWrist = 3;
	// The offset (0.2, 0.3, 0) in the marker's space, and in the character's.
	constexpr glm::vec3 c_MarkerJointOffsetTarget = glm::vec3(0.2f, 1.2f, 0.3f);
	constexpr glm::vec3 c_MarkerCharacterOffsetTarget = glm::vec3(0.7f, 1.3f, 0.3f);

	constexpr JointIndex c_Pelvis = 1;
	constexpr JointIndex c_LeftFoot = 4;
	constexpr JointIndex c_RightFoot = 7;

	GraphProbeResult GroundHit(const glm::vec3& position, const glm::vec3& normal = glm::vec3(0.0f, 1.0f, 0.0f))
	{
		GraphProbeResult result;
		result.Hit = true;
		result.Position = position;
		result.Normal = glm::normalize(normal);
		return result;
	}

	// Rest -> [FootEvents] -> FootIK -> result, with instant pelvis motion and blends unless `properties` says otherwise.
	Json FootIKContent(Json properties = Json::object(), bool withEvents = false, bool withEnable = false)
	{
		Json ik = { { "LeftFoot", "Foot.L" }, { "RightFoot", "Foot.R" }, { "Pelvis", "Pelvis" }, { "PelvisSpeed", 0.0 }, { "BlendInTime", 0.0 }, { "BlendOutTime", 0.0 } };
		if (properties.is_object())
			ik.update(properties);
		Json nodes = Array({ NodeJson("Rest", "ReferencePose"), NodeJson("IK", "FootIK", ik) });
		Json links = Array({ LinkJson("IK", "$Result", "Pose") });
		Json parameters = Json::array();
		if (withEvents)
		{
			nodes.push_back(NodeJson("Feet", "Test.IK.FootEvents", { { "Phase", "Phase" } }));
			links.push_back(LinkJson("Rest", "Feet", "Input"));
			links.push_back(LinkJson("Feet", "IK", "Input"));
			parameters.push_back({ { "Name", "Phase" }, { "Type", "Float" }, { "Default", -1.0 } });
		}
		else
		{
			links.push_back(LinkJson("Rest", "IK", "Input"));
		}
		if (withEnable)
		{
			nodes.push_back(NodeJson("Grounded", "Test.IK.Bool", { { "Parameter", "Grounded" } }));
			links.push_back(LinkJson("Grounded", "IK", "Enable"));
			parameters.push_back({ { "Name", "Grounded" }, { "Type", "Bool" }, { "Default", false } });
		}
		return GraphContentJson(nodes, links, parameters);
	}

	// Rest -> TwoBoneIK (Effector Wrist of the arm) -> result; the Target, Pole and Enable inputs from parameters when asked.
	Json TwoBoneIKContent(Json properties, bool withTarget = false, bool withPole = false, bool withEnable = false)
	{
		// The effector takes the target's rotation unless a test says otherwise (the type's default is Animated).
		Json ik = { { "Effector", "Wrist" }, { "EffectorRotation", "Target" }, { "BlendInTime", 0.0 }, { "BlendOutTime", 0.0 } };
		if (properties.is_object())
			ik.update(properties);
		Json nodes = Array({ NodeJson("Rest", "ReferencePose"), NodeJson("IK", "TwoBoneIK", ik) });
		Json links = Array({ LinkJson("Rest", "IK", "Input"), LinkJson("IK", "$Result", "Pose") });
		Json parameters = Json::array();
		auto addInput = [&](const char* name, const char* type, const char* node, const char* pin)
		{
			nodes.push_back(NodeJson(node, type, { { "Parameter", name } }));
			links.push_back(LinkJson(node, "IK", pin));
			Json parameter = { { "Name", name }, { "Type", std::string(type) == "Test.IK.Bool" ? "Bool" : "Target" } };
			if (std::string(type) == "Test.IK.Bool")
				parameter["Default"] = false;
			parameters.push_back(parameter);
		};
		if (withTarget)
			addInput("Target", "Test.IK.Target", "TargetValue", "Target");
		if (withPole)
			addInput("Pole", "Test.IK.Target", "PoleValue", "Pole");
		if (withEnable)
			addInput("Enabled", "Test.IK.Bool", "EnabledValue", "Enable");
		return GraphContentJson(nodes, links, parameters);
	}

	void SetTarget(GraphTestHarness& harness, std::string_view name, const AnimationTarget& target)
	{
		const int32_t parameter = harness.GetInstance().FindParameter(name);
		REQUIRE(parameter >= 0);
		REQUIRE(harness.GetInstance().SetTarget(static_cast<uint32_t>(parameter), target));
	}

	AnimationTarget TransformTarget(const glm::vec3& position, const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f))
	{
		AnimationTarget target;
		target.TargetKind = AnimationTarget::Kind::Transform;
		target.Transform = AnimationTransform { position, rotation };
		return target;
	}

	template<typename T>
	T* FindNode(GraphTestHarness& harness, std::string_view id)
	{
		const GraphNodeIndex index = harness.GetDefinition().FindNode(id);
		REQUIRE(index != c_NoGraphNode);
		return static_cast<T*>(harness.GetInstance().GetNode(index));
	}

}

TEST_SUITE("Animation.Graph.IK")
{
	TEST_CASE("TwoBoneIK reaches its TargetJoint with an offset in that joint's space before physics")
	{
		const Ref<Skeleton> skeleton = CreateMarkedArmSkeleton();
		GraphTestHarness harness(TwoBoneIKContent({ { "TargetJoint", "Marker" }, { "TargetOffset", Array({ 0.2, 0.3, 0.0 }) } }), skeleton, GetIKTestRegistry());
		harness.UpdateGraph(1.0f / 60.0f);
		// A joint target needs no world: the pose is done in the first stage, and nothing waits for physics.
		CHECK(harness.ExecuteStage(PoseTaskStage::PrePhysics) == PoseTaskStatus::Complete);
		CHECK_FALSE(harness.GetInstance().GetTaskList().HasPostPhysicsTasks());
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_MarkedWrist), c_MarkerJointOffsetTarget, 1.0e-4f);
		CHECK(FindNode<TwoBoneIKNode>(harness, "IK")->IsValidSetup());
		CHECK(std::string(harness.GetInstance().GetTaskList().GetTask(1).Name) == "TwoBoneIK");
		// The effector's rotation is the target's: the marker's, whose +Y points along -X.
		const glm::mat4 wrist = ModelTransforms(*skeleton, harness.GetPose())[c_MarkedWrist];
		CheckNear(glm::vec3(wrist[1]), glm::vec3(-1.0f, 0.0f, 0.0f), 1.0e-5f);
	}

	TEST_CASE("TwoBoneIK reads its Target input in character or world space, and joints with offsets")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const AnimationTransform world { glm::vec3(4.0f, 0.0f, 0.0f), glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f)) };
		const glm::vec3 local(1.0f, 1.0f, 0.5f);
		{
			GraphTestHarness harness(TwoBoneIKContent({ { "TargetSpace", "World" } }, true), skeleton, GetIKTestRegistry());
			// Before physics the animator is elsewhere: the target is read where physics left it.
			harness.SetWorldTransform(AnimationTransform { glm::vec3(-3.0f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f) });
			harness.SetPostPhysicsWorldTransform(world);
			SetTarget(harness, "Target", TransformTarget(world.TransformPoint(local)));
			harness.Update(1.0f / 60.0f);
			CheckNear(ModelPosition(*skeleton, harness.GetPose(), 2), local, 1.0e-4f);
		}
		{
			GraphTestHarness harness(TwoBoneIKContent({}, true), skeleton, GetIKTestRegistry());
			harness.SetWorldTransform(world);
			SetTarget(harness, "Target", TransformTarget(local));
			harness.Update(1.0f / 60.0f);
			CheckNear(ModelPosition(*skeleton, harness.GetPose(), 2), local, 1.0e-4f);

			// Unset targets and joints the skeleton lacks turn the IK off: the input passes through.
			for (const AnimationTarget& off : { AnimationTarget(), AnimationTarget { AnimationTarget::Kind::Joint, {}, MakeAnimationID("Knee") } })
			{
				SetTarget(harness, "Target", off);
				harness.Update(1.0f / 60.0f);
				CHECK(std::vector<JointPose>(harness.GetPose().begin(), harness.GetPose().end()) == skeleton->GetRestPose());
				CHECK(harness.GetInstance().GetTaskList().GetCount() == 1);
			}
		}
		{
			// A joint target (the marker, moved and turned) with an offset in the joint's space, then in the character's,
			// then without one; the effector takes the joint's rotation and the offset's.
			const Ref<Skeleton> marked = CreateMarkedArmSkeleton();
			GraphTestHarness harness(TwoBoneIKContent({}, true), marked, GetIKTestRegistry());
			AnimationTarget joint;
			joint.TargetKind = AnimationTarget::Kind::Joint;
			joint.Joint = MakeAnimationID("Marker");
			joint.UseJointOffset = true;
			joint.Transform.Translation = glm::vec3(0.2f, 0.3f, 0.0f);
			joint.Transform.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
			SetTarget(harness, "Target", joint);
			harness.Update(1.0f / 60.0f);
			CheckNear(ModelPosition(*marked, harness.GetPose(), c_MarkedWrist), c_MarkerJointOffsetTarget, 1.0e-4f);
			// Joint space: the offset turns first (+Y to +Z), then the marker (+Z stays).
			CheckNear(glm::vec3(ModelTransforms(*marked, harness.GetPose())[c_MarkedWrist][1]), glm::vec3(0.0f, 0.0f, 1.0f), 1.0e-5f);
			joint.IsOffsetRelativeToJoint = false;
			SetTarget(harness, "Target", joint);
			harness.Update(1.0f / 60.0f);
			CheckNear(ModelPosition(*marked, harness.GetPose(), c_MarkedWrist), c_MarkerCharacterOffsetTarget, 1.0e-4f);
			// Character space: the marker turns first (+Y to -X), then the offset (-X stays).
			CheckNear(glm::vec3(ModelTransforms(*marked, harness.GetPose())[c_MarkedWrist][1]), glm::vec3(-1.0f, 0.0f, 0.0f), 1.0e-5f);
			joint.UseJointOffset = false;
			SetTarget(harness, "Target", joint);
			harness.Update(1.0f / 60.0f);
			CheckNear(ModelPosition(*marked, harness.GetPose(), c_MarkedWrist), glm::vec3(0.5f, 1.0f, 0.3f), 1.0e-4f);
		}
	}

	TEST_CASE("TwoBoneIK waits for physics only for targets and poles in the world's space")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		for (const char* space : { "Character", "World" })
		{
			CAPTURE(space);
			GraphTestHarness harness(TwoBoneIKContent({ { "TargetSpace", space } }, true, true), skeleton, GetIKTestRegistry());
			SetTarget(harness, "Target", TransformTarget(glm::vec3(1.0f, 1.0f, 0.5f)));
			SetTarget(harness, "Pole", TransformTarget(glm::vec3(0.0f, 1.0f, 2.0f)));
			harness.UpdateGraph(1.0f / 60.0f);
			const bool world = std::string_view(space) == "World";
			CHECK(harness.GetInstance().GetTaskList().HasPostPhysicsTasks() == world);
			CHECK(harness.ExecuteStage(PoseTaskStage::PrePhysics) == (world ? PoseTaskStatus::PostPhysicsPending : PoseTaskStatus::Complete));
		}
		// A joint target with a world pole still waits: the pole is read where physics left the character.
		GraphTestHarness mixed(TwoBoneIKContent({ { "TargetSpace", "World" }, { "TargetJoint", "Wrist" } }, false, true), skeleton, GetIKTestRegistry());
		SetTarget(mixed, "Pole", TransformTarget(glm::vec3(0.0f, 1.0f, 2.0f)));
		mixed.UpdateGraph(1.0f / 60.0f);
		CHECK(mixed.GetInstance().GetTaskList().HasPostPhysicsTasks());
	}

	TEST_CASE("TwoBoneIK keeps the animation's effector rotation unless told to take the target's")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const glm::quat turned = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		const glm::vec3 animatedUp = glm::vec3(ModelTransforms(*skeleton, skeleton->GetRestPose())[2][1]);
		for (const bool byDefault : { true, false })
		{
			CAPTURE(byDefault);
			// Without the property the type's default applies (Animated); "Target" copies the target's turn.
			Json content = TwoBoneIKContent({}, true);
			for (Json& node : content["Graph"]["Nodes"])
			{
				if (node["Id"] == "IK" && byDefault)
					node["Properties"].erase("EffectorRotation");
			}
			GraphTestHarness harness(content, skeleton, GetIKTestRegistry());
			SetTarget(harness, "Target", TransformTarget(glm::vec3(1.0f, 1.0f, 0.5f), turned));
			harness.Update(1.0f / 60.0f);
			CheckNear(ModelPosition(*skeleton, harness.GetPose(), 2), glm::vec3(1.0f, 1.0f, 0.5f), 1.0e-4f);
			const glm::vec3 up = glm::vec3(ModelTransforms(*skeleton, harness.GetPose())[2][1]);
			CheckNear(up, byDefault ? animatedUp : turned * glm::vec3(0.0f, 1.0f, 0.0f), 1.0e-4f);
		}
	}

	TEST_CASE("TwoBoneIK's Pole input says where the middle joint points")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		GraphTestHarness harness(TwoBoneIKContent({}, true, true), skeleton, GetIKTestRegistry());
		SetTarget(harness, "Target", TransformTarget(glm::vec3(0.0f, 1.5f, 0.0f)));
		for (const glm::vec3& pole : { glm::vec3(0.0f, 1.0f, 3.0f), glm::vec3(0.0f, 1.0f, -3.0f), glm::vec3(-3.0f, 0.5f, 0.0f) })
		{
			SetTarget(harness, "Pole", TransformTarget(pole));
			harness.Update(1.0f / 60.0f);
			CheckNear(ModelPosition(*skeleton, harness.GetPose(), 2), glm::vec3(0.0f, 1.5f, 0.0f), 1.0e-4f);
			const glm::vec3 elbow = ModelPosition(*skeleton, harness.GetPose(), 1);
			const glm::vec3 side = glm::normalize(glm::vec3(pole.x, 0.0f, pole.z));
			CHECK(glm::dot(glm::normalize(glm::vec3(elbow.x, 0.0f, elbow.z)), side) > 0.9999f);
		}
	}

	TEST_CASE("TwoBoneIK blends in and out with its Enable input")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		GraphTestHarness harness(TwoBoneIKContent({ { "BlendInTime", 0.5 }, { "BlendOutTime", 1.0 }, { "EffectorRotation", "Animated" } }, true, false, true),
			skeleton, GetIKTestRegistry());
		SetTarget(harness, "Target", TransformTarget(glm::vec3(1.0f, 1.0f, 0.0f)));
		harness.Update(0.25f);
		CHECK(FindNode<TwoBoneIKNode>(harness, "IK")->GetWeight() == 0.0f);
		CHECK(std::vector<JointPose>(harness.GetPose().begin(), harness.GetPose().end()) == skeleton->GetRestPose());
		harness.SetBool("Enabled", true);
		harness.Update(0.25f);
		CHECK(FindNode<TwoBoneIKNode>(harness, "IK")->GetWeight() == doctest::Approx(0.5f));
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), 2), glm::vec3(0.5f, 1.5f, 0.0f), 1.0e-4f);
		harness.Update(0.25f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), 2), glm::vec3(1.0f, 1.0f, 0.0f), 1.0e-4f);
		harness.SetBool("Enabled", false);
		harness.Update(0.25f);
		CHECK(FindNode<TwoBoneIKNode>(harness, "IK")->GetWeight() == doctest::Approx(0.75f));
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), 2), glm::vec3(0.75f, 1.25f, 0.0f), 1.0e-4f);
	}

	TEST_CASE("TwoBoneIK passes its input through when the skeleton cannot solve it")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		for (const Json& properties : { Json { { "Effector", "Elbow" }, { "TargetJoint", "Shoulder" } }, Json { { "Effector", "Hand" }, { "TargetJoint", "Shoulder" } },
				 Json { { "TargetJoint", "Knee" } }, Json::object() })
		{
			CAPTURE(properties.dump());
			GraphTestHarness harness(TwoBoneIKContent(properties), skeleton, GetIKTestRegistry());
			harness.Update(1.0f / 60.0f);
			CHECK_FALSE(FindNode<TwoBoneIKNode>(harness, "IK")->IsValidSetup());
			CHECK(std::vector<JointPose>(harness.GetPose().begin(), harness.GetPose().end()) == skeleton->GetRestPose());
			CHECK(harness.GetInstance().GetTaskList().GetCount() == 1);
		}
	}

	TEST_CASE("FootIK requests a probe per foot from the hip's height, through its layers")
	{
		const Ref<Skeleton> skeleton = CreateLegsSkeleton();
		GraphTestHarness harness(FootIKContent({ { "LayerMask", 5 }, { "MaxStepDown", 0.3 } }), skeleton, GetIKTestRegistry());
		CHECK(harness.GetDefinition().GetProbeCapacity() == 2 + 2 * FootIKTask::c_GapProbes);
		const AnimationTransform world { glm::vec3(10.0f, 2.0f, -3.0f), glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f)) };
		harness.SetWorldTransform(world);
		harness.Update(1.0f / 60.0f);
		const std::span<const GraphProbeRequest> requests = harness.GetInstance().GetProbeRequests();
		REQUIRE(requests.size() == 2 + 2 * FootIKTask::c_GapProbes);
		for (size_t side = 0; side < 2; side++)
		{
			CAPTURE(side);
			CheckNear(requests[side].Origin, world.TransformPoint(glm::vec3(side == 0 ? 0.1f : -0.1f, 1.0f, 0.0f)), 1.0e-5f);
			CheckNear(requests[side].Direction, glm::vec3(0.0f, -1.0f, 0.0f), 1.0e-6f);
			CHECK(requests[side].MaxDistance == doctest::Approx(1.3f));
			CHECK(requests[side].LayerMask == 5u);
			CHECK(requests[side].Node == harness.GetDefinition().FindNode("IK"));
			CHECK(requests[side].After == c_NoGraphProbe);
		}
		// Those around each foot follow, level and 0.02 below the character's ground, both ways along three lines: cast only where the
		// foot's own found ground no higher than they are, and the second of a line only where the first met something.
		for (size_t index = 2; index < requests.size(); index++)
		{
			CAPTURE(index);
			const size_t side = (index - 2) / FootIKTask::c_GapProbes;
			const bool isSecond = (index - 2) % 2 == 1;
			CHECK(requests[index].After == static_cast<GraphProbeIndex>(isSecond ? index - 1 : side));
			CHECK(requests[index].AfterDistance == doctest::Approx(isSecond ? 0.0f : 1.02f));
			CheckNear(requests[index].Origin, glm::vec3(10.0f, 1.98f, side == 0 ? -3.1f : -2.9f), 1.0e-5f);
			CHECK(requests[index].Direction.y == doctest::Approx(0.0f));
			CHECK(glm::length(requests[index].Direction) == doctest::Approx(1.0f));
			if (isSecond)
				CheckNear(requests[index].Direction, -requests[index - 1].Direction, 1.0e-6f);
			CHECK(requests[index].MaxDistance == doctest::Approx(0.6f));
			CHECK(requests[index].LayerMask == 5u);
		}
		// Misses: the feet stay as animated.
		for (JointIndex joint = 0; joint < skeleton->GetJointCount(); joint++)
			CheckNear(ModelPosition(*skeleton, harness.GetPose(), joint), ModelPosition(*skeleton, skeleton->GetRestPose(), joint), 1.0e-5f);
	}

	TEST_CASE("FootIK's foot between walls that face each other no farther apart than GapWidth stays at the character's ground")
	{
		const Ref<Skeleton> skeleton = CreateLegsSkeleton();
		struct Wall
		{
			float Distance = 0.0f;
			glm::vec3 Normal = glm::vec3(0.0f);
		};
		// The left foot over ground 0.3 m down; what the level probes to its right and left (along X) met is given per case. GapWidth
		// is 0.25 m, for legs of any size.
		const auto stand = [&](const std::optional<Wall>& right, const std::optional<Wall>& left, float scale = 1.0f, float gapWidth = 0.25f)
		{
			GraphTestHarness harness(FootIKContent({ { "GapWidth", gapWidth } }), skeleton, GetIKTestRegistry());
			harness.SetWorldTransform({ glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), scale });
			harness.SetProbeResult(0, GroundHit(glm::vec3(0.1f, -0.3f, 0.0f) * scale));
			harness.SetProbeResult(1, GroundHit(glm::vec3(-0.1f, 0.0f, 0.0f) * scale));
			for (const size_t end : { size_t(0), size_t(1) })
			{
				const std::optional<Wall>& wall = end == 0 ? right : left;
				if (!wall)
					continue;
				GraphProbeResult result = GroundHit(glm::vec3(0.1f + (end == 0 ? wall->Distance : -wall->Distance), -0.02f, 0.0f) * scale, wall->Normal);
				result.Distance = wall->Distance * scale;
				harness.SetProbeResult(static_cast<uint32_t>(2 + FootIKTask::GetGapProbe(0, end)), result);
			}
			harness.Update(1.0f / 60.0f);
			return ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot).y - 0.1f;
		};
		const glm::vec3 toLeft(-1.0f, 0.0f, 0.0f);
		const glm::vec3 toRight(1.0f, 0.0f, 0.0f);
		for (const float scale : { 1.0f, 0.4f })
		{
			CAPTURE(scale);
			// Wherever in the gap the foot is, its width decides.
			for (const float place : { 0.01f, 0.1f, 0.3f, 0.5f, 0.7f, 0.99f })
			{
				CAPTURE(place);
				CHECK(stand(Wall { 0.24f * place, toLeft }, Wall { 0.24f * (1.0f - place), toRight }, scale) == doctest::Approx(0.0f).epsilon(1.0e-3));
				for (const float width : { 0.26f, 0.3f, 0.36f })
				{
					CAPTURE(width);
					CHECK(stand(Wall { width * place, toLeft }, Wall { width * (1.0f - place), toRight }, scale) == doctest::Approx(-0.3f).epsilon(1.0e-3));
				}
			}
		}
		// Slanted sides are walls too.
		CHECK(stand(Wall { 0.1f, glm::normalize(glm::vec3(-1.0f, 1.0f, 0.0f)) }, Wall { 0.1f, glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f)) }) == doctest::Approx(0.0f).epsilon(1.0e-3));
		// A step's edge, the corner of a step and a curb, and nothing around: the foot goes to its own ground.
		CHECK(stand(Wall { 0.05f, toLeft }, std::nullopt) == doctest::Approx(-0.3f).epsilon(1.0e-3));
		CHECK(stand(Wall { 0.05f, glm::normalize(glm::vec3(-1.0f, 0.0f, 1.0f)) }, Wall { 0.05f, glm::normalize(glm::vec3(1.0f, 0.0f, 1.0f)) }) == doctest::Approx(-0.3f).epsilon(1.0e-3));
		CHECK(stand(std::nullopt, std::nullopt) == doctest::Approx(-0.3f).epsilon(1.0e-3));
		// GapWidth 0 asks for nothing around a foot.
		CHECK(stand(Wall { 0.05f, toLeft }, Wall { 0.05f, toRight }, 1.0f, 0.0f) == doctest::Approx(-0.3f).epsilon(1.0e-3));

		// The foot swung 0.2 m on from a hit on the gap's rising side, whose plane passes 0.1 m above the character's ground there: it
		// is not lifted along the plane past the rim.
		GraphTestHarness harness(FootIKContent({ { "GapWidth", 0.25 } }), skeleton, GetIKTestRegistry());
		harness.SetProbeResult(0, GroundHit(glm::vec3(-0.1f, -0.1f, 0.0f), glm::normalize(glm::vec3(-1.0f, 1.0f, 0.0f))));
		harness.SetProbeResult(1, GroundHit(glm::vec3(-0.1f, 0.0f, 0.0f)));
		for (const size_t end : { size_t(0), size_t(1) })
		{
			GraphProbeResult wall = GroundHit(glm::vec3(end == 0 ? -0.02f : -0.2f, -0.02f, 0.0f), end == 0 ? toLeft : toRight);
			wall.Distance = end == 0 ? 0.08f : 0.1f;
			harness.SetProbeResult(static_cast<uint32_t>(2 + FootIKTask::GetGapProbe(0, end)), wall);
		}
		harness.Update(1.0f / 60.0f);
		CHECK(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot).y - 0.1f == doctest::Approx(0.0f).epsilon(1.0e-3));
	}

	TEST_CASE("FootIK lifts a foot onto a step and drops the pelvis for a foot below")
	{
		const Ref<Skeleton> skeleton = CreateLegsSkeleton();
		GraphTestHarness harness(FootIKContent(), skeleton, GetIKTestRegistry());
		// A 0.2 m step under the left foot.
		harness.SetProbeResult(0, GroundHit(glm::vec3(0.1f, 0.2f, 0.0f)));
		harness.SetProbeResult(1, GroundHit(glm::vec3(-0.1f, 0.0f, 0.0f)));
		harness.Update(1.0f / 60.0f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(0.1f, 0.3f, 0.0f), 1.0e-4f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_RightFoot), glm::vec3(-0.1f, 0.1f, 0.0f), 1.0e-4f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_Pelvis), glm::vec3(0.0f, 1.0f, 0.0f), 1.0e-6f);
		// The knee bent forward, as the rest pose bends.
		CHECK(ModelPosition(*skeleton, harness.GetPose(), 3).z > 0.15f);

		// Standing on the step, the right foot over the floor 0.2 m below: the pelvis drops 0.2 m.
		harness.SetProbeResult(0, GroundHit(glm::vec3(0.1f, 0.0f, 0.0f)));
		harness.SetProbeResult(1, GroundHit(glm::vec3(-0.1f, -0.2f, 0.0f)));
		harness.Update(1.0f / 60.0f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_Pelvis), glm::vec3(0.0f, 0.8f, 0.0f), 1.0e-5f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(0.1f, 0.1f, 0.0f), 1.0e-4f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_RightFoot), glm::vec3(-0.1f, -0.1f, 0.0f), 1.0e-4f);
		CHECK(FindNode<FootIKNode>(harness, "IK")->GetRuntime().PelvisOffset == doctest::Approx(-0.2f));
	}

	TEST_CASE("FootIK grounds feet that are IK controls and solves the legs named by their knees to end at them")
	{
		// CreateLegsSkeleton's legs with the feet as IK controls under the root, where the shins end (as the Third-Person
		// robot's rig exports them from Blender).
		std::vector<JointPose> rest(8);
		rest[1].Translation = glm::vec3(0.0f, 1.0f, 0.0f);
		for (const size_t side : { size_t(0), size_t(1) })
		{
			const size_t hip = 2 + side * 2;
			rest[hip].Translation = glm::vec3(side == 0 ? 0.1f : -0.1f, 0.0f, 0.0f);
			rest[hip + 1].Translation = glm::vec3(0.0f, -0.45f, 0.15f);
			rest[6 + side].Translation = glm::vec3(side == 0 ? 0.1f : -0.1f, 0.1f, 0.0f);
		}
		std::string error;
		const Ref<Skeleton> skeleton = Skeleton::Create({ "Root", "Pelvis", "UpperLeg.L", "LowerLeg.L", "UpperLeg.R", "LowerLeg.R", "Foot.L", "Foot.R" },
			{ c_NoJoint, 0, 1, 2, 1, 4, 0, 0 }, rest, c_NoJoint, &error);
		REQUIRE_MESSAGE(skeleton, error);
		constexpr std::array<JointIndex, 2> shins = { 3, 5 };
		constexpr std::array<JointIndex, 2> feet = { 6, 7 };
		// Where a shin ends: its rest bone (0.45 down, 0.15 back) in its frame.
		auto shinTip = [&](std::span<const JointPose> pose, size_t side)
		{
			const IKFrame frame = TwoBoneIK::ComputeFrame(*skeleton, pose, shins[side]);
			return frame.Position + frame.Linear * glm::vec3(0.0f, -0.45f, -0.15f);
		};

		// Without the knees the feet have no legs: the node passes its input through.
		{
			GraphTestHarness harness(FootIKContent(), skeleton, GetIKTestRegistry());
			CHECK_FALSE(FindNode<FootIKNode>(harness, "IK")->IsValidSetup());
		}

		GraphTestHarness harness(FootIKContent({ { "LeftKnee", "LowerLeg.L" }, { "RightKnee", "LowerLeg.R" } }), skeleton, GetIKTestRegistry());
		REQUIRE(FindNode<FootIKNode>(harness, "IK")->IsValidSetup());
		CHECK(FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs[0].Chain.Root == 2);
		// A 0.2 m step under the left foot: it rises onto it, its shin ends at it, the pelvis stays.
		harness.SetProbeResult(0, GroundHit(glm::vec3(0.1f, 0.2f, 0.0f)));
		harness.SetProbeResult(1, GroundHit(glm::vec3(-0.1f, 0.0f, 0.0f)));
		harness.Update(1.0f / 60.0f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), feet[0]), glm::vec3(0.1f, 0.3f, 0.0f), 1.0e-4f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), feet[1]), glm::vec3(-0.1f, 0.1f, 0.0f), 1.0e-4f);
		for (size_t side = 0; side < 2; side++)
			CheckNear(shinTip(harness.GetPose(), side), ModelPosition(*skeleton, harness.GetPose(), feet[side]), 1.0e-4f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_Pelvis), glm::vec3(0.0f, 1.0f, 0.0f), 1.0e-6f);
		CHECK(ModelPosition(*skeleton, harness.GetPose(), shins[0]).z > 0.15f);

		// On the step, the right foot over the floor 0.2 m below: the pelvis drops, and each control still lands on its ground.
		harness.SetProbeResult(0, GroundHit(glm::vec3(0.1f, 0.0f, 0.0f)));
		harness.SetProbeResult(1, GroundHit(glm::vec3(-0.1f, -0.2f, 0.0f)));
		harness.Update(1.0f / 60.0f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_Pelvis), glm::vec3(0.0f, 0.8f, 0.0f), 1.0e-5f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), feet[0]), glm::vec3(0.1f, 0.1f, 0.0f), 1.0e-4f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), feet[1]), glm::vec3(-0.1f, -0.1f, 0.0f), 1.0e-4f);
		for (size_t side = 0; side < 2; side++)
			CheckNear(shinTip(harness.GetPose(), side), ModelPosition(*skeleton, harness.GetPose(), feet[side]), 1.0e-4f);

		// A knee whose leg cannot end at the foot (the foot above it) leaves that leg out.
		GraphTestHarness refused(FootIKContent({ { "LeftFoot", "UpperLeg.L" }, { "LeftKnee", "LowerLeg.L" }, { "RightKnee", "LowerLeg.R" } }), skeleton,
			GetIKTestRegistry());
		CHECK_FALSE(FindNode<FootIKNode>(refused, "IK")->GetRuntime().Legs[0].Chain.IsValid());
		CHECK(FindNode<FootIKNode>(refused, "IK")->GetRuntime().Legs[1].Chain.DetachedEffector);
	}

	TEST_CASE("FootIK keeps control feet's legs whole as the pelvis drops, wherever the controls hang, and counts them in its reach")
	{
		// The legs of the test above with the feet as IK controls, hanging from the root or (rigged otherwise) from the pelvis:
		// either way the pelvis drop moves each foot once, so that its shin still ends at it with its rest length.
		const float shinLength = std::sqrt(0.45f * 0.45f + 0.15f * 0.15f);
		for (const JointIndex controlParent : { JointIndex(0), c_Pelvis })
		{
			INFO("Controls under joint ", controlParent);
			std::vector<JointPose> rest(8);
			rest[1].Translation = glm::vec3(0.0f, 1.0f, 0.0f);
			for (const size_t side : { size_t(0), size_t(1) })
			{
				const size_t hip = 2 + side * 2;
				rest[hip].Translation = glm::vec3(side == 0 ? 0.1f : -0.1f, 0.0f, 0.0f);
				rest[hip + 1].Translation = glm::vec3(0.0f, -0.45f, 0.15f);
				rest[6 + side].Translation = glm::vec3(side == 0 ? 0.1f : -0.1f, controlParent == 0 ? 0.1f : -0.9f, 0.0f);
			}
			std::string error;
			const Ref<Skeleton> skeleton = Skeleton::Create({ "Root", "Pelvis", "UpperLeg.L", "LowerLeg.L", "UpperLeg.R", "LowerLeg.R", "Foot.L", "Foot.R" },
				{ c_NoJoint, 0, 1, 2, 1, 4, controlParent, controlParent }, rest, c_NoJoint, &error);
			REQUIRE_MESSAGE(skeleton, error);
			constexpr std::array<JointIndex, 2> shins = { 3, 5 };
			constexpr std::array<JointIndex, 2> feet = { 6, 7 };

			GraphTestHarness harness(FootIKContent({ { "LeftKnee", "LowerLeg.L" }, { "RightKnee", "LowerLeg.R" } }), skeleton, GetIKTestRegistry());
			const FootIKRuntime& runtime = FindNode<FootIKNode>(harness, "IK")->GetRuntime();
			REQUIRE(runtime.Legs[0].Chain.DetachedEffector);
			CHECK(runtime.Legs[0].FollowsPelvis == (controlParent == 0));
			// On a step, the right foot over the floor 0.2 m below: the pelvis drops 0.2 m.
			harness.SetProbeResult(0, GroundHit(glm::vec3(0.1f, 0.0f, 0.0f)));
			harness.SetProbeResult(1, GroundHit(glm::vec3(-0.1f, -0.2f, 0.0f)));
			harness.Update(1.0f / 60.0f);
			CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_Pelvis), glm::vec3(0.0f, 0.8f, 0.0f), 1.0e-5f);
			CheckNear(ModelPosition(*skeleton, harness.GetPose(), feet[0]), glm::vec3(0.1f, 0.1f, 0.0f), 1.0e-4f);
			CheckNear(ModelPosition(*skeleton, harness.GetPose(), feet[1]), glm::vec3(-0.1f, -0.1f, 0.0f), 1.0e-4f);
			for (size_t side = 0; side < 2; side++)
			{
				const IKFrame shin = TwoBoneIK::ComputeFrame(*skeleton, harness.GetPose(), shins[side]);
				CheckNear(shin.Position + shin.Linear * glm::vec3(0.0f, -0.45f, -0.15f), ModelPosition(*skeleton, harness.GetPose(), feet[side]), 1.0e-4f);
				CHECK(glm::distance(shin.Position, ModelPosition(*skeleton, harness.GetPose(), feet[side])) == doctest::Approx(shinLength).epsilon(1.0e-4));
			}

			// The reach: the pelvis drop (0.4 m) and the longest leg from its hip to its foot, the control's bone included.
			const AnimationNodeDefinition& node = harness.GetDefinition().GetNode(harness.GetDefinition().FindNode("IK"));
			REQUIRE(node.Descriptor->ExtendReach);
			const std::optional<float> reach = node.Descriptor->ExtendReach(node, *skeleton);
			REQUIRE(reach);
			CHECK(*reach == doctest::Approx(0.4f + 2.0f * shinLength));

			// A control foot named for both legs follows the pelvis once.
			if (controlParent == 0)
			{
				GraphTestHarness shared(FootIKContent({ { "RightFoot", "Foot.L" }, { "LeftKnee", "LowerLeg.L" }, { "RightKnee", "LowerLeg.L" } }), skeleton,
					GetIKTestRegistry());
				CHECK(FindNode<FootIKNode>(shared, "IK")->GetRuntime().Legs[0].FollowsPelvis);
				CHECK(FindNode<FootIKNode>(shared, "IK")->GetRuntime().Legs[1].Chain.DetachedEffector);
				CHECK_FALSE(FindNode<FootIKNode>(shared, "IK")->GetRuntime().Legs[1].FollowsPelvis);
			}
		}
	}

	TEST_CASE("FootIK takes a knee named for a foot that hangs from it as the ordinary leg")
	{
		// The feet hang from their shins, and the knees are named anyway (the property invites it): the legs are the ordinary
		// chains, and the pelvis drop carries the feet once.
		const Ref<Skeleton> skeleton = CreateLegsSkeleton();
		GraphTestHarness harness(FootIKContent({ { "LeftKnee", "LowerLeg.L" }, { "RightKnee", "LowerLeg.R" } }), skeleton, GetIKTestRegistry());
		for (const FootIKLeg& leg : FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs)
		{
			CHECK_FALSE(leg.Chain.DetachedEffector);
			CHECK_FALSE(leg.FollowsPelvis);
		}
		harness.SetProbeResult(0, GroundHit(glm::vec3(0.1f, 0.0f, 0.0f)));
		harness.SetProbeResult(1, GroundHit(glm::vec3(-0.1f, -0.2f, 0.0f)));
		harness.Update(1.0f / 60.0f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_Pelvis), glm::vec3(0.0f, 0.8f, 0.0f), 1.0e-5f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(0.1f, 0.1f, 0.0f), 1.0e-4f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_RightFoot), glm::vec3(-0.1f, -0.1f, 0.0f), 1.0e-4f);
		// The shins keep their bones: the feet's translations are the rest pose's.
		CHECK(harness.GetPose()[c_LeftFoot].Translation == skeleton->GetRestPose()[c_LeftFoot].Translation);
		CHECK(harness.GetPose()[c_RightFoot].Translation == skeleton->GetRestPose()[c_RightFoot].Translation);
	}

	TEST_CASE("FootIK's pelvis drop is limited and follows the ground at its speed")
	{
		const Ref<Skeleton> skeleton = CreateLegsSkeleton();
		GraphTestHarness harness(FootIKContent({ { "MaxPelvisDrop", 0.15 }, { "PelvisSpeed", 1.0 } }), skeleton, GetIKTestRegistry());
		harness.SetProbeResult(0, GroundHit(glm::vec3(0.1f, 0.0f, 0.0f)));
		harness.SetProbeResult(1, GroundHit(glm::vec3(-0.1f, 0.0f, 0.0f)));
		harness.Update(0.1f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_Pelvis), glm::vec3(0.0f, 1.0f, 0.0f), 1.0e-6f);
		harness.SetProbeResult(1, GroundHit(glm::vec3(-0.1f, -0.3f, 0.0f)));
		harness.Update(0.1f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_Pelvis), glm::vec3(0.0f, 0.9f, 0.0f), 1.0e-5f);
		harness.Update(0.1f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_Pelvis), glm::vec3(0.0f, 0.85f, 0.0f), 1.0e-5f);
		// The right foot reaches what the dropped pelvis lets it: the leg fully stretched.
		const glm::vec3 rightHip = ModelPosition(*skeleton, harness.GetPose(), 5);
		const float legLength = 2.0f * std::sqrt(0.45f * 0.45f + 0.15f * 0.15f);
		CHECK(glm::distance(ModelPosition(*skeleton, harness.GetPose(), c_RightFoot), rightHip) == doctest::Approx(legLength).epsilon(1.0e-4));
		CHECK(ModelPosition(*skeleton, harness.GetPose(), c_RightFoot).y < 0.0f);
	}

	TEST_CASE("FootIK turns feet to a 20 degree slope, clamped, and reads the slope's plane under the foot")
	{
		const Ref<Skeleton> skeleton = CreateLegsSkeleton();
		const float slope = glm::radians(20.0f);
		// The ground rises along +X: the left foot stands higher than the right.
		const glm::vec3 normal(-std::sin(slope), std::cos(slope), 0.0f);
		auto groundAt = [&](float x, float z) { return glm::vec3(x, std::tan(slope) * x, z); };
		for (const float maxAngle : { 30.0f, 10.0f })
		{
			CAPTURE(maxAngle);
			GraphTestHarness harness(FootIKContent({ { "MaxFootAngle", maxAngle } }), skeleton, GetIKTestRegistry());
			// The hits are 0.3 m from the feet (the probes went down before the character moved): the plane says the height.
			harness.SetProbeResult(0, GroundHit(groundAt(0.4f, 0.2f), normal));
			harness.SetProbeResult(1, GroundHit(groundAt(-0.4f, 0.2f), normal));
			harness.Update(1.0f / 60.0f);
			const float drop = std::tan(slope) * 0.1f;
			CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_Pelvis), glm::vec3(0.0f, 1.0f - drop, 0.0f), 1.0e-5f);
			CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), groundAt(0.1f, 0.0f) + glm::vec3(0.0f, 0.1f, 0.0f), 1.0e-4f);
			CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_RightFoot), groundAt(-0.1f, 0.0f) + glm::vec3(0.0f, 0.1f, 0.0f), 1.0e-4f);
			for (const JointIndex foot : { c_LeftFoot, c_RightFoot })
			{
				const glm::vec3 up = ModelUp(*skeleton, harness.GetPose(), foot);
				CHECK(glm::degrees(std::acos(std::clamp(up.y, -1.0f, 1.0f))) == doctest::Approx(std::min(maxAngle, 20.0f)).epsilon(1.0e-3));
				CHECK(up.x < 0.0f);
				CHECK(std::abs(up.z) < 1.0e-4f);
			}
		}
		// Without AlignToGround the feet keep the animation's rotation.
		GraphTestHarness flat(FootIKContent({ { "AlignToGround", false } }), skeleton, GetIKTestRegistry());
		flat.SetProbeResult(0, GroundHit(groundAt(0.1f, 0.0f), normal));
		flat.SetProbeResult(1, GroundHit(groundAt(-0.1f, 0.0f), normal));
		flat.Update(1.0f / 60.0f);
		CheckNear(ModelUp(*skeleton, flat.GetPose(), c_LeftFoot), glm::vec3(0.0f, 1.0f, 0.0f), 1.0e-5f);
	}

	TEST_CASE("FootIK's weight blends over its times with the Enable input")
	{
		const Ref<Skeleton> skeleton = CreateLegsSkeleton();
		GraphTestHarness harness(FootIKContent({ { "BlendInTime", 0.5 }, { "BlendOutTime", 1.0 } }, false, true), skeleton, GetIKTestRegistry());
		harness.SetProbeResult(0, GroundHit(glm::vec3(0.1f, 0.2f, 0.0f)));
		harness.SetProbeResult(1, GroundHit(glm::vec3(-0.1f, 0.0f, 0.0f)));
		harness.Update(0.25f);
		CHECK(harness.GetInstance().GetProbeRequests().empty());
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(0.1f, 0.1f, 0.0f), 1.0e-6f);
		harness.SetBool("Grounded", true);
		for (const float expected : { 0.5f, 1.0f, 1.0f })
		{
			harness.Update(0.25f);
			CHECK(FindNode<FootIKNode>(harness, "IK")->GetWeight() == doctest::Approx(expected));
			CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(0.1f, 0.1f + 0.2f * expected, 0.0f), 1.0e-4f);
		}
		harness.SetBool("Grounded", false);
		harness.Update(0.25f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(0.1f, 0.1f + 0.2f * 0.75f, 0.0f), 1.0e-4f);
	}

	TEST_CASE("FootIK keeps a foot in place in the world while its Foot event says it is down")
	{
		const Ref<Skeleton> skeleton = CreateLegsSkeleton();
		GraphTestHarness harness(FootIKContent({ { "MaxLockDistance", 0.3 }, { "UnlockTime", 0.2 } }, true), skeleton, GetIKTestRegistry());
		auto ground = [&](float characterX)
		{
			harness.SetProbeResult(0, GroundHit(glm::vec3(characterX + 0.1f, 0.0f, 0.0f)));
			harness.SetProbeResult(1, GroundHit(glm::vec3(characterX - 0.1f, 0.0f, 0.0f)));
		};
		auto moveTo = [&](float x)
		{
			harness.SetWorldTransform(AnimationTransform { glm::vec3(x, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f) });
			ground(x);
			harness.Update(0.1f);
		};
		harness.SetFloat("Phase", static_cast<float>(FootPhase::LeftFootDown));
		moveTo(0.0f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(0.1f, 0.1f, 0.0f), 1.0e-4f);
		CHECK(FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs[0].Locked);
		CHECK_FALSE(FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs[1].Locked);
		// The character moves on: the locked left foot stays where it went down, the right one goes along.
		moveTo(0.1f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(0.0f, 0.1f, 0.0f), 1.0e-4f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_RightFoot), glm::vec3(-0.1f, 0.1f, 0.0f), 1.0e-4f);
		// While the right foot passes, the left one is still down (Esoterica's phase groups): it stays locked.
		harness.SetFloat("Phase", static_cast<float>(FootPhase::RightFootPassing));
		moveTo(0.15f);
		CHECK(FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs[0].Locked);
		CHECK_FALSE(FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs[1].Locked);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(-0.05f, 0.1f, 0.0f), 1.0e-4f);
		// Too far from where the animation puts it: let go, returning over the unlock time (half way after 0.1 s).
		moveTo(0.5f);
		CHECK_FALSE(FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs[0].Locked);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(0.1f + (0.1f - 0.5f - 0.1f) * 0.5f, 0.1f, 0.0f), 1.0e-4f);
		// It does not lock again until its event ends (the foot lifts): it returns to the animation.
		moveTo(0.5f);
		CHECK_FALSE(FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs[0].Locked);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(0.1f, 0.1f, 0.0f), 1.0e-4f);
		// The right foot goes down and locks; the left one is free.
		harness.SetFloat("Phase", static_cast<float>(FootPhase::RightFootDown));
		moveTo(0.55f);
		CHECK_FALSE(FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs[0].Locked);
		CHECK(FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs[1].Locked);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_RightFoot), glm::vec3(-0.1f, 0.1f, 0.0f), 1.0e-4f);
		// The left foot goes down again (it lifted in between) and locks; the right one, let go, returns half way.
		harness.SetFloat("Phase", static_cast<float>(FootPhase::LeftFootDown));
		moveTo(0.6f);
		CHECK(FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs[0].Locked);
		CHECK_FALSE(FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs[1].Locked);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(0.1f, 0.1f, 0.0f), 1.0e-4f);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_RightFoot), glm::vec3(-0.125f, 0.1f, 0.0f), 1.0e-4f);
		// A foot that locks while it returns locks where it is (a quarter of the way back after 0.05 s more): nothing jumps.
		// The left foot passing counts as the right one down.
		harness.SetFloat("Phase", static_cast<float>(FootPhase::LeftFootPassing));
		for (int update = 0; update < 2; update++)
		{
			harness.Update(0.05f);
			CHECK(FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs[1].Locked);
			CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_RightFoot), glm::vec3(-0.1125f, 0.1f, 0.0f), 1.0e-4f);
		}

		// LockFeet off: events change nothing.
		GraphTestHarness unlocked(FootIKContent({ { "LockFeet", false } }, true), skeleton, GetIKTestRegistry());
		unlocked.SetFloat("Phase", static_cast<float>(FootPhase::LeftFootDown));
		unlocked.Update(0.1f);
		CHECK_FALSE(FindNode<FootIKNode>(unlocked, "IK")->GetRuntime().Legs[0].Locked);
	}

	TEST_CASE("FootIK lets a locked foot go with its weight as it turns off")
	{
		const Ref<Skeleton> skeleton = CreateLegsSkeleton();
		GraphTestHarness harness(FootIKContent({ { "BlendOutTime", 0.2 } }, true, true), skeleton, GetIKTestRegistry());
		auto placeAt = [&](float x)
		{
			harness.SetWorldTransform(AnimationTransform { glm::vec3(x, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f) });
			harness.SetProbeResult(0, GroundHit(glm::vec3(x + 0.1f, 0.0f, 0.0f)));
			harness.SetProbeResult(1, GroundHit(glm::vec3(x - 0.1f, 0.0f, 0.0f)));
		};
		harness.SetBool("Grounded", true);
		harness.SetFloat("Phase", static_cast<float>(FootPhase::LeftFootDown));
		placeAt(0.0f);
		harness.Update(0.1f);
		placeAt(0.1f);
		harness.Update(0.1f);
		REQUIRE(FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs[0].Locked);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(0.0f, 0.1f, 0.0f), 1.0e-4f);

		// Enable goes off with the foot still down: it returns to the animation (0.1 m ahead) a weight step per update, with
		// no jump when the node stops solving.
		harness.SetBool("Grounded", false);
		for (const float weight : { 0.75f, 0.5f, 0.25f, 0.0f })
		{
			CAPTURE(weight);
			placeAt(0.1f);
			harness.Update(0.05f);
			CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(0.1f - 0.1f * weight, 0.1f, 0.0f), 1.0e-4f);
		}
		placeAt(0.1f);
		harness.Update(0.05f);
		CHECK_FALSE(FindNode<FootIKNode>(harness, "IK")->GetRuntime().Legs[0].Locked);
		CheckNear(ModelPosition(*skeleton, harness.GetPose(), c_LeftFoot), glm::vec3(0.1f, 0.1f, 0.0f), 1.0e-6f);
	}

	TEST_CASE("Knees animated slightly hyperextended bend the rest pose's way when IK raises the foot")
	{
		const Ref<Skeleton> skeleton = CreateLegsSkeleton();
		const std::optional<TwoBoneIKChain> chain = TwoBoneIK::FindChain(*skeleton, c_LeftFoot);
		REQUIRE(chain);
		// The rest pose bends the left knee forward (+Z); the animation straightens it and bends it 0.5 degrees backwards.
		std::vector<JointPose> pose = skeleton->GetRestPose();
		const float straighten = 2.0f * std::atan(0.15f / 0.45f);
		pose[chain->Middle].Rotation = glm::angleAxis(-(straighten + glm::radians(0.5f)), glm::vec3(1.0f, 0.0f, 0.0f));
		// How far the knee is in front of the hip-to-foot line.
		auto kneeForward = [&]()
		{
			const glm::vec3 hip = ModelPosition(*skeleton, pose, chain->Root);
			const glm::vec3 axis = glm::normalize(ModelPosition(*skeleton, pose, chain->Effector) - hip);
			const glm::vec3 knee = ModelPosition(*skeleton, pose, chain->Middle) - hip;
			return (knee - glm::dot(knee, axis) * axis).z;
		};
		REQUIRE(kneeForward() < 0.0f);

		// As FootIK solves a leg, lifting the foot onto a 0.2 m step.
		const glm::vec3 foot = ModelPosition(*skeleton, pose, chain->Effector) + glm::vec3(0.0f, 0.2f, 0.0f);
		TwoBoneIKSettings settings;
		settings.EffectorRotation = IKEffectorRotation::Animated;
		settings.RestHinge = TwoBoneIK::ComputeRestHinge(*skeleton, *chain);
		settings.BendDirection = glm::vec3(0.0f, 0.0f, 1.0f);
		REQUIRE(TwoBoneIK::SolvePose(*skeleton, pose, *chain, AnimationTransform { foot, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) }, settings));
		CheckNear(ModelPosition(*skeleton, pose, chain->Effector), foot, 1.0e-4f);
		CHECK(kneeForward() > 0.1f);
	}

	TEST_CASE("FootIK locks the feet a clip setup's Foot events say are down, played by a Clip node")
	{
		const Ref<Skeleton> skeleton = CreateLegsSkeleton();
		// A second of standing (the pelvis at its rest height), whose setup puts the left foot down in the first half and the
		// right one in the second, as the clip editor marks them.
		std::vector<AnimationChannelData> channels;
		channels.push_back(MakeChannel("Pelvis", AnimationPath::Translation, AnimationInterpolation::Linear, { 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f }));
		std::string error;
		const Ref<AnimationClip> clip = AnimationClip::Create("Stand", std::move(channels), &error);
		REQUIRE_MESSAGE(clip, error);
		clip->Handle = UUID(0x57A2D);
		AnimationClipSetupData data;
		data.Clip = clip->Handle;
		AnimationEventTrack feet;
		feet.Name = "Feet";
		feet.Type = AnimationEventType::Foot;
		feet.Kind = AnimationEventTrackKind::Duration;
		AnimationClipEvent left;
		left.Duration = 0.5f;
		left.Foot = FootPhase::LeftFootDown;
		AnimationClipEvent right = left;
		right.StartTime = 0.5f;
		right.Foot = FootPhase::RightFootDown;
		feet.Events = { left, right };
		data.Tracks = { feet };
		const Ref<AnimationClipSetup> setup = AnimationClipSetup::Create(data, &error);
		REQUIRE_MESSAGE(setup, error);

		Json ik = { { "LeftFoot", "Foot.L" }, { "RightFoot", "Foot.R" }, { "Pelvis", "Pelvis" }, { "PelvisSpeed", 0.0 }, { "BlendInTime", 0.0 }, { "BlendOutTime", 0.0 } };
		const Ref<const AnimationGraphDefinition> definition = GraphTestHarness::Compile(GraphContentJson(
			Array({ NodeJson("Stand", "Clip", { { "Clip", "0000000000057A2D" } }), NodeJson("IK", "FootIK", ik) }),
			Array({ LinkJson("Stand", "IK", "Input"), LinkJson("IK", "$Result", "Pose") })));
		REQUIRE(definition->GetResources().size() == 1);
		auto play = [&](const Ref<Asset>& resource, std::vector<std::pair<bool, bool>>& locks)
		{
			const std::vector<Ref<Asset>> resources { resource };
			GraphTestHarness harness(definition, skeleton, resources);
			harness.SetProbeResult(0, GroundHit(glm::vec3(0.1f, 0.0f, 0.0f)));
			harness.SetProbeResult(1, GroundHit(glm::vec3(-0.1f, 0.0f, 0.0f)));
			for (int update = 0; update < 8; update++)
			{
				harness.Update(0.1f);
				const FootIKRuntime& runtime = FindNode<FootIKNode>(harness, "IK")->GetRuntime();
				locks.emplace_back(runtime.Legs[0].Locked, runtime.Legs[1].Locked);
			}
		};
		// The setup bound to its clip: the left foot locks while its phase lasts, then the right one.
		std::vector<std::pair<bool, bool>> locks;
		play(std::const_pointer_cast<AnimationClipSetup>(setup->GetBound(clip)), locks);
		CHECK(locks[0] == std::make_pair(true, false));
		CHECK(locks[3] == std::make_pair(true, false));
		CHECK(locks[6] == std::make_pair(false, true));
		CHECK(locks[7] == std::make_pair(false, true));
		// The bare clip has no events: nothing locks.
		std::vector<std::pair<bool, bool>> bare;
		play(clip, bare);
		for (const std::pair<bool, bool>& lock : bare)
			CHECK(lock == std::make_pair(false, false));
	}

	TEST_CASE("FootIK passes its input through when the skeleton has no legs to solve")
	{
		const Ref<Skeleton> skeleton = CreateLegsSkeleton();
		GraphTestHarness harness(FootIKContent({ { "LeftFoot", "Pelvis" }, { "RightFoot", "Missing" } }), skeleton, GetIKTestRegistry());
		harness.SetProbeResult(0, GroundHit(glm::vec3(0.1f, 0.2f, 0.0f)));
		harness.Update(1.0f / 60.0f);
		CHECK_FALSE(FindNode<FootIKNode>(harness, "IK")->IsValidSetup());
		CHECK(harness.GetInstance().GetProbeRequests().empty());
		CHECK(std::vector<JointPose>(harness.GetPose().begin(), harness.GetPose().end()) == skeleton->GetRestPose());
	}

	TEST_CASE("IK poses are bit-identical with any number of threads")
	{
		const Ref<Skeleton> skeleton = CreateLegsSkeleton();
		Json content = FootIKContent({ { "PelvisSpeed", 0.5 }, { "BlendInTime", 0.3 } }, true);
		content["Graph"]["Nodes"].push_back(NodeJson("Reach", "TwoBoneIK", { { "Effector", "Foot.R" }, { "TargetJoint", "Pelvis" }, { "TargetOffset", Array({ 0.2, -0.6, 0.3 }) } }));
		for (Json& link : content["Graph"]["Links"])
		{
			if (link["To"] == "$Result")
				link["From"] = "Reach";
		}
		content["Graph"]["Links"].push_back(LinkJson("IK", "Reach", "Input"));
		const Ref<const AnimationGraphDefinition> definition = GraphTestHarness::Compile(content, GetIKTestRegistry());

		// 64 animators on uneven ground, walking at different speeds with their left feet down every other two updates.
		auto run = [&]()
		{
			constexpr uint32_t c_Animators = 64;
			std::vector<Scope<AnimationGraphInstance>> instances;
			std::vector<PoseBufferPool> pools(c_Animators);
			std::vector<std::vector<JointPose>> poses(c_Animators, skeleton->GetRestPose());
			for (uint32_t index = 0; index < c_Animators; index++)
				instances.push_back(CreateScope<AnimationGraphInstance>(definition, skeleton));
			std::vector<uint8_t> bytes;
			for (int update = 0; update < 30; update++)
			{
				JobSystem::ParallelFor(c_Animators, 1, [&](uint32_t begin, uint32_t end)
				{
					for (uint32_t index = begin; index < end; index++)
					{
						AnimationGraphInstance& instance = *instances[index];
						const float time = static_cast<float>(update) / 30.0f;
						const float x = time * (1.0f + 0.05f * static_cast<float>(index));
						instance.SetFloat(0, update % 4 < 2 ? 0.0f : -1.0f);
						const AnimationTransform world { glm::vec3(x, 0.01f * static_cast<float>(index), 0.0f), glm::angleAxis(0.01f * static_cast<float>(index), glm::vec3(0.0f, 1.0f, 0.0f)) };
						instance.Update(1.0f / 30.0f, world);
						instance.ExecutePrePhysicsTasks(pools[index], poses[index]);
						const std::span<GraphProbeResult> results = instance.GetProbeResults();
						const std::span<const GraphProbeRequest> requests = instance.GetProbeRequests();
						for (size_t probe = 0; probe < results.size(); probe++)
						{
							const glm::vec3 origin = requests[probe].Origin;
							results[probe].Hit = true;
							results[probe].Position = glm::vec3(origin.x, 0.1f * std::sin(origin.x * 3.0f + origin.z), origin.z);
							results[probe].Normal = glm::normalize(glm::vec3(-0.3f * std::cos(origin.x * 3.0f + origin.z), 1.0f, 0.0f));
						}
						instance.ExecutePostPhysicsTasks(world, poses[index]);
					}
				});
				for (const std::vector<JointPose>& pose : poses)
				{
					const size_t offset = bytes.size();
					bytes.resize(offset + pose.size() * sizeof(JointPose));
					std::memcpy(bytes.data() + offset, pose.data(), pose.size() * sizeof(JointPose));
				}
			}
			return bytes;
		};
		// Without the job system everything runs on this thread.
		const std::vector<uint8_t> reference = run();
		for (const uint32_t threads : { 1u, 7u })
		{
			CAPTURE(threads);
			ScopedJobSystem jobs(threads, 1);
			CHECK(run() == reference);
		}
	}
}
