#ifndef STRATA_RAY_HIT_SLANG
#define STRATA_RAY_HIT_SLANG

// What a ray hit, and how it is lit (Docs/DeveloperGuide.md, "Ray tracing"): GetHitSurface reads the surface from the geometry
// pool and the material's textures at the level of detail the ray's cone covers; ShadeHit lights it as the forward pass lights a
// pixel (Scene/Forward.frag.slang), with the shares its caller asks for. Shared by everything that traces: a caller chooses by
// HitLighting and never needs a change here.
//
// ST_RAY_HIT_FIELD (defined before the include) compiles the gather of global illumination's field in, for frames that join it;
// ST_GI_FIELD_NEAR_PROBES with it the near probes'. Without it hits take the reflection probes' and the sky's diffuse light.
//
// ST_RAY_HIT_RIPPLES compiles the materials' moving ripples in (AddRipples): the path tracer's, whose picture of water is judged
// beside the normal view's. Global illumination's rays light water as if it were flat, which their diffuse light does not show.
//
// What a hit does not have: ambient occlusion of the screen, decals, and fog, which lies along the ray and is its caller's. Nor does
// it know a reflection probe's capture, in which the forward pass draws no light surfaces' emission and no highlights
// (Scene/Forward.frag.slang's CaptureSwitches): nothing that traces runs in one.

#include "Include/AmbientOcclusionFit.slang"
#include "Include/PBR.slang"
#include "Include/RayTracing.slang"
#ifndef ST_AREA_LIGHT_SHADING
#define ST_AREA_LIGHT_SHADING
#endif
#include "Include/AreaLights.slang"
#ifdef ST_RAY_HIT_FIELD
#include "Include/GIField.slang"
#endif
#ifndef ST_REFLECTION_PROBE_SAMPLING
#define ST_REFLECTION_PROBE_SAMPLING
#endif
#include "Include/ReflectionProbes.slang"
#include "Include/IndirectLight.slang"

struct HitSurface
{
	float3 Position;        // Camera-relative, on the triangle to its vertices' own precision
	float OriginOffset;     // How far off the surface rays leaving it start (OffsetRayOrigin)
	float3 View;            // Back along the ray
	float3 GeometricNormal; // The triangle's, toward the ray
	float3 VertexNormal;    // The vertices' interpolated normal, on the same side: the surface as it is meant, without its facets
	float3 Normal;          // The shading normal (the normal map's), toward the ray
	float3 Albedo;
	float3 Emission;        // Nits
	float Metallic;
	float Roughness;        // Perceptual, as the material says and with HiddenSlopes
	float HiddenSlopes;     // SurfaceData's: of ripples too short for the ray's footprint
	float Occlusion;
	float F0;               // The dielectric's reflectance at normal incidence
	float Transmission;     // 0 when not transmissive
	ClearcoatData Coat;     // Its SpecularEnergy is ShadeHit's to fill
	uint MaterialIndex;     // Into u_Materials (its IOR, thickness and absorption for rays that go on through)
	uint MaterialFlags;     // ST_MATERIAL_*
	uint InstanceFlags;     // ST_INSTANCE_*
	uint EntityID;
	bool FrontFace;
};

// The floating point error of a hit's position is a few units in the last place of the largest numbers that go into it: the
// vertices times the instance's axes, and its translation from the camera. Rounding along the traversal adds as much again.
static const float c_RayOriginErrorScale = 32.0 * 1.1920929e-7;

