#pragma once

#include "Strata/Animation/AnimationTypes.h"
#include "Strata/Animation/ClipFacts.h"
#include "Strata/Core/Base.h"

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	class AnimationClip;
	class Skeleton;

	// Measures what the feet of a skeleton's clips do (ClipFacts). One definition for every clip, so that clips measured by it
	// keep step in a blend:
	// - a foot is down while it is near its lowest height of the clip, unless it swings ahead there; it lands where such a
	//   stretch begins;
	// - the ground velocity is the opposite of what the planted feet do (the median of each, then the mean of both), after the
	//   travel of the skeleton's root over the clip is taken out;
	// - a foot passes where it overtakes the planted one along the way the character moves, each measured from its own mean, so
	//   that side steps whose feet never cross have the moment too.
	// Only a clip that loops, whose two feet take turns to lift, and slide the same way while they are down, has steps: a jump,
	// a dance on the spot or a wave has none.
	class ClipAnalysis
	{
	public:
		explicit ClipAnalysis(const Skeleton& skeleton);

		// The feet: those somebody named (Skeleton::GetFeet), else the joints named "foot" (else "ankle") with a left and a right one; the shortest such name.
		bool HasFeet() const { return m_Feet[0] != c_NoJoint; }
		JointIndex GetLeftFoot() const { return m_Feet[0]; }
		JointIndex GetRightFoot() const { return m_Feet[1]; }
		// About how long the legs are, by the figure's size.
		float GetLegLength() const { return m_LegLength; }

		// Nothing, with the reason in one sentence, for a clip without steps, and once `isCancelled` returns true.
		std::optional<ClipFacts> Analyze(const AnimationClip& clip, std::string* outReason = nullptr, const std::function<bool()>& isCancelled = {}) const;

		// The clip's stored facts, else what Analyze finds, measured once per clip and skeleton and shared. Null, with Analyze's
		// reason: no steps. Any thread.
		static Ref<const ClipFacts> Measure(const AnimationClip& clip, const Skeleton& skeleton, std::string* outReason = nullptr);
	private:
		const Skeleton& m_Skeleton;
		std::array<JointIndex, 2> m_Feet = { c_NoJoint, c_NoJoint }; // Left, right
		std::vector<JointIndex> m_Chain;                             // The feet, the root motion joint and all above them, parents first
		float m_LegLength = 0.0f;                                    // About, from the figure's size
	};

}
