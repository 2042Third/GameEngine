#include <doctest/doctest.h>

#include "Renderer/PathTracingTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TAATestUtils.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

// Traced reflections (RendererQualitySettings::Reflections Traced and TracedHigh: Effects/TracedReflections.comp and
// ReflectionGather.comp): what they show against what the CPU predicts and the path tracer traces, and what stands in for them.

using namespace Strata;
using namespace Strata::Tests;
using namespace Strata::Tests::TAA;

namespace
{

	constexpr uint32_t c_ViewSize = 160;

	SceneRendererSpecification ReflectionSpecification(const char* name, ReflectionsQuality reflections)
	{
		SceneRendererSpecification specification = ExactSpecification();
		specification.Quality.Reflections = reflections;
		specification.DebugName = name;
		return specification;
	}

	// A floor (20 m, y = 0) that reflects everything, as rough as asked, under a sky of one color.
	struct FloorScene
	{
		Scene Contents;
		Entity Floor;
		MaterialProperties Mirror;

		FloorScene(SceneTestAssets& assets, float roughness, const glm::vec3& sky = glm::vec3(0.1f, 0.2f, 0.5f))
		{
			LoadAssets(assets);
			AddNeutralPostProcess(Contents).ScreenSpaceReflections = true;
			Contents.CreateEntity("Sky").AddComponent<SkyLightComponent>().EnvironmentMap = assets.Add(CreateEnvironmentTexture(sky, sky), "Sky");
			Mirror.BaseColor = glm::vec4(1.0f);
			Mirror.Metallic = 1.0f;
			Mirror.Roughness = roughness;
			Floor = AddMesh(Contents, BuiltinAssets::PlaneMesh, assets.AddMaterial(Mirror), glm::vec3(0.0f), "Floor");
			Floor.GetComponent<TransformComponent>().Scale = glm::vec3(20.0f);
		}

		Entity AddBox(SceneTestAssets& assets, const MaterialProperties& material, const glm::vec3& center, const glm::vec3& size)
		{
			Entity box = AddMesh(Contents, BuiltinAssets::CubeMesh, assets.AddMaterial(material), center, "Box");
			box.GetComponent<TransformComponent>().Scale = size;
			return box;
		}
	};

	// Renders until everything the frame may show is there: the sky's light, and with a traced mode the scene's structures.
	void Settle(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera)
	{
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene, camera));
			const SceneRendererStats& stats = renderer.GetStats();
			return stats.EnvironmentLighting && stats.PendingAssets == 0 && !stats.TracedReflectionsPending;
		}));
		// The previous frame's color, which screen-space reflections read.
		REQUIRE(renderer.Render(scene, camera));
		REQUIRE(renderer.Render(scene, camera));
	}

	// Where a ray enters a box (nullopt: it passes it).
	std::optional<float> FindBox(const glm::vec3& origin, const glm::vec3& direction, const glm::vec3& center, const glm::vec3& size)
	{
		float enter = 0.0f;
		float leave = 1.0e9f;
		for (int axis = 0; axis < 3; axis++)
		{
			const float a = (center[axis] - 0.5f * size[axis] - origin[axis]) / direction[axis];
			const float b = (center[axis] + 0.5f * size[axis] - origin[axis]) / direction[axis];
			enter = std::max(enter, std::min(a, b));
			leave = std::min(leave, std::max(a, b));
		}
		return enter < leave ? std::optional<float>(enter) : std::nullopt;
	}

	// Where the floor's pixels are, and which way the mirror's ray leaves them.
	struct FloorRay
	{
		glm::uvec2 Pixel;
		glm::vec3 Origin;
		glm::vec3 Direction;
	};
	std::vector<FloorRay> FindFloorRays(const SceneCamera& camera, const std::vector<uint32_t>& ids, uint32_t floor)
	{
		std::vector<FloorRay> rays;
		for (uint32_t y = 0; y < c_ViewSize; y++)
		{
			for (uint32_t x = 0; x < c_ViewSize; x++)
			{
				if (ids[static_cast<size_t>(y) * c_ViewSize + x] != floor)
					continue;
				const PixelRay ray = GetPixelRay(camera, glm::vec2(x, y) + 0.5f, glm::vec2(c_ViewSize));
				const glm::vec3 place = ray.Origin + ray.Direction * (-ray.Origin.y / ray.Direction.y);
				rays.push_back({ glm::uvec2(x, y), place, glm::vec3(ray.Direction.x, -ray.Direction.y, ray.Direction.z) });
			}
		}
		return rays;
	}

	float GetLuminance(const glm::vec3& color)
	{
		return glm::dot(color, c_LuminanceWeights);
	}

}

