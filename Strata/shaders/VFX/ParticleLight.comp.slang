#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/PBR.slang"
#include "Include/Shadows.slang"
#define ST_LOCAL_SHADOW_SAMPLING
#include "Include/LocalShadows.slang"
#include "Include/Clusters.slang"
#include "Include/Fog.slang"
#include "Include/AerialPerspective.slang"
#define ST_REFLECTION_PROBE_SAMPLING
#include "Include/ReflectionProbes.slang"
// The rect lights' faces (u_LightShapes), which the scene set always binds.
#define ST_AREA_LIGHT_SHADING
#include "Include/AreaLights.slang"
#include "Include/GIField.slang"
#include "Include/ParticleLighting.slang"

// The particles' lighting per view (VFX/ParticleRenderer.cpp, in GPU.Effects, after the compaction): one thread per drawn
// particle writes its ParticleLighting. Every particle gets the fog between it and the camera (aerial perspective, then the
// height fog over it, as Scene/Forward.frag fogs surfaces), evaluated once at its center: both are linear in the color, so
// fog(c) = c * (fog(1) - fog(0)) + fog(0). Lit particles also get the ambient cube (the reflection probes' and the sky's
// irradiance, or the constant ambient, joined with global illumination's field as the forward pass joins it where the frame
// has one, times the emitter's AmbientScale; and the point, spot and rect lights of the cluster at its center, each with its
// shadow) and the sun's visibility toward the quad's corners, inside what is seen of it and never farther than
// c_SunSampleReach from its center (SampleDirectionalShadow with the normal toward the sun). A rect light counts as a point at
// its center whose intensity is its luminance times its area, toward the side its face lights.
// The field is read at cascade 0's probes (Include/GIField.slang without the near probes: one value per particle, not per
// pixel); in frames without it the branch is never taken and the light is today's.

#define ST_PARTICLE_LIGHT_GROUP 64u

StructuredBuffer<uint> u_Items : register(t79, space2);
StructuredBuffer<uint> u_DrawArguments : register(t82, space2); // Compact.comp's: [1] the drawn particles
RWStructuredBuffer<ParticleLighting> u_LightingOut : register(u5, space2);

static const float3 c_CubeFaces[6] = { float3(1.0, 0.0, 0.0), float3(-1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0), float3(0.0, -1.0, 0.0),
	float3(0.0, 0.0, 1.0), float3(0.0, 0.0, -1.0) };

float3 ApplyParticleFog(float3 color, float3 relativePosition, float2 pixel)
{
	if (u_Frame.FogParams.z > 0.0)
		color = ApplyAerialPerspective(color, relativePosition, pixel);
	if (u_Frame.FogParams.x > 0.0)
		color = ApplyHeightFog(color, relativePosition);
	return color;
}

// A camera-relative point's pixel (framebuffer coordinates), held inside the viewport.
float2 GetPixel(float3 relativePosition)
{
	float4 clip = mul(u_Frame.UnjitteredViewProjection, float4(relativePosition, 1.0));
	float2 ndc = clip.xy / max(abs(clip.w), 1e-6) * (clip.w < 0.0 ? -1.0 : 1.0);
	float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
	return clamp(uv, 0.0, 1.0) * (u_Frame.ViewportSize.xy - 1.0) + 0.5;
}

float GetViewDepth(float3 relativePosition)
{
	return -mul(u_Frame.View, float4(relativePosition, 1.0)).z;
}

// The farthest from a particle's center (meters) the sun's visibility is sampled along each of its axes, and the share of the
// half axis inside which it is: the soft dot's coverage falls below a quarter at 0.7 of it.
static const float c_SunSampleReach = 0.35;
static const float c_SunSampleShare = 0.5;

// The offset along a quad's half axis at which the sun's visibility is sampled.
float3 GetSunSampleOffset(float3 halfAxis)
{
	float halfLength = length(halfAxis);
	return halfLength > 1e-6 ? halfAxis * (min(halfLength * c_SunSampleShare, c_SunSampleReach) / halfLength) : float3(0.0);
}

