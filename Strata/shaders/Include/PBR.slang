#ifndef STRATA_PBR_SLANG
#define STRATA_PBR_SLANG

// Physically based shading (glTF 2.0 metallic-roughness model): GGX distribution, height-correlated Smith
// visibility, Schlick Fresnel and Lambertian diffuse, with the specular lobe compensated for the light GGX loses to
// multiple scattering between microfacets (GetSpecularEnergy).

#include "Include/Common.slang"

static const float c_MinRoughness = 0.045; // Avoids aliasing and division issues on mirror-like surfaces

// Highlights of sized sources: a source of angular radius theta spans the half maximum of a GGX lobe of alpha
// tan(theta) / 2 sqrt(sqrt(2) - 1) (the reflected angle per alpha where GGX falls to half), and the lobes of the surface and the
// source combine about as variances add, so a sized source adds that alpha^2 (less what c_MinRoughness spreads already, so a
// mirror shows the source at its size) to the distribution's. The distribution stays normalized: a larger source widens the
// highlight and lowers its peak without brightening it. The sun's disk: RenderData::GetSunLobeAlpha2
// (FrameConstants::ReflectionParams.w); a point or spot light's sphere: GetSourceLobeAlpha2.
static const float c_LobeHalfMaximum = 1.2871885; // 2 sqrt(sqrt(2) - 1)
static const float c_MaxSourceSine2 = 0.5;        // At most 45 degrees of angular radius (a surface touching the bulb)

// The alpha^2 a sphere of `radius` at `distanceSquared` adds to a highlight's lobe: it spans an angular radius theta with
// sin(theta) = radius / distance, so it widens the lobe by (tan(theta) / c_LobeHalfMaximum)^2, less what the smallest roughness
// spreads already (c_MinRoughness^4), as GetSunLobeAlpha2 does for the sun's disk. 0 for a point.
float GetSourceLobeAlpha2(float radius, float distanceSquared)
{
	if (radius <= 0.0)
		return 0.0;
	float sine2 = min(radius * radius / max(distanceSquared, 1e-8), c_MaxSourceSine2);
	float minAlpha2 = c_MinRoughness * c_MinRoughness * c_MinRoughness * c_MinRoughness;
	return max(sine2 / ((1.0 - sine2) * c_LobeHalfMaximum * c_LobeHalfMaximum) - minAlpha2, 0.0);
}

float DistributionGGX(float NoH, float alpha)
{
	float alpha2 = alpha * alpha;
	float f = (NoH * alpha2 - NoH) * NoH + 1.0;
	return alpha2 / (PI * f * f);
}

// The facets' distribution of a surface whose lobe (`alpha`, with everything that widens it) holds slopes the pixel hides (`hidden`,
// AddHiddenSlopes'). Waves' slopes are spread as a sum of many: normally, without the long tail of GGX, which would light water far
// beside the sun's glitter from facets it does not have. The more of the lobe they are, the more of it is a normal distribution.
float DistributionHiddenSlopes(float NoH, float alpha, float hidden)
{
	float ggx = DistributionGGX(NoH, alpha);
	if (hidden <= 0.0)
		return ggx;
	float alpha2 = alpha * alpha;
	float cosine2 = max(NoH * NoH, 1.0e-4);
	float normal = exp((cosine2 - 1.0) / (cosine2 * alpha2)) / (PI * alpha2 * cosine2 * cosine2);
	return lerp(ggx, normal, min(hidden / alpha2, 1.0));
}

float VisibilitySmithGGXCorrelated(float NoV, float NoL, float alpha)
{
	float alpha2 = alpha * alpha;
	float lambdaV = NoL * sqrt((NoV - NoV * alpha2) * NoV + alpha2);
	float lambdaL = NoV * sqrt((NoL - NoL * alpha2) * NoL + alpha2);
	return 0.5 / max(lambdaV + lambdaL, 1e-5);
}

float3 FresnelSchlick(float3 f0, float VoH)
{
	float f = pow(1.0 - VoH, 5.0);
	return f + f0 * (1.0 - f);
}

float3 FresnelSchlickRoughness(float3 f0, float NoV, float roughness)
{
	return f0 + (max(float3(1.0 - roughness), f0) - f0) * pow(1.0 - NoV, 5.0);
}

// The smallest directional albedo the compensation divides by. The BRDF table's x + y stays above 0.2 for every NoV and
// roughness it holds; this only keeps a broken table finite.
static const float c_MinSpecularAlbedo = 0.05;

