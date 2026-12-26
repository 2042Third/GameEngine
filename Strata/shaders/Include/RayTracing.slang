#ifndef STRATA_RAY_TRACING_SLANG
#define STRATA_RAY_TRACING_SLANG

// Tracing rays through the scene (Docs/DeveloperGuide.md, "Ray tracing"; Strata/Renderer/RayTracingScene.h): what is bound, the
// two ways to trace (TraceClosest, TraceVisible) and where a ray that leaves a surface starts. What stands at a hit and how it is
// lit is Include/RayHit.slang's. Compute shaders with ray queries only (each is listed in RayQueryShaders.h), with the scene set
// at 0, the bindless textures at 1 and the ray tracing scene's at 2 (RayTracingPrograms::Layout, RayTracingScene::GetBindingSet);
// what a pass needs itself goes into set 3, in slots no other set uses (NVRHI compares slots across sets): t90 and up, u0 and up,
// its push constants b5 or above.
//
// Everything is relative to the camera, as in every scene shader: positions, the structures, the lights.

#include "Include/LightRecord.slang"
#include "Include/MaterialTextures.slang"
#include "Include/RaySceneData.slang"
#include "Include/Scene.slang"

struct RaySceneConstants
{
	float4 Reach;       // x: how far from the camera rays still meet anything (0: no limit), y: the level of detail's error (m), z: 1 with the light grid
	float4 LightAnchor; // xyz: the camera's position from the light grid's anchor
	float4 LightLevels[ST_RAY_LIGHT_LEVELS]; // xyz: a level's minimum corner from the anchor, w: its cells' size
};

RaytracingAccelerationStructure u_RayStructure : register(t80, space2);
StructuredBuffer<RayRecord> u_RayRecords : register(t81, space2);
ByteAddressBuffer u_RayPositions : register(t82, space2);  // The geometry pool's: 12 bytes a vertex
ByteAddressBuffer u_RayAttributes : register(t83, space2); // 36 bytes a vertex: normal, tangent, texture coordinates
ByteAddressBuffer u_RayIndices : register(t84, space2);
StructuredBuffer<LightRecord> u_RayLightRecords : register(t87, space2);
StructuredBuffer<uint> u_RayLightGrid : register(t88, space2);
ConstantBuffer<RaySceneConstants> u_RayScene : register(b4, space2);

#define ST_RAY_POSITION_STRIDE  12u
#define ST_RAY_ATTRIBUTE_STRIDE 36u

// The light a ray stands for: how wide it is where it starts and how much it widens per meter. A pixel's ray widens by the angle
// a pixel is seen under; a rough surface's, by its lobe. It chooses the textures' levels of detail.
struct RayCone
{
	float Width;
	float Spread;
	bool Anisotropic; // Textures are filtered along the ellipse the cone cuts out of a surface, as the raster pass does
};

RayCone MakeRayCone(float width, float spread)
{
	RayCone cone;
	cone.Width = width;
	cone.Spread = spread;
	cone.Anisotropic = false;
	return cone;
}

float GetConeWidth(RayCone cone, float distance)
{
	return cone.Width + cone.Spread * distance;
}

// How a ray is traced.
#define ST_RAY_CULL_BACK_FACES 1u // Single-sided surfaces are met from their front only, as the view draws them
// Alpha-masked surfaces stop rays whole, without a look at their textures: much cheaper through leaves. An instance whose submeshes
// differ (glass in a solid frame) then stops the ray with all of them.
#define ST_RAY_FORCE_OPAQUE    2u
// Single-sided surfaces are met from their back only: what a ray from its far end would meet from their front. (4 is
// Debug/ShadeRays.comp's.)
#define ST_RAY_CULL_FRONT_FACES 8u

struct RayHit
{
	bool Hit;
	float Distance;     // Along the ray; the ray's end without a hit
	uint Record;        // Into u_RayRecords and u_Instances
	uint Primitive;
	float2 Barycentrics;
	bool FrontFace;     // The triangle's own front (counter-clockwise) faces the ray's start
};

uint3 LoadRayTriangle(RayRecord record, uint primitive)
{
	return u_RayIndices.Load3((record.FirstIndex + primitive * 3u) * 4u) + record.FirstVertex;
}

float3 LoadRayPosition(uint vertex)
{
	return asfloat(u_RayPositions.Load3(vertex * ST_RAY_POSITION_STRIDE));
}

float2 LoadRayTexCoord(uint vertex)
{
	return asfloat(u_RayAttributes.Load2(vertex * ST_RAY_ATTRIBUTE_STRIDE + 28u));
}

