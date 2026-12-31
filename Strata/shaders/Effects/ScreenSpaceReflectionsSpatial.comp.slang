#include "Include/Common.slang"

#include "Include/Scene.slang"

// Screen-space reflections at RendererQualitySettings::Reflections Spatial and SpatialHigh (SceneRenderer::
// TraceSpatialReflections, in GPU.Reflections, after the prepass): every pixel at full resolution, the same in every frame (no
// TAA needed). A ray along the view reflected about the surface target's normal is marched in screen space against the
// frame's depth in Steps steps over its whole length, closer together near its start; a step whose segment crossed a
// surface's depth is a candidate, refined by bisection and kept only when the crossing is valid (behind its own surface by
// no more than a tolerance, on one continuous surface), else the march goes on. Its steps are offset by a fixed 4x4
// pattern (GTAO's order), so neighboring pixels sample between each other's steps and the resolve
// (Effects/ReflectionResolve.comp) averages them. (A hierarchical march over a nearest-depth pyramid ran out of steps on
// rays grazing a floor, whose nearer pixels below the ray fill every coarse cell: at 3840x2160 a polished floor reflected
// a wall as broken stripes.)
//
// What a ray sees is the previous frame's picture, fetched where the hit surface was along its motion vector and scaled to this frame's
// pre-exposure: last frame's light moved to where it is now, never one reflection mixed with an earlier one. With temporal anti-aliasing that
// is the picture it resolved, its history: a frame of its own shows a thin bright thing at some of its offsets and not at others, and a
// reflection made of that would come and go with it. Otherwise it is the scene-color copy, made after the sky and before the transparent
// surfaces. Smooth surfaces read it at full resolution; rougher ones the half-resolution copy's blurred levels at roughness x (levels - 1), as
// glass does, blended over roughness 0.05 to 0.15. A frame without a previous picture (the first, a camera cut, a reset) is not traced. The
// depths the rays are marched against have their narrow gaps closed for the same reason (Effects/ReflectionDepth.comp).
//
// With ST_HALF_TRACE (registered as Effects/ScreenSpaceReflections.comp) this is the trace of Checkerboard, Medium's: the first pixel of
// every 2x2 block, into a half-resolution target (its resolve: Effects/ReflectionResolveHalf.comp), with fewer steps, and the history at full
// resolution whatever the roughness.
//
// With ST_NO_OFFSET (registered as Effects/ScreenSpaceReflectionsSpatialNoOffset.comp and ...NoOffsetLightSurfaces.comp) it is that of frames
// without temporal anti-aliasing, which show the same in every frame of a still view: the depth has no gaps closed, and what keeps a find from
// coming and going with the frame's offset is left out: it cost 0.05 to 0.1 ms at 3840x2160 behind a branch that was never taken.
//
// Output: rgb the reflected luminance (pre-exposed) times the confidence, a the confidence. With ST_SSR_LIGHT_SURFACES (Effects/ScreenSpaceReflectionsSpatialLightSurfaces.comp,
// frames with a rect light) light surfaces trace nothing and send no light; frames without rect lights run this form as it
// always was.

// Slots of this pass's own layout (its frame constants and linear clamp sampler at Include/Scene.slang's slots).
Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Surface : register(t23); // xy: octahedral view-space normal (normal-mapped), z: roughness
Texture2D<float4> u_Velocity : register(t24);
Texture2D<float4> u_PreviousColor : register(t25);       // Full resolution or the TAA's history
Texture2D<float4> u_Normals : register(t26);             // The prepass's geometric view-space normals (octahedral)
#ifndef ST_HALF_TRACE
Texture2D<float4> u_PreviousColorLevels : register(t27); // Half resolution, blurred levels
#endif
Texture2D<float4> u_ClearDepth : register(t29);          // GetClearDepth of every 8x8 pixels, negative where u_ClosedDepth holds them (Effects/ReflectionDepth.comp)
Texture2D<float4> u_ClosedDepth : register(t30);         // The depth without narrow gaps and things, only in cells that had some
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Reflections : register(u0);

