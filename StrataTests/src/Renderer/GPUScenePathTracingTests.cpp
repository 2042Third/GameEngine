#include <doctest/doctest.h>

#include "Renderer/GIScenes.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/RaySceneTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/ReferencePicture.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TAATestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Renderer/PathTracing.h"
#include "Strata/Renderer/SceneRenderer.h"

#include <glm/gtc/constants.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;
using namespace Strata::Tests::TAA;

// The path-traced view (SceneRenderOptions::PathTracing, RayTracing/PathTrace.comp).
namespace
{

	SceneRenderOptions PathOptions(uint32_t samples, float frameMilliseconds = 0.0f)
	{
		SceneRenderOptions options;
		options.HDROutput = true;
		options.PathTracing.Enabled = true;
		options.PathTracing.MaxSamples = samples;
		options.PathTracing.FrameMilliseconds = frameMilliseconds;
		return options;
	}

	// The finished picture in nits, row by row.
	std::vector<glm::vec3> TracePicture(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options)
	{
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			return renderer.GetStats().PathTracing.Finished;
		}));
		REQUIRE(renderer.GetStats().PathTracing.Shown);
		REQUIRE(renderer.GetStats().PathTracing.Samples == options.PathTracing.MaxSamples);
		std::vector<glm::vec3> picture = ReadHDR(renderer.GetHDRTexture());
		for (glm::vec3& value : picture)
			value /= renderer.GetStats().PreExposure;
		return picture;
	}

	std::vector<glm::vec3> DrawPicture(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera)
	{
		SceneRenderOptions options;
		options.HDROutput = true;
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			return renderer.GetStats().PendingAssets == 0;
		}));
		std::vector<glm::vec3> picture = ReadHDR(renderer.GetHDRTexture());
		for (glm::vec3& value : picture)
			value /= renderer.GetStats().PreExposure;
		return picture;
	}

	void AddDarkSky(Scene& scene)
	{
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.AmbientColor = glm::vec3(0.0f);
	}

	// Every material of the scene with no more mirror-like light than Schlick's term leaves, as the CPU's tracer models surfaces.
	void MakeDiffuse(Scene& scene, SceneTestAssets& assets)
	{
		for (const auto entity : scene.GetRegistry().view<MeshRendererComponent>())
		{
			MeshRendererComponent& renderer = scene.GetRegistry().get<MeshRendererComponent>(entity);
			const Ref<Material> material = assets.Manager->GetAsset<Material>(renderer.Material);
			REQUIRE(material);
			MaterialProperties properties = material->GetProperties();
			if (properties.Unlit)
				continue;
			properties.IOR = 1.0f;
			properties.Roughness = 1.0f;
			renderer.Material = assets.AddMaterial(properties);
			Entity(entity, &scene).MarkModified<MeshRendererComponent>();
		}
	}

	// The light (nits) a surface of MakeDiffuse's materials sends toward `view`, each bounce's path followed by the CPU: Lambert's
	// term and, unless `lambertian`, the lobe those materials keep. At a roughness of 1 and no reflectance straight on, the
	// renderer's lobe (GGX, height-correlated Smith) is F / (2 pi (NoL + NoV)) with F = (1 - VoH)^5, and Lambert's term keeps 1 - F.
	glm::vec3 TraceMaterial(const TriangleTracer& tracer, const TracePoint& point, const glm::vec3& surfaceAlbedo, const glm::vec3& towardEye, bool lambertian,
		uint32_t paths, uint32_t seed)
	{
		constexpr float c_Offset = 2e-4f;
		constexpr int c_MostBounces = 32;
		std::mt19937 generator(seed);
		std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
		glm::dvec3 sum(0.0);
		for (uint32_t path = 0; path < paths; path++)
		{
			glm::vec3 position = point.Point;
			glm::vec3 normal = point.Normal;
			glm::vec3 albedo = surfaceAlbedo;
			glm::vec3 view = towardEye;
			glm::vec3 throughput(1.0f);
			for (int bounce = 0; bounce < c_MostBounces; bounce++)
			{
				const float radius = std::sqrt(uniform(generator));
				const float angle = glm::two_pi<float>() * uniform(generator);
				const glm::vec3 axisX = glm::normalize(glm::cross(std::abs(normal.x) > 0.7f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f), normal));
				const float height = std::sqrt(std::max(1.0f - radius * radius, 0.0f));
				const glm::vec3 next = glm::normalize(axisX * (radius * std::cos(angle)) + glm::cross(normal, axisX) * (radius * std::sin(angle)) + normal * height);
				if (lambertian)
				{
					throughput *= albedo;
				}
				else
				{
					const float fresnel = std::pow(1.0f - std::clamp(glm::dot(view, glm::normalize(view + next)), 0.0f, 1.0f), 5.0f);
					const float cosines = std::max(glm::dot(normal, next), 0.0f) + std::max(glm::dot(normal, view), 0.0f);
					throughput *= albedo * (1.0f - fresnel) + fresnel / (2.0f * std::max(cosines, 1e-4f));
				}
				const std::optional<TraceHit> hit = tracer.Intersect(position + normal * c_Offset, next);
				if (!hit)
					break;
				sum += glm::dvec3(throughput * hit->Emission);
				if (hit->Albedo == glm::vec3(0.0f))
					break; // The lamp, or a face from behind
				position += normal * c_Offset + next * hit->Distance;
				normal = hit->Normal;
				albedo = hit->Albedo;
				view = -next;
			}
		}
		return glm::vec3(sum / static_cast<double>(paths));
	}

	// Without the pixels at the edges of what they show: the picture's samples lie all over a pixel, the CPU's at its center.
	PictureSurfaces WithoutEdges(const PictureSurfaces& surfaces)
	{
		PictureSurfaces inner = surfaces;
		const int width = static_cast<int>(surfaces.Size.x);
		const int height = static_cast<int>(surfaces.Size.y);
		for (int y = 0; y < height; y++)
		{
			for (int x = 0; x < width; x++)
			{
				const size_t pixel = static_cast<size_t>(y) * surfaces.Size.x + static_cast<size_t>(x);
				for (int neighbor = 0; neighbor < 9; neighbor++)
				{
					const int otherX = std::clamp(x + neighbor % 3 - 1, 0, width - 1);
					const int otherY = std::clamp(y + neighbor / 3 - 1, 0, height - 1);
					const size_t other = static_cast<size_t>(otherY) * surfaces.Size.x + static_cast<size_t>(otherX);
					const glm::vec3 between = surfaces.Points[other].Point - surfaces.Points[pixel].Point;
					if (surfaces.Kinds[other] != surfaces.Kinds[pixel] || std::abs(glm::dot(between, surfaces.Points[pixel].Normal)) > 0.01f)
						inner.Kinds[pixel] = PictureSurface::LeftOut;
				}
			}
		}
		return inner;
	}

	std::string Describe(const SceneRenderer& renderer)
	{
		return PathTracing::DescribeMissing(renderer.GetStats().PathTracing.Missing);
	}

}

