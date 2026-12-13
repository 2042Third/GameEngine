#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/Clusters.slang"

// Clustered decal assignment (Include/Decals.slang): one thread per light cluster tests the view-space bounds of every decal the
// frame draws (LightCounts.z of them, in drawing order) against the cluster's view-space bounding box, from the topmost decal
// down, and lists those that reach it, up to ST_DECALS_PER_CLUSTER: a full cluster keeps the decals that lie on top. Run only in
// frames with decals in view (SceneRenderer::BuildDecalClusters, both draw paths); workgroups stage the bounds through shared
// memory. The clusters' boxes are Scene/LightClusters.comp's.

#define ST_DECALS_PER_CLUSTER 32u // RenderData::c_MaxDecalsPerCluster

// RenderData::DecalBounds: the view-space box that holds a decal's box (center, half extents along the view's axes).
struct DecalBounds
{
	float4 Center;
	float4 Extents;
};

StructuredBuffer<DecalBounds> u_DecalBounds : register(t13);
RWStructuredBuffer<uint> o_ClusterDecals : register(u0);

groupshared DecalBounds s_DecalBounds[64];

// View-space point on the ray through `ndc` at a view depth (distance along the view axis); valid for perspective and
// orthographic projections alike.
float3 ViewPointAtDepth(float2 ndc, float viewDepth)
{
	float4 nearPoint = mul(u_Frame.InverseProjection, float4(ndc, 1.0, 1.0));
	float4 farPoint = mul(u_Frame.InverseProjection, float4(ndc, 0.5, 1.0));
	float3 origin = nearPoint.xyz / nearPoint.w;
	float3 direction = farPoint.xyz / farPoint.w - origin;
	float t = (-viewDepth - origin.z) / direction.z;
	return origin + direction * t;
}

void st_Main()
{
	uint3 grid = u_Frame.ClusterGrid.xyz;
	uint cluster = st_GlobalInvocationID.x;
	bool valid = cluster < grid.x * grid.y * grid.z;

	float3 boxMin = float3(0.0);
	float3 boxMax = float3(0.0);
	if (valid)
	{
		uint x = cluster % grid.x;
		uint y = (cluster / grid.x) % grid.y;
		uint slice = cluster / (grid.x * grid.y);
		// Tile row 0 is at the top of the screen (NDC +Y).
		float2 ndcMin = float2(float(x) / float(grid.x) * 2.0 - 1.0, 1.0 - float(y + 1u) / float(grid.y) * 2.0);
		float2 ndcMax = float2(float(x + 1u) / float(grid.x) * 2.0 - 1.0, 1.0 - float(y) / float(grid.y) * 2.0);
		float depths[2] = { GetClusterSliceStart(slice), GetClusterSliceStart(slice + 1u) };

		boxMin = float3(3.0e38);
		boxMax = float3(-3.0e38);
		for (int corner = 0; corner < 8; corner++)
		{
			float2 ndc = float2((corner & 1) != 0 ? ndcMax.x : ndcMin.x, (corner & 2) != 0 ? ndcMax.y : ndcMin.y);
			float3 point = ViewPointAtDepth(ndc, depths[corner >> 2]);
			boxMin = min(boxMin, point);
			boxMax = max(boxMax, point);
		}
	}
	float3 boxCenter = (boxMin + boxMax) * 0.5;
	float3 boxExtents = (boxMax - boxMin) * 0.5;

	uint base = cluster * (ST_DECALS_PER_CLUSTER + 1u);
	uint decalCount = u_Frame.LightCounts.z;
	uint count = 0u;
	// Batches from the top of the drawing order down.
	for (uint first = 0u; first < decalCount; first += 64u)
	{
		uint staged = first + st_LocalInvocationIndex;
		if (staged < decalCount)
			s_DecalBounds[st_LocalInvocationIndex] = u_DecalBounds[decalCount - 1u - staged];
		GroupMemoryBarrierWithGroupSync();

		if (valid)
		{
			uint batch = min(64u, decalCount - first);
			for (uint index = 0u; index < batch && count < ST_DECALS_PER_CLUSTER; index++)
			{
				DecalBounds bounds = s_DecalBounds[index];
				if (all(abs(bounds.Center.xyz - boxCenter) <= bounds.Extents.xyz + boxExtents))
				{
					o_ClusterDecals[base + 1u + count] = decalCount - 1u - (first + index);
					count++;
				}
			}
		}
		GroupMemoryBarrierWithGroupSync();
	}

	if (valid)
		o_ClusterDecals[base] = count;
}

// --- Entry point ---
[numthreads(64, 1, 1)]
void main(uint3 globalID : SV_DispatchThreadID, uint3 localID : SV_GroupThreadID, uint3 groupID : SV_GroupID, uint localIndex : SV_GroupIndex)
{
	st_GlobalInvocationID = globalID;
	st_LocalInvocationID = localID;
	st_WorkGroupID = groupID;
	st_LocalInvocationIndex = localIndex;
	st_Main();
}
