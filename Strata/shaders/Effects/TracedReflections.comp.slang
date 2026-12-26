#include "Include/RayHit.slang"
#include "Include/PlanarSurfaces.slang"
#include "Include/TracedReflections.slang"

// Traced reflections (RendererQualitySettings::Reflections Traced and TracedHigh; SceneRenderer::TraceReflections, in
// GPU.Reflections): a ray a pixel through the frame's ray tracing scene, from the prepass's depth and surface target, and the light
// of what it meets. Smooth surfaces send the mirror's ray, rough ones one of their lobe from every other pixel
// (Include/TracedReflections.slang). The same in every frame: no history, no random numbers by the frame. Writes rgb the light that
// came back (pre-exposed) and a the distance it came from (0: the pixel reflects nothing here, -1: its neighbors' rays serve it), and
// which way the ray went; Effects/ReflectionGather.comp makes the surface's lobe of its neighbors' rays.
//
// Effects/TracedReflectionsField.comp (ST_RAY_HIT_FIELD) lights the hits with global illumination's field, in frames that join it,
// and Effects/TracedReflectionsFieldNear.comp (ST_GI_FIELD_NEAR_PROBES with it) with its near probes too.

Texture2D<float4> u_Depth : register(t91, space3);
Texture2D<float4> u_Surface : register(t92, space3); // xy: octahedral view-space normal (normal-mapped), z: roughness, w: metallic
Texture2D<float4> u_Normals : register(t93, space3); // The triangles' view-space normals (octahedral)
StructuredBuffer<PlanarSurfaceBuffer> u_PlanarSurfaces : register(t94, space3);
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Traced : register(u0, space3);
[vk::image_format("r32ui")] RWTexture2D<uint> o_Rays : register(u1, space3); // PackReflectionRay
[[vk::push_constant]] ConstantBuffer<TracedReflectionParameters> u_Reflections;

static const float c_SkyDistance = 1000.0;
static const uint c_ReflectionMaskCandidates = 4u; // Alpha tests a ray at most: what is behind more leaves than that is hidden

float3 GetRelativePosition(int2 pixel, float depth)
{
	float4 relative = mul(u_Frame.InverseViewProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), depth, 1.0));
	return relative.xyz / relative.w;
}

// Whether a pixel sends a ray. One that does not says why (o_Traced's a).
bool SendsRay(int2 pixel, out float depth, out float4 surface)
{
	depth = 0.0;
	surface = float4(0.0);
	if (any(pixel >= int2(u_Frame.ViewportSize.xy)))
		return false;
	depth = u_Depth.Load(int3(pixel, 0)).r;
	surface = u_Surface.Load(int3(pixel, 0));
	bool reflects = depth > 0.0 && surface.w >= 0.0 && GetTracedShare(surface.z, u_Reflections) > 0.0;
	if (reflects && u_Frame.ReflectionParams.x > 1.0)
	{
		float3 geometricNormal = normalize(mul((float3x3)(u_Frame.InverseView), OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg)));
		reflects = GetPlanesLeave(u_PlanarSurfaces[0], GetRelativePosition(pixel, depth), geometricNormal, GetMaterialRoughness(surface)) > 0.0;
	}
	bool sends = reflects && (SendsLobeRay(pixel) || !HasLobeRays(surface.z));
	if (!sends)
		o_Traced[pixel] = float4(0.0, 0.0, 0.0, reflects ? -1.0 : 0.0);
	return sends;
}

// A thread takes two pixels side by side: of rough ones only one sends a ray, so that no thread waits idle for the others' rays.
[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	int2 pixels[2];
	float depths[2];
	float4 surfaces[2];
	uint count = 0u;
	[unroll]
	for (uint side = 0u; side < 2u; side++)
	{
		int2 pixel = int2(int(dispatchID.x * 2u + side), int(dispatchID.y));
		float depth;
		float4 surface;
		if (SendsRay(pixel, depth, surface))
		{
			pixels[count] = pixel;
			depths[count] = depth;
			surfaces[count] = surface;
			count++;
		}
	}
	float3x3 toWorld = (float3x3)(u_Frame.InverseView);
	bool orthographic = u_Frame.CameraForward.w > 0.5;
	float pixelSize = 2.0 / (abs(u_Frame.Projection[1][1]) * u_Frame.ViewportSize.y); // At a distance of one meter; at any without perspective
	[loop]
	for (uint index = 0u; index < count; index++)
	{
		int2 pixel = pixels[index];
		float3 position = GetRelativePosition(pixel, depths[index]);
		float3 normal = OctahedralDecode(surfaces[index].xy);
		float3 geometricNormal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);
		float3 relativeGeometric = normalize(mul(toWorld, geometricNormal));
		float3 view = normalize(mul(transpose(toWorld), GetViewVector(position)));
		float roughness = max(surfaces[index].z, c_MinReflectionRoughness);
		float distance = length(position);
		float alpha = roughness * roughness;
		// The drawn surface lies as far beside the one rays meet as the depth's rounding, the pixel's size and the level of detail allow.
		float pixelWidth = orthographic ? pixelSize : distance * pixelSize;
		float offset = distance * 4.0e-6 + pixelWidth + u_RayScene.Reach.y;
		RayCone cone = MakeRayCone(pixelWidth, (orthographic ? 0.0 : pixelSize) + 0.5 * alpha);
		float rayAlpha = GetRayAlpha(roughness);
		float3 halfVector = GetReflectionHalfVector(GetReflectionSample(HasLobeRays(roughness) ? ToRayCell(pixel) : pixel), normal, view, rayAlpha);
		float3 viewDirection = GetReflectionDirection(halfVector, view, geometricNormal);
		float3 direction = normalize(mul(toWorld, viewDirection));
		RayHit hit = TraceClosest(OffsetRayOrigin(position, relativeGeometric, offset, direction), direction, 0.0, u_Reflections.Reach, cone, ST_RAY_SOLID,
			ST_RAY_CULL_BACK_FACES, c_ReflectionMaskCandidates);
		float3 light;
		float reached = c_SkyDistance;
		if (hit.Hit)
		{
			HitSurface met = GetHitSurface(hit, direction, cone);
			reached = max(hit.Distance, 1.0e-3);
			// The hit's highlights as wide as the surface's own lobe shows them: a glint that one ray of many meets would be a flake.
			float hitAlpha = met.Roughness * met.Roughness;
			met.Roughness = min(sqrt(sqrt(hitAlpha * hitAlpha + alpha * alpha)), 1.0);
			// A light's own face sends nothing: the light's highlight is its reflection already.
			light = (met.InstanceFlags & ST_INSTANCE_LIGHT_SURFACE) != 0u ? float3(0.0)
				: ShadeHit(met, MakeHitLighting(u_Reflections.LightFlags, u_Reflections.MaxLamps, u_Reflections.ShadowedLamps));
		}
		else
			light = GetSkyRadiance(direction, 0.0);
		o_Traced[pixel] = float4(SanitizeHDR(light * u_Frame.TemporalParams.y), reached);
		o_Rays[pixel] = PackReflectionRay(viewDirection, rayAlpha > 0.0 ? GetLobeShare(saturate(dot(normal, halfVector)), rayAlpha) : 1.0);
	}
}
