#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Renderer/PlanarReflectionTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// How a surface shares its reflection out: between planes, screen-space reflections, probes and the sky, and as they come and go.

using namespace Strata;
using namespace Strata::Tests;
using PlanarState = PlanarReflectionOrder::State;

namespace
{

	constexpr uint32_t c_Size = 160;
	const glm::quat c_Flat = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	const glm::quat c_FacesFront = glm::angleAxis(glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f)); // +Z

	void AddBoxes(Scene& scene, SceneTestAssets& assets)
	{
		const glm::vec3 colors[] = { { 0.9f, 0.2f, 0.1f }, { 0.1f, 0.8f, 0.3f }, { 0.2f, 0.4f, 0.9f }, { 0.9f, 0.8f, 0.2f } };
		for (int index = 0; index < 8; index++)
		{
			Entity box = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(colors[index % 4], 1.0f))),
				glm::vec3(-2.1f + 0.6f * static_cast<float>(index), 0.7f + 0.4f * static_cast<float>(index % 3), 0.2f + 0.6f * static_cast<float>(index % 2)), "Box");
			box.GetComponent<TransformComponent>().Scale = glm::vec3(0.35f, 0.5f, 0.35f);
			box.GetComponent<TransformComponent>().Rotation = glm::angleAxis(0.5f * static_cast<float>(index), glm::normalize(glm::vec3(0.2f, 1.0f, 0.3f)));
		}
	}

	void RenderUntilTraced(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options)
	{
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			return renderer.GetStats().TracedReflections;
		}));
	}

	// The largest difference in codes over some pixels.
	int CompareAt(const std::vector<glm::uvec2>& pixels, const ReadbackImage& a, const ReadbackImage& b)
	{
		int codes = 0;
		for (const glm::uvec2& pixel : pixels)
		{
			for (int channel = 0; channel < 3; channel++)
				codes = std::max(codes, std::abs(GetCode(ReadHalfTexel(a, pixel.x, pixel.y)[channel]) - GetCode(ReadHalfTexel(b, pixel.x, pixel.y)[channel])));
		}
		return codes;
	}

}