[numthreads(ST_PARTICLE_LIGHT_GROUP, 1, 1)]
void main(uint3 dispatchID : SV_DispatchThreadID)
{
	uint item = dispatchID.x;
	if (item >= u_DrawArguments[1])
		return;
	uint slot = u_Items[item];
	Particle particle = u_Particles[slot];
	ParticleEmitter emitter = u_ParticleEmitters[particle.Emitter & ST_PARTICLE_EMITTER_MASK];
	ParticleEmitterParams params = u_ParticleParams[emitter.Params];
	ParticleQuad quad = BuildParticleQuad(particle, emitter, params);

	ParticleLightingValues values;
	for (uint face = 0u; face < 6u; face++)
		values.Ambient[face] = float3(0.0);
	values.Sun = float4(1.0);

	float2 pixel = GetPixel(quad.Center);
	float3 fogged = ApplyParticleFog(float3(0.0), quad.Center, pixel);
	values.Inscattering = fogged;
	values.Transmittance = max(ApplyParticleFog(float3(1.0), quad.Center, pixel) - fogged, 0.0);

	if (params.Renderer.Lighting == ST_PARTICLE_LIT)
	{
		// Image light: the probes' irradiance where they reach, the sky's (or the constant ambient's) share of the rest.
		bool environment = u_Frame.EnvironmentParams.w > 0.0;
		bool field = u_Frame.ReflectionParams.y > 0.0;
		float3 toCamera = normalize(-quad.Center);
		for (uint face = 0u; face < 6u; face++)
		{
			float3 normal = c_CubeFaces[face];
			ProbeLight probes = EvaluateReflectionProbes(quad.Center, normal, normal, 1.0);
			float3 sky = environment ? u_IrradianceMap.SampleLevel(u_LinearClampSampler, RotateEnvironmentDirection(normal), 0.0).rgb * u_Frame.EnvironmentParams.x
				: u_Frame.AmbientColor.rgb;
			float3 ambient = probes.Irradiance + sky * (1.0 - probes.Weight);
			if (field)
			{
				// Inside the field its irradiance replaces today's over the field's fade, as surfaces take it (Scene/Forward.frag).
				float openShare;
				float4 gathered = SampleIrradianceField(u_Samplers[0], quad.Center, normal, normal, toCamera, false, openShare);
				ambient = ambient * (1.0 - gathered.a) + gathered.rgb * (u_Frame.ReflectionParams.z / ST_GI_RADIANCE_SCALE) * gathered.a;
			}
			values.Ambient[face] = ambient * params.Renderer.AmbientScale;
		}

		// The lights of the cluster at the particle's center (as the forward pass walks them), each from its direction.
		float viewDepth = GetViewDepth(quad.Center);
		if (u_Frame.LightCounts.x > 0u)
		{
			uint clusterBase = GetClusterIndex(pixel, viewDepth) * GetClusterStride();
			uint clusterLights = min(u_ClusterLights[clusterBase], u_Frame.ClusterGrid.w);
			for (uint index = 0u; index < clusterLights; index++)
			{
				LightData light = u_Lights[u_ClusterLights[clusterBase + 1u + index]];
				float3 toLight = light.PositionRange.xyz - quad.Center;
				float distanceSquared = dot(toLight, toLight);
				float range = light.PositionRange.w;
				if (distanceSquared >= range * range || distanceSquared <= 0.0)
					continue;
				float attenuation = DistanceAttenuation(distanceSquared, light.Color.w);
				if (uint(light.DirectionType.w) == ST_LIGHT_SPOT)
					attenuation *= SpotAttenuation(-toLight, light.DirectionType.xyz, light.SpotAngles.x, light.SpotAngles.y);
				if (attenuation <= 0.0)
					continue;
				float3 lightDirection = toLight * rsqrt(distanceSquared);
				if (uint(light.DirectionType.w) == ST_LIGHT_RECT)
				{
					// LightData.Color of a rect light is its luminance: its intensity toward the particle is that times its area
					// and the cosine at its face, which lights one side (Include/AreaLights.slang's LightShape).
					LightShape shape = u_LightShapes[u_ClusterLights[clusterBase + 1u + index]];
					float facing = dot(light.DirectionType.xyz, -lightDirection);
					attenuation *= shape.Parameters.y * (shape.Parameters.x > 0.5 ? abs(facing) : max(facing, 0.0));
					if (attenuation <= 0.0)
						continue;
				}
				uint shadowSlot = uint(light.SpotAngles.z + 0.5);
				if (shadowSlot > 0u && uint(light.DirectionType.w) < ST_LIGHT_RECT)
					attenuation *= SampleLocalShadow(shadowSlot - 1u, quad.Center, lightDirection, pixel);
				AddToAmbientCube(values, lightDirection, light.Color.rgb * (attenuation / PI));
			}
		}

		// The sun's visibility toward the corners, which the pixel shader interpolates across the quad. Sampled inside what is
		// seen of the particle (a soft dot or a puff covers the inner half of its quad), at most c_SunSampleReach from its
		// center: the corners of a large quad reach through walls and roofs, and smoke in a closed room would take the sun.
		if (u_Frame.DirectionalLightDirection.w > 0.0 && u_Frame.ShadowParams.w > 0.0)
		{
			float3 toSun = -u_Frame.DirectionalLightDirection.xyz;
			float3 reachX = GetSunSampleOffset(quad.AxisX);
			float3 reachY = GetSunSampleOffset(quad.AxisY);
			float4 visibility;
			for (uint corner = 0u; corner < 4u; corner++)
			{
				float2 sign = float2((corner & 1u) != 0u ? 1.0 : -1.0, (corner & 2u) != 0u ? 1.0 : -1.0);
				float3 position = quad.Center + reachX * sign.x + reachY * sign.y;
				visibility[corner] = SampleDirectionalShadow(position, toSun, GetViewDepth(position), GetPixel(position));
			}
			values.Sun = visibility;
		}
	}
	u_LightingOut[item] = PackParticleLighting(values);
}
