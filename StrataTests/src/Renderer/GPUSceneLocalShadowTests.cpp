#include "Renderer/SceneRendererTestUtils.h"

#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Renderer/FlickerMetrics.h"
#include "Renderer/TransientLightTestUtils.h"
#include "Strata/Math/Math.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RenderLights.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/TransientLights.h"
#include "TestHelpers.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = 128;

	SceneRendererSpecification LocalShadowSpecification(GPUDrivenMode mode)
	{
		SceneRendererSpecification specification;
		specification.GPUDriven = mode;
		specification.TextureStreaming = false;
		return specification;
	}

	Entity AddShadowedPointLight(Scene& scene, const glm::vec3& position, float intensity, float range)
	{
		Entity lamp = AddPointLight(scene, position, glm::vec3(1.0f), intensity, range);
		lamp.GetComponent<PointLightComponent>().CastShadows = true;
		return lamp;
	}

	// A spot light at `position` shining along `direction`.
	Entity AddShadowedSpotLight(Scene& scene, const glm::vec3& position, const glm::vec3& direction, float intensity, float range, float outerAngle)
	{
		Entity spot = scene.CreateEntity("Spot");
		TransformComponent& transform = spot.GetComponent<TransformComponent>();
		transform.Translation = position;
		transform.Rotation = Math::LookRotation(glm::normalize(direction), std::abs(glm::normalize(direction).y) > 0.99f ? glm::vec3(0.0f, 0.0f, 1.0f)
			: glm::vec3(0.0f, 1.0f, 0.0f));
		SpotLightComponent& light = spot.AddComponent<SpotLightComponent>();
		light.Intensity = intensity;
		light.Range = range;
		light.InnerConeAngle = outerAngle * 0.8f;
		light.OuterConeAngle = outerAngle;
		light.CastShadows = true;
		return spot;
	}

	// A renderer that draws every view of every shadowed light at once (no fades), as captures do.
	SceneRendererSpecification AtOnceSpecification(GPUDrivenMode mode)
	{
		SceneRendererSpecification specification = LocalShadowSpecification(mode);
		specification.SpreadLightingUpdates = false;
		return specification;
	}

	// A light's CastShadows and Intensity, whichever kind it is.
	void SetLight(Entity light, std::optional<bool> castShadows, std::optional<float> intensity)
	{
		if (light.HasComponent<PointLightComponent>())
		{
			PointLightComponent& point = light.GetComponent<PointLightComponent>();
			point.CastShadows = castShadows.value_or(point.CastShadows);
			point.Intensity = intensity.value_or(point.Intensity);
			light.MarkModified<PointLightComponent>();
			return;
		}
		if (light.HasComponent<RectLightComponent>())
		{
			RectLightComponent& rect = light.GetComponent<RectLightComponent>();
			rect.CastShadows = castShadows.value_or(rect.CastShadows);
			rect.Intensity = intensity.value_or(rect.Intensity);
			light.MarkModified<RectLightComponent>();
			return;
		}
		SpotLightComponent& spot = light.GetComponent<SpotLightComponent>();
		spot.CastShadows = castShadows.value_or(spot.CastShadows);
		spot.Intensity = intensity.value_or(spot.Intensity);
		light.MarkModified<SpotLightComponent>();
	}

	float ReadRed(const ReadbackImage& image, size_t pixel)
	{
		uint16_t value = 0;
		std::memcpy(&value, image.Pixels.data() + pixel * image.BytesPerPixel, sizeof(value));
		return glm::unpackHalf1x16(value);
	}

	// Frames 1/30 s apart, whatever the machine's clock says: a shadow's fade then takes its c_LocalShadowFadeFrames frames.
	ReadbackImage RenderHDR(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera)
	{
		constexpr float c_FrameSeconds = 1.0f / 30.0f;
		static_assert(c_FrameSeconds >= SceneRenderer::c_LocalShadowFadeSeconds / static_cast<float>(SceneRenderer::c_LocalShadowFadeFrames));
		SceneRenderOptions options;
		options.AdaptationSeconds = c_FrameSeconds;
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
		REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
		return image;
	}

	// How much of a light reaches each pixel's surface (1 lit, 0 in full shadow; -1 where the light adds less than `least`, by
	// default a fiftieth, of the most it adds anywhere), from the HDR images (red) of the scene as it is, with the light's
	// shadows off and without the light: the scene's lighting is linear in the light's.
	struct LightFraction
	{
		uint32_t Width = 0;
		uint32_t Height = 0;
		std::vector<float> Fraction;

		float At(const glm::uvec2& pixel) const
		{
			REQUIRE(pixel.x < Width);
			REQUIRE(pixel.y < Height);
			return Fraction[static_cast<size_t>(pixel.y) * Width + pixel.x];
		}
	};

	float GetIntensity(Entity light)
	{
		if (light.HasComponent<PointLightComponent>())
			return light.GetComponent<PointLightComponent>().Intensity;
		if (light.HasComponent<RectLightComponent>())
			return light.GetComponent<RectLightComponent>().Intensity;
		return light.GetComponent<SpotLightComponent>().Intensity;
	}

	LightFraction RenderLightFraction(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, Entity light, float least = 0.02f)
	{
		const ReadbackImage shadowed = RenderHDR(renderer, scene, camera);
		SetLight(light, false, std::nullopt);
		const ReadbackImage lit = RenderHDR(renderer, scene, camera);
		const float intensity = GetIntensity(light);
		SetLight(light, std::nullopt, 0.0f);
		const ReadbackImage dark = RenderHDR(renderer, scene, camera);
		SetLight(light, true, intensity);
		LightFraction result;
		result.Width = shadowed.Width;
		result.Height = shadowed.Height;
		result.Fraction.resize(static_cast<size_t>(shadowed.Width) * shadowed.Height);
		float strongest = 0.0f;
		for (size_t pixel = 0; pixel < result.Fraction.size(); pixel++)
			strongest = std::max(strongest, ReadRed(lit, pixel) - ReadRed(dark, pixel));
		for (size_t pixel = 0; pixel < result.Fraction.size(); pixel++)
		{
			const float direct = ReadRed(lit, pixel) - ReadRed(dark, pixel);
			result.Fraction[pixel] = direct > strongest * least ? (ReadRed(shadowed, pixel) - ReadRed(dark, pixel)) / direct : -1.0f;
		}
		return result;
	}

	// A box from `min` to `max` (a scaled cube).
	Entity AddBox(Scene& scene, AssetHandle material, const glm::vec3& min, const glm::vec3& max, const std::string& name)
	{
		Entity box = AddMesh(scene, BuiltinAssets::CubeMesh, material, (min + max) * 0.5f, name);
		box.GetComponent<TransformComponent>().Scale = max - min;
		return box;
	}

	AssetHandle MatteMaterial(SceneTestAssets& assets)
	{
		MaterialProperties matte;
		matte.BaseColor = glm::vec4(0.8f, 0.8f, 0.8f, 1.0f);
		matte.Roughness = 1.0f;
		return assets.AddMaterial(matte);
	}

	void Move(Entity entity, const glm::vec3& translation)
	{
		entity.GetComponent<TransformComponent>().Translation = translation;
		entity.MarkModified<TransformComponent>();
	}

	// Texels of a depth atlas holding something nearer than the far plane (reversed-Z: above 0).
	uint32_t CountDrawnTexels(nvrhi::ITexture* atlas)
	{
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(atlas, image));
		REQUIRE(image.BytesPerPixel == sizeof(float));
		uint32_t drawn = 0;
		for (size_t offset = 0; offset < image.Pixels.size(); offset += sizeof(float))
		{
			float depth = 0.0f;
			std::memcpy(&depth, image.Pixels.data() + offset, sizeof(depth));
			drawn += depth > 0.0f ? 1u : 0u;
		}
		return drawn;
	}

	// Two lamps far apart over a floor, each with a cube beside it along +X (in that face only) and one below it.
	struct TwoLampScene
	{
		Scene SceneData;
		Entity LampA;
		Entity LampB;
		Entity CubeA; // In lamp A's +X face

		TwoLampScene()
		{
			AddNeutralPostProcess(SceneData);
			AddMesh(SceneData, BuiltinAssets::PlaneMesh, UUID::Null(), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(60.0f);
			LampA = AddShadowedPointLight(SceneData, glm::vec3(-10.0f, 3.0f, 0.0f), 20.0f, 6.0f);
			LampB = AddShadowedPointLight(SceneData, glm::vec3(10.0f, 3.0f, 0.0f), 20.0f, 6.0f);
			CubeA = AddMesh(SceneData, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(-8.0f, 3.0f, 0.0f), "CubeA");
			CubeA.GetComponent<TransformComponent>().Scale = glm::vec3(0.4f);
			AddMesh(SceneData, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(10.0f, 1.0f, 0.0f), "CubeB").GetComponent<TransformComponent>().Scale = glm::vec3(0.5f);
		}
	};

	SceneCamera OverviewCamera()
	{
		return LookAt(glm::vec3(0.0f, 14.0f, 14.0f), glm::vec3(0.0f));
	}

}