TEST_SUITE("GPU.SceneRenderer.PathTracing")
{
	TEST_CASE("In a white furnace every surface sends back all the light it gets")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		constexpr uint32_t c_PictureSize = 32;
		const SceneCamera camera = OrthographicLookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f), 1.2f);
		for (const float metallic : { 0.0f, 1.0f })
		{
			for (const float roughness : { 0.0f, 0.5f, 1.0f })
			{
				CAPTURE(metallic);
				CAPTURE(roughness);
				Scene scene;
				AddNeutralPostProcess(scene);
				SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
				sky.AmbientColor = glm::vec3(1.0f);
				sky.Intensity = 1.0f;
				MaterialProperties white;
				white.Metallic = metallic;
				white.Roughness = roughness;
				AddMesh(scene, BuiltinAssets::SphereMesh, assets.AddMaterial(white), glm::vec3(0.0f), "Sphere");
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_PictureSize, c_PictureSize);
				const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(256, 1000.0f));
				// The ball's middle, out to three quarters of its radius.
				float sum = 0.0f;
				uint32_t pixels = 0;
				for (uint32_t y = 0; y < c_PictureSize; y++)
				{
					for (uint32_t x = 0; x < c_PictureSize; x++)
					{
						const glm::vec2 offset = (glm::vec2(static_cast<float>(x), static_cast<float>(y)) + 0.5f - c_PictureSize * 0.5f) * (1.2f / c_PictureSize);
						if (glm::length(offset) > 0.375f)
							continue;
						sum += picture[static_cast<size_t>(y) * c_PictureSize + x].g;
						pixels++;
					}
				}
				const float mean = sum / static_cast<float>(pixels);
				MESSAGE(fmt::format("Furnace, metallic {}, roughness {}: {:.4f} of the light", metallic, roughness, mean));
				CHECK(mean == doctest::Approx(1.0f).epsilon(0.03));
				CHECK(gpu.GetNewErrorCount() == 0);
				gpu.ReleaseFinished();
			}
		}
	}

	TEST_CASE("In a glowing box the light of every bounce adds up")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		constexpr float c_Albedo = 0.8f;
		constexpr float c_Luminance = 100.0f;
		BuildGlowingBox(scene, assets, glm::vec3(-2.0f), glm::vec3(2.0f), c_Albedo, c_Luminance);
		MakeDiffuse(scene, assets);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(32, 32);
		const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, LookAt(glm::vec3(0.5f, 0.2f, 0.4f), glm::vec3(-1.0f, -0.5f, -2.0f)), PathOptions(512, 1000.0f));
		float sum = 0.0f;
		for (const glm::vec3& value : picture)
			sum += value.g;
		const float mean = sum / static_cast<float>(picture.size());
		MESSAGE("Glowing box: ", mean, " nits of ", c_Luminance / (1.0f - c_Albedo));
		CHECK(mean == doctest::Approx(c_Luminance / (1.0f - c_Albedo)).epsilon(0.03));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Cornell box is lit as the CPU's reference lights it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets);
		AddDarkSky(scene);
		MakeDiffuse(scene, assets);
		constexpr uint32_t c_PictureSize = 48;
		const SceneCamera camera = CornellCamera(1.0f);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_PictureSize, c_PictureSize);
		const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(4096, 1000.0f));

		// The materials the renderer draws are not quite Lambertian, those of the reference pictures are: the CPU follows both kinds of
		// paths, so that the first can be held against the picture and the second against the reference.
		const TriangleTracer tracer = BuildTracer(scene);
		const PictureSurfaces surfaces = WithoutEdges(FindPictureSurfaces(tracer, camera, glm::uvec2(c_PictureSize)));
		constexpr uint32_t c_Paths = 1024;
		const ReferencePicture reference = TraceReferencePicture(tracer, surfaces, c_Paths, 0);
		std::vector<glm::vec3> expected(picture.size(), glm::vec3(0.0f));
		std::vector<glm::vec3> lambertian(picture.size(), glm::vec3(0.0f));
		ParallelFor(picture.size(), [&](size_t pixel)
		{
			if (surfaces.Kinds[pixel] != PictureSurface::Diffuse)
				return;
			const glm::vec3 towardEye = glm::normalize(camera.Position - surfaces.Points[pixel].Point);
			const uint32_t seed = static_cast<uint32_t>(pixel) + 1u;
			expected[pixel] = TraceMaterial(tracer, surfaces.Points[pixel], surfaces.Albedos[pixel], towardEye, false, c_Paths, seed);
			lambertian[pixel] = TraceMaterial(tracer, surfaces.Points[pixel], surfaces.Albedos[pixel], towardEye, true, c_Paths, seed);
		});
		glm::vec3 lambertianSum(0.0f);
		glm::vec3 referenceSum(0.0f);
		glm::vec3 tracedSum(0.0f);
		glm::vec3 expectedSum(0.0f);
		// Pixel by pixel through the average over a surface's neighbors, which takes the CPU's noise down and the light's shape not.
		constexpr uint32_t c_AverageRadius = 2;
		const std::vector<glm::vec3> tracedAverages = AverageOnSurface(surfaces, picture, c_AverageRadius);
		const std::vector<glm::vec3> expectedAverages = AverageOnSurface(surfaces, expected, c_AverageRadius);
		std::vector<float> ratios;
		size_t red = 0;
		size_t green = 0;
		for (size_t pixel = 0; pixel < picture.size(); pixel++)
		{
			if (surfaces.Kinds[pixel] != PictureSurface::Diffuse)
				continue;
			const glm::vec3 albedo = surfaces.Albedos[pixel];
			lambertianSum += lambertian[pixel];
			referenceSum += reference.Values[pixel] * albedo;
			tracedSum += picture[pixel];
			expectedSum += expected[pixel];
			REQUIRE(expectedAverages[pixel].r > 0.0f);
			ratios.push_back(tracedAverages[pixel].r / expectedAverages[pixel].r);
			red += albedo.r > 3.0f * albedo.g ? 1u : 0u;
			green += albedo.g > 2.0f * albedo.r ? 1u : 0u;
		}
		REQUIRE(ratios.size() > picture.size() / 2);
		CHECK(red > 50);
		CHECK(green > 50);
		std::sort(ratios.begin(), ratios.end());
		const float median = ratios[ratios.size() / 2];
		const double within = static_cast<double>(std::count_if(ratios.begin(), ratios.end(), [](float ratio) { return std::abs(ratio - 1.0f) < 0.1f; })) /
			static_cast<double>(ratios.size());
		const glm::vec3 check = lambertianSum / referenceSum;
		const glm::vec3 whole = tracedSum / expectedSum;
		MESSAGE(fmt::format("Cornell box: {:.4f} {:.4f} {:.4f} of the CPU's light, median {:.4f}, {:.3f} of {} pixels within 10%; the CPU's Lambertian light {:.4f} {:.4f} {:.4f} of "
			"the reference picture's", whole.r, whole.g, whole.b, median, within, ratios.size(), check.r, check.g, check.b));
		for (int channel = 0; channel < 3; channel++)
		{
			CHECK(check[channel] == doctest::Approx(1.0f).epsilon(0.02));
			CHECK(whole[channel] == doctest::Approx(1.0f).epsilon(0.03));
		}
		CHECK(median == doctest::Approx(1.0f).epsilon(0.03));
		CHECK(within > 0.9);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The sun's direct light is the frame's")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 5.0f), glm::vec3(0.0f));
		for (const float metallic : { 0.0f, 1.0f })
		{
			CAPTURE(metallic);
			// One plane under a black sky: nothing bounces, so the light is the sun's alone.
			Scene scene;
			AddNeutralPostProcess(scene);
			AddDarkSky(scene);
			AddSun(scene, SunDirection(40.0f, 200.0f), 50'000.0f);
			MaterialProperties floor;
			floor.BaseColor = glm::vec4(0.6f, 0.4f, 0.2f, 1.0f);
			floor.Metallic = metallic;
			floor.Roughness = 0.5f;
			AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(floor), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(60.0f, 1.0f, 60.0f);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(48, 48);
			const std::vector<glm::vec3> drawn = DrawPicture(gpu, renderer, scene, camera);
			const std::vector<glm::vec3> traced = TracePicture(gpu, renderer, scene, camera, PathOptions(64, 1000.0f));
			float largest = 0.0f;
			size_t lit = 0;
			for (size_t pixel = 48 * 24; pixel < drawn.size(); pixel++) // The lower half: floor alone
			{
				REQUIRE(drawn[pixel].g > 0.0f);
				largest = std::max(largest, std::abs(traced[pixel].g / drawn[pixel].g - 1.0f));
				lit++;
			}
			MESSAGE("Sun, metallic ", metallic, ": at most ", largest * 100.0f, "% apart over ", lit, " pixels");
			CHECK(largest < 0.02f);
			CHECK(gpu.GetNewErrorCount() == 0);
			gpu.ReleaseFinished();
		}
	}

	TEST_CASE("Two runs give the same picture, however their frames shared the samples")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets);
		std::vector<std::vector<uint16_t>> pictures;
		std::vector<uint32_t> most;
		for (const float milliseconds : { 0.0f, 0.0f, 1000.0f })
		{
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(64, 64);
			uint32_t mostSamples = 0;
			const SceneRenderOptions options = PathOptions(48, milliseconds);
			REQUIRE(RunFramesUntil(gpu, [&]()
			{
				REQUIRE(renderer.Render(scene, CornellCamera(1.0f), nullptr, options));
				mostSamples = std::max(mostSamples, renderer.GetStats().PathTracing.SamplesAdded);
				return renderer.GetStats().PathTracing.Finished;
			}));
			pictures.push_back(ReadHDRBits(renderer.GetHDRTexture()));
			most.push_back(mostSamples);
		}
		CHECK(most[0] == 1);
		if (gpu.GetDevice().GetInfo().SupportsTimestamps)
			CHECK(most[2] > 1);
		CHECK(pictures[0] == pictures[1]);
		CHECK(pictures[0] == pictures[2]);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The picture starts again when the scene, its light or the camera changes, and rests when it is finished")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets);
		Entity sun = AddSun(scene, SunDirection(50.0f, 160.0f), 20'000.0f);
		Entity box = scene.FindEntityByName("Tall Box");
		REQUIRE(box);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(64, 64);
		SceneCamera camera = CornellCamera(1.0f);
		const SceneRenderOptions options = PathOptions(4);
		const auto finish = [&]() { TracePicture(gpu, renderer, scene, camera, options); };
		const auto frame = [&]()
		{
			RunEmptyFrame(gpu);
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			return renderer.GetStats().PathTracing;
		};
		finish();
		const uint64_t restarts = renderer.GetStats().PathTracing.Restarts;
		const PathTracingStats rested = frame();
		CHECK(rested.Shown);
		CHECK(rested.SamplesAdded == 0);
		CHECK(rested.Samples == 4);
		CHECK(rested.Restarts == restarts);

		const auto restartsAfter = [&](const std::string& name, const std::function<void()>& change)
		{
			CAPTURE(name);
			finish();
			const uint64_t before = renderer.GetStats().PathTracing.Restarts;
			change();
			const PathTracingStats after = frame();
			CHECK(after.Restarts > before);
			CHECK(after.Samples < 4);
		};
		restartsAfter("the camera", [&]() { camera = CornellCamera(1.01f); });
		restartsAfter("an object", [&]()
		{
			box.GetComponent<TransformComponent>().Translation.x += 0.001f;
			box.MarkModified<TransformComponent>();
		});
		restartsAfter("a material", [&]()
		{
			box.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial({});
			box.MarkModified<MeshRendererComponent>();
		});
		restartsAfter("the sun", [&]()
		{
			sun.GetComponent<DirectionalLightComponent>().Intensity *= 1.01f;
			sun.MarkModified<DirectionalLightComponent>();
		});
		restartsAfter("an object hidden", [&]() { box.SetActive(false); });

		// The normal picture meanwhile keeps the samples, unless something changes.
		finish();
		SceneRenderOptions normal = options;
		normal.PathTracing.ShowNormal = true;
		normal.PathTracing.MaxSamples = 100;
		RunEmptyFrame(gpu);
		REQUIRE(renderer.Render(scene, camera, nullptr, normal));
		CHECK_FALSE(renderer.GetStats().PathTracing.Shown);
		CHECK(renderer.GetStats().PathTracing.Samples == 4);
		CHECK(renderer.GetStats().PathTracing.SamplesAdded == 0);
		CHECK(frame().Samples == 4);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A closed view costs nothing and holds nothing, and leaves the picture as it was")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(64, 64);
		const SceneCamera camera = CornellCamera(1.0f);
		SceneRenderOptions closed;
		closed.HDROutput = true;
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, closed));
			return renderer.GetStats().PendingAssets == 0;
		}));
		const std::vector<uint16_t> before = ReadHDRBits(renderer.GetHDRTexture());
		CHECK_FALSE(renderer.GetStats().PathTracing.Shown);
		CHECK(renderer.GetStats().PathTracing.Bytes == 0);
		CHECK_FALSE(renderer.GetRayTracingScene());
		if (HasRayQueries(gpu))
		{
			TracePicture(gpu, renderer, scene, camera, PathOptions(2));
			CHECK(renderer.GetStats().PathTracing.Bytes == uint64_t(64) * 64 * 16);
			CHECK(renderer.GetRayTracingScene());
			CHECK(ReadHDRBits(renderer.GetHDRTexture()) != before);
		}
		else
		{
			// Without ray tracing the option is ignored.
			REQUIRE(renderer.Render(scene, camera, nullptr, PathOptions(2)));
			CHECK_FALSE(renderer.GetStats().PathTracing.Shown);
		}
		REQUIRE(renderer.Render(scene, camera, nullptr, closed));
		CHECK_FALSE(renderer.GetStats().PathTracing.Shown);
		CHECK(renderer.GetStats().PathTracing.Bytes == 0);
		CHECK_FALSE(renderer.GetRayTracingScene());
		CHECK(ReadHDRBits(renderer.GetHDRTexture()) == before);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The view counts what the scene has that it leaves out")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(32, 32);
		const SceneCamera camera = CornellCamera(1.0f);
		const auto trace = [&]() { TracePicture(gpu, renderer, scene, camera, PathOptions(1)); return Describe(renderer); };
		CHECK(trace().empty());
		AddPointLight(scene, glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(1.0f), 100.0f, 10.0f);
		Entity spot = scene.CreateEntity("Spot");
		spot.AddComponent<SpotLightComponent>();
		Entity off = AddPointLight(scene, glm::vec3(1.0f, 2.0f, 0.0f), glm::vec3(1.0f), 100.0f, 10.0f);
		off.SetActive(false);
		CHECK(trace() == "2 lamps");
		scene.DestroyEntity(spot);
		MaterialProperties glass;
		glass.Transmission = 1.0f;
		Entity pane = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(glass), glm::vec3(0.0f, 1.0f, 1.0f), "Pane");
		MaterialProperties veil;
		veil.AlphaMode = MaterialAlphaMode::Blend;
		veil.BaseColor.a = 0.5f;
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(veil), glm::vec3(1.0f, 1.0f, 1.0f), "Veil");
		MaterialProperties lacquer;
		lacquer.Clearcoat = 1.0f;
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(lacquer), glm::vec3(-1.0f, 1.0f, 1.0f), "Lacquer");
		CHECK(trace() == "1 lamp, glass, see-through surfaces, clear coat");
		scene.DestroyEntity(pane);
		scene.CreateEntity("Fog").AddComponent<HeightFogComponent>();
		CHECK(trace() == "1 lamp, fog, see-through surfaces, clear coat");
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
