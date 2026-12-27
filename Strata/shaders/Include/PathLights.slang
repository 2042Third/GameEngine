#ifndef STRATA_PATH_LIGHTS_SLANG
#define STRATA_PATH_LIGHTS_SLANG

// The point, spot and rect lights at the hits of the path-traced view's paths (RayTracing/PathTrace.comp; Docs/DeveloperGuide.md,
// "The path-traced view"): one of them a hit, drawn by how much each would light it if nothing stood between, with one shadow ray.
// Over the samples that is the light of all of them, however many there are.
//
// What a light sends is the renderer's own (Include/RayHit.slang's ShadeUnhiddenLamp), but for rect lights: the frame fits their
// highlight and takes their shadow apart from their light, where a path draws points of the face and adds up each point's.
// Needs NextRandom (the caller's random numbers) and PathTraceParameters' LampCount and LightSurfaces.

#include "Include/RayHit.slang"

// The records of the scene's lights that paths meet, u_Parameters.LampCount of them, then for every record 1 when it is among them
// (effects' own lights are not: they go with their particles). From u_Parameters.LightSurfaces on, a bit for every instance of the
// scene: set for a light surface with one of the lights on it (SceneRenderer::UpdatePathLamps).
StructuredBuffer<uint> u_PathLamps : register(t90, space3);

// A scene with this many lights or fewer has all of them weighed at every hit. With more, those the light grid lists for the place
// are, and a few drawn from all, each standing for its share of the rest.
static const uint c_PathLampsWeighed = 32u;
static const uint c_PathLampDraws = 8u;

// The lights weighed at every path that comes to a place (GetPathLamp).
struct PathLampList
{
	uint Start; // In the light grid; ST_RAY_NO_LIGHT: u_PathLamps itself
	uint Count;
};

PathLampList FindPathLamps(float3 position)
{
	PathLampList list;
	list.Start = ST_RAY_NO_LIGHT;
	list.Count = u_Parameters.LampCount;
	if (list.Count > c_PathLampsWeighed)
	{
		list.Start = FindRayLights(position);
		list.Count = list.Start != ST_RAY_NO_LIGHT ? ST_RAY_LIGHT_CELL_LIGHTS : 0u;
	}
	return list;
}

// The record of an entry of the list; ST_RAY_NO_LIGHT for none.
uint GetPathLamp(PathLampList list, uint entry)
{
	if (list.Start == ST_RAY_NO_LIGHT)
		return u_PathLamps[entry];
	uint record = u_RayLightGrid[list.Start + entry];
	return record != ST_RAY_NO_LIGHT && u_PathLamps[u_Parameters.LampCount + record] != 0u ? record : ST_RAY_NO_LIGHT;
}

// Whether a surface shows a light paths meet (LightSurfaceComponent): the light is its emission then.
bool StandsForLamp(uint instance)
{
	return u_Parameters.LightSurfaces != 0u && ((u_PathLamps[u_Parameters.LightSurfaces + instance / 32u] >> (instance % 32u)) & 1u) != 0u;
}

bool IsRectLamp(LightRecord record)
{
	return uint(record.DirectionType.w) >= ST_LIGHT_RECT;
}

// A hit as its lights shade it.
struct PathHit
{
	HitSurface Surface;
	HitShading Exact;
	HitShading Blurred; // Meets point and spot lights: their highlights are blurred for a path that left a rough surface (GetSunAlpha)
};

// How a light's share of the draw is weighed: by its light if nothing hid it. A rect light's own is a fit of the lobe, which may be
// nothing where the lobe has a rest: the plain measure keeps a little of it.
float GetPathLampWeight(PathHit hit, LightRecord record)
{
	if (!IsRectLamp(record))
		return GetLargest(ShadeUnhiddenLamp(hit.Blurred, record));
	return GetLargest(ShadeUnhiddenLamp(hit.Exact, record)) + 0.01 * GetRayLightWeight(record, hit.Surface.Position, hit.Surface.Normal, false);
}

// The weight two ways of finding the same light have in their sum: the first's (the power heuristic).
float GetShareOfWays(float density, float other)
{
	float square = density * density;
	return square / max(square + other * other, 1e-30);
}

// What the paths' bounce at a hit is made of, for the light both it and a drawn point of a rect light may find.
struct PathBounce
{
	float3 Normal;        // The specular lobe's (GetReflectingNormal)
	float3 DiffuseNormal; // The diffuse one's
	float3 View;
	float Alpha;
	float SpecularShare;
};

// How densely TracePath's bounces go toward `next`, per steradian: off the specular lobe with `specularShare`, else off the diffuse one.
float GetBounceDensity(PathBounce bounce, float3 next)
{
	float diffuse = max(dot(bounce.DiffuseNormal, next), 0.0) * INV_PI * (1.0 - bounce.SpecularShare);
	float NoV = dot(bounce.Normal, bounce.View);
	if (dot(bounce.Normal, next) <= 0.0 || NoV <= 0.0)
		return diffuse;
	float alpha2 = bounce.Alpha * bounce.Alpha;
	float NoH = clamp(dot(bounce.Normal, normalize(bounce.View + next)), 0.0, 1.0);
	// The density of the normals seen from the view (SampleVisibleNormal), mirrored.
	float seen = 2.0 / (1.0 + sqrt(alpha2 + (1.0 - alpha2) * NoV * NoV) / NoV);
	float specular = seen * DistributionGGX(NoH, bounce.Alpha) / (4.0 * NoV);
	return diffuse + specular * bounce.SpecularShare;
}

