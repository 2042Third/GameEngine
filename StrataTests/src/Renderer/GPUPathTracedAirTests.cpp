#include <doctest/doctest.h>

#include "Renderer/GPUTestUtils.h"
#include "Renderer/PathTracingTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/SceneRenderer.h"

#include <glm/gtc/quaternion.hpp>
#include <spdlog/fmt/fmt.h>

#include <cmath>
#include <cstdint>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// The sky's sun and the outdoor air in the path-traced view (Include/PathAir.slang): the frame's before what the camera sees, and the
// same air along every other piece of a path, rooms left out.
namespace
{

	constexpr uint32_t c_PictureSize = 48;

	Entity AddBlock(Scene& scene, SceneTestAssets& assets, const MaterialProperties& material, const glm::vec3& position, const glm::vec3& scale)
	{
		Entity block = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(material), position, "Block");
		block.GetComponent<TransformComponent>().Scale = scale;
		block.MarkModified<TransformComponent>();
		return block;
	}

	void AddRoom(Scene& scene, const glm::vec3& position, const glm::vec3& extents, float yawDegrees)
	{
		Entity room = scene.CreateEntity("Room");
		TransformComponent& transform = room.GetComponent<TransformComponent>();
		transform.Translation = position;
		transform.Rotation = glm::angleAxis(glm::radians(yawDegrees), glm::vec3(0.0f, 1.0f, 0.0f));
		room.MarkModified<TransformComponent>();
		ReflectionProbeComponent& probe = room.AddComponent<ReflectionProbeComponent>();
		probe.Extents = extents;
		probe.Room = true;
	}

	// Black ground and black blocks at several distances, which show the air before them alone, under the atmosphere's sky.
	void AddBlackWorld(Scene& scene, SceneTestAssets& assets)
	{
		const MaterialProperties black = UnlitColor(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
		AddBlock(scene, assets, black, glm::vec3(0.0f, -0.5f, -200.0f), glm::vec3(2000.0f, 1.0f, 2000.0f));
		AddBlock(scene, assets, black, glm::vec3(-6.0f, 5.0f, -25.0f), glm::vec3(6.0f, 10.0f, 1.0f));
		AddBlock(scene, assets, black, glm::vec3(20.0f, 20.0f, -90.0f), glm::vec3(30.0f, 40.0f, 1.0f));
	}

}

