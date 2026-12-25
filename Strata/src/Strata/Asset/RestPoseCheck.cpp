#include "stpch.h"
#include "Strata/Asset/RestPoseCheck.h"

#if ST_WITH_ANIMATION

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Core/StringUtils.h"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <map>

namespace Strata
{

	namespace
	{

		constexpr std::string_view c_BlenderGenerator = "Khronos glTF Blender I/O";

		using JointPositions = std::map<std::string, glm::vec3>; // Relative to the model's root, without the import scale

		// Where the joints are in `pose`; positions that are not finite are left out.
		JointPositions GetPositions(const Skeleton& skeleton, std::span<const JointPose> pose, float scale)
		{
			std::vector<glm::mat4> transforms(skeleton.GetJointCount(), glm::mat4(1.0f));
			skeleton.ComputeModelTransforms(pose, transforms);
			JointPositions positions;
			for (JointIndex joint = 0; joint < skeleton.GetJointCount(); joint++)
			{
				const glm::vec3 position = glm::vec3(transforms[joint][3]) / scale;
				if (std::isfinite(position.x + position.y + position.z))
					positions.emplace(StringUtils::MakeValidUTF8(skeleton.GetJointName(joint)), position);
			}
			return positions;
		}

		// The distance of the farthest joint from the middle of all.
		float Measure(const JointPositions& positions)
		{
			glm::dvec3 sum(0.0);
			for (const auto& [name, position] : positions)
				sum += glm::dvec3(position);
			const glm::vec3 middle = positions.empty() ? glm::vec3(0.0f) : glm::vec3(sum / static_cast<double>(positions.size()));
			float size = 0.0f;
			for (const auto& [name, position] : positions)
				size = std::max(size, glm::distance(position, middle));
			return size;
		}

		// Only what both have.
		void KeepCommon(JointPositions& a, JointPositions& b)
		{
			std::erase_if(a, [&b](const auto& entry) { return !b.contains(entry.first); });
			std::erase_if(b, [&a](const auto& entry) { return !a.contains(entry.first); });
		}

		// Whether the joints both have stand differently towards each other, wherever, however turned and however large the whole is:
		// by their distances from some of them, spread over the list.
		bool HasOtherShape(JointPositions a, JointPositions b, float tolerance)
		{
			constexpr size_t c_References = 16;
			KeepCommon(a, b);
			const float sizeA = Measure(a);
			const float sizeB = Measure(b);
			if (!(sizeA > 0.0f) || !(sizeB > 0.0f))
				return false;
			const size_t step = std::max<size_t>(a.size() / c_References, 1);
			size_t index = 0;
			for (const auto& [reference, referenceA] : a)
			{
				if (index++ % step != 0)
					continue;
				const glm::vec3 referenceB = b.at(reference);
				for (const auto& [name, position] : a)
				{
					if (std::abs(glm::distance(position, referenceA) / sizeA - glm::distance(b.at(name), referenceB) / sizeB) > tolerance)
						return true;
				}
			}
			return false;
		}

		// Whether two versions of a clip take the joints both skeletons have to other places at some time.
		bool PlaysDifferently(const AnimationClip& clip, const Skeleton& skeleton, float scale, const AnimationClip& lastClip, const Skeleton& lastSkeleton,
			float lastScale, float distance)
		{
			constexpr int c_Samples = 8;
			const AnimationClipBinding binding = clip.Bind(skeleton);
			const AnimationClipBinding lastBinding = lastClip.Bind(lastSkeleton);
			const float duration = std::min(clip.GetDuration(), lastClip.GetDuration());
			for (int sample = 0; sample < c_Samples; sample++)
			{
				const float time = duration * static_cast<float>(sample) / static_cast<float>(c_Samples);
				std::vector<JointPose> pose = skeleton.GetRestPose();
				std::vector<JointPose> lastPose = lastSkeleton.GetRestPose();
				clip.Sample(binding, time, pose);
				lastClip.Sample(lastBinding, time, lastPose);
				JointPositions positions = GetPositions(skeleton, pose, scale);
				JointPositions lastPositions = GetPositions(lastSkeleton, lastPose, lastScale);
				KeepCommon(positions, lastPositions);
				for (const auto& [name, position] : positions)
				{
					if (glm::distance(position, lastPositions.at(name)) > distance)
						return true;
				}
			}
			return false;
		}

