#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Renderer/MaterialData.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/RendererQuality.h"

#include <glm/gtc/constants.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = c_SceneTestSize;

	float DecodeSRGB(int value)
	{
		const float encoded = static_cast<float>(value) / 255.0f;
		return encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
	}

	// The white furnace: a sky of 1 nit in every direction and nothing else, where a surface that keeps its energy reflects
	// exactly what it receives. Spheres of the built-in mesh (radius 0.5) at the origin, seen head-on through an orthographic
	// camera, are read in the HDR target (pre-exposure 1: neutral post-processing) at their center (NoV = 1) and at 0.8 of
	// their radius (NoV = 0.6).
	constexpr uint32_t c_FurnaceSize = 96;
	constexpr float c_FurnaceView = 1.2f; // World units the orthographic view shows

	struct FurnaceReading
	{
		glm::vec3 Center = glm::vec3(0.0f);
		glm::vec3 Rim = glm::vec3(0.0f);
	};

	glm::vec3 ReadHDRPixel(const ReadbackImage& image, uint32_t x, uint32_t y)
	{
		return glm::vec3(ReadHalfTexel(image, x, y));
	}

	FurnaceReading RenderFurnace(SceneTestAssets& assets, AssetHandle sky, const MaterialProperties& material, SceneRenderer* keep = nullptr)
	{
		Scene scene;
		AddNeutralPostProcess(scene);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().EnvironmentMap = sky;
		AddMesh(scene, BuiltinAssets::SphereMesh, assets.AddMaterial(material), glm::vec3(0.0f), "Sphere");
		SceneRendererSpecification specification;
		specification.TextureStreaming = false;
		SceneRenderer local(specification);
		SceneRenderer& renderer = keep ? *keep : local;
		renderer.SetViewportSize(c_FurnaceSize, c_FurnaceSize);
		const SceneCamera camera = OrthographicLookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f), c_FurnaceView);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		do
		{
			REQUIRE(renderer.Render(scene, camera));
			renderer.ResolveGPUStats(true);
		} while (!renderer.GetStats().EnvironmentLighting && std::chrono::steady_clock::now() < deadline);
		REQUIRE(renderer.GetStats().EnvironmentLighting);
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
		const uint32_t center = c_FurnaceSize / 2;
		const uint32_t rim = center + static_cast<uint32_t>(std::lround(0.8f * 0.5f / c_FurnaceView * static_cast<float>(c_FurnaceSize)));
		return { ReadHDRPixel(image, center, center), ReadHDRPixel(image, rim, center) };
	}

	// The BRDF table's (scale, bias) of F0 at NoV 1 and roughness 1 (its last texel), as the forward pass samples it there.
	glm::vec2 ReadRoughBRDF(SceneRenderer& renderer)
	{
		ReadbackImage lut;
		REQUIRE(Renderer::ReadTexture(renderer.GetBRDFLut(), lut));
		const glm::vec4 texel = ReadHalfTexel(lut, lut.Width - 1, lut.Height - 1);
		return glm::vec2(texel.x, texel.y);
	}

	MaterialProperties FurnaceMetal(const glm::vec3& color, float roughness)
	{
		MaterialProperties properties;
		properties.BaseColor = glm::vec4(color, 1.0f);
		properties.Metallic = 1.0f;
		properties.Roughness = roughness;
		return properties;
	}

	// A highlight read from the HDR target's green channel (pre-exposure 1: neutral post-processing), less a render without its
	// light: the sum over every pixel, the peak and the pixels at half the peak or more.
	struct Highlight
	{
		double Sum = 0.0;
		float Peak = 0.0f;
		uint32_t HalfPeakPixels = 0;
	};

	constexpr uint32_t c_HighlightSize = 512;

	Highlight MeasureHighlight(const ReadbackImage& lit, const ReadbackImage& dark)
	{
		REQUIRE(lit.Width == dark.Width);
		REQUIRE(lit.Height == dark.Height);
		std::vector<float> values(static_cast<size_t>(lit.Width) * lit.Height);
		Highlight highlight;
		for (uint32_t y = 0; y < lit.Height; y++)
		{
			for (uint32_t x = 0; x < lit.Width; x++)
			{
				const float value = ReadHalfTexel(lit, x, y).g - ReadHalfTexel(dark, x, y).g;
				values[static_cast<size_t>(y) * lit.Width + x] = value;
				highlight.Sum += value;
				highlight.Peak = std::max(highlight.Peak, value);
			}
		}
		for (const float value : values)
			highlight.HalfPeakPixels += value >= 0.5f * highlight.Peak ? 1u : 0u;
		return highlight;
	}

	// A sun 30 degrees off the view axis on a sphere of the built-in mesh (radius 0.5) at the origin, seen orthographically along
	// -Z over `view` world units around `center`, without sky light: the highlight of a sun of the angular diameter `degrees`
	// (DirectionalLightComponent::ShadowSoftness) at 1 lux, whose mirror peak (about 20,000 for a point-like sun) stays below the
	// HDR target's clamp. Specular anti-aliasing is off: at this size it would widen a mirror's lobe more than the sun does.
	Highlight RenderSunHighlight(AssetHandle material, float degrees, const glm::vec2& center, float view)
	{
		Scene scene;
		AddNeutralPostProcess(scene);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
		AddMesh(scene, BuiltinAssets::SphereMesh, material, glm::vec3(0.0f), "Sphere");
		const float angle = glm::radians(30.0f);
		Entity sun = AddSun(scene, -glm::vec3(std::sin(angle), 0.0f, std::cos(angle)), 1.0f, false);
		sun.GetComponent<DirectionalLightComponent>().ShadowSoftness = degrees;
		SceneRendererSpecification specification = ExactSpecification();
		specification.SpecularAntiAliasing = false;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_HighlightSize, c_HighlightSize);
		const SceneCamera camera = OrthographicLookAt(glm::vec3(center, 3.0f), glm::vec3(center, 0.0f), view);
		const auto renderHDR = [&]()
		{
			REQUIRE(renderer.Render(scene, camera));
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
			REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
			return image;
		};
		const ReadbackImage lit = renderHDR();
		sun.GetComponent<DirectionalLightComponent>().Intensity = 0.0f;
		sun.MarkModified<DirectionalLightComponent>();
		return MeasureHighlight(lit, renderHDR());
	}

	// A point light 1 m above a horizontal plane (10 m wide) at the origin, of `sourceRadius` (PointLightComponent::SourceRadius),
	// seen from 3 m above looking straight down at the light's reflection with a vertical field of view of c_BulbViewDegrees,
	// without sky light: the highlight (in the HDR target). With `occluder` a cube between the light and the plane casts a shadow
	// (the light casts shadows), and `atlas` receives the local shadow atlas's contents.
	constexpr float c_BulbViewDegrees = 10.0f;

	Highlight RenderBulbHighlight(SceneTestAssets& assets, AssetHandle material, float sourceRadius, float intensity, ReadbackImage* atlas = nullptr)
	{
		Scene scene;
		AddNeutralPostProcess(scene);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
		AddMesh(scene, BuiltinAssets::PlaneMesh, material, glm::vec3(0.0f), "Plane").GetComponent<TransformComponent>().Scale = glm::vec3(10.0f);
		Entity lamp = AddPointLight(scene, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f), intensity, 10.0f);
		lamp.GetComponent<PointLightComponent>().SourceRadius = sourceRadius;
		if (atlas)
		{
			lamp.GetComponent<PointLightComponent>().CastShadows = true;
			const AssetHandle matte = assets.AddMaterial(MaterialProperties());
			AddMesh(scene, BuiltinAssets::CubeMesh, matte, glm::vec3(0.6f, 0.4f, 0.0f), "Occluder").GetComponent<TransformComponent>().Scale = glm::vec3(0.2f);
		}
		SceneRendererSpecification specification = ExactSpecification();
		specification.SpecularAntiAliasing = false;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_HighlightSize, c_HighlightSize);
		SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(0.0f));
		camera.Projection = Math::PerspectiveReverseZ(glm::radians(c_BulbViewDegrees), 1.0f, 0.1f, 100.0f);
		camera.VerticalFOV = glm::radians(c_BulbViewDegrees);
		const auto renderHDR = [&]()
		{
			REQUIRE(renderer.Render(scene, camera));
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
			REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
			return image;
		};
		const ReadbackImage lit = renderHDR();
		if (atlas)
		{
			REQUIRE(renderer.GetLocalShadowAtlas() != nullptr);
			REQUIRE(Renderer::ReadTexture(renderer.GetLocalShadowAtlas(), *atlas));
		}
		lamp.GetComponent<PointLightComponent>().Intensity = 0.0f;
		lamp.MarkModified<PointLightComponent>();
		return MeasureHighlight(lit, renderHDR());
	}

	// The pixels of the bulb's mirror image in RenderBulbHighlight's view: a sphere of `radius` 1 m below the plane, 4 m from the
	// camera on its axis, whose silhouette is a disk of angular radius asin(radius / 4).
	double GetBulbImagePixels(float radius)
	{
		const double pixels = std::tan(std::asin(static_cast<double>(radius) / 4.0)) / std::tan(glm::radians(static_cast<double>(c_BulbViewDegrees)) * 0.5)
			* 0.5 * c_HighlightSize;
		return glm::pi<double>() * pixels * pixels;
	}

	// A point light 20 m from RenderSunHighlight's sphere along the sun's direction there, of `sourceRadius`: the same view of the
	// highlight, from a sphere instead of a disk.
	Highlight RenderDistantBulbHighlight(AssetHandle material, float sourceRadius)
	{
		Scene scene;
		AddNeutralPostProcess(scene);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
		AddMesh(scene, BuiltinAssets::SphereMesh, material, glm::vec3(0.0f), "Sphere");
		const float angle = glm::radians(30.0f);
		constexpr float c_Distance = 20.0f;
		Entity lamp = AddPointLight(scene, c_Distance * glm::vec3(std::sin(angle), 0.0f, std::cos(angle)), glm::vec3(1.0f), c_Distance * c_Distance, 100.0f);
		lamp.GetComponent<PointLightComponent>().SourceRadius = sourceRadius;
		SceneRendererSpecification specification = ExactSpecification();
		specification.SpecularAntiAliasing = false;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_HighlightSize, c_HighlightSize);
		const SceneCamera camera = OrthographicLookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f), 1.1f);
		const auto renderHDR = [&]()
		{
			REQUIRE(renderer.Render(scene, camera));
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
			return image;
		};
		const ReadbackImage lit = renderHDR();
		lamp.GetComponent<PointLightComponent>().Intensity = 0.0f;
		lamp.MarkModified<PointLightComponent>();
		return MeasureHighlight(lit, renderHDR());
	}

	// The angular radius (radians) of the cone of reflected directions a mirror sphere of radius 0.5 seen orthographically shows
	// in `pixels` of a view of `view` world units over c_HighlightSize pixels: d omega = 4 dA / R^2.
	double GetMirrorConeRadius(uint32_t pixels, float view)
	{
		const double pixelSize = static_cast<double>(view) / c_HighlightSize;
		const double solidAngle = 4.0 * static_cast<double>(pixels) * pixelSize * pixelSize / (0.5 * 0.5);
		return std::acos(1.0 - solidAngle / (2.0 * glm::pi<double>()));
	}

	// A large matte floor (facing +Y) at the origin.
	Entity AddFloor(Scene& scene, SceneTestAssets& assets, float size)
	{
		MaterialProperties matte;
		matte.Roughness = 1.0f;
		Entity floor = AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(matte), glm::vec3(0.0f), "Floor");
		floor.GetComponent<TransformComponent>().Scale = glm::vec3(size);
		return floor;
	}

}

