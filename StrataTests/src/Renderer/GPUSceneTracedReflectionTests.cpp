#include <doctest/doctest.h>

#include "Renderer/GIScenes.h"
#include "Renderer/PathTracingTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TAATestUtils.h"

#include "Strata/Renderer/MeshFactory.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// Traced reflections (RendererQualitySettings::Reflections Traced and TracedHigh: Effects/TracedReflections.comp, ReflectionGather.comp,
// ReflectionResolveTraced.comp and ReflectionSpread.comp): what they show against what the CPU predicts and the path tracer traces, and
// what stands in for them.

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

	float GetLuminance(const std::vector<glm::vec3>& picture, uint32_t x, uint32_t y)
	{
		return GetLuminance(picture[static_cast<size_t>(y) * c_ViewSize + x]);
	}

	// What a picture shows brighter than the reference does at a pixel and the two around it, over that light (a floor below which nothing
	// is seen as a flake).
	struct Flakes
	{
		uint32_t Count = 0; // Pixels more than twice as bright
		uint32_t Lit = 0;   // Pixels of the reference that the lights reach
		float Worst = 0.0f;
		double Light = 0.0; // The picture's light over the reference's, what both have without the lights left out
	};
	Flakes FindFlakes(const std::vector<glm::vec3>& picture, const std::vector<glm::vec3>& reference, const std::vector<uint32_t>& ids, uint32_t entity, float dark)
	{
		Flakes flakes;
		double shown = 0.0;
		double expected = 0.0;
		for (uint32_t y = 2; y + 2 < c_ViewSize; y++)
		{
			for (uint32_t x = 2; x + 2 < c_ViewSize; x++)
			{
				if (ids[static_cast<size_t>(y) * c_ViewSize + x] != entity)
					continue;
				float around = 0.0f;
				for (uint32_t row = y - 2; row <= y + 2; row++)
				{
					for (uint32_t column = x - 2; column <= x + 2; column++)
						around = std::max(around, GetLuminance(reference, column, row));
				}
				const float ratio = GetLuminance(picture, x, y) / std::max(around, dark);
				flakes.Worst = std::max(flakes.Worst, ratio);
				flakes.Count += ratio > 2.0f ? 1 : 0;
				flakes.Lit += GetLuminance(reference, x, y) > 2.0f * dark ? 1 : 0;
				shown += GetLuminance(picture, x, y) - dark;
				expected += GetLuminance(reference, x, y) - dark;
			}
		}
		flakes.Light = shown / expected;
		return flakes;
	}

	// The light of an entity's pixels, without what all of them have.
	double AddLight(const std::vector<glm::vec3>& picture, const std::vector<uint32_t>& ids, uint32_t entity, float dark)
	{
		double light = 0.0;
		for (size_t pixel = 0; pixel < picture.size(); pixel++)
			light += ids[pixel] == entity ? GetLuminance(picture[pixel]) - dark : 0.0f;
		return light;
	}

	// The means of a picture and its reference over blocks of pixels that show the entity alone.
	std::vector<glm::vec2> AverageBlocks(const std::vector<glm::vec3>& picture, const std::vector<glm::vec3>& reference, const std::vector<uint32_t>& ids, uint32_t entity,
		uint32_t width, uint32_t size)
	{
		std::vector<glm::vec2> blocks;
		for (uint32_t top = 0; static_cast<size_t>(top + size) * width <= picture.size(); top += size)
		{
			for (uint32_t left = 0; left + size <= width; left += size)
			{
				glm::vec2 mean(0.0f);
				bool alone = true;
				for (uint32_t index = 0; index < size * size; index++)
				{
					const size_t pixel = static_cast<size_t>(top + index / size) * width + left + index % size;
					alone = alone && ids[pixel] == entity;
					mean += glm::vec2(GetLuminance(picture[pixel]), GetLuminance(reference[pixel])) / static_cast<float>(size * size);
				}
				if (alone)
					blocks.push_back(mean);
			}
		}
		return blocks;
	}

	// The most that the light changes over four pixels, over the brightest there is: means of 4x4 pixels of one entity side by side and
	// one above the other, so that a reference's noise counts little.
	float FindSteepestStep(const std::vector<glm::vec3>& picture, const std::vector<uint32_t>& ids, uint32_t entity, uint32_t width)
	{
		constexpr uint32_t c_Side = 4;
		const uint32_t columns = width / c_Side;
		const uint32_t rows = static_cast<uint32_t>(picture.size() / width) / c_Side;
		std::vector<float> means(static_cast<size_t>(columns) * rows, -1.0f);
		float brightest = 0.0f;
		for (uint32_t block = 0; block < columns * rows; block++)
		{
			float mean = 0.0f;
			bool alone = true;
			for (uint32_t index = 0; index < c_Side * c_Side; index++)
			{
				const size_t pixel = static_cast<size_t>(block / columns * c_Side + index / c_Side) * width + block % columns * c_Side + index % c_Side;
				alone = alone && ids[pixel] == entity;
				mean += GetLuminance(picture[pixel]) / static_cast<float>(c_Side * c_Side);
			}
			means[block] = alone ? mean : -1.0f;
			brightest = std::max(brightest, means[block]);
		}
		float steepest = 0.0f;
		for (uint32_t block = 0; block < columns * rows; block++)
		{
			if (means[block] < 0.0f)
				continue;
			if (block % columns + 1 < columns && means[block + 1] >= 0.0f)
				steepest = std::max(steepest, std::abs(means[block + 1] - means[block]));
			if (block / columns + 1 < rows && means[block + columns] >= 0.0f)
				steepest = std::max(steepest, std::abs(means[block + columns] - means[block]));
		}
		return steepest / brightest;
	}

	void SetRoughness(SceneTestAssets& assets, FloorScene& scene, float roughness)
	{
		scene.Mirror.Roughness = roughness;
		scene.Floor.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(scene.Mirror);
		scene.Floor.MarkModified<MeshRendererComponent>();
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

	TEST_CASE("Without perspective, reflections do not depend on how far away the camera stands")
	{
		// A camera without perspective draws the same picture from any distance: rays that start further off the surface, or read textures
		// more coarsely, the further away it is, would show here.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.0f);
		// Above the view, and a low one that a ray must not start over.
		scene.AddBox(assets, UnlitColor({ 1.0f, 0.0f, 0.0f, 1.0f }), glm::vec3(0.0f, 6.0f, -4.0f), glm::vec3(3.0f, 2.0f, 2.0f));
		const glm::vec3 low(1.0f, 0.15f, 0.0f);
		const glm::vec3 lowSize(1.5f, 0.3f, 0.5f);
		scene.AddBox(assets, UnlitColor({ 0.0f, 1.0f, 0.0f, 1.0f }), low, lowSize);
		std::vector<glm::vec3> first;
		for (const float distance : { 8.0f, 60.0f })
		{
			CAPTURE(distance);
			SceneRenderer renderer(ReflectionSpecification("Orthographic", ReflectionsQuality::Traced));
			renderer.SetViewportSize(c_ViewSize, c_ViewSize);
			const SceneCamera camera = OrthographicLookAt(distance * glm::normalize(glm::vec3(0.0f, 1.0f, 2.0f)), glm::vec3(0.0f), 6.0f);
			Settle(gpu, renderer, scene.Contents, camera);
			REQUIRE(renderer.GetStats().TracedReflections);
			const std::vector<glm::vec3> picture = ReadPicture(renderer);
			uint32_t green = 0;
			uint32_t wrong = 0;
			for (const FloorRay& ray : FindFloorRays(camera, ReadIDs(renderer), GetID(scene.Floor)))
			{
				const glm::vec3& color = picture[static_cast<size_t>(ray.Pixel.y) * c_ViewSize + ray.Pixel.x];
				if (!FindBox(ray.Origin, ray.Direction, low, lowSize - 0.2f))
					continue;
				green++;
				wrong += color.g < 0.9f || color.r > 0.1f ? 1 : 0;
			}
			CHECK(green > 100);
			CHECK(wrong == 0);
			if (first.empty())
			{
				first = picture;
				continue;
			}
			uint32_t apart = 0;
			for (size_t pixel = 0; pixel < picture.size(); pixel++)
				apart += glm::any(glm::greaterThan(glm::abs(picture[pixel] - first[pixel]), glm::vec3(0.02f))) ? 1 : 0;
			MESSAGE(fmt::format("From {} m, {} pixels differ from the picture at 8 m", distance, apart));
			CHECK(apart < 100); // Edges: the matrices are rounded elsewhere
		}
		// Nor does the lobe of a rough floor.
		SetRoughness(assets, scene, 0.3f);
		first.clear();
		for (const float distance : { 8.0f, 60.0f })
		{
			SceneRenderer renderer(ReflectionSpecification("Orthographic", ReflectionsQuality::Traced));
			renderer.SetViewportSize(c_ViewSize, c_ViewSize);
			Settle(gpu, renderer, scene.Contents, OrthographicLookAt(distance * glm::normalize(glm::vec3(0.0f, 1.0f, 2.0f)), glm::vec3(0.0f), 6.0f));
			REQUIRE(renderer.GetStats().TracedReflections);
			const std::vector<glm::vec3> picture = ReadPicture(renderer);
			float most = 0.0f;
			for (size_t pixel = 0; pixel < first.size(); pixel++)
				most = std::max(most, std::abs(GetLuminance(picture[pixel]) - GetLuminance(first[pixel])));
			if (!first.empty())
			{
				MESSAGE(fmt::format("Roughness 0.3 from {} m: a pixel differs by at most {:.3f} from the picture at 8 m", distance, most));
				CHECK(most < 0.05f);
			}
			first = picture;
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Views of any size are reflected to their last row and column")
	{
		// A thread traces 2x2 pixels: sizes with an odd number of groups, or part of one, end in a thread of their own.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.0f);
		// Straight down: the floor fills the picture, and every ray ends at the sky.
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(0.0f), 1.0f, 40.0f);
		for (const float roughness : { 0.0f, 0.3f })
		{
			SetRoughness(assets, scene, roughness);
			for (const glm::uvec2 size : { glm::uvec2(72, 64), glm::uvec2(81, 33), glm::uvec2(7, 5) })
			{
				CAPTURE(roughness);
				CAPTURE(size.x);
				SceneRenderer renderer(ReflectionSpecification("Sizes", ReflectionsQuality::Traced));
				renderer.SetViewportSize(size.x, size.y);
				Settle(gpu, renderer, scene.Contents, camera);
				REQUIRE(renderer.GetStats().TracedReflections);
				uint32_t wrong = 0;
				for (const glm::vec4& traced : ReadHDRA(renderer.GetScreenReflectionTexture()))
					wrong += std::abs(traced.a - 1.0f) > 0.001f || std::abs(traced.b / renderer.GetStats().PreExposure - 0.5f) > 0.01f ? 1 : 0;
				CHECK(wrong == 0);
			}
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
		std::vector<uint8_t> tiles;
		for (int texel = 0; texel < 16; texel++)
		{
			const uint8_t tone = (texel + texel / 4) % 2 == 0 ? 255 : 90;
			AppendPixel(tiles, tone, tone, tone, 255);
		}
		paint.BaseColorMap = assets.AddTexture(4, 4, tiles, TextureFormat::RGBA8);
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
		// The rougher, the more of the lobe leaves the picture, for which the few rays of the fill stand in: measured 0.03, 0.06, 0.07 and
		// 0.10, and 0.08 less light at most.
		for (const auto& [roughness, bound] : { std::pair(0.1f, 0.04f), std::pair(0.2f, 0.09f), std::pair(0.3f, 0.1f), std::pair(0.45f, 0.13f) })
		{
			CAPTURE(roughness);
			SetRoughness(assets, scene, roughness);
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

	TEST_CASE("Curved metal blurs what stands around it as traced light does, large and small in the view")
	{
		// The mirror's rays of a curved surface fan out: its neighbors' alone would leave its lobe in patches.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.0f, glm::vec3(0.05f, 0.1f, 0.2f));
		scene.Floor.SetActive(false);
		scene.AddBox(assets, Glowing(glm::vec3(2.0f, 1.2f, 0.4f)), glm::vec3(-3.0f, 1.0f, 1.5f), glm::vec3(1.0f, 4.0f, 1.0f));
		scene.AddBox(assets, Glowing(glm::vec3(0.3f, 0.9f, 1.5f)), glm::vec3(3.0f, 0.0f, 2.0f), glm::vec3(0.5f, 3.0f, 2.0f));
		scene.AddBox(assets, Glowing(glm::vec3(1.5f, 1.5f, 1.5f)), glm::vec3(0.0f, 4.0f, 0.0f), glm::vec3(3.0f, 0.3f, 3.0f));
		Entity body = AddMesh(scene.Contents, BuiltinAssets::SphereMesh, assets.AddMaterial(scene.Mirror), glm::vec3(0.0f), "Body");
		struct Shape
		{
			const char* What;
			AssetHandle Mesh;
			float Distance;
			float Roughness;
			float Median;
			float High; // The 95th percentile
		};
		const Shape shapes[] = {
			{ "a chrome sphere", BuiltinAssets::SphereMesh, 1.6f, 0.05f, 0.01f, 0.6f },
			{ "a small chrome sphere", BuiltinAssets::SphereMesh, 4.0f, 0.05f, 0.05f, 1.5f },
			{ "a sphere", BuiltinAssets::SphereMesh, 1.6f, 0.3f, 0.1f, 0.35f },
			{ "a small sphere", BuiltinAssets::SphereMesh, 4.0f, 0.3f, 0.16f, 1.1f },
			{ "a rougher sphere", BuiltinAssets::SphereMesh, 1.6f, 0.45f, 0.12f, 0.35f },
			{ "a cylinder", BuiltinAssets::CylinderMesh, 1.6f, 0.3f, 0.1f, 0.3f },
			{ "a rougher cylinder", BuiltinAssets::CylinderMesh, 1.6f, 0.45f, 0.12f, 0.3f },
		};
		for (const Shape& shape : shapes)
		{
			CAPTURE(shape.What);
			CAPTURE(shape.Roughness);
			MaterialProperties metal = scene.Mirror;
			metal.Roughness = shape.Roughness;
			MeshRendererComponent& renderer = body.GetComponent<MeshRendererComponent>();
			renderer.Mesh = shape.Mesh;
			renderer.Material = assets.AddMaterial(metal);
			body.MarkModified<MeshRendererComponent>();
			const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.3f, shape.Distance), glm::vec3(0.0f), 1.0f, 45.0f);
			SceneRenderer drawn(ReflectionSpecification("Curved", ReflectionsQuality::Traced));
			drawn.SetViewportSize(c_ViewSize, c_ViewSize);
			Settle(gpu, drawn, scene.Contents, camera);
			REQUIRE(drawn.GetStats().TracedReflections);
			const std::vector<glm::vec3> picture = ReadPicture(drawn);
			const std::vector<uint32_t> ids = ReadIDs(drawn);
			const std::vector<glm::vec3> reference = TracePicture(gpu, drawn, scene.Contents, camera, PathOptions(1024));
			std::vector<float> apart;
			for (uint32_t y = 1; y + 1 < c_ViewSize; y++)
			{
				for (uint32_t x = 1; x + 1 < c_ViewSize; x++)
				{
					// Not the outline, whose pixels the path tracer averages.
					bool inside = true;
					for (int neighbor = 0; neighbor < 9; neighbor++)
						inside = inside && ids[static_cast<size_t>(y + neighbor / 3 - 1) * c_ViewSize + x + neighbor % 3 - 1] == GetID(body);
					if (inside)
						apart.push_back(std::abs(GetLuminance(picture, x, y) / GetLuminance(reference, x, y) - 1.0f));
				}
			}
			REQUIRE(apart.size() > 1000);
			std::sort(apart.begin(), apart.end());
			const float median = apart[apart.size() / 2];
			const float high = apart[apart.size() * 95 / 100];
			MESSAGE(fmt::format("{} at roughness {}: over {} pixels the median is {:.3f} off, the 95th percentile {:.3f}", shape.What, shape.Roughness, apart.size(), median, high));
			CHECK(median < shape.Median);
			CHECK(high < shape.High);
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
			SetRoughness(assets, scene, roughness);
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
		// The least of the bulbs' reflected light that is kept: measured 0.89 to 1.08.
		for (const auto& [roughness, kept] : { std::pair(0.1f, 0.85), std::pair(0.15f, 0.75), std::pair(0.2f, 0.8), std::pair(0.3f, 0.85), std::pair(0.45f, 0.85) })
		{
			CAPTURE(roughness);
			SetRoughness(assets, scene, roughness);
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
			const Flakes flakes = FindFlakes(picture, reference, ids, GetID(scene.Floor), 0.02f);
			MESSAGE(fmt::format("Roughness {}: {} flakes, at most {:.2f} times the light around; {} pixels lit by the bulbs; {:.3f} of their light is kept", roughness,
				flakes.Count, flakes.Worst, flakes.Lit, flakes.Light));
			CHECK(flakes.Lit > 50);
			CHECK(flakes.Count == 0);
			CHECK(flakes.Light > kept);
			CHECK(flakes.Light < 1.15); // None is held back, so what the few pixels that meet a bulb of two pixels make of it errs both ways
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A bright tube's streak in a floor is one, without gaps or copies beside it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.1f, glm::vec3(0.02f));
		// A tube of 6 cm, three pixels wide there, that stands on the floor's far side: its streak runs toward the camera down the picture's middle.
		scene.AddBox(assets, Glowing(glm::vec3(100.0f)), glm::vec3(0.0f, 1.3f, -2.0f), glm::vec3(0.06f, 1.6f, 0.06f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f), glm::vec3(0.0f, 0.0f, 0.9f), 1.0f, 25.0f); // As finely as a window of 400 rows
		for (const float roughness : { 0.08f, 0.15f, 0.19f, 0.21f, 0.3f, 0.45f })
		{
			CAPTURE(roughness);
			SetRoughness(assets, scene, roughness);
			SceneRenderer renderer(ReflectionSpecification("Tube", ReflectionsQuality::Traced));
			renderer.SetViewportSize(c_ViewSize, c_ViewSize);
			Settle(gpu, renderer, scene.Contents, camera);
			REQUIRE(renderer.GetStats().TracedReflections);
			const std::vector<glm::vec3> picture = ReadPicture(renderer);
			const std::vector<uint32_t> ids = ReadIDs(renderer);
			// Dips along a line: how much darker a pixel is than the brighter ones on both sides of it (as the eye takes light, up to white).
			const auto findDip = [](const std::vector<float>& line)
			{
				float dip = 0.0f;
				for (size_t place = 1; place + 1 < line.size(); place++)
				{
					const float before = *std::max_element(line.begin(), line.begin() + static_cast<std::ptrdiff_t>(place));
					const float after = *std::max_element(line.begin() + static_cast<std::ptrdiff_t>(place) + 1, line.end());
					dip = std::max(dip, std::min(before, after) - line[place]);
				}
				return dip;
			};
			const auto see = [&picture](uint32_t x, uint32_t y) { return std::sqrt(std::min(GetLuminance(picture, x, y), 1.0f)); };
			float across = 0.0f;
			std::vector<float> along;
			uint32_t rows = 0;
			for (uint32_t y = 0; y < c_ViewSize; y++)
			{
				if (ids[static_cast<size_t>(y) * c_ViewSize + c_ViewSize / 2] != GetID(scene.Floor))
					continue;
				std::vector<float> row;
				for (uint32_t x = 0; x < c_ViewSize; x++)
					row.push_back(see(x, y));
				across = std::max(across, findDip(row));
				along.push_back(0.5f * (see(c_ViewSize / 2 - 1, y) + see(c_ViewSize / 2, y)));
				rows += along.back() > 0.3f ? 1 : 0;
			}
			const float gap = findDip(along);
			MESSAGE(fmt::format("Roughness {}: a streak over {} rows; the deepest dip across it {:.3f}, along it {:.3f}", roughness, rows, across, gap));
			CHECK(rows > 20);
			CHECK(across < 0.1f);
			CHECK(gap < 0.25f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A glowing tube's streak in a rough floor is as bright and as wide as the path tracer's")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		constexpr float c_Sky = 0.02f;
		FloorScene scene(assets, 0.1f, glm::vec3(c_Sky));
		scene.AddBox(assets, Glowing(glm::vec3(100.0f)), glm::vec3(0.0f, 1.3f, -2.0f), glm::vec3(0.06f, 1.6f, 0.06f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f), glm::vec3(0.0f, 0.0f, 0.9f), 1.0f, 25.0f);
		for (const float roughness : { 0.15f, 0.25f, 0.35f, 0.5f })
		{
			CAPTURE(roughness);
			SetRoughness(assets, scene, roughness);
			SceneRenderer renderer(ReflectionSpecification("Streak", ReflectionsQuality::Traced));
			renderer.SetViewportSize(c_ViewSize, c_ViewSize);
			Settle(gpu, renderer, scene.Contents, camera);
			REQUIRE(renderer.GetStats().TracedReflections);
			const std::vector<glm::vec3> picture = ReadPicture(renderer);
			const std::vector<glm::vec3> reference = TracePicture(gpu, renderer, scene.Contents, camera, PathOptions(1024));
			const std::vector<uint32_t> ids = ReadIDs(renderer);
			// Of every row that the streak crosses: the middle nine pixels together, and how far from there its light lies, the sky's left out.
			std::vector<float> brightness;
			std::vector<float> width;
			for (uint32_t y = 0; y < c_ViewSize; y++)
			{
				if (ids[static_cast<size_t>(y) * c_ViewSize + c_ViewSize / 2] != GetID(scene.Floor))
					continue;
				const auto measure = [y](const std::vector<glm::vec3>& image)
				{
					float middle = 0.0f;
					for (uint32_t x = c_ViewSize / 2 - 4; x <= c_ViewSize / 2 + 4; x++)
						middle += (GetLuminance(image, x, y) - c_Sky) / 9.0f;
					float light = 0.0f;
					float spread = 0.0f;
					for (uint32_t x = 0; x < c_ViewSize; x++)
					{
						const float distance = std::abs(static_cast<float>(x) + 0.5f - 0.5f * static_cast<float>(c_ViewSize));
						light += GetLuminance(image, x, y) - c_Sky;
						spread += (GetLuminance(image, x, y) - c_Sky) * distance;
					}
					return glm::vec2(middle, spread / std::max(light, 1.0e-6f));
				};
				const glm::vec2 expected = measure(reference);
				if (expected.x < 0.1f)
					continue;
				const glm::vec2 found = measure(picture);
				brightness.push_back(found.x / expected.x);
				width.push_back(found.y / expected.y);
			}
			REQUIRE(brightness.size() > 20);
			const auto median = [](std::vector<float>& values)
			{
				std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2), values.end());
				return values[values.size() / 2];
			};
			const float bright = median(brightness);
			const float wide = median(width);
			MESSAGE(fmt::format("Roughness {}: over {} rows the streak is {:.3f} times as bright and {:.3f} times as wide", roughness, brightness.size(), bright, wide));
			CHECK(bright > 0.5f);
			CHECK(bright < 1.5f);
			CHECK(wide > 0.8f);
			CHECK(wide < 1.25f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A lamp's glow in a rough floor stays while a post passes before the lamp")
	{
		// In the mirror the post hides the whole lamp from the floor's own pixels, but not from the rest of their lobes.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr uint32_t c_Rows = 720;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.25f, glm::vec3(0.02f));
		scene.AddBox(assets, Glowing(glm::vec3(100.0f)), glm::vec3(0.0f, 0.95f, -2.0f), glm::vec3(0.06f, 1.6f, 0.06f));
		scene.AddBox(assets, Glowing(glm::vec3(0.0f)), glm::vec3(0.0f, 0.75f, 0.5f), glm::vec3(0.08f, 1.5f, 0.08f));
		// The narrower the lobe, the fewer of its rays pass the post, which is wider than the lamp: measured 0.15 and 0.56 at least.
		for (const auto& [roughness, kept] : { std::pair(0.25f, 0.08), std::pair(0.4f, 0.45) })
		{
			CAPTURE(roughness);
			SetRoughness(assets, scene, roughness);
			SceneRenderer renderer(ReflectionSpecification("Post", ReflectionsQuality::Traced));
			renderer.SetViewportSize(c_Rows, c_Rows);
			std::vector<double> glow; // Over the path tracer's, a step of 2 cm each
			std::string text;
			for (int step = -7; step <= 7; step++)
			{
				const float aside = 0.02f * static_cast<float>(step);
				const SceneCamera camera = LookAt(glm::vec3(aside, 1.2f, 4.0f), glm::vec3(aside, 0.0f, 0.4f));
				Settle(gpu, renderer, scene.Contents, camera);
				REQUIRE(renderer.GetStats().TracedReflections);
				const std::vector<uint32_t> ids = ReadIDs(renderer);
				const double shown = AddLight(ReadPicture(renderer), ids, GetID(scene.Floor), 0.02f);
				glow.push_back(shown / AddLight(TracePicture(gpu, renderer, scene.Contents, camera, PathOptions(64)), ids, GetID(scene.Floor), 0.02f));
				text += fmt::format(" {:.2f}", glow.back());
			}
			MESSAGE(fmt::format("Roughness {}: the glow over the path tracer's, step by step:{}", roughness, text));
			for (size_t step = 0; step < glow.size(); step++)
			{
				CAPTURE(step);
				CHECK(glow[step] > kept);
				CHECK(glow[step] < 1.3);
				if (step > 0)
					CHECK(std::abs(glow[step] - glow[step - 1]) < 0.4);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A lamp's glow in a rough floor is one soft light where it leaves the view and behind what stands on the floor")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr uint32_t c_Rows = 720;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.25f, glm::vec3(0.02f));
		scene.AddBox(assets, Glowing(glm::vec3(100.0f)), glm::vec3(0.0f, 0.95f, -2.0f), glm::vec3(0.06f, 1.6f, 0.06f));
		Entity platform = scene.AddBox(assets, Glowing(glm::vec3(0.0f)), glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(2.0f, 0.3f, 1.4f));
		struct Place
		{
			const char* Name;
			glm::vec3 Position;
			glm::vec3 Target;
			bool Platform;
			std::array<double, 3> Kept; // At each roughness
		};
		// The lamp's mirror image: wholly in view; cut by the lower edge; past the right edge, where only the lobe's few own rays meet it, so
		// that a narrow lobe's glow may be missing, but never stands in pieces; behind a platform. Measured 0.87, 0.68, 0 to 0.39 and 0.56 at least.
		const std::array<Place, 4> places { {
			{ "in view", { 0.0f, 1.2f, 4.0f }, { 0.0f, 0.0f, 0.4f }, false, { 0.75, 0.75, 0.8 } },
			{ "at the lower edge", { 0.0f, 1.6f, 2.0f }, { 0.0f, 1.35f, -2.0f }, false, { 0.6, 0.6, 0.55 } },
			{ "at the right edge", { 0.0f, 1.2f, 4.0f }, { -2.85f, 0.0f, 0.4f }, false, { -0.01, -0.01, 0.25 } },
			{ "behind a platform", { 0.0f, 1.2f, 4.0f }, { 0.0f, 0.0f, 0.4f }, true, { 0.55, 0.55, 0.45 } }
		} };
		const std::array<float, 3> roughnesses { 0.25f, 0.35f, 0.5f };
		for (size_t index = 0; index < roughnesses.size(); index++)
		{
			const float roughness = roughnesses[index];
			for (const Place& place : places)
			{
				CAPTURE(roughness);
				CAPTURE(place.Name);
				SetRoughness(assets, scene, roughness);
				platform.GetComponent<TransformComponent>().Translation.y = place.Platform ? 0.15f : -1.0f;
				platform.MarkModified<TransformComponent>();
				SceneRenderer renderer(ReflectionSpecification("Glow", ReflectionsQuality::Traced));
				renderer.SetViewportSize(c_Rows, c_Rows);
				const SceneCamera camera = LookAt(place.Position, place.Target);
				Settle(gpu, renderer, scene.Contents, camera);
				REQUIRE(renderer.GetStats().TracedReflections);
				const std::vector<uint32_t> ids = ReadIDs(renderer);
				const std::vector<glm::vec3> picture = ReadPicture(renderer);
				const std::vector<glm::vec3> reference = TracePicture(gpu, renderer, scene.Contents, camera, PathOptions(1024));
				const double kept = AddLight(picture, ids, GetID(scene.Floor), 0.02f) / AddLight(reference, ids, GetID(scene.Floor), 0.02f);
				const float step = FindSteepestStep(picture, ids, GetID(scene.Floor), c_Rows);
				const float expected = FindSteepestStep(reference, ids, GetID(scene.Floor), c_Rows);
				MESSAGE(fmt::format("Roughness {}, {}: {:.3f} times the light, the steepest step {:.3f} of the brightest, traced {:.3f}", roughness, place.Name, kept, step, expected));
				CHECK(kept > place.Kept[index]);
				CHECK(kept < 1.15);
				CHECK(step < expected);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A window's sheen on the rough floor of a dark room is as wide as the path tracer's, without holes or edges")
	{
		// The sky is far behind the window's frame: inside the window's mirror image the lobe's middle reaches it, its rim meets the wall.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.35f, glm::vec3(20.0f));
		const MaterialProperties wall = Glowing(glm::vec3(0.1f));
		scene.AddBox(assets, wall, glm::vec3(-2.375f, 1.5f, -4.1f), glm::vec3(3.25f, 3.0f, 0.2f)); // Beside, beside, below and above the window
		scene.AddBox(assets, wall, glm::vec3(2.375f, 1.5f, -4.1f), glm::vec3(3.25f, 3.0f, 0.2f));
		scene.AddBox(assets, wall, glm::vec3(0.0f, 0.4f, -4.1f), glm::vec3(1.5f, 0.8f, 0.2f));
		scene.AddBox(assets, wall, glm::vec3(0.0f, 2.5f, -4.1f), glm::vec3(1.5f, 1.0f, 0.2f));
		scene.AddBox(assets, wall, glm::vec3(-4.1f, 1.5f, 0.0f), glm::vec3(0.2f, 3.0f, 8.4f));
		scene.AddBox(assets, wall, glm::vec3(4.1f, 1.5f, 0.0f), glm::vec3(0.2f, 3.0f, 8.4f));
		scene.AddBox(assets, wall, glm::vec3(0.0f, 1.5f, 4.1f), glm::vec3(8.0f, 3.0f, 0.2f));
		scene.AddBox(assets, wall, glm::vec3(0.0f, 3.1f, 0.0f), glm::vec3(8.4f, 0.2f, 8.4f));
		const SceneCamera camera = LookAt(glm::vec3(1.2f, 1.6f, 3.2f), glm::vec3(0.0f, 0.1f, -1.2f));
		for (const auto& [roughness, rows] : { std::pair(0.25f, 360u), std::pair(0.35f, 360u), std::pair(0.5f, 360u), std::pair(0.5f, 720u) })
		{
			CAPTURE(roughness);
			CAPTURE(rows);
			SetRoughness(assets, scene, roughness);
			SceneRenderer renderer(ReflectionSpecification("Sheen", ReflectionsQuality::Traced));
			renderer.SetViewportSize(rows, rows);
			Settle(gpu, renderer, scene.Contents, camera);
			REQUIRE(renderer.GetStats().TracedReflections);
			const std::vector<uint32_t> ids = ReadIDs(renderer);
			const std::vector<glm::vec3> picture = ReadPicture(renderer);
			const std::vector<glm::vec3> reference = TracePicture(gpu, renderer, scene.Contents, camera, PathOptions(512));
			const std::vector<glm::vec2> blocks = AverageBlocks(picture, reference, ids, GetID(scene.Floor), rows, 8);
			float brightest = 0.0f;
			for (const glm::vec2& block : blocks)
				brightest = std::max(brightest, block.y);
			std::vector<float> shares;
			for (const glm::vec2& block : blocks)
			{
				if (block.y > 0.3f * brightest) // The sheen
					shares.push_back(block.x / block.y);
			}
			REQUIRE(shares.size() > 30);
			std::sort(shares.begin(), shares.end());
			const float low = shares[shares.size() / 20];
			const float middle = shares[shares.size() / 2];
			const float high = shares[shares.size() * 19 / 20];
			const float step = FindSteepestStep(picture, ids, GetID(scene.Floor), rows);
			const float expected = FindSteepestStep(reference, ids, GetID(scene.Floor), rows);
			MESSAGE(fmt::format("Roughness {}, {} rows: over {} blocks the sheen is {:.3f} times as bright, the 5th percentile {:.3f}, the 95th {:.3f}; the steepest step {:.3f}, traced {:.3f}",
				roughness, rows, shares.size(), middle, low, high, step, expected));
			CHECK(middle == doctest::Approx(1.0f).epsilon(0.2));
			CHECK(low > 0.75f);
			CHECK(high < 1.8f); // Along the sheen's edge, which is a little softer than traced
			CHECK(step < expected);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A floor's reflections go on up to the edge where a ramp begins")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr uint32_t c_Rows = 720;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.3f, glm::vec3(0.02f));
		for (int tube = 0; tube < 8; tube++) // Their glows cover the floor and the ramp whatever its slope
			scene.AddBox(assets, Glowing(glm::vec3(100.0f)), glm::vec3(0.0f, 0.3f + 0.6f * static_cast<float>(tube), -3.0f), glm::vec3(2.4f, 0.06f, 0.06f));
		const AssetHandle floor = scene.Floor.GetComponent<MeshRendererComponent>().Material;
		Entity ramp = AddMesh(scene.Contents, BuiltinAssets::PlaneMesh, floor, glm::vec3(0.0f), "Ramp");
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.6f, 4.0f), glm::vec3(0.0f, 0.0f, 0.6f), 1.0f, 40.0f);
		for (const float degrees : { 3.0f, 5.0f, 12.0f, 30.0f })
		{
			CAPTURE(degrees);
			const float slope = glm::radians(degrees);
			TransformComponent& transform = ramp.GetComponent<TransformComponent>();
			transform.Scale = glm::vec3(4.0f, 1.0f, 2.0f); // Its foot lies at z = 0.6
			transform.Translation = glm::vec3(0.0f, std::sin(slope), 0.6f - std::cos(slope));
			transform.Rotation = glm::vec3(slope, 0.0f, 0.0f);
			ramp.MarkModified<TransformComponent>();
			SceneRenderer renderer(ReflectionSpecification("Ramp", ReflectionsQuality::Traced));
			renderer.SetViewportSize(c_Rows, c_Rows);
			Settle(gpu, renderer, scene.Contents, camera);
			REQUIRE(renderer.GetStats().TracedReflections);
			const std::vector<uint32_t> ids = ReadIDs(renderer);
			const std::vector<glm::vec3> picture = ReadPicture(renderer);
			const std::vector<glm::vec3> reference = TracePicture(gpu, renderer, scene.Contents, camera, PathOptions(256));
			// The four pixels at the edge over those from the eighteenth on, over the path tracer's, in every column; on both sides.
			for (const bool above : { false, true })
			{
				std::array<double, 2> edge {};
				std::array<double, 2> beyond {};
				uint32_t columns = 0;
				for (uint32_t x = c_Rows / 4; x < c_Rows * 3 / 4; x++)
				{
					uint32_t y = 40;
					while (y + 40 < c_Rows && !(ids[static_cast<size_t>(y) * c_Rows + x] == GetID(scene.Floor) && ids[static_cast<size_t>(y - 1) * c_Rows + x] == GetID(ramp)))
						y++;
					if (y + 40 >= c_Rows)
						continue;
					columns++;
					for (uint32_t row = 0; row < 4; row++)
					{
						for (size_t image = 0; image < 2; image++)
						{
							const std::vector<glm::vec3>& from = image == 0 ? picture : reference;
							const auto at = [&](uint32_t away) { return GetLuminance(from[static_cast<size_t>(above ? y - 1 - away : y + away) * c_Rows + x]); };
							edge[image] += at(row);
							beyond[image] += at(18 + row);
						}
					}
				}
				REQUIRE(columns > 100);
				const double dip = edge[0] / beyond[0] / (edge[1] / beyond[1]);
				MESSAGE(fmt::format("A ramp of {} degrees, {}: at the edge {:.3f} times as bright as farther on, over the path tracer's", degrees, above ? "the ramp" : "the floor", dip));
				// On the floor before the steepest the rays meet the ramp, which reflects nothing in them: measured 0.65 there, else 0.71 to 1.2.
				CHECK(dip > 0.55);
				CHECK(dip < 1.35);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Bumps bend what a floor reflects as traced light is bent, smooth or rough")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.05f);
		for (int bar = 0; bar < 5; bar++)
			scene.AddBox(assets, Glowing(glm::vec3(4.0f, 2.0f, 1.0f)), glm::vec3(-2.0f + static_cast<float>(bar), 1.0f, -2.0f), glm::vec3(0.3f, 1.6f, 0.1f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.2f, 4.0f), glm::vec3(0.0f, 0.0f, 0.4f));
		// Even bumps lean every pixel alike: the picture shifts as a whole. Rippling water's differ from pixel to pixel.
		for (const bool ripples : { false, true })
		{
			scene.Mirror.NormalMap = ripples ? AssetHandle(UUID::Null()) : assets.AddSolidTexture(glm::u8vec4(140, 128, 254, 255), TextureFormat::RGBA8);
			scene.Mirror.Ripples = ripples ? 0.12f : 0.0f;
			scene.Mirror.RippleSize = 2.0f;
			for (const auto& [roughness, bound] : { std::pair(0.05f, 0.05f), std::pair(0.15f, 0.09f), std::pair(0.3f, 0.17f) })
			{
				CAPTURE(ripples);
				CAPTURE(roughness);
				SetRoughness(assets, scene, roughness);
				SceneRenderer renderer(ReflectionSpecification("Bumps", ReflectionsQuality::Traced));
				renderer.SetViewportSize(2 * c_ViewSize, 2 * c_ViewSize);
				Settle(gpu, renderer, scene.Contents, camera);
				REQUIRE(renderer.GetStats().TracedReflections);
				const std::vector<uint32_t> ids = ReadIDs(renderer);
				const std::vector<glm::vec3> picture = ReadPicture(renderer);
				const std::vector<glm::vec2> blocks = AverageBlocks(picture, TracePicture(gpu, renderer, scene.Contents, camera, PathOptions(256)), ids, GetID(scene.Floor),
					2 * c_ViewSize, 4);
				double off = 0.0;
				double light = 0.0;
				for (const glm::vec2& block : blocks)
				{
					off += std::abs(block.x - block.y);
					light += block.y;
				}
				MESSAGE(fmt::format("{}, roughness {}: {:.3f} of the light is misplaced over {} blocks", ripples ? "Ripples" : "A leaning normal map", roughness, off / light, blocks.size()));
				REQUIRE(blocks.size() > 1000);
				CHECK(off / light < bound);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("What a floor reflects sharply leaves no copy of itself on the rough floor beside it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr uint32_t c_Rows = 720;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.3f, glm::vec3(0.02f));
		// A glowing post's foot is sharp in the floor that blurs its top.
		Entity post = scene.AddBox(assets, Glowing(glm::vec3(100.0f)), glm::vec3(0.0f, 0.5f, 0.0f), glm::vec3(0.2f, 1.0f, 0.2f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.2f, 4.0f), glm::vec3(0.0f, 0.0f, 0.4f));
		SceneRenderer renderer(ReflectionSpecification("Foot", ReflectionsQuality::Traced));
		renderer.SetViewportSize(c_Rows, c_Rows);
		Settle(gpu, renderer, scene.Contents, camera);
		REQUIRE(renderer.GetStats().TracedReflections);
		const std::vector<uint32_t> ids = ReadIDs(renderer);
		const std::vector<glm::vec3> picture = ReadPicture(renderer);
		const std::vector<glm::vec3> reference = TracePicture(gpu, renderer, scene.Contents, camera, PathOptions(1024));
		// The floor's pixels beside the post, by how far away they are, over the post's lowest 12 rows.
		std::array<std::array<double, 16>, 2> beside {};
		uint32_t foot = c_Rows - 1;
		while (foot > 0 && ids[static_cast<size_t>(foot) * c_Rows + c_Rows / 2] != GetID(post))
			foot--;
		REQUIRE(foot > 40);
		for (uint32_t y = foot - 12; y < foot; y++)
		{
			uint32_t x = c_Rows / 2;
			while (ids[static_cast<size_t>(y) * c_Rows + x] == GetID(post))
				x++;
			for (uint32_t away = 0; away < 16; away++)
			{
				beside[0][away] += GetLuminance(picture[static_cast<size_t>(y) * c_Rows + x + away]) / 12.0;
				beside[1][away] += GetLuminance(reference[static_cast<size_t>(y) * c_Rows + x + away]) / 12.0;
			}
		}
		std::string text;
		double most = 0.0;
		for (uint32_t away = 0; away < 16; away++)
		{
			text += fmt::format(" {:.2f}/{:.2f}", beside[0][away], beside[1][away]);
			if (away >= 4)
				most = std::max(most, beside[0][away] - beside[0][std::min(away + 1, 15u)]);
		}
		MESSAGE(fmt::format("Beside a glowing post's foot, shown/traced by pixels away:{}; the most from one to the next {:.2f}", text, most));
		CHECK(most < 1.5);

		// A smooth patch of 1.25 m, as a puddle, in the same plane shows a lamp sharply, across its edge: the rough floor beyond is what it is without.
		post.GetComponent<TransformComponent>().Translation = glm::vec3(1.25f, 1.0f, -3.0f);
		post.GetComponent<TransformComponent>().Scale = glm::vec3(0.2f, 0.3f, 0.2f);
		post.MarkModified<TransformComponent>();
		const SceneCamera above = LookAt(glm::vec3(0.0f, 1.0f, 3.0f), glm::vec3(0.0f, 0.0f, 0.0f), 1.0f, 40.0f);
		std::array<std::vector<glm::vec3>, 2> shown;
		std::vector<FloorRay> places;
		for (const bool puddle : { false, true })
		{
			constexpr int c_Texels = 256; // Of 7.8 cm
			std::vector<uint8_t> pixels;
			for (int texel = 0; texel < c_Texels * c_Texels; texel++)
			{
				const int away = std::max(std::abs(2 * (texel % c_Texels) + 1 - c_Texels), std::abs(2 * (texel / c_Texels) + 1 - c_Texels));
				const uint8_t value = puddle && away < 16 ? 38 : 255;
				pixels.insert(pixels.end(), { value, value, value, 255 });
			}
			scene.Mirror.RoughnessMap = assets.AddTexture(c_Texels, c_Texels, pixels, TextureFormat::RGBA8);
			SetRoughness(assets, scene, 0.35f);
			SceneRenderer view(ReflectionSpecification("Puddle", ReflectionsQuality::Traced));
			view.SetViewportSize(c_ViewSize, c_ViewSize);
			Settle(gpu, view, scene.Contents, above);
			shown[puddle ? 1 : 0] = ReadPicture(view);
			places = FindFloorRays(above, ReadIDs(view), GetID(scene.Floor));
		}
		float changed = 1.0f;
		uint32_t inside = 0;
		for (const FloorRay& place : places)
		{
			const float without = GetLuminance(shown[0], place.Pixel.x, place.Pixel.y);
			const float with = GetLuminance(shown[1], place.Pixel.x, place.Pixel.y);
			const float away = std::max(std::abs(place.Origin.x), std::abs(place.Origin.z));
			if (away > 0.7f)
				changed = std::max({ changed, with / without, without / with });
			inside += away < 0.6f && with > 5.0f * without ? 1 : 0;
		}
		MESSAGE(fmt::format("A puddle shows the lamp at {} pixels; beyond it a pixel is at most {:.2f} times as bright as without, or as dark", inside, changed));
		CHECK(inside > 5);
		CHECK(changed < 1.3f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("At a wall's foot a floor shows the wall, also where the level of detail that rays meet stands in front of the drawn one")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		const float levelError = 0.9f * RaySceneSettings().LevelError; // Within what the reflections' rays may meet
		SceneTestAssets assets;
		// A wall beside the camera whose coarser level is a little thicker, before a bright sky.
		const Ref<Mesh> cube = MeshFactory::CreateCube(1.0f);
		REQUIRE(cube);
		const glm::vec3 half(0.2f, 1.5f, 4.5f);
		std::vector<glm::vec3> positions;
		std::vector<MeshVertexAttributes> attributes;
		std::vector<uint32_t> indices;
		Submesh wall = cube->GetSubmeshes()[0];
		wall.LODs.clear();
		for (const float thicker : { 0.0f, levelError })
		{
			const uint32_t first = static_cast<uint32_t>(positions.size());
			wall.LODs.push_back({ static_cast<uint32_t>(indices.size()), static_cast<uint32_t>(cube->GetIndices().size()), thicker });
			for (const uint32_t index : cube->GetIndices())
				indices.push_back(first + index);
			for (const glm::vec3& position : cube->GetPositions())
				positions.push_back(position * 2.0f * (half + glm::vec3(thicker, 0.0f, 0.0f)));
			attributes.insert(attributes.end(), cube->GetAttributes().begin(), cube->GetAttributes().end());
		}
		wall.VertexCount = static_cast<uint32_t>(positions.size());
		std::string error;
		const Ref<Mesh> mesh = Mesh::Create(std::move(positions), std::move(attributes), std::move(indices), { wall }, &error);
		REQUIRE_MESSAGE(mesh, error);
		FloorScene scene(assets, 0.0f, glm::vec3(1.0f));
		AddMesh(scene.Contents, assets.Add(mesh, "Wall"), assets.AddMaterial(Glowing(glm::vec3(0.2f))), glm::vec3(-1.2f, half.y, 0.0f), "Wall");
		const SceneCamera camera = LookAt(glm::vec3(0.2f, 1.6f, 3.0f), glm::vec3(-0.6f, 0.2f, 0.5f));
		// TracedHigh's wall sends rays too, up to the sky: none of their light belongs on the floor.
		// So many rows as it takes for the level's error to cover pixels, and so many that a floor takes a ray per 2x2 pixels.
		for (const auto& [roughness, mode, size] : { std::tuple(0.05f, ReflectionsQuality::Traced, 720u), std::tuple(0.4f, ReflectionsQuality::Traced, 720u),
			std::tuple(0.4f, ReflectionsQuality::TracedHigh, 720u), std::tuple(0.4f, ReflectionsQuality::Traced, 1600u) })
		{
			CAPTURE(size);
			CAPTURE(roughness);
			CAPTURE(RendererQuality::ReflectionsQualityToString(mode));
			SetRoughness(assets, scene, roughness);
			SceneRenderer renderer(ReflectionSpecification("Foot", mode));
			renderer.SetViewportSize(size, size);
			Settle(gpu, renderer, scene.Contents, camera);
			REQUIRE(renderer.GetStats().TracedReflections);
			const std::vector<glm::vec3> picture = ReadPicture(renderer);
			const std::vector<uint32_t> ids = ReadIDs(renderer);
			REQUIRE(ids.size() == static_cast<size_t>(size) * size);
			// In every row the floor's two pixels beside the wall, against those from the twelfth on.
			std::vector<float> foot;
			for (uint32_t y = 0; y < size; y++)
			{
				const size_t row = static_cast<size_t>(y) * size;
				uint32_t x = 1;
				while (x < size && (ids[row + x] != GetID(scene.Floor) || ids[row + x - 1] == GetID(scene.Floor)))
					x++;
				if (x + 16 < size)
				{
					foot.push_back((GetLuminance(picture[row + x]) + GetLuminance(picture[row + x + 1]))
						/ (GetLuminance(picture[row + x + 12]) + GetLuminance(picture[row + x + 13])));
				}
			}
			REQUIRE(foot.size() > 200);
			std::sort(foot.begin(), foot.end());
			MESSAGE(fmt::format("{}, roughness {}: in {} of {} rows the floor beside the wall is {:.3f} times as bright as a little farther on, the 95th percentile {:.3f}",
				RendererQuality::ReflectionsQualityToString(mode), roughness, foot.size(), size,
				foot[foot.size() / 2], foot[foot.size() * 95 / 100]));
			CHECK(foot[foot.size() / 2] < 1.05f);
			CHECK(foot[foot.size() * 95 / 100] < 1.2f); // The others see the wall's far end
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("In a corner a floor shows the walls, as well where they send rays of their own")
	{
		// Beside TracedHigh's walls the picture's wide texels are theirs, and so is the light of the rays that leave it, up to the bright sky.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr uint32_t c_Rows = 1080;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.0f, glm::vec3(4.0f));
		// They glow alike, but nothing leaves the unlit ones.
		MaterialProperties properties;
		properties.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		properties.IOR = 1.0f;
		properties.EmissiveColor = glm::vec3(0.1f);
		properties.Roughness = 0.9f;
		const AssetHandle lit = assets.AddMaterial(properties);
		const AssetHandle unlit = assets.AddMaterial(UnlitColor({ 0.1f, 0.1f, 0.1f, 1.0f }));
		Entity side = scene.AddBox(assets, properties, glm::vec3(-3.2f, 0.75f, 0.0f), glm::vec3(0.4f, 1.5f, 8.0f));
		Entity back = scene.AddBox(assets, properties, glm::vec3(0.0f, 0.75f, -1.7f), glm::vec3(8.0f, 1.5f, 0.4f));
		const SceneCamera camera = LookAt(glm::vec3(2.2f, 1.6f, 2.4f), glm::vec3(-2.4f, 0.9f, -1.5f));
		for (const float roughness : { 0.45f, 0.65f, 0.9f })
		{
			CAPTURE(roughness);
			SetRoughness(assets, scene, roughness);
			std::vector<uint32_t> ids;
			const auto draw = [&](AssetHandle material)
			{
				for (Entity* wall : { &side, &back })
				{
					wall->GetComponent<MeshRendererComponent>().Material = material;
					wall->MarkModified<MeshRendererComponent>();
				}
				SceneRenderer renderer(ReflectionSpecification("Corner", ReflectionsQuality::TracedHigh));
				renderer.SetViewportSize(c_Rows, c_Rows);
				Settle(gpu, renderer, scene.Contents, camera);
				REQUIRE(renderer.GetStats().TracedReflections);
				ids = ReadIDs(renderer);
				return ReadPicture(renderer);
			};
			const std::vector<glm::vec3> alone = draw(unlit);
			const std::vector<glm::vec3> both = draw(lit);
			REQUIRE(ids.size() == static_cast<size_t>(c_Rows) * c_Rows);
			// The floor's sixteen pixels below the walls in every column.
			std::vector<float> off;
			for (uint32_t x = 0; x < c_Rows; x++)
			{
				const auto isFloor = [&](uint32_t row) { return ids[static_cast<size_t>(row) * c_Rows + x] == GetID(scene.Floor); };
				const auto isWall = [&](uint32_t row)
				{
					const uint32_t id = ids[static_cast<size_t>(row) * c_Rows + x];
					return id == GetID(side) || id == GetID(back);
				};
				uint32_t y = 1;
				while (y < c_Rows && !(isFloor(y) && isWall(y - 1)))
					y++;
				for (uint32_t row = y; row < std::min(y + 16, c_Rows) && isFloor(row); row++)
				{
					const size_t at = static_cast<size_t>(row) * c_Rows + x;
					off.push_back(std::abs(GetLuminance(both[at]) / std::max(GetLuminance(alone[at]), 1.0e-4f) - 1.0f));
				}
			}
			REQUIRE(off.size() > 10000);
			std::sort(off.begin(), off.end());
			MESSAGE(fmt::format("Roughness {}: over {} pixels the median is {:.3f} off, the 95th percentile {:.3f}", roughness, off.size(), off[off.size() / 2],
				off[off.size() * 95 / 100]));
			CHECK(off[off.size() / 2] < 0.05f);
			CHECK(off[off.size() * 95 / 100] < 0.2f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Where a view has rows enough for fewer rays and looks, a rough floor shows the same as with a row less")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.3f, glm::vec3(0.02f));
		scene.AddBox(assets, Glowing(glm::vec3(100.0f)), glm::vec3(-0.2f, 1.3f, -2.0f), glm::vec3(0.06f, 1.6f, 0.06f));
		scene.AddBox(assets, Glowing(glm::vec3(100.0f, 70.0f, 40.0f)), glm::vec3(0.4f, 1.0f, -1.0f), glm::vec3(0.08f));
		// Straight at the floor's near end: its picture leaves the view at the top and at both sides.
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f), glm::vec3(0.0f, 0.0f, 0.9f), 0.16f, 45.0f);
		// The rows from which on a floor of that roughness takes a ray per 2x2 pixels (c_SparseLobe in Include/TracedReflections.slang), and from
		// which on every one fewer places of the picture (c_FinePictureHeight).
		for (const auto& [roughness, limit] : { std::pair(0.25f, 1024u), std::pair(0.25f, 1600u), std::pair(0.45f, 1600u) })
		{
			CAPTURE(roughness);
			CAPTURE(limit);
			const uint32_t side = limit / 100; // Of the blocks of pixels that are compared
			const uint32_t width = limit * 4 / 25;
			SetRoughness(assets, scene, roughness);
			// What the floor's blocks of pixels show: drawn, and with the last renderer traced.
			const auto average = [&](const std::vector<glm::vec3>& picture, const std::vector<uint32_t>& ids)
			{
				std::vector<float> blocks;
				for (uint32_t top = 0; top + side < limit; top += side)
				{
					for (uint32_t left = 0; left + side <= width; left += side)
					{
						float light = 0.0f;
						bool floor = true;
						for (uint32_t index = 0; index < side * side; index++)
						{
							const size_t pixel = static_cast<size_t>(top + index / side) * width + left + index % side;
							light += GetLuminance(picture[pixel]) / static_cast<float>(side * side);
							floor = floor && ids[pixel] == GetID(scene.Floor);
						}
						blocks.push_back(floor ? light : -1.0f);
					}
				}
				return blocks;
			};
			std::array<std::vector<float>, 2> drawn;
			std::vector<float> traced;
			for (const uint32_t rows : { limit - 1, limit })
			{
				SceneRenderer renderer(ReflectionSpecification("Rows", ReflectionsQuality::Traced));
				renderer.SetViewportSize(width, rows);
				Settle(gpu, renderer, scene.Contents, camera);
				REQUIRE(renderer.GetStats().TracedReflections);
				const std::vector<uint32_t> ids = ReadIDs(renderer);
				REQUIRE(ids.size() == static_cast<size_t>(width) * rows);
				drawn[rows == limit ? 1 : 0] = average(ReadPicture(renderer), ids);
				if (rows == limit)
					traced = average(TracePicture(gpu, renderer, scene.Contents, camera, PathOptions(256)), ids);
			}
			std::array<std::vector<float>, 2> off;
			std::array<double, 2> light {};
			double expected = 0.0;
			for (size_t block = 0; block < traced.size(); block++)
			{
				if (drawn[0][block] < 0.0f || traced[block] < 0.0f)
					continue;
				expected += traced[block];
				for (size_t rows = 0; rows < 2; rows++)
				{
					off[rows].push_back(std::abs(drawn[rows][block] - traced[block]) / std::max(traced[block], 0.02f));
					light[rows] += drawn[rows][block];
				}
			}
			REQUIRE(off[0].size() > 200);
			for (std::vector<float>& values : off)
				std::sort(values.begin(), values.end());
			const size_t middle = off[0].size() / 2;
			const size_t most = off[0].size() * 95 / 100;
			MESSAGE(fmt::format("Roughness {}: over {} blocks of the floor {} rows are {:.3f} off traced (95th percentile {:.3f}, {:.3f} times the light), {} rows {:.3f} ({:.3f}, {:.3f})",
				roughness, off[0].size(), limit - 1, off[0][middle], off[0][most], light[0] / expected, limit, off[1][middle], off[1][most], light[1] / expected));
			CHECK(off[1][middle] < off[0][middle] + 0.05f);
			CHECK(off[1][most] < off[0][most] + 0.15f);
			CHECK(light[1] / light[0] == doctest::Approx(1.0).epsilon(0.03));
			for (size_t rows = 0; rows < 2; rows++)
			{
				CHECK(off[rows][middle] < 0.2f);
				CHECK(light[rows] / expected > 0.9);
				CHECK(light[rows] / expected < 1.1);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The sun's glint on a chrome ball leaves no dots in a polished floor")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.12f);
		MaterialProperties chrome = scene.Mirror;
		chrome.Roughness = 0.05f;
		AddMesh(scene.Contents, BuiltinAssets::SphereMesh, assets.AddMaterial(chrome), glm::vec3(0.0f, 0.8f, 0.0f), "Ball").GetComponent<TransformComponent>().Scale = glm::vec3(1.4f);
		Entity sun = scene.Contents.CreateEntity("Sun");
		sun.AddComponent<DirectionalLightComponent>().Intensity = 8.0f;
		sun.GetComponent<TransformComponent>().Rotation = glm::quat(glm::vec3(glm::radians(-50.0f), glm::radians(40.0f), 0.0f));
		for (const float roughness : { 0.12f, 0.19f, 0.25f })
		{
			CAPTURE(roughness);
			SetRoughness(assets, scene, roughness);
			for (int place = 0; place < 4; place++) // A few centimeters on: dots came and went
			{
				CAPTURE(place);
				const float aside = 0.04f * static_cast<float>(place);
				const SceneCamera camera = LookAt(glm::vec3(aside, 1.5f, 4.0f), glm::vec3(aside, 0.2f, 0.0f));
				SceneRenderer renderer(ReflectionSpecification("Glint", ReflectionsQuality::Traced));
				renderer.SetViewportSize(c_ViewSize, c_ViewSize);
				Settle(gpu, renderer, scene.Contents, camera);
				REQUIRE(renderer.GetStats().TracedReflections);
				const std::vector<glm::vec3> picture = ReadPicture(renderer);
				const std::vector<uint32_t> ids = ReadIDs(renderer);
				// A dot: brighter than everything two and three pixels around it, by what is seen.
				uint32_t dots = 0;
				float strongest = 0.0f;
				for (uint32_t y = 3; y + 3 < c_ViewSize; y++)
				{
					for (uint32_t x = 3; x + 3 < c_ViewSize; x++)
					{
						bool floor = true;
						float around = 0.0f;
						for (int row = -3; row <= 3; row++)
						{
							for (int column = -3; column <= 3; column++)
							{
								const size_t pixel = static_cast<size_t>(static_cast<int>(y) + row) * c_ViewSize + static_cast<size_t>(static_cast<int>(x) + column);
								floor = floor && ids[pixel] == GetID(scene.Floor);
								if (std::max(std::abs(row), std::abs(column)) == 3)
									around = std::max(around, GetLuminance(picture[pixel]));
							}
						}
						if (!floor)
							continue;
						const float over = std::sqrt(std::min(GetLuminance(picture, x, y), 1.0f)) - std::sqrt(std::min(around, 1.0f));
						strongest = std::max(strongest, over);
						dots += over > 0.05f ? 1 : 0;
					}
				}
				MESSAGE(fmt::format("Roughness {}, place {}: {} pixels stand out, by at most {:.3f}", roughness, place, dots, strongest));
				CHECK(dots <= 9); // One soft spot at most
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Small bright lamps do not blink on a rough floor as the camera strafes, with a history or without")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.1f, glm::vec3(0.02f));
		std::array<Entity, 6> bulbs;
		for (size_t index = 0; index < bulbs.size(); index++)
			bulbs[index] = scene.AddBox(assets, UnlitColor(glm::vec4(1.0f)), glm::vec3(-2.5f + static_cast<float>(index), 1.0f + 0.7f * static_cast<float>(index % 3), -2.0f), glm::vec3(1.0f));
		// Bulbs of two pixels in a small view; in a narrow one with rows enough for a ray per 2x2 pixels about the smallest that rays meet at all
		// (RaySceneSettings::MinAngle), with as much light.
		struct Size
		{
			uint32_t Width;
			uint32_t Rows;
			float Bulb;
			float Brightness;
			float Start; // Of the camera's way aside
			float Step;  // A quarter of a pixel at the bulbs
		};
		constexpr Size c_Sizes[] = { { c_ViewSize, c_ViewSize, 0.08f, 100.0f, 0.0f, 0.01f }, { 320, 1600, 0.04f, 400.0f, 0.5f, 0.001f } };
		PostProcessComponent& post = GetPostProcess(scene.Contents);
		post.AntiAliasingMethod = AntiAliasingMode::TAA;
		for (const auto& [roughness, size] : { std::pair(0.12f, 0), std::pair(0.2f, 0), std::pair(0.3f, 0), std::pair(0.3f, 1), std::pair(0.45f, 1) })
		{
			const auto& [width, rows, bulb, brightness, start, step] = c_Sizes[size];
			CAPTURE(rows);
			for (Entity& lamp : bulbs)
			{
				lamp.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(Glowing(brightness * glm::vec3(1.0f, 0.7f, 0.4f)));
				lamp.MarkModified<MeshRendererComponent>();
				lamp.GetComponent<TransformComponent>().Scale = glm::vec3(bulb);
				lamp.MarkModified<TransformComponent>();
			}
			SetRoughness(assets, scene, roughness);
			for (const bool history : { false, true })
			{
				CAPTURE(roughness);
				CAPTURE(history);
				post.AntiAliasing = history;
				SceneRendererSpecification specification = ReflectionSpecification("Strafe", ReflectionsQuality::Traced);
				specification.TemporalAntiAliasing = history;
				SceneRenderer renderer(specification);
				renderer.SetViewportSize(width, rows);
				const auto lookFrom = [&](int frame)
				{
					const float aside = start + step * static_cast<float>(frame);
					return LookAt(glm::vec3(aside, 1.5f, 5.0f), glm::vec3(aside, 0.0f, 0.0f), static_cast<float>(width) / static_cast<float>(rows));
				};
				Settle(gpu, renderer, scene.Contents, lookFrom(0));
				for (int frame = 0; frame < (history ? 32 : 0); frame++)
					REQUIRE(renderer.Render(scene.Contents, lookFrom(0)));
				REQUIRE(renderer.GetStats().TracedReflections);
				std::vector<glm::vec3> previous;
				std::vector<uint32_t> previousIDs;
				double blinks = 0.0; // How far a pixel leaves what the two pixels around it showed the frame before, as the eye takes light
				float worst = 0.0f;
				float brightest = 0.0f;
				for (int frame = 0; frame <= 24; frame++)
				{
					REQUIRE(renderer.Render(scene.Contents, lookFrom(frame)));
					std::vector<glm::vec3> picture = ReadHDR(renderer.GetResolvedHDRTexture());
					for (glm::vec3& color : picture)
						color = glm::vec3(std::sqrt(std::min(GetLuminance(color) / renderer.GetStats().PreExposure, 1.0f)));
					const std::vector<uint32_t> ids = ReadIDs(renderer);
					for (uint32_t y = 2; frame > 0 && y + 2 < rows; y++)
					{
						for (uint32_t x = 2; x + 2 < width; x++)
						{
							bool floor = true; // Not the lamps themselves, nor their edges
							float low = 1.0f;
							float high = 0.0f;
							for (uint32_t row = y - 2; row <= y + 2; row++)
							{
								for (uint32_t column = x - 2; column <= x + 2; column++)
								{
									const size_t pixel = static_cast<size_t>(row) * width + column;
									floor = floor && ids[pixel] == GetID(scene.Floor) && previousIDs[pixel] == GetID(scene.Floor);
									low = std::min(low, previous[pixel].r);
									high = std::max(high, previous[pixel].r);
								}
							}
							if (!floor)
								continue;
							const float now = picture[static_cast<size_t>(y) * width + x].r;
							const float blink = std::max({ now - high, low - now, 0.0f });
							worst = std::max(worst, blink);
							brightest = std::max(brightest, now);
							blinks += blink;
						}
					}
					previous = std::move(picture);
					previousIDs = ids;
				}
				const double mean = blinks / (24.0 * width * rows);
				MESSAGE(fmt::format("Roughness {}, {} rows, {}: a pixel blinks by {:.5f} a frame, at most by {:.3f}, where the brightest is {:.2f}", roughness, rows, history ? "TAA" : "no anti-aliasing", mean, worst, brightest));
				CHECK(brightest > 0.5f);
				CHECK(mean < 0.002);
				CHECK(worst < 0.5f); // The bulbs' sharp mirror images step from pixel to pixel as the bulbs do
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("What reflects nothing sends no rays: an intensity of 0, unlit surfaces and a light's own panel")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.0f);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(0.0f), 1.0f, 60.0f);
		Entity sheet = scene.AddBox(assets, UnlitColor({ 1.0f, 0.0f, 0.0f, 1.0f }), glm::vec3(-0.6f, 0.05f, 0.0f), glm::vec3(1.0f, 0.1f, 1.0f));
		Entity panel = scene.AddBox(assets, scene.Mirror, glm::vec3(0.6f, 0.05f, 0.0f), glm::vec3(1.0f, 0.1f, 1.0f));
		panel.AddComponent<LightSurfaceComponent>();
		Entity light = scene.Contents.CreateEntity("Light");
		light.AddComponent<RectLightComponent>();
		light.GetComponent<TransformComponent>().Translation = glm::vec3(0.6f, 0.2f, 0.0f);
		for (const ReflectionsQuality reflections : { ReflectionsQuality::Traced, ReflectionsQuality::TracedHigh })
		{
			for (const float intensity : { 1.0f, 0.5f, 0.0f })
			{
				CAPTURE(static_cast<int>(reflections));
				CAPTURE(intensity);
				GetPostProcess(scene.Contents).ScreenSpaceReflectionsIntensity = intensity;
				SceneRenderer renderer(ReflectionSpecification("Nothing", reflections));
				renderer.SetViewportSize(c_ViewSize, c_ViewSize);
				Settle(gpu, renderer, scene.Contents, camera);
				CHECK(renderer.GetStats().TracedReflections == (intensity > 0.0f));
				CHECK_FALSE(renderer.GetStats().TracedReflectionsPending);
				CHECK(renderer.GetStats().RayTracing == (intensity > 0.0f));
				const std::vector<glm::vec4> traced = ReadHDRA(renderer.GetScreenReflectionTexture());
				const std::vector<uint32_t> ids = ReadIDs(renderer);
				uint32_t counts[3] = {};
				uint32_t wrong = 0;
				for (size_t pixel = 0; pixel < ids.size(); pixel++)
				{
					const Entity entities[] = { scene.Floor, sheet, panel };
					for (int index = 0; index < 3; index++)
					{
						if (ids[pixel] != GetID(entities[index]))
							continue;
						counts[index]++;
						wrong += std::abs(traced[pixel].a - (index == 0 ? intensity : 0.0f)) > 0.001f ? 1 : 0;
					}
				}
				for (const uint32_t count : counts)
					CHECK(count > 1000);
				CHECK(wrong == 0);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("In a room with global illumination reflections show the light it brings")
	{
		// The wall behind the camera in a mirror, against the same wall looked at: without the field at the hits it would miss what bounced.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		BuildGlowingBox(scene, assets, glm::vec3(-2.0f, 0.0f, -2.0f), glm::vec3(2.0f, 3.0f, 2.0f), 0.6f, 1.0f); // Faintly: every level's field takes that
		MaterialProperties silver;
		silver.BaseColor = glm::vec4(1.0f);
		silver.Metallic = 1.0f;
		silver.Roughness = 0.0f;
		Entity mirror = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(silver), glm::vec3(0.0f, 1.5f, -1.95f), "Mirror");
		mirror.GetComponent<TransformComponent>().Scale = glm::vec3(3.0f, 2.0f, 0.1f);
		PostProcessComponent& post = GetPostProcess(scene);
		post.ScreenSpaceReflections = true;
		const glm::uvec2 size(c_ViewSize);
		const SceneCamera toMirror = MeasureCamera(glm::vec3(0.0f, 1.5f, 0.0f), glm::vec3(0.0f, 1.5f, -2.0f), 60.0f, size);
		const SceneCamera toWall = MeasureCamera(glm::vec3(0.0f, 1.5f, -1.5f), glm::vec3(0.0f, 1.5f, 2.0f), 80.0f, size);
		SceneRenderOptions options;
		options.HDROutput = true;
		options.PreExposure = 1.0f / 16.0f;
		float dark = 0.0f; // The mirrored wall's light without global illumination
		for (const auto& [level, nearProbes] : { std::pair(GlobalIlluminationLevel::Off, false), std::pair(GlobalIlluminationLevel::HighTraced, false),
				 std::pair(GlobalIlluminationLevel::High, false), std::pair(GlobalIlluminationLevel::UltraTraced, true) })
		{
			CAPTURE(static_cast<int>(level));
			const bool illumination = level != GlobalIlluminationLevel::Off;
			post.GlobalIllumination = illumination;
			SceneRendererSpecification specification = ReflectionSpecification("Room", ReflectionsQuality::Traced);
			specification.Quality.GlobalIllumination = level;
			specification.GlobalIllumination.VoxelizeTrianglesOnCut = 0;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_ViewSize, c_ViewSize);
			const auto draw = [&](const SceneCamera& camera)
			{
				REQUIRE(RunFramesUntil(gpu, [&]()
				{
					REQUIRE(renderer.Render(scene, camera, nullptr, options));
					const SceneRendererStats& stats = renderer.GetStats();
					return stats.PendingAssets == 0 && !stats.TracedReflectionsPending && (!illumination || stats.GlobalIlluminationSettled);
				}));
				CHECK(renderer.GetStats().GlobalIllumination == illumination);
				REQUIRE(renderer.GetStats().TracedReflections);
				CHECK(renderer.GetStats().GINearProbesShaded == nearProbes);
				return ReadPicture(renderer);
			};
			const std::vector<glm::vec3> wall = draw(toWall);
			const std::vector<glm::vec3> mirrored = draw(toMirror);
			const std::vector<uint32_t> ids = ReadIDs(renderer);
			std::vector<float> ratios;
			double sum = 0.0;
			for (uint32_t y = 0; y < c_ViewSize; y += 3)
			{
				for (uint32_t x = 0; x < c_ViewSize; x += 3)
				{
					if (ids[static_cast<size_t>(y) * c_ViewSize + x] != GetID(mirror))
						continue;
					const PixelRay ray = GetPixelRay(toMirror, glm::vec2(x, y) + 0.5f, glm::vec2(size));
					const glm::vec3 place = ray.Origin + ray.Direction * ((-1.9f - ray.Origin.z) / ray.Direction.z);
					const glm::vec3 back(ray.Direction.x, ray.Direction.y, -ray.Direction.z);
					const glm::vec3 seen = place + back * ((2.0f - place.z) / back.z);
					if (std::abs(seen.x) > 1.6f || std::abs(seen.y - 1.5f) > 1.1f)
						continue;
					const glm::uvec2 pixel = ProjectToPixel(toWall, seen, c_ViewSize, c_ViewSize);
					ratios.push_back(GetLuminance(mirrored, x, y) / GetLuminance(wall, pixel.x, pixel.y));
					sum += GetLuminance(mirrored, x, y);
				}
			}
			REQUIRE(ratios.size() > 200);
			std::sort(ratios.begin(), ratios.end());
			const float mean = static_cast<float>(sum / static_cast<double>(ratios.size()));
			MESSAGE(fmt::format("GI level {}: the mirrored wall over the wall itself {:.3f} to {:.3f}, median {:.3f}; {:.2f} nits", static_cast<int>(level),
				ratios[ratios.size() / 20], ratios[ratios.size() * 19 / 20], ratios[ratios.size() / 2], mean));
			CHECK(ratios[ratios.size() / 2] == doctest::Approx(1.0f).epsilon(0.05));
			CHECK(ratios[ratios.size() / 20] > 0.85f);
			CHECK(ratios[ratios.size() * 19 / 20] < 1.15f);
			if (!illumination)
				dark = mean;
			else
				CHECK(mean > 1.3f * dark);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("What a floor reflects lies behind the fog and the haze along its rays, and rooms keep both out, in view or not")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		struct Air
		{
			const char* Name;
			bool Haze;      // Else fog
			bool Rooms;
			float Distance; // To what the floor shows
			float Roughness;
			float Start = 0.0f; // Of the fog, from the camera
		};
		// The haze is the atmosphere's, as thick as it gets. The camera's far plane at 100 meters ends it, along these rays too.
		for (const Air& air : { Air { "fog", false, false, 12.0f, 0.0f }, Air { "fog on a rough floor", false, false, 12.0f, 0.3f }, Air { "fog from 9 meters on", false, false, 12.0f, 0.0f, 9.0f },
				 Air { "fog and rooms", false, true, 12.0f, 0.0f }, Air { "haze", true, false, 60.0f, 0.0f }, Air { "haze and rooms", true, true, 60.0f, 0.0f } })
		{
			CAPTURE(air.Name);
			SceneTestAssets assets;
			FloorScene scene(assets, air.Roughness);
			const float size = air.Distance / 12.0f;
			scene.Floor.GetComponent<TransformComponent>().Scale = glm::vec3(4.0f * air.Distance);
			// Dark, so that what the air adds shows, one of them above the view.
			const glm::vec3 low(-3.0f * size, 2.0f * size, -air.Distance);
			const glm::vec3 high(3.0f * size, 9.0f * size, -air.Distance);
			scene.AddBox(assets, Glowing(glm::vec3(0.3f, 0.02f, 0.02f)), low, glm::vec3(4.0f, 4.0f, 2.0f) * size);
			scene.AddBox(assets, Glowing(glm::vec3(0.02f, 0.3f, 0.02f)), high, glm::vec3(4.0f, 4.0f, 2.0f) * size);
			if (air.Haze)
			{
				AddSun(scene.Contents, glm::normalize(glm::vec3(0.3f, -0.6f, -0.5f)), 3.0f, false);
				for (auto [entity, sky] : scene.Contents.GetRegistry().view<SkyLightComponent>().each())
				{
					sky.Source = SkyLightSource::Atmosphere;
					sky.AerialPerspective = true;
					sky.AerialPerspectiveScale = SkyLightComponent::c_MaxAerialPerspectiveScale;
				}
			}
			else
			{
				HeightFogComponent& fog = scene.Contents.CreateEntity("Fog").AddComponent<HeightFogComponent>();
				fog.Density = 0.06f;
				fog.HeightFalloff = 0.05f;
				fog.StartDistance = air.Start;
				fog.ColorFromSky = false;
				fog.Color = glm::vec3(0.1f, 0.15f, 0.4f);
			}
			if (air.Rooms)
			{
				// From the boxes to halfway before them.
				for (const glm::vec3& center : { low, high })
				{
					Entity room = scene.Contents.CreateEntity("Room");
					room.GetComponent<TransformComponent>().Translation = center + glm::vec3(0.0f, 0.0f, 3.0f * size);
					room.MarkModified<TransformComponent>();
					ReflectionProbeComponent& probe = room.AddComponent<ReflectionProbeComponent>();
					probe.Extents = glm::vec3(2.5f, 2.5f, 5.0f) * size;
					probe.Room = true;
				}
			}
			const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f) * size, glm::vec3(0.0f, -1.2f, 0.0f) * size);
			SceneRenderer renderer(ReflectionSpecification("Air", ReflectionsQuality::Traced));
			renderer.SetViewportSize(c_ViewSize, c_ViewSize);
			Settle(gpu, renderer, scene.Contents, camera);
			REQUIRE(renderer.GetStats().TracedReflections);
			if (air.Rooms) // The one above the view is not the view's
				CHECK(renderer.GetStats().Rooms == 1);
			const std::vector<glm::vec3> picture = ReadPicture(renderer);
			const std::vector<FloorRay> rays = FindFloorRays(camera, ReadIDs(renderer), GetID(scene.Floor));
			const std::vector<glm::vec3> reference = TracePicture(gpu, renderer, scene.Contents, camera, PathOptions(256));
			// The boxes, and the sky beside them, whose rays never end.
			for (const char* place : { "in view", "above the view", "the sky" })
			{
				CAPTURE(place);
				const bool sky = std::string(place) == "the sky";
				const glm::vec3& center = std::string(place) == "in view" ? low : high;
				std::vector<float> apart;
				glm::dvec3 shown(0.0);
				glm::dvec3 expected(0.0);
				for (const FloorRay& ray : rays)
				{
					const glm::vec3 wide = glm::vec3(air.Roughness > 0.0f ? 8.0f : 4.6f, air.Roughness > 0.0f ? 8.0f : 4.6f, 2.5f) * size;
					if (sky ? FindBox(ray.Origin, ray.Direction, low, wide) || FindBox(ray.Origin, ray.Direction, high, wide)
							: !FindBox(ray.Origin, ray.Direction, center, glm::vec3(3.4f, 3.4f, 2.0f) * size))
						continue;
					const size_t pixel = static_cast<size_t>(ray.Pixel.y) * c_ViewSize + ray.Pixel.x;
					apart.push_back(std::abs(GetLuminance(picture[pixel]) / GetLuminance(reference[pixel]) - 1.0f));
					shown += picture[pixel];
					expected += reference[pixel];
				}
				REQUIRE(apart.size() > 200);
				std::sort(apart.begin(), apart.end());
				const glm::dvec3 ratio = shown / expected;
				MESSAGE(fmt::format("{}, {}: {} pixels, median {:.4f} off traced, 95th percentile {:.4f}; the light over it {:.3f} {:.3f} {:.3f}, {:.3f} {:.3f} {:.3f} nits", air.Name,
					place, apart.size(), apart[apart.size() / 2], apart[apart.size() * 19 / 20], ratio.r, ratio.g, ratio.b,
					expected.r / static_cast<double>(apart.size()), expected.g / static_cast<double>(apart.size()), expected.b / static_cast<double>(apart.size())));
				CHECK(apart[apart.size() / 2] < (air.Roughness > 0.0f ? 0.03f : 0.01f));
				for (int channel = 0; channel < 3; channel++)
					CHECK(std::abs(ratio[channel] - 1.0) < (air.Roughness > 0.0f ? 0.08 : 0.01)); // Blurred, a box's light goes beside it
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Fog comes and goes along the traced reflections' rays, and where its pass cannot be bound they are without it, which the log says once")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		using Refusal = SceneRenderer::RayTracingRefusal;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.1f);
		scene.AddBox(assets, Glowing(glm::vec3(0.3f, 0.02f, 0.02f)), glm::vec3(0.0f, 2.0f, -8.0f), glm::vec3(4.0f, 4.0f, 2.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f), glm::vec3(0.0f, -1.2f, 0.0f));
		SceneRenderer renderer(ReflectionSpecification("FogSwitch", ReflectionsQuality::Traced));
		renderer.SetViewportSize(c_ViewSize, c_ViewSize);
		Settle(gpu, renderer, scene.Contents, camera);
		// Of the reflections alone: the fog before the floor itself is not the rays'.
		const auto render = [&]()
		{
			for (int frame = 0; frame < 2; frame++)
				REQUIRE(renderer.Render(scene.Contents, camera));
			CHECK(renderer.GetStats().TracedReflections);
			return ReadHDRBits(renderer.GetScreenReflectionTexture());
		};
		const LogCapture log;
		const auto countErrors = [&]()
		{
			size_t errors = 0;
			for (const LogEntry& entry : log.GetEntries())
				errors += entry.Level >= LogLevel::Error ? 1 : 0;
			return errors;
		};
		const std::vector<uint16_t> clear = render();
		renderer.SetRayTracingRefusal(Refusal::ReflectionAir);
		CHECK(render() == clear); // Nothing to bind without air
		CHECK(countErrors() == 0);
		renderer.SetRayTracingRefusal(Refusal::None);

		Entity fog = scene.Contents.CreateEntity("Fog");
		HeightFogComponent& air = fog.AddComponent<HeightFogComponent>();
		air.Density = 0.06f;
		air.ColorFromSky = false;
		air.Color = glm::vec3(0.1f, 0.15f, 0.4f);
		const std::vector<uint16_t> foggy = render();
		CHECK(foggy != clear);
		CHECK(countErrors() == 0);
		renderer.SetRayTracingRefusal(Refusal::ReflectionAir);
		for (int frame = 0; frame < 20; frame++)
			CHECK(render() == clear);
		CHECK(countErrors() == 1);
		renderer.SetRayTracingRefusal(Refusal::None);
		CHECK(render() == foggy);
		fog.RemoveComponent<HeightFogComponent>();
		CHECK(render() == clear);
		CHECK(countErrors() == 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Water seen in a mirror ripples as the path tracer shows it, and still water lies still there")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		// The sky is bright overhead and dark at the horizon: a wave shows by what its slope reflects.
		SceneTestAssets assets;
		FloorScene scene(assets, 0.0f);
		for (auto [entity, sky] : scene.Contents.GetRegistry().view<SkyLightComponent>().each())
			sky.EnvironmentMap = assets.Add(CreateEnvironmentTexture(glm::vec3(4.0f), glm::vec3(0.1f)), "Gradient");
		Entity mirror = scene.AddBox(assets, scene.Mirror, glm::vec3(0.0f, 2.0f, -3.0f), glm::vec3(6.0f, 4.0f, 0.1f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 1.0f), glm::vec3(0.0f, 1.0f, -3.0f));
		// Still, in waves of many pixels, and in waves finer than a pixel in the distance: there one ray a pixel must not pick a slope.
		for (const auto& [ripples, waves] : { std::pair(0.0f, 2.0f), std::pair(0.4f, 2.0f), std::pair(0.4f, 0.3f) })
		{
			CAPTURE(ripples);
			CAPTURE(waves);
			MaterialProperties water;
			water.BaseColor = glm::vec4(0.02f, 0.03f, 0.03f, 1.0f);
			water.Metallic = 0.0f;
			water.Roughness = 0.05f;
			water.Ripples = ripples;
			water.RippleSize = waves;
			scene.Floor.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(water);
			scene.Floor.MarkModified<MeshRendererComponent>();
			SceneRenderer renderer(ReflectionSpecification("Water", ReflectionsQuality::Traced));
			renderer.SetViewportSize(c_ViewSize, c_ViewSize);
			Settle(gpu, renderer, scene.Contents, camera);
			REQUIRE(renderer.GetStats().TracedReflections);
			const std::vector<glm::vec3> picture = ReadPicture(renderer);
			const std::vector<uint32_t> ids = ReadIDs(renderer);
			const std::vector<glm::vec3> reference = TracePicture(gpu, renderer, scene.Contents, camera, PathOptions(256));
			// Along the mirror's rows, whose water is equally far away: how the light varies about the row's mean, in both pictures.
			double together = 0.0;
			glm::dvec2 squares(0.0);
			glm::dvec2 light(0.0);
			uint32_t pixels = 0;
			for (uint32_t y = 0; y < c_ViewSize; y++)
			{
				std::vector<glm::dvec2> row;
				glm::dvec2 mean(0.0);
				for (uint32_t x = 0; x < c_ViewSize; x++)
				{
					const PixelRay ray = GetPixelRay(camera, glm::vec2(x, y) + 0.5f, glm::vec2(c_ViewSize));
					const glm::vec3 place = ray.Origin + ray.Direction * ((-2.95f - ray.Origin.z) / ray.Direction.z);
					const float below = place.y / std::max(-ray.Direction.y, 1.0e-6f); // How far the mirrored ray goes to the water
					if (ids[static_cast<size_t>(y) * c_ViewSize + x] != GetID(mirror) || below > 8.0f)
						continue;
					row.push_back(glm::dvec2(GetLuminance(picture, x, y), GetLuminance(reference, x, y)));
					mean += row.back();
				}
				mean /= std::max(static_cast<double>(row.size()), 1.0);
				for (const glm::dvec2& value : row)
				{
					together += (value.x - mean.x) * (value.y - mean.y);
					squares += (value - mean) * (value - mean);
					light += value;
				}
				pixels += static_cast<uint32_t>(row.size());
			}
			REQUIRE(pixels > 2000);
			const glm::dvec2 varies = glm::sqrt(squares / static_cast<double>(pixels)) * static_cast<double>(pixels) / light;
			const double alike = together / std::max(std::sqrt(squares.x * squares.y), 1.0e-12);
			MESSAGE(fmt::format("Ripples {} of {} m: over {} pixels the water's light varies by {:.3f} of it (traced {:.3f}), alike by {:.3f}; {:.3f} times the light", ripples, waves, pixels, varies.x,
				varies.y, alike, light.x / light.y));
			// Waves come out a tenth darker than the path tracer's: a ray here takes all slopes in its pixel for one and a wider lobe, as the water's own
			// pixels do, where the path tracer looks at a quarter as much with each of many. Looking at a quarter here has the light right to 3%, and
			// other waves in every pixel (the last limit tells).
			const bool still = ripples == 0.0f;
			const bool fine = waves < 1.0f;
			CHECK(std::abs(light.x / light.y - (still ? 0.98 : 0.89)) < 0.03);
			CHECK(std::abs(varies.x / varies.y - (still ? 0.93 : fine ? 1.03 : 0.85)) < 0.05);
			CHECK(alike > (still ? 0.92 : fine ? 0.76 : 0.875));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A copy of the scene goes on tracing, another scene waits for its own structures")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.0f);
		scene.AddBox(assets, UnlitColor({ 1.0f, 0.0f, 0.0f, 1.0f }), glm::vec3(0.0f, 6.0f, -4.0f), glm::vec3(3.0f, 2.0f, 2.0f));
		FloorScene other(assets, 0.0f);
		other.AddBox(assets, UnlitColor({ 0.0f, 1.0f, 0.0f, 1.0f }), glm::vec3(0.0f, 6.0f, -4.0f), glm::vec3(3.0f, 2.0f, 2.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f), glm::vec3(0.0f, -1.0f, 0.0f));
		SceneRenderer renderer(ReflectionSpecification("Scenes", ReflectionsQuality::Traced));
		renderer.SetViewportSize(c_ViewSize, c_ViewSize);
		Settle(gpu, renderer, scene.Contents, camera);
		REQUIRE(renderer.GetStats().TracedReflections);
		const Ref<Scene> copy = Scene::Copy(Ref<Scene>(Ref<void>(), &scene.Contents)); // As Play starts (nobody owns the original here)
		REQUIRE(copy);
		REQUIRE(renderer.Render(*copy, camera));
		CHECK(renderer.GetStats().TracedReflections);
		REQUIRE(renderer.Render(other.Contents, camera));
		CHECK_FALSE(renderer.GetStats().TracedReflections);
		CHECK(renderer.GetStats().TracedReflectionsPending);
		Settle(gpu, renderer, other.Contents, camera);
		CHECK(renderer.GetStats().TracedReflections);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("When what rays go through cannot be made, screen-space reflections stand in, the log says so once, and the rays come back")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		using Refusal = SceneRenderer::RayTracingRefusal;
		SceneTestAssets assets;
		FloorScene scene(assets, 0.1f);
		scene.AddBox(assets, UnlitColor({ 1.0f, 0.0f, 0.0f, 1.0f }), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f), glm::vec3(0.0f, 0.5f, 0.0f));
		SceneRenderer neighbor(ReflectionSpecification("Neighbor", ReflectionsQuality::Spatial));
		neighbor.SetViewportSize(c_ViewSize, c_ViewSize);
		Settle(gpu, neighbor, scene.Contents, camera);
		const std::vector<uint16_t> spatial = ReadHDRBits(neighbor.GetHDRTexture());
		SceneRenderer renderer(ReflectionSpecification("Refused", ReflectionsQuality::Traced));
		renderer.SetViewportSize(c_ViewSize, c_ViewSize);
		Settle(gpu, renderer, scene.Contents, camera);
		REQUIRE(renderer.GetStats().TracedReflections);
		const std::vector<uint16_t> traced = ReadHDRBits(renderer.GetHDRTexture());
		CHECK(traced != spatial);

		// Structures that are not ready: the stand-in, and the frame says that it waits.
		renderer.SetRayTracingRefusal(Refusal::Structures);
		for (int frame = 0; frame < 3; frame++) // The second reads the color of the first
			REQUIRE(renderer.Render(scene.Contents, camera));
		CHECK_FALSE(renderer.GetStats().TracedReflections);
		CHECK(renderer.GetStats().TracedReflectionsPending);
		CHECK(renderer.GetStats().ScreenSpaceReflections);
		CHECK(ReadHDRBits(renderer.GetHDRTexture()) == spatial);
		renderer.SetRayTracingRefusal(Refusal::None);
		Settle(gpu, renderer, scene.Contents, camera);
		CHECK(renderer.GetStats().TracedReflections);
		CHECK(ReadHDRBits(renderer.GetHDRTexture()) == traced);

		// A scene of rays that fails in the frame that counts on it: that frame shows the sky alone and says that it is not finished.
		const auto countReflected = [&]()
		{
			uint32_t count = 0;
			for (const glm::vec4& texel : ReadHDRA(renderer.GetScreenReflectionTexture()))
				count += texel.a > 0.0f ? 1 : 0;
			return count;
		};
		CHECK(countReflected() > 1000);
		size_t reports = 0;
		{
			const LogCapture log;
			renderer.SetRayTracingRefusal(Refusal::Scene);
			REQUIRE(renderer.Render(scene.Contents, camera));
			CHECK_FALSE(renderer.GetStats().TracedReflections);
			CHECK(renderer.GetStats().TracedReflectionsPending);
			CHECK(countReflected() == 0);
			for (int frame = 0; frame < 160; frame++) // Tried again, and refused again
			{
				REQUIRE(renderer.Render(scene.Contents, camera));
				CHECK_FALSE(renderer.GetStats().TracedReflections);
			}
			CHECK(renderer.GetStats().ScreenSpaceReflections);
			CHECK(ReadHDRBits(renderer.GetHDRTexture()) == spatial);
			for (const LogEntry& entry : log.GetEntries())
				reports += entry.Level >= LogLevel::Error ? 1 : 0;
		}
		CHECK(reports == 1);
		renderer.SetRayTracingRefusal(Refusal::None);
		CHECK(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene.Contents, camera));
			return renderer.GetStats().TracedReflections;
		}));
		CHECK(ReadHDRBits(renderer.GetHDRTexture()) == traced);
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
			// Side by side from the first frame, while the traced one still says that it waits for its rays: always without a card that has
			// them, else until its pipelines are compiled and its structures built, however long that takes.
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
			while (rays ? std::chrono::steady_clock::now() < deadline : compared < 12)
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
			CHECK(renderer.GetStats().TracedReflections == rays);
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
