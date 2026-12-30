#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/ReflectionPicture.slang"
#include "Include/TracedReflections.slang"

// The lobe of a surface's reflection from its neighbors' rays (Effects/TracedReflections.comp), without a history.
//
// Flat surfaces read places of the picture that their mirror rays make together, each weighed by how much light the lobe takes from what
// was met there (GatherPicture), and add what the picture does not hold. On the others sixteen neighbors are each weighed by how much light
// the center's lobe takes from where that neighbor's ray ended (the direction from the center to that very place, not the neighbor's own)
// over how densely such rays were drawn, and the center's own ray. Which neighbors: a center whose rays are the mirror's takes sixteen
// directions of its lobe and looks for the pixels whose rays went there: the ray to a place behind its mirror image, which a curved surface
// draws nearer. One whose rays are the lobe's own takes 4x4 of the chessboard's pixels, which hold all sixteen parts of the lobe once:
// every other one where the lobe is wide enough, whose two interleaved lattices the resolve's kernel levels exactly.
//
// Writes a GatheredReflection for Effects/ReflectionResolveTraced.comp: the light times its weight, the weight, and how many pixels wide the
// lobe is there, over c_PictureWidth where the picture made it (0: the pixel reflects nothing here, below 0: no ray serves it).

Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Surface : register(t23); // xy: octahedral view-space normal (normal-mapped), z: roughness
Texture2D<float4> u_Traced : register(t25);  // rgb: the light, a: the distance it came from (0: none, below 0: the neighbors' serve)
Texture2D<float4> u_Normals : register(t26); // The triangles' view-space normals (octahedral)
Texture2D<uint> u_Rays : register(t27);      // PackReflectionRay
Texture2D<uint4> u_Picture : register(t28);  // Effects/ReflectionPicture.comp
Texture2D<float4> u_Fill : register(t32);    // Effects/ReflectionFill.comp
[vk::image_format("rgba16ui")] RWTexture2D<uint4> o_Gathered : register(u0);
[[vk::push_constant]] ConstantBuffer<TracedReflectionParameters> u_Reflections;

static const uint c_Taps = 16u;
static const float c_PlaneSharpness = 50.0; // As ReflectionResolve.comp's
static const float c_MostWeight = 4.0;
// Of a neighbor's lobe ray, beside the center's own at one: what a single ray chanced on may not make up most of what a pixel shows, or it
// comes and goes as the camera moves.
static const float c_MostLobeWeight = 2.0;
// Of a curved surface's pixel where the surface breaks (IsAtBreak), in the resolve beside its neighbors, which count whole.
static const float c_WeightAtBreak = 0.1;
// The rays are averaged with what is far brighter than its surroundings held back (c / (1 + luminance / knee), undone afterwards):
// a lamp a thousand times as bright as white that one ray of sixteen meets would stand as a blot. It loses some of a lamp's light where the
// lobe is wide, evenly, instead. The knee lies this many times over what most rays bring (their harmonic mean) and not below a floor: the
// lobe's own rays, which chance on small things, need a lower one than the mirror's, which meet them pixel by pixel. What several rays
// met is no chance: the average taken with that knee, which grows evenly with how many rays a bright thing holds, then lifts it, so that
// a whole bright wall or window loses little. Both are a balance: at twice these a window seen in a barrel or a crate boils when the camera
// moves, at half of them rough metal shows it a third too dark.
static const float c_KneeOverSurroundings = 9.0;
static const float c_KneeOverAverage = 10.0;
static const float c_LowestLobeKnee = 0.25;
static const float c_LowestMirrorKnee = 4.0;
// The averages are taken with these knees side by side (each eight times the one before), and read between them.
static const float4 c_Knees = float4(0.25, 2.0, 16.0, 128.0);
static const float c_LobeReach = 3.4;    // Tangents of the lobe's alpha up to which places are taken (c_LobeShareTaken of its light)
static const float c_BlockWidth = 18.0; // From how many pixels' width of the lobe on ReflectionSpread.comp's neighbors lie four pixels apart
static const float c_PlaceOverlap = 2.5; // How many texels' areas a place stands for, of those that sixteen pixels take together
static const float c_LeastPictureShare = 0.5; // Of the texels around a pixel that must show its surface, or finer ones are asked
// Where a wide lobe looks for what stands around it: pixels to both sides, at 1080 rows.
static const float4 c_Flanks = float4(-28.0, -12.0, 12.0, 28.0);
static const float c_NothingNear = -10.0; // The logarithm of 1 / meters: a kilometer
// How many times nearer than the viewer the thing is that a wide lobe's places are laid for, from the first alpha down and from the second on
// (roughness 0.22 and 0.3), evenly in between. Dense right around the pixel they show best what stands on the ground; but the more of them
// lie there the fewer lie far out, where a rougher ground's streaks get cloudy and a thin tube's falls into two.
static const float2 c_WideLobeAlphas = float2(0.05, 0.09);
static const float2 c_WideLobeDensities = float2(8.0, 0.5);
static const float c_NormalRounding = 0.002; // Stored normals are half floats: smaller turns are no curvature

