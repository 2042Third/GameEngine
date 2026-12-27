#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/ReflectionPicture.slang"
#include "Include/TracedReflections.slang"

// The lobe of a surface's reflection from its neighbors' rays (Effects/TracedReflections.comp), without a history.
//
// Flat surfaces look their lobe up in the picture that their mirror rays make together (GatherPicture). On the others sixteen neighbors
// are each weighed by how much light the center's lobe takes from where that neighbor's ray ended (the direction from the center to that
// very place, not the neighbor's own) over how densely such rays were drawn, and the center's own ray. Which neighbors: a center whose
// rays are the mirror's takes sixteen directions of its lobe and looks for the pixels whose rays went there: the ray to a place behind its
// mirror image, which a curved surface draws nearer. One whose rays are the lobe's own takes 4x4 of the chessboard's pixels, which hold all
// sixteen parts of the lobe once: every other one where the lobe is wide enough, whose two interleaved lattices the resolve's kernel levels
// exactly.
//
// Writes rgb the reflected light and a how many pixels wide the lobe is there, over c_PictureWidth where the picture made it (0: the
// pixel reflects nothing here, below 0: no ray serves it), for Effects/ReflectionResolveTraced.comp and ReflectionSpread.comp.

Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Surface : register(t23); // xy: octahedral view-space normal (normal-mapped), z: roughness
Texture2D<float4> u_Traced : register(t25);  // rgb: the light, a: the distance it came from (0: none, below 0: the neighbors' serve)
Texture2D<float4> u_Normals : register(t26); // The triangles' view-space normals (octahedral)
Texture2D<uint> u_Rays : register(t27);      // PackReflectionRay
Texture2D<uint4> u_Picture : register(t28);  // Effects/ReflectionPicture.comp
Texture2D<float4> u_Fill : register(t32);    // Effects/ReflectionFill.comp
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Gathered : register(u0);
[[vk::push_constant]] ConstantBuffer<TracedReflectionParameters> u_Reflections;

static const uint c_Taps = 16u;
static const float c_PlaneSharpness = 50.0; // As ReflectionResolve.comp's
static const float c_MostWeight = 4.0;
// The rays are averaged with what is far brighter than its surroundings held back (c / (1 + luminance / knee), undone afterwards):
// a lamp a thousand times as bright as white that one ray of sixteen meets would stand as a blot. It loses some of a lamp's light where the
// lobe is wide, evenly, instead. The knee lies this many times over what most rays bring (their harmonic mean) and not below a floor: the
// lobe's own rays, which chance on small things, need a lower one than the mirror's, which meet them pixel by pixel. What several rays
// met is no chance: the average taken with that knee, which grows evenly with how many rays a bright thing holds, then lifts it, so that
// a whole bright wall or window loses little.
static const float c_KneeOverSurroundings = 16.0;
static const float c_KneeOverAverage = 18.0;
static const float c_LowestLobeKnee = 0.25;
static const float c_LowestMirrorKnee = 4.0;
// The averages are taken with these knees side by side (each eight times the one before), and read between them.
static const float4 c_Knees = float4(0.25, 2.0, 16.0, 128.0);
static const uint c_PictureLooks = 2u; // Of a direction into the mirror's picture
static const float c_LeastPictureShare = 0.5; // Of the texels around a pixel that must show its surface, or finer ones are asked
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
	float Nearest;  // 1 / the distance of what is near there
	float Share;    // How far what is there belongs to the center's plane (0: nothing does)
	float Inside;   // How much of the place lies in the picture
};

// What AddTexel compares the texels' packed planes with.
struct PackedPlane
{
	PicturePlane Plane;
	float2 Normal; // Octahedral, 0 to 65535
};

PackedPlane PackPlane(PicturePlane plane)
{
	PackedPlane packed;
	packed.Plane = plane;
	packed.Normal = clamp(OctahedralEncode(plane.Normal) * 0.5 + 0.5, 0.0, 1.0) * 65535.0;
	return packed;
}

