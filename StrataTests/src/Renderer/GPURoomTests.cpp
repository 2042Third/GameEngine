#include "Renderer/TAATestUtils.h"

#include "Strata/Renderer/Atmosphere.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "TestHelpers.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// Rooms (ReflectionProbeComponent::Room, RoomList, Include/Rooms.slang, Include/OutdoorAir.slang): the outdoor haze and fog
// count only over the pieces of a view ray outside the union of the scene's rooms.

using namespace Strata;
using namespace Strata::Tests;
using namespace Strata::Tests::TAA;

namespace
{

	constexpr uint32_t c_Pixels = c_SceneTestSize;

	Entity AddRoom(Scene& scene, const glm::vec3& position, const glm::vec3& extents, float yawDegrees = 0.0f)
	{
		Entity entity = scene.CreateEntity("Room");
		TransformComponent& transform = entity.GetComponent<TransformComponent>();
		transform.Translation = position;
		transform.Rotation = glm::angleAxis(glm::radians(yawDegrees), glm::vec3(0.0f, 1.0f, 0.0f));
		entity.MarkModified<TransformComponent>();
		ReflectionProbeComponent& probe = entity.AddComponent<ReflectionProbeComponent>();
		probe.Extents = extents;
		probe.Room = true;
		return entity;
	}

	void SetRooms(Scene& scene, bool on)
	{
		for (auto [entity, probe] : scene.GetRegistry().view<ReflectionProbeComponent>().each())
			probe.Room = on;
	}

	// The atmosphere's haze as thick as it gets, over an unshadowed sun.
	SkyLightComponent& AddHaze(Scene& scene)
	{
		AddSun(scene, glm::normalize(glm::vec3(0.3f, -0.6f, -0.5f)), 3.0f, false);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.Source = SkyLightSource::Atmosphere;
		sky.AerialPerspective = true;
		sky.AerialPerspectiveScale = SkyLightComponent::c_MaxAerialPerspectiveScale;
		return sky;
	}

	HeightFogComponent& AddFog(Scene& scene, float density)
	{
		HeightFogComponent& fog = scene.CreateEntity("Fog").AddComponent<HeightFogComponent>();
		fog.Density = density;
		fog.HeightFalloff = 0.05f;
		return fog;
	}

