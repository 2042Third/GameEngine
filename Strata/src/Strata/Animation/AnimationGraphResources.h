#pragma once

#include "Strata/Asset/Asset.h"
#include "Strata/Core/Base.h"

#include <cstdint>

namespace Strata
{

	class AnimationNodeRegistry;
	class AssetManagerBase;
	struct AnimationGraphResource;

	enum class AnimationGraphResourceState : uint8_t
	{
		Ready = 0, // LoadedAsset is what the graph's instances get
		Loading,   // The asset, or the clip a clip setup names, is on its way: make no instance yet
		Failed     // It will not come: missing, failed to load, or of a type the property does not accept
	};

	// One resource of a graph as AnimationGraphResources::Resolve finds it. When it failed, FailedHandle is the asset that
	// did not come (the resource, or the clip its clip setup names), ExpectedType the type it should have and ActualType,
	// when it loaded as another type, that type (else None).
	struct AnimationGraphResolvedResource
	{
		AnimationGraphResourceState State = AnimationGraphResourceState::Failed;
		Ref<Asset> LoadedAsset;
		AssetHandle FailedHandle = UUID::Null();
		AssetType ExpectedType = AssetType::None;
		AssetType ActualType = AssetType::None;
	};

	// The assets a graph's instances get for its resources (AnimationGraphDefinition::GetResources), for everything that
	// makes instances (the Animation system, previews, tests).
	namespace AnimationGraphResources
	{

		// Loads a resource by handle (requesting the load) and checks its type with the registry
		// (AnimationNodeRegistry::AcceptsAssetType for the resource's filter). A clip setup is ready only together with the
		// clip it names, which this loads as well: instances get the setup bound to that clip (AnimationClipSetup::GetBound,
		// shared while neither changes), so a re-import of either gives a new object and instances are made again. A null
		// manager fails every resource. Main thread.
		AnimationGraphResolvedResource Resolve(AssetManagerBase* manager, const AnimationNodeRegistry& registry, const AnimationGraphResource& resource);

	}

}
