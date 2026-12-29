// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_FootIK.cpp,
// Code/Engine/Animation/TaskSystem/Tasks/Animation_Task_FootIK.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/FootIKNode.h"

#include "Strata/Animation/AnimationEventTypes.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Core/Assert.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>

namespace Strata
{

	namespace
	{

		enum FootIKPin : uint32_t
		{
			c_InputPin = 0,
			c_EnablePin
		};

		enum FootIKProperty : uint32_t
		{
			c_LeftFootProperty = 0,
			c_RightFootProperty,
			c_PelvisProperty,
			c_LayerMaskProperty,
			c_MaxStepDownProperty,
			c_MaxPelvisDropProperty,
			c_PelvisSpeedProperty,
			c_AlignToGroundProperty,
			c_MaxFootAngleProperty,
			c_LockFeetProperty,
			c_MaxLockDistanceProperty,
			c_UnlockTimeProperty,
			c_BlendInTimeProperty,
			c_BlendOutTimeProperty,
			c_KneeDirectionProperty,
			c_LeftKneeProperty,
			c_RightKneeProperty,
			c_GapWidthProperty
		};

		// A leg's chain: the foot's parent and grandparent, or with a knee named the knee and its parent, the foot a control
		// joint the knee's lower bone ends at (TwoBoneIK::FindDetachedChain).
		std::optional<TwoBoneIKChain> FindLegChain(const Skeleton& skeleton, JointIndex foot, JointIndex knee)
		{
			if (foot == c_NoJoint)
				return std::nullopt;
			return knee == c_NoJoint ? TwoBoneIK::FindChain(skeleton, foot) : TwoBoneIK::FindDetachedChain(skeleton, foot, knee);
		}

		JointIndex FindNamedJoint(const Skeleton& skeleton, const std::string& name)
		{
			return name.empty() ? c_NoJoint : skeleton.FindJoint(name);
		}

		constexpr glm::vec3 c_Up = glm::vec3(0.0f, 1.0f, 0.0f);
		// Probes start at least this far above the foot (a hip below its foot is no place to start from).
		constexpr float c_MinProbeHeight = 0.1f;
		// The ground under a foot is the hit's plane at the foot (the probe was aimed before physics moved the character),
		// for planes no steeper than this normal and corrections no larger than this distance; else the hit's height.
		constexpr float c_MinPlaneNormalY = 0.25f;
		constexpr float c_MaxPlaneCorrection = 0.5f;
		// The ground around a foot is looked at only where the ground under it is this far below the character's (character
		// space): elsewhere it is in no gap, and a foot costs one ray.
		constexpr float c_GapDepth = 0.02f;
		// A foot is down while the weights of its Foot events reach this.
		constexpr float c_FootDownWeight = 0.5f;

		bool IsFinite(const glm::vec3& vector)
		{
			return std::isfinite(vector.x) && std::isfinite(vector.y) && std::isfinite(vector.z);
		}

		// What a leg's probe says about the ground under its foot, in character space.
		struct FootGround
		{
			bool Hit = false;
			float Height = 0.0f;      // Where the hit's plane passes under the foot
			float PointHeight = 0.0f; // Of the hit itself
			glm::vec3 Normal = c_Up;
		};

		FootGround ReadGround(const GraphProbeResult* result, const glm::vec3& foot, float hipHeight, float maxStepDown, const AnimationTransform& worldInverse)
		{
			FootGround ground;
			if (!result || !result->Hit || !IsFinite(result->Position) || !IsFinite(result->Normal))
				return ground;
			const glm::vec3 point = worldInverse.TransformPoint(result->Position);
			glm::vec3 normal = worldInverse.TransformDirection(result->Normal);
			const float normalLength = std::sqrt(glm::dot(normal, normal));
			normal = normalLength > 1.0e-6f ? normal / normalLength : c_Up;
			float height = point.y;
			if (normal.y >= c_MinPlaneNormalY)
			{
				const float planeHeight = point.y - (normal.x * (foot.x - point.x) + normal.z * (foot.z - point.z)) / normal.y;
				if (std::abs(planeHeight - point.y) <= c_MaxPlaneCorrection)
					height = planeHeight;
			}
			ground.Hit = true;
			ground.Height = std::clamp(height, -maxStepDown, std::max(hipHeight, 0.0f));
			ground.PointHeight = point.y;
			ground.Normal = normal.y > 0.0f ? normal : c_Up;
			return ground;
		}