#include "Include/ScreenReflections.slang"
#include "Include/HalfReflections.slang"

struct SpatialReflectionParameters
{
	float Intensity;     // The confidence's scale
	float MaxRoughness;  // Rougher surfaces reflect nothing; the confidence fades over the last quarter below it
	float HistoryScale;  // The frame's pre-exposure over the copy's
	uint Steps;          // Steps of the march along the ray
	uint RefineSteps;    // Bisections of a hit
	uint ColorLevels;    // Levels of u_PreviousColorLevels
	uint MaxCandidates;  // Refined candidates a ray may reject before it finds nothing
	uint FetchAll;       // 1: every step fetches its pixel's depth, whatever the nearest around it is
};
[[vk::push_constant]] ConstantBuffer<SpatialReflectionParameters> u_Reflections;

// How far from a pixel its find still reaches, for IsOwnedByPlane: the resolve's kernel and, at half resolution, twice that and the forward
// pass's bilinear lookup.
#ifdef ST_HALF_TRACE
static const int c_Reach = 7;
#else
static const int c_Reach = 2;
#endif

static const float c_SharpRoughness = 0.05; // Up to this roughness the full-resolution copy alone
static const float c_BlurredRoughness = 0.15; // From this roughness its blurred levels alone

// A point of the march: where along the ray (0 to 1), the view distance of the ray's point and that of the depth buffer's
// surface at its pixel (c_SkyDistance where nothing was drawn).
struct MarchPoint
{
	float Along;
	float RayDistance;
	float SceneDistance;
};

// Whether a pixel's cell held something narrow: what rays meet there is in u_ClosedDepth, elsewhere it is the frame's depth.
bool IsCellClosed(int2 pixel)
{
#ifdef ST_NO_OFFSET
	return false;
#else
	return u_ClearDepth.Load(int3(pixel / c_NearestDepthCell, 0)).r < 0.0;
#endif
}

MarchPoint MakeMarchPoint(float along, float rayDepth, float metDepth)
{
	MarchPoint result;
	result.Along = along;
	result.RayDistance = GetViewDistance(rayDepth);
	result.SceneDistance = metDepth > 0.0 ? GetViewDistance(metDepth) : c_SkyDistance;
	return result;
}

// The point `along` the ray, whose pixel's cell is known to hold something narrow or not.
MarchPoint MarchPointAt(ScreenRay ray, float along, int2 size, bool closed)
{
	float3 point = ray.Start + ray.Delta * along;
	int2 pixel = clamp(int2(point.xy * u_Frame.ViewportSize.xy), int2(0), size - 1);
	float met;
	if (closed)
		met = u_ClosedDepth.Load(int3(pixel, 0)).r;
	else
		met = u_Depth.Load(int3(pixel, 0)).r;
	return MakeMarchPoint(along, point.z, met);
}

// The same where it is not known. Both are fetched at once: few cells hold something narrow, and to wait for the cell first took a tenth of the
// trace's time.
MarchPoint MarchPointAt(ScreenRay ray, float along, int2 size)
{
	float3 point = ray.Start + ray.Delta * along;
	int2 pixel = clamp(int2(point.xy * u_Frame.ViewportSize.xy), int2(0), size - 1);
	float met = u_Depth.Load(int3(pixel, 0)).r;
	if (IsCellClosed(pixel))
		met = u_ClosedDepth.Load(int3(pixel, 0)).r;
	return MakeMarchPoint(along, point.z, met);
}

// The view-space position of the ray's point `along` it.
float3 GetRayPosition(ScreenRay ray, float along)
{
	float3 point = ray.Start + ray.Delta * along;
	float4 position = mul(u_Frame.InverseProjection, float4(UVToNDC(point.xy), point.z, 1.0));
	return position.xyz / position.w;
}

