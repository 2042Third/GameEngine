#ifndef ST_SCREEN_REFLECTION_DEPTH_SLANG
#define ST_SCREEN_REFLECTION_DEPTH_SLANG

// The depths screen-space reflections measure by: a depth's view distance, how thick a surface is taken to be, and the cells of the
// nearest depths the spatial march asks before a pixel's own. The includer includes Include/Scene.slang's frame constants first.

// How far behind a surface a ray may be at the first point behind it and still hit it: what the ray's depth changed by
// since its previous point (it crossed the surface in between), plus the larger of these margins (the surface's own depth
// changes between the two points' pixels) in meters and as a fraction of the ray's distance.
static const float c_MinThickness = 0.05;
static const float c_ThicknessScale = 0.02;
static const float c_SkyDistance = 1.0e30; // The depth buffer's 0 (nothing drawn): nothing to cross
static const int c_NearestDepthCell = 8; // Pixels a side of a texel of Effects/ReflectionNearestDepth.comp: RenderData::c_ReflectionNearestDepthCell

// The view distance (along the camera's forward axis) of a depth: the inverse projection's z and w rows do not depend on x and
// y (the jitter only offsets them). Only for depths in front of the far plane (above 0, reversed-Z).
float GetViewDistance(float depth)
{
	float4x4 inverse = u_Frame.InverseProjection;
	return -(transpose(inverse)[2].z * depth + transpose(inverse)[3].z) / (transpose(inverse)[2].w * depth + transpose(inverse)[3].w);
}

// The thickness tolerance of a surface at a view distance: what the march assumes lies behind a depth.
float GetThickness(float distance)
{
	return max(c_MinThickness, c_ThicknessScale * distance);
}

// The depth a ray's point must have at least (reversed-Z) to lie in front of everything a cell shows, whose nearest depth this is, with the
// thickness tolerance to spare and a twentieth of it for rounding: the depth of that view distance (GetViewDistance's inverse). Below
// every depth where the cell shows nothing. At a point as near as its own cell's and the one before's the march can cross nothing.
float GetClearDepth(float nearestDepth)
{
	if (nearestDepth <= 0.0)
		return -1.0;
	float distance = GetViewDistance(nearestDepth);
	distance -= 1.05 * GetThickness(distance);
	if (distance < 1e-4)
		return 2.0; // At the camera: nothing lies in front of it
	float4x4 rows = transpose(u_Frame.InverseProjection);
	return -(rows[3].z + distance * rows[3].w) / (rows[2].z + distance * rows[2].w);
}

#endif
