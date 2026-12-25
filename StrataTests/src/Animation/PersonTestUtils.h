#pragma once

#include "Animation/WalkerTestUtils.h"

#include "Strata/Animation/IK/TwoBoneIK.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace Strata::Tests
{

	struct PersonOptions
	{
		bool Detached = false; // The feet hang from the root, as rigs with leg controls are exported, and joints aim the knees
		bool Twisted = false;  // Helper joints in the thighs and the shins, and between the hips and the thighs
		float Apart = 0.1f;    // From the middle to each foot
		float Crouch = 0.0f;   // How much deeper the hips are while it walks
		float HeelKick = 0.0f; // Radians the swinging foot points down behind it. Above 0 the feet roll on their soles, from heel to ball
		bool Numbered = false; // Its joints are called Bone.000 and so on, and only Find knows them by what they are
		std::string Left = ".L";
		std::string Right = ".R";
	};

	// How far a foot of a walk that rolls on its soles points down (radians), and where its ankle is then from where it is flat.
	struct FootRoll
	{
		float Pitch = 0.0f;
		glm::vec3 Shift = glm::vec3(0.0f);
	};
	inline constexpr float c_AnkleHeight = 0.08f;
	inline constexpr float c_BallAhead = 0.12f; // Of the ankle
	inline constexpr float c_HeelBehind = 0.05f;
	inline FootRoll GetFootRoll(const GaitOptions& gait, float time, bool isLeft, float heelKick)
	{
		constexpr float c_Landing = -0.3f;
		constexpr float c_Leaving = 0.6f;
		const float phase = time / gait.Duration * static_cast<float>(gait.Strides) - gait.Start - (isLeft ? 0.0f : gait.Apart);
		const float through = phase - std::floor(phase);
		const auto ease = [](float from, float to, float share)
		{
			const float bounded = std::clamp(share, 0.0f, 1.0f);
			return from + (to - from) * bounded * bounded * (3.0f - 2.0f * bounded);
		};
		FootRoll roll;
		if (through < gait.Down)
			roll.Pitch = through < 0.5f * gait.Down ? ease(c_Landing, 0.0f, 4.0f * through / gait.Down) : ease(0.0f, c_Leaving, (through / gait.Down - 0.6f) / 0.4f);
		else if (const float swing = (through - gait.Down) / (1.0f - gait.Down); swing < 0.3f)
			roll.Pitch = ease(c_Leaving, heelKick, swing / 0.3f);
		else
			roll.Pitch = ease(heelKick, c_Landing, (swing - 0.3f) / 0.7f);
		// The end it stands on stays where it is.
		const float pitch = std::min(roll.Pitch, c_Leaving);
		const float end = pitch > 0.0f ? c_BallAhead : -c_HeelBehind;
		roll.Shift = glm::vec3(0.0f, c_AnkleHeight * (std::cos(pitch) - 1.0f) + end * std::sin(pitch), end * (1.0f - std::cos(pitch)) + c_AnkleHeight * std::sin(pitch));
		return roll;
	}

	// A figure 1.8 units tall with two whole legs, facing +z. Its bones' axes point any way, as exported ones do.
	struct Person
	{
		PersonOptions Options;
		std::vector<std::string> Names;
		std::vector<JointIndex> Parents;
		std::vector<glm::mat4> Bind;
		Ref<Skeleton> Rig;

		explicit Person(const PersonOptions& options = {})
			: Options(options)
		{
			Add("Root", "", { 0, 0, 0 });
			Add("Hips", "Root", { 0, 1, 0 });
			Add("Spine", "Hips", { 0, 1.3f, 0 });
			Add("Head", "Spine", { 0, 1.8f, 0 });
			for (const bool left : { true, false })
			{
				const std::string side = left ? options.Left : options.Right;
				const float x = left ? options.Apart : -options.Apart;
				if (options.Twisted)
					Add("Hip" + side, "Hips", { 0.3f * x, 1.02f, 0 });
				Add("Thigh" + side, options.Twisted ? "Hip" + side : "Hips", { x, 0.95f, 0 });
				if (options.Twisted)
					Add("ThighTwist" + side, "Thigh" + side, { x, 0.72f, 0.02f });
				Add("Shin" + side, options.Twisted ? "ThighTwist" + side : "Thigh" + side, { x, 0.5f, 0.04f });
				if (options.Twisted)
					Add("ShinTwist" + side, "Shin" + side, { x, 0.29f, 0.02f });
				Add("Foot" + side, options.Detached ? "Root" : options.Twisted ? "ShinTwist" + side : "Shin" + side, { x, c_AnkleHeight, 0 });
				Add("Toes" + side, "Foot" + side, { x, 0.02f, c_BallAhead });
				if (options.Detached)
					Add("Aim" + side, "Root", { x, 0.5f, 0.8f });
				Add("Arm" + side, "Spine", { left ? 0.2f : -0.2f, 1.45f, 0 });
				Add("Hand" + side, "Arm" + side, { left ? 0.25f : -0.25f, 0.9f, 0.05f });
			}
			std::string error;
			std::vector<std::string> names;
			for (size_t joint = 0; joint < Names.size(); joint++)
				names.push_back(GetJointName(joint));
			Rig = Skeleton::Create(std::move(names), Parents, GetLocal(Bind), c_NoJoint, &error);
			REQUIRE_MESSAGE(Rig, error);
		}

		void Add(const std::string& name, const std::string& parent, const glm::vec3& position)
		{
			const float roll = parent.empty() ? 0.0f : static_cast<float>(Names.size()) * 0.7f;
			Parents.push_back(parent.empty() ? c_NoJoint : Find(parent));
			Names.push_back(name);
			Bind.push_back(glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(glm::angleAxis(roll, glm::normalize(glm::vec3(0.3f, 1.0f, roll)))));
		}

		std::string GetJointName(size_t joint) const
		{
			return Options.Numbered ? fmt::format("Bone.{:03}", joint) : Names[joint];
		}

		JointIndex Find(const std::string& name) const
		{
			const auto found = std::find(Names.begin(), Names.end(), name);
			REQUIRE_MESSAGE(found != Names.end(), name);
			return static_cast<JointIndex>(found - Names.begin());
		}

		std::vector<JointPose> GetLocal(const std::vector<glm::mat4>& model) const
		{
			std::vector<JointPose> local(model.size());
			for (size_t joint = 0; joint < model.size(); joint++)
			{
				const glm::mat4 transform = Parents[joint] == c_NoJoint ? model[joint] : glm::inverse(model[Parents[joint]]) * model[joint];
				local[joint].Translation = glm::vec3(transform[3]);
				local[joint].Rotation = AnimationMath::Normalize(glm::quat_cast(glm::mat3(transform)));
			}
			return local;
		}

		// The figure at a moment of its walk, the joints in model space.
		std::vector<glm::mat4> PoseWalk(const GaitOptions& gait, float time) const
		{
			std::vector<glm::mat4> model = Bind;
			// Turns a joint and everything below it about a point.
			const auto turn = [&](JointIndex top, const glm::vec3& pivot, const glm::quat& rotation)
			{
				const glm::mat4 change = glm::translate(glm::mat4(1.0f), pivot) * glm::mat4_cast(rotation) * glm::translate(glm::mat4(1.0f), -pivot);
				for (size_t joint = top; joint < model.size(); joint++)
				{
					JointIndex above = static_cast<JointIndex>(joint);
					while (above != c_NoJoint && above != top)
						above = Parents[above];
					if (above == top)
						model[joint] = change * model[joint];
				}
			};
			const auto shift = [&](JointIndex joint, const glm::vec3& position)
			{
				const glm::vec3 moved = position - glm::vec3(model[joint][3]);
				for (size_t other = joint; other < model.size(); other++)
				{
					JointIndex above = static_cast<JointIndex>(other);
					while (above != c_NoJoint && above != joint)
						above = Parents[above];
					if (above == joint)
						model[other] = glm::translate(glm::mat4(1.0f), moved) * model[other];
				}
			};
			const glm::vec3 travel = gait.Travels ? glm::vec3(gait.Velocity.x, 0.0f, gait.Velocity.y) * time : glm::vec3(0.0f);
			const float phase = time / gait.Duration * static_cast<float>(gait.Strides) * 6.2831853f;
			shift(0, travel);
			shift(1, travel + glm::vec3(0.0f, 0.93f - Options.Crouch + 0.015f * std::sin(2.0f * phase), 0.0f));
			for (const bool left : { true, false })
			{
				const std::string side = left ? Options.Left : Options.Right;
				const FootRoll rolling = Options.HeelKick > 0.0f ? GetFootRoll(gait, time, left, Options.HeelKick) : FootRoll { .Pitch = -0.5f * GetGaitOffset(gait, time, left).z };
				const glm::vec3 target = travel + glm::vec3(left ? Options.Apart : -Options.Apart, c_AnkleHeight, 0.0f) + GetGaitOffset(gait, time, left) + rolling.Shift;
				const JointIndex thigh = Find("Thigh" + side);
				const JointIndex shin = Find("Shin" + side);
				const JointIndex foot = Find("Foot" + side);
				const float upper = glm::length(glm::vec3(Bind[shin][3] - Bind[thigh][3]));
				const float lower = glm::length(glm::vec3(Bind[foot][3] - Bind[shin][3]));
				const glm::vec3 hip = model[thigh][3];
				const glm::vec3 whole = target - hip;
				const float length = glm::length(whole);
				REQUIRE(length < upper + lower);
				const float cosine = (upper * upper + length * length - lower * lower) / (2.0f * upper * length);
				const glm::vec3 axis = whole / length;
				const glm::vec3 forward = glm::normalize(glm::vec3(0, 0, 1) - axis * axis.z);
				const glm::vec3 knee = hip + (axis * cosine + forward * std::sqrt(1.0f - cosine * cosine)) * upper;
				turn(thigh, hip, TwoBoneIK::RotationBetween(glm::normalize(glm::vec3(model[shin][3]) - hip), glm::normalize(knee - hip)));
				const glm::vec3 bound = glm::vec3(Bind[foot][3] - Bind[shin][3]); // Where the shin's end is while the foot is elsewhere
				const glm::vec3 end = glm::mat3(model[shin]) * (glm::transpose(glm::mat3(Bind[shin])) * bound);
				turn(shin, knee, TwoBoneIK::RotationBetween(glm::normalize(end), glm::normalize(target - knee)));
				// The heel lands first and leaves the ground first.
				const glm::quat roll = glm::angleAxis(rolling.Pitch, glm::vec3(1, 0, 0));
				shift(foot, target);
				const glm::quat turned = AnimationMath::Normalize(roll * glm::quat_cast(glm::mat3(Bind[foot])) * glm::conjugate(glm::quat_cast(glm::mat3(model[foot]))));
				turn(foot, target, turned);
				if (Options.Detached)
					shift(Find("Aim" + side), knee + forward * 0.8f);
				turn(Find("Arm" + side), model[Find("Arm" + side)][3], glm::angleAxis((left ? 0.5f : -0.5f) * std::sin(phase), glm::vec3(1, 0, 0)));
			}
			return model;
		}

		Ref<AnimationClip> CreateWalk(const GaitOptions& gait) const
		{
			const int keys = static_cast<int>(std::lround(gait.Duration * gait.KeysPerSecond));
			std::vector<float> times;
			std::vector<std::vector<float>> moves(Names.size());
			std::vector<std::vector<float>> turns(Names.size());
			for (int key = 0; key <= keys; key++)
			{
				times.push_back(gait.Duration * static_cast<float>(key) / static_cast<float>(keys));
				const std::vector<JointPose> local = GetLocal(PoseWalk(gait, times.back()));
				for (size_t joint = 0; joint < local.size(); joint++)
				{
					const glm::vec3& move = local[joint].Translation;
					const glm::quat& turn = local[joint].Rotation;
					moves[joint].insert(moves[joint].end(), { move.x, move.y, move.z });
					turns[joint].insert(turns[joint].end(), { turn.x, turn.y, turn.z, turn.w });
				}
			}
			std::vector<AnimationChannelData> channels;
			for (size_t joint = 0; joint < Names.size(); joint++)
			{
				channels.push_back(MakeChannel(GetJointName(joint), AnimationPath::Translation, AnimationInterpolation::Linear, times, moves[joint]));
				channels.push_back(MakeChannel(GetJointName(joint), AnimationPath::Rotation, AnimationInterpolation::Linear, times, turns[joint]));
			}
			std::string error;
			Ref<AnimationClip> clip = AnimationClip::Create("Walk", std::move(channels), &error);
			REQUIRE_MESSAGE(clip, error);
			return clip;
		}

		// The ends of a foot's sole: the ball and the heel.
		std::array<glm::vec3, 2> GetSole(const std::vector<glm::mat4>& pose, bool left) const
		{
			const JointIndex foot = Find("Foot" + (left ? Options.Left : Options.Right));
			const glm::mat4 moved = pose[foot] * glm::inverse(Bind[foot]);
			const float x = Bind[foot][3].x;
			return { glm::vec3(moved * glm::vec4(x, 0.0f, c_BallAhead, 1.0f)), glm::vec3(moved * glm::vec4(x, 0.0f, -c_HeelBehind, 1.0f)) };
		}

		std::vector<glm::mat4> PoseClip(const AnimationClip& clip, float time) const
		{
			std::vector<JointPose> pose = Rig->GetRestPose();
			clip.Sample(clip.Bind(*Rig), time, pose);
			std::vector<glm::mat4> model(pose.size());
			Rig->ComputeModelTransforms(pose, model);
			return model;
		}
	};

	// A person's walk: 0.9 units a stride, half of it on each foot.
	inline GaitOptions CreateWalkOptions()
	{
		GaitOptions gait;
		gait.Velocity = glm::vec2(0.0f, 0.9f);
		gait.Lift = 0.1f;
		gait.KeysPerSecond = 30.0f;
		return gait;
	}

}