HitSurface GetHitSurface(RayHit hit, float3 direction, RayCone cone)
{
	RayRecord record = u_RayRecords[hit.Record];
	InstanceData instance = u_Instances[hit.Record];
	MaterialData material = u_Materials[instance.MaterialIndex];
	uint3 vertices = LoadRayTriangle(record, hit.Primitive);
	float3 position0 = LoadRayPosition(vertices.x);
	float3 position1 = LoadRayPosition(vertices.y);
	float3 position2 = LoadRayPosition(vertices.z);
	float3 weights = float3(1.0 - hit.Barycentrics.x - hit.Barycentrics.y, hit.Barycentrics);

	HitSurface surface;
	surface.FrontFace = hit.FrontFace;
	surface.View = -direction;
	surface.MaterialIndex = instance.MaterialIndex;
	surface.MaterialFlags = material.Flags;
	surface.InstanceFlags = instance.Flags;
	surface.EntityID = instance.EntityID;
	surface.Position = TransformPositionRelative(instance, position0 * weights.x + position1 * weights.y + position2 * weights.z);
	float3 largest = max(abs(position0), max(abs(position1), abs(position2)));
	float3 translation = float3(instance.WorldRows[0].w, instance.WorldRows[1].w, instance.WorldRows[2].w) - u_Frame.CameraPosition.xyz;
	float3 magnitude = abs(translation) + float3(dot(abs(instance.WorldRows[0].xyz), largest), dot(abs(instance.WorldRows[1].xyz), largest),
		dot(abs(instance.WorldRows[2].xyz), largest));
	surface.OriginOffset = c_RayOriginErrorScale * max(magnitude.x, max(magnitude.y, magnitude.z));

	float side = hit.FrontFace ? 1.0 : -1.0;
	float3 frontNormal = normalize(TransformNormal(instance, cross(position1 - position0, position2 - position0)));
	surface.GeometricNormal = frontNormal * side;
	float3 normal0 = asfloat(u_RayAttributes.Load3(vertices.x * ST_RAY_ATTRIBUTE_STRIDE));
	float3 normal1 = asfloat(u_RayAttributes.Load3(vertices.y * ST_RAY_ATTRIBUTE_STRIDE));
	float3 normal2 = asfloat(u_RayAttributes.Load3(vertices.z * ST_RAY_ATTRIBUTE_STRIDE));
	float3 vertexNormal = TransformNormal(instance, normal0 * weights.x + normal1 * weights.y + normal2 * weights.z);
	// Vertex normals that cancel out leave the triangle's.
	if (!(dot(vertexNormal, vertexNormal) > 1e-20))
		vertexNormal = frontNormal;

	float3 footprintX;
	float3 footprintY;
	GetRayFootprint(direction, frontNormal, GetConeWidth(cone, hit.Distance), cone.Anisotropic, footprintX, footprintY);
	MaterialUV uv = GetRayMaterialUV(material, instance, vertices, TransformDirection(instance, position1 - position0), TransformDirection(instance, position2 - position0),
		surface.Position, frontNormal, weights, footprintX, footprintY);
	surface.Albedo = material.BaseColor.rgb * SampleMaterialTextureGrad(material.BaseColorMap, uv.UV, uv.Dx, uv.Dy).rgb;
	surface.Emission = material.Emissive.rgb;
	if (any(surface.Emission > float3(0.0)))
		surface.Emission *= SampleMaterialTextureGrad(material.EmissiveMap, uv.UV, uv.Dx, uv.Dy).rgb;

	surface.VertexNormal = normalize(vertexNormal) * side;
	surface.Normal = surface.VertexNormal;
	surface.Metallic = 0.0;
	surface.Roughness = 1.0;
	surface.HiddenSlopes = 0.0;
	surface.Occlusion = 1.0;
	surface.F0 = material.Absorption.w;
	surface.Transmission = 0.0;
	surface.Coat.Strength = 0.0;
	surface.Coat.Roughness = 0.0;
	surface.Coat.Normal = surface.Normal;
	surface.Coat.SpecularEnergy = 1.0;
	if ((material.Flags & ST_MATERIAL_UNLIT) != 0u)
		return surface;

	// As SampleMaterialMaps: a texture two maps name is read once.
	float4 roughnessSample = SampleMaterialTextureGrad(material.RoughnessMap, uv.UV, uv.Dx, uv.Dy);
	float4 metallicSample = roughnessSample;
	if (material.MetallicMap != material.RoughnessMap)
		metallicSample = SampleMaterialTextureGrad(material.MetallicMap, uv.UV, uv.Dx, uv.Dy);
	float4 occlusionSample = roughnessSample;
	if (material.OcclusionMap == material.MetallicMap)
		occlusionSample = metallicSample;
	else if (material.OcclusionMap != material.RoughnessMap)
		occlusionSample = SampleMaterialTextureGrad(material.OcclusionMap, uv.UV, uv.Dx, uv.Dy);
	surface.Roughness = clamp(material.Roughness * SelectMapChannel(roughnessSample, material.MapChannels & 3u), 0.0, 1.0);
	surface.Metallic = clamp(material.Metallic * SelectMapChannel(metallicSample, (material.MapChannels >> 2u) & 3u), 0.0, 1.0);
	surface.Occlusion = lerp(1.0, SelectMapChannel(occlusionSample, (material.MapChannels >> 4u) & 3u), material.OcclusionStrength);

	float4 tangent0 = asfloat(u_RayAttributes.Load4(vertices.x * ST_RAY_ATTRIBUTE_STRIDE + 12u));
	float4 tangent1 = asfloat(u_RayAttributes.Load4(vertices.y * ST_RAY_ATTRIBUTE_STRIDE + 12u));
	float4 tangent2 = asfloat(u_RayAttributes.Load4(vertices.z * ST_RAY_ATTRIBUTE_STRIDE + 12u));
	float4 vertexTangent = tangent0 * weights.x + tangent1 * weights.y + tangent2 * weights.z;
	float handedness = (instance.Flags & ST_INSTANCE_MIRRORED) != 0u ? -vertexTangent.w : vertexTangent.w;
	TangentFrame frame = GetTangentFrame(uv, vertexNormal, float4(TransformDirection(instance, vertexTangent.xyz), handedness));
	if (frame.Valid)
		surface.Normal = ApplyNormalSample(frame, SampleMaterialTextureGrad(material.NormalMap, uv.UV, uv.Dx, uv.Dy).xy, material.NormalScale) * side;
#ifdef ST_RAY_HIT_RIPPLES
	if ((material.Flags & ST_MATERIAL_RIPPLES) != 0u)
	{
		// Many rays through a pixel average the waves they meet themselves: only what is far smaller than it is taken out.
		static const float c_RippleFootprint = 0.25;
		float hiddenSlopes;
		surface.Normal = AddRipples(material, surface.Normal, surface.Position, footprintX * c_RippleFootprint, footprintY * c_RippleFootprint, hiddenSlopes);
		surface.Roughness = AddHiddenSlopes(surface.Roughness, hiddenSlopes);
		surface.HiddenSlopes = hiddenSlopes;
	}
#endif
	surface.Coat.Normal = surface.Normal;
	if ((material.Flags & ST_MATERIAL_CLEARCOAT) != 0u)
	{
		surface.Coat.Strength = clamp(material.Clearcoat * SampleMaterialTextureGrad(material.ClearcoatMap, uv.UV, uv.Dx, uv.Dy).r, 0.0, 1.0);
		surface.Coat.Roughness = clamp(material.ClearcoatRoughness * SampleMaterialTextureGrad(material.ClearcoatRoughnessMap, uv.UV, uv.Dx, uv.Dy).g, 0.0, 1.0);
		surface.Coat.Normal = surface.VertexNormal;
		if (frame.Valid)
			surface.Coat.Normal = ApplyNormalSample(frame, SampleMaterialTextureGrad(material.ClearcoatNormalMap, uv.UV, uv.Dx, uv.Dy).xy, 1.0) * side;
	}
	if ((material.Flags & ST_MATERIAL_TRANSMISSIVE) != 0u)
		surface.Transmission = clamp(material.Transmission * SampleMaterialTextureGrad(material.TransmissionMap, uv.UV, uv.Dx, uv.Dy).r, 0.0, 1.0);
	return surface;
}