float3 GetViewPosition(int2 pixel, float depth)
{
	float4 position = mul(u_Frame.InverseProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	return position.xyz / position.w;
}

float3 GetViewPosition(int2 pixel)
{
	return GetViewPosition(pixel, max(u_Depth.Load(int3(pixel, 0)).r, 1.0e-7));
}

// How far behind the surface a mirror ray's end appears (1 / meters): as far as it is on a flat surface, nearer on one that bulges toward
// the viewer. The distances of the rays around serve too, so that a single one that met something else does not lead the center astray.
float GetInverseImageDistance(int2 pixel, int2 size, float3 position, float3 geometricNormal, float viewDistance, float reached)
{
	static const int2 c_Around[4] = { int2(2, 0), int2(-2, 0), int2(0, 2), int2(0, -2) };
	float3 positions[4];
	float3 normals[4];
	float inverse = 1.0 / reached;
	float weights = 1.0;
	for (uint index = 0u; index < 4u; index++)
	{
		int2 other = clamp(pixel + c_Around[index], int2(0), size - 1);
		positions[index] = GetViewPosition(other);
		normals[index] = OctahedralDecode(u_Surface.Load(int3(other, 0)).xy);
		float distance = u_Traced.Load(int3(other, 0)).a;
		if (distance <= 0.0)
			continue;
		float weight = exp(-c_PlaneSharpness * abs(dot(positions[index] - position, geometricNormal)) / viewDistance);
		inverse += weight / distance;
		weights += weight;
	}
	float curvature = 0.0;
	for (uint axis = 0u; axis < 4u; axis += 2u)
	{
		float3 along = positions[axis] - positions[axis + 1u];
		float3 turn = normals[axis] - normals[axis + 1u];
		float bend = dot(turn, along) / max(dot(along, along), 1.0e-12);
		float rounding = c_NormalRounding / max(length(along), 1.0e-6);
		curvature = max(curvature, bend - rounding);
	}
	return inverse / weights + 2.0 * curvature;
}

// Whether the surface ends or turns by more than eight degrees beside a pixel, as at a crate's rounded edge: temporal anti-aliasing's offset
// shows one side of it in some frames and the other in others, few rays serve either, and what one of them meets would come and go over a patch.
bool IsAtBreak(int2 pixel, int2 size, float3 position, float3 geometricNormal)
{
	static const int2 c_Beside[4] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1) };
	for (uint index = 0u; index < 4u; index++)
	{
		int2 other = pixel + c_Beside[index];
		if (any(other < 0) || any(other >= size))
			continue;
		if (dot(geometricNormal, OctahedralDecode(u_Normals.Load(int3(other, 0)).rg)) < 0.99)
			return true;
		float3 between = GetViewPosition(other) - position;
		if (abs(dot(between, geometricNormal)) > 0.3 * length(between))
			return true;
	}
	return false;
}

// Sums of light held back at each of c_Knees.
struct HeldLight
{
	float4 Red;
	float4 Green;
	float4 Blue;
};

void AddLight(inout HeldLight held, float3 light, float weight)
{
	float4 share = weight / (1.0 + GetReflectedLuminance(light) / c_Knees);
	held.Red += light.r * share;
	held.Green += light.g * share;
	held.Blue += light.b * share;
}

// The average at a knee, what was held back given back.
float3 GetLight(HeldLight held, float weights, float knee)
{
	float4 shares = saturate(1.0 - abs(clamp(log2(knee / c_Knees.x) / 3.0, 0.0, 3.0) - float4(0.0, 1.0, 2.0, 3.0)));
	float4 luminances = 0.2126 * held.Red + 0.7152 * held.Green + 0.0722 * held.Blue;
	shares /= max(weights - luminances / c_Knees, weights / 32.0);
	return float3(dot(held.Red, shares), dot(held.Green, shares), dot(held.Blue, shares));
}

