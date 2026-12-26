#include <doctest/doctest.h>

#include "Renderer/PathTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TextureStreamingTestUtils.h"
#include "Strata/Renderer/MaterialRipples.h"
#include "Strata/Renderer/RenderSceneGPU.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

// Moving ripples (MaterialProperties::Ripples, Include/MaterialTextures.slang's AddRipples): the forward pass, the prepass's surface
// target that reflections read and the path tracer tilt their normals by the waves MaterialRipples works out, at the scene's time.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = 128;

	// Water whose light the CPU follows exactly: rough, without a reflection of its own.
	MaterialProperties MatteWater()
	{
		MaterialProperties water;
		water.BaseColor = glm::vec4(0.8f, 0.8f, 0.8f, 1.0f);
		water.Roughness = 1.0f;
		water.Specular = 0.0f;
		water.Ripples = 0.6f;
		water.RippleSize = 1.5f;
		water.RippleDirection = 40.0f;
		return water;
	}

	Entity AddLake(Scene& scene, AssetHandle material, float size = 40.0f, const glm::vec3& at = glm::vec3(0.0f))
	{
		Entity lake = AddMesh(scene, BuiltinAssets::PlaneMesh, material, at, "Lake");
		lake.GetComponent<TransformComponent>().Scale = glm::vec3(size, 1.0f, size);
		lake.MarkModified<TransformComponent>();
		return lake;
	}

	// The normal of level rippling water at a place relative to the camera, from the CPU's waves with nothing filtered.
	glm::vec3 GetRippledNormal(const std::array<RenderData::RippleWave, MaterialRipples::c_WaveCount>& waves, const glm::dvec2& relative)
	{
		glm::dvec2 slope(0.0);
		for (const RenderData::RippleWave& wave : waves)
			slope += glm::dvec2(wave.x, wave.y) * (static_cast<double>(wave.z) * std::cos(wave.x * relative.x + wave.y * relative.y + wave.w));
		return glm::normalize(glm::vec3(-slope.x, 1.0f, -slope.y));
	}

	// Where a pixel's ray meets the level plane through the origin, relative to the camera.
	glm::dvec2 GetPlaceOnWater(const SceneCamera& camera, uint32_t x, uint32_t y, uint32_t size)
	{
		const glm::vec2 ndc((static_cast<float>(x) + 0.5f) / static_cast<float>(size) * 2.0f - 1.0f, 1.0f - (static_cast<float>(y) + 0.5f) / static_cast<float>(size) * 2.0f);
		const glm::vec3 view(ndc.x / camera.Projection[0][0], ndc.y / camera.Projection[1][1], -1.0f);
		const glm::dvec3 direction(glm::transpose(glm::mat3(camera.View)) * view);
		REQUIRE(direction.y < 0.0);
		const double distance = -static_cast<double>(camera.Position.y) / direction.y;
		return glm::dvec2(direction.x, direction.z) * distance;
	}

	glm::vec3 DecodeOctahedral(const glm::vec2& encoded)
	{
		glm::vec3 normal(encoded, 1.0f - std::abs(encoded.x) - std::abs(encoded.y));
		if (normal.z < 0.0f)
		{
			const glm::vec2 folded = (1.0f - glm::abs(glm::vec2(normal.y, normal.x))) * glm::vec2(normal.x >= 0.0f ? 1.0f : -1.0f, normal.y >= 0.0f ? 1.0f : -1.0f);
			normal = glm::vec3(folded, normal.z);
		}
		return glm::normalize(normal);
	}

	// Looks almost straight down from a few meters, so that every wave is many pixels long.
	SceneCamera LookDown(const glm::vec3& offset = glm::vec3(0.0f))
	{
		return LookAt(offset + glm::vec3(0.0f, 2.0f, 0.3f), offset);
	}

	void Play(Scene& scene, double seconds)
	{
		scene.OnRuntimeStart();
		while (scene.GetTime() < seconds)
			scene.OnUpdateRuntime(Timestep(0.05f));
	}

}