// Multiple-scattering compensation of the specular lobe: the factor its light is multiplied by. `dfg` is the BRDF table
// (IBL/BRDFLut.comp) at the surface's NoV and roughness: its x + y is the single-scattering lobe's directional albedo E for
// F0 = 1, which reflects only E of the light; the rest scatters again between the microfacets and leaves after further
// bounces, each of which keeps F0 of it. 1 + F0 (1 / E - 1) restores that light: exact for F0 = 1 (the lobe then reflects
// everything), less for colored metals, whose further bounces absorb 1 - F0 each.
float3 GetSpecularEnergy(float3 f0, float2 dfg)
{
	return 1.0 + f0 * (1.0 / max(dfg.x + dfg.y, c_MinSpecularAlbedo) - 1.0);
}

// Geometric specular anti-aliasing: a highlight narrower than a pixel lands on some pixels and misses their neighbors, and
// sparkles as the surface moves. The shading normal's change over a pixel's footprint is a spread of normals within it, which
// a lobe widened by that variance integrates (it keeps the highlight's energy and spreads it over the pixels it covers).
// Screen-space variance of the normal over a pixel's filter footprint, per unit of its squared derivatives.
static const float c_SpecularAAVariance = 0.25;
// The most the lobe's alpha^2 is widened: silhouettes and seams, where the normal jumps, would otherwise turn matte.
static const float c_SpecularAAMaxKernel = 0.18;

// The perceptual roughness widened by the variance of the normal over the pixel: `normalDx` and `normalDy` are the screen
// derivatives of the unit shading normal; `strength` 0 returns the roughness unchanged (MaterialParams.z). Derivatives are
// taken only of the primitive's own interpolants and textures, so both draw paths shade alike (Docs/DeveloperGuide.md,
// "Lighting").
float WidenRoughness(float perceptualRoughness, float3 normalDx, float3 normalDy, float strength)
{
	float variance = c_SpecularAAVariance * (dot(normalDx, normalDx) + dot(normalDy, normalDy));
	float kernel = min(2.0 * variance, c_SpecularAAMaxKernel) * strength;
	float alpha = perceptualRoughness * perceptualRoughness;
	return sqrt(sqrt(clamp(alpha * alpha + kernel, 0.0, 1.0)));
}

// The roughness a surface shades with whose material hides slopes the pixel cannot show (AddRipples in Include/MaterialTextures.slang:
// `hidden`, the mean of their squares): the lobe of `perceptualRoughness` as wide as those slopes spread it. Without any the same to the bit.
float AddHiddenSlopes(float perceptualRoughness, float hidden)
{
	if (hidden <= 0.0)
		return perceptualRoughness;
	float alpha = perceptualRoughness * perceptualRoughness;
	return sqrt(sqrt(min(alpha * alpha + hidden, 1.0)));
}

// The normal a surface's specular lobe stands on. Seen at a flat angle a normal map turns many normals so far from the viewer that
// they would mirror what lies under the face that carries them, or be seen from behind. There is no light down there: such bumps are
// hidden behind the ones before them, and what the eye meets reflects what lies over the ground. So their normal is turned back to where the
// view's reflection runs along the face; every other normal stays as it is, to the bit. `vertexNormal` is the face's
// (SurfaceData::VertexNormal). Diffuse light keeps the map's own normal. A surface without a normal map changes only where its smoothed normal faces
// away from the viewer, at the rim of round things made of flat triangles. AreaLights::GetReflectingNormal is the same.
float3 GetReflectingNormal(float3 normal, float3 vertexNormal, float3 view)
{
	float3 reflected = reflect(-view, normal);
	float below = dot(reflected, vertexNormal);
	if (below >= 0.0)
		return normal;
	float3 along = reflected - vertexNormal * below;
	float length2 = dot(along, along);
	return length2 > 1e-8 ? normalize(view + along / sqrt(length2)) : vertexNormal;
}

// What of prefiltered image light (the sky's and the probes' cubes) stands for a surface's specular light: the direction to look it up in and the
// roughness whose level to read. The cubes are blurred round every direction alike, as if the surface faced it. Of a rough surface seen at a flat
// angle that blur lies half under the surface, where its lobe cannot reach: the BRDF table counts the light over it alone, and what
// the cube holds of the ground below took the sky's place (a wet yard at dusk was half as bright as it is, and brown). So the direction is raised to the middle of
// what is left of the lobe over the surface, and the blur narrowed to its width. The three constants are fitted to the integral of the lobe
// (GGX, height-correlated Smith) for skies that change with the height, at roughness 0.15 to 1 and 0.5 to 75 degrees: the mean error is 0.12 for 0.21, a sky over
// black ground is read to within 0.18 for 0.50. Seen straight on, and of a mirror, everything stays as it is. An even sky does not change.
static const float c_LobeRise = 3.8;
static const float c_LobeRiseEnd = 6.2;
static const float c_LobeNarrowing = 0.5;

struct ImageLobe
{
	float3 Direction;
	float Roughness;
};

