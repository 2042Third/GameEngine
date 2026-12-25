#include "stpch.h"
#include "Strata/Animation/BakedTracks.h"

#include "Strata/Animation/Skeleton.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr float c_LongestStep = 1.0f / 30.0f;
		constexpr float c_StepLead = 0.001f;      // How long before a step the value before it is sampled
		constexpr float c_ShortestStep = 0.0002f; // Closer keys of different channels are one

	}

	BakedTracks::BakedTracks(const Skeleton& skeleton)
		: m_Skeleton(skeleton), m_Tracks(skeleton.GetJointCount())
	{
	}

	std::vector<float> BakedTracks::CollectTimes(const AnimationClip& clip, const Skeleton& skeleton)
	{
		// Every joint can get a key per sample.
		const uint64_t limit = AnimationClip::c_MaxKeys / (static_cast<uint64_t>(skeleton.GetJointCount()) * c_Paths);
		std::vector<float> keys = { 0.0f };
		for (const AnimationChannel& channel : clip.GetChannels())
		{
			for (float time : clip.GetTimes(channel))
			{
				if (channel.Interpolation == AnimationInterpolation::Step && time > c_StepLead)
					keys.push_back(time - c_StepLead);
				keys.push_back(time);
			}
		}
		std::sort(keys.begin(), keys.end());
		std::vector<float> times = { 0.0f };
		for (float key : keys)
		{
			// The last key stays exactly where it is: it is the clip's length.
			if (key - times.back() < c_ShortestStep && key < clip.GetDuration())
				continue;
			const float start = times.back();
			// Compared as they are: a time of a damaged or strange file can be past what an integer holds.
			const float count = std::ceil((key - start) / c_LongestStep - 0.01f);
			if (!(static_cast<double>(times.size()) + static_cast<double>(count) <= static_cast<double>(limit)))
				return {};
			const auto parts = static_cast<uint32_t>(count);
			for (uint32_t part = 1; part < parts; part++)
				times.push_back(start + (key - start) * static_cast<float>(part) / static_cast<float>(parts));
			if (key > times.back())
				times.push_back(key);
		}
		return times;
	}

	void BakedTracks::Add(std::span<const JointPose> pose)
	{
		for (size_t joint = 0; joint < m_Tracks.size(); joint++)
		{
			const JointPose& rest = m_Skeleton.GetRestPose()[joint];
			const glm::vec3& translation = pose[joint].Translation;
			const glm::vec3& scale = pose[joint].Scale;
			glm::quat rotation = pose[joint].Rotation;
			std::array<Track, c_Paths>& track = m_Tracks[joint];
			// Keys stay on one side of the sphere, for readers that interpolate them as numbers.
			if (std::vector<float>& values = track[1].Values; !values.empty()
				&& glm::dot(rotation, glm::quat(values[values.size() - 1], values[values.size() - 4], values[values.size() - 3], values[values.size() - 2])) < 0.0f)
				rotation = -rotation;
			track[0].Values.insert(track[0].Values.end(), { translation.x, translation.y, translation.z });
			track[1].Values.insert(track[1].Values.end(), { rotation.x, rotation.y, rotation.z, rotation.w });
			track[2].Values.insert(track[2].Values.end(), { scale.x, scale.y, scale.z });
			track[0].Moves = track[0].Moves || glm::length(translation - rest.Translation) > 1.0e-5f * std::max(1.0f, glm::length(rest.Translation));
			track[1].Moves = track[1].Moves || std::abs(glm::dot(rotation, rest.Rotation)) < 1.0f - 1.0e-6f;
		}
	}

	std::vector<AnimationChannelData> BakedTracks::Take(const std::vector<float>& times)
	{
		std::vector<AnimationChannelData> channels;
		for (size_t joint = 0; joint < m_Tracks.size(); joint++)
		{
			for (size_t path = 0; path < c_Paths; path++)
			{
				Track& track = m_Tracks[joint][path];
				if (!track.Moves)
					continue;
				AnimationChannelData channel;
				channel.Target = m_Skeleton.GetJointName(static_cast<JointIndex>(joint));
				channel.Path = static_cast<AnimationPath>(path);
				channel.Times = times;
				channel.Values = std::move(track.Values);
				channels.push_back(std::move(channel));
			}
		}
		return channels;
	}

}
