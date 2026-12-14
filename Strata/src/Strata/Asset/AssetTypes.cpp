#include "stpch.h"
#include "Strata/Asset/AssetTypes.h"

namespace Strata
{

	const char* AssetTypeToString(AssetType type)
	{
		switch (type)
		{
			case AssetType::None:                return "None";
			case AssetType::Scene:               return "Scene";
			case AssetType::Prefab:              return "Prefab";
			case AssetType::Model:               return "Model";
			case AssetType::Mesh:                return "Mesh";
			case AssetType::Material:            return "Material";
			case AssetType::Texture:             return "Texture";
			case AssetType::AudioClip:           return "AudioClip";
			case AssetType::Font:                return "Font";
			case AssetType::Skeleton:            return "Skeleton";
			case AssetType::AnimationClip:       return "AnimationClip";
			case AssetType::AnimationController: return "AnimationController";
			case AssetType::World:               return "World";
			case AssetType::ColorLookup:         return "ColorLookup";
			case AssetType::AnimationClipSetup:  return "AnimationClipSetup";
			case AssetType::ParticleSystem:      return "ParticleSystem";
			case AssetType::NavMesh:             return "NavMesh";
		}
		return "None";
	}

	std::optional<AssetType> AssetTypeFromString(std::string_view text)
	{
		constexpr AssetType types[] = {
			AssetType::None, AssetType::Scene, AssetType::Prefab, AssetType::Model, AssetType::Mesh,
			AssetType::Material, AssetType::Texture, AssetType::AudioClip, AssetType::Font,
			AssetType::Skeleton, AssetType::AnimationClip, AssetType::AnimationController, AssetType::World,
			AssetType::ColorLookup, AssetType::AnimationClipSetup, AssetType::ParticleSystem, AssetType::NavMesh
		};
		for (AssetType type : types)
		{
			if (text == AssetTypeToString(type))
				return type;
		}
		return std::nullopt;
	}

	std::string_view GetNativeAssetExtension(AssetType type)
	{
		switch (type)
		{
			case AssetType::Scene:               return ".stscene";
			case AssetType::Prefab:              return ".stprefab";
			case AssetType::Material:            return ".stmat";
			case AssetType::AnimationController: return ".stanimator";
			case AssetType::World:               return ".stworld";
			case AssetType::AnimationClipSetup:  return ".stclip";
			case AssetType::ParticleSystem:      return ".stparticles";
			case AssetType::NavMesh:             return ".stnavmesh";
			default:                             return {};
		}
	}

}
