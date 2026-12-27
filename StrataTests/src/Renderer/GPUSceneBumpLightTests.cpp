#include "Renderer/PathTracingTestUtils.h"
#include "Strata/Renderer/RendererComponents.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

// A normal map's bumps get light only from in front of the face that carries them (Include/PBR.slang's GetBumpShare).

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_WallViewSize = 48;
	constexpr float c_SunLux = 1000.0f;

	// A wall 2 m wide and high and 0.2 m thick whose face looks along +Z from z = 0, alone under a black sky.
	void AddWall(Scene& scene, SceneTestAssets& assets, const MaterialProperties& material)
	{
		AddNeutralPostProcess(scene);
		AddDarkSky(scene);
		Entity wall = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(material), glm::vec3(0.0f, 0.0f, -0.1f), "Wall");
		wall.GetComponent<TransformComponent>().Scale = glm::vec3(2.0f, 2.0f, 0.2f);
		wall.MarkModified<TransformComponent>();
	}

	// The face from straight before it: it fills the picture.
	SceneCamera GetWallCamera()
	{
		return LookAt(glm::vec3(0.0f, 0.0f, 1.4f), glm::vec3(0.0f));
	}

	// The way sunlight takes to the face when the sun stands `elevation` degrees over the face's plane (below 0: behind it).
	glm::vec3 GetSunOverFace(float elevation)
	{
		const float radians = glm::radians(elevation);
		return -(glm::normalize(glm::vec3(1.0f, 0.25f, 0.0f)) * std::cos(radians) + glm::vec3(0.0f, 0.0f, std::sin(radians)));
	}

	MaterialProperties MakeBumpy(SceneTestAssets& assets)
	{
		MaterialProperties material = RoughSurface(glm::vec3(0.5f));
		material.NormalMap = assets.AddBumpyNormalMap(32);
		return material;
	}

	struct Light
	{
		float Mean = 0.0f;
		float Largest = 0.0f;
	};
	Light Measure(const std::vector<glm::vec3>& picture)
	{
		Light light;
		for (const glm::vec3& value : picture)
		{
			light.Mean += value.g / static_cast<float>(picture.size());
			light.Largest = std::max(light.Largest, value.g);
		}
		return light;
	}

}