		// A foot over a gap: where the ground on both sides of it, along one of the lines, is higher than the ground under it, the
		// foot stays on what is between them, but never above the character's own ground (one that stands in the gap stands on its
		// floor). The edge of a step has one higher side, and a slope none (ReadGround says every hit's plane at the foot): both stay
		// as they are, as does a ditch whose sides are both farther than half of GapWidth.
		// The plane of a gap's rising side ends at its rim: a foot that swung on since its probe was aimed is not lifted along it
		// above everything the probes found.
		void PassOverGap(FootGround& ground, const std::array<FootGround, FootIKTask::c_GapProbes>& around)
		{
			if (!ground.Hit)
				return;
			const FootGround* highest = nullptr;
			for (const FootGround& other : around)
			{
				if (other.Hit && (!highest || other.PointHeight > highest->PointHeight))
					highest = &other;
			}
			if (highest && ground.Height > std::max(highest->PointHeight, ground.PointHeight))
			{
				ground.Height = std::max(highest->PointHeight, ground.PointHeight);
				ground.Normal = highest->Normal;
			}
			for (size_t line = 0; line < FootIKTask::c_GapLines; line++)
			{
				for (const auto& [firstFar, secondFar] : { std::pair(false, false), std::pair(false, true), std::pair(true, false) })
				{
					const FootGround& first = around[FootIKTask::GetGapProbe(line, 0, firstFar)];
					const FootGround& second = around[FootIKTask::GetGapProbe(line, 1, secondFar)];
					const float height = std::min({ first.Height, second.Height, 0.0f });
					if (!first.Hit || !second.Hit || !(height > ground.Height))
						continue;
					ground.Height = height;
					const glm::vec3 normal = first.Normal + second.Normal; // Both point up
					ground.Normal = normal / std::sqrt(glm::dot(normal, normal));
				}
			}
		}

		// Moves a joint by `offset` in character space (its translation is in its parent's space).
		void MoveJoint(const Skeleton& skeleton, std::span<JointPose> pose, JointIndex joint, const glm::vec3& offset)
		{
			const IKFrame parent = TwoBoneIK::ComputeFrame(skeleton, pose, skeleton.GetParent(joint));
			if (!(std::abs(glm::determinant(parent.Linear)) > 1.0e-12f))
				return;
			const glm::vec3 local = glm::inverse(parent.Linear) * offset;
			if (IsFinite(local))
				pose[joint].Translation += local;
		}

		// The turn from up to the ground's normal, at most maxAngle radians, scaled by the weight.
		glm::quat GroundTurn(const glm::vec3& normal, float maxAngle, float weight)
		{
			glm::quat turn = TwoBoneIK::RotationBetween(c_Up, normal);
			const float angle = 2.0f * std::acos(std::clamp(std::abs(turn.w), 0.0f, 1.0f));
			const glm::quat identity(1.0f, 0.0f, 0.0f, 0.0f);
			if (angle > maxAngle)
				turn = angle > 0.0f ? AnimationMath::Slerp(identity, turn, maxAngle / angle) : identity;
			return weight < 1.0f ? AnimationMath::Slerp(identity, turn, weight) : turn;
		}

	}

	void FootIKRuntime::ResetState()
	{
		for (FootIKLeg& leg : Legs)
		{
			leg.Locked = false;
			leg.WaitsForLift = false;
			leg.LockWeight = 0.0f;
		}
		PelvisOffset = 0.0f;
		HasPelvisOffset = false;
	}

