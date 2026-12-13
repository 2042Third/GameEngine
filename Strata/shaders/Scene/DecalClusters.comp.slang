#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/Clusters.slang"

// Clustered decal assignment (Include/Decals.slang): a workgroup per light cluster (x: its screen tile, y: its depth slice)
// tests the view-space bounds of the decals the frame draws (LightCounts.z of them, in drawing order) against the cluster's
// view-space bounding box, 64 at a time from the topmost decal down (a thread each), and lists those that reach it in order,
// up to ST_DECALS_PER_CLUSTER: a full cluster keeps the decals that lie on top, and stops testing. The batch's hits take their
// places through a prefix sum in shared memory. Run only in frames with decals in view (SceneRenderer::BuildDecalClusters, both
// draw paths). The clusters' boxes are Scene/LightClusters.comp's.

#define ST_DECALS_PER_CLUSTER 32u // RenderData::c_MaxDecalsPerCluster

// RenderData::DecalBounds: the view-space box that holds a decal's box (center, half extents along the view's axes).
struct DecalBounds
{
	float4 Center;
	float4 Extents;
};

StructuredBuffer<DecalBounds> u_DecalBounds : register(t13);
RWStructuredBuffer<uint> o_ClusterDecals : register(u0);

#define ST_DECAL_CLUSTER_GROUP 64u // SceneRenderer's c_DecalClusterGroupSize

groupshared uint s_Scan[ST_DECAL_CLUSTER_GROUP];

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
	uint cluster = st_WorkGroupID.y * (grid.x * grid.y) + st_WorkGroupID.x;
	uint lane = st_LocalInvocationIndex;

	// Every thread of the group computes the cluster's box: eight points, cheaper than sharing them.
	uint x = cluster % grid.x;
	uint y = (cluster / grid.x) % grid.y;
	uint slice = cluster / (grid.x * grid.y);
	// Tile row 0 is at the top of the screen (NDC +Y).
	float2 ndcMin = float2(float(x) / float(grid.x) * 2.0 - 1.0, 1.0 - float(y + 1u) / float(grid.y) * 2.0);
	float2 ndcMax = float2(float(x + 1u) / float(grid.x) * 2.0 - 1.0, 1.0 - float(y) / float(grid.y) * 2.0);
	float depths[2] = { GetClusterSliceStart(slice), GetClusterSliceStart(slice + 1u) };
	float3 boxMin = float3(3.0e38);
	float3 boxMax = float3(-3.0e38);
	for (int corner = 0; corner < 8; corner++)
	{
		float2 ndc = float2((corner & 1) != 0 ? ndcMax.x : ndcMin.x, (corner & 2) != 0 ? ndcMax.y : ndcMin.y);
		float3 point = ViewPointAtDepth(ndc, depths[corner >> 2]);
		boxMin = min(boxMin, point);
		boxMax = max(boxMax, point);
	}
	float3 boxCenter = (boxMin + boxMax) * 0.5;
	float3 boxExtents = (boxMax - boxMin) * 0.5;

	uint base = cluster * (ST_DECALS_PER_CLUSTER + 1u);
	uint decalCount = u_Frame.LightCounts.z;
	// The decals listed so far: the same in every thread (read from shared memory), so the loop and its barriers stay uniform.
	uint count = 0u;
	for (uint first = 0u; first < decalCount && count < ST_DECALS_PER_CLUSTER; first += ST_DECAL_CLUSTER_GROUP)
	{
		// This thread's decal, from the top of the drawing order down.
		uint staged = first + lane;
		uint decal = 0u;
		bool reaches = false;
		if (staged < decalCount)
		{
			decal = decalCount - 1u - staged;
			DecalBounds bounds = u_DecalBounds[decal];
			reaches = all(abs(bounds.Center.xyz - boxCenter) <= bounds.Extents.xyz + boxExtents);
		}
		// The hits up to and including each thread (an inclusive prefix sum, doubling the reach each step).
		s_Scan[lane] = reaches ? 1u : 0u;
		GroupMemoryBarrierWithGroupSync();
		for (uint offset = 1u; offset < ST_DECAL_CLUSTER_GROUP; offset <<= 1u)
		{
			uint below = lane >= offset ? s_Scan[lane - offset] : 0u;
			GroupMemoryBarrierWithGroupSync();
			s_Scan[lane] += below;
			GroupMemoryBarrierWithGroupSync();
		}
		uint place = count + s_Scan[lane] - 1u;
		if (reaches && place < ST_DECALS_PER_CLUSTER)
			o_ClusterDecals[base + 1u + place] = decal;
		count += s_Scan[ST_DECAL_CLUSTER_GROUP - 1u];
		// Every thread has read the sums before the next batch writes them.
		GroupMemoryBarrierWithGroupSync();
	}

	if (lane == 0u)
		o_ClusterDecals[base] = min(count, ST_DECALS_PER_CLUSTER);
}

// --- Entry point ---
[numthreads(ST_DECAL_CLUSTER_GROUP, 1, 1)]
void main(uint3 globalID : SV_DispatchThreadID, uint3 localID : SV_GroupThreadID, uint3 groupID : SV_GroupID, uint localIndex : SV_GroupIndex)
{
	st_GlobalInvocationID = globalID;
	st_LocalInvocationID = localID;
	st_WorkGroupID = groupID;
	st_LocalInvocationIndex = localIndex;
	st_Main();
}