// The light from beyond everything along a unit direction (what a ray that meets nothing sees): the sky's, blurred as a surface of
// `roughness` reflects it, or the constant ambient. Absolute luminance.
float3 GetSkyRadiance(float3 direction, float roughness)
{
	if (u_Frame.EnvironmentParams.w <= 0.0)
		return u_Frame.AmbientColor.rgb;
	return u_PrefilteredMap.SampleLevel(u_LinearClampSampler, RotateEnvironmentDirection(direction), roughness * u_Frame.EnvironmentParams.z).rgb
		* u_Frame.EnvironmentParams.x;
}

// What lights a hit (ShadeHit).
#define ST_HIT_LIGHT_SUN        1u  // The directional light
#define ST_HIT_LIGHT_SUN_SHADOW 2u  // ...where a shadow ray reaches it
#define ST_HIT_LIGHT_EMISSION   4u  // The surface's own
#define ST_HIT_LIGHT_INDIRECT   8u  // The field where it is joined (ST_RAY_HIT_FIELD), else the reflection probes' and the sky's diffuse light
#define ST_HIT_LIGHT_SPECULAR   16u // Highlights, and with ST_HIT_LIGHT_INDIRECT the reflections the probes and the sky hold: a hit traces none

struct HitLighting
{
	uint Flags;         // ST_HIT_LIGHT_*
	uint MaxLamps;      // The most point, spot and rect lights: those strongest at the hit (at most ST_RAY_LIGHT_CELL_LIGHTS)
	uint ShadowedLamps; // How many of them get a shadow ray, strongest first; the others light through walls
	uint ShadowMask;    // What stops the lights' rays: ST_RAY_SHADOW, or ST_RAY_WORLD_SHADOW for the world's light (rect lights' use the area bit beside it)
	uint ShadowFlags;   // ST_RAY_FORCE_OPAQUE or 0
	uint MaxCandidates; // TraceVisible's
	float ShadowSpread; // How much a shadow ray's cone widens per meter: 0 reads masks at their finest level, wider ones cheaper and softer
	float2 SunSample;   // Where on the sun's disk (in the unit disk; 0: its center) its ray goes, for soft shadows over many rays
	float2 LampSample;  // Where on a lamp: in the unit disk for a sized point or spot light, in [-1, 1] each way on a rect light's face
};