	// An unlit wall facing +Z at z, larger than any view of these tests.
	Entity AddBackdrop(Scene& scene, SceneTestAssets& assets, float z, const glm::vec4& color)
	{
		Entity wall = AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(UnlitColor(color)), glm::vec3(0.0f, 0.0f, z), "Backdrop");
		TransformComponent& transform = wall.GetComponent<TransformComponent>();
		transform.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		transform.Scale = glm::vec3(4000.0f);
		wall.GetComponent<MeshRendererComponent>().CastShadows = false;
		return wall;
	}

	SceneCamera WithFar(SceneCamera camera, float farPlane)
	{
		camera.Far = farPlane;
		camera.Projection = Math::PerspectiveReverseZ(camera.VerticalFOV, 1.0f, camera.Near, farPlane);
		return camera;
	}

	// Renders until the scene's sky lights it, then once more.
	void Settle(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options)
	{
		renderer.SetViewportSize(c_Pixels, c_Pixels);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		do
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			FinishFrame(gpu);
		} while (!renderer.GetStats().EnvironmentLighting && std::chrono::steady_clock::now() < deadline);
		REQUIRE(renderer.GetStats().EnvironmentLighting);
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		FinishFrame(gpu);
	}

	std::vector<glm::vec3> RenderHDR(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, bool settle = true)
	{
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		if (settle)
			Settle(gpu, renderer, scene, camera, options);
		else
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
		FinishFrame(gpu);
		return ReadHDR(renderer.GetHDRTexture());
	}

	// A room's box in the world, from its components.
	struct RoomBox
	{
		glm::dvec3 Center;
		glm::dmat3 ToLocal;
		glm::dvec3 Extents;
	};

	std::vector<RoomBox> GetRoomBoxes(Scene& scene)
	{
		std::vector<RoomBox> boxes;
		for (auto [entity, probe, transform] : scene.GetRegistry().view<ReflectionProbeComponent, TransformComponent>().each())
		{
			if (probe.Room)
				boxes.push_back({ glm::dvec3(transform.Translation), glm::mat3_cast(glm::inverse(glm::dquat(transform.Rotation))), glm::dvec3(probe.Extents) });
		}
		return boxes;
	}

	bool IsInRoom(const std::vector<RoomBox>& rooms, const glm::dvec3& point)
	{
		for (const RoomBox& room : rooms)
		{
			const glm::dvec3 local = room.ToLocal * (point - room.Center);
			if (std::abs(local.x) <= room.Extents.x && std::abs(local.y) <= room.Extents.y && std::abs(local.z) <= room.Extents.z)
				return true;
		}
		return false;
	}

	struct Ray
	{
		glm::dvec3 Origin;
		glm::dvec3 Direction;
	};

	// The view ray through a pixel's center from the camera's plane.
	Ray GetPixelRay(const SceneCamera& camera, uint32_t x, uint32_t y)
	{
		const glm::dvec2 ndc((static_cast<double>(x) + 0.5) / c_Pixels * 2.0 - 1.0, 1.0 - (static_cast<double>(y) + 0.5) / c_Pixels * 2.0);
		const glm::dmat4 inverse = glm::inverse(glm::dmat4(camera.Projection) * glm::dmat4(camera.View));
		const glm::dvec4 nearPoint = inverse * glm::dvec4(ndc, 1.0, 1.0);
		const glm::dvec4 farPoint = inverse * glm::dvec4(ndc, 0.5, 1.0);
		const glm::dvec3 onNear = glm::dvec3(nearPoint) / nearPoint.w;
		const glm::dvec3 direction = glm::normalize(glm::dvec3(farPoint) / farPoint.w - onNear);
		const glm::dvec3 position(camera.Position);
		return camera.Orthographic ? Ray { onNear - direction * glm::dot(onNear - position, direction), direction } : Ray { position, direction };
	}

	// The fog's optical depth over [StartDistance, distance] of a ray where it is in no room, summed in small steps: its
	// definition, independent of the shaders' closed forms and of how they walk the ray.
	double SumOutdoorDepth(const std::vector<RoomBox>& rooms, const HeightFogComponent& fog, const Ray& ray, double distance)
	{
		constexpr int c_Steps = 2000; // About a centimeter each
		const double step = (distance - fog.StartDistance) / c_Steps;
		double depth = 0.0;
		for (int index = 0; index < c_Steps && step > 0.0; index++)
		{
			const glm::dvec3 point = ray.Origin + ray.Direction * (fog.StartDistance + (index + 0.5) * step);
			if (!IsInRoom(rooms, point))
				depth += fog.Density * std::exp(-fog.HeightFalloff * (point.y - fog.BaseHeight)) * step;
		}
		return depth;
	}

}

