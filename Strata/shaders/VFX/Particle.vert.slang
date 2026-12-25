#include "Include/Common.slang"

#include "VFX/Particle.slang"

// The particles' quads (VFX/Particle.slang): the instance is the sorted index, the vertex one of the quad's two triangles.
// Built as the compaction culled them (Include/ParticleDraw.slang's BuildParticleQuad), placed with the camera's unjittered
// matrices: a particle covers the same pixels in every frame, so temporal anti-aliasing neither blurs it nor, where the
// reactive mask shows the current frame alone (sparks), makes it shimmer with the jitter. Particles look alike with TAA on
// and off.

// The emission's roll-off (the Renderer module's RollOffEmission): a particle whose emission would show more than its
// emitter's headroom (GPURenderer::EmissionHeadroom) above the frame's middle gray eases toward c_EmissionShoulderStops more,
// smoothly (the stops above the headroom h map to h + s (1 - exp(-(t - h) / s)): slope 1 at the headroom, never above
// h + s). The exposure is the one the previous frame was tone mapped with, so a fire at dusk keeps its color and the
// texture's detail while the scene around it keeps its exposure, as an eye adapts to a fire at night; in daylight the
// same emission is below the headroom and unchanged. Per particle, so a flipbook's texture keeps its contrast; overlapping
// additive flames still add up toward white at their core.
static const float c_EmissionShoulderStops = 2.0;
static const float c_EmissionMiddleGray = 0.18;

float RollOffEmission(float emission, float3 color, float headroom)
{
	if (!(headroom > 0.0) || u_ParticleView.Screen.z < 0.5)
		return emission;
	float exposed = Luminance(color) * emission * u_Exposure[ST_EXPOSURE_MULTIPLIER];
	if (!(exposed > 0.0) || isinf(exposed))
		return emission;
	float stops = log2(exposed / c_EmissionMiddleGray);
	if (stops <= headroom)
		return emission;
	float rolled = headroom + c_EmissionShoulderStops * (1.0 - exp(-(stops - headroom) / c_EmissionShoulderStops));
	return emission * exp2(rolled - stops);
}

static const float2 c_Corners[6] = { float2(0.0, 0.0), float2(1.0, 0.0), float2(1.0, 1.0), float2(0.0, 0.0), float2(1.0, 1.0), float2(0.0, 1.0) };

ParticleVertex main(int vertexIndex : SV_VulkanVertexID, int instanceIndex : SV_VulkanInstanceID)
{
	uint item = u_SortedItems[uint(instanceIndex)];
	uint slot = u_Items[item];
	Particle particle = u_Particles[slot];
	uint emitterIndex = particle.Emitter & ST_PARTICLE_EMITTER_MASK;
	ParticleEmitter emitter = u_ParticleEmitters[emitterIndex];
	ParticleEmitterParams params = u_ParticleParams[emitter.Params];
	ParticleInstance instance = u_ParticleInstances[emitter.Instance];
	ParticleViewEmitter viewEmitter = u_ParticleViewEmitters[emitterIndex];
	ParticleQuad quad = BuildParticleQuad(particle, emitter, params);
	ParticleFrames frames = GetParticleFrames(particle, emitter, params, quad.Age, quad.Speed);
	ParticleLightingValues lighting = UnpackParticleLighting(u_Lighting[item]);

	float2 corner = c_Corners[uint(vertexIndex) % 6u];
	float2 signs = corner * 2.0 - 1.0;
	float3 position = quad.Center + quad.AxisX * signs.x + quad.AxisY * signs.y;
	uint cornerIndex = (signs.x > 0.0 ? 1u : 0u) + (signs.y > 0.0 ? 2u : 0u);

	float3 axisX = normalize(quad.AxisX);
	float3 axisY = normalize(quad.AxisY);
	float3 facing = cross(axisX, axisY);
	float facingLength = length(facing);
	facing = facingLength > 1e-6 ? facing / facingLength : -u_Frame.CameraForward.xyz;
	float3 toCamera = u_Frame.CameraForward.w > 0.5 ? -u_Frame.CameraForward.xyz : -quad.Center;
	if (dot(facing, toCamera) < 0.0)
		facing = -facing;

	ParticleVertex output;
	output.Position = mul(u_Frame.UnjitteredViewProjection, float4(position, 1.0));
#ifdef ST_CLIP_PLANE
	output.ClipDistance = dot(u_Frame.ClipPlane.xyz, position) + u_Frame.ClipPlane.w;
#endif
	output.UV = float2(corner.x, 1.0 - corner.y);
	output.Color = quad.Color;
	output.FrameA = frames.First;
	output.FrameB = frames.Second;
	output.Item = uint4(item, viewEmitter.Flags, viewEmitter.Texture, viewEmitter.NormalMap);
	float softDistance = params.Renderer.SoftDistance;
	output.Parameters = float4(frames.Blend, softDistance > 0.0 ? 1.0 / softDistance : 0.0, saturate(params.Renderer.Blend),
		RollOffEmission(params.Renderer.Emission * instance.Brightness, quad.Color.rgb, params.Renderer.EmissionHeadroom));
	output.ViewDepth = dot(position, u_Frame.CameraForward.xyz);
	output.SunVisibility = lighting.Sun[cornerIndex];
	output.RelativePosition = position;
	output.AxisX = axisX;
	output.AxisY = axisY;
	output.Facing = facing;
	output.Albedo = float4(params.Renderer.Albedo, params.Renderer.Lighting == ST_PARTICLE_LIT ? 1.0 : 0.0);
	output.Transmittance = lighting.Transmittance;
	output.Inscattering = lighting.Inscattering;
	float seed = float(ParticlePCGHash(ParticlePCGHash(emitter.Seed) ^ particle.SpawnIndex) >> 8u) * (1.0 / 16777216.0);
	float lifeShare = particle.Lifetime > 0.0 ? saturate(quad.Age / particle.Lifetime) : 1.0;
	output.Shape = float4(saturate(params.Renderer.Curvature), seed, lifeShare, 0.0);
	return output;
}
