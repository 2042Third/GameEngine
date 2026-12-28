#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/PlanarSurfaces.slang"
#include "Include/ReflectionPicture.slang"
#include "Include/TracedReflections.slang"

// Which rays the traced reflections send (SceneRenderer::TraceReflections, before Effects/TracedReflections.comp), from the prepass's depth and
// surface target. Flat surfaces send the mirror's ray, whatever their roughness: a picture without noise, which the gather blurs by the
// lobe, and a few of the lobe's, which find what that picture does not hold. Curved ones, and smooth ones with bumps, whose rays make no
// picture, send the mirror's where they are smooth, else one of their lobe from every other pixel (Include/TracedReflections.slang). The
// same in every frame: no history, no random numbers by the frame.
//
// A pass of its own, so that the one that traces holds little while its rays are under way.
//
// Writes which way a pixel's ray goes and how densely such rays are drawn (PackReflectionRay), and in the texture that the trace fills with
// light a: 1 for a ray, with rgb how far from the pixel's place it starts (along the world's axes, meters), 0 where the pixel reflects
// nothing here, -1 where its neighbors' rays serve it and c_ServedByPicture where the picture does.

Texture2D<float4> u_Depth : register(t22);
Texture2D<float4> u_Surface : register(t23); // xy: octahedral view-space normal (normal-mapped), z: roughness, w: metallic
Texture2D<float4> u_Normals : register(t26); // The triangles' view-space normals (octahedral)
StructuredBuffer<PlanarSurfaceBuffer> u_PlanarSurfaces : register(t27);
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Traced : register(u0);
[vk::image_format("r32ui")] RWTexture2D<uint> o_Rays : register(u1);
[[vk::push_constant]] ConstantBuffer<TracedReflectionParameters> u_Reflections;

