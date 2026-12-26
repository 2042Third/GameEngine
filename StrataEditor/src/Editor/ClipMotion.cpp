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

	Ref<AnimationClip> ClipMotion::LoadClip(const EditorAssetManager& assets, AssetHandle clip, std::string* outError)
	{
		auto fail = [outError](std::string message) -> Ref<AnimationClip>
		{
			if (outError)
				*outError = std::move(message);
			return nullptr;
		};
		if (assets.GetAssetType(clip) == AssetType::AnimationClipSetup)
		{
			const Ref<AnimationClipSetup> setup = AssetManager::LoadAssetSync<AnimationClipSetup>(clip);
			if (!setup)
				return fail(fmt::format("Loading the clip setup failed: {}", assets.GetAssetError(clip)));
			clip = setup->GetClip();
		}
		Ref<AnimationClip> loaded = assets.GetAssetType(clip) == AssetType::AnimationClip ? AssetManager::LoadAssetSync<AnimationClip>(clip) : nullptr;
		return loaded ? loaded : fail(fmt::format("Loading the clip failed: {}", assets.GetAssetError(clip)));
	}

	std::optional<ClipMotion> ClipMotion::Measure(const EditorAssetManager& assets, AssetHandle clip, std::string* outError, const Skeleton* character)
	{
		const Ref<AnimationClip> loaded = LoadClip(assets, clip, outError);
		if (!loaded)
			return std::nullopt;
		Ref<Skeleton> own;
		if (!character)
		{
			const AssetHandle handle = FindSkeleton(assets, loaded->Handle);
			own = handle.IsValid() ? AssetManager::LoadAssetSync<Skeleton>(handle) : nullptr;
			character = own.get();
		}
		if (!character)
		{
			if (outError)
				*outError = fmt::format("The clip '{}' comes without a skeleton to measure it on", loaded->GetName());
			return std::nullopt;
		}
		ClipMotion motion;
		motion.Clip = loaded->Handle;
		motion.Name = loaded->GetName();
		motion.Duration = loaded->GetDuration();
		motion.Facts = ClipAnalysis::Measure(*loaded, *character, &motion.Reason);
		return motion;
	}

	std::optional<ClipMotion> ClipMotion::Find(const EditorAssetManager& assets, AssetHandle clip)
	{
		const Ref<AnimationClip> loaded = assets.GetAssetType(clip) == AssetType::AnimationClip ? AssetManager::GetAsset<AnimationClip>(clip) : nullptr;
		if (!loaded)
			return std::nullopt;
		ClipMotion motion { clip, loaded->GetName(), loaded->GetDuration(), nullptr, "The clip comes without a skeleton to measure it on" };
		const AssetHandle handle = FindSkeleton(assets, clip);
		if (!handle.IsValid())
			return motion;
		const Ref<Skeleton> skeleton = AssetManager::GetAsset<Skeleton>(handle);
		if (!skeleton)
			return std::nullopt;
		motion.Facts = ClipAnalysis::Measure(*loaded, *skeleton, &motion.Reason);
		return motion;
	}

	bool ClipMotion::IsLoading(const EditorAssetManager& assets, AssetHandle clip)
	{
		const auto loads = [&assets](AssetHandle asset)
		{
			const AssetState state = assets.GetAssetState(asset);
			return assets.IsHandleValid(asset) && state != AssetState::Ready && state != AssetState::Failed;
		};
		// Nobody asks for the skeleton of a clip that does not load.
		return loads(clip) || (assets.GetAssetState(clip) != AssetState::Failed && loads(FindSkeleton(assets, clip)));
	}

	std::vector<std::string> ClipMotion::FindUnknownJoints(const AnimationClip& clip, const Skeleton& skeleton)
	{
		std::vector<std::string> unknown;
		for (const std::string& name : clip.GetTargetNames())
		{
			if (skeleton.FindJoint(name) == c_NoJoint)
				unknown.push_back(name);
		}
		return unknown;
	}

	AssetHandle ClipMotion::FindSkeleton(const EditorAssetManager& assets, AssetHandle clip)
	{
		if (assets.GetAssetType(clip) == AssetType::AnimationClipSetup)
		{
			const Ref<AnimationClipSetup> setup = AssetManager::GetAsset<AnimationClipSetup>(clip);
			clip = setup ? setup->GetClip() : UUID::Null();
		}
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
