#include "Editor/ClipMotion.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Animation/ClipAnalysis.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>

#include <spdlog/fmt/fmt.h>

#include <array>
#include <cmath>
#include <utility>

namespace Strata
{

	std::optional<ClipMotion> ClipMotion::Measure(const EditorAssetManager& assets, AssetHandle clip, std::string* outError)
	{
		auto fail = [outError](std::string message) -> std::optional<ClipMotion>
		{
			if (outError)
				*outError = std::move(message);
			return std::nullopt;
		};
		ClipMotion motion;
		motion.Clip = clip;
		if (assets.GetAssetType(clip) == AssetType::AnimationClipSetup)
		{
			const Ref<AnimationClipSetup> setup = AssetManager::LoadAssetSync<AnimationClipSetup>(clip);
			if (!setup)
				return fail(fmt::format("Loading the clip setup failed: {}", assets.GetAssetError(clip)));
			motion.Clip = setup->GetClip();
		}
		const Ref<AnimationClip> loaded = assets.GetAssetType(motion.Clip) == AssetType::AnimationClip ? AssetManager::LoadAssetSync<AnimationClip>(motion.Clip) : nullptr;
		if (!loaded)
			return fail(fmt::format("Loading the clip failed: {}", assets.GetAssetError(motion.Clip)));
		const AssetHandle skeletonHandle = FindSkeleton(assets, motion.Clip);
		const Ref<Skeleton> skeleton = skeletonHandle.IsValid() ? AssetManager::LoadAssetSync<Skeleton>(skeletonHandle) : nullptr;
		if (!skeleton)
			return fail(fmt::format("The clip '{}' comes without a skeleton to measure it on", loaded->GetName()));
		motion.Name = loaded->GetName();
		motion.Duration = loaded->GetDuration();
		motion.Facts = ClipAnalysis::Measure(*loaded, *skeleton);
		if (!motion.Facts)
			ClipAnalysis(*skeleton).Analyze(*loaded, &motion.Reason);
		return motion;
	}

	AssetHandle ClipMotion::FindSkeleton(const EditorAssetManager& assets, AssetHandle clip)
	{
		const std::optional<AssetMetadata> metadata = assets.GetMetadata(clip);
		if (!metadata || !metadata->IsSubAsset())
			return UUID::Null();
		for (const AssetHandle subAsset : assets.GetImportInfo(metadata->Parent).SubAssets)
		{
			if (assets.GetAssetType(subAsset) == AssetType::Skeleton)
				return subAsset;
		}
		return UUID::Null();
	}

	const char* ClipMotion::DescribeDirection(glm::vec2 velocity)
	{
		// Eighths of a turn from forward (+z) to the left (+x).
		constexpr std::array<const char*, 8> c_Directions = { "forward", "forward and left", "left", "back and left", "back", "back and right", "right",
			"forward and right" };
		const float eighths = std::atan2(velocity.x, velocity.y) / 0.78539816f;
		return c_Directions[static_cast<size_t>(std::lround(eighths) + 8) % 8];
	}

}
