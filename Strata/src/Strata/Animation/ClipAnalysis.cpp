#include "stpch.h"
#include "Strata/Animation/ClipAnalysis.h"

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/ClipMirror.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Core/StringUtils.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr float c_LegShare = 0.33f; // Of the figure's size. The limits below are shares of the leg
		constexpr float c_LeastLift = 0.05f;
		constexpr float c_LeastSlide = 0.1f;   // Of a planted foot while it is down
		constexpr float c_LargestGap = 0.25f;  // Between a foot's first and last pose of a clip that loops
		constexpr float c_DownHeight = 0.02f;  // A foot this near its lowest height is down,
		constexpr float c_DownShare = 0.12f;   // or within this share of how far it lifts
		constexpr float c_JoinedGap = 0.05f;   // Seconds: a planted foot that lifts for less did not lift
		constexpr float c_ShortestStep = 0.3f; // Of the foot's longest stretch down: shorter ones are no steps
		constexpr float c_NearestSteps = 0.3f; // Of the time from one step to the next if all were as long: nearer landings are a jump
		constexpr float c_SampleRate = 100.0f;
		constexpr size_t c_MinSamples = 96;
		constexpr size_t c_MaxSamples = 2048;

		// A stretch a foot is down: samples First to First + Count - 1, around the loop. Landed: the time between two samples.
		struct Stance
		{
			size_t First = 0;
			size_t Count = 0;
			float Landed = 0.0f;
		};

		float Median(std::vector<float>& values)
		{
			const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
			std::nth_element(values.begin(), middle, values.end());
			return *middle;
		}

		// Whether the joint is the left one of the pair: the first letter that tells the names apart.
		bool IsLeft(const std::string& name, const std::string& partner)
		{
			const auto [letter, other] = std::mismatch(name.begin(), name.end(), partner.begin(), partner.end());
			return letter != name.end() && (*letter == 'L' || *letter == 'l');
		}

		// The stretches a foot is down, by the heights at the samples; empty when it never lifts.
		std::vector<Stance> FindStances(const std::vector<glm::vec3>& positions, size_t samples, float legLength, float interval)
		{
			const auto higher = [](const glm::vec3& a, const glm::vec3& b) { return a.y < b.y; };
			const auto [lowest, highest] = std::minmax_element(positions.begin(), positions.begin() + static_cast<std::ptrdiff_t>(samples), higher);
			const float limit = lowest->y + std::max(c_DownHeight * legLength, c_DownShare * (highest->y - lowest->y));
			std::vector<uint8_t> down(samples);
			for (size_t sample = 0; sample < samples; sample++)
				down[sample] = positions[sample].y <= limit ? 1 : 0;

			const auto lifted = std::find(down.begin(), down.end(), 0);
			if (lifted == down.end())
				return {};
			std::vector<Stance> stances;
			const size_t offset = static_cast<size_t>(lifted - down.begin());
			for (size_t step = 0; step < samples; step++)
			{
				const size_t sample = (offset + step) % samples;
				if (!down[sample])
					continue;
				if (!stances.empty())
				{
					// The one before ends at the sample before this one, or a moment ago.
					Stance& last = stances.back();
					const size_t since = (sample + samples - last.First) % samples;
					if (static_cast<float>(since - last.Count) * interval < c_JoinedGap)
					{
						last.Count = since + 1;
						continue;
					}
				}
				const float before = positions[(sample + samples - 1) % samples].y;
				const float share = before > positions[sample].y ? std::clamp((before - limit) / (before - positions[sample].y), 0.0f, 1.0f) : 1.0f;
				const float landed = (static_cast<float>(sample) - 1.0f + share) * interval;
				stances.push_back(Stance { sample, 1, landed < 0.0f ? landed + interval * static_cast<float>(samples) : landed });
			}
			// The walk above starts at the first sample that is not down. When that is itself such a brief lift, the stance it
			// lies in was met twice: at the end and at the start.
			if (stances.size() > 1)
			{
				Stance& last = stances.back();
				const Stance& first = stances.front();
				const size_t gap = (first.First + samples - (last.First + last.Count) % samples) % samples;
				if (static_cast<float>(gap) * interval < c_JoinedGap)
				{
					last.Count += gap + first.Count;
					stances.erase(stances.begin());
				}
			}
			const Stance longest = *std::max_element(stances.begin(), stances.end(), [](const Stance& a, const Stance& b) { return a.Count < b.Count; });
			const auto slide = [&positions, samples](const Stance& stance)
			{
				const glm::vec3 moved = positions[(stance.First + stance.Count - 1) % samples] - positions[stance.First];
				return glm::vec2(moved.x, moved.z);
			};
			// A foot that skims the ground on its way ahead moves against the way it slides while it carries the figure.
			std::erase_if(stances, [&](const Stance& stance)
			{
				return static_cast<float>(stance.Count) < c_ShortestStep * static_cast<float>(longest.Count) || glm::dot(slide(stance), slide(longest)) < 0.0f;
			});
			return stances;
		}

	}

	ClipAnalysis::ClipAnalysis(const Skeleton& skeleton)
		: m_Skeleton(skeleton), m_Feet(skeleton.GetFeet())
	{
		const std::vector<std::string>& names = skeleton.GetJointNames();
		const std::vector<JointIndex> partners = ClipMirror::FindPartners(names);
		for (const std::string_view word : { "foot", "ankle" })
		{
			for (size_t joint = 0; joint < names.size() && !HasFeet(); joint++)
			{
				const auto isFoot = [&](size_t other) { return partners[other] != other && StringUtils::ToLower(names[other]).find(word) != std::string::npos; };
				if (!isFoot(joint))
					continue;
				// Longer names are the toes, the tips and what aims the feet.
				for (size_t other = joint + 1; other < names.size(); other++)
				{
					if (names[other].size() < names[joint].size() && isFoot(other))
						joint = other;
				}
				m_Feet = { static_cast<JointIndex>(joint), partners[joint] };
				if (!IsLeft(names[joint], names[partners[joint]]))
					std::swap(m_Feet[0], m_Feet[1]);
			}
		}
		if (!HasFeet())
			return;

		std::vector<uint8_t> used(names.size(), 0);
		for (const JointIndex end : { m_Feet[0], m_Feet[1], skeleton.GetRootMotionJoint() })
		{
			for (JointIndex joint = end; joint != c_NoJoint && !used[joint]; joint = skeleton.GetParent(joint))
				used[joint] = 1;
		}
		for (size_t joint = 0; joint < used.size(); joint++)
		{
			if (used[joint])
				m_Chain.push_back(static_cast<JointIndex>(joint));
		}

		std::vector<glm::mat4> rest(names.size());
		skeleton.ComputeModelTransforms(skeleton.GetRestPose(), rest);
		glm::vec3 lowest = glm::vec3(rest[m_Feet[0]][3]);
		glm::vec3 highest = lowest;
		for (const glm::mat4& transform : rest)
		{
			lowest = glm::min(lowest, glm::vec3(transform[3]));
			highest = glm::max(highest, glm::vec3(transform[3]));
		}
		const glm::vec3 size = highest - lowest;
		m_LegLength = c_LegShare * std::max({ size.x, size.y, size.z });
	}

	std::optional<ClipFacts> ClipAnalysis::Analyze(const AnimationClip& clip, std::string* outReason, const std::function<bool()>& isCancelled) const
	{
		auto none = [outReason](std::string reason) -> std::optional<ClipFacts>
		{
			if (outReason)
				*outReason = std::move(reason);
			return std::nullopt;
		};
		if (!HasFeet())
			return none("The model has no left and right joint named foot or ankle: its import settings Left Foot and Right Foot name them");
		const float duration = clip.GetDuration();
		if (!(duration > 0.0f) || !(m_LegLength > 0.0f) || !std::isfinite(m_LegLength))
			return none("The clip is a single pose");

		// Where the feet and the root are, at the samples and at the clip's end.
		const size_t samples = std::clamp(static_cast<size_t>(std::min(duration, 3600.0f) * c_SampleRate), c_MinSamples, c_MaxSamples);
		const float interval = duration / static_cast<float>(samples);
		std::array<std::vector<glm::vec3>, 2> feet;
		std::vector<glm::vec3> root;
		{
			const AnimationClipBinding binding = clip.Bind(m_Skeleton);
			std::vector<std::vector<uint32_t>> channels(m_Chain.size());
			std::vector<uint32_t> parents(m_Chain.size(), 0);
			for (size_t link = 0; link < m_Chain.size(); link++)
			{
				for (size_t channel = 0; channel < binding.ChannelJoints.size(); channel++)
				{
					if (binding.ChannelJoints[channel] == m_Chain[link])
						channels[link].push_back(static_cast<uint32_t>(channel));
				}
				const auto parent = std::find(m_Chain.begin(), m_Chain.end(), m_Skeleton.GetParent(m_Chain[link]));
				parents[link] = static_cast<uint32_t>(parent - m_Chain.begin()); // Past the end for a root
			}
			const auto linkOf = [this](JointIndex joint) { return static_cast<size_t>(std::find(m_Chain.begin(), m_Chain.end(), joint) - m_Chain.begin()); };
			const std::array<size_t, 3> links = { linkOf(m_Feet[0]), linkOf(m_Feet[1]), linkOf(m_Skeleton.GetRootMotionJoint()) };
			std::vector<glm::mat4> model(m_Chain.size());
			for (size_t sample = 0; sample <= samples; sample++)
			{
				if (isCancelled && sample % 64 == 0 && isCancelled())
					return none("Cancelled");
				const float time = sample == samples ? duration : static_cast<float>(sample) * interval;
				for (size_t link = 0; link < m_Chain.size(); link++)
				{
					JointPose pose = m_Skeleton.GetRestPose()[m_Chain[link]];
					for (const uint32_t channel : channels[link])
						clip.SampleChannel(clip.GetChannels()[channel], time, pose);
					model[link] = parents[link] < link ? model[parents[link]] * AnimationMath::ToMatrix(pose) : AnimationMath::ToMatrix(pose);
				}
				for (size_t foot = 0; foot < 2; foot++)
					feet[foot].push_back(glm::vec3(model[links[foot]][3]));
				root.push_back(links[2] < model.size() ? glm::vec3(model[links[2]][3]) : glm::vec3(0.0f));
			}
		}
		// A clip that carries its character along: seen from the character, its planted feet slide as in a clip on the spot.
		glm::vec3 travel = root.back() - root.front();
		travel.y = 0.0f;
		for (std::vector<glm::vec3>& positions : feet)
		{
			for (size_t sample = 0; sample <= samples; sample++)
			{
				positions[sample] -= travel * (static_cast<float>(sample) / static_cast<float>(samples));
				if (!std::isfinite(positions[sample].x + positions[sample].y + positions[sample].z))
					return none("The feet move out of all bounds");
			}
			if (glm::length(positions.back() - positions.front()) > c_LargestGap * m_LegLength)
				return none("The clip does not loop: a foot ends elsewhere than it starts");
		}

		std::array<std::vector<Stance>, 2> stances;
		std::array<glm::vec2, 2> velocities {};
		for (size_t foot = 0; foot < 2; foot++)
		{
			const std::vector<glm::vec3>& positions = feet[foot];
			const auto [lowest, highest] = std::minmax_element(positions.begin(), positions.end(), [](const glm::vec3& a, const glm::vec3& b) { return a.y < b.y; });
			if (highest->y - lowest->y < c_LeastLift * m_LegLength)
				return none("A foot never lifts");
			stances[foot] = FindStances(positions, samples, m_LegLength, interval);
			if (stances[foot].empty())
				return none("A foot never lifts");
			std::vector<float> along;
			std::vector<float> across;
			float slide = 0.0f;
			for (const Stance& stance : stances[foot])
			{
				for (size_t step = 0; step + 1 < stance.Count; step++)
				{
					const size_t sample = (stance.First + step) % samples;
					const glm::vec3 moved = positions[sample + 1] - positions[sample];
					along.push_back(moved.x / interval);
					across.push_back(moved.z / interval);
				}
				slide += static_cast<float>(stance.Count) * interval / static_cast<float>(stances[foot].size());
			}
			if (along.empty())
				return none("The feet touch the ground for a moment only");
			velocities[foot] = -glm::vec2(Median(along), Median(across));
			if (glm::length(velocities[foot]) * slide < c_LeastSlide * m_LegLength)
				return none("The planted feet stay where they are: the clip covers no ground");
		}
		if (stances[0].size() != stances[1].size())
			return none("The feet do not take turns");
		if (glm::dot(velocities[0], velocities[1]) <= 0.0f)
			return none("The planted feet slide different ways");

		ClipFacts facts;
		facts.GroundVelocity = 0.5f * (velocities[0] + velocities[1]);

		// The landings in time order, left and right in turn.
		struct Landing
		{
			float Time;
			size_t Foot;
		};
		std::vector<Landing> landings;
		for (size_t foot = 0; foot < 2; foot++)
		{
			for (const Stance& stance : stances[foot])
				landings.push_back(Landing { stance.Landed < duration ? stance.Landed : 0.0f, foot });
		}
		std::sort(landings.begin(), landings.end(), [](const Landing& a, const Landing& b) { return a.Time < b.Time; });
		if (landings.size() * 2 > AnimationClip::c_MaxFootMarks)
			return none("The clip has too many steps");
		const float evenStep = duration / static_cast<float>(landings.size());
		for (size_t index = 0; index < landings.size(); index++)
		{
			const Landing& next = landings[(index + 1) % landings.size()];
			const float until = next.Time - landings[index].Time + (index + 1 == landings.size() ? duration : 0.0f);
			if (next.Foot == landings[index].Foot)
				return none("The feet do not take turns");
			if (until < c_NearestSteps * evenStep)
				return none("Both feet land together");
		}

		// How far along its way each foot is, from its own mean.
		const glm::vec2 way = glm::normalize(facts.GroundVelocity);
		std::array<std::vector<float>, 2> ahead;
		for (size_t foot = 0; foot < 2; foot++)
		{
			float mean = 0.0f;
			for (size_t sample = 0; sample < samples; sample++)
			{
				ahead[foot].push_back(glm::dot(way, glm::vec2(feet[foot][sample].x, feet[foot][sample].z)));
				mean += ahead[foot].back() / static_cast<float>(samples);
			}
			for (float& value : ahead[foot])
				value -= mean;
		}
		for (size_t index = 0; index < landings.size(); index++)
		{
			const Landing& landing = landings[index];
			const Landing& next = landings[(index + 1) % landings.size()];
			const float until = next.Time - landing.Time + (index + 1 == landings.size() ? duration : 0.0f);
			facts.Feet.push_back(ClipFootMark { landing.Time, landing.Foot == 0 ? FootPhase::LeftFootDown : FootPhase::RightFootDown });

			// Between two landings, in the middle unless the feet pass there.
			float passing = 0.5f * until;
			const std::vector<float>& swinging = ahead[1 - landing.Foot];
			const std::vector<float>& planted = ahead[landing.Foot];
			const size_t first = static_cast<size_t>(landing.Time / interval) + 1;
			for (size_t step = 0; step < samples; step++)
			{
				const float since = static_cast<float>(first + step) * interval - landing.Time;
				const float after = swinging[(first + step) % samples] - planted[(first + step) % samples];
				const float before = swinging[(first + step - 1) % samples] - planted[(first + step - 1) % samples];
				if (since >= 0.95f * until)
					break;
				if (since >= 0.05f * until && before < 0.0f && after >= 0.0f)
				{
					passing = std::clamp(since - interval * after / (after - before), 0.05f * until, 0.95f * until);
					break;
				}
			}
			facts.Feet.push_back(ClipFootMark { std::fmod(landing.Time + passing, duration), landing.Foot == 0 ? FootPhase::RightFootPassing : FootPhase::LeftFootPassing });
		}
		std::sort(facts.Feet.begin(), facts.Feet.end(), [](const ClipFootMark& a, const ClipFootMark& b) { return a.Time < b.Time; });
		return facts;
	}

	Ref<const ClipFacts> ClipAnalysis::Measure(const AnimationClip& clip, const Skeleton& skeleton, std::string* outReason)
	{
		return clip.GetMeasuredFacts(skeleton.GetId(), [&](std::string& reason) { return ClipAnalysis(skeleton).Analyze(clip, &reason); }, outReason);
	}

}