// Adds a texel as far as it shows the center's plane: by how far off that lies there (at: a place on the center's), and how much it is turned.
// The nearnesses stay the logarithms that UnpackNearness takes until all are together.
void AddTexel(inout PictureLook look, inout float lit, int2 texel, uint level, float weight, PackedPlane plane, float3 at, float scale)
{
	uint4 packed = u_Picture.Load(int3(texel, int(level) - 1));
	uint share = packed.w & 255u;
	if (share == 0u)
		return;
	float2 turned = (float2(float(packed.y & 65535u), float(packed.y >> 16)) - plane.Normal) * (2.0 / 65535.0);
	float off = abs(plane.Plane.Offset - asfloat(packed.z)) / scale;
	weight *= min(float(share) * (2.0 / 255.0), 1.0) * exp(-c_PicturePlaneSharpness * off - 250.0 * dot(turned, turned));
	float3 light = UnpackPictureLight(packed.x);
	look.Light += light * weight;
	float bright = weight * GetNearnessWeight(light);
	look.Nearness += float((packed.w >> 8) & 4095u) * bright;
	lit += bright;
	look.Nearest += float(packed.w >> 20) * weight;
	look.Share += weight;
}

// At a pixel's place of the picture: the ray itself on level 0, else what lies between the four texels around.
PictureLook LookAtPicture(float2 place, uint level, PackedPlane plane, float3 at, float scale)
{
	PictureLook look;
	look.Light = float3(0.0);
	look.Nearness = 0.0;
	look.Nearest = 0.0;
	look.Share = 0.0;
	look.Inside = 1.0;
	float lit = 0.0;
	if (level == 0u)
	{
		int2 pixel = int2(floor(place));
		float4 traced = u_Traced.Load(int3(pixel, 0));
		if (traced.a <= 0.0 || !IsPictureRay(u_Rays.Load(int3(pixel, 0))))
			return look;
		look.Light = traced.rgb;
		look.Nearness = 1.0 / traced.a;
		look.Nearest = look.Nearness;
		look.Share = GetPlaneAgreement(at, plane.Plane.Normal, GetViewPosition(pixel), OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg));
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
	AddTexel(look, lit, low, level, ofLow.x * ofLow.y, plane, at, scale);
	AddTexel(look, lit, int2(high.x, low.y), level, ofHigh.x * ofLow.y, plane, at, scale);
	AddTexel(look, lit, int2(low.x, high.y), level, ofLow.x * ofHigh.y, plane, at, scale);
	AddTexel(look, lit, high, level, ofHigh.x * ofHigh.y, plane, at, scale);
	if (look.Share > 1.0e-4)
	{
		look.Light /= look.Share;
		look.Nearness = GetNearness(look.Nearness / max(lit, 1.0e-12));
		look.Nearest = GetNearness(look.Nearest / look.Share);
	}
	else
		look.Share = 0.0;
	return look;
}