// The pixel that shows the surface whose depth stands at a pixel: that one, or where another's stands in (Effects/ReflectionDepth.comp) the
// one beside it that the depth is from.
int2 GetShownPixel(int2 pixel, int2 size)
{
	static const int2 c_Around[8] = { int2(0, 1), int2(0, -1), int2(1, 0), int2(-1, 0), int2(0, 2), int2(0, -2), int2(2, 0), int2(-2, 0) };
	if (!IsCellClosed(pixel))
		return pixel;
	float depth = u_ClosedDepth.Load(int3(pixel, 0)).r;
	if (u_Depth.Load(int3(pixel, 0)).r == depth)
		return pixel;
	for (uint index = 0u; index < 8u; index++)
	{
		int2 beside = clamp(pixel + c_Around[index], int2(0), size - 1);
		if (u_Depth.Load(int3(beside, 0)).r == depth)
			return beside;
	}
	return pixel;
}

// The plane of the surface a pixel shows, in view space.
void GetSurfacePlane(int2 pixel, int2 size, out float3 planePoint, out float3 planeNormal)
{
	pixel = GetShownPixel(pixel, size);
	float4 planeView = mul(u_Frame.InverseProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), u_Depth.Load(int3(pixel, 0)).r, 1.0));
	planePoint = planeView.xyz / planeView.w;
	planeNormal = OctahedralDecode(TexelFetch(u_Normals, pixel, 0).rg);
}

// The pixel that shows what a ray met, false if it is the ground that the ray runs over (IsRayGround). What lies as that ground does may also be
// the upper edge of a thing that stands there, a pixel high in some frames and not drawn in others: then the thing, beside it at the ray's
// distance, is what the ray met.
bool FindMetPixel(ScreenRay ray, float along, int2 size, out int2 pixel)
{
	static const int2 c_Beside[4] = { int2(0, 1), int2(0, -1), int2(1, 0), int2(-1, 0) };
	float3 point = ray.Start + ray.Delta * along;
	int2 center = GetShownPixel(clamp(int2(point.xy * u_Frame.ViewportSize.xy), int2(0), size - 1), size);
	pixel = center;
	if (!IsRayGround(ray, center))
		return true;
#ifdef ST_NO_OFFSET
	return false;
#else
	float rayDistance = GetViewDistance(point.z);
	for (uint index = 0u; index < 4u; index++)
	{
		int2 beside = clamp(center + c_Beside[index], int2(0), size - 1);
		float depth = u_Depth.Load(int3(beside, 0)).r;
		if (depth > 0.0 && abs(GetViewDistance(depth) - rayDistance) <= GetThickness(rayDistance) && !IsRayGround(ray, beside))
		{
			pixel = beside;
			return true;
		}
	}
	return false;
#endif
}

// Bisects a segment along which the ray passes behind the plane of a surface it was in front of (a line crosses a plane once)
// and keeps the crossing where the depth buffer shows a surface at the ray's depth: that surface, not beyond its edge (the sky,
// or what lies far behind a post's side) and not hidden behind something nearer. Where along the ray the hit is, -1 if none.
float RefinePlaneCrossing(ScreenRay ray, MarchPoint low, MarchPoint high, float3 planePoint, float3 planeNormal, int2 size)
{
	for (uint index = 0u; index < u_Reflections.RefineSteps; index++)
	{
		float along = 0.5 * (low.Along + high.Along);
		MarchPoint middle = MarchPointAt(ray, along, size);
		if (dot(GetRayPosition(ray, along) - planePoint, planeNormal) < 0.0)
			high = middle;
		else
			low = middle;
	}
	float interval = abs(high.RayDistance - low.RayDistance);
	if (high.SceneDistance < c_SkyDistance && abs(high.RayDistance - high.SceneDistance) <= GetThickness(high.SceneDistance) + interval)
		return high.Along;
	if (low.SceneDistance < c_SkyDistance && abs(low.RayDistance - low.SceneDistance) <= GetThickness(low.SceneDistance) + interval)
		return low.Along;
	return -1.0;
}

// Whether the ray at a point is behind its pixel's surface by more than the thickness tolerance: a surface it passes behind.
bool IsPassingBehind(MarchPoint point)
{
	return point.SceneDistance < c_SkyDistance && point.RayDistance > point.SceneDistance + GetThickness(point.SceneDistance);
}