// `direction` raised over the plane with the normal `plane` to where the middle of the lobe lies that the plane cuts, whose reflection rises by
// the sine `rise`; `lowest2` is the squared sine of a reflection along the plane. What stands that high already stays, to the bit.
float3 RaiseReflection(float3 direction, float3 plane, float rise, float lowest2)
{
	float raised2 = rise * rise + lowest2 * (1.0 - rise);
	float height = dot(direction, plane);
	if (height >= 0.0 && height * height >= raised2)
		return direction;
	float3 along = direction - plane * height;
	return plane * sqrt(raised2) + along * sqrt(max(1.0 - raised2, 0.0) / max(dot(along, along), 1e-8));
}

// The lookup for the view's reflection `reflected` about `normal` (SurfaceData::SpecularNormal). Both the bump's plane and the face's, `vertexNormal`'s, cut the lobe.
ImageLobe GetImageLobe(float3 reflected, float3 normal, float3 vertexNormal, float roughness)
{
	float alpha = roughness * roughness;
	float lowest = c_LobeRise * alpha / (1.0 + c_LobeRiseEnd * alpha);
	float rise = clamp(dot(reflected, normal), 0.0, 1.0);
	float faceRise = clamp(dot(reflected, vertexNormal), 0.0, 1.0);
	ImageLobe lobe;
	lobe.Direction = RaiseReflection(RaiseReflection(reflected, normal, rise, lowest * lowest), vertexNormal, faceRise, lowest * lowest);
	float flat = 1.0 - min(rise, faceRise);
	lobe.Roughness = roughness * (1.0 - c_LobeNarrowing * flat * flat);
	return lobe;
}

// The light a normal map's bumps get where the face that carries them turns from it. A bump facing a light that stands behind its
// face is hidden by the face itself, which the shadow maps cannot be asked near its horizon: their normal offset lifts the place
// they look up out of the face's own shadow. So the light goes out as the face turns from it: over the last of its way, while the
// face gets less than c_BumpLightStart of what the bump gets, so that a low sun still draws a ground's relief. A surface whose normal
// is its face's keeps all its light: this is exactly 1 there.
static const float c_BumpLightStart = 0.25;

// The share of a light that a bump gets, from the cosines between the light's direction and the face's normal (the vertices', without
// the normal map) and the bump's.
float GetBumpShare(float faceCosine, float bumpCosine)
{
	float share = clamp(faceCosine / (c_BumpLightStart * max(bumpCosine, 1e-4)), 0.0, 1.0);
	return share * share * (3.0 - 2.0 * share);
}

struct SurfaceData
{
	float3 Position;
	float3 Normal;
	float3 VertexNormal; // The vertices', facing the viewer: Normal without the normal map (GetBumpShare)
	float3 SpecularNormal; // GetReflectingNormal: Normal, but where that would reflect what lies under the face
	float3 View;        // Surface to camera, normalized
	float3 Albedo;
	float Alpha;
	float Metallic;
	float Roughness;  // Perceptual roughness
	float HiddenSlopes; // Of it, what the ripples' waves the pixel cannot show make (AddHiddenSlopes); 0 elsewhere
	float Occlusion;
	float3 Emissive;
	float3 SpecularEnergy; // GetSpecularEnergy at the surface's NoV and roughness: multiplies its specular light
	float3 F0;             // Reflectance at normal incidence: the dielectric's from its IOR (MaterialData.Absorption.w) toward the albedo by metalness
};

// The lobe's alpha for the distribution under a source that adds `sourceAlpha2` (0: a point, the surface's own alpha bit for
// bit). Only the distribution widens: masking and shadowing belong to the microsurface, not to the source.
float GetLobeAlpha(float alpha, float sourceAlpha2)
{
	return sourceAlpha2 > 0.0 ? sqrt(alpha * alpha + sourceAlpha2) : alpha;
}