TEST_SUITE("GPU.SceneRenderer.Rooms")
{
	TEST_CASE("A closed room without a bake shows its own light in the thickest haze and fog, and as before with Room off")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadAssets(assets);
		// A lamp in a room of six walls 0.4 m thick, 10 m wide, its box in the middle of them (what Fit to Room makes is larger).
		const auto render = [&](bool air, std::optional<bool> room, bool probeCapture, uint32_t& listed)
		{
			Scene scene;
			AddNeutralPostProcess(scene).Exposure = -8.0f;
			SkyLightComponent& sky = AddHaze(scene);
			sky.AerialPerspective = air;
			if (air)
				AddFog(scene, 0.1f);
			for (int side = 0; side < 6; side++)
			{
				glm::vec3 position(0.0f);
				glm::vec3 scale(10.8f);
				position[side / 2] = side % 2 == 0 ? 5.2f : -5.2f;
				scale[side / 2] = 0.4f;
				Entity wall = AddMesh(scene, BuiltinAssets::CubeMesh, BuiltinAssets::DefaultMaterial, position, "Wall");
				wall.GetComponent<TransformComponent>().Scale = scale;
			}
			Entity lamp = scene.CreateEntity("Lamp");
			lamp.GetComponent<TransformComponent>().Translation = glm::vec3(1.0f, 3.0f, -2.0f);
			PointLightComponent& light = lamp.AddComponent<PointLightComponent>();
			light.Intensity = 3000.0f;
			light.Range = 30.0f;
			light.CastShadows = false;
			if (room)
			{
				AddRoom(scene, glm::vec3(0.0f), glm::vec3(5.2f));
				SetRooms(scene, *room);
			}
			SceneRenderer renderer(ExactSpecification());
			const SceneCamera camera = LookAt(glm::vec3(-4.0f, 1.0f, 4.5f), glm::vec3(1.0f, -1.0f, -4.0f), 1.0f, 90.0f);
			SceneRenderOptions options;
			options.ProbeCapture = probeCapture;
			Settle(gpu, renderer, scene, camera, options);
			CHECK(renderer.GetStats().AerialPerspective == air);
			CHECK(renderer.GetStats().HeightFog == air);
			listed = renderer.GetStats().Rooms;
			return RenderToImage(renderer, scene, camera, options);
		};
		uint32_t rooms = 0;
		const ReadbackImage clear = render(false, std::nullopt, false, rooms);
		const ReadbackImage open = render(true, std::nullopt, false, rooms);
		CHECK(rooms == 0);
		CHECK(MaxDifference(open, clear) > 40); // The case has haze and fog to keep out
		const ReadbackImage off = render(true, false, false, rooms);
		CHECK(rooms == 0);
		CHECK(off.Pixels == open.Pixels);
		const ReadbackImage on = render(true, true, false, rooms);
		CHECK(rooms == 1);
		CHECK(MaxDifference(on, clear) <= 1);
		// A bake sees the same clear room.
		const ReadbackImage clearCapture = render(false, std::nullopt, true, rooms);
		const ReadbackImage capture = render(true, true, true, rooms);
		CHECK(rooms == 1);
		CHECK(MaxDifference(capture, clearCapture) <= 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Fog counts over the pieces of each ray outside the rooms' union, for surfaces and the sky")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadAssets(assets);
		Scene scene;
		AddNeutralPostProcess(scene);
		// A uniform sky, so that what is fogged is one color everywhere.
		const glm::dvec3 skyColor(0.05, 0.1, 0.6);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.Source = SkyLightSource::Procedural;
		sky.ZenithColor = sky.HorizonColor = sky.GroundColor = glm::vec3(skyColor);
		sky.SunSize = 0.0f;
		HeightFogComponent& fog = scene.CreateEntity("Fog").AddComponent<HeightFogComponent>();
		fog.Density = 0.06f;
		fog.HeightFalloff = 0.15f;
		fog.BaseHeight = -1.0f;
		fog.StartDistance = 1.5f;
		fog.ColorFromSky = false;
		fog.SunScattering = 0.0f;
		fog.Color = glm::vec3(0.8f, 0.7f, 0.2f);
		// Three rooms overlapping in a row, turned; one apart; one inside another; all in front of the camera at the origin.
		AddRoom(scene, glm::vec3(-1.0f, 0.0f, -6.0f), glm::vec3(2.0f, 1.5f, 2.0f), 20.0f);
		AddRoom(scene, glm::vec3(0.5f, 0.2f, -9.0f), glm::vec3(2.0f, 1.2f, 2.0f), 20.0f);
		AddRoom(scene, glm::vec3(1.5f, 0.0f, -12.0f), glm::vec3(2.0f, 2.0f, 2.0f), -35.0f);
		AddRoom(scene, glm::vec3(4.0f, 1.0f, -16.0f), glm::vec3(1.5f, 3.0f, 1.0f));
		AddRoom(scene, glm::vec3(0.5f, 0.2f, -9.0f), glm::vec3(0.5f, 0.5f, 0.5f), 45.0f);
		Entity wall = AddBackdrop(scene, assets, -20.0f, glm::vec4(glm::vec3(skyColor), 1.0f));

		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Pixels, c_Pixels);
		// The largest difference of a frame from the sum along each ray; the most that leaving the rooms out would make.
		const auto measure = [&](const SceneCamera& camera, double& roomsMatter)
		{
			const ReadbackImage image = RenderToImage(renderer, scene, camera);
			CHECK(renderer.GetStats().HeightFog);
			const bool walled = wall.IsActive();
			const std::vector<RoomBox> rooms = GetRoomBoxes(scene);
			int worst = 0;
			roomsMatter = 0.0;
			for (uint32_t y = 1; y < c_Pixels; y += 3)
			{
				for (uint32_t x = 1; x < c_Pixels; x += 3)
				{
					const Ray ray = GetPixelRay(camera, x, y);
					double depth = 0.0;
					double whole = 0.0;
					if (walled)
					{
						const double distance = (-20.0 - ray.Origin.z) / ray.Direction.z;
						depth = SumOutdoorDepth(rooms, fog, ray, distance);
						whole = SumOutdoorDepth({}, fog, ray, distance);
					}
					else
					{
						// Past the rooms (30 m) a rising ray leaves the fog after a finite depth, the others never do.
						const double height = ray.Origin.y + ray.Direction.y * 30.0 - fog.BaseHeight;
						const double rest = ray.Direction.y > 0.0 ? fog.Density * std::exp(-fog.HeightFalloff * height) / (fog.HeightFalloff * ray.Direction.y) : 1.0e30;
						depth = SumOutdoorDepth(rooms, fog, ray, 30.0) + rest;
						whole = SumOutdoorDepth({}, fog, ray, 30.0) + rest;
					}
					roomsMatter = std::max(roomsMatter, std::exp(-depth) - std::exp(-whole));
					const double opacity = 1.0 - std::exp(-depth);
					const glm::u8vec4 pixel = GetPixelRGBA8(image, x, y);
					for (int channel = 0; channel < 3; channel++)
					{
						const double linear = skyColor[channel] * (1.0 - opacity) + static_cast<double>(fog.Color[channel]) * opacity;
						const double encoded = linear <= 0.0031308 ? linear * 12.92 : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055;
						worst = std::max(worst, std::abs(static_cast<int>(pixel[channel]) - static_cast<int>(std::lround(encoded * 255.0))));
					}
				}
			}
			return worst;
		};
		const glm::vec3 ahead(0.3f, 0.4f, -10.0f);
		double matters = 0.0;
		CHECK(measure(LookAt(glm::vec3(0.0f), ahead), matters) <= 1); // Outside, looking through them
		CHECK(matters > 0.1);
		CHECK(measure(LookAt(glm::vec3(-1.0f, 0.3f, -6.5f), ahead), matters) <= 1); // Inside the first, looking through the others
		CHECK(matters > 0.1);
		CHECK(measure(OrthographicLookAt(glm::vec3(0.0f, 0.5f, 1.0f), glm::vec3(0.0f, 0.0f, -10.0f), 8.0f), matters) <= 1);
		CHECK(matters > 0.1);
		// A room that begins beside the camera comes before the others in the list, and the rays enter it from within them: the walk
		// has looked at it once by then and must do so again.
		AddRoom(scene, glm::vec3(3.0f, 0.0f, -9.5f), glm::vec3(2.0f, 1.5f, 9.0f));
		CHECK(measure(LookAt(glm::vec3(0.0f), ahead), matters) <= 1);
		CHECK(matters > 0.1);
		// A scene with a rect light draws with the shaders' forms that walk overlapping rooms in a loop within a loop, the views
		// above with those that do it in one (ST_ROOMS_ONE_LOOP).
		CHECK_FALSE(renderer.GetStats().AreaLightShading);
		scene.CreateEntity("Rect Light").AddComponent<RectLightComponent>();
		CHECK(measure(LookAt(glm::vec3(0.0f), ahead), matters) <= 1);
		CHECK(renderer.GetStats().AreaLightShading);
		CHECK(matters > 0.1);
		CHECK(measure(LookAt(glm::vec3(-1.0f, 0.3f, -6.5f), ahead), matters) <= 1);
		CHECK(matters > 0.1);
		wall.SetActive(false);
		CHECK(measure(LookAt(glm::vec3(0.0f), glm::vec3(0.3f, 1.4f, -10.0f)), matters) <= 1);
		CHECK(matters > 0.05);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Haze counts over the pieces of a ray outside a room")
	{
		// A white wall's light less a black one's is what the air lets through: between the camera and a wall 900 m away, a room
		// from 200 m to 700 m leaves the air before and after it.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadAssets(assets);
		constexpr float c_Distance = 900.0f;
		const SceneCamera camera = WithFar(LookAt(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, -1.0f), 1.0f, 30.0f), 1000.0f);
		const auto measure = [&](bool room, glm::vec3& scattered)
		{
			glm::vec3 values[2];
			for (int white = 0; white < 2; white++)
			{
				Scene scene;
				AddNeutralPostProcess(scene);
				AddHaze(scene).AerialPerspectiveScale = 32.0f;
				AddBackdrop(scene, assets, -c_Distance, white ? glm::vec4(1.0f) : glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
				if (room)
					AddRoom(scene, glm::vec3(0.0f, 0.0f, -450.0f), glm::vec3(1000.0f, 1000.0f, 250.0f));
				SceneRenderer renderer(ExactSpecification());
				values[white] = RenderHDR(gpu, renderer, scene, camera)[c_Pixels / 2 * c_Pixels + c_Pixels / 2];
				REQUIRE(renderer.GetStats().AerialPerspective);
			}
			scattered = values[0];
			return values[1] - values[0];
		};
		glm::vec3 scatteredWhole;
		glm::vec3 scatteredAround;
		const glm::vec3 whole = measure(false, scatteredWhole);
		const glm::vec3 around = measure(true, scatteredAround);
		CAPTURE(whole);
		CAPTURE(around);
		const Atmosphere::Medium medium = Atmosphere::GetMedium(1.0f, 1.0f);
		const auto transmittance = [&](double meters)
		{
			return Atmosphere::ComputePathTransmittance(medium, Atmosphere::c_BottomRadius + 0.001, 0.0, meters * 32.0 / 1000.0);
		};
		const glm::dvec3 expected = transmittance(200.0) * transmittance(c_Distance) / transmittance(700.0);
		CAPTURE(expected);
		for (int channel = 0; channel < 3; channel++)
		{
			CHECK(around[channel] == doctest::Approx(expected[channel]).epsilon(0.015));
			// 400 of 900 m of air scatter less light toward the camera, but not none.
			CHECK(scatteredAround[channel] < 0.75f * scatteredWhole[channel]);
			CHECK(scatteredAround[channel] > 0.3f * scatteredWhole[channel]);
		}
		CHECK(around.b > whole.b * 1.2f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("One renderer follows Room off, on and off again, and a bake lists the rooms its view leaves out")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadAssets(assets);
		Scene scene;
		AddNeutralPostProcess(scene);
		AddHaze(scene);
		AddFog(scene, 0.1f);
		AddBackdrop(scene, assets, -20.0f, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
		AddRoom(scene, glm::vec3(0.0f), glm::vec3(10.0f));
		AddRoom(scene, glm::vec3(0.0f, 0.0f, 40.0f), glm::vec3(10.0f)); // Behind the camera
		SceneRenderer renderer(ExactSpecification());
		const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), 1.0f, 60.0f);
		SetRooms(scene, false);
		Settle(gpu, renderer, scene, camera, {});
		const ReadbackImage off = RenderToImage(renderer, scene, camera, {});
		CHECK(renderer.GetStats().Rooms == 0);
		SetRooms(scene, true);
		const ReadbackImage on = RenderToImage(renderer, scene, camera, {});
		CHECK(renderer.GetStats().Rooms == 1);
		CHECK(MaxDifference(on, off) > 20);
		// A frame without any air draws no room and leaves none behind.
		SkyLightComponent& sky = scene.FindEntityByName("Sky").GetComponent<SkyLightComponent>();
		sky.AerialPerspective = false;
		scene.FindEntityByName("Fog").SetActive(false);
		RenderToImage(renderer, scene, camera, {});
		CHECK(renderer.GetStats().Rooms == 0);
		sky.AerialPerspective = true;
		scene.FindEntityByName("Fog").SetActive(true);
		SetRooms(scene, false);
		CHECK(RenderToImage(renderer, scene, camera, {}).Pixels == off.Pixels);
		CHECK(renderer.GetStats().Rooms == 0);

		// Of a bake every ray may go anywhere: both rooms.
		SetRooms(scene, true);
		SceneRenderOptions bake;
		bake.ProbeCapture = true;
		RenderToImage(renderer, scene, camera, bake);
		CHECK(renderer.GetStats().Rooms == 2);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A room behind the camera changes the haze outdoors only over its first slice")
	{
		// The haze volume's first slice lies 7.8 m away (the far plane / 4096): up to it the haze of a scene with a room rises from
		// none, where without one everything nearer has the slice's own.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadAssets(assets);
		const SceneCamera camera = WithFar(LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), 1.0f, 30.0f), 32000.0f);
		const auto render = [&](float distance, bool haze, bool room)
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			AddHaze(scene).AerialPerspective = haze;
			AddBackdrop(scene, assets, -distance, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
			if (room)
				AddRoom(scene, glm::vec3(0.0f, 0.0f, 40.0f), glm::vec3(10.0f));
			SceneRenderer renderer(ExactSpecification());
			return RenderHDR(gpu, renderer, scene, camera)[c_Pixels / 2 * c_Pixels + c_Pixels / 2].b;
		};
		for (const float distance : { 9.0f, 200.0f })
		{
			CAPTURE(distance);
			const float without = render(distance, true, false);
			REQUIRE(without > 0.0f);
			CHECK(render(distance, true, true) == doctest::Approx(without).epsilon(0.002));
		}
		const float slice = render(2.0f, true, false);
		const float ramped = render(2.0f, true, true);
		CHECK(render(2.0f, false, true) == 0.0f);
		CHECK(ramped > 0.0f);
		CHECK(ramped < 0.5f * slice);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Walking into, through and past rooms, the air never jumps: a step changes it about as a step outdoors does")
	{
		// Haze or fog over a backdrop of one color: what changes from frame to frame is the air alone. The far plane puts the haze
		// volume's first slice, below which it holds nothing, 7.8 m away: the walks are the haze's first meters.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadAssets(assets);
		constexpr float c_Far = 32000.0f;
		constexpr float c_Step = 0.05f;
		const auto getLargestChange = [](const std::vector<glm::vec3>& a, const std::vector<glm::vec3>& b)
		{
			float largest = 0.0f;
			for (size_t pixel = 0; pixel < a.size(); pixel++)
			{
				const glm::vec3 change = glm::abs(a[pixel] - b[pixel]);
				largest = std::max({ largest, change.r, change.g, change.b });
			}
			return largest;
		};
		struct Walk
		{
			float Step = 0.0f;       // The largest change of a pixel between two frames
			float Total = 0.0f;      // The largest change since the first
			float Brightest = 0.0f;  // The largest value, which sets how finely the target rounds
			uint32_t Rooms = 0;      // The most a frame listed
			std::vector<glm::vec3> First;
		};
		const auto walk = [&](bool haze, const std::vector<glm::vec3>& points, const glm::vec3& look, auto&& addRooms)
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			AddHaze(scene).AerialPerspective = haze;
			if (!haze)
				AddFog(scene, 0.03f);
			// Just behind the walk: the less air lies behind it, the smaller the values and the finer the target rounds them.
			AddBackdrop(scene, assets, -12.0f, glm::vec4(0.02f, 0.02f, 0.02f, 1.0f));
			addRooms(scene);
			SceneRenderer renderer(ExactSpecification());
			Walk result;
			std::vector<glm::vec3> previous;
			for (size_t leg = 0; leg + 1 < points.size(); leg++)
			{
				const int steps = static_cast<int>(std::lround(glm::distance(points[leg], points[leg + 1]) / c_Step));
				for (int step = 0; step < steps; step++)
				{
					const glm::vec3 position = glm::mix(points[leg], points[leg + 1], static_cast<float>(step) / static_cast<float>(steps));
					const std::vector<glm::vec3> image = RenderHDR(gpu, renderer, scene, WithFar(LookAt(position, position + look), c_Far), previous.empty());
					if (previous.empty())
						result.First = previous = image;
					result.Rooms = std::max(result.Rooms, renderer.GetStats().Rooms);
					result.Step = std::max(result.Step, getLargestChange(image, previous));
					result.Total = std::max(result.Total, getLargestChange(image, result.First));
					for (const glm::vec3& pixel : image)
						result.Brightest = std::max({ result.Brightest, pixel.r, pixel.g, pixel.b });
					previous = image;
				}
			}
			return result;
		};
		const auto none = [](Scene&) {};
		const glm::vec3 ahead(0.0f, 0.0f, -1.0f);
		const std::vector<glm::vec3> forward = { glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -10.0f) };
		// Sideways through a doorway from one room into the next, looking along the wall between them.
		const std::vector<glm::vec3> sideways = { glm::vec3(-2.0f, 0.0f, -5.0f), glm::vec3(2.0f, 0.0f, -5.0f) };
		for (const bool haze : { false, true })
		{
			CAPTURE(haze);
			const Walk outdoors = walk(haze, forward, ahead, none);
			REQUIRE(outdoors.Step > 0.0f);
			CHECK(outdoors.Rooms == 0);

			// Into a room wider than the view, which every ray crosses whole before the camera steps in, and out of it again.
			const Walk single = walk(haze, forward, ahead, [](Scene& scene) { AddRoom(scene, glm::vec3(0.0f, 0.0f, -5.0f), glm::vec3(40.0f, 40.0f, 3.0f)); });
			// Three rooms in a row that overlap in the walls between them.
			const Walk row = walk(haze, forward, ahead, [](Scene& scene)
			{
				AddRoom(scene, glm::vec3(0.0f, 0.0f, -3.0f), glm::vec3(2.0f, 1.5f, 1.2f));
				AddRoom(scene, glm::vec3(0.0f, 0.0f, -5.0f), glm::vec3(2.0f, 1.5f, 1.2f));
				AddRoom(scene, glm::vec3(0.0f, 0.0f, -7.0f), glm::vec3(2.0f, 1.5f, 1.2f));
			});
			const Walk doorway = walk(haze, sideways, ahead, [](Scene& scene)
			{
				AddRoom(scene, glm::vec3(-2.0f, 0.0f, -5.0f), glm::vec3(2.1f, 1.5f, 2.0f));
				AddRoom(scene, glm::vec3(2.0f, 0.0f, -5.0f), glm::vec3(2.1f, 1.5f, 2.0f));
			});
			// What a step may change: the outdoor walk's, and one step of the target's half floats at the brightest value read.
			const float brightest = std::max({ outdoors.Brightest, single.Brightest, row.Brightest, doorway.Brightest });
			const float rounding = std::exp2(std::floor(std::log2(brightest)) - 10.0f);
			const float limit = outdoors.Step + rounding;
			// Before a room that a ray enters through the front and leaves through a side, a step takes its length from the air
			// before the room and, the side staying as far from the camera, from the air behind it: twice what it takes outdoors.
			const float frontLimit = 2.0f * outdoors.Step + rounding;
			CAPTURE(outdoors.Step);
			CAPTURE(limit);
			CHECK(single.Step <= limit);
			CHECK(row.Step <= frontLimit);
			CHECK(doorway.Step <= limit);
			// The rooms are there, and take out more than a step may change: a jump would not pass.
			CHECK(single.Rooms == 1);
			CHECK(row.Rooms == 3);
			CHECK(doorway.Rooms == 2);
			CHECK(single.Total > 2.0f * limit);
			CHECK(getLargestChange(row.First, outdoors.First) > 2.0f * limit);
			CHECK(getLargestChange(doorway.First, walk(haze, { sideways[0], sideways[0] + glm::vec3(c_Step, 0.0f, 0.0f) }, ahead, none).First) > 2.0f * limit);
			MESSAGE(std::string(haze ? "Haze" : "Fog"), ", largest change of a step: outdoors ", outdoors.Step, ", one room ", single.Step, ", three rooms ", row.Step, ", a doorway ", doorway.Step,
				", limit ", limit, ", brightest ", brightest);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
