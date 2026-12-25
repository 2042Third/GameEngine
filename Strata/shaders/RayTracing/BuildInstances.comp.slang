#include "Include/Common.slang"
#include "Include/GeometryTables.slang"
#include "Include/RaySceneData.slang"

// The ray tracing scene's top-level instances and records (RayTracingScene), written by the GPU every frame from the scene's GPU
// copy (RenderSceneGPU), which follows the scene's change logs: the main thread writes nothing per entity. One instance per proxy
// at the proxy's own place, so a frame's structure is the same however the work was scheduled; what rays meet nothing of keeps an
// instance without a structure, or on a driver that cannot have those (GraphicsDeviceInfo::SupportsInactiveInstances) a stand-in.
// Needs no ray tracing itself.

// RenderData::InstanceData (Include/Scene.slang)
struct SceneInstance
{
	float4 WorldRows[3];
	uint MaterialIndex;
	uint EntityID;
	uint Flags;
	uint SkinPalette;
};

// RenderData::GPUProxy
struct GPUProxy
{
	float3 LocalMin;
	uint FirstInstance;
	float3 LocalMax;
	uint InstanceCount;
	float3 WorldMin;
	uint MeshSlot;
	float3 WorldMax;
	uint Flags;
};
// RenderProxyFlags
#define ST_PROXY_ACTIVE        1u
#define ST_PROXY_CAST_SHADOWS  2u
#define ST_PROXY_INDEXED       8u
#define ST_PROXY_LIGHT_SURFACE 128u
// RenderData::c_CullMaterial*
#define ST_MATERIAL_FLAG_AVAILABLE    1u
#define ST_MATERIAL_FLAG_DOUBLE_SIDED 2u
#define ST_MATERIAL_FLAG_ALPHA_MASK   4u
#define ST_MATERIAL_FLAG_TRANSPARENT  8u

// RenderData::RayMesh
struct RayMesh
{
	uint AddressLow;
	uint AddressHigh;
	uint Geometry;
	uint Level;
};

// RenderData::RayCharacter
struct RayCharacter
{
	uint Proxy;
	uint AddressLow;
	uint AddressHigh;
	uint Geometry;
	uint FirstVertex;
	uint Level;
	uint2 Reserved;
};
// RenderData::c_CullMeshSkinnedArena, of a mesh table entry
#define ST_MESH_SKINNED_ARENA 0x80000000u

// VkAccelerationStructureInstanceKHR (nvrhi::rt::InstanceDesc)
struct TopLevelInstance
{
	float4 Rows[3];
	uint NumberAndMask;  // The instance's own number in the low 24 bits, its mask above
	uint OffsetAndFlags; // Its flags in the top 8 bits
	uint AddressLow;     // 0 with AddressHigh: rays meet nothing
	uint AddressHigh;
};
#define ST_INSTANCE_CULL_DISABLE      1u
#define ST_INSTANCE_FORCE_OPAQUE      4u
#define ST_INSTANCE_FORCE_NON_OPAQUE  8u
#define ST_INSTANCE_MAX_NUMBER        0x00FFFFFFu

struct RayInstanceParameters
{
	float3 CameraPosition;
	float Reach;
	uint ProxyCount;
	uint MeshCount;
	uint ExcludeBits;
	uint RequireBits;
	float MinAngle;
	uint InstanceCapacity;
	uint CharacterCount;
	uint StandIn; // A mesh slot, or from MeshCount on an entry of the characters
};
[[vk::push_constant]] ConstantBuffer<RayInstanceParameters> u_Parameters;

StructuredBuffer<GPUProxy> u_Proxies : register(t0);
StructuredBuffer<uint> u_ProxyVisibility : register(t1);
StructuredBuffer<SceneInstance> u_SceneInstances : register(t2);
StructuredBuffer<uint> u_MeshTable : register(t3);
StructuredBuffer<uint> u_MaterialFlags : register(t4);
StructuredBuffer<GeometryEntry> u_GeometryEntries : register(t5);
StructuredBuffer<GeometrySubmesh> u_GeometrySubmeshes : register(t6);
StructuredBuffer<GeometryLOD> u_GeometryLODs : register(t7);
StructuredBuffer<RayMesh> u_RayMeshes : register(t8);
StructuredBuffer<RayCharacter> u_Characters : register(t9); // By ascending proxy
RWStructuredBuffer<TopLevelInstance> o_Instances : register(u0);
RWStructuredBuffer<RayRecord> o_Records : register(u1);

