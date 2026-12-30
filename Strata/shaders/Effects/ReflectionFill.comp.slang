#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/ReflectionPicture.slang"
#include "Include/TracedReflections.slang"

// What the picture of a rough flat surface's mirror rays (Effects/ReflectionPicture.comp) does not hold: it knows the scene only as those
// rays meet it, so what lies past the view's edge, behind a thing that stands on the surface or behind one nearer in the mirror is missing.
// The surface's few rays of its own lobe (SendsFillRay) say how much of the light that is, and which. Whether something is missing is the
// same for the whole surface: its mirror image is one place of the view.
//
// Two dispatches of a texel per tile of 16x16 pixels, 32x32 in fine views (SceneRenderer::TraceReflections). The first lists each tile's
// rays that met something missing. Effects/ReflectionFillSpread.comp (ST_SPREAD) gathers them from the tiles around, each weighed by how
// much light the tile's own lobe takes from where that ray ended over how densely such rays were drawn: a lamp that a few of many hundred
// rays met then stands in the floor as its soft glow, not as spots. Effects/ReflectionGather.comp adds that light to the picture's.

#ifdef ST_SPREAD
Texture2D<uint4> u_PictureLevels : register(t28);
Texture2D<uint4> u_Tiles : register(t32);
Texture2D<uint4> u_Missing : register(t33);
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Fill : register(u0); // rgb: the missing light, a: its share of the lobe (below 0: not known)

static const int c_Reach = 4;           // Tiles each way
static const float c_MostWeight = 4.0;  // As ReflectionGather.comp's
// What a single ray met may not stand as a spot of its own, which would come and go as the view moves and another ray meets it or none does.
// So a ray counts by how many met as much light as it did: a window or a wall loses none, a lamp beside the view that some rays in hundreds meet
// keeps its soft glow, and one that a single ray in hundreds meets shows none.
static const float c_FewHits = 3.0;    // So many bring nothing,
static const float c_EnoughHits = 8.0; // and so many all they met: at the most, for the less a ray brings the less its coming and going shows
static const float c_StrongHit = 0.3;  // Of all light around, pre-exposed (1 is about the displayed white): what brings as much needs the most
static const float c_LeastPart = 0.3;  // Of these hits what brings little needs
static const float c_ManyRays = 200.0; // Where fewer look, on a narrow face, more of them are needed all the same,
static const float c_MostPart = 1.25;  // up to so many times those above
static const float c_Plenty = 32.0;    // A ray that brings less than one of so many of what is usual counts whole
static const float c_LeastUsual = 0.05; // Pre-exposed too: what is usual is no less
static const uint c_Limits = 8u;       // Limits of a ray's light that its sums are taken with side by side, each four times the one before
#else
Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Surface : register(t23); // xy: octahedral view-space normal (normal-mapped), z: roughness
Texture2D<float4> u_Traced : register(t25);
Texture2D<float4> u_Normals : register(t26);
Texture2D<uint> u_Rays : register(t27);
Texture2D<uint4> u_PictureLevels : register(t28);
[vk::image_format("rgba32ui")] RWTexture2D<uint4> o_Tiles : register(u0);   // How many are listed, all rays' weight and mean alpha (halves), 0, their weight over their luminance
[vk::image_format("rgba32ui")] RWTexture2D<uint4> o_Missing : register(u1); // PackMissingRay, a tile's in rows from its corner on

static const float c_SameDistance = 0.7; // Of the distance a ray reached: what the picture shows nearer than that hides it

