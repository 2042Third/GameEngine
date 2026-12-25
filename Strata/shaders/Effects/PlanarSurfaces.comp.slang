#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/PlanarSurfaces.slang"
#ifdef ST_PLANAR_MOTION
#include "Include/PlanarMotion.slang"
#endif

// Lays the frame's planar reflections on the surfaces that take them (SceneRenderer::ComposePlanarSurfaces), at full resolution:
// rgb the reflected luminance (pre-exposed) times the plane's weight, a the weight. The forward pass reads it in place of
// screen-space reflections (Forward.frag's u_ScreenReflections), which join it afterwards where the weight leaves room
// (Effects/PlanarSurfacesMerge.comp).
//
// What a plane shows at a surface: the surface's view ray reflected about the plane, bent by the surface's normal map, followed
// to where the picture's own depth says it meets something. A flat mirror's ray stays on one texel whatever that distance is; a
// ripple moves what is near the surface little and what is far more, as water does.
//
// The ST_PLANAR_MOTION form (frames temporal anti-aliasing resolves) also writes how far each pixel's reflected image moved since the
// previous frame, for the resolve to follow (PostProcess/TAA.comp): the picture's motion vector, turned left to right as the picture
// is. It holds the camera's motion, the mirror's and that of the thing reflected; the surface's own motion has nothing to do with it.

Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Surface : register(t23);  // The prepass's surface target: the shading normal, roughness, metallic
Texture2D<float4> u_Normals : register(t26);  // The triangles' view-space normals (octahedral)
StructuredBuffer<PlanarSurfaceBuffer> u_PlanarSurfaces : register(t27);
Texture2D<float4> u_MirrorColor0 : register(t28);
Texture2D<float4> u_MirrorColor1 : register(t29);
Texture2D<float4> u_MirrorColor2 : register(t30);
Texture2D<float4> u_MirrorColor3 : register(t31);
Texture2D<float4> u_MirrorDepth0 : register(t32);
Texture2D<float4> u_MirrorDepth1 : register(t33);
Texture2D<float4> u_MirrorDepth2 : register(t34);
Texture2D<float4> u_MirrorDepth3 : register(t35);
// The pictures at half their size and less, a level each (SceneRenderer::CopySceneColor)
Texture2D<float4> u_MirrorBlurred0 : register(t40);
Texture2D<float4> u_MirrorBlurred1 : register(t41);
Texture2D<float4> u_MirrorBlurred2 : register(t42);
Texture2D<float4> u_MirrorBlurred3 : register(t43);
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Reflections : register(u0);
#ifdef ST_PLANAR_MOTION
Texture2D<float4> u_Velocity : register(t24); // The surfaces' own motion
Texture2D<float4> u_MirrorMotion0 : register(t36);
Texture2D<float4> u_MirrorMotion1 : register(t37);
Texture2D<float4> u_MirrorMotion2 : register(t38);
Texture2D<float4> u_MirrorMotion3 : register(t39);
[vk::image_format("r32ui")] RWTexture2D<uint> o_Motion : register(u1); // PackHalf2x16: RG16F would need the extended formats
#endif

static const float c_SkyMeters = 1.0e6; // As far as a picture's sky is
static const uint c_DepthSteps = 2u;    // How often a ray's end is looked up again where the last look found it

float3 SampleMirror(uint index, float2 uv)
{
	switch (index)
	{
		case 0u: return u_MirrorColor0.SampleLevel(u_LinearClampSampler, uv, 0.0).rgb;
		case 1u: return u_MirrorColor1.SampleLevel(u_LinearClampSampler, uv, 0.0).rgb;
		case 2u: return u_MirrorColor2.SampleLevel(u_LinearClampSampler, uv, 0.0).rgb;
		default: return u_MirrorColor3.SampleLevel(u_LinearClampSampler, uv, 0.0).rgb;
	}
}

