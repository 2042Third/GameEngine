#include "Include/Common.slang"

#define ST_RAY_HIT_RIPPLES 0.25
#include "Include/Scene.slang"
#include "Include/Atmosphere.slang"
#include "Include/RayHit.slang"

// The path-traced view (Strata/Renderer/SceneRendererPathTracing.cpp; Docs/DeveloperGuide.md, "The path-traced view"): the light
// that reaches each pixel along paths traced from the camera, added up over the samples taken so far. A sample's number and its
// pixel are all its random numbers come from, and samples are added one by one in their order, so the sums do not depend on how
// frames shared them.
//
// At each hit a path gathers the sun's light and one of the lamps' (Include/PathLights.slang), and between hits the air's
// (Include/PathAir.slang). What the view leaves out is named by PathTracing::c_Gaps. Blended surfaces let light pass as if they
// were not there, and glass lets it pass straight on.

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
	uint Flags;                     // ST_PATH_*
	uint LampCount;                 // Lights in u_PathLamps
	uint LightSurfaces;             // Where its bits of the instances that show a light start (0: none does)
};
[[vk::push_constant]] ConstantBuffer<PathTraceParameters> u_Parameters;

#define ST_PATH_BACKGROUND_COLOR       0u
#define ST_PATH_BACKGROUND_ENVIRONMENT 1u
#define ST_PATH_BACKGROUND_ATMOSPHERE  2u

#define ST_PATH_SUN_SHADOW 1u // The sun casts shadows

// rgb: the sum of the samples' light in nits, w: how many.
[vk::image_format("rgba32f")] RWTexture2D<float4> o_Accumulated : register(u0, space3);

static const float c_PathDistance = 100000.0; // Past the largest world
static const uint c_PathMaskCandidates = 64u;
// The bounces every path makes before it may end at random (by what light it can still carry).
static const uint c_PathSureBounces = 3u;
// How much a cone widens per meter after a diffuse bounce (radians): a cosine lobe, cut into the parts many samples see.
static const float c_PathDiffuseSpread = 0.25;
// The share of a lobe's width the sky is averaged over: enough to spread a bright spot over neighboring samples, and too little to
// widen the lobe the rays already are drawn from.
static const float c_PathSkySpread = 0.25;
// The panes a path may pass: they are no bounces.
static const uint c_PathMaxPanes = 32u;
// The least alpha the sun's and the lamps' highlights have for a path that left a rough surface (GetSunAlpha), at its first sample.
static const float c_PathSunAlpha = 0.36;
// Into how many steps the haze is cut along the camera's ray and along those that left a surface.
static const uint c_PathCameraAirSteps = 4u;
static const uint c_PathAirSteps = 1u;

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

#include "Include/PathLights.slang"
#include "Include/PathAir.slang"

// The atmosphere's sun as Scene/Skybox.frag draws it: the light's illuminance over its disk. The samples' places in the pixel
// smooth its edge.
float3 GetSunDisk(float3 direction)
{
	float radius = u_Frame.SunDiskDirection.w;
	float angle = 2.0 * asin(min(length(direction - u_Frame.SunDiskDirection.xyz) * 0.5, 1.0));
	if (radius <= 0.0 || angle > radius)
		return float3(0.0);
	return u_Frame.SunDiskColor.rgb / max(TWO_PI * (1.0 - cos(radius)), 1.0e-12);
}

