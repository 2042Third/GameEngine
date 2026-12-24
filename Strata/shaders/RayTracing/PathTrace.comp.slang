#include "Include/Common.slang"

#include "Include/Scene.slang"
#include "Include/Atmosphere.slang"
#include "Include/RayHit.slang"

// The path-traced view (Strata/Renderer/SceneRendererPathTracing.cpp; Docs/DeveloperGuide.md, "The path-traced view"): the light
// that reaches each pixel along paths traced from the camera, added up over the samples taken so far. A sample's number and its
// pixel are all its random numbers come from, and samples are added one by one in their order, so the sums do not depend on how
// frames shared them.
//
// What it leaves out is named by PathTracing::c_Gaps. Glass and blended surfaces let light pass as if they were not there.

struct PathTraceParameters
{
	float4x4 InverseViewProjection; // The camera's own (unjittered), camera-relative
	uint FirstSample;
	uint SampleCount;
	uint MaxBounces;
	uint Background;                // ST_PATH_BACKGROUND_*
	float3 ClearColor;              // Luminance behind everything without a sky to show
	float ConeWidth;                // A pixel's ray at the camera and what it widens by per meter
	float ConeSpread;
};
[[vk::push_constant]] ConstantBuffer<PathTraceParameters> u_Parameters;

#define ST_PATH_BACKGROUND_COLOR       0u
#define ST_PATH_BACKGROUND_ENVIRONMENT 1u
#define ST_PATH_BACKGROUND_ATMOSPHERE  2u

// rgb: the sum of the samples' light in nits, w: how many.
[vk::image_format("rgba32f")] RWTexture2D<float4> o_Accumulated : register(u0, space3);

static const float c_PathDistance = 100000.0; // Past the largest world
static const uint c_PathMaskCandidates = 64u;
// The bounces every path makes before it may end at random (by what light it can still carry).
static const uint c_PathSureBounces = 3u;
// How much a cone widens per meter after a diffuse bounce (radians): a cosine lobe, cut into the parts many samples see.
static const float c_PathDiffuseSpread = 0.25;

static uint s_Random;

uint HashPCG(uint value)
{
	uint state = value * 747796405u + 2891336453u;
	uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
	return (word >> 22u) ^ word;
}

// In [0, 1).
float NextRandom()
{
	uint state = s_Random;
	s_Random = state * 747796405u + 2891336453u;
	uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
	return float(((word >> 22u) ^ word) >> 8u) * (1.0 / 16777216.0);
}

float2 NextRandom2()
{
	float first = NextRandom();
	return float2(first, NextRandom());
}

float2 SampleDisk(float2 random)
{
	float angle = TWO_PI * random.y;
	return sqrt(random.x) * float2(cos(angle), sin(angle));
}

// A normal of the GGX distribution as `view` sees them (tangent space, z the surface's normal): Heitz, "Sampling the GGX
// Distribution of Visible Normals", 2018.
float3 SampleVisibleNormal(float3 view, float alpha, float2 random)
{
	float3 stretched = normalize(float3(alpha * view.xy, view.z));
	float lengthSquared = dot(stretched.xy, stretched.xy);
	float3 axis1 = lengthSquared > 0.0 ? float3(-stretched.y, stretched.x, 0.0) / sqrt(lengthSquared) : float3(1.0, 0.0, 0.0);
	float3 axis2 = cross(stretched, axis1);
	float2 disk = SampleDisk(random);
	float blend = 0.5 * (1.0 + stretched.z);
	disk.y = (1.0 - blend) * sqrt(max(1.0 - disk.x * disk.x, 0.0)) + blend * disk.y;
	float3 normal = disk.x * axis1 + disk.y * axis2 + sqrt(max(0.0, 1.0 - dot(disk, disk))) * stretched;
	return normalize(float3(alpha * normal.xy, max(normal.z, 1e-6)));
}

float GetLargest(float3 value)
{
	return max(value.r, max(value.g, value.b));
}

