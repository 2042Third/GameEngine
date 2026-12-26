#pragma once

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationTypes.h"
#include "Strata/Animation/ClipAnalysis.h"
#include "Strata/Animation/ClipDraft.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	class Skeleton;

	// Drafts a clip that goes another way from one that walks: a strafe or a walk back. It is a start to work on, not a finished
	// clip: it keeps the walk's pace, its swinging arms and the sway of its body.
	//
	// The path each foot takes over the ground is turned about the vertical and made shorter, at the walk's times, so that planted feet
	// slide as evenly as the walk's do and the draft keeps step with it in a blend. It is the path of the sole, not of the ankle, which
	// a rolling foot lifts and moves: a foot that stands on its toes in the walk and flat in the draft stands on the ground in both.
	// Around that path the legs are solved again, two bones each, with the knees' own hinges: no bone changes its length or twists.
	// Feet that would come too near each other are set further apart, and the body sinks as far as the legs need to reach. A foot rolls
	// from heel to toe only as far as it goes the walk's way, and the other way as far as an ankle bends. Shorter steps lift it less.
	//
	// A leg is a thigh, a shin and a foot hanging from it, or a foot that stands beside the bones as rigs with leg controls are exported:
	// the shin is then the bone whose end the foot keeps its distance from, and a joint the knee points to follows the knee.
	class ClipDerivation
	{
	public:
		explicit ClipDerivation(const Skeleton& skeleton);

		// The channels of the draft, baked as ClipMirror's. Nothing when `isCancelled` returns true, and with the reason when the clip
		// does not walk ahead, the skeleton's legs are not found or they cannot reach.
		std::optional<std::vector<AnimationChannelData>> Derive(const AnimationClip& clip, const ClipDraftSettings& settings,
			const std::function<bool()>& isCancelled = {}, std::string* outError = nullptr) const;
		// The stride to start a draft from (its Turn and HipTurn are read): ClipDraftSettings::GetUsualStride, or as much less as
		// this character's legs reach without doing the splits, in whole hundredths. The former when the clip cannot be drafted from.
		float FindUsualStride(const AnimationClip& clip, const ClipDraftSettings& settings, const std::function<bool()>& isCancelled = {}) const;
	private:
		struct Leg
		{
			JointIndex Thigh = c_NoJoint;
			JointIndex Knee = c_NoJoint;
			JointIndex Foot = c_NoJoint;
			JointIndex Pole = c_NoJoint; // The joint a detached leg's knee points to
			bool Detached = false;       // The foot does not hang from the shin
			glm::vec3 Tip = glm::vec3(0.0f); // Detached: where the shin ends, in the knee's space
		};

		// A pose in model space.
		struct ModelPose
		{
			std::vector<JointPose> Local;
			std::vector<glm::mat4> Transforms;
			std::vector<glm::quat> Rotations; // The joints' rotations alone

			glm::vec3 GetPosition(JointIndex joint) const { return glm::vec3(Transforms[joint][3]); }
			glm::vec3 GetEnd(const Leg& leg) const; // Of the shin
		};

		struct Source; // What is read of the clip
		struct Paths;  // Where the draft's feet go
	private:
		// Names no joint of whose legs tells left from right are paired from the feet up, where somebody named those.
		void PairLegs();
		// False when it cannot be drafted from, with the reason, and without one once cancelled.
		bool Read(const AnimationClip& clip, const std::function<bool()>& isCancelled, Source& source, std::string& outError) const;
		bool ReadFeet(const AnimationClip& clip, Source& source, std::string& outError) const;
		// A moment in which a foot stands flat.
		float FindFlat(const AnimationClip& clip, const Source& source, size_t side) const;
		static Paths Plan(const Source& source, const ClipDraftSettings& settings);
		void Pose(const AnimationClip& clip, const AnimationClipBinding& binding, float time, ModelPose& pose) const;
		bool IsAbove(JointIndex ancestor, JointIndex joint) const; // Or the same
		// The thigh and the shin among the joints of one side above `last`, for a leg that ends at its foot.
		bool FindBones(JointIndex last, std::span<const ModelPose> poses, Leg& leg) const;
		bool FindLegs(std::span<const ModelPose> poses, std::array<Leg, 2>& legs, std::string& outError) const;
	private:
		const Skeleton& m_Skeleton;
		ClipAnalysis m_Analysis;
		std::vector<JointIndex> m_Partners;
	};

}