// Bisects a segment from a point in front of a surface (low) to one behind it (high) onto the crossing. A point over the sky
// counts as behind while the low end is on a surface it is not passing behind (the crossing, or that surface's edge, lies
// before it) and as in front otherwise. Comparing it with the low end's depth instead would lose the crossing at a reflected
// wall's top edge: the depth of a wall seen from below its top shrinks toward the top, so a point just beyond the edge is
// nearer than the wall's depth further down where the low end was. While the low end is behind an occluder, a point on a
// surface nearer than the receding ray already was there counts as in front: the ray passes behind that surface and cannot
// have crossed it since.
void BisectCrossing(ScreenRay ray, inout MarchPoint low, inout MarchPoint high, int2 size)
{
	for (uint index = 0u; index < u_Reflections.RefineSteps; index++)
	{
		MarchPoint middle = MarchPointAt(ray, 0.5 * (low.Along + high.Along), size);
		bool behind;
		if (middle.SceneDistance >= c_SkyDistance)
			behind = low.SceneDistance < c_SkyDistance && !IsPassingBehind(low);
		else
		{
			bool passedBefore = IsPassingBehind(low) && middle.RayDistance >= low.RayDistance
				&& middle.SceneDistance + GetThickness(middle.SceneDistance) < low.RayDistance;
			behind = middle.RayDistance > middle.SceneDistance && !passedBefore;
		}
		if (behind)
			high = middle;
		else
			low = middle;
	}
}

// Where along the ray a bisected crossing is, -1 if it is not valid. The hit must be on a surface, behind it by no more than
// the thickness tolerance plus the last interval's change of the ray's distance, and on one continuous surface (the two ends'
// depths as close): a ray that passed behind a thin post fails (its ends sit on the post and on what is far behind it), one
// that met a wall passes. Where the low end is itself behind an occluder, the surface the ray met is hidden there and only the
// high end is checked. Where the interval ends on a surface's last pixel and the sky beyond it, the ray met that surface at
// its edge if it had passed its depth there.
float ValidateCrossing(MarchPoint low, MarchPoint high)
{
	float interval = abs(high.RayDistance - low.RayDistance);
	if (high.SceneDistance >= c_SkyDistance)
	{
		if (low.SceneDistance >= c_SkyDistance || IsPassingBehind(low))
			return -1.0;
		float edgeSlack = GetThickness(low.SceneDistance) + interval;
		return high.RayDistance > low.SceneDistance && high.RayDistance - low.SceneDistance <= edgeSlack ? low.Along : -1.0;
	}
	float slack = GetThickness(high.SceneDistance) + interval;
	bool valid = high.RayDistance > high.SceneDistance && high.RayDistance - high.SceneDistance <= slack
		&& (IsPassingBehind(low) || abs(high.SceneDistance - low.SceneDistance) <= slack);
	return valid ? high.Along : -1.0;
}

// Refines a candidate segment and validates the crossing: where along the ray the hit is, -1 for a false candidate. When the
// bisection closed in on an occluder inside the segment (a thin post between two points on the wall behind it: the ray passes
// behind the post), what lies beyond the occluder is bisected once more from there, so the ray still meets the wall; a segment
// that starts behind an occluder (after a rejected candidate) passes over it the same way.
float RefineCrossing(ScreenRay ray, MarchPoint low, MarchPoint high, int2 size)
{
	MarchPoint segmentEnd = high;
	BisectCrossing(ray, low, high, size);
	float hitAlong = ValidateCrossing(low, high);
	if (hitAlong >= 0.0 || !IsPassingBehind(high) || high.Along >= segmentEnd.Along)
		return hitAlong;
	low = high;
	high = segmentEnd;
	BisectCrossing(ray, low, high, size);
	return ValidateCrossing(low, high);
}