// Whether the proxy's bounds are within what rays reach and large enough to be worth meeting.
bool IsInReach(GPUProxy proxy)
{
	float3 center = (proxy.WorldMin + proxy.WorldMax) * 0.5 - u_Parameters.CameraPosition;
	float3 extents = (proxy.WorldMax - proxy.WorldMin) * 0.5;
	float3 outside = max(abs(center) - extents, float3(0.0, 0.0, 0.0));
	float nearest = length(outside);
	if (u_Parameters.Reach > 0.0 && nearest > u_Parameters.Reach)
		return false;
	return !(length(extents) < u_Parameters.MinAngle * nearest);
}

// What rays meet of a proxy, and what its records' indices count from (without its submeshes' own first vertices); false: nothing.
bool FindMet(uint index, uint meshSlot, out RayMesh mesh, out uint firstVertex)
{
	mesh = u_RayMeshes[meshSlot];
	firstVertex = 0u;
	uint geometry = u_MeshTable[meshSlot];
	if ((geometry & ST_MESH_SKINNED_ARENA) != 0u)
	{
		geometry &= ~ST_MESH_SKINNED_ARENA;
		uint first = 0u;
		uint end = u_Parameters.CharacterCount;
		while (first < end)
		{
			uint middle = (first + end) / 2u;
			if (u_Characters[middle].Proxy < index)
				first = middle + 1u;
			else
				end = middle;
		}
		if (first >= u_Parameters.CharacterCount || u_Characters[first].Proxy != index)
			return false;
		RayCharacter character = u_Characters[first];
		mesh.AddressLow = character.AddressLow;
		mesh.AddressHigh = character.AddressHigh;
		mesh.Geometry = character.Geometry;
		mesh.Level = character.Level;
		firstVertex = character.FirstVertex;
	}
	else
	{
		firstVertex = u_GeometryEntries[geometry].FirstVertex;
	}
	// The structure must be of the mesh the scene holds now.
	return (mesh.AddressLow | mesh.AddressHigh) != 0u && geometry == mesh.Geometry;
}