// EvaluateLight with its diffuse part weighted by `diffuseWeight` (a transmissive surface passes the rest of the light its
// diffuse part would scatter through itself: Scene/Forward.frag's glass) and its specular part by `specularWeight` (0 in a
// reflection probe's capture); `sourceAlpha2` widens the highlight for the source's size (0: a point).
float3 EvaluateLightWeighted(SurfaceData surface, float3 lightDirection, float3 radiance, float diffuseWeight, float specularWeight, float sourceAlpha2)
{
	float3 H = normalize(surface.View + lightDirection);
	float NoL = clamp(dot(surface.Normal, lightDirection), 0.0, 1.0);
	float specularNoL = clamp(dot(surface.SpecularNormal, lightDirection), 0.0, 1.0);
	if (NoL <= 0.0 && specularNoL <= 0.0)
		return float3(0.0);
	float NoV = max(dot(surface.SpecularNormal, surface.View), 1e-4);
	float NoH = clamp(dot(surface.SpecularNormal, H), 0.0, 1.0);
	float VoH = clamp(dot(surface.View, H), 0.0, 1.0);

	float roughness = max(surface.Roughness, c_MinRoughness);
	float alpha = roughness * roughness;

	float3 F = FresnelSchlick(surface.F0, VoH);
	float3 specular = DistributionHiddenSlopes(NoH, GetLobeAlpha(alpha, sourceAlpha2), surface.HiddenSlopes) * VisibilitySmithGGXCorrelated(NoV, specularNoL, alpha) * F * surface.SpecularEnergy;
	// Diffuse keeps 1 - F: the compensated light leaves a dielectric's specular under 0.5% brighter, below what the diffuse
	// lobe's approximation already is off by.
	float3 diffuse = (1.0 - F) * (1.0 - surface.Metallic) * surface.Albedo * INV_PI * diffuseWeight;
	float faceCosine = dot(surface.VertexNormal, lightDirection);
	return radiance * (diffuse * (NoL * GetBumpShare(faceCosine, NoL)) + specular * (specularWeight * specularNoL * GetBumpShare(faceCosine, specularNoL)));
}

// Radiance reflected toward the viewer from light arriving along `lightDirection` (surface to light) with the
// given irradiance at normal incidence, from a source that adds `sourceAlpha2` to the highlight's lobe (0: a point).
float3 EvaluateLight(SurfaceData surface, float3 lightDirection, float3 radiance, float sourceAlpha2)
{
	return EvaluateLightWeighted(surface, lightDirection, radiance, 1.0, 1.0, sourceAlpha2);
}

// A clear coat over a surface (MaterialProperties::Clearcoat): a dielectric layer of index 1.5 (reflecting 4% at normal
// incidence) with its own roughness and normal.
struct ClearcoatData
{
	float Strength;  // 0: no coat
	float Roughness; // Perceptual
	float3 Normal;
	float SpecularEnergy; // GetSpecularEnergy of the coat's lobe (F0 c_ClearcoatF0) at its NoV and roughness
};

static const float c_ClearcoatF0 = 0.04;

// The coat's Fresnel reflectance at the angle `cosine` (between its normal, or the half vector, and the view), times its
// strength: what the coat reflects, and what of the light no longer reaches the base below.
float ClearcoatFresnel(ClearcoatData coat, float cosine)
{
	return coat.Strength * (c_ClearcoatF0 + (1.0 - c_ClearcoatF0) * pow(1.0 - clamp(cosine, 0.0, 1.0), 5.0));
}

// Radiance the coat reflects toward the viewer (`view`, surface to camera) from light arriving along `lightDirection`; with
// `baseWeight` what of that light passes the coat to the base (1 - the coat's Fresnel at the half vector). `sourceAlpha2` widens
// the coat's highlight for the source's size, as EvaluateLightWeighted's; `vertexNormal` is the surface's (SurfaceData::VertexNormal).
float3 EvaluateClearcoat(ClearcoatData coat, float3 vertexNormal, float3 view, float3 lightDirection, float3 radiance, float sourceAlpha2, out float baseWeight)
{
	float3 H = normalize(view + lightDirection);
	float fresnel = ClearcoatFresnel(coat, dot(view, H));
	baseWeight = 1.0 - fresnel;
	float NoL = clamp(dot(coat.Normal, lightDirection), 0.0, 1.0);
	if (NoL <= 0.0)
		return float3(0.0);
	float NoV = max(dot(coat.Normal, view), 1e-4);
	float NoH = clamp(dot(coat.Normal, H), 0.0, 1.0);
	float roughness = max(coat.Roughness, c_MinRoughness);
	float alpha = roughness * roughness;
	return DistributionGGX(NoH, GetLobeAlpha(alpha, sourceAlpha2)) * VisibilitySmithGGXCorrelated(NoV, NoL, alpha) * fresnel * coat.SpecularEnergy * radiance * NoL
		* GetBumpShare(dot(vertexNormal, lightDirection), NoL);
}

// Smooth distance falloff for punctual lights: inverse square, windowed to reach zero at the range.
float DistanceAttenuation(float distanceSquared, float inverseRangeSquared)
{
	float ratio = distanceSquared * inverseRangeSquared;
	float window = clamp(1.0 - ratio * ratio, 0.0, 1.0);
	return window * window / max(distanceSquared, 1e-4);
}

float SpotAttenuation(float3 lightToSurface, float3 spotDirection, float cosInner, float cosOuter)
{
	float cd = dot(normalize(lightToSurface), spotDirection);
	float t = clamp((cd - cosOuter) / max(cosInner - cosOuter, 1e-4), 0.0, 1.0);
	return t * t;
}

#endif
