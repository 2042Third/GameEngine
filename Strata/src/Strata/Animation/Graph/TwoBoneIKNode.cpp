// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_TwoBoneIK.cpp,
// Code/Engine/Animation/TaskSystem/Tasks/Animation_Task_TwoBoneIK.cpp, Code/Engine/Animation/AnimationTarget.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/TwoBoneIKNode.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Core/Assert.h"

#include <optional>
#include <string>
#include <utility>

namespace Strata
{

	namespace
	{

		// Pins and properties, in the descriptor's order.
		enum TwoBoneIKPin : uint32_t
		{
			c_InputPin = 0,
			c_TargetPin,
			c_PolePin,
			c_EnablePin
		};

		enum TwoBoneIKProperty : uint32_t
		{
			c_EffectorProperty = 0,
			c_TargetJointProperty,
			c_TargetOffsetProperty,
			c_TargetSpaceProperty,
			c_EffectorRotationProperty,
			c_BlendModeProperty,
			c_BlendInTimeProperty,
			c_BlendOutTimeProperty
		};

		template<typename T>
		T EnumProperty(const AnimationNodeDefinition& node, uint32_t property, T last)
		{
			const int32_t value = node.GetInt(property);
			return value >= 0 && value <= static_cast<int32_t>(last) ? static_cast<T>(value) : T {};
		}

	}

	std::optional<AnimationTransform> IKTargetSource::Resolve(const Skeleton& skeleton, std::span<const JointPose> pose, const AnimationTransform& worldInverse) const
	{
		const AnimationTransform transform = Transform.ToTransform();
		if (Joint == c_NoJoint)
			return Space == IKTargetSpace::World ? worldInverse.Compose(transform) : transform;
		if (Joint >= skeleton.GetJointCount())
			return std::nullopt;
		const AnimationTransform joint = TwoBoneIK::ComputeFrame(skeleton, pose, Joint).ToTransform();
		switch (Offset)
		{
			case IKTargetOffset::None: return joint;
			case IKTargetOffset::Joint: return joint.Compose(transform);
			case IKTargetOffset::Character:
				return AnimationTransform { joint.Translation + transform.Translation, AnimationMath::Normalize(transform.Rotation * joint.Rotation) };
		}
		return joint;
	}

	bool TwoBoneIKTask::Execute(const TwoBoneIKTask& task, PoseTaskExecution& execution)
	{
		PoseBuffer* buffer = execution.TransferDependencyPoseBuffer(0);
		if (!buffer)
			return false;
		// Differences to add to a pose have no chain to solve: they pass through.
		if (buffer->State == PoseState::Additive || buffer->State == PoseState::Zero)
			return true;
		const Skeleton& skeleton = execution.GetSkeleton();
		const std::optional<AnimationTransform> target = task.Target.Resolve(skeleton, buffer->Joints, execution.GetWorldTransformInverse());
		if (!target)
			return true;
		TwoBoneIKSettings settings;
		settings.EffectorRotation = task.EffectorRotation;
		settings.BlendMode = task.BlendMode;
		settings.Weight = task.Weight;
		settings.RestHinge = task.RestHinge;
		if (task.HasPole)
		{
			if (const std::optional<AnimationTransform> pole = task.Pole.Resolve(skeleton, buffer->Joints, execution.GetWorldTransformInverse()))
				settings.Pole = pole->Translation;
		}
		if (TwoBoneIK::SolvePose(skeleton, buffer->Joints, task.Chain, *target, settings))
			buffer->State = PoseState::Pose;
		return true;
	}

	bool TwoBoneIKTask::NeedsWorld() const
	{
		const auto inWorld = [](const IKTargetSource& source) { return source.Joint == c_NoJoint && source.Space == IKTargetSpace::World; };
		return inWorld(Target) || (HasPole && inWorld(Pole));
	}

