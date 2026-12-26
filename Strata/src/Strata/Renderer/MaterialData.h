#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Renderer/SceneRenderData.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <functional>

namespace Strata
{

	class Material;
	struct MaterialProperties;
	enum class MaterialUVProjection : uint8_t;

	// What a material is on the GPU, the same for every renderer and path: its MaterialData (Include/Scene.slang) and the
	// flags culling and batching read.
	namespace MaterialGPU
	{

		// How a frame draws a material (RenderData::c_CullMaterial*: available, double-sided, alpha-masked, transparent,
		// transmissive, always with transparent, box-projected and rippling).
		uint32_t GetFlags(const MaterialProperties& properties);
		// The MaterialData flags of a projection (RenderData::c_MaterialBoxObject, c_MaterialBoxWorld; 0 for Mesh).
		uint32_t GetProjectionFlags(MaterialUVProjection projection);
		// A box-world material's camera offset (RenderData::BoxWorldOffset) for a camera at `cameraPosition` (the frame's, as
		// FrameConstants::CameraPosition holds it) and the material's tiling: the camera's position in tiles along each axis,
		// taken in double and reduced to its fraction, which the shader adds to the camera-relative position's tiles. Not finite
		// products give 0.
		RenderData::BoxWorldOffset GetBoxWorldOffset(const glm::vec3& cameraPosition, const glm::vec2& tiling);

		// The material's texture maps (invalid handles where it has none): base color, roughness, metallic, normal, occlusion,
		// emission, the clear coat's strength, roughness and normal, and transmission, the order Build resolves them in. A
		// texture several maps name (one packed map) appears once for each.
		static constexpr size_t c_TextureMapCount = 10;
		std::array<AssetHandle, c_TextureMapCount> GetTextureMaps(const MaterialProperties& properties);

		// Whether the material has a clear coat (Clearcoat above 0) and whether it is drawn as glass (Transmission above 0); unlit
		// materials have neither.
		bool HasClearcoat(const MaterialProperties& properties);
		bool IsTransmissive(const MaterialProperties& properties);
		// What a transmissive volume absorbs per world unit (Beer's law), from its attenuation color and distance: 0 where it
		// absorbs nothing (AttenuationDistance 0).
		glm::vec3 GetAbsorption(const MaterialProperties& properties);
		// How much a dielectric reflects head-on (its F0): ((n - 1) / (n + 1))^2 of its IOR n within [1, 3] (water 1.33: 0.02,
		// glass 1.5: 0.04, diamond 2.42: 0.17, 1: nothing), times Specular (negative values read as 0), at most 1. An IOR of 1.5
		// or one that is not finite gives 0.04 exactly, and a Specular of 1 or one that is not finite leaves the IOR's value as
		// it is, so materials at the defaults shade as before bit for bit (the formula gives 0.040000003 at 1.5).
		float GetDielectricF0(const MaterialProperties& properties);

		// The texture table index of one of a material's maps (TextureTable): given the map's handle, the index to use where it
		// has none (`missingIndex`) and where it is not uploaded yet (`loadingIndex`).
		using TextureIndexResolver = std::function<uint32_t(AssetHandle handle, uint32_t missingIndex, uint32_t loadingIndex)>;

		// The material's GPU data. Missing maps use neutral textures, maps still loading too, except emission (black until
		// the map arrives, so surfaces do not flash at full emissive strength).
		RenderData::MaterialData Build(const Material& material, const TextureIndexResolver& textureIndex);

	}

}
