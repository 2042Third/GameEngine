#include "Include/Common.slang"

// Writes the path-traced view's average (RayTracing/PathTrace.comp) into the HDR target, pre-exposed as everything in it is.

struct ShowPathTraceParameters
{
	float PreExposure;
};
[[vk::push_constant]] ConstantBuffer<ShowPathTraceParameters> u_Parameters;

Texture2D<float4> u_Accumulated : register(t0);

float4 main(float4 fragCoord : SV_Position) : SV_Target0
{
	float4 sum = u_Accumulated.Load(int3(int2(fragCoord.xy), 0));
	return float4(SanitizeHDR(sum.rgb * (u_Parameters.PreExposure / max(sum.w, 1.0))), 1.0);
}