float3 GetRelativePosition(int2 pixel, float depth)
{
	float4 relative = mul(u_Frame.InverseViewProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	return relative.xyz / relative.w;
}

float3 GetViewPosition(int2 pixel, float depth)
{
	float4 position = mul(u_Frame.InverseProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	return position.xyz / position.w;
}

// Whether a smooth surface's normal map turns its mirror's ray by more than its lobe hides (stored normals are half floats).
bool IsBent(float4 surface, float3 normal)
{
	float roughness = max(surface.z, c_MinReflectionRoughness);
	return !HasLobeRays(roughness) && length(OctahedralDecode(surface.xy) - normal) > 0.002 + 0.1 * roughness * roughness;
}

// Whether a flat surface reaches far enough across the view, both ways, for its mirror rays to make a picture worth reading: a crate's board
// or a door's panel mirrors a few pixels of the room, so nearly all of its light would come from the few rays that look for what the picture
// misses, and one of them that meets a window or not would show as a patch that jumps. Such things send rays as curved ones do.
bool IsWideAround(int2 pixel, float depth, float3 normal, float scale)
{
	static const int2 c_Ways[2] = { int2(96, 32), int2(-32, 96) };
	static const float c_Reaches[4] = { 1.0, -1.0, 0.6, -0.6 };
	float3 position = GetViewPosition(pixel, depth);
	for (uint way = 0u; way < 2u; way++)
	{
		bool reaches = false;
		for (uint index = 0u; index < 4u && !reaches; index++)
		{
			int2 other = pixel + int2(round(float2(c_Ways[way]) * (scale * c_Reaches[index])));
			if (any(other < 0) || any(other >= int2(u_Frame.ViewportSize.xy)))
			{
				reaches = true; // Past the view's edge nobody knows
				break;
			}
			float otherDepth = u_Depth.Load(int3(other, 0)).r;
			if (otherDepth <= 0.0 || length(normal - OctahedralDecode(u_Normals.Load(int3(other, 0)).rg)) > 0.02)
				continue;
			float3 between = GetViewPosition(other, otherDepth) - position;
			reaches = abs(dot(between, normal)) < 0.02 * length(between);
		}
		if (!reaches)
			return false;
	}
	return true;
}

// Whether the surface goes on flat around a pixel: its mirror rays then make a picture without a grain, which the gather blurs. It may end
// or break at one side of the pixel, as a ramp does at a floor: only a surface that turns at both sides bends through it.
bool IsFlatAround(int2 pixel, float depth)
{
	static const int2 c_Around[4] = { int2(9, 3), int2(-9, -3), int2(-3, 9), int2(3, -9) }; // Opposite ones side by side
	float3 normal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);
	float4 surface = u_Surface.Load(int3(pixel, 0));
	if (IsBent(surface, normal))
		return false;
	float scale = max(u_Frame.ViewportSize.y / 1080.0, 0.25);
	bool goesOn = false;
	bool turns = false;
	for (uint index = 0u; index < 4u; index++)
	{
		if (index == 2u)
		{
			if (turns && !goesOn)
				return false;
			goesOn = false;
			turns = false;
		}
		int2 other = pixel + int2(round(float2(c_Around[index]) * scale));
		if (any(other < 0) || any(other >= int2(u_Frame.ViewportSize.xy)))
			continue;
		float3 otherNormal = OctahedralDecode(u_Normals.Load(int3(other, 0)).rg);
		float turn = length(normal - otherNormal);
		if (turn > 0.7)
			continue;
		float otherDepth = u_Depth.Load(int3(other, 0)).r;
		if (otherDepth <= 0.0)
			continue;
		// Turned a little and not far off its plane: the same surface, bent. Another one is no matter.
		float3 between = GetViewPosition(other, otherDepth) - GetViewPosition(pixel, depth);
		if (abs(dot(between, normal)) >= 0.5 * length(between))
			continue;
		if (turn >= 0.008)
			turns = true;
		else if (IsBent(u_Surface.Load(int3(other, 0)), otherNormal))
			return false;
		else
			goesOn = true;
	}
	return (goesOn || !turns) && (!HasLobeRays(surface.z) || IsWideAround(pixel, depth, normal, scale));
}

// How far a ray's start is moved off the thing that the surface ends at (view space). The ray tracing scene's levels of detail lie a little off
// what is drawn: a floor's pixel at a wall's foot may be inside the wall there, and its ray would leave through the wall's back.
float3 GetFootOffset(int2 pixel, float3 position, float3 direction, float offset, float pixelWidth)
{
	// The way into the wall leads over its pixels, as many away as the offset covers.
	float4 from = mul(u_Frame.Projection, float4(position, 1.0));
	float4 to = mul(u_Frame.Projection, float4(position + direction * pixelWidth, 1.0));
	if (from.w <= 0.0 || to.w <= 0.0)
		return float3(0.0);
	float2 toward = (NDCToUV(to.xy / to.w) - NDCToUV(from.xy / from.w)) * u_Frame.ViewportSize.xy;
	float across = min(offset / pixelWidth + 1.0, 12.0);
	int2 beside = pixel + int2(round(toward * (across / max(length(toward), 1.0e-4))));
	if (any(beside < 0) || any(beside >= int2(u_Frame.ViewportSize.xy)))
		return float3(0.0);
	float depth = u_Depth.Load(int3(beside, 0)).r;
	float3 normal = OctahedralDecode(u_Normals.Load(int3(beside, 0)).rg);
	if (depth <= 0.0 || dot(direction, normal) >= 0.0)
		return float3(0.0);
	float away = dot(position - GetViewPosition(beside, depth), normal);
	return away > -offset && away < 2.0 * offset ? normal * offset : float3(0.0);
}

// Whether planar reflections serve a pixel whole (Include/PlanarSurfaces.slang). Flat ones send the picture's rays all the same:
// it goes on there for the surface beside them, whose lobe reaches that far.
bool IsCovered(int2 pixel, float depth, float4 surface)
{
	if (u_Frame.ReflectionParams.x <= 1.0)
		return false;
	float3 geometricNormal = normalize(mul((float3x3)(u_Frame.InverseView), OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg)));
	return GetPlanesLeave(u_PlanarSurfaces[0], GetRelativePosition(pixel, depth), geometricNormal, GetMaterialRoughness(surface)) <= 0.0;
}

bool SendsRay(int2 pixel, float roughness, bool flat, bool covered)
{
	bool sparse = HasSparsePicture(roughness);
	if (covered) // Only wide lobes beside it reach far in
		return !(sparse || HasFinePicture()) || all((pixel & 1) == 0) || (HasFillRays(roughness) && SendsFillRay(pixel));
	if (!HasLobeRays(roughness))
		return true;
	if (!flat)
		return SendsLobeRay(pixel);
	return !sparse || all((pixel & 1) == 0) || SendsFillRay(pixel);
}