// What the mirror's picture holds at a place.
struct PictureLook
{
	float3 Light;
	float Nearness; // 1 / the distance the light came from
	float Around;   // 1 / the distance of all of it
	float Nearest;  // The larger of both, evenly between texels: beside a lamp's texel Nearness jumps to the lamp's
	float Bright;   // How large a part of it the bright is
	float Share;    // How far what is there belongs to the center's plane (0: nothing does)
	float Inside;   // How much of the place lies in the picture
};

// Adds a texel as far as it shows the center's plane: by how far off that lies at the view's place, and how much it is turned.
// The nearnesses stay the logarithms that UnpackNearness takes until all are together.
void AddTexel(inout PictureLook look, inout float lit, inout float squares, int2 texel, uint level, float weight, PicturePlane plane, float scale)
{
	uint4 packed = u_Picture.Load(int3(texel, int(level) - 1));
	uint share = packed.w & 255u;
	if (share == 0u)
		return;
	float part;
	float3 turned = UnpackPictureNormal(packed.y, part) - plane.Normal;
	float off = abs(plane.Offset - asfloat(packed.z)) / scale;
	weight *= min(float(share) * (2.0 / 255.0), 1.0) * exp(-c_PicturePlaneSharpness * off - 62.0 * dot(turned, turned)); // GetPlaneAgreement's
	float3 light = UnpackPictureLight(packed.x);
	look.Light += light * weight;
	float bright = weight * GetNearnessWeight(light);
	look.Nearness += float((packed.w >> 8) & 4095u) * bright;
	lit += bright;
	look.Around += float(packed.w >> 20) * weight;
	look.Nearest += float(max(packed.w >> 20, (packed.w >> 8) & 4095u)) * weight;
	float luminance = GetReflectedLuminance(light);
	squares += luminance * luminance / part * weight;
	look.Share += weight;
}

// At a pixel's place of the picture: the ray itself on level 0, else what lies between the four texels around.
PictureLook LookAtPicture(float2 place, uint level, PicturePlane plane, float3 at, float scale)
{
	PictureLook look;
	look.Light = float3(0.0);
	look.Nearness = 0.0;
	look.Around = 0.0;
	look.Nearest = 0.0;
	look.Bright = 1.0;
	look.Share = 0.0;
	look.Inside = 1.0;
	float lit = 0.0;
	float squares = 0.0;
	if (level == 0u)
	{
		int2 pixel = int2(floor(place));
		float4 traced = u_Traced.Load(int3(pixel, 0));
		if (traced.a <= 0.0 || !IsPictureRay(u_Rays.Load(int3(pixel, 0))))
			return look;
		look.Light = traced.rgb;
		look.Nearness = 1.0 / traced.a;
		look.Around = look.Nearness;
		look.Nearest = look.Nearness;
		look.Share = GetPlaneAgreement(at, plane.Normal, GetViewPosition(pixel), OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg));
		return look;
	}
	float2 texel = place / float(1u << level) - 0.5;
	int2 first = int2(floor(texel));
	float2 f = texel - float2(first);
	int2 last = GetLastPictureTexel(level);
	int2 low = clamp(first, int2(0), last);
	int2 high = clamp(first + 1, int2(0), last);
	float2 ofLow = select(first == low, 1.0 - f, float2(0.0)); // Past the picture's edge there is nothing: what is found there counts for less
	float2 ofHigh = select(first + 1 == high, f, float2(0.0));
	look.Inside = (ofLow.x + ofHigh.x) * (ofLow.y + ofHigh.y);
	AddTexel(look, lit, squares, low, level, ofLow.x * ofLow.y, plane, scale);
	AddTexel(look, lit, squares, int2(high.x, low.y), level, ofHigh.x * ofLow.y, plane, scale);
	AddTexel(look, lit, squares, int2(low.x, high.y), level, ofLow.x * ofHigh.y, plane, scale);
	AddTexel(look, lit, squares, high, level, ofHigh.x * ofHigh.y, plane, scale);
	if (look.Share > 1.0e-4)
	{
		look.Light /= look.Share;
		look.Nearness = GetNearness(look.Nearness / max(lit, 1.0e-12));
		look.Around = GetNearness(look.Around / look.Share);
		look.Nearest = GetNearness(look.Nearest / look.Share);
		look.Bright = GetBrightShare(GetReflectedLuminance(look.Light), squares / look.Share);
	}
	else
		look.Share = 0.0;
	return look;
}

