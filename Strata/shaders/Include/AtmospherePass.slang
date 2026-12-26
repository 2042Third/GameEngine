#ifndef STRATA_ATMOSPHERE_PASS_SLANG
#define STRATA_ATMOSPHERE_PASS_SLANG

#include "Include/Atmosphere.slang"

// What the atmosphere's passes (IBL/Atmosphere*.comp) bind: their constants, the tables computed before them (each pass binds
// a black texture where a table is still to be written) and their output.

ConstantBuffer<AtmosphereBuffer> u_Atmosphere : register(b0);

// RenderData::AtmospherePassParameters. A shader may have one push-constant block: a pass with its own defines
// ST_ATMOSPHERE_CUSTOM_PUSH_CONSTANTS before including this file (IBL/AtmosphereAerial.comp).
#ifndef ST_ATMOSPHERE_CUSTOM_PUSH_CONSTANTS
struct AtmospherePassParameters
{
	uint FirstFace; // IBL/AtmosphereCube.comp: the cube face of the dispatch's first layer
	uint FaceSize;  // ...and the faces' size in texels
	uint Padding0;
	uint Padding1;
};
[[vk::push_constant]] ConstantBuffer<AtmospherePassParameters> u_Pass;
#endif

Texture2D<float4> u_TransmittanceTable : register(t0);
Texture2D<float4> u_MultipleScatteringTable : register(t1);
Texture2D<float4> u_SkyViewTable : register(t2);
SamplerState u_TableSampler : register(s0); // Linear; repeats along u (the sky view's azimuth)

#include "Include/AtmosphereAir.slang"

#endif
