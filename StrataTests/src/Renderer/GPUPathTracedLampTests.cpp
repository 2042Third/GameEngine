#include <doctest/doctest.h>

#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/PathTracingTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TransientLightTestUtils.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Math/Math.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/SceneRenderer.h"

#include <glm/gtc/constants.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// Point, spot and rect lights in the path-traced view (Include/PathLights.slang): each kind sends the light the frame says it sends,
// however many there are, once where a panel shows its face, and its shadows are the ones its size casts.
namespace
{

	constexpr uint32_t c_PictureSize = 48;

	Entity AddFloor(Scene& scene, SceneTestAssets& assets, const MaterialProperties& material)
	{
		Entity floor = AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(material), glm::vec3(0.0f), "Floor");
		floor.GetComponent<TransformComponent>().Scale = glm::vec3(60.0f, 1.0f, 60.0f);
		floor.MarkModified<TransformComponent>();
		return floor;
	}

	Entity AddLamp(Scene& scene, const glm::vec3& position, const glm::vec3& direction)
	{
		Entity lamp = scene.CreateEntity("Lamp");
		TransformComponent& transform = lamp.GetComponent<TransformComponent>();
		transform.Translation = position;
		transform.Rotation = Math::LookRotation(glm::normalize(direction));
		lamp.MarkModified<TransformComponent>();
		return lamp;
	}

	Entity AddRectLamp(Scene& scene, const glm::vec3& position, const glm::vec3& direction, const glm::vec2& size, float nits, bool twoSided = false)
	{
		Entity lamp = AddLamp(scene, position, direction);
		RectLightComponent& light = lamp.AddComponent<RectLightComponent>();
		light.Width = size.x;
		light.Height = size.y;
		light.Intensity = nits;
		light.TwoSided = twoSided;
		light.Range = 20.0f;
		return lamp;
	}

	float GetMean(const std::vector<glm::vec3>& picture, const glm::uvec2& center, uint32_t reach)
	{
		float sum = 0.0f;
		for (uint32_t y = center.y - reach; y <= center.y + reach; y++)
		{
			for (uint32_t x = center.x - reach; x <= center.x + reach; x++)
				sum += picture[static_cast<size_t>(y) * c_PictureSize + x].g;
		}
		return sum / static_cast<float>((2 * reach + 1) * (2 * reach + 1));
	}

	MaterialProperties SolidBlack()
	{
		return UnlitColor(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
	}

	// A floor under a rect light against the same floor under a glowing panel of its size and luminance. Close over the floor and across
	// it, where the frame's fit of the highlight is furthest from the light there is: paths that find a panel by chance are the measure
	// (GPUPathTracedLightTests.cpp holds them against the CPU). With `box`, a box stands before a part of the panel: the floor behind it
	// sees the rest, as points of the face and as bounces find it.
	void CheckRectLightAgainstPanel(GPUContext& gpu, const char* name, bool twoSided, bool box)
	{
		SceneTestAssets assets;
		constexpr float c_Nits = 100.0f;
		const glm::vec2 size(1.2f, 0.6f);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 5.0f), glm::vec3(0.0f));
		for (const float metallic : { 0.0f, 1.0f })
		{
			CAPTURE(name);
			CAPTURE(metallic);
			const auto trace = [&](bool light)
			{
				const glm::vec3 position = twoSided ? glm::vec3(0.0f, 0.8f, 0.0f) : glm::vec3(0.0f, 0.8f, -1.5f);
				const glm::vec3 direction = twoSided ? glm::vec3(1.0f, 0.0f, 0.1f) : glm::vec3(0.0f, -0.4f, 1.0f);
				Scene scene;
				AddNeutralPostProcess(scene);
				AddDarkSky(scene);
				MaterialProperties floor;
				floor.BaseColor = glm::vec4(0.6f, 0.6f, 0.6f, 1.0f);
				floor.Metallic = metallic;
				floor.Roughness = 0.5f;
				AddFloor(scene, assets, floor);
				Entity lamp = AddRectLamp(scene, position, direction, size, c_Nits, twoSided);
				lamp.GetComponent<RectLightComponent>().Range = 1000.0f;
				lamp.GetComponent<RectLightComponent>().CastShadows = box;
				if (box)
				{
					Entity blocker = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(SolidBlack()), glm::vec3(0.35f, 0.45f, -0.9f), "Box");
					blocker.GetComponent<TransformComponent>().Scale = glm::vec3(0.5f, 0.9f, 0.1f);
					blocker.MarkModified<TransformComponent>();
				}
				// The panel hangs there in both, black where the light shines for it: it hides the same part of the floor.
				MaterialProperties face = light ? SolidBlack() : Emitting(c_Nits);
				face.DoubleSided = true;
				Entity panel = AddMesh(scene, BuiltinAssets::QuadMesh, assets.AddMaterial(face), position, "Panel");
				TransformComponent& transform = panel.GetComponent<TransformComponent>();
				transform.Rotation = lamp.GetComponent<TransformComponent>().Rotation;
				transform.Scale = glm::vec3(size, 1.0f);
				panel.MarkModified<TransformComponent>();
				if (light)
					panel.AddComponent<LightSurfaceComponent>(); // Its own light's rays pass it
				if (!light)
					lamp.RemoveComponent<RectLightComponent>();
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_PictureSize, c_PictureSize);
				std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(light ? 2048 : 65536));
				gpu.ReleaseFinished();
				return picture;
			};
			const PictureDistance apart = ComparePictures(trace(true), trace(false), c_PictureSize, 24);
			MESSAGE(fmt::format("{} light, metallic {}: {:.2f}% from the panel's, a block at most {:.2f}%", name, metallic, apart.Whole * 100.0f,
				apart.Block * 100.0f));
			CHECK(apart.Whole < 0.01f);
			CHECK(apart.Block < 0.05f);
			CHECK(gpu.GetNewErrorCount() == 0);
		}
	}

}