// How near things are all around a pixel, as the logarithm of 1 / meters: what the farthest-off of four places beside it says. A place that shows
// another surface says nothing.
float FindStanding(float2 place, float2 across, PicturePlane plane, float scale)
{
	int2 last = GetLastPictureTexel(3u);
	float4 octaves;
	float4 shares;
	[unroll]
	for (uint side = 0u; side < 4u; side++)
	{
		int2 texel = int2(clamp(place + c_Flanks[side] * across, float2(0.5), u_Frame.ViewportSize.xy - 0.5)) >> 3;
		uint4 packed = u_Picture.Load(int3(min(texel, last), 2));
		float part;
		float3 turned = UnpackPictureNormal(packed.y, part) - plane.Normal;
		float off = abs(plane.Offset - asfloat(packed.z)) / scale;
		octaves[side] = float(max(packed.w >> 20, (packed.w >> 8) & 4095u));
		shares[side] = min(float(packed.w & 255u) * (2.0 / 255.0), 1.0) * exp(-c_PicturePlaneSharpness * off - 62.0 * dot(turned, turned)); // GetPlaneAgreement's
	}
	bool4 known = shares > 0.01;
	octaves = select(known, GetNearnessOctaves(octaves), float4(c_NothingNear));
	shares = select(known, shares, float4(0.0));
	float top = max(max(octaves.x, octaves.y), max(octaves.z, octaves.w));
	octaves = lerp(float4(top), octaves, shares);
	return min(min(octaves.x, octaves.y), min(octaves.z, octaves.w));
}

// The light that the lobe takes from what the picture does not hold (Effects/ReflectionFill.comp), and in w how much of the lobe that is
// (below 0: no ray knows).
float4 GetFill(int2 pixel, float3 position, float3 geometricNormal, float viewDistance)
{
	uint level = GetFillLevel();
	float2 place = (float2(pixel) + 0.5) / float(1u << level) - 0.5;
	int2 first = int2(floor(place));
	float2 f = place - float2(first);
	int2 last = GetLastPictureTexel(level); // Whose texels are the fill's tiles
	float4 sum = float4(0.0);
	float weights = 0.0;
	for (uint corner = 0u; corner < 4u; corner++)
	{
		int2 offset = int2(corner & 1u, corner >> 1);
		int2 tile = clamp(first + offset, int2(0), last);
		float4 fill = u_Fill.Load(int3(tile, 0));
		if (fill.a < 0.0)
			continue;
		PicturePlane plane = UnpackPictureTexel(u_Picture.Load(int3(tile, int(level) - 1))).Plane;
		float weight = (offset.x != 0 ? f.x : 1.0 - f.x) * (offset.y != 0 ? f.y : 1.0 - f.y);
		weight *= exp(-c_PicturePlaneSharpness * abs(dot(plane.Normal, position) - plane.Offset) / viewDistance);
		weight *= exp2(-180.0 * max(1.0 - dot(plane.Normal, geometricNormal), 0.0)); // At a wall's foot a floor lies on the wall's plane too
		sum += fill * weight;
		weights += weight;
	}
	return weights > 1.0e-4 ? sum / weights : float4(0.0, 0.0, 0.0, -1.0);
}

// How much of a pixel's lobe a place of the picture takes, over its size in the view, where the rays from there went so far.
float GetPlaceShare(float3 at, float3 position, float3 ray, float3 normal, float3 geometricNormal, float3 view, float alpha, bool orthographic)
{
	float3 toEnd = at - position + ray;
	float reached = max(dot(toEnd, toEnd), 1.0e-12);
	toEnd /= sqrt(reached);
	float cosine = dot(toEnd, normal);
	if (cosine <= 0.0 || dot(toEnd, geometricNormal) <= 0.0)
		return 0.0;
	// Its solid angle from the camera, to which the mirror image lies as far behind the surface as the light before it, seen from the pixel.
	float viewDistance = length(at);
	float slant = -at.z / viewDistance;
	float way = orthographic ? 1.0 : (viewDistance + length(ray)) * slant * sqrt(slant);
	return GetLightMasking(cosine, alpha) * GetLobeShare(saturate(dot(normal, normalize(view + toEnd))), alpha) * way * way / reached;
}