	bool FootIKTask::Execute(const FootIKTask& task, PoseTaskExecution& execution)
	{
		PoseBuffer* buffer = execution.TransferDependencyPoseBuffer(0);
		if (!buffer || !task.Runtime)
			return false;
		if (buffer->State == PoseState::Additive || buffer->State == PoseState::Zero)
			return true;
		FootIKRuntime& runtime = *task.Runtime;
		const Skeleton& skeleton = execution.GetSkeleton();
		const std::span<JointPose> pose = buffer->Joints;
		if (pose.size() < skeleton.GetJointCount())
			return false;
		const AnimationTransform& world = execution.GetWorldTransform();
		const AnimationTransform& worldInverse = execution.GetWorldTransformInverse();
		// A non-finite time step (NaN passes std::max) would poison the pelvis offset and the lock weights for good.
		const float deltaTime = std::isfinite(execution.GetDeltaTime()) ? std::max(execution.GetDeltaTime(), 0.0f) : 0.0f;
		const float weight = std::clamp(task.Weight, 0.0f, 1.0f);

		// The animated feet (before IK), remembered for the next probes, and the ground under them.
		std::array<IKFrame, 2> feet;
		std::array<FootGround, 2> grounds;
		float lowest = 0.0f;
		for (size_t side = 0; side < runtime.Legs.size(); side++)
		{
			FootIKLeg& leg = runtime.Legs[side];
			if (!leg.Chain.IsValid())
				continue;
			feet[side] = TwoBoneIK::ComputeFrame(skeleton, pose, leg.Chain.Effector);
			const float hipHeight = TwoBoneIK::ComputeFrame(skeleton, pose, leg.Chain.Root).Position.y;
			leg.LastFoot = feet[side].Position;
			leg.LastHipHeight = hipHeight;
			grounds[side] = ReadGround(execution.GetProbeResult(task.Probes[side]), feet[side].Position, hipHeight, runtime.MaxStepDown, worldInverse);
			if (!grounds[side].Hit)
				continue;
			std::array<FootGround, FootIKTask::c_GapProbes> around;
			for (size_t probe = 0; probe < around.size() && task.FirstGapProbes[side] != c_NoGraphProbe; probe++)
			{
				const GraphProbeResult* result = execution.GetProbeResult(static_cast<GraphProbeIndex>(task.FirstGapProbes[side] + probe));
				around[probe] = ReadGround(result, feet[side].Position, hipHeight, runtime.MaxStepDown, worldInverse);
			}
			PassOverGap(grounds[side], around);
			lowest = std::min(lowest, grounds[side].Height);
		}

		// The pelvis drops by the lower foot's ground, so that its leg reaches; it moves there at the pelvis speed.
		const float pelvisTarget = std::max(lowest, -runtime.MaxPelvisDrop);
		if (!runtime.HasPelvisOffset || runtime.PelvisSpeed <= 0.0f)
		{
			runtime.PelvisOffset = pelvisTarget;
		}
		else
		{
			const float step = runtime.PelvisSpeed * deltaTime;
			runtime.PelvisOffset += std::clamp(pelvisTarget - runtime.PelvisOffset, -step, step);
		}
		runtime.HasPelvisOffset = true;
		const float pelvisOffset = runtime.PelvisOffset * weight;
		if (runtime.Pelvis != c_NoJoint && runtime.Pelvis < skeleton.GetJointCount() && pelvisOffset != 0.0f)
		{
			MoveJoint(skeleton, pose, runtime.Pelvis, c_Up * pelvisOffset);
			// Feet that are IK controls outside the pelvis do not hang from it: they go down with it, so that each still ends its
			// leg (a detached effector's lower bone is its distance to the knee as the pose has it).
			for (const FootIKLeg& leg : runtime.Legs)
			{
				if (leg.Chain.IsValid() && leg.FollowsPelvis)
					MoveJoint(skeleton, pose, leg.Chain.Effector, c_Up * pelvisOffset);
			}
		}

		for (size_t side = 0; side < runtime.Legs.size(); side++)
		{
			FootIKLeg& leg = runtime.Legs[side];
			if (!leg.Chain.IsValid())
				continue;
			AnimationTransform goal;
			goal.Translation = feet[side].Position + c_Up * (grounds[side].Height * weight);
			goal.Rotation = feet[side].Rotation;
			if (runtime.AlignToGround && grounds[side].Hit)
				goal.Rotation = AnimationMath::Normalize(GroundTurn(grounds[side].Normal, runtime.MaxFootAngle, weight) * feet[side].Rotation);

			// Locking: the foot stays where it went down in the world until its event ends, or until it is too far from where
			// the animation puts it (then it waits for the foot to lift before it locks again). A foot let go returns over the
			// unlock time; one that locks while returning locks where it is, so nothing jumps. The node's weight scales the pull,
			// so a foot held while the node blends out returns to the animation with everything else.
			const bool requested = runtime.LockFeet && task.LockRequested[side];
			if (requested)
			{
				if (leg.Locked && glm::distance(worldInverse.TransformPoint(leg.LockPosition), goal.Translation) > runtime.MaxLockDistance)
				{
					leg.Locked = false;
					leg.WaitsForLift = true;
				}
			}
			else
			{
				leg.Locked = false;
				leg.WaitsForLift = false;
			}
			if (!leg.Locked && leg.LockWeight > 0.0f)
				leg.LockWeight = runtime.UnlockTime > 0.0f ? std::max(leg.LockWeight - deltaTime / runtime.UnlockTime, 0.0f) : 0.0f;
			if (leg.LockWeight > 0.0f)
			{
				const glm::vec3 locked = worldInverse.TransformPoint(leg.LockPosition);
				goal.Translation += (locked - goal.Translation) * (leg.LockWeight * weight);
			}
			if (requested && !leg.Locked && !leg.WaitsForLift)
			{
				leg.Locked = true;
				leg.LockWeight = 1.0f;
				leg.LockPosition = world.TransformPoint(goal.Translation);
			}

			TwoBoneIKSettings settings;
			settings.EffectorRotation = IKEffectorRotation::Target;
			settings.RestHinge = leg.RestHinge;
			settings.BendDirection = runtime.KneeDirection;
			TwoBoneIK::SolvePose(skeleton, pose, leg.Chain, goal, settings);
		}
		buffer->State = PoseState::Pose;
		return true;
	}