TEST_SUITE("GPU.SceneRenderer.PathTracing")
{
	TEST_CASE("The sun's disk stands in the sky as large and as bright as in the frame")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		Scene scene;
		AddNeutralPostProcess(scene);
		const glm::vec3 direction = SunDirection(40.0f, 200.0f);
		AddSun(scene, direction, 1.0f); // The disk of a lux is as bright as a white wall in the sun
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.Source = SkyLightSource::Atmosphere;
		const SceneCamera camera = LookAt(glm::vec3(0.0f), -direction, 1.0f, 1.5f);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_PictureSize, c_PictureSize);
		const std::vector<glm::vec3> drawn = DrawPicture(gpu, renderer, scene, camera);
		const std::vector<glm::vec3> traced = TracePicture(gpu, renderer, scene, camera, PathOptions(64));
		const size_t center = static_cast<size_t>(c_PictureSize / 2) * c_PictureSize + c_PictureSize / 2;
		const auto countDisk = [&](const std::vector<glm::vec3>& picture)
		{
			uint32_t pixels = 0;
			for (const glm::vec3& value : picture)
				pixels += value.g > 0.5f * drawn[center].g ? 1u : 0u;
			return pixels;
		};
		MESSAGE(fmt::format("The disk: {:.0f} nits, traced {:.0f}; {} pixels, traced {}; the corner {:.3f}, traced {:.3f}", drawn[center].g, traced[center].g, countDisk(drawn),
			countDisk(traced), drawn[0].g, traced[0].g));
		CHECK(drawn[center].g > 1000.0f);
		for (int channel = 0; channel < 3; channel++)
		{
			CHECK(traced[center][channel] == doctest::Approx(drawn[center][channel]).epsilon(0.01));
			CHECK(traced[0][channel] == doctest::Approx(drawn[0][channel]).epsilon(0.02));
		}
		CHECK(static_cast<float>(countDisk(traced)) == doctest::Approx(static_cast<float>(countDisk(drawn))).epsilon(0.05));
		CHECK(DescribeMissing(renderer).empty());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Haze and fog lie before the picture as in the frame, and not in its rooms")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		struct Air
		{
			const char* Name;
			bool Haze;
			bool Fog;
			bool Rooms;
		};
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(0.0f, 4.0f, -10.0f));
		for (const Air& air : { Air { "haze", true, false, false }, Air { "fog", false, true, false }, Air { "haze and fog", true, true, false },
			Air { "haze and fog around rooms", true, true, true } })
		{
			CAPTURE(air.Name);
			Scene scene;
			AddNeutralPostProcess(scene);
			AddSun(scene, SunDirection(35.0f, 60.0f), 1000.0f);
			SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
			sky.Source = SkyLightSource::Atmosphere;
			sky.AerialPerspective = air.Haze;
			sky.AerialPerspectiveScale = 32.0f;
			if (air.Fog)
			{
				HeightFogComponent& fog = scene.CreateEntity("Fog").AddComponent<HeightFogComponent>();
				fog.Density = 0.02f;
				fog.HeightFalloff = 0.08f;
				fog.StartDistance = 5.0f;
				fog.MaxOpacity = 0.9f;
			}
			if (air.Rooms)
			{
				// Around the camera, and one the view looks through further on.
				AddRoom(scene, glm::vec3(1.0f, 2.0f, -3.0f), glm::vec3(4.0f, 3.0f, 6.0f), 20.0f);
				AddRoom(scene, glm::vec3(8.0f, 5.0f, -50.0f), glm::vec3(12.0f, 8.0f, 15.0f), -35.0f);
			}
			AddBlackWorld(scene, assets);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_PictureSize, c_PictureSize);
			const std::vector<glm::vec3> drawn = DrawAveragedPicture(gpu, scene, camera, c_PictureSize);
			const std::vector<glm::vec3> traced = TracePicture(gpu, renderer, scene, camera, PathOptions(1024));
			const PictureDistance apart = ComparePictures(traced, drawn, c_PictureSize);
			MESSAGE(fmt::format("{}: {:.2f}% apart, a block at most {:.2f}%", air.Name, apart.Whole * 100.0f, apart.Block * 100.0f));
			CHECK(apart.Whole < 0.02f);
			CHECK(apart.Block < 0.03f);
			CHECK(DescribeMissing(renderer).empty());
			CHECK(gpu.GetNewErrorCount() == 0);
			gpu.ReleaseFinished();
		}
	}

	TEST_CASE("Fog dims a path from the camera on, around the mirrors it meets, and not in a room")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		constexpr float c_Density = 0.1f;
		constexpr float c_Start = 2.0f;
		// The camera looks at a mirror 5 m ahead, which shows a glowing wall 9 m from it, behind the camera.
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f), 1.0f, 10.0f);
		for (const bool room : { false, true })
		{
			CAPTURE(room);
			Scene scene;
			AddNeutralPostProcess(scene);
			AddDarkSky(scene);
			HeightFogComponent& fog = scene.CreateEntity("Fog").AddComponent<HeightFogComponent>();
			fog.Density = c_Density;
			fog.HeightFalloff = HeightFogComponent::c_MinHeightFalloff;
			fog.StartDistance = c_Start;
			fog.Color = glm::vec3(0.0f);
			fog.ColorFromSky = false;
			MaterialProperties mirror;
			mirror.Metallic = 1.0f;
			mirror.Roughness = 0.0f;
			AddBlock(scene, assets, mirror, glm::vec3(0.0f, 0.0f, -5.5f), glm::vec3(10.0f, 10.0f, 1.0f));
			AddBlock(scene, assets, Glowing(glm::vec3(100.0f)), glm::vec3(0.0f, 0.0f, 4.5f), glm::vec3(20.0f, 20.0f, 1.0f));
			if (room)
				AddRoom(scene, glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(20.0f, 20.0f, 1.0f), 0.0f); // Behind the camera, 1 to 3 m
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_PictureSize, c_PictureSize);
			const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(64));
			const float seen = picture[static_cast<size_t>(c_PictureSize / 2) * c_PictureSize + c_PictureSize / 2].g;
			const float expected = 100.0f * std::exp(-c_Density * (5.0f + 9.0f - c_Start - (room ? 2.0f : 0.0f)));
			MESSAGE(fmt::format("The wall in the mirror{}: {:.3f} nits, {:.3f} by hand", room ? ", a room between" : "", seen, expected));
			CHECK(seen == doctest::Approx(expected).epsilon(0.01));
			CHECK(gpu.GetNewErrorCount() == 0);
			gpu.ReleaseFinished();
		}
	}

	TEST_CASE("White surfaces in white fog under a white sky give back all the light")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(1.0f);
		HeightFogComponent& fog = scene.CreateEntity("Fog").AddComponent<HeightFogComponent>();
		fog.Density = 0.2f;
		fog.HeightFalloff = 0.3f;
		fog.Color = glm::vec3(1.0f);
		AddRoom(scene, glm::vec3(0.5f, 0.0f, 0.0f), glm::vec3(1.0f), 30.0f);
		AddMesh(scene, BuiltinAssets::SphereMesh, assets.AddMaterial(RoughSurface(glm::vec3(1.0f))), glm::vec3(0.0f), "Sphere");
		AddBlock(scene, assets, RoughSurface(glm::vec3(1.0f)), glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(4.0f, 1.0f, 4.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_PictureSize, c_PictureSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.2f, 3.0f), glm::vec3(0.0f, -0.6f, 0.0f), 1.0f, 40.0f);
		const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(512));
		double sum = 0.0;
		uint32_t pixels = 0;
		for (uint32_t y = 16; y < 40; y++)
		{
			for (uint32_t x = 12; x < 36; x++)
			{
				sum += picture[static_cast<size_t>(y) * c_PictureSize + x].g;
				pixels++;
			}
		}
		const float mean = static_cast<float>(sum / pixels);
		MESSAGE(fmt::format("Furnace with fog: {:.4f} of the light", mean));
		CHECK(mean > 0.98f);
		CHECK(mean < 1.005f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
