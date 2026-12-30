#include "stpch.h"
#include "Strata/Renderer/MaterialData.h"

#include "Strata/Renderer/GPUSceneData.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/MaterialRipples.h"
#include "Strata/Renderer/TextureTable.h"

#include <algorithm>
#include <cmath>

namespace Strata::MaterialGPU
{

	uint32_t GetFlags(const MaterialProperties& properties)
	{
		// Glass is drawn by the transparent pass (after the copy of what lies behind it), whatever its alpha mode.
		const bool transmissive = IsTransmissive(properties);
		return RenderData::c_CullMaterialAvailable | (properties.DoubleSided ? RenderData::c_CullMaterialDoubleSided : 0u)
			| (properties.AlphaMode == MaterialAlphaMode::Mask ? RenderData::c_CullMaterialAlphaMask : 0u)
			| (properties.AlphaMode == MaterialAlphaMode::Blend || transmissive ? RenderData::c_CullMaterialTransparent : 0u)
			| (transmissive ? RenderData::c_CullMaterialTransmissive : 0u)
			| (properties.UVProjection != MaterialUVProjection::Mesh ? RenderData::c_CullMaterialBoxProjected : 0u)
			| (MaterialRipples::HasRipples(properties) ? RenderData::c_CullMaterialRipples : 0u)
			| (HasClearcoat(properties) ? RenderData::c_CullMaterialCoated : 0u);
	}

	uint32_t GetProjectionFlags(MaterialUVProjection projection)
	{
		switch (projection)
		{
			case MaterialUVProjection::BoxObject:
				return RenderData::c_MaterialBoxObject;
			case MaterialUVProjection::BoxWorld:
				return RenderData::c_MaterialBoxWorld;
			case MaterialUVProjection::Mesh:
				break;
		}
		return 0u;
	}

	RenderData::BoxWorldOffset GetBoxWorldOffset(const glm::vec3& cameraPosition, const glm::vec2& tiling)
	{
		// The product in double is exact enough for any camera within the supported 20 km and any tiling (a float times a float
		// fits a double's mantissa); only its fraction is uploaded, a number of whole tiles away, which a float holds to about
		// 1e-7 of a tile.
		const auto fraction = [](float position, float scale)
		{
			const double tiles = static_cast<double>(position) * static_cast<double>(scale);
			if (!std::isfinite(tiles))
				return 0.0f;
			const double whole = std::floor(tiles);
			// A fraction that rounds up to 1 in float is the next whole tile.
			const float value = static_cast<float>(tiles - whole);
			return value < 1.0f ? value : 0.0f;
		};
		return RenderData::BoxWorldOffset(fraction(cameraPosition.x, tiling.x), fraction(cameraPosition.y, tiling.y), fraction(cameraPosition.z, tiling.x),
			fraction(cameraPosition.z, tiling.y));
	}

	std::array<AssetHandle, c_TextureMapCount> GetTextureMaps(const MaterialProperties& properties)
	{
		return { properties.BaseColorMap, properties.RoughnessMap, properties.MetallicMap, properties.NormalMap, properties.OcclusionMap,
			properties.EmissiveMap, properties.ClearcoatMap, properties.ClearcoatRoughnessMap, properties.ClearcoatNormalMap, properties.TransmissionMap };
	}

	bool HasClearcoat(const MaterialProperties& properties)
	{
		return !properties.Unlit && properties.Clearcoat > 0.0f;
	}

	bool IsTransmissive(const MaterialProperties& properties)
	{
		return !properties.Unlit && properties.Transmission > 0.0f;
	}

	glm::vec3 GetAbsorption(const MaterialProperties& properties)
	{
		const float distance = properties.AttenuationDistance;
		if (!(distance > 0.0f) || !std::isfinite(distance))
			return glm::vec3(0.0f);
		// A channel the color removes entirely absorbs as if it kept a ten-thousandth after the distance.
		const glm::vec3 color = glm::clamp(properties.AttenuationColor, glm::vec3(1.0e-4f), glm::vec3(1.0f));
		const glm::vec3 absorption = -glm::log(color) / distance;
		return std::isfinite(absorption.x) && std::isfinite(absorption.y) && std::isfinite(absorption.z) ? absorption : glm::vec3(0.0f);
	}

