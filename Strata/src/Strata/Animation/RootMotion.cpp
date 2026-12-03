// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceCompilers/ResourceCompiler_AnimationClip.cpp (ComputeAverageLinearVelocity)
#include "stpch.h"
#include "Strata/Animation/RootMotion.h"

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/Skeleton.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace Strata
{

	RootMotionSetup RootMotionSetup::Create(const Skeleton& skeleton)
	{
		RootMotionSetup setup;
		setup.MadeFor = &skeleton;
		const JointIndex root = skeleton.GetRootMotionJoint();
		// The ancestors' rest pose: they usually only orient the skeleton (an "Armature" node).
		std::vector<JointIndex> chain;
		for (JointIndex joint = skeleton.GetParent(root); joint != c_NoJoint; joint = skeleton.GetParent(joint))
			chain.push_back(joint);
		for (auto it = chain.rbegin(); it != chain.rend(); ++it)
		{
			const JointPose& pose = skeleton.GetRestPose()[*it];
			setup.AncestorModel = AnimationMath::MultiplyAffine(setup.AncestorModel, AnimationMath::ToMatrix(pose));
			setup.AncestorRotation = setup.AncestorRotation * pose.Rotation;
		}
		setup.InSubtree.assign(skeleton.GetJointCount(), 0);
		setup.InSubtree[root] = 1;
		for (uint32_t joint = root + 1u; joint < skeleton.GetJointCount(); joint++)
		{
			const JointIndex parent = skeleton.GetParent(static_cast<JointIndex>(joint));
			setup.InSubtree[joint] = parent != c_NoJoint && setup.InSubtree[parent] ? 1 : 0;
		}
		return setup;
	}

	bool RootMotionSetup::IsFor(const Skeleton& skeleton) const
	{
		return MadeFor == &skeleton && InSubtree.size() == skeleton.GetJointCount();
	}

	void RootMotionTravel::Append(const RootMotionSample& from, const RootMotionSample& to, const glm::quat& clipStart)
	{
		const float fromYaw = RootMotionMath::GetYaw(from.Rotation * glm::inverse(clipStart));
		const float toYaw = RootMotionMath::GetYaw(to.Rotation * glm::inverse(clipStart));
		const glm::vec3 local = RootMotionMath::RotateY(to.Position - from.Position, -fromYaw);
		Translation += RootMotionMath::RotateY(local, Yaw);
		Yaw += RootMotionMath::AngleDifference(fromYaw, toYaw);
	}

	namespace RootMotionMath
	{

		RootMotionSample Sample(const AnimationClip& clip, const AnimationClipBinding& binding, const Skeleton& skeleton, const RootMotionSetup& setup, float time)
		{
			const JointIndex root = skeleton.GetRootMotionJoint();
			const JointPose pose = clip.SampleRootMotionJoint(binding, time, skeleton.GetRestPose()[root]);
			RootMotionSample sample;
			sample.Position = glm::vec3(setup.AncestorModel * glm::vec4(pose.Translation, 1.0f));
			sample.Rotation = setup.AncestorRotation * pose.Rotation;
			return sample;
		}

		float GetYaw(const glm::quat& rotation)
		{
			const glm::vec3 forward = rotation * glm::vec3(0.0f, 0.0f, 1.0f);
			if (std::abs(forward.x) < 1.0e-6f && std::abs(forward.z) < 1.0e-6f)
				return 0.0f;
			return std::atan2(forward.x, forward.z);
		}

		float AngleDifference(float a, float b)
		{
			float difference = std::fmod(b - a, glm::two_pi<float>());
			if (difference > glm::pi<float>())
				difference -= glm::two_pi<float>();
			else if (difference < -glm::pi<float>())
				difference += glm::two_pi<float>();
			return difference;
		}

		glm::vec3 RotateY(const glm::vec3& vector, float angle)
		{
			const float cosine = std::cos(angle);
			const float sine = std::sin(angle);
			return glm::vec3(cosine * vector.x + sine * vector.z, vector.y, -sine * vector.x + cosine * vector.z);
		}

		RootMotionTravel ComputeTravel(const AnimationClip& clip, const AnimationClipBinding& binding, const Skeleton& skeleton, const RootMotionSetup& setup,
			float from, float to, int64_t crossings, uint32_t maxLoops)
		{
			RootMotionTravel travel;
			const float duration = clip.GetDuration();
			const glm::quat clipStart = Sample(clip, binding, skeleton, setup, 0.0f).Rotation;
			const RootMotionSample fromSample = Sample(clip, binding, skeleton, setup, from);
			const RootMotionSample toSample = Sample(clip, binding, skeleton, setup, to);
			if (crossings == 0)
			{
				travel.Append(fromSample, toSample, clipStart);
				return travel;
			}
			const RootMotionSample first = Sample(clip, binding, skeleton, setup, 0.0f);
			const RootMotionSample last = Sample(clip, binding, skeleton, setup, duration);
			const uint32_t whole = static_cast<uint32_t>(std::min<int64_t>((crossings > 0 ? crossings : -crossings) - 1, maxLoops));
			if (crossings > 0)
			{
				// On to the end, whole loops, then from the start.
				travel.Append(fromSample, last, clipStart);
				for (uint32_t loop = 0; loop < whole; loop++)
					travel.Append(first, last, clipStart);
				travel.Append(first, toSample, clipStart);
			}
			else
			{
				// Backwards: down to the start, whole loops back, then on from the end.
				travel.Append(fromSample, first, clipStart);
				for (uint32_t loop = 0; loop < whole; loop++)
					travel.Append(last, first, clipStart);
				travel.Append(last, toSample, clipStart);
			}
			return travel;
		}

		float ComputeAverageLinearVelocity(const AnimationClip& clip, const AnimationClipBinding& binding, const Skeleton& skeleton, const RootMotionSetup& setup)
		{
			const float duration = clip.GetDuration();
			if (!(duration > 0.0f) || !std::isfinite(duration))
				return 0.0f;
			const float wanted = std::ceil(duration * c_AverageVelocitySampleRate);
			const uint32_t steps = static_cast<uint32_t>(std::clamp(wanted, 1.0f, static_cast<float>(c_MaxAverageVelocitySamples)));
			float distance = 0.0f;
			glm::vec3 previous = Sample(clip, binding, skeleton, setup, 0.0f).Position;
			for (uint32_t step = 1; step <= steps; step++)
			{
				const float time = step == steps ? duration : duration * static_cast<float>(step) / static_cast<float>(steps);
				const glm::vec3 position = Sample(clip, binding, skeleton, setup, time).Position;
				distance += glm::length(glm::vec2(position.x - previous.x, position.z - previous.z));
				previous = position;
			}
			const float velocity = distance / duration;
			return std::isfinite(velocity) ? velocity : 0.0f;
		}

		void HoldModel(std::span<glm::mat4> model, const RootMotionSetup& setup, JointIndex root, const glm::vec3& offset, float yaw)
		{
			const glm::vec3 pivot(model[root][3].x, 0.0f, model[root][3].z);
			const glm::mat4 correction = glm::translate(glm::mat4(1.0f), pivot - offset) * glm::rotate(glm::mat4(1.0f), -yaw, glm::vec3(0.0f, 1.0f, 0.0f))
				* glm::translate(glm::mat4(1.0f), -pivot);
			for (size_t joint = 0; joint < model.size(); joint++)
			{
				if (setup.InSubtree[joint])
					model[joint] = AnimationMath::MultiplyAffine(correction, model[joint]);
			}
		}

		void HoldLocal(std::span<JointPose> pose, const RootMotionSetup& setup, JointIndex root, const RootMotionSample& start, const RootMotionSample& now)
		{
			if (root >= pose.size())
				return;
			glm::vec3 offset = now.Position - start.Position;
			offset.y = 0.0f;
			const float yaw = GetYaw(now.Rotation * glm::inverse(start.Rotation));
			// The model-space correction HoldModel applies (the root's model position is `now`'s, its ancestors in their rest
			// pose), carried into the root's parent space.
			const glm::vec3 pivot(now.Position.x, 0.0f, now.Position.z);
			const glm::quat turn = glm::angleAxis(-yaw, glm::vec3(0.0f, 1.0f, 0.0f));
			const glm::mat4 correction = glm::translate(glm::mat4(1.0f), pivot - offset) * glm::mat4_cast(turn) * glm::translate(glm::mat4(1.0f), -pivot);
			const glm::mat4 local = glm::inverse(setup.AncestorModel) * correction * setup.AncestorModel;
			JointPose& joint = pose[root];
			joint.Translation = glm::vec3(local * glm::vec4(joint.Translation, 1.0f));
			joint.Rotation = AnimationMath::Normalize(glm::inverse(setup.AncestorRotation) * turn * setup.AncestorRotation * joint.Rotation);
		}

	}

}
