#define ST_RAY_HIT_RIPPLES 1.0
#include "Include/RayHit.slang"
#include "Include/TracedReflections.slang"

// Traced reflections (RendererQualitySettings::Reflections Traced and TracedHigh; SceneRenderer::TraceReflections, in
// GPU.Reflections): the rays that Effects/ReflectionRays.comp chose, at most one a pixel, through the frame's ray tracing scene, and the
// light of what they meet. Writes over what that pass left: rgb the light that came back (pre-exposed) and a the distance it came from,
// for Effects/ReflectionPicture.comp, ReflectionFill.comp and ReflectionGather.comp.
//
// Effects/TracedReflectionsField.comp (ST_RAY_HIT_FIELD) lights the hits with global illumination's field, in frames that join it,
// and Effects/TracedReflectionsFieldNear.comp (ST_GI_FIELD_NEAR_PROBES with it) with its near probes too.

Texture2D<float4> u_Depth : register(t91, space3);
Texture2D<float4> u_Surface : register(t92, space3); // xy: octahedral view-space normal (normal-mapped), z: roughness
Texture2D<float4> u_Normals : register(t93, space3); // The triangles' view-space normals (octahedral)
Texture2D<uint> u_Rays : register(t94, space3);      // PackReflectionRay
[vk::image_format("rgba16f")] RWTexture2D<float4> o_Traced : register(u0, space3);
[[vk::push_constant]] ConstantBuffer<TracedReflectionParameters> u_Reflections;

static const uint c_ReflectionMaskCandidates = 4u; // Alpha tests a ray at most: what is behind more leaves than that is hidden

// A thread takes 2x2 pixels, of which rough ones send one or two rays, so that no thread waits idle for the others' rays.
[numthreads(8, 8, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	uint sending = 0u; // A bit per pixel that sends a ray
	[unroll]
	for (uint corner = 0u; corner < 4u; corner++)
	{
		int2 pixel = int2(dispatchID.xy) * 2 + int2(corner & 1u, corner >> 1);
		if (all(pixel < int2(u_Frame.ViewportSize.xy)) && o_Traced[pixel].a > 0.0)
			sending |= 1u << corner;
	}
	float3x3 toWorld = (float3x3)(u_Frame.InverseView);
	bool orthographic = u_Frame.CameraForward.w > 0.5;
	float pixelSize = 2.0 / (abs(u_Frame.Projection[1][1]) * u_Frame.ViewportSize.y); // At a distance of one meter; at any without perspective
	[loop]
	while (sending != 0u)
	{
		uint corner = firstbitlow(sending);
		sending &= sending - 1u;
		int2 pixel = int2(dispatchID.xy) * 2 + int2(corner & 1u, corner >> 1);
		float4 relative = mul(u_Frame.InverseViewProjection, float4(UVToNDC((float2(pixel) + 0.5) * u_Frame.ViewportSize.zw), u_Depth.Load(int3(pixel, 0)).r, 1.0));
		float3 position = relative.xyz / relative.w;
		float3 shift = o_Traced[pixel].rgb;
		float4 surface = u_Surface.Load(int3(pixel, 0));
		float3 geometricNormal = OctahedralDecode(u_Normals.Load(int3(pixel, 0)).rg);
		float roughness = max(surface.z, c_MinReflectionRoughness);
		uint ray = u_Rays.Load(int3(pixel, 0));
		float density;
		float3 viewDirection = UnpackReflectionRay(ray, density);
		if (IsMirrorRay(ray)) // Written too coarsely for a sharp picture
		{
			bool lobe = HasLobeRays(roughness);
			float3 view = normalize(mul(transpose(toWorld), GetViewVector(lobe ? position + shift : position)));
			viewDirection = GetReflectionDirection(lobe ? geometricNormal : OctahedralDecode(surface.xy), view, geometricNormal);
		}
		float3 direction = normalize(mul(toWorld, viewDirection));
		geometricNormal = normalize(mul(toWorld, geometricNormal));
		float alpha = roughness * roughness;
		float distance = length(position);
		float pixelWidth = orthographic ? pixelSize : distance * pixelSize;
		float offset = GetRayStartOffset(distance, pixelWidth, u_RayScene.Reach.y);
		position += shift;
		RayCone cone = MakeRayCone(pixelWidth, (orthographic ? 0.0 : pixelSize) + 0.5 * alpha);
		RayHit hit = TraceClosest(OffsetRayOrigin(position, geometricNormal, offset, direction), direction, 0.0, u_Reflections.Reach, cone, ST_RAY_SOLID,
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
	}
}
