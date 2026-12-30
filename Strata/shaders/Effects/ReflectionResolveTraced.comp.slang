#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/TracedReflections.slang"

// The resolve of traced reflections (SceneRenderer::TraceReflections), after Effects/ReflectionGather.comp: per pixel the 5x5 pixels around
// it under the kernel, the lobe's weight and the plane and normal weights of Effects/ReflectionResolve.comp, which says why they are what
// they are. Any 4x4 pixels hold the gather's sixteen patterns once, and the kernel gives each the same weight.
//
// Reads GatheredReflections, whose light and weights it adds up before it divides: what one pattern's places missed another's found. Writes
// rgb the light and a how many pixels wide the lobe is. Pixels that no ray serves (a planar reflection's, too rough ones) do not count, so
// the light keeps its strength beside them. Bright light is held back in the average (HoldBrightBack), below a knee of its
// surroundings', and given back; what is written is held back again, for Effects/ReflectionSpread.comp. Not the mirror's picture's, which
// is even already. Where a face has pixels of both kinds (Effects/ReflectionRays.comp, c_PictureFrom) each kind is averaged by itself and both
// are mixed by how many pixels are of each, so that a pixel more of one changes the light by no more than its part.

Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Surface : register(t23); // xy: octahedral view-space normal (normal-mapped), z: roughness
Texture2D<uint4> u_Gathered : register(t25);
Texture2D<float4> u_Normals : register(t26); // The triangles' view-space normals (octahedral)
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Resolved : register(u0);

static const int c_Group = 8;
static const int c_Tile = c_Group + 4;
static const float c_Kernel[5] = { 0.5, 1.0, 1.0, 1.0, 0.5 };
static const float c_PlaneSharpness = 50.0; // As ReflectionResolve.comp's, and the next
static const float c_NormalPower = 8.0;
// The knee of the light held back lies this many times over what most of the pixels show (their harmonic mean), as the gather's over what its rays
// brought: a pixel whose few rays met a window in one of temporal anti-aliasing's frames would else light a patch around it.
static const float c_KneeOverSurroundings = 8.0;
static const float c_LowestKnee = 0.25;

// Which kinds of light are in a tile. Mostly it is one, and the time went to asking each of 25 pixels.
static const uint c_PictureKind = 1u;
static const uint c_HeldKind = 2u;
groupshared uint s_Kinds;

groupshared float4 s_Gathered[c_Tile * c_Tile];        // rgb: the light times its weight, a: how many pixels wide the lobe is
groupshared float s_Weight[c_Tile * c_Tile];
groupshared float4 s_DirectionAlpha[c_Tile * c_Tile];  // xyz: the view-space mirror direction, w: alpha^2 (0: the pixel serves none)
groupshared uint4 s_PositionNormal[c_Tile * c_Tile];   // xyz: the view-space position, w: the triangle's normal (PackNormal)

uint PackNormal(float2 octahedral)
{
	uint2 packed = uint2(clamp(octahedral * 0.5 + 0.5, 0.0, 1.0) * 65535.0 + 0.5);
	return packed.x | (packed.y << 16);
}

float3 UnpackNormal(uint packed)
{
	return OctahedralDecode(float2(float(packed & 65535u), float(packed >> 16)) / 65535.0 * 2.0 - 1.0);
}

float3 GetViewPosition(int2 pixel)
{
	float4 position = mul(u_Frame.InverseProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), max(u_Depth.Load(int3(pixel, 0)).r, 1.0e-7), 1.0));
	return position.xyz / position.w;
}

// c_ReflectionKnee where most pixels around the center are bright, less where they are dark: of those whose light is held back.
float GetKneeAround(int2 center)
{
	float inverse = 0.0;
	float weights = 0.0;
	for (int y = -2; y <= 2; y++)
	{
		for (int x = -2; x <= 2; x++)
		{
			int index = (center.y + y) * c_Tile + center.x + x;
			if (s_Gathered[index].a <= 0.0 || IsPictureWidth(s_Gathered[index].a))
				continue;
			float weight = max(s_Weight[index], 1.0e-4);
			inverse += weight / (GetReflectedLuminance(s_Gathered[index].rgb) / weight + 0.001);
			weights += weight;
		}
	}
	return clamp(c_KneeOverSurroundings * weights / max(inverse, 1.0e-6), c_LowestKnee, c_ReflectionKnee);
}

