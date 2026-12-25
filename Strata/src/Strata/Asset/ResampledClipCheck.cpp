#include "stpch.h"
#include "Strata/Asset/ResampledClipCheck.h"

#if ST_WITH_ANIMATION

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationTypes.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Core/StringUtils.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <optional>
#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		constexpr std::string_view c_BlenderGenerator = "Khronos glTF Blender I/O";
		constexpr uint32_t c_FewestFrames = 6;     // Of a clip that tells something
		constexpr float c_ClosedGap = 1.0e-4f;     // Half radians, over all joints: the end is the start
		constexpr float c_LargestGap = 0.3f;       // And beyond this the clip is no loop
		constexpr float c_LeastPart = 0.1f;        // Of a frame's motion that a cut loop lacks
		constexpr float c_LargestPart = 0.9f;
		constexpr float c_LargestResidual = 0.5f;  // Of the gap that the motion around it does not explain
		constexpr size_t c_FewestCuts = 2;

		// How a clip meets its start again.
		struct Seam
		{
			uint32_t Frames = 0;
			float Gap = 0.0f;      // Between the first and the last pose
			float Part = 0.0f;     // Of the frame's motion there that would close it
			float Residual = 0.0f; // What that motion leaves of the gap (0 to 1)

			bool IsClosed() const { return Gap <= c_ClosedGap; }
			bool IsExplained() const { return Residual <= c_LargestResidual; }
			bool IsCut() const { return IsExplained() && Part >= c_LeastPart && Part <= c_LargestPart; }
		};

		// Of rotations, which exporters leave at the same scale for every model. Nothing for a clip that is no loop or too short.
		std::optional<Seam> MeasureSeam(const AnimationClip& clip, const Skeleton& skeleton, uint32_t rate)
		{
			const float frames = clip.GetDuration() * static_cast<float>(rate);
			if (std::abs(frames - std::round(frames)) > 0.02f || frames < static_cast<float>(c_FewestFrames))
				return std::nullopt;
			const float frame = 1.0f / static_cast<float>(rate);
			const AnimationClipBinding binding = clip.Bind(skeleton);
			const auto sample = [&](float time)
			{
				std::vector<JointPose> pose = skeleton.GetRestPose();
				clip.Sample(binding, time, pose);
				return pose;
			};
			const std::vector<JointPose> first = sample(0.0f);
			const std::vector<JointPose> second = sample(frame);
			const std::vector<JointPose> before = sample(clip.GetDuration() - frame);
			const std::vector<JointPose> last = sample(clip.GetDuration());
			const auto toVector = [](const glm::quat& rotation, const glm::quat& beside)
			{
				const glm::vec4 vector(rotation.x, rotation.y, rotation.z, rotation.w);
				return glm::dot(rotation, beside) < 0.0f ? -vector : vector;
			};
			std::vector<std::pair<glm::vec4, glm::vec4>> joints; // The gap and a frame's motion around it
			double gaps = 0.0;
			double motions = 0.0;
			double shared = 0.0;
			for (size_t joint = 0; joint < last.size(); joint++)
			{
				const glm::vec4 end = toVector(last[joint].Rotation, last[joint].Rotation);
				const glm::vec4 start = toVector(first[joint].Rotation, last[joint].Rotation);
				const glm::vec4 motion = 0.5f * ((end - toVector(before[joint].Rotation, last[joint].Rotation)) + (toVector(second[joint].Rotation, last[joint].Rotation) - start));
				const glm::vec4 gap = start - end;
				joints.emplace_back(gap, motion);
				gaps += glm::dot(gap, gap);
				motions += glm::dot(motion, motion);
				shared += glm::dot(gap, motion);
			}
			Seam seam;
			seam.Frames = static_cast<uint32_t>(std::lround(frames));
			seam.Gap = static_cast<float>(std::sqrt(gaps));
			if (!std::isfinite(seam.Gap) || seam.Gap > c_LargestGap)
				return std::nullopt;
			// A clip that stands still says nothing.
			if (!(motions > 1.0e-6))
				return std::nullopt;
			if (seam.IsClosed())
				return seam;
			seam.Part = static_cast<float>(shared / motions);
			double left = 0.0;
			for (const auto& [gap, motion] : joints)
			{
				const glm::vec4 rest = gap - seam.Part * motion;
				left += glm::dot(rest, rest);
			}
			seam.Residual = static_cast<float>(left / gaps);
			return seam;
		}

		// Whether a clip's name says that it walks or runs.
		bool IsGait(const std::string& name)
		{
			const std::string lower = StringUtils::ToLower(name);
			return lower.find("walk") != std::string::npos || lower.find("run") != std::string::npos;
		}

		// The rate the file was exported at, of those whose clips a cut shows in: 0 for none.
		uint32_t FindRate(std::span<const ResampledClipCheck::ModelClip> clips)
		{
			std::vector<uint32_t> rates;
			for (const ResampledClipCheck::ModelClip& clip : clips)
			{
				if (const float rate = clip.Clip->EstimateFrameRate(); rate > 0.0f)
					rates.push_back(static_cast<uint32_t>(std::lround(rate)));
			}
			if (rates.empty())
				return 0;
			std::sort(rates.begin(), rates.end());
			const uint32_t middle = rates[rates.size() / 2];
			return middle == 24 || middle == 25 || middle == 30 ? middle : 0;
		}

	}

	std::string ResampledClipCheck::Run(const Skeleton& skeleton, std::span<const ModelClip> clips, std::string_view generator)
	{
		if (!generator.starts_with(c_BlenderGenerator))
			return {};
		const uint32_t rate = FindRate(clips);
		if (rate == 0)
			return {};
		// What clips are made at, mostly: 30, and what came into a scene of 30 was made at 24. A clip keeps its length, and closes, where
		// both have a frame at its end: every 4 frames of 24, for 30.
		const uint32_t source = rate == 30 ? 24 : 30;
		const uint32_t period = rate / std::gcd(rate, source);
		std::vector<std::pair<float, std::string>> cut; // How far each misses its start, and its name
		size_t open = 0; // Loops that do not close and would by the motion there
		for (const ModelClip& clip : clips)
		{
			const std::optional<Seam> seam = MeasureSeam(*clip.Clip, skeleton, rate);
			if (!seam)
				continue;
			if (seam->IsClosed())
			{
				if (seam->Frames % period != 0)
					return {}; // A clip that lost a part of a frame would not close here
				continue;
			}
			open += seam->IsExplained() ? 1 : 0;
			if (seam->IsCut())
				cut.emplace_back(seam->Gap, clip.Name);
		}
		if (cut.size() < c_FewestCuts || cut.size() * 2 < open)
			return {};
		// Where it shows first: in what loops all the time, then by how far each clip jumps.
		std::stable_sort(cut.begin(), cut.end(), [](const auto& a, const auto& b)
		{
			const bool gait = IsGait(a.second);
			return gait != IsGait(b.second) ? gait : a.first > b.first;
		});
		constexpr size_t c_Named = 3;
		std::string names;
		for (size_t index = 0; index < std::min(cut.size(), c_Named); index++)
			names += (index == 0 ? "'" : index + 1 == cut.size() ? " and '" : ", '") + cut[index].second + "'";
		if (cut.size() > c_Named)
			names += fmt::format(" and {} more", cut.size() - c_Named);
		return fmt::format("The clips {} end a part of a frame early, so they hitch where they loop: they look made at {} frames a second, and Blender cut them to the {} of its "
			"scene. In Blender set Frame Rate to {} (Output properties, Format) in a new scene, import the original file there and export again", names, source, rate, source);
	}

}

#endif