TEST_SUITE("GPU.SceneRenderer.Lighting")
{
	TEST_CASE("Point lights illuminate nearby surfaces and tone mapping operators are applied")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;

		Scene scene;
		PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::PlaneMesh, UUID::Null(), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(10.0f);

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 3.0f), glm::vec3(0.0f));
		const glm::u8vec4 dark = GetPixelRGBA8(RenderToImage(renderer, scene, camera), c_Size / 2, c_Size / 2);

		AddPointLight(scene, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f), 2.0f, 5.0f);
		const glm::u8vec4 lit = GetPixelRGBA8(RenderToImage(renderer, scene, camera), c_Size / 2, c_Size / 2);
		CHECK(lit.r > dark.r + 50);
		CHECK(GetLightCounts(renderer).Lights == 1);

		// Every operator maps the same scene into the displayable range.
		for (TonemapOperator tonemapper : { TonemapOperator::Reinhard, TonemapOperator::ACES, TonemapOperator::AgX, TonemapOperator::KhronosNeutral })
		{
			CAPTURE(static_cast<int>(tonemapper));
			postProcess.Tonemapper = tonemapper;
			const glm::u8vec4 mapped = GetPixelRGBA8(RenderToImage(renderer, scene, camera), c_Size / 2, c_Size / 2);
			CHECK(mapped.r > dark.r);
			CHECK(mapped.a == 255);
		}

		// Exposure compensation brightens.
		postProcess.Tonemapper = TonemapOperator::None;
		postProcess.Exposure = 1.0f;
		const glm::u8vec4 brighter = GetPixelRGBA8(RenderToImage(renderer, scene, camera), c_Size / 4, c_Size / 2);
		postProcess.Exposure = 0.0f;
		const glm::u8vec4 normal = GetPixelRGBA8(RenderToImage(renderer, scene, camera), c_Size / 4, c_Size / 2);
		CHECK(brighter.r > normal.r);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Light units share one scale: a 65,536 lux scene at exposure -16 renders as a 1 lux scene at exposure 0")
	{
		// Lux, candela and nits are linked by the shading without a factor (DeveloperGuide, "Light units and exposure"), and
		// manual exposure multiplies by 2^Exposure: scaling every light by a power of two and the exposure by its inverse is
		// exact while no value nears the half-float limit or its subnormals, which the pre-exposure (the power of two nearest
		// the exposure's multiplier) keeps for the sun's highlight on a glossy sphere too (over 65,504 nits at 65,536 lux; the
		// Reinhard curve shows what would be clamped). The scene is closed (the floor fills the view) and its sky black, since
		// the clear color does not scale with the lights.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		MaterialProperties matte;
		matte.BaseColor = glm::vec4(0.5f, 0.6f, 0.7f, 1.0f);
		matte.Roughness = 1.0f;
		const AssetHandle material = assets.AddMaterial(matte);
		MaterialProperties glossy;
		glossy.BaseColor = glm::vec4(0.9f, 0.8f, 0.6f, 1.0f);
		glossy.Metallic = 1.0f;
		glossy.Roughness = 0.2f;
		const AssetHandle glossyMaterial = assets.AddMaterial(glossy);
		float brightestDim = 0.0f;

		const auto render = [&](float scale, float exposure)
		{
			Scene scene;
			PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
			postProcess.Exposure = exposure;
			postProcess.Tonemapper = TonemapOperator::Reinhard;
			SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
			sky.AmbientColor = glm::vec3(0.0f);
			AddMesh(scene, BuiltinAssets::PlaneMesh, material, glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(100.0f);
			AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(0.0f, 0.5f, 0.0f), "Box");
			AddMesh(scene, BuiltinAssets::SphereMesh, glossyMaterial, glm::vec3(-1.5f, 0.5f, 1.5f), "Sphere");
			AddSun(scene, glm::vec3(1.0f, -2.0f, 0.5f), scale, true);
			AddPointLight(scene, glm::vec3(-3.0f, 2.0f, 2.5f), glm::vec3(1.0f, 0.9f, 0.8f), 4.0f * scale, 100.0f);
			Entity spot = scene.CreateEntity("Spot");
			spot.GetComponent<TransformComponent>().Translation = glm::vec3(2.5f, 3.0f, -1.5f);
			spot.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::vec3(0.0f, -1.0f, 0.0f));
			SpotLightComponent& light = spot.AddComponent<SpotLightComponent>();
			light.Intensity = 8.0f * scale;
			light.Range = 100.0f;
			SceneRenderer renderer;
			renderer.SetViewportSize(c_Size, c_Size);
			ReadbackImage image = RenderToImage(renderer, scene, LookAt(glm::vec3(2.0f, 7.0f, 3.0f), glm::vec3(0.0f)));
			CHECK(renderer.GetStats().PreExposure == std::ldexp(1.0f, static_cast<int>(exposure)));
			if (scale == 1.0f)
			{
				ReadbackImage hdr;
				REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), hdr));
				for (uint32_t y = 0; y < c_Size; y++)
				{
					for (uint32_t x = 0; x < c_Size; x++)
						brightestDim = std::max(brightestDim, ReadHalfTexel(hdr, x, y).r);
				}
			}
			return image;
		};

		constexpr float c_Sun = 65536.0f; // 2^16 lux: a sunlit scene, below the half-float limit on a matte surface
		const ReadbackImage dim = render(1.0f, 0.0f);
		const ReadbackImage bright = render(c_Sun, -16.0f);
		CHECK(bright.Pixels == dim.Pixels);
		CHECK(brightestDim > 1.0f); // The highlight, which would pass 65,504 nits at 65,536 lux
		// Lit, and the comparison sees a stop of difference.
		uint32_t litPixels = 0;
		for (uint32_t y = 0; y < c_Size; y++)
		{
			for (uint32_t x = 0; x < c_Size; x++)
				litPixels += Red(dim, x, y) > 40 ? 1u : 0u;
		}
		CHECK(litPixels > c_Size * c_Size / 2);
		CHECK(render(c_Sun, -15.0f).Pixels != dim.Pixels);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A point light lights a matte floor with its intensity times the cosine over the distance squared")
	{
		// Candela, lux and nits share one scale: a floor point d from a light of I cd, at an angle theta from its normal,
		// receives I cos(theta) / d^2 lux, and a white Lambertian floor shows that over pi as nits in the lighting view (albedo
		// 1). The audit's Room 1 lamp: 220 cd 2.7 m up, the point 0.7 m off along X and Z, seen from 1.2 m at a slant; white
		// here (its warm Color has a luminance of 0.867) and the range far beyond (its window 1 within 0.1%). Within 5%: a
		// dielectric's diffuse lobe gets what its specular lobe leaves (0.97 of it measured).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		MaterialProperties matte;
		matte.BaseColor = glm::vec4(1.0f);
		matte.Roughness = 1.0f;
		const AssetHandle material = assets.AddMaterial(matte);
		Scene scene;
		AddNeutralPostProcess(scene);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.AmbientColor = glm::vec3(0.0f);
		AddMesh(scene, BuiltinAssets::PlaneMesh, material, glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(100.0f);
		constexpr float intensity = 220.0f;
		const glm::vec3 lamp(0.0f, 2.7f, 0.0f);
		AddPointLight(scene, lamp, glm::vec3(1.0f), intensity, 100.0f);
		const glm::vec3 point(0.7f, 0.0f, 0.7f);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.LightingView = SceneLightingView::Lighting;
		options.HDROutput = true;
		options.PreExposure = 1.0f / 16.0f;
		REQUIRE(renderer.Render(scene, LookAt(point + glm::vec3(0.3f, 1.2f, 0.0f), point), nullptr, options));
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
		const float nits = ReadHalfTexel(image, c_Size / 2, c_Size / 2).g / options.PreExposure.value();
		const glm::vec3 toLamp = lamp - point;
		const float distance = glm::length(toLamp);
		const float expected = intensity * (toLamp.y / distance) / (distance * distance);
		const float measured = glm::pi<float>() * nits;
		CAPTURE(measured);
		CAPTURE(expected);
		CHECK(measured == doctest::Approx(expected).epsilon(0.05));
		MESSAGE("The lamp's floor point: ", measured, " lux against I cos / d^2 = ", expected, " (", measured / expected, ")");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Spot lights light a cone with a smooth edge between the inner and outer angle")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;

		Scene scene;
		AddNeutralPostProcess(scene);
		AddFloor(scene, assets, 20.0f);
		Entity spot = scene.CreateEntity("Spot");
		spot.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 4.0f, 0.0f);
		spot.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::vec3(0.0f, -1.0f, 0.0f)); // Pointing down
		SpotLightComponent& light = spot.AddComponent<SpotLightComponent>();
		light.Intensity = 40.0f;
		light.Range = 10.0f;
		light.InnerConeAngle = 20.0f;
		light.OuterConeAngle = 30.0f;

		constexpr uint32_t size = 128;
		SceneRenderer renderer;
		renderer.SetViewportSize(size, size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 9.0f, 0.0f), glm::vec3(0.0f));
		const ReadbackImage image = RenderToImage(renderer, scene, camera);
		CHECK(GetLightCounts(renderer).Lights == 1);
		spot.SetActive(false);
		const ReadbackImage unlit = RenderToImage(renderer, scene, camera);
		spot.SetActive(true);

		// Floor points seen from the light at a given angle off its axis, along +X and +Z.
		auto lightAt = [&](float degrees, bool alongZ)
		{
			const float offset = 4.0f * std::tan(glm::radians(degrees));
			const glm::uvec2 pixel = ProjectToPixel(camera, alongZ ? glm::vec3(0.0f, 0.0f, offset) : glm::vec3(offset, 0.0f, 0.0f), size);
			return DecodeSRGB(Red(image, pixel)) - DecodeSRGB(Red(unlit, pixel));
		};

		const float center = lightAt(0.0f, false);
		CHECK(center > 0.3f);
		// Inside the inner cone only distance and incidence attenuate: cos^3 of the angle (plus the range window).
		CHECK(lightAt(10.0f, false) / center == doctest::Approx(std::pow(std::cos(glm::radians(10.0f)), 3.0f)).epsilon(0.08));
		// Between inner and outer angle the cone fades smoothly: (25 - 30) / (20 - 30) squared, about 0.3, times cos^3.
		const float edge = lightAt(25.0f, false) / center;
		CHECK(edge > 0.12f);
		CHECK(edge < 0.32f);
		CHECK(lightAt(25.0f, true) / center == doctest::Approx(edge).epsilon(0.1)); // Round, not square
		// Outside the outer angle nothing arrives.
		CHECK(std::abs(lightAt(35.0f, false)) < 0.004f);
		CHECK(std::abs(lightAt(35.0f, true)) < 0.004f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Clustered lighting matches shading every pixel with every light")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;

		Scene scene;
		AddNeutralPostProcess(scene);
		AddFloor(scene, assets, 60.0f);
		AddMesh(scene, BuiltinAssets::SphereMesh, UUID::Null(), glm::vec3(0.0f, 1.0f, -6.0f), "Sphere").GetComponent<TransformComponent>().Scale = glm::vec3(2.0f);
		// 500 small lights over the floor, in varied colors.
		constexpr uint32_t c_LightCount = 500;
		for (uint32_t index = 0; index < c_LightCount; index++)
		{
			const float x = static_cast<float>(index % 25) - 12.0f;
			const float z = -static_cast<float>(index / 25) * 1.5f + 3.0f;
			const glm::vec3 color(0.5f + 0.5f * std::sin(static_cast<float>(index)), 0.5f + 0.5f * std::sin(static_cast<float>(index) * 1.7f + 2.0f),
				0.5f + 0.5f * std::sin(static_cast<float>(index) * 2.3f + 4.0f));
			AddPointLight(scene, glm::vec3(x, 0.4f, z), color, 1.5f, 1.6f);
		}
		// A few spot lights too.
		for (int index = 0; index < 4; index++)
		{
			Entity spot = scene.CreateEntity("Spot");
			spot.GetComponent<TransformComponent>().Translation = glm::vec3(static_cast<float>(index) * 4.0f - 6.0f, 3.0f, -4.0f);
			spot.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::vec3(0.2f, -1.0f, 0.1f));
			spot.AddComponent<SpotLightComponent>().Intensity = 15.0f;
		}

		const SceneCamera camera = LookAt(glm::vec3(0.0f, 6.0f, 8.0f), glm::vec3(0.0f, 0.0f, -8.0f), 16.0f / 9.0f);
		SceneRenderer clustered;
		clustered.SetViewportSize(160, 90);
		SceneRendererSpecification bruteForceSpecification;
		bruteForceSpecification.LightClusterGrid = glm::uvec3(1);
		bruteForceSpecification.MaxLightsPerCluster = 1024;
		SceneRenderer bruteForce(bruteForceSpecification);
		bruteForce.SetViewportSize(160, 90);

		// The CPU path, which collects the lights itself (sorted by relevance), shades the same.
		SceneRendererSpecification cpuSpecification;
		cpuSpecification.GPUDriven = GPUDrivenMode::Off;
		SceneRenderer cpuPath(cpuSpecification);
		cpuPath.SetViewportSize(160, 90);

		const ReadbackImage clusteredImage = RenderToImage(clustered, scene, camera);
		const ReadbackImage referenceImage = RenderToImage(bruteForce, scene, camera);
		const ReadbackImage cpuImage = RenderToImage(cpuPath, scene, camera);
		CHECK(MaxDifference(clusteredImage, referenceImage) <= 2);
		CHECK(MaxDifference(clusteredImage, cpuImage) <= 1);
		const LightCounts counts = GetLightCounts(clustered);
		CHECK(counts.Lights > 300);
		CHECK(counts.CulledLights > 0); // Lights beside and behind the view
		CHECK(counts.Lights + counts.CulledLights == c_LightCount + 4);
		CHECK(counts.DroppedLights == 0);
		CHECK(GetLightCounts(bruteForce).Lights == counts.Lights);
		const LightCounts cpuCounts = GetLightCounts(cpuPath);
		CHECK(cpuCounts.Lights == counts.Lights);
		CHECK(cpuCounts.CulledLights == counts.CulledLights);

		// The lights matter: without them the image is much darker (the writes signaled, as lights are render proxies).
		for (auto [entity, light] : scene.GetAllEntitiesWith<PointLightComponent>().each())
			scene.GetRegistry().patch<PointLightComponent>(entity, [](PointLightComponent& patched) { patched.Intensity = 0.0f; });
		const ReadbackImage dark = RenderToImage(clustered, scene, camera);
		CHECK(MaxDifference(dark, clusteredImage) > 60);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Lights outside the view are culled and the most relevant lights are kept when there are too many")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;

		Scene scene;
		AddNeutralPostProcess(scene);
		AddFloor(scene, assets, 40.0f);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 4.0f, 4.0f), glm::vec3(0.0f, 0.0f, -2.0f));
		// Behind the camera, and far to the side: invisible, and they cannot reach anything visible.
		AddPointLight(scene, glm::vec3(0.0f, 1.0f, 12.0f), glm::vec3(1.0f), 5.0f, 2.0f);
		AddPointLight(scene, glm::vec3(40.0f, 1.0f, 0.0f), glm::vec3(1.0f), 5.0f, 2.0f);
		Entity behindSpot = scene.CreateEntity("BehindSpot");
		behindSpot.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 3.0f, 9.0f);
		behindSpot.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::vec3(0.0f, 0.0f, 1.0f)); // Pointing away
		behindSpot.AddComponent<SpotLightComponent>().Range = 4.0f;
		// Visible: a far light and a near one. The far one's light record comes first (the render scene reads it before the
		// near light exists), so that the order of the records is not that of relevance.
		AddPointLight(scene, glm::vec3(1.5f, 0.5f, -10.0f), glm::vec3(1.0f), 2.0f, 2.0f);
		RenderScene::Get(scene).Sync(nullptr);
		AddPointLight(scene, glm::vec3(-1.5f, 0.5f, 0.0f), glm::vec3(1.0f), 2.0f, 2.0f);

		constexpr uint32_t size = 128;
		SceneRenderer renderer;
		renderer.SetViewportSize(size, size);
		const ReadbackImage allLights = RenderToImage(renderer, scene, camera);
		const LightCounts counts = GetLightCounts(renderer);
		CHECK(counts.Lights == 2);
		CHECK(counts.CulledLights == 3);
		CHECK(counts.DroppedLights == 0);

		// With room for one light only (the CPU path's cap: the GPU-driven path draws every light in view), the one with the
		// largest projected size (the near one) stays.
		SceneRendererSpecification specification;
		specification.GPUDriven = GPUDrivenMode::Off;
		specification.MaxLights = 1;
		SceneRenderer limited(specification);
		limited.SetViewportSize(size, size);
		const ReadbackImage oneLight = RenderToImage(limited, scene, camera);
		CHECK(limited.GetStats().Lights == 1);
		CHECK(limited.GetStats().DroppedLights == 1);
		const glm::uvec2 nearPixel = ProjectToPixel(camera, glm::vec3(-1.5f, 0.0f, 0.0f), size);
		const glm::uvec2 farPixel = ProjectToPixel(camera, glm::vec3(1.5f, 0.0f, -10.0f), size);
		CHECK(Red(oneLight, nearPixel) == Red(allLights, nearPixel));
		CHECK(Red(oneLight, farPixel) < Red(allLights, farPixel) - 20);

		// Full clusters keep their most relevant lights the same way, on the GPU-driven path (which ranks the lights of a full
		// cluster on the GPU) and the CPU path (which sorts its lights).
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			CAPTURE(static_cast<int>(mode));
			SceneRendererSpecification tightClusters;
			tightClusters.GPUDriven = mode;
			tightClusters.LightClusterGrid = glm::uvec3(1);
			tightClusters.MaxLightsPerCluster = 1;
			SceneRenderer tight(tightClusters);
			tight.SetViewportSize(size, size);
			const ReadbackImage oneLightPerCluster = RenderToImage(tight, scene, camera);
			CHECK(GetLightCounts(tight).Lights == 2);
			CHECK(MaxDifference(oneLightPerCluster, oneLight) <= 1);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The GPU-driven path draws every light in view, beyond the CPU path's MaxLights")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddFloor(scene, assets, 80.0f);
		// 10,000 small lights over the floor, all in view from above.
		constexpr uint32_t c_Side = 100;
		for (uint32_t index = 0; index < c_Side * c_Side; index++)
		{
			const glm::vec3 position(static_cast<float>(index % c_Side) * 0.6f - 29.7f, 0.2f, static_cast<float>(index / c_Side) * 0.6f - 29.7f);
			AddPointLight(scene, position, glm::vec3(1.0f), 1.0f, 0.5f);
		}
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 70.0f, 0.0f), glm::vec3(0.0f));
		constexpr uint32_t c_ViewSize = 128;
		SceneRenderer gpuPath;
		gpuPath.SetViewportSize(c_ViewSize, c_ViewSize);
		REQUIRE(gpuPath.GetSpecification().MaxLights == 4096);
		SceneRendererSpecification cpuSpecification;
		cpuSpecification.GPUDriven = GPUDrivenMode::Off;
		SceneRenderer cpuPath(cpuSpecification);
		cpuPath.SetViewportSize(c_ViewSize, c_ViewSize);

		const ReadbackImage gpuImage = RenderToImage(gpuPath, scene, camera);
		const ReadbackImage cpuImage = RenderToImage(cpuPath, scene, camera);
		const LightCounts gpuCounts = GetLightCounts(gpuPath);
		CHECK(gpuCounts.Lights == c_Side * c_Side);
		CHECK(gpuCounts.CulledLights == 0);
		CHECK(gpuCounts.DroppedLights == 0);
		const LightCounts cpuCounts = GetLightCounts(cpuPath);
		CHECK(cpuCounts.Lights == 4096);
		CHECK(cpuCounts.DroppedLights == c_Side * c_Side - 4096);
		// The lights the CPU path left out light the floor on the GPU-driven path: it is brighter.
		uint64_t gpuSum = 0;
		uint64_t cpuSum = 0;
		for (uint32_t y = 0; y < c_ViewSize; y++)
		{
			for (uint32_t x = 0; x < c_ViewSize; x++)
			{
				gpuSum += static_cast<uint64_t>(Red(gpuImage, x, y));
				cpuSum += static_cast<uint64_t>(Red(cpuImage, x, y));
			}
		}
		CHECK(gpuSum > cpuSum + cpuSum / 10);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Orthographic cameras view every pixel along the same direction")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		MaterialProperties glossy;
		glossy.BaseColor = glm::vec4(0.05f, 0.05f, 0.05f, 1.0f);
		glossy.Roughness = 0.2f;

		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::QuadMesh, assets.AddMaterial(glossy), glm::vec3(0.0f), "Wall").GetComponent<TransformComponent>().Scale = glm::vec3(10.0f);
		// The light comes from behind the camera: every pixel mirrors it straight back.
		AddSun(scene, glm::vec3(0.0f, 0.0f, -1.0f), 1.0f, false);

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = OrthographicLookAt(glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f), 6.0f);
		const ReadbackImage image = RenderToImage(renderer, scene, camera);
		const int center = Red(image, c_Size / 2, c_Size / 2);
		CHECK(center > 150);
		CHECK(std::abs(Red(image, 4, c_Size / 2) - center) <= 2);
		CHECK(std::abs(Red(image, c_Size / 2, c_Size - 4) - center) <= 2);

		// Screen-space ambient occlusion sees a flat floor as open, wherever it is on screen.
		Scene floorScene;
		AddNeutralPostProcess(floorScene).AmbientOcclusion = true;
		AddMesh(floorScene, BuiltinAssets::PlaneMesh, UUID::Null(), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(40.0f);
		renderer.Render(floorScene, OrthographicLookAt(glm::vec3(0.0f, 5.0f, 5.0f), glm::vec3(0.0f), 8.0f));
		ReadbackImage occlusion;
		REQUIRE(Renderer::ReadTexture(renderer.GetAmbientOcclusionTexture(), occlusion));
		float darkest = 1.0f;
		for (uint32_t y = 0; y < c_Size; y++)
		{
			for (uint32_t x = 0; x < c_Size; x++)
				darkest = std::min(darkest, ReadOcclusionTexel(occlusion, glm::uvec2(x, y)));
		}
		CHECK(darkest > 0.95f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Environment filtering conserves energy in every mip and face, and the BRDF lookup table is plausible")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle uniform = assets.Add(CreateEnvironmentTexture(glm::vec3(2.0f), glm::vec3(2.0f)), "UniformSky");

		Scene scene;
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().EnvironmentMap = uniform;
		SceneRenderer renderer;
		// Both prefiltered sizes (RendererQualitySettings::EnvironmentResolution: Medium's 256, High's 512, whose second and
		// third levels take fewer samples).
		for (const uint32_t size : { 512u, 256u })
		{
			CAPTURE(size);
			RendererQualitySettings quality = RendererQuality::GetPreset(RendererQualityPreset::Medium);
			quality.Preset = RendererQualityPreset::Custom;
			quality.EnvironmentResolution = size;
			renderer.SetQuality(quality);
			renderer.SetViewportSize(c_Size, c_Size);
			REQUIRE(renderer.Render(scene, LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f))));
			CHECK(renderer.GetStats().EnvironmentLighting);
			REQUIRE(renderer.GetIrradianceMap());
			REQUIRE(renderer.GetPrefilteredMap());
			CHECK(renderer.GetPrefilteredMap()->getDesc().width == size);
			CHECK(renderer.GetPrefilteredMap()->getDesc().mipLevels == 6);

			// A uniform environment stays uniform under every normalized filter: each face and mip of the radiance cube,
			// the irradiance map and every roughness level of the prefiltered map.
			for (nvrhi::ITexture* texture : { renderer.GetEnvironmentCube(), renderer.GetIrradianceMap(), renderer.GetPrefilteredMap() })
			{
				const nvrhi::TextureDesc& desc = texture->getDesc();
				CAPTURE(desc.debugName);
				CHECK(desc.arraySize == 6);
				for (uint32_t mip = 0; mip < desc.mipLevels; mip++)
				{
					for (uint32_t face = 0; face < 6; face++)
					{
						CAPTURE(mip);
						CAPTURE(face);
						ReadbackImage image;
						REQUIRE(Renderer::ReadTexture(texture, image, mip, face));
						CHECK(image.Width == std::max(desc.width >> mip, 1u));
						CHECK(image.Height == std::max(desc.height >> mip, 1u));
						for (uint32_t y = 0; y < image.Height; y += std::max(1u, image.Height / 4))
						{
							for (uint32_t x = 0; x < image.Width; x += std::max(1u, image.Width / 4))
							{
								const glm::vec4 texel = ReadHalfTexel(image, x, y);
								CHECK(texel.r == doctest::Approx(2.0f).epsilon(0.01));
								CHECK(texel.b == doctest::Approx(2.0f).epsilon(0.01));
							}
						}
						// The last texel too: a level dispatched for a smaller size leaves its far corner unwritten.
						const glm::vec4 corner = ReadHalfTexel(image, image.Width - 1, image.Height - 1);
						CHECK(corner.r == doctest::Approx(2.0f).epsilon(0.01));
					}
				}
			}
			ReadbackImage outOfRange;
			CHECK_FALSE(Renderer::ReadTexture(renderer.GetPrefilteredMap(), outOfRange, 6, 0));
			CHECK_FALSE(Renderer::ReadTexture(renderer.GetPrefilteredMap(), outOfRange, 0, 6));
		}

		ReadbackImage lut;
		REQUIRE(Renderer::ReadTexture(renderer.GetBRDFLut(), lut));
		auto lutAt = [&](float NoV, float roughness)
		{
			uint16_t texel[2];
			const uint32_t x = std::min(lut.Width - 1, static_cast<uint32_t>(NoV * static_cast<float>(lut.Width)));
			const uint32_t y = std::min(lut.Height - 1, static_cast<uint32_t>(roughness * static_cast<float>(lut.Height)));
			std::memcpy(texel, lut.Pixels.data() + (static_cast<size_t>(y) * lut.Width + x) * lut.BytesPerPixel, sizeof(texel));
			return glm::vec2(glm::unpackHalf1x16(texel[0]), glm::unpackHalf1x16(texel[1]));
		};
		// A smooth surface seen head-on reflects F0 exactly; rough surfaces at grazing angles lose energy.
		const glm::vec2 smooth = lutAt(1.0f, 0.0f);
		CHECK(smooth.x == doctest::Approx(1.0f).epsilon(0.03));
		CHECK(smooth.y == doctest::Approx(0.0f).epsilon(0.03));
		const glm::vec2 rough = lutAt(0.1f, 1.0f);
		CHECK(rough.x + rough.y < 0.9f);
		CHECK(rough.x >= 0.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Rougher prefiltered levels blur the environment")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle environment = assets.Add(CreateEnvironmentTexture(glm::vec3(1.0f), glm::vec3(0.0f)), "HalfSky");

		Scene scene;
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().EnvironmentMap = environment;
		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		REQUIRE(renderer.Render(scene, LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f))));

		// On the +X face, row 0 looks just above the horizon and the bottom row just below it. The sharp level keeps
		// the step between sky and ground; rough levels blend them, symmetrically around the horizon.
		nvrhi::ITexture* prefiltered = renderer.GetPrefilteredMap();
		float previousContrast = 2.0f;
		for (uint32_t mip = 0; mip < prefiltered->getDesc().mipLevels; mip++)
		{
			CAPTURE(mip);
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(prefiltered, image, mip, 0));
			const uint32_t centerX = image.Width / 2;
			const float aboveHorizon = ReadHalfTexel(image, centerX, image.Height / 2 - 1).g;
			const float belowHorizon = ReadHalfTexel(image, centerX, image.Height / 2).g;
			CHECK(aboveHorizon > belowHorizon);
			CHECK(aboveHorizon + belowHorizon == doctest::Approx(1.0f).epsilon(0.05)); // Energy is only moved, never lost
			const float top = ReadHalfTexel(image, centerX, 0).g;
			const float bottom = ReadHalfTexel(image, centerX, image.Height - 1).g;
			const float contrast = top - bottom;
			CHECK(contrast <= previousContrast + 0.01f);
			previousContrast = contrast;
			if (mip == 0)
				CHECK(contrast > 0.95f);
		}
		CHECK(previousContrast < 0.8f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Image-based lighting shades surfaces from the environment and shows it as background")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle environment = assets.Add(CreateEnvironmentTexture(glm::vec3(0.2f, 0.4f, 1.0f), glm::vec3(0.05f, 0.03f, 0.01f)), "TwoToneSky");

		Scene scene;
		AddNeutralPostProcess(scene);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.EnvironmentMap = environment;
		AddMesh(scene, BuiltinAssets::SphereMesh, UUID::Null(), glm::vec3(0.0f), "Sphere");

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f));
		ReadbackImage image = RenderToImage(renderer, scene, camera);

		// The upper half of the sphere faces the bright blue sky, the lower half the dark ground.
		const glm::u8vec4 upper = GetPixelRGBA8(image, c_Size / 2, c_Size / 2 - 10);
		const glm::u8vec4 lower = GetPixelRGBA8(image, c_Size / 2, c_Size / 2 + 10);
		CHECK(upper.b > lower.b + 40);
		CHECK(upper.b > upper.r);
		// Background above the horizon is the sky color (sRGB of 0.2, 0.4, 1.0).
		const glm::u8vec4 background = GetPixelRGBA8(image, 2, 2);
		CHECK(std::abs(background.r - 124) <= 6);
		CHECK(std::abs(background.g - 170) <= 6);
		CHECK(background.b >= 250);

		// Without the background the camera's clear color shows; the sphere stays lit.
		sky.ShowBackground = false;
		image = RenderToImage(renderer, scene, camera);
		CHECK(GetPixelRGBA8(image, 2, 2) == glm::u8vec4(0, 0, 0, 255));
		CHECK(GetPixelRGBA8(image, c_Size / 2, c_Size / 2 - 10) == upper);

		// Intensity scales the lighting; removing the environment falls back to the constant ambient.
		sky.Intensity = 0.0f;
		image = RenderToImage(renderer, scene, camera);
		CHECK(GetPixelRGBA8(image, c_Size / 2, c_Size / 2 - 10).b < upper.b);
		sky.EnvironmentMap = UUID::Null();
		renderer.Render(scene, camera);
		CHECK_FALSE(renderer.GetStats().EnvironmentLighting);
		CHECK(renderer.GetEnvironmentCube() == nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Switching the environment map relights the scene")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle reddish = assets.Add(CreateEnvironmentTexture(glm::vec3(1.0f, 0.1f, 0.1f), glm::vec3(1.0f, 0.1f, 0.1f)), "RedSky");
		const AssetHandle bluish = assets.Add(CreateEnvironmentTexture(glm::vec3(0.1f, 0.1f, 1.0f), glm::vec3(0.1f, 0.1f, 1.0f)), "BlueSky");

		Scene scene;
		AddNeutralPostProcess(scene);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.EnvironmentMap = reddish;
		AddMesh(scene, BuiltinAssets::SphereMesh, UUID::Null(), glm::vec3(0.0f), "Sphere");

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f));
		ReadbackImage image = RenderToImage(renderer, scene, camera);
		const glm::u8vec4 redSphere = GetPixelRGBA8(image, c_Size / 2, c_Size / 2);
		const glm::u8vec4 redBackground = GetPixelRGBA8(image, 2, 2);
		CHECK(redSphere.r > redSphere.b + 60);
		CHECK(redBackground.r > redBackground.b + 60);
		nvrhi::ITexture* firstCube = renderer.GetEnvironmentCube();

		sky.EnvironmentMap = bluish;
		image = RenderToImage(renderer, scene, camera);
		CHECK(renderer.GetEnvironmentCube() != firstCube);
		const glm::u8vec4 blueSphere = GetPixelRGBA8(image, c_Size / 2, c_Size / 2);
		const glm::u8vec4 blueBackground = GetPixelRGBA8(image, 2, 2);
		CHECK(blueSphere.b > blueSphere.r + 60);
		CHECK(blueBackground.b > blueBackground.r + 60);
		// Symmetric environments: swapping them swaps the channels.
		CHECK(std::abs(blueSphere.b - redSphere.r) <= 2);

		sky.EnvironmentMap = reddish;
		image = RenderToImage(renderer, scene, camera);
		CHECK(GetPixelRGBA8(image, c_Size / 2, c_Size / 2) == redSphere);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A white furnace keeps a rough metal's light at every roughness")
	{
		// Multiple-scattering compensation (PBR.slang's GetSpecularEnergy): a white metal (F0 = 1) reflects all the light it
		// receives at every roughness; 0.6.0's single-scattering lobe kept 0.31 of it for silver at roughness 1.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle sky = assets.Add(CreateEnvironmentTexture(glm::vec3(1.0f), glm::vec3(1.0f)), "Furnace");
		for (const float roughness : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f })
		{
			CAPTURE(roughness);
			const FurnaceReading white = RenderFurnace(assets, sky, FurnaceMetal(glm::vec3(1.0f), roughness));
			for (const glm::vec3& value : { white.Center, white.Rim })
			{
				CHECK(value.r >= 0.97f);
				CHECK(value.r <= 1.03f);
				CHECK(value.g >= 0.97f);
				CHECK(value.g <= 1.03f);
			}
		}

		// The look-dev furnace's silver (0.95) keeps at least 0.9 of its F0 at roughness 1.
		const FurnaceReading silver = RenderFurnace(assets, sky, FurnaceMetal(glm::vec3(0.95f), 1.0f));
		CHECK(silver.Center.g >= 0.9f * 0.95f);
		CHECK(silver.Rim.g >= 0.9f * 0.95f);

		// A colored metal keeps less: each further bounce absorbs 1 - F0 of the light. Copper's channels follow the formula
		// with the table read back at the pixel (NoV 1, roughness 1).
		SceneRendererSpecification specification;
		specification.TextureStreaming = false;
		SceneRenderer copperRenderer(specification);
		const glm::vec3 copper(0.95f, 0.64f, 0.54f);
		const FurnaceReading reading = RenderFurnace(assets, sky, FurnaceMetal(copper, 1.0f), &copperRenderer);
		const glm::vec2 dfg = ReadRoughBRDF(copperRenderer);
		const float albedo = dfg.x + dfg.y;
		CAPTURE(albedo);
		for (int channel = 0; channel < 3; channel++)
		{
			CAPTURE(channel);
			const float f0 = copper[channel];
			const float expected = (f0 * dfg.x + dfg.y) * (1.0f + f0 * (1.0f / albedo - 1.0f));
			CHECK(reading.Center[channel] == doctest::Approx(expected).epsilon(0.03));
		}

		// A white dielectric: diffuse gets what specular leaves.
		MaterialProperties dielectric;
		dielectric.BaseColor = glm::vec4(1.0f);
		dielectric.Roughness = 1.0f;
		const FurnaceReading plastic = RenderFurnace(assets, sky, dielectric);
		for (const glm::vec3& value : { plastic.Center, plastic.Rim })
		{
			CHECK(value.g >= 0.97f);
			CHECK(value.g <= 1.03f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The furnace keeps a dielectric's light at every IOR, and its reflectance is the IOR's")
	{
		// A dielectric reflects head-on what its IOR gives (MaterialGPU::GetDielectricF0: water 0.02, glass 0.04, 3 0.25): a black
		// one shows that reflectance alone (the split sum compensated for multiple scattering, at the pixel's NoV 1 and roughness
		// 1), and a white one still reflects the whole furnace, diffuse taking what specular leaves. 0.7.0 reflected 0.04 at every
		// IOR.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle sky = assets.Add(CreateEnvironmentTexture(glm::vec3(1.0f), glm::vec3(1.0f)), "Furnace");
		SceneRendererSpecification specification;
		specification.TextureStreaming = false;
		SceneRenderer renderer(specification);
		for (const float ior : { 1.0f, 1.33f, 1.5f, 2.0f, 3.0f })
		{
			CAPTURE(ior);
			MaterialProperties white;
			white.BaseColor = glm::vec4(1.0f);
			white.Roughness = 1.0f;
			white.IOR = ior;
			const FurnaceReading lit = RenderFurnace(assets, sky, white, &renderer);
			for (const glm::vec3& value : { lit.Center, lit.Rim })
			{
				CHECK(value.g >= 0.97f);
				CHECK(value.g <= 1.03f);
			}
			MaterialProperties black = white;
			black.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
			const FurnaceReading reflected = RenderFurnace(assets, sky, black, &renderer);
			const glm::vec2 dfg = ReadRoughBRDF(renderer);
			const float f0 = MaterialGPU::GetDielectricF0(black);
			const float expected = (f0 * dfg.x + dfg.y) * (1.0f + f0 * (1.0f / (dfg.x + dfg.y) - 1.0f));
			CAPTURE(f0);
			CAPTURE(dfg);
			CHECK(reflected.Center.g == doctest::Approx(expected).epsilon(0.03).scale(0.0)); // Relative: the values are small
			MESSAGE(fmt::format("Furnace at IOR {}: F0 {:.5f}, white {:.4f} (rim {:.4f}), black {:.5f} (expected {:.5f})", ior, f0, lit.Center.g, lit.Rim.g,
				reflected.Center.g, expected));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Direct light's specular is compensated as image light's")
	{
		// A white metal plane (F0 = 1, roughness 1) facing an orthographic camera and a sun along its normal: NoL = NoV = NoH =
		// VoH = 1, so GGX's D is 1 / pi and the correlated Smith visibility 1 / 4; the compensation divides by the table's
		// directional albedo there.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		constexpr float c_Illuminance = 10.0f;
		for (GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			Scene scene;
			AddNeutralPostProcess(scene);
			scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
			AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(FurnaceMetal(glm::vec3(1.0f), 1.0f)), glm::vec3(0.0f), "Plane")
				.GetComponent<TransformComponent>().Scale = glm::vec3(10.0f);
			AddSun(scene, glm::vec3(0.0f, -1.0f, 0.0f), c_Illuminance, false);
			SceneRendererSpecification specification;
			specification.TextureStreaming = false;
			specification.GPUDriven = mode;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			REQUIRE(renderer.Render(scene, OrthographicLookAt(glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(0.0f), 2.0f)));
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
			const glm::vec2 dfg = ReadRoughBRDF(renderer);
			const float expected = (1.0f / glm::pi<float>()) * 0.25f * c_Illuminance / (dfg.x + dfg.y);
			CAPTURE(dfg);
			CHECK(ReadHDRPixel(image, c_Size / 2, c_Size / 2).g == doctest::Approx(expected).epsilon(0.02));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Without the specular energy compensation a rough metal keeps only the single-scattering lobe's light")
	{
		// SceneRendererSpecification::SpecularEnergyCompensation, which only the editor's captures turn off (the book's furnace
		// pair): image light and direct light lose what single scattering loses, the split sum's directional albedo at the pixel.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle sky = assets.Add(CreateEnvironmentTexture(glm::vec3(1.0f), glm::vec3(1.0f)), "Furnace");
		SceneRendererSpecification specification;
		specification.TextureStreaming = false;
		specification.SpecularEnergyCompensation = false;
		SceneRenderer single(specification);
		const FurnaceReading reading = RenderFurnace(assets, sky, FurnaceMetal(glm::vec3(1.0f), 1.0f), &single);
		const glm::vec2 dfg = ReadRoughBRDF(single);
		CAPTURE(dfg);
		CHECK(dfg.x + dfg.y < 0.9f);
		CHECK(reading.Center.g == doctest::Approx(dfg.x + dfg.y).epsilon(0.03));
		// The compensated renderer keeps the furnace's light.
		CHECK(RenderFurnace(assets, sky, FurnaceMetal(glm::vec3(1.0f), 1.0f)).Center.g >= 0.97f);

		// Direct light: the plane of "Direct light's specular is compensated as image light's", without the division.
		constexpr float c_Illuminance = 10.0f;
		Scene scene;
		AddNeutralPostProcess(scene);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
		AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(FurnaceMetal(glm::vec3(1.0f), 1.0f)), glm::vec3(0.0f), "Plane")
			.GetComponent<TransformComponent>().Scale = glm::vec3(10.0f);
		AddSun(scene, glm::vec3(0.0f, -1.0f, 0.0f), c_Illuminance, false);
		single.SetViewportSize(c_Size, c_Size);
		REQUIRE(single.Render(scene, OrthographicLookAt(glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(0.0f), 2.0f)));
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(single.GetHDRTexture(), image));
		CHECK(ReadHDRPixel(image, c_Size / 2, c_Size / 2).g == doctest::Approx((1.0f / glm::pi<float>()) * 0.25f * c_Illuminance).epsilon(0.02));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A clear coat over a white metal keeps the furnace's light")
	{
		// The coat reflects what it takes from the base: with both compensated, the furnace's light stays 1.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle sky = assets.Add(CreateEnvironmentTexture(glm::vec3(1.0f), glm::vec3(1.0f)), "Furnace");
		MaterialProperties coated = FurnaceMetal(glm::vec3(1.0f), 1.0f);
		coated.Clearcoat = 1.0f;
		coated.ClearcoatRoughness = 1.0f;
		const FurnaceReading reading = RenderFurnace(assets, sky, coated);
		for (const glm::vec3& value : { reading.Center, reading.Rim })
		{
			CHECK(value.g >= 0.97f);
			CHECK(value.g <= 1.03f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A sized sun widens its highlight to its disk and keeps its light")
	{
		// A white mirror sphere (roughness 0) shows the sun's disk at its angular size (DirectionalLightComponent::ShadowSoftness,
		// the angular diameter), the same light spread wider. Before the disk's lobe a sun of any size was a pin dot of a
		// half-peak radius of 0.15 degrees.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::SphereMesh));
		const AssetHandle mirror = assets.AddMaterial(FurnaceMetal(glm::vec3(1.0f), 0.0f));
		constexpr float c_WholeView = 1.1f;

		// (a) The whole sphere in view: a 5 and a 10 degree disk reflect the same light. A disk under about 2 degrees is not
		// resolved at this size, which is why these two are compared.
		const Highlight five = RenderSunHighlight(mirror, 5.0f, glm::vec2(0.0f), c_WholeView);
		const Highlight ten = RenderSunHighlight(mirror, 10.0f, glm::vec2(0.0f), c_WholeView);
		CAPTURE(five.Sum);
		CAPTURE(ten.Sum);
		REQUIRE(five.Sum > 0.0);
		CHECK(ten.Sum == doctest::Approx(five.Sum).epsilon(0.05));
		CHECK(ten.Peak < 0.5f * five.Peak);

		// (b) The 10 degree disk's half-peak cone has its radius, 5 degrees.
		const double tenRadius = glm::degrees(GetMirrorConeRadius(ten.HalfPeakPixels, c_WholeView));
		CAPTURE(tenRadius);
		CHECK(tenRadius >= 0.8 * 5.0);
		CHECK(tenRadius <= 1.25 * 5.0);

		// (c) The midday sun (0.53 degrees) seen over 0.1 world units around the highlight (the normal halfway between the view and
		// the sun, 15 degrees off the view axis), where its half-peak cone covers about 110 pixels: a radius of 0.265 degrees.
		const glm::vec2 highlightCenter(0.5f * std::sin(glm::radians(15.0f)), 0.0f);
		constexpr float c_NarrowView = 0.1f;
		const Highlight sun = RenderSunHighlight(mirror, 0.53f, highlightCenter, c_NarrowView);
		const double sunRadius = glm::degrees(GetMirrorConeRadius(sun.HalfPeakPixels, c_NarrowView));
		CAPTURE(sun.HalfPeakPixels);
		CAPTURE(sunRadius);
		CHECK(sun.Peak < 60000.0f); // Below the HDR target's clamp: the half maximum is the lobe's
		CHECK(sunRadius >= 0.8 * 0.265);
		CHECK(sunRadius <= 1.25 * 0.265);
		// A point-like sun keeps the smallest roughness's pin dot.
		const Highlight point = RenderSunHighlight(mirror, 0.0f, highlightCenter, c_NarrowView);
		const double pointRadius = glm::degrees(GetMirrorConeRadius(point.HalfPeakPixels, c_NarrowView));
		CAPTURE(pointRadius);
		CHECK(pointRadius < 0.7 * sunRadius);

		// (d) The same on an opaque dielectric (black, so only its highlight shows): the disk sizes every surface's highlight.
		MaterialProperties dielectric;
		dielectric.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		dielectric.Metallic = 0.0f;
		dielectric.Roughness = 0.0f;
		const AssetHandle glossy = assets.AddMaterial(dielectric);
		const double glossyRadius = glm::degrees(GetMirrorConeRadius(RenderSunHighlight(glossy, 0.53f, highlightCenter, c_NarrowView).HalfPeakPixels,
			c_NarrowView));
		const double glossyPointRadius = glm::degrees(GetMirrorConeRadius(RenderSunHighlight(glossy, 0.0f, highlightCenter, c_NarrowView).HalfPeakPixels,
			c_NarrowView));
		MESSAGE(fmt::format("Sun highlights: sums at 5 and 10 degrees {:.1f}, {:.1f}; half-peak radius at 10 degrees {:.3f} deg, at 0.53 {:.4f} deg "
			"(point {:.4f}), on a dielectric {:.4f} deg (point {:.4f})", five.Sum, ten.Sum, tenRadius, sunRadius, pointRadius, glossyRadius, glossyPointRadius));
		CHECK(glossyRadius == doctest::Approx(sunRadius).epsilon(0.05));
		CHECK(glossyPointRadius < 0.7 * glossyRadius);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A point light's source radius widens its highlight to the bulb's mirror image and keeps its light")
	{
		// A white mirror plane under a point light of PointLightComponent::SourceRadius shows the bulb's mirror image at its size, the
		// same light spread wider; its diffuse light and its shadows do not change. Before the radius every bulb's highlight was the
		// smallest roughness's pin dot.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		for (const AssetHandle mesh : { BuiltinAssets::PlaneMesh, BuiltinAssets::SphereMesh, BuiltinAssets::CubeMesh })
			REQUIRE(assets.Manager->LoadAssetSync(mesh));
		const AssetHandle mirror = assets.AddMaterial(FurnaceMetal(glm::vec3(1.0f), 0.0f));
		constexpr float c_Intensity = 1.0f; // The point form's peak (about 20,000) stays below the HDR target's clamp

		// (a) Seen from straight above, the half-peak area is the bulb's mirror image's (a sphere of its radius 1 m below the
		// plane): for a flat mirror the lobe's half maximum falls on that image's edge. A point is a pin dot.
		std::string report = "Bulb highlights:";
		for (const float radius : { 0.05f, 0.1f })
		{
			CAPTURE(radius);
			const Highlight sized = RenderBulbHighlight(assets, mirror, radius, c_Intensity);
			const double ratio = static_cast<double>(sized.HalfPeakPixels) / GetBulbImagePixels(radius);
			report += fmt::format(" radius {} half-peak {} px, {:.3f} of the mirror image, peak {:.1f};", radius, sized.HalfPeakPixels, ratio, sized.Peak);
			CHECK(ratio >= 0.64);
			CHECK(ratio <= 1.56);
		}
		const Highlight point = RenderBulbHighlight(assets, mirror, 0.0f, c_Intensity);
		const double pointRatio = static_cast<double>(point.HalfPeakPixels) / GetBulbImagePixels(0.05f);
		report += fmt::format(" a point {} px ({:.4f} of a 0.05 m bulb's image), peak {:.1f};", point.HalfPeakPixels, pointRatio, point.Peak);
		CHECK(point.Peak < 60000.0f);
		CHECK(pointRatio < 0.25);

		// (b) The light it reflects: a distant bulb on a mirror sphere seen orthographically, as the sun's disk (projected area maps
		// to reflected solid angle uniformly, so the whole highlight is in view), spans 5 and 10 degrees at 20 m.
		const auto radiusFor = [](float degrees) { return 20.0f * std::sin(glm::radians(degrees) * 0.5f); };
		const Highlight five = RenderDistantBulbHighlight(mirror, radiusFor(5.0f));
		const Highlight ten = RenderDistantBulbHighlight(mirror, radiusFor(10.0f));
		const double tenRadius = glm::degrees(GetMirrorConeRadius(ten.HalfPeakPixels, 1.1f));
		report += fmt::format(" distant sums at 5 and 10 degrees {:.1f}, {:.1f}, half-peak radius at 10 degrees {:.3f} deg;", five.Sum, ten.Sum, tenRadius);
		REQUIRE(five.Sum > 0.0);
		CHECK(ten.Sum == doctest::Approx(five.Sum).epsilon(0.05));
		CHECK(tenRadius >= 0.8 * 5.0);
		CHECK(tenRadius <= 1.25 * 5.0);

		// (d) A matte dielectric's light is the same at a radius of 0 and 0.1 (diffuse unchanged; its rough specular widens by
		// a thousandth).
		MaterialProperties matte;
		matte.BaseColor = glm::vec4(0.5f, 0.5f, 0.5f, 1.0f);
		matte.Roughness = 1.0f;
		const AssetHandle matteMaterial = assets.AddMaterial(matte);
		const Highlight mattePoint = RenderBulbHighlight(assets, matteMaterial, 0.0f, c_Intensity);
		const Highlight matteSized = RenderBulbHighlight(assets, matteMaterial, 0.1f, c_Intensity);
		report += fmt::format(" matte sums {:.3f}, {:.3f};", mattePoint.Sum, matteSized.Sum);
		REQUIRE(mattePoint.Sum > 0.0);
		CHECK(matteSized.Sum == doctest::Approx(mattePoint.Sum).epsilon(0.005));

		// (e) Its shadows are the same: the local shadow atlas holds the same depths at both radii.
		ReadbackImage pointAtlas;
		ReadbackImage sizedAtlas;
		RenderBulbHighlight(assets, mirror, 0.0f, c_Intensity, &pointAtlas);
		RenderBulbHighlight(assets, mirror, 0.1f, c_Intensity, &sizedAtlas);
		REQUIRE(pointAtlas.Pixels.size() == sizedAtlas.Pixels.size());
		REQUIRE_FALSE(pointAtlas.Pixels.empty());
		CHECK(std::count_if(pointAtlas.Pixels.begin(), pointAtlas.Pixels.end(), [](uint8_t byte) { return byte != 0; }) > 0);
		CHECK(pointAtlas.Pixels == sizedAtlas.Pixels);
		MESSAGE(report);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
