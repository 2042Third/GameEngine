#include <doctest/doctest.h>

#include "Renderer/GIScenes.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/PathTracingTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TextureStreamingTestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Asset/RuntimeAssetManager.h"
#include "Strata/Math/Math.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Renderer/TextureStreamer.h"
#include "Strata/Renderer/TextureTable.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/packing.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// What the path-traced view's light does on its way, each part held against what it must be: mirrors and rough reflections, the sky,
// the sun's shadow, glass, textures.
namespace
{

	float GetGreenMean(const std::vector<glm::vec3>& picture)
	{
		double sum = 0.0;
		for (const glm::vec3& value : picture)
			sum += value.g;
		return static_cast<float>(sum / static_cast<double>(picture.size()));
	}

	// The renderer's specular term (PBR.slang) toward `view` of light from `light`, times the light's cosine, for white reflectance.
	float EvaluateGGX(const glm::vec3& normal, const glm::vec3& view, const glm::vec3& light, float alpha)
	{
		const float NoL = glm::dot(normal, light);
		const float NoV = glm::dot(normal, view);
		if (NoL <= 0.0f || NoV <= 0.0f)
			return 0.0f;
		const float alpha2 = alpha * alpha;
		const float NoH = glm::dot(normal, glm::normalize(view + light));
		const float shape = NoH * NoH * (alpha2 - 1.0f) + 1.0f;
		const float distribution = alpha2 / (glm::pi<float>() * shape * shape);
		const float lambdaV = NoL * std::sqrt(NoV * NoV * (1.0f - alpha2) + alpha2);
		const float lambdaL = NoV * std::sqrt(NoL * NoL * (1.0f - alpha2) + alpha2);
		return distribution * 0.5f / (lambdaV + lambdaL) * NoL;
	}

	// The share of light from everywhere that the term sends toward a view `NoV` steep: what its multiple scattering is made of.
	float IntegrateGGX(float NoV, float alpha)
	{
		constexpr uint32_t c_Steps = 256;
		const glm::vec3 view(std::sqrt(1.0f - NoV * NoV), NoV, 0.0f);
		double sum = 0.0;
		for (uint32_t row = 0; row < c_Steps; row++)
		{
			const float height = (static_cast<float>(row) + 0.5f) / c_Steps;
			const float radius = std::sqrt(1.0f - height * height);
			for (uint32_t column = 0; column < c_Steps; column++)
			{
				const float angle = glm::two_pi<float>() * (static_cast<float>(column) + 0.5f) / c_Steps;
				sum += EvaluateGGX(glm::vec3(0.0f, 1.0f, 0.0f), view, glm::vec3(radius * std::cos(angle), height, radius * std::sin(angle)), alpha);
			}
		}
		return static_cast<float>(sum * glm::two_pi<double>() / (c_Steps * c_Steps));
	}

	// An environment map brighter toward +X and up, smooth enough that a texel says nothing: `luminance` at its center directions.
	glm::vec3 GetSkyLuminance(const glm::vec3& direction)
	{
		return glm::vec3(4.0f + 3.0f * direction.x + 0.5f * direction.y, 3.0f + 2.0f * direction.y, 4.0f - 3.0f * direction.z);
	}

	Ref<Texture> CreateSkyMap()
	{
		constexpr uint32_t c_Width = 256;
		constexpr uint32_t c_Height = 128;
		TextureMip level;
		level.Width = c_Width;
		level.Height = c_Height;
		level.Data.resize(static_cast<size_t>(c_Width) * c_Height * 8);
		for (uint32_t y = 0; y < c_Height; y++)
		{
			for (uint32_t x = 0; x < c_Width; x++)
			{
				// As the shader reads it (IBL.slang's DirectionToEquirect).
				const float azimuth = ((static_cast<float>(x) + 0.5f) / c_Width - 0.5f) * glm::two_pi<float>();
				const float polar = (static_cast<float>(y) + 0.5f) / c_Height * glm::pi<float>();
				const glm::vec3 color = GetSkyLuminance(glm::vec3(std::sin(polar) * std::cos(azimuth), std::cos(polar), std::sin(polar) * std::sin(azimuth)));
				const uint16_t texel[4] = { glm::packHalf1x16(color.r), glm::packHalf1x16(color.g), glm::packHalf1x16(color.b), glm::packHalf1x16(1.0f) };
				std::memcpy(level.Data.data() + (static_cast<size_t>(y) * c_Width + x) * sizeof(texel), texel, sizeof(texel));
			}
		}
		TextureSpecification specification;
		specification.Format = TextureFormat::RGBA16F;
		specification.DebugName = "Sky Map";
		return Texture::Create(specification, { level });
	}

