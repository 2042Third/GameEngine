#ifndef STRATA_DECALS_SLANG
#define STRATA_DECALS_SLANG

// Decals (DecalComponent): materials projected onto the opaque, lit surfaces inside boxes, read by the forward pass's decal forms
// (Scene/ForwardDecals.frag and its twins, ST_DECALS) before they shade. The frame's decals in view are in u_Decals in drawing
// order (the lowest SortOrder first: SceneRenderer::CollectDecals, both draw paths), and Scene/DecalClusters.comp lists those
// that reach each light cluster in u_ClusterDecals: a count, then up to ST_DECALS_PER_CLUSTER indices, the topmost first, so a
// full cluster keeps the decals that lie on top. A pixel walks its cluster's list from the bottom up and lays each decal over
// what lies below it ("over" composition, per channel: base color, normal, roughness with metallic, emission); the surface's
// own values show through what the decals leave uncovered. Occlusion is the surface's geometry, which paint does not fill: the
// decals' occlusion maps darken the surface's own occlusion by their coverage and never take it away.

#include "Include/Scene.slang"
#include "Include/Clusters.slang"
#include "Include/MaterialTextures.slang"

// RenderData::c_MaxDecalsPerCluster and c_DecalAffects*.
#define ST_DECALS_PER_CLUSTER 32u
#define ST_DECAL_AFFECTS_COLOR    1u
#define ST_DECAL_AFFECTS_NORMAL   2u
#define ST_DECAL_AFFECTS_SURFACE  4u
#define ST_DECAL_AFFECTS_EMISSION 8u

// RenderData::DecalData, as the frame uploads it: the box's center relative to the camera.
struct DecalData
{
	float4 AxisX;    // xyz: the box's u per meter, w: the center's camera-relative x
	float4 AxisY;    // xyz: the projection's depth per meter (along the box's top face's normal), w: y
	float4 AxisZ;    // xyz: the box's v per meter, w: z
	float4 Fades;    // x: opacity, y: cosine where the normal fade starts, z: edge fade's rate (0: none), w: fade end distance (0: none)
	uint4 Material;  // x: material slot, y: ST_DECAL_AFFECTS_* flags, z: fade start distance (float bits)
};

StructuredBuffer<DecalData> u_Decals : register(t67);
StructuredBuffer<uint> u_ClusterDecals : register(t68);

// The decals laid over a pixel, each channel premultiplied by its coverage: rgb (or xyz) what the decals give, a (or w) how much
// of the surface's own value they cover.
struct DecalLayers
{
	float4 Color;    // The base color
	float4 Normal;   // The shading normal (world space)
	// x: roughness, y: metallic, w: their coverage; z: the factor the surface's occlusion is multiplied by (1: none; the
	// decals' occlusion after their materials' strength, each by its coverage)
	float4 Surface;
	float4 Emission; // The emission (luminance)
};

DecalLayers GetNoDecals()
{
	DecalLayers layers;
	layers.Color = float4(0.0);
	layers.Normal = float4(0.0);
	layers.Surface = float4(0.0, 0.0, 1.0, 0.0);
	layers.Emission = float4(0.0);
	return layers;
}

float4 LayDecalOver(float4 below, float4 value, float coverage)
{
	return below * (1.0 - coverage) + float4(value.xyz, 1.0) * coverage;
}

// The surface's value under the decals' layer.
float3 ApplyDecalLayer(float3 surface, float4 layer)
{
	return surface * (1.0 - layer.w) + layer.xyz;
}

float ApplyDecalValue(float surface, float value, float coverage)
{
	return surface * (1.0 - coverage) + value;
}

// Outside every decal's normal (coverage 0) the surface's own, to the bit.
float3 ApplyDecalNormal(float3 surface, float4 layer)
{
	if (layer.w <= 0.0)
		return surface;
	float3 normal = surface * (1.0 - layer.w) + layer.xyz;
	float normalLength = length(normal);
	return normalLength > 1e-5 ? normal / normalLength : surface;
}