// The light of one light of the scene at a hit, for all of them. `total` returns what the draw was made from (0: none lights it),
// which GetRectLampsAlong needs.
float3 GatherPathLamps(PathHit hit, HitLighting lighting, PathBounce bounce, out float total)
{
	total = 0.0;
	uint chosen = ST_RAY_NO_LIGHT;
	float chosenWeight = 0.0;
	bool chosenOfAll = false; // Of the draws from all, which bounces do not look for
	PathLampList list = FindPathLamps(hit.Surface.Position);
	uint draws = u_Parameters.LampCount > c_PathLampsWeighed ? c_PathLampDraws : 0u;
	for (uint entry = 0u; entry < list.Count + draws; entry++)
	{
		uint index;
		float standsFor = 1.0;
		if (entry < list.Count)
		{
			index = GetPathLamp(list, entry);
			if (index == ST_RAY_NO_LIGHT)
				continue;
		}
		else
		{
			index = u_PathLamps[min(uint(NextRandom() * float(u_Parameters.LampCount)), u_Parameters.LampCount - 1u)];
			standsFor = float(u_Parameters.LampCount) / float(c_PathLampDraws);
			bool listed = false;
			for (uint other = 0u; other < list.Count && !listed; other++)
				listed = u_RayLightGrid[list.Start + other] == index;
			if (listed)
				continue;
		}
		float weight = GetPathLampWeight(hit, u_RayLightRecords[index]);
		if (!(weight > 0.0))
			continue;
		total += weight * standsFor;
		if (NextRandom() * total < weight * standsFor)
		{
			chosen = index;
			chosenWeight = weight;
			chosenOfAll = entry >= list.Count;
		}
	}
	if (chosen == ST_RAY_NO_LIGHT)
		return float3(0.0);

	LightRecord record = u_RayLightRecords[chosen];
	float2 random = float2(NextRandom(), 0.0);
	random.y = NextRandom();
	if (!IsRectLamp(record))
	{
		float3 light = ShadeUnhiddenLamp(hit.Blurred, record) * (total / chosenWeight);
		return IsLampSeen(hit.Surface, record, GetLampTarget(hit.Surface, record, SampleDisk(random)), lighting) ? light : float3(0.0);
	}
	// A point of the face, with the light it sends here as if it were alone.
	AreaLight area = LoadRayAreaLight(record);
	float3 target = area.Center + area.AxisX * (2.0 * random.x - 1.0) + area.AxisY * (2.0 * random.y - 1.0);
	float3 toTarget = target - hit.Surface.Position;
	float distanceSquared = max(dot(toTarget, toTarget), 1e-12);
	float3 next = toTarget / sqrt(distanceSquared);
	float facing = -dot(next, area.Normal);
	if (area.TwoSided)
		facing = abs(facing);
	if (facing <= 0.0 || dot(hit.Surface.GeometricNormal, next) <= 0.0)
		return float3(0.0);
	float size = 4.0 * length(area.AxisX) * length(area.AxisY);
	float density = chosenWeight / total * distanceSquared / (size * facing);
	float3 radiance = area.Radiance * GetAreaLightRangeWindow(hit.Surface.Position, area);
	HitShading shading = hit.Exact;
	shading.Surface.SpecularNormal = bounce.Normal;
	float3 light = ShadeDirection(shading, next, radiance / density, 0.0);
	if (!chosenOfAll)
		light *= GetShareOfWays(density, GetBounceDensity(bounce, next));
	return any(light > float3(0.0)) && IsLampSeen(hit.Surface, record, target, lighting) ? light : float3(0.0);
}

// The luminance of the rect lights a bounce toward `next` runs into, for its share of the ways to find them: what a smooth floor
// shows of a panel, which points drawn on the panel almost never hit.
float3 GetRectLampsAlong(PathHit hit, HitLighting lighting, PathBounce bounce, float3 next, float total)
{
	float3 luminance = float3(0.0);
	if (!(total > 0.0))
		return luminance;
	PathLampList list = FindPathLamps(hit.Surface.Position);
	for (uint entry = 0u; entry < list.Count; entry++)
	{
		uint index = GetPathLamp(list, entry);
		if (index == ST_RAY_NO_LIGHT)
			continue;
		LightRecord record = u_RayLightRecords[index];
		if (!IsRectLamp(record))
			continue;
		AreaLight area = LoadRayAreaLight(record);
		float facing = -dot(next, area.Normal);
		if (area.TwoSided ? facing == 0.0 : facing <= 0.0)
			continue;
		float3 toCenter = area.Center - hit.Surface.Position;
		float distance = -dot(toCenter, area.Normal) / facing;
		if (distance <= 0.0)
			continue;
		float3 onFace = next * distance - toCenter;
		if (abs(dot(onFace, area.AxisX)) > dot(area.AxisX, area.AxisX) || abs(dot(onFace, area.AxisY)) > dot(area.AxisY, area.AxisY))
			continue;
		float weight = GetPathLampWeight(hit, record);
		float window = GetAreaLightRangeWindow(hit.Surface.Position, area);
		if (!(weight > 0.0) || !(window > 0.0) || !IsLampSeen(hit.Surface, record, hit.Surface.Position + next * distance, lighting))
			continue;
		float size = 4.0 * length(area.AxisX) * length(area.AxisY);
		float density = weight / total * distance * distance / (size * abs(facing));
		luminance += area.Radiance * (window * GetShareOfWays(GetBounceDensity(bounce, next), density));
	}
	return luminance;
}

#endif
