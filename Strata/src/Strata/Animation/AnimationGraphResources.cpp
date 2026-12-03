#include "stpch.h"
#include "Strata/Animation/AnimationGraphResources.h"

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationClipSetup.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Asset/AssetManager.h"

namespace Strata
{

	namespace
	{

		AnimationGraphResolvedResource Fail(AssetHandle handle, AssetType expected, AssetType actual = AssetType::None)
		{
			AnimationGraphResolvedResource resolved;
			resolved.State = AnimationGraphResourceState::Failed;
			resolved.FailedHandle = handle;
			resolved.ExpectedType = expected;
			resolved.ActualType = actual;
			return resolved;
		}

		AnimationGraphResolvedResource Wait()
		{
			AnimationGraphResolvedResource resolved;
			resolved.State = AnimationGraphResourceState::Loading;
			return resolved;
		}

	}

	namespace AnimationGraphResources
	{

		AnimationGraphResolvedResource Resolve(AssetManagerBase* manager, const AnimationNodeRegistry& registry, const AnimationGraphResource& resource)
		{
			if (!manager || !resource.Handle.IsValid())
				return Fail(resource.Handle, resource.Type);
			Ref<Asset> asset = manager->GetAsset(resource.Handle);
			if (!asset)
			{
				if (manager->GetAssetState(resource.Handle) == AssetState::Loading)
					return Wait();
				// Expected: what it is registered as when the property takes that (a clip setup that failed to load is no
				// clip that failed), else the property's type.
				const AssetType registered = manager->GetAssetType(resource.Handle);
				return Fail(resource.Handle, registered != AssetType::None && registry.AcceptsAssetType(resource.Type, registered) ? registered : resource.Type);
			}
			if (!registry.AcceptsAssetType(resource.Type, asset->GetType()))
				return Fail(resource.Handle, resource.Type, asset->GetType());

			// A clip setup plays the clip it names: bound to it once both are in.
			if (const Ref<AnimationClipSetup> setup = std::dynamic_pointer_cast<AnimationClipSetup>(asset))
			{
				const AssetHandle clipHandle = setup->GetClip();
				const Ref<Asset> clipAsset = clipHandle.IsValid() ? manager->GetAsset(clipHandle) : nullptr;
				if (!clipAsset)
				{
					if (clipHandle.IsValid() && manager->GetAssetState(clipHandle) == AssetState::Loading)
						return Wait();
					return Fail(clipHandle, AssetType::AnimationClip);
				}
				const Ref<const AnimationClip> clip = std::dynamic_pointer_cast<const AnimationClip>(clipAsset);
				if (!clip)
					return Fail(clipHandle, AssetType::AnimationClip, clipAsset->GetType());
				Ref<const AnimationClipSetup> bound = setup->GetBound(clip);
				if (!bound)
					return Fail(clipHandle, AssetType::AnimationClip);
				asset = std::const_pointer_cast<AnimationClipSetup>(bound);
			}

			AnimationGraphResolvedResource resolved;
			resolved.State = AnimationGraphResourceState::Ready;
			resolved.LoadedAsset = std::move(asset);
			return resolved;
		}

	}

}
