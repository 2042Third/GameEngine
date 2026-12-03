#pragma once

#include "Strata/Animation/AnimationTypes.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace Strata
{

	class AnimationClip;
	struct AnimationClipBinding;
	class Skeleton;

	// What the root motion joint's motion is measured in: the model-space transform of its ancestors (from the rest pose)
	// and which joints lie in its subtree (the joints root motion moves). One per skeleton object: whoever makes one keeps
	// the skeleton it was made from while the setup is used (as an animation set and a graph instance do).
	struct RootMotionSetup
	{
		glm::mat4 AncestorModel = glm::mat4(1.0f);
		glm::quat AncestorRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		std::vector<uint8_t> InSubtree; // Per joint
		const Skeleton* MadeFor = nullptr; // Its identity, never read through: another skeleton with as many joints is another

		static RootMotionSetup Create(const Skeleton& skeleton);
		// Whether the setup was made for this skeleton object (a reloaded skeleton is a new object, with a new setup).
		bool IsFor(const Skeleton& skeleton) const;
	};

	// Where the root motion joint is in the animator's space at a time of a clip, and how it is turned.
	struct RootMotionSample
	{
		glm::vec3 Position = glm::vec3(0.0f);
		glm::quat Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	};

	// The root's motion over a stretch of playback, in the frame the root faced where the stretch started: a move in the
	// plane (Y is measured but not applied: vertical motion stays in the pose) and a turn about +Y.
	struct RootMotionTravel
	{
		glm::vec3 Translation = glm::vec3(0.0f);
		float Yaw = 0.0f;

		// Appends a stretch from `from` to `to` that starts where this one ends (`clipStart`: the root's rotation at the
		// clip's start, which headings are measured from).
		void Append(const RootMotionSample& from, const RootMotionSample& to, const glm::quat& clipStart);
	};

	// Root motion as every player of clips measures it (AnimatorInstance's states and the graph's Clip node), so that they
	// agree bit for bit: the root motion joint's channels on the rest pose, in the space of its rest-pose ancestors.
	namespace RootMotionMath
	{

		// Loops of a clip an update measures root motion for at most (a very large time step).
		constexpr uint32_t c_MaxLoops = 64;

		RootMotionSample Sample(const AnimationClip& clip, const AnimationClipBinding& binding, const Skeleton& skeleton, const RootMotionSetup& setup,
			float time);
		// The heading of a rotation: the angle about +Y of where it turns +Z (0 for rotations that keep +Z pointing up or down).
		float GetYaw(const glm::quat& rotation);
		// The shortest signed angle from a to b.
		float AngleDifference(float a, float b);
		glm::vec3 RotateY(const glm::vec3& vector, float angle);

		// The root's travel while the playhead went from `from` to `to` (seconds in the clip) crossing the loop boundary
		// `crossings` times (forward positive: on to the end, whole loops, then from the start; backward negative), at most
		// `maxLoops` whole loops counted. The clip lasts more than 0 seconds.
		RootMotionTravel ComputeTravel(const AnimationClip& clip, const AnimationClipBinding& binding, const Skeleton& skeleton, const RootMotionSetup& setup,
			float from, float to, int64_t crossings, uint32_t maxLoops);

		// The root's mean speed in the plane over one play of the clip (Esoterica's average linear velocity: the length of
		// the path it travels, sampled c_AverageVelocitySampleRate times a second, over the duration); 0 for a clip of no
		// duration.
		float ComputeAverageLinearVelocity(const AnimationClip& clip, const AnimationClipBinding& binding, const Skeleton& skeleton, const RootMotionSetup& setup);
		constexpr float c_AverageVelocitySampleRate = 60.0f;
		constexpr uint32_t c_MaxAverageVelocitySamples = 4096;

		// Holds the root's subtree of model-space transforms back where the motion took it: moved by -offset in the plane
		// and turned by -yaw about the root's position (AnimatorInstance's pose with root motion).
		void HoldModel(std::span<glm::mat4> model, const RootMotionSetup& setup, JointIndex root, const glm::vec3& offset, float yaw);
		// The same for one sampled pose in parent space: the root motion joint's transform is moved back to where (and turned
		// back to how) the clip started, `start` and `now` being the root's samples at the clip's start and at the pose's
		// time. Exact where the root's ancestors have uniform scale.
		void HoldLocal(std::span<JointPose> pose, const RootMotionSetup& setup, JointIndex root, const RootMotionSample& start, const RootMotionSample& now);

	}

}