// A thread takes 2x2 pixels, which mostly lie on one flat surface or none: the first one's flatness is that of the others on its plane.
[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	float3x3 toWorld = (float3x3)(u_Frame.InverseView);
	bool orthographic = u_Frame.CameraForward.w > 0.5;
	float pixelSize = 2.0 / (abs(u_Frame.Projection[1][1]) * u_Frame.ViewportSize.y); // At a distance of one meter; at any without perspective
	bool tested = false;
	bool testedFlat = false;
	float3 testedPosition = float3(0.0);
	float3 testedNormal = float3(0.0);
	for (uint corner = 0u; corner < 4u; corner++)
	{
		int2 pixel = int2(dispatchID.xy) * 2 + int2(corner & 1u, corner >> 1);
		if (any(pixel >= int2(u_Frame.ViewportSize.xy)))
			continue;
		float depth = u_Depth.Load(int3(pixel, 0)).r;
		float4 surface = u_Surface.Load(int3(pixel, 0));
		bool reflects = depth > 0.0 && surface.w >= 0.0 && GetTracedShare(surface.z, u_Reflections) > 0.0;
		bool covered = reflects && IsCovered(pixel, depth, surface);
		float roughness = max(surface.z, c_MinReflectionRoughness);
		if (!reflects || (covered && !SendsRay(pixel, roughness, true, true)))
		{
			o_Traced[pixel] = float4(0.0);
			continue;
		}
		float3 position = GetViewPosition(pixel, depth);
		float3 geometricNormal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);
		bool isTested = tested && dot(geometricNormal, testedNormal) > 0.99999 && GetPlaneAgreement(position, geometricNormal, testedPosition, testedNormal) > 0.9;
		bool flat = isTested ? testedFlat : IsFlatAround(pixel, depth);
		if (!tested)
		{
			tested = true;
			testedFlat = flat;
			testedPosition = position;
			testedNormal = geometricNormal;
		}
		if (covered && !flat)
		{
			o_Traced[pixel] = float4(0.0);
			continue;
		}
		bool lobe = HasLobeRays(roughness);
		if (!SendsRay(pixel, roughness, flat, covered))
		{
			o_Traced[pixel] = float4(0.0, 0.0, 0.0, flat ? c_ServedByPicture : -1.0);
			continue;
		}
		float3 start = position;
		if (flat && lobe)
		{
			PicturePlane plane;
			plane.Normal = geometricNormal;
			plane.Offset = dot(geometricNormal, position);
			start = GetFlatRayStart(pixel, roughness, plane);
		}
		float3 normal = OctahedralDecode(surface.xy);
		float3 view = orthographic ? float3(0.0, 0.0, 1.0) : -normalize(start);
		float alpha = roughness * roughness;
		float rayAlpha = flat ? 0.0 : GetRayAlpha(roughness);
		int2 cell = flat ? ToFillCell(pixel) : ToRayCell(pixel);
		if (flat && HasFillRays(roughness) && SendsFillRay(pixel))
		{
			// About the triangle's normal, as the tile that gathers them has no other: about the bumps' they would leave another way wherever
			// the camera moves, and on a rough wall what they find would boil. One that goes into the surface is not sent (GetLightMasking
			// counts it for nothing either).
			normal = geometricNormal;
			float3 leaving = reflect(-view, GetReflectionHalfVector(GetReflectionSample(cell), normal, view, alpha));
			if (dot(leaving, geometricNormal) > c_LowestReflection)
				rayAlpha = alpha;
			else if (lobe && HasSparsePicture(roughness))
			{
				o_Traced[pixel] = float4(0.0, 0.0, 0.0, covered ? 0.0 : c_ServedByPicture);
				continue;
			}
		}
		bool picture = flat && rayAlpha == 0.0;
		if (picture && lobe) // The picture is the smooth surface's: the gather bends its look into it by the bumps
			normal = geometricNormal;
		float3 halfVector = GetReflectionHalfVector(GetReflectionSample(cell), normal, view, rayAlpha);
		float3 direction = GetReflectionDirection(halfVector, view, geometricNormal);
		float distance = length(position);
		float pixelWidth = orthographic ? pixelSize : distance * pixelSize;
		start += GetFootOffset(pixel, position, direction, GetRayStartOffset(distance, pixelWidth, u_Reflections.LevelError), pixelWidth);
		o_Traced[pixel] = float4(mul(toWorld, start - position), 1.0);
		float density = 0.0;
		if (picture)
			density = covered ? c_CoveredDensity : 1.0;
		else if (flat)
			density = covered ? c_CoveredFillDensity : c_FillDensity;
		else if (rayAlpha > 0.0)
			density = min(GetLobeShare(saturate(dot(normal, halfVector)), rayAlpha), 0.97);
		o_Rays[pixel] = PackReflectionRay(direction, density);
	}
}
