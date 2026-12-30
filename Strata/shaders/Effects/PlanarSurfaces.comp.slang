#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/PlanarPicture.slang"
#ifdef ST_PLANAR_MOTION
#include "Include/PlanarMotion.slang"
#include "Include/Ripples.slang"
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

Texture2D<float4> u_Surface : register(t23);  // The prepass's surface target: the shading normal, roughness, metallic
StructuredBuffer<PlanarSurfaceBuffer> u_PlanarSurfaces : register(t27);
Texture2D<float4> u_MirrorColor0 : register(t28);
Texture2D<float4> u_MirrorColor1 : register(t29);
Texture2D<float4> u_MirrorColor2 : register(t30);
Texture2D<float4> u_MirrorColor3 : register(t31);
Texture2D<float4> u_MirrorDepth0 : register(t32);
Texture2D<float4> u_MirrorDepth1 : register(t33);
Texture2D<float4> u_MirrorDepth2 : register(t34);
Texture2D<float4> u_MirrorDepth3 : register(t35);
// The pictures at half their size and less, a level each: the light and how near it is, of what belongs to the mirror
// (Effects/PlanarPicture.comp)
Texture2D<float4> u_MirrorLight0 : register(t40);
Texture2D<float4> u_MirrorLight1 : register(t41);
Texture2D<float4> u_MirrorLight2 : register(t42);
Texture2D<float4> u_MirrorLight3 : register(t43);
Texture2D<float4> u_MirrorNearness0 : register(t44);
Texture2D<float4> u_MirrorNearness1 : register(t45);
Texture2D<float4> u_MirrorNearness2 : register(t46);
Texture2D<float4> u_MirrorNearness3 : register(t47);
SamplerState u_LobeSampler : register(s9); // Linear, clamping and anisotropic: a lobe seen at a slant is many times as long as wide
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
static const float c_Seen = 0.9998;     // The share from which on everything around a place of the picture belongs to the mirror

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

float4 SampleMirrorLight(uint index, float2 uv, float level)
{
	switch (index)
	{
		case 0u: return u_MirrorLight0.SampleLevel(u_LinearClampSampler, uv, level);
		case 1u: return u_MirrorLight1.SampleLevel(u_LinearClampSampler, uv, level);
		case 2u: return u_MirrorLight2.SampleLevel(u_LinearClampSampler, uv, level);
		default: return u_MirrorLight3.SampleLevel(u_LinearClampSampler, uv, level);
	}
}

float4 SampleMirrorNearness(uint index, float2 uv, float level)
{
	switch (index)
	{
		case 0u: return u_MirrorNearness0.SampleLevel(u_LinearClampSampler, uv, level);
		case 1u: return u_MirrorNearness1.SampleLevel(u_LinearClampSampler, uv, level);
		case 2u: return u_MirrorNearness2.SampleLevel(u_LinearClampSampler, uv, level);
		default: return u_MirrorNearness3.SampleLevel(u_LinearClampSampler, uv, level);
	}
}

// Part of a rough surface's lobe in a plane's picture: its middle and the ways its two halves reach from there (UV).
struct Footprint
{
	float2 Center;
	float2 Along;
	float2 Across;
};

float4 SampleMirrorLight(uint index, Footprint part)
{
	switch (index)
	{
		case 0u: return u_MirrorLight0.SampleGrad(u_LobeSampler, part.Center, part.Along, part.Across);
		case 1u: return u_MirrorLight1.SampleGrad(u_LobeSampler, part.Center, part.Along, part.Across);
		case 2u: return u_MirrorLight2.SampleGrad(u_LobeSampler, part.Center, part.Along, part.Across);
		default: return u_MirrorLight3.SampleGrad(u_LobeSampler, part.Center, part.Along, part.Across);
	}
}

// Over a part's area alone, whatever its shape: how far something lies needs no more, and it costs a fraction.
float4 SampleMirrorNearness(uint index, PlanarSurfaceData plane, Footprint part)
{
	float2 size = 0.5 * plane.Size.xy;
	float texels = length(part.Along * size) * length(part.Across * size);
	return SampleMirrorNearness(index, part.Center, max(0.5 * log2(max(texels, 1.0e-6)), 0.0));
}