	TwoBoneIKNode::TwoBoneIKNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation), m_Input(instantiation.GetInput<PoseNode>(c_InputPin)), m_Target(instantiation.GetInput<TargetValueNode>(c_TargetPin)),
		m_Pole(instantiation.GetInput<TargetValueNode>(c_PolePin)), m_Enable(instantiation.GetInput<BoolValueNode>(c_EnablePin)),
		m_TargetJoint(instantiation.GetJoint(c_TargetJointProperty)), m_TargetOffset(instantiation.Node.GetVector(c_TargetOffsetProperty)),
		m_Space(EnumProperty(instantiation.Node, c_TargetSpaceProperty, IKTargetSpace::World)),
		m_EffectorRotation(EnumProperty(instantiation.Node, c_EffectorRotationProperty, IKEffectorRotation::Chain)),
		m_BlendMode(EnumProperty(instantiation.Node, c_BlendModeProperty, IKBlendMode::Pose)),
		m_BlendInTime(instantiation.Node.GetFloat(c_BlendInTimeProperty)), m_BlendOutTime(instantiation.Node.GetFloat(c_BlendOutTimeProperty))
	{
		const JointIndex effector = instantiation.GetJoint(c_EffectorProperty);
		if (const std::optional<TwoBoneIKChain> chain = effector != c_NoJoint ? TwoBoneIK::FindChain(instantiation.AnimatedSkeleton, effector) : std::nullopt)
		{
			m_Chain = *chain;
			m_RestHinge = TwoBoneIK::ComputeRestHinge(instantiation.AnimatedSkeleton, m_Chain);
		}
		m_ValidSetup = m_Chain.IsValid() && (m_Target || m_TargetJoint != c_NoJoint);
	}

	void TwoBoneIKNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Input->Initialize(context, initialTime);
		m_Duration = m_Input->GetDuration();
		m_PreviousTime = m_Input->GetPreviousTime();
		m_CurrentTime = m_Input->GetCurrentTime();
		if (m_Target)
			m_Target->Initialize(context);
		if (m_Pole)
			m_Pole->Initialize(context);
		// As Esoterica: the IK starts fully on, or off, as its Enable input is when the node starts.
		if (m_Enable)
		{
			m_Enable->Initialize(context);
			m_Weight.Reset(m_Enable->GetValue<bool>(context));
		}
		else
		{
			m_Weight.Reset(true);
		}
	}

	void TwoBoneIKNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Enable)
			m_Enable->Shutdown(context);
		if (m_Pole)
			m_Pole->Shutdown(context);
		if (m_Target)
			m_Target->Shutdown(context);
		m_Input->Shutdown(context);
		PoseNode::ShutdownInternal(context);
	}

	bool TwoBoneIKNode::MakeSource(const AnimationTarget& target, const Skeleton& skeleton, uint32_t slot, IKTargetSource& outSource)
	{
		outSource = IKTargetSource();
		switch (target.TargetKind)
		{
			case AnimationTarget::Kind::Unset:
				return false;
			case AnimationTarget::Kind::Transform:
				outSource.Transform = IKTargetTransform(target.Transform);
				outSource.Space = m_Space;
				return true;
			case AnimationTarget::Kind::Joint:
				if (target.Joint != m_CachedJointIDs[slot])
				{
					m_CachedJointIDs[slot] = target.Joint;
					m_CachedJoints[slot] = TwoBoneIK::FindJoint(skeleton, target.Joint);
				}
				if (m_CachedJoints[slot] == c_NoJoint)
					return false;
				outSource.Joint = m_CachedJoints[slot];
				outSource.Transform = IKTargetTransform(target.Transform);
				if (target.UseJointOffset)
					outSource.Offset = target.IsOffsetRelativeToJoint ? IKTargetOffset::Joint : IKTargetOffset::Character;
				return true;
		}
		return false;
	}

	PoseNodeResult TwoBoneIKNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		MarkNodeActive(context);
		PoseNodeResult result = m_Input->Update(context, updateRange);
		m_Duration = m_Input->GetDuration();
		m_PreviousTime = m_Input->GetPreviousTime();
		m_CurrentTime = m_Input->GetCurrentTime();
		if (!result.HasRegisteredTasks() || !m_ValidSetup)
			return result;

		const bool enabled = m_Enable ? m_Enable->GetValue<bool>(context) : true;
		const float weight = m_Weight.Update(context.DeltaTime, enabled, m_BlendInTime, m_BlendOutTime);
		if (weight <= 0.0f)
			return result;

		TwoBoneIKTask task;
		if (m_Target)
		{
			if (!MakeSource(m_Target->GetValue<AnimationTarget>(context), *context.AnimatedSkeleton, 0, task.Target))
				return result;
		}
		else
		{
			task.Target.Joint = m_TargetJoint;
			task.Target.Transform.Translation = m_TargetOffset;
			task.Target.Offset = IKTargetOffset::Joint;
		}
		if (m_Pole)
			task.HasPole = MakeSource(m_Pole->GetValue<AnimationTarget>(context), *context.AnimatedSkeleton, 1, task.Pole);
		task.Chain = m_Chain;
		task.EffectorRotation = m_EffectorRotation;
		task.BlendMode = m_BlendMode;
		task.Weight = weight;
		task.RestHinge = m_RestHinge;
		PoseTaskIndex ik = c_NoPoseTask;
		if (task.NeedsWorld())
		{
			ik = context.Tasks->Register(GetNodeIndex(), task, { result.Task });
		}
		else
		{
			TwoBoneIKCharacterTask characterTask;
			static_cast<TwoBoneIKTask&>(characterTask) = task;
			ik = context.Tasks->Register(GetNodeIndex(), characterTask, { result.Task });
		}
		if (ik != c_NoPoseTask)
			result.Task = ik;
		return result;
	}

	void RegisterTwoBoneIKNode(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<TwoBoneIKNode>(TwoBoneIKNode::c_TypeName, "IK", GraphValueType::Pose,
			"Its Input's pose with a two-bone chain (the Effector joint, its parent and grandparent: a hand, elbow and shoulder) solved "
			"after physics so that the effector reaches a target: the Target input, or the TargetJoint moved by TargetOffset when that is "
			"unconnected. Pole says where the middle joint points; Enable turns it on and off over the blend times");
		descriptor.Inputs = {
			{ "Input", GraphValueType::Pose, true, "The pose to solve the chain in" },
			{ "Target", GraphValueType::Target, false, "Where the effector goes (a transform in TargetSpace, or a joint with an offset); "
				"unconnected: TargetJoint and TargetOffset; an unset target turns the IK off" },
			{ "Pole", GraphValueType::Target, false, "A point the middle joint (elbow, knee) points towards; unconnected: the chain bends in "
				"the plane it is in" },
			{ "Enable", GraphValueType::Bool, false, "Whether the IK is on (blending over BlendInTime and BlendOutTime); unconnected: on" }
		};
		descriptor.Properties.push_back(AnimationNodeProperty::Joint("Effector", false, "The joint that reaches the target; its parent and grandparent bend"));
		descriptor.Properties.push_back(AnimationNodeProperty::Joint("TargetJoint", true, "The joint the effector reaches while the Target input is unconnected"));
		descriptor.Properties.push_back(AnimationNodeProperty::Vector("TargetOffset", glm::vec3(0.0f), "The target's offset from TargetJoint, in that joint's space (metres)"));
		descriptor.Properties.push_back(AnimationNodeProperty::Enum("TargetSpace", { "Character", "World" }, 0,
			"The space of transform targets from the Target and Pole inputs: the character's or the world's"));
		// Animated by default: a target made from a position alone (a Vector, a joint with an offset) would otherwise snap the
		// hand or foot to that target's rotation as the IK turns on.
		descriptor.Properties.push_back(AnimationNodeProperty::Enum("EffectorRotation", { "Target", "Animated", "Chain" }, 1,
			"The effector's rotation: the target's (Target copies the target's rotation, a joint's or the transform's), the "
			"animation's in character space (Animated, the default: for targets that only say where), or turned with the chain"));
		descriptor.Properties.push_back(AnimationNodeProperty::Enum("BlendMode", { "Effector", "Pose" }, 0,
			"How a partial weight applies: by moving the target from the effector (Effector), or by blending the solved joints (Pose)"));
		descriptor.Properties.push_back(AnimationNodeProperty::Float("BlendInTime", 0.2f, 0.0f, 10.0f, "Seconds the IK takes to turn fully on"));
		descriptor.Properties.push_back(AnimationNodeProperty::Float("BlendOutTime", 0.2f, 0.0f, 10.0f, "Seconds the IK takes to turn fully off"));
		descriptor.MaxTasksPerUpdate = 1;
		// The chain turns about its root joint: what it moves stays within the chain below the root.
		descriptor.ExtendReach = [](const AnimationNodeDefinition& node, const Skeleton& skeleton) -> std::optional<float>
		{
			const std::string& name = node.GetString(c_EffectorProperty);
			const JointIndex effector = name.empty() ? c_NoJoint : skeleton.FindJoint(name);
			const std::optional<TwoBoneIKChain> chain = effector != c_NoJoint ? TwoBoneIK::FindChain(skeleton, effector) : std::nullopt;
			return chain ? skeleton.GetChainLengthBelow(chain->Root) : 0.0f;
		};
		std::string error;
		const bool registered = registry.Register(std::move(descriptor), &error);
		ST_CORE_VERIFY(registered, "{}", error);
	}

}
