#include "Include/RayHit.slang"

// Diagnostic shader (SceneRenderOptions::RayTracing's Queries): traces a list of rays through the frame's scene and returns what each
// met and the light it sends back, for tests and tools. RenderData::RayQueryInput and RayQueryResult are its layouts.
// Debug/ShadeRaysField.comp (ST_RAY_HIT_FIELD) reads global illumination's field, in frames that join it, and
// Debug/ShadeRaysFieldNear.comp (ST_GI_FIELD_NEAR_PROBES with it) its near probes too, in frames that have them.

struct RayQueryInput
{
	float3 Origin;
	float MinDistance;
	float3 Direction;
	float MaxDistance;
	uint Mask;
	uint Flags;
	uint MaxCandidates;
	float ConeSpread;
	uint LightFlags;
	uint MaxLamps;
	uint ShadowedLamps;
	uint ShadowMask;
	float2 SunSample;
	float2 LampSample;
	uint ShadowFlags;
	uint ShadowCandidates;
	float ShadowSpread;
	uint Padding;
};
#define ST_RAY_QUERY_ANY_HIT 4u

struct RayQueryResult
{
	float3 Position;
	float Distance;
	float3 GeometricNormal;
	uint EntityID;
	float3 Normal;
	uint Instance;
	float3 Albedo;
	uint Primitive;
	float3 Emission;
	float Roughness;
	float3 Radiance;
	float Metallic;
	float OriginOffset;
	uint FrontFace;
	float2 Barycentrics;
};

struct ShadeRaysParameters
{
	uint Count;
};
StructuredBuffer<RayQueryInput> u_Queries : register(t90, space3);
RWStructuredBuffer<RayQueryResult> o_Results : register(u0, space3);
[[vk::push_constant]] ConstantBuffer<ShadeRaysParameters> u_Parameters;

[numthreads(64, 1, 1)]
void main(uint3 globalID : SV_DispatchThreadID)
{
	uint index = globalID.x;
	if (index >= u_Parameters.Count)
		return;
	RayQueryInput query = u_Queries[index];
	RayQueryResult result = (RayQueryResult)0;
	result.Distance = -1.0;
	RayCone cone = MakeRayCone(0.0, query.ConeSpread);
	uint flags = query.Flags & (ST_RAY_CULL_BACK_FACES | ST_RAY_FORCE_OPAQUE);
	if ((query.Flags & ST_RAY_QUERY_ANY_HIT) != 0u)
	{
		if (!TraceVisible(query.Origin, query.Direction, query.MinDistance, query.MaxDistance, cone, query.Mask, flags, query.MaxCandidates))
			result.Distance = 0.0;
		o_Results[index] = result;
		return;
	}
	RayHit hit = TraceClosest(query.Origin, query.Direction, query.MinDistance, query.MaxDistance, cone, query.Mask, flags, query.MaxCandidates);
	if (hit.Hit)
	{
		HitSurface surface = GetHitSurface(hit, query.Direction, cone);
		result.Position = surface.Position;
		result.Distance = hit.Distance;
		result.GeometricNormal = surface.GeometricNormal;
		result.EntityID = surface.EntityID;
		result.Normal = surface.Normal;
		result.Instance = hit.Record;
		result.Albedo = surface.Albedo;
		result.Primitive = hit.Primitive;
		result.Emission = surface.Emission;
		result.Roughness = surface.Roughness;
		result.Metallic = surface.Metallic;
		result.OriginOffset = surface.OriginOffset;
		result.FrontFace = hit.FrontFace ? 1u : 0u;
		result.Barycentrics = hit.Barycentrics;
		HitLighting lighting = MakeHitLighting(query.LightFlags, query.MaxLamps, query.ShadowedLamps);
		lighting.ShadowMask = query.ShadowMask;
		lighting.ShadowFlags = query.ShadowFlags;
		lighting.MaxCandidates = query.ShadowCandidates;
		lighting.ShadowSpread = query.ShadowSpread;
		lighting.SunSample = query.SunSample;
		lighting.LampSample = query.LampSample;
		result.Radiance = ShadeHit(surface, lighting);
	}
	else
	{
		result.Radiance = GetSkyRadiance(query.Direction, 0.0);
	}
	o_Results[index] = result;
}