// The light of the lobe's directions that leave the picture, from the rays around that were sent for it (Effects/ReflectionFill.comp).
// w: how much of it was found.
float4 GetFill(int2 pixel, float3 position, float3 geometricNormal, float viewDistance, uint pattern)
{
	float2 place = (float2(pixel) + 0.5 + (float2(float(pattern & 1u), float((pattern >> 1) & 1u)) - 0.5) * 8.0) / 16.0 - 0.5;
	int2 first = int2(floor(place));
	float2 f = place - float2(first);
	int2 last = GetLastPictureTexel(4u); // Whose texels are the fill's tiles
	float4 sum = float4(0.0);
	for (uint corner = 0u; corner < 4u; corner++)
	{
		int2 offset = int2(corner & 1u, corner >> 1);
		int2 tile = first + offset;
		if (any(tile < 0) || any(tile > last))
			continue;
		float4 fill = u_Fill.Load(int3(tile, 0));
		PictureTexel texel = UnpackPictureTexel(u_Picture.Load(int3(tile, 3)));
		if (fill.a <= 0.0 || texel.Share <= 0.0)
			continue;
		float weight = (offset.x != 0 ? f.x : 1.0 - f.x) * (offset.y != 0 ? f.y : 1.0 - f.y) * fill.a;
		weight *= exp(-c_PicturePlaneSharpness * abs(dot(texel.Plane.Normal, position) - texel.Plane.Offset) / viewDistance);
		weight *= exp2(-180.0 * max(1.0 - dot(texel.Plane.Normal, geometricNormal), 0.0)); // At a wall's foot a floor lies on the wall's plane too
		sum += float4(fill.rgb, 1.0) * weight;
	}
	return sum.a > 1.0e-4 ? float4(sum.rgb / sum.a, saturate(sum.a * 8.0)) : float4(0.0);
}

