#ifndef STRATA_PARTICLE_LIGHTING_SLANG
#define STRATA_PARTICLE_LIGHTING_SLANG

// How a lit particle's pixel shades from its lighting record (Include/ParticleDraw.slang's ParticleLighting, written per
// particle per view by VFX/ParticleLight.comp): the ambient cube along the pixel's normal, and the sun, its visibility
// interpolated across the quad from the corners, through wrapped diffuse plus a Henyey-Greenstein lobe that scatters forward
// (backlit smoke glows at the sun's rim, as smoke does). The cube's faces are irradiance over pi, as surfaces take the sky's
// (Include/IndirectLight.slang): a particle of albedo 1 under a uniform sky of L nits shows L.

#include "Include/ParticleDraw.slang"

// The share of the sun's light lit particles scatter forward through the lobe instead of diffusely, and the lobe's asymmetry.
static const float c_ParticleForwardScatter = 0.3;
static const float c_ParticleScatterAsymmetry = 0.6;
// Wrapped diffuse: light reaches this far past the terminator (as through a thin translucent puff).
static const float c_ParticleDiffuseWrap = 0.5;

struct ParticleLightingValues
{
	float3 Ambient[6]; // +X, -X, +Y, -Y, +Z, -Z
	float4 Sun;        // The sun's visibility at the corners -X-Y, +X-Y, -X+Y, +X+Y
	float3 Transmittance;
	float3 Inscattering;
};

// Include/Common.slang's UnpackUnorm4x8 reads it back.
uint PackUnorm4x8(float4 value)
{
	uint4 bytes = uint4(round(saturate(value) * 255.0));
	return bytes.x | (bytes.y << 8u) | (bytes.z << 16u) | (bytes.w << 24u);
}

ParticleLighting PackParticleLighting(ParticleLightingValues values)
{
	ParticleLighting packed;
	packed.Data0 = uint4(PackHalf2x16(values.Ambient[0].rg), PackHalf2x16(float2(values.Ambient[0].b, values.Ambient[1].r)),
		PackHalf2x16(values.Ambient[1].gb), PackHalf2x16(values.Ambient[2].rg));
	packed.Data1 = uint4(PackHalf2x16(float2(values.Ambient[2].b, values.Ambient[3].r)), PackHalf2x16(values.Ambient[3].gb),
		PackHalf2x16(values.Ambient[4].rg), PackHalf2x16(float2(values.Ambient[4].b, values.Ambient[5].r)));
	packed.Data2 = uint4(PackHalf2x16(values.Ambient[5].gb), PackUnorm4x8(values.Sun), PackHalf2x16(values.Transmittance.rg),
		PackHalf2x16(float2(values.Transmittance.b, values.Inscattering.r)));
	packed.Data3 = uint4(PackHalf2x16(values.Inscattering.gb), 0u, 0u, 0u);
	return packed;
}

ParticleLightingValues UnpackParticleLighting(ParticleLighting packed)
{
	ParticleLightingValues values;
	float2 a = UnpackHalf2x16(packed.Data0.x);
	float2 b = UnpackHalf2x16(packed.Data0.y);
	float2 c = UnpackHalf2x16(packed.Data0.z);
	float2 d = UnpackHalf2x16(packed.Data0.w);
	float2 e = UnpackHalf2x16(packed.Data1.x);
	float2 f = UnpackHalf2x16(packed.Data1.y);
	float2 g = UnpackHalf2x16(packed.Data1.z);
	float2 h = UnpackHalf2x16(packed.Data1.w);
	float2 i = UnpackHalf2x16(packed.Data2.x);
	values.Ambient[0] = float3(a, b.x);
	values.Ambient[1] = float3(b.y, c);
	values.Ambient[2] = float3(d, e.x);
	values.Ambient[3] = float3(e.y, f);
	values.Ambient[4] = float3(g, h.x);
	values.Ambient[5] = float3(h.y, i);
	values.Sun = UnpackUnorm4x8(packed.Data2.y);
	float2 j = UnpackHalf2x16(packed.Data2.z);
	float2 k = UnpackHalf2x16(packed.Data2.w);
	float2 l = UnpackHalf2x16(packed.Data3.x);
	values.Transmittance = float3(j, k.x);
	values.Inscattering = float3(k.y, l);
	return values;
}

// The ambient cube along a unit normal (the squared components weigh the faces the normal leans toward).
float3 EvaluateAmbientCube(ParticleLightingValues values, float3 normal)
{
	float3 squared = normal * normal;
	return squared.x * (normal.x >= 0.0 ? values.Ambient[0] : values.Ambient[1])
		+ squared.y * (normal.y >= 0.0 ? values.Ambient[2] : values.Ambient[3])
		+ squared.z * (normal.z >= 0.0 ? values.Ambient[4] : values.Ambient[5]);
}

// Adds light arriving along `toLight` (unit) to the cube as a white diffuse surface facing each face would take it.
void AddToAmbientCube(inout ParticleLightingValues values, float3 toLight, float3 irradianceOverPi)
{
	values.Ambient[0] += irradianceOverPi * max(toLight.x, 0.0);
	values.Ambient[1] += irradianceOverPi * max(-toLight.x, 0.0);
	values.Ambient[2] += irradianceOverPi * max(toLight.y, 0.0);
	values.Ambient[3] += irradianceOverPi * max(-toLight.y, 0.0);
	values.Ambient[4] += irradianceOverPi * max(toLight.z, 0.0);
	values.Ambient[5] += irradianceOverPi * max(-toLight.z, 0.0);
}

// What the sun adds to a lit particle's pixel per unit of albedo: its color times visibility, through wrapped diffuse and the
// forward lobe. `viewDirection` runs from the camera to the pixel.
float3 EvaluateParticleSun(float3 normal, float3 viewDirection, float visibility)
{
	if (u_Frame.DirectionalLightDirection.w <= 0.0)
		return float3(0.0);
	float3 toSun = -u_Frame.DirectionalLightDirection.xyz;
	float wrapped = max((dot(normal, toSun) + c_ParticleDiffuseWrap) / (1.0 + c_ParticleDiffuseWrap), 0.0);
	float g = c_ParticleScatterAsymmetry;
	// The angle between the light's travel and the camera's line of sight back out of the particle: the lobe peaks when the
	// camera looks toward the sun through the particle (cosTheta = dot(viewDirection, toSun) = 1).
	float cosTheta = dot(viewDirection, toSun);
	float denominator = 1.0 + g * g - 2.0 * g * cosTheta;
	float phase = (1.0 - g * g) / (4.0 * PI * denominator * sqrt(denominator));
	float response = (1.0 - c_ParticleForwardScatter) * wrapped / PI + c_ParticleForwardScatter * phase;
	return u_Frame.DirectionalLightColor.rgb * (visibility * response);
}

#endif