[numthreads(64, 1, 1)]
void main(uint3 globalID : SV_DispatchThreadID)
{
	uint index = globalID.x;
	if (index >= u_Parameters.ProxyCount)
		return;
	TopLevelInstance output;
	output.Rows[0] = float4(1.0, 0.0, 0.0, 0.0);
	output.Rows[1] = float4(0.0, 1.0, 0.0, 0.0);
	output.Rows[2] = float4(0.0, 0.0, 1.0, 0.0);
	output.NumberAndMask = 0u;
	output.OffsetAndFlags = 0u;
	output.AddressLow = 0u;
	output.AddressHigh = 0u;
	if (u_Parameters.StandIn < u_Parameters.MeshCount + u_Parameters.CharacterCount)
	{
		for (uint row = 0u; row < 3u; row++)
			output.Rows[row] = float4(output.Rows[row].xyz * ST_RAY_STAND_IN_SCALE, ST_RAY_STAND_IN_PLACE[row]);
		output.NumberAndMask = ST_RAY_STAND_IN << 24u;
		output.OffsetAndFlags = ST_INSTANCE_FORCE_OPAQUE << 24u;
		if (u_Parameters.StandIn < u_Parameters.MeshCount)
		{
			output.AddressLow = u_RayMeshes[u_Parameters.StandIn].AddressLow;
			output.AddressHigh = u_RayMeshes[u_Parameters.StandIn].AddressHigh;
		}
		else
		{
			output.AddressLow = u_Characters[u_Parameters.StandIn - u_Parameters.MeshCount].AddressLow;
			output.AddressHigh = u_Characters[u_Parameters.StandIn - u_Parameters.MeshCount].AddressHigh;
		}
	}

	GPUProxy proxy = u_Proxies[index];
	const uint wanted = ST_PROXY_ACTIVE | ST_PROXY_INDEXED;
	bool met = (proxy.Flags & wanted) == wanted && proxy.InstanceCount > 0u && proxy.MeshSlot < u_Parameters.MeshCount
		&& proxy.FirstInstance <= ST_INSTANCE_MAX_NUMBER && proxy.FirstInstance + proxy.InstanceCount <= u_Parameters.InstanceCapacity;
	if (met)
	{
		RayMesh mesh;
		uint firstVertex;
		met = FindMet(index, proxy.MeshSlot, mesh, firstVertex) && IsInReach(proxy);
		if (met)
		{
			GeometryEntry entry = u_GeometryEntries[mesh.Geometry];
			// As many submeshes as the proxy has instances
			met = entry.SubmeshCount == proxy.InstanceCount;
			if (met)
			{
				uint visibility = u_ProxyVisibility[index];
				bool hidden = (visibility & u_Parameters.ExcludeBits) != 0u || (visibility & u_Parameters.RequireBits) != u_Parameters.RequireBits;
				bool casts = (proxy.Flags & ST_PROXY_CAST_SHADOWS) != 0u;
				bool castsArea = casts && (proxy.Flags & ST_PROXY_LIGHT_SURFACE) == 0u;
				uint solidMask = ST_RAY_WORLD | (casts ? ST_RAY_WORLD_SHADOW : 0u) | (castsArea ? ST_RAY_WORLD_AREA_SHADOW : 0u);
				if (!hidden)
					solidMask |= ST_RAY_SOLID | (casts ? ST_RAY_SHADOW : 0u) | (castsArea ? ST_RAY_AREA_SHADOW : 0u);
				uint transparentMask = hidden ? 0u : ST_RAY_TRANSPARENT;

				uint anyFlags = 0u;
				uint allFlags = 0xFFFFFFFFu;
				for (uint submesh = 0u; submesh < proxy.InstanceCount; submesh++)
				{
					GeometrySubmesh source = u_GeometrySubmeshes[entry.FirstSubmesh + submesh];
					uint material = u_MaterialFlags[u_SceneInstances[proxy.FirstInstance + submesh].MaterialIndex];
					RayRecord record;
					record.FirstIndex = 0u;
					record.FirstVertex = 0u;
					record.Flags = 0u;
					record.Reserved = 0u;
					// A material not loaded yet, nor its stand-in, draws nothing; neither do submeshes without triangles.
					if ((material & ST_MATERIAL_FLAG_AVAILABLE) != 0u && source.LODCount > 0u)
					{
						GeometryLOD lod = u_GeometryLODs[source.FirstLOD + min(mesh.Level, source.LODCount - 1u)];
						record.FirstIndex = entry.FirstIndex + lod.IndexOffset;
						record.FirstVertex = firstVertex + lod.BaseVertex;
						bool transparent = (material & ST_MATERIAL_FLAG_TRANSPARENT) != 0u;
						record.Flags = transparent ? transparentMask : solidMask;
						if ((material & ST_MATERIAL_FLAG_ALPHA_MASK) != 0u && !transparent)
							record.Flags |= ST_RAY_RECORD_ALPHA_MASK;
						if ((material & ST_MATERIAL_FLAG_DOUBLE_SIDED) != 0u)
							record.Flags |= ST_RAY_RECORD_DOUBLE_SIDED;
					}
					o_Records[proxy.FirstInstance + submesh] = record;
					if (source.LODCount > 0u)
					{
						anyFlags |= record.Flags;
						allFlags &= record.Flags;
					}
				}
				met = (anyFlags & ST_RAY_RECORD_MASK) != 0u;
				if (met)
				{
					SceneInstance instance = u_SceneInstances[proxy.FirstInstance];
					for (uint row = 0u; row < 3u; row++)
						output.Rows[row] = float4(instance.WorldRows[row].xyz, instance.WorldRows[row].w - u_Parameters.CameraPosition[row]);
					// Rays decide for themselves where the submeshes differ (Include/RayTracing.slang's IsCandidateMet), and where a
					// texture cuts holes. The rest is settled by the hardware.
					// Fronts are counter-clockwise in the mesh's own space, whatever its transform mirrors: Vulkan's rule without a flag.
					uint flags = (anyFlags & ST_RAY_RECORD_DOUBLE_SIDED) != 0u ? ST_INSTANCE_CULL_DISABLE : 0u;
					flags |= anyFlags != allFlags || (anyFlags & ST_RAY_RECORD_ALPHA_MASK) != 0u ? ST_INSTANCE_FORCE_NON_OPAQUE : ST_INSTANCE_FORCE_OPAQUE;
					output.NumberAndMask = proxy.FirstInstance | ((anyFlags & ST_RAY_RECORD_MASK) << 24u);
					output.OffsetAndFlags = flags << 24u;
					output.AddressLow = mesh.AddressLow;
					output.AddressHigh = mesh.AddressHigh;
				}
			}
		}
	}
	o_Instances[index] = output;
}
