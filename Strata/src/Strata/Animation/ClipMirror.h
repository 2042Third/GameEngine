#pragma once

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationTypes.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	class Skeleton;

	// Makes the mirror image of clips of a skeleton, left and right swapped: a strafe to the right of a strafe to the left.
	//
	// Joints pair by name ("Foot.L" and "Foot.R", "LeftHand" and "RightHand"); a joint without a partner mirrors onto itself.
	// Each joint takes its partner's turn away from a reference pose, reflected in the plane between the sides and put on the
	// joint's own reference pose, and its partner's move from its place in that pose, reflected, on top of its own place there:
	// bones keep their lengths, and bones whose axes point differently on the two sides still come out as mirror images. The reference is
	// the skin's bind pose (its inverse bind matrices) or the skeleton's rest pose, whichever is the more symmetric: artists bind
	// a symmetric character, while the rest pose of a file is often the first frame of some clip.
	class ClipMirror
	{
	public:
		// `inverseBind`: per joint of the skeleton its inverse bind matrix, or nothing for joints no skin binds. Empty: none.
		ClipMirror(const Skeleton& skeleton, std::span<const std::optional<glm::mat4>> inverseBind);

		// The channels of the clip's mirror image: baked, with linear keys at the clip's own ones and at most 1/30 s apart. Nothing when
		// `isCancelled` (asked per sample) returns true, and with the reason when the clip moves no joint of the skeleton or its
		// image would have more keys than a clip holds.
		std::optional<std::vector<AnimationChannelData>> Mirror(const AnimationClip& clip, const std::function<bool()>& isCancelled = {},
			std::string* outError = nullptr) const;

		// Per joint, the joint of the other side; itself for one without.
		const std::vector<JointIndex>& GetPartners() const { return m_Partners; }
		bool UsesBindPose() const { return m_UsesBindPose; }
		// The axis between the sides in model space: 0 (x), or 2 (z) for a character that looks along x.
		int GetSideAxis() const { return m_SideAxis; }

		static std::vector<JointIndex> FindPartners(std::span<const std::string> names);
	private:
		// The baked times: at a step, the moment before it too. None when they are more than `limit`.
		static std::vector<float> CollectTimes(const AnimationClip& clip, size_t limit);
	private:
		const Skeleton& m_Skeleton;
		std::vector<JointIndex> m_Partners;
		std::vector<glm::quat> m_Reference; // Per joint, its rotation in model space in the reference pose
		std::vector<glm::vec3> m_ReferenceTranslations; // Per joint, its translation relative to its parent in that pose
		int m_SideAxis = 0;
		bool m_UsesBindPose = false;
	};

}
