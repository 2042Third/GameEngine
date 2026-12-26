#include "stpch.h"
#include "Strata/Animation/ClipDerivation.h"

#include "Strata/Animation/BakedTracks.h"
#include "Strata/Animation/ClipFacts.h"
#include "Strata/Animation/ClipMirror.h"
#include "Strata/Animation/Skeleton.h"

#include <glm/gtc/constants.hpp>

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
		constexpr float c_ToesUp = 20.0f;     // Degrees that a foot bends at most where it rolls the other way than in the walk
		constexpr float c_ToesDown = 20.0f;

		// Shares of the leg.
		constexpr float c_LeastApart = 0.08f; // Between the ankles, across the body
		constexpr float c_LargestSink = 0.25f;
		constexpr float c_WidestStep = 0.5f;  // The usual one: from below the hip to a side
		constexpr float c_UsualBall = 0.15f;  // Of a foot that does not roll in the walk
		constexpr float c_UsualHeel = 0.05f;
		constexpr float c_NearGround = 0.03f; // A foot that hovers by about this much stands

		constexpr float c_LeastAhead = 0.8f;  // Cosine between the ways the character faces and walks
		constexpr float c_LargestRoll = 0.52f; // Radians: 30 degrees
		constexpr float c_LargestSwing = 0.65f;
		constexpr float c_LeastRoll = 0.1f;   // Radians: a foot that rolls less does not tell how long it is
		constexpr float c_OfWalkApart = 0.7f; // How near the feet of a draft may come, of the least distance in the walk

		constexpr const char* c_OutOfReach = "its legs do not reach that far: take shorter steps";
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

		// How far a rotation turns about an axis, in radians from -pi to pi.
		float GetTurnAbout(const glm::quat& rotation, const glm::vec3& axis)
		{
			const float angle = 2.0f * std::atan2(glm::dot(glm::vec3(rotation.x, rotation.y, rotation.z), axis), rotation.w);
			return angle > glm::pi<float>() ? angle - glm::two_pi<float>() : angle < -glm::pi<float>() ? angle + glm::two_pi<float>() : angle;
		}

		// Nearly `value` while that is small, and never more than `limit`.
		float Limit(float value, float limit)
		{
			const float share = value / limit;
			return value / std::sqrt(std::sqrt(1.0f + share * share * share * share));
		}

		// A foot as it meets the ground, measured from its ankle while it stands flat.
		struct Sole
		{
			float Height = 0.0f; // Of the ankle over it
			float Heel = 0.0f;   // Behind the ankle
			float Ball = 0.0f;   // Ahead of the ankle: what it rolls over last

			// Where the end the foot stands on goes when it is pitched by an angle (radians, above 0: toes down): ahead and up. A foot
			// that is pitched far is about to leave the ground, and one that stays flat has to leave it then too: that lifts it less.
			glm::vec2 GetShift(float pitch) const
			{
				const float end = pitch > 0.0f ? Ball : -Heel;
				const float along = Limit(pitch, c_LargestSwing);
				const float lift = Limit(pitch, c_LargestRoll);
				return glm::vec2(end * (std::cos(along) - 1.0f) - Height * std::sin(along), Height * (1.0f - std::cos(lift)) - end * std::sin(lift));
			}
		};

		// The model as it goes over the ground, one sample of the source.
		struct Step
		{
			glm::vec3 Pelvis = glm::vec3(0.0f);
			std::array<glm::vec3, 2> Hips {};
			std::array<glm::vec3, 2> Feet {}; // The ankles
			std::array<glm::quat, 2> FootRotations {};
			std::array<float, 2> Pitches {}; // Of the feet, from flat (Sole::GetShift)
			std::array<glm::vec3, 2> Soles {}; // Where the ankles would be if the feet were flat there and stood on the ground when they do
			std::array<float, 2> Uneven {};    // How much higher they are in truth: hovering, or sunk into the ground
		};

	}

	struct ClipDerivation::Source
	{
		ClipFacts Facts;
		AnimationClipBinding Binding;
		std::vector<float> Times;
		float Duration = 0.0f;
		std::array<Leg, 2> Legs;
		JointIndex Pelvis = c_NoJoint; // What both legs hang from
		// A clip that carries its character along is worked on as if it walked on the spot, and carries it the new way in the end.
		glm::vec3 Travel = glm::vec3(0.0f);
		glm::vec3 Way = glm::vec3(0.0f, 0.0f, 1.0f);    // The way it walks
		glm::vec3 Across = glm::vec3(1.0f, 0.0f, 0.0f); // To the character's left
		std::vector<Step> Steps; // One per time
		std::vector<glm::quat> Means; // Of the joints' turns, for the arms
		std::array<glm::vec3, 2> Hinges {}; // In the thighs' spaces
		std::array<glm::vec3, 2> Bends {};  // The way the knees point
		glm::vec3 Middle = glm::vec3(0.0f); // Between the hips
		std::array<glm::vec3, 2> HipPlaces {}; // On average
		float Reach = 0.0f;                 // The furthest a leg stretches, of its length
		std::array<ModelPose, 2> Standing;  // The poses in which each foot stands flat
		std::array<Sole, 2> Soles;
		std::array<float, 2> Grounds {};    // The ankles' heights while the feet stand flat
		std::array<float, 2> Centers {};    // Of the feet's paths, along the way
		std::array<float, 2> Besides {};    // Their means, to the left
		std::array<float, 2> Lengths {};    // Of the legs
		float LeastApart = 0.0f;            // Between the feet of a draft, across the body

		float GetLegLength() const { return 0.5f * (Lengths[0] + Lengths[1]); }
	};

	struct ClipDerivation::Paths
	{
		const Source* From = nullptr;
		glm::vec3 Moved = glm::vec3(0.0f); // Of a foot that moves by one along the walk's way
		float Lift = 1.0f;   // How high it is lifted, of the walk's height
		float Uneven = 0.0f; // How much it keeps of Step::Uneven
		std::array<glm::vec3, 2> Homes {}; // What the feet step around, from the middle between the hips
		float Ahead = 0.0f; // 1: the walk's way, -1: back
		glm::quat Body = glm::quat(1.0f, 0.0f, 0.0f, 0.0f); // How the pelvis is turned
		glm::quat Toes = glm::quat(1.0f, 0.0f, 0.0f, 0.0f); // The way the feet and the knees point
		float Sink = 0.0f;    // How deep the body has to go for the legs to reach
		bool Reaches = false; // Whether they do

		// How the foot is pitched (Step::Pitches).
		float GetPitch(const Step& step, size_t side) const
		{
			const float pitch = step.Pitches[side] * Ahead;
			return Ahead >= 0.0f ? pitch : Limit(pitch, glm::radians(pitch < 0.0f ? c_ToesUp : c_ToesDown));
		}

		glm::vec3 PlaceAnkle(const Step& step, size_t side) const
		{
			const glm::vec2 shift = From->Soles[side].GetShift(GetPitch(step, side));
			return Place(step, side) - Toes * From->Way * shift.x - c_Up * shift.y;
		}

		// The ankle, for a foot that is flat.
		glm::vec3 Place(const Step& step, size_t side) const
		{
			const glm::vec3 moved = Moved * (glm::dot(step.Soles[side], From->Way) - From->Centers[side]);
			const float height = From->Grounds[side] + Lift * (step.Soles[side].y - From->Grounds[side]) + Uneven * step.Uneven[side];
			return glm::vec3(From->Middle.x, height, From->Middle.z) + Homes[side] + moved;
		}
	};

	ClipDerivation::ClipDerivation(const Skeleton& skeleton)
		: m_Skeleton(skeleton), m_Analysis(skeleton), m_Partners(ClipMirror::FindPartners(skeleton.GetJointNames()))
	{
		PairLegs();
	}

	void ClipDerivation::PairLegs()
	{
		std::array<JointIndex, 2> joints = m_Skeleton.GetFeet();
		if (joints[0] == c_NoJoint || m_Partners[joints[0]] != joints[0] || m_Partners[joints[1]] != joints[1])
			return;
		const std::array<JointIndex, 2> feet = joints;
		std::vector<std::pair<JointIndex, JointIndex>> pairs;
		while (joints[0] != c_NoJoint && joints[1] != c_NoJoint && !IsAbove(joints[0], feet[1]) && !IsAbove(joints[1], feet[0]))
		{
			pairs.emplace_back(joints[0], joints[1]);
			joints = { m_Skeleton.GetParent(joints[0]), m_Skeleton.GetParent(joints[1]) };
		}
		// Legs that are not alike are no pair.
		if (joints[0] != joints[1])
			return;
		for (const auto& [left, right] : pairs)
		{
			m_Partners[left] = right;
			m_Partners[right] = left;
		}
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
			outError = fmt::format("no thigh and shin were found that end at the joints '{}' and '{}'{}", names[legs[0].Foot], names[legs[1].Foot],
				m_Partners[legs[0].Foot] == legs[1].Foot ? "" : ": the names of its joints do not tell left from right");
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

	bool ClipDerivation::Read(const AnimationClip& clip, const std::function<bool()>& isCancelled, Source& source, std::string& outError) const
	{
		const auto fail = [&outError](std::string message)
		{
			outError = std::move(message);
			return false;
		};
		outError.clear();
		std::string reason;
		std::optional<ClipFacts> facts = m_Analysis.Analyze(clip, &reason, isCancelled);
		if (isCancelled && isCancelled())
			return false;
		if (!facts)
			return fail(fmt::format("the clip it is drafted from does not walk. {}", reason));
		source.Facts = std::move(*facts);
		source.Times = BakedTracks::CollectTimes(clip, m_Skeleton);
		if (source.Times.empty())
			return fail(fmt::format("the clip is too long ({:.0f} s)", clip.GetDuration()));

		source.Binding = clip.Bind(m_Skeleton);
		source.Duration = clip.GetDuration();
		const std::array<Leg, 2>& legs = source.Legs;
		{
			std::vector<ModelPose> poses(c_LegPoses);
			for (size_t index = 0; index < c_LegPoses; index++)
				Pose(clip, source.Binding, source.Duration * static_cast<float>(index) / static_cast<float>(c_LegPoses), poses[index]);
			if (!FindLegs(poses, source.Legs, outError))
				return false;
		}
		source.Pelvis = m_Skeleton.GetParent(legs[0].Thigh);
		while (source.Pelvis != c_NoJoint && !IsAbove(source.Pelvis, legs[1].Thigh))
			source.Pelvis = m_Skeleton.GetParent(source.Pelvis);
		if (source.Pelvis == c_NoJoint)
			return fail("its legs hang from no common joint");

		const JointIndex root = m_Skeleton.GetRootMotionJoint();
		ModelPose pose;
		Pose(clip, source.Binding, source.Duration, pose);
		glm::vec3 travel = pose.GetPosition(root);
		Pose(clip, source.Binding, 0.0f, pose);
		travel -= pose.GetPosition(root);
		travel.y = 0.0f;
		if (glm::length(travel) > 1.0e-3f * m_Analysis.GetLegLength())
			source.Travel = travel;

		const size_t joints = m_Skeleton.GetJointCount();
		const std::vector<float>& times = source.Times;
		source.Way = glm::normalize(glm::vec3(source.Facts.GroundVelocity.x, 0.0f, source.Facts.GroundVelocity.y));
		source.Across = glm::cross(c_Up, source.Way);
		source.Steps.resize(times.size());
		source.Means.assign(joints, glm::quat(0.0f, 0.0f, 0.0f, 0.0f));
		const float share = 1.0f / static_cast<float>(times.size());
		for (size_t index = 0; index < times.size(); index++)
		{
			if (isCancelled && isCancelled())
				return false;
			Pose(clip, source.Binding, times[index], pose);
			Step& step = source.Steps[index];
			const glm::vec3 shift = -source.Travel * (times[index] / source.Duration);
			step.Pelvis = pose.GetPosition(source.Pelvis) + shift;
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
				source.Hinges[side] += glm::conjugate(pose.Rotations[leg.Thigh]) * glm::cross(Direct(thigh, -c_Up), Direct(shin, -c_Up));
				source.Bends[side] += Across(thigh, Direct(whole, -c_Up));
				source.Reach = std::max(source.Reach, glm::length(whole) / (glm::length(thigh) + glm::length(shin)));
				source.HipPlaces[side] += step.Hips[side] * share;
			}
			for (size_t joint = 0; joint < joints; joint++)
			{
				glm::quat& mean = source.Means[joint];
				const glm::quat& rotation = pose.Local[joint].Rotation;
				mean = glm::dot(mean, rotation) < 0.0f ? mean - rotation : mean + rotation;
			}
		}
		source.Reach = std::clamp(source.Reach, 0.97f, c_FullReach);
		source.Middle = 0.5f * (source.HipPlaces[0] + source.HipPlaces[1]);

		// Its own left says which way is ahead: feet that go another way would cross for the whole draft.
		glm::vec3 left = source.HipPlaces[0] - source.HipPlaces[1];
		left.y = 0.0f;
		left = Direct(left, source.Across);
		if (const float ahead = glm::dot(left, source.Across); ahead < c_LeastAhead)
		{
			const float aside = glm::dot(left, source.Way);
			return fail(fmt::format("the clip it is drafted from does not walk ahead (it goes {})", std::abs(ahead) < 0.4f ? aside > 0.0f ? "left" : "right"
				: ahead < -c_LeastAhead ? "back" : fmt::format("{} and {}", ahead > 0.0f ? "ahead" : "back", aside > 0.0f ? "left" : "right")));
		}
		return ReadFeet(clip, source, outError);
	}

	bool ClipDerivation::ReadFeet(const AnimationClip& clip, Source& source, std::string& outError) const
	{
		const float share = 1.0f / static_cast<float>(source.Steps.size());
		for (size_t side = 0; side < 2; side++)
		{
			const Leg& leg = source.Legs[side];
			// The foot stands flat where it turns least while it carries the body: between its landing and the other one's.
			ModelPose& standing = source.Standing[side];
			const float flat = FindFlat(clip, source, side);
			Pose(clip, source.Binding, flat, standing);
			const glm::quat level = standing.Rotations[leg.Foot];
			source.Grounds[side] = standing.GetPosition(leg.Foot).y;
			source.Lengths[side] = glm::length(standing.GetPosition(leg.Knee) - standing.GetPosition(leg.Thigh)) + glm::length(standing.GetEnd(leg) - standing.GetPosition(leg.Knee));

			// A leg that is straight all the time bends as a person's does.
			glm::vec3& hinge = source.Hinges[side];
			if (glm::length(hinge) < 0.02f * static_cast<float>(source.Steps.size()))
				hinge = glm::conjugate(standing.Rotations[leg.Thigh]) * glm::cross(source.Way, -c_Up);
			hinge = glm::normalize(hinge);
			source.Bends[side].y = 0.0f;
			source.Bends[side] = Direct(source.Bends[side], source.Way);

			float down = 0.0f; // The furthest its toes and its heel are lowered
			float up = 0.0f;
			for (Step& step : source.Steps)
			{
				step.Pitches[side] = GetTurnAbout(step.FootRotations[side] * glm::conjugate(level), source.Across);
				down = std::max(down, step.Pitches[side]);
				up = std::max(up, -step.Pitches[side]);
			}
			// How long the foot is, its bones do not say, but the walk does: the end it is lowered on never goes below the ground, and the
			// moment it is nearest to it, it stands there.
			Sole& sole = source.Soles[side];
			sole.Height = source.Grounds[side] > 0.0f && source.Grounds[side] < 0.4f * source.Lengths[side] ? source.Grounds[side] : 0.0f; // Models stand on 0
			const auto measure = [&](float furthest, float sign, float usual)
			{
				float length = std::numeric_limits<float>::max();
				for (const Step& step : source.Steps)
				{
					// The more it is lowered, the better its height tells.
					const float pitch = sign * step.Pitches[side];
					if (pitch >= std::max(0.4f * furthest, c_LeastRoll) && pitch < glm::half_pi<float>())
						length = std::min(length, (step.Feet[side].y - source.Grounds[side] + sole.Height * (1.0f - std::cos(pitch))) / std::sin(pitch));
				}
				return length < std::numeric_limits<float>::max() ? std::clamp(length, 0.0f, 0.8f * source.Lengths[side]) : usual * source.Lengths[side];
			};
			sole.Ball = measure(down, 1.0f, c_UsualBall);
			sole.Heel = measure(up, -1.0f, c_UsualHeel);

			float first = std::numeric_limits<float>::max();
			float last = std::numeric_limits<float>::lowest();
			for (Step& step : source.Steps)
			{
				const glm::vec2 shift = sole.GetShift(step.Pitches[side]);
				step.Soles[side] = step.Feet[side] + source.Way * shift.x;
				const float lifted = std::max(step.Feet[side].y + shift.y - source.Grounds[side], 0.0f);
				step.Soles[side].y = source.Grounds[side] + lifted * lifted / (lifted + c_NearGround * source.Lengths[side]);
				step.Uneven[side] = step.Feet[side].y + shift.y - step.Soles[side].y;
				first = std::min(first, glm::dot(step.Soles[side], source.Way));
				last = std::max(last, glm::dot(step.Soles[side], source.Way));
				source.Besides[side] += glm::dot(step.Soles[side], source.Across) * share;
			}
			source.Centers[side] = 0.5f * (first + last);
		}

		// Who made the walk kept the feet from each other: they are no wider than that, and hardly wider than long.
		float apart = std::numeric_limits<float>::max();
		for (const Step& step : source.Steps)
			apart = std::min(apart, glm::dot(step.Feet[0] - step.Feet[1], source.Across));
		const float length = 0.5f * (source.Soles[0].Ball + source.Soles[0].Heel + source.Soles[1].Ball + source.Soles[1].Heel);
		source.LeastApart = std::max(c_LeastApart * source.GetLegLength(), std::min(c_OfWalkApart * apart, length));
		if (!std::isfinite(source.LeastApart + source.Centers[0] + source.Centers[1]))
		{
			outError = "its feet move out of all bounds";
			return false;
		}
		return true;
	}

	float ClipDerivation::FindFlat(const AnimationClip& clip, const Source& source, size_t side) const
	{
		const FootPhase lands = side == 0 ? FootPhase::LeftFootDown : FootPhase::RightFootDown;
		const FootPhase other = side == 0 ? FootPhase::RightFootDown : FootPhase::LeftFootDown;
		const std::vector<ClipFootMark>& marks = source.Facts.Feet;
		const auto landed = std::find_if(marks.begin(), marks.end(), [lands](const ClipFootMark& mark) { return mark.Phase == lands; });
		if (landed == marks.end())
			return 0.0f;
		float until = source.Duration;
		for (const ClipFootMark& mark : marks)
		{
			if (mark.Phase == other)
				until = std::min(until, mark.Time > landed->Time ? mark.Time - landed->Time : mark.Time - landed->Time + source.Duration);
		}
		constexpr size_t c_Moments = 24;
		const JointIndex foot = source.Legs[side].Foot;
		const float interval = until * 0.7f / static_cast<float>(c_Moments);
		std::vector<glm::quat> rotations;
		ModelPose pose;
		for (size_t moment = 0; moment <= c_Moments; moment++)
		{
			Pose(clip, source.Binding, std::fmod(landed->Time + until * 0.2f + interval * static_cast<float>(moment), source.Duration), pose);
			rotations.push_back(pose.Rotations[foot]);
		}
		// Over a quarter of that time, so that no single key decides.
		constexpr size_t c_Reach = c_Moments / 8;
		size_t best = c_Moments / 2;
		float least = std::numeric_limits<float>::max();
		for (size_t moment = c_Reach; moment + c_Reach <= c_Moments; moment++)
		{
			float turned = 0.0f;
			for (size_t step = moment - c_Reach; step < moment + c_Reach; step++)
				turned += 1.0f - std::abs(glm::dot(rotations[step], rotations[step + 1]));
			// One that turns evenly is flat halfway.
			turned = (turned + 1.0e-6f) * (1.0f + std::abs(static_cast<float>(moment) / static_cast<float>(c_Moments) - 0.5f));
			if (turned < least)
			{
				least = turned;
				best = moment;
			}
		}
		return std::fmod(landed->Time + until * 0.2f + interval * static_cast<float>(best), source.Duration);
	}

	ClipDerivation::Paths ClipDerivation::Plan(const Source& source, const ClipDraftSettings& settings)
	{
		Paths paths;
		paths.From = &source;
		paths.Moved = TurnAbout(c_Up, settings.Turn) * source.Way * settings.Stride;
		paths.Lift = std::sqrt(std::min(settings.Stride, 1.0f));
		paths.Uneven = std::max(std::cos(glm::radians(settings.Turn)), 0.0f);
		const glm::quat stance = TurnAbout(c_Up, settings.HipTurn * std::sin(glm::radians(settings.Turn)));
		for (size_t side = 0; side < 2; side++)
		{
			glm::vec3 home = source.Way * source.Centers[side] + source.Across * source.Besides[side] - source.Middle;
			home.y = 0.0f;
			paths.Homes[side] = stance * home;
		}
		float nearest = std::numeric_limits<float>::max(); // Below 0 the legs cross
		for (const Step& step : source.Steps)
			nearest = std::min(nearest, glm::dot(paths.Place(step, 0) - paths.Place(step, 1), source.Across));
		if (const float missing = source.LeastApart - nearest; missing > 0.0f)
		{
			paths.Homes[0] += 0.5f * missing * source.Across;
			paths.Homes[1] -= 0.5f * missing * source.Across;
		}

		const float sideways = std::sin(glm::radians(settings.Turn));
		paths.Ahead = std::cos(glm::radians(settings.Turn));
		paths.Toes = TurnAbout(c_Up, settings.HipTurn * sideways * c_KneeShare);
		paths.Body = AnimationMath::Normalize(TurnAbout(glm::cross(c_Up, TurnAbout(c_Up, settings.Turn) * source.Way), c_LeanDegrees * std::abs(sideways))
			* TurnAbout(c_Up, settings.HipTurn * sideways * c_BodyShare));
		for (const Step& step : source.Steps)
		{
			for (size_t side = 0; side < 2; side++)
			{
				const glm::vec3 leg = step.Pelvis + paths.Body * (step.Hips[side] - step.Pelvis) - paths.PlaceAnkle(step, side);
				const float away = leg.x * leg.x + leg.z * leg.z;
				const float length = source.Reach * source.Lengths[side];
				if (away >= length * length)
					return paths;
				paths.Sink = std::max(paths.Sink, leg.y - std::sqrt(length * length - away));
			}
		}
		paths.Reaches = paths.Sink <= c_LargestSink * source.GetLegLength();
		return paths;
	}

	float ClipDerivation::FindUsualStride(const AnimationClip& clip, const ClipDraftSettings& settings, const std::function<bool()>& isCancelled) const
	{
		constexpr int c_Shortest = 30; // Hundredths
		const int usual = static_cast<int>(std::lround(ClipDraftSettings::GetUsualStride(settings.Turn) * 100.0f));
		Source source;
		std::string error;
		if (!Read(clip, isCancelled, source, error))
			return static_cast<float>(usual) / 100.0f;
		for (int stride = usual; stride > c_Shortest; stride--)
		{
			ClipDraftSettings tried = settings;
			tried.Stride = static_cast<float>(stride) / 100.0f;
			const Paths paths = Plan(source, tried);
			const bool isEasy = paths.Reaches && std::all_of(source.Steps.begin(), source.Steps.end(), [&](const Step& step)
			{
				const auto reaches = [&](size_t side) { return std::abs(glm::dot(paths.Place(step, side) - source.HipPlaces[side], source.Across)) <= c_WidestStep * source.Lengths[side]; };
				return reaches(0) && reaches(1);
			});
			if (isEasy)
				return tried.Stride;
		}
		return static_cast<float>(c_Shortest) / 100.0f;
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
		Source source;
		if (std::string reason; !Read(clip, isCancelled, source, reason))
			return fail(std::move(reason));
		const Paths paths = Plan(source, settings);
		if (!paths.Reaches)
			return fail(c_OutOfReach);
		const std::array<Leg, 2>& legs = source.Legs;
		const std::vector<float>& times = source.Times;
		const JointIndex pelvis = source.Pelvis;
		const JointIndex root = m_Skeleton.GetRootMotionJoint();
		const bool travels = source.Travel != glm::vec3(0.0f);
		const size_t joints = m_Skeleton.GetJointCount();

		const float sideways = std::sin(glm::radians(settings.Turn)); // 1: to the left
		const float ahead = paths.Ahead;
		const float stance = settings.HipTurn * sideways;
		const float sink = paths.Sink;
		const glm::quat turn = TurnAbout(c_Up, settings.Turn);
		const glm::quat& body = paths.Body;
		const glm::quat& toes = paths.Toes;
		const glm::quat aside = TurnAbout(c_Up, stance * c_BodyShare);
		const glm::quat lean = AnimationMath::Normalize(body * glm::conjugate(aside));
		const glm::quat upright = AnimationMath::Normalize(lean * glm::conjugate(aside) * glm::conjugate(lean)); // The upper body looks where the walk does
		const float arms = glm::mix(ahead >= 0.0f ? 1.0f : c_ArmsBackwards, c_ArmsSideways, std::abs(sideways));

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
		// What else hangs from the pelvis than the legs.
		const auto isUpright = [&](JointIndex joint)
		{
			return m_Skeleton.GetParent(joint) == pelvis && !IsAbove(joint, legs[0].Thigh) && !IsAbove(joint, legs[1].Thigh) && parts[joint] != Part::LeftToes && parts[joint] != Part::RightToes;
		};
		BakedTracks tracks(m_Skeleton);
		for (size_t channel = 0; channel < source.Binding.ChannelJoints.size(); channel++)
		{
			if (const JointIndex joint = source.Binding.ChannelJoints[channel]; joint != c_NoJoint)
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

		ModelPose pose;
		ModelPose draft;
		draft.Local.resize(joints);
		draft.Transforms.resize(joints);
		draft.Rotations.resize(joints);
		for (size_t index = 0; index < times.size(); index++)
		{
			if (isCancelled && isCancelled())
				return std::nullopt;
			Pose(clip, source.Binding, times[index], pose);
			const Step& step = source.Steps[index];
			const float passed = times[index] / source.Duration;
			const glm::vec3 carried = turn * source.Travel * (settings.Stride * passed);

			// Where joints go, in model space. The others follow their parents.
			std::vector<std::pair<JointIndex, glm::vec3>> positions;
			std::vector<std::pair<JointIndex, glm::quat>> rotations;
			rotations.emplace_back(pelvis, body * pose.Rotations[pelvis]);
			std::array<glm::vec3, 2> feet {};
			for (size_t side = 0; side < 2; side++)
			{
				feet[side] = paths.PlaceAnkle(step, side) + carried;
				const glm::quat& flat = source.Standing[side].Rotations[legs[side].Foot];
				const glm::quat rolled = step.FootRotations[side] * glm::conjugate(flat);
				const glm::quat tilted = rolled * glm::conjugate(glm::angleAxis(step.Pitches[side], source.Across)); // What it does besides
				const glm::quat roll = AnimationMath::Slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), tilted, std::abs(ahead)) * glm::angleAxis(paths.GetPitch(step, side), source.Across);
				rotations.emplace_back(legs[side].Foot, toes * roll * flat);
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
					const glm::quat mean = AnimationMath::Normalize(source.Means[joint]);
					local.Rotation = AnimationMath::Slerp(mean, local.Rotation, arms);
				}
				else if (parts[joint] != Part::Other)
				{
					local.Rotation = AnimationMath::Slerp(source.Standing[parts[joint] == Part::LeftToes ? 0 : 1].Local[joint].Rotation, local.Rotation, std::max(ahead, 0.0f));
				}

				glm::vec3 position = glm::vec3(frame * glm::vec4(local.Translation, 1.0f));
				bool placed = false;
				if (joint == root && travels)
				{
					position += carried - source.Travel * passed;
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
					const glm::vec3 hinge = pose.Rotations[leg.Thigh] * source.Hinges[side];
					const float upper = glm::length(thigh);
					const float lower = glm::length(shin);
					const glm::vec3 whole = feet[side] - position;
					const glm::vec3 axis = Direct(whole, -c_Up);
					const float least = std::abs(upper - lower) + 1.0e-3f * (upper + lower);
					const float length = std::clamp(glm::length(whole), least, c_FullReach * (upper + lower));
					const glm::vec3 bend = Direct(Across(toes * source.Bends[side], axis), source.Way);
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
				else if (stance != 0.0f && isUpright(joint))
					local.Rotation = AnimationMath::Normalize(glm::conjugate(parentRotation) * upright * parentRotation * local.Rotation);
				draft.Transforms[joint] = frame * AnimationMath::ToMatrix(local);
				draft.Rotations[joint] = AnimationMath::Normalize(parentRotation * local.Rotation);
			}
			tracks.Add(draft.Local);
		}
		return tracks.Take(times);
	}

}