		template<typename T>
		Ref<T> ReadLast(const RestPoseCheck::Import& import, std::string_view key)
		{
			const std::optional<std::vector<uint8_t>> bytes = import.ReadLastSubAsset ? import.ReadLastSubAsset(key) : std::nullopt;
			return bytes ? T::Deserialize(*bytes) : nullptr;
		}

	}

	nlohmann::json RestPoseCheck::Run(const Import& import, std::string& outWarning)
	{
		const JointPositions rest = GetPositions(*import.Joints, import.Joints->GetRestPose(), import.Scale);
		nlohmann::json now = { { "Generator", StringUtils::MakeValidUTF8(import.Generator) }, { "Scale", import.Scale } };
		nlohmann::json& joints = now["Joints"] = nlohmann::json::object();
		for (const auto& [name, position] : rest)
			joints[name] = { position.x, position.y, position.z };
		nlohmann::json& keys = now["Clips"] = nlohmann::json::array();
		for (const ModelClip& clip : import.Clips)
			keys.push_back(clip.Key);

		// The pose the model had; damaged notes read as none.
		JointPositions last;
		const nlohmann::json* lastJoints = import.Last && import.Last->is_object() ? JsonUtils::Find(*import.Last, "Joints") : nullptr;
		if (lastJoints && lastJoints->is_object())
		{
			for (const auto& [name, value] : lastJoints->items())
			{
				glm::vec3 position(0.0f);
				bool valid = value.is_array() && value.size() == 3;
				for (int axis = 0; valid && axis < 3; axis++)
				{
					valid = value[axis].is_number();
					position[axis] = valid ? value[axis].get<float>() : 0.0f;
				}
				if (valid)
					last.emplace(name, position);
			}
		}
		if (import.Accept || !import.Generator.starts_with(c_BlenderGenerator) || !HasOtherShape(last, rest, c_Tolerance))
			return now;

		size_t compared = 0;
		size_t changed = 0;
		std::string clips = JsonUtils::GetString(*import.Last, "Warned"); // How many clips changed, as the warning says it
		bool moved = !clips.empty();
		if (!moved)
		{
			const Ref<Skeleton> lastSkeleton = ReadLast<Skeleton>(import, "Skeleton");
			const float lastScale = JsonUtils::GetFloat(*import.Last, "Scale", 1.0f);
			const float distance = c_Tolerance * Measure(last);
			// Only the clips that file had: the stored form of one that went with an earlier file may still be there.
			const nlohmann::json* lastKeys = JsonUtils::Find(*import.Last, "Clips");
			for (const ModelClip& clip : import.Clips)
			{
				if (!lastKeys || !lastKeys->is_array() || std::ranges::find(*lastKeys, nlohmann::json(clip.Key)) == lastKeys->end())
					continue;
				const Ref<AnimationClip> lastClip = lastSkeleton && lastScale > 0.0f ? ReadLast<AnimationClip>(import, clip.Key) : nullptr;
				if (!lastClip)
					continue;
				compared++;
				changed += PlaysDifferently(*clip.Clip, *import.Joints, import.Scale, *lastClip, *lastSkeleton, lastScale, distance) ? 1 : 0;
			}
			moved = compared > 0 ? changed * 2 > compared : !JsonUtils::GetString(*import.Last, "Generator").starts_with(c_BlenderGenerator);
			clips = compared > 0 ? fmt::format("The rest pose of the model's bones moved, and {} of its {} clips changed with it.", changed, compared)
				: std::string("The rest pose of the model's bones moved.");
		}
		if (!moved)
			return now;
		outWarning = clips + " Blender does this to a model it imports with Guess Original Bind Pose on (under Bones & Skin). Put the original file back, "
			"and use Edit in Blender to change or add clips. If you moved the bones yourself, press Reimport to keep the new pose";
		nlohmann::json kept = *import.Last;
		kept["Warned"] = clips;
		return kept;
	}

}

#endif
