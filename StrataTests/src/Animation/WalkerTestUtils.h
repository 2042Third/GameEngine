#pragma once

#include "Animation/AnimationTestUtils.h"
#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/Skeleton.h"

#include <doctest/doctest.h>
#include <glm/glm.hpp>

#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace Strata::Tests
{

	// The least that walks: a root that carries hips 1.8 units high, a head and two feet (leg length about 0.6).
	inline Ref<Skeleton> CreateWalkerSkeleton()
	{
		std::vector<JointPose> rest(5);
		rest[1].Translation = glm::vec3(0.0f, 1.0f, 0.0f);
		rest[2].Translation = glm::vec3(0.0f, 0.8f, 0.0f);
		rest[3].Translation = glm::vec3(0.2f, 0.1f, 0.0f);
		rest[4].Translation = glm::vec3(-0.2f, 0.1f, 0.0f);
		std::string error;
		Ref<Skeleton> skeleton = Skeleton::Create({ "Root", "Hips", "Head", "Foot.L", "Foot.R" }, { c_NoJoint, 0, 1, 0, 0 }, rest, c_NoJoint, &error);
		REQUIRE_MESSAGE(skeleton, error);
		return skeleton;
	}

	// A gait of that figure: each foot is down for `Down` of the stride, sliding back against Velocity, and swings forward
	// for the rest of it. The left foot lands at `Start` of the stride, the right one `Apart` of a stride later.
	struct GaitOptions
	{
		glm::vec2 Velocity = glm::vec2(0.0f, 1.0f); // x and z the character covers, in units per second
		float Duration = 1.0f;                      // Seconds of the clip
		int Strides = 1;                            // In the clip
		float Down = 0.6f;
		float Start = 0.1f;
		float Apart = 0.5f;
		float Lift = 0.2f;
		bool Skims = false;   // The swinging foot comes down to the ground halfway
		float Hops = 0.0f;    // For how much of the stride the planted foot comes off the ground, halfway through its stance
		int RightTurns = 1;   // How often the right foot goes through its gait in a stride
		bool Against = false; // The right foot goes the other way
		bool Travels = false; // The root moves over the ground by Velocity instead of staying on the spot
		float KeysPerSecond = 100.0f;
		float Cut = 1.0f;     // The part of the clip that is there: cut short, it does not loop
	};

	// Where a foot of the gait is from where it stands at rest.
	inline glm::vec3 GetGaitOffset(const GaitOptions& options, float time, bool isLeft)
	{
		const float stride = options.Duration / static_cast<float>(options.Strides * (isLeft ? 1 : options.RightTurns));
		const float phase = time / stride - options.Start - (isLeft ? 0.0f : options.Apart);
		const float through = phase - std::floor(phase); // 0 where the foot lands
		const glm::vec2 reach = options.Velocity * options.Down * stride * (options.Against && !isLeft ? -0.5f : 0.5f);
		float ahead = 1.0f - 2.0f * through / options.Down;
		float lift = 0.0f;
		if (through > options.Down)
		{
			const float swing = (through - options.Down) / (1.0f - options.Down);
			ahead = 2.0f * swing - 1.0f;
			lift = options.Lift * std::abs(std::sin(swing * (options.Skims ? 2.0f : 1.0f) * 3.14159265f));
		}
		else if (std::abs(through - options.Down * 0.5f) < options.Hops * 0.5f)
		{
			lift = options.Lift;
		}
		return glm::vec3(reach.x * ahead, lift, reach.y * ahead);
	}

	inline Ref<AnimationClip> CreateGaitClip(const GaitOptions& options = {}, std::string name = "Gait")
	{
		const int keys = static_cast<int>(std::lround(options.Duration * options.KeysPerSecond));
		std::vector<float> times;
		std::vector<float> left;
		std::vector<float> right;
		std::vector<float> root;
		for (int key = 0; key <= keys; key++)
		{
			const float time = options.Duration * static_cast<float>(key) / static_cast<float>(keys);
			times.push_back(time);
			const glm::vec2 travel = options.Travels ? options.Velocity * time : glm::vec2(0.0f);
			root.insert(root.end(), { travel.x, 0.0f, travel.y });
			for (const bool isLeft : { true, false })
			{
				const glm::vec3 position = glm::vec3(isLeft ? 0.2f : -0.2f, 0.1f, 0.0f) + GetGaitOffset(options, time, isLeft);
				std::vector<float>& values = isLeft ? left : right;
				values.insert(values.end(), { position.x, position.y, position.z });
			}
		}
		std::vector<AnimationChannelData> channels;
		channels.push_back(MakeChannel("Foot.L", AnimationPath::Translation, AnimationInterpolation::Linear, times, left));
		channels.push_back(MakeChannel("Foot.R", AnimationPath::Translation, AnimationInterpolation::Linear, times, right));
		channels.push_back(MakeChannel("Root", AnimationPath::Translation, AnimationInterpolation::Linear, times, root));
		std::string error;
		Ref<AnimationClip> clip = AnimationClip::Create(std::move(name), std::move(channels), &error);
		REQUIRE_MESSAGE(clip, error);
		return clip;
	}

}
