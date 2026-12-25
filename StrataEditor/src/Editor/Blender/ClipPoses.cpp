#include "Editor/Blender/ClipPoses.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/Skeleton.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <vector>

namespace Strata
{

	namespace
	{

		// Samples a clip on a skeleton, in the units of the model's file.
		class Sampler
		{
		public:
			Sampler(const ClipPoses::Source& source, const Skeleton& skeleton, float skeletonScale)
				: m_Clip(source.Clip), m_Scale(source.Scale), m_Binding(source.Clip.Bind(skeleton)), m_Rest(skeleton.GetRestPose())
			{
				// Joints without a channel keep the rest pose: brought to the clip's scale, so that one division serves both.
				for (JointPose& joint : m_Rest)
					joint.Translation *= m_Scale / skeletonScale;
			}

			const std::vector<JointPose>& Sample(float time)
			{
				m_Pose = m_Rest;
				m_Clip.Sample(m_Binding, time, m_Pose);
				for (JointPose& joint : m_Pose)
					joint.Translation /= m_Scale;
				return m_Pose;
			}
		private:
			const AnimationClip& m_Clip;
			float m_Scale;
			AnimationClipBinding m_Binding;
			std::vector<JointPose> m_Rest;
			std::vector<JointPose> m_Pose;
		};

		std::vector<JointPose> GetRest(const Skeleton& skeleton, float scale)
		{
			std::vector<JointPose> rest = skeleton.GetRestPose();
			for (JointPose& joint : rest)
				joint.Translation /= scale;
			return rest;
		}

		// The largest extent of the joints' places, for tolerances that hold for a mouse and for a giant.
		float GetSize(const Skeleton& skeleton, std::span<const JointPose> pose, std::vector<glm::mat4>& places)
		{
			skeleton.ComputeModelTransforms(pose, places);
			glm::vec3 low(std::numeric_limits<float>::max());
			glm::vec3 high(std::numeric_limits<float>::lowest());
			for (const glm::mat4& place : places)
			{
				low = glm::min(low, glm::vec3(place[3]));
				high = glm::max(high, glm::vec3(place[3]));
			}
			const glm::vec3 extent = high - low;
			const float size = std::max({ extent.x, extent.y, extent.z });
			return size > 0.0f && std::isfinite(size) ? size : 1.0f;
		}

		float GetAngle(const glm::quat& first, const glm::quat& second)
		{
			// Of the vector part: the cosine says nothing about angles this small.
			const glm::quat turn = glm::inverse(first) * second;
			return glm::degrees(2.0f * std::atan2(glm::length(glm::vec3(turn.x, turn.y, turn.z)), std::abs(turn.w)));
		}

		nlohmann::json ToJson(const JointPose& joint)
		{
			return { { joint.Translation.x, joint.Translation.y, joint.Translation.z }, { joint.Rotation.x, joint.Rotation.y, joint.Rotation.z, joint.Rotation.w },
				{ joint.Scale.x, joint.Scale.y, joint.Scale.z } };
		}

		nlohmann::json ToJson(const Skeleton& skeleton, std::span<const JointPose> pose)
		{
			nlohmann::json joints = nlohmann::json::object();
			for (size_t joint = 0; joint < pose.size(); joint++)
				joints[skeleton.GetJointName(static_cast<JointIndex>(joint))] = ToJson(pose[joint]);
			return joints;
		}

		bool IsSamePose(std::span<const JointPose> first, std::span<const JointPose> second, float size)
		{
			for (size_t joint = 0; joint < first.size(); joint++)
			{
				if (glm::length(first[joint].Translation - second[joint].Translation) > size * 0.001f || GetAngle(first[joint].Rotation, second[joint].Rotation) > 0.5f)
					return false;
			}
			return true;
		}

	}

	namespace ClipPoses
	{

