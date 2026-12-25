#ifndef STRATA_VFX_PARTICLE_SLANG
#define STRATA_VFX_PARTICLE_SLANG

// What VFX/Particle.vert and VFX/Particle.frag share: the draw's tables (set 2 beside Include/ParticleDraw.slang's) and the
// vertex shader's outputs. One instanced, indirect draw (VFX/ParticleRenderer.cpp, GPU.EffectsDraw) of six vertices per
// drawn particle, instances in sorted order (far first).

#include "Include/Exposure.slang"
#include "Include/ParticleLighting.slang"

Texture2D<float> u_SceneDepth : register(t78, space2);   // Reversed-Z, read-only (soft particles)
StructuredBuffer<uint> u_Items : register(t79, space2);  // Drawn particles' slots (Compact.comp)
StructuredBuffer<uint> u_SortedItems : register(t80, space2); // Items far first (the sort's payloads)
StructuredBuffer<ParticleLighting> u_Lighting : register(t81, space2); // Per item (ParticleLight.comp)
// The renderer's exposure (Include/Exposure.slang; SceneEffectFrame::ExposureBuffer), read only where
// ParticleViewConstants::Screen.z says the frame has one.
StructuredBuffer<float> u_Exposure : register(t84, space2);

struct ParticleVertex
{
	float4 Position : SV_Position;
	[[vk::location(0)]] float2 UV : TEXCOORD0;                  // Over the quad: (0, 0) at its -X+Y corner, (1, 1) at +X-Y
	[[vk::location(1)]] nointerpolation float4 Color : TEXCOORD1; // Linear color and alpha (tint and camera fade applied)
	[[vk::location(2)]] nointerpolation float4 FrameA : TEXCOORD2; // The flipbook's first frame: offset, scale
	[[vk::location(3)]] nointerpolation float4 FrameB : TEXCOORD3; // Its second
	// x: the item (its lighting record), y: ParticleViewEmitter::Flags, z: its texture's slot, w: its normal map's slot
	[[vk::location(4)]] nointerpolation uint4 Item : TEXCOORD4;
	// x: the frame blend, y: 1 / soft distance (0: none), z: the emitter's blend (0 alpha, 1 additive), w: emission in nits
	// times the instance's brightness
	[[vk::location(5)]] nointerpolation float4 Parameters : TEXCOORD5;
	[[vk::location(6)]] float ViewDepth : TEXCOORD6;
	[[vk::location(7)]] float SunVisibility : TEXCOORD7; // The corners' visibility, interpolated
	[[vk::location(8)]] float3 RelativePosition : TEXCOORD8;
	[[vk::location(9)]] nointerpolation float3 AxisX : TEXCOORD9;  // The quad's unit axes and the face's normal toward the camera
	[[vk::location(10)]] nointerpolation float3 AxisY : TEXCOORD10;
	[[vk::location(11)]] nointerpolation float3 Facing : TEXCOORD11;
	[[vk::location(12)]] nointerpolation float4 Albedo : TEXCOORD12; // rgb: lit particles' albedo, w: 1 when lit
	[[vk::location(13)]] nointerpolation float3 Transmittance : TEXCOORD13; // The fog between the particle and the camera
	[[vk::location(14)]] nointerpolation float3 Inscattering : TEXCOORD14;
	// x: lit particles' curvature, y: the particle's own seed in [0, 1) (its puff's noise), z: its age over its lifetime, w: 0
	[[vk::location(15)]] nointerpolation float4 Shape : TEXCOORD15;
#ifdef ST_CLIP_PLANE
	float ClipDistance : SV_ClipDistance; // From the frame's clip plane (VFX/ParticleClipped.vert, a mirrored view's)
#endif
};

#endif