TEST_SUITE("GPU.SceneRenderer.Ripples")
{
	TEST_CASE("Light and what reflections read follow the same waves, those of the scene's time, on both draw paths")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::PlaneMesh));
		const MaterialProperties water = MatteWater();
		const glm::vec3 toSun = -SunDirection(35.0f, 200.0f);
		const SceneCamera camera = LookDown();
		std::vector<ReadbackImage> pictures;
		for (const double time : { 0.0, 1.5 })
		{
			CAPTURE(time);
			Scene scene;
			AddNeutralPostProcess(scene).ScreenSpaceReflections = true; // They need the surface target
			AddDarkSky(scene);
			AddSun(scene, -toSun, 3.0f, false);
			AddLake(scene, assets.AddMaterial(water));
			if (time > 0.0)
				Play(scene, time);
			std::array<RenderData::RippleWave, MaterialRipples::c_WaveCount> waves;
			MaterialRipples::Build(MaterialRipples::GetSettings(water), camera.Position, scene.GetTime(), waves);
			for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
			{
				CAPTURE(mode == GPUDrivenMode::Auto);
				SceneRendererSpecification specification = ExactSpecification();
				specification.GPUDriven = mode;
				specification.Quality.Reflections = ReflectionsQuality::SpatialHigh; // Without a jitter
				SceneRenderer renderer(specification);
				renderer.SetViewportSize(c_Size, c_Size);
				SceneRenderOptions options;
				options.PreExposure = 1.0f;
				for (int frame = 0; frame < 3; frame++)
					REQUIRE(renderer.Render(scene, camera, nullptr, options));
				REQUIRE(renderer.GetStats().GPUDriven == (mode == GPUDrivenMode::Auto));
				REQUIRE(renderer.GetSurfaceTexture());
				ReadbackImage surface;
				REQUIRE(Renderer::ReadTexture(renderer.GetSurfaceTexture(), surface));
				ReadbackImage color;
				REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), color));
				float worstNormal = 0.0f;
				float worstLight = 0.0f;
				float steepest = 0.0f;
				const glm::mat3 toWorld = glm::transpose(glm::mat3(camera.View));
				for (uint32_t y = 0; y < c_Size; y++)
				{
					for (uint32_t x = 0; x < c_Size; x++)
					{
						const glm::vec3 expected = GetRippledNormal(waves, GetPlaceOnWater(camera, x, y, c_Size));
						const glm::vec4 stored = ReadHalfTexel(surface, x, y);
						worstNormal = std::max(worstNormal, glm::length(toWorld * DecodeOctahedral(glm::vec2(stored)) - expected));
						const float lit = std::max(glm::dot(expected, toSun), 0.0f) * 0.8f * 3.0f / glm::pi<float>();
						worstLight = std::max(worstLight, std::abs(ReadHalfTexel(color, x, y).g - lit));
						steepest = std::max(steepest, 1.0f - expected.y);
					}
				}
				MESSAGE("at ", time, " s: normals at most ", worstNormal, " off, light ", worstLight, " of ", 3.0f * 0.8f / glm::pi<float>());
				CHECK(steepest > 0.03f); // 14 degrees
				CHECK(worstNormal < 0.03f); // The filter of the shortest waves
				CHECK(worstLight < 0.04f);
				pictures.push_back(color);
			}
		}
		REQUIRE(pictures.size() == 4);
		CHECK(pictures[0].Pixels == pictures[1].Pixels);
		CHECK(pictures[2].Pixels == pictures[3].Pixels);
		CHECK(pictures[0].Pixels != pictures[2].Pixels);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Ripples rest with the scene: the edited scene and a paused game show one picture, the next step another")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::PlaneMesh));
		Scene scene;
		AddNeutralPostProcess(scene);
		AddDarkSky(scene);
		AddSun(scene, SunDirection(35.0f, 200.0f), 3.0f, false);
		AddLake(scene, assets.AddMaterial(MatteWater()));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const auto draw = [&]() { return RenderToImage(renderer, scene, LookDown()); };
		draw();
		draw();
		const ReadbackImage edited = draw();
		scene.OnUpdateEditor(Timestep(0.5f));
		CHECK(MaxDifference(edited, draw()) == 0);
		scene.OnRuntimeStart();
		scene.OnUpdateRuntime(Timestep(0.1f));
		const ReadbackImage playing = draw();
		CHECK(MaxDifference(edited, playing) > 10);
		CHECK(MaxDifference(playing, draw()) == 0); // Paused: drawn again without an update
		scene.SetTimeScale(0.0f);
		scene.OnUpdateRuntime(Timestep(0.1f));
		CHECK(MaxDifference(playing, draw()) == 0);
		scene.SetTimeScale(1.0f);
		scene.OnUpdateRuntime(Timestep(0.1f));
		CHECK(MaxDifference(playing, draw()) > 10);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Only rippling water changes: other surfaces, box-projected ones too, are drawn as in a scene without it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::PlaneMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		std::vector<uint8_t> pixels;
		for (uint32_t texel = 0; texel < 64; texel++)
			AppendPixel(pixels, static_cast<uint8_t>(texel * 4), static_cast<uint8_t>(255 - texel * 3), static_cast<uint8_t>(texel * 37 % 256), 255);
		MaterialProperties surface;
		surface.Roughness = 0.6f;
		surface.BaseColorMap = assets.AddTexture(8, 8, pixels, TextureFormat::RGBA8);
		const AssetHandle mesh = assets.AddMaterial(surface);
		surface.UVProjection = MaterialUVProjection::BoxWorld;
		const AssetHandle world = assets.AddMaterial(surface);
		surface.UVProjection = MaterialUVProjection::BoxObject;
		const AssetHandle object = assets.AddMaterial(surface);
		// Rippling water that keeps its texture on a box projection too, beside the still surfaces and out of the picture in `without`.
		MaterialProperties water = MatteWater();
		water.UVProjection = MaterialUVProjection::BoxWorld;
		water.BaseColorMap = surface.BaseColorMap;
		const AssetHandle rippled = assets.AddMaterial(water);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 6.0f), glm::vec3(0.0f));
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			CAPTURE(mode == GPUDrivenMode::Auto);
			const auto render = [&](bool withWater, uint32_t* outDraws)
			{
				Scene scene;
				AddNeutralPostProcess(scene);
				AddSun(scene, SunDirection(35.0f, 200.0f), 3.0f);
				AddMesh(scene, BuiltinAssets::CubeMesh, mesh, glm::vec3(-2.0f, 0.5f, 0.0f), "Mesh");
				AddMesh(scene, BuiltinAssets::CubeMesh, world, glm::vec3(0.0f, 0.5f, 0.0f), "World");
				AddMesh(scene, BuiltinAssets::CubeMesh, object, glm::vec3(2.0f, 0.5f, 0.0f), "Object");
				if (withWater)
					AddLake(scene, rippled, 1.0f, glm::vec3(0.0f, 0.0f, 3.0f)).GetComponent<MeshRendererComponent>().CastShadows = false;
				SceneRendererSpecification specification = ExactSpecification();
				specification.GPUDriven = mode;
				SceneRenderer renderer(specification);
				renderer.SetViewportSize(c_Size, c_Size);
				ReadbackImage image;
				for (int frame = 0; frame < 3; frame++)
					image = RenderToImage(renderer, scene, camera);
				REQUIRE(renderer.GetStats().GPUDriven == (mode == GPUDrivenMode::Auto));
				*outDraws = GetDrawnCounts(renderer).Draws;
				return image;
			};
			uint32_t draws = 0;
			uint32_t drawsWithWater = 0;
			const ReadbackImage without = render(false, &draws);
			const ReadbackImage with = render(true, &drawsWithWater);
			CHECK(drawsWithWater > draws);
			uint32_t changed = 0;
			uint32_t elsewhere = 0;
			for (uint32_t y = 0; y < c_Size; y++)
			{
				for (uint32_t x = 0; x < c_Size; x++)
				{
					if (GetPixelRGBA8(without, x, y) == GetPixelRGBA8(with, x, y))
						continue;
					changed++;
					const glm::uvec2 nearCorner = ProjectToPixel(camera, glm::vec3(0.5f, 0.0f, 3.5f), c_Size);
					const glm::uvec2 farCorner = ProjectToPixel(camera, glm::vec3(-0.5f, 0.0f, 2.5f), c_Size);
					if (y + 1 < farCorner.y || y > nearCorner.y + 1)
						elsewhere++;
				}
			}
			CHECK(changed > 50);
			CHECK(elsewhere == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Water 20 kilometers from the origin ripples as finely as at the origin")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::PlaneMesh));
		const MaterialProperties water = MatteWater();
		const AssetHandle material = assets.AddMaterial(water);
		const glm::vec3 toSun = -SunDirection(35.0f, 200.0f);
		const glm::vec3 away(20'000.0f, 0.0f, -20'000.0f);
		Scene scene;
		AddNeutralPostProcess(scene);
		AddDarkSky(scene);
		AddSun(scene, -toSun, 3.0f, false);
		AddLake(scene, material, 40.0f, away);
		const SceneCamera camera = LookDown(away);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		for (int frame = 0; frame < 3; frame++)
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
		ReadbackImage color;
		REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), color));
		std::array<RenderData::RippleWave, MaterialRipples::c_WaveCount> waves;
		MaterialRipples::Build(MaterialRipples::GetSettings(water), camera.Position, 0.0, waves);
		float worst = 0.0f;
		for (uint32_t y = 0; y < c_Size; y++)
		{
			for (uint32_t x = 0; x < c_Size; x++)
			{
				const glm::vec3 expected = GetRippledNormal(waves, GetPlaceOnWater(camera, x, y, c_Size));
				worst = std::max(worst, std::abs(ReadHalfTexel(color, x, y).g - std::max(glm::dot(expected, toSun), 0.0f) * 0.8f * 3.0f / glm::pi<float>()));
			}
		}
		MESSAGE("light at most ", worst, " off, 20 km out");
		CHECK(worst < 0.04f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("From afar the waves a pixel cannot show make the water rougher instead of sparkling")
	{
		// The sun's highlight on polished water, seen so that a pixel spans meters: as bright on average as many samples of the waves
		// make it, and even from pixel to pixel.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::PlaneMesh));
		MaterialProperties water;
		water.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		water.Roughness = 0.05f;
		water.Ripples = 0.4f;
		water.RippleSize = 0.5f;
		const auto render = [&](const MaterialProperties& properties, uint32_t size)
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			AddDarkSky(scene);
			AddSun(scene, SunDirection(50.0f, 270.0f), 3.0f, false);
			AddLake(scene, assets.AddMaterial(properties), 400.0f);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(size, size);
			SceneRenderOptions options;
			options.PreExposure = 1.0f;
			for (int frame = 0; frame < 3; frame++)
				REQUIRE(renderer.Render(scene, LookAt(glm::vec3(0.0f, 60.0f, 50.0f), glm::vec3(0.0f), 1.0f, 40.0f), nullptr, options));
			ReadbackImage color;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), color));
			double sum = 0.0;
			double roughness = 0.0;
			for (uint32_t y = 0; y < size; y++)
			{
				for (uint32_t x = 0; x < size; x++)
				{
					const double value = ReadHalfTexel(color, x, y).g;
					sum += value;
					if (x > 0)
						roughness += std::abs(value - ReadHalfTexel(color, x - 1, y).g);
				}
			}
			const double pixels = static_cast<double>(size) * size;
			return std::pair(sum / pixels, roughness / pixels / std::max(sum / pixels, 1.0e-9));
		};
		constexpr uint32_t c_Small = 48;
		const auto [mean, unevenness] = render(water, c_Small);
		const auto [fineMean, fineUnevenness] = render(water, 2048);
		MaterialProperties still = water;
		still.Ripples = 0.0f;
		const auto [stillMean, stillUnevenness] = render(still, c_Small);
		MESSAGE("mean light ", mean, " (waves drawn finely ", fineMean, ", still water ", stillMean, "); neighboring pixels ", unevenness * 100.0, "% apart, drawn finely ",
			fineUnevenness * 100.0, "%");
		CHECK(mean > 0.8 * fineMean);
		CHECK(mean < 1.25 * fineMean);
		CHECK(unevenness < 0.2);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The path-traced picture of water is the normal one's, and starts again as its ripples move")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddDarkSky(scene);
		AddSun(scene, SunDirection(35.0f, 200.0f), 50'000.0f, false);
		Entity lake = AddLake(scene, assets.AddMaterial(MatteWater()));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(64, 64);
		const SceneCamera camera = LookDown();
		const std::vector<glm::vec3> drawn = DrawPicture(gpu, renderer, scene, camera);
		const std::vector<glm::vec3> traced = TracePicture(gpu, renderer, scene, camera, PathOptions(64));
		float worst = 0.0f;
		float least = drawn.front().g;
		float most = drawn.front().g;
		for (size_t pixel = 0; pixel < drawn.size(); pixel++)
		{
			worst = std::max(worst, std::abs(traced[pixel].g - drawn[pixel].g));
			least = std::min(least, drawn[pixel].g);
			most = std::max(most, drawn[pixel].g);
		}
		MESSAGE("light of ", least, " to ", most, " nits, at most ", worst, " apart");
		CHECK(most > 1.3f * least);
		CHECK(worst < 0.05f * most);

		scene.OnRuntimeStart();
		const auto finish = [&]() { return TracePicture(gpu, renderer, scene, camera, PathOptions(64)); };
		finish();
		uint64_t restarts = renderer.GetStats().PathTracing.Restarts;
		finish();
		CHECK(renderer.GetStats().PathTracing.Restarts == restarts); // Paused
		scene.OnUpdateRuntime(Timestep(0.05f));
		finish();
		CHECK(renderer.GetStats().PathTracing.Restarts == restarts + 1);
		// Without ripples the scene's time leaves the picture alone.
		lake.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(MaterialProperties {});
		lake.MarkModified<MeshRendererComponent>();
		finish();
		restarts = renderer.GetStats().PathTracing.Restarts;
		scene.OnUpdateRuntime(Timestep(0.05f));
		finish();
		CHECK(renderer.GetStats().PathTracing.Restarts == restarts);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
