#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Renderer/PlanarReflectionTestUtils.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <vector>

// What the surfaces in a mirror's plane show of it (GPUScenePlanarReflectionTests.cpp and GPUScenePlanarReflectionViewTests.cpp hold
// the mirrored pictures themselves).

using namespace Strata;
using namespace Strata::Tests;
using PlanarState = PlanarReflectionOrder::State;

namespace
{

	constexpr uint32_t c_Size = 160;
	const glm::quat c_Flat = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	const glm::quat c_FacesFront = glm::angleAxis(glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f)); // +Z

	SkyLightComponent& AddAtmosphere(Scene& scene, const glm::vec3& sunDirection, bool haze)
	{
		AddSun(scene, sunDirection, 3.0f, false);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.Source = SkyLightSource::Atmosphere;
		sky.AerialPerspective = haze;
		sky.AerialPerspectiveScale = SkyLightComponent::c_MaxAerialPerspectiveScale;
		return sky;
	}

	// Renders until the scene's sky lights it, then once more.
	void RenderSettled(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		do
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
		} while (!renderer.GetStats().EnvironmentLighting && std::chrono::steady_clock::now() < deadline);
		REQUIRE(renderer.GetStats().EnvironmentLighting);
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
	}

}

TEST_SUITE("GPU.SceneRenderer.PlanarReflections.Surfaces")
{
	TEST_CASE("The outdoor air begins at the mirror: a wall mirror in a room shows none of it, one outdoors what lies past the mirror")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		SkyLightComponent& sky = AddAtmosphere(scene, glm::normalize(glm::vec3(0.3f, -0.6f, -0.5f)), true);
		HeightFogComponent& fog = scene.CreateEntity("Fog").AddComponent<HeightFogComponent>();
		fog.Density = 0.05f;
		fog.HeightFalloff = 0.05f;
		// A wall mirror at z = -4 faces the back wall at z = 6; the camera stands between them, its image 8 m behind the mirror.
		Entity back = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(0.6f, 0.4f, 0.2f, 1.0f))), glm::vec3(0.0f, 0.0f, 6.5f), "Back");
		back.GetComponent<TransformComponent>().Scale = glm::vec3(60.0f, 60.0f, 1.0f);
		Entity mirror = AddMirror(scene, glm::vec3(0.0f, 0.0f, -4.0f), c_FacesFront, glm::vec2(6.0f));
		Entity room = scene.CreateEntity("Room");
		room.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 1.0f);
		ReflectionProbeComponent& probe = room.AddComponent<ReflectionProbeComponent>();
		probe.Extents = glm::vec3(14.0f, 14.0f, 5.2f);
		probe.Room = true;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f, 0.0f, -4.0f));
		SceneRenderer renderer(MirrorSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		const auto picture = [&]()
		{
			RenderSettled(renderer, scene, camera, options);
			REQUIRE(FindReflection(renderer, mirror).State == PlanarState::Drawn);
			return ReadColor(FindReflection(renderer, mirror).Color);
		};
		const ReadbackImage inRoom = picture();
		CHECK(renderer.FindPlanarRenderer(mirror.GetHandle())->GetStats().HeightFog);
		CHECK(renderer.FindPlanarRenderer(mirror.GetHandle())->GetStats().AerialPerspective);
		probe.Room = false;
		const ReadbackImage outdoors = picture();
		fog.Density = 0.0f;
		sky.AerialPerspective = false;
		const ReadbackImage clear = picture();
		CHECK(Compare(inRoom, clear).Codes == 0);
		CHECK(ReadHalfTexel(clear, c_Size / 2, c_Size / 2).x == doctest::Approx(0.6f).epsilon(0.01));

		// Outdoors the middle of the picture shows the back wall through the 10 m past the mirror, not the 18 m from its camera.
		probe.Room = false;
		fog.Density = 0.05f;
		fog.ColorFromSky = false;
		fog.Color = glm::vec3(0.0f);
		const float seen = ReadHalfTexel(picture(), c_Size / 2, c_Size / 2).x;
		CHECK(seen == doctest::Approx(0.6f * std::exp(-0.05f * 10.0f)).epsilon(0.01));
		CHECK(Compare(outdoors, clear).Codes > 5);
		// The fog's start distance still counts from the viewer, along the whole way of the light.
		fog.StartDistance = 13.0f;
		CHECK(ReadHalfTexel(picture(), c_Size / 2, c_Size / 2).x == doctest::Approx(0.6f * std::exp(-0.05f * 5.0f)).epsilon(0.01));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A mirrored view leaves out the sun's disk and the glow of its lights' faces, which the mirror shows as highlights")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		// The sun stands where the middle of a floor mirror shows it, a panel beside it.
		const glm::vec3 eye(0.0f, 4.0f, 4.0f);
		AddAtmosphere(scene, glm::normalize(glm::vec3(0.0f, -1.0f, 1.0f)), false);
		const glm::vec3 place(2.0f, 2.0f, -2.0f);
		Entity panel = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(2.0f, 2.0f, 2.0f, 1.0f))), place, "Panel");
		panel.AddComponent<LightSurfaceComponent>();
		Entity light = scene.CreateEntity("Light");
		light.GetComponent<TransformComponent>().Translation = place - glm::vec3(0.0f, 0.6f, 0.0f);
		light.AddComponent<RectLightComponent>().CastShadows = false;
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(7.0f));
		const SceneCamera camera = LookAt(eye, glm::vec3(0.0f));
		SceneRenderer renderer(MirrorSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		RenderSettled(renderer, scene, camera, options);
		const PlanarReflection reflection = FindReflection(renderer, mirror);
		REQUIRE(reflection.State == PlanarState::Drawn);
		const ReadbackImage shown = ReadColor(reflection.Color);

		// The same camera's own picture shows both.
		SceneRenderer direct(SceneRendererSpecification::ForReflection(MirrorSpecification()));
		direct.SetViewportSize(c_Size, c_Size);
		options.HDROutput = true;
		RenderSettled(direct, scene, reflection.Camera, options);
		const ReadbackImage whole = ReadColor(direct.GetHDRTexture());
		const glm::uvec2 face = ProjectToPixel(reflection.Camera, place, c_Size);
		CHECK(ReadHalfTexel(whole, face.x, face.y).x == doctest::Approx(2.0f));
		CHECK(ReadHalfTexel(shown, face.x, face.y).x == 0.0f); // It still hides what lies behind it
		const float sky = ReadHalfTexel(shown, c_Size / 2 - 10, c_Size / 2).x;
		CHECK(ReadHalfTexel(whole, c_Size / 2, c_Size / 2).x > 100.0f * sky);
		CHECK(ReadHalfTexel(shown, c_Size / 2, c_Size / 2).x < 2.0f * sky);
		CHECK(sky > 0.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
