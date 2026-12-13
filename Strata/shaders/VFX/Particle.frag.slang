#include "Include/Common.slang"

#include "Include/Exposure.slang"
#include "VFX/Particle.slang"

// The particles' pixels (VFX/Particle.slang), premultiplied: (color * a, a * (1 - blend)) over ONE, ONE_MINUS_SRC_ALPHA, so
// blend 0 is alpha blending and 1 additive. The texture's frame (or two, blended), its coverage faded against the scene's
// depth (soft particles); emission in nits times the color, texture and the instance's brightness; lit particles add their
// albedo under the ambient cube and the sun (Include/ParticleLighting.slang) along a normal from the quad (a sphere's by the
// curvature, or the normal map's). The fog of the particle's center dims its light and adds the in-scattered light in
// proportion to what it covers, so additive sparks add no fog of their own. Pre-exposed like every writer of the HDR target.
// The second target is the reactive mask (SceneEffect.h, maximum blend): the additive share of what a particle adds, by its
// exposed luminance, so temporal anti-aliasing shows sparks from the current frame instead of averaging them away.

// 1 / the pre-exposed luminance of added light at which a pixel is fully reactive: about an exposed luminance of 1, the
// pre-exposure running about two stops under the exposure (SceneRenderer::c_PreExposureHeadroomStops).
static const float c_ParticleReactiveScale = 4.0;

struct ParticleOutput
{
	float4 Color : SV_Target0;
	float Reactive : SV_Target1;
};

// The texel of a frame (a flipbook's cell: xy its origin, zw its size in the texture's coordinates) at `uv` across it, kept half a
// texel of the sampled level inside the cell: bilinear reads at a frame's edge never blend in the frame beside it, also at
// the small levels flipbooks stop at (TextureCooker's c_MinFlipbookCellTexels). The level is the sampler's own.
float4 SampleFrame(Texture2D<float4> texture, float4 frame, float2 uv)
{
	float2 coordinates = frame.xy + uv * frame.zw;
	float level = texture.CalculateLevelOfDetail(u_LinearClampSampler, coordinates);
	float2 size;
	texture.GetDimensions(size.x, size.y);
	float2 margin = min(0.5 * exp2(level) / size, 0.5 * frame.zw);
	return texture.SampleLevel(u_LinearClampSampler, clamp(coordinates, frame.xy + margin, frame.xy + frame.zw - margin), level);
}

float4 SampleTexture(uint slot, float4 frame, float2 uv, uint flags)
{
	float4 value = SampleFrame(u_Textures[NonUniformResourceIndex(slot)], frame, uv);
	// A one-channel texture is coverage of white (soft dots, puffs).
	return (flags & ST_PARTICLE_GRAYSCALE) != 0u ? float4(1.0, 1.0, 1.0, value.r) : value;
}

ParticleOutput main(ParticleVertex input)
{
	uint flags = input.Item.y;
	float4 texel;
	if ((flags & ST_PARTICLE_NO_TEXTURE) != 0u)
	{
		// No texture: a soft round dot.
		float2 offset = input.UV * 2.0 - 1.0;
		float falloff = saturate(1.0 - dot(offset, offset));
		texel = float4(1.0, 1.0, 1.0, falloff * falloff);
	}
	else
	{
		texel = SampleTexture(input.Item.z, input.FrameA, input.UV, flags);
		if (input.Parameters.x > 0.0)
			texel = lerp(texel, SampleTexture(input.Item.z, input.FrameB, input.UV, flags), input.Parameters.x);
	}

	// Sampled before the discard below, which would leave its derivatives undefined; blended between the frames as the color is,
	// so the shading does not step where the color blends.
	float2 normalXY = float2(0.0, 0.0);
	if (input.Albedo.w > 0.5 && (flags & ST_PARTICLE_NORMAL_MAP) != 0u)
	{
		Texture2D<float4> normalMap = u_Textures[NonUniformResourceIndex(input.Item.w)];
		normalXY = SampleFrame(normalMap, input.FrameA, input.UV).rg;
		if (input.Parameters.x > 0.0)
			normalXY = lerp(normalXY, SampleFrame(normalMap, input.FrameB, input.UV).rg, input.Parameters.x);
		normalXY = normalXY * 2.0 - 1.0;
	}

	float alpha = input.Color.a * texel.a;
	if (input.Parameters.y > 0.0)
	{
		// Soft particles: fade out over the soft distance in front of the scene's surface.
		float depth = u_SceneDepth.Load(int3(int2(input.Position.xy), 0));
		if (depth > 0.0)
		{
			float4 view = mul(u_Frame.InverseProjection, float4(0.0, 0.0, depth, 1.0));
			float sceneDepth = u_Frame.CameraForward.w > 0.5 ? -view.z : -view.z / view.w;
			alpha *= saturate((sceneDepth - input.ViewDepth) * input.Parameters.y);
		}
	}
	if (!(alpha > 0.0))
		discard;

	float3 color = input.Color.rgb * texel.rgb;
	float3 radiance = color * input.Parameters.w;
	if (input.Albedo.w > 0.5)
	{
		float2 offset = input.UV * float2(2.0, -2.0) + float2(-1.0, 1.0); // +X right, +Y up over the quad
		float3 local;
		if ((flags & ST_PARTICLE_NORMAL_MAP) != 0u)
		{
			local = float3(normalXY, sqrt(saturate(1.0 - dot(normalXY, normalXY))));
		}
		else
		{
			// A sphere's normal, flattened toward the face by 1 - curvature.
			float2 sphere = offset * input.Curvature;
			local = float3(sphere, sqrt(saturate(1.0 - dot(sphere, sphere))));
		}
		float3 normal = normalize(input.AxisX * local.x + input.AxisY * local.y + input.Facing * local.z);
		ParticleLightingValues lighting = UnpackParticleLighting(u_Lighting[input.Item.x]);
		float3 viewDirection = u_Frame.CameraForward.w > 0.5 ? u_Frame.CameraForward.xyz : normalize(input.RelativePosition);
		float3 light = EvaluateAmbientCube(lighting, normal) + EvaluateParticleSun(normal, viewDirection, saturate(input.SunVisibility));
		radiance += color * input.Albedo.rgb * light;
	}

	float coverage = alpha * (1.0 - input.Parameters.z);
	float3 premultiplied = SanitizeHDR(radiance * input.Transmittance * alpha + input.Inscattering * coverage) * u_Frame.TemporalParams.y;
	ParticleOutput output;
	output.Color = float4(SanitizeHDR(premultiplied), coverage);
	output.Reactive = saturate(c_ParticleReactiveScale * Luminance(premultiplied) * input.Parameters.z);
	return output;
}