	FootIKNode::FootIKNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation), m_Input(instantiation.GetInput<PoseNode>(c_InputPin)), m_Enable(instantiation.GetInput<BoolValueNode>(c_EnablePin)),
		m_Skeleton(&instantiation.AnimatedSkeleton), m_BlendInTime(instantiation.Node.GetFloat(c_BlendInTimeProperty)),
		m_BlendOutTime(instantiation.Node.GetFloat(c_BlendOutTimeProperty))
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		const std::array<JointIndex, 2> feet = { instantiation.GetJoint(c_LeftFootProperty), instantiation.GetJoint(c_RightFootProperty) };
		const std::array<JointIndex, 2> knees = { instantiation.GetJoint(c_LeftKneeProperty), instantiation.GetJoint(c_RightKneeProperty) };
		m_Runtime.Pelvis = instantiation.GetJoint(c_PelvisProperty);
		for (size_t side = 0; side < feet.size(); side++)
		{
			const std::optional<TwoBoneIKChain> chain = FindLegChain(instantiation.AnimatedSkeleton, feet[side], knees[side]);
			if (!chain)
				continue;
			FootIKLeg& leg = m_Runtime.Legs[side];
			leg.Chain = *chain;
			leg.RestHinge = TwoBoneIK::ComputeRestHinge(instantiation.AnimatedSkeleton, *chain);
			const bool movedByLeft = side > 0 && m_Runtime.Legs[0].FollowsPelvis && m_Runtime.Legs[0].Chain.Effector == chain->Effector;
			leg.FollowsPelvis = chain->DetachedEffector && m_Runtime.Pelvis != c_NoJoint && chain->Effector != m_Runtime.Pelvis
				&& !TwoBoneIK::IsBelow(instantiation.AnimatedSkeleton, chain->Effector, m_Runtime.Pelvis) && !movedByLeft;
		}
		if (c_LayerMaskProperty < node.Properties.Values.size())
		{
			if (const uint32_t* mask = std::get_if<uint32_t>(&node.Properties.Values[c_LayerMaskProperty]))
				m_Runtime.LayerMask = *mask;
		}
		m_Runtime.MaxStepDown = node.GetFloat(c_MaxStepDownProperty);
		m_Runtime.MaxPelvisDrop = node.GetFloat(c_MaxPelvisDropProperty);
		m_Runtime.PelvisSpeed = node.GetFloat(c_PelvisSpeedProperty);
		m_Runtime.AlignToGround = node.GetBool(c_AlignToGroundProperty);
		m_Runtime.MaxFootAngle = glm::radians(node.GetFloat(c_MaxFootAngleProperty));
		m_Runtime.LockFeet = node.GetBool(c_LockFeetProperty);
		m_Runtime.MaxLockDistance = node.GetFloat(c_MaxLockDistanceProperty);
		m_Runtime.UnlockTime = node.GetFloat(c_UnlockTimeProperty);
		m_Runtime.KneeDirection = node.GetVector(c_KneeDirectionProperty);
		m_Runtime.GapWidth = node.GetFloat(c_GapWidthProperty);
		ResetLastFeet();
	}

	void FootIKNode::ResetLastFeet()
	{
		// Until a pose was solved the probes start above the rest pose's feet.
		const std::span<const JointPose> rest = m_Skeleton->GetRestPose();
		for (FootIKLeg& leg : m_Runtime.Legs)
		{
			if (!leg.Chain.IsValid())
				continue;
			leg.LastFoot = TwoBoneIK::ComputeFrame(*m_Skeleton, rest, leg.Chain.Effector).Position;
			leg.LastHipHeight = TwoBoneIK::ComputeFrame(*m_Skeleton, rest, leg.Chain.Root).Position.y;
		}
	}

	void FootIKNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Input->Initialize(context, initialTime);
		m_Duration = m_Input->GetDuration();
		m_PreviousTime = m_Input->GetPreviousTime();
		m_CurrentTime = m_Input->GetCurrentTime();
		m_Runtime.ResetState();
		ResetLastFeet();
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

	void FootIKNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Enable)
			m_Enable->Shutdown(context);
		m_Input->Shutdown(context);
		PoseNode::ShutdownInternal(context);
	}

	PoseNodeResult FootIKNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		MarkNodeActive(context);
		PoseNodeResult result = m_Input->Update(context, updateRange);
		m_Duration = m_Input->GetDuration();
		m_PreviousTime = m_Input->GetPreviousTime();
		m_CurrentTime = m_Input->GetCurrentTime();
		if (!result.HasRegisteredTasks() || !IsValidSetup())
			return result;

		const bool enabled = m_Enable ? m_Enable->GetValue<bool>(context) : true;
		const float weight = m_Weight.Update(context.DeltaTime, enabled, m_BlendInTime, m_BlendOutTime);
		if (weight <= 0.0f)
		{
			// Off: nothing is held, so turning back on starts from the animation.
			m_Runtime.ResetState();
			return result;
		}

		FootIKTask task;
		task.Runtime = &m_Runtime;
		task.Weight = weight;
		if (m_Runtime.LockFeet && context.Events)
		{
			std::array<float, 2> downWeights { 0.0f, 0.0f };
			for (const SampledEvent& event : context.Events->GetEvents(result.Events))
			{
				if (event.IsGraphEvent || event.EventType != AnimationEventType::Foot || !event.IsFromActiveBranch || event.IsIgnored)
					continue;
				// As Esoterica's phase groups: a foot is down while it is planted and while the other one passes it.
				if (event.Foot == FootPhase::LeftFootDown || event.Foot == FootPhase::RightFootPassing)
					downWeights[0] += event.Weight;
				else if (event.Foot == FootPhase::RightFootDown || event.Foot == FootPhase::LeftFootPassing)
					downWeights[1] += event.Weight;
			}
			task.LockRequested = { downWeights[0] >= c_FootDownWeight, downWeights[1] >= c_FootDownWeight };
		}

		// A probe per foot, straight down (in the character's space) from the hip's height above where the foot was.
		for (size_t side = 0; side < m_Runtime.Legs.size(); side++)
		{
			const FootIKLeg& leg = m_Runtime.Legs[side];
			if (!leg.Chain.IsValid())
				continue;
			const float height = std::max(leg.LastHipHeight, leg.LastFoot.y + c_MinProbeHeight);
			GraphProbeRequest request;
			request.Origin = context.WorldTransform.TransformPoint(glm::vec3(leg.LastFoot.x, height, leg.LastFoot.z));
			request.Direction = context.WorldTransform.TransformDirection(-c_Up);
			// The distance is the world's: the character's units times the animator's scale.
			request.MaxDistance = (height + m_Runtime.MaxStepDown) * context.WorldTransform.Scale;
			request.LayerMask = m_Runtime.LayerMask;
			request.Node = GetNodeIndex();
			task.Probes[side] = context.RequestProbe(request);
		}
		// Around each foot, cast only where its own probe goes below the character's ground, and a far one only where the near one
		// of its side does too: three lines, so that one of them lies near the way across a gap of any shape.
		for (size_t side = 0; side < m_Runtime.Legs.size() && m_Runtime.GapWidth > 0.0f; side++)
		{
			if (task.Probes[side] == c_NoGraphProbe)
				continue;
			const GraphProbeRequest foot = context.Probes->GetRequests()[static_cast<size_t>(task.Probes[side])];
			constexpr std::array<glm::vec3, FootIKTask::c_GapLines> c_Lines = { glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.5f, 0.0f, 0.8660254f),
				glm::vec3(-0.5f, 0.0f, 0.8660254f) };
			GraphProbeRequest request = foot;
			request.AfterDistance = foot.MaxDistance - (m_Runtime.MaxStepDown - c_GapDepth) * context.WorldTransform.Scale;
			for (size_t line = 0; line < c_Lines.size(); line++)
			{
				for (const size_t end : { size_t(0), size_t(1) })
				{
					request.After = task.Probes[side];
					for (const bool isFar : { false, true })
					{
						const float distance = (end == 0 ? m_Runtime.GapWidth : -m_Runtime.GapWidth) * (isFar ? 1.0f : 0.5f);
						request.Origin = foot.Origin + context.WorldTransform.TransformVector(c_Lines[line] * distance);
						// The descriptor's MaxProbesPerUpdate has room for them all, so they come one after another.
						request.After = context.RequestProbe(request);
						if (task.FirstGapProbes[side] == c_NoGraphProbe)
							task.FirstGapProbes[side] = request.After;
					}
				}
			}
		}
		const PoseTaskIndex ik = context.Tasks->Register(GetNodeIndex(), task, { result.Task });
		if (ik != c_NoPoseTask)
			result.Task = ik;
		return result;
	}

	void RegisterFootIKNode(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<FootIKNode>(FootIKNode::c_TypeName, "IK", GraphValueType::Pose,
			"Its Input's pose with both feet on the ground: probes under the feet, the pelvis lowered by the lower foot, each foot moved "
			"to its ground and turned to its slope, legs (hip, knee, foot) solved after physics, and feet kept in place while Foot events "
			"say they are down. Enable turns it on and off over the blend times");
		descriptor.Inputs = {
			{ "Input", GraphValueType::Pose, true, "The pose to ground (animated for flat ground at the character's origin)" },
			{ "Enable", GraphValueType::Bool, false, "Whether foot IK is on (blending over BlendInTime and BlendOutTime); unconnected: on" }
		};
		descriptor.Properties.push_back(AnimationNodeProperty::Joint("LeftFoot", false, "The left foot (ankle) joint; its parent and grandparent are the knee and hip"));
		descriptor.Properties.push_back(AnimationNodeProperty::Joint("RightFoot", false, "The right foot (ankle) joint; its parent and grandparent are the knee and hip"));
		descriptor.Properties.push_back(AnimationNodeProperty::Joint("Pelvis", true, "The joint lowered so that the lower foot reaches its ground (the hips); none: no drop"));

		AnimationNodePropertyDescriptor layerMask;
		layerMask.Info.Name = "LayerMask";
		layerMask.Info.Type = PropertyType::UInt;
		layerMask.Info.Flags = PropertyFlags::PhysicsLayerMask;
		layerMask.Info.Tooltip = "The collision layers the ground probes hit (a bit per layer of the project's collision layers)";
		layerMask.Default = 0xFFFFFFFFu;
		descriptor.Properties.push_back(std::move(layerMask));

		descriptor.Properties.push_back(AnimationNodeProperty::Float("MaxStepDown", 0.5f, 0.0f, 5.0f, "How far below the character the probes find ground (metres)"));
		descriptor.Properties.push_back(AnimationNodeProperty::Float("MaxPelvisDrop", 0.4f, 0.0f, 2.0f, "How far the pelvis lowers at most (metres)"));
		descriptor.Properties.push_back(AnimationNodeProperty::Float("PelvisSpeed", 1.0f, 0.0f, 100.0f,
			"How fast the pelvis follows the ground (metres per second; 0: at once)"));
		descriptor.Properties.push_back(AnimationNodeProperty::Bool("AlignToGround", true, "Whether feet turn to the slope under them"));
		descriptor.Properties.push_back(AnimationNodeProperty::Float("MaxFootAngle", 30.0f, 0.0f, 89.0f, "How far feet turn to the slope at most (degrees)"));
		descriptor.Properties.back().InactiveReason = [](const AnimationNodePropertyView& node)
		{
			return node.Get<bool>("AlignToGround", true) ? std::string() : std::string("AlignToGround is off");
		};
		descriptor.Properties.push_back(AnimationNodeProperty::Bool("LockFeet", true, "Whether feet stay in place while Foot events say they are down"));
		descriptor.Properties.push_back(AnimationNodeProperty::Float("MaxLockDistance", 0.3f, 0.0f, 5.0f,
			"How far a locked foot may fall behind where the animation puts it before it is let go (metres)"));
		descriptor.Properties.back().InactiveReason = [](const AnimationNodePropertyView& node)
		{
			return node.Get<bool>("LockFeet", true) ? std::string() : std::string("LockFeet is off");
		};
		descriptor.Properties.push_back(AnimationNodeProperty::Float("UnlockTime", 0.2f, 0.0f, 10.0f, "Seconds a foot that is let go takes to return to the animation"));
		descriptor.Properties.back().InactiveReason = [](const AnimationNodePropertyView& node)
		{
			return node.Get<bool>("LockFeet", true) ? std::string() : std::string("LockFeet is off");
		};
		descriptor.Properties.push_back(AnimationNodeProperty::Float("BlendInTime", 0.2f, 0.0f, 10.0f, "Seconds foot IK takes to turn fully on"));
		descriptor.Properties.push_back(AnimationNodeProperty::Float("BlendOutTime", 0.2f, 0.0f, 10.0f, "Seconds foot IK takes to turn fully off"));
		descriptor.Properties.push_back(AnimationNodeProperty::Vector("KneeDirection", glm::vec3(0.0f, 0.0f, 1.0f),
			"Where knees bend when a leg is straight (character space; glTF characters face +Z)"));
		descriptor.Properties.push_back(AnimationNodeProperty::Joint("LeftKnee", true,
			"For rigs whose feet are IK controls (no child of the leg: Blender exports of leg IK hang them from the root): the left leg's "
			"knee, whose lower bone ends at LeftFoot; the knee's parent is the hip, and the foot goes where the solved leg ends. None: "
			"LeftFoot's parent is the knee"));
		descriptor.Properties.push_back(AnimationNodeProperty::Joint("RightKnee", true,
			"For rigs whose feet are IK controls: the right leg's knee, whose lower bone ends at RightFoot (see LeftKnee). None: "
			"RightFoot's parent is the knee"));
		descriptor.Properties.push_back(AnimationNodeProperty::Float("GapWidth", 0.25f, 0.0f, 10.0f,
			"How wide a gap in the ground (a crack, a notch between blocks) the feet pass over instead of dipping into it (metres, in the size the "
			"model is made in, before the animator's scale). About as wide as the character's capsule fits the ground games stand it on; 0: none"));
		descriptor.MaxTasksPerUpdate = 1;
		// The pelvis lowers by MaxPelvisDrop at most, moving everything below it, and each leg turns about its hip: its joints
		// stay within the chain below the hip. A foot that is an IK control is no child of the knee, so its leg adds the
		// knee-to-foot bone (in the rest pose) and what hangs below the foot.
		descriptor.ExtendReach = [](const AnimationNodeDefinition& node, const Skeleton& skeleton) -> std::optional<float>
		{
			float legs = 0.0f;
			const std::array<std::pair<uint32_t, uint32_t>, 2> sides = { std::pair<uint32_t, uint32_t> { c_LeftFootProperty, c_LeftKneeProperty },
				std::pair<uint32_t, uint32_t> { c_RightFootProperty, c_RightKneeProperty } };
			const std::span<const JointPose> rest = skeleton.GetRestPose();
			for (const auto& [footProperty, kneeProperty] : sides)
			{
				const JointIndex foot = FindNamedJoint(skeleton, node.GetString(footProperty));
				const JointIndex knee = FindNamedJoint(skeleton, node.GetString(kneeProperty));
				const std::optional<TwoBoneIKChain> chain = FindLegChain(skeleton, foot, knee);
				if (!chain)
					continue;
				legs = std::max(legs, skeleton.GetChainLengthBelow(chain->Root));
				if (chain->DetachedEffector)
				{
					const glm::vec3 hip = TwoBoneIK::ComputeFrame(skeleton, rest, chain->Root).Position;
					const glm::vec3 middle = TwoBoneIK::ComputeFrame(skeleton, rest, chain->Middle).Position;
					const glm::vec3 effector = TwoBoneIK::ComputeFrame(skeleton, rest, chain->Effector).Position;
					legs = std::max(legs, glm::distance(hip, middle) + glm::distance(middle, effector) + skeleton.GetChainLengthBelow(chain->Effector));
				}
			}
			return std::max(node.GetFloat(c_MaxPelvisDropProperty), 0.0f) + legs;
		};
		descriptor.MaxProbesPerUpdate = 2 * (1 + FootIKTask::c_GapProbes);
		std::string error;
		const bool registered = registry.Register(std::move(descriptor), &error);
		ST_CORE_VERIFY(registered, "{}", error);
	}

}
