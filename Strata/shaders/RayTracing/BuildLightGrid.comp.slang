#include "Include/Common.slang"
#include "Include/LightRecord.slang"
#include "Include/RaySceneData.slang"

// The lists of the lights a ray's hit may be lit by (RayTracingScene; Include/RaySceneData.slang): lights behind the camera count
// as well, which the view's clusters leave out. Built when a light changed or the camera left its cell. Each work group tests every
// light against its block of cells first; a cell then keeps the strongest of what the block found. The order lights are found in
// does not show: strength decides, and a tie the record's number.

#define ST_LIGHT_SPOT 1u // Include/Scene.slang
#define ST_LIGHT_RECT 2u

struct RayLightGridParameters
{
	float4 Anchor;
	float4 Levels[ST_RAY_LIGHT_LEVELS];
	uint4 Counts;
};
[[vk::push_constant]] ConstantBuffer<RayLightGridParameters> u_Parameters;

StructuredBuffer<LightRecord> u_LightRecords : register(t0);
RWStructuredBuffer<uint> o_Cells : register(u0);

#define ST_GROUP_THREADS 64u
#define ST_GROUP_LIGHTS  1024u
groupshared uint s_LightCount;
groupshared uint s_Lights[ST_GROUP_LIGHTS];

float GetDistanceSquared(float3 position, float3 boxMinimum, float3 boxMaximum)
{
	float3 outside = max(max(boxMinimum - position, position - boxMaximum), float3(0.0, 0.0, 0.0));
	return dot(outside, outside);
}

// How strongly a light may light a cell: its illuminance at the cell's nearest point, windowed as shading does (0: not at all).
// Distances below a quarter of the cell count as that: what stands in the cell is seldom at the light itself.
float GetStrength(LightRecord light, float3 cellMinimum, float cellSize)
{
	if (light.SpotAngles.z < 0.5)
		return 0.0;
	float3 position = light.PositionRange.xyz - u_Parameters.Anchor.xyz;
	float3 center = light.Bounds.xyz - u_Parameters.Anchor.xyz;
	float3 cellMaximum = cellMinimum + cellSize;
	if (GetDistanceSquared(center, cellMinimum, cellMaximum) >= light.Bounds.w * light.Bounds.w)
		return 0.0;
	uint type = uint(light.DirectionType.w);
	float strength = max(light.Color.r, max(light.Color.g, light.Color.b));
	float reach = 0.0;
	if (type == ST_LIGHT_SPOT)
	{
		// The cell's bounding sphere against the cone.
		float3 toCell = cellMinimum + cellSize * 0.5 - position;
		float radius = cellSize * 0.8660254;
		float along = dot(toCell, light.DirectionType.xyz);
		float across = sqrt(max(dot(toCell, toCell) - along * along, 0.0));
		float sine = sqrt(max(1.0 - light.SpotAngles.y * light.SpotAngles.y, 0.0));
		if (across * light.SpotAngles.y - along * sine > radius)
			return 0.0;
	}
	else if (type >= ST_LIGHT_RECT)
	{
		strength *= 4.0 * light.AxisX.w * light.AxisY.w;
		reach = sqrt(light.AxisX.w * light.AxisX.w + light.AxisY.w * light.AxisY.w);
	}
	float nearest = max(sqrt(GetDistanceSquared(position, cellMinimum, cellMaximum)) - reach, 0.0);
	float distanceSquared = nearest * nearest;
	float ratio = distanceSquared * light.Color.w;
	float window = clamp(1.0 - ratio * ratio, 0.0, 1.0);
	return strength * window * window / max(distanceSquared, cellSize * cellSize * 0.0625);
}

[numthreads(4, 4, 4)]
void main(uint3 globalID : SV_DispatchThreadID, uint3 groupID : SV_GroupID, uint localIndex : SV_GroupIndex)
{
	// The levels lie side by side along z.
	uint level = groupID.z / (c_RayLightGridSize.z / 4u);
	uint3 cell = uint3(globalID.xy, globalID.z - level * c_RayLightGridSize.z);
	float cellSize = u_Parameters.Levels[level].w;
	float3 origin = u_Parameters.Levels[level].xyz;
	float3 blockMinimum = origin + float3(cell & ~3u) * cellSize;
	float3 blockMaximum = blockMinimum + 4.0 * cellSize;

	if (localIndex == 0u)
		s_LightCount = 0u;
	GroupMemoryBarrierWithGroupSync();
	uint records = u_Parameters.Counts.x;
	for (uint index = localIndex; index < records; index += ST_GROUP_THREADS)
	{
		LightRecord light = u_LightRecords[index];
		if (light.SpotAngles.z < 0.5 || GetDistanceSquared(light.Bounds.xyz - u_Parameters.Anchor.xyz, blockMinimum, blockMaximum) >= light.Bounds.w * light.Bounds.w)
			continue;
		uint slot;
		InterlockedAdd(s_LightCount, 1u, slot);
		if (slot < ST_GROUP_LIGHTS)
			s_Lights[slot] = index;
	}
	GroupMemoryBarrierWithGroupSync();

	uint kept = 0u;
	uint lights[ST_RAY_LIGHT_CELL_LIGHTS] = {};
	float strengths[ST_RAY_LIGHT_CELL_LIGHTS] = {};
	// A block with more lights than its list holds goes through all of them.
	bool overflow = s_LightCount > ST_GROUP_LIGHTS;
	uint count = overflow ? records : s_LightCount;
	float3 cellMinimum = origin + float3(cell) * cellSize;
	for (uint entry = 0u; entry < count; entry++)
	{
		uint light = overflow ? entry : s_Lights[entry];
		float strength = GetStrength(u_LightRecords[light], cellMinimum, cellSize);
		if (!(strength > 0.0))
			continue;
		uint place = kept;
		while (place > 0u && (strengths[place - 1u] < strength || (strengths[place - 1u] == strength && lights[place - 1u] > light)))
			place--;
		if (place >= ST_RAY_LIGHT_CELL_LIGHTS)
			continue;
		kept = min(kept + 1u, ST_RAY_LIGHT_CELL_LIGHTS);
		for (uint move = kept - 1u; move > place; move--)
		{
			lights[move] = lights[move - 1u];
			strengths[move] = strengths[move - 1u];
		}
		lights[place] = light;
		strengths[place] = strength;
	}
	uint first = GetRayLightCell(level, cell);
	for (uint place = 0u; place < ST_RAY_LIGHT_CELL_LIGHTS; place++)
		o_Cells[first + place] = place < kept ? lights[place] : ST_RAY_NO_LIGHT;
}