TEST_SUITE("GPU.SceneRenderer.Lighting")
{
	TEST_CASE("A light behind a bumpy face does not reach its bumps, whatever the light and the surface")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;

		struct Surface
		{
			const char* Name;
			MaterialProperties Material;
		};
		std::vector<Surface> surfaces;
		surfaces.push_back({ "opaque", MakeBumpy(assets) });
		surfaces.push_back({ "blended", MakeBumpy(assets) });
		surfaces.back().Material.AlphaMode = MaterialAlphaMode::Blend;
		// The coat has bumps of its own over a smooth, black base.
		MaterialProperties coated = RoughSurface(glm::vec3(0.0f));
		coated.Clearcoat = 1.0f;
		coated.ClearcoatRoughness = 0.6f;
		coated.ClearcoatNormalMap = assets.AddBumpyNormalMap(32);
		surfaces.push_back({ "coated", coated });

		const auto addSun = [](bool shadows, float elevation)
		{
			return [shadows, elevation](Scene& scene, bool front) { AddSun(scene, GetSunOverFace(front ? 30.0f : elevation), c_SunLux, shadows); };
		};
		struct Kind
		{
			const char* Name;
			std::function<void(Scene&, bool front)> Add;
		};
		const std::vector<Kind> kinds = {
			// Just behind the face: the shadow map's normal offset lifts what it is asked for out of the wall's shadow.
			{ "sun, a shadow's edge", addSun(true, -0.3f) },
			{ "sun without shadows", addSun(false, -10.0f) },
			{ "bulb", [](Scene& scene, bool front) { AddPointLight(scene, glm::vec3(1.5f, 0.3f, front ? 0.8f : -0.1f), glm::vec3(1.0f), 500.0f, 20.0f); } },
			{ "rect", [](Scene& scene, bool front)
			{
				Entity lamp = scene.CreateEntity("Rect");
				lamp.GetComponent<TransformComponent>().Translation = glm::vec3(1.5f, 0.3f, front ? 0.8f : -0.2f);
				lamp.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::vec3(-1.0f, 0.0f, 0.0f));
				RectLightComponent& light = lamp.AddComponent<RectLightComponent>();
				light.Width = 0.3f;
				light.Height = 0.3f;
				light.Intensity = 5000.0f;
				light.Range = 20.0f;
			} }
		};
		for (const Surface& surface : surfaces)
		{
			for (const Kind& kind : kinds)
			{
				CAPTURE(surface.Name);
				CAPTURE(kind.Name);
				const auto draw = [&](bool front)
				{
					Scene scene;
					AddWall(scene, assets, surface.Material);
					kind.Add(scene, front);
					SceneRenderer renderer(ExactSpecification());
					renderer.SetViewportSize(c_WallViewSize, c_WallViewSize);
					const Light light = Measure(DrawPicture(gpu, renderer, scene, GetWallCamera()));
					gpu.ReleaseFinished();
					return light;
				};
				const Light front = draw(true);
				const Light behind = draw(false);
				MESSAGE(fmt::format("{}, {}: {:.4f} of the light from the front, {:.4f} at the brightest", surface.Name, kind.Name, behind.Mean / front.Mean,
					behind.Largest / front.Mean));
				REQUIRE(front.Mean > 0.0f);
				CHECK(behind.Largest < 1e-4f * front.Mean);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The sun leaves a bumpy wall without a step, and a smooth one keeps all its light")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const auto draw = [&](const MaterialProperties& material, float elevation)
		{
			Scene scene;
			AddWall(scene, assets, material);
			AddSun(scene, GetSunOverFace(elevation), c_SunLux);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_WallViewSize, c_WallViewSize);
			std::vector<glm::vec3> picture = DrawPicture(gpu, renderer, scene, GetWallCamera());
			gpu.ReleaseFinished();
			return picture;
		};
		// A wall without a normal map: each pixel's light is the cosine's, however low the sun stands.
		const glm::vec3 albedo(0.5f);
		const SceneCamera camera = GetWallCamera();
		for (const float elevation : { 0.5f, 2.0f, 6.0f })
		{
			CAPTURE(elevation);
			const std::vector<glm::vec3> smooth = draw(RoughSurface(albedo), elevation);
			float furthest = 0.0f;
			for (uint32_t y = 0; y < c_WallViewSize; y++)
			{
				for (uint32_t x = 0; x < c_WallViewSize; x++)
				{
					const PixelRay ray = GetPixelRay(camera, glm::vec2(x, y) + 0.5f, glm::vec2(c_WallViewSize));
					const glm::vec3 toSun = -GetSunOverFace(elevation);
					const float expected = GetRoughWeight(albedo, glm::vec3(0.0f, 0.0f, 1.0f), -ray.Direction, toSun).g * toSun.z * c_SunLux / glm::pi<float>();
					furthest = std::max(furthest, std::abs(smooth[static_cast<size_t>(y) * c_WallViewSize + x].g / expected - 1.0f));
				}
			}
			CHECK(furthest < 0.01f);
		}
		// Bumps: nothing at the horizon, and no jump on the way to what the bumps get of a high sun. The light of a step of half a degree
		// changes by at most a sixth of what they get at 12 degrees.
		const MaterialProperties bumpy = MakeBumpy(assets);
		const float high = Measure(draw(bumpy, 12.0f)).Mean;
		float before = 0.0f;
		for (float elevation = -0.5f; elevation <= 12.0f; elevation += 0.5f)
		{
			CAPTURE(elevation);
			const float mean = Measure(draw(bumpy, elevation)).Mean;
			MESSAGE(fmt::format("{:.1f} degrees: {:.4f}", elevation, mean / high));
			if (elevation <= 0.0f)
				CHECK(mean < 1e-4f * high);
			CHECK(mean >= before - 1e-4f * high);
			CHECK(mean - before < high / 6.0f);
			before = mean;
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The path-traced picture gives a bumpy wall the light the frame gives it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		// Under a black sky nothing bounces: the light is the sun's, or the lamp's, alone.
		for (const float elevation : { 2.0f, 5.0f, 30.0f })
		{
			for (const bool lamp : { false, true })
			{
				CAPTURE(elevation);
				CAPTURE(lamp);
				Scene scene;
				AddWall(scene, assets, MakeBumpy(assets));
				if (lamp)
					AddPointLight(scene, GetSunOverFace(elevation) * -3.0f, glm::vec3(1.0f), 9000.0f, 50.0f);
				else
					AddSun(scene, GetSunOverFace(elevation), c_SunLux);
				const std::vector<glm::vec3> drawn = DrawAveragedPicture(gpu, scene, GetWallCamera(), c_WallViewSize);
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_WallViewSize, c_WallViewSize);
				const std::vector<glm::vec3> traced = TracePicture(gpu, renderer, scene, GetWallCamera(), PathOptions(256));
				const PictureDistance apart = ComparePictures(traced, drawn, c_WallViewSize);
				MESSAGE(fmt::format("{} at {} degrees: {:.2f}% apart, a block at most {:.2f}%", lamp ? "Lamp" : "Sun", elevation, apart.Whole * 100.0f, apart.Block * 100.0f));
				CHECK(apart.Whole < 0.01f);
				CHECK(apart.Block < 0.04f);
				gpu.ReleaseFinished();
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