#ifdef ST_SSR_LIGHT_SURFACES
// Whether a texel the hit's color fetches blend shows a light surface (CountLightSurfaceTexels): the full-resolution copy's
// bilinear footprint, and with `radius` (full-resolution pixels) the blurred level's, at its corners.
bool IsNearLightSurface(float2 uv, float radius)
{
	float marked = CountLightSurfaceTexels(uv);
	if (radius > 0.0)
	{
		float2 offset = radius / u_Frame.ViewportSize.xy;
		marked += CountLightSurfaceTexels(uv - offset) + CountLightSurfaceTexels(uv + offset)
			+ CountLightSurfaceTexels(uv + float2(offset.x, -offset.y)) + CountLightSurfaceTexels(uv + float2(-offset.x, offset.y));
	}
	return marked > 0.0;
}
#endif

float4 TraceReflection(int2 pixel, int2 size)
{
	float depth = u_Depth.Load(int3(pixel, 0)).r;
	if (depth <= 0.0)
		return float4(0.0);
	// Where planes claim the pixel and what is around it nothing found here would show. (The frame constants say that there are planes.)
	if (u_Frame.ReflectionParams.x > 1.0 && IsOwnedByPlane(pixel, size, c_Reach))
		return float4(0.0);
	float4 surface = u_Surface.Load(int3(pixel, 0));
	float roughnessFade = clamp((u_Reflections.MaxRoughness - surface.z) / max(0.25 * u_Reflections.MaxRoughness, 1e-4), 0.0, 1.0);
	if (roughnessFade <= 0.0 || u_Reflections.Intensity <= 0.0)
		return float4(0.0);
#ifdef ST_SSR_LIGHT_SURFACES
	// A light surface (its metallic factor c_SurfaceLightMarker) traces nothing: what it shows is the light's emission.
	if (surface.w < 0.0)
		return float4(0.0);
#endif
	ScreenRay ray;
	if (!BeginScreenRay(pixel, depth, OctahedralDecode(surface.xy), ray))
		return float4(0.0);

	// Steps along t in [0, 1] (the ray's start to its end), closer together near the start (contact reflections), the first a
	// pixel or more away (the surface itself is not a hit). Every pixel of a 4x4 block starts at another of 16 offsets (GTAO's
	// order), so neighbors sample between each other's steps and the resolve averages them.
#ifdef ST_HALF_TRACE
	float offset = GetStepOffset(pixel / 2);
#else
	float offset = GetStepOffset(pixel);
#endif
	float minStep = 1.0 / ray.Pixels;
	// A candidate is a step whose segment from the previous point crossed the surface at either end's pixel: in front of its
	// depth at the previous point, behind it at this one. Of the previous pixel's surface it is its plane (the geometric
	// normal's) that must be crossed: that finds the crossing between two samples on it (a reflected wall's top edge, the
	// face of a post narrower than a step), while a ray running in front of a receding floor, beyond each earlier pixel's depth,
	// crosses nothing. A false candidate does not end the march, up to MaxCandidates of them; after that the ray finds nothing
	// (the probes or the sky fill in), which bounds the cost in clutter. After its Steps steps the march takes one more point,
	// half a pixel before the ray's end: the offset steps stop short of the end by up to a step, and on a ray toward the far plane
	// that last step spans everything beyond some tens of meters (a far wall, or the wall behind a post whose image the last step
	// landed on, would show the sky).
	MarchPoint previous;
	previous.Along = 0.0;
	previous.RayDistance = GetViewDistance(ray.Start.z);
	previous.SceneDistance = c_SkyDistance; // The start crosses no surface of its own
	// Most points lie clear in front of what the screen shows around them: neither test below could pass there, whatever the pixel's own
	// depth. Those depths, scattered over the screen, were most of the march's cost, so they are fetched only where the nearest depth of the
	// cell around the point, or around the one before, leaves room for a crossing. The steps are the same ones either way.
	float previousClear = -1.0; // The start's own surface is none
	bool previousClosed = false;
	bool previousFetched = true;
	uint candidates = 0u;
	float hitAlong = -1.0;
	int2 hitPixel = pixel;
	for (uint index = 0u; index <= u_Reflections.Steps && hitAlong < 0.0; index++)
	{
		float fraction = (float(index) + offset) / float(u_Reflections.Steps);
		float along = index < u_Reflections.Steps ? max(fraction * fraction, minStep) : 1.0 - 0.5 * minStep;
		if (index == u_Reflections.Steps && along <= previous.Along)
			break; // A short ray's last step is already past that point
		float3 point = ray.Start + ray.Delta * along;
		int2 stepPixel = clamp(int2(point.xy * u_Frame.ViewportSize.xy), int2(0), size - 1);
		float cell = u_ClearDepth.Load(int3(stepPixel / c_NearestDepthCell, 0)).r;
		float currentClear = abs(cell);
#ifdef ST_NO_OFFSET
		bool currentClosed = false;
#else
		bool currentClosed = cell < 0.0;
#endif
		if (u_Reflections.FetchAll == 0u && point.z >= max(previousClear, currentClear))
		{
			previous.Along = along;
			previousClear = currentClear;
			previousClosed = currentClosed;
			previousFetched = false;
			continue;
		}
		if (!previousFetched)
			previous = MarchPointAt(ray, previous.Along, size, previousClosed);
		MarchPoint current = MarchPointAt(ray, along, size, currentClosed);
		bool candidate = false;
		bool front = previous.RayDistance <= current.SceneDistance;
#ifndef ST_NO_OFFSET
		// The ray's start is on what its pixel shows, so it is behind nothing; right at the foot of a wall it may seem to be by a hair, the wall's depth
		// a row higher being less.
		front = front || (previous.Along <= 0.0 && previous.RayDistance <= current.SceneDistance + GetThickness(current.SceneDistance));
#endif
		if (front && current.RayDistance > current.SceneDistance)
		{
			candidate = true;
			hitAlong = RefineCrossing(ray, previous, current, size);
#ifdef ST_HALF_TRACE
			// A slit wider than those that were closed misleads the bisection: it takes it for a place before the surface and closes in on the
			// slit's edge, beyond where the ray went through. The surface's plane tells where that was. The full-resolution trace, whose steps are
			// shorter and whose rays are four times as many, shows no difference and leaves out the cost (0.04 ms at 3840x2160).
			if (hitAlong < 0.0 && current.SceneDistance < c_SkyDistance)
			{
				float3 planePoint;
				float3 planeNormal;
				GetSurfacePlane(stepPixel, size, planePoint, planeNormal);
				if (dot(GetRayPosition(ray, previous.Along) - planePoint, planeNormal) > 0.0 && dot(GetRayPosition(ray, current.Along) - planePoint, planeNormal) < 0.0)
					hitAlong = RefinePlaneCrossing(ray, previous, current, planePoint, planeNormal, size);
			}
#endif
			// The floor the ray runs along, met by a pixel's one depth, is no candidate and does not count as one.
			if (hitAlong >= 0.0 && !FindMetPixel(ray, hitAlong, size, hitPixel))
			{
				candidate = false;
				hitAlong = -1.0;
			}
		}
		else if (previous.SceneDistance < c_SkyDistance && previous.RayDistance <= previous.SceneDistance
			&& current.RayDistance > previous.SceneDistance - GetThickness(previous.SceneDistance))
		{
			float2 previousUV = (ray.Start + ray.Delta * previous.Along).xy;
			int2 previousPixel = clamp(int2(previousUV * u_Frame.ViewportSize.xy), int2(0), size - 1);
			float3 planePoint;
			float3 planeNormal;
			GetSurfacePlane(previousPixel, size, planePoint, planeNormal);
			if (dot(GetRayPosition(ray, current.Along) - planePoint, planeNormal) < 0.0)
			{
				candidate = true;
				hitAlong = RefinePlaneCrossing(ray, previous, current, planePoint, planeNormal, size);
				if (hitAlong >= 0.0)
					FindMetPixel(ray, hitAlong, size, hitPixel);
			}
		}
		if (candidate && hitAlong < 0.0)
		{
			candidates++;
			if (candidates >= u_Reflections.MaxCandidates)
				break;
		}
		previous = current;
		previousClear = currentClear;
		previousFetched = true;
	}
	if (hitAlong < 0.0)
		return float4(0.0);
	float2 hitUV = (ray.Start + ray.Delta * hitAlong).xy;
	int2 metPixel = clamp(int2(hitUV * u_Frame.ViewportSize.xy), int2(0), size - 1);
	// In a gap the picture shows what is behind it: the surface beside it is what the ray met.
	if (IsCellClosed(metPixel) && u_Depth.Load(int3(metPixel, 0)).r < u_ClosedDepth.Load(int3(metPixel, 0)).r)
		hitUV += float2(hitPixel - metPixel) * u_Frame.ViewportSize.zw;

	// The hit surface where the previous frame showed it. This frame's offset (temporal anti-aliasing's) comes off: the picture is the history,
	// which holds pixel centers, or a frame drawn without one.
	float2 previousUV = hitUV - u_Velocity.Load(int3(hitPixel, 0)).rg - float2(0.5, -0.5) * u_Frame.JitterParams.xy;
	if (any((previousUV < float2(0.0))) || any((previousUV > float2(1.0))))
		return float4(0.0);
	float3 sharp = u_PreviousColor.SampleLevel(u_LinearClampSampler, previousUV, 0.0).rgb;
#ifdef ST_HALF_TRACE
	float3 color = sharp * u_Reflections.HistoryScale;
#else
	float colorLevel = surface.z * float(max(u_Reflections.ColorLevels, 1u) - 1u);
	float3 blurred = u_PreviousColorLevels.SampleLevel(u_LinearClampSampler, previousUV, colorLevel).rgb;
	float3 color = lerp(sharp, blurred, smoothstep(c_SharpRoughness, c_BlurredRoughness, surface.z)) * u_Reflections.HistoryScale;
#endif
#ifdef ST_SSR_LIGHT_SURFACES
#ifdef ST_HALF_TRACE
	float blurRadius = 0.0;
#else
	float blurRadius = smoothstep(c_SharpRoughness, c_BlurredRoughness, surface.z) > 0.0 ? exp2(ceil(colorLevel) + 1.0) : 0.0;
#endif
	// A ray that met a light surface keeps its confidence and sends no light: the probes' and sky's specular are replaced by
	// nothing there, and the area light's own highlight is the panel's reflection, once. The texels the color's fetches blend
	// count too (the blurred level's half-resolution texels reach 2^(level + 1) pixels): a hit beside the panel would otherwise
	// take its light, a bright outline around its image.
	if (IsNearLightSurface(hitUV, blurRadius))
		color = float3(0.0);
#endif
	float confidence = roughnessFade * GetHitConfidence(hitUV, hitPixel, ray) * min(u_Reflections.Intensity, 1.0);
	return float4(SanitizeHDR(color) * confidence, confidence);
}

void st_Main()
{
	int2 pixel = int2(st_GlobalInvocationID.xy);
	int2 size = int2(u_Frame.ViewportSize.xy);
#ifdef ST_HALF_TRACE
	int2 texel = pixel;
	if (any(texel * 2 >= size))
		return;
	pixel = GetHalfTracePixel(u_Depth, u_Surface, texel, size);
	o_Reflections[texel] = TraceReflection(pixel, size);
#else
	if (pixel.x >= size.x || pixel.y >= size.y)
		return;
	o_Reflections[pixel] = TraceReflection(pixel, size);
#endif
}

// --- Entry point ---
[numthreads(8, 8, 1)]
void main(uint3 globalID : SV_DispatchThreadID, uint3 localID : SV_GroupThreadID, uint3 groupID : SV_GroupID, uint localIndex : SV_GroupIndex)
{
	st_GlobalInvocationID = globalID;
	st_LocalInvocationID = localID;
	st_WorkGroupID = groupID;
	st_LocalInvocationIndex = localIndex;
	st_Main();
}
