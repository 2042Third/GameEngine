#include <doctest/doctest.h>

#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Renderer/CharacterSceneTestUtils.h"
#include "Renderer/GIScenes.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/MeshTestUtils.h"
#include "Renderer/PathTracingTestUtils.h"
#include "Renderer/RaySceneTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/ReferencePicture.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TAATestUtils.h"
#include "Renderer/TransientLightTestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "VFX/ParticleRenderFixtures.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Renderer/PathTracing.h"
#include "Strata/Renderer/RayTracingCharacters.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/SceneRenderer.h"

#include <glm/gtc/constants.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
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
	// term and, unless `lambertian`, the lobe those materials keep (GetRoughWeight).
	glm::vec3 TraceMaterial(const TriangleTracer& tracer, const TracePoint& point, const glm::vec3& surfaceAlbedo, const glm::vec3& towardEye, bool lambertian,
		uint32_t paths, uint32_t seed)
	{
		constexpr float c_Offset = 2e-4f;
		constexpr int c_MostBounces = 32;
		std::mt19937 generator(seed);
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
				const glm::vec3 next = SampleCosine(generator, normal);
				throughput *= lambertian ? albedo : GetRoughWeight(albedo, normal, view, next);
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

	// The displayed picture: tone mapped and through its exposure, as an editor or a tool shows it.
	ReadbackImage ReadDisplayed(const SceneRenderer& renderer)
	{
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetOutputTexture(), image));
		return image;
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
				const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(256));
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
				// A tracer never makes light. A rough metal loses some to the lobe's directions below the horizon.
				CHECK(mean > (roughness < 1.0f ? 0.99f : 0.97f));
				CHECK(mean < 1.005f);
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
		const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, LookAt(glm::vec3(0.5f, 0.2f, 0.4f), glm::vec3(-1.0f, -0.5f, -2.0f)), PathOptions(512));
		float sum = 0.0f;
		for (const glm::vec3& value : picture)
			sum += value.g;
		const float mean = sum / static_cast<float>(picture.size());
		MESSAGE("Glowing box: ", mean, " nits of ", c_Luminance / (1.0f - c_Albedo));
		CHECK(std::abs(mean / (c_Luminance / (1.0f - c_Albedo)) - 1.0f) < 0.01f);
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
		const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(4096));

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
			CHECK(std::abs(check[channel] - 1.0f) < 0.015f);
			CHECK(std::abs(whole[channel] - 1.0f) < 0.015f);
		}
		CHECK(std::abs(median - 1.0f) < 0.015f);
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
			const std::vector<glm::vec3> traced = TracePicture(gpu, renderer, scene, camera, PathOptions(64));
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
		Entity sky = scene.CreateEntity("Sky");
		sky.AddComponent<SkyLightComponent>();
		Entity box = scene.FindEntityByName("Tall Box");
		REQUIRE(box);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(64, 64);
		SceneCamera camera = CornellCamera(1.0f);
		SceneRenderOptions options = PathOptions(4, 0.0f);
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
		restartsAfter("the camera's lens", [&]() { camera = CornellCamera(1.01f); });
		restartsAfter("the camera moved without a turn", [&]()
		{
			const glm::vec3 offset(0.01f, 0.0f, 0.0f);
			camera.Position += offset;
			camera.View = glm::translate(camera.View, -offset);
		});
		restartsAfter("the color behind everything", [&]() { camera.ClearColor = glm::vec4(0.1f, 0.2f, 0.3f, 1.0f); });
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
		restartsAfter("the sun turned", [&]()
		{
			sun.GetComponent<TransformComponent>().Rotation = Math::LookRotation(SunDirection(50.0f, 161.0f));
			sun.MarkModified<TransformComponent>();
		});
		restartsAfter("the sun's shadows", [&]()
		{
			sun.GetComponent<DirectionalLightComponent>().CastShadows = false;
			sun.MarkModified<DirectionalLightComponent>();
		});
		restartsAfter("the sun's shadows again", [&]()
		{
			sun.GetComponent<DirectionalLightComponent>().CastShadows = true;
			sun.MarkModified<DirectionalLightComponent>();
		});
		SkyLightComponent& skyLight = sky.GetComponent<SkyLightComponent>();
		const auto changesSky = [&](const std::string& name, const std::function<void()>& change)
		{
			restartsAfter(name, [&]()
			{
				change();
				sky.MarkModified<SkyLightComponent>();
			});
		};
		changesSky("the sky's color", [&]() { skyLight.AmbientColor *= 2.0f; });
		changesSky("an environment map", [&]()
		{
			skyLight.EnvironmentMap = assets.Add(CreateEnvironmentTexture(glm::vec3(2.0f), glm::vec3(1.0f)), "Sky");
		});
		changesSky("another environment map", [&]()
		{
			skyLight.EnvironmentMap = assets.Add(CreateEnvironmentTexture(glm::vec3(1.0f), glm::vec3(2.0f)), "Other Sky");
		});
		changesSky("the sky's intensity", [&]() { skyLight.Intensity = 1.5f; });
		changesSky("the sky's rotation", [&]() { skyLight.Rotation = 10.0f; });
		changesSky("the background's blur", [&]() { skyLight.BackgroundBlur = 0.5f; });
		changesSky("the background hidden", [&]() { skyLight.ShowBackground = false; });
		Entity lamp;
		restartsAfter("a lamp", [&]() { lamp = AddPointLight(scene, glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(1.0f), 10.0f, 5.0f); });
		restartsAfter("a lamp's light", [&]()
		{
			lamp.GetComponent<PointLightComponent>().Intensity *= 1.01f;
			lamp.MarkModified<PointLightComponent>();
		});
		restartsAfter("a lamp switched off", [&]() { lamp.SetActive(false); });
		Entity fog;
		restartsAfter("fog", [&]()
		{
			fog = scene.CreateEntity("Fog");
			fog.AddComponent<HeightFogComponent>().ColorFromSky = false;
		});
		restartsAfter("the fog's color", [&]()
		{
			fog.GetComponent<HeightFogComponent>().Color = glm::vec3(0.9f, 0.2f, 0.1f);
			fog.MarkModified<HeightFogComponent>();
		});
		restartsAfter("the fog's opacity", [&]()
		{
			fog.GetComponent<HeightFogComponent>().MaxOpacity = 0.5f;
			fog.MarkModified<HeightFogComponent>();
		});
		restartsAfter("a room, which has no fog", [&]()
		{
			ReflectionProbeComponent& room = scene.CreateEntity("Room").AddComponent<ReflectionProbeComponent>();
			room.Extents = glm::vec3(1.0f);
			room.Room = true;
		});
		// A flame's flicker is the particles', which the view leaves out: the picture rests.
		{
			float intensity = 10.0f;
			uint32_t flames = 1;
			ScopedTransientLightSource flame("Tests.PathTracingFlame", [&](const Scene& asked, std::vector<TransientLight>& outLights)
			{
				for (uint32_t index = 0; &asked == &scene && index < flames; index++)
				{
					TransientLight light;
					light.Key = index + 1;
					light.Intensity = intensity;
					outLights.push_back(light);
				}
			});
			REQUIRE(flame.IsRegistered());
			finish();
			const uint64_t before = renderer.GetStats().PathTracing.Restarts;
			for (uint32_t step = 0; step < 4; step++)
			{
				intensity *= 1.5f;
				flames++;
				const PathTracingStats flickered = frame();
				CHECK(flickered.Restarts == before);
				CHECK(flickered.Samples == 4);
			}
		}
		// Another size is another picture, whose restarts count from 0.
		finish();
		renderer.SetViewportSize(48, 48);
		CHECK(frame().Samples < 4);
		restartsAfter("an object hidden", [&]() { box.SetActive(false); });
		restartsAfter("what the view leaves out", [&]()
		{
			Entity ball = scene.CreateEntity("Marked");
			RenderScene::Get(scene).SetVisibilityBits(ball, ProxyVisibilityBits::EditorHidden);
			options.ExcludeProxyBits = ProxyVisibilityBits::EditorHidden;
		});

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
		// A change meanwhile takes them, though nobody sees it.
		sun.GetComponent<DirectionalLightComponent>().Intensity *= 1.01f;
		sun.MarkModified<DirectionalLightComponent>();
		RunEmptyFrame(gpu);
		REQUIRE(renderer.Render(scene, camera, nullptr, normal));
		CHECK(renderer.GetStats().PathTracing.Samples == 0);
		CHECK_FALSE(renderer.GetStats().PathTracing.Finished);
		finish();
		// Fewer samples than there are: finished, and nothing is thrown away. None at all are one.
		SceneRenderOptions fewer = options;
		fewer.PathTracing.MaxSamples = 0;
		RunEmptyFrame(gpu);
		REQUIRE(renderer.Render(scene, camera, nullptr, fewer));
		CHECK(renderer.GetStats().PathTracing.Finished);
		CHECK(renderer.GetStats().PathTracing.MaxSamples == 1);
		CHECK(renderer.GetStats().PathTracing.SamplesAdded == 0);
		CHECK(renderer.GetStats().PathTracing.Samples == 4);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Under an atmosphere the picture finishes and rests")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddSun(scene, SunDirection(40.0f, 200.0f), 100'000.0f);
		Entity sky = scene.CreateEntity("Sky");
		sky.AddComponent<SkyLightComponent>().Source = SkyLightSource::Atmosphere;
		sky.GetComponent<SkyLightComponent>().AerialPerspective = true;
		AddMesh(scene, BuiltinAssets::SphereMesh, assets.AddMaterial({}), glm::vec3(0.0f), "Ball");
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(48, 48);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.5f, 3.0f), glm::vec3(0.0f));
		const SceneRenderOptions options = PathOptions(8, 0.0f);
		TracePicture(gpu, renderer, scene, camera, options);
		const uint64_t restarts = renderer.GetStats().PathTracing.Restarts;
		for (uint32_t frame = 0; frame < 20; frame++)
		{
			RunEmptyFrame(gpu);
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			CHECK(renderer.GetStats().PathTracing.Finished);
			CHECK(renderer.GetStats().PathTracing.SamplesAdded == 0);
		}
		CHECK(renderer.GetStats().PathTracing.Restarts == restarts);
		// Thicker haze is another picture, though the sky keeps its tables.
		sky.GetComponent<SkyLightComponent>().AerialPerspectiveScale = 8.0f;
		sky.MarkModified<SkyLightComponent>();
		RunEmptyFrame(gpu);
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		CHECK(renderer.GetStats().PathTracing.Restarts > restarts);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Objects that reach the GPU over several frames start the picture again until the last is there")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets);
		// Rays know the backlog's mesh already: only its objects are new, which no version tells of after the first frame.
		constexpr uint32_t c_Parts = 200;
		const AssetHandle parts = assets.Add(CreateCubeOfParts(1.0f, c_Parts, UUID::Null()), "Parts");
		AddMesh(scene, parts, UUID::Null(), glm::vec3(0.5f, 1.0f, 1.0f), "First").GetComponent<TransformComponent>().Scale = glm::vec3(0.2f);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(32, 32);
		const SceneCamera camera = CornellCamera(1.0f);
		const SceneRenderOptions options = PathOptions(64, 0.0f);
		TracePicture(gpu, renderer, scene, camera, options);
		AddUploadBacklog(scene, parts, c_Parts, glm::vec3(0.0f, 1.0f, 1.0f), 0.2f);
		uint32_t deferred = 0;
		uint32_t mixed = 0; // Frames that kept samples of a scene without all of its objects
		bool arriving = false;
		TracePicture(gpu, renderer, scene, camera, options, [&]()
		{
			const SceneRendererStats& stats = renderer.GetStats();
			deferred += stats.DeferredProxies > 0 ? 1 : 0;
			mixed += (stats.DeferredProxies > 0 || arriving) && stats.PathTracing.Samples > stats.PathTracing.SamplesAdded ? 1 : 0;
			arriving = stats.DeferredProxies > 0;
		});
		CHECK(deferred > 0);
		CHECK(mixed == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The displayed picture is the traced one, through the exposure of the normal one, with temporal anti-aliasing too")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		PostProcessComponent& postProcess = AddTemporalPostProcess(scene, TemporalAntiAliasingPreset::Original);
		postProcess.AutoExposure = true;
		postProcess.AutoExposureMinEV = -12.0f;
		postProcess.AutoExposureMaxEV = 16.0f;
		AddDarkSky(scene);
		AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(RoughSurface(glm::vec3(0.5f))), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale =
			glm::vec3(20.0f, 1.0f, 20.0f);
		// A lamp, which lights both pictures, on the left; a glowing panel, whose light the normal one lacks, on the right.
		AddPointLight(scene, glm::vec3(-1.5f, 1.0f, 0.0f), glm::vec3(1.0f), 200.0f, 4.0f);
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(Emitting(100.0f)), glm::vec3(1.8f, 0.5f, 0.0f), "Panel").GetComponent<TransformComponent>().Scale =
			glm::vec3(0.2f, 1.0f, 1.0f);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 6.0f, 0.01f), glm::vec3(0.0f));
		constexpr uint32_t c_PictureSize = 64;
		std::array<ReadbackImage, 2> images; // The normal picture, the traced one
		std::array<SceneRendererStats, 2> stats;
		for (const bool traced : { false, true })
		{
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_PictureSize, c_PictureSize);
			SceneRenderOptions options = PathOptions(256);
			options.HDROutput = false;
			options.PathTracing.Enabled = traced;
			// Both long enough for the exposure to settle and come back.
			uint32_t settled = 0;
			REQUIRE(RunFramesUntil(gpu, [&]()
			{
				REQUIRE(renderer.Render(scene, camera, nullptr, options));
				const SceneRendererStats& frame = renderer.GetStats();
				settled = frame.PreExposureSettled && frame.PendingAssets == 0 && (!traced || frame.PathTracing.Finished) ? settled + 1 : 0;
				return settled > 60;
			}));
			CHECK(renderer.GetStats().PathTracing.Shown == traced);
			images[traced ? 1 : 0] = ReadDisplayed(renderer);
			stats[traced ? 1 : 0] = renderer.GetStats();
		}
		const auto brightness = [&](const glm::vec3& point, size_t image)
		{
			const glm::uvec2 pixel = ProjectToPixel(camera, point, c_PictureSize);
			return static_cast<int>(GetPixelRGBA8(images[image], pixel.x, pixel.y).g);
		};
		const glm::vec3 underLamp(-1.5f, 0.0f, 0.0f);
		const glm::vec3 besidePanel(1.4f, 0.0f, 0.0f);
		MESSAGE("Under the lamp ", brightness(underLamp, 0), " normal, ", brightness(underLamp, 1), " traced; beside the panel ", brightness(besidePanel, 0), " and ",
			brightness(besidePanel, 1));
		CHECK(brightness(underLamp, 0) > 60);
		CHECK(std::abs(brightness(underLamp, 0) - brightness(underLamp, 1)) <= 8);
		CHECK(brightness(besidePanel, 1) > 2 * brightness(besidePanel, 0) + 20);
		REQUIRE(stats[0].ExposureLog2Luminance.has_value());
		REQUIRE(stats[1].ExposureLog2Luminance.has_value());
		CHECK(std::abs(*stats[1].ExposureLog2Luminance - *stats[0].ExposureLog2Luminance) < 0.02f);
		CHECK(std::abs(stats[1].PreExposure / stats[0].PreExposure - 1.0f) < 0.02f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The view and a tool's rays share one frame's scene")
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
		const std::vector<glm::vec3> alone = TracePicture(gpu, renderer, scene, camera, PathOptions(16));
		const std::vector<RenderData::RayQueryInput> queries = { MakeQuery(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f)) };
		SceneRenderOptions options = RayOptions(queries);
		options.HDROutput = true;
		options.PathTracing = PathOptions(16).PathTracing;
		SceneRenderer both(ExactSpecification());
		both.SetViewportSize(32, 32);
		CHECK(TracePicture(gpu, both, scene, camera, options) == alone);
		const std::vector<RenderData::RayQueryResult> results = ReadRayResults(gpu, both, queries.size());
		REQUIRE(results.size() == 1);
		CHECK(results[0].IsHit());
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
		const auto trace = [&]()
		{
			// The glowing panel lights the box, whatever else is missing: never a black picture.
			float sum = 0.0f;
			for (const glm::vec3& value : TracePicture(gpu, renderer, scene, camera, PathOptions(8)))
				sum += value.g;
			CHECK(sum > 0.0f);
			return DescribeMissing(renderer);
		};
		CHECK(trace().empty());
		// Lamps, fog and the sky's sun are in the picture.
		AddPointLight(scene, glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(1.0f), 100.0f, 10.0f);
		scene.CreateEntity("Spot").AddComponent<SpotLightComponent>();
		scene.CreateEntity("Rect").AddComponent<RectLightComponent>();
		scene.CreateEntity("Fog").AddComponent<HeightFogComponent>();
		CHECK(trace().empty());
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
		CHECK(trace() == "refraction in glass, see-through surfaces, clear coat");
		scene.DestroyEntity(pane);
		CHECK(trace() == "see-through surfaces, clear coat");
		// Metal lets no light through, whatever its transmission says; a map of dirt in the corners is left out on purpose.
		MaterialProperties metal;
		metal.Metallic = 1.0f;
		metal.Transmission = 1.0f;
		metal.OcclusionMap = assets.AddSolidTexture({ 128, 128, 128, 255 }, TextureFormat::RGBA8);
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(metal), glm::vec3(0.0f, 1.0f, 1.5f), "Metal");
		CHECK(trace() == "see-through surfaces, clear coat, occlusion maps (on purpose)");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The view names no character it traces, but decals and particles")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		VFX::ParticleScene particles(VFX::MakeEffect(nlohmann::json::object()));
		particles.Add(glm::vec3(0.0f, 1.0f, 0.0f), 0.2f, glm::vec4(1.0f));
		VFX::ScopedSimulation simulation(particles.Simulation);
		Scene& scene = particles.SceneData;
		AddSun(scene, SunDirection(20.0f, 270.0f), 100'000.0f);
		Entity sky = scene.CreateEntity("Sky");
		sky.AddComponent<SkyLightComponent>().Source = SkyLightSource::Atmosphere;
		Entity decal = scene.CreateEntity("Stain");
		decal.AddComponent<DecalComponent>().Material = assets.AddMaterial({});
		// An effect's own light goes with its particles.
		ScopedTransientLightSource flame("Tests.PathTracing", [&scene](const Scene& asked, std::vector<TransientLight>& outLights)
		{
			if (&asked != &scene)
				return;
			TransientLight light;
			light.Key = 1;
			light.Intensity = 100.0f;
			outLights.push_back(light);
		});
		REQUIRE(flame.IsRegistered());

		// One character of two meshes, a second one, one that is switched off and one that the view leaves out: rays meet them all.
		TestSkinningPoses poses;
		REQUIRE(scene.RegisterService<ISkinningPoses>(poses));
		const AssetHandle tube = assets.Add(CreateSkinnedTube(), "Tube");
		const auto addSkin = [&](const char* name, float x)
		{
			Entity entity = AddMesh(scene, tube, UUID::Null(), glm::vec3(x, 0.0f, 0.0f), name);
			entity.AddComponent<SkinComponent>().Animator = entity.GetUUID();
			return entity;
		};
		Entity body = addSkin("Body", -1.0f);
		addSkin("Coat", -1.0f).GetComponent<SkinComponent>().Animator = body.GetUUID();
		addSkin("Second", 1.0f);
		addSkin("Off", 2.0f).SetActive(false);
		Entity hidden = addSkin("Hidden", 3.0f);
		RenderScene::Get(scene).SetVisibilityBits(hidden, ProxyVisibilityBits::EditorHidden);

		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(32, 32);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 5.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		SceneRenderOptions options = PathOptions(1);
		options.ExcludeProxyBits = ProxyVisibilityBits::EditorHidden;
		// The number of particles comes back from the GPU frames later.
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			return renderer.GetStats().PathTracing.Missing[static_cast<size_t>(PathTracingGap::Particles)] > 0;
		}));
		CHECK(DescribeMissing(renderer) == "1 decal, particles and their light");
		CHECK(renderer.GetStats().RayScene.Characters.Characters == 4);
		// With the hidden character shown.
		scene.DestroyEntity(decal);
		options.ExcludeProxyBits = 0;
		RunEmptyFrame(gpu);
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		CHECK(DescribeMissing(renderer) == "particles and their light");
		scene.UnregisterService<ISkinningPoses>(poses);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Characters stand in the picture in their poses: a new pose starts it again, a structure built anew does not")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		// A glowing limb before nothing: the pixels it covers are its light, the others black.
		CharacterScene scene(assets, SkinSource(CreateSkinnedTube({ .Joints = 3, .RingsPerJoint = 6, .Sides = 12, .JointLength = 0.5f, .Radius = 0.2f })),
			assets.AddMaterial(Glowing(glm::vec3(100.0f))));
		AddDarkSky(scene.Contents);
		Entity limb = scene.Add(glm::vec3(0.0f));
		scene.SetPose(limb, SwayingChain(3, 0.0f, 0.5f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(64, 64);
		SceneCamera camera = LookAt(glm::vec3(0.0f, 0.5f, 3.0f), glm::vec3(0.0f, 0.5f, 0.0f));
		camera.ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		const SceneRenderOptions options = PathOptions(16);
		SceneRenderer referenceRenderer(ExactSpecification());
		referenceRenderer.SetViewportSize(64, 64);
		// Against the same picture of a mesh skinned on the CPU.
		const auto isPosed = [&]()
		{
			const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene.Contents, camera, options);
			CHECK(renderer.GetStats().RayScene.Characters.Characters == 1);
			CHECK(DescribeMissing(renderer).empty());
			const Ref<Scene> posed = scene.BuildReference();
			AddDarkSky(*posed);
			const std::vector<glm::vec3> reference = TracePicture(gpu, referenceRenderer, *posed, camera, options);
			uint32_t covered = 0;
			uint32_t different = 0;
			for (size_t pixel = 0; pixel < picture.size(); pixel++)
			{
				covered += reference[pixel].g > 50.0f ? 1u : 0u;
				// A sample at an edge may fall on either side of it.
				different += std::abs(picture[pixel].g - reference[pixel].g) > 100.0f / 16.0f * 1.5f ? 1u : 0u;
			}
			CHECK(covered > 150);
			CHECK(different == 0);
			return picture;
		};
		const auto frame = [&]()
		{
			RunEmptyFrame(gpu);
			REQUIRE(renderer.Render(scene.Contents, camera, nullptr, options));
			return renderer.GetStats().PathTracing;
		};
		const std::vector<glm::vec3> first = isPosed();
		scene.SetPose(limb, SwayingChain(3, 1.5f, 0.5f));
		const uint64_t before = renderer.GetStats().PathTracing.Restarts;
		CHECK(frame().Restarts == before + 1);
		const std::vector<glm::vec3> second = isPosed();
		CHECK(first != second);

		// At rest its structure is built anew once, some frames after it was refitted: the picture stays.
		const uint64_t rested = renderer.GetStats().PathTracing.Restarts;
		uint32_t builds = 0;
		for (uint32_t index = 0; index < c_CharacterRebuildFrames + 4; index++)
		{
			CHECK(frame().SamplesAdded == 0);
			builds += renderer.GetStats().RayScene.Characters.Builds;
		}
		CHECK(builds == 1);
		CHECK(renderer.GetStats().PathTracing.Restarts == rested);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Characters that rays meet a frame after they came start the picture again")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		CharacterScene scene(assets, SkinSource(CreateSkinnedTube({ .Joints = 2, .RingsPerJoint = 1, .Sides = 4, .JointLength = 0.5f, .Radius = 0.2f })));
		// More than a frame builds first structures for.
		constexpr uint32_t c_Late = 4;
		for (uint32_t index = 0; index < 1 + c_MaxCharacterFirstBuilds + c_Late; index++)
			scene.Add(glm::vec3(static_cast<float>(index), 0.0f, 0.0f)).SetActive(index == 0);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(32, 32);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.5f, 3.0f), glm::vec3(0.0f, 0.5f, 0.0f));
		const SceneRenderOptions options = PathOptions(4, 0.0f);
		TracePicture(gpu, renderer, scene.Contents, camera, options);
		const auto frame = [&]()
		{
			RunEmptyFrame(gpu);
			REQUIRE(renderer.Render(scene.Contents, camera, nullptr, options));
			return renderer.GetStats().PathTracing.Restarts;
		};
		for (Entity character : scene.Characters)
			character.SetActive(true);
		const uint64_t came = frame();
		CHECK(renderer.GetStats().RayScene.Characters.Waiting == c_Late);
		const uint64_t met = frame();
		CHECK(renderer.GetStats().RayScene.Characters.Waiting == 0);
		CHECK(met == came + 1);
		TracePicture(gpu, renderer, scene.Contents, camera, options);
		CHECK(renderer.GetStats().PathTracing.Restarts == met);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The view counts the character meshes beyond those rays meet")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		CharacterScene scene(assets, SkinSource(CreateSkinnedTube({ .Joints = 2, .RingsPerJoint = 1, .Sides = 4, .JointLength = 0.5f, .Radius = 0.2f })));
		for (uint32_t index = 0; index < RayTracingCharacters::c_MaxCharacters + 2; index++)
			scene.Add(glm::vec3(static_cast<float>(index), 0.0f, 0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(32, 32);
		TracePicture(gpu, renderer, scene.Contents, LookAt(glm::vec3(0.0f, 0.5f, 3.0f), glm::vec3(0.0f, 0.5f, 0.0f)), PathOptions(1));
		CHECK(DescribeMissing(renderer) == "2 character meshes beyond the nearest 64");
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