// The picture between its texels with a Catmull-Rom kernel (five bilinear samples of it, without the corners): what ripples move off
// the texels, and a picture of fewer pixels than the frame, stay as sharp as they were drawn. On a texel's center it is that texel.
// Never outside what the samples hold, so bright edges ring no dark or brighter lines.
float3 SampleMirrorSharp(uint index, PlanarSurfaceData plane, float2 uv)
{
	float2 texel = uv * plane.Size.xy;
	float2 center = floor(texel - 0.5) + 0.5;
	float2 f = texel - center;
	float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
	float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
	float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
	float2 w3 = f * f * (-0.5 + 0.5 * f);
	float2 w12 = w1 + w2;
	float2 before = (center - 1.0) / plane.Size.xy;
	float2 middle = (center + w2 / w12) / plane.Size.xy;
	float2 after = (center + 2.0) / plane.Size.xy;
	float3 inner = SampleMirror(index, middle);
	float3 left = SampleMirror(index, float2(before.x, middle.y));
	float3 right = SampleMirror(index, float2(after.x, middle.y));
	float3 top = SampleMirror(index, float2(middle.x, before.y));
	float3 bottom = SampleMirror(index, float2(middle.x, after.y));
	float innerWeight = w12.x * w12.y;
	float4 outerWeights = float4(w0.x * w12.y, w3.x * w12.y, w12.x * w0.y, w12.x * w3.y);
	float3 sum = inner * innerWeight + left * outerWeights.x + right * outerWeights.y + top * outerWeights.z + bottom * outerWeights.w;
	float3 least = min(inner, min(min(left, right), min(top, bottom)));
	float3 most = max(inner, max(max(left, right), max(top, bottom)));
	return clamp(sum / (innerWeight + dot(outerWeights, float4(1.0, 1.0, 1.0, 1.0))), least, most);
}

float3 SampleBlurredMirror(uint index, float2 uv, float level)
{
	switch (index)
	{
		case 0u: return u_MirrorBlurred0.SampleLevel(u_LinearClampSampler, uv, level).rgb;
		case 1u: return u_MirrorBlurred1.SampleLevel(u_LinearClampSampler, uv, level).rgb;
		case 2u: return u_MirrorBlurred2.SampleLevel(u_LinearClampSampler, uv, level).rgb;
		default: return u_MirrorBlurred3.SampleLevel(u_LinearClampSampler, uv, level).rgb;
	}
}

// The picture's mean over about `width` of its texels: between the levels, the picture itself counting as the first.
float3 SampleMirrorWide(uint index, PlanarSurfaceData plane, float2 uv, float width)
{
	float level = clamp(log2(max(width, 1.0)), 0.0, plane.Shown.z);
	if (level >= 1.0)
		return SampleBlurredMirror(index, uv, level - 1.0);
	return lerp(SampleMirror(index, uv), SampleBlurredMirror(index, uv, 0.0), level);
}

float LoadMirrorDepth(uint index, int2 texel)
{
	switch (index)
	{
		case 0u: return u_MirrorDepth0.Load(int3(texel, 0)).r;
		case 1u: return u_MirrorDepth1.Load(int3(texel, 0)).r;
		case 2u: return u_MirrorDepth2.Load(int3(texel, 0)).r;
		default: return u_MirrorDepth3.Load(int3(texel, 0)).r;
	}
}

#ifdef ST_PLANAR_MOTION
float2 LoadMirrorMotion(uint index, int2 texel)
{
	switch (index)
	{
		case 0u: return u_MirrorMotion0.Load(int3(texel, 0)).rg;
		case 1u: return u_MirrorMotion1.Load(int3(texel, 0)).rg;
		case 2u: return u_MirrorMotion2.Load(int3(texel, 0)).rg;
		default: return u_MirrorMotion3.Load(int3(texel, 0)).rg;
	}
}

// How far what a plane's picture shows at `uv` moved over the screen of a flat mirror since the previous frame. Around the texel the
// nearest thing of the picture counts, so that the reflected things' edges move with them.
float2 GetReflectedMotion(uint index, PlanarSurfaceData plane, float2 uv, float3 direction)
{
	if (plane.Shown.y < 0.5)
		return float2(ST_NO_REFLECTED_MOTION);
	int2 size = int2(plane.Size.xy);
	int2 texel = int2(uv * plane.Size.xy);
	int2 nearest = texel;
	float nearestDepth = LoadMirrorDepth(index, texel);
	for (uint neighbor = 0u; neighbor < 4u; neighbor++)
	{
		int2 offset = int2((neighbor & 1u) != 0u ? 1 : -1, (neighbor & 2u) != 0u ? 1 : -1);
		int2 other = clamp(texel + offset, int2(0), size - 1);
		float depth = LoadMirrorDepth(index, other);
		if (depth > nearestDepth)
		{
			nearestDepth = depth;
			nearest = other;
		}
	}
	if (nearestDepth > 0.0)
		return LoadMirrorMotion(index, nearest) * float2(-1.0, 1.0);
	// The sky, infinitely far: where the direction it lies in behind the mirror was.
	float4 behind = float4(reflect(direction, plane.Plane.xyz), 0.0);
	return GetClipMotion(mul(u_Frame.UnjitteredViewProjection, behind), mul(u_Frame.PreviousViewProjection, behind));
}
#endif