	// A checkerboard of squares of `square` texels and its box-filtered levels, filtered as materials' textures are.
	Ref<Texture> CreateChecker(uint32_t size, uint32_t square)
	{
		std::vector<TextureMip> levels;
		std::vector<float> values(static_cast<size_t>(size) * size);
		for (uint32_t y = 0; y < size; y++)
		{
			for (uint32_t x = 0; x < size; x++)
				values[static_cast<size_t>(y) * size + x] = (x / square + y / square) % 2 == 0 ? 1.0f : 0.0f;
		}
		for (uint32_t width = size;; width /= 2)
		{
			TextureMip& level = levels.emplace_back();
			level.Width = width;
			level.Height = width;
			for (const float value : values)
			{
				const uint8_t byte = static_cast<uint8_t>(std::lround(value * 255.0f));
				AppendPixel(level.Data, byte, byte, byte, 255);
			}
			if (width == 1)
				break;
			const uint32_t half = width / 2;
			std::vector<float> smaller(static_cast<size_t>(half) * half);
			for (uint32_t y = 0; y < half; y++)
			{
				for (uint32_t x = 0; x < half; x++)
				{
					const size_t first = static_cast<size_t>(2 * y) * width + 2 * x;
					smaller[static_cast<size_t>(y) * half + x] = 0.25f * (values[first] + values[first + 1] + values[first + width] + values[first + width + 1]);
				}
			}
			values = std::move(smaller);
		}
		TextureSpecification specification;
		specification.Format = TextureFormat::RGBA8;
		specification.Filter = TextureFilter::Linear;
		specification.DebugName = "Checker";
		return Texture::Create(specification, levels);
	}

	// How far the picture's pixels lie from their row's mean, on average: how much of a checkerboard is left.
	float GetContrast(const std::vector<glm::vec3>& picture, uint32_t size, uint32_t firstRow, uint32_t endRow)
	{
		double sum = 0.0;
		for (uint32_t y = firstRow; y < endRow; y++)
		{
			double mean = 0.0;
			for (uint32_t x = 0; x < size; x++)
				mean += picture[static_cast<size_t>(y) * size + x].g / static_cast<double>(size);
			for (uint32_t x = 0; x < size; x++)
				sum += std::abs(picture[static_cast<size_t>(y) * size + x].g - mean);
		}
		return static_cast<float>(sum / (static_cast<double>(endRow - firstRow) * size));
	}

}

