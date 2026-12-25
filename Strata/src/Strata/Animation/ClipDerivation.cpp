#include "stpch.h"
#include "Strata/Animation/ClipDerivation.h"

#include "Strata/Animation/BakedTracks.h"
#include "Strata/Animation/ClipFacts.h"
#include "Strata/Animation/ClipMirror.h"
#include "Strata/Animation/Skeleton.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr glm::vec3 c_Up(0.0f, 1.0f, 0.0f);
		constexpr size_t c_LegPoses = 24; // Of the clip, to find the legs by

		// How the body goes along with the feet (settled on the robot, by looking).
		constexpr float c_KneeShare = 0.6f;   // Of the feet's turn
		constexpr float c_BodyShare = 0.35f;  // Of the feet's turn
		constexpr float c_LeanDegrees = 3.0f; // To the side it goes
		constexpr float c_ArmsSideways = 0.35f; // How much of their swing the arms keep
		constexpr float c_ArmsBackwards = 0.6f;

		// Shares of the leg.
		constexpr float c_LeastApart = 0.08f; // Between the feet, across the body
		constexpr float c_LargestSink = 0.25f;
		constexpr float c_FullReach = 0.999f;

		glm::quat TurnAbout(const glm::vec3& axis, float degrees)
		{
			return glm::angleAxis(glm::radians(degrees), axis);
		}

		// The direction, or `fallback` where the vector has none.
		glm::vec3 Direct(const glm::vec3& vector, const glm::vec3& fallback)
		{
			const float length = glm::length(vector);
			return length > 1.0e-12f && std::isfinite(length) ? vector / length : fallback;
		}

		glm::vec3 Across(const glm::vec3& vector, const glm::vec3& axis)
		{
			return vector - axis * glm::dot(vector, axis);
		}

		// The rotation that takes a bone along `fromBone`, whose hinge is `fromHinge`, to `toBone` and `toHinge`.
		glm::quat TurnBone(const glm::vec3& fromBone, const glm::vec3& fromHinge, const glm::vec3& toBone, const glm::vec3& toHinge)
		{
			const auto frame = [](const glm::vec3& bone, const glm::vec3& hinge)
			{
				const glm::vec3 along = Direct(bone, -c_Up);
				const glm::vec3 other = std::abs(along.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 0.0f, 1.0f);
				const glm::vec3 side = Direct(Across(hinge, along), Direct(Across(other, along), other));
				return glm::mat3(side, along, glm::cross(side, along));
			};
			return AnimationMath::Normalize(glm::quat_cast(frame(toBone, toHinge) * glm::transpose(frame(fromBone, fromHinge))));
		}

		// The model as it goes over the ground, one sample of the source.
		struct Step
		{
			glm::vec3 Pelvis = glm::vec3(0.0f);
			std::array<glm::vec3, 2> Hips {};
			std::array<glm::vec3, 2> Feet {};
			std::array<glm::quat, 2> FootRotations {};
		};

	}

	ClipDerivation::ClipDerivation(const Skeleton& skeleton)
		: m_Skeleton(skeleton), m_Analysis(skeleton), m_Partners(ClipMirror::FindPartners(skeleton.GetJointNames()))
	{
	}

	glm::vec3 ClipDerivation::ModelPose::GetEnd(const Leg& leg) const
	{
		return leg.Detached ? glm::vec3(Transforms[leg.Knee] * glm::vec4(leg.Tip, 1.0f)) : GetPosition(leg.Foot);
	}

	void ClipDerivation::Pose(const AnimationClip& clip, const AnimationClipBinding& binding, float time, ModelPose& pose) const
	{
		const size_t joints = m_Skeleton.GetJointCount();
		pose.Local = m_Skeleton.GetRestPose();
		clip.Sample(binding, time, pose.Local);
		pose.Transforms.resize(joints);
		m_Skeleton.ComputeModelTransforms(pose.Local, pose.Transforms);
		pose.Rotations.resize(joints);
		for (size_t joint = 0; joint < joints; joint++)
		{
			const JointIndex parent = m_Skeleton.GetParent(static_cast<JointIndex>(joint));
			pose.Rotations[joint] = parent == c_NoJoint ? pose.Local[joint].Rotation : AnimationMath::Normalize(pose.Rotations[parent] * pose.Local[joint].Rotation);
		}
	}

	bool ClipDerivation::IsAbove(JointIndex ancestor, JointIndex joint) const
	{
		while (joint != c_NoJoint && joint != ancestor)
			joint = m_Skeleton.GetParent(joint);
		return joint == ancestor;
	}

	bool ClipDerivation::FindBones(JointIndex last, std::span<const ModelPose> poses, Leg& leg) const
	{
		const ModelPose& pose = poses[0];
		const glm::vec3 end = pose.GetPosition(leg.Foot);
		std::vector<JointIndex> side; // From the end up, as far as the joints are one side's
		for (JointIndex joint = last; joint != c_NoJoint && m_Partners[joint] != joint; joint = m_Skeleton.GetParent(joint))
			side.push_back(joint);
		if (side.size() < 2)
			return false;
		// The knee is the joint that is far from both ends: others lie along the bones (a twist joint, a bone's tip).
		const glm::vec3 top = pose.GetPosition(side.back());
		float furthest = 0.0f;
		size_t knee = 0;
		for (size_t index = 0; index + 1 < side.size(); index++)
		{
			const glm::vec3 position = pose.GetPosition(side[index]);
			if (const float apart = std::min(glm::length(position - end), glm::length(position - top)); apart > furthest)
			{
				furthest = apart;
				knee = index;
			}
		}
		const float shin = glm::length(pose.GetPosition(side[knee]) - end);
		if (!(furthest > 0.2f * m_Analysis.GetLegLength()))
			return false;
		// Above it the first joint a thigh's length away: a helper between the hips may follow.
		for (size_t index = knee + 1; index < side.size(); index++)
		{
			const glm::vec3 position = pose.GetPosition(side[index]);
			if (glm::length(position - pose.GetPosition(side[knee])) < 0.6f * shin)
				continue;
			leg.Knee = side[knee];
			leg.Thigh = side[index];
			// Where the foot stands, far below: in a single pose it may be lifted.
			return std::any_of(poses.begin(), poses.end(), [&](const ModelPose& other)
				{ return other.GetPosition(leg.Thigh).y - other.GetPosition(leg.Foot).y > 0.4f * m_Analysis.GetLegLength(); });
		}
		return false;
	}

	bool ClipDerivation::FindLegs(std::span<const ModelPose> poses, std::array<Leg, 2>& legs, std::string& outError) const
	{
		const float legLength = m_Analysis.GetLegLength();
		const std::vector<std::string>& names = m_Skeleton.GetJointNames();
		legs[0].Foot = m_Analysis.GetLeftFoot();
		legs[1].Foot = m_Analysis.GetRightFoot();
		if (m_Skeleton.GetParent(legs[0].Foot) != c_NoJoint && m_Skeleton.GetParent(legs[1].Foot) != c_NoJoint
			&& std::all_of(legs.begin(), legs.end(), [&](Leg& leg) { return FindBones(m_Skeleton.GetParent(leg.Foot), poses, leg); }))
			return true;

		// The feet stand beside the bones: a joint of the shin keeps its distance from its foot in every pose.
		struct Candidate
		{
			JointIndex Joint;
			float Variation;
		};
		std::vector<Candidate> candidates;
		for (size_t index = 0; index < names.size(); index++)
		{
			const JointIndex joint = static_cast<JointIndex>(index);
			const std::array<JointIndex, 2> sides = { joint, m_Partners[joint] };
			if (sides[0] == sides[1])
				continue;
			float variation = 0.0f;
			for (size_t foot = 0; foot < 2; foot++)
			{
				if (IsAbove(sides[foot], legs[foot].Foot) || IsAbove(legs[foot].Foot, sides[foot]))
					variation = std::numeric_limits<float>::max();
				float least = std::numeric_limits<float>::max();
				float most = 0.0f;
				for (const ModelPose& pose : poses)
				{
					const float distance = glm::length(pose.GetPosition(sides[foot]) - pose.GetPosition(legs[foot].Foot));
					least = std::min(least, distance);
					most = std::max(most, distance);
				}
				variation = std::max(variation, most - least);
			}
			if (variation < 0.1f * legLength) // Exported controls and bones part a little
				candidates.push_back({ joint, variation });
		}
		std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return a.Variation < b.Variation; });
		const auto found = std::find_if(candidates.begin(), candidates.end(), [&](const Candidate& candidate)
		{
			return FindBones(candidate.Joint, poses, legs[0])
				&& FindBones(m_Partners[candidate.Joint], poses, legs[1]);
		});
		if (found == candidates.end())
		{
			outError = fmt::format("no thigh and shin were found that end at the joints '{}' and '{}'", names[legs[0].Foot], names[legs[1].Foot]);
			return false;
		}
		for (Leg& leg : legs)
		{
			leg.Detached = true;
			for (const ModelPose& pose : poses)
			{
				if (std::abs(glm::determinant(pose.Transforms[leg.Knee])) < 1.0e-30f)
				{
					outError = fmt::format("the joint '{}' is scaled to nothing", names[leg.Knee]);
					return false;
				}
				leg.Tip += glm::vec3(glm::inverse(pose.Transforms[leg.Knee]) * glm::vec4(pose.GetPosition(leg.Foot), 1.0f)) / static_cast<float>(poses.size());
			}

			// The joint its knee points to, one that is moved as the foot is.
			float best = 0.8f;
			for (size_t index = 0; index < names.size(); index++)
			{
				const JointIndex joint = static_cast<JointIndex>(index);
				if (joint == leg.Foot || m_Partners[joint] == joint || m_Skeleton.GetParent(joint) != m_Skeleton.GetParent(leg.Foot) || IsAbove(joint, leg.Knee))
					continue;
				float least = 1.0f;
				size_t bent = 0;
				for (const ModelPose& pose : poses)
				{
					const glm::vec3 hip = pose.GetPosition(leg.Thigh);
					const glm::vec3 axis = Direct(pose.GetEnd(leg) - hip, -c_Up);
					const glm::vec3 knee = Across(pose.GetPosition(leg.Knee) - hip, axis);
					const glm::vec3 pole = Across(pose.GetPosition(joint) - hip, axis);
					if (glm::length(knee) < 0.05f * legLength)
						continue;
					bent++;
					least = std::min(least, glm::dot(Direct(knee, c_Up), Direct(pole, -Direct(knee, c_Up))));
				}
				if (bent >= poses.size() / 4 && least > best)
				{
					best = least;
					leg.Pole = joint;
				}
			}
		}
		return true;
	}

	std::optional<std::vector<AnimationChannelData>> ClipDerivation::Derive(const AnimationClip& clip, const ClipDraftSettings& settings,
		const std::function<bool()>& isCancelled, std::string* outError) const
	{
		auto fail = [outError](std::string message) -> std::optional<std::vector<AnimationChannelData>>
		{
			if (outError)
				*outError = std::move(message);
			return std::nullopt;
		};
		if (!settings.IsValid())
			return fail("its settings are out of range");
		std::string reason;
		const std::optional<ClipFacts> facts = m_Analysis.Analyze(clip, &reason, isCancelled);
		if (!facts)
			return fail(fmt::format("the clip it is drafted from does not walk. {}", reason));
		const std::vector<float> times = BakedTracks::CollectTimes(clip, m_Skeleton);
		if (times.empty())
			return fail(fmt::format("the clip is too long ({:.0f} s)", clip.GetDuration()));

		const AnimationClipBinding binding = clip.Bind(m_Skeleton);
		const float duration = clip.GetDuration();
		std::array<Leg, 2> legs;
		{
			std::vector<ModelPose> poses(c_LegPoses);
			for (size_t index = 0; index < c_LegPoses; index++)
				Pose(clip, binding, duration * static_cast<float>(index) / static_cast<float>(c_LegPoses), poses[index]);
			if (!FindLegs(poses, legs, reason))
				return fail(reason);
		}
		// What both legs hang from.
		JointIndex pelvis = m_Skeleton.GetParent(legs[0].Thigh);
		while (pelvis != c_NoJoint && !IsAbove(pelvis, legs[1].Thigh))
			pelvis = m_Skeleton.GetParent(pelvis);
		if (pelvis == c_NoJoint)
			return fail("its legs hang from no common joint");

		// A clip that carries its character along is worked on as if it walked on the spot, and carries it the new way in the end.
		const JointIndex root = m_Skeleton.GetRootMotionJoint();
		ModelPose pose;
		Pose(clip, binding, duration, pose);
		glm::vec3 travel = pose.GetPosition(root);
		Pose(clip, binding, 0.0f, pose);
		travel -= pose.GetPosition(root);
		travel.y = 0.0f;
		const bool travels = glm::length(travel) > 1.0e-3f * m_Analysis.GetLegLength();
		if (!travels)
			travel = glm::vec3(0.0f);

		////////////////////////////////////////////////////////////////////////////////
		// The source: where its legs are, and what stays the same about them
		////////////////////////////////////////////////////////////////////////////////

		const size_t joints = m_Skeleton.GetJointCount();
		const glm::vec3 way = glm::normalize(glm::vec3(facts->GroundVelocity.x, 0.0f, facts->GroundVelocity.y));
		std::vector<Step> steps(times.size());
		std::vector<glm::quat> means(joints, glm::quat(0.0f, 0.0f, 0.0f, 0.0f)); // Of the joints' turns, for the arms
		std::array<glm::vec3, 2> hinges {}; // In the thighs' spaces
		std::array<glm::vec3, 2> bends {};  // The way the knees point
		glm::vec3 middle(0.0f);             // Between the hips
		float reach = 0.0f;                 // The furthest a leg stretches, of its length
		for (size_t index = 0; index < times.size(); index++)
		{
			if (isCancelled && isCancelled())
				return std::nullopt;
			Pose(clip, binding, times[index], pose);
			Step& step = steps[index];
			const glm::vec3 shift = -travel * (times[index] / duration);
			step.Pelvis = pose.GetPosition(pelvis) + shift;
			for (size_t side = 0; side < 2; side++)
			{
				const Leg& leg = legs[side];
				step.Hips[side] = pose.GetPosition(leg.Thigh) + shift;
				step.Feet[side] = pose.GetPosition(leg.Foot) + shift;
				step.FootRotations[side] = pose.Rotations[leg.Foot];
				const glm::vec3 thigh = pose.GetPosition(leg.Knee) - pose.GetPosition(leg.Thigh);
				const glm::vec3 shin = pose.GetEnd(leg) - pose.GetPosition(leg.Knee);
				const glm::vec3 whole = thigh + shin;
				if (!(glm::length(thigh) > 0.0f) || !(glm::length(shin) > 0.0f) || !std::isfinite(glm::length(whole)))
					return fail("a bone of its legs has no length");
				hinges[side] += glm::conjugate(pose.Rotations[leg.Thigh]) * glm::cross(Direct(thigh, -c_Up), Direct(shin, -c_Up));
				bends[side] += Across(thigh, Direct(whole, -c_Up));
				reach = std::max(reach, glm::length(whole) / (glm::length(thigh) + glm::length(shin)));
				middle += step.Hips[side] / static_cast<float>(2 * times.size());
			}
			for (size_t joint = 0; joint < joints; joint++)
			{
				const glm::quat& rotation = pose.Local[joint].Rotation;
				means[joint] = glm::dot(means[joint], rotation) < 0.0f ? means[joint] - rotation : means[joint] + rotation;
			}
		}
		reach = std::clamp(reach, 0.97f, c_FullReach);

		// The foot stands flat in the middle of its stance, while the other one passes.
		std::array<glm::quat, 2> flat {};
		std::array<ModelPose, 2> standing;
		for (size_t side = 0; side < 2; side++)
		{
			const FootPhase passing = side == 0 ? FootPhase::RightFootPassing : FootPhase::LeftFootPassing;
			const auto mark = std::find_if(facts->Feet.begin(), facts->Feet.end(), [passing](const ClipFootMark& foot) { return foot.Phase == passing; });
			Pose(clip, binding, mark != facts->Feet.end() ? mark->Time : 0.0f, standing[side]);
			flat[side] = standing[side].Rotations[legs[side].Foot];

			// A leg that is straight all the time bends as a person's does.
			if (glm::length(hinges[side]) < 0.02f * static_cast<float>(times.size()))
				hinges[side] = glm::conjugate(standing[side].Rotations[legs[side].Thigh]) * glm::cross(way, -c_Up);
			hinges[side] = glm::normalize(hinges[side]);
			bends[side].y = 0.0f;
			bends[side] = Direct(bends[side], way);
		}

		////////////////////////////////////////////////////////////////////////////////
		// The draft: the paths of its feet, and how deep the body has to sink for them
		////////////////////////////////////////////////////////////////////////////////

		const float sideways = std::sin(glm::radians(settings.Turn)); // 1: to the left
		const float ahead = std::cos(glm::radians(settings.Turn));
		const glm::quat turn = TurnAbout(c_Up, settings.Turn);
		const float stance = settings.HipTurn * sideways;
		const glm::vec3 across = glm::cross(c_Up, way); // To the character's left
		const glm::quat body = AnimationMath::Normalize(TurnAbout(glm::cross(c_Up, turn * way), c_LeanDegrees * std::abs(sideways)) * TurnAbout(c_Up, stance * c_BodyShare));
		const float arms = glm::mix(ahead >= 0.0f ? 1.0f : c_ArmsBackwards, c_ArmsSideways, std::abs(sideways));

		std::array<glm::vec3, 2> homes {}; // What the feet step around
		std::array<float, 2> centers {};   // Of their paths, along the way
		for (size_t side = 0; side < 2; side++)
		{
			float first = std::numeric_limits<float>::max();
			float last = std::numeric_limits<float>::lowest();
			float beside = 0.0f;
			for (const Step& step : steps)
			{
				first = std::min(first, glm::dot(step.Feet[side], way));
				last = std::max(last, glm::dot(step.Feet[side], way));
				beside += glm::dot(step.Feet[side], across) / static_cast<float>(steps.size());
			}
			centers[side] = 0.5f * (first + last);
			glm::vec3 home = way * centers[side] + across * beside - middle;
			home.y = 0.0f;
			homes[side] = TurnAbout(c_Up, stance) * home;
		}
		const auto place = [&](const Step& step, size_t side)
		{
			const glm::vec3 moved = turn * way * (settings.Stride * (glm::dot(step.Feet[side], way) - centers[side]));
			return glm::vec3(middle.x, step.Feet[side].y, middle.z) + homes[side] + moved;
		};
		float nearest = std::numeric_limits<float>::max(); // Below 0 the legs cross
		for (const Step& step : steps)
			nearest = std::min(nearest, glm::dot(place(step, 0) - place(step, 1), across));

		std::array<float, 2> lengths {};
		for (size_t side = 0; side < 2; side++)
		{
			const Leg& leg = legs[side];
			lengths[side] = glm::length(standing[side].GetPosition(leg.Knee) - standing[side].GetPosition(leg.Thigh))
				+ glm::length(standing[side].GetEnd(leg) - standing[side].GetPosition(leg.Knee));
		}
		const float legLength = 0.5f * (lengths[0] + lengths[1]);
		if (const float missing = c_LeastApart * legLength - nearest; missing > 0.0f)
		{
			homes[0] += 0.5f * missing * across;
			homes[1] -= 0.5f * missing * across;
		}
		float sink = 0.0f;
		for (const Step& step : steps)
		{
			for (size_t side = 0; side < 2; side++)
			{
				const glm::vec3 leg = step.Pelvis + body * (step.Hips[side] - step.Pelvis) - place(step, side);
				const float away = leg.x * leg.x + leg.z * leg.z;
				const float length = reach * lengths[side];
				if (away >= length * length)
					return fail("its legs do not reach that far: take a smaller Stride");
				sink = std::max(sink, leg.y - std::sqrt(length * length - away));
			}
		}
		if (sink > c_LargestSink * legLength)
			return fail("its legs do not reach that far: take a smaller Stride");

		////////////////////////////////////////////////////////////////////////////////
		// Its poses
		////////////////////////////////////////////////////////////////////////////////

		enum class Part : uint8_t
		{
			Other = 0,
			Arm,
			LeftToes,
			RightToes
		};
		std::vector<Part> parts(joints, Part::Other);
		for (size_t index = 0; index < joints; index++)
		{
			const JointIndex joint = static_cast<JointIndex>(index);
			if (IsAbove(legs[0].Foot, joint) || IsAbove(legs[1].Foot, joint))
				parts[index] = IsAbove(legs[0].Foot, joint) ? Part::LeftToes : Part::RightToes;
			else if (m_Partners[joint] != joint && IsAbove(pelvis, joint)
				&& std::none_of(legs.begin(), legs.end(), [&](const Leg& leg) { return IsAbove(leg.Thigh, joint) || IsAbove(joint, leg.Thigh) || leg.Pole == joint; }))
				parts[index] = Part::Arm;
		}
		BakedTracks tracks(m_Skeleton);
		for (size_t channel = 0; channel < binding.ChannelJoints.size(); channel++)
		{
			if (const JointIndex joint = binding.ChannelJoints[channel]; joint != c_NoJoint)
				tracks.Keep(joint, clip.GetChannels()[channel].Path);
		}

		// The thighs and what they hang from first: the knees say where the joints they point to go.
		std::vector<JointIndex> order;
		for (const bool above : { true, false })
		{
			for (size_t index = 0; index < joints; index++)
			{
				const JointIndex joint = static_cast<JointIndex>(index);
				if ((IsAbove(joint, legs[0].Thigh) || IsAbove(joint, legs[1].Thigh)) == above)
					order.push_back(joint);
			}
		}

		ModelPose draft;
		draft.Local.resize(joints);
		draft.Transforms.resize(joints);
		draft.Rotations.resize(joints);
		for (size_t index = 0; index < times.size(); index++)
		{
			if (isCancelled && isCancelled())
				return std::nullopt;
			Pose(clip, binding, times[index], pose);
			const float passed = times[index] / duration;
			const glm::vec3 carried = turn * travel * (settings.Stride * passed);

			// Where joints go, in model space. The others follow their parents.
			std::vector<std::pair<JointIndex, glm::vec3>> positions;
			std::vector<std::pair<JointIndex, glm::quat>> rotations;
			rotations.emplace_back(pelvis, body * pose.Rotations[pelvis]);
			std::array<glm::vec3, 2> feet {};
			for (size_t side = 0; side < 2; side++)
			{
				feet[side] = place(steps[index], side) + carried;
				const glm::quat rolled = steps[index].FootRotations[side] * glm::conjugate(flat[side]);
				glm::quat roll = AnimationMath::Slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), rolled, std::abs(ahead));
				if (ahead < 0.0f)
					roll = glm::conjugate(roll);
				rotations.emplace_back(legs[side].Foot, TurnAbout(c_Up, stance * c_KneeShare) * roll * flat[side]);
				if (legs[side].Detached)
					positions.emplace_back(legs[side].Foot, feet[side]);
			}

			for (const JointIndex joint : order)
			{
				const JointIndex parent = m_Skeleton.GetParent(joint);
				const glm::mat4 frame = parent == c_NoJoint ? glm::mat4(1.0f) : draft.Transforms[parent];
				const glm::quat parentRotation = parent == c_NoJoint ? glm::quat(1.0f, 0.0f, 0.0f, 0.0f) : draft.Rotations[parent];
				JointPose& local = draft.Local[joint];
				local = pose.Local[joint];
				if (parts[joint] == Part::Arm)
				{
					const glm::quat mean = AnimationMath::Normalize(means[joint]);
					local.Rotation = AnimationMath::Slerp(mean, local.Rotation, arms);
				}
				else if (parts[joint] != Part::Other)
					local.Rotation = AnimationMath::Slerp(standing[parts[joint] == Part::LeftToes ? 0 : 1].Local[joint].Rotation, local.Rotation, std::abs(ahead));

				glm::vec3 position = glm::vec3(frame * glm::vec4(local.Translation, 1.0f));
				bool placed = false;
				if (joint == root && travels)
				{
					position += carried - travel * passed;
					placed = true;
				}
				if (joint == pelvis && sink > 0.0f)
				{
					position.y -= sink;
					placed = true;
				}
				for (size_t side = 0; side < 2; side++)
				{
					if (joint != legs[side].Thigh)
						continue;
					// The leg from here to its foot: two bones, bent the way the knee points.
					const Leg& leg = legs[side];
					const glm::vec3 thigh = pose.GetPosition(leg.Knee) - pose.GetPosition(leg.Thigh);
					const glm::vec3 shin = pose.GetEnd(leg) - pose.GetPosition(leg.Knee);
					const glm::vec3 hinge = pose.Rotations[leg.Thigh] * hinges[side];
					const float upper = glm::length(thigh);
					const float lower = glm::length(shin);
					const glm::vec3 whole = feet[side] - position;
					const glm::vec3 axis = Direct(whole, -c_Up);
					const float least = std::abs(upper - lower) + 1.0e-3f * (upper + lower);
					const float length = std::clamp(glm::length(whole), least, c_FullReach * (upper + lower));
					const glm::vec3 bend = Direct(Across(TurnAbout(c_Up, stance * c_KneeShare) * bends[side], axis), way);
					const float cosine = std::clamp((upper * upper + length * length - lower * lower) / (2.0f * upper * length), -1.0f, 1.0f);
					const glm::vec3 knee = position + (axis * cosine + bend * std::sqrt(1.0f - cosine * cosine)) * upper;
					const glm::vec3 newHinge = glm::cross(bend, axis);
					rotations.emplace_back(leg.Thigh, TurnBone(thigh, hinge, knee - position, newHinge) * pose.Rotations[leg.Thigh]);
					rotations.emplace_back(leg.Knee, TurnBone(shin, hinge, feet[side] - knee, newHinge) * pose.Rotations[leg.Knee]);
					if (leg.Pole != c_NoJoint)
						positions.emplace_back(leg.Pole, knee + bend * glm::length(pose.GetPosition(leg.Pole) - pose.GetPosition(leg.Knee)));
				}
				if (const auto target = std::find_if(positions.begin(), positions.end(), [joint](const auto& entry) { return entry.first == joint; }); target != positions.end())
				{
					position = target->second;
					placed = true;
				}
				if (placed)
				{
					if (std::abs(glm::determinant(frame)) < 1.0e-30f)
						return fail(fmt::format("the joint '{}' is scaled to nothing", m_Skeleton.GetJointName(parent)));
					local.Translation = glm::vec3(glm::inverse(frame) * glm::vec4(position, 1.0f));
				}
				if (const auto target = std::find_if(rotations.begin(), rotations.end(), [joint](const auto& entry) { return entry.first == joint; }); target != rotations.end())
					local.Rotation = AnimationMath::Normalize(glm::conjugate(parentRotation) * target->second);
				draft.Transforms[joint] = frame * AnimationMath::ToMatrix(local);
				draft.Rotations[joint] = AnimationMath::Normalize(parentRotation * local.Rotation);
			}
			tracks.Add(draft.Local);
		}
		return tracks.Take(times);
	}

}