// The decals over a pixel at `relativePosition` (camera-relative) on a surface of interpolated normal `vertexNormal` (the
// triangle's own facing `frontFacing`), at `pixel` (framebuffer coordinates). Takes derivatives of the position, then reads the
// decals' textures with explicit gradients (pixels of a quad may walk other decals): call it in control flow uniform over a quad,
// before any discard.
DecalLayers GatherDecals(float3 relativePosition, float3 vertexNormal, bool frontFacing, float2 pixel)
{
	float3 positionDx = ddx(relativePosition);
	float3 positionDy = ddy(relativePosition);
	DecalLayers layers = GetNoDecals();
	if (u_Frame.LightCounts.z == 0u)
		return layers;

	float3 normal = normalize(vertexNormal) * (frontFacing ? 1.0 : -1.0);
	float viewDepth = -(mul(u_Frame.View, float4(relativePosition, 1.0))).z;
	uint base = GetClusterIndex(pixel, viewDepth) * (ST_DECALS_PER_CLUSTER + 1u);
	uint count = min(u_ClusterDecals[base], ST_DECALS_PER_CLUSTER);
	float distance = length(relativePosition);
	for (uint entry = count; entry > 0u; entry--)
	{
		DecalData decal = u_Decals[u_ClusterDecals[base + entry]];
		float3 offset = relativePosition - float3(decal.AxisX.w, decal.AxisY.w, decal.AxisZ.w);
		float3 box = float3(dot(decal.AxisX.xyz, offset), dot(decal.AxisY.xyz, offset), dot(decal.AxisZ.xyz, offset));
		if (any(abs(box) > float3(0.5)))
			continue;
		// Surfaces turned away from the projection fade from the normal fade's angle to a right angle, the box's top and bottom
		// over the edge fade, and the whole decal between its fade distances.
		float fade = decal.Fades.x * saturate(dot(normal, normalize(decal.AxisY.xyz)) / max(decal.Fades.y, 1e-4));
		if (decal.Fades.z > 0.0)
			fade *= saturate((0.5 - abs(box.y)) * decal.Fades.z);
		if (decal.Fades.w > 0.0)
		{
			float fadeStart = asfloat(decal.Material.z);
			fade *= saturate((decal.Fades.w - distance) / max(decal.Fades.w - fadeStart, 1e-4));
		}
		if (fade <= 0.0)
			continue;

		MaterialData material = u_Materials[decal.Material.x];
		float2 tiling = material.UVTransform.xy;
		MaterialUV uv;
		uv.UV = (box.xz + 0.5) * tiling + material.UVTransform.zw;
		uv.Dx = float2(dot(decal.AxisX.xyz, positionDx), dot(decal.AxisZ.xyz, positionDx)) * tiling;
		uv.Dy = float2(dot(decal.AxisX.xyz, positionDy), dot(decal.AxisZ.xyz, positionDy)) * tiling;
		// The texture's u runs along the box's X axis and its v along -cross(normal, u), as a box projection's (its frame's sign
		// -1): the box's Z on a surface facing the projection.
		uv.Tangent = decal.AxisX.xyz;
		uv.Box = true;
		float4 baseColor = material.BaseColor * SampleMaterialTexture(material.BaseColorMap, uv);
		float coverage = saturate(baseColor.a * fade);
		if (coverage <= 0.0)
			continue;
		uint affects = decal.Material.y;
		if ((affects & ST_DECAL_AFFECTS_COLOR) != 0u)
			layers.Color = LayDecalOver(layers.Color, float4(baseColor.rgb, 1.0), coverage);
		if ((affects & ST_DECAL_AFFECTS_NORMAL) != 0u)
		{
			float3 mapped = GetMappedNormal(material.NormalMap, material.NormalScale, uv, normal, float4(0.0), true);
			layers.Normal = LayDecalOver(layers.Normal, float4(mapped, 1.0), coverage);
		}
		if ((affects & ST_DECAL_AFFECTS_SURFACE) != 0u)
		{
			MaterialMapValues maps = SampleMaterialMaps(material, uv, true);
			float occlusion = layers.Surface.z * lerp(1.0, lerp(1.0, maps.Occlusion, material.OcclusionStrength), coverage);
			layers.Surface = LayDecalOver(layers.Surface, float4(clamp(material.Roughness * maps.Roughness, 0.0, 1.0),
				clamp(material.Metallic * maps.Metallic, 0.0, 1.0), 0.0, 1.0), coverage);
			layers.Surface.z = occlusion;
		}
		if ((affects & ST_DECAL_AFFECTS_EMISSION) != 0u)
		{
			float3 emission = material.Emissive.rgb * SampleMaterialTexture(material.EmissiveMap, uv).rgb;
			layers.Emission = LayDecalOver(layers.Emission, float4(emission, 1.0), coverage);
		}
	}
	return layers;
}

#endif
