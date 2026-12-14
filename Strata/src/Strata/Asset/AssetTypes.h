#pragma once

#include "Strata/Core/UUID.h"

#include <optional>
#include <string_view>

namespace Strata
{

	// Assets are referenced by handle (a UUID that stays stable across renames and moves), never by path.
	using AssetHandle = UUID;

	enum class AssetType : uint16_t
	{
		None = 0,
		Scene,
		Prefab,
		Model,    // Imported model file (e.g. glTF): owns mesh/material/texture sub-assets, instantiates as a hierarchy
		Mesh,
		Material,
		Texture,
		AudioClip,
		Font,
		// Animation (the values are stored in packs and import records: append only)
		Skeleton,           // Joint hierarchy and rest pose of an imported model (Animation/Skeleton.h)
		AnimationClip,      // Joint channels of an imported animation (Animation/AnimationClip.h)
		AnimationController, // States, transitions and parameters (".stanimator", Animation/AnimationController.h)
		World,               // Layers and cells of a streamed world (".stworld", World/WorldAsset.h)
		ColorLookup,         // 3D color lookup table of a grade, applied after the tone curve (".cube", Renderer/ColorLookup.h)
		AnimationClipSetup,  // Events, sync track, looping and root motion of an imported clip (".stclip", Animation/AnimationClipSetup.h)
		ParticleSystem,      // Emitters, modules and parameters of a particle effect (".stparticles", VFX/ParticleSystemAsset.h)
		NavMesh              // A baked navigation mesh, derived from a scene's static geometry (".stnavmesh", Navigation/NavMeshAsset.h)
	};

	const char* AssetTypeToString(AssetType type);
	std::optional<AssetType> AssetTypeFromString(std::string_view text);

	// File extension of the asset types the engine writes itself (".stscene", ".stprefab", ".stmat", ".stanimator", ".stworld",
	// ".stclip", ".stparticles", ".stnavmesh"); empty for types that are always imported from other formats.
	std::string_view GetNativeAssetExtension(AssetType type);

}
