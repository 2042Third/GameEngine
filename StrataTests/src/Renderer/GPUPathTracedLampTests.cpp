#include <doctest/doctest.h>

#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/PathTracingTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Math/Math.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/SceneRenderer.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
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
			bool OnMetal; // The frame's fit of a rect light's highlight lacks the tail of metal's lobe: a glowing panel is the measure there
			uint32_t Samples;
			std::function<void(Scene&)> Add;
		};
		const std::vector<Kind> kinds = {
			{ "point", true, 64, [](Scene& scene) { AddPointLight(scene, glm::vec3(0.6f, 1.5f, 0.0f), glm::vec3(1.0f, 0.8f, 0.5f), 500.0f, 12.0f); } },
			{ "bulb", true, 64, [](Scene& scene)
			{
				AddPointLight(scene, glm::vec3(0.6f, 1.5f, 0.0f), glm::vec3(1.0f), 500.0f, 12.0f).GetComponent<PointLightComponent>().SourceRadius = 0.3f;
			} },
			{ "spot", true, 64, [](Scene& scene)
			{
				SpotLightComponent& light = AddLamp(scene, glm::vec3(-1.0f, 2.5f, 0.5f), glm::vec3(0.4f, -1.0f, -0.2f)).AddComponent<SpotLightComponent>();
				light.Intensity = 800.0f;
				light.InnerConeAngle = 15.0f;
				light.OuterConeAngle = 45.0f;
			} },
			{ "rect", false, 2048, [](Scene& scene) { AddRectLamp(scene, glm::vec3(0.0f, 2.5f, 0.0f), glm::vec3(0.1f, -1.0f, 0.1f), glm::vec2(1.2f, 0.6f), 2000.0f); } },
			{ "two-sided rect", false, 2048, [](Scene& scene) { AddRectLamp(scene, glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(1.0f, -1.0f, 0.1f), glm::vec2(1.0f, 0.8f), 2000.0f, true); } }
		};
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 5.0f), glm::vec3(0.0f));
		for (const Kind& kind : kinds)
		{
			for (const float metallic : { 0.0f, 1.0f })
			{
				if (metallic > 0.0f && !kind.OnMetal)
					continue;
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
				CHECK(apart.Whole < 0.02f);
				if (kind.OnMetal)
					CHECK(apart.Block < 0.02f);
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
		SceneTestAssets assets;
		constexpr float c_Nits = 100.0f;
		const glm::vec2 size(1.2f, 0.6f);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 5.0f), glm::vec3(0.0f));
		// Close over the floor and across it, where the frame's fit of the highlight is furthest from the light there is: paths that find a
		// panel by chance are the measure (GPUPathTracedLightTests.cpp holds them against the CPU).
		for (const bool twoSided : { false, true })
		{
			for (const float metallic : { 0.0f, 1.0f })
			{
				CAPTURE(twoSided);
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
					// The panel hangs there in both, black where the light shines for it: it hides the same part of the floor.
					MaterialProperties face = light ? SolidBlack() : Emitting(c_Nits);
					face.DoubleSided = true;
					Entity panel = AddMesh(scene, BuiltinAssets::QuadMesh, assets.AddMaterial(face), position, "Panel");
					TransformComponent& transform = panel.GetComponent<TransformComponent>();
					transform.Rotation = lamp.GetComponent<TransformComponent>().Rotation;
					transform.Scale = glm::vec3(size, 1.0f);
					panel.MarkModified<TransformComponent>();
					if (!light)
						lamp.RemoveComponent<RectLightComponent>();
					SceneRenderer renderer(ExactSpecification());
					renderer.SetViewportSize(c_PictureSize, c_PictureSize);
					std::vector<glm::vec3> picture = TracePicture(gpu, renderer, scene, camera, PathOptions(light ? 2048 : 65536));
					gpu.ReleaseFinished();
					return picture;
				};
				const PictureDistance apart = ComparePictures(trace(true), trace(false), c_PictureSize, 24);
				MESSAGE(fmt::format("{} light, metallic {}: {:.2f}% from the panel's, a block at most {:.2f}%", twoSided ? "Two-sided" : "One-sided", metallic, apart.Whole * 100.0f,
					apart.Block * 100.0f));
				CHECK(apart.Whole < 0.01f);
				CHECK(apart.Block < 0.05f);
				CHECK(gpu.GetNewErrorCount() == 0);
			}
		}
	}

	TEST_CASE("Sixty lamps, more than the light grid lists for a place, light a floor as the frame's do")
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
			AddPointLight(scene, position, glm::vec3(1.0f, 0.5f + 0.05f * static_cast<float>(index % 10), 0.6f), 10.0f + static_cast<float>(index * 13 % 40), 25.0f);
		}
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 5.0f), glm::vec3(0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_PictureSize, c_PictureSize);
		const std::vector<glm::vec3> drawn = DrawAveragedPicture(gpu, scene, camera, c_PictureSize);
		const std::vector<glm::vec3> traced = TracePicture(gpu, renderer, scene, camera, PathOptions(2048));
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
		// The light on the floor beneath a box and at its shadow's edge, over what is there without the box.
		const auto measure = [&](float radius, bool castShadows, bool hidden = false)
		{
			std::vector<glm::vec3> pictures[2];
			for (const bool box : { false, true })
			{
				Scene scene;
				AddNeutralPostProcess(scene);
				AddDarkSky(scene);
				AddFloor(scene, assets, RoughSurface(glm::vec3(0.5f)));
				PointLightComponent& light = AddPointLight(scene, glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(1.0f), 500.0f, 20.0f).GetComponent<PointLightComponent>();
				light.SourceRadius = radius;
				light.CastShadows = castShadows;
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
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_PictureSize, c_PictureSize);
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
			MESSAGE(fmt::format("Radius {}, shadows {}: {:.3f} beneath, {:.3f} inside the edge, {:.3f} beside", radius, castShadows, shares.x, shares.y, shares.z));
			return shares;
		};
		const glm::vec3 point = measure(0.0f, true);
		CHECK(point.x == 0.0f);
		CHECK(point.y == 0.0f);
		CHECK(point.z == doctest::Approx(1.0f).epsilon(0.01));
		// A bulb a foot across is seen in part from there, but not from the middle.
		const glm::vec3 bulb = measure(0.3f, true);
		CHECK(bulb.x == 0.0f);
		CHECK(bulb.y > 0.05f);
		CHECK(bulb.y < 0.6f);
		CHECK(bulb.z == doctest::Approx(1.0f).epsilon(0.01));
		// Hidden for editing, the box is out of the picture, and its shadow, the world's, is not.
		const glm::vec3 unseen = measure(0.0f, true, true);
		CHECK(unseen.x == 0.0f);
		CHECK(unseen.z == doctest::Approx(1.0f).epsilon(0.01));
		const glm::vec3 through = measure(0.0f, false);
		CHECK(through.x == doctest::Approx(1.0f).epsilon(0.01));
		CHECK(through.y == doctest::Approx(1.0f).epsilon(0.01));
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
			enum class Panel { None, Tagged, Untagged };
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
				AddRectLamp(scene, glm::vec3(0.0f, 1.5f, -3.0f), glm::vec3(0.0f, 0.0f, 1.0f), glm::vec2(2.0f, 1.5f), c_Nits).GetComponent<RectLightComponent>().CastShadows =
					panel != Panel::Untagged;
				if (panel != Panel::None)
				{
					// Its front lies on the light's face.
					Entity surface = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(Emitting(c_Nits)), glm::vec3(0.0f, 1.5f, -3.01f), "Panel");
					surface.GetComponent<TransformComponent>().Scale = glm::vec3(2.0f, 1.5f, 0.02f);
					surface.MarkModified<TransformComponent>();
					if (panel == Panel::Tagged)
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
			MESSAGE(fmt::format("{} floor: {:.2f} nits, with its panel {:.2f}% apart (a block {:.2f}%); a panel without the tag shines too: {:.2f}", mirror ? "Mirror" : "Rough",
				middle, shown.Whole * 100.0f, shown.Block * 100.0f, twice));
			CHECK(shown.Whole < 0.01f);
			CHECK(shown.Block < 0.02f);
			CHECK(twice == doctest::Approx(2.0f * middle).epsilon(0.03));
			// A white mirror shows the face as bright as it is.
			if (mirror)
				CHECK(middle == doctest::Approx(c_Nits).epsilon(0.02));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A night room lit by a lamp is not black, and says that its character is missing")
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
		CHECK(DescribeMissing(renderer) == "1 character");
		scene.UnregisterService<ISkinningPoses>(poses);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
