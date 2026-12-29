// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_FootIK.h,
// Code/Engine/Animation/TaskSystem/Tasks/Animation_Task_FootIK.h
#pragma once

#include "Strata/Animation/Graph/GraphNode.h"
#include "Strata/Animation/Graph/PoseTask.h"
#include "Strata/Animation/IK/TwoBoneIK.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>

namespace Strata
{

	class AnimationNodeRegistry;

	// One leg of a foot IK node: its chain (hip, knee, foot) and what the node keeps between updates. The task writes the
	// state after physics; the node reads it in the next update (both run for this animator only).
	struct FootIKLeg
	{
		TwoBoneIKChain Chain;
		glm::vec3 RestHinge = glm::vec3(0.0f);
		// A foot that is an IK control hanging outside the pelvis (from the root, as Blender exports leg IK): the pelvis drop
		// moves it explicitly, once (a control below the pelvis moves with it already; a foot named for both legs moves for
		// the left one only).
		bool FollowsPelvis = false;
		// The animated foot and hip height (character space, before IK) of the last update, where the next probe starts.
		glm::vec3 LastFoot = glm::vec3(0.0f);
		float LastHipHeight = 0.0f;
		// A locked foot stays at LockPosition (world space) while its Foot event says it is down; when it is let go it
		// returns to the animation as LockWeight falls to 0 over the unlock time. One let go because it drifted too far
		// waits for its event to end before it locks again.
		bool Locked = false;
		bool WaitsForLift = false;
		float LockWeight = 0.0f;
		glm::vec3 LockPosition = glm::vec3(0.0f);
	};

	// A foot IK node's settings (from its properties) and state, which its task reads and writes through a pointer: the
	// node owns it, and only this animator's update and stages touch it.
	struct FootIKRuntime
	{
		std::array<FootIKLeg, 2> Legs; // Left, right
		JointIndex Pelvis = c_NoJoint;
		uint32_t LayerMask = 0xFFFFFFFFu;
		float MaxStepDown = 0.5f;
		float GapWidth = 0.6f; // Of the widest gap a foot passes over (the animator's units; 0: none)
		float MaxPelvisDrop = 0.4f;
		float PelvisSpeed = 1.0f; // Metres per second the pelvis offset moves at (0: at once)
		bool AlignToGround = true;
		float MaxFootAngle = 0.5f; // Radians
		bool LockFeet = true;
		float MaxLockDistance = 0.3f;
		float UnlockTime = 0.2f;
		glm::vec3 KneeDirection = glm::vec3(0.0f, 0.0f, 1.0f);
		// The pelvis offset the last update applied before weighting (character space, negative: down), once there is one.
		float PelvisOffset = 0.0f;
		bool HasPelvisOffset = false;

		// Lets go of locks and of the pelvis offset (when the node starts, and while its weight is 0).
		void ResetState();
	};

	// Grounds both feet after physics: reads the probes under the feet (and around one over a gap), lowers the pelvis by the
	// lower foot, moves each foot by its ground's height (turned to the ground's normal, clamped), keeps locked feet where they
	// were, and solves the legs. The offsets, turns and locks' pulls are scaled by the node's weight.
	struct FootIKTask
	{
		static constexpr const char* c_Name = "FootIK";
		static constexpr PoseTaskStage c_Stage = PoseTaskStage::PostPhysics;

		FootIKRuntime* Runtime = nullptr;
		float Weight = 1.0f;
		std::array<GraphProbeIndex, 2> Probes { c_NoGraphProbe, c_NoGraphProbe };
		// Around each foot, level and just below the character's ground: both ways along three lines, to the walls of a gap.
		static constexpr size_t c_GapLines = 3;
		static constexpr size_t c_GapProbes = c_GapLines * 2;
		static constexpr size_t GetGapProbe(size_t line, size_t end) { return line * 2 + end; }
		std::array<GraphProbeIndex, 2> FirstGapProbes { c_NoGraphProbe, c_NoGraphProbe }; // The others follow it
		std::array<bool, 2> LockRequested { false, false };

		static bool Execute(const FootIKTask& task, PoseTaskExecution& execution);
	};

	// "FootIK": its Input's pose with both feet on the ground the animator stands on. Each update it requests a probe per
	// foot (GraphContext::RequestProbe: down from the hip's height above where the foot was, through LayerMask's collision
	// layers, MaxStepDown below the character), and level ones around a foot whose own finds ground below the character's:
	// where they meet walls that face each other, no more than GapWidth apart, the foot is over a gap (a notch, a crack), and it
	// stays at the height of the character's ground instead of dipping in. The width is the gap's own, wherever in it the foot
	// is, so a foot is carried all the way across one or not at all. After physics its task lowers the pelvis by the lower foot (at most
	// MaxPelvisDrop, moving at PelvisSpeed), lifts or lowers each foot by the ground under it, turns it to the ground's
	// normal (at most MaxFootAngle) and solves the legs (hip, knee, foot; straight legs bend towards KneeDirection). While
	// a Foot event of its input says a foot is down (the left one during LeftFootDown and RightFootPassing, the right one
	// during RightFootDown and LeftFootPassing, as Esoterica's phase groups) that foot stays where it was in the world, until
	// it is let go or drifts MaxLockDistance away; it then returns over UnlockTime. The optional Enable input turns it
	// on and off over BlendInTime and BlendOutTime. Time, sync track, root motion and events are its input's. Feet the
	// skeleton cannot solve (no such joint, fewer than two parents) are left as they are. A rig whose feet are IK controls
	// (no children of the legs) names the knees too (LeftKnee, RightKnee): the legs are then the knees and their parents,
	// solved so that they end at the grounded feet (TwoBoneIK's detached effectors).
	class FootIKNode : public PoseNode
	{
	public:
		static constexpr const char* c_TypeName = "FootIK";

		explicit FootIKNode(const AnimationNodeInstantiation& instantiation);

		const SyncTrack& GetSyncTrack() const override { return m_Input->GetSyncTrack(); }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;

		// Whether the skeleton has at least one leg to solve (else the node passes its input through).
		bool IsValidSetup() const { return m_Runtime.Legs[0].Chain.IsValid() || m_Runtime.Legs[1].Chain.IsValid(); }
		float GetWeight() const { return m_Weight.Value; }
		const FootIKRuntime& GetRuntime() const { return m_Runtime; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		void ResetLastFeet();
	private:
		PoseNode* m_Input = nullptr;
		BoolValueNode* m_Enable = nullptr;
		const Skeleton* m_Skeleton = nullptr;
		FootIKRuntime m_Runtime;
		float m_BlendInTime = 0.0f;
		float m_BlendOutTime = 0.0f;
		IKWeight m_Weight;
	};

	// Registers the FootIK node type.
	void RegisterFootIKNode(AnimationNodeRegistry& registry);

}