float3 SampleMirrorAlong(uint index, Footprint part)
{
	switch (index)
	{
		case 0u: return u_MirrorColor0.SampleGrad(u_LobeSampler, part.Center, part.Along, part.Across).rgb;
		case 1u: return u_MirrorColor1.SampleGrad(u_LobeSampler, part.Center, part.Along, part.Across).rgb;
		case 2u: return u_MirrorColor2.SampleGrad(u_LobeSampler, part.Center, part.Along, part.Across).rgb;
		default: return u_MirrorColor3.SampleGrad(u_LobeSampler, part.Center, part.Along, part.Across).rgb;
	}
}

float3 LoadMirror(uint index, int2 texel)
{
	switch (index)
	{
		case 0u: return u_MirrorColor0.Load(int3(texel, 0)).rgb;
		case 1u: return u_MirrorColor1.Load(int3(texel, 0)).rgb;
		case 2u: return u_MirrorColor2.Load(int3(texel, 0)).rgb;
		default: return u_MirrorColor3.Load(int3(texel, 0)).rgb;
	}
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

// Nearer to a texel's center than this a place is on it, and moved by less a thing stands still: a step of the fractions the texture
// filter knows (8 bits). A flat mirror's rays end on the centers (the picture has the frame's pixels) but for the rounding of floats,
// about a millionth of a texel. Mixed in by that much, here or in the history of temporal anti-aliasing, the neighbors would make the
// last bits of a still picture depend on how the shaders happen to run, and the frames after them more than the last bits.
static const float c_FilterStep = 1.0 / 256.0;

// Where a UV lies in the picture, counted in texels from the center of its first.
float2 GetPictureTexel(PlanarSurfaceData plane, float2 uv)
{
	float2 texel = uv * plane.Size.xy - 0.5;
	float2 whole = round(texel);
	return float2(abs(texel.x - whole.x) < c_FilterStep ? whole.x : texel.x, abs(texel.y - whole.y) < c_FilterStep ? whole.y : texel.y);
}

// The picture between its texels where some of them show what no flat mirror would (IsPictureSeen): of the others alone, else of the
// nearest that belong to the mirror. `texel`: GetPictureTexel's. Alpha: 0 where there is none around, which ripples may ask for; else 1.
float4 SampleMirrorSeen(uint index, PlanarSurfaceData plane, float2 texel)
{
	int2 first = int2(floor(texel));
	float2 f = texel - float2(first);
	float4 seen = float4(0.0);
	for (uint corner = 0u; corner < 4u; corner++)
	{
		int2 offset = int2(corner & 1u, corner >> 1);
		int2 at = clamp(first + offset, int2(0), int2(plane.Size.xy) - 1);
		float weight = (offset.x != 0 ? f.x : 1.0 - f.x) * (offset.y != 0 ? f.y : 1.0 - f.y);
		float2 place = (float2(at) + 0.5) * plane.Size.zw;
		PictureSight sight = GetPictureSight(plane, place);
		if (weight > 0.0 && IsPictureSeen(plane, sight, GetPictureDistance(plane, sight, place, LoadMirrorDepth(index, at))))
			seen += float4(LoadMirror(index, at), 1.0) * weight;
	}
	static const float c_Little = 0.01; // Of a rounding's weight a place next to it would be made alone
	for (float level = 0.0; seen.a < c_Little && level < plane.Shown.z; level += 1.0)
		seen = SampleMirrorLight(index, (texel + 0.5) * plane.Size.zw, level);
	return seen.a >= c_Little ? float4(seen.rgb / seen.a, 1.0) : float4(0.0);
}

// The picture between its texels with a Catmull-Rom kernel (five bilinear samples of it, without the corners): what ripples move off
// the texels, and a picture of fewer pixels than the frame, stay as sharp as they were drawn. On a texel's center it is that texel.
// Never outside what the samples hold, so bright edges ring no dark or brighter lines. Alpha: SampleMirrorSeen's.
float4 SampleMirrorSharp(uint index, PlanarSurfaceData plane, float2 uv)
{
	float2 texel = GetPictureTexel(plane, uv);
	if (plane.Shown.z >= 1.0 && SampleMirrorLight(index, (texel + 0.5) * plane.Size.zw, 0.0).a < c_Seen)
		return SampleMirrorSeen(index, plane, texel);
	float2 center = floor(texel) + 0.5;
	float2 f = texel - floor(texel);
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
	return float4(clamp(sum / (innerWeight + dot(outerWeights, float4(1.0, 1.0, 1.0, 1.0))), least, most), 1.0);
}

// The picture's mean over a part of the lobe, times the share of it that belongs to the mirror, and that share. Of a part less than two
// texels wide the picture itself has more to say than its first level, but only where all around the part belongs to the mirror: the
// samples a filter takes along it lie elsewhere in each texture.
float4 SampleMirrorWide(uint index, PlanarSurfaceData plane, Footprint part)
{
	float width = min(length(part.Along * plane.Size.xy), length(part.Across * plane.Size.xy));
	float4 light = SampleMirrorLight(index, part);
	if (width >= 2.0 || light.a < c_Seen)
		return light;
	Footprint around = part;
	around.Along *= 1.5;
	if (SampleMirrorLight(index, around).a < c_Seen)
		return light;
	return lerp(float4(SampleMirrorAlong(index, part), 1.0), light, max(width - 1.0, 0.0));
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

// How far along the ray (meters) lies what the picture shows at a UV, and how far beside the ray, of that distance:
// about the angle between the two.
float GetMirroredDistance(uint index, PlanarSurfaceData plane, float2 uv, float3 position, float3 direction, out float beside)
{
	float depth = LoadMirrorDepth(index, int2(uv * plane.Size.xy));
	if (depth <= 0.0)
	{
		beside = length(GetPictureSight(plane, uv).Direction - direction);
		return c_SkyMeters;
	}
	float3 way = GetMirroredPosition(plane, uv, depth) - position;
	float distance = max(dot(way, direction), 0.0);
	beside = length(way - direction * distance) / max(distance, 1.0e-3);
	return distance;
}

// Where the picture shows what the ray meets, and how far along the ray that is. A flat mirror's ray stays on one texel. A ripple's is
// looked up again where the last look found something; one that ends at a thing far beside it, past an edge, goes back to a nearer one.
float FollowRay(uint index, PlanarSurfaceData plane, float3 position, float3 direction, out float2 uv)
{
	uv = GetMirrorUV(plane, position);
	float beside;
	float distance = GetMirroredDistance(index, plane, uv, position, direction, beside);
	float2 at = uv;
	float reach = distance;
	float missed = beside;
	for (uint step = 0u; step < c_DepthSteps; step++)
	{
		at = GetMirrorUV(plane, position + direction * reach);
		reach = GetMirroredDistance(index, plane, at, position, direction, missed);
		if (missed <= beside)
		{
			uv = at;
			distance = reach;
			beside = missed;
		}
	}
	static const float c_Near = 0.1;
	if (missed > c_Near && beside < missed)
		return distance;
	uv = at;
	return reach;
}

#ifdef ST_PLANAR_MOTION
// The camera-relative place where the ray through a pixel meets the plane that touches the surface at `position`.
float3 GetTangentPlace(float2 pixel, float depth, float3 position, float3 normal)
{
	float4 relative = mul(u_Frame.InverseViewProjection, float4(UVToNDC(pixel * u_Frame.ViewportSize.zw), depth, 1.0));
	float3 place = relative.xyz / relative.w;
	float3 view = u_Frame.CameraForward.w > 0.5 ? u_Frame.CameraForward.xyz : normalize(place);
	float facing = min(dot(view, normal), -1.0e-3);
	return place + view * (dot(position - place, normal) / facing);
}

// What a pixel's search for its previous image knows of its surface: whether moving ripples run over it (`marked`: the surface target's
// w), and which. Around it, where the search looks, a pixel shows as much of them as here.
struct SurfaceWaves
{
	bool Moving;
	ShownWaves Shown;
};

SurfaceWaves GetSurfaceWaves(float marked, int2 pixel, float depth, float3 position, float3 geometricNormal)
{
	SurfaceWaves waves;
	uint ripples;
	waves.Moving = GetMarkedRipples(marked, ripples);
	float3 dx = float3(0.0);
	float3 dy = float3(0.0);
	if (waves.Moving)
	{
		float2 center = float2(pixel) + 0.5;
		dx = GetTangentPlace(center + float2(1.0, 0.0), depth, position, geometricNormal) - position;
		dy = GetTangentPlace(center + float2(0.0, 1.0), depth, position, geometricNormal) - position;
		waves.Shown = GetShownWaves(ripples, position, dx, dy);
	}
	return waves;
}

// The normal a surface had a frame ago: its own, but for moving ripples, whose waves went on since.
float3 GetPreviousNormal(SurfaceWaves waves, float3 position, float3 shadingNormal)
{
	if (!waves.Moving)
		return shadingNormal;
	float2 change = GetRippleSlopeChange(waves.Shown, position);
	return normalize(shadingNormal - float3(change.x, 0.0, change.y) * shadingNormal.y);
}

// Where on the screen (UV, without the offset of anti-aliasing) the surface at a position showed, a frame ago, what lies near `thing`
// along its reflected ray: a normal map's ripples stay on the surface, the camera saw them from where it was, and `previousNormal` is the
// one it shaded then. False behind that camera.
bool GetPreviousImage(PlanarSurfaceData plane, float3 position, float3 geometricNormal, float3 previousNormal, float3 thing, out float2 image)
{
	float3 view = u_Frame.CameraForward.w > 0.5 ? u_Frame.CameraForward.xyz : normalize(position - plane.PreviousCamera.xyz);
	float3 direction = GetMirrorDirection(plane, view, GetMirrorNormal(plane, geometricNormal, previousNormal));
	float3 seen = position + direction * max(dot(thing - position, direction), 0.0);
	float4 clip = mul(plane.PreviousViewProjection, float4(GetBehindMirror(plane, seen), 1.0));
	image = NDCToUV(clip.xy / max(clip.w, 1.0e-6));
	return clip.w > 0.0;
}

// The same of what a pixel shows. False, too, where that is no surface near the plane.
bool GetPreviousImage(PlanarSurfaceData plane, SurfaceWaves waves, int2 pixel, float3 thing, out float2 image)
{
	image = float2(0.0);
	float depth = u_Depth.Load(int3(pixel, 0)).r;
	if (depth <= 0.0)
		return false;
	float4 relative = mul(u_Frame.InverseViewProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	float3 position = relative.xyz / relative.w;
	if (abs(dot(plane.Plane, float4(position, 1.0))) > plane.Limits.y)
		return false;
	float3 geometricNormal = mul((float3x3)(u_Frame.InverseView), OctahedralDecode(u_Normals.Load(int3(pixel, 0)).xy));
	float3 shadingNormal = mul((float3x3)(u_Frame.InverseView), OctahedralDecode(u_Surface.Load(int3(pixel, 0)).xy));
	return GetPreviousImage(plane, position, geometricNormal, GetPreviousNormal(waves, position, shadingNormal), thing, image);
}

// How much the image a rippled surface showed a frame ago moves over the screen by a pixel's step along an axis, looked up `reach`
// pixels away; as on a flat mirror where there is no surface to ask.
float2 GetImageGrowth(PlanarSurfaceData plane, SurfaceWaves waves, int2 pixel, int2 size, int2 reach, float2 flat, float3 thing, float2 here)
{
	int2 other = clamp(pixel + reach, int2(0), size - 1);
	float2 there;
	if (all(other == pixel) || !GetPreviousImage(plane, waves, other, thing, there))
		return flat;
	return (there - here) * u_Frame.ViewportSize.xy / float(other.x - pixel.x + other.y - pixel.y);
}

// The motion of an image seen in ripples, which stay on the surface, or run over it as water's do, while the image moves by `motion`
// under them. What a pixel shows was shown a frame ago by another place of the surface: the one that had it in its ripples then
// (GetPreviousImage), found with two steps of Newton's method from the pixel's own. That place moved with the surface, so the image
// came from there. Waves fold the image, and what a pixel shows may have been nowhere: lost, where the place found misses it by more
// than c_LostPixels.
float2 FollowRipples(PlanarSurfaceData plane, int2 pixel, int2 size, float2 motion, float3 position, float3 geometricNormal, float3 shadingNormal,
	float3 direction, float distance, SurfaceWaves waves)
{
	static const float c_LostPixels = 1.0;
	float3 thing = position + direction * distance;
	float4 clip = mul(u_Frame.UnjitteredViewProjection, float4(GetBehindMirror(plane, thing), 1.0));
	float2 here;
	if (clip.w <= 0.0 || !GetPreviousImage(plane, position, geometricNormal, GetPreviousNormal(waves, position, shadingNormal), thing, here))
		return motion;
	float2 previous = NDCToUV(clip.xy / clip.w) - motion;
	float2 gap = (previous - here) * u_Frame.ViewportSize.xy;
	// At least a few pixels away: over less the rounding of the normals counts as ripples.
	static const float c_LeastReach = 3.0;
	int2 reach = int2(clamp(round(abs(gap)), c_LeastReach, 32.0)) * int2(gap.x < 0.0 ? -1 : 1, gap.y < 0.0 ? -1 : 1);
	float2 growthX = GetImageGrowth(plane, waves, pixel, size, int2(reach.x, 0), float2(1.0, 0.0), thing, here);
	float2 growthY = GetImageGrowth(plane, waves, pixel, size, int2(0, reach.y), float2(0.0, 1.0), thing, here);
	float determinant = growthX.x * growthY.y - growthX.y * growthY.x;
	if (determinant < 0.1) // A fold of the image, which the surface carries
		return waves.Moving && length(gap) > c_LostPixels ? float2(ST_LOST_REFLECTED_MOTION) : u_Velocity.Load(int3(pixel, 0)).rg;
	float2 way = float2(gap.x * growthY.y - gap.y * growthY.x, gap.y * growthX.x - gap.x * growthX.y) / determinant;
	int2 nearby = clamp(pixel + int2(round(way)), int2(0), size - 1);
	float2 there = here;
	const bool moved = any(nearby != pixel);
	const bool seen = moved && GetPreviousImage(plane, waves, nearby, thing, there);
	if (seen)
	{
		gap = (previous - there) * u_Frame.ViewportSize.xy;
		way = float2(nearby - pixel) + float2(gap.x * growthY.y - gap.y * growthY.x, gap.y * growthX.x - gap.x * growthX.y) / determinant;
	}
	if (waves.Moving)
	{
		int2 found = clamp(pixel + int2(round(way)), int2(0), size - 1);
		float2 rest = way - float2(found - pixel);
		// The last step ends where its own pixel says the image was: only another pixel can tell whether that holds.
		if ((moved && !seen) || (any(found != nearby) && !GetPreviousImage(plane, waves, found, thing, there)))
			return float2(ST_LOST_REFLECTED_MOTION);
		if (any(found != nearby) && length((previous - there) * u_Frame.ViewportSize.xy - growthX * rest.x - growthY * rest.y) > c_LostPixels)
			return float2(ST_LOST_REFLECTED_MOTION);
	}
	return u_Velocity.Load(int3(nearby, 0)).rg - way * u_Frame.ViewportSize.zw;
}
#endif

// How much a clip-space position of the plane's picture counts where that is asked for it: less the farther outside the picture it lies,
// whose edge then stands for it, and nothing from a tenth of the picture's size on or behind its camera.
float GetPictureShare(float4 clip)
{
	static const float c_Beyond = 0.1;
	if (clip.w <= 0.0)
		return 0.0;
	float2 outside = max(abs(clip.xy / clip.w) - 1.0, float2(0.0)) * 0.5;
	return clamp(1.0 - max(outside.x, outside.y) / c_Beyond, 0.0, 1.0);
}

// How many of the picture's texels a tilt of a microfacet by one spreads what lies at `end`, `reach` along a ray that leaves the surface:
// it turns the ray by twice as much.
float GetSpread(PlanarSurfaceData plane, float3 end, float reach)
{
	float focal = 0.5 * length(plane.ViewProjection[1].xyz) * plane.Size.y; // Texels per meter at a meter's depth
	return 2.0 * reach * focal / max(dot(plane.ViewProjection[3], float4(end, 1.0)), 1.0e-3);
}

// How near lies what the picture shows around a place, by its means (u_MirrorNearness0...), not by single texels, so that the blur knows
// no outlines.
struct WideNearness
{
	float Near;  // The mean by sixth powers, in which near things count before far ones
	float Far;   // Of what is left without the nearest
	float Share; // How much of the place the nearest take
	float Sixth; // The mean of the sixth powers
	bool Known;  // False where nothing around belongs to the mirror
};

WideNearness GetWideNearness(float4 nearness)
{
	static const float c_Least = 0.02;
	static const float c_Faint = 1.0e-6; // Of the sixth power: things as far as this are one with the sky
	WideNearness wide;
	wide.Known = nearness.a >= c_Least;
	float3 mean = nearness.rgb / max(nearness.a, c_Least);
	// The higher the power, the more the nearest alone make the mean, and two powers give both their nearness and their share.
	wide.Sixth = mean.r;
	float nearest = mean.r > c_Faint ? clamp(mean.g / mean.r, mean.b, 1.0) : mean.b;
	float whole = nearest * nearest * nearest;
	wide.Share = mean.r > c_Faint ? clamp(mean.r / (whole * whole), 0.0, 1.0) : 1.0;
	wide.Far = wide.Share < 0.99 ? clamp((mean.b - wide.Share * nearest) / (1.0 - wide.Share), 0.0, nearest) : nearest;
	wide.Near = pow(mean.r, 1.0 / 6.0);
	return wide;
}

// How far along a ray lies what the picture shows as near as that around the place it shows `end` at.
float GetDistanceAlong(PictureSight sight, float nearness, float3 position, float3 ray)
{
	float3 thing = sight.Crossing + sight.Direction * GetSightDistance(sight, nearness);
	return clamp(dot(thing - position, ray), 0.0, c_SkyMeters);
}

PictureSight GetSightAt(PlanarSurfaceData plane, float3 end)
{
	return u_Frame.CameraForward.w > 0.5 ? GetPictureSight(plane, GetMirrorUV(plane, end)) : GetSightThrough(plane, end);
}

// The rays that microfacets around one turn to the eye, in the clip space of the plane's picture: its own, and those of the ones tilted
// from it by half of a part's length and half of its width, toward the upright.
struct LobePart
{
	float4 Ray;
	float4 Along;
	float4 Across;
};

float4 GetPictureRay(PlanarSurfaceData plane, float3 view, float3 facet)
{
	return mul(plane.ViewProjection, float4(reflect(view, normalize(facet)), 0.0));
}

float2 GetClipUV(float4 clip)
{
	return NDCToUV(clip.xy / max(clip.w, 1.0e-6));
}

// Where the picture shows what a part's microfacets turn to the eye from `reach` away from the surface, which lies at `start` in the
// picture's clip space.
Footprint GetFootprint(PlanarSurfaceData plane, float4 start, LobePart lobe, float reach)
{
	float2 center = GetClipUV(start + lobe.Ray * reach);
	Footprint part;
	part.Center = clamp(center, 0.5 * plane.Size.zw, 1.0 - 0.5 * plane.Size.zw);
	part.Along = 2.0 * (GetClipUV(start + lobe.Along * reach) - center);
	part.Across = 2.0 * (GetClipUV(start + lobe.Across * reach) - center);
	return part;
}

// What a surface as rough as `roughness` reflects of the plane's picture: the light its microfacets (GGX, the forward pass's) turn to the
// eye, weighed as they shade it. Six of them stand for a sixth each, tilted along the way the view runs over the surface, where
// a rough reflection is drawn out the most; the picture's blurred levels cover what lies between them and beside them. How wide that is
// in the picture follows how far away each finds something: at its foot a thing's reflection is sharp, and higher up it is not. Alpha: 0 where
// the picture holds nothing that belongs to the mirror for it, else 1.
float4 GetMirroredLight(uint index, PlanarSurfaceData plane, float2 uv, float3 position, float3 view, float3 normal, float roughness)
{
	// Tilts, in units of the roughness squared, that split the distribution of the microfacets' into six equal parts (their middles,
	// and the parts' widths). Beside them the distribution is as wide as the root of 1 and their square; the reads widen what they are
	// asked for by the texels of the levels.
	static const float c_Tilts[3] = { 0.169, 0.577, 1.508 };
	static const float c_Widths[3] = { 0.354, 0.541, 1.6 };
	static const float c_WidthBeside = 0.6;
	static const uint c_ReachSteps = 2u;
	static const float c_Traced = 0.05; // The share of a place from which on its nearest things alone say how far to look
	static const float c_Met = 0.25;    // Of what is near around a place, how much a ray has to find there to have met it

	float alpha = roughness * roughness;
	if (plane.Shown.z < 1.0 || alpha <= 0.0)
		return SampleMirrorSharp(index, plane, uv);
	// From everything a lobe this wide could find down to what it does find.
	float3 direction = GetMirrorDirection(plane, view, normal);
	float reach = c_SkyMeters;
	float spread = alpha * GetSpread(plane, position + direction * reach, reach);
	float3 end = position;
	for (uint step = 0u; step < c_ReachSteps; step++)
	{
		WideNearness wide = GetWideNearness(SampleMirrorNearness(index, GetMirrorUV(plane, end), clamp(log2(max(spread, 1.0)) - 1.0, 0.0, plane.Shown.z - 1.0)));
		PictureSight sight = GetSightAt(plane, end);
		reach = wide.Known && sight.Length > 0.0 ? GetDistanceAlong(sight, lerp(wide.Far, wide.Near, smoothstep(0.0, c_Traced, wide.Share)), position, direction)
			: 0.5 * min(reach, length(position));
		end = position + direction * reach;
		spread = alpha * GetSpread(plane, end, reach);
	}
	float blurred = clamp(2.0 * spread - 1.0, 0.0, 1.0); // Under half a texel it is sharp
	if (blurred <= 0.0)
		return SampleMirrorSharp(index, plane, uv);

	float facing = clamp(-dot(view, normal), 0.0, 1.0);
	float3 along = view + normal * facing;
	float length2 = dot(along, along);
	along = length2 > 1.0e-6 ? along / sqrt(length2) : normalize(cross(normal, abs(normal.x) < 0.7 ? float3(1.0, 0.0, 0.0) : float3(0.0, 0.0, 1.0)));
	float3 across = cross(normal, along);
	float alpha2 = alpha * alpha;
	float4 start = mul(plane.ViewProjection, float4(position, 1.0));
	float4 sum = float4(0.0);
	for (uint tap = 0u; tap < 6u; tap++)
	{
		uint part = tap >> 1;
		float side = (tap & 1u) != 0u ? -alpha : alpha;
		float beside = sqrt(1.0 + c_Tilts[part] * c_Tilts[part]);
		float3 tilted = normal + along * (side * c_Tilts[part]);
		float3 facet = normalize(tilted);
		float3 ray = reflect(view, facet);
		float seen = -dot(view, facet);
		float rise = dot(ray, normal);
		if (seen <= 0.0 || rise <= 0.0 || dot(ray, plane.Plane.xyz) <= 0.0)
			continue; // Into the surface
		float shown = 2.0 * rise / (rise + sqrt(alpha2 + (1.0 - alpha2) * rise * rise)); // Not hidden from the light by other microfacets
		float weight = seen / dot(normal, facet) * shown;
		LobePart lobe;
		lobe.Ray = mul(plane.ViewProjection, float4(ray, 0.0));
		lobe.Along = GetPictureRay(plane, view, tilted - along * (0.5 * side * c_Widths[part]));
		lobe.Across = GetPictureRay(plane, view, tilted - across * (0.5 * alpha * c_WidthBeside * beside));
		WideNearness wide = GetWideNearness(SampleMirrorNearness(index, plane, GetFootprint(plane, start, lobe, reach)));
		PictureSight sight = GetSightAt(plane, position + ray * reach);
		bool known = wide.Known && sight.Length > 0.0;
		float near = known ? GetDistanceAlong(sight, wide.Near, position, ray) : 0.5 * reach;
		Footprint nearest = GetFootprint(plane, start, lobe, near);
		// Of near things and far ones around there the ray meets the near ones only where the picture shows them that near, too: what stands
		// beside a far lake's reflection does not lie in it. Where the picture has them before the far ones, too, they hide what the ray would
		// meet there, and what shows beside them stands for it.
		float met = 1.0;
		if (known && wide.Share < 1.0 - c_Traced)
		{
			float enough = max(c_Met * wide.Sixth, 1.0e-9);
			WideNearness there = GetWideNearness(SampleMirrorNearness(index, plane, nearest));
			met = there.Known ? smoothstep(0.0, enough, there.Sixth) : 0.0;
			if (met < 1.0)
			{
				float far = GetDistanceAlong(sight, wide.Far, position, ray);
				Footprint beyond = GetFootprint(plane, start, lobe, far);
				WideNearness behind = GetWideNearness(SampleMirrorNearness(index, plane, beyond));
				met = max(met, behind.Known ? smoothstep(0.0, enough, behind.Sixth) : 1.0);
				if (met < 1.0)
					sum += SampleMirrorWide(index, plane, beyond) * (weight * (1.0 - met) * GetPictureShare(start + lobe.Ray * far));
			}
		}
		if (met > 0.0)
			sum += SampleMirrorWide(index, plane, nearest) * (weight * met * GetPictureShare(start + lobe.Ray * near));
	}
	if (sum.a <= 0.02)
		return SampleMirrorSharp(index, plane, uv);
	float4 rough = float4(sum.rgb / sum.a, 1.0);
	if (blurred >= 1.0)
		return rough;
	float4 sharp = SampleMirrorSharp(index, plane, uv);
	return sharp.a > 0.0 ? lerp(sharp, rough, blurred) : rough;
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
			float weight = GetPlaneWeight(plane, position, geometricNormal, GetMaterialRoughness(surface));
			if (weight <= 0.0)
				continue;
			float3 normal = GetMirrorNormal(plane, geometricNormal, shadingNormal);
			float3 direction = GetMirrorDirection(plane, view, normal);
			float2 uv;
			float distance = FollowRay(index, plane, position, direction, uv);
			float4 light = GetMirroredLight(index, plane, uv, position, view, normal, surface.z);
			weight *= light.a; // What a ripple sends past everything the mirror could show keeps the probes' light
			reflection = lerp(reflection, float4(light.rgb, 1.0), weight);
#ifdef ST_PLANAR_MOTION
			if (weight >= 0.5 * reflection.a) // The plane that shows most of what the pixel has
			{
				motion = GetReflectedMotion(index, plane, uv, direction);
				if (HasReflectedMotion(motion) && plane.Limits.w > 0.0)
					motion = FollowRipples(plane, pixel, size, motion, position, geometricNormal, shadingNormal, direction, distance,
						GetSurfaceWaves(surface.w, pixel, depth, position, geometricNormal));
			}
#endif
		}
	}
	o_Reflections[pixel] = float4(SanitizeHDR(reflection.rgb), clamp(reflection.a, 0.0, 1.0));
#ifdef ST_PLANAR_MOTION
	float2 moved = abs(motion) * u_Frame.ViewportSize.xy;
	o_Motion[pixel] = PackHalf2x16(float2(moved.x < c_FilterStep ? 0.0 : motion.x, moved.y < c_FilterStep ? 0.0 : motion.y));
#endif
}