float3 GetViewPosition(int2 pixel, float depth)
{
	float4 position = mul(u_Frame.InverseProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	return position.xyz / position.w;
}

// Whether the mirror's picture shows what a ray from a flat surface met: its mirror image is in view, on the same surface, and nothing much
// nearer stands before it there.
bool IsInPicture(float3 position, PicturePlane plane, float3 direction, float reached)
{
	float3 image = direction - 2.0 * max(dot(direction, plane.Normal), 0.0) * plane.Normal;
	float4 clip = mul(u_Frame.Projection, float4(position + image * reached, 1.0));
	if (clip.w <= 0.0 || any(abs(clip.xy) >= clip.w))
		return false;
	float2 uv = NDCToUV(clip.xy / clip.w);
	PictureTexel texel = UnpackPictureTexel(u_PictureLevels.Load(int3(min(int2(uv * u_Frame.ViewportSize.xy * 0.5), GetLastPictureTexel(1u)), 0)));
	if (texel.Share <= 0.0)
		return false;
	float3 place = GetPicturePosition(uv, plane);
	if (GetPlaneAgreement(place, plane.Normal, place + texel.Plane.Normal * (texel.Plane.Offset - dot(texel.Plane.Normal, place)), texel.Plane.Normal) <= c_SamePlane)
		return false;
	return 1.0 > c_SameDistance * length(position + image * reached - place) * texel.Nearness;
}
#endif

// How many of the pixels that may send such a ray a tile has each way (SendsFillRay).
int GetTileCells()
{
	return (1 << int(GetFillLevel())) / c_FillSpacing;
}

float3 GetTileCenter(int2 tile, PicturePlane plane)
{
	return GetPicturePosition((float2(tile) + 0.5) * float(1u << GetFillLevel()) * u_Frame.ViewportSize.zw, plane);
}

#ifdef ST_SPREAD
// A group makes one tile's light, a thread for each tile around: one thread alone would read hundreds of rays one after another.
static const int c_Side = 2 * c_Reach + 1;
static const int c_Around = c_Side * c_Side;
struct AroundTile
{
	float Weight;    // Of the tile for the group's (0: another surface, or it has no rays)
	float Near;      // The same for how much is missing, which ends at a thing's outline: nearer tiles count more than for a glow
	float All;       // The weight of its rays
	float Alphas;    // Of their lobes, times that
	float Inverse;   // Of what its rays brought, times their weight (their harmonic mean's sum)
};
groupshared AroundTile s_Around[c_Around];
groupshared float4 s_Held[c_Around][c_Limits / 4u]; // The luminance of its missing rays at each limit
groupshared float4 s_Light[c_Around];  // a: how much of the lobe is missing, as far around as the light
groupshared float s_Missing[c_Around]; // And near by

// How much a tile's lobe takes of a missing ray's light, over how densely such rays were drawn.
float GetMissingWeight(MissingRay missing, float3 center, float3 normal, float3 view, float alpha)
{
	float3 toEnd = missing.End - center;
	float distanceSquared = max(dot(toEnd, toEnd), 1.0e-6);
	toEnd /= sqrt(distanceSquared);
	float cosine = dot(toEnd, normal);
	if (cosine <= 0.0)
		return 0.0;
	float share = GetRayDensity(saturate(dot(normal, normalize(view + toEnd))), saturate(dot(normal, view)), alpha);
	return min(share / max(missing.Density * distanceSquared, 1.0e-12), c_MostWeight) * GetLightMasking(cosine, alpha);
}

[numthreads(c_Side, c_Side, 1)]
void main(uint3 groupID : SV_GroupID, uint3 localID : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
	int2 last = GetLastPictureTexel(GetFillLevel());
	int2 tile = int2(groupID.xy);
	if (any(tile > last)) // Nor does the gather ask for the last row and column of a view that its tiles do not divide
		return;
	int level = int(GetFillLevel()) - 1;
	PictureTexel texel = UnpackPictureTexel(u_PictureLevels.Load(int3(tile, level)));
	float3 normal = texel.Plane.Normal;
	float3 center = texel.Share > 0.0 ? GetTileCenter(tile, texel.Plane) : float3(0.0);

	int2 offset = int2(localID.xy) - c_Reach;
	int2 at = tile + offset;
	uint missingRays = 0u;
	AroundTile around;
	around.Weight = around.Near = around.All = around.Alphas = around.Inverse = 0.0;
	if (texel.Share > 0.0 && all(at >= 0) && all(at <= last))
	{
		uint4 rays = u_Tiles.Load(int3(at, 0));
		PictureTexel other = UnpackPictureTexel(u_PictureLevels.Load(int3(at, level)));
		around.All = other.Share > 0.0 ? UnpackHalf2x16(rays.y).x : 0.0;
		if (around.All > 0.0)
		{
			float kernel = saturate(1.0 - dot(float2(offset), float2(offset)) / float((c_Reach + 1) * (c_Reach + 1)));
			float weight = kernel * GetPlaneAgreement(center, normal, GetTileCenter(at, other.Plane), other.Plane.Normal);
			around.Weight = weight > 0.001 ? weight : 0.0;
			around.Near = around.Weight * kernel;
			around.Alphas = around.All * UnpackHalf2x16(rays.y).y;
			around.Inverse = asfloat(rays.w);
			missingRays = around.Weight > 0.0 ? rays.x : 0u;
		}
	}
	s_Around[groupIndex] = around;
	GroupMemoryBarrierWithGroupSync();

	float all = 0.0;
	float near = 0.0;
	float alphas = 0.0;
	float inverse = 0.0;
	for (int index = 0; index < c_Around; index++)
	{
		near += s_Around[index].Near * s_Around[index].All;
		all += s_Around[index].Weight * s_Around[index].All;
		alphas += s_Around[index].Weight * s_Around[index].Alphas;
		inverse += s_Around[index].Weight * s_Around[index].Inverse;
	}
	AroundTile middle = s_Around[c_Around / 2];
	float alpha = middle.Alphas > 0.0 ? middle.Alphas / middle.All : alphas / max(all, 1.0e-6);
	float3 view = u_Frame.CameraForward.w > 0.5 ? float3(0.0, 0.0, 1.0) : -normalize(center);
	int cells = GetTileCells();
	// What all bring if they met what most did, which a lamp does not lift: the harmonic mean.
	float usual = max(all / max(inverse, 1.0e-6), c_LeastUsual) * all;
	float limit = usual / c_Plenty;
	float4 held[c_Limits / 4u];
	for (uint four = 0u; four < c_Limits / 4u; four++)
		held[four] = float4(0.0);
	for (uint ray = 0u; ray < missingRays; ray++)
	{
		MissingRay missing = UnpackMissingRay(u_Missing.Load(int3(at * cells + int2(int(ray) % cells, int(ray) / cells), 0)));
		float brought = GetReflectedLuminance(missing.Light) * around.Weight * GetMissingWeight(missing, center, normal, view, alpha);
		for (uint four = 0u; four < c_Limits / 4u; four++)
			held[four] += min(float4(brought), limit * exp2(8.0 * float(four)) * float4(1.0, 4.0, 16.0, 64.0));
	}
	for (uint four = 0u; four < c_Limits / 4u; four++)
		s_Held[groupIndex][four] = held[four];
	GroupMemoryBarrierWithGroupSync();

	for (uint four = 0u; four < c_Limits / 4u; four++)
	{
		held[four] = float4(0.0);
		for (int index = 0; index < c_Around; index++)
			held[four] += s_Held[index][four];
	}
	float4 brought = float4(0.0);
	float missingNear = 0.0;
	for (uint ray = 0u; ray < missingRays; ray++)
	{
		MissingRay missing = UnpackMissingRay(u_Missing.Load(int3(at * cells + int2(int(ray) % cells, int(ray) / cells), 0)));
		float share = GetMissingWeight(missing, center, normal, view, alpha);
		float weight = around.Weight * share;
		float own = GetReflectedLuminance(missing.Light) * weight;
		if (own > limit)
		{
			// How many times that all bring, each held to as much.
			float place = clamp(0.5 * log2(own / limit), 0.0, float(c_Limits) - 1.001);
			uint below = uint(place);
			float hits = (usual + lerp(held[below >> 2][below & 3u], held[(below + 1u) >> 2][(below + 1u) & 3u], frac(place))) / own;
			float part = min(max(max(sqrt(own / (all * c_StrongHit)), c_LeastPart), c_ManyRays / all), c_MostPart);
			// In place of the rest stands what is usual.
			weight *= max(saturate((hits / part - c_FewHits) / (c_EnoughHits - c_FewHits)), min(usual * weight / (all * own), 1.0));
		}
		brought += float4(missing.Light * weight, share * around.Weight);
		missingNear += share * around.Near;
	}
	s_Light[groupIndex] = brought;
	s_Missing[groupIndex] = missingNear;
	GroupMemoryBarrierWithGroupSync();

	if (groupIndex != 0u)
		return;
	if (all <= 0.01)
	{
		o_Fill[tile] = float4(0.0, 0.0, 0.0, -1.0);
		return;
	}
	float4 sum = float4(0.0);
	float share = 0.0;
	for (int index = 0; index < c_Around; index++)
	{
		sum += s_Light[index];
		share += s_Missing[index];
	}
	// The light of all around, for as much of the lobe as is missing here: an even room stays even whatever hides a part of its picture.
	share = min(share / max(near, 1.0e-6), 1.0);
	o_Fill[tile] = float4(SanitizeHDR(sum.rgb * (share / max(sum.a, 1.0e-6))), share);
}
#else
[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	int2 tile = int2(dispatchID.xy);
	int2 last = GetLastPictureTexel(GetFillLevel());
	if (any(tile > last))
		return;
	PictureTexel texel = UnpackPictureTexel(u_PictureLevels.Load(int3(tile, int(GetFillLevel()) - 1)));
	int cells = GetTileCells();
	uint count = 0u;
	float inverse = 0.0;
	float all = 0.0;
	float alphas = 0.0;
	float3 center = GetTileCenter(tile, texel.Plane);
	for (int index = 0; index < cells * cells && texel.Share > 0.0; index++)
	{
		int2 pixel = (tile * cells + int2(index % cells, index / cells)) * c_FillSpacing + 1;
		if (any(pixel >= int2(u_Frame.ViewportSize.xy)) || !SendsFillRay(pixel))
			continue;
		float4 traced = u_Traced.Load(int3(pixel, 0));
		uint ray = u_Rays.Load(int3(pixel, 0));
		if (traced.a <= 0.0 || !IsFillRay(ray))
			continue;
		float3 position = GetViewPosition(pixel, u_Depth.Load(int3(pixel, 0)).r);
		PicturePlane plane;
		plane.Normal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);
		plane.Offset = dot(plane.Normal, position);
		float4 surface = u_Surface.Load(int3(pixel, 0));
		float roughness = max(surface.z, c_MinReflectionRoughness);
		if (HasStillPicture(roughness))
			position = GetFlatRayStart(pixel, roughness, plane);
		if (GetPlaneAgreement(center, texel.Plane.Normal, position, plane.Normal) <= c_SamePlane)
			continue;
		float ignored;
		float3 direction = UnpackReflectionRay(ray, ignored);
		float alpha = roughness * roughness;
		float weight = GetLightMasking(saturate(dot(plane.Normal, direction)), alpha);
		all += weight;
		alphas += weight * alpha;
		inverse += weight / (GetReflectedLuminance(traced.rgb) + 0.001);
		if (IsInPicture(position, plane, direction, traced.a))
			continue;
		float3 view = u_Frame.CameraForward.w > 0.5 ? float3(0.0, 0.0, 1.0) : -normalize(position);
		MissingRay missing;
		missing.Light = traced.rgb;
		missing.End = position + direction * traced.a;
		missing.Density = GetRayDensity(saturate(dot(plane.Normal, normalize(view + direction))), saturate(dot(plane.Normal, view)), alpha) / (traced.a * traced.a);
		o_Missing[tile * cells + int2(int(count) % cells, int(count) / cells)] = PackMissingRay(missing);
		count++;
	}
	o_Tiles[tile] = uint4(count, PackHalf2x16(float2(all, alphas / max(all, 1.0e-6))), 0u, asuint(inverse));
}
#endif