TEST_SUITE("GPU.SceneRenderer.PathTracing")
{
	TEST_CASE("A colored mirror shows what its rays meet, in its own color")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddDarkSky(scene);
		const glm::vec3 gold(0.9f, 0.6f, 0.2f);
		MaterialProperties mirror;
		mirror.BaseColor = glm::vec4(gold, 1.0f);
		mirror.Metallic = 1.0f;
		mirror.Roughness = 0.0f;
		// The mirror fills the view; behind the camera two panels, one a side.
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(mirror), glm::vec3(0.0f, 0.0f, -0.5f), "Mirror").GetComponent<TransformComponent>().Scale = glm::vec3(6.0f, 6.0f, 1.0f);
		const glm::vec3 left(100.0f, 20.0f, 10.0f);
		const glm::vec3 right(10.0f, 30.0f, 200.0f);
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(Glowing(left)), glm::vec3(-2.5f, 0.0f, 4.5f), "Left").GetComponent<TransformComponent>().Scale = glm::vec3(4.0f, 8.0f, 1.0f);
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(Glowing(right)), glm::vec3(2.5f, 0.0f, 4.5f), "Right").GetComponent<TransformComponent>().Scale = glm::vec3(4.0f, 8.0f, 1.0f);
		constexpr uint32_t c_PictureSize = 33;
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_PictureSize, c_PictureSize);
		const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f)), PathOptions(256));
		const auto at = [&](uint32_t x) { return picture[static_cast<size_t>(c_PictureSize / 2) * c_PictureSize + x]; };
		// The ray through the middle comes back between the panels.
		CHECK(glm::length(at(c_PictureSize / 2)) < 1e-3f);
		for (const bool isRight : { false, true })
		{
			CAPTURE(isRight);
			const glm::vec3 seen = at(isRight ? c_PictureSize / 2 + 8 : c_PictureSize / 2 - 8);
			const glm::vec3 expected = (isRight ? right : left) * gold;
			for (int channel = 0; channel < 3; channel++)
				CHECK(std::abs(seen[channel] / expected[channel] - 1.0f) < 0.01f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A glossy floor reflects a panel as wide and as bright as the renderer's lobe says")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		constexpr uint32_t c_PictureSize = 32;
		constexpr float c_Roughness = 0.3f;
		constexpr float c_Alpha = c_Roughness * c_Roughness;
		constexpr float c_Luminance = 100.0f;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 3.0f), glm::vec3(0.0f, 0.0f, 0.0f), 1.0f, 50.0f);
		for (const bool metal : { true, false })
		{
			CAPTURE(metal);
			Scene scene;
			AddNeutralPostProcess(scene);
			AddDarkSky(scene);
			// Its highlight alone: a black dielectric, or a colored metal.
			const glm::vec3 f0 = metal ? glm::vec3(0.9f, 0.6f, 0.3f) : glm::vec3(0.04f);
			MaterialProperties floor;
			floor.BaseColor = metal ? glm::vec4(f0, 1.0f) : glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
			floor.Metallic = metal ? 1.0f : 0.0f;
			floor.Roughness = c_Roughness;
			AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(floor), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(20.0f, 1.0f, 20.0f);
			// A panel that stands on the far side, its front at z = -2.
			const glm::vec2 panelMinimum(-0.5f, 0.6f);
			const glm::vec2 panelMaximum(0.5f, 1.6f);
			AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(Emitting(c_Luminance)), glm::vec3(0.0f, 1.1f, -2.0005f), "Panel").GetComponent<TransformComponent>().Scale =
				glm::vec3(1.0f, 1.0f, 0.001f);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_PictureSize, c_PictureSize);
			const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(8192));

			std::vector<glm::vec3> expected(picture.size(), glm::vec3(-1.0f));
			ParallelFor(picture.size(), [&](size_t pixel)
			{
				// Averaged over the pixel, as the picture's samples are.
				constexpr uint32_t c_Points = 3;
				glm::dvec3 light(0.0);
				for (uint32_t point = 0; point < c_Points * c_Points; point++)
				{
					const glm::vec2 inside((static_cast<float>(point % c_Points) + 0.5f) / c_Points, (static_cast<float>(point / c_Points) + 0.5f) / c_Points);
					const PixelRay ray = GetPixelRay(camera, glm::vec2(static_cast<float>(pixel % c_PictureSize), static_cast<float>(pixel / c_PictureSize)) + inside,
						glm::vec2(static_cast<float>(c_PictureSize)));
					if (ray.Direction.y > -0.05f)
						return;
					const glm::vec3 position = ray.Origin - ray.Direction * (ray.Origin.y / ray.Direction.y);
					if (position.z < -1.8f)
						return; // Beside the panel or behind it
					const glm::vec3 view = -ray.Direction;
					const glm::vec3 energy = 1.0f + f0 * (1.0f / IntegrateGGX(view.y, c_Alpha) - 1.0f);
					constexpr uint32_t c_Cells = 48;
					const glm::vec2 cell = (panelMaximum - panelMinimum) / static_cast<float>(c_Cells);
					for (uint32_t index = 0; index < c_Cells * c_Cells; index++)
					{
						const glm::vec2 onPanel = panelMinimum + cell * (glm::vec2(static_cast<float>(index % c_Cells), static_cast<float>(index / c_Cells)) + 0.5f);
						const glm::vec3 toward = glm::vec3(onPanel, -2.0f) - position;
						const float distance = glm::length(toward);
						const glm::vec3 direction = toward / distance;
						const float solidAngle = cell.x * cell.y * std::abs(direction.z) / (distance * distance);
						const float VoH = glm::dot(view, glm::normalize(view + direction));
						const glm::vec3 fresnel = f0 + (1.0f - f0) * std::pow(1.0f - VoH, 5.0f);
						light += glm::dvec3(fresnel * energy * (c_Luminance * solidAngle * EvaluateGGX(glm::vec3(0.0f, 1.0f, 0.0f), view, direction, c_Alpha)));
					}
				}
				expected[pixel] = glm::vec3(light / static_cast<double>(c_Points * c_Points));
			});
			float brightest = 0.0f;
			for (const glm::vec3& value : expected)
				brightest = std::max(brightest, value.r);
			REQUIRE(brightest > 0.0f);
			glm::vec3 tracedSum(0.0f);
			glm::vec3 expectedSum(0.0f);
			float furthest = 0.0f; // Of the brightest
			uint32_t edges = 0;    // Pixels between a tenth and nine tenths of the brightest, where the lobe's width shows
			for (size_t pixel = 0; pixel < picture.size(); pixel++)
			{
				if (expected[pixel].r < 0.0f)
					continue;
				tracedSum += picture[pixel];
				expectedSum += expected[pixel];
				furthest = std::max(furthest, std::abs(picture[pixel].r - expected[pixel].r) / brightest);
				edges += expected[pixel].r > 0.1f * brightest && expected[pixel].r < 0.9f * brightest ? 1 : 0;
			}
			const glm::vec3 whole = tracedSum / expectedSum;
			MESSAGE(fmt::format("Panel in a {} floor: {:.4f} {:.4f} {:.4f} of the CPU's light, no pixel further than {:.1f}% of the brightest's {:.2f} nits, {} pixels at the edge",
				metal ? "metal" : "dielectric", whole.r, whole.g, whole.b, furthest * 100.0f, brightest, edges));
			CHECK(edges > 50);
			for (int channel = 0; channel < 3; channel++)
				CHECK(std::abs(whole[channel] - 1.0f) < 0.02f);
			CHECK(furthest < 0.06f);
			CHECK(gpu.GetNewErrorCount() == 0);
			gpu.ReleaseFinished();
		}
	}

	TEST_CASE("The sky behind the scene is the frame's, and lights each side of a box as the CPU adds it up")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		constexpr uint32_t c_PictureSize = 48;
		constexpr float c_Intensity = 2.0f;
		constexpr float c_Rotation = 60.0f;
		const AssetHandle map = assets.Add(CreateSkyMap(), "Sky Map");
		for (const bool atmosphere : { false, true })
		{
			CAPTURE(atmosphere);
			Scene scene;
			AddNeutralPostProcess(scene);
			SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
			sky.EnvironmentMap = map;
			sky.Intensity = c_Intensity;
			sky.Rotation = c_Rotation;
			if (atmosphere)
			{
				sky.Source = SkyLightSource::Atmosphere;
				sky.Rotation = 0.0f;
				AddSun(scene, SunDirection(30.0f, 90.0f), 100'000.0f); // Behind the camera
			}
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_PictureSize, c_PictureSize);
			const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.2f, 0.9f, -1.0f)); // Above the horizon, where a pixel is of one color
			const std::vector<glm::vec3> drawn = DrawPicture(gpu, renderer, scene, camera);
			const std::vector<glm::vec3> traced = TracePicture(gpu, renderer, scene, camera, PathOptions(64));
			float furthest = 0.0f;
			for (size_t pixel = 0; pixel < drawn.size(); pixel++)
			{
				for (int channel = 0; channel < 3; channel++)
				{
					REQUIRE(drawn[pixel][channel] > 0.0f);
					furthest = std::max(furthest, std::abs(traced[pixel][channel] / drawn[pixel][channel] - 1.0f));
				}
			}
			MESSAGE(fmt::format("{}: {:.2f}% apart at most", atmosphere ? "Atmosphere" : "Environment map", furthest * 100.0f));
			CHECK(furthest < 0.02f);
			CHECK(gpu.GetNewErrorCount() == 0);
			gpu.ReleaseFinished();
		}

		// A box seen from a corner: three faces, each lit by its own half of the map.
		Scene scene;
		AddNeutralPostProcess(scene);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.EnvironmentMap = map;
		sky.Intensity = c_Intensity;
		sky.Rotation = c_Rotation;
		constexpr float c_Albedo = 0.7f;
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(RoughSurface(glm::vec3(c_Albedo))), glm::vec3(0.0f), "Box");
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_PictureSize, c_PictureSize);
		const glm::vec3 from(4.0f, 3.5f, 5.0f);
		const SceneCamera camera = OrthographicLookAt(from, glm::vec3(0.0f), 2.0f);
		const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(2048));
		// The frame turns the direction, not the map (Scene.slang's RotateEnvironmentDirection).
		const glm::quat turn = glm::angleAxis(glm::radians(c_Rotation), glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::vec3 view = glm::normalize(from);
		for (const glm::vec3& normal : { glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f) })
		{
			std::mt19937 generator(7);
			glm::dvec3 sum(0.0);
			constexpr uint32_t c_Directions = 200'000;
			for (uint32_t index = 0; index < c_Directions; index++)
			{
				const glm::vec3 direction = SampleCosine(generator, normal);
				sum += glm::dvec3(GetRoughWeight(glm::vec3(c_Albedo), normal, view, direction) * GetSkyLuminance(turn * direction) * c_Intensity);
			}
			const glm::vec3 expected = glm::vec3(sum / static_cast<double>(c_Directions));
			const glm::uvec2 center = ProjectToPixel(camera, normal * 0.5f, c_PictureSize);
			glm::vec3 seen(0.0f);
			for (uint32_t index = 0; index < 25; index++)
				seen += picture[static_cast<size_t>(center.y - 2 + index / 5) * c_PictureSize + center.x - 2 + index % 5] / 25.0f;
			MESSAGE(fmt::format("Face ({} {} {}): {:.3f} {:.3f} {:.3f} nits, the CPU {:.3f} {:.3f} {:.3f}", normal.x, normal.y, normal.z, seen.r, seen.g, seen.b, expected.r,
				expected.g, expected.b));
			for (int channel = 0; channel < 3; channel++)
				CHECK(std::abs(seen[channel] / expected[channel] - 1.0f) < 0.02f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The sun's shadow lies where its disk is hidden, with its penumbra, and is gone when the sun casts none")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		constexpr uint32_t c_PictureSize = 64;
		constexpr float c_Softness = 6.0f;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddDarkSky(scene);
		const glm::vec3 travels = SunDirection(40.0f, 20.0f);
		Entity sun = AddSun(scene, travels, 50'000.0f);
		sun.GetComponent<DirectionalLightComponent>().ShadowSoftness = c_Softness;
		AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(RoughSurface(glm::vec3(0.5f))), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale =
			glm::vec3(20.0f, 1.0f, 20.0f);
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor({ 0.0f, 0.0f, 0.0f, 1.0f })), glm::vec3(0.0f, 0.5f, 0.0f), "Box");
		const SceneCamera camera = LookAt(glm::vec3(-1.0f, 5.0f, 0.01f), glm::vec3(-1.0f, 0.0f, 0.0f), 1.0f, 40.0f);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_PictureSize, c_PictureSize);
		const std::vector<glm::vec3> shadowed = TracePicture(gpu, renderer, scene, camera, PathOptions(512));
		sun.GetComponent<DirectionalLightComponent>().CastShadows = false;
		sun.MarkModified<DirectionalLightComponent>();
		const std::vector<glm::vec3> lit = TracePicture(gpu, renderer, scene, camera, PathOptions(512));
		const std::vector<glm::vec3> drawn = DrawPicture(gpu, renderer, scene, camera); // Without its shadow as well

		// The share of the sun's disk each pixel's point sees past the box, by the slabs a ray crosses.
		const glm::vec3 toSun = -travels;
		const glm::vec3 across = glm::normalize(glm::cross(toSun, glm::vec3(0.0f, 1.0f, 0.0f)));
		const glm::vec3 up = glm::cross(across, toSun);
		const float tangent = std::tan(glm::radians(c_Softness * 0.5f));
		std::mt19937 generator(3);
		std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
		uint32_t dark = 0;
		uint32_t partly = 0;
		double difference = 0.0;
		float unshadowed = 0.0f;
		for (size_t pixel = 0; pixel < shadowed.size(); pixel++)
		{
			const glm::vec2 corner(static_cast<float>(pixel % c_PictureSize), static_cast<float>(pixel / c_PictureSize));
			// The box, and the pixels that hold some of it beside the floor.
			bool floor = true;
			for (int offset = 0; offset < 9 && floor; offset++)
			{
				const int x = std::clamp(static_cast<int>(pixel % c_PictureSize) + offset % 3 - 1, 0, static_cast<int>(c_PictureSize) - 1);
				const int y = std::clamp(static_cast<int>(pixel / c_PictureSize) + offset / 3 - 1, 0, static_cast<int>(c_PictureSize) - 1);
				floor = drawn[static_cast<size_t>(y) * c_PictureSize + x].g > 0.0f;
			}
			if (!floor)
				continue;
			constexpr uint32_t c_Rays = 512;
			uint32_t reached = 0;
			for (uint32_t index = 0; index < c_Rays; index++)
			{
				const PixelRay ray = GetPixelRay(camera, corner + glm::vec2(uniform(generator), uniform(generator)), glm::vec2(static_cast<float>(c_PictureSize)));
				const glm::vec3 position = ray.Origin - ray.Direction * (ray.Origin.y / ray.Direction.y);
				const float radius = std::sqrt(uniform(generator)) * tangent;
				const float angle = glm::two_pi<float>() * uniform(generator);
				const glm::vec3 direction = toSun + across * (radius * std::cos(angle)) + up * (radius * std::sin(angle));
				const glm::vec3 first = (glm::vec3(-0.5f, 0.0f, -0.5f) - position) / direction;
				const glm::vec3 second = (glm::vec3(0.5f, 1.0f, 0.5f) - position) / direction;
				const glm::vec3 enter = glm::min(first, second);
				const glm::vec3 leave = glm::max(first, second);
				const float entry = std::max({ enter.x, enter.y, enter.z, 0.0f });
				reached += entry >= std::min({ leave.x, leave.y, leave.z }) ? 1 : 0;
			}
			const float expected = static_cast<float>(reached) / c_Rays;
			const float seen = shadowed[pixel].g / lit[pixel].g;
			unshadowed = std::max(unshadowed, std::abs(lit[pixel].g / drawn[pixel].g - 1.0f));
			dark += expected == 0.0f ? 1 : 0;
			partly += expected > 0.1f && expected < 0.9f ? 1 : 0;
			difference = std::max(difference, static_cast<double>(std::abs(seen - expected)));
		}
		MESSAGE(fmt::format("Sun's shadow: {} pixels dark, {} partly, no pixel's share further than {:.3f} from the CPU's; without shadows {:.2f}% from the frame at most", dark, partly,
			difference, unshadowed * 100.0f));
		CHECK(dark > 40);
		CHECK(partly > 20);
		CHECK(difference < 0.12);
		CHECK(unshadowed < 0.02f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A smooth floor in the sun does not dot a rough wall beside it with single bright samples, and lights it no less")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddDarkSky(scene);
		constexpr float c_Elevation = 25.0f;
		constexpr float c_Illuminance = 10'000.0f;
		constexpr float c_Albedo = 0.8f;
		AddSun(scene, SunDirection(c_Elevation, 90.0f), c_Illuminance); // From behind the camera, onto the wall and the floor before it
		MaterialProperties puddle;
		puddle.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		puddle.Roughness = 0.08f;
		AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(puddle), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(200.0f, 1.0f, 200.0f);
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(RoughSurface(glm::vec3(c_Albedo))), glm::vec3(0.0f, 5.0f, -0.5f), "Wall").GetComponent<TransformComponent>().Scale =
			glm::vec3(100.0f, 10.0f, 1.0f);
		constexpr uint32_t c_PictureSize = 48;
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_PictureSize, c_PictureSize);
		const SceneCamera camera = OrthographicLookAt(glm::vec3(0.0f, 1.5f, 10.0f), glm::vec3(0.0f, 1.5f, 0.0f), 2.0f);
		std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(1024));
		const float mean = GetGreenMean(picture);
		std::sort(picture.begin(), picture.end(), [](const glm::vec3& a, const glm::vec3& b) { return a.g < b.g; });
		const float median = picture[picture.size() / 2].g;
		const float brightest = picture.back().g;
		// The wall meets the sun head on but for its height, and once more in the floor, which reflects Schlick's share of it.
		const float cosine = std::cos(glm::radians(c_Elevation));
		const float reflected = 0.04f + 0.96f * std::pow(1.0f - std::sin(glm::radians(c_Elevation)), 5.0f);
		const float expected = c_Albedo * c_Illuminance * cosine * (1.0f + reflected) / glm::pi<float>();
		MESSAGE(fmt::format("Wall beside a wet floor: mean {:.1f} nits (a mirror's {:.1f}), median {:.1f}, brightest {:.1f}", mean, expected, median, brightest));
		CHECK(std::abs(mean / expected - 1.0f) < 0.03f);
		CHECK(brightest < 1.25f * median);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A pane lets light through but for what it reflects, a blended surface all of it, metal none")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		constexpr float c_Luminance = 100.0f;
		const SceneCamera camera = OrthographicLookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f), 1.0f);
		const auto look = [&](const MaterialProperties* between)
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			AddDarkSky(scene);
			AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(Emitting(c_Luminance)), glm::vec3(0.0f, 0.0f, -2.0f), "Panel").GetComponent<TransformComponent>().Scale =
				glm::vec3(4.0f, 4.0f, 0.1f);
			if (between)
			{
				AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(*between), glm::vec3(0.0f), "Between").GetComponent<TransformComponent>().Scale = glm::vec3(3.0f, 3.0f, 0.2f);
			}
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(32, 32);
			std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(1024));
			glm::vec3 sum(0.0f);
			for (const glm::vec3& value : picture)
				sum += value / static_cast<float>(picture.size());
			return sum;
		};
		const glm::vec3 open = look(nullptr);
		CHECK(std::abs(open.g / c_Luminance - 1.0f) < 0.001f);
		MaterialProperties veil;
		veil.AlphaMode = MaterialAlphaMode::Blend;
		veil.BaseColor = glm::vec4(0.1f, 0.1f, 0.1f, 0.5f);
		CHECK(look(&veil) == open);
		// Glass keeps back the 4% it reflects, tints what passes once, and what it absorbs over its thickness.
		MaterialProperties pane;
		pane.Transmission = 1.0f;
		pane.Roughness = 0.0f;
		pane.BaseColor = glm::vec4(1.0f, 0.5f, 0.25f, 1.0f);
		const glm::vec3 tinted = look(&pane);
		CHECK(std::abs(tinted.r / (c_Luminance * 0.96f) - 1.0f) < 0.02f);
		CHECK(std::abs(tinted.g / (c_Luminance * 0.96f * 0.5f) - 1.0f) < 0.02f);
		CHECK(std::abs(tinted.b / (c_Luminance * 0.96f * 0.25f) - 1.0f) < 0.02f);
		// Metal whose material says it lets light through is metal: nothing of the panel, and nothing around it to mirror.
		MaterialProperties metal = pane;
		metal.Metallic = 1.0f;
		CHECK(look(&metal) == glm::vec3(0.0f));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A single-sided surface shines from its front, and what is hidden from the view still sends its light")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		// A glowing quad that faces +Z between two walls.
		Scene scene;
		AddNeutralPostProcess(scene);
		AddDarkSky(scene);
		Entity quad = AddMesh(scene, BuiltinAssets::QuadMesh, assets.AddMaterial(Glowing(glm::vec3(100.0f, 40.0f, 10.0f))), glm::vec3(0.0f), "Quad");
		const AssetHandle white = assets.AddMaterial(RoughSurface(glm::vec3(0.8f)));
		AddMesh(scene, BuiltinAssets::CubeMesh, white, glm::vec3(0.0f, 0.0f, 1.5f), "Front Wall").GetComponent<TransformComponent>().Scale = glm::vec3(3.0f, 3.0f, 1.0f);
		AddMesh(scene, BuiltinAssets::CubeMesh, white, glm::vec3(0.0f, 0.0f, -1.5f), "Back Wall").GetComponent<TransformComponent>().Scale = glm::vec3(3.0f, 3.0f, 1.0f);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(32, 32);
		const auto look = [&](const glm::vec3& from, const glm::vec3& at, uint32_t exclude = 0)
		{
			SceneRenderOptions options = PathOptions(256);
			options.ExcludeProxyBits = exclude;
			const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, OrthographicLookAt(from, at, 0.4f), options);
			glm::vec3 sum(0.0f);
			for (const glm::vec3& value : picture)
				sum += value / static_cast<float>(picture.size());
			return sum;
		};
		CHECK(std::abs(look(glm::vec3(0.0f, 0.0f, 0.5f), glm::vec3(0.0f)).r / 100.0f - 1.0f) < 0.001f);
		const glm::vec3 frontWall = look(glm::vec3(0.0f, 0.0f, 0.5f), glm::vec3(0.0f, 0.0f, 1.0f));
		CHECK(frontWall.r > 5.0f);
		// From behind the camera looks through it, onto the front wall; the back wall gets only what comes around the quad.
		const glm::vec3 through = look(glm::vec3(0.0f, 0.0f, -0.5f), glm::vec3(0.0f));
		CHECK(std::abs(through.r / frontWall.r - 1.0f) < 0.05f);
		CHECK(look(glm::vec3(0.0f, 0.0f, -0.5f), glm::vec3(0.0f, 0.0f, -1.0f)).r < 0.2f * frontWall.r);

		// Hidden for editing, the quad is gone from the picture, and its light is not.
		RenderScene::Get(scene).SetVisibilityBits(quad, ProxyVisibilityBits::EditorHidden);
		CHECK(look(glm::vec3(0.0f, 0.0f, 0.5f), glm::vec3(0.0f), ProxyVisibilityBits::EditorHidden).r < 5.0f);
		const glm::vec3 litByHidden = look(glm::vec3(0.0f, 0.0f, 0.5f), glm::vec3(0.0f, 0.0f, 1.0f), ProxyVisibilityBits::EditorHidden);
		CHECK(std::abs(litByHidden.r / frontWall.r - 1.0f) < 0.02f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A texture seen at a flat angle is as sharp as four times the pixels averaged show it, and no less than in the normal picture")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.AmbientColor = glm::vec3(1.0f);
		MaterialProperties checker = RoughSurface(glm::vec3(1.0f));
		checker.BaseColorMap = assets.Add(CreateChecker(256, 8), "Checker");
		checker.UVTiling = glm::vec2(20.0f);
		Entity floor = AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(checker), glm::vec3(0.0f), "Floor");
		floor.GetComponent<TransformComponent>().Scale = glm::vec3(40.0f, 1.0f, 40.0f);
		constexpr uint32_t c_PictureSize = 128;
		constexpr uint32_t c_Finer = 4;
		// About 80 degrees off the floor's normal in the middle.
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 5.7f), glm::vec3(0.3f, 0.0f, 0.0f), 1.0f, 20.0f);
		const auto trace = [&](uint32_t size, uint32_t samples)
		{
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(size, size);
			return TracePicture(gpu, renderer, scene, camera, PathOptions(samples));
		};
		const std::vector<glm::vec3> picture = trace(c_PictureSize, 512);
		const std::vector<glm::vec3> finer = trace(c_PictureSize * c_Finer, 32);
		std::vector<glm::vec3> averaged(picture.size(), glm::vec3(0.0f));
		for (size_t pixel = 0; pixel < finer.size(); pixel++)
		{
			const size_t x = pixel % (c_PictureSize * c_Finer) / c_Finer;
			const size_t y = pixel / (c_PictureSize * c_Finer) / c_Finer;
			averaged[y * c_PictureSize + x] += finer[pixel] / static_cast<float>(c_Finer * c_Finer);
		}
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_PictureSize, c_PictureSize);
		const std::vector<glm::vec3> drawn = DrawPicture(gpu, renderer, scene, camera);
		constexpr uint32_t c_First = c_PictureSize / 4;
		constexpr uint32_t c_End = c_PictureSize * 3 / 4;
		const float traced = GetContrast(picture, c_PictureSize, c_First, c_End);
		const float reference = GetContrast(averaged, c_PictureSize, c_First, c_End);
		const float normal = GetContrast(drawn, c_PictureSize, c_First, c_End);
		MESSAGE("Contrast at 80 degrees: ", traced, " traced, ", reference, " from 16 times the pixels, ", normal, " in the normal picture");
		CHECK(traced > 0.9f * reference);
		CHECK(traced < 1.1f * reference);
		CHECK(traced > 0.98f * normal);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Textures on their way are counted once each, start the picture again when they come, and give the same picture twice")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr AssetHandle c_Red = AssetHandle(0xA1201);
		constexpr AssetHandle c_Green = AssetHandle(0xA1202);
		const std::filesystem::path pack = WriteStreamingPack({
			StreamingPackAsset { c_GradientTextureHandle, AssetType::Texture, "Textures/Gradient.png", CookGradientTexture() },
			StreamingPackAsset { c_Red, AssetType::Texture, "Textures/Red.png", CookSolidTexture(64, { 200, 40, 40, 255 }) },
			StreamingPackAsset { c_Green, AssetType::Texture, "Textures/Green.png", CookSolidTexture(64, { 40, 200, 40, 255 }) } });
		std::vector<std::vector<glm::vec3>> pictures;
		for (uint32_t run = 0; run < 2; run++)
		{
			CAPTURE(run);
			std::string error;
			const Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack, &error);
			REQUIRE_MESSAGE(manager, error);
			AssetManager::SetActive(manager);
			{
				Scene scene;
				AddNeutralPostProcess(scene);
				scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(1.0f);
				// Four boxes of four materials over three textures.
				const AssetHandle maps[] = { c_GradientTextureHandle, c_Red, c_Green, c_Red };
				for (uint32_t index = 0; index < 4; index++)
				{
					MaterialProperties material = RoughSurface(glm::vec3(1.0f - 0.1f * static_cast<float>(index)));
					material.BaseColorMap = maps[index];
					AssetMetadata metadata;
					metadata.Name = fmt::format("Material {}", index);
					AddMesh(scene, BuiltinAssets::CubeMesh, manager->AddMemoryAsset(Material::Create(material), metadata), glm::vec3(static_cast<float>(index) * 1.2f - 1.8f, 0.0f, 0.0f),
						"Box");
				}
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(48, 48);
				const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 5.0f), glm::vec3(0.0f));
				const SceneRenderOptions options = PathOptions(32);
				// Nothing that loads is handed over while the manager is not updated.
				const std::vector<glm::vec3> without = TracePicture(gpu, renderer, scene, camera, options);
				CHECK(renderer.GetStats().RayScene.TexturesWaiting == 3);
				const uint64_t restarts = renderer.GetStats().PathTracing.Restarts;
				REQUIRE(RunFramesUntil(gpu, [&]()
				{
					manager->Update();
					REQUIRE(renderer.Render(scene, camera, nullptr, options));
					return renderer.GetStats().RayScene.TexturesWaiting == 0 && manager->GetStats().LoadingAssets == 0;
				}));
				CHECK(renderer.GetStats().PathTracing.Restarts > restarts);
				// Until the last level came.
				const auto start = std::chrono::steady_clock::now();
				auto changed = start;
				while (std::chrono::steady_clock::now() - changed < std::chrono::milliseconds(300))
				{
					REQUIRE(std::chrono::steady_clock::now() - start < std::chrono::seconds(60));
					manager->Update();
					const AssetManagerStats stats = manager->GetStats();
					if (stats.Detail.Reads > 0 || stats.Detail.Changes > 0)
						changed = std::chrono::steady_clock::now();
					REQUIRE(renderer.Render(scene, camera, nullptr, options));
					gpu.GetDevice().WaitForIdle();
					RunEmptyFrame(gpu);
				}
				pictures.push_back(TracePicture(gpu, renderer, scene, camera, options, [&]() { manager->Update(); }));
				CHECK(pictures.back() != without);
			}
			gpu.GetDevice().WaitForIdle();
			AssetManager::SetActive(nullptr);
		}
		CHECK(pictures[0] == pictures[1]);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A texture level that goes because only another view asked for it leaves the picture alone")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		std::string error;
		const Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(WriteGradientStreamingPack(), &error);
		REQUIRE_MESSAGE(manager, error);
		AssetManager::SetActive(manager);
		TextureStreamer* streamer = TextureStreamer::Find(*manager);
		REQUIRE(streamer);
		streamer->SetIdleDropSeconds(0.05);
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			AddDarkSky(scene);
			AddMesh(scene, BuiltinAssets::QuadMesh, c_GradientMaterialHandle, glm::vec3(0.0f), "Textured");
			SceneRendererSpecification specification = ExactSpecification();
			specification.TextureStreaming = true;
			specification.PrefetchDistance = 0.0f;
			SceneRenderer traced(specification);
			traced.SetViewportSize(64, 64);
			SceneRenderer close(specification);
			close.SetViewportSize(256, 256);
			const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f));
			const SceneCamera closeCamera = LookAt(glm::vec3(0.0f, 0.0f, 0.15f), glm::vec3(0.0f));
			const SceneRenderOptions options = PathOptions(8);
			const auto frame = [&](bool both)
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				manager->Update();
				REQUIRE(traced.Render(scene, camera, nullptr, options));
				if (both)
					REQUIRE(close.Render(scene, closeCamera));
				gpu.GetDevice().EndFrame();
				gpu.GetDevice().WaitForIdle();
			};
			const auto getLevel = [&]()
			{
				const Ref<Texture> texture = std::dynamic_pointer_cast<Texture>(manager->PeekLoadedAsset(c_GradientTextureHandle));
				return texture ? texture->GetResidentLevel() : c_GradientTextureMips;
			};
			const auto framesUntil = [&](bool both, const std::function<bool()>& condition)
			{
				const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
				while (std::chrono::steady_clock::now() < deadline)
				{
					frame(both);
					if (condition())
						return true;
				}
				return false;
			};
			// The view that stands close has every level come; the traced one needs a few of them.
			REQUIRE(framesUntil(true, [&]() { return getLevel() == 0 && Renderer::GetTextureTable().GetFadeCount() == 0; }));
			REQUIRE(framesUntil(true, [&]() { return traced.GetStats().PathTracing.Finished; }));
			const uint64_t restarts = traced.GetStats().PathTracing.Restarts;
			CHECK(framesUntil(false, [&]() { return getLevel() > 0; }));
			for (uint32_t index = 0; index < 5; index++)
				frame(false);
			CHECK(traced.GetStats().PathTracing.Restarts == restarts);
			CHECK(traced.GetStats().PathTracing.Finished);
			// As the Inspector edits a material: another one under the same handle, which no object noticed.
			MaterialProperties edited;
			edited.BaseColor = glm::vec4(0.2f, 0.4f, 0.6f, 1.0f);
			REQUIRE(manager->ReplaceLoadedAsset(c_GradientMaterialHandle, Material::Create(edited)));
			CHECK(framesUntil(false, [&]() { return traced.GetStats().PathTracing.Restarts > restarts; }));
		}
		gpu.GetDevice().WaitForIdle();
		AssetManager::SetActive(nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
