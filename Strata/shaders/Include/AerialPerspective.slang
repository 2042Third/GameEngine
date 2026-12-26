#ifndef STRATA_AERIAL_PERSPECTIVE_SLANG
#define STRATA_AERIAL_PERSPECTIVE_SLANG

#include "Include/Scene.slang"

// Aerial perspective (IBL/AtmosphereAerial.comp's volume, SceneRenderer::RenderAerialPerspective): the air between the camera
// and a surface dims it and adds the light it scatters toward the camera. FogParams.z is the volume's far distance in meters
// (0: none, a black dummy is bound), FogParams.w its distance scale.

// 32 x 32 columns across the screen, slices 0-31 the in-scattered light per lux of sun (the sky's units, times
// EnvironmentParams.x), slices 32-63 the transmittance.
Texture3D<float4> u_AerialPerspective : register(t29);

static const float c_AerialSlices = 32.0;

// The air from the camera to `distance` meters along the view ray of the volume's column at `uv`: the light it scatters toward
// the camera (times EnvironmentParams.x: nits) and what it lets through.
void SampleAerialVolume(float2 uv, float distance, out float3 scattering, out float3 transmittance)
{
	// Slice k's center lies at D ((k + 0.5) / 32)^2: invert it, clamped to the volume (the first slice holds the camera's near
	// air, the last everything beyond D).
	float slice = clamp(sqrt(distance / u_Frame.FogParams.z) * c_AerialSlices - 0.5, 0.0, c_AerialSlices - 1.0);
	scattering = u_AerialPerspective.SampleLevel(u_LinearClampSampler, float3(uv, (slice + 0.5) / (2.0 * c_AerialSlices)), 0.0).rgb;
	transmittance = u_AerialPerspective.SampleLevel(u_LinearClampSampler, float3(uv, (slice + c_AerialSlices + 0.5) / (2.0 * c_AerialSlices)), 0.0).rgb;
}

// A surface's color at `relativePosition` (camera-relative, meters) seen through the air (only when FogParams.z > 0).
float3 ApplyAerialPerspective(float3 color, float3 relativePosition, float2 fragCoord)
{
	float3 scattering;
	float3 transmittance;
	SampleAerialVolume(fragCoord * u_Frame.ViewportSize.zw, length(relativePosition), scattering, transmittance);
	return color * transmittance + scattering * u_Frame.EnvironmentParams.x;
}

// SampleAerialVolume with the air before the first slice's center (D / 4096: under 8 m) growing from nothing at the camera,
// where the volume holds the first slice's all the way: differences of two distances then hold all the air between them, and
// air whose share of the ray shrinks to nothing goes without a step.
void SampleAirTo(float2 uv, float distance, out float3 scattering, out float3 transmittance)
{
	SampleAerialVolume(uv, distance, scattering, transmittance);
	float firstCenter = u_Frame.FogParams.z * (0.25 / (c_AerialSlices * c_AerialSlices));
	float share = min(distance / firstCenter, 1.0);
	scattering *= share;
	transmittance = lerp(float3(1.0), transmittance, share);
}

#endif
