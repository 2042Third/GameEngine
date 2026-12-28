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
static const float c_LeastHits = 6.0;   // A ray counts as at most this part of all: what a single one met would stand and vanish as a spot
#else
Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Surface : register(t23); // xy: octahedral view-space normal (normal-mapped), z: roughness
Texture2D<float4> u_Traced : register(t25);
Texture2D<float4> u_Normals : register(t26);
Texture2D<uint> u_Rays : register(t27);
Texture2D<uint4> u_PictureLevels : register(t28);
[vk::image_format("rgba32ui")] RWTexture2D<uint4> o_Tiles : register(u0);   // How many are listed, all rays' weight and mean alpha (halves), 0, the listed ones' luminance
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
	float All;       // The weight of its rays
	float Alphas;    // Of their lobes, times that
	float Luminance; // Of its missing rays, times their weight
};
groupshared AroundTile s_Around[c_Around];
groupshared float4 s_Light[c_Around];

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
	around.Weight = around.All = around.Alphas = around.Luminance = 0.0;
	if (texel.Share > 0.0 && all(at >= 0) && all(at <= last))
	{
		uint4 rays = u_Tiles.Load(int3(at, 0));
		PictureTexel other = UnpackPictureTexel(u_PictureLevels.Load(int3(at, level)));
		around.All = other.Share > 0.0 ? UnpackHalf2x16(rays.y).x : 0.0;
		if (around.All > 0.0)
		{
			float kernel = saturate(1.0 - dot(float2(offset), float2(offset)) / float((c_Reach + 1) * (c_Reach + 1)));
			float weight = kernel * kernel * GetPlaneAgreement(center, normal, GetTileCenter(at, other.Plane), other.Plane.Normal);
			around.Weight = weight > 0.001 ? weight : 0.0;
			around.Alphas = around.All * UnpackHalf2x16(rays.y).y;
			around.Luminance = asfloat(rays.w);
			missingRays = around.Weight > 0.0 ? rays.x : 0u;
		}
	}
	s_Around[groupIndex] = around;
	GroupMemoryBarrierWithGroupSync();

	float all = 0.0;
	float alphas = 0.0;
	float mean = 0.0;
	for (int index = 0; index < c_Around; index++)
	{
		all += s_Around[index].Weight * s_Around[index].All;
		alphas += s_Around[index].Weight * s_Around[index].Alphas;
		mean += s_Around[index].Weight * s_Around[index].Luminance;
	}
	AroundTile middle = s_Around[c_Around / 2];
	float alpha = middle.Alphas > 0.0 ? middle.Alphas / middle.All : alphas / max(all, 1.0e-6);
	float3 view = u_Frame.CameraForward.w > 0.5 ? float3(0.0, 0.0, 1.0) : -normalize(center);
	int cells = GetTileCells();
	float4 light = float4(0.0);
	for (uint ray = 0u; ray < missingRays; ray++)
	{
		MissingRay missing = UnpackMissingRay(u_Missing.Load(int3(at * cells + int2(int(ray) % cells, int(ray) / cells), 0)));
		float3 toEnd = missing.End - center;
		float distanceSquared = max(dot(toEnd, toEnd), 1.0e-6);
		toEnd /= sqrt(distanceSquared);
		float cosine = dot(toEnd, normal);
		if (cosine <= 0.0)
			continue;
		float share = GetRayDensity(saturate(dot(normal, normalize(view + toEnd))), saturate(dot(normal, view)), alpha);
		float weight = around.Weight * min(share / max(missing.Density * distanceSquared, 1.0e-12), c_MostWeight) * GetLightMasking(cosine, alpha);
		// None counts for more than its part of all that is missing around: in place of the rest stands what the picture shows.
		weight *= min(1.0, mean / (c_LeastHits * max(GetReflectedLuminance(missing.Light) * weight, 1.0e-12)));
		light += float4(missing.Light, 1.0) * weight;
	}
	s_Light[groupIndex] = light;
	GroupMemoryBarrierWithGroupSync();

	if (groupIndex != 0u)
		return;
	if (all <= 0.01)
	{
		o_Fill[tile] = float4(0.0, 0.0, 0.0, -1.0);
		return;
	}
	float4 sum = float4(0.0);
	for (int index = 0; index < c_Around; index++)
		sum += s_Light[index];
	sum /= max(all, sum.a);
	o_Fill[tile] = float4(SanitizeHDR(sum.rgb), sum.a);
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
	float luminance = 0.0;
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
		if (HasLobeRays(roughness))
			position = GetFlatRayStart(pixel, roughness, plane);
		if (GetPlaneAgreement(center, texel.Plane.Normal, position, plane.Normal) <= c_SamePlane)
			continue;
		float ignored;
		float3 direction = UnpackReflectionRay(ray, ignored);
		float alpha = roughness * roughness;
		float weight = GetLightMasking(saturate(dot(plane.Normal, direction)), alpha);
		all += weight;
		alphas += weight * alpha;
		if (IsInPicture(position, plane, direction, traced.a))
			continue;
		float3 view = u_Frame.CameraForward.w > 0.5 ? float3(0.0, 0.0, 1.0) : -normalize(position);
		MissingRay missing;
		missing.Light = traced.rgb;
		missing.End = position + direction * traced.a;
		missing.Density = GetRayDensity(saturate(dot(plane.Normal, normalize(view + direction))), saturate(dot(plane.Normal, view)), alpha) / (traced.a * traced.a);
		o_Missing[tile * cells + int2(int(count) % cells, int(count) / cells)] = PackMissingRay(missing);
		luminance += GetReflectedLuminance(missing.Light) * weight;
		count++;
	}
	o_Tiles[tile] = uint4(count, PackHalf2x16(float2(all, alphas / max(all, 1.0e-6))), 0u, asuint(luminance));
}
#endif