[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID, uint3 localID : SV_GroupThreadID, uint3 groupID : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
	int2 size = int2(u_Frame.ViewportSize.xy);
	int2 tileOrigin = int2(groupID.xy) * c_Group - 2;
	bool orthographic = u_Frame.CameraForward.w > 0.5;
	if (groupIndex == 0u)
		s_Kinds = 0u;
	GroupMemoryBarrierWithGroupSync();
	uint found = 0u;
	for (uint index = groupIndex; index < uint(c_Tile * c_Tile); index += uint(c_Group * c_Group))
	{
		int2 at = clamp(tileOrigin + int2(int(index) % c_Tile, int(index) / c_Tile), int2(0), size - 1);
		GatheredReflection gathered = UnpackGatheredReflection(u_Gathered.Load(int3(at, 0)));
		s_Gathered[index] = float4(gathered.Light, gathered.Width);
		s_Weight[index] = gathered.Weight;
		s_DirectionAlpha[index] = float4(0.0);
		s_PositionNormal[index] = uint4(0u);
		if (gathered.Width <= 0.0)
			continue;
		found |= IsPictureWidth(gathered.Width) ? c_PictureKind : c_HeldKind;
		float4 surface = u_Surface.Load(int3(at, 0));
		float roughness = max(surface.z, c_MinReflectionRoughness);
		float alpha = roughness * roughness;
		float3 position = GetViewPosition(at);
		s_DirectionAlpha[index] = float4(reflect(orthographic ? float3(0.0, 0.0, -1.0) : normalize(position), OctahedralDecode(surface.xy)), alpha * alpha);
		s_PositionNormal[index] = uint4(asuint(position), PackNormal(u_Normals.Load(int3(at, 0)).rg));
	}
	InterlockedOr(s_Kinds, found);
	GroupMemoryBarrierWithGroupSync();

	int2 pixel = int2(dispatchID.xy);
	if (any(pixel >= size))
		return;
	int2 center = int2(localID.xy) + 2;
	int middle = center.y * c_Tile + center.x;
	if (s_Gathered[middle].a == 0.0)
	{
		o_Resolved[pixel] = float4(0.0);
		return;
	}
	float4 surface = u_Surface.Load(int3(pixel, 0));
	float3 normal = OctahedralDecode(surface.xy);
	float roughness = max(surface.z, c_MinReflectionRoughness);
	float alpha2 = roughness * roughness * roughness * roughness;
	float3 position = GetViewPosition(pixel);
	float3 geometricNormal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);
	float3 view = orthographic ? float3(0.0, 0.0, 1.0) : -normalize(position);
	float3 even = float3(0.0); // The picture's pixels: their light, their weights and how much they count
	float evenLit = 0.0;
	float evenPart = 0.0;
	float3 held = float3(0.0); // The others'
	float heldLit = 0.0;
	float heldPart = 0.0;
	float width = 0.0;
	uint kinds = s_Kinds;
	float knee = (kinds & c_HeldKind) != 0u ? GetKneeAround(center) : c_ReflectionKnee;
	for (int y = -2; y <= 2; y++)
	{
		for (int x = -2; x <= 2; x++)
		{
			int index = (center.y + y) * c_Tile + center.x + x;
			float4 directionAlpha = s_DirectionAlpha[index];
			if (directionAlpha.w <= 0.0)
				continue;
			float4 gathered = s_Gathered[index];
			bool picture = kinds == c_PictureKind || (kinds != c_HeldKind && IsPictureWidth(gathered.a));
			uint4 positionNormal = s_PositionNormal[index];
			float nDotH = max(dot(normal, normalize(view + directionAlpha.xyz)), 0.0);
			float denominator = nDotH * nDotH * (alpha2 - 1.0) + 1.0;
			float weight = c_Kernel[x + 2] * c_Kernel[y + 2] * min(directionAlpha.w * alpha2 / max(denominator * denominator, 1.0e-12), 1.0);
			weight *= exp(-c_PlaneSharpness * abs(dot(asfloat(positionNormal.xyz) - position, geometricNormal)) / max(-position.z, 1.0e-4));
			weight *= pow(max(dot(UnpackNormal(positionNormal.w), geometricNormal), 0.0), c_NormalPower);
			if (index == middle)
				weight = 1.0;
			if (picture)
			{
				even += gathered.rgb * weight;
				evenLit += s_Weight[index] * weight;
				evenPart += weight;
				width += (gathered.a - c_PictureWidth) * weight;
				continue;
			}
			held += HoldBrightBack(gathered.rgb, knee * max(s_Weight[index], 1.0e-4)) * weight;
			heldLit += s_Weight[index] * weight;
			heldPart += weight;
			width += gathered.a * weight;
		}
	}
	evenPart = evenLit > 1.0e-7 ? evenPart : 0.0;
	if (evenPart + heldLit <= 1.0e-7)
	{
		o_Resolved[pixel] = float4(0.0);
		return;
	}
	float3 light = heldLit > 0.0 ? GiveBrightBack(held / heldLit, knee) * heldLit : float3(0.0);
	light = (light + (evenPart > 0.0 ? even * (evenPart / evenLit) : float3(0.0))) / (evenPart + heldLit);
	bool holds = heldPart > evenPart;
	width /= evenPart + heldPart;
	o_Resolved[pixel] = float4(SanitizeHDR(holds ? HoldBrightBack(light, c_ReflectionKnee) : light), holds ? max(width, 1.0e-3) : c_PictureWidth + width);
}