	float GetDielectricF0(const MaterialProperties& properties)
	{
		constexpr float c_DefaultF0 = 0.04f; // Glass (1.5): written out, as the formula rounds it to 0.040000003
		float f0 = c_DefaultF0;
		if (properties.IOR != 1.5f && std::isfinite(properties.IOR))
		{
			const float index = std::clamp(properties.IOR, 1.0f, 3.0f);
			const float ratio = (index - 1.0f) / (index + 1.0f);
			f0 = ratio * ratio;
		}
		// The default 1 leaves it as it is, bit for bit.
		if (properties.Specular == 1.0f || !std::isfinite(properties.Specular))
			return f0;
		return std::min(f0 * std::max(properties.Specular, 0.0f), 1.0f);
	}

	RenderData::MaterialData Build(const Material& material, const TextureIndexResolver& textureIndex)
	{
		const MaterialProperties& properties = material.GetProperties();
		RenderData::MaterialData data = {};
		data.BaseColor = properties.BaseColor;
		data.Emissive = glm::vec4(properties.EmissiveColor * properties.EmissiveIntensity, 0.0f);
		data.Metallic = properties.Metallic;
		data.Roughness = properties.Roughness;
		data.NormalScale = properties.NormalScale;
		data.OcclusionStrength = properties.OcclusionStrength;
		data.AlphaCutoff = properties.AlphaCutoff;
		data.Flags = (properties.AlphaMode == MaterialAlphaMode::Mask ? RenderData::c_MaterialAlphaMask : 0u)
			| (properties.AlphaMode == MaterialAlphaMode::Blend ? RenderData::c_MaterialAlphaBlend : 0u)
			| (properties.Unlit ? RenderData::c_MaterialUnlit : 0u)
			| (properties.DoubleSided ? RenderData::c_MaterialDoubleSided : 0u)
			| (HasClearcoat(properties) ? RenderData::c_MaterialClearcoat : 0u)
			| (IsTransmissive(properties) ? RenderData::c_MaterialTransmissive : 0u)
			| (MaterialRipples::HasRipples(properties) ? RenderData::c_MaterialRipples : 0u)
			| GetProjectionFlags(properties.UVProjection);
		data.UVTransform = glm::vec4(properties.UVTiling, properties.UVOffset);
		data.BaseColorMap = textureIndex(properties.BaseColorMap, TextureTable::c_White, TextureTable::c_White);
		data.RoughnessMap = textureIndex(properties.RoughnessMap, TextureTable::c_White, TextureTable::c_White);
		data.MetallicMap = textureIndex(properties.MetallicMap, TextureTable::c_White, TextureTable::c_White);
		auto channel = [](MaterialChannel value) { return static_cast<uint32_t>(value) & 3u; };
		data.MapChannels = (channel(properties.RoughnessChannel) << RenderData::c_MaterialRoughnessChannelShift)
			| (channel(properties.MetallicChannel) << RenderData::c_MaterialMetallicChannelShift)
			| (channel(properties.OcclusionChannel) << RenderData::c_MaterialOcclusionChannelShift);
		data.NormalMap = textureIndex(properties.NormalMap, TextureTable::c_FlatNormal, TextureTable::c_FlatNormal);
		data.OcclusionMap = textureIndex(properties.OcclusionMap, TextureTable::c_White, TextureTable::c_White);
		data.EmissiveMap = textureIndex(properties.EmissiveMap, TextureTable::c_White, TextureTable::c_Black);
		data.Clearcoat = HasClearcoat(properties) ? std::min(properties.Clearcoat, 1.0f) : 0.0f;
		data.ClearcoatRoughness = std::clamp(properties.ClearcoatRoughness, 0.0f, 1.0f);
		data.Transmission = IsTransmissive(properties) ? std::min(properties.Transmission, 1.0f) : 0.0f;
		data.IOR = std::max(properties.IOR, 1.0f);
		data.Thickness = std::max(properties.Thickness, 0.0f);
		data.ClearcoatMap = textureIndex(properties.ClearcoatMap, TextureTable::c_White, TextureTable::c_White);
		data.ClearcoatRoughnessMap = textureIndex(properties.ClearcoatRoughnessMap, TextureTable::c_White, TextureTable::c_White);
		data.ClearcoatNormalMap = textureIndex(properties.ClearcoatNormalMap, TextureTable::c_FlatNormal, TextureTable::c_FlatNormal);
		data.TransmissionMap = textureIndex(properties.TransmissionMap, TextureTable::c_White, TextureTable::c_White);
		data.Absorption = glm::vec4(GetAbsorption(properties), GetDielectricF0(properties));
		return data;
	}

}
