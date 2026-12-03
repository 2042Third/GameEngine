// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_TwoBoneIK.h,
// Code/Engine/Animation/TaskSystem/Tasks/Animation_Task_TwoBoneIK.h, Code/Engine/Animation/AnimationTarget.h
#pragma once

#include "Strata/Animation/Graph/GraphNode.h"
#include "Strata/Animation/Graph/PoseTask.h"
#include "Strata/Animation/IK/TwoBoneIK.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace Strata
{

	class AnimationNodeRegistry;
	class Skeleton;

	// The space a transform target is in: the character's (relative to the animator's entity) or the world's (converted at
	// the world transform physics left the animator at).
	enum class IKTargetSpace : uint8_t
	{
		Character = 0,
		World
	};

	// How a joint target's offset applies: not at all, in the joint's space, or in the character's (added to the joint's
	// position, its rotation applied after the joint's).
	enum class IKTargetOffset : uint8_t
	{
		None = 0,
		Joint,
		Character
	};

	// A target's or offset's position and rotation as a task carries them. IK reaches for points and turns, so a task keeps
	// no scale: AnimationTransform's uniform scale would not let TwoBoneIKTask fit PoseTask::Payload.
	struct IKTargetTransform
	{
		glm::vec3 Translation = glm::vec3(0.0f);
		glm::quat Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

		IKTargetTransform() = default;
		explicit IKTargetTransform(const AnimationTransform& transform)
			: Translation(transform.Translation), Rotation(transform.Rotation)
		{
		}

		AnimationTransform ToTransform() const { return AnimationTransform { Translation, Rotation }; }
	};

	// An IK target as a task carries it (an AnimationTarget made plain, with the joint resolved): a transform, or a joint of
	// the pose being solved with an optional offset.
	struct IKTargetSource
	{
		IKTargetTransform Transform; // Joint == c_NoJoint: the target; else the offset
		JointIndex Joint = c_NoJoint;
		IKTargetSpace Space = IKTargetSpace::Character;
		IKTargetOffset Offset = IKTargetOffset::None;

		// The target in character space, for `pose` (before IK) and the inverse of the world transform; none for a joint the
		// skeleton does not have.
		std::optional<AnimationTransform> Resolve(const Skeleton& skeleton, std::span<const JointPose> pose, const AnimationTransform& worldInverse) const;
	};

	// Solves one two-bone chain for its target after physics: world targets (a transform target or pole in World space) are
	// where physics left the character. Targets in the character's space or on joints need no world: they solve in the first
	// stage (TwoBoneIKCharacterTask), so the animator's pose and attachments need not wait for the post-physics stage.
	struct TwoBoneIKTask
	{
		static constexpr const char* c_Name = "TwoBoneIK";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::PostPhysics;

		IKTargetSource Target;
		IKTargetSource Pole; // Used when HasPole
		TwoBoneIKChain Chain;
		bool HasPole = false;
		IKEffectorRotation EffectorRotation = IKEffectorRotation::Target;
		IKBlendMode BlendMode = IKBlendMode::Effector;
		float Weight = 1.0f;
		glm::vec3 RestHinge = glm::vec3(0.0f);

		static bool Execute(const TwoBoneIKTask& task, PoseTaskExecution& execution);
		// Whether the target or the pole is a transform in the world's space (the task must run after physics).
		bool NeedsWorld() const;
	};

	// TwoBoneIKTask for targets and poles that are not in the world's space: it runs in the first stage that reaches it.
	struct TwoBoneIKCharacterTask : TwoBoneIKTask
	{
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::Any;
	};

	// "TwoBoneIK": its Input's pose with a two-bone chain (the Effector joint, its parent and grandparent) solved to reach a
	// target: the Target input (a transform in the TargetSpace, or a joint with an offset), or, when that is unconnected,
	// the TargetJoint property's joint moved by TargetOffset in its space. The optional Pole input (a target) says where the
	// middle joint points; the optional Enable input turns the IK on and off over BlendInTime and BlendOutTime. Time, sync
	// track, root motion and events are its input's. A setup the skeleton cannot solve (no such effector, fewer than two
	// parents, no target) passes the input through.
	class TwoBoneIKNode : public PoseNode
	{
	public:
		static constexpr const char* c_TypeName = "TwoBoneIK";

		explicit TwoBoneIKNode(const AnimationNodeInstantiation& instantiation);

		const SyncTrack& GetSyncTrack() const override { return m_Input->GetSyncTrack(); }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;

		// Whether the skeleton has the chain and a target is given (else the node passes its input through).
		bool IsValidSetup() const { return m_ValidSetup; }
		float GetWeight() const { return m_Weight.Value; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		// The source of a target value; false when it is unset or names a joint the skeleton does not have.
		bool MakeSource(const AnimationTarget& target, const Skeleton& skeleton, uint32_t slot, IKTargetSource& outSource);
	private:
		PoseNode* m_Input = nullptr;
		TargetValueNode* m_Target = nullptr;
		TargetValueNode* m_Pole = nullptr;
		BoolValueNode* m_Enable = nullptr;
		TwoBoneIKChain m_Chain;
		glm::vec3 m_RestHinge = glm::vec3(0.0f);
		JointIndex m_TargetJoint = c_NoJoint;
		glm::vec3 m_TargetOffset = glm::vec3(0.0f);
		IKTargetSpace m_Space = IKTargetSpace::Character;
		IKEffectorRotation m_EffectorRotation = IKEffectorRotation::Target;
		IKBlendMode m_BlendMode = IKBlendMode::Effector;
		float m_BlendInTime = 0.0f;
		float m_BlendOutTime = 0.0f;
		IKWeight m_Weight;
		// The joints target values named last (target, pole), so a name is looked up once, not every update.
		std::array<AnimationID, 2> m_CachedJointIDs { c_NoAnimationID, c_NoAnimationID };
		std::array<JointIndex, 2> m_CachedJoints { c_NoJoint, c_NoJoint };
		bool m_ValidSetup = false;
	};

	// Registers the TwoBoneIK node type.
	void RegisterTwoBoneIKNode(AnimationNodeRegistry& registry);

}