// The lobe of a flat surface from the mirror's picture: a few directions of it, each looked up where it meets the picture, in the level whose
// texels are as wide as the part of the lobe that it stands for. All the light of a part counts, so nothing small stands out of it and
// nothing needs to be held back. Any 4x4 pixels hold sixteen patterns of directions, which the resolve's kernel levels exactly.
bool GatherPicture(int2 pixel, float3 position, float3 normal, float3 geometricNormal, float3 view, float roughness, bool orthographic, out float3 result, out float width)
{
	float alpha = roughness * roughness;
	bool rough = HasLobeRays(roughness);
	uint taps = (rough ? 4u : 16u) / (HasFinePicture() ? 2u : 1u);
	float parts = rough ? 16.0 : 64.0; // Of the lobe that a direction's light stands for one: half as many directions overlap half as often
	uint pattern = GetReflectionStratum(pixel);
	uint levels, columns, rows;
	u_Picture.GetDimensions(0, columns, rows, levels);
	float pixelSize = 2.0 / (abs(u_Frame.Projection[1][1]) * u_Frame.ViewportSize.y);
	float viewDistance = max(-position.z, 1.0e-4);
	PicturePlane plane;
	plane.Normal = geometricNormal;
	plane.Offset = dot(geometricNormal, position);
	PackedPlane packed = PackPlane(plane);
	// How far away what the lobe meets is, the near and the bright first: over as many pixels as the lobe of something far is wide, then of
	// what is there. The pixel's own ray does not decide it: at a window's edge in the picture the whole lobe would jump.
	float nearness = 1.0e-3;
	PictureLook around;
	around.Share = 0.0;
	for (uint round = 0u; round < 2u; round++)
	{
		float across = alpha / (nearness * pixelSize * (orthographic ? 1.0 : viewDistance + 1.0 / nearness));
		uint level = uint(clamp(log2(max(across, 2.0)) + (float(pattern) + 0.5) / 16.0, 1.0, float(levels)));
		PictureLook look = LookAtPicture(float2(pixel) + 0.5, level, packed, position, viewDistance);
		// Beside another surface the wide texels are that one's, or what is left of them lies farther off: the finer ones know what is near here.
		while (look.Share < c_LeastPictureShare * look.Inside && level > 1u)
		{
			level = max(level, 3u) - 2u;
			look = LookAtPicture(float2(pixel) + 0.5, level, packed, position, viewDistance);
		}
		if (look.Share > 0.01)
		{
			around = look;
			nearness = max(look.Nearest, look.Nearness);
		}
	}
	width = min(alpha / (nearness * pixelSize * (orthographic ? 1.0 : viewDistance + 1.0 / nearness)), 1000.0);
	float nDotV = max(dot(normal, view), 1.0e-3);
	float maskingV = nDotV + sqrt(alpha * alpha + (1.0 - alpha * alpha) * nDotV * nDotV);
	float3 sum = float3(0.0);
	float weights = 0.0;
	float3 edge = float3(0.0); // What the picture's edge shows for the directions that leave it
	float edges = 0.0;
	float left = 0.0;
	for (uint tap = 0u; tap < taps; tap++)
	{
		float3 jitter = frac((float(tap * 16u + pattern) + 0.5) * float3(0.8191725134, 0.6710436067, 0.5497004779));
		float3 halfVector = GetReflectionHalfVector(GetReflectionPlace(tap, pattern, taps), normal, view, alpha);
		float3 direction = reflect(-view, halfVector);
		float above = dot(direction, geometricNormal);
		if (above <= 0.0)
			continue;
		float3 image = direction - 2.0 * above * geometricNormal;
		float wanted = GetLobeShare(saturate(dot(normal, halfVector)), alpha);
		float density = wanted / (PI * alpha * alpha * 2.0 * maskingV); // Of such directions, per solid angle
		float masking = GetLightMasking(saturate(dot(normal, direction)), alpha);
		float slack = 1.0 / (16.0 * PI * density) + 1.0e-4; // Within a sixteenth of the lobe nothing is asked again
		float reach = 1.0 / nearness;
		float weight = 0.0;
		float3 light = float3(0.0);
		bool found = false;
		bool leaves = true;
		// First as far away as that, then where the direction meets what the look found there, until one finds its light about as far as it
		// reached. A look that finds only farther things counts until then, as nothing was in its way; one that finds nearer ones does not.
		for (uint step = 0u; step < c_PictureLooks; step++)
		{
			float3 behind = position + image * reach;
			float4 clip = mul(u_Frame.Projection, float4(behind, 1.0));
			if (clip.w <= 1.0e-4)
				break;
			// Rough surfaces' rays leave without temporal anti-aliasing's offset.
			float2 place = NDCToUV(clip.xy / clip.w - (rough ? u_Frame.JitterParams.xy : float2(0.0))) * u_Frame.ViewportSize.xy;
			float across = reach / (pixelSize * (orthographic ? 1.0 : max(-behind.z, 1.0e-4)));
			float level = 0.5 * log2(max(across * across / (parts * density), 1.0));
			uint chosen = uint(clamp(floor(level + jitter.z), rough ? 1.0 : 0.0, float(levels)));
			if (chosen == 0u)
				place += jitter.xy - 0.5;
			float2 inside = clamp(place, float2(0.5), u_Frame.ViewportSize.xy - 0.5);
			bool outside = any(abs(inside - place) > 1.0);
			float3 at = orthographic ? behind + float3(0.0, 0.0, (plane.Offset - dot(plane.Normal, behind)) / max(plane.Normal.z, 1.0e-4))
				: behind * (plane.Offset / min(dot(plane.Normal, behind), -1.0e-6));
			if (outside)
				at = GetPicturePosition(inside * u_Frame.ViewportSize.zw, plane);
			PictureLook look = LookAtPicture(inside, chosen, packed, at, viewDistance + length(at - position));
			if (look.Share <= 0.001)
				break;
			float3 mirrored = reflect(orthographic ? float3(0.0, 0.0, -1.0) : normalize(at), plane.Normal);
			float3 nearest = at - position + mirrored / look.Nearest;
			float3 aside = normalize(nearest) - direction;
			float next = max(dot(nearest, direction), 0.25 * reach);
			bool fits = outside || dot(aside, aside) < slack || (next > 0.7 * reach && next < 1.4 * reach);
			if (!fits && next < reach && (found || step + 1u < c_PictureLooks))
			{
				reach = next;
				continue;
			}
			found = true;
			leaves = outside;
			light = look.Light;
			weight = min(look.Share, 1.0) * masking;
			if (outside)
				break;
			// The light may have come from a little beside the direction, where the lobe takes less of it.
			float3 toEnd = normalize(at - position + mirrored / look.Nearness);
			weight *= min(GetLobeShare(saturate(dot(normal, normalize(view + toEnd))), alpha) / wanted, 1.0);
			if (fits)
				break;
			reach = next;
		}
		if (leaves)
		{
			edge += light * weight;
			edges += weight;
			left += masking;
			continue;
		}
		sum += light * weight;
		weights += weight;
	}
	if (left > 0.0)
	{
		// Where no ray was sent for them the edge's own light stands for what lies past it, and the lobe's other light for what is hidden.
		float4 fill = rough ? GetFill(pixel, position, geometricNormal, viewDistance, pattern) : float4(0.0);
		sum += lerp(edge, fill.rgb * left, fill.a);
		weights += lerp(edges, left, fill.a);
	}
	if (weights < 1.0 && around.Share > 0.0)
	{
		sum += around.Light * (1.0 - weights);
		weights = 1.0;
	}
	result = sum / max(weights, 1.0e-6);
	return weights > 1.0e-4;
}

