#pragma once

#include "Renderer/GPUTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TAATestUtils.h"
#include "Strata/Renderer/PathTracing.h"
#include "Strata/Renderer/SceneRenderer.h"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <random>
#include <string>
#include <vector>

// Pictures of the path-traced view (SceneRenderOptions::PathTracing) and of the normal one, in nits, row by row.
namespace Strata::Tests
{

	inline SceneRenderOptions PathOptions(uint32_t samples, float frameMilliseconds = 1000.0f)
	{
		SceneRenderOptions options;
		options.HDROutput = true;
		options.PathTracing.Enabled = true;
		options.PathTracing.MaxSamples = samples;
		options.PathTracing.FrameMilliseconds = frameMilliseconds;
		return options;
	}

	inline std::vector<glm::vec3> ReadPicture(const SceneRenderer& renderer)
	{
		std::vector<glm::vec3> picture = TAA::ReadHDR(renderer.GetHDRTexture());
		for (glm::vec3& value : picture)
			value /= renderer.GetStats().PreExposure;
		return picture;
	}

	// The finished picture. A device may take its time (one without a GPU of its own takes minutes): it fails when no sample was added
	// for half a minute. `beforeFrame` runs before each frame (assets that arrive).
	inline std::vector<glm::vec3> TracePicture(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options,
		const std::function<void()>& beforeFrame = {})
	{
		auto progress = std::chrono::steady_clock::now();
		uint32_t samples = 0;
		while (true)
		{
			if (beforeFrame)
				beforeFrame();
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			const PathTracingStats& stats = renderer.GetStats().PathTracing;
			if (stats.Finished)
				break;
			REQUIRE_FALSE(stats.Failed);
			if (stats.Samples != samples)
				progress = std::chrono::steady_clock::now();
			samples = stats.Samples;
			REQUIRE(std::chrono::steady_clock::now() - progress < std::chrono::seconds(30));
			gpu.GetDevice().WaitForIdle();
			RunEmptyFrame(gpu);
		}
		REQUIRE(renderer.GetStats().PathTracing.Shown);
		REQUIRE(renderer.GetStats().PathTracing.Samples == options.PathTracing.MaxSamples);
		return ReadPicture(renderer);
	}

	// The normal picture once everything in it is there.
	inline std::vector<glm::vec3> DrawPicture(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera)
	{
		SceneRenderOptions options;
		options.HDROutput = true;
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			return renderer.GetStats().PendingAssets == 0;
		}));
		return ReadPicture(renderer);
	}

	inline void AddDarkSky(Scene& scene)
	{
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
	}

	// An unlit surface that glows in a color, in nits.
	inline MaterialProperties Glowing(const glm::vec3& luminance)
	{
		MaterialProperties properties = Emitting(1.0f);
		properties.EmissiveColor = luminance;
		return properties;
	}

	// A surface whose light the CPU follows exactly: Lambert's term and the lobe that a roughness of 1 without reflectance straight on
	// keeps (GetRoughWeight).
	inline MaterialProperties RoughSurface(const glm::vec3& albedo)
	{
		MaterialProperties properties;
		properties.BaseColor = glm::vec4(albedo, 1.0f);
		properties.IOR = 1.0f;
		properties.Roughness = 1.0f;
		return properties;
	}

	// What RoughSurface sends toward `view` of the light from `next`, for directions drawn with their cosine: the renderer's lobe (GGX,
	// height-correlated Smith) is F / (2 pi (NoL + NoV)) there with F = (1 - VoH)^5, and Lambert's term keeps 1 - F.
	inline glm::vec3 GetRoughWeight(const glm::vec3& albedo, const glm::vec3& normal, const glm::vec3& view, const glm::vec3& next)
	{
		const float fresnel = std::pow(1.0f - std::clamp(glm::dot(view, glm::normalize(view + next)), 0.0f, 1.0f), 5.0f);
		const float cosines = std::max(glm::dot(normal, next), 0.0f) + std::max(glm::dot(normal, view), 0.0f);
		return albedo * (1.0f - fresnel) + fresnel / (2.0f * std::max(cosines, 1e-4f));
	}

	// A direction around `normal`, drawn with its cosine.
	inline glm::vec3 SampleCosine(std::mt19937& generator, const glm::vec3& normal)
	{
		std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
		const float radius = std::sqrt(uniform(generator));
		const float angle = glm::two_pi<float>() * uniform(generator);
		const glm::vec3 axisX = glm::normalize(glm::cross(std::abs(normal.x) > 0.7f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f), normal));
		const float height = std::sqrt(std::max(1.0f - radius * radius, 0.0f));
		return glm::normalize(axisX * (radius * std::cos(angle)) + glm::cross(normal, axisX) * (radius * std::sin(angle)) + normal * height);
	}

	// The ray through a pixel's center.
	struct PixelRay
	{
		glm::vec3 Origin;
		glm::vec3 Direction;
	};
	inline PixelRay GetPixelRay(const SceneCamera& camera, const glm::vec2& pixel, const glm::vec2& size)
	{
		const glm::vec2 ndc(pixel.x / size.x * 2.0f - 1.0f, 1.0f - pixel.y / size.y * 2.0f);
		const glm::mat4 inverse = glm::inverse(camera.Projection * camera.View);
		const glm::vec4 start = inverse * glm::vec4(ndc, 1.0f, 1.0f);
		const glm::vec4 middle = inverse * glm::vec4(ndc, 0.5f, 1.0f);
		const glm::vec3 origin = glm::vec3(start) / start.w;
		return { origin, glm::normalize(glm::vec3(middle) / middle.w - origin) };
	}

	inline std::string DescribeMissing(const SceneRenderer& renderer)
	{
		return PathTracing::DescribeMissing(renderer.GetStats().PathTracing.Missing);
	}

}
