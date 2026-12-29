#include "Include/GIRays.slang"

// Where the rays of the finest cascade's probes start (Docs/DeveloperGuide.md, "Global illumination": GI on rays). GI/ProbeValidity.comp
// moves a probe that voxels cover off them, by up to half a spacing, and the gather must read it there: it looks for its probes through
// the voxels. But a voxel is a wall where the surface is a thin face: beside a red box that rests, the light was measured a quarter of a
// meter further from it than the grid says, and the ground there took a third of the red it took while the box moved. So the rays of a
// moved probe start at its own place again, only ST_GI_ORIGIN_CLEARANCE spacings off the triangles about it. Short rays all around tell.
// A place just inside a solid (one meets a surface's back) is left through that surface, where the voxels moved the probe through it
// too: a thin wall has another room behind it, and as a box passed a probe the start would jump. The rays start where the voxels moved
// the probe when the place lies deeper, when all rays meet nothing (the voxels know more than they reach), and where surfaces face each
// other across it (the gap under a sphere that stands on a floor): the voxels look for the open side of a gap, and from its middle the
// floor under the sphere darkened to 0.48 of the floor beside it, for 0.58. So they do where anything stands between the start and the
// voxels' place: a voxel holds both sides of a thin partition, and the voxels put half of the probes beside one on its far side. A probe
// the voxels killed stays dead: the gather could not read it. The near probes' rays start where the voxels moved the probes: by an eighth
// of a meter at most, which changed no light beside the box.

Texture3D<float4> u_Validity : register(t91, space3);
[vk::image_format("rgba8")] RWTexture3D<float4> o_Origins : register(u0, space3); // As the validity: its r, and the move of the rays' start

#define ST_GI_ORIGIN_CLEARANCE 0.1
#define ST_GI_ORIGIN_DEEPEST 0.3 // How deep inside a solid a place is left through its surface, in spacings: half a spacing encodes
#define ST_GI_ORIGIN_FACING 0.5  // The cosine to an axis from which a surface counts as facing along it
#define ST_GI_ORIGIN_SIDE 0.7    // The cosine between a surface's normal and the voxels' move from which both leave on one side

[numthreads(4, 4, 4)]
void main(uint3 globalID : SV_DispatchThreadID)
{
	if (any(globalID >= u_Pass.Grid.xyz))
		return;
	float spacing = u_Pass.Interval.x;
	float4 validity = u_Validity.Load(int4(int3(globalID), 0));
	o_Origins[globalID] = validity;
	float3 voxelsMove = DecodeProbeMove(validity, spacing);
	if (validity.r <= 0.0 || all(voxelsMove == float3(0.0, 0.0, 0.0)))
		return;
	float3 position = GetPassProbePosition(globalID, spacing);
	float clearance = ST_GI_ORIGIN_CLEARANCE * spacing;
	RayCone cone = MakeRayCone(0.0, ST_GI_RAY_MASK_SPREAD);
	float3 left = float3(0.0, 0.0, 0.0); // Out of the solid the place lies in
	[loop]
	for (uint attempt = 0u; attempt < 2u; attempt++)
	{
		bool met = false;
		bool inside = false;
		float depth = ST_GI_ORIGIN_DEEPEST * spacing;
		float3 wayOut = float3(0.0, 0.0, 0.0);
		// The surfaces' normals along each half axis: both far from zero, two of them face each other.
		float3 facingUp = float3(0.0, 0.0, 0.0);
		float3 facingDown = float3(0.0, 0.0, 0.0);
		// The largest push along each half axis: the two walls of a corner add up, two surfaces that face one way do not.
		float3 up = float3(0.0, 0.0, 0.0);
		float3 down = float3(0.0, 0.0, 0.0);
		[loop]
		for (uint index = 0u; index < 27u; index++)
		{
			int3 offset = int3(int(index % 3u) - 1, int((index / 3u) % 3u) - 1, int(index / 9u) - 1);
			int axes = abs(offset.x) + abs(offset.y) + abs(offset.z);
			if (axes != 1 && axes != 3) // The axes and the corners: fourteen rays
				continue;
			float3 direction = normalize(float3(offset));
			RayHit hit = TraceClosest(position + left, direction, 0.0, spacing, cone, ST_RAY_WORLD, 0u, ST_GI_RAY_CANDIDATES);
			if (!hit.Hit)
				continue;
			met = true;
			InstanceData instance = u_Instances[hit.Record];
			uint3 vertices = LoadRayTriangle(u_RayRecords[hit.Record], hit.Primitive);
			float3 first = LoadRayPosition(vertices.x);
			float3 normal = normalize(TransformNormal(instance, cross(LoadRayPosition(vertices.y) - first, LoadRayPosition(vertices.z) - first)));
			normal = dot(normal, direction) > 0.0 ? -normal : normal; // Toward the place
			float away = -dot(normal, direction) * hit.Distance;      // From the surface's plane
			if (!hit.FrontFace)
			{
				inside = true;
				if (away < depth && dot(-normal, voxelsMove) > ST_GI_ORIGIN_SIDE * length(voxelsMove))
				{
					depth = away;
					wayOut = -normal * (away + clearance);
				}
				continue;
			}
			facingUp = max(facingUp, normal);
			facingDown = min(facingDown, normal);
			float3 push = normal * max(clearance - away, 0.0);
			up = max(up, push);
			down = min(down, push);
		}
		if (inside)
		{
			if (attempt > 0u || all(wayOut == float3(0.0, 0.0, 0.0)))
				return;
			left = wayOut;
			continue;
		}
		if (met && !any(min(facingUp, -facingDown) > float3(ST_GI_ORIGIN_FACING, ST_GI_ORIGIN_FACING, ST_GI_ORIGIN_FACING)))
		{
			// The gather reads the probe where the voxels put it: nothing may stand between the two.
			float4 origins = float4(validity.r, EncodeProbeMove(left + up + down, spacing));
			float3 start = DecodeProbeMove(origins, spacing);
			float3 between = voxelsMove - start;
			float apart = length(between);
			if (apart <= 1e-4 || TraceVisible(position + start, between / apart, 0.0, apart, cone, ST_RAY_WORLD, 0u, ST_GI_RAY_CANDIDATES))
				o_Origins[globalID] = origins;
		}
		return;
	}
}
