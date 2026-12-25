#pragma once

#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/RayTracingData.h"
#include "Strata/Renderer/RayTracingScene.h"
#include "Strata/Renderer/SceneRenderer.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// Rays through a scene as its renderer traces them (SceneRenderOptions::RayTracing's Queries), and what their hits are compared with:
// the CPU's tracer, and the image the renderer draws.
namespace Strata::Tests
{

	constexpr uint32_t c_RayImageSize = 64;

	// Every triangle, however far or small, at full detail: what the CPU's reference traces.
	RaySceneSettings ExactScene();
	SceneRenderOptions RayOptions(std::span<const RenderData::RayQueryInput> queries = {}, const RaySceneSettings& settings = ExactScene());

	// What the latest frame's queries returned.
	std::vector<RenderData::RayQueryResult> ReadRayResults(GPUContext& gpu, const SceneRenderer& renderer, size_t count);
	// The next frame's hits, whatever still waits.
	std::vector<RenderData::RayQueryResult> TraceNow(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera,
		std::span<const RenderData::RayQueryInput> queries, SceneRenderOptions options = RayOptions());
	// Renders, without the options' queries, until everything the rays may meet is there.
	void RenderUntilMet(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options = RayOptions());
	// RenderUntilMet, then the frame that traces `queries`.
	std::vector<RenderData::RayQueryResult> Trace(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera,
		std::span<const RenderData::RayQueryInput> queries, const SceneRenderOptions& options = RayOptions());

	RenderData::RayQueryInput MakeQuery(const glm::vec3& origin, const glm::vec3& direction, uint32_t mask = RenderData::c_RaySolid);
	// `count` rays every way from points in a box (camera-relative places on a grid of 1/256 m, which 10 km keep exactly).
	std::vector<RenderData::RayQueryInput> MakeRays(size_t count, const glm::vec3& minimum, const glm::vec3& maximum, uint32_t seed);
	// A ray through the center of each pixel of a square image, lit by everything (c_HitLightAll and every lamp, each with its shadow).
	std::vector<RenderData::RayQueryInput> MakePixelRays(const SceneCamera& camera, uint32_t size);
	constexpr uint32_t c_HitLightAll = RenderData::c_HitLightSun | RenderData::c_HitLightSunShadow | RenderData::c_HitLightEmission | RenderData::c_HitLightIndirect
		| RenderData::c_HitLightSpecular;

	// The rays whose hits differ from the reference's: `rays` start relative to `origin` in the reference's space.
	struct HitComparison
	{
		size_t Hits = 0;
		size_t Misses = 0;
		size_t Holes = 0;          // The reference meets a surface, the ray none
		size_t Phantoms = 0;       // The ray meets a surface, the reference none
		// The reference meets what the ray met from a place `nudge` meters beside its origin: the ray passes along an edge, and the
		// numbers' rounding decides which side.
		size_t EdgeDifferences = 0;
		size_t Differences = 0;    // Another place or normal anywhere else
		size_t OtherSurfaces = 0;  // The same place, but another side or color: where two surfaces lie on one another
		float LargestOffset = 0.0f; // Of hits that agree: how far the ray's lies off the reference's surface
	};
	HitComparison Compare(const TriangleTracer& tracer, const glm::vec3& origin, std::span<const RenderData::RayQueryInput> rays,
		std::span<const RenderData::RayQueryResult> results, float tolerance, float nudge);
	TriangleTracer BuildTracer(Scene& scene);

	// A sphere of radius 1 with two coarser levels, 2 mm and 8 mm off it.
	Ref<Mesh> CreateLeveledSphere();

	// How the light hits send back along a camera's rays compares with the image the renderer draws from there. Pixels next to a
	// shadow's edge are left out: the image filters it, one ray meets it sharp.
	struct ObjectComparison
	{
		uint32_t EntityID = 0;
		size_t Pixels = 0;
		float Median = 0.0f; // Of the pixels' relative differences
		float Mean = 0.0f;   // The hits' light over the image's
	};
	struct ImageComparison
	{
		float Median = 0.0f;
		float Within = 0.0f; // The share of pixels within `tolerance`
		float Mean = 0.0f;
		size_t EdgePixels = 0;     // Left out
		std::vector<ObjectComparison> Objects; // Those of 12 pixels and more
		size_t SkyPixels = 0;      // Rays that met nothing, and the median of their relative differences
		float SkyMedian = 0.0f;
	};
	ImageComparison CompareWithImage(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, float tolerance, uint32_t settle = 0,
		const SceneRenderOptions& options = RayOptions());

}