TEST_SUITE("GPU.SceneRenderer.TracedReflections")
{
	TEST_CASE("A mirror floor shows a box above the view where the CPU predicts, which the screen cannot")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.0f);
		const glm::vec3 center(0.0f, 6.0f, -4.0f);
		const glm::vec3 size(3.0f, 2.0f, 2.0f);
		scene.AddBox(assets, UnlitColor({ 1.0f, 0.0f, 0.0f, 1.0f }), center, size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f), glm::vec3(0.0f, -1.0f, 0.0f));
		for (const auto& [reflections, traces] : { std::pair(ReflectionsQuality::Traced, true), std::pair(ReflectionsQuality::TracedHigh, true),
				 std::pair(ReflectionsQuality::SpatialHigh, false) })
		{
			CAPTURE(static_cast<int>(reflections));
			SceneRenderer renderer(ReflectionSpecification("OffScreen", reflections));
			renderer.SetViewportSize(c_ViewSize, c_ViewSize);
			Settle(gpu, renderer, scene.Contents, camera);
			CHECK(renderer.GetStats().TracedReflections == traces);
			CHECK(renderer.GetStats().ScreenSpaceReflections != traces);
			const std::vector<glm::vec3> image = ReadHDR(renderer.GetHDRTexture());
			const float exposure = renderer.GetStats().PreExposure;
			uint32_t boxPixels = 0;
			uint32_t skyPixels = 0;
			uint32_t wrong = 0;
			for (const FloorRay& ray : FindFloorRays(camera, ReadIDs(renderer), GetID(scene.Floor)))
			{
				const glm::vec3 color = image[static_cast<size_t>(ray.Pixel.y) * c_ViewSize + ray.Pixel.x] / exposure;
				// 15 cm inside the box's outline, or outside of it: at the outline a pixel holds both.
				if (FindBox(ray.Origin, ray.Direction, center, size - 0.3f))
				{
					boxPixels++;
					wrong += color.r < 0.95f || color.b > 0.05f ? 1 : 0;
				}
				else if (!FindBox(ray.Origin, ray.Direction, center, size + 0.3f))
				{
					skyPixels++;
					CHECK(color.r < 0.15f);
					CHECK(color.b > 0.4f);
				}
			}
			CHECK(boxPixels > 400);
			CHECK(skyPixels > 2000);
			CHECK(wrong == (traces ? 0u : boxPixels));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("What a mirror shows is lit as the same thing seen directly: lamp, shadow and texture of a wall off the screen")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.0f, glm::vec3(0.02f));
		MaterialProperties paint;
		paint.BaseColor = glm::vec4(0.7f, 0.5f, 0.3f, 1.0f);
		paint.Roughness = 1.0f;
		scene.AddBox(assets, paint, glm::vec3(0.0f, 7.0f, -4.0f), glm::vec3(12.0f, 8.0f, 0.4f));
		// A post between the lamp and the wall.
		scene.AddBox(assets, paint, glm::vec3(1.0f, 6.0f, -2.0f), glm::vec3(0.6f, 8.0f, 0.6f));
		Entity lamp = scene.Contents.CreateEntity("Lamp");
		lamp.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 6.0f, 0.0f);
		PointLightComponent& light = lamp.AddComponent<PointLightComponent>();
		light.Intensity = 400.0f;
		light.Range = 30.0f;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f), glm::vec3(0.0f, -1.0f, 0.0f));
		SceneRenderer renderer(ReflectionSpecification("Mirrored", ReflectionsQuality::Traced));
		renderer.SetViewportSize(c_ViewSize, c_ViewSize);
		Settle(gpu, renderer, scene.Contents, camera);
		REQUIRE(renderer.GetStats().TracedReflections);
		const std::vector<FloorRay> rays = FindFloorRays(camera, ReadIDs(renderer), GetID(scene.Floor));
		const std::vector<glm::vec3> mirrored = ReadHDR(renderer.GetHDRTexture());
		// The eye below the floor sees the same rays go on: the floor away, the picture turned over.
		scene.Floor.SetActive(false);
		const SceneCamera below = LookAt(glm::vec3(0.0f, -1.5f, 5.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		Settle(gpu, renderer, scene.Contents, below);
		const std::vector<glm::vec3> direct = ReadHDR(renderer.GetHDRTexture());
		std::vector<float> apart;
		uint32_t shadowed = 0;
		for (const FloorRay& ray : rays)
		{
			if (ray.Pixel.x < 2 || ray.Pixel.y < 2 || ray.Pixel.x + 2 >= c_ViewSize || ray.Pixel.y + 2 >= c_ViewSize)
				continue;
			const auto at = [&](int x, int y) { return GetLuminance(direct[static_cast<size_t>(c_ViewSize - 1 - ray.Pixel.y + y) * c_ViewSize + ray.Pixel.x + x]); };
			// Even places alone: the image filters a shadow's edge, one ray meets it sharp.
			float low = at(0, 0);
			float high = low;
			for (int y = -2; y <= 2; y++)
			{
				for (int x = -2; x <= 2; x++)
				{
					low = std::min(low, at(x, y));
					high = std::max(high, at(x, y));
				}
			}
			if (high > 1.2f * low)
				continue;
			apart.push_back(std::abs(GetLuminance(mirrored[static_cast<size_t>(ray.Pixel.y) * c_ViewSize + ray.Pixel.x]) / at(0, 0) - 1.0f));
			shadowed += at(0, 0) < 0.03f * renderer.GetStats().PreExposure ? 1 : 0;
		}
		REQUIRE(apart.size() > 3000);
		CHECK(shadowed > 100);
		std::sort(apart.begin(), apart.end());
		MESSAGE(fmt::format("Mirrored against direct over {} pixels ({} in shadow): median {:.4f}, 95th percentile {:.4f}", apart.size(), shadowed,
			apart[apart.size() / 2], apart[apart.size() * 95 / 100]));
		CHECK(apart[apart.size() / 2] < 0.01f);
		CHECK(apart[apart.size() * 95 / 100] < 0.03f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Rough floors blur what they reflect as traced light does, nearer to it than the screen's reflections")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.1f, glm::vec3(0.05f, 0.1f, 0.2f));
		scene.AddBox(assets, Glowing(glm::vec3(2.0f, 1.2f, 0.4f)), glm::vec3(-1.5f, 1.2f, -2.0f), glm::vec3(2.0f, 2.4f, 0.4f));
		scene.AddBox(assets, Glowing(glm::vec3(0.3f, 0.9f, 1.5f)), glm::vec3(1.5f, 0.6f, -1.0f), glm::vec3(1.0f, 1.2f, 1.0f));
		// One half above the view.
		scene.AddBox(assets, Glowing(glm::vec3(1.5f, 1.5f, 1.5f)), glm::vec3(0.0f, 6.0f, -4.0f), glm::vec3(12.0f, 1.5f, 0.4f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f), glm::vec3(0.0f, 0.0f, 0.0f));
		// The rougher, the more of the lobe's light sixteen rays leave to chance: measured 0.04 to 0.17. What
		// few of them meet counts for less, so a little light is missing: 0.08 of it at most.
		for (const auto& [roughness, bound] : { std::pair(0.1f, 0.06f), std::pair(0.2f, 0.12f), std::pair(0.3f, 0.14f), std::pair(0.45f, 0.19f) })
		{
			CAPTURE(roughness);
			scene.Mirror.Roughness = roughness;
			MeshRendererComponent& floor = scene.Floor.GetComponent<MeshRendererComponent>();
			floor.Material = assets.AddMaterial(scene.Mirror);
			scene.Floor.MarkModified<MeshRendererComponent>();
			float medians[2] = {};
			float whole[2] = {};
			std::vector<glm::vec3> reference;
			for (const auto& [index, reflections] : { std::pair(0, ReflectionsQuality::Traced), std::pair(1, ReflectionsQuality::Spatial) })
			{
				SceneRenderer renderer(ReflectionSpecification("Rough", reflections));
				renderer.SetViewportSize(c_ViewSize, c_ViewSize);
				Settle(gpu, renderer, scene.Contents, camera);
				const std::vector<glm::vec3> picture = ReadPicture(renderer);
				const std::vector<FloorRay> rays = FindFloorRays(camera, ReadIDs(renderer), GetID(scene.Floor));
				if (reference.empty())
					reference = TracePicture(gpu, renderer, scene.Contents, camera, PathOptions(1024));
				std::vector<float> apart;
				double sum = 0.0;
				double expected = 0.0;
				for (const FloorRay& ray : rays)
				{
					const size_t pixel = static_cast<size_t>(ray.Pixel.y) * c_ViewSize + ray.Pixel.x;
					apart.push_back(std::abs(GetLuminance(picture[pixel]) / GetLuminance(reference[pixel]) - 1.0f));
					sum += GetLuminance(picture[pixel]);
					expected += GetLuminance(reference[pixel]);
				}
				REQUIRE(apart.size() > 5000);
				std::nth_element(apart.begin(), apart.begin() + apart.size() / 2, apart.end());
				medians[index] = apart[apart.size() / 2];
				whole[index] = static_cast<float>(sum / expected - 1.0);
			}
			MESSAGE(fmt::format("Roughness {}: the median pixel is {:.3f} off traced, {:.3f} screen-space; all light {:+.3f} and {:+.3f}", roughness, medians[0],
				medians[1], whole[0], whole[1]));
			CHECK(medians[0] < bound);
			CHECK(medians[0] < 0.5f * medians[1]);
			CHECK(std::abs(whole[0]) < 0.1f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Traced reflects surfaces up to roughness 0.5 and fades out over 0.15, TracedHigh all of them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.0f);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f), glm::vec3(0.0f, -1.0f, 0.0f));
		for (const auto& [roughness, share] : { std::pair(0.05f, 1.0f), std::pair(0.45f, 1.0f), std::pair(0.575f, 0.5f), std::pair(0.7f, 0.0f), std::pair(1.0f, 0.0f) })
		{
			CAPTURE(roughness);
			scene.Mirror.Roughness = roughness;
			scene.Floor.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(scene.Mirror);
			scene.Floor.MarkModified<MeshRendererComponent>();
			for (const ReflectionsQuality reflections : { ReflectionsQuality::Traced, ReflectionsQuality::TracedHigh })
			{
				CAPTURE(static_cast<int>(reflections));
				SceneRenderer renderer(ReflectionSpecification("Limit", reflections));
				renderer.SetViewportSize(c_ViewSize, c_ViewSize);
				Settle(gpu, renderer, scene.Contents, camera);
				REQUIRE(renderer.GetStats().TracedReflections);
				const std::vector<glm::vec4> traced = ReadHDRA(renderer.GetScreenReflectionTexture());
				const std::vector<FloorRay> rays = FindFloorRays(camera, ReadIDs(renderer), GetID(scene.Floor));
				REQUIRE(rays.size() > 5000);
				const float expected = reflections == ReflectionsQuality::TracedHigh ? 1.0f : share;
				float furthest = 0.0f;
				for (const FloorRay& ray : rays)
					furthest = std::max(furthest, std::abs(traced[static_cast<size_t>(ray.Pixel.y) * c_ViewSize + ray.Pixel.x].a - expected));
				CHECK(furthest < 0.02f);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Small bright lamps leave no flakes on a rough floor, and every frame is the same")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.1f, glm::vec3(0.02f));
		// Bulbs of 8 cm, some thousand times as bright as the sky.
		for (int index = 0; index < 6; index++)
		{
			scene.AddBox(assets, Glowing(glm::vec3(100.0f, 70.0f, 40.0f)), glm::vec3(-2.5f + static_cast<float>(index), 1.0f + 0.7f * static_cast<float>(index % 3), -2.0f),
				glm::vec3(0.08f));
		}
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f), glm::vec3(0.0f, 0.0f, 0.0f));
		for (const float roughness : { 0.1f, 0.2f, 0.3f, 0.45f })
		{
			CAPTURE(roughness);
			scene.Mirror.Roughness = roughness;
			scene.Floor.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(scene.Mirror);
			scene.Floor.MarkModified<MeshRendererComponent>();
			SceneRenderer renderer(ReflectionSpecification("Lamps", ReflectionsQuality::Traced));
			renderer.SetViewportSize(c_ViewSize, c_ViewSize);
			Settle(gpu, renderer, scene.Contents, camera);
			REQUIRE(renderer.GetStats().TracedReflections);
			const std::vector<uint16_t> bits = ReadHDRBits(renderer.GetHDRTexture());
			for (int frame = 0; frame < 3; frame++)
			{
				REQUIRE(renderer.Render(scene.Contents, camera));
				CHECK(ReadHDRBits(renderer.GetHDRTexture()) == bits);
			}
			const std::vector<glm::vec3> picture = ReadPicture(renderer);
			const std::vector<uint32_t> ids = ReadIDs(renderer);
			const std::vector<glm::vec3> reference = TracePicture(gpu, renderer, scene.Contents, camera, PathOptions(4096));
			// A flake: a pixel of the floor far brighter than what the path tracer has at and around it.
			uint32_t flakes = 0;
			uint32_t lit = 0;
			float worst = 0.0f;
			for (uint32_t y = 2; y + 2 < c_ViewSize; y++)
			{
				for (uint32_t x = 2; x + 2 < c_ViewSize; x++)
				{
					const size_t pixel = static_cast<size_t>(y) * c_ViewSize + x;
					if (ids[pixel] != GetID(scene.Floor))
						continue;
					float around = 0.0f;
					for (uint32_t row = y - 2; row <= y + 2; row++)
					{
						for (uint32_t column = x - 2; column <= x + 2; column++)
							around = std::max(around, GetLuminance(reference[static_cast<size_t>(row) * c_ViewSize + column]));
					}
					lit += GetLuminance(reference[pixel]) > 0.04f ? 1 : 0;
					const float ratio = GetLuminance(picture[pixel]) / std::max(around, 0.02f);
					worst = std::max(worst, ratio);
					flakes += ratio > 2.0f ? 1 : 0;
				}
			}
			MESSAGE(fmt::format("Roughness {}: {} flakes, at most {:.2f} times the light around; {} pixels lit by the bulbs", roughness, flakes, worst, lit));
			CHECK(lit > 50);
			CHECK(flakes == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Until the scene's rays are ready, and without ray tracing, a traced mode draws its screen-space neighbor to the bit")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const bool rays = gpu.GetDevice().GetInfo().SupportsRayQuery;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.2f);
		scene.AddBox(assets, UnlitColor({ 1.0f, 0.0f, 0.0f, 1.0f }), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f), glm::vec3(0.0f, 0.5f, 0.0f));
		for (const auto& [traced, spatial] : { std::pair(ReflectionsQuality::Traced, ReflectionsQuality::Spatial),
				 std::pair(ReflectionsQuality::TracedHigh, ReflectionsQuality::SpatialHigh) })
		{
			CAPTURE(static_cast<int>(traced));
			SceneRenderer renderer(ReflectionSpecification("Fallback", traced));
			renderer.SetViewportSize(c_ViewSize, c_ViewSize);
			SceneRenderer neighbor(ReflectionSpecification("Neighbor", spatial));
			neighbor.SetViewportSize(c_ViewSize, c_ViewSize);
			uint32_t compared = 0;
			// Side by side from the first frame, while the traced one still says that it waits for its rays (always, without a card that has them).
			for (int frame = 0; frame < 12; frame++)
			{
				REQUIRE(renderer.Render(scene.Contents, camera));
				REQUIRE(neighbor.Render(scene.Contents, camera));
				CHECK((renderer.GetStats().TracedReflections || renderer.GetStats().TracedReflectionsPending) == rays);
				if (renderer.GetStats().TracedReflections)
					break;
				CHECK(renderer.GetStats().ScreenSpaceReflections == neighbor.GetStats().ScreenSpaceReflections);
				CHECK(ReadHDRBits(renderer.GetHDRTexture()) == ReadHDRBits(neighbor.GetHDRTexture()));
				compared++;
				RunEmptyFrame(gpu);
			}
			CHECK(compared > 0);
			CHECK((compared == 12) == !rays);
		}
		if (!HasRayQueries(gpu))
			return;

		// The modes change places, and leave nothing behind.
		SceneRenderer renderer(ReflectionSpecification("Modes", ReflectionsQuality::Traced));
		renderer.SetViewportSize(c_ViewSize, c_ViewSize);
		Settle(gpu, renderer, scene.Contents, camera);
		CHECK(renderer.GetStats().TracedReflections);
		REQUIRE(renderer.GetTracedReflectionTexture());
		const std::vector<uint16_t> bits = ReadHDRBits(renderer.GetHDRTexture());
		const auto set = [&renderer](ReflectionsQuality reflections)
		{
			RendererQualitySettings quality = renderer.GetQuality();
			quality.Reflections = reflections;
			return renderer.SetQuality(quality);
		};
		CHECK(set(ReflectionsQuality::Off));
		CHECK(renderer.GetTracedReflectionTexture() == nullptr);
		CHECK(renderer.GetScreenReflectionTexture() == nullptr);
		REQUIRE(renderer.Render(scene.Contents, camera));
		CHECK_FALSE(renderer.GetStats().TracedReflections);
		CHECK_FALSE(renderer.GetStats().TracedReflectionsPending);
		CHECK_FALSE(renderer.GetStats().ScreenSpaceReflections);
		CHECK(set(ReflectionsQuality::Spatial));
		Settle(gpu, renderer, scene.Contents, camera);
		CHECK_FALSE(renderer.GetStats().TracedReflections);
		CHECK(renderer.GetStats().ScreenSpaceReflections);
		CHECK(set(ReflectionsQuality::Traced));
		Settle(gpu, renderer, scene.Contents, camera);
		CHECK(renderer.GetStats().TracedReflections);
		CHECK(ReadHDRBits(renderer.GetHDRTexture()) == bits);
		// A scene that asks for no reflections costs nothing.
		GetPostProcess(scene.Contents).ScreenSpaceReflections = false;
		REQUIRE(renderer.Render(scene.Contents, camera));
		CHECK_FALSE(renderer.GetStats().TracedReflections);
		CHECK_FALSE(renderer.GetStats().TracedReflectionsPending);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
