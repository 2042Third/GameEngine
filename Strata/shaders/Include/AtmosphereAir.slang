#ifndef STRATA_ATMOSPHERE_AIR_SLANG
#define STRATA_ATMOSPHERE_AIR_SLANG

#include "Include/Atmosphere.slang"

// The sun's light on its way through the atmosphere's air, integrated along a ray (AccumulateAtmosphereSegment): the sky-view table,
// aerial perspective's volume and the path-traced view (Include/PathAir.slang) add up the same light with it. Who includes this
// declares before it: u_Atmosphere (an AtmosphereBuffer), u_TransmittanceTable, u_MultipleScatteringTable and u_TableSampler
// (linear). The atmosphere's passes do in Include/AtmospherePass.slang.

AtmosphereMedium GetMedium()
{
	AtmosphereMedium medium;
	medium.RayleighScattering = u_Atmosphere.RayleighScattering.rgb;
	medium.MieScattering = u_Atmosphere.MieScattering.rgb;
	medium.MieExtinction = u_Atmosphere.MieExtinction.rgb;
	medium.OzoneAbsorption = u_Atmosphere.OzoneAbsorption.rgb;
	return medium;
}

// The sun's transmittance from a point (radius, the sun's cosine to its zenith), zero where the ground hides the sun.
float3 GetSunTransmittance(float radius, float sunMu)
{
	if (RayMeetsGround(radius, sunMu))
		return float3(0.0);
	float2 uv = RadiusMuToTransmittanceUV(radius, sunMu);
	return u_TransmittanceTable.SampleLevel(u_TableSampler, float2(clamp(uv.x, 0.0, 1.0), uv.y), 0.0).rgb;
}

// The light of the second and higher scattering orders at a point, per lux of sun (IBL/AtmosphereMultipleScattering.comp, which
// stores it scaled by ST_ATMOSPHERE_STORAGE_SCALE).
float3 GetMultipleScattering(float radius, float sunMu)
{
	return u_MultipleScatteringTable.SampleLevel(u_TableSampler, RadiusMuToMultipleScatteringUV(radius, sunMu), 0.0).rgb * (1.0 / ST_ATMOSPHERE_STORAGE_SCALE);
}

// One segment of a view ray through the air, from a viewer at `viewerRadius` (km from the center) along `direction` (unit, the
// cosine `mu` with its zenith): the segment `stepLength` km long centered `t` km from the viewer scatters the sun's light toward
// the viewer once (Rayleigh and Mie, of the given phases; the sun's transmittance from the table, zero in the planet's shadow)
// and that of all higher orders (the multiple-scattering table), per lux of sun, dimmed by what lies before it
// (`transmittance`, which the segment's own extinction then multiplies). The sky-view table and aerial perspective integrate
// the same light with it. Points below the ground count as the ground's.
void AccumulateAtmosphereSegment(AtmosphereMedium medium, float viewerRadius, float mu, float3 direction, float3 toSun, float rayleighPhase,
	float miePhase, float t, float stepLength, inout float3 transmittance, inout float3 light)
{
	float pointRadius = max(RadiusAlongRay(viewerRadius, mu, t), c_AtmosphereBottomRadius);
	float height = pointRadius - c_AtmosphereBottomRadius;
	float3 rayleigh = medium.RayleighScattering * exp(-max(height, 0.0) / c_RayleighScaleHeight);
	float3 mie = medium.MieScattering * exp(-max(height, 0.0) / c_MieScaleHeight);
	float3 extinction = GetAtmosphereExtinction(medium, height);
	float3 position = float3(0.0, viewerRadius, 0.0) + direction * t;
	float sunMu = clamp(dot(position, toSun) / pointRadius, -1.0, 1.0);
	float3 sun = GetSunTransmittance(pointRadius, sunMu);
	float3 multiple = GetMultipleScattering(pointRadius, sunMu);
	float3 scattered = rayleigh * (rayleighPhase * sun + multiple) + mie * (miePhase * sun + multiple);
	float3 stepTransmittance = exp(-extinction * stepLength);
	light += transmittance * (1.0 - stepTransmittance) / max(extinction, float3(1.0e-9)) * scattered;
	transmittance *= stepTransmittance;
}

#endif