// The lobe of a flat surface from the mirror's picture: places around the pixel, each weighed by how much light the lobe takes from where
// the rays there ended, seen from this pixel, and by how large that is there. How far away things are needs no search, as each place brings
// its own: a post's foot counts right beside the pixel, a far lamp where the lobe is wide. The places lie the denser the nearer to the
// pixel, down to the lobe's width for the nearest thing around, and each takes the level whose texels are as wide as the gaps, so that
// nothing small falls between them. Any 4x4 pixels hold sixteen patterns of places, which the resolve's kernel levels exactly, and where
// the lobe is wide four blocks of them hold sixty-four, which the spread's levels exactly.
bool GatherPicture(int2 pixel, float3 position, float3 normal, float3 geometricNormal, float3 view, float roughness, bool orthographic, out GatheredReflection gathered)
{
	float alpha = roughness * roughness;
	bool rough = HasLobeRays(roughness);
	uint taps = HasFinePicture() ? (rough ? 8u : 6u) : 12u;
	uint pattern = GetReflectionStratum(pixel);
	uint levels, columns, rows;
	u_Picture.GetDimensions(0, columns, rows, levels);
	float pixelSize = 2.0 / (abs(u_Frame.Projection[1][1]) * u_Frame.ViewportSize.y);
	float viewDistance = max(-position.z, 1.0e-4);
	PicturePlane plane;
	plane.Normal = geometricNormal;
	plane.Offset = dot(geometricNormal, position);
	// How far away what the lobe meets is, the near and the bright first: over as many pixels as the lobe of something far is wide, then of
	// what is there. Only a narrow lobe needs to know. For a wide one the answer jumped, at the foot of a far post between the post's
	// centimeters and the lamp's meters, with every offset of temporal anti-aliasing, and the density of the places, their levels and the
	// spread's steps with it: the end of the lamp's streak flickered. It takes everything to be as far away as the viewer, or as near as what
	// stands on both sides of the way that its streaks run: a wall whose foot the floor meets, but not a post.
	float usual = orthographic ? pixelSize * u_Frame.ViewportSize.y : viewDistance;
	// The order of what follows, and even how this line is written, decides what the driver makes of the shader: with the flanks looked at after
	// the loop below it takes 0.35 ms longer at 3840x2160 for the same picture. Measure a change (GPU.Reflections, the street of lamps).
	float wide = saturate(alpha / (pixelSize * (orthographic ? 1.0 / usual : 1.0)) / (rough ? c_NarrowLobe : c_NarrowMirrorLobe) - 1.0);
	// Which way streaks run in the picture.
	float2 along = float2(geometricNormal.x, -geometricNormal.y) - (orthographic ? 0.0 : geometricNormal.z) * float2(position.x, -position.y) / position.z;
	along = dot(along, along) > 1.0e-8 ? normalize(along) : float2(0.0, 1.0);
	float2 across = max(u_Frame.ViewportSize.y / 1080.0, 0.25) * float2(-along.y, along.x);
	float standing = wide > 0.0 ? FindStanding(float2(pixel) + 0.5, across, plane, viewDistance) : c_NothingNear;
	float nearness = 1.0e-3;
	float nearest = 1.0e-3;
	for (uint round = 0u; round < 2u && wide < 1.0; round++)
	{
		float covered = alpha / (nearness * pixelSize * (orthographic ? 1.0 : viewDistance + 1.0 / nearness));
		uint level = uint(clamp(log2(max(covered, 2.0)) + (float(pattern) + 0.5) / 16.0, 1.0, float(levels)));
		PictureLook look = LookAtPicture(float2(pixel) + 0.5, level, plane, position, viewDistance);
		// Beside another surface the wide texels are that one's, or what is left of them lies farther off: the finer ones know what is near here.
		while (look.Share < c_LeastPictureShare * look.Inside && level > 1u)
		{
			level = max(level, 3u) - 2u;
			look = LookAtPicture(float2(pixel) + 0.5, level, plane, position, viewDistance);
		}
		if (look.Share > 0.01)
		{
			nearness = look.Nearest;
			nearest = max(nearest, nearness);
		}
	}
	nearness = exp2(lerp(log2(nearness), max(-log2(usual), standing), wide));
	float2 densities = log2(c_WideLobeDensities / usual);
	float sparse = saturate((alpha - c_WideLobeAlphas.x) / (c_WideLobeAlphas.y - c_WideLobeAlphas.x));
	nearest = exp2(lerp(log2(nearest), max(lerp(densities.x, densities.y, sparse), standing), wide));
	float width = alpha / (nearness * pixelSize * (orthographic ? 1.0 : viewDistance + 1.0 / nearness));
	// The lobe lies around the pixel, beside it where a normal map turns it; it is narrower across the plane of the view than along it.
	float3 center = reflect(-view, normal);
	center -= 2.0 * dot(center, geometricNormal) * geometricNormal;
	float4 clip = mul(u_Frame.Projection, float4(position + center / nearness, 1.0));
	if (clip.w <= 1.0e-4)
		clip = mul(u_Frame.Projection, float4(position, 1.0));
	// Rays of all but the narrowest lobes leave without temporal anti-aliasing's offset.
	float2 middle = NDCToUV(clip.xy / clip.w - (HasStillPicture(roughness) ? u_Frame.JitterParams.xy : float2(0.0))) * u_Frame.ViewportSize.xy;
	float nDotV = saturate(dot(normal, view));
	float narrow = clamp(sqrt(nDotV * nDotV + alpha * alpha), 0.1, 1.0);
	float core = max(2.0 * alpha / (nearest * pixelSize * (orthographic ? 1.0 : viewDistance + 1.0 / nearest)), 0.7);
	float farthest = orthographic ? 1.0 / (nearness * pixelSize) : 1.0 / pixelSize;
	float extent = max(c_LobeReach * 2.0 * alpha * farthest, 2.0 * core);
	float octaves = log(1.0 + extent * extent / (core * core));
	float whole = 2.0 * PI * alpha * alpha * (nDotV + sqrt(alpha * alpha + (1.0 - alpha * alpha) * nDotV * nDotV)); // All that the lobe takes
	// Where the spread's kernel takes blocks of 4x4 pixels side by side, four of them hold patterns of their own between the sixteen.
	bool blocks = (rough || wide > 0.0) && width > c_BlockWidth;
	gathered.Width = c_PictureWidth + min(width, c_MostWidth) * (rough ? 1.0 : wide); // Not after the loop: 0.35 ms again
	float turn = float(pattern) + (blocks ? (float((pixel.x >> 2) & 1) + 2.0 * float((pixel.y >> 2) & 1)) * 0.25 + 0.125 : 0.5);
	// How large a texel may be over the lobe's middle: small ones keep a streak narrow, but show the places where few lie together.
	float finest = rough ? lerp(0.6, HasFinePicture() ? 0.2 : 0.15, saturate(core / 8.0 - 1.0)) : 0.6;
	float lowest = rough ? 1.0 : max(saturate(core - 1.5), wide); // The rays themselves only where the lobe is no wider than a pixel or two
	float3 ahead = position / viewDistance; // Through the pixel, as far as one meter along the view
	float3 sum = float3(0.0);
	float weights = 0.0;
	for (uint tap = 0u; tap < taps; tap++)
	{
		float index = float(tap * 16u + pattern) + 0.5;
		float radiusSquared = core * core * (exp(octaves * (float(tap) + turn / 16.0) / float(taps)) - 1.0);
		float angle = TWO_PI * frac(ReflectionRadicalInverse(tap) + turn * (blocks ? 4.0 : 1.0) * 0.61803399);
		float2 offset = sqrt(radiusSquared) * (cos(angle) * along + sin(angle) * narrow * float2(-along.y, along.x));
		float area = PI * octaves * (radiusSquared + core * core) * narrow; // In pixels, that all of a pixel's places would have at this one's density
		float texels = 0.5 * log2(min(area * c_PlaceOverlap / (16.0 * float(taps)), finest * narrow * narrow * (radiusSquared + core * core)));
		uint level = uint(clamp(max(texels, lowest) + frac(index * 0.5497004779), lowest, float(levels)));
		float2 place = middle + offset;
		if (any(place < 0.0) || any(place >= u_Frame.ViewportSize.xy))
			continue;
		float2 aside = (place - float2(pixel) - 0.5) * u_Frame.ViewportSize.zw * float2(2.0, -2.0) / float2(u_Frame.Projection[0][0], u_Frame.Projection[1][1]);
		float3 at = orthographic ? position + float3(aside, -dot(geometricNormal.xy, aside) / max(geometricNormal.z, 1.0e-4)) : ahead + float3(aside, 0.0);
		if (!orthographic)
		{
			float facing = dot(geometricNormal, at);
			if (facing * plane.Offset <= 0.0) // Past the plane's horizon
				continue;
			at *= plane.Offset / facing;
		}
		PictureLook look = LookAtPicture(place, level, plane, at, viewDistance + length(at - position));
		if (look.Share <= 0.001)
			continue;
		// How much of the lobe the place holds, by how far away things there are; its light comes from the bright of them, which may be nearer.
		float3 mirrored = reflect(orthographic ? float3(0.0, 0.0, -1.0) : normalize(at), geometricNormal);
		float size = look.Share * area * pixelSize * pixelSize / (float(taps) * whole);
		float ofBright = size * GetPlaceShare(at, position, mirrored / look.Nearness, normal, geometricNormal, view, alpha, orthographic);
		float ofAll = ofBright;
		if (look.Bright < 0.95 && abs(look.Around - look.Nearness) > 0.02 * look.Nearness)
			ofAll = size * GetPlaceShare(at, position, mirrored / look.Around, normal, geometricNormal, view, alpha, orthographic);
		sum += look.Light * ofBright;
		weights += lerp(ofAll, ofBright, look.Bright);
	}
	float4 fill = HasFillRays(roughness) ? GetFill(pixel, position, geometricNormal, viewDistance) : float4(0.0);
	if (weights <= 1.0e-3)
	{
		gathered.Light = fill.rgb / max(fill.a, 1.0e-4) * 1.0e-3;
		gathered.Weight = 1.0e-3;
		return fill.a > 0.01;
	}
	float most = min(1.0, c_MostWeight / weights);
	gathered.Weight = weights * most;
	gathered.Light = SanitizeHDR(sum * most * (1.0 - max(fill.a, 0.0)) + max(fill.rgb, 0.0) * gathered.Weight);
	return true;
}