TEST_SUITE("GPU.SceneRenderer.PlanarReflections.Composition")
{
	TEST_CASE("The plane owns the pixels it shows whole, and what it leaves goes to screen-space reflections, then to the probes and the sky")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
		postProcess.ScreenSpaceReflectionsMaxRoughness = 1.0f;
		postProcess.ScreenSpaceReflectionsIntensity = 1.0f;
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.Source = SkyLightSource::Procedural;
		sky.ZenithColor = glm::vec3(0.1f, 0.2f, 0.4f);
		sky.HorizonColor = glm::vec3(0.1f, 0.2f, 0.4f);
		Entity wall = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(0.9f, 0.5f, 0.1f, 1.0f))), glm::vec3(0.0f, 1.0f, -3.5f), "Wall");
		wall.GetComponent<TransformComponent>().Scale = glm::vec3(8.0f, 2.0f, 1.0f);
		Entity mirror = AddMirror(scene, glm::vec3(-1.5f, 0.0f, 0.0f), c_Flat, glm::vec2(3.0f, 6.0f)); // The left half of the floor
		mirror.GetComponent<PlanarReflectionComponent>().BlendDistance = 1.0f;
		AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Flat, glm::vec2(6.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 2.0f, 5.0f), glm::vec3(0.0f, 0.0f, -0.5f));
		// A green probe around everything on demand, in place of the sky's reflection.
		const AssetHandle green = assets.Add(CreateEnvironmentTexture(glm::vec3(0.0f, 0.6f, 0.0f), glm::vec3(0.0f, 0.6f, 0.0f)), "Probe");
		Entity probe = scene.CreateEntity("Probe");
		ReflectionProbeComponent& probeComponent = probe.AddComponent<ReflectionProbeComponent>();
		probeComponent.Capture = green;
		probeComponent.Extents = glm::vec3(40.0f);
		for (const auto& [quality, probed] : { std::pair(ReflectionsQuality::Checkerboard, false), std::pair(ReflectionsQuality::Spatial, false),
				 std::pair(ReflectionsQuality::Spatial, true), std::pair(ReflectionsQuality::Traced, false) })
		{
			// Rays keep the same contract: the plane's pixels send none, and beside it they show what the plane does not.
			const bool rays = RendererQuality::IsTracedReflections(quality);
			if (rays && !gpu.GetDevice().GetInfo().SupportsRayQuery)
				continue;
			CAPTURE(static_cast<int>(quality));
			CAPTURE(probed);
			probe.SetActive(probed);
			const bool temporal = quality == ReflectionsQuality::Checkerboard; // It traces only where the TAA keeps a history
			postProcess.AntiAliasing = temporal;
			postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
			ReadbackImage traces[2]; // What the spatial trace found, without the plane and with it
			const auto render = [&, quality = quality, probed = probed, rays](bool planes, bool screen)
			{
				SceneRendererSpecification specification = MirrorSpecification(planes ? 1 : 0);
				specification.TemporalAntiAliasing = temporal;
				specification.Quality.Reflections = quality;
				postProcess.ScreenSpaceReflections = screen;
				SceneRenderer renderer(specification);
				renderer.SetViewportSize(c_Size, c_Size);
				SceneRenderOptions options;
				options.PreExposure = 1.0f;
				const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
				do
				{
					REQUIRE(renderer.Render(scene, camera, nullptr, options));
					if (renderer.GetStats().TracedReflectionsPending)
						RunEmptyFrame(gpu); // What rays meet is built between frames
				} while ((renderer.GetStats().ReflectionProbes != (probed ? 1u : 0u) || renderer.GetStats().ReflectionProbesPending > 0 || !renderer.GetStats().EnvironmentLighting
					|| renderer.GetStats().TracedReflectionsPending) && std::chrono::steady_clock::now() < deadline);
				CHECK(renderer.GetStats().ReflectionProbes == (probed ? 1u : 0u));
				for (int frame = 0; frame < (temporal ? 32 : 1); frame++)
					REQUIRE(renderer.Render(scene, camera, nullptr, options));
				if (screen && !temporal)
					traces[planes ? 1 : 0] = ReadColor(renderer.GetTracedReflectionTexture());
				CHECK(renderer.GetStats().ScreenSpaceReflections == (screen && !rays));
				CHECK(renderer.GetStats().TracedReflections == (screen && rays));
				CHECK(renderer.GetStats().PlanarReflections == (planes ? 1u : 0u));
				return ReadColor(renderer.GetHDRTexture());
			};
			const ReadbackImage both = render(true, true);
			const ReadbackImage planeOnly = render(true, false);
			const ReadbackImage screenOnly = render(false, true);
			const ReadbackImage neither = render(false, false);
			SceneRenderer still(MirrorSpecification(0));
			still.SetViewportSize(c_Size, c_Size);
			REQUIRE(still.Render(scene, camera));
			ReadbackImage depths;
			REQUIRE(Renderer::ReadTexture(still.GetDepthTexture(), depths));
			const auto alike = [](const glm::vec4& a, const glm::vec4& b, float tolerance) { return glm::all(glm::lessThan(glm::abs(glm::vec3(a - b)), glm::vec3(tolerance))); };
			uint32_t owned = 0;
			uint32_t outside = 0;
			uint32_t traced = 0;
			uint32_t between = 0;
			uint32_t skipped = 0;
			float worstBlend = 0.0f;
			for (float z = -2.4f; z < 2.4f; z += 0.1f)
			{
				for (float x = -2.9f; x < 2.9f; x += 0.1f)
				{
					CAPTURE(x);
					CAPTURE(z);
					const std::optional<glm::uvec2> found = FindPixel(camera, glm::vec3(x, 0.0f, z), c_Size, c_Size);
					if (!found)
						continue;
					const glm::uvec2 pixel = *found;
					const auto at = [&pixel](const ReadbackImage& image) { return ReadHalfTexel(image, pixel.x, pixel.y); };
					if (x > 0.1f)
					{
						// Beyond the rectangle nothing knows of it.
						CHECK(alike(at(both), at(screenOnly), 0.0f + 1e-6f));
						outside++;
						traced += alike(at(screenOnly), at(neither), 0.01f) ? 0 : 1;
					}
					else if (x > -1.9f && x < -1.1f && std::abs(z) < 1.9f)
					{
						CHECK(alike(at(both), at(planeOnly), 1e-6f)); // Whole: no other reflection shows
						owned++;
						if (!temporal && x > -1.75f && x < -1.25f && std::abs(z) < 1.4f)
						{
							// And no traced light stands where none could show, here or in the pixels around, whose spread reads this one.
							CHECK(at(traces[1]).w == 0.0f);
							skipped += at(traces[0]).w > 0.0f ? 1 : 0;
						}
					}
					else if (x < -0.05f)
					{
						// Between: the plane's share, and of the rest what the pixel had without it. Not where a pixel's step shows something
						// else, which the trace has a pixel elsewhere than the plane.
						const auto isEven = [&](const ReadbackImage& image)
						{
							bool even = true;
							for (int neighbor = 0; neighbor < 9; neighbor++)
							{
								const glm::uvec2 other(glm::clamp(glm::ivec2(pixel) + glm::ivec2(neighbor % 3 - 1, neighbor / 3 - 1), glm::ivec2(0), glm::ivec2(c_Size - 1)));
								even = even && alike(ReadHalfTexel(image, other.x, other.y), at(image), 0.1f);
							}
							return even;
						};
						if (!isEven(screenOnly) || !isEven(planeOnly))
							continue;
						const glm::vec3 place = GetWorldPosition(camera, pixel, glm::uvec2(c_Size), ReadFloatTexel(depths, pixel));
						const float inside = glm::clamp(std::min({ place.x + 3.0f, -place.x, 3.0f - std::abs(place.z) }), 0.0f, 1.0f);
						const float weight = inside * inside * (3.0f - 2.0f * inside);
						const glm::vec4 expected = at(planeOnly) + (1.0f - weight) * (at(screenOnly) - at(neither));
						for (int channel = 0; channel < 3; channel++)
							worstBlend = std::max(worstBlend, std::abs(expected[channel] - at(both)[channel]));
						between++;
					}
				}
			}
			CHECK(owned > 200);
			CHECK(outside > 1000);
			CHECK(traced > 200); // The trace does find the wall
			CHECK(between > 200);
			CHECK((skipped > 100) == !temporal); // It would have found the wall there
			MESSAGE("in ", between, " places the blend is what the shares make of the parts, to ", worstBlend);
			CHECK(worstBlend < 0.02f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Beside a plane that ends at once, traced reflections go on as without it")
	{
		// The plane's own pixels show nothing of what their rays meet, which is there for the picture beside the edge: no seam may show there.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu) || !HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
		postProcess.ScreenSpaceReflections = true;
		postProcess.ScreenSpaceReflectionsIntensity = 1.0f;
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.2f);
		AddBoxes(scene, assets);
		Entity mirror = AddMirror(scene, glm::vec3(-1.5f, 0.0f, 0.0f), c_Flat, glm::vec2(3.0f, 6.0f)); // The left half of the floor
		mirror.GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
		Entity floor = AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Flat, glm::vec2(6.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 2.0f, 5.0f), glm::vec3(0.0f, 0.0f, -0.5f));
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		for (const float roughness : { 0.0f, 0.1f, 0.3f })
		{
			CAPTURE(roughness);
			MaterialProperties properties = PerfectMirror();
			properties.Roughness = roughness;
			floor.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(properties);
			floor.MarkModified<MeshRendererComponent>();
			const auto render = [&](uint32_t planes)
			{
				SceneRendererSpecification specification = MirrorSpecification(planes);
				specification.Quality.Reflections = ReflectionsQuality::Traced;
				SceneRenderer renderer(specification);
				renderer.SetViewportSize(c_Size, c_Size);
				RenderUntilTraced(gpu, renderer, scene, camera, options);
				CHECK(renderer.GetStats().PlanarReflections == planes);
				return ReadColor(renderer.GetHDRTexture());
			};
			const ReadbackImage both = render(1);
			const ReadbackImage alone = render(0);
			uint32_t beside = 0;
			uint32_t apart = 0;
			float worst = 0.0f;
			for (float z = -2.4f; z < 2.4f; z += 0.05f)
			{
				for (float x = 0.03f; x < 2.9f; x += 0.05f)
				{
					const std::optional<glm::uvec2> pixel = FindPixel(camera, glm::vec3(x, 0.0f, z), c_Size, c_Size);
					if (!pixel)
						continue;
					const glm::vec3 difference = glm::abs(glm::vec3(ReadHalfTexel(both, pixel->x, pixel->y) - ReadHalfTexel(alone, pixel->x, pixel->y)));
					const float largest = std::max({ difference.x, difference.y, difference.z });
					worst = std::max(worst, largest);
					(x < 0.3f ? beside : apart) += largest > (x < 0.3f ? 0.03f : 0.002f) ? 1 : 0;
				}
			}
			MESSAGE("roughness ", roughness, ": beside the edge at most ", worst, " differs");
			CHECK(beside == 0);
			CHECK(apart == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("What a plane leaves since its surface is rough goes to rays as rough as it, else to the probes, never to a sharper reflection")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
		postProcess.ScreenSpaceReflectionsMaxRoughness = 1.0f;
		postProcess.ScreenSpaceReflectionsIntensity = 1.0f;
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.2f);
		AddBoxes(scene, assets);
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(8.0f));
		mirror.GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f; // MaxRoughness 0.5, fading from 0.35
		Entity floor = AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Flat, glm::vec2(8.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 2.0f, 5.0f), glm::vec3(0.0f, 0.0f, 0.5f));
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		for (const auto& [roughness, claimed] : { std::pair(0.3f, true), std::pair(0.42f, true), std::pair(0.49f, true), std::pair(0.66f, false) })
		{
			CAPTURE(roughness);
			MaterialProperties properties = PerfectMirror();
			properties.Roughness = roughness;
			floor.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(properties);
			floor.MarkModified<MeshRendererComponent>();
			bool sent = false; // Whether the last traced picture's plane left pixels to rays
			const auto render = [&](uint32_t planes, bool screen, ReflectionsQuality quality = ReflectionsQuality::Spatial)
			{
				const bool rays = screen && RendererQuality::IsTracedReflections(quality);
				SceneRendererSpecification specification = MirrorSpecification(planes);
				specification.Quality.Reflections = quality;
				postProcess.ScreenSpaceReflections = screen;
				SceneRenderer renderer(specification);
				renderer.SetViewportSize(c_Size, c_Size);
				if (rays)
				{
					RenderUntilTraced(gpu, renderer, scene, camera, options);
					const ReadbackImage traced = ReadColor(renderer.GetTracedReflectionTexture());
					const glm::uvec2 middle = *FindPixel(camera, glm::vec3(0.0f, 0.0f, 0.5f), c_Size, c_Size);
					sent = ReadHalfTexel(traced, middle.x, middle.y).w > 0.0f;
				}
				for (int frame = 0; frame < 2; frame++) // The trace reads the frame before
					REQUIRE(renderer.Render(scene, camera, nullptr, options));
				CHECK(renderer.GetStats().ScreenSpaceReflections == (screen && !rays));
				CHECK(renderer.GetStats().TracedReflections == rays);
				CHECK(renderer.GetStats().PlanarReflections == planes);
				return ReadColor(renderer.GetHDRTexture());
			};
			const ReadbackImage plane = render(1, false);
			CHECK((Compare(render(1, true), plane).Codes == 0) == claimed);
			CHECK(Compare(render(0, true), render(0, false)).Codes > 5); // The trace finds the boxes on such a floor
			if (gpu.GetDevice().GetInfo().SupportsRayQuery)
			{
				// Rays blur as the surface does, so they take what the plane leaves from the roughness its fade starts at.
				const bool shares = roughness > 0.35f;
				CHECK((Compare(render(1, true, ReflectionsQuality::Traced), plane).Codes > 0) == (shares && roughness < 0.65f));
				CHECK(sent == (shares && roughness < 0.65f));
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Two mirrors in a view show each its own picture, and where two overlap the more important lies on top")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
		AddBoxes(scene, assets);
		SceneRendererSpecification specification = MirrorSpecification(2);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		{
			const glm::vec3 wallAt(0.0f, 2.0f, -2.0f);
			Entity floor = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(6.0f, 4.0f));
			Entity wall = AddMirror(scene, wallAt, c_FacesFront, glm::vec2(6.0f, 4.0f));
			Entity floorSurface = AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Flat, glm::vec2(6.0f, 4.0f));
			Entity wallSurface = AddMirrorSurface(assets, scene, wallAt, c_FacesFront, glm::vec2(6.0f, 4.0f));
			for (Entity plane : { floor, wall })
				plane.GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
			const SceneCamera camera = LookAt(glm::vec3(0.4f, 2.2f, 5.0f), glm::vec3(0.0f, 0.9f, -1.0f));
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			// In both orders: the more important plane is drawn, and laid, in another place.
			for (const int32_t priority : { -1, 1 })
			{
				CAPTURE(priority);
				wall.GetComponent<PlanarReflectionComponent>().Priority = priority;
				REQUIRE(renderer.Render(scene, camera, nullptr, options));
				CHECK(renderer.GetStats().PlanarReflections == 2);
				const ReadbackImage shown = ReadColor(renderer.GetHDRTexture());
				for (const auto& [plane, surface] : { std::pair(floor, floorSurface), std::pair(wall, wallSurface) })
				{
					const PlanarReflection reflection = FindReflection(renderer, plane);
					REQUIRE(reflection.State == PlanarState::Drawn);
					const ReadbackImage direct = RenderDirect(specification, scene, reflection, options);
					const std::vector<glm::uvec2> pixels = FindPixels(renderer, surface);
					CHECK(pixels.size() > 3000);
					int codes = 0;
					int brightest = 0;
					for (const glm::uvec2& pixel : pixels)
					{
						for (int channel = 0; channel < 3; channel++)
						{
							const int expected = GetCode(ReadHalfTexel(direct, c_Size - 1 - pixel.x, pixel.y)[channel]);
							codes = std::max(codes, std::abs(GetCode(ReadHalfTexel(shown, pixel.x, pixel.y)[channel]) - expected));
							brightest = std::max(brightest, expected);
						}
					}
					CHECK(codes <= 1);
					CHECK(brightest > 200);
				}
			}
			for (Entity entity : { floor, wall, floorSurface, wallSurface })
				scene.DestroyEntity(entity);
		}
		// One floor under two planes a hand apart, both within their Thickness of it: their pictures differ.
		Entity low = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(6.0f));
		Entity high = AddMirror(scene, glm::vec3(0.0f, 0.05f, 0.0f), c_Flat, glm::vec2(6.0f));
		for (Entity plane : { low, high })
		{
			plane.GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
			plane.GetComponent<PlanarReflectionComponent>().Thickness = 0.2f;
		}
		Entity surface = AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Flat, glm::vec2(6.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.4f, 2.2f, 5.0f), glm::vec3(0.0f, 0.2f, 0.0f));
		const auto render = [&]()
		{
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			CHECK(renderer.GetStats().PlanarReflections == (low.IsActive() ? 1u : 0u) + (high.IsActive() ? 1u : 0u));
			return std::pair(ReadColor(renderer.GetHDRTexture()), FindPixels(renderer, surface));
		};
		high.SetActive(false);
		const auto [lowOnly, pixels] = render();
		high.SetActive(true);
		low.SetActive(false);
		const ReadbackImage highOnly = render().first;
		low.SetActive(true);
		CHECK(pixels.size() > 5000);
		CHECK(CompareAt(pixels, lowOnly, highOnly) > 100);
		low.GetComponent<PlanarReflectionComponent>().Priority = 1;
		CHECK(CompareAt(pixels, render().first, lowOnly) == 0);
		high.GetComponent<PlanarReflectionComponent>().Priority = 2;
		CHECK(CompareAt(pixels, render().first, highOnly) == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Four mirrors in a view show each what it shows alone, with temporal anti-aliasing too, and three leave the least important out")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		for (const bool temporal : { false, true })
		{
			CAPTURE(temporal);
			SceneTestAssets assets;
			Scene scene;
			PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
			postProcess.AntiAliasing = temporal;
			postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
			scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
			AddBoxes(scene, assets);
			// Side by side on a wall behind the boxes, each turned its own way: four planes, four pictures.
			constexpr size_t c_Mirrors = 4;
			std::vector<Entity> mirrors;
			std::vector<Entity> surfaces;
			for (size_t index = 0; index < c_Mirrors; index++)
			{
				const float side = static_cast<float>(index) - 1.5f;
				const glm::vec3 position(1.3f * side, 1.3f, -1.6f);
				const glm::quat rotation = glm::angleAxis(-0.12f * side, glm::vec3(0.0f, 1.0f, 0.0f)) * c_FacesFront;
				mirrors.push_back(AddMirror(scene, position, rotation, glm::vec2(1.2f, 2.4f)));
				mirrors.back().GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
				surfaces.push_back(AddMirrorSurface(assets, scene, position, rotation, glm::vec2(1.2f, 2.4f)));
			}
			const SceneCamera camera = LookAt(glm::vec3(0.2f, 1.6f, 4.6f), glm::vec3(0.0f, 1.2f, -1.6f));
			const auto render = [&](PlanarReflectionsLevel level)
			{
				SceneRendererSpecification specification = MirrorSpecification(SceneRendererSpecification::c_MaxPlanarReflections);
				specification.TemporalAntiAliasing = temporal;
				specification.Quality.PlanarReflections = level;
				Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(specification);
				renderer->SetViewportSize(2 * c_Size, 2 * c_Size);
				SceneRenderOptions options;
				options.PreExposure = 1.0f;
				for (int frame = 0; frame < (temporal ? 4 : 1); frame++)
					REQUIRE(renderer->Render(scene, camera, nullptr, options));
				CHECK(renderer->GetStats().TemporalAntiAliasing == temporal);
				return renderer;
			};
			const auto showOnly = [&](size_t shown)
			{
				for (size_t index = 0; index < c_Mirrors; index++)
					mirrors[index].SetActive(shown == c_Mirrors || index == shown);
			};

			Scope<SceneRenderer> renderer = render(PlanarReflectionsLevel::Four);
			CHECK(renderer->GetStats().PlanarReflections == c_Mirrors);
			const ReadbackImage all = ReadColor(renderer->GetHDRTexture());
			std::vector<std::vector<glm::uvec2>> pixels;
			for (const Entity surface : surfaces)
			{
				// Temporal anti-aliasing blends a pixel with those beside it: those along the edges show the neighbors too.
				const std::vector<glm::uvec2> whole = FindPixels(*renderer, surface);
				std::vector<bool> covered(static_cast<size_t>(4) * c_Size * c_Size, false);
				for (const glm::uvec2& pixel : whole)
					covered[static_cast<size_t>(pixel.y) * 2 * c_Size + pixel.x] = true;
				std::vector<glm::uvec2>& inner = pixels.emplace_back();
				constexpr uint32_t c_Margin = 3;
				for (const glm::uvec2& pixel : whole)
				{
					if (pixel.x < c_Margin || pixel.y < c_Margin || pixel.x + c_Margin >= 2 * c_Size || pixel.y + c_Margin >= 2 * c_Size)
						continue;
					bool inside = true;
					for (const glm::ivec2 step : { glm::ivec2(-1, 0), glm::ivec2(1, 0), glm::ivec2(0, -1), glm::ivec2(0, 1) })
					{
						const glm::uvec2 beside(glm::ivec2(pixel) + step * static_cast<int>(c_Margin));
						inside = inside && covered[static_cast<size_t>(beside.y) * 2 * c_Size + beside.x];
					}
					if (inside)
						inner.push_back(pixel);
				}
				CHECK(inner.size() > 1000);
			}
			renderer.reset();

			std::vector<ReadbackImage> alone;
			for (size_t index = 0; index < c_Mirrors; index++)
			{
				CAPTURE(index);
				showOnly(index);
				renderer = render(PlanarReflectionsLevel::One);
				CHECK(renderer->GetStats().PlanarReflections == 1);
				alone.push_back(ReadColor(renderer->GetHDRTexture()));
				CHECK(CompareAt(pixels[index], all, alone[index]) <= 1);
				// Another mirror's picture would be another one.
				CHECK(CompareAt(pixels[(index + 1) % c_Mirrors], all, alone[index]) > 50);
			}

			showOnly(c_Mirrors);
			mirrors[2].GetComponent<PlanarReflectionComponent>().Priority = -1;
			renderer = render(PlanarReflectionsLevel::Three);
			CHECK(renderer->GetStats().PlanarReflections == 3);
			for (size_t index = 0; index < c_Mirrors; index++)
				CHECK(FindReflection(*renderer, mirrors[index]).State == (index == 2 ? PlanarState::OverLimit : PlanarState::Drawn));
			CHECK(CompareAt(pixels[3], ReadColor(renderer->GetHDRTexture()), alone[3]) <= 1);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A renderer that lives through changes of its planes, reflections, anti-aliasing and size shows what a new one does")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
		postProcess.ScreenSpaceReflectionsMaxRoughness = 1.0f;
		postProcess.ScreenSpaceReflectionsIntensity = 1.0f;
		postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.2f);
		AddBoxes(scene, assets);
		Entity mirror = AddMirror(scene, glm::vec3(-1.5f, 0.0f, 0.5f), c_Flat, glm::vec2(3.0f, 4.0f)); // Half of the floor
		mirror.GetComponent<PlanarReflectionComponent>().BlendDistance = 0.5f;
		AddMirrorSurface(assets, scene, glm::vec3(0.0f, 0.0f, 0.5f), c_Flat, glm::vec2(6.0f, 4.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 2.0f, 5.0f), glm::vec3(0.0f, 0.0f, 0.5f));
		struct Step
		{
			const char* What;
			bool Plane = true;
			ReflectionsQuality Reflections = ReflectionsQuality::Spatial;
			bool Temporal = false;
			uint32_t Size = c_Size;
		};
		const Step steps[] = {
			{ "screen-space reflections alone", false },
			{ "the plane comes", true },
			{ "the plane goes", false },
			{ "the plane comes back", true },
			{ "the reflections go", true, ReflectionsQuality::Off },
			{ "the reflections come back", true },
			{ "temporal anti-aliasing", true, ReflectionsQuality::Spatial, true },
			{ "reflections with a history", true, ReflectionsQuality::Checkerboard, true },
			{ "the plane goes, with a history", false, ReflectionsQuality::Checkerboard, true },
			{ "the plane comes back, with a history", true, ReflectionsQuality::Checkerboard, true },
			{ "no anti-aliasing, traced at once", true, ReflectionsQuality::Spatial, false },
			{ "a larger view", true, ReflectionsQuality::Spatial, false, c_Size + 40 },
			{ "a larger view with a history", true, ReflectionsQuality::Checkerboard, true, c_Size + 40 },
			{ "a smaller view with a history", true, ReflectionsQuality::Checkerboard, true, c_Size - 40 },
			{ "the reflections go, with a history", true, ReflectionsQuality::Off, true, c_Size - 40 },
			{ "rays, with a history", true, ReflectionsQuality::Traced, true, c_Size - 40 },
			{ "rays alone", true, ReflectionsQuality::Traced },
			{ "more rays, without the plane", false, ReflectionsQuality::TracedHigh },
			{ "the plane comes back to them", true, ReflectionsQuality::TracedHigh },
			{ "rays in a larger view", true, ReflectionsQuality::Traced, false, c_Size + 40 },
			{ "no rays any more", true, ReflectionsQuality::Spatial },
			{ "rays again", true, ReflectionsQuality::Traced },
			{ "a history of its own after rays", true, ReflectionsQuality::Checkerboard, true },
		};
		const bool rays = gpu.GetDevice().GetInfo().SupportsRayQuery;
		SceneRendererSpecification specification = MirrorSpecification();
		specification.TemporalAntiAliasing = true;
		SceneRenderer living(specification);
		for (const Step& step : steps)
		{
			CAPTURE(std::string(step.What));
			const bool traces = RendererQuality::IsTracedReflections(step.Reflections);
			if (traces && !rays)
				continue;
			mirror.SetActive(step.Plane);
			postProcess.AntiAliasing = step.Temporal;
			postProcess.ScreenSpaceReflections = true;
			RendererQualitySettings quality = specification.Quality;
			quality.Reflections = step.Reflections;
			SceneRenderer fresh(specification);
			const auto settle = [&](SceneRenderer& renderer)
			{
				renderer.SetQuality(quality);
				renderer.SetViewportSize(step.Size, step.Size);
				SceneRenderOptions options;
				options.PreExposure = 1.0f;
				REQUIRE(renderer.Render(scene, camera, nullptr, options)); // The frame of the change
				if (traces)
					RenderUntilTraced(gpu, renderer, scene, camera, options);
				renderer.ResetHistory();
				for (int frame = 0; frame < (step.Temporal ? 32 : 2); frame++)
					REQUIRE(renderer.Render(scene, camera, nullptr, options));
				CHECK(renderer.GetStats().PlanarReflections == (step.Plane ? 1u : 0u));
				CHECK(renderer.GetStats().ScreenSpaceReflections == (step.Reflections != ReflectionsQuality::Off && !traces));
				CHECK(renderer.GetStats().TracedReflections == traces);
				CHECK(renderer.GetStats().TemporalAntiAliasing == step.Temporal);
				return ReadColor(renderer.GetResolvedHDRTexture());
			};
			const ReadbackImage expected = settle(fresh);
			const ImageDifference difference = Compare(settle(living), expected);
			CHECK(difference.Brightest > 200);
			CHECK(difference.Codes <= (step.Temporal ? 6 : 0)); // A history holds another turn of the frames' patterns
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