// What the camera sees behind everything, as Scene/Skybox.frag draws it, without the sun's disk and the air.
float3 GetBackground(float3 direction)
{
	if (u_Parameters.Background == ST_PATH_BACKGROUND_ATMOSPHERE)
		return u_SkyViewTable.SampleLevel(u_Samplers[0], DirectionToSkyViewUV(direction), 0.0).rgb * u_Frame.EnvironmentParams.x;
	if (u_Parameters.Background == ST_PATH_BACKGROUND_ENVIRONMENT)
		return u_EnvironmentMap.SampleLevel(u_LinearClampSampler, RotateEnvironmentDirection(direction), u_Frame.SkyParams.x).rgb * u_Frame.EnvironmentParams.x;
	return u_Parameters.ClearColor;
}

// The sky's light on a ray that left a surface, over the angle the ray stands for: a small bright spot of the sky then lights
// the neighborhood's samples too instead of a few of them blindingly.
float3 GetSkyLight(float3 direction, float spread)
{
	if (u_Frame.EnvironmentParams.w <= 0.0)
		return u_Frame.AmbientColor.rgb;
	uint width;
	uint height;
	uint levels;
	u_EnvironmentMap.GetDimensions(0u, width, height, levels);
	float level = log2(max(spread * float(width) / (0.5 * PI), 1.0));
	return u_EnvironmentMap.SampleLevel(u_LinearClampSampler, RotateEnvironmentDirection(direction), min(level, float(levels - 1u))).rgb * u_Frame.EnvironmentParams.x;
}