// How far along the ray (meters) lies what the picture shows at a UV.
float GetMirroredDistance(uint index, PlanarSurfaceData plane, float2 uv, float3 position, float3 direction)
{
	float depth = LoadMirrorDepth(index, int2(uv * plane.Size.xy));
	return depth > 0.0 ? max(dot(GetMirroredPosition(plane, uv, depth) - position, direction), 0.0) : c_SkyMeters;
}

#ifdef ST_PLANAR_MOTION
// Where on the screen (UV, without the offset of anti-aliasing) the surface at a pixel showed, a frame ago, what lies near `thing`
// along its reflected ray: the ripples stay on the surface, and the camera saw them from where it was. False where the pixel shows no
// surface near the plane.
bool GetPreviousImage(PlanarSurfaceData plane, int2 pixel, float3 thing, out float2 image)
{
	image = float2(0.0);
	float depth = u_Depth.Load(int3(pixel, 0)).r;
	if (depth <= 0.0)
		return false;
	float4 relative = mul(u_Frame.InverseViewProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	float3 position = relative.xyz / relative.w;
	if (abs(dot(plane.Plane, float4(position, 1.0))) > plane.Limits.y)
		return false;
	float3 view = u_Frame.CameraForward.w > 0.5 ? u_Frame.CameraForward.xyz : normalize(position - plane.PreviousCamera.xyz);
	float3 geometricNormal = mul((float3x3)(u_Frame.InverseView), OctahedralDecode(u_Normals.Load(int3(pixel, 0)).xy));
	float3 shadingNormal = mul((float3x3)(u_Frame.InverseView), OctahedralDecode(u_Surface.Load(int3(pixel, 0)).xy));
	float3 direction = GetMirrorDirection(plane, view, GetMirrorNormal(plane, geometricNormal, shadingNormal));
	float3 seen = position + direction * max(dot(thing - position, direction), 0.0);
	float4 clip = mul(plane.PreviousViewProjection, float4(GetBehindMirror(plane, seen), 1.0));
	if (clip.w <= 0.0)
		return false;
	image = NDCToUV(clip.xy / clip.w);
	return true;
}

// How much the image a rippled surface showed a frame ago moves over the screen by a pixel's step along an axis, looked up `reach`
// pixels away; as on a flat mirror where there is no surface to ask.
float2 GetImageGrowth(PlanarSurfaceData plane, int2 pixel, int2 size, int2 reach, float2 flat, float3 thing, float2 here)
{
	int2 other = clamp(pixel + reach, int2(0), size - 1);
	float2 there;
	if (all(other == pixel) || !GetPreviousImage(plane, other, thing, there))
		return flat;
	return (there - here) * u_Frame.ViewportSize.xy / float(other.x - pixel.x + other.y - pixel.y);
}

// The motion of an image seen in ripples, which stay on the surface while the image moves by `motion` under them. What a pixel shows was
// shown a frame ago by another place of the surface: the one that had it in its ripples then (GetPreviousImage), found with two steps of
// Newton's method from the pixel's own. That place moved with the surface, so the image came from there.
float2 FollowRipples(PlanarSurfaceData plane, int2 pixel, int2 size, float2 motion, float3 position, float3 direction, float distance)
{
	float3 thing = position + direction * distance;
	float4 clip = mul(u_Frame.UnjitteredViewProjection, float4(GetBehindMirror(plane, thing), 1.0));
	float2 here;
	if (clip.w <= 0.0 || !GetPreviousImage(plane, pixel, thing, here))
		return motion;
	float2 previous = NDCToUV(clip.xy / clip.w) - motion;
	float2 gap = (previous - here) * u_Frame.ViewportSize.xy;
	// At least a few pixels away: over less the rounding of the normals counts as ripples.
	static const float c_LeastReach = 3.0;
	int2 reach = int2(clamp(round(abs(gap)), c_LeastReach, 32.0)) * int2(gap.x < 0.0 ? -1 : 1, gap.y < 0.0 ? -1 : 1);
	float2 growthX = GetImageGrowth(plane, pixel, size, int2(reach.x, 0), float2(1.0, 0.0), thing, here);
	float2 growthY = GetImageGrowth(plane, pixel, size, int2(0, reach.y), float2(0.0, 1.0), thing, here);
	float determinant = growthX.x * growthY.y - growthX.y * growthY.x;
	if (determinant < 0.1)
		return u_Velocity.Load(int3(pixel, 0)).rg; // A fold of the image, which the surface carries
	float2 way = float2(gap.x * growthY.y - gap.y * growthY.x, gap.y * growthX.x - gap.x * growthX.y) / determinant;
	int2 nearby = clamp(pixel + int2(round(way)), int2(0), size - 1);
	float2 there;
	if (any(nearby != pixel) && GetPreviousImage(plane, nearby, thing, there))
	{
		gap = (previous - there) * u_Frame.ViewportSize.xy;
		way = float2(nearby - pixel) + float2(gap.x * growthY.y - gap.y * growthY.x, gap.y * growthX.x - gap.x * growthX.y) / determinant;
	}
	return u_Velocity.Load(int3(nearby, 0)).rg - way * u_Frame.ViewportSize.zw;
}
#endif

// How much a position counts where the plane's picture is asked for it: less the farther outside the picture it lies, whose edge then
// stands for it, and nothing from a tenth of the picture's size on or behind its camera.
float GetPictureShare(PlanarSurfaceData plane, float3 position)
{
	static const float c_Beyond = 0.1;
	float4 clip = mul(plane.ViewProjection, float4(position, 1.0));
	if (clip.w <= 0.0)
		return 0.0;
	float2 outside = max(abs(clip.xy / clip.w) - 1.0, float2(0.0)) * 0.5;
	return clamp(1.0 - max(outside.x, outside.y) / c_Beyond, 0.0, 1.0);
}

// What a surface as rough as `roughness` reflects of the plane's picture: the light its microfacets (GGX, the forward pass's) turn to the
// eye, weighed as they shade it. Eight of them stand for an eighth each, tilted along the way the view runs over the surface, where
// a rough reflection is drawn out the most; the picture's blurred levels cover what lies between them and beside them. How wide that is
// in the picture follows how far away each finds something: at its foot a thing's reflection is sharp, and higher up it is not.
float3 GetMirroredLight(uint index, PlanarSurfaceData plane, float2 uv, float3 position, float3 view, float3 normal, float distance, float roughness)
{
	// Tilts, in units of the roughness squared, that split the distribution of the microfacets' into eight equal parts (their middles,
	// and the parts' widths). Beside them the distribution is as wide as the root of 1 and their square: the taps stand in the middles of
	// its halves by turns.
	static const float c_Tilts[4] = { 0.126, 0.404, 0.801, 1.807 };
	static const float c_Widths[4] = { 0.258, 0.319, 0.557, 1.6 };
	static const float c_Beside = 0.44;
	static const float c_WidthBeside = 0.8;

	float3 sharp = SampleMirrorSharp(index, plane, uv);
	float alpha = roughness * roughness;
	// Texels of the picture per meter at a meter's depth, and a tilt of `alpha`'s way in it: it turns the ray by twice that.
	float focal = 0.5 * length(plane.ViewProjection[1].xyz) * plane.Size.y;
	float3 direction = GetMirrorDirection(plane, view, normal);
	float spread = 2.0 * alpha * distance * focal / max(dot(plane.ViewProjection[3], float4(position + direction * distance, 1.0)), 1.0e-3);
	float blurred = clamp(2.0 * spread - 1.0, 0.0, 1.0); // Under half a texel it is sharp
	if (plane.Shown.z < 1.0 || blurred <= 0.0)
		return sharp;

	float facing = clamp(-dot(view, normal), 0.0, 1.0);
	float3 along = view + normal * facing;
	float length2 = dot(along, along);
	along = length2 > 1.0e-6 ? along / sqrt(length2) : normalize(cross(normal, abs(normal.x) < 0.7 ? float3(1.0, 0.0, 0.0) : float3(0.0, 0.0, 1.0)));
	float3 across = cross(normal, along);
	float alpha2 = alpha * alpha;
	float3 sum = float3(0.0);
	float weights = 0.0;
	for (uint tap = 0u; tap < 8u; tap++)
	{
		uint part = tap >> 1;
		float side = (tap & 1u) != 0u ? -alpha : alpha;
		float beside = sqrt(1.0 + c_Tilts[part] * c_Tilts[part]);
		float3 facet = normalize(normal + along * (side * c_Tilts[part]) + across * ((part & 1u) != 0u ? -side : side) * (c_Beside * beside));
		float3 ray = reflect(view, facet);
		float seen = -dot(view, facet);
		float rise = dot(ray, normal);
		if (seen <= 0.0 || rise <= 0.0 || dot(ray, plane.Plane.xyz) <= 0.0)
			continue; // Into the surface
		float shown = 2.0 * rise / (rise + sqrt(alpha2 + (1.0 - alpha2) * rise * rise)); // Not hidden from the light by other microfacets
		float weight = seen / dot(normal, facet) * shown;
		float2 at = GetMirrorUV(plane, position + ray * distance);
		float reach = GetMirroredDistance(index, plane, at, position, ray);
		float3 end = position + ray * reach;
		at = GetMirrorUV(plane, end);
		weight *= GetPictureShare(plane, end);
		float unit = 2.0 * alpha * reach * focal / max(dot(plane.ViewProjection[3], float4(end, 1.0)), 1.0e-3);
		sum += weight * SampleMirrorWide(index, plane, at, unit * max(c_Widths[part], c_WidthBeside * beside * facing));
		weights += weight;
	}
	return weights > 0.0 ? lerp(sharp, sum / weights, blurred) : sharp;
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	int2 pixel = int2(dispatchID.xy);
	int2 size = int2(u_Frame.ViewportSize.xy);
	if (any(pixel >= size))
		return;
	float4 reflection = float4(0.0);
#ifdef ST_PLANAR_MOTION
	float2 motion = float2(ST_NO_REFLECTED_MOTION);
#endif
	float depth = u_Depth.Load(int3(pixel, 0)).r;
	float4 surface = u_Surface.Load(int3(pixel, 0));
	if (depth > 0.0 && surface.z < 1.0)
	{
		float4 relative = mul(u_Frame.InverseViewProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
		float3 position = relative.xyz / relative.w;
		float3 view = u_Frame.CameraForward.w > 0.5 ? u_Frame.CameraForward.xyz : normalize(position);
		float3 geometricNormal = mul((float3x3)(u_Frame.InverseView), OctahedralDecode(u_Normals.Load(int3(pixel, 0)).xy));
		float3 shadingNormal = mul((float3x3)(u_Frame.InverseView), OctahedralDecode(surface.xy));
		uint count = min(u_PlanarSurfaces[0].PlaneCounts.x, ST_MAX_PLANAR_SURFACES);
		for (uint index = 0u; index < count; index++)
		{
			PlanarSurfaceData plane = u_PlanarSurfaces[0].Planes[index];
			float weight = GetPlaneWeight(plane, position, geometricNormal, surface.z);
			if (weight <= 0.0)
				continue;
			float3 normal = GetMirrorNormal(plane, geometricNormal, shadingNormal);
			float3 direction = GetMirrorDirection(plane, view, normal);
			float2 uv = GetMirrorUV(plane, position);
			float distance = 0.0;
			for (uint step = 0u; step < c_DepthSteps; step++)
			{
				distance = GetMirroredDistance(index, plane, uv, position, direction);
				uv = GetMirrorUV(plane, position + direction * distance);
			}
			reflection = lerp(reflection, float4(GetMirroredLight(index, plane, uv, position, view, normal, distance, surface.z), 1.0), weight);
#ifdef ST_PLANAR_MOTION
			if (weight >= 0.5 * reflection.a) // The plane that shows most of what the pixel has
			{
				motion = GetReflectedMotion(index, plane, uv, direction);
				if (HasReflectedMotion(motion) && plane.Limits.w > 0.0)
					motion = FollowRipples(plane, pixel, size, motion, position, direction, distance);
			}
#endif
		}
	}
	o_Reflections[pixel] = float4(SanitizeHDR(reflection.rgb), clamp(reflection.a, 0.0, 1.0));
#ifdef ST_PLANAR_MOTION
	o_Motion[pixel] = PackHalf2x16(motion);
#endif
}
