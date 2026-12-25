#include "stpch.h"
#include "Strata/Animation/ClipMirror.h"

#include "Strata/Animation/BakedTracks.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Math/Math.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace Strata
{

	namespace
	{

		bool IsSeparator(char character)
		{
			return character == '.' || character == '_' || character == '-' || character == ' ' || character == ':';
		}

		// Every name the joint of the other side could have, the likeliest first.
		std::vector<std::string> ListOtherSideNames(const std::string& name)
		{
			std::vector<std::string> names;
			auto replace = [&](size_t offset, size_t length, std::string_view text)
			{
				names.push_back(name.substr(0, offset) + std::string(text) + name.substr(offset + length));
			};
			// "Foot.L", "l_foot", "Bip01 L Thigh", "Index.L.001": a letter that stands alone.
			for (size_t index = name.size(); index-- > 0;)
			{
				const bool alone = (index == 0 || IsSeparator(name[index - 1])) && (index + 1 == name.size() || IsSeparator(name[index + 1]));
				if (!alone || name.size() == 1)
					continue;
				switch (name[index])
				{
					case 'L': replace(index, 1, "R"); break;
					case 'R': replace(index, 1, "L"); break;
					case 'l': replace(index, 1, "r"); break;
					case 'r': replace(index, 1, "l"); break;
					default:  break;
				}
			}
			// "mixamorig:LeftHand", "hand_left".
			constexpr std::pair<std::string_view, std::string_view> c_Words[] = { { "Left", "Right" }, { "Right", "Left" }, { "left", "right" }, { "right", "left" },
				{ "LEFT", "RIGHT" }, { "RIGHT", "LEFT" } };
			for (const auto& [word, other] : c_Words)
			{
				for (size_t offset = name.find(word); offset != std::string::npos; offset = name.find(word, offset + 1))
					replace(offset, word.size(), other);
			}
			return names;
		}

		// The mirror image of a rotation in the plane whose normal is `axis`: the turn about the axis stays, the others reverse.
		glm::quat Reflect(const glm::quat& rotation, int axis)
		{
			return axis == 0 ? glm::quat(rotation.w, rotation.x, -rotation.y, -rotation.z) : glm::quat(rotation.w, -rotation.x, -rotation.y, rotation.z);
		}

		glm::vec3 Reflect(glm::vec3 vector, int axis)
		{
			vector[axis] = -vector[axis];
			return vector;
		}

		// The rotation of a joint's transform in model space, without its scale.
		std::optional<glm::quat> GetRotation(const glm::mat4& transform)
		{
			glm::vec3 translation;
			glm::quat rotation;
			glm::vec3 scale;
			if (!Math::DecomposeTransform(transform, translation, rotation, scale))
				return std::nullopt;
			return AnimationMath::Normalize(rotation);
		}

		// How far the joints that have a partner are from lying at its mirror image, relative to the pose's size (0: exactly).
		float MeasureAsymmetry(std::span<const glm::mat4> model, std::span<const uint8_t> known, std::span<const JointIndex> partners, int axis)
		{
			glm::vec3 minimum(std::numeric_limits<float>::max());
			glm::vec3 maximum(std::numeric_limits<float>::lowest());
			float middle = 0.0f;
			float pairs = 0.0f;
			for (size_t joint = 0; joint < model.size(); joint++)
			{
				if (!known[joint])
					continue;
				const glm::vec3 position(model[joint][3]);
				minimum = glm::min(minimum, position);
				maximum = glm::max(maximum, position);
				if (partners[joint] != joint && known[partners[joint]])
				{
					middle += position[axis];
					pairs += 1.0f;
				}
			}
			if (pairs == 0.0f)
				return 0.0f;
			middle /= pairs; // A character that stands beside its origin is as symmetric as one on it
			float distance = 0.0f;
			float apart = 0.0f;
			for (size_t joint = 0; joint < model.size(); joint++)
			{
				if (!known[joint] || partners[joint] == joint || !known[partners[joint]])
					continue;
				glm::vec3 mirrored = Reflect(glm::vec3(model[partners[joint]][3]), axis);
				mirrored[axis] += 2.0f * middle;
				distance += glm::length(glm::vec3(model[joint][3]) - mirrored);
				apart += std::abs(model[joint][3][axis] - model[partners[joint]][3][axis]);
			}
			const float size = std::max(glm::length(maximum - minimum), 1.0e-6f);
			// Pairs that do not lie on either side of the plane say that it is not the plane between them.
			return apart / pairs < 0.01f * size ? 1.0f : distance / pairs / size;
		}

	}

	std::vector<JointIndex> ClipMirror::FindPartners(std::span<const std::string> names)
	{
		std::unordered_map<std::string_view, JointIndex> joints;
		for (size_t joint = 0; joint < names.size(); joint++)
			joints.emplace(names[joint], static_cast<JointIndex>(joint));
		std::vector<JointIndex> partners(names.size());
		for (size_t joint = 0; joint < names.size(); joint++)
			partners[joint] = static_cast<JointIndex>(joint);
		for (size_t joint = 0; joint < names.size(); joint++)
		{
			for (const std::string& name : ListOtherSideNames(names[joint]))
			{
				const auto other = joints.find(name);
				if (other == joints.end() || partners[joint] != joint || partners[other->second] != other->second)
					continue;
				partners[joint] = other->second;
				partners[other->second] = static_cast<JointIndex>(joint);
			}
		}
		return partners;
	}

	ClipMirror::ClipMirror(const Skeleton& skeleton, std::span<const std::optional<glm::mat4>> inverseBind)
		: m_Skeleton(skeleton), m_Partners(FindPartners(skeleton.GetJointNames()))
	{
		const size_t joints = skeleton.GetJointCount();
		const std::vector<JointIndex>& parents = skeleton.GetParents();
		std::vector<glm::mat4> rest(joints);
		skeleton.ComputeModelTransforms(skeleton.GetRestPose(), rest);
		const std::vector<uint8_t> everyJoint(joints, 1);
		std::vector<glm::quat> restRotations(joints);
		for (size_t joint = 0; joint < joints; joint++)
		{
			const glm::quat& local = skeleton.GetRestPose()[joint].Rotation;
			restRotations[joint] = parents[joint] == c_NoJoint ? local : AnimationMath::Normalize(restRotations[parents[joint]] * local);
		}

		// The bind pose in model space. Meshes and their bind matrices may be authored in the space of a node above the bones (a
		// Z-up armature): `frame` is that node's transform, chosen as the one that leaves the bones closest to their rest pose.
		std::vector<glm::mat4> bind(joints, glm::mat4(1.0f));
		std::vector<uint8_t> bound(joints, 0);
		JointIndex above = c_NoJoint;
		for (size_t joint = 0; joint < joints && joint < inverseBind.size(); joint++)
		{
			if (!inverseBind[joint] || std::abs(glm::determinant(*inverseBind[joint])) < 1.0e-20f)
				continue;
			if (std::find(bound.begin(), bound.end(), 1) == bound.end())
				above = parents[joint];
			bind[joint] = glm::inverse(*inverseBind[joint]);
			bound[joint] = GetRotation(bind[joint]) ? 1 : 0;
		}
		if (above != c_NoJoint)
		{
			float size = 1.0e-6f;
			for (const glm::mat4& transform : rest)
				size = std::max(size, glm::length(glm::vec3(transform[3]) - glm::vec3(rest[0][3])));
			auto measure = [&](const glm::mat4& frame)
			{
				float apart = 0.0f;
				for (size_t joint = 0; joint < joints; joint++)
				{
					if (!bound[joint])
						continue;
					const glm::mat4 transform = frame * bind[joint];
					if (const std::optional<glm::quat> rotation = GetRotation(transform))
						apart += 1.0f - std::abs(glm::dot(*rotation, restRotations[joint]));
					apart += glm::length(glm::vec3(transform[3]) - glm::vec3(rest[joint][3])) / size;
				}
				return apart;
			};
			if (measure(rest[above]) < measure(glm::mat4(1.0f)))
			{
				for (glm::mat4& transform : bind)
					transform = rest[above] * transform;
			}
		}

		// The side axis is x unless z is clearly better. The bind pose is preferred where both are as good.
		float best = std::numeric_limits<float>::max();
		const bool anyBound = std::find(bound.begin(), bound.end(), 1) != bound.end();
		for (int axis : { 0, 2 })
		{
			const float penalty = axis == 0 ? 0.0f : 0.05f;
			if (anyBound)
			{
				if (const float asymmetry = MeasureAsymmetry(bind, bound, m_Partners, axis) + penalty; asymmetry < best)
				{
					best = asymmetry;
					m_SideAxis = axis;
					m_UsesBindPose = true;
				}
			}
			if (const float asymmetry = MeasureAsymmetry(rest, everyJoint, m_Partners, axis) + penalty; asymmetry + 1.0e-4f < best)
			{
				best = asymmetry;
				m_SideAxis = axis;
				m_UsesBindPose = false;
			}
		}

		m_Reference = restRotations;
		m_ReferenceTranslations.resize(joints);
		for (size_t joint = 0; joint < joints; joint++)
			m_ReferenceTranslations[joint] = skeleton.GetRestPose()[joint].Translation;
		if (m_UsesBindPose)
		{
			std::vector<glm::mat4> model = rest; // The reference pose
			for (size_t joint = 0; joint < joints; joint++)
			{
				const JointIndex parent = parents[joint];
				// A joint no skin binds (a node above the bones, a finger tip) stands to its parent as in the rest pose.
				if (!bound[joint])
				{
					if (parent != c_NoJoint)
					{
						m_Reference[joint] = AnimationMath::Normalize(m_Reference[parent] * skeleton.GetRestPose()[joint].Rotation);
						model[joint] = model[parent] * glm::inverse(rest[parent]) * rest[joint];
					}
					continue;
				}
				m_Reference[joint] = GetRotation(bind[joint]).value_or(restRotations[joint]);
				model[joint] = bind[joint];
				// The first bone's place comes from the bind pose only where both poses are in the same units.
				const float units = glm::length(glm::vec3(bind[joint][0])) / std::max(glm::length(glm::vec3(rest[joint][0])), 1.0e-20f);
				const bool comparable = (parent != c_NoJoint && bound[parent]) || std::abs(units - 1.0f) < 0.1f;
				if (comparable && (parent == c_NoJoint || std::abs(glm::determinant(model[parent])) > 1.0e-20f))
					m_ReferenceTranslations[joint] = glm::vec3((parent == c_NoJoint ? model[joint] : glm::inverse(model[parent]) * model[joint])[3]);
			}
		}
	}

	std::optional<std::vector<AnimationChannelData>> ClipMirror::Mirror(const AnimationClip& clip, const std::function<bool()>& isCancelled,
		std::string* outError) const
	{
		auto fail = [outError](std::string message) -> std::optional<std::vector<AnimationChannelData>>
		{
			if (outError)
				*outError = std::move(message);
			return std::nullopt;
		};
		const size_t joints = m_Skeleton.GetJointCount();
		const AnimationClipBinding binding = clip.Bind(m_Skeleton);
		if (binding.BoundChannels == 0)
			return fail("it moves no joint of the model");
		const std::vector<float> times = BakedTracks::CollectTimes(clip, m_Skeleton);
		if (times.empty())
			return fail(fmt::format("the clip is too long ({:.0f} s)", clip.GetDuration()));

		const std::vector<JointIndex>& parents = m_Skeleton.GetParents();
		const std::vector<JointPose>& rest = m_Skeleton.GetRestPose();
		BakedTracks tracks(m_Skeleton);
		for (size_t channel = 0; channel < binding.ChannelJoints.size(); channel++)
		{
			if (const JointIndex joint = binding.ChannelJoints[channel]; joint != c_NoJoint)
				tracks.Keep(m_Partners[joint], clip.GetChannels()[channel].Path);
		}

		std::vector<JointPose> image(joints);
		std::vector<JointPose> pose(joints);
		std::vector<glm::quat> source(joints);
		std::vector<glm::quat> mirrored(joints);
		const glm::quat identity(1.0f, 0.0f, 0.0f, 0.0f);
		for (const float time : times)
		{
			if (isCancelled && isCancelled())
				return std::nullopt;
			std::copy(rest.begin(), rest.end(), pose.begin());
			clip.Sample(binding, time, pose);
			for (size_t joint = 0; joint < joints; joint++)
				source[joint] = parents[joint] == c_NoJoint ? pose[joint].Rotation : AnimationMath::Normalize(source[parents[joint]] * pose[joint].Rotation);
			for (size_t joint = 0; joint < joints; joint++)
			{
				const JointIndex partner = m_Partners[joint];
				const JointIndex parent = parents[joint];
				const glm::quat turn = Reflect(source[partner] * glm::conjugate(m_Reference[partner]), m_SideAxis);
				mirrored[joint] = AnimationMath::Normalize(turn * m_Reference[joint]);
				const glm::quat rotation = parent == c_NoJoint ? mirrored[joint] : AnimationMath::Normalize(glm::conjugate(mirrored[parent]) * mirrored[joint]);

				const glm::quat partnerFrame = parents[partner] == c_NoJoint ? identity : m_Reference[parents[partner]];
				const glm::quat frame = parent == c_NoJoint ? identity : m_Reference[parent];
				const glm::vec3 move = Reflect(partnerFrame * (pose[partner].Translation - m_ReferenceTranslations[partner]), m_SideAxis);
				const glm::vec3 translation = m_ReferenceTranslations[joint] + glm::conjugate(frame) * move;

				glm::vec3 scale = rest[joint].Scale;
				for (int axis = 0; axis < 3; axis++)
				{
					if (rest[partner].Scale[axis] != 0.0f)
						scale[axis] *= pose[partner].Scale[axis] / rest[partner].Scale[axis];
				}

				image[joint] = JointPose { translation, rotation, scale };
			}
			tracks.Add(image);
		}
		return tracks.Take(times);
	}

}