// The light along one path through a point of the pixel.
float3 TracePath(int2 pixel)
{
	float2 ndc = UVToNDC((float2(pixel) + NextRandom2()) * u_Frame.ViewportSize.zw);
	float4 nearPoint = mul(u_Parameters.InverseViewProjection, float4(ndc, 1.0, 1.0));
	float4 farPoint = mul(u_Parameters.InverseViewProjection, float4(ndc, 0.5, 1.0));
	float3 origin = nearPoint.xyz / nearPoint.w;
	float3 direction = normalize(farPoint.xyz / farPoint.w - origin);

	float3 light = float3(0.0);
	float3 throughput = float3(1.0);
	RayCone cone = MakeRayCone(u_Parameters.ConeWidth, u_Parameters.ConeSpread);
	for (uint bounce = 0u; bounce <= u_Parameters.MaxBounces; bounce++)
	{
		// The camera looks through the backs of single-sided surfaces as the normal picture does; to light they are solid.
		RayHit hit = TraceClosest(origin, direction, 0.0, c_PathDistance, cone, ST_RAY_SOLID, bounce == 0u ? ST_RAY_CULL_BACK_FACES : 0u, c_PathMaskCandidates);
		if (!hit.Hit)
		{
			light += throughput * (bounce == 0u ? GetBackground(direction) : GetSkyLight(direction, cone.Spread));
			break;
		}
		HitSurface surface = GetHitSurface(hit, direction, cone);
		surface.Coat.Strength = 0.0;
		surface.Transmission = 0.0;
		// A single-sided surface shines from its front.
		if (!hit.FrontFace && (u_RayRecords[hit.Record].Flags & ST_RAY_RECORD_DOUBLE_SIDED) == 0u)
			surface.Emission = float3(0.0);
		HitLighting lighting = MakeHitLighting(ST_HIT_LIGHT_SUN | ST_HIT_LIGHT_SUN_SHADOW | ST_HIT_LIGHT_EMISSION | ST_HIT_LIGHT_SPECULAR, 0u, 0u);
		lighting.MaxCandidates = c_PathMaskCandidates;
		lighting.SunSample = SampleDisk(NextRandom2());
		light += throughput * ShadeHit(surface, lighting);
		if ((surface.MaterialFlags & ST_MATERIAL_UNLIT) != 0u)
			break;

		// Where the path goes on: off the specular lobe or the diffuse one, by what each sends back. The lobes are ShadeHit's.
		float3 view = surface.View;
		float3 normal = surface.Normal;
		float NoV = dot(normal, view);
		if (NoV < 0.01)
		{
			// A normal map's normal that faces away from the ray is bent back until it is seen.
			normal = normalize(normal + view * (0.01 - NoV));
			NoV = max(dot(normal, view), 1e-3);
		}
		float roughness = max(surface.Roughness, c_MinRoughness);
		float alpha = roughness * roughness;
		float3 f0 = lerp(float3(surface.F0), surface.Albedo, surface.Metallic);
		float2 dfg = u_BRDFLut.SampleLevel(u_LinearClampSampler, float2(NoV, surface.Roughness), 0.0).rg;
		float3 energy = GetSpecularEnergy(f0, dfg);
		float3 diffuse = surface.Albedo * (1.0 - surface.Metallic);
		float specularWeight = GetLargest((f0 * dfg.x + dfg.y) * energy);
		float diffuseWeight = GetLargest(diffuse);
		float specularShare = specularWeight / max(specularWeight + diffuseWeight, 1e-6);
		specularShare = diffuseWeight > 0.0 ? clamp(specularShare, 0.05, 0.95) : 1.0;

		float3 axisX;
		float3 axisY;
		GetPerpendicularAxes(normal, axisX, axisY);
		float choice = NextRandom();
		float2 random = NextRandom2();
		float3 next;
		float spread;
		if (choice < specularShare)
		{
			float3 local = SampleVisibleNormal(float3(dot(view, axisX), dot(view, axisY), NoV), alpha, random);
			float3 halfVector = axisX * local.x + axisY * local.y + normal * local.z;
			next = reflect(-view, halfVector);
			float NoL = dot(normal, next);
			if (NoL <= 0.0)
				break;
			// F G2 / G1(V), what the visible normals' density leaves of the lobe, with the height-correlated G2.
			float alpha2 = alpha * alpha;
			float lambdaV = sqrt(alpha2 + (1.0 - alpha2) * NoV * NoV) / NoV;
			float lambdaL = sqrt(alpha2 + (1.0 - alpha2) * NoL * NoL) / NoL;
			throughput *= FresnelSchlick(f0, clamp(dot(view, halfVector), 0.0, 1.0)) * energy * ((1.0 + lambdaV) / (lambdaV + lambdaL) / specularShare);
			spread = min(alpha, c_PathDiffuseSpread);
		}
		else
		{
			float2 disk = SampleDisk(random);
			next = normalize(axisX * disk.x + axisY * disk.y + normal * sqrt(max(1.0 - dot(disk, disk), 0.0)));
			float VoH = clamp(dot(view, normalize(view + next)), 0.0, 1.0);
			throughput *= diffuse * (1.0 - FresnelSchlick(f0, VoH)) / (1.0 - specularShare);
			spread = c_PathDiffuseSpread;
		}
		// Into the triangle: a normal map's or a smoothed normal's lobe reaches below the surface that is there.
		if (dot(next, surface.GeometricNormal) <= 0.0)
			break;
		if (bounce + 1u >= c_PathSureBounces)
		{
			float survival = clamp(GetLargest(throughput), 0.05, 0.95);
			if (NextRandom() >= survival)
				break;
			throughput /= survival;
		}
		cone.Width = GetConeWidth(cone, hit.Distance);
		cone.Spread += spread;
		origin = OffsetRayOrigin(surface.Position, surface.GeometricNormal, surface.OriginOffset, next);
		direction = next;
	}
	return light;
}

[numthreads(8, 8, 1)]
void main(uint3 globalID : SV_DispatchThreadID)
{
	int2 pixel = int2(globalID.xy);
	if (any(pixel >= int2(u_Frame.ViewportSize.xy)))
		return;
	float4 sum = u_Parameters.FirstSample == 0u ? float4(0.0) : o_Accumulated[pixel];
	for (uint index = 0u; index < u_Parameters.SampleCount; index++)
	{
		s_Random = HashPCG(uint(pixel.x) + HashPCG(uint(pixel.y) + HashPCG(u_Parameters.FirstSample + index)));
		float3 light = TracePath(pixel);
		// One broken path must not blacken or burn its pixel for good.
		if (any(isnan(light)) || any(isinf(light)))
			light = float3(0.0);
		sum += float4(light, 1.0);
	}
	o_Accumulated[pixel] = sum;
}