		Difference Compare(const Source& first, const Source& second, const Skeleton& skeleton, float skeletonScale, double rate)
		{
			Difference difference;
			difference.Seconds = std::abs(first.Clip.GetDuration() - second.Clip.GetDuration());
			Sampler firstSampler(first, skeleton, skeletonScale);
			Sampler secondSampler(second, skeleton, skeletonScale);
			std::vector<glm::mat4> firstPlaces(skeleton.GetJointCount());
			std::vector<glm::mat4> secondPlaces(skeleton.GetJointCount());
			const float size = GetSize(skeleton, GetRest(skeleton, skeletonScale), firstPlaces);
			const double duration = std::max(first.Clip.GetDuration(), second.Clip.GetDuration());
			// Limited first: a damaged file may tell any length.
			const uint32_t steps = static_cast<uint32_t>(std::lround(std::clamp(duration * rate * 2.0, 0.0, c_MaxFrames * 2.0)));
			for (uint32_t step = 0; step <= steps; step++)
			{
				const float time = static_cast<float>(step / (rate * 2.0));
				const std::vector<JointPose>& firstPose = firstSampler.Sample(time);
				const std::vector<JointPose>& secondPose = secondSampler.Sample(time);
				skeleton.ComputeModelTransforms(firstPose, firstPlaces);
				skeleton.ComputeModelTransforms(secondPose, secondPlaces);
				for (size_t joint = 0; joint < firstPose.size(); joint++)
				{
					difference.Distance = std::max(difference.Distance, glm::length(glm::vec3(firstPlaces[joint][3] - secondPlaces[joint][3])) / size);
					difference.Degrees = std::max(difference.Degrees, GetAngle(firstPose[joint].Rotation, secondPose[joint].Rotation));
					const glm::vec3 stretch = glm::abs(firstPose[joint].Scale - secondPose[joint].Scale);
					difference.Stretch = std::max({ difference.Stretch, stretch.x, stretch.y, stretch.z });
				}
			}
			return difference;
		}

		nlohmann::json MakeJoints(const Skeleton& skeleton, float scale)
		{
			const std::vector<JointPose> rest = GetRest(skeleton, scale);
			nlohmann::json joints = nlohmann::json::array();
			for (size_t index = 0; index < rest.size(); index++)
			{
				const JointIndex parent = skeleton.GetParent(static_cast<JointIndex>(index));
				const JointPose& pose = rest[index];
				joints.push_back({ { "name", skeleton.GetJointName(static_cast<JointIndex>(index)) },
					{ "parent", parent == c_NoJoint ? nlohmann::json(nullptr) : nlohmann::json(skeleton.GetJointName(parent)) },
					{ "translation", { pose.Translation.x, pose.Translation.y, pose.Translation.z } },
					{ "rotation", { pose.Rotation.x, pose.Rotation.y, pose.Rotation.z, pose.Rotation.w } },
					{ "scale", { pose.Scale.x, pose.Scale.y, pose.Scale.z } } });
			}
			return joints;
		}

		nlohmann::json MakeNumbers(const Source& clip, const Skeleton& skeleton, float skeletonScale, double rate)
		{
			Sampler sampler(clip, skeleton, skeletonScale);
			const std::vector<JointPose> rest = GetRest(skeleton, skeletonScale);
			std::vector<glm::mat4> places(skeleton.GetJointCount());
			const float size = GetSize(skeleton, rest, places);
			const uint32_t frames = std::clamp(static_cast<uint32_t>(std::lround(std::min(static_cast<double>(clip.Clip.GetDuration()) * rate, static_cast<double>(c_MaxFrames)))), 1u, c_MaxFrames);
			nlohmann::json poses = nlohmann::json::array();
			std::vector<JointPose> firstPose;
			bool cyclic = false;
			for (uint32_t frame = 0; frame <= frames; frame++)
			{
				const std::vector<JointPose>& pose = sampler.Sample(static_cast<float>(frame / rate));
				if (frame == 0)
					firstPose = pose;
				else if (frame == frames)
					cyclic = IsSamePose(firstPose, pose, size);
				poses.push_back({ frame, ToJson(skeleton, pose) });
			}
			return { { "rest", ToJson(skeleton, rest) }, { "frames", std::move(poses) }, { "cyclic", cyclic } };
		}

		nlohmann::json MakeStillNumbers(const Source* clip, float time, uint32_t frames, const Skeleton& skeleton, float skeletonScale)
		{
			const std::vector<JointPose> rest = GetRest(skeleton, skeletonScale);
			const nlohmann::json pose = ToJson(skeleton, clip ? Sampler(*clip, skeleton, skeletonScale).Sample(time) : rest);
			nlohmann::json poses = nlohmann::json::array();
			poses.push_back({ 0, pose });
			poses.push_back({ std::clamp(frames, 1u, c_MaxFrames), pose });
			return { { "rest", ToJson(skeleton, rest) }, { "frames", std::move(poses) }, { "cyclic", true } };
		}

	}

}