HitLighting MakeHitLighting(uint flags, uint maxLamps, uint shadowedLamps)
{
	HitLighting lighting;
	lighting.Flags = flags;
	lighting.MaxLamps = maxLamps;
	lighting.ShadowedLamps = shadowedLamps;
	lighting.ShadowMask = ST_RAY_SHADOW;
	lighting.ShadowFlags = 0u;
	lighting.MaxCandidates = 4u;
	lighting.ShadowSpread = 0.0;
	lighting.SunSample = float2(0.0, 0.0);
	lighting.LampSample = float2(0.0, 0.0);
	return lighting;
}

// Shadow rays of lights without a far end stop here.
static const float c_RaySunDistance = 10000.0;

void GetPerpendicularAxes(float3 direction, out float3 axisX, out float3 axisY)
{
	float3 across = abs(direction.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
	axisX = normalize(cross(across, direction));
	axisY = cross(direction, axisX);
}

// The list of the lights that may light a camera-relative point: where it starts in u_RayLightGrid, or ST_RAY_NO_LIGHT beyond the
// grid.
uint FindRayLights(float3 position)
{
	if (u_RayScene.Reach.z < 0.5)
		return ST_RAY_NO_LIGHT;
	float3 anchored = position + u_RayScene.LightAnchor.xyz;
	for (uint level = 0u; level < ST_RAY_LIGHT_LEVELS; level++)
	{
		float3 cell = floor((anchored - u_RayScene.LightLevels[level].xyz) / u_RayScene.LightLevels[level].w);
		if (all(cell >= float3(0.0)) && all(cell < float3(c_RayLightGridSize)))
			return GetRayLightCell(level, uint3(cell));
	}
	return ST_RAY_NO_LIGHT;
}

// A light of the scene as the forward pass reads it: camera-relative, its source's radius in SpotAngles.w.
LightData LoadRayLight(LightRecord record)
{
	LightData light;
	light.PositionRange = float4(record.PositionRange.xyz - u_Frame.CameraPosition.xyz, record.PositionRange.w);
	light.Color = record.Color;
	light.DirectionType = record.DirectionType;
	light.SpotAngles = float4(record.SpotAngles.xy, 0.0, record.Source.x);
	return light;
}

AreaLight LoadRayAreaLight(LightRecord record)
{
	LightShape shape;
	shape.AxisX = record.AxisX;
	shape.AxisY = record.AxisY;
	shape.Parameters = float4(record.Source.y, 4.0 * record.AxisX.w * record.AxisY.w, 0.0, 0.0);
	return LoadAreaLight(LoadRayLight(record), shape);
}

// How much a light sends to a hit's surface (0: nothing), to rank the lights of a cell there: what stands behind the face lights none of its bumps
// (GetBumpShare), and of the others the lobe that faces the light more counts.
float GetRayLightWeight(LightRecord record, SurfaceData surface, bool coated)
{
	float3 position = surface.Position;
	LightData light = LoadRayLight(record);
	float strength = max(light.Color.r, max(light.Color.g, light.Color.b));
	if (uint(light.DirectionType.w) >= ST_LIGHT_RECT)
	{
		AreaLight area = LoadRayAreaLight(record);
		if (GetAreaLightSide(position, area) == 0.0)
			return 0.0;
		float3 toLight = area.Center - position;
		float size = 4.0 * length(area.AxisX) * length(area.AxisY);
		return strength * GetAreaLightRangeWindow(position, area) * size / max(dot(toLight, toLight), size);
	}
	float3 toLight = light.PositionRange.xyz - position;
	float distanceSquared = dot(toLight, toLight);
	if (distanceSquared >= light.PositionRange.w * light.PositionRange.w)
		return 0.0;
	float attenuation = DistanceAttenuation(distanceSquared, light.Color.w);
	if (uint(light.DirectionType.w) == ST_LIGHT_SPOT)
		attenuation *= SpotAttenuation(-toLight, light.DirectionType.xyz, light.SpotAngles.x, light.SpotAngles.y);
	if (dot(surface.VertexNormal, toLight) <= 0.0)
		return 0.0;
	float facing = max(dot(surface.Normal, toLight), dot(surface.SpecularNormal, toLight)) / sqrt(max(distanceSquared, 1e-8));
	return strength * attenuation * (coated ? 1.0 : max(facing, 0.0));
}

// A hit's surface as lights shade it: what the BRDF table says of it and of its clear coat, and the shares of each kind of light.
struct HitShading
{
	SurfaceData Surface;
	ClearcoatData Coat;
	float NoV;
	float2 DFG;
	float CoatNoV;
	float2 CoatDFG;
	float DiffuseWeight;
	float SpecularWeight;
};

HitShading MakeHitShading(HitSurface hit, bool specular)
{
	HitShading shading;
	SurfaceData surface;
	surface.Position = hit.Position;
	surface.Normal = hit.Normal;
	surface.VertexNormal = hit.VertexNormal;
	surface.SpecularNormal = GetReflectingNormal(hit.Normal, hit.VertexNormal, hit.View);
	surface.View = hit.View;
	surface.Albedo = hit.Albedo;
	surface.Alpha = 1.0;
	surface.Metallic = hit.Metallic;
	surface.Roughness = hit.Roughness;
	surface.HiddenSlopes = hit.HiddenSlopes;
	surface.Occlusion = hit.Occlusion;
	surface.Emissive = hit.Emission;
	surface.F0 = lerp(float3(hit.F0), hit.Albedo, hit.Metallic);
	shading.NoV = max(dot(surface.SpecularNormal, surface.View), 1e-4);
	shading.DFG = u_BRDFLut.SampleLevel(u_LinearClampSampler, float2(shading.NoV, surface.Roughness), 0.0).rg;
	surface.SpecularEnergy = GetSpecularEnergy(surface.F0, shading.DFG);
	shading.Surface = surface;
	shading.Coat = hit.Coat;
	shading.CoatNoV = 1.0;
	shading.CoatDFG = float2(1.0, 0.0);
	if (shading.Coat.Strength > 0.0)
	{
		shading.Coat.Normal = GetReflectingNormal(hit.Coat.Normal, hit.VertexNormal, hit.View);
		shading.CoatNoV = max(dot(shading.Coat.Normal, surface.View), 1e-4);
		shading.CoatDFG = u_BRDFLut.SampleLevel(u_LinearClampSampler, float2(shading.CoatNoV, shading.Coat.Roughness), 0.0).rg;
		shading.Coat.SpecularEnergy = GetSpecularEnergy(float3(c_ClearcoatF0), shading.CoatDFG).x;
	}
	shading.SpecularWeight = specular ? 1.0 : 0.0;
	shading.DiffuseWeight = 1.0 - hit.Transmission;
	return shading;
}

// The light a surface sends back of a light in one direction, its coat's included.
float3 ShadeDirection(HitShading shading, float3 toLight, float3 radiance, float sourceAlpha2)
{
	float3 light = EvaluateLightWeighted(shading.Surface, toLight, radiance, shading.DiffuseWeight, shading.SpecularWeight, sourceAlpha2);
	if (shading.Coat.Strength > 0.0)
	{
		float baseWeight;
		float3 coatLight = EvaluateClearcoat(shading.Coat, shading.Surface.VertexNormal, shading.Surface.View, toLight, radiance, sourceAlpha2, baseWeight);
		light = light * baseWeight + coatLight * shading.SpecularWeight;
	}
	return light;
}

// The light a surface sends back of a point, spot or rect light that nothing hides.
float3 ShadeUnhiddenLamp(HitShading shading, LightRecord record)
{
	LightData light = LoadRayLight(record);
	if (uint(light.DirectionType.w) >= ST_LIGHT_RECT)
	{
		return ShadeAreaLight(shading.Surface, shading.Coat, shading.CoatDFG, shading.DFG, shading.DiffuseWeight, LoadRayAreaLight(record),
			shading.SpecularWeight);
	}
	float3 toLight = light.PositionRange.xyz - shading.Surface.Position;
	float distanceSquared = dot(toLight, toLight);
	float attenuation = DistanceAttenuation(distanceSquared, light.Color.w);
	if (uint(light.DirectionType.w) == ST_LIGHT_SPOT)
		attenuation *= SpotAttenuation(-toLight, light.DirectionType.xyz, light.SpotAngles.x, light.SpotAngles.y);
	return ShadeDirection(shading, normalize(toLight), light.Color.rgb * attenuation, GetSourceLobeAlpha2(light.SpotAngles.w, distanceSquared));
}

// Where a hit's shadow ray to a light goes: the point `lampSample` names (HitLighting::LampSample).
float3 GetLampTarget(HitSurface hit, LightRecord record, float2 lampSample)
{
	LightData light = LoadRayLight(record);
	float3 target = light.PositionRange.xyz;
	if (uint(light.DirectionType.w) >= ST_LIGHT_RECT)
	{
		AreaLight area = LoadRayAreaLight(record);
		target = area.Center + area.AxisX * lampSample.x + area.AxisY * lampSample.y;
	}
	else if (light.SpotAngles.w > 0.0)
	{
		float3 axisX;
		float3 axisY;
		GetPerpendicularAxes(normalize(target - hit.Position), axisX, axisY);
		target += (axisX * lampSample.x + axisY * lampSample.y) * light.SpotAngles.w;
	}
	return target;
}

// Whether a point of a light is seen from a hit; what a light that casts no shadows lights, it lights through everything.
bool IsLampSeen(HitSurface hit, LightRecord record, float3 target, HitLighting lighting)
{
	if (record.SpotAngles.w <= 0.5)
		return true;
	uint shadowMask = lighting.ShadowMask;
	uint shadowFlags = lighting.ShadowFlags;
	if (uint(record.DirectionType.w) >= ST_LIGHT_RECT)
	{
		// A rect light's own panel lies on its face: light surfaces stop none of its rays.
		if (shadowMask == ST_RAY_SHADOW)
			shadowMask = ST_RAY_AREA_SHADOW;
		else if (shadowMask == ST_RAY_WORLD_SHADOW)
			shadowMask = ST_RAY_WORLD_AREA_SHADOW;
	}
	else
	{
		// What a point or spot light sees from its front stops its light, as in its shadow maps (SceneRenderer::DrawLocalShadows): the
		// bulb, shade or fitting it stands in shows it its back and does not. A rect light's maps hold both sides.
		shadowFlags |= ST_RAY_CULL_FRONT_FACES;
	}
	float3 toTarget = target - hit.Position;
	float distance = length(toTarget);
	float3 ray = toTarget / max(distance, 1e-6);
	// The lamp's own housing is within the shadow maps' near plane (SceneRendererLocalShadows.cpp), which casts none.
	float nearest = min(clamp(record.PositionRange.w * 0.001, 0.005, 0.1), distance * 0.5);
	return dot(hit.GeometricNormal, ray) > 0.0 && TraceVisible(OffsetRayOrigin(hit.Position, hit.GeometricNormal, hit.OriginOffset, ray), ray, 0.0,
		distance - nearest, MakeRayCone(0.0, lighting.ShadowSpread), shadowMask, shadowFlags, lighting.MaxCandidates);
}

// The light a hit's surface sends back along its ray: absolute luminance, before pre-exposure.
float3 ShadeHit(HitSurface hit, HitLighting lighting)
{
	float3 emission = (lighting.Flags & ST_HIT_LIGHT_EMISSION) != 0u ? hit.Emission : float3(0.0);
	if ((hit.MaterialFlags & ST_MATERIAL_UNLIT) != 0u)
		return (lighting.Flags & ST_HIT_LIGHT_EMISSION) != 0u ? hit.Albedo + hit.Emission : float3(0.0);

	HitShading shading = MakeHitShading(hit, (lighting.Flags & ST_HIT_LIGHT_SPECULAR) != 0u);
	SurfaceData surface = shading.Surface;
	ClearcoatData coat = shading.Coat;
	float NoV = shading.NoV;
	float2 dfg = shading.DFG;
	float coatNoV = shading.CoatNoV;
	float2 coatDFG = shading.CoatDFG;
	float diffuseWeight = shading.DiffuseWeight;
	float specularWeight = shading.SpecularWeight;
	float3 color = float3(0.0);

	if ((lighting.Flags & ST_HIT_LIGHT_SUN) != 0u && u_Frame.DirectionalLightDirection.w > 0.0)
	{
		float3 toSun = -u_Frame.DirectionalLightDirection.xyz;
		float3 light = ShadeDirection(shading, toSun, u_Frame.DirectionalLightColor.rgb, u_Frame.ReflectionParams.w);
		if ((lighting.Flags & ST_HIT_LIGHT_SUN_SHADOW) != 0u && any(light > float3(0.0)))
		{
			float3 axisX;
			float3 axisY;
			GetPerpendicularAxes(toSun, axisX, axisY);
			float3 ray = normalize(toSun + (axisX * lighting.SunSample.x + axisY * lighting.SunSample.y) * u_Frame.ShadowParams.x);
			// A face turned from the sun shadows itself; the triangle's own normal decides, where the vertices' are smoothed.
			if (dot(hit.GeometricNormal, ray) <= 0.0 || !TraceVisible(OffsetRayOrigin(hit.Position, hit.GeometricNormal, hit.OriginOffset, ray), ray, 0.0,
					c_RaySunDistance, MakeRayCone(0.0, lighting.ShadowSpread), lighting.ShadowMask, lighting.ShadowFlags, lighting.MaxCandidates))
				light = float3(0.0);
		}
		color += light;
	}

	uint list = lighting.MaxLamps > 0u ? FindRayLights(hit.Position) : ST_RAY_NO_LIGHT;
	if (list != ST_RAY_NO_LIGHT)
	{
		uint found = 0u;
		uint lamps[ST_RAY_LIGHT_CELL_LIGHTS] = {};
		float weights[ST_RAY_LIGHT_CELL_LIGHTS] = {};
		for (uint entry = 0u; entry < ST_RAY_LIGHT_CELL_LIGHTS; entry++)
		{
			uint index = u_RayLightGrid[list + entry];
			if (index == ST_RAY_NO_LIGHT)
				break;
			float weight = GetRayLightWeight(u_RayLightRecords[index], surface, coat.Strength > 0.0);
			if (weight > 0.0)
			{
				lamps[found] = index;
				weights[found] = weight;
				found++;
			}
		}
		uint taken = min(found, lighting.MaxLamps);
		for (uint lamp = 0u; lamp < taken; lamp++)
		{
			// The strongest left; of equal ones, the first in the cell.
			uint strongest = 0u;
			for (uint candidate = 1u; candidate < found; candidate++)
			{
				if (weights[candidate] > weights[strongest])
					strongest = candidate;
			}
			weights[strongest] = -1.0;
			LightRecord record = u_RayLightRecords[lamps[strongest]];
			float3 radiance = ShadeUnhiddenLamp(shading, record);
			if (lamp < lighting.ShadowedLamps && any(radiance > float3(0.0)) && !IsLampSeen(hit, record, GetLampTarget(hit, record, lighting.LampSample), lighting))
				radiance = float3(0.0);
			color += radiance;
		}
	}

	if ((lighting.Flags & ST_HIT_LIGHT_INDIRECT) != 0u)
	{
		// Scene/Forward.frag.slang's GetIndirectInputs without the screen's shares.
		IndirectInputs inputs;
		inputs.DiffuseOcclusion = surface.Occlusion;
		inputs.DiffuseOcclusionColor = u_Frame.AOParams.y > 0.0 ? AOMultiBounce(surface.Occlusion, surface.Albedo * (1.0 - surface.Metallic))
			: float3(surface.Occlusion);
		inputs.DiffuseWeight = diffuseWeight;
		inputs.GeometricNormal = hit.VertexNormal;
		ImageLobe lobe = GetImageLobe(reflect(-surface.View, surface.SpecularNormal), surface.SpecularNormal, surface.VertexNormal, surface.Roughness);
		inputs.SpecularColor = (surface.F0 * dfg.x + dfg.y) * surface.SpecularEnergy;
		inputs.Probes.Irradiance = float3(0.0);
		inputs.Probes.Radiance = float3(0.0);
		inputs.Probes.Weight = 0.0;
		if (u_ProbeCounts.x > 0u)
			inputs.Probes = EvaluateReflectionProbes(surface.Position, surface.Normal, lobe.Direction, lobe.Roughness);
		inputs.Sky = 1.0 - inputs.Probes.Weight;
		inputs.ScreenReflection = float4(0.0);
		inputs.ScreenReflectionOcclusion = 1.0;
		inputs.Environment = u_Frame.EnvironmentParams.w > 0.0;
		inputs.SkyIrradiance = float3(0.0);
		inputs.SkyRadiance = float3(0.0);
		if (inputs.Environment)
		{
			inputs.SkyIrradiance = u_IrradianceMap.SampleLevel(u_LinearClampSampler, RotateEnvironmentDirection(surface.Normal), 0.0).rgb;
			inputs.SkyRadiance = u_PrefilteredMap.SampleLevel(u_LinearClampSampler, RotateEnvironmentDirection(lobe.Direction),
				lobe.Roughness * u_Frame.EnvironmentParams.z).rgb;
		}
		inputs.Form = inputs.Probes.Weight > 0.0 ? ST_INDIRECT_PROBES : inputs.Environment ? ST_INDIRECT_SKY : ST_INDIRECT_AMBIENT;
		inputs.SpecularOcclusion = inputs.Form == ST_INDIRECT_AMBIENT ? 1.0
			: clamp(pow(NoV + surface.Occlusion, exp2(-16.0 * surface.Roughness - 1.0)) - 1.0 + surface.Occlusion, 0.0, 1.0);
		inputs.FieldWeight = 0.0;
		inputs.FieldIrradiance = float3(0.0);
		inputs.FieldOpen = 1.0;
		inputs.FieldOcclusion = surface.Occlusion;
#ifdef ST_RAY_HIT_FIELD
		if (u_Frame.ReflectionParams.y > 0.0)
		{
			float openShare;
			float4 field = SampleIrradianceField(u_Samplers[0], surface.Position, hit.VertexNormal, surface.Normal, surface.View, true, openShare);
			float3 fieldLight = field.rgb;
			if (field.a > 0.0)
				fieldLight = ApplyNeverBlack(u_Samplers[0], surface.Position, hit.VertexNormal, surface.Normal, surface.View, fieldLight);
			inputs.FieldWeight = field.a;
			inputs.FieldIrradiance = fieldLight * (u_Frame.ReflectionParams.z / ST_GI_RADIANCE_SCALE);
			inputs.FieldOpen = openShare;
		}
#endif
		float3 specular = specularWeight > 0.0 ? GatherIndirectSpecular(inputs) : float3(0.0);
		// Diffuse light that passes through a transmissive surface is not scattered (the glass form's ScatterDiffuse).
		float3 diffuse = GatherIndirectDiffuse(inputs, surface) * diffuseWeight * (1.0 - inputs.FieldWeight);
		float3 indirect = ComposeIndirect(inputs, diffuse, specular);
		if (inputs.FieldWeight > 0.0)
			indirect += GatherIndirectField(inputs, surface) * diffuseWeight * inputs.FieldWeight;
		if (coat.Strength > 0.0)
		{
			float coatReflectance = coat.Strength * (c_ClearcoatF0 * coatDFG.x + coatDFG.y) * coat.SpecularEnergy;
			indirect *= 1.0 - coatReflectance;
			if (specularWeight > 0.0)
			{
				ImageLobe coatLobe = GetImageLobe(reflect(-surface.View, coat.Normal), coat.Normal, surface.VertexNormal, coat.Roughness);
				ProbeLight probes;
				probes.Irradiance = float3(0.0);
				probes.Radiance = float3(0.0);
				probes.Weight = 0.0;
				if (u_ProbeCounts.x > 0u)
					probes = EvaluateReflectionProbes(surface.Position, coat.Normal, coatLobe.Direction, coatLobe.Roughness);
				float coatOcclusion = clamp(pow(coatNoV + surface.Occlusion, exp2(-16.0 * coat.Roughness - 1.0)) - 1.0 + surface.Occlusion, 0.0, 1.0);
				indirect += (probes.Radiance + GetSkyRadiance(coatLobe.Direction, coatLobe.Roughness) * (1.0 - probes.Weight)) * coatReflectance * coatOcclusion;
			}
		}
		color += indirect;
	}
	if (coat.Strength > 0.0)
		emission *= 1.0 - ClearcoatFresnel(coat, coatNoV);
	return color + emission;
}

#endif