// A ray's footprint of `width` on a surface as two axes in its plane (`normal`: unit). The ellipse a cone cuts out of the plane is
// taken as the circle of its area, which samples textures once instead of along its long axis; `anisotropic` keeps its axes.
void GetRayFootprint(float3 direction, float3 normal, float width, bool anisotropic, out float3 footprintX, out float3 footprintY)
{
	float facing = dot(normal, direction);
	float3 along = direction - normal * facing;
	if (anisotropic && dot(along, along) > 1e-6)
	{
		// No longer than the samplers filter: the level would follow the long axis then.
		footprintX = normalize(along) * (width / max(abs(facing), 1.0 / ST_MATERIAL_MAX_ANISOTROPY));
		footprintY = normalize(cross(normal, along)) * width;
		return;
	}
	float size = width / sqrt(max(abs(facing), 0.01));
	float3 across = abs(normal.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
	footprintX = normalize(cross(across, normal)) * size;
	footprintY = cross(normal, footprintX);
}

// Where a material's textures are read at a point of a triangle, and how much of them the ray's footprint covers: what
// GetMaterialUV takes from a pixel's derivatives.
MaterialUV GetRayMaterialUV(MaterialData material, InstanceData instance, uint3 vertices, float3 edge1, float3 edge2, float3 relativePosition, float3 frontNormal,
	float3 barycentrics, float3 footprintX, float3 footprintY)
{
	if ((material.Flags & (ST_MATERIAL_BOX_OBJECT | ST_MATERIAL_BOX_WORLD)) != 0u && (instance.Flags & ST_INSTANCE_SKINNED) == 0u)
		return ProjectMaterialBox(material, instance, relativePosition, footprintX, footprintY, frontNormal);
	float2 uv0 = LoadRayTexCoord(vertices.x);
	float2 uv1 = LoadRayTexCoord(vertices.y);
	float2 uv2 = LoadRayTexCoord(vertices.z);
	MaterialUV result;
	result.UV = TransformUV(material, uv0 * barycentrics.x + uv1 * barycentrics.y + uv2 * barycentrics.z);
	result.Tangent = float3(0.0, 0.0, 0.0);
	result.Box = false;
	// How far a step in the triangle's plane goes along its edges, and with them along the texture.
	float3 normal = cross(edge1, edge2);
	float inverseArea2 = 1.0 / max(dot(normal, normal), 1e-30);
	float2 uvEdge1 = (uv1 - uv0) * material.UVTransform.xy;
	float2 uvEdge2 = (uv2 - uv0) * material.UVTransform.xy;
	float3 along1 = cross(edge2, normal) * inverseArea2;
	float3 along2 = cross(normal, edge1) * inverseArea2;
	result.Dx = uvEdge1 * dot(footprintX, along1) + uvEdge2 * dot(footprintX, along2);
	result.Dy = uvEdge1 * dot(footprintY, along1) + uvEdge2 * dot(footprintY, along2);
	return result;
}

// Whether a candidate of an instance the hardware could not decide on stops the ray: its submesh is what the ray meets, faces
// it, and (`alphaTest`) its base color's alpha stands there.
bool IsCandidateMet(uint recordIndex, uint primitive, float2 barycentrics, bool frontFace, float3 direction, float distance, RayCone cone, uint mask, uint flags,
	bool alphaTest)
{
	RayRecord record = u_RayRecords[recordIndex];
	if ((record.Flags & mask) == 0u)
		return false;
	if ((flags & (frontFace ? ST_RAY_CULL_FRONT_FACES : ST_RAY_CULL_BACK_FACES)) != 0u && (record.Flags & ST_RAY_RECORD_DOUBLE_SIDED) == 0u)
		return false;
	if (!alphaTest || (record.Flags & ST_RAY_RECORD_ALPHA_MASK) == 0u)
		return true;
	InstanceData instance = u_Instances[recordIndex];
	MaterialData material = u_Materials[instance.MaterialIndex];
	uint3 vertices = LoadRayTriangle(record, primitive);
	float3 position0 = LoadRayPosition(vertices.x);
	float3 position1 = LoadRayPosition(vertices.y);
	float3 position2 = LoadRayPosition(vertices.z);
	float3 weights = float3(1.0 - barycentrics.x - barycentrics.y, barycentrics);
	float3 frontNormal = normalize(TransformNormal(instance, cross(position1 - position0, position2 - position0)));
	float3 footprintX;
	float3 footprintY;
	GetRayFootprint(direction, frontNormal, GetConeWidth(cone, distance), cone.Anisotropic, footprintX, footprintY);
	MaterialUV uv = GetRayMaterialUV(material, instance, vertices, TransformDirection(instance, position1 - position0), TransformDirection(instance, position2 - position0),
		TransformPositionRelative(instance, position0 * weights.x + position1 * weights.y + position2 * weights.z), frontNormal, weights, footprintX, footprintY);
	return SampleMaterialTextureGrad(material.BaseColorMap, uv.UV, uv.Dx, uv.Dy).a * material.BaseColor.a >= material.AlphaCutoff;
}

RayDesc MakeRay(float3 origin, float3 direction, float minDistance, float maxDistance)
{
	RayDesc ray;
	ray.Origin = origin;
	ray.Direction = direction;
	ray.TMin = minDistance;
	ray.TMax = maxDistance;
	return ray;
}

uint GetRayQueryFlags(uint flags)
{
	return ((flags & ST_RAY_CULL_BACK_FACES) != 0u ? uint(RAY_FLAG_CULL_BACK_FACING_TRIANGLES) : 0u)
		| ((flags & ST_RAY_CULL_FRONT_FACES) != 0u ? uint(RAY_FLAG_CULL_FRONT_FACING_TRIANGLES) : 0u)
		| ((flags & ST_RAY_FORCE_OPAQUE) != 0u ? uint(RAY_FLAG_FORCE_OPAQUE) : 0u);
}

// What the ray (unit `direction`) meets first of the surfaces `mask` names (ST_RAY_SOLID, ST_RAY_TRANSPARENT...). An alpha-masked
// surface is looked at `maxCandidates` times a ray; what it finds beyond that is solid, which bounds a ray through a hedge.
RayHit TraceClosest(float3 origin, float3 direction, float minDistance, float maxDistance, RayCone cone, uint mask, uint flags, uint maxCandidates)
{
	RayQuery<RAY_FLAG_NONE> query;
	query.TraceRayInline(u_RayStructure, GetRayQueryFlags(flags), mask, MakeRay(origin, direction, minDistance, maxDistance));
	uint candidates = 0u;
	while (query.Proceed())
	{
		if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
			continue;
		if (IsCandidateMet(query.CandidateInstanceID() + query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics(),
				query.CandidateTriangleFrontFace(), direction, query.CandidateTriangleRayT(), cone, mask, flags, candidates < maxCandidates))
			query.CommitNonOpaqueTriangleHit();
		candidates++;
	}
	RayHit hit;
	hit.Hit = query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
	hit.Distance = maxDistance;
	hit.Record = 0u;
	hit.Primitive = 0u;
	hit.Barycentrics = float2(0.0, 0.0);
	hit.FrontFace = true;
	if (hit.Hit)
	{
		hit.Distance = query.CommittedRayT();
		hit.Record = query.CommittedInstanceID() + query.CommittedGeometryIndex();
		hit.Primitive = query.CommittedPrimitiveIndex();
		hit.Barycentrics = query.CommittedTriangleBarycentrics();
		hit.FrontFace = query.CommittedTriangleFrontFace();
	}
	return hit;
}

// Whether none of the surfaces `mask` names stands between the ray's ends: shadow rays (ST_RAY_SHADOW, ST_RAY_AREA_SHADOW). They
// end at the first surface found, whichever it is, so they are cheaper than TraceClosest.
bool TraceVisible(float3 origin, float3 direction, float minDistance, float maxDistance, RayCone cone, uint mask, uint flags, uint maxCandidates)
{
	RayQuery<RAY_FLAG_NONE> query;
	query.TraceRayInline(u_RayStructure, GetRayQueryFlags(flags) | uint(RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH), mask, MakeRay(origin, direction, minDistance, maxDistance));
	uint candidates = 0u;
	while (query.Proceed())
	{
		if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
			continue;
		if (IsCandidateMet(query.CandidateInstanceID() + query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics(),
				query.CandidateTriangleFrontFace(), direction, query.CandidateTriangleRayT(), cone, mask, flags, candidates < maxCandidates))
			query.CommitNonOpaqueTriangleHit();
		candidates++;
	}
	return query.CommittedStatus() == COMMITTED_NOTHING;
}

// Where a ray toward `direction` leaves a point: off the surface by `offset` along its geometric normal, on the side the ray goes.
// A hit's own offset is HitSurface::OriginOffset (Include/RayHit.slang).
float3 OffsetRayOrigin(float3 position, float3 geometricNormal, float offset, float3 direction)
{
	return position + geometricNormal * (dot(geometricNormal, direction) >= 0.0 ? offset : -offset);
}

#endif
