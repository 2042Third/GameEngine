#include "stpch.h"
#include "Strata/Animation/AnimationRegistration.h"

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationClipSetup.h"
#include "Strata/Animation/AnimationController.h"
#include "Strata/Animation/AnimationSystem.h"
#include "Strata/Animation/Graph/AnimationGraphNodes.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/Assert.h"
#include "Strata/Scene/SceneSystem.h"

namespace Strata
{

	void RegisterAnimationModule()
	{
		RegisterAnimationComponents();
		// The graph node types version 2 controllers use (the process registry is frozen once every module registered).
		RegisterAnimationGraphNodes(AnimationNodeRegistry::GetProcessRegistry());

		// Skeletons and clips are stored in their cooked binary forms, controllers and clip setups as their JSON source.
		AssetLoaderRegistry::Register(AssetType::Skeleton, [](const AssetMetadata&, std::span<const uint8_t> data, std::string* outError) -> Ref<Asset>
		{
			return Skeleton::Deserialize(data, outError);
		});
		AssetLoaderRegistry::Register(AssetType::AnimationClip, [](const AssetMetadata&, std::span<const uint8_t> data, std::string* outError) -> Ref<Asset>
		{
			return AnimationClip::Deserialize(data, outError);
		});
		AssetLoaderRegistry::Register(AssetType::AnimationController, [](const AssetMetadata&, std::span<const uint8_t> data, std::string* outError) -> Ref<Asset>
		{
			return AnimationController::Deserialize(data, outError);
		});
		// Clip setups (".stclip") as their JSON source; the clip they name loads on its own (a reference).
		AssetLoaderRegistry::Register(AssetType::AnimationClipSetup, [](const AssetMetadata&, std::span<const uint8_t> data, std::string* outError) -> Ref<Asset>
		{
			return AnimationClipSetup::Deserialize(data, outError);
		});

		// After the scripts, which set parameters and play states in their OnUpdate; before physics, so that root motion moves
		// bodies and characters before the step. Both are other modules' systems: soft constraints, so that animation runs in
		// builds without them. Like scripts and audio, it does not run in simulate mode.
		SceneSystemDescriptor descriptor = MakeSceneSystemDescriptor<AnimationSystem>("Animation", false, [](Scene& scene) { return CreateScope<AnimationSystem>(scene); });
		descriptor.AfterIfPresent = { "Scripting" };
		descriptor.BeforeIfPresent = { "Physics" };
		descriptor.ProfileStage = "Scene.Animation";
		const bool registered = SceneSystemRegistry::Register(std::move(descriptor));
		ST_CORE_VERIFY(registered, "The animation module could not register its scene system");
	}

}
