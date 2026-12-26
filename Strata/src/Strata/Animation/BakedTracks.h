#pragma once

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationTypes.h"

#include <array>
#include <cstddef>
#include <span>
#include <vector>

namespace Strata
{

	class Skeleton;

	// The channels of a clip made pose by pose from another one (ClipMirror, ClipDerivation).
	class BakedTracks
	{
	public:
		// The times to pose the new clip at: the source's own keys, and at a step the moment before it too, at most 1/30 s apart.
		// None when the clip would have more keys than one holds.
		static std::vector<float> CollectTimes(const AnimationClip& clip, const Skeleton& skeleton);

		explicit BakedTracks(const Skeleton& skeleton);

		// A joint's transform gets a channel even where it stays as in the rest pose. Others get one once they leave it.
		void Keep(JointIndex joint, AnimationPath path) { m_Tracks[joint][static_cast<size_t>(path)].Moves = true; }
		// The next pose: every joint relative to its parent.
		void Add(std::span<const JointPose> pose);
		// Linear channels of the poses at `times`, one of them per Add.
		std::vector<AnimationChannelData> Take(const std::vector<float>& times);
	private:
		static constexpr size_t c_Paths = 3;

		struct Track
		{
			std::vector<float> Values;
			bool Moves = false;
		};
	private:
		const Skeleton& m_Skeleton;
		std::vector<std::array<Track, c_Paths>> m_Tracks; // Per joint
	};

}
