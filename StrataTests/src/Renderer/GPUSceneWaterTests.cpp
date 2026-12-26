#include <doctest/doctest.h>

#include "Renderer/PathTracingTestUtils.h"
#include "Renderer/PlanarReflectionTestUtils.h"
#include "Renderer/TAATestUtils.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

// Lakes in the open and water in a room, with the Planar Reflection and the material lighting.addWater gives them, at the size High draws
// mirrors: their light against the same view drawn finer or path traced, and from frame to frame.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr float c_Aspect = 16.0f / 9.0f;

	MaterialProperties MadeWater(float ripples = 0.2f)
	{
		MaterialProperties water;
		water.BaseColor = glm::vec4(0.012f, 0.03f, 0.032f, 1.0f);
		water.Roughness = 0.03f;
		water.IOR = 1.33f;
		water.Ripples = ripples;
		water.RippleSize = 2.0f;
		return water;
	}

	// As High draws mirrors.
	SceneRendererSpecification HighSpecification()
	{
		SceneRendererSpecification specification = MirrorSpecification();
		specification.PlanarReflectionScale = 0.5f;
		return specification;
	}

	Entity AddWater(SceneTestAssets& assets, Scene& scene, const MaterialProperties& water, const glm::vec2& size, bool mirrored = true)
	{
		Entity lake = AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(water), glm::vec3(0.0f), "Water");
		lake.GetComponent<TransformComponent>().Scale = glm::vec3(size.x, 1.0f, size.y);
		lake.GetComponent<MeshRendererComponent>().CastShadows = false;
		if (mirrored)
			AddMirror(scene, glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), size).GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
		return lake;
	}

	Entity AddBox(SceneTestAssets& assets, Scene& scene, const glm::vec3& at, const glm::vec3& size, const MaterialProperties& material)
	{
		Entity box = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(material), at, "Box");
		box.GetComponent<TransformComponent>().Scale = size;
		return box;
	}

	// A closed room, 6 m wide, 8 m deep and 3 m high, without a floor.
	void AddRoom(SceneTestAssets& assets, Scene& scene, const MaterialProperties& walls)
	{
		AddBox(assets, scene, glm::vec3(0.0f, 1.5f, 4.1f), glm::vec3(6.4f, 3.0f, 0.2f), walls);
		AddBox(assets, scene, glm::vec3(0.0f, 1.5f, -4.1f), glm::vec3(6.4f, 3.0f, 0.2f), walls);
		AddBox(assets, scene, glm::vec3(3.1f, 1.5f, 0.0f), glm::vec3(0.2f, 3.0f, 8.4f), walls);
		AddBox(assets, scene, glm::vec3(-3.1f, 1.5f, 0.0f), glm::vec3(0.2f, 3.0f, 8.4f), walls);
		AddBox(assets, scene, glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(6.4f, 0.2f, 8.4f), walls);
	}

	void AddSkyAndGround(SceneTestAssets& assets, Scene& scene)
	{
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().Source = SkyLightSource::Procedural;
		MaterialProperties ground;
		ground.BaseColor = glm::vec4(0.25f, 0.2f, 0.14f, 1.0f);
		ground.Roughness = 0.9f;
		AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(ground), glm::vec3(0.0f, -0.05f, 0.0f), "Ground").GetComponent<TransformComponent>().Scale = glm::vec3(4000.0f, 1.0f, 4000.0f);
	}

	MaterialProperties Painted(const glm::vec3& color)
	{
		MaterialProperties paint;
		paint.BaseColor = glm::vec4(color, 1.0f);
		paint.Roughness = 0.8f;
		return paint;
	}

	// Columns and rows as shares of the picture: the mean light there.
	double GetMean(const std::vector<glm::vec3>& picture, const glm::uvec2& size, const glm::vec4& area)
	{
		double sum = 0.0;
		uint32_t count = 0;
		for (uint32_t y = static_cast<uint32_t>(area.y * static_cast<float>(size.y)); y < static_cast<uint32_t>(area.w * static_cast<float>(size.y)); y++)
		{
			for (uint32_t x = static_cast<uint32_t>(area.x * static_cast<float>(size.x)); x < static_cast<uint32_t>(area.z * static_cast<float>(size.x)); x++)
			{
				sum += picture[static_cast<size_t>(y) * size.x + x].g;
				count++;
			}
		}
		REQUIRE(count > 0);
		return sum / count;
	}

}