void Gather(int2 pixel, int2 size, float4 center, float4 surface, bool picture)
{
	float roughness = max(surface.z, c_MinReflectionRoughness);
	float3 position = GetViewPosition(pixel);
	bool orthographic = u_Frame.CameraForward.w > 0.5;
	float3 normal = OctahedralDecode(surface.xy);
	float3 geometricNormal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);
	if (picture && HasStillPicture(roughness)) // As the picture's rays, from the pixel's middle whatever temporal anti-aliasing's offset is
	{
		PicturePlane plane;
		plane.Normal = geometricNormal;
		plane.Offset = dot(geometricNormal, position);
		position = GetPicturePosition((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw + float2(0.5, -0.5) * u_Frame.JitterParams.xy, plane);
	}
	float3 view = orthographic ? float3(0.0, 0.0, 1.0) : -normalize(position);
	float alpha = roughness * roughness;
	bool lobeRays = HasLobeRays(roughness);
	float viewDistance = max(-position.z, 1.0e-4);
	GatheredReflection gathered;
	gathered.Light = float3(0.0);
	gathered.Weight = 1.0;
	gathered.Width = -1.0;
	if (picture)
	{
		if (!GatherPicture(pixel, position, normal, geometricNormal, view, roughness, orthographic, gathered))
			gathered.Width = -1.0;
		o_Gathered[pixel] = PackGatheredReflection(gathered);
		return;
	}
	uint pattern = GetReflectionStratum(pixel); // Which of sixteen patterns of taps the pixel takes: the resolve averages them
	int2 cell = int2(0);
	float reach = 0.0;
	int step = 1; // Of the cells
	if (lobeRays) // The rays start one pixel to the side where this one sent none
	{
		cell = ToRayCell(SendsLobeRay(pixel) ? pixel : pixel + int2(pixel.x > 0 ? -1 : 1, 0));
		float inverse = 0.0;
		float count = 0.0;
		for (uint near = 0u; near < 4u; near++)
		{
			float distance = u_Traced.Load(int3(clamp(FromRayCell(cell + int2(int(near & 1u), int(near >> 1)) * 2 - 1), int2(0), size - 1), 0)).a;
			inverse += distance > 0.0 ? 1.0 / distance : 0.0;
			count += distance > 0.0 ? 1.0 : 0.0;
		}
		float distance = count / max(inverse, 1.0e-6);
		float width = alpha * distance * abs(u_Frame.Projection[1][1]) * u_Frame.ViewportSize.y * 0.5 / (orthographic ? 1.0 : viewDistance + distance);
		step = width < 5.0 + 0.5 * float(pattern) ? 1 : 2;
		cell += (int2(int(pattern & 1u), int((pattern >> 1) & 1u)) - 2) * step;
	}
	else
		reach = 1.0 / GetInverseImageDistance(pixel, size, position, geometricNormal, viewDistance, center.a);

	// The center's own ray always serves it: around it on a strongly curved surface no other may.
	HeldLight held;
	held.Red = held.Green = held.Blue = float4(0.0);
	// But not one of the picture's, which a face between both forms sends beside the lobe's (Effects/ReflectionRays.comp).
	float weights = center.a > 0.0 && !(lobeRays && IsPictureRay(u_Rays.Load(int3(pixel, 0)))) ? 1.0 : 0.0;
	AddLight(held, center.rgb, weights);
	float inverseLuminance = weights / (GetReflectedLuminance(center.rgb) + 0.001);
	float inverseDistance = weights > 0.0 ? 1.0 / center.a : 0.0;
	for (uint tap = 0u; tap < c_Taps; tap++)
	{
		int2 other;
		float wanted = 1.0; // How much of the lobe's peak the direction asked for has
		if (lobeRays)
			other = FromRayCell(cell + int2(int(tap & 3u), int(tap >> 2)) * step);
		else
		{
			float3 halfVector = GetReflectionHalfVector(GetReflectionPlace(tap, pattern), normal, view, alpha);
			float3 direction = reflect(-view, halfVector);
			float above = dot(direction, normal);
			if (above <= 0.0)
				continue;
			float3 behind = position + (direction - 2.0 * above * normal) * reach;
			float4 clip = mul(u_Frame.Projection, float4(behind, 1.0));
			if (clip.w <= 0.0)
				continue;
			other = int2(floor(NDCToUV(clip.xy / clip.w) * u_Frame.ViewportSize.xy));
			wanted = GetLobeShare(saturate(dot(normal, halfVector)), alpha);
		}
		if (any(other < 0) || any(other >= size) || all(other == pixel))
			continue;
		float4 traced = u_Traced.Load(int3(other, 0));
		if (traced.a <= 0.0)
			continue;
		float density;
		uint packed = u_Rays.Load(int3(other, 0));
		float3 ray = UnpackReflectionRay(packed, density);
		if (IsMirrorRay(packed)) // Drawn from no lobe: a smooth neighbor's
			density = 1.0;
		else if (IsFillRay(packed)) // One of the lobe's all the same, about the triangle's normal
			density = GetLobeShare(saturate(dot(geometricNormal, normalize(view + ray))), alpha);
		float3 fromCenter = GetViewPosition(other) - position;
		float3 toEnd = normalize(fromCenter + ray * traced.a);
		if (dot(toEnd, normal) <= 0.0)
			continue;
		float share = GetLobeShare(saturate(dot(normal, normalize(view + toEnd))), alpha);
		float weight = lobeRays ? min(share / density, c_MostLobeWeight) : min(share / wanted, 1.0);
		weight *= exp(-c_PlaneSharpness * abs(dot(fromCenter, geometricNormal)) / viewDistance) * GetLightMasking(dot(toEnd, normal), alpha);
		AddLight(held, traced.rgb, weight);
		weights += weight;
		inverseLuminance += weight / (GetReflectedLuminance(traced.rgb) + 0.001);
		inverseDistance += weight / traced.a;
	}
	if (weights <= 1.0e-4)
	{
		o_Gathered[pixel] = PackGatheredReflection(gathered);
		return;
	}
	// How many pixels wide the surface's lobe is where its rays end, seen through the surface.
	float pixelSize = 2.0 / (abs(u_Frame.Projection[1][1]) * u_Frame.ViewportSize.y);
	float distance = weights / inverseDistance;
	float width = alpha * distance / (orthographic ? pixelSize : (viewDistance + distance) * pixelSize);
	// Mirror rays closer together than the lobe is wide miss nothing small: nothing is held back there.
	float dense = lobeRays ? 1.0 : clamp(64.0 / (width * width), 1.0, 64.0);
	float knee = max(c_KneeOverSurroundings * weights / inverseLuminance, lobeRays ? c_LowestLobeKnee : c_LowestMirrorKnee) * dense;
	float3 light = GetLight(held, weights, knee);
	light = GetLight(held, weights, max(knee, c_KneeOverAverage * GetReflectedLuminance(light)));
	gathered.Weight = lobeRays && IsAtBreak(pixel, size, position, geometricNormal) ? c_WeightAtBreak : 1.0;
	gathered.Light = SanitizeHDR(light) * gathered.Weight;
	gathered.Width = clamp(width, 1.0e-3, c_MostWidth);
	o_Gathered[pixel] = PackGatheredReflection(gathered);
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	int2 pixel = int2(dispatchID.xy);
	int2 size = int2(u_Frame.ViewportSize.xy);
	if (any(pixel >= size))
		return;
	float4 center = u_Traced.Load(int3(pixel, 0));
	if (center.a == 0.0)
	{
		o_Gathered[pixel] = uint4(0u);
		return;
	}
	uint ray = center.a > 0.0 ? u_Rays.Load(int3(pixel, 0)) : 0u;
	if (IsCoveredRay(ray))
	{
		o_Gathered[pixel] = uint4(0u);
		return;
	}
	float4 surface = u_Surface.Load(int3(pixel, 0));
	Gather(pixel, size, center, surface, center.a == c_ServedByPicture || (center.a > 0.0 && IsFromPicture(ray, max(surface.z, c_MinReflectionRoughness))));
}