TEST_SUITE("GPU.SceneRenderer.PathTracing")
{
	TEST_CASE("Each kind of lamp lights a floor as the frame's does")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		struct Kind
		{
			const char* Name;
			// The frame fits a rect light's highlight and ends its tail early: beside the bright part it is too dark, on metal by far. A glowing
			// panel is the measure there (the next case); here the distance is printed and may not grow.
			bool Fitted;
			uint32_t Samples;
			std::function<void(Scene&)> Add;
		};
		const std::vector<Kind> kinds = {
			{ "point", false, 64, [](Scene& scene) { AddPointLight(scene, glm::vec3(0.6f, 1.5f, 0.0f), glm::vec3(1.0f, 0.8f, 0.5f), 500.0f, 12.0f); } },
			{ "bulb", false, 64, [](Scene& scene)
			{
				AddPointLight(scene, glm::vec3(0.6f, 1.5f, 0.0f), glm::vec3(1.0f), 500.0f, 12.0f).GetComponent<PointLightComponent>().SourceRadius = 0.3f;
			} },
			{ "spot", false, 64, [](Scene& scene)
			{
				SpotLightComponent& light = AddLamp(scene, glm::vec3(-1.0f, 2.5f, 0.5f), glm::vec3(0.4f, -1.0f, -0.2f)).AddComponent<SpotLightComponent>();
				light.Intensity = 800.0f;
				light.InnerConeAngle = 15.0f;
				light.OuterConeAngle = 45.0f;
			} },
			{ "rect", true, 2048, [](Scene& scene) { AddRectLamp(scene, glm::vec3(0.0f, 2.5f, 0.0f), glm::vec3(0.1f, -1.0f, 0.1f), glm::vec2(1.2f, 0.6f), 2000.0f); } },
			{ "two-sided rect", true, 2048, [](Scene& scene) { AddRectLamp(scene, glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(1.0f, -1.0f, 0.1f), glm::vec2(1.0f, 0.8f), 2000.0f, true); } }
		};
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 5.0f), glm::vec3(0.0f));
		for (const Kind& kind : kinds)
		{
			for (const float metallic : { 0.0f, 1.0f })
			{
				CAPTURE(kind.Name);
				CAPTURE(metallic);
				// One plane under a black sky: nothing bounces, so the light is the lamp's alone.
				Scene scene;
				AddNeutralPostProcess(scene);
				AddDarkSky(scene);
				MaterialProperties floor;
				floor.BaseColor = glm::vec4(0.6f, 0.4f, 0.2f, 1.0f);
				floor.Metallic = metallic;
				floor.Roughness = 0.5f;
				AddFloor(scene, assets, floor);
				kind.Add(scene);
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_PictureSize, c_PictureSize);
				const std::vector<glm::vec3> drawn = DrawAveragedPicture(gpu, scene, camera, c_PictureSize);
				const std::vector<glm::vec3> traced = TracePicture(gpu, renderer, scene, camera, PathOptions(kind.Samples));
				const PictureDistance apart = ComparePictures(traced, drawn, c_PictureSize, 12);
				MESSAGE(fmt::format("{} lamp, metallic {}: {:.2f}% apart, a block at most {:.2f}%", kind.Name, metallic, apart.Whole * 100.0f, apart.Block * 100.0f));
				CHECK(apart.Whole < (kind.Fitted && metallic > 0.0f ? 0.25f : 0.02f));
				if (!kind.Fitted || metallic == 0.0f)
					CHECK(apart.Block < (kind.Fitted ? 0.12f : 0.02f));
				CHECK(DescribeMissing(renderer).empty());
				CHECK(gpu.GetNewErrorCount() == 0);
				gpu.ReleaseFinished();
			}
		}
	}

	TEST_CASE("A rect light sends what a glowing panel of its size and luminance sends")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		CheckRectLightAgainstPanel(gpu, "One-sided", false, false);
	}

	TEST_CASE("A two-sided rect light sends what a glowing panel sends to both sides")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		CheckRectLightAgainstPanel(gpu, "Two-sided", true, false);
	}

	TEST_CASE("A rect light behind a box lights what a glowing panel behind it lights")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		CheckRectLightAgainstPanel(gpu, "Half-hidden", false, true);
	}

	TEST_CASE("Sixty lamps of every kind, more than the light grid lists for a place, light a floor as the frame's do, and a flame adds nothing")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddDarkSky(scene);
		MaterialProperties floor;
		floor.BaseColor = glm::vec4(0.6f, 0.6f, 0.6f, 1.0f);
		floor.Roughness = 0.6f;
		AddFloor(scene, assets, floor);
		for (int32_t index = 0; index < 60; index++)
		{
			// Alike in no two places, all of them in reach of all the picture's floor.
			const glm::vec3 position(static_cast<float>(index % 10) - 4.5f, 1.0f + 0.1f * static_cast<float>(index % 7), static_cast<float>(index / 10) - 3.0f);
			const glm::vec3 color(1.0f, 0.5f + 0.05f * static_cast<float>(index % 10), 0.6f);
			const float intensity = 10.0f + static_cast<float>(index * 13 % 40);
			if (index % 6 == 5)
			{
				SpotLightComponent& light = AddLamp(scene, position, glm::vec3(0.3f, -1.0f, 0.1f)).AddComponent<SpotLightComponent>();
				light.Color = color;
				light.Intensity = 2.0f * intensity;
				light.InnerConeAngle = 20.0f;
				light.OuterConeAngle = 50.0f;
				light.Range = 25.0f;
			}
			else if (index % 30 == 7)
				AddRectLamp(scene, position, glm::vec3(0.1f, -1.0f, 0.1f), glm::vec2(0.8f, 0.4f), 5.0f * intensity).GetComponent<RectLightComponent>().Range = 25.0f;
			else
				AddPointLight(scene, position, color, intensity, 25.0f);
		}
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 5.0f), glm::vec3(0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_PictureSize, c_PictureSize);
		const std::vector<glm::vec3> drawn = DrawAveragedPicture(gpu, scene, camera, c_PictureSize);
		// An effect's own light goes with its particles, which the view leaves out: as bright as all the lamps, it changes nothing.
		const ScopedTransientLightSource flame("Tests.PathTracedFlame", [&scene](const Scene& asked, std::vector<TransientLight>& outLights)
		{
			if (&asked != &scene)
				return;
			TransientLight light;
			light.Key = 1;
			light.Position = glm::vec3(0.0f, 1.0f, 0.0f);
			light.Intensity = 2000.0f;
			light.Range = 25.0f;
			outLights.push_back(light);
		});
		REQUIRE(flame.IsRegistered());
		const std::vector<glm::vec3> traced = TracePicture(gpu, renderer, scene, camera, PathOptions(2048));
		CHECK(renderer.GetStats().TransientLights == 1);
		const PictureDistance apart = ComparePictures(traced, drawn, c_PictureSize, 12);
		MESSAGE(fmt::format("60 lamps: {:.2f}% apart, a block at most {:.2f}%", apart.Whole * 100.0f, apart.Block * 100.0f));
		CHECK(apart.Whole < 0.01f);
		CHECK(apart.Block < 0.02f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A lamp's shadow is as soft as the lamp is large, and a lamp that casts none lights through everything")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 2.0f, 4.0f), glm::vec3(0.0f));
		// One renderer for every picture: each new one compiles the path tracer again, and a software driver takes seconds for it.
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_PictureSize, c_PictureSize);
		enum class Kind { Point, Spot, Rect };
		// The light on the floor beneath a box and at its shadow's edge, over what is there without the box.
		const auto measure = [&](Kind kind, float radius, bool castShadows, bool hidden = false)
		{
			std::vector<glm::vec3> pictures[2];
			for (const bool box : { false, true })
			{
				Scene scene;
				AddNeutralPostProcess(scene);
				AddDarkSky(scene);
				AddFloor(scene, assets, RoughSurface(glm::vec3(0.5f)));
				const glm::vec3 above(0.0f, 3.0f, 0.0f);
				const glm::vec3 down(0.0f, -1.0f, 0.0f);
				if (kind == Kind::Point)
				{
					PointLightComponent& light = AddPointLight(scene, above, glm::vec3(1.0f), 500.0f, 20.0f).GetComponent<PointLightComponent>();
					light.SourceRadius = radius;
					light.CastShadows = castShadows;
				}
				else if (kind == Kind::Spot)
				{
					SpotLightComponent& light = AddLamp(scene, above, down).AddComponent<SpotLightComponent>();
					light.Intensity = 500.0f;
					light.Range = 20.0f;
					light.InnerConeAngle = 50.0f;
					light.OuterConeAngle = 70.0f;
					light.SourceRadius = radius;
					light.CastShadows = castShadows;
				}
				else
				{
					AddRectLamp(scene, above, down, glm::vec2(2.0f * radius), 500.0f).GetComponent<RectLightComponent>().CastShadows = castShadows;
				}
				if (box)
				{
					Entity shade = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(SolidBlack()), glm::vec3(0.0f, 1.5f, 0.0f), "Box");
					shade.GetComponent<TransformComponent>().Scale = glm::vec3(0.5f);
					shade.MarkModified<TransformComponent>();
					if (hidden)
						RenderScene::Get(scene).SetVisibilityBits(shade, ProxyVisibilityBits::EditorHidden);
				}
				SceneRenderOptions options = PathOptions(256);
				options.ExcludeProxyBits = ProxyVisibilityBits::EditorHidden;
				pictures[box ? 1 : 0] = TracePicture(gpu, renderer, scene, camera, options);
				gpu.ReleaseFinished();
			}
			const auto share = [&](const glm::vec3& point)
			{
				const glm::uvec2 pixel = ProjectToPixel(camera, point, c_PictureSize);
				return GetMean(pictures[1], pixel, 0) / GetMean(pictures[0], pixel, 0);
			};
			// The box's upper face throws the shadow's edge to 0.6 m.
			const glm::vec3 shares(share(glm::vec3(0.0f)), share(glm::vec3(0.42f, 0.0f, 0.0f)), share(glm::vec3(1.5f, 0.0f, 0.0f)));
			const char* name = kind == Kind::Point ? "Point" : kind == Kind::Spot ? "Spot" : "Rect";
			MESSAGE(fmt::format("{}, radius {}, shadows {}: {:.3f} beneath, {:.3f} inside the edge, {:.3f} beside", name, radius, castShadows, shares.x, shares.y,
				shares.z));
			return shares;
		};
		const auto isWhole = [](float share) { return std::abs(share - 1.0f) < 0.01f; };
		const glm::vec3 point = measure(Kind::Point, 0.0f, true);
		CHECK(point.x == 0.0f);
		CHECK(point.y == 0.0f);
		CHECK(isWhole(point.z));
		const glm::vec3 spot = measure(Kind::Spot, 0.0f, true);
		CHECK(spot.x == 0.0f);
		CHECK(spot.y == 0.0f);
		CHECK(isWhole(spot.z));
		// A bulb a foot across is seen in part from there, but not from the middle.
		for (const Kind kind : { Kind::Point, Kind::Spot, Kind::Rect })
		{
			const glm::vec3 bulb = measure(kind, 0.3f, true);
			CHECK(bulb.x == 0.0f);
			CHECK(bulb.y > 0.05f);
			CHECK(bulb.y < 0.6f);
			CHECK(std::abs(bulb.z - 1.0f) < (kind == Kind::Rect ? 0.03f : 0.01f)); // Points of a face are grainier than a lamp's one
		}
		// Hidden for editing, the box is out of the picture, and its shadow, the world's, is not.
		const glm::vec3 unseen = measure(Kind::Point, 0.0f, true, true);
		CHECK(unseen.x == 0.0f);
		CHECK(isWhole(unseen.z));
		CHECK(measure(Kind::Rect, 0.3f, true, true).x == 0.0f);
		const glm::vec3 through = measure(Kind::Point, 0.0f, false);
		CHECK(isWhole(through.x));
		CHECK(isWhole(through.y));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A lamp in its bulb or its fitting lights the floor as in the frame, and behind a sheet with two sides it does not")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 3.0f), glm::vec3(0.0f), 1.0f, 40.0f); // The floor alone
		for (const bool spot : { false, true })
		{
			CAPTURE(spot);
			enum class Shell { None, OneSided, TwoSided };
			std::vector<glm::vec3> drawn;
			const auto trace = [&](Shell shell)
			{
				Scene scene;
				AddNeutralPostProcess(scene);
				AddDarkSky(scene);
				AddFloor(scene, assets, RoughSurface(glm::vec3(0.5f)));
				const glm::vec3 position(0.0f, 2.0f, 0.0f);
				if (spot)
				{
					SpotLightComponent& light = AddLamp(scene, position, glm::vec3(0.0f, -1.0f, 0.0f)).AddComponent<SpotLightComponent>();
					light.Intensity = 500.0f;
					light.OuterConeAngle = 60.0f;
					light.CastShadows = true;
				}
				else
					AddPointLight(scene, position, glm::vec3(1.0f), 500.0f, 10.0f).GetComponent<PointLightComponent>().CastShadows = true;
				if (shell != Shell::None)
				{
					MaterialProperties material = SolidBlack();
					material.DoubleSided = shell == Shell::TwoSided;
					Entity around = AddMesh(scene, spot ? BuiltinAssets::CubeMesh : BuiltinAssets::SphereMesh, assets.AddMaterial(material), position, "Shell");
					around.GetComponent<TransformComponent>().Scale = glm::vec3(0.2f);
					around.MarkModified<TransformComponent>();
				}
				if (shell == Shell::OneSided)
					drawn = DrawAveragedPicture(gpu, scene, camera, c_PictureSize);
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_PictureSize, c_PictureSize);
				std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(64));
				gpu.ReleaseFinished();
				return picture;
			};
			const std::vector<glm::vec3> alone = trace(Shell::None);
			const std::vector<glm::vec3> inside = trace(Shell::OneSided);
			const PictureDistance apart = ComparePictures(inside, alone, c_PictureSize);
			const PictureDistance fromFrame = ComparePictures(inside, drawn, c_PictureSize);
			MESSAGE(fmt::format("{}: {:.2f}% from the lamp alone, {:.2f}% from the frame", spot ? "A spot in a box" : "A lamp in a bulb", apart.Whole * 100.0f,
				fromFrame.Whole * 100.0f));
			CHECK(apart.Whole < 0.01f);
			CHECK(apart.Block < 0.02f);
			CHECK(fromFrame.Whole < 0.02f);
			CHECK(GetMean(trace(Shell::TwoSided), glm::uvec2(c_PictureSize / 2), 20) == 0.0f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A bulb tagged as its lamp's light surface counts once, and glows by itself once that lamp is off")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.6f, 1.5f), glm::vec3(0.0f), 1.0f, 40.0f); // The floor alone
		struct Setup
		{
			bool Lamp;
			bool Bulb;
			bool Tagged;
		};
		const auto measure = [&](const Setup& setup)
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			AddDarkSky(scene);
			AddFloor(scene, assets, RoughSurface(glm::vec3(0.5f)));
			const glm::vec3 position(0.0f, 1.0f, 0.0f);
			// The bulb's light is about its lamp's: 0.03 m^2 of 1000 nits send some 31 cd.
			Entity lamp = AddPointLight(scene, position, glm::vec3(1.0f), 31.0f, 100.0f);
			lamp.GetComponent<PointLightComponent>().SourceRadius = 0.1f;
			lamp.GetComponent<PointLightComponent>().CastShadows = true;
			lamp.SetActive(setup.Lamp);
			// Another one, whose light the bulb does not show: far away and dim.
			AddPointLight(scene, glm::vec3(8.0f, 1.0f, 0.0f), glm::vec3(1.0f), 0.01f, 100.0f);
			if (setup.Bulb)
			{
				Entity bulb = AddMesh(scene, BuiltinAssets::SphereMesh, assets.AddMaterial(Emitting(1000.0f)), position, "Bulb");
				bulb.GetComponent<TransformComponent>().Scale = glm::vec3(0.2f);
				bulb.MarkModified<TransformComponent>();
				if (setup.Tagged)
					bulb.AddComponent<LightSurfaceComponent>();
			}
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_PictureSize, c_PictureSize);
			const float mean = GetMean(TracePicture(gpu, renderer, scene, camera, PathOptions(4096)), glm::uvec2(c_PictureSize / 2), 20);
			gpu.ReleaseFinished();
			return mean;
		};
		const float lamp = measure({ .Lamp = true, .Bulb = false, .Tagged = false });
		const float shown = measure({ .Lamp = true, .Bulb = true, .Tagged = true });
		const float both = measure({ .Lamp = true, .Bulb = true, .Tagged = false });
		const float off = measure({ .Lamp = false, .Bulb = true, .Tagged = true });
		const float dark = measure({ .Lamp = false, .Bulb = false, .Tagged = false });
		MESSAGE(fmt::format("The floor: {:.3f} nits by the lamp, {:.3f} with its tagged bulb, {:.3f} with a bulb that is not tagged, {:.3f} by the bulb with the "
			"lamp off, {:.4f} without both", lamp, shown, both, off, dark));
		CHECK(std::abs(shown / lamp - 1.0f) < 0.01f);
		CHECK(both > 1.5f * lamp);
		CHECK(std::abs((both - lamp) / off - 1.0f) < 0.05f);
		CHECK(dark < 0.01f * lamp);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A smooth floor under a lamp does not dot a rough wall beside it with single bright samples, and lights it no less")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddDarkSky(scene);
		constexpr float c_Albedo = 0.8f;
		constexpr float c_Intensity = 10'000.0f;
		const glm::vec3 lamp(0.0f, 2.5f, 5.0f); // Behind the camera, over the floor before the wall
		AddPointLight(scene, lamp, glm::vec3(1.0f), c_Intensity, 1000.0f);
		MaterialProperties puddle;
		puddle.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		puddle.Roughness = 0.08f;
		Entity floor = AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(puddle), glm::vec3(0.0f), "Floor");
		floor.GetComponent<TransformComponent>().Scale = glm::vec3(200.0f, 1.0f, 200.0f);
		Entity wall = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(RoughSurface(glm::vec3(c_Albedo))), glm::vec3(0.0f, 5.0f, -0.5f), "Wall");
		wall.GetComponent<TransformComponent>().Scale = glm::vec3(100.0f, 10.0f, 1.0f);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_PictureSize, c_PictureSize);
		constexpr float c_Height = 2.0f;
		const SceneCamera camera = OrthographicLookAt(glm::vec3(0.0f, 1.5f, 4.0f), glm::vec3(0.0f, 1.5f, 0.0f), c_Height);
		const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(1024));
		// Each point of the wall over the lamp's light there and that of its mirror image, of which the floor reflects Schlick's share.
		const auto getExpected = [&](const glm::vec3& point)
		{
			const auto light = [&](const glm::vec3& from)
			{
				const glm::vec3 toLight = from - point;
				return c_Intensity * toLight.z / std::pow(glm::dot(toLight, toLight), 1.5f);
			};
			const glm::vec3 image(lamp.x, -lamp.y, lamp.z);
			const float grazing = 1.0f - glm::normalize(point - image).y;
			return c_Albedo / glm::pi<float>() * (light(lamp) + light(image) * (0.04f + 0.96f * std::pow(grazing, 5.0f)));
		};
		float mean = 0.0f;
		float brightest = 0.0f;
		for (size_t pixel = 0; pixel < picture.size(); pixel++)
		{
			const float x = (static_cast<float>(pixel % c_PictureSize) + 0.5f) / c_PictureSize - 0.5f;
			const float y = 0.5f - (static_cast<float>(pixel / c_PictureSize) + 0.5f) / c_PictureSize;
			const float share = picture[pixel].g / getExpected(glm::vec3(x * c_Height, 1.5f + y * c_Height, 0.0f));
			mean += share / static_cast<float>(picture.size());
			brightest = std::max(brightest, share);
		}
		MESSAGE(fmt::format("Wall beside a wet floor under a lamp: {:.3f} of the light by hand, a pixel at most {:.3f}", mean, brightest));
		CHECK(std::abs(mean - 1.0f) < 0.03f);
		CHECK(brightest < 1.25f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A panel light counts once: the panel that shows it changes neither the light nor its mirror image")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		constexpr float c_Nits = 100.0f;
		// The floor's middle mirrors the panel's, which stands behind it facing the camera, above the picture.
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 3.0f), glm::vec3(0.0f), 1.0f, 30.0f);
		for (const bool mirror : { false, true })
		{
			CAPTURE(mirror);
			enum class Panel { None, Tagged, Untagged, TaggedAlone };
			const auto trace = [&](Panel panel)
			{
				Scene scene;
				AddNeutralPostProcess(scene);
				AddDarkSky(scene);
				MaterialProperties floor;
				floor.BaseColor = glm::vec4(1.0f);
				floor.Metallic = mirror ? 1.0f : 0.0f;
				floor.Roughness = mirror ? 0.05f : 0.8f;
				AddFloor(scene, assets, floor);
				Entity lamp = AddRectLamp(scene, glm::vec3(0.0f, 1.5f, -3.0f), glm::vec3(0.0f, 0.0f, 1.0f), glm::vec2(2.0f, 1.5f), c_Nits);
				lamp.GetComponent<RectLightComponent>().CastShadows = panel != Panel::Untagged;
				lamp.SetActive(panel != Panel::TaggedAlone);
				if (panel != Panel::None)
				{
					// Its front lies on the light's face.
					Entity surface = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(Emitting(c_Nits)), glm::vec3(0.0f, 1.5f, -3.01f), "Panel");
					surface.GetComponent<TransformComponent>().Scale = glm::vec3(2.0f, 1.5f, 0.02f);
					surface.MarkModified<TransformComponent>();
					if (panel != Panel::Untagged)
						surface.AddComponent<LightSurfaceComponent>();
				}
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_PictureSize, c_PictureSize);
				std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(2048));
				gpu.ReleaseFinished();
				return picture;
			};
			const std::vector<glm::vec3> alone = trace(Panel::None);
			const PictureDistance shown = ComparePictures(trace(Panel::Tagged), alone, c_PictureSize, 12);
			const uint32_t reach = mirror ? 2 : 8; // Few of a rough floor's paths find the panel: more pixels, less grain
			const float middle = GetMean(alone, glm::uvec2(c_PictureSize / 2), reach);
			const float twice = GetMean(trace(Panel::Untagged), glm::uvec2(c_PictureSize / 2), reach);
			const float byItself = GetMean(trace(Panel::TaggedAlone), glm::uvec2(c_PictureSize / 2), reach);
			MESSAGE(fmt::format("{} floor: {:.2f} nits, with its panel {:.2f}% apart (a block {:.2f}%); a panel without the tag shines too: {:.2f}; with the light "
				"off it shines alone: {:.2f}", mirror ? "Mirror" : "Rough", middle, shown.Whole * 100.0f, shown.Block * 100.0f, twice, byItself));
			CHECK(shown.Whole < 0.01f);
			CHECK(shown.Block < 0.02f);
			CHECK(std::abs(twice / (2.0f * middle) - 1.0f) < 0.03f);
			CHECK(std::abs(byItself / middle - 1.0f) < 0.05f);
			// A white mirror shows the face as bright as it is.
			if (mirror)
				CHECK(std::abs(middle / c_Nits - 1.0f) < 0.02f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A night room lit by a lamp is not black, with a character in it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddDarkSky(scene);
		const AssetHandle plaster = assets.AddMaterial(RoughSurface(glm::vec3(0.6f)));
		const auto addWall = [&](const glm::vec3& position, const glm::vec3& scale)
		{
			Entity wall = AddMesh(scene, BuiltinAssets::CubeMesh, plaster, position, "Wall");
			wall.GetComponent<TransformComponent>().Scale = scale;
			wall.MarkModified<TransformComponent>();
		};
		// 4 x 3 x 5 m, closed: the camera stands in it.
		addWall(glm::vec3(0.0f, -0.1f, 0.0f), glm::vec3(4.4f, 0.2f, 5.4f));
		addWall(glm::vec3(0.0f, 3.1f, 0.0f), glm::vec3(4.4f, 0.2f, 5.4f));
		addWall(glm::vec3(-2.1f, 1.5f, 0.0f), glm::vec3(0.2f, 3.0f, 5.4f));
		addWall(glm::vec3(2.1f, 1.5f, 0.0f), glm::vec3(0.2f, 3.0f, 5.4f));
		addWall(glm::vec3(0.0f, 1.5f, -2.6f), glm::vec3(4.4f, 3.0f, 0.2f));
		addWall(glm::vec3(0.0f, 1.5f, 2.6f), glm::vec3(4.4f, 3.0f, 0.2f));
		// A shade's lamp: nothing but its bounces reaches the ceiling.
		SpotLightComponent& light = AddLamp(scene, glm::vec3(0.8f, 2.6f, -1.0f), glm::vec3(0.0f, -1.0f, 0.0f)).AddComponent<SpotLightComponent>();
		light.Intensity = 60.0f;
		light.InnerConeAngle = 30.0f;
		light.OuterConeAngle = 60.0f;
		light.CastShadows = true;
		TestSkinningPoses poses;
		REQUIRE(scene.RegisterService<ISkinningPoses>(poses));
		Entity guard = AddMesh(scene, assets.Add(CreateSkinnedTube(), "Tube"), UUID::Null(), glm::vec3(-0.5f, 0.0f, -1.0f), "Guard");
		guard.AddComponent<SkinComponent>().Animator = guard.GetUUID();

		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.6f, 2.3f), glm::vec3(0.0f, 1.4f, -1.0f), 1.0f, 70.0f);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_PictureSize, c_PictureSize);
		const std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(512));
		float darkest = GetMean(picture, glm::uvec2(3), 3);
		float brightest = darkest;
		for (uint32_t y = 3; y + 3 < c_PictureSize; y += 7)
		{
			for (uint32_t x = 3; x + 3 < c_PictureSize; x += 7)
			{
				const float mean = GetMean(picture, glm::uvec2(x, y), 3);
				darkest = std::min(darkest, mean);
				brightest = std::max(brightest, mean);
			}
		}
		MESSAGE(fmt::format("The room: {:.3f} to {:.3f} nits", darkest, brightest));
		CHECK(brightest > 1.0f);
		CHECK(darkest > 0.02f * brightest);
		CHECK(renderer.GetStats().RayScene.Characters.Characters == 1);
		CHECK(DescribeMissing(renderer).empty());
		scene.UnregisterService<ISkinningPoses>(poses);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