TEST_SUITE("GPU.SceneRenderer.Ripples")
{
	TEST_CASE("Under a low sun water is as bright on the glitter's path, below it and beside it as the same waves drawn finely")
	{
		// Seen from a few meters up a wave is a few pixels long: neither all shown nor all hidden.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 7.0f, 0.0f), glm::vec3(0.0f, 4.0f, -10.0f), c_Aspect);
		for (const bool mirrored : { true, false })
		{
			CAPTURE(mirrored);
			SceneTestAssets assets;
			Scene scene;
			AddNeutralPostProcess(scene);
			AddSkyAndGround(assets, scene);
			AddSun(scene, glm::normalize(glm::vec3(0.05f, -0.105f, 1.0f)), 3.0f, true); // Six degrees up, ahead
			AddWater(assets, scene, MadeWater(), glm::vec2(400.0f), mirrored);
			const glm::uvec2 coarse(320, 180);
			const glm::uvec2 fine = coarse * 8u;
			std::vector<glm::vec3> pictures[2];
			for (int index = 0; index < 2; index++)
			{
				const glm::uvec2 size = index == 0 ? coarse : fine;
				SceneRenderer renderer(HighSpecification());
				renderer.SetViewportSize(size.x, size.y);
				DrawPicture(gpu, renderer, scene, camera);
				pictures[index] = DrawPicture(gpu, renderer, scene, camera);
			}
			for (int row = 0; row < 4; row++)
			{
				CAPTURE(row);
				const float top = 0.45f + 0.1f * static_cast<float>(row);
				const glm::vec4 path(0.4f, top, 0.56f, top + 0.1f);
				const glm::vec4 beside(0.02f, top, 0.25f, top + 0.1f);
				const double onPath = GetMean(pictures[0], coarse, path) / GetMean(pictures[1], fine, path);
				const double besidePath = GetMean(pictures[0], coarse, beside) / GetMean(pictures[1], fine, beside);
				MESSAGE(std::string(mirrored ? "with" : "without"), " its mirror, row ", row, ": on the path ", onPath, " times the light drawn finely, beside it ", besidePath);
				CHECK(onPath > 0.8);
				CHECK(onPath < 1.2); // 2.9 to 4.5 on the second and third row where the shown waves widened the highlight too
				CHECK(besidePath > 0.8);
				CHECK(besidePath < 1.2);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("What stands in a large rough lake leaves no edges of its own on the water behind it, and none that jump as the camera moves")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddSkyAndGround(assets, scene);
		AddSun(scene, glm::normalize(glm::vec3(0.5f, -0.7f, 0.3f)), 3.0f, false);
		MaterialProperties water = MadeWater(0.0f);
		water.Roughness = 0.245f; // What a breeze makes of it far away
		AddWater(assets, scene, water, glm::vec2(1000.0f));
		AddBox(assets, scene, glm::vec3(-6.0f, 1.5f, -30.0f), glm::vec3(4.0f), Painted(glm::vec3(0.7f, 0.1f, 0.08f)));
		const glm::uvec2 size(640, 360);
		SceneRenderer renderer(HighSpecification());
		renderer.SetViewportSize(size.x, size.y);
		const auto draw = [&](float side)
		{
			const SceneCamera camera = LookAt(glm::vec3(side, 12.0f, 0.0f), glm::vec3(side, 11.0f, -10.0f), c_Aspect);
			DrawPicture(gpu, renderer, scene, camera);
			return DrawPicture(gpu, renderer, scene, camera);
		};
		const std::vector<glm::vec3> first = draw(0.0f);
		const std::vector<glm::vec3> second = draw(0.5f);
		// From the horizon to the box's upper edge, all of the picture's width.
		constexpr float c_White = 0.4f;
		int step = 0;
		int change = 0;
		for (uint32_t y = size.y * 53 / 100; y < size.y * 63 / 100; y++)
		{
			for (uint32_t x = 1; x < size.x; x++)
			{
				const size_t pixel = static_cast<size_t>(y) * size.x + x;
				for (int channel = 0; channel < 3; channel++)
				{
					step = std::max(step, std::abs(GetCode(first[pixel][channel] / c_White) - GetCode(first[pixel - 1][channel] / c_White)));
					change = std::max(change, std::abs(GetCode(first[pixel][channel] / c_White) - GetCode(second[pixel][channel] / c_White)));
				}
			}
		}
		MESSAGE("behind the box at most ", step, " codes from pixel to pixel, and ", change, " as the camera moves half a meter");
		CHECK(step <= 3);
		CHECK(change <= 4);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("However windy it is, far water keeps the reflection of what stands behind it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu) || !HasRayQueries(gpu))
			return;
		const glm::uvec2 size(320, 180);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.8f, 0.0f), glm::vec3(0.0f, 1.5f, -10.0f), c_Aspect);
		for (const float ripples : { 0.5f, 1.0f })
		{
			CAPTURE(ripples);
			SceneTestAssets assets;
			Scene scene;
			AddNeutralPostProcess(scene);
			AddDarkSky(scene);
			MaterialProperties water = MadeWater(ripples);
			water.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f); // Only what it reflects
			AddWater(assets, scene, water, glm::vec2(200.0f));
			AddBox(assets, scene, glm::vec3(0.0f, 5.0f, -60.0f), glm::vec3(40.0f, 10.0f, 0.5f), Glowing(glm::vec3(1.0f)));
			SceneRenderer renderer(HighSpecification());
			renderer.SetViewportSize(size.x, size.y);
			DrawPicture(gpu, renderer, scene, camera);
			const std::vector<glm::vec3> drawn = DrawPicture(gpu, renderer, scene, camera);
			const std::vector<glm::vec3> traced = TracePicture(gpu, renderer, scene, camera, PathOptions(64));
			// From 25 to 50 m away, before the wall.
			const float horizon = 0.5f - 0.03f / std::tan(glm::radians(30.0f)) * 0.5f;
			const auto getRow = [&](float distance) { return horizon + 1.8f / distance / std::tan(glm::radians(30.0f)) * 0.5f; };
			const glm::vec4 area(0.35f, getRow(50.0f), 0.65f, getRow(25.0f));
			const double share = GetMean(drawn, size, area) / GetMean(traced, size, area);
			MESSAGE("ripples ", ripples, ": ", share, " times the light of the path-traced reflection");
			CHECK(share > 0.67);
			CHECK(share < 1.5);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Windy water that a plane serves whole takes nothing more from traced reflections")
	{
		// The waves a pixel cannot show make water rougher than its plane's MaxRoughness, which is no reason for the plane to leave it to
		// rays: with them on, the water is the same picture.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu) || !HasRayQueries(gpu))
			return;
		const glm::uvec2 size(320, 180);
		const SceneCamera camera = LookAt(glm::vec3(-0.5f, 1.6f, -3.5f), glm::vec3(0.0f, 0.2f, 2.0f), c_Aspect);
		for (const bool mirrored : { true, false })
		{
			CAPTURE(mirrored);
			SceneTestAssets assets;
			Scene scene;
			PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
			postProcess.ScreenSpaceReflections = true;
			postProcess.ScreenSpaceReflectionsIntensity = 1.0f;
			AddDarkSky(scene);
			MaterialProperties water = MadeWater(1.0f);
			water.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f); // Only what it reflects
			water.RippleSize = 0.3f;
			AddWater(assets, scene, water, glm::vec2(6.2f, 8.2f), mirrored);
			for (auto [entity, plane] : scene.GetRegistry().view<PlanarReflectionComponent>().each())
				plane.MaxRoughness = 0.1f;
			AddRoom(assets, scene, Glowing(glm::vec3(1.0f)));
			std::vector<glm::vec3> pictures[2];
			for (int index = 0; index < 2; index++)
			{
				SceneRendererSpecification specification = HighSpecification();
				specification.Quality.Reflections = index == 0 ? ReflectionsQuality::Off : ReflectionsQuality::Traced;
				SceneRenderer renderer(specification);
				renderer.SetViewportSize(size.x, size.y);
				REQUIRE(RunFramesUntil(gpu, [&]()
				{
					REQUIRE(renderer.Render(scene, camera));
					return renderer.GetStats().PendingAssets == 0 && !renderer.GetStats().TracedReflectionsPending;
				}));
				pictures[index] = DrawPicture(gpu, renderer, scene, camera);
				CHECK(renderer.GetStats().TracedReflections == (index == 1));
				CHECK(renderer.GetStats().PlanarReflections == (mirrored ? 1 : 0));
			}
			float added = 0.0f;
			for (size_t pixel = 0; pixel < pictures[0].size(); pixel++)
				added = std::max(added, std::abs(pictures[1][pixel].g - pictures[0][pixel].g));
			MESSAGE(std::string(mirrored ? "with" : "without"), " its mirror rays change the water by up to ", added, " of walls of 1");
			if (mirrored)
				CHECK(added < 0.001f);
			else
				CHECK(added > 0.05f); // Rays do reach this water
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Daylight from beyond a closed room's walls never sparkles on the water that covers its floor")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		const MaterialProperties dim = UnlitColor(glm::vec4(0.1f, 0.1f, 0.1f, 1.0f));
		const AssetHandle day = assets.AddMaterial(UnlitColor(glm::vec4(4.0f, 4.0f, 4.0f, 1.0f)));
		const AssetHandle night = assets.AddMaterial(UnlitColor(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)));
		const SceneCamera camera = LookAt(glm::vec3(-0.5f, 1.6f, -3.5f), glm::vec3(0.0f, 0.2f, 2.0f));
		constexpr uint32_t c_Size = 256;
		for (const float ripples : { 0.2f, 0.5f, 1.0f })
		{
			CAPTURE(ripples);
			Scene scene;
			AddNeutralPostProcess(scene).AmbientOcclusion = false;
			AddDarkSky(scene);
			AddRoom(assets, scene, dim);
			// What the mirrored camera sees past the feet of the walls: one of the world's sides, whichever way it looks.
			std::vector<Entity> world;
			for (const float side : { -1.0f, 1.0f })
			{
				world.push_back(AddBox(assets, scene, glm::vec3(0.0f, 0.0f, 60.0f * side), glm::vec3(400.0f, 200.0f, 1.0f), dim));
				world.push_back(AddBox(assets, scene, glm::vec3(60.0f * side, 0.0f, 0.0f), glm::vec3(1.0f, 200.0f, 400.0f), dim));
			}
			MaterialProperties water = MadeWater(ripples);
			water.RippleSize = 1.0f;
			AddWater(assets, scene, water, glm::vec2(6.2f, 8.2f)); // Its edges under the walls
			SceneRenderer renderer(HighSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			SceneRenderOptions options;
			options.PreExposure = 1.0f;
			scene.OnRuntimeStart();
			float largest = 0.0f;
			for (int moment = 0; moment < 4; moment++)
			{
				scene.OnUpdateRuntime(Timestep(0.1f));
				ReadbackImage images[2];
				for (int index = 0; index < 2; index++)
				{
					for (Entity side : world)
						SetMaterial(side, index == 0 ? day : night);
					REQUIRE(renderer.Render(scene, camera, nullptr, options));
					REQUIRE(renderer.GetStats().PlanarReflections == 1);
					images[index] = ReadColor(renderer.GetHDRTexture());
				}
				for (uint32_t y = 0; y < c_Size; y++)
				{
					for (uint32_t x = 0; x < c_Size; x++)
						largest = std::max(largest, std::abs(ReadHalfTexel(images[0], x, y).g - ReadHalfTexel(images[1], x, y).g));
				}
			}
			MESSAGE("ripples ", ripples, ": the world's light adds at most ", largest);
			CHECK(largest < 0.004f); // A code of the display
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("With temporal anti-aliasing the reflections in moving water flicker no more from frame to frame than without")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		const glm::uvec2 size(640, 360);
		constexpr float c_White = 0.4f;
		constexpr int c_Settled = 24;
		constexpr int c_Compared = 8;
		struct View
		{
			std::string Name;
			SceneCamera Camera;
		};
		const View views[] = { { "10 m", LookAt(glm::vec3(0.0f, 1.7f, 0.0f), glm::vec3(0.0f, 0.0f, -10.0f), c_Aspect) },
			{ "40 m", LookAt(glm::vec3(0.0f, 1.7f, 0.0f), glm::vec3(0.0f, 0.0f, -40.0f), c_Aspect, 12.0f) } };
		for (const View& view : views)
		{
			CAPTURE(view.Name);
			double changes[2] = {};
			for (const bool temporal : { false, true })
			{
				Scene scene;
				PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
				postProcess.AntiAliasing = temporal;
				postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
				AddSkyAndGround(assets, scene);
				AddSun(scene, glm::normalize(glm::vec3(0.5f, -0.7f, 0.3f)), 3.0f, true);
				AddWater(assets, scene, MadeWater(), glm::vec2(200.0f));
				AddBox(assets, scene, glm::vec3(-6.0f, 1.5f, -30.0f), glm::vec3(4.0f), Painted(glm::vec3(0.7f, 0.1f, 0.08f)));
				AddBox(assets, scene, glm::vec3(14.0f, 3.0f, -60.0f), glm::vec3(14.0f, 7.0f, 0.5f), Painted(glm::vec3(0.85f)));
				for (int pole = 0; pole < 7; pole++)
				{
					AddBox(assets, scene, glm::vec3(-14.0f + 4.0f * static_cast<float>(pole), 1.5f, -14.0f - 5.0f * static_cast<float>(pole % 4)), glm::vec3(0.08f, 4.0f, 0.08f),
						Painted(glm::vec3(0.8f, 0.1f, 0.05f)));
				}
				SceneRendererSpecification specification = HighSpecification();
				specification.TemporalAntiAliasing = temporal;
				SceneRenderer renderer(specification);
				renderer.SetViewportSize(size.x, size.y);
				SceneRenderOptions options;
				options.PreExposure = 1.0f;
				scene.OnRuntimeStart();
				ReadbackImage before;
				double sum = 0.0;
				for (int frame = 0; frame <= c_Settled + c_Compared; frame++)
				{
					scene.OnUpdateRuntime(Timestep(1.0f / 60.0f));
					REQUIRE(renderer.Render(scene, view.Camera, nullptr, options));
					REQUIRE(renderer.GetStats().PlanarReflections == 1);
					if (frame < c_Settled)
						continue;
					ReadbackImage now = ReadColor(temporal ? renderer.GetResolvedHDRTexture() : renderer.GetHDRTexture());
					if (frame > c_Settled)
					{
						for (uint32_t y = size.y * 45 / 100; y < size.y - 8; y++)
						{
							for (uint32_t x = 8; x < size.x - 8; x++)
								sum += std::abs(GetCode(ReadHalfTexel(now, x, y).g / c_White) - GetCode(ReadHalfTexel(before, x, y).g / c_White));
						}
					}
					before = std::move(now);
				}
				changes[temporal ? 1 : 0] = sum;
			}
			MESSAGE(view.Name, " away the picture changes ", changes[1] / changes[0], " times as much from frame to frame as without anti-aliasing");
			CHECK(changes[0] > 0.0);
			CHECK(changes[1] <= 1.1 * changes[0]); // 1.7 at 40 m where what moved past took one sample of the frame
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