void Gather(int2 pixel, int2 size, float4 center, float4 surface, bool picture)
{
	float roughness = max(surface.z, c_MinReflectionRoughness);
	float3 position = GetViewPosition(pixel);
	bool orthographic = u_Frame.CameraForward.w > 0.5;
	float3 view = orthographic ? float3(0.0, 0.0, 1.0) : -normalize(position);
	float3 normal = OctahedralDecode(surface.xy);
	float3 geometricNormal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);
	float alpha = roughness * roughness;
	bool lobeRays = HasLobeRays(roughness);
	float viewDistance = max(-position.z, 1.0e-4);
	if (picture)
	{
		float3 light;
		float width;
		bool lit = GatherPicture(pixel, position, normal, geometricNormal, view, roughness, orthographic, light, width);
		o_Gathered[pixel] = lit ? float4(SanitizeHDR(light), c_PictureWidth + (lobeRays ? width : 0.0)) : float4(0.0, 0.0, 0.0, c_ServedByPicture);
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
	float weights = center.a > 0.0 ? 1.0 : 0.0;
	AddLight(held, center.rgb, weights);
	float inverseLuminance = weights / (GetReflectedLuminance(center.rgb) + 0.001);
	float inverseDistance = center.a > 0.0 ? 1.0 / center.a : 0.0;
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
		float3 ray = UnpackReflectionRay(u_Rays.Load(int3(other, 0)), density);
		float3 fromCenter = GetViewPosition(other) - position;
		float3 toEnd = normalize(fromCenter + ray * traced.a);
		if (dot(toEnd, normal) <= 0.0)
			continue;
		float share = GetLobeShare(saturate(dot(normal, normalize(view + toEnd))), alpha);
		float weight = lobeRays ? min(share / density, c_MostWeight) : min(share / wanted, 1.0);
		weight *= exp(-c_PlaneSharpness * abs(dot(fromCenter, geometricNormal)) / viewDistance) * GetLightMasking(dot(toEnd, normal), alpha);
		AddLight(held, traced.rgb, weight);
		weights += weight;
		inverseLuminance += weight / (GetReflectedLuminance(traced.rgb) + 0.001);
		inverseDistance += weight / traced.a;
	}
	if (weights <= 1.0e-4)
	{
		o_Gathered[pixel] = float4(0.0, 0.0, 0.0, -1.0);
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
	o_Gathered[pixel] = float4(SanitizeHDR(light), clamp(width, 1.0e-3, 1.0e3));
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
		o_Gathered[pixel] = float4(0.0);
		return;
	}
	uint ray = center.a > 0.0 ? u_Rays.Load(int3(pixel, 0)) : 0u;
	if (IsCoveredRay(ray))
	{
		o_Gathered[pixel] = float4(0.0);
		return;
	}
	Gather(pixel, size, center, u_Surface.Load(int3(pixel, 0)), center.a == c_ServedByPicture || (center.a > 0.0 && (IsPictureRay(ray) || IsFillRay(ray))));
}