TEST_SUITE("GPU.SceneRenderer.LocalShadows")
{
	TEST_CASE("Lights without CastShadows allocate no atlas and draw no view; with it a point light draws six views")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			TwoLampScene twoLamps;
			Scene& scene = twoLamps.SceneData;
			for (Entity lamp : { twoLamps.LampA, twoLamps.LampB })
			{
				lamp.GetComponent<PointLightComponent>().CastShadows = false;
				lamp.MarkModified<PointLightComponent>();
			}
			SceneRenderer renderer(LocalShadowSpecification(mode));
			renderer.SetViewportSize(c_Size, c_Size);
			const SceneCamera camera = OverviewCamera();
			REQUIRE(renderer.Render(scene, camera));
			const DrawnCounts without = GetDrawnCounts(renderer);
			CHECK(renderer.GetLocalShadowAtlas() == nullptr);
			CHECK(renderer.GetStats().LocalShadowLights == 0);
			CHECK(renderer.GetStats().LocalShadowViewsDrawn == 0);
			CHECK(renderer.GetStats().LocalShadowViewsPending == 0);

			// A renderer that never saw shadowed local lights draws the same.
			SceneRenderer fresh(LocalShadowSpecification(mode));
			fresh.SetViewportSize(c_Size, c_Size);
			REQUIRE(fresh.Render(scene, camera));
			const DrawnCounts freshCounts = GetDrawnCounts(fresh);
			CHECK(freshCounts.Instances == without.Instances);
			CHECK(freshCounts.Draws == without.Draws);
			CHECK(freshCounts.ShadowCasters == without.ShadowCasters);
			CHECK(fresh.GetStats().DrawCommands == renderer.GetStats().DrawCommands);

			twoLamps.LampA.GetComponent<PointLightComponent>().CastShadows = true;
			twoLamps.LampA.MarkModified<PointLightComponent>();
			REQUIRE(renderer.Render(scene, camera));
			REQUIRE(renderer.GetLocalShadowAtlas() != nullptr);
			CHECK(renderer.GetLocalShadowAtlas()->getDesc().width == 4096);
			CHECK(renderer.GetStats().LocalShadowLights == 1);
			CHECK(renderer.GetStats().LocalShadowViewsDrawn == 6);
			CHECK(renderer.GetStats().LocalShadowViewsPending == 0);
			const uint32_t drawn = CountDrawnTexels(renderer.GetLocalShadowAtlas());
			CHECK(drawn > 0);

			// Without casters the views hold nothing; with shadows off again the atlas stays (with the targets) but draws nothing.
			twoLamps.CubeA.GetComponent<MeshRendererComponent>().CastShadows = false;
			twoLamps.CubeA.MarkModified<MeshRendererComponent>();
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().LocalShadowViewsDrawn >= 1);
			CHECK(CountDrawnTexels(renderer.GetLocalShadowAtlas()) < drawn);
			twoLamps.LampA.GetComponent<PointLightComponent>().CastShadows = false;
			twoLamps.LampA.MarkModified<PointLightComponent>();
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().LocalShadowLights == 0);
			CHECK(renderer.GetStats().LocalShadowViewsDrawn == 0);
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A still scene draws no view once settled; a moving caster draws only the views it reaches, a moved light only its own")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			TwoLampScene twoLamps;
			Scene& scene = twoLamps.SceneData;
			SceneRenderer renderer(LocalShadowSpecification(mode));
			renderer.SetViewportSize(c_Size, c_Size);
			const SceneCamera camera = OverviewCamera();
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().LocalShadowLights == 2);
			CHECK(renderer.GetStats().LocalShadowViewsDrawn == 12);
			CHECK(renderer.GetStats().LocalShadowViewsPending == 0);
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().LocalShadowViewsDrawn == 0);
			// The camera is not part of what the views show.
			REQUIRE(renderer.Render(scene, LookAt(glm::vec3(3.0f, 12.0f, 15.0f), glm::vec3(1.0f, 0.0f, 0.0f))));
			CHECK(renderer.GetStats().LocalShadowViewsDrawn == 0);

			// The cube beside lamp A, within its +X face, moves: that face alone, in each frame it moves.
			for (uint32_t step = 1; step <= 3; step++)
			{
				Move(twoLamps.CubeA, glm::vec3(-8.0f, 3.0f, 0.05f * static_cast<float>(step)));
				REQUIRE(renderer.Render(scene, camera));
				CHECK(renderer.GetStats().LocalShadowViewsDrawn == 1);
			}
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().LocalShadowViewsDrawn == 0);

			// Lamp B moves: its six views, none of lamp A's.
			Move(twoLamps.LampB, glm::vec3(10.5f, 3.0f, 0.0f));
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().LocalShadowViewsDrawn == 6);
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().LocalShadowViewsDrawn == 0);
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A caster's change redraws the views it reaches where its lamp moved to, and beside a caster destroyed in the same frame")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			TwoLampScene twoLamps;
			Scene& scene = twoLamps.SceneData;
			// Cubes below and above lamp A (each in one face, like the cube beside it), and one on the ground lamp B moves to.
			Entity below = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(-10.0f, 1.0f, 0.0f), "Below");
			below.GetComponent<TransformComponent>().Scale = glm::vec3(0.5f);
			Entity above = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(-10.0f, 5.0f, 0.0f), "Above");
			above.GetComponent<TransformComponent>().Scale = glm::vec3(0.5f);
			Entity distant = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(26.0f, 1.0f, 0.0f), "Distant");
			distant.GetComponent<TransformComponent>().Scale = glm::vec3(0.5f);
			SceneRenderer renderer(LocalShadowSpecification(mode));
			renderer.SetViewportSize(c_Size, c_Size);
			// Both lamps are in view wherever lamp B stands.
			const SceneCamera camera = LookAt(glm::vec3(8.0f, 40.0f, 30.0f), glm::vec3(8.0f, 0.0f, 0.0f));
			const auto settle = [&]()
			{
				for (uint32_t frame = 0; frame < 16; frame++)
				{
					REQUIRE(renderer.Render(scene, camera));
					if (renderer.GetStats().LocalShadowViewsDrawn == 0 && renderer.GetStats().LocalShadowViewsPending == 0)
						return true;
				}
				return false;
			};
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().LocalShadowLights == 2);
			REQUIRE(settle());

			// A change while the lamps stand where their views were drawn: what finds a change's lamps is made for these places.
			Move(twoLamps.CubeA, glm::vec3(-8.0f, 3.0f, 0.05f));
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().LocalShadowViewsDrawn == 1);
			REQUIRE(settle());

			// Lamp B moves more than two ranges away, which changes no proxy. The cube below its new place then moves: the view
			// below lamp B is drawn, which a search among the lamps' old places would miss.
			Move(twoLamps.LampB, glm::vec3(26.0f, 3.0f, 0.0f));
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().LocalShadowViewsDrawn >= 6);
			REQUIRE(settle());
			Move(distant, glm::vec3(26.0f, 1.0f, 0.05f));
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().LocalShadowViewsDrawn == 1);
			REQUIRE(settle());

			// In one frame a caster is destroyed and a neighbour in another face of the lamp moves, then two neighbours are
			// destroyed: both faces are drawn each time, whichever change is seen first (a destroyed proxy has no bounds to
			// look lamps up with, and the lamps found for the change before it are not the next change's).
			scene.DestroyEntity(below);
			Move(twoLamps.CubeA, glm::vec3(-8.0f, 3.0f, 0.1f));
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().LocalShadowViewsDrawn == 2);
			REQUIRE(settle());
			scene.DestroyEntity(above);
			scene.DestroyEntity(twoLamps.CubeA);
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().LocalShadowViewsDrawn == 2);
			REQUIRE(settle());
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The redraw budget holds while lighting updates are spread; without it, or without the cache, every view is drawn in the frame")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::PlaneMesh, UUID::Null(), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(60.0f);
		for (int lamp = 0; lamp < 3; lamp++)
		{
			const float x = static_cast<float>(lamp - 1) * 8.0f;
			AddShadowedPointLight(scene, glm::vec3(x, 3.0f, 0.0f), 20.0f, 6.0f);
			AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(x, 1.0f, 0.0f), "Cube").GetComponent<TransformComponent>().Scale = glm::vec3(0.5f);
		}
		const SceneCamera camera = OverviewCamera();

		SceneRenderer spread(LocalShadowSpecification(GPUDrivenMode::Off));
		spread.SetViewportSize(c_Size, c_Size);
		REQUIRE(spread.Render(scene, camera));
		CHECK(spread.GetStats().LocalShadowLights == 3);
		CHECK(spread.GetStats().LocalShadowViewsDrawn == 12);
		CHECK(spread.GetStats().LocalShadowViewsPending == 6);
		REQUIRE(spread.Render(scene, camera));
		CHECK(spread.GetStats().LocalShadowViewsDrawn == 6);
		CHECK(spread.GetStats().LocalShadowViewsPending == 0);
		REQUIRE(spread.Render(scene, camera));
		CHECK(spread.GetStats().LocalShadowViewsDrawn == 0);

		SceneRendererSpecification atOnce = LocalShadowSpecification(GPUDrivenMode::Off);
		atOnce.SpreadLightingUpdates = false;
		SceneRenderer single(atOnce);
		single.SetViewportSize(c_Size, c_Size);
		REQUIRE(single.Render(scene, camera));
		CHECK(single.GetStats().LocalShadowViewsDrawn == 18);
		CHECK(single.GetStats().LocalShadowViewsPending == 0);
		REQUIRE(single.Render(scene, camera));
		CHECK(single.GetStats().LocalShadowViewsDrawn == 0);

		SceneRendererSpecification uncached = LocalShadowSpecification(GPUDrivenMode::Off);
		uncached.CacheLocalShadows = false;
		SceneRenderer measured(uncached);
		measured.SetViewportSize(c_Size, c_Size);
		for (uint32_t frame = 0; frame < 2; frame++)
		{
			REQUIRE(measured.Render(scene, camera));
			CHECK(measured.GetStats().LocalShadowViewsDrawn == 18);
			CHECK(measured.GetStats().LocalShadowViewsPending == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("At most MaxShadowedLocalLights lights have shadows, and a 2048 atlas fits sixteen point lights")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::PlaneMesh, UUID::Null(), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(80.0f);
		for (int lamp = 0; lamp < 16; lamp++)
		{
			const glm::vec3 position(static_cast<float>(lamp % 4) * 6.0f - 9.0f, 2.5f, static_cast<float>(lamp / 4) * 6.0f - 9.0f);
			AddShadowedPointLight(scene, position, 20.0f, 5.0f);
			AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), position - glm::vec3(0.0f, 1.5f, 0.0f), "Cube").GetComponent<TransformComponent>().Scale = glm::vec3(0.5f);
		}
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 30.0f, 22.0f), glm::vec3(0.0f));

		SceneRendererSpecification fewer = LocalShadowSpecification(GPUDrivenMode::Off);
		fewer.Quality.MaxShadowedLocalLights = 3;
		SceneRenderer limited(fewer);
		limited.SetViewportSize(c_Size, c_Size);
		REQUIRE(limited.Render(scene, camera));
		CHECK(limited.GetStats().LocalShadowLights == 3);

		SceneRendererSpecification small = LocalShadowSpecification(GPUDrivenMode::Off);
		small.Quality.LocalShadowAtlasSize = 2048;
		small.SpreadLightingUpdates = false;
		SceneRenderer renderer(small);
		renderer.SetViewportSize(c_Size, c_Size);
		REQUIRE(renderer.Render(scene, camera));
		REQUIRE(renderer.GetLocalShadowAtlas() != nullptr);
		CHECK(renderer.GetLocalShadowAtlas()->getDesc().width == 2048);
		CHECK(renderer.GetStats().LocalShadowLights == 16);
		CHECK(renderer.GetStats().LocalShadowViewsDrawn == 96);
		CHECK(renderer.GetStats().LocalShadowViewsPending == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

TEST_SUITE("GPU.SceneRenderer.LocalShadows")
{
	TEST_CASE("A point light shadows casters in all six directions, with no seam where its views meet")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			Scene scene;
			AddNeutralPostProcess(scene);
			const AssetHandle matte = MatteMaterial(assets);
			// A room of six walls 5 m from the light, a cube 2 m from it along each axis.
			const glm::vec3 axes[] = { glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(-1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f),
				glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f, 0.0f, -1.0f) };
			for (const glm::vec3& axis : axes)
			{
				const glm::vec3 extent = glm::vec3(6.0f) - glm::abs(axis) * 5.9f;
				AddBox(scene, matte, axis * 5.1f - extent, axis * 5.1f + extent, "Wall");
				AddBox(scene, matte, axis * 2.0f - glm::vec3(0.3f), axis * 2.0f + glm::vec3(0.3f), "Caster");
			}
			Entity lamp = AddShadowedPointLight(scene, glm::vec3(0.0f), 60.0f, 12.0f);
			SceneRenderer renderer(AtOnceSpecification(mode));
			renderer.SetViewportSize(c_Size, c_Size);
			for (size_t index = 0; index < std::size(axes); index++)
			{
				CAPTURE(index);
				const glm::vec3 axis = axes[index];
				const glm::vec3 side = std::abs(axis.y) > 0.5f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
				const SceneCamera camera = LookAt(axis * 1.0f + side * 2.5f, axis * 5.0f);
				const LightFraction fraction = RenderLightFraction(renderer, scene, camera, lamp);
				// Behind the cube, its shadow; beside it, light.
				CHECK(fraction.At(ProjectToPixel(camera, axis * 5.0f, c_Size)) < 0.2f);
				const float beside = fraction.At(ProjectToPixel(camera, axis * 5.0f - side * 2.0f, c_Size));
				CHECK(beside > 0.8f);
			}
			REQUIRE(renderer.Render(scene, LookAt(glm::vec3(0.0f, 1.0f, 1.0f), glm::vec3(0.0f))));
			CHECK(renderer.GetStats().LocalShadowLights == 1);

			// A table 2.5 m below the light, and a plate above it across where the light's -Y view meets its +X view: the plate's
			// shadow crosses that line (x = 2.5 on the table) without a lit seam.
			AddBox(scene, matte, glm::vec3(-4.8f, -2.7f, -4.8f), glm::vec3(4.8f, -2.5f, 4.8f), "Table");
			AddBox(scene, matte, glm::vec3(1.2f, -1.55f, -0.6f), glm::vec3(2.2f, -1.45f, 0.6f), "Plate");
			const SceneCamera tableCamera = LookAt(glm::vec3(2.8f, -0.5f, 2.5f), glm::vec3(2.8f, -2.5f, 0.0f));
			const LightFraction table = RenderLightFraction(renderer, scene, tableCamera, lamp);
			for (float x = 2.2f; x <= 3.41f; x += 0.1f)
			{
				CAPTURE(x);
				CHECK(table.At(ProjectToPixel(tableCamera, glm::vec3(x, -2.5f, 0.0f), c_Size)) < 0.25f);
			}
			CHECK(table.At(ProjectToPixel(tableCamera, glm::vec3(2.8f, -2.5f, -1.8f), c_Size)) > 0.8f);
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A shadowed light of a range below the views' least near plane still casts its shadow")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		// A millimeter-sized scene: a lamp reaching 4 mm (below the registered least range, as code may set it), a floor 3 mm
		// below it and a cube 2.5 mm below it. Its views' near plane stays below the range (half of it here).
		Scene scene;
		AddNeutralPostProcess(scene);
		const AssetHandle matte = MatteMaterial(assets);
		AddBox(scene, matte, glm::vec3(-0.01f, -0.004f, -0.01f), glm::vec3(0.01f, -0.003f, 0.01f), "Floor");
		AddBox(scene, matte, glm::vec3(-0.0002f, -0.0027f, -0.0002f), glm::vec3(0.0002f, -0.0023f, 0.0002f), "Caster");
		Entity lamp = AddShadowedPointLight(scene, glm::vec3(0.0f), 0.001f, 0.004f);
		SceneCamera camera = LookAt(glm::vec3(0.0f, 0.001f, 0.006f), glm::vec3(0.0f, -0.003f, 0.0f));
		camera.Projection = Math::PerspectiveReverseZ(glm::radians(60.0f), 1.0f, 0.0001f, 1.0f);
		camera.Near = 0.0001f;
		camera.Far = 1.0f;
		SceneRenderer renderer(AtOnceSpecification(GPUDrivenMode::Off));
		renderer.SetViewportSize(c_Size, c_Size);
		const LightFraction fraction = RenderLightFraction(renderer, scene, camera, lamp);
		CHECK(fraction.At(ProjectToPixel(camera, glm::vec3(0.0f, -0.003f, 0.0f), c_Size)) < 0.3f);
		CHECK(fraction.At(ProjectToPixel(camera, glm::vec3(0.0015f, -0.003f, 0.0f), c_Size)) > 0.8f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A spot light's shadow lies where the light's projection puts it, and surfaces at grazing angles show no acne")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			Scene scene;
			AddNeutralPostProcess(scene);
			const AssetHandle matte = MatteMaterial(assets);
			AddBox(scene, matte, glm::vec3(-20.0f, -1.0f, -20.0f), glm::vec3(20.0f, 0.0f, 20.0f), "Floor");
			Entity spot = AddShadowedSpotLight(scene, glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 80.0f, 10.0f, 40.0f);
			const glm::vec3 casterCenter(1.0f, 2.5f, 0.5f);
			AddBox(scene, matte, casterCenter - glm::vec3(0.2f), casterCenter + glm::vec3(0.2f), "Caster");
			SceneRenderer renderer(AtOnceSpecification(mode));
			renderer.SetViewportSize(c_Size, c_Size);
			const SceneCamera camera = LookAt(glm::vec3(0.0f, 9.0f, 7.0f), glm::vec3(0.0f));
			// The shadow's center: the caster's projected from the light onto the floor, twice as far from the light.
			const glm::vec3 predicted = glm::vec3(0.0f, 5.0f, 0.0f) + (casterCenter - glm::vec3(0.0f, 5.0f, 0.0f)) * 2.0f;
			REQUIRE(predicted.y == doctest::Approx(0.0f));
			const LightFraction fraction = RenderLightFraction(renderer, scene, camera, spot);
			CHECK(fraction.At(ProjectToPixel(camera, predicted, c_Size)) < 0.2f);
			CHECK(fraction.At(ProjectToPixel(camera, -predicted, c_Size)) > 0.9f);
			CHECK(fraction.At(ProjectToPixel(camera, predicted + glm::vec3(0.0f, 0.0f, 1.2f), c_Size)) > 0.9f);

			// Nearly along the floor: every lit pixel stays lit (no self-shadowing of the floor).
			Entity grazing = AddShadowedSpotLight(scene, glm::vec3(-4.0f, 0.5f, 0.0f), glm::normalize(glm::vec3(1.0f, -0.12f, 0.0f)), 200.0f, 16.0f, 35.0f);
			SetLight(spot, false, 0.0f);
			const LightFraction low = RenderLightFraction(renderer, scene, camera, grazing);
			uint32_t litPixels = 0;
			float lowest = 1.0f;
			for (const float value : low.Fraction)
			{
				if (value < 0.0f)
					continue;
				litPixels++;
				lowest = std::min(lowest, value);
			}
			CHECK(litPixels > 200);
			CHECK(lowest > 0.95f);
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Skinned, mirrored and alpha-masked casters shadow point and spot lights")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			Scene scene;
			AddNeutralPostProcess(scene);
			const AssetHandle matte = MatteMaterial(assets);
			AddBox(scene, matte, glm::vec3(-20.0f, -1.0f, -20.0f), glm::vec3(20.0f, 0.0f, 20.0f), "Floor");
			// A spot light straight down over a mirrored box and a posed skinned tube lying along X.
			Entity spot = AddShadowedSpotLight(scene, glm::vec3(0.0f, 6.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 100.0f, 10.0f, 45.0f);
			Entity mirrored = AddBox(scene, matte, glm::vec3(1.6f, 2.8f, -0.4f), glm::vec3(2.4f, 3.2f, 0.4f), "Mirrored");
			mirrored.GetComponent<TransformComponent>().Scale.x = -0.8f;
			TestSkinningPoses poses;
			const AssetHandle tube = assets.Add(CreateSkinnedTube({ .Joints = 3, .RingsPerJoint = 4, .Sides = 12, .JointLength = 0.6f, .Radius = 0.3f }), "Tube");
			Entity arm = AddMesh(scene, tube, matte, glm::vec3(-2.0f, 3.0f, 0.0f), "Arm");
			arm.GetComponent<TransformComponent>().Rotation = glm::vec3(0.0f, 0.0f, glm::radians(-90.0f));
			arm.AddComponent<SkinComponent>().Animator = arm.GetComponent<IDComponent>().ID;
			poses.Poses[arm.GetHandle()] = BentChain(3, 3, 0.6f); // Straight along the tube, through its palette
			poses.Version++;
			REQUIRE(scene.RegisterService<ISkinningPoses>(poses));

			SceneRenderer renderer(AtOnceSpecification(mode));
			renderer.SetViewportSize(c_Size, c_Size);
			const SceneCamera camera = LookAt(glm::vec3(0.0f, 10.0f, 4.0f), glm::vec3(0.0f));
			const LightFraction fraction = RenderLightFraction(renderer, scene, camera, spot);
			// Each shadow twice as far from the light's axis as its caster (half the light's height).
			CHECK(fraction.At(ProjectToPixel(camera, glm::vec3(4.0f, 0.0f, 0.0f), c_Size)) < 0.3f);
			CHECK(fraction.At(ProjectToPixel(camera, glm::vec3(-2.2f, 0.0f, 0.0f), c_Size)) < 0.3f);
			CHECK(fraction.At(ProjectToPixel(camera, glm::vec3(0.0f, 0.0f, -3.0f), c_Size)) > 0.8f);
			CHECK(renderer.GetStats().StalePoses == 0);

			// An alpha-masked quad under a point light: a checker of opaque and clear cells, whose shadow has the same holes.
			scene.UnregisterService<ISkinningPoses>(poses);
			SetLight(spot, false, 0.0f);
			const std::vector<uint8_t> checker = {
				255, 255, 255, 255,   255, 255, 255, 0,
				255, 255, 255, 0,     255, 255, 255, 255
			};
			MaterialProperties maskedProperties;
			maskedProperties.AlphaMode = MaterialAlphaMode::Mask;
			maskedProperties.DoubleSided = true;
			maskedProperties.BaseColorMap = assets.AddTexture(2, 2, checker, TextureFormat::RGBA8SRGB);
			Entity screen = AddMesh(scene, BuiltinAssets::QuadMesh, assets.AddMaterial(maskedProperties), glm::vec3(0.0f, 2.0f, 6.0f), "Screen");
			screen.GetComponent<TransformComponent>().Rotation = glm::vec3(glm::radians(-90.0f), 0.0f, 0.0f);
			screen.GetComponent<TransformComponent>().Scale = glm::vec3(2.0f);
			Entity lamp = AddShadowedPointLight(scene, glm::vec3(0.0f, 4.0f, 6.0f), 60.0f, 10.0f);
			const SceneCamera maskCamera = LookAt(glm::vec3(0.0f, 1.0f, 9.0f), glm::vec3(0.0f, 0.0f, 6.0f));
			const LightFraction masked = RenderLightFraction(renderer, scene, maskCamera, lamp);
			// The quad's cells, 1 m each, cast shadows 2 m across on the floor 4 m below the light.
			CHECK(masked.At(ProjectToPixel(maskCamera, glm::vec3(-1.0f, 0.0f, 5.0f), c_Size)) < 0.3f);
			CHECK(masked.At(ProjectToPixel(maskCamera, glm::vec3(1.0f, 0.0f, 7.0f), c_Size)) < 0.3f);
			CHECK(masked.At(ProjectToPixel(maskCamera, glm::vec3(1.0f, 0.0f, 5.0f), c_Size)) > 0.8f);
			CHECK(masked.At(ProjectToPixel(maskCamera, glm::vec3(-1.0f, 0.0f, 7.0f), c_Size)) > 0.8f);
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The most relevant lights keep their shadows, every one of sixteen in a 2048 atlas, and new shadows fade in")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		const AssetHandle matte = MatteMaterial(assets);
		AddBox(scene, matte, glm::vec3(-30.0f, -1.0f, -30.0f), glm::vec3(30.0f, 0.0f, 30.0f), "Floor");
		std::vector<Entity> lamps;
		std::vector<glm::vec3> shadowCenters;
		for (int index = 0; index < 16; index++)
		{
			const glm::vec3 position(static_cast<float>(index % 4) * 5.0f - 7.5f, 3.0f, static_cast<float>(index / 4) * 5.0f - 7.5f);
			lamps.push_back(AddShadowedPointLight(scene, position, 30.0f, 4.5f));
			// A cube halfway down, offset along X: its shadow twice as far along X on the floor.
			const glm::vec3 caster = position + glm::vec3(0.5f, -1.5f, 0.0f);
			AddBox(scene, matte, caster - glm::vec3(0.2f), caster + glm::vec3(0.2f), "Cube");
			shadowCenters.push_back(position + glm::vec3(1.0f, -3.0f, 0.0f));
		}
		const SceneCamera camera = LookAt(glm::vec3(1.0f, 24.0f, 14.0f), glm::vec3(0.0f));
		const auto renderWithout = [&](SceneRenderer& renderer)
		{
			for (Entity lamp : lamps)
				SetLight(lamp, false, std::nullopt);
			ReadbackImage image = RenderHDR(renderer, scene, camera);
			for (Entity lamp : lamps)
				SetLight(lamp, true, std::nullopt);
			return image;
		};
		const auto red = [&](const ReadbackImage& image, const glm::vec3& point)
		{
			const glm::uvec2 pixel = ProjectToPixel(camera, point, c_Size);
			return ReadRed(image, static_cast<size_t>(pixel.y) * image.Width + pixel.x);
		};

		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			// Sixteen point lights' 96 views in a 2048 atlas: their tiles step down, every light keeps its shadow.
			SceneRendererSpecification small = AtOnceSpecification(mode);
			small.Quality.LocalShadowAtlasSize = 2048;
			SceneRenderer renderer(small);
			renderer.SetViewportSize(c_Size, c_Size);
			const ReadbackImage withShadows = RenderHDR(renderer, scene, camera);
			CHECK(renderer.GetStats().LocalShadowLights == 16);
			const ReadbackImage without = renderWithout(renderer);
			for (size_t index = 0; index < lamps.size(); index++)
			{
				CAPTURE(index);
				CHECK(red(withShadows, shadowCenters[index]) < red(without, shadowCenters[index]) * 0.5f);
			}

			// At most three: the three nearest the camera (the last row's last three).
			SceneRendererSpecification fewer = AtOnceSpecification(mode);
			fewer.Quality.MaxShadowedLocalLights = 3;
			SceneRenderer limited(fewer);
			limited.SetViewportSize(c_Size, c_Size);
			const ReadbackImage limitedImage = RenderHDR(limited, scene, camera);
			CHECK(limited.GetStats().LocalShadowLights == 3);
			uint32_t shadowed = 0;
			for (size_t index = 0; index < lamps.size(); index++)
			{
				const bool hasShadow = red(limitedImage, shadowCenters[index]) < red(without, shadowCenters[index]) * 0.5f;
				shadowed += hasShadow ? 1u : 0u;
				if (index >= 13)
					CHECK(hasShadow);
			}
			CHECK(shadowed == 3);

			// Spread over frames, a light's shadow fades in once its views are drawn.
			SceneRenderer spreading(LocalShadowSpecification(mode));
			spreading.SetViewportSize(c_Size, c_Size);
			const float lit = red(without, shadowCenters[15]);
			const float full = red(withShadows, shadowCenters[15]);
			std::vector<float> values;
			for (uint32_t frame = 0; frame < 12 + SceneRenderer::c_LocalShadowFadeFrames; frame++)
				values.push_back(red(RenderHDR(spreading, scene, camera), shadowCenters[15]));
			CHECK(values.front() > full + (lit - full) * 0.5f);
			CHECK(values.back() == doctest::Approx(full).epsilon(0.02));
			for (size_t frame = 1; frame < values.size(); frame++)
				CHECK(values[frame] <= values[frame - 1] + 1e-3f);

			// Without the cache every view is drawn in every frame, and nothing fades: whole shadows from the first frame.
			SceneRendererSpecification uncachedSpecification = LocalShadowSpecification(mode);
			uncachedSpecification.CacheLocalShadows = false;
			SceneRenderer uncached(uncachedSpecification);
			uncached.SetViewportSize(c_Size, c_Size);
			CHECK(red(RenderHDR(uncached, scene, camera), shadowCenters[15]) == doctest::Approx(full).epsilon(0.02));
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A wide filter keeps an open floor the light grazes lit, with either filter, while a caster on it still shadows")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		// A campfire's lamp 1.2 m over open ground with the widest filter (8 texels): beyond the square its -Y view sees, the
		// side views see the floor at grazing angles, where the depth across the filter's taps changes by far more than the
		// biases. The taps compare with the floor's plane, so the floor stays lit out to the light's range.
		Scene scene;
		AddNeutralPostProcess(scene);
		const AssetHandle matte = MatteMaterial(assets);
		AddBox(scene, matte, glm::vec3(-12.0f, -0.2f, -12.0f), glm::vec3(12.0f, 0.0f, 12.0f), "Ground");
		// A wall 1 m high 2.7 m out along -X: seen from the lamp it covers 4 to 24 degrees below the horizon. A lower one (0.6 m,
		// 12 to 24 degrees) is narrower than what the filter's 8 texels span in the small tiles a 128-pixel image gives the lamp,
		// so its whole shadow was penumbra (0.3-0.45 lit, also at High).
		AddBox(scene, matte, glm::vec3(-3.3f, 0.0f, -1.5f), glm::vec3(-2.7f, 1.0f, 1.5f), "Wall");
		Entity lamp = AddShadowedPointLight(scene, glm::vec3(0.0f, 1.2f, 0.0f), 400.0f, 12.0f);
		PointLightComponent& light = lamp.GetComponent<PointLightComponent>();
		light.ShadowFilterRadius = PointLightComponent::c_MaxShadowFilterRadius;
		light.ShadowNormalBias = 1.5f;
		light.SourceRadius = 0.25f;
		lamp.MarkModified<PointLightComponent>();
		// A spot light at the same height aimed 60 degrees off straight down along +X, as wide a filter: its one view sees the
		// floor ever more grazing out along +X.
		Entity spot = AddShadowedSpotLight(scene, glm::vec3(0.0f, 1.2f, 0.0f), glm::normalize(glm::vec3(0.866f, -0.5f, 0.0f)), 400.0f, 12.0f, 50.0f);
		SpotLightComponent& spotLight = spot.GetComponent<SpotLightComponent>();
		spotLight.ShadowFilterRadius = PointLightComponent::c_MaxShadowFilterRadius;
		spotLight.ShadowNormalBias = 1.5f;
		spotLight.SourceRadius = 0.25f;
		spotLight.Intensity = 0.0f;
		spot.MarkModified<SpotLightComponent>();
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 9.0f, 7.0f), glm::vec3(0.0f));
		// Lit where the light reaches more than 0.5% of the most it adds anywhere: the floor 5 m out gets 1.3% of what it gets
		// right under the lamp (1.2 / 5.14^3 against 1 / 1.2^2), the wall's shadow at 4.5 m 1.7% and at 5 m 1.3%.
		constexpr float c_Least = 0.005f;
		for (const LocalShadowFilter filter : { LocalShadowFilter::Fixed, LocalShadowFilter::LightSize })
		{
			CAPTURE(static_cast<int>(filter));
			SceneRendererSpecification specification = AtOnceSpecification(GPUDrivenMode::Off);
			specification.Quality.LocalShadowSoftness = filter;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			const LightFraction ground = RenderLightFraction(renderer, scene, camera, lamp, c_Least);
			// Out along +X, +Z and -Z (no caster there) from inside the -Y view's square (1.2 m) to 5 m: lit.
			uint32_t checked = 0;
			for (float distance = 0.5f; distance <= 5.0f; distance += 0.25f)
			{
				CAPTURE(distance);
				for (const glm::vec3 direction : { glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f, 0.0f, -1.0f) })
				{
					CAPTURE(direction);
					const float fraction = ground.At(ProjectToPixel(camera, direction * distance, c_Size));
					REQUIRE(fraction >= 0.0f);
					CHECK(fraction > 0.9f);
					checked++;
				}
			}
			CHECK(checked == 19 * 3);
			// The wall's shadow behind it (-X: from 3.3 m out to the image's edge) is still dark: at most 3 of the fixed filter's
			// 16 taps (and as much of the soft one) reach the wall's foot, where its back face is hardly nearer the light than
			// the ground behind it (measured 0.13-0.19 lit fixed, 0.09-0.11 soft from 4 to 5 m; 1 without shadows).
			for (const float x : { -4.5f, -5.0f })
			{
				CAPTURE(x);
				const float fraction = ground.At(ProjectToPixel(camera, glm::vec3(x, 0.0f, 0.0f), c_Size));
				REQUIRE(fraction >= 0.0f);
				CHECK(fraction < 0.25f);
			}

			// The spot light alone: the floor it grazes along +X stays lit too.
			SetLight(lamp, std::nullopt, 0.0f);
			SetLight(spot, std::nullopt, 400.0f);
			const LightFraction spotGround = RenderLightFraction(renderer, scene, camera, spot, c_Least);
			for (float distance = 0.75f; distance <= 5.0f; distance += 0.25f)
			{
				CAPTURE(distance);
				const float fraction = spotGround.At(ProjectToPixel(camera, glm::vec3(distance, 0.0f, 0.0f), c_Size));
				REQUIRE(fraction >= 0.0f);
				CHECK(fraction > 0.9f);
			}
			SetLight(spot, std::nullopt, 0.0f);
			SetLight(lamp, std::nullopt, 400.0f);
		}
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A point light's views meet without a seam also where its normal bias reaches beyond its filter")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		// The six-directions case's table and plate, whose shadow crosses where the light's -Y view meets its +X view, under the
		// largest normal bias and a sharp filter: the lookups of the table's points beside that line move up to the bias's texels
		// toward the other view.
		Scene scene;
		AddNeutralPostProcess(scene);
		const AssetHandle matte = MatteMaterial(assets);
		AddBox(scene, matte, glm::vec3(-4.8f, -2.7f, -4.8f), glm::vec3(4.8f, -2.5f, 4.8f), "Table");
		AddBox(scene, matte, glm::vec3(1.2f, -1.55f, -0.6f), glm::vec3(2.2f, -1.45f, 0.6f), "Plate");
		Entity lamp = AddShadowedPointLight(scene, glm::vec3(0.0f), 60.0f, 12.0f);
		PointLightComponent& light = lamp.GetComponent<PointLightComponent>();
		light.ShadowNormalBias = 10.0f;
		light.ShadowFilterRadius = 0.0f;
		lamp.MarkModified<PointLightComponent>();
		SceneRenderer renderer(AtOnceSpecification(GPUDrivenMode::Off));
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(2.8f, -0.5f, 2.5f), glm::vec3(2.8f, -2.5f, 0.0f));
		const LightFraction table = RenderLightFraction(renderer, scene, camera, lamp);
		for (float x = 2.25f; x <= 3.3f; x += 0.025f)
		{
			CAPTURE(x);
			CHECK(table.At(ProjectToPixel(camera, glm::vec3(x, -2.5f, 0.0f), c_Size)) < 0.25f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A renderer that drew a scene with more light records shadows only the shadowed lights of the next one")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// The GPU's light culling names the lights' shadow slots from the renderer's table of light records.
		if (!Renderer::GetGraphicsDevice().GetInfo().SupportsDrawIndirectFirstInstance)
			return;
		SceneTestAssets assets;
		const AssetHandle matte = MatteMaterial(assets);
		// Eight lamps in one place over a caster (eight light records, in whatever order), `shadowed` of them casting shadows.
		const auto addLamps = [&](Scene& scene, int lamps, int shadowed)
		{
			AddNeutralPostProcess(scene);
			AddBox(scene, matte, glm::vec3(-10.0f, -1.0f, -10.0f), glm::vec3(10.0f, 0.0f, 10.0f), "Floor");
			AddBox(scene, matte, glm::vec3(-0.3f, 1.2f, -0.3f), glm::vec3(0.3f, 1.8f, 0.3f), "Caster");
			for (int index = 0; index < lamps; index++)
				AddPointLight(scene, glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(1.0f), 5.0f, 8.0f).GetComponent<PointLightComponent>().CastShadows = index < shadowed;
		};
		// Every lamp casting shadows; then a scene of one lamp (fewer records); then one lamp of eight casting shadows.
		Scene many;
		addLamps(many, 8, 8);
		Scene one;
		addLamps(one, 1, 0);
		Scene other;
		addLamps(other, 8, 1);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 7.0f, 6.0f), glm::vec3(0.0f));

		SceneRenderer reused(AtOnceSpecification(GPUDrivenMode::Auto));
		reused.SetViewportSize(c_Size, c_Size);
		REQUIRE(reused.Render(many, camera));
		CHECK(reused.GetStats().LocalShadowLights == 8);
		REQUIRE(reused.Render(one, camera));
		const ReadbackImage after = RenderHDR(reused, other, camera);
		CHECK(reused.GetStats().LocalShadowLights == 1);
		SceneRenderer fresh(AtOnceSpecification(GPUDrivenMode::Auto));
		fresh.SetViewportSize(c_Size, c_Size);
		const ReadbackImage expected = RenderHDR(fresh, other, camera);
		// In the caster's shadow the unshadowed lamps' light, as a renderer that drew nothing before shows it.
		const glm::uvec2 pixel = ProjectToPixel(camera, glm::vec3(0.0f), c_Size);
		const size_t index = static_cast<size_t>(pixel.y) * c_Size + pixel.x;
		CHECK(ReadRed(expected, index) > 0.01f);
		CHECK(ReadRed(after, index) == doctest::Approx(ReadRed(expected, index)).epsilon(0.02));
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A shadowed light whose record lies past the scene's light count keeps its shadow")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle matte = MatteMaterial(assets);
		// Three lamps made before the shadowed one and destroyed: its record (the fourth) lies past the count (one), and the
		// CPU path's table of shadow slots by record must still reach it. The same lamp alone is the reference.
		const auto makeScene = [&](Scene& scene, bool holes)
		{
			AddNeutralPostProcess(scene);
			AddBox(scene, matte, glm::vec3(-10.0f, -1.0f, -10.0f), glm::vec3(10.0f, 0.0f, 10.0f), "Floor");
			AddBox(scene, matte, glm::vec3(-0.3f, 1.2f, -0.3f), glm::vec3(0.3f, 1.8f, 0.3f), "Caster");
			std::vector<Entity> before;
			if (holes)
			{
				for (int index = 0; index < 3; index++)
					before.push_back(AddPointLight(scene, glm::vec3(4.0f, 3.0f, 0.0f), glm::vec3(1.0f), 0.0f, 1.0f));
				RenderScene::Get(scene).Sync(nullptr);
			}
			AddShadowedPointLight(scene, glm::vec3(0.0f, 3.0f, 0.0f), 200.0f, 8.0f);
			RenderScene::Get(scene).Sync(nullptr);
			for (Entity lamp : before)
				scene.DestroyEntity(lamp);
		};
		Scene holed;
		makeScene(holed, true);
		Scene alone;
		makeScene(alone, false);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 7.0f, 6.0f), glm::vec3(0.0f));
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			SceneRenderer renderer(AtOnceSpecification(mode));
			renderer.SetViewportSize(c_Size, c_Size);
			const ReadbackImage image = RenderHDR(renderer, holed, camera);
			const RenderLights& lights = RenderScene::Get(holed).GetLights();
			CHECK(lights.GetCount() == 1);
			CHECK(lights.GetCapacity() == 4);
			CHECK(renderer.GetStats().LocalShadowLights == 1);
			SceneRenderer reference(AtOnceSpecification(mode));
			reference.SetViewportSize(c_Size, c_Size);
			const ReadbackImage expected = RenderHDR(reference, alone, camera);
			// Under the caster: the shadow, as the lamp alone casts it; beside it: the lamp's light.
			const glm::uvec2 shadow = ProjectToPixel(camera, glm::vec3(0.0f), c_Size);
			const glm::uvec2 lit = ProjectToPixel(camera, glm::vec3(2.0f, 0.0f, 0.0f), c_Size);
			const size_t shadowIndex = static_cast<size_t>(shadow.y) * c_Size + shadow.x;
			const size_t litIndex = static_cast<size_t>(lit.y) * c_Size + lit.x;
			CHECK(ReadRed(expected, litIndex) > 0.01f);
			CHECK(ReadRed(expected, shadowIndex) < 0.1f * ReadRed(expected, litIndex));
			CHECK(ReadRed(image, shadowIndex) == doctest::Approx(ReadRed(expected, shadowIndex)).epsilon(0.02));
			CHECK(ReadRed(image, litIndex) == doctest::Approx(ReadRed(expected, litIndex)).epsilon(0.02));
		}
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A transient light shades and shadows as a point light component does, keeps its shadow slot by its key and goes with its source")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle matte = MatteMaterial(assets);
		const auto makeScene = [&](Scene& scene)
		{
			AddNeutralPostProcess(scene);
			AddBox(scene, matte, glm::vec3(-10.0f, -1.0f, -10.0f), glm::vec3(10.0f, 0.0f, 10.0f), "Floor");
			AddBox(scene, matte, glm::vec3(-0.3f, 1.2f, -0.3f), glm::vec3(0.3f, 1.8f, 0.3f), "Caster");
		};
		// The reference: a component lamp; the same lamp as a transient light of a source of this test's.
		Scene component;
		makeScene(component);
		Entity lamp = AddShadowedPointLight(component, glm::vec3(0.0f, 3.0f, 0.0f), 200.0f, 8.0f);
		const PointLightComponent& settings = lamp.GetComponent<PointLightComponent>();
		Scene transient;
		makeScene(transient);
		TransientLight light;
		light.Key = 0x1234;
		light.Position = glm::vec3(0.0f, 3.0f, 0.0f);
		light.Color = settings.Color;
		light.Intensity = settings.Intensity;
		light.Range = settings.Range;
		light.SourceRadius = settings.SourceRadius;
		light.CastShadows = true;
		light.ShadowBias = settings.ShadowBias;
		light.ShadowNormalBias = settings.ShadowNormalBias;
		light.ShadowFilterRadius = settings.ShadowFilterRadius;
		const Scene* lit = &transient;
		ScopedTransientLightSource source("Tests.LocalShadows", [&](const Scene& scene, std::vector<TransientLight>& outLights)
		{
			if (&scene == lit)
				outLights.push_back(light);
		});
		REQUIRE(source.IsRegistered());
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 7.0f, 6.0f), glm::vec3(0.0f));
		const glm::uvec2 shadow = ProjectToPixel(camera, glm::vec3(0.0f), c_Size);
		const glm::uvec2 beside = ProjectToPixel(camera, glm::vec3(2.0f, 0.0f, 0.0f), c_Size);
		const size_t shadowIndex = static_cast<size_t>(shadow.y) * c_Size + shadow.x;
		const size_t besideIndex = static_cast<size_t>(beside.y) * c_Size + beside.x;
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			SceneRenderer reference(AtOnceSpecification(mode));
			reference.SetViewportSize(c_Size, c_Size);
			const ReadbackImage expected = RenderHDR(reference, component, camera);
			SceneRenderer renderer(AtOnceSpecification(mode));
			renderer.SetViewportSize(c_Size, c_Size);
			ReadbackImage image = RenderHDR(renderer, transient, camera);
			CHECK(renderer.GetStats().LocalShadowLights == 1);
			CHECK(RenderScene::Get(transient).GetLights().GetTransientCount() == 1);
			CHECK(ReadRed(expected, besideIndex) > 0.01f);
			CHECK(ReadRed(image, besideIndex) == doctest::Approx(ReadRed(expected, besideIndex)).epsilon(0.02));
			CHECK(ReadRed(image, shadowIndex) == doctest::Approx(ReadRed(expected, shadowIndex)).epsilon(0.02));
			CHECK(ReadRed(image, shadowIndex) < 0.1f * ReadRed(image, besideIndex));

			// A flicker of its intensity keeps the slot (no view is drawn again: the views depend on where it is, not how bright).
			light.Intensity = settings.Intensity * 0.7f;
			image = RenderHDR(renderer, transient, camera);
			CHECK(renderer.GetStats().LocalShadowLights == 1);
			CHECK(renderer.GetStats().LocalShadowViewsDrawn == 0);
			CHECK(ReadRed(image, besideIndex) == doctest::Approx(ReadRed(expected, besideIndex) * 0.7f).epsilon(0.03));
			CHECK(ReadRed(image, shadowIndex) < 0.1f * ReadRed(image, besideIndex));
			light.Intensity = settings.Intensity;

			// Its source gives it no more: its record goes and nothing lights the floor.
			lit = nullptr;
			image = RenderHDR(renderer, transient, camera);
			CHECK(RenderScene::Get(transient).GetLights().GetTransientCount() == 0);
			CHECK(RenderScene::Get(transient).GetLights().GetCount() == 0);
			CHECK(ReadRed(image, besideIndex) < 0.01f * ReadRed(expected, besideIndex));
			lit = &transient;
		}
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Flickering transient lights that compete for one shadow slot keep it where it is: they rank by their steady intensity")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle matte = MatteMaterial(assets);
		Scene scene;
		AddNeutralPostProcess(scene);
		AddBox(scene, matte, glm::vec3(-10.0f, -1.0f, -10.0f), glm::vec3(10.0f, 0.0f, 10.0f), "Floor");
		// Two fires as alike as the camera sees them, flickering in opposite phase by up to 30% (the Fire preset's): ranked by
		// their flickered intensity their importance would swing by sqrt(1.3 / 0.7) = 1.36, past the slots' keep ratio (1.25),
		// and the one slot would change hands (drawing the newcomer's six views) as the flickers cross.
		std::array<TransientLight, 2> fires;
		for (uint32_t index = 0; index < fires.size(); index++)
		{
			TransientLight& fire = fires[index];
			fire.Key = 0x51 + index;
			fire.Position = glm::vec3(index == 0 ? -2.0f : 2.0f, 1.2f, 0.0f);
			fire.Color = glm::vec3(1.0f, 0.55f, 0.25f);
			fire.Intensity = 100.0f;
			fire.SteadyIntensity = 100.0f;
			fire.Range = 8.0f;
			fire.CastShadows = true;
		}
		ScopedTransientLightSource source("Tests.LocalShadows.Flicker", [&](const Scene& asked, std::vector<TransientLight>& outLights)
		{
			if (&asked == &scene)
				outLights.insert(outLights.end(), fires.begin(), fires.end());
		});
		REQUIRE(source.IsRegistered());
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 6.0f, 8.0f), glm::vec3(0.0f));
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			SceneRendererSpecification specification = AtOnceSpecification(mode);
			specification.Quality.MaxShadowedLocalLights = 1;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			fires[0].Intensity = fires[1].Intensity = 100.0f;
			RenderHDR(renderer, scene, camera);
			REQUIRE(renderer.GetStats().LocalShadowLights == 1);
			uint32_t viewsDrawn = 0;
			uint32_t fading = 0;
			for (uint32_t frame = 0; frame < 24; frame++)
			{
				const float swing = (frame % 2 == 0) ? 0.3f : -0.3f;
				fires[0].Intensity = 100.0f * (1.0f + swing);
				fires[1].Intensity = 100.0f * (1.0f - swing);
				RenderHDR(renderer, scene, camera);
				CHECK(renderer.GetStats().LocalShadowLights == 1);
				viewsDrawn += renderer.GetStats().LocalShadowViewsDrawn;
				fading += renderer.GetStats().LocalShadowFading;
			}
			CHECK(viewsDrawn == 0);
			CHECK(fading == 0);
			CHECK(RenderScene::Get(scene).GetLights().GetTransientCount() == 2);
		}
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("With more proxies in the lights' ranges than it follows, a caster that leaves a view still redraws it; more shadowed lights follow more")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::PlaneMesh, UUID::Null(), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(60.0f);
		AddShadowedPointLight(scene, glm::vec3(0.0f, 3.0f, 0.0f), 20.0f, 40.0f);
		Entity caster = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(1.5f, 3.0f, 0.0f), "Caster");
		caster.GetComponent<TransformComponent>().Scale = glm::vec3(0.4f);
		// More than the 65,536 proxies the renderer follows at Medium (4,096 per shadowed light), within the lamp's range, behind
		// the camera and casting no shadows, and one far from the lamp.
		constexpr uint32_t c_Side = 260;
		for (uint32_t index = 0; index < c_Side * c_Side; index++)
		{
			const glm::vec3 position(static_cast<float>(index % c_Side) * 0.05f - 6.5f, 0.5f, 20.0f + static_cast<float>(index / c_Side) * 0.05f);
			Entity grain = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), position, "Grain");
			grain.GetComponent<TransformComponent>().Scale = glm::vec3(0.01f);
			grain.GetComponent<MeshRendererComponent>().CastShadows = false;
		}
		Entity distant = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(200.0f, 0.5f, 0.0f), "Distant");
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 8.0f, 8.0f), glm::vec3(0.0f));
		SceneRenderer renderer(AtOnceSpecification(GPUDrivenMode::Off));
		renderer.SetViewportSize(c_Size, c_Size);
		// At 256 shadowed lights (Ultra), it follows 1,048,576.
		SceneRendererSpecification manySpecification = AtOnceSpecification(GPUDrivenMode::Off);
		manySpecification.Quality.MaxShadowedLocalLights = 256;
		SceneRenderer following(manySpecification);
		following.SetViewportSize(c_Size, c_Size);
		for (SceneRenderer* drawn : { &renderer, &following })
		{
			REQUIRE(drawn->Render(scene, camera));
			CHECK(drawn->GetStats().LocalShadowViewsDrawn == 6);
			REQUIRE(drawn->Render(scene, camera));
			CHECK(drawn->GetStats().LocalShadowViewsDrawn == 0);
		}
		// The caster leaves the lamp's range: the view that showed it is drawn again.
		Move(caster, glm::vec3(100.0f, 3.0f, 0.0f));
		for (SceneRenderer* drawn : { &renderer, &following })
		{
			REQUIRE(drawn->Render(scene, camera));
			CHECK(drawn->GetStats().LocalShadowViewsDrawn > 0);
			REQUIRE(drawn->Render(scene, camera));
			CHECK(drawn->GetStats().LocalShadowViewsDrawn == 0);
		}
		// A proxy far from the lamp moves: the renderer that could not follow every proxy within the lamp's range cannot tell
		// that it reached no view and draws them all again; the one that follows them draws none.
		Move(distant, glm::vec3(201.0f, 0.5f, 0.0f));
		REQUIRE(renderer.Render(scene, camera));
		CHECK(renderer.GetStats().LocalShadowViewsDrawn == 6);
		REQUIRE(following.Render(scene, camera));
		CHECK(following.GetStats().LocalShadowViewsDrawn == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

namespace
{

	constexpr glm::vec3 c_SoftLightPosition(0.0f, 4.0f, 0.0f);

	// A floor (its top at y = 0) and a plate 4 cm thick at `plateHeight` covering x < 0 (z from -6 to 0.5), whose edge runs
	// along Z straight below the light at (0, 4, 0): its shadow's edge lies at x = 0 on the floor, where a light of radius R
	// lights it from none to full over R (4 - h) / h each side of the edge (h the plate's height).
	struct SoftShadowScene
	{
		Scene SceneData;
		Entity Light;
		Entity Plate;

		SoftShadowScene(SceneTestAssets& assets, bool spot, float plateHeight, float sourceRadius)
		{
			AddNeutralPostProcess(SceneData);
			const AssetHandle matte = MatteMaterial(assets);
			AddBox(SceneData, matte, glm::vec3(-20.0f, -1.0f, -20.0f), glm::vec3(20.0f, 0.0f, 20.0f), "Floor");
			Plate = AddBox(SceneData, matte, glm::vec3(-6.0f, plateHeight, -6.0f), glm::vec3(0.0f, plateHeight + 0.04f, 0.5f), "Plate");
			if (spot)
			{
				Light = AddShadowedSpotLight(SceneData, c_SoftLightPosition, glm::vec3(0.0f, -1.0f, 0.0f), 80.0f, 10.0f, 60.0f);
				Light.GetComponent<SpotLightComponent>().SourceRadius = sourceRadius;
				Light.MarkModified<SpotLightComponent>();
			}
			else
			{
				Light = AddShadowedPointLight(SceneData, c_SoftLightPosition, 80.0f, 10.0f);
				Light.GetComponent<PointLightComponent>().SourceRadius = sourceRadius;
				Light.MarkModified<PointLightComponent>();
			}
		}
	};

	// Below the plate's height, looking at the floor below the plate's edge.
	SceneCamera SoftShadowCamera()
	{
		return LookAt(glm::vec3(0.0f, 1.0f, 5.0f), glm::vec3(0.0f));
	}

	SceneRendererSpecification SoftSpecification(GPUDrivenMode mode, LocalShadowFilter filter)
	{
		SceneRendererSpecification specification = AtOnceSpecification(mode);
		specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
		specification.Quality.LocalShadowSoftness = filter;
		return specification;
	}

	bool SameImage(const ReadbackImage& a, const ReadbackImage& b)
	{
		return a.Width == b.Width && a.Height == b.Height && a.Pixels == b.Pixels;
	}

	// The share of a disk beyond a straight edge crossing it at `u` radii from its center (toward the lit side): how much of a
	// spherical light a receiver sees past a straight blocker's edge, u the receiver's offset from the edge's shadow over the
	// penumbra's half-width.
	float DiskShareBeyond(float u)
	{
		const float clamped = std::clamp(u, -1.0f, 1.0f);
		return 0.5f + (clamped * std::sqrt(1.0f - clamped * clamped) + std::asin(clamped)) / glm::pi<float>();
	}

	void SetSourceRadius(Entity light, float radius)
	{
		if (light.HasComponent<PointLightComponent>())
		{
			light.GetComponent<PointLightComponent>().SourceRadius = radius;
			light.MarkModified<PointLightComponent>();
			return;
		}
		light.GetComponent<SpotLightComponent>().SourceRadius = radius;
		light.MarkModified<SpotLightComponent>();
	}

}

TEST_SUITE("GPU.SceneRenderer.LocalShadows")
{
	TEST_CASE("Point and spot shadows soften with the light's size and the receiver's distance from the caster; Fixed keeps the fixed filter")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const SceneCamera camera = SoftShadowCamera();
		const auto at = [&](const LightFraction& fraction, float x) { return fraction.At(ProjectToPixel(camera, glm::vec3(x, 0.0f, 0.0f), c_Size)); };
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			for (const bool spot : { false, true })
			{
				CAPTURE(static_cast<int>(mode));
				CAPTURE(spot);
				// A plate halfway to the light, lit by a sphere of 30 cm: the penumbra spans 30 cm each side of the edge, lit as the
				// share of the light's disk beyond a line across it (DiskShareBeyond: 0.054, 0.196, 0.5, 0.804 and 0.946 at -0.25,
				// -0.15, 0, 0.15 and 0.25 m). Twice the width (a diameter taken for the radius) reads 0.24 and 0.76 at 0.25 m.
				{
					SoftShadowScene soft(assets, spot, 2.0f, 0.3f);
					SceneRenderer renderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
					renderer.SetViewportSize(c_Size, c_Size);
					const LightFraction fraction = RenderLightFraction(renderer, soft.SceneData, camera, soft.Light);
					CHECK(at(fraction, -0.5f) < 0.05f);
					for (const float x : { -0.25f, -0.15f, 0.0f, 0.15f, 0.25f })
					{
						CAPTURE(x);
						CAPTURE(at(fraction, x));
						CHECK(std::abs(at(fraction, x) - DiskShareBeyond(x / 0.3f)) < 0.08f);
					}
					CHECK(at(fraction, 0.5f) > 0.95f);
					// Nothing turns with the frame: a still view renders the same image again. Opaque surfaces take the soft filter
					// from the light's mask (RenderLightFraction's last frame was without the light).
					const ReadbackImage first = RenderHDR(renderer, soft.SceneData, camera);
					CHECK(renderer.GetStats().LocalShadowSoftLights == 1);
					CHECK(renderer.GetStats().LocalShadowSoftMasks == 1);
					const ReadbackImage second = RenderHDR(renderer, soft.SceneData, camera);
					CHECK(SameImage(first, second));
				}
				// Contact hardening: the plate 30 cm above the floor shades it with a penumbra of 2.4 cm each side, under a pixel.
				{
					SoftShadowScene contact(assets, spot, 0.3f, 0.3f);
					SceneRenderer renderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
					renderer.SetViewportSize(c_Size, c_Size);
					const LightFraction fraction = RenderLightFraction(renderer, contact.SceneData, camera, contact.Light);
					CHECK(at(fraction, -0.15f) < 0.05f);
					CHECK(at(fraction, 0.15f) > 0.95f);
				}
				// A crate standing on the floor beside the light, seen by the light's side view at a grazing angle: its shadow lies
				// behind it, sharp where it meets its foot (a penumbra of a centimeter where the shadow ends). Then inside a pendant
				// lamp's shade and cage under a ceiling, as Room 1's: casters 9 cm from the bulb, whose depth the ranges' coarse cells
				// give every receiver around, so a mean of the cells' depths blurred the crate's shadow over the reach (0.65 lit in
				// its umbra); and the shade's umbra on the ceiling above it, which comparing the filter's taps with the paths from the
				// light lit (a hard square of light). A bar on the crate's line hides it from the light's view, a shadow map holding
				// one depth: the checks keep off it.
				if (!spot)
				{
					for (const bool caged : { false, true })
					{
						CAPTURE(caged);
						Scene crateScene;
						AddNeutralPostProcess(crateScene);
						const AssetHandle matte = MatteMaterial(assets);
						AddBox(crateScene, matte, glm::vec3(-20.0f, -1.0f, -20.0f), glm::vec3(20.0f, 0.0f, 20.0f), "Floor");
						AddBox(crateScene, matte, glm::vec3(2.5f, 0.0f, -0.4f), glm::vec3(3.1f, 0.5f, 0.4f), "Crate");
						if (caged)
						{
							AddBox(crateScene, matte, glm::vec3(-0.25f, 2.85f, -0.25f), glm::vec3(0.25f, 2.88f, 0.25f), "Shade");
							for (const glm::vec2& bar : { glm::vec2(0.09f, 0.0f), glm::vec2(-0.09f, 0.0f), glm::vec2(0.0f, 0.09f), glm::vec2(0.0f, -0.09f) })
								AddBox(crateScene, matte, glm::vec3(bar.x - 0.005f, 2.55f, bar.y - 0.005f), glm::vec3(bar.x + 0.005f, 2.85f, bar.y + 0.005f), "Bar");
							AddBox(crateScene, matte, glm::vec3(-8.0f, 3.5f, -8.0f), glm::vec3(8.0f, 3.6f, 8.0f), "Ceiling");
						}
						Entity lamp = AddShadowedPointLight(crateScene, glm::vec3(0.0f, 2.7f, 0.0f), 80.0f, 10.0f);
						lamp.GetComponent<PointLightComponent>().SourceRadius = 0.05f;
						lamp.MarkModified<PointLightComponent>();
						SceneRenderer renderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
						renderer.SetViewportSize(c_Size, c_Size);
						const SceneCamera crateCamera = LookAt(glm::vec3(3.4f, 2.5f, 3.0f), glm::vec3(3.4f, 0.0f, 0.0f));
						const LightFraction fraction = RenderLightFraction(renderer, crateScene, crateCamera, lamp);
						const auto crateAt = [&](const glm::vec3& point) { return fraction.At(ProjectToPixel(crateCamera, point, c_Size)); };
						if (!caged)
						{
							CHECK(crateAt(glm::vec3(3.3f, 0.0f, 0.0f)) < 0.05f);
							CHECK(crateAt(glm::vec3(3.6f, 0.0f, 0.0f)) < 0.05f);
							CHECK(crateAt(glm::vec3(4.1f, 0.0f, 0.0f)) > 0.95f);
							CHECK(crateAt(glm::vec3(3.4f, 0.0f, 0.9f)) > 0.95f);
						}
						else
						{
							// The bars take a share of the sphere wherever their shadows fall, so lit points keep less of the light.
							CHECK(crateAt(glm::vec3(3.3f, 0.0f, 0.3f)) < 0.05f);
							CHECK(crateAt(glm::vec3(3.3f, 0.0f, -0.3f)) < 0.05f);
							CHECK(crateAt(glm::vec3(3.4f, 0.0f, 0.9f)) > 0.7f);
							// The shade's underside, 15 cm from the bulb, takes some 40 times the light of the ceiling above it and a
							// thousand times that of the ceiling 2 m away: every point checked must count.
							const SceneCamera ceilingCamera = LookAt(glm::vec3(1.5f, 1.2f, 1.5f), glm::vec3(0.0f, 3.5f, 0.0f));
							const LightFraction ceiling = RenderLightFraction(renderer, crateScene, ceilingCamera, lamp, 0.0002f);
							const auto ceilingAt = [&](const glm::vec3& point) { return ceiling.At(ProjectToPixel(ceilingCamera, point, c_Size)); };
							for (const glm::vec3& umbra : { glm::vec3(0.0f, 3.5f, 0.0f), glm::vec3(0.6f, 3.5f, -0.6f) })
							{
								CAPTURE(umbra);
								CHECK(ceilingAt(umbra) >= 0.0f);
								CHECK(ceilingAt(umbra) < 0.05f);
							}
							// Lit past the shade's rim, less the share of the sphere the -X bar hides (a strip of about 13% of its disk).
							CHECK(ceilingAt(glm::vec3(-2.2f, 3.5f, -0.5f)) > 0.7f);
						}
					}
				}
				// LightSize for a light without size takes the fixed filter's code: the same image as Fixed (the radius also widens
				// highlights, so the images compared are of one scene).
				{
					SoftShadowScene point(assets, spot, 2.0f, 0.0f);
					SceneRenderer fixedRenderer(SoftSpecification(mode, LocalShadowFilter::Fixed));
					fixedRenderer.SetViewportSize(c_Size, c_Size);
					const ReadbackImage fixedImage = RenderHDR(fixedRenderer, point.SceneData, camera);
					SceneRenderer pointRenderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
					pointRenderer.SetViewportSize(c_Size, c_Size);
					const ReadbackImage pointImage = RenderHDR(pointRenderer, point.SceneData, camera);
					CHECK(fixedRenderer.GetStats().LocalShadowLights == 1);
					CHECK(pointRenderer.GetStats().LocalShadowSoftLights == 0);
					CHECK(SameImage(fixedImage, pointImage));
				}
				// Fixed keeps the fixed filter for a light of a size: a hard edge.
				{
					SoftShadowScene sized(assets, spot, 2.0f, 0.3f);
					SceneRenderer fixedRenderer(SoftSpecification(mode, LocalShadowFilter::Fixed));
					fixedRenderer.SetViewportSize(c_Size, c_Size);
					const LightFraction fraction = RenderLightFraction(fixedRenderer, sized.SceneData, camera, sized.Light);
					CHECK(at(fraction, -0.15f) < 0.05f);
					CHECK(at(fraction, 0.15f) > 0.95f);
					CHECK(fixedRenderer.GetStats().LocalShadowSoftLights == 0);
				}
				gpu.GetDevice().WaitForIdle();
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A soft light's half-resolution mask keeps a lit step's edge lit against the umbra behind it")
	{
		// The masks are evaluated at half resolution and brought to full resolution by the samples that lie on each pixel's
		// surface (Effects/LocalScreenShadowsUpsample.frag). A lit step's top lies in front of the floor in a plate's umbra, 30 cm
		// below it: along a row of the image, the light goes from the step's full light to the floor's none from one pixel to the
		// next, with no pixel between taking a mix of both (a plain bilinear upsample darkens the step's edge, or lights the floor
		// beside it).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const SceneCamera camera = LookAt(glm::vec3(1.5f, 0.6f, 4.0f), glm::vec3(-1.5f, 0.0f, 0.0f));
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			Scene scene;
			AddNeutralPostProcess(scene);
			const AssetHandle matte = MatteMaterial(assets);
			AddBox(scene, matte, glm::vec3(-20.0f, -1.0f, -20.0f), glm::vec3(20.0f, 0.0f, 20.0f), "Floor");
			AddBox(scene, matte, glm::vec3(-6.0f, 2.0f, -6.0f), glm::vec3(0.0f, 2.04f, 6.0f), "Plate");
			AddBox(scene, matte, glm::vec3(0.5f, 0.0f, 1.5f), glm::vec3(1.5f, 0.3f, 2.5f), "Step");
			Entity lamp = AddShadowedPointLight(scene, c_SoftLightPosition, 80.0f, 10.0f);
			SetSourceRadius(lamp, 0.3f);
			SceneRenderer renderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
			renderer.SetViewportSize(c_Size, c_Size);
			const LightFraction fraction = RenderLightFraction(renderer, scene, camera, lamp);
			RenderHDR(renderer, scene, camera); // RenderLightFraction's last frame was without the light
			CHECK(renderer.GetStats().LocalShadowSoftMasks == 1);
			// From the middle of the step's top leftwards along its row and the next (a row of samples and a row between them):
			// lit pixels, then the floor (behind the step's left edge, at about x = -0.5 under the plate: 0.2 m past the penumbra)
			// dark at once. The floor's pixels must take the light (a fraction of -1 is a pixel the light does not reach).
			const glm::uvec2 middle = ProjectToPixel(camera, glm::vec3(1.0f, 0.3f, 2.0f), c_Size);
			constexpr uint32_t c_Reach = 48;
			REQUIRE(middle.x >= c_Reach);
			for (const uint32_t row : { middle.y, middle.y - 1 })
			{
				uint32_t column = middle.x;
				while (column > middle.x - c_Reach && fraction.At(glm::uvec2(column, row)) > 0.5f)
					column--;
				CAPTURE(middle);
				CAPTURE(row);
				CAPTURE(column);
				REQUIRE(column < middle.x);
				REQUIRE(column > middle.x - c_Reach + 4);
				CHECK(fraction.At(glm::uvec2(column + 1, row)) > 0.9f);
				for (uint32_t x = column; x > column - 4; x--)
				{
					CAPTURE(x);
					CHECK(fraction.At(glm::uvec2(x, row)) >= 0.0f);
					CHECK(fraction.At(glm::uvec2(x, row)) < 0.1f);
				}
			}
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A soft penumbra crosses the seam between a point light's cube faces without a step")
	{
		// A strip 2 m under the light (at y = 4), from 2.22 to 2.6 m out along -Z (48 to 52 degrees from straight down, past the
		// seam between the light's -Y and -Z views at 45), throws its shadow's near edge onto the floor along z = -4.44 with a
		// penumbra of 1 m each side (a light of 1 m radius), which straddles the seam (z = -4). The -Y face's receivers before
		// the seam see the strip only in that face's soft guard band (c_LocalShadowSoftReach): the fixed filter's band ends a
		// degree or two past the seam, short of the strip, and taps kept inside the tile read the floor there, so they read lit.
		// The sphere's share beyond the edge: 0.83 at z = -3.9 (the -Y face's), 0.71 at -4.1 (the -Z face's).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const SceneCamera camera = LookAt(glm::vec3(1.5f, 1.2f, -4.0f), glm::vec3(0.0f, 0.0f, -4.0f));
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			Scene scene;
			AddNeutralPostProcess(scene);
			const AssetHandle matte = MatteMaterial(assets);
			AddBox(scene, matte, glm::vec3(-20.0f, -1.0f, -20.0f), glm::vec3(20.0f, 0.0f, 20.0f), "Floor");
			AddBox(scene, matte, glm::vec3(-3.0f, 2.0f, -2.6f), glm::vec3(3.0f, 2.04f, -2.22f), "Strip");
			Entity light = AddShadowedPointLight(scene, c_SoftLightPosition, 80.0f, 10.0f);
			SetSourceRadius(light, 1.0f);
			SceneRenderer renderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
			renderer.SetViewportSize(c_Size, c_Size);
			const LightFraction fraction = RenderLightFraction(renderer, scene, camera, light);
			for (const float x : { -0.3f, 0.0f, 0.3f })
			{
				CAPTURE(x);
				const float before = fraction.At(ProjectToPixel(camera, glm::vec3(x, 0.0f, -3.9f), c_Size));
				const float after = fraction.At(ProjectToPixel(camera, glm::vec3(x, 0.0f, -4.1f), c_Size));
				CAPTURE(before);
				CAPTURE(after);
				MESSAGE("seam at x = ", x, ": ", before, " before it (the -Y face's), ", after, " after it (the -Z face's)");
				CHECK(before > 0.45f);
				CHECK(before < 0.92f);
				CHECK(after > 0.35f);
				CHECK(after < 0.85f);
				CHECK(before - after > -0.02f);
				CHECK(before - after < 0.25f);
			}
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A ceiling a bare bulb grazes keeps its light under the soft filter")
	{
		// A bulb of 5 cm half a meter under a wide ceiling: nothing casts on the ceiling, which the light's side views see at
		// grazing angles, so the soft filter's taps across its wide reach must not find the ceiling's own surface.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 4.0f), glm::vec3(0.0f, 3.5f, -1.0f));
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			Scene scene;
			AddNeutralPostProcess(scene);
			const AssetHandle matte = MatteMaterial(assets);
			AddBox(scene, matte, glm::vec3(-20.0f, -1.0f, -20.0f), glm::vec3(20.0f, 0.0f, 20.0f), "Floor");
			AddBox(scene, matte, glm::vec3(-20.0f, 3.5f, -20.0f), glm::vec3(20.0f, 3.6f, 20.0f), "Ceiling");
			Entity light = AddShadowedPointLight(scene, glm::vec3(0.0f, 3.0f, 0.0f), 80.0f, 10.0f);
			SetSourceRadius(light, 0.05f);
			SceneRenderer renderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
			renderer.SetViewportSize(c_Size, c_Size);
			// The ceiling 4 m away takes a five-hundredth of the light above the bulb.
			const LightFraction fraction = RenderLightFraction(renderer, scene, camera, light, 0.0002f);
			RenderHDR(renderer, scene, camera);
			CHECK(renderer.GetStats().LocalShadowSoftLights == 1);
			CHECK(renderer.GetStats().LocalShadowSoftMasks == 1);
			for (const glm::vec3& point : { glm::vec3(0.0f, 3.5f, 0.0f), glm::vec3(0.6f, 3.5f, 0.0f), glm::vec3(-1.2f, 3.5f, 0.5f), glm::vec3(2.0f, 3.5f, -1.0f),
				glm::vec3(-3.0f, 3.5f, -2.0f), glm::vec3(0.0f, 3.5f, -4.0f) })
			{
				CAPTURE(point);
				CHECK(fraction.At(ProjectToPixel(camera, point, c_Size)) > 0.98f);
			}
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Nine soft point lights rendered at once each shadow their plate, eight through masks")
	{
		// Nine lamps of 30 cm, 2 m over the floor and 10 m apart, each over a plate halfway down covering 2 m of x below the lamp,
		// whose shadow reaches 2 m beyond it (seen from above, 3 m from the lamp's foot): 54 tiles, more than the 24 the depth
		// ranges' tile list held for rect lights, built in one frame. Eight take masks (c_MaxSoftLocalShadowMasks), the ninth
		// keeps the fixed filter on opaque surfaces; each lamp's umbra and lit side hold.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			Scene scene;
			AddNeutralPostProcess(scene);
			const AssetHandle matte = MatteMaterial(assets);
			AddBox(scene, matte, glm::vec3(-20.0f, -1.0f, -20.0f), glm::vec3(40.0f, 0.0f, 40.0f), "Floor");
			std::vector<Entity> lights;
			std::vector<glm::vec3> centers;
			for (int index = 0; index < 9; index++)
			{
				const glm::vec3 center(10.0f * static_cast<float>(index % 3), 0.0f, 10.0f * static_cast<float>(index / 3));
				AddBox(scene, matte, center + glm::vec3(-2.0f, 1.0f, -2.0f), center + glm::vec3(0.0f, 1.04f, 2.0f), "Plate");
				Entity light = AddShadowedPointLight(scene, center + glm::vec3(0.0f, 2.0f, 0.0f), 20.0f, 6.0f);
				SetSourceRadius(light, 0.3f);
				lights.push_back(light);
				centers.push_back(center);
			}
			SceneRenderer renderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
			renderer.SetViewportSize(c_Size, c_Size);
			const SceneCamera camera = LookAt(glm::vec3(10.0f, 32.0f, 10.01f), glm::vec3(10.0f, 0.0f, 10.0f));
			for (size_t index = 0; index < lights.size(); index++)
			{
				CAPTURE(index);
				const LightFraction fraction = RenderLightFraction(renderer, scene, camera, lights[index]);
				const float umbra = fraction.At(ProjectToPixel(camera, centers[index] + glm::vec3(-3.0f, 0.0f, 0.0f), c_Size));
				CHECK(umbra >= 0.0f);
				CHECK(umbra < 0.05f);
				CHECK(fraction.At(ProjectToPixel(camera, centers[index] + glm::vec3(1.0f, 0.0f, 0.0f), c_Size)) > 0.95f);
			}
			RenderHDR(renderer, scene, camera);
			CHECK(renderer.GetStats().LocalShadowLights == 9);
			CHECK(renderer.GetStats().LocalShadowSoftLights == 9);
			CHECK(renderer.GetStats().LocalShadowSoftMasks == RenderData::c_MaxSoftLocalShadowMasks);
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Without the depth ranges a soft light keeps the fixed filter, reported once")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const SceneCamera camera = SoftShadowCamera();
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			SoftShadowScene soft(assets, false, 2.0f, 0.3f);
			SceneRendererSpecification specification = SoftSpecification(mode, LocalShadowFilter::LightSize);
			specification.RefuseLocalShadowRanges = true;
			SceneRenderer refused(specification);
			refused.SetViewportSize(c_Size, c_Size);
			size_t reports = 0;
			{
				const LogCapture log;
				for (int frame = 0; frame < 3; frame++)
				{
					RenderHDR(refused, soft.SceneData, camera);
					CHECK(refused.GetStats().LocalShadowLights == 1);
					CHECK(refused.GetStats().LocalShadowSoftLights == 0);
					CHECK(refused.GetStats().LocalShadowSoftMasks == 0);
				}
				for (const LogEntry& entry : log.GetEntries())
					reports += entry.Message.find("failed to create the local shadows' depth ranges") != std::string::npos ? 1u : 0u;
			}
			CHECK(reports == 1);
			// The fixed filter (over the soft views' guard band, which their key keeps): a hard edge.
			const LightFraction fraction = RenderLightFraction(refused, soft.SceneData, camera, soft.Light);
			const auto at = [&](float x) { return fraction.At(ProjectToPixel(camera, glm::vec3(x, 0.0f, 0.0f), c_Size)); };
			CHECK(at(-0.15f) < 0.05f);
			CHECK(at(0.15f) > 0.95f);
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Turning the soft filter on and off while views are redrawn over frames never lights a shadow or darkens the light")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const SceneCamera camera = SoftShadowCamera();
		const auto pixelOf = [&](float x)
		{
			const glm::uvec2 pixel = ProjectToPixel(camera, glm::vec3(x, 0.0f, 0.0f), c_Size);
			return static_cast<size_t>(pixel.y) * c_Size + pixel.x;
		};
		const size_t umbra = pixelOf(-0.6f);
		const size_t edge = pixelOf(0.0f);
		const size_t lit = pixelOf(0.6f);
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			SoftShadowScene soft(assets, false, 2.0f, 0.3f);
			SceneRendererSpecification specification = SoftSpecification(mode, LocalShadowFilter::Fixed);
			specification.SpreadLightingUpdates = true;
			specification.Quality.LocalShadowViewsPerFrame = 1;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			const auto settle = [&]()
			{
				for (uint32_t frame = 0; frame < 32; frame++)
				{
					RenderHDR(renderer, soft.SceneData, camera);
					const SceneRendererStats& stats = renderer.GetStats();
					if (stats.LocalShadowViewsDrawn == 0 && stats.LocalShadowViewsPending == 0 && stats.LocalShadowFadingIn == 0)
						return;
				}
				FAIL("the light's views never settled");
			};
			settle();
			const ReadbackImage settled = RenderHDR(renderer, soft.SceneData, camera);
			const float umbraValue = ReadRed(settled, umbra);
			const float litValue = ReadRed(settled, lit);
			CAPTURE(umbraValue);
			CAPTURE(litValue);
			REQUIRE(litValue > umbraValue * 4.0f);
			// Every frame of a change: the umbra never lit, the lit side never darkened, by more than 5% of the step between them;
			// the soft filter only once every view was drawn for it (no view pending). Then, settled, the edge soft or hard.
			const auto change = [&](const std::function<void()>& apply, bool softAfter)
			{
				apply();
				bool spread = false;
				for (uint32_t frame = 0; frame < 12; frame++)
				{
					CAPTURE(frame);
					const ReadbackImage image = RenderHDR(renderer, soft.SceneData, camera);
					const SceneRendererStats& stats = renderer.GetStats();
					spread = spread || stats.LocalShadowViewsPending > 0;
					if (stats.LocalShadowViewsPending > 0)
						CHECK(stats.LocalShadowSoftLights == 0);
					CHECK(ReadRed(image, umbra) < umbraValue + (litValue - umbraValue) * 0.05f);
					CHECK(ReadRed(image, lit) > litValue - (litValue - umbraValue) * 0.05f);
				}
				CHECK(spread);
				settle();
				const ReadbackImage image = RenderHDR(renderer, soft.SceneData, camera);
				const SceneRendererStats& stats = renderer.GetStats();
				CHECK(stats.LocalShadowSoftLights == (softAfter ? 1u : 0u));
				CHECK(stats.LocalShadowSoftMasks == (softAfter ? 1u : 0u));
				const float share = (ReadRed(image, edge) - umbraValue) / (litValue - umbraValue);
				CAPTURE(share);
				if (softAfter)
				{
					CHECK(share > 0.3f);
					CHECK(share < 0.7f);
				}
				return image;
			};
			const auto setFilter = [&](LocalShadowFilter filter)
			{
				RendererQualitySettings quality = renderer.GetSpecification().Quality;
				quality.LocalShadowSoftness = filter;
				renderer.SetQuality(quality);
			};
			change([&] { setFilter(LocalShadowFilter::LightSize); }, true);
			// Back to Fixed draws the image of before, to the pixel: no view keeps the soft band, no light its penumbra.
			CHECK(SameImage(change([&] { setFilter(LocalShadowFilter::Fixed); }, false), settled));
			// A radius to 0 and back under LightSize redraws the views as a key change does.
			change([&] { setFilter(LocalShadowFilter::LightSize); }, true);
			change([&] { SetSourceRadius(soft.Light, 0.0f); }, false);
			change([&] { SetSourceRadius(soft.Light, 0.3f); }, true);
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

namespace
{

	// The grain MeasureColumnGrain measured in the soft lights' masks inside a wide penumbra (30 cm each side, from 1.8 m at
	// 256 x 256) and a medium one (11 cm each side): 0.00098 and 0.00115.
	constexpr double c_SoftShadowWideGrain = 0.001;
	constexpr double c_SoftShadowMediumGrain = 0.0012;

	// Where the ray through a point of the image (in pixels from its top left corner) meets the floor (y = 0), or nothing where
	// it does not.
	std::optional<glm::vec3> FindFloorPoint(const SceneCamera& camera, const glm::dvec2& point, uint32_t width, uint32_t height)
	{
		const glm::dmat4 inverse = glm::inverse(glm::dmat4(camera.Projection) * glm::dmat4(camera.View));
		const glm::dvec2 ndc(point.x / width * 2.0 - 1.0, 1.0 - point.y / height * 2.0);
		const glm::dvec4 nearPoint = inverse * glm::dvec4(ndc, 1.0, 1.0); // Reversed-Z: 1 is the near plane
		const glm::dvec4 farPoint = inverse * glm::dvec4(ndc, 0.5, 1.0);
		const glm::dvec3 start = glm::dvec3(nearPoint) / nearPoint.w;
		const glm::dvec3 direction = glm::dvec3(farPoint) / farPoint.w - start;
		if (!(std::abs(direction.y) > 1e-12))
			return std::nullopt;
		const double distance = -start.y / direction.y;
		if (!(distance > 0.0))
			return std::nullopt;
		return glm::vec3(start + direction * distance);
	}

	// Where the ray through a pixel's center meets the floor (y = 0).
	std::optional<glm::vec3> FindFloorPointAt(const SceneCamera& camera, const glm::uvec2& pixel, uint32_t width, uint32_t height)
	{
		return FindFloorPoint(camera, glm::dvec2(pixel) + 0.5, width, height);
	}

	// The RMS of a light fraction's difference from the mean of the 9 pixels of its column around it where it lies within
	// [0.1, 0.9] (a penumbra) and all 9 take the light, and how many pixels that was, for a camera looking straight down on a
	// penumbra whose edge runs along the image's columns: there every pixel of a column should take the same light, so what
	// differs is the filter's grain, which the masks' blur takes.
	std::pair<double, uint32_t> MeasureColumnGrain(const LightFraction& fraction)
	{
		double sum = 0.0;
		uint32_t count = 0;
		for (uint32_t y = 4; y + 4 < fraction.Height; y++)
		{
			for (uint32_t x = 0; x < fraction.Width; x++)
			{
				const float value = fraction.At(glm::uvec2(x, y));
				if (value < 0.1f || value > 0.9f)
					continue;
				double mean = 0.0;
				bool whole = true;
				for (uint32_t dy = 0; dy < 9 && whole; dy++)
				{
					const float other = fraction.At(glm::uvec2(x, y + dy - 4));
					whole = other >= 0.0f;
					mean += other;
				}
				if (!whole)
					continue;
				mean /= 9.0;
				sum += (value - mean) * (value - mean);
				count++;
			}
		}
		return { count > 0 ? std::sqrt(sum / count) : 0.0, count };
	}

	// A one-sided rect light of `width` x `height` meters at `position` facing down, its shadows on.
	Entity AddShadowedRectLight(Scene& scene, const glm::vec3& position, float width, float height, float intensity)
	{
		Entity entity = scene.CreateEntity("Rect");
		TransformComponent& transform = entity.GetComponent<TransformComponent>();
		transform.Translation = position;
		transform.Rotation = Math::LookRotation(glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		RectLightComponent& light = entity.AddComponent<RectLightComponent>();
		light.Width = width;
		light.Height = height;
		light.Intensity = intensity;
		light.Range = 10.0f;
		light.CastShadows = true;
		return entity;
	}

}

TEST_SUITE("GPU.SceneRenderer.LocalShadows")
{
	TEST_CASE("A soft light's half-resolution mask keeps shadows' edges, silhouettes and slivers as sharp as the full resolution")
	{
		// The upsample (Effects/LocalScreenShadowsUpsample.frag) evaluates a pixel at full resolution where the samples it takes
		// differ without a wide blur, where one lies off its surface, or where none lies on it. A mix of the samples alone, even
		// weighted by their planes, gives a pixel between a lit and a dark sample of one floor half the light, the floor seen
		// under a plate's edge the light of the floor in front of it, and a bar narrower than the samples' spacing the light of
		// the floor behind it. Each case is taken at both parities of the samples: eight steps a quarter of a pixel apart move
		// the edges across two pixels, and the camera rolled a quarter turn scans them along the other axis of the image.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle matte = MatteMaterial(assets);
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			// Edges and a silhouette: a plate half a metre over the floor covering x < `edgeX` and z < `front`, a light of 30 cm
			// straight above its side edge, seen from 10 m, 1.5 m up, under the plate's front edge. The plate's shadow has a side
			// edge at x = edgeX and a front edge at z = front * 4 / 3.46 (its top edge's), both with a penumbra 4.3 cm wide each
			// way, each sharper than a pixel (8 cm across, half a metre deep on the floor there); the floor seen under the plate
			// lies in the rows beside its front face (a silhouette), and its umbra beside the lit floor in front of the shadow's
			// front edge (an edge on one plane).
			uint32_t litChecks = 0;
			uint32_t umbraChecks = 0;
			for (int step = 0; step < 8; step++)
			{
				const float edgeX = 0.0205f * static_cast<float>(step);
				const float front = 0.3f + 0.12f * static_cast<float>(step);
				CAPTURE(edgeX);
				CAPTURE(front);
				const float shadowFront = front * 4.0f / 3.46f;
				Scene scene;
				AddNeutralPostProcess(scene);
				AddBox(scene, matte, glm::vec3(-20.0f, -1.0f, -20.0f), glm::vec3(20.0f, 0.0f, 20.0f), "Floor");
				AddBox(scene, matte, glm::vec3(edgeX - 6.0f, 0.5f, -6.0f), glm::vec3(edgeX, 0.54f, front), "Plate");
				Entity lamp = AddShadowedPointLight(scene, glm::vec3(edgeX, 4.0f, 0.0f), 80.0f, 12.0f);
				SetSourceRadius(lamp, 0.3f);
				SceneRenderer renderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
				renderer.SetViewportSize(c_Size, c_Size);
				for (const bool rolled : { false, true })
				{
					CAPTURE(rolled);
					const glm::vec3 eye(0.0f, 1.5f, 10.0f);
					const glm::vec3 target(0.0f, 0.0f, -0.5f);
					SceneCamera camera = LookAt(eye, target);
					if (rolled)
						camera.View = glm::lookAt(eye, target, glm::vec3(1.0f, 0.0f, 0.0f));
					const LightFraction fraction = RenderLightFraction(renderer, scene, camera, lamp);
					const glm::ivec2 corner(ProjectToPixel(camera, glm::vec3(edgeX, 0.0f, shadowFront), c_Size));
					for (int dy = -8; dy <= 8; dy++)
					{
						for (int dx = -8; dx <= 8; dx++)
						{
							const glm::ivec2 pixel = corner + glm::ivec2(dx, dy);
							if (pixel.x < 0 || pixel.y < 0 || pixel.x >= static_cast<int>(c_Size) || pixel.y >= static_cast<int>(c_Size))
								continue;
							// The floor at the pixel's four corners, each seen under the plate or in front of it (a ray to the
							// floor under the plate passes its front at a height below its underside, with 2 cm to spare).
							bool floorSeen = true;
							bool allUmbra = true;
							bool allLit = true;
							for (int cornerIndex = 0; cornerIndex < 4; cornerIndex++)
							{
								const glm::dvec2 at = glm::dvec2(pixel) + glm::dvec2(cornerIndex & 1, cornerIndex >> 1);
								const std::optional<glm::vec3> point = FindFloorPoint(camera, at, c_Size, c_Size);
								if (!point || point->z < -5.0f)
								{
									floorSeen = false;
									break;
								}
								if (point->z < front && eye.y * (front - point->z) / (eye.z - point->z) > 0.48f)
									floorSeen = false;
								const bool shadowed = point->x < edgeX - 0.05f && point->z < shadowFront - 0.05f;
								const bool lit = point->x > edgeX + 0.05f || point->z > shadowFront + 0.05f;
								allUmbra = allUmbra && shadowed;
								allLit = allLit && lit;
							}
							if (!floorSeen)
								continue;
							const float value = fraction.At(glm::uvec2(pixel));
							CAPTURE(pixel.x);
							CAPTURE(pixel.y);
							CAPTURE(value);
							if (allLit)
							{
								CHECK(value > 0.9f);
								litChecks++;
							}
							else if (allUmbra)
							{
								CHECK(value >= 0.0f);
								CHECK(value < 0.1f);
								umbraChecks++;
							}
						}
					}
				}
				gpu.GetDevice().WaitForIdle();
			}
			CHECK(litChecks > 400);
			CHECK(umbraChecks > 100);

			// A sliver: a bar 2 cm thick along Z, 30 cm over the floor, in the umbra of a plate 2 m up (a light of 5 cm), seen from
			// 2.5 m across its length against the lit floor behind it: about a pixel tall. Eight heights of the camera (looking the
			// same way) move it by half a pixel each, over rows of samples and rows between them.
			Scene slivers;
			AddNeutralPostProcess(slivers);
			AddBox(slivers, matte, glm::vec3(-20.0f, -1.0f, -20.0f), glm::vec3(20.0f, 0.0f, 20.0f), "Floor");
			AddBox(slivers, matte, glm::vec3(-0.7f, 2.0f, -0.3f), glm::vec3(-0.38f, 2.04f, 0.3f), "Plate");
			AddBox(slivers, matte, glm::vec3(-1.01f, 0.29f, -0.3f), glm::vec3(-0.99f, 0.31f, 0.3f), "Bar");
			Entity bulb = AddShadowedPointLight(slivers, glm::vec3(0.0f, 4.0f, 0.0f), 80.0f, 10.0f);
			SetSourceRadius(bulb, 0.05f);
			SceneRenderer renderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
			renderer.SetViewportSize(c_Size, c_Size);
			std::array<uint32_t, 2> parities = {};
			for (int step = 0; step < 8; step++)
			{
				const float height = 0.9f + 0.012f * static_cast<float>(step);
				CAPTURE(height);
				const SceneCamera camera = LookAt(glm::vec3(1.5f, height, 0.0f), glm::vec3(-1.0f, height - 0.6f, 0.0f));
				const LightFraction fraction = RenderLightFraction(renderer, slivers, camera, bulb);
				const glm::uvec2 center = ProjectToPixel(camera, glm::vec3(-1.0f, 0.3f, 0.0f), c_Size);
				CAPTURE(center.x);
				CAPTURE(center.y);
				uint32_t darkest = center.y - 1;
				for (uint32_t row = center.y - 1; row <= center.y + 1; row++)
				{
					if (fraction.At(glm::uvec2(center.x, row)) < fraction.At(glm::uvec2(center.x, darkest)))
						darkest = row;
				}
				CAPTURE(darkest);
				CHECK(fraction.At(glm::uvec2(center.x, darkest)) >= 0.0f);
				CHECK(fraction.At(glm::uvec2(center.x, darkest)) < 0.1f);
				parities[darkest % 2]++;
				for (const uint32_t row : { center.y - 4, center.y + 4 })
				{
					CAPTURE(row);
					CHECK(fraction.At(glm::uvec2(center.x, row)) > 0.9f);
				}
			}
			// Both a row of samples and a row between them showed the bar.
			CHECK(parities[0] > 0);
			CHECK(parities[1] > 0);
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A soft light's mask leaves no grain in its penumbrae and does not shimmer in a slow strafe")
	{
		// The masks take half the disk's taps per sample and blur them; the upsample evaluates sharp edges with all the taps and
		// no blur. Grain (MeasureColumnGrain, looking straight down from under the plate) inside a wide penumbra (the plate 2 m
		// up: 30 cm each side, blurred over many of the mask's pixels) and a medium one (1 m up: 11 cm each side, blurred over
		// about one, where the upsample switches between mixing and evaluating), within 1.5 times what was measured (the bounds
		// above). A strafe of 2 mm a frame (about two thirds of a pixel) across the medium penumbra, looking straight down on it
		// from under the plate without anti-aliasing, shimmers no more than the sun's soft shadow of the same plate (10 degrees
		// across) in the same strafe: the disk's fixed noise, which stays on the screen as the floor moves under it, is what
		// would shimmer (one tap without the blur shimmers many times more).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		constexpr uint32_t c_GrainSize = 256;
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			for (const float plateHeight : { 2.0f, 1.0f })
			{
				CAPTURE(plateHeight);
				SoftShadowScene soft(assets, false, plateHeight, 0.3f);
				SceneRenderer renderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
				renderer.SetViewportSize(c_GrainSize, c_GrainSize);
				const float eye = plateHeight - 0.2f;
				const SceneCamera camera = LookAt(glm::vec3(0.0f, eye, -1.0f), glm::vec3(0.0f, 0.0f, -1.0f));
				const LightFraction fraction = RenderLightFraction(renderer, soft.SceneData, camera, soft.Light);
				const auto [grain, pixels] = MeasureColumnGrain(fraction);
				MESSAGE(fmt::format("soft local shadow grain, plate {:.0f} m up: {:.5f} over {} pixels", plateHeight, grain, pixels));
				CHECK(pixels > 1000);
				CHECK(grain <= (plateHeight > 1.5f ? c_SoftShadowWideGrain : c_SoftShadowMediumGrain) * 1.5);
				gpu.GetDevice().WaitForIdle();
			}
		}
		constexpr uint32_t c_Width = 480;
		constexpr uint32_t c_Height = 270;
		const glm::vec3 from(0.0f, 0.8f, -1.0f);
		const glm::vec3 target(0.0f, 0.0f, -1.0f);
		const auto strafe = [&](Scene& scene)
		{
			SceneRenderer renderer(SoftSpecification(GPUDrivenMode::Off, LocalShadowFilter::LightSize));
			renderer.SetViewportSize(c_Width, c_Height);
			SceneRenderOptions options;
			options.HDROutput = true;
			options.PreExposure = 1.0f;
			options.AdaptationSeconds = 1.0f / 30.0f;
			FlickerSequence sequence(3);
			for (uint32_t frame = 0; frame < 14; frame++)
			{
				const glm::vec3 offset(0.002f * static_cast<float>(frame), 0.0f, 0.0f);
				const SceneCamera camera = LookAt(from + offset, target + offset, static_cast<float>(c_Width) / static_cast<float>(c_Height));
				REQUIRE(renderer.Render(scene, camera, nullptr, options));
				sequence.Add(ReadFlickerFrame(renderer, camera));
			}
			return sequence.GetResult();
		};
		SoftShadowScene lamp(assets, false, 1.0f, 0.3f);
		const FlickerResult soft = strafe(lamp.SceneData);
		SetLight(lamp.Light, false, std::nullopt);
		const FlickerResult unshadowed = strafe(lamp.SceneData);
		// The sun 60 degrees up from +X throws the plate's edge onto the floor at x = -0.58 m, in view (0.82 m each side).
		SoftShadowScene sunlit(assets, false, 1.0f, 0.3f);
		SetLight(sunlit.Light, false, 0.0f);
		Entity sun = AddSun(sunlit.SceneData, SunDirection(60.0f, 0.0f), 3.0f);
		sun.GetComponent<DirectionalLightComponent>().ShadowSoftness = 10.0f;
		const FlickerResult sunShadows = strafe(sunlit.SceneData);
		MESSAGE(fmt::format("strafe: soft local shadows blocks {:.4f}% p99 {:.4f}%, pixels {:.4f}% p99 {:.4f}% (unshadowed {:.4f}% {:.4f}%, {:.4f}% {:.4f}%), "
			"the sun's {:.4f}% {:.4f}%, {:.4f}% {:.4f}%; measured {:.1f}%", soft.Blocks * 100.0, soft.BlocksP99 * 100.0, soft.Mean * 100.0, soft.P99 * 100.0,
			unshadowed.Blocks * 100.0, unshadowed.BlocksP99 * 100.0, unshadowed.Mean * 100.0, unshadowed.P99 * 100.0, sunShadows.Blocks * 100.0,
			sunShadows.BlocksP99 * 100.0, sunShadows.Mean * 100.0, sunShadows.P99 * 100.0, soft.MeasuredShare * 100.0));
		CHECK(soft.MeasuredShare > 0.3);
		CHECK(soft.Blocks <= std::max(sunShadows.Blocks, unshadowed.Blocks));
		CHECK(soft.BlocksP99 <= std::max(sunShadows.BlocksP99, unshadowed.BlocksP99));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A soft light's half-resolution mask follows the viewport through odd sizes and back")
	{
		// The half-resolution targets are made at the viewport's size rounded up (an odd size's last column and row are samples of
		// their own) and again after a resize: at 128 x 128, then 127 x 97, then 128 x 128 on one renderer, the image is a fresh
		// renderer's at that size, the penumbra the sphere's, and the last column and row, lit floor, lit.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			SoftShadowScene soft(assets, false, 2.0f, 0.3f);
			SceneRenderer renderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
			for (const glm::uvec2& size : { glm::uvec2(c_Size, c_Size), glm::uvec2(127, 97), glm::uvec2(c_Size, c_Size) })
			{
				CAPTURE(size);
				renderer.SetViewportSize(size.x, size.y);
				const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 5.0f), glm::vec3(0.0f), static_cast<float>(size.x) / static_cast<float>(size.y));
				const LightFraction fraction = RenderLightFraction(renderer, soft.SceneData, camera, soft.Light);
				for (const float x : { -0.25f, -0.15f, 0.0f, 0.15f, 0.25f })
				{
					// The share of the sphere at the floor point the pixel's center shows (its pixels are larger at 97 rows).
					const glm::uvec2 pixel = ProjectToPixel(camera, glm::vec3(x, 0.0f, 0.0f), size.x, size.y);
					const std::optional<glm::vec3> point = FindFloorPointAt(camera, pixel, size.x, size.y);
					REQUIRE(point);
					const float value = fraction.At(pixel);
					CAPTURE(x);
					CAPTURE(point->x);
					CAPTURE(value);
					CHECK(std::abs(value - DiskShareBeyond(point->x / 0.3f)) < 0.08f);
				}
				// The last row sees the floor 1.1 m in front of the camera, beyond the plate's shadow; the last column the floor
				// right of it (x > 0.6 m), lit wherever the light reaches it.
				uint32_t lastChecks = 0;
				for (uint32_t x = 0; x < size.x; x++)
				{
					const float value = fraction.At(glm::uvec2(x, size.y - 1));
					CAPTURE(x);
					CAPTURE(value);
					CHECK(value > 0.95f);
				}
				for (uint32_t y = 0; y < size.y; y++)
				{
					const float value = fraction.At(glm::uvec2(size.x - 1, y));
					if (value < 0.0f)
						continue; // The floor beyond the light's range
					CAPTURE(y);
					CAPTURE(value);
					CHECK(value > 0.95f);
					lastChecks++;
				}
				CHECK(lastChecks > size.y / 3);
				const ReadbackImage image = RenderHDR(renderer, soft.SceneData, camera);
				CHECK(renderer.GetStats().LocalShadowSoftMasks == 1);
				SceneRenderer fresh(SoftSpecification(mode, LocalShadowFilter::LightSize));
				fresh.SetViewportSize(size.x, size.y);
				CHECK(SameImage(image, RenderHDR(fresh, soft.SceneData, camera)));
				gpu.GetDevice().WaitForIdle();
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Soft point lights' masks and rect lights' share the masks' array as either comes and goes")
	{
		// A soft point light over a plate (its shadow's edge at x = 0) and a rect light of 0.5 m beside it over a plate of its
		// own (the edge at x = 6): the soft light's masks follow the rect lights' layers in the array, and the rect lights'
		// full-resolution targets exist only with rect lights. Soft only, then the rect light added, the soft light's shadows
		// off, both again: each shadow keeps its umbra, its penumbra and its lit side, and the last frame is a fresh renderer's.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		constexpr uint32_t c_MixedSize = 192;
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			SoftShadowScene scene(assets, false, 2.0f, 0.3f);
			const AssetHandle matte = MatteMaterial(assets);
			AddBox(scene.SceneData, matte, glm::vec3(6.0f, 1.0f, -1.5f), glm::vec3(9.0f, 1.04f, 1.5f), "Rect Plate");
			const SceneCamera camera = LookAt(glm::vec3(3.0f, 1.0f, 8.0f), glm::vec3(3.0f, 0.0f, 0.0f));
			SceneRenderer renderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
			renderer.SetViewportSize(c_MixedSize, c_MixedSize);
			const auto at = [&](const LightFraction& fraction, float x) { return fraction.At(ProjectToPixel(camera, glm::vec3(x, 0.0f, 0.0f), c_MixedSize)); };
			const auto checkSoft = [&]()
			{
				const LightFraction fraction = RenderLightFraction(renderer, scene.SceneData, camera, scene.Light);
				CHECK(at(fraction, -0.6f) >= 0.0f);
				CHECK(at(fraction, -0.6f) < 0.05f);
				for (const float x : { -0.15f, 0.0f, 0.15f })
				{
					// The share of the sphere at the floor point the pixel's center shows.
					const glm::uvec2 pixel = ProjectToPixel(camera, glm::vec3(x, 0.0f, 0.0f), c_MixedSize);
					const std::optional<glm::vec3> point = FindFloorPointAt(camera, pixel, c_MixedSize, c_MixedSize);
					REQUIRE(point);
					CAPTURE(x);
					CAPTURE(point->x);
					CAPTURE(fraction.At(pixel));
					CHECK(std::abs(fraction.At(pixel) - DiskShareBeyond(point->x / 0.3f)) < 0.08f);
				}
				CHECK(at(fraction, 0.6f) > 0.95f);
			};
			std::optional<Entity> rect;
			const auto checkRect = [&]()
			{
				const LightFraction fraction = RenderLightFraction(renderer, scene.SceneData, camera, *rect);
				CHECK(at(fraction, 6.6f) >= 0.0f);
				CHECK(at(fraction, 6.6f) < 0.05f);
				CHECK(at(fraction, 5.4f) > 0.95f);
			};
			const auto settle = [&](uint32_t softMasks)
			{
				for (int frame = 0; frame < 3; frame++)
					RenderHDR(renderer, scene.SceneData, camera);
				CHECK(renderer.GetStats().LocalShadowSoftMasks == softMasks);
			};
			{
				INFO("the soft light alone");
				settle(1);
				checkSoft();
			}
			{
				INFO("the rect light added");
				rect = AddShadowedRectLight(scene.SceneData, glm::vec3(6.0f, 2.0f, 0.0f), 0.5f, 0.5f, 200.0f);
				settle(1);
				checkSoft();
				checkRect();
			}
			{
				INFO("the soft light's shadows off");
				SetLight(scene.Light, false, std::nullopt);
				settle(0);
				checkRect();
			}
			{
				INFO("both again");
				SetLight(scene.Light, true, std::nullopt);
				settle(1);
				checkSoft();
				checkRect();
			}
			const ReadbackImage last = RenderHDR(renderer, scene.SceneData, camera);
			SceneRenderer fresh(SoftSpecification(mode, LocalShadowFilter::LightSize));
			fresh.SetViewportSize(c_MixedSize, c_MixedSize);
			ReadbackImage first;
			for (int frame = 0; frame < 3; frame++)
				first = RenderHDR(fresh, scene.SceneData, camera);
			CHECK(SameImage(last, first));
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A transparent surface in a soft light's penumbra takes the penumbra the opaque floor under it takes")
	{
		// Transparent surfaces have no mask: they filter per pixel (Forward's transparent forms, ST_LOCAL_SHADOW_SOFT_FILTER), with
		// the masks' blocker search. A glass sheet of opacity 0.9 lying on the floor across the plate's penumbra reads the light
		// of the floor without it within 0.1, and the sphere's.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const SceneCamera camera = SoftShadowCamera();
		const auto at = [&](const LightFraction& fraction, float x) { return fraction.At(ProjectToPixel(camera, glm::vec3(x, 0.0f, 0.0f), c_Size)); };
		MaterialProperties glass;
		glass.BaseColor = glm::vec4(0.8f, 0.8f, 0.8f, 0.9f);
		glass.Roughness = 1.0f;
		glass.AlphaMode = MaterialAlphaMode::Blend;
		const AssetHandle glassMaterial = assets.AddMaterial(glass);
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			SoftShadowScene opaque(assets, false, 2.0f, 0.3f);
			SceneRenderer opaqueRenderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
			opaqueRenderer.SetViewportSize(c_Size, c_Size);
			const LightFraction floor = RenderLightFraction(opaqueRenderer, opaque.SceneData, camera, opaque.Light);
			SoftShadowScene covered(assets, false, 2.0f, 0.3f);
			AddMesh(covered.SceneData, BuiltinAssets::PlaneMesh, glassMaterial, glm::vec3(0.0f, 0.002f, 0.0f), "Glass").GetComponent<TransformComponent>().Scale = glm::vec3(2.0f);
			SceneRenderer coveredRenderer(SoftSpecification(mode, LocalShadowFilter::LightSize));
			coveredRenderer.SetViewportSize(c_Size, c_Size);
			const LightFraction sheet = RenderLightFraction(coveredRenderer, covered.SceneData, camera, covered.Light);
			for (const float x : { -0.25f, -0.15f, 0.0f, 0.15f, 0.25f })
			{
				CAPTURE(x);
				CAPTURE(at(floor, x));
				CAPTURE(at(sheet, x));
				CHECK(std::abs(at(sheet, x) - at(floor, x)) < 0.1f);
				CHECK(std::abs(at(sheet, x) - DiskShareBeyond(x / 0.3f)) < 0.1f);
			}
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