// What the camera sees behind everything, as Scene/Skybox.frag draws it, without the fog before it.
float3 GetBackground(float3 direction)
{
	if (u_Parameters.Background == ST_PATH_BACKGROUND_ATMOSPHERE)
		return u_SkyViewTable.SampleLevel(u_Samplers[0], DirectionToSkyViewUV(direction), 0.0).rgb * u_Frame.EnvironmentParams.x + GetSunDisk(direction);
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

// The alpha of the sun's highlight, and of a point or spot light's, on a surface met by a path whose roughest lobe so far had
// `pathAlpha`. A smooth puddle mirrors the sun into so few of a rough wall's rays that each is a bright dot for thousands of
// samples: such paths meet it blurred, less and less with the sample's number, so that the average still goes to the exact light.
// The camera's own ray, and those it sends on through mirrors, meet it as it is.
float GetSunAlpha(float pathAlpha, uint sampleNumber)
{
	return min(pathAlpha, c_PathSunAlpha * pow(float(sampleNumber) + 1.0, -1.0 / 6.0));
}

// How far the instance stretches distances along the surface's normal (Scene/Forward.frag.slang's GetScaleAlongNormal): a pane's
// thickness is in its mesh's units.
float GetPaneThickness(MaterialData material, InstanceData instance, float3 normal)
{
	return material.Thickness * length(normal.x * instance.WorldRows[0].xyz + normal.y * instance.WorldRows[1].xyz + normal.z * instance.WorldRows[2].xyz);
}

// The light along one path through a point of the pixel.
float3 TracePath(int2 pixel, uint sampleNumber)
{
	float2 ndc = UVToNDC((float2(pixel) + NextRandom2()) * u_Frame.ViewportSize.zw);
	float4 nearPoint = mul(u_Parameters.InverseViewProjection, float4(ndc, 1.0, 1.0));
	float4 farPoint = mul(u_Parameters.InverseViewProjection, float4(ndc, 0.5, 1.0));
	float3 origin = nearPoint.xyz / nearPoint.w;
	float3 direction = normalize(farPoint.xyz / farPoint.w - origin);
	// The picture ends at the camera's far plane, as the normal one does; light comes from beyond it.
	float4 lastPoint = mul(u_Parameters.InverseViewProjection, float4(ndc, 0.0, 1.0));
	float reach = lastPoint.w * nearPoint.w > 0.0 ? min(length(lastPoint.xyz / lastPoint.w - origin), c_PathDistance) : c_PathDistance;
	float3 cameraOrigin = origin;

	float3 light = float3(0.0);
	float3 throughput = float3(1.0);
	RayCone cone = MakeRayCone(u_Parameters.ConeWidth, u_Parameters.ConeSpread);
	cone.Anisotropic = true;
	float pathAlpha = 0.0;
	uint bounce = 0u;
	uint panes = 0u;
	// The frame's air begins at the camera (or on its plane), a little before the near plane.
	float3 airStart = origin - direction * dot(origin, direction);
	float traveled = 0.0;
	while (bounce <= u_Parameters.MaxBounces)
	{
		// The camera looks through the backs of single-sided surfaces as the normal picture does; to light they are solid. What is
		// hidden for editing is hidden from the camera alone: the world's light still bounces off it.
		float distance = bounce == 0u ? max(reach - dot(origin - cameraOrigin, direction), 0.0) : c_PathDistance;
		RayHit hit = TraceClosest(origin, direction, 0.0, distance, cone, (bounce == 0u ? ST_RAY_SOLID : ST_RAY_WORLD) | ST_RAY_TRANSPARENT,
			bounce == 0u ? ST_RAY_CULL_BACK_FACES : 0u, c_PathMaskCandidates);
		bool openAir = hit.Hit || bounce > 0u || u_Parameters.Background != ST_PATH_BACKGROUND_COLOR;
		if (openAir)
		{
			float airDistance = hit.Hit ? dot(origin - airStart, direction) + hit.Distance : c_EndlessPath;
			PassPathAir(airStart, direction, airDistance, traveled, bounce == 0u ? c_PathCameraAirSteps : c_PathAirSteps, light, throughput);
			traveled += hit.Hit ? airDistance : 0.0;
		}
		if (!hit.Hit)
		{
			light += throughput * (bounce == 0u ? GetBackground(direction) : GetSkyLight(direction, cone.Spread * c_PathSkySpread));
			break;
		}
		HitSurface surface = GetHitSurface(hit, direction, cone);
		surface.Coat.Strength = 0.0;
		airStart = surface.Position;
		bool ownBack = !hit.FrontFace && (u_RayRecords[hit.Record].Flags & ST_RAY_RECORD_DOUBLE_SIDED) == 0u;
		bool blended = (surface.MaterialFlags & (ST_MATERIAL_ALPHA_BLEND | ST_MATERIAL_TRANSMISSIVE)) == ST_MATERIAL_ALPHA_BLEND;
		// Metal lets nothing through, whatever its material's transmission says (Scene/Forward.frag.slang's TransmitLight).
		float passing = surface.Transmission * (1.0 - surface.Metallic);
		// Out of a glass body: what passes it is tinted where it goes in.
		bool leaves = ownBack && passing > 0.0 && NextRandom() < passing;
		if (blended || leaves)
		{
			if (++panes > c_PathMaxPanes)
				break;
			cone.Width = GetConeWidth(cone, hit.Distance);
			origin = OffsetRayOrigin(surface.Position, surface.GeometricNormal, surface.OriginOffset, direction);
			continue;
		}
		if (ownBack)
			surface.Emission = float3(0.0); // A single-sided surface shines from its front
		// The light a path gathers of a lamp is the light of the panel or bulb that shows it, its mirror image too, as in the frame.
		if (bounce > 0u && StandsForLamp(hit.Record))
			surface.Emission = float3(0.0);
		HitLighting lighting = MakeHitLighting(ST_HIT_LIGHT_SUN | ST_HIT_LIGHT_EMISSION | ST_HIT_LIGHT_SPECULAR
			| ((u_Parameters.Flags & ST_PATH_SUN_SHADOW) != 0u ? ST_HIT_LIGHT_SUN_SHADOW : 0u), 0u, 0u);
		lighting.MaxCandidates = c_PathMaskCandidates;
		// What is hidden for editing stops the lights as it stops the bounces: hiding a roof does not let the sun in.
		lighting.ShadowMask = ST_RAY_WORLD_SHADOW;
		lighting.SunSample = SampleDisk(NextRandom2());
		HitSurface blurred = surface;
		blurred.Roughness = max(surface.Roughness, sqrt(GetSunAlpha(pathAlpha, sampleNumber)));
		light += throughput * ShadeHit(blurred, lighting); // Lamps come after the lobes, which they need
		if ((surface.MaterialFlags & ST_MATERIAL_UNLIT) != 0u)
			break;

		// Where the path goes on: off the specular lobe or the diffuse one, by what each sends back. The lobes are ShadeHit's.
		float3 view = surface.View;
		float3 normal = GetReflectingNormal(surface.Normal, surface.VertexNormal, view);
		float NoV = dot(normal, view);
		if (NoV < 0.01)
		{
			// A smoothed normal that faces away from the ray is bent back until it is seen.
			normal = normalize(normal + view * (0.01 - NoV));
			NoV = max(dot(normal, view), 1e-3);
		}
		float roughness = max(surface.Roughness, c_MinRoughness);
		float alpha = roughness * roughness;
		float3 f0 = lerp(float3(surface.F0), surface.Albedo, surface.Metallic);
		float2 dfg = u_BRDFLut.SampleLevel(u_LinearClampSampler, float2(NoV, surface.Roughness), 0.0).rg;
		float3 energy = GetSpecularEnergy(f0, dfg);
		float3 reflectance = (f0 * dfg.x + dfg.y) * energy;
		float3 diffuse = surface.Albedo * ((1.0 - surface.Metallic) * (1.0 - surface.Transmission));
		float specularWeight = GetLargest(reflectance);
		float diffuseWeight = GetLargest(diffuse);
		float specularShare = specularWeight / max(specularWeight + diffuseWeight, 1e-6);
		specularShare = diffuseWeight > 0.0 ? clamp(specularShare, 0.05, 0.95) : 1.0;

		PathHit lit = {};
		PathBounce lobes = {};
		float lampTotal = 0.0;
		if (u_Parameters.LampCount > 0u)
		{
			lit.Surface = surface;
			lit.Exact = MakeHitShading(surface, true);
			lit.Blurred = MakeHitShading(blurred, true);
			lobes.Normal = normal;
			lobes.DiffuseNormal = surface.Normal;
			lobes.View = view;
			lobes.Alpha = alpha;
			lobes.SpecularShare = specularShare;
			light += throughput * GatherPathLamps(lit, lighting, lobes, lampTotal);
		}
		if (passing > 0.0 && !ownBack)
		{
			// What the pane neither reflects nor absorbs goes straight on (Scene/Forward.frag.slang's TransmitLight, unbent and unblurred).
			MaterialData material = u_Materials[surface.MaterialIndex];
			float3 transmitted = surface.Albedo * exp(-material.Absorption.rgb * GetPaneThickness(material, u_Instances[hit.Record], surface.VertexNormal)) * passing
				* max(float3(1.0) - reflectance, float3(0.0));
			float passes = clamp(passing * (1.0 - GetLargest(reflectance)), 0.05, 0.95);
			if (NextRandom() < passes)
			{
				if (++panes > c_PathMaxPanes)
					break;
				throughput *= transmitted / passes;
				cone.Width = GetConeWidth(cone, hit.Distance);
				origin = OffsetRayOrigin(surface.Position, surface.GeometricNormal, surface.OriginOffset, direction);
				continue;
			}
			throughput /= 1.0 - passes;
		}

		float choice = NextRandom();
		float3 lobeNormal = choice < specularShare ? normal : surface.Normal;
		float3 axisX;
		float3 axisY;
		GetPerpendicularAxes(lobeNormal, axisX, axisY);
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
			pathAlpha = max(pathAlpha, alpha);
		}
		else
		{
			float2 disk = SampleDisk(random);
			next = normalize(axisX * disk.x + axisY * disk.y + lobeNormal * sqrt(max(1.0 - dot(disk, disk), 0.0)));
			float VoH = clamp(dot(view, normalize(view + next)), 0.0, 1.0);
			throughput *= diffuse * (1.0 - FresnelSchlick(f0, VoH)) / (1.0 - specularShare);
			spread = c_PathDiffuseSpread;
			pathAlpha = 1.0;
		}
		// Into the triangle: a normal map's or a smoothed normal's lobe reaches below the surface that is there.
		if (dot(next, surface.GeometricNormal) <= 0.0)
			break;
		if (u_Parameters.LampCount > 0u)
		{
			// With the share GatherPathLamps' light has (ShadeDirection), or the two ways to the same light would not agree.
			light += throughput * GetRectLampsAlong(lit, lighting, lobes, next, lampTotal)
				* GetBumpShare(dot(surface.VertexNormal, next), dot(lobeNormal, next));
		}
		if (bounce + 1u >= c_PathSureBounces)
		{
			float survival = clamp(GetLargest(throughput), 0.05, 0.95);
			if (NextRandom() >= survival)
				break;
			throughput /= survival;
		}
		cone.Width = GetConeWidth(cone, hit.Distance);
		cone.Spread += spread;
		cone.Anisotropic = false;
		origin = OffsetRayOrigin(surface.Position, surface.GeometricNormal, surface.OriginOffset, next);
		direction = next;
		bounce++;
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
		uint sampleNumber = u_Parameters.FirstSample + index;
		s_Random = HashPCG(uint(pixel.x) + HashPCG(uint(pixel.y) + HashPCG(sampleNumber)));
		float3 light = TracePath(pixel, sampleNumber);
		// One broken path must not blacken or burn its pixel for good.
		if (any(isnan(light)) || any(isinf(light)))
			light = float3(0.0);
		sum += float4(light, 1.0);
	}
	o_Accumulated[pixel] = sum;
}
