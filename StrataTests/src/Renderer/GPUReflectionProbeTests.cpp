#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TAATestUtils.h"
#include "Renderer/TextureStreamingTestUtils.h"
#include "Strata/Asset/RuntimeAssetManager.h"
#include "Strata/Renderer/ReflectionProbePreload.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/TextureFormat.h"
#include "Strata/Renderer/TextureStreamer.h"
#include "Strata/Scene/SceneWorkBudget.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/packing.hpp>
#include <glm/gtc/quaternion.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = c_SceneTestSize;

	// An equirectangular HDR capture (RGBA16F, with its levels) whose radiance in each direction `radiance` gives; the
	// directions follow the engine's mapping (Include/IBL.slang's DirectionToEquirect).
	Ref<Texture> CreateCapture(const std::function<glm::vec3(const glm::vec3&)>& radiance, uint32_t width = 256)
	{
		const uint32_t height = width / 2;
		TextureMip level0;
		level0.Width = width;
		level0.Height = height;
		level0.Data.resize(static_cast<size_t>(width) * height * 8);
		for (uint32_t y = 0; y < height; y++)
		{
			const float theta = (static_cast<float>(y) + 0.5f) / static_cast<float>(height) * glm::pi<float>();
			for (uint32_t x = 0; x < width; x++)
			{
				const float phi = ((static_cast<float>(x) + 0.5f) / static_cast<float>(width) - 0.5f) * glm::two_pi<float>();
				const glm::vec3 direction(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi));
				const glm::vec3 color = radiance(direction);
				const uint16_t texel[4] = { glm::packHalf1x16(color.r), glm::packHalf1x16(color.g), glm::packHalf1x16(color.b), glm::packHalf1x16(1.0f) };
				std::memcpy(level0.Data.data() + (static_cast<size_t>(y) * width + x) * sizeof(texel), texel, sizeof(texel));
			}
		}
		std::vector<TextureMip> mips = { level0 };
		REQUIRE(TextureUtils::GenerateMips(mips, TextureFormat::RGBA16F, false));
		TextureSpecification specification;
		specification.Format = TextureFormat::RGBA16F;
		specification.Wrap = TextureWrap::Clamp;
		Ref<Texture> texture = Texture::Create(specification, std::move(mips));
		REQUIRE(texture);
		return texture;
	}

	AssetHandle AddCapture(SceneTestAssets& assets, const glm::vec3& color)
	{
		return assets.Add(CreateCapture([color](const glm::vec3&) { return color; }, 64), "Capture");
	}

	Entity AddProbe(Scene& scene, AssetHandle capture, const glm::vec3& position, const glm::vec3& extents, float blend = 0.0f, int32_t priority = 0)
	{
		Entity entity = scene.CreateEntity("Probe");
		entity.GetComponent<TransformComponent>().Translation = position;
		ReflectionProbeComponent& probe = entity.AddComponent<ReflectionProbeComponent>();
		probe.Capture = capture;
		probe.Extents = extents;
		probe.BlendDistance = blend;
		probe.Priority = priority;
		return entity;
	}

	// A smooth mirror ball (metallic, roughness 0) of radius 0.5.
	Entity AddMirrorBall(Scene& scene, SceneTestAssets& assets, const glm::vec3& position)
	{
		MaterialProperties mirror;
		mirror.BaseColor = glm::vec4(1.0f);
		mirror.Metallic = 1.0f;
		mirror.Roughness = 0.0f;
		Entity ball = AddMesh(scene, BuiltinAssets::SphereMesh, assets.AddMaterial(mirror), position, "Mirror");
		ball.GetComponent<MeshRendererComponent>().CastShadows = false;
		return ball;
	}

	// The linear value of an 8-bit sRGB channel.
	float ToLinear(uint8_t value)
	{
		const float encoded = static_cast<float>(value) / 255.0f;
		return encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
	}

	glm::vec3 LinearPixel(const ReadbackImage& image, const glm::uvec2& pixel)
	{
		const glm::u8vec4 color = GetPixelRGBA8(image, pixel.x, pixel.y);
		return glm::vec3(ToLinear(color.r), ToLinear(color.g), ToLinear(color.b));
	}

	// The irradiance over pi a surface facing `normal` receives from the radiance `radiance` gives, integrated by brute force over
	// the directions of an equirectangular grid `width` texels across (CreateCapture's), each weighted by its solid angle and
	// clamped cosine.
	glm::vec3 IntegrateIrradiance(const std::function<glm::vec3(const glm::vec3&)>& radiance, const glm::vec3& normal, uint32_t width)
	{
		const uint32_t height = width / 2;
		const double rowAngle = glm::pi<double>() / static_cast<double>(height);
		const double columnAngle = glm::two_pi<double>() / static_cast<double>(width);
		glm::dvec3 sum(0.0);
		for (uint32_t y = 0; y < height; y++)
		{
			const double theta = (static_cast<double>(y) + 0.5) * rowAngle;
			for (uint32_t x = 0; x < width; x++)
			{
				const double phi = ((static_cast<double>(x) + 0.5) / static_cast<double>(width) - 0.5) * glm::two_pi<double>();
				const glm::dvec3 direction(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi));
				const double cosine = glm::dot(glm::dvec3(normal), direction);
				if (cosine > 0.0)
					sum += glm::dvec3(radiance(glm::vec3(direction))) * (cosine * std::sin(theta) * rowAngle * columnAngle);
			}
		}
		return glm::vec3(sum / glm::pi<double>());
	}

	// The rotation that turns +Z into the unit vector `normal`.
	glm::quat RotationFromZ(const glm::vec3& normal)
	{
		const glm::vec3 z(0.0f, 0.0f, 1.0f);
		const float cosine = glm::dot(z, normal);
		if (cosine < -0.9999f)
			return glm::angleAxis(glm::pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
		return glm::normalize(glm::quat(1.0f + cosine, glm::cross(z, normal)));
	}

	// A room's capture lit through a small window: 24 degrees wide and 20 high toward +X, from the horizon up, of radiance 30;
	// walls 0.04, the floor 0.06. The window holds about 88% of the light, as Room 1's brightest 1% of texels hold 90%.
	glm::vec3 WindowRadiance(const glm::vec3& direction)
	{
		const float elevation = glm::degrees(std::asin(std::clamp(direction.y, -1.0f, 1.0f)));
		const float azimuth = glm::degrees(std::atan2(direction.z, direction.x));
		if (std::abs(azimuth) < 12.0f && elevation >= 0.0f && elevation <= 20.0f)
			return glm::vec3(30.0f);
		return glm::vec3(direction.y < 0.0f ? 0.06f : 0.04f);
	}

	// The diffuse view's light at the image's center (a 3 x 3 mean) of a matte cube whose face is turned toward `normal`,
	// seen head-on along it.
	glm::vec3 MeasureFace(SceneRenderer& renderer, Scene& scene, Entity cube, const glm::vec3& normal)
	{
		SceneRenderOptions options;
		options.LightingView = SceneLightingView::Diffuse;
		options.HDROutput = true;
		options.PreExposure = 1.0f;
		cube.GetComponent<TransformComponent>().Rotation = RotationFromZ(normal);
		cube.MarkModified<TransformComponent>();
		REQUIRE(renderer.Render(scene, LookAt(normal * 3.0f, glm::vec3(0.0f)), nullptr, options));
		ReadbackImage image;
		REQUIRE(Strata::Renderer::ReadTexture(renderer.GetHDRTexture(), image));
		glm::vec3 sum(0.0f);
		for (uint32_t y = c_Size / 2 - 1; y <= c_Size / 2 + 1; y++)
		{
			for (uint32_t x = c_Size / 2 - 1; x <= c_Size / 2 + 1; x++)
				sum += glm::vec3(ReadHalfTexel(image, x, y));
		}
		return sum / 9.0f;
	}

	// A light that changes along the box and with the direction, linear in the place so that the grid holds it exactly.
	glm::vec3 SlopedRoomLight(const glm::vec3& place, uint32_t axis)
	{
		const float base = 1.0f + 0.1f * static_cast<float>(axis);
		return glm::vec3(base * (1.0f + 0.5f * place.x - 0.2f * place.y + 0.1f * place.z));
	}

	// The diffuse view's light in the middle of a matte cube's face 20 cm across, its center at `point` and facing `normal`, seen
	// head-on from 40 cm (a 3 x 3 mean).
	float MeasureFaceAt(SceneRenderer& renderer, Scene& scene, Entity cube, const glm::vec3& point, const glm::vec3& normal)
	{
		constexpr float c_CubeSize = 0.2f;
		SceneRenderOptions options;
		options.LightingView = SceneLightingView::Diffuse;
		options.HDROutput = true;
		options.PreExposure = 1.0f;
		TransformComponent& transform = cube.GetComponent<TransformComponent>();
		transform.Translation = point - normal * (0.5f * c_CubeSize);
		transform.Rotation = RotationFromZ(normal);
		transform.Scale = glm::vec3(c_CubeSize);
		cube.MarkModified<TransformComponent>();
		REQUIRE(renderer.Render(scene, LookAt(point + normal * 0.4f, point), nullptr, options));
		ReadbackImage image;
		REQUIRE(Strata::Renderer::ReadTexture(renderer.GetHDRTexture(), image));
		float sum = 0.0f;
		for (uint32_t y = c_Size / 2 - 1; y <= c_Size / 2 + 1; y++)
		{
			for (uint32_t x = c_Size / 2 - 1; x <= c_Size / 2 + 1; x++)
				sum += ReadHalfTexel(image, x, y).g;
		}
		return sum / 9.0f;
	}

	void RunFrame(GPUContext& gpu, const Ref<AssetManagerBase>& manager, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera)
	{
		AssetManager::SetActive(manager);
		REQUIRE(gpu.GetDevice().BeginFrame());
		Strata::Renderer::BeginFrame();
		manager->Update();
		REQUIRE(renderer.Render(scene, camera));
		gpu.GetDevice().EndFrame();
	}

}

TEST_SUITE("GPU.SceneRenderer.ReflectionProbes")
{
	TEST_CASE("A scene without reflection probes samples a one-slot black cube array and makes nothing else")
	{
		// Every scene shader's layout holds the probes' cube array (the device's imageCubeArray feature is required): without
		// probes in view the renderer binds the renderer's shared one-slot black array, makes no array of its own, converts
		// nothing, and draws the same image as without any probe.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		nvrhi::ITexture* black = Strata::Renderer::GetBlackCubeArrayTexture();
		REQUIRE(black);
		const nvrhi::TextureDesc& desc = black->getDesc();
		CHECK(desc.dimension == nvrhi::TextureDimension::TextureCubeArray);
		CHECK(desc.arraySize == 6);
		CHECK(desc.width == 1);
		CHECK(desc.height == 1);

		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::vec3(-0.3f, -1.0f, -0.2f), 1.0f);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().EnvironmentMap = assets.Add(CreateEnvironmentTexture(glm::vec3(0.2f, 0.3f, 0.6f),
			glm::vec3(0.1f)), "Sky");
		AddMesh(scene, BuiltinAssets::SphereMesh, BuiltinAssets::DefaultMaterial, glm::vec3(0.0f), "Ball");
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const ReadbackImage reference = RenderToImage(renderer, scene, camera);
		const glm::u8vec4 ball = GetPixelRGBA8(reference, c_Size / 2, c_Size / 2);
		CHECK(ball.r + ball.g + ball.b > 30);
		CHECK(renderer.GetReflectionProbeArray() == nullptr);
		CHECK(renderer.GetStats().ReflectionProbes == 0);

		// A probe without a capture, and one out of view: nothing changes.
		Entity unset = AddProbe(scene, AssetHandle(0), glm::vec3(0.0f), glm::vec3(5.0f));
		AddProbe(scene, AddCapture(assets, glm::vec3(1.0f, 0.0f, 0.0f)), glm::vec3(0.0f, 0.0f, 100.0f), glm::vec3(2.0f));
		const ReadbackImage image = RenderToImage(renderer, scene, camera);
		CHECK(image.Pixels == reference.Pixels);
		CHECK(renderer.GetReflectionProbeArray() == nullptr);
		const SceneRendererStats stats = renderer.GetStats();
		CHECK(stats.ReflectionProbes == 0);
		CHECK(stats.ReflectionProbeConversions == 0);
		CHECK(stats.ReflectionProbesPending == 0);
		CHECK(unset.IsValid());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A probe whose capture is missing or not a texture lights nothing and waits for nothing")
	{
		// Only captures on their way count as pending (captures, the project's picture and the bake wait for those): an unknown
		// handle (a deleted texture) or another type of asset never loads as a capture.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::SphereMesh, BuiltinAssets::DefaultMaterial, glm::vec3(0.0f), "Ball");
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const ReadbackImage reference = RenderToImage(renderer, scene, camera);

		AddProbe(scene, AssetHandle(0x5EC0DE), glm::vec3(0.0f), glm::vec3(5.0f));
		MaterialProperties red;
		red.BaseColor = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
		AddProbe(scene, assets.AddMaterial(red), glm::vec3(0.0f), glm::vec3(4.0f));
		for (int frame = 0; frame < 3; frame++)
		{
			const ReadbackImage image = RenderToImage(renderer, scene, camera);
			const SceneRendererStats stats = renderer.GetStats();
			CHECK(stats.ReflectionProbes == 0);
			CHECK(stats.ReflectionProbeConversions == 0);
			CHECK(stats.ReflectionProbesPending == 0);
			CHECK(stats.PendingAssets == 0);
			CHECK(image.Pixels == reference.Pixels);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A frame with HDROutput ends with its pre-exposed HDR image and makes no output")
	{
		// What the probe bake reads back: luminance times the forced pre-exposure, before exposure and tone mapping.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		Entity wall = AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(Emitting(3.0f)), glm::vec3(0.0f), "Wall");
		wall.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		wall.GetComponent<TransformComponent>().Scale = glm::vec3(10.0f);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.HDROutput = true;
		options.PreExposure = 0.25f;
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		CHECK(renderer.GetOutputTexture() == nullptr);
		CHECK(renderer.GetStats().PreExposure == 0.25f);
		ReadbackImage hdr;
		REQUIRE(Strata::Renderer::ReadTexture(renderer.GetHDRTexture(), hdr));
		const glm::vec4 texel = ReadHalfTexel(hdr, c_Size / 2, c_Size / 2);
		CHECK(texel.r == doctest::Approx(0.75f).epsilon(0.002));
		CHECK(texel.g == doctest::Approx(0.75f).epsilon(0.002));
		// A frame with HDROutput has no target.
		Scope<SceneRenderer> other = CreateScope<SceneRenderer>(ExactSpecification());
		other->SetViewportSize(c_Size, c_Size);
		REQUIRE(other->Render(scene, camera));
		nvrhi::FramebufferHandle target = gpu.GetDevice().GetDevice()->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(other->GetOutputTexture()));
		REQUIRE(target);
		CHECK_FALSE(renderer.Render(scene, camera, target, options));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A mirror ball inside a probe's box reflects the probe's capture, and one outside it the sky")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		// A blue sky, a red capture.
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().EnvironmentMap = assets.Add(CreateEnvironmentTexture(glm::vec3(0.0f, 0.0f, 0.8f),
			glm::vec3(0.0f, 0.0f, 0.8f)), "Sky");
		AddProbe(scene, AddCapture(assets, glm::vec3(0.8f, 0.0f, 0.0f)), glm::vec3(-1.0f, 0.0f, 0.0f), glm::vec3(1.0f));
		AddMirrorBall(scene, assets, glm::vec3(-1.0f, 0.0f, 0.0f));
		AddMirrorBall(scene, assets, glm::vec3(1.0f, 0.0f, 0.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const ReadbackImage image = RenderToImage(renderer, scene, camera);
		const SceneRendererStats stats = renderer.GetStats();
		CHECK(stats.ReflectionProbes == 1);
		CHECK(stats.ReflectionProbeConversions == 1);
		CHECK(stats.ReflectionProbesPending == 0);
		REQUIRE(renderer.GetReflectionProbeArray() != nullptr);
		CHECK(renderer.GetReflectionProbeArray()->getDesc().dimension == nvrhi::TextureDimension::TextureCubeArray);

		const glm::u8vec4 inside = GetPixelRGBA8(image, ProjectToPixel(camera, glm::vec3(-1.0f, 0.0f, 0.5f), c_Size).x,
			ProjectToPixel(camera, glm::vec3(-1.0f, 0.0f, 0.5f), c_Size).y);
		const glm::u8vec4 outside = GetPixelRGBA8(image, ProjectToPixel(camera, glm::vec3(1.0f, 0.0f, 0.5f), c_Size).x,
			ProjectToPixel(camera, glm::vec3(1.0f, 0.0f, 0.5f), c_Size).y);
		CAPTURE(inside);
		CAPTURE(outside);
		CHECK(inside.r > 150);
		CHECK(inside.b < 20);
		CHECK(outside.b > 150);
		CHECK(outside.r < 20);

		// The next frame keeps the converted capture: nothing is converted again.
		const ReadbackImage again = RenderToImage(renderer, scene, camera);
		CHECK(renderer.GetStats().ReflectionProbeConversions == 0);
		CHECK(again.Pixels == image.Pixels);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Two overlapping probes blend by their weights, the stronger over the weaker")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		// The ball sits halfway into the red probe's blend band (its face at x = 0, 2 m of blend: weight 0.5 at x = -1) and
		// deep inside the larger green probe: red takes half, green half of the rest. The red one is stronger by its priority.
		const glm::vec3 red(0.8f, 0.0f, 0.0f);
		const glm::vec3 green(0.0f, 0.8f, 0.0f);
		AddProbe(scene, AddCapture(assets, red), glm::vec3(-5.0f, 0.0f, 0.0f), glm::vec3(5.0f, 20.0f, 20.0f), 2.0f, 1);
		AddProbe(scene, AddCapture(assets, green), glm::vec3(0.0f), glm::vec3(20.0f), 0.0f, 0);
		AddMirrorBall(scene, assets, glm::vec3(-1.0f, 0.0f, 0.0f));
		const SceneCamera camera = LookAt(glm::vec3(-1.0f, 0.0f, 4.0f), glm::vec3(-1.0f, 0.0f, 0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const ReadbackImage image = RenderToImage(renderer, scene, camera);
		CHECK(renderer.GetStats().ReflectionProbes == 2);
		// The ball's front (x = -1): a smooth metal reflects the blend, f0 = 1.
		const glm::vec3 pixel = LinearPixel(image, glm::uvec2(c_Size / 2, c_Size / 2));
		CAPTURE(pixel);
		CHECK(pixel.r == doctest::Approx(0.5f * red.r).epsilon(0.06));
		CHECK(pixel.g == doctest::Approx(0.5f * green.g).epsilon(0.06));
		CHECK(pixel.b < 0.01f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A probe that covers a surface whole hides a weaker one and the sky, to the bit")
	{
		// Where the stronger probe's weight is 1 nothing is left for the others: the shaders read neither the weaker probe nor the
		// sky there (Include/ReflectionProbes.slang, GetIndirectInputs, SampleSpecularLight), and the surface is the same with and without
		// them. Where the weight is a hair less both still show: on a mirror (their reflections), on a matte ball (their irradiance) and
		// on a clear coat over black.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle red = AddCapture(assets, glm::vec3(0.8f, 0.0f, 0.0f));
		const AssetHandle green = AddCapture(assets, glm::vec3(0.0f, 0.8f, 0.0f));
		const AssetHandle blue = assets.Add(CreateEnvironmentTexture(glm::vec3(0.0f, 0.0f, 0.8f), glm::vec3(0.0f, 0.0f, 0.8f)), "Sky");
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f));
		MaterialProperties mirror;
		mirror.BaseColor = glm::vec4(1.0f);
		mirror.Metallic = 1.0f;
		mirror.Roughness = 0.0f;
		MaterialProperties matte;
		matte.BaseColor = glm::vec4(1.0f);
		matte.Roughness = 1.0f;
		MaterialProperties coated;
		coated.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		coated.Roughness = 1.0f;
		coated.Clearcoat = 1.0f;
		// The ball's front: 8x8 pixels inside its outline, whose radius is about 7.
		constexpr uint32_t c_HalfBlock = 4;
		const std::pair<const char*, MaterialProperties> surfaces[] = { { "Mirror", mirror }, { "Matte", matte }, { "Coated", coated } };
		for (const auto& [name, properties] : surfaces)
		{
			CAPTURE(name);
			const AssetHandle material = assets.AddMaterial(properties);
			const auto render = [&](bool weaker, bool sky, float blend)
			{
				Scene scene;
				AddNeutralPostProcess(scene);
				AddProbe(scene, red, glm::vec3(0.0f), glm::vec3(5.0f), blend, 1);
				if (weaker)
					AddProbe(scene, green, glm::vec3(0.0f), glm::vec3(20.0f), 0.0f, 0);
				if (sky)
					scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().EnvironmentMap = blue;
				AddMesh(scene, BuiltinAssets::SphereMesh, material, glm::vec3(0.0f), "Ball");
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_Size, c_Size);
				RenderToImage(renderer, scene, camera);
				REQUIRE(renderer.GetStats().ReflectionProbes == (weaker ? 2u : 1u));
				REQUIRE(renderer.GetStats().EnvironmentLighting == sky);
				ReadbackImage hdr;
				REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), hdr));
				std::vector<glm::vec4> block;
				for (uint32_t y = c_Size / 2 - c_HalfBlock; y < c_Size / 2 + c_HalfBlock; y++)
				{
					for (uint32_t x = c_Size / 2 - c_HalfBlock; x < c_Size / 2 + c_HalfBlock; x++)
						block.push_back(ReadHalfTexel(hdr, x, y));
				}
				return block;
			};
			const std::vector<glm::vec4> alone = render(false, false, 0.0f);
			CHECK(std::all_of(alone.begin(), alone.end(), [](const glm::vec4& texel) { return texel.r > 0.01f && texel.g == 0.0f && texel.b == 0.0f; }));
			CHECK(render(true, true, 0.0f) == alone);
			CHECK(render(false, true, 0.0f) == alone);
			// Blended over 4.64 m the red probe has 0.97 to 0.99 of the ball's front, 4.5 to 4.6 m inside its box, and what is left is the weaker
			// probe's, or the sky's where there is none.
			const auto isLit = [&alone](const std::vector<glm::vec4>& block, int channel)
			{
				return std::equal(block.begin(), block.end(), alone.begin(), [channel](const glm::vec4& texel, const glm::vec4& whole)
				{
					return texel.r < whole.r && texel.r > 0.95f * whole.r && texel[channel] > 0.002f * whole.r;
				});
			};
			CHECK(isLit(render(true, false, 4.64f), 1));
			CHECK(isLit(render(false, true, 4.64f), 2));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The list keeps the shading order when the camera stands in the weaker of two overlapping boxes")
	{
		// The keeping order puts the box holding the camera first; the shading list must still put the stronger probe over the
		// weaker (0.9.0's image): the camera stands outside the red box (x from -10 to 0), inside the green one only.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		const glm::vec3 red(0.8f, 0.0f, 0.0f);
		const glm::vec3 green(0.0f, 0.8f, 0.0f);
		AddProbe(scene, AddCapture(assets, red), glm::vec3(-5.0f, 0.0f, 0.0f), glm::vec3(5.0f, 20.0f, 20.0f), 2.0f, 1);
		AddProbe(scene, AddCapture(assets, green), glm::vec3(0.0f), glm::vec3(20.0f), 0.0f, 0);
		AddMirrorBall(scene, assets, glm::vec3(-1.0f, 0.0f, 0.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.5f, 0.0f, 4.0f), glm::vec3(-1.0f, 0.0f, 0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const ReadbackImage image = RenderToImage(renderer, scene, camera);
		CHECK(renderer.GetStats().ReflectionProbes == 2);
		// The ball's front at x = -1 lies halfway into the red box's blend: red takes half, green half of the rest.
		const glm::vec3 pixel = LinearPixel(image, ProjectToPixel(camera, glm::vec3(-1.0f, 0.0f, 0.5f), c_Size));
		CAPTURE(pixel);
		CHECK(pixel.r == doctest::Approx(0.5f * red.r).epsilon(0.1));
		CHECK(pixel.g == doctest::Approx(0.5f * green.g).epsilon(0.1));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The probe whose box holds the camera converts its capture first")
	{
		// Four probes of priority 1 in view, the camera's own box of priority -1 last in the shading order: spread over frames
		// (two conversions a frame), the camera's room lights in the first frame, not the third.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		for (int index = 0; index < 4; index++)
		{
			AddProbe(scene, AddCapture(assets, glm::vec3(0.0f, 0.0f, 0.2f * static_cast<float>(index + 1))),
				glm::vec3(static_cast<float>(index) * 1.5f - 2.25f, 0.0f, 0.0f), glm::vec3(0.6f), 0.0f, 1);
		}
		const glm::vec3 red(0.8f, 0.0f, 0.0f);
		AddProbe(scene, AddCapture(assets, red), glm::vec3(0.0f, 0.0f, 6.0f), glm::vec3(1.0f), 0.0f, -1);
		AddMirrorBall(scene, assets, glm::vec3(0.0f, 0.0f, 5.4f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 6.9f), glm::vec3(0.0f, 0.0f, 5.4f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const ReadbackImage first = RenderToImage(renderer, scene, camera);
		CHECK(renderer.GetStats().ReflectionProbeConversions == 2);
		const glm::vec3 ball = LinearPixel(first, glm::uvec2(c_Size / 2, c_Size / 2));
		CAPTURE(ball);
		CHECK(ball.r > 0.5f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A probe shows a capture the frame was given in place of its own, also without one of its own")
	{
		// What the editor's bake until settled shows its probes with: textures in memory, not assets of the scene.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		Entity own = AddProbe(scene, AddCapture(assets, glm::vec3(0.8f, 0.0f, 0.0f)), glm::vec3(-1.0f, 0.0f, 0.0f), glm::vec3(0.9f));
		Entity none = AddProbe(scene, AssetHandle(0), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.9f));
		AddMirrorBall(scene, assets, glm::vec3(-1.0f, 0.0f, 0.0f));
		AddMirrorBall(scene, assets, glm::vec3(1.0f, 0.0f, 0.0f));
		// The given captures: uploaded (as a memory asset, which finalizes the texture), named by keys of their own.
		const Ref<Texture> green = CreateCapture([](const glm::vec3&) { return glm::vec3(0.0f, 0.8f, 0.0f); }, 64);
		const Ref<Texture> blue = CreateCapture([](const glm::vec3&) { return glm::vec3(0.0f, 0.0f, 0.8f); }, 64);
		assets.Add(green, "Green");
		assets.Add(blue, "Blue");
		REQUIRE(green->GetGPUTexture());
		const std::vector<ReflectionProbeCaptureOverride> captures = { { own, green, AssetHandle() }, { none, blue, AssetHandle() } };
		SceneRenderOptions options;
		options.ReflectionProbeCaptures = captures;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const ReadbackImage given = RenderToImage(renderer, scene, camera, options);
		CHECK(renderer.GetStats().ReflectionProbes == 2);
		const glm::vec3 left = LinearPixel(given, ProjectToPixel(camera, glm::vec3(-1.0f, 0.0f, 0.5f), c_Size));
		const glm::vec3 right = LinearPixel(given, ProjectToPixel(camera, glm::vec3(1.0f, 0.0f, 0.5f), c_Size));
		CAPTURE(left);
		CAPTURE(right);
		CHECK(left.g > 0.5f);
		CHECK(left.r < 0.05f);
		CHECK(right.b > 0.5f);

		// Without them the probe shows its own capture again, the other nothing.
		const ReadbackImage plain = RenderToImage(renderer, scene, camera);
		CHECK(renderer.GetStats().ReflectionProbes == 1);
		const glm::vec3 own2 = LinearPixel(plain, ProjectToPixel(camera, glm::vec3(-1.0f, 0.0f, 0.5f), c_Size));
		CAPTURE(own2);
		CHECK(own2.r > 0.5f);

		// A given capture not uploaded yet: the probe waits, counted as pending, and is shaded by nothing.
		const Ref<Texture> waiting = CreateCapture([](const glm::vec3&) { return glm::vec3(0.8f); }, 64);
		const std::vector<ReflectionProbeCaptureOverride> later = { { none, waiting, AssetHandle() } };
		options.ReflectionProbeCaptures = later;
		RenderToImage(renderer, scene, camera, options);
		CHECK(renderer.GetStats().ReflectionProbesPending == 1);
		CHECK(renderer.GetStats().ReflectionProbes == 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Box projection reflects a capture's walls where they are")
	{
		// The capture is green toward +X and red toward -X, as seen from the box's center. A mirror near the box's -X face,
		// facing +Z, reflects a ray leaning slightly toward +X: projected onto the box, it meets the +Z face still on the -X
		// side of the center, so it shows red; read at infinity it would show green.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		const AssetHandle capture = assets.Add(CreateCapture([](const glm::vec3& direction)
		{
			return direction.x > 0.0f ? glm::vec3(0.0f, 0.8f, 0.0f) : glm::vec3(0.8f, 0.0f, 0.0f);
		}), "Walls");
		Entity probeEntity = AddProbe(scene, capture, glm::vec3(0.0f), glm::vec3(5.0f));
		MaterialProperties mirror;
		mirror.Metallic = 1.0f;
		mirror.Roughness = 0.0f;
		Entity plane = AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(mirror), glm::vec3(-4.0f, 0.0f, -2.0f), "Mirror");
		TransformComponent& transform = plane.GetComponent<TransformComponent>();
		transform.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f)); // The plane's +Y toward +Z
		transform.Scale = glm::vec3(0.5f);
		const SceneCamera camera = LookAt(glm::vec3(-4.6f, 0.0f, 1.0f), glm::vec3(-4.0f, 0.0f, -2.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);

		const ReadbackImage projected = RenderToImage(renderer, scene, camera);
		const glm::u8vec4 wall = GetPixelRGBA8(projected, c_Size / 2, c_Size / 2);
		CAPTURE(wall);
		CHECK(wall.r > 150);
		CHECK(wall.g < 30);

		probeEntity.GetComponent<ReflectionProbeComponent>().BoxProjection = false;
		const ReadbackImage infinite = RenderToImage(renderer, scene, camera);
		const glm::u8vec4 far = GetPixelRGBA8(infinite, c_Size / 2, c_Size / 2);
		CAPTURE(far);
		CHECK(far.g > 150);
		CHECK(far.r < 30);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A probe's irradiance lights a matte ball as its capture's irradiance does")
	{
		// The same smooth environment as the sky (its irradiance map) and as a probe's capture (its spherical harmonics): a matte
		// ball inside the probe's box looks the same, within 2%.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const auto radiance = [](const glm::vec3& direction)
		{
			return glm::vec3(0.5f + 0.3f * direction.y, 0.6f + 0.3f * direction.y, 0.8f + 0.2f * direction.y + 0.1f * direction.x);
		};
		const AssetHandle environment = assets.Add(CreateCapture(radiance), "Environment");
		MaterialProperties matte;
		matte.BaseColor = glm::vec4(1.0f);
		matte.Metallic = 0.0f;
		matte.Roughness = 1.0f;
		const AssetHandle material = assets.AddMaterial(matte);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 3.0f), glm::vec3(0.0f));

		Scene skyLit;
		AddNeutralPostProcess(skyLit);
		SkyLightComponent& sky = skyLit.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.EnvironmentMap = environment;
		sky.ShowBackground = false; // As the probe's scene, which draws no sky
		AddMesh(skyLit, BuiltinAssets::SphereMesh, material, glm::vec3(0.0f), "Ball");
		Scene probeLit;
		AddNeutralPostProcess(probeLit);
		AddProbe(probeLit, environment, glm::vec3(0.0f), glm::vec3(10.0f));
		AddMesh(probeLit, BuiltinAssets::SphereMesh, material, glm::vec3(0.0f), "Ball");

		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const ReadbackImage reference = RenderToImage(renderer, skyLit, camera);
		const ReadbackImage image = RenderToImage(renderer, probeLit, camera);
		CHECK(renderer.GetStats().ReflectionProbes == 1);
		uint32_t compared = 0;
		for (uint32_t y = 0; y < c_Size; y++)
		{
			for (uint32_t x = 0; x < c_Size; x++)
			{
				const glm::vec3 expected = LinearPixel(reference, glm::uvec2(x, y));
				if (expected.r + expected.g + expected.b < 0.3f)
					continue; // The background and the ball's darkest rim
				const glm::vec3 actual = LinearPixel(image, glm::uvec2(x, y));
				for (int channel = 0; channel < 3; channel++)
				{
					CAPTURE(x);
					CAPTURE(y);
					CHECK(std::abs(actual[channel] - expected[channel]) <= 0.02f * expected[channel] + 1.0f / 255.0f);
				}
				compared++;
			}
		}
		CHECK(compared > 100);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A probe's irradiance is the brute-force integral of a capture lit through a small window")
	{
		// A room's capture holds nearly all its light in its window. Spherical harmonics of bands 0 to 2 rang there: the
		// surfaces facing away from the window read 1.5 to 2.5 times their light (DeveloperGuide "Reflections"). A matte cube's
		// face turned toward each direction, seen head-on in the diffuse view, reads the probe's irradiance over pi times the
		// diffuse share the same face reads under a uniform capture of radiance 1 (the white furnace, the same for every
		// direction and as the sky's irradiance map gives it); divided by that, it must match the integral: within 3% on the
		// six axes, where a texel's center lies (the cube's size is odd), and within 5% between them (all within 1.1% here).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		constexpr uint32_t width = 512;
		const auto uniform = [](const glm::vec3&) { return glm::vec3(1.0f); };
		const AssetHandle windowCapture = assets.Add(CreateCapture(WindowRadiance, width), "Window");
		const AssetHandle furnaceCapture = assets.Add(CreateCapture(uniform, width), "Furnace");
		MaterialProperties matte;
		matte.BaseColor = glm::vec4(1.0f);
		matte.Metallic = 0.0f;
		matte.Roughness = 1.0f;
		const AssetHandle material = assets.AddMaterial(matte);

		Scene skyLit;
		AddNeutralPostProcess(skyLit);
		SkyLightComponent& sky = skyLit.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.EnvironmentMap = furnaceCapture;
		sky.ShowBackground = false;
		Entity skyCube = AddMesh(skyLit, BuiltinAssets::CubeMesh, material, glm::vec3(0.0f), "Cube");
		Scene probeLit;
		AddNeutralPostProcess(probeLit);
		Entity probe = AddProbe(probeLit, windowCapture, glm::vec3(0.0f), glm::vec3(10.0f));
		Entity cube = AddMesh(probeLit, BuiltinAssets::CubeMesh, material, glm::vec3(0.0f), "Cube");

		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		// The six axes, which a room's walls, floor and ceiling face, then directions between them.
		const glm::vec3 normals[] = { { 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
			{ 0.0f, 0.0f, -1.0f }, glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f)), glm::normalize(glm::vec3(1.0f, 0.0f, 1.0f)),
			glm::normalize(glm::vec3(-1.0f, 1.0f, 1.0f)), glm::normalize(glm::vec3(1.0f, -1.0f, -1.0f)), glm::normalize(glm::vec3(0.5f, 1.0f, -1.0f)),
			glm::normalize(glm::vec3(-1.0f, -0.3f, 0.4f)) };
		for (size_t index = 0; index < std::size(normals); index++)
		{
			const glm::vec3& normal = normals[index];
			CAPTURE(normal.x);
			CAPTURE(normal.y);
			CAPTURE(normal.z);
			probe.GetComponent<ReflectionProbeComponent>().Capture = furnaceCapture;
			const glm::vec3 furnace = MeasureFace(renderer, probeLit, cube, normal);
			CHECK(renderer.GetStats().ReflectionProbes == 1);
			const glm::vec3 skyFurnace = MeasureFace(renderer, skyLit, skyCube, normal);
			REQUIRE(furnace.g > 0.1f);
			// The white furnace: a uniform capture gives the probe's light exactly as the sky's irradiance map gives it. Relative
			// tolerances (scale 0): Approx's default scale of 1 would make them absolute for values under 1.
			CHECK(furnace.g == doctest::Approx(skyFurnace.g).epsilon(0.02).scale(0.0));

			probe.GetComponent<ReflectionProbeComponent>().Capture = windowCapture;
			const glm::vec3 lit = MeasureFace(renderer, probeLit, cube, normal);
			CHECK(renderer.GetStats().ReflectionProbes == 1);
			const glm::vec3 expected = IntegrateIrradiance(WindowRadiance, normal, width);
			const float measured = lit.g / furnace.g;
			CAPTURE(lit.g);
			CAPTURE(furnace.g);
			const bool axis = index < 6;
			CHECK(measured == doctest::Approx(expected.g).epsilon(axis ? 0.03 : 0.05).scale(0.0));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A room's probe lights each wall by where it stands, not as the room's middle")
	{
		// The capture is taken in the room's middle: its irradiance alone gives every wall the light of the middle, the wall across
		// from a window several times its own (DeveloperGuide "Reflections", A room's light by place). With Room, box projection
		// and a baked light a surface gets its place's light, and of what the capture knows better about the middle the share that
		// still holds there, squared; without any of them the middle's alone, as before.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		MaterialProperties matte;
		matte.BaseColor = glm::vec4(1.0f);
		matte.Roughness = 1.0f;
		const AssetHandle material = assets.AddMaterial(matte);
		const AssetHandle capture = AddCapture(assets, glm::vec3(1.0f));
		const AssetHandle light = assets.Add(CreateRoomLight(SlopedRoomLight), "RoomLight");
		const glm::vec3 extents(4.0f, 1.5f, 3.0f);
		struct Surface
		{
			glm::vec3 Point;
			glm::vec3 Normal;
		};
		const Surface surfaces[] = {
			{ { -3.9f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f } },
			{ { 3.9f, 0.4f, 2.0f }, { -1.0f, 0.0f, 0.0f } },
			{ { 2.5f, 0.2f, 2.9f }, { 0.0f, 0.0f, -1.0f } },
			{ { -2.5f, 0.2f, -2.9f }, { 0.0f, 0.0f, 1.0f } },
			{ { -3.0f, -1.4f, 0.0f }, { 0.0f, 1.0f, 0.0f } },
			{ { 3.0f, 1.4f, 0.0f }, { 0.0f, -1.0f, 0.0f } },
			{ { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f } }, // The middle, where nothing changes
			{ { 2.0f, 0.0f, -0.5f }, glm::normalize(glm::vec3(1.0f, 0.4f, -0.5f)) }
		};
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		// The volume of rooms' light is as deep as the renderer has slots: one with fewer reads the same light.
		SceneRendererSpecification fewSlots = ExactSpecification();
		fewSlots.MaxReflectionProbes = 2;
		SceneRenderer twoSlots(fewSlots);
		twoSlots.SetViewportSize(c_Size, c_Size);
		for (const float yaw : { 0.0f, 35.0f })
		{
			const glm::quat turn = glm::angleAxis(glm::radians(yaw), glm::vec3(0.0f, 1.0f, 0.0f));
			Scene scene;
			AddNeutralPostProcess(scene);
			const glm::vec3 place(2.0f, 0.5f, -1.0f);
			Entity probe = AddProbe(scene, capture, place, extents);
			probe.GetComponent<TransformComponent>().Rotation = turn;
			probe.MarkModified<TransformComponent>();
			probe.GetComponent<ReflectionProbeComponent>().RoomLight = light;
			Entity cube = AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(0.0f), "Cube");
			for (const Surface& surface : surfaces)
			{
				const glm::vec3 point = place + turn * surface.Point;
				const glm::vec3 normal = turn * surface.Normal;
				CAPTURE(yaw);
				CAPTURE(surface.Point);
				CAPTURE(surface.Normal);
				ReflectionProbeComponent& component = probe.GetComponent<ReflectionProbeComponent>();
				component.Room = false;
				component.BoxProjection = true;
				const float middle = MeasureFaceAt(renderer, scene, cube, point, normal);
				REQUIRE(middle > 0.1f);
				component.Room = true;
				component.BoxProjection = false;
				CHECK(MeasureFaceAt(renderer, scene, cube, point, normal) == doctest::Approx(middle).epsilon(0.001).scale(0.0));
				component.BoxProjection = true;
				const float lit = MeasureFaceAt(renderer, scene, cube, point, normal) / middle;
				CHECK(renderer.GetStats().ReflectionProbes == 1);
				CHECK(MeasureFaceAt(twoSlots, scene, cube, point, normal) / middle == doctest::Approx(lit).epsilon(0.001).scale(0.0));
				float placeLight = 0.0f;
				float center = 0.0f;
				// Beyond the outermost points of the grid, half a cell from the faces, the light stays theirs.
				const glm::vec3 last = 1.0f - 1.0f / glm::vec3(RenderData::c_RoomLightGrid);
				const glm::vec3 inside = glm::clamp(surface.Point / extents, -last, last);
				for (int axis = 0; axis < 3; axis++)
				{
					const uint32_t side = static_cast<uint32_t>(axis) * 2 + (surface.Normal[axis] < 0.0f ? 1u : 0u);
					placeLight += surface.Normal[axis] * surface.Normal[axis] * SlopedRoomLight(inside, side).g;
					center += surface.Normal[axis] * surface.Normal[axis] * SlopedRoomLight(glm::vec3(0.0f), side).g;
				}
				const float shared = std::min(placeLight / center, 1.0f);
				const float expected = placeLight + (1.0f - center) * shared * shared; // The capture's light is 1 every way
				CHECK(lit == doctest::Approx(expected).epsilon(0.015).scale(0.0));
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A dark corner's surfaces keep their place's light whatever the middle takes more, and a broken light stays in range")
	{
		// The middle of a room with a window takes light a corner beside the window never sees, and more of it than the six
		// directions of its light by place tell (a surface turned between them). Taken off a corner's light whole, that difference
		// was larger than the light there: characters and props in dark corners had black sides (LK-2's visual review).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		MaterialProperties matte;
		matte.BaseColor = glm::vec4(1.0f);
		matte.Roughness = 1.0f;
		Scene scene;
		AddNeutralPostProcess(scene);
		Entity probe = AddProbe(scene, AddCapture(assets, glm::vec3(0.2f)), glm::vec3(0.0f), glm::vec3(4.0f, 1.5f, 3.0f));
		ReflectionProbeComponent& component = probe.GetComponent<ReflectionProbeComponent>();
		component.Room = true;
		Entity cube = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(matte), glm::vec3(0.0f), "Cube");
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const glm::vec3 corner(-3.5f, 0.0f, -2.5f);
		const glm::vec3 between = glm::normalize(glm::vec3(1.0f, 0.5f, -1.0f));
		const float middle = MeasureFaceAt(renderer, scene, cube, corner, between) / 0.2f; // Of a light of 1: the capture's is 0.2 every way
		REQUIRE(middle > 0.1f);

		// The six directions give the middle 1 where the capture gives 0.2: 0.8 more than there is. The corner's 0.1 of it stays.
		component.RoomLight = assets.Add(CreateRoomLight([](const glm::vec3& place, uint32_t) { return glm::vec3(glm::length(place) > 0.0f ? 0.1f : 1.0f); }), "Dark");
		CHECK(MeasureFaceAt(renderer, scene, cube, corner, between) / middle == doctest::Approx(0.1f - 0.8f * 0.01f).epsilon(0.02).scale(0.0));
		CHECK(renderer.GetStats().RoomLights == 1);

		// A file made elsewhere: what is no number is dark, what is past the HDR range ends at it. A half holds no more than 65504,
		// so infinity stands for it.
		component.RoomLight = assets.Add(CreateRoomLight([](const glm::vec3& place, uint32_t)
			{ return glm::vec3(glm::length(place) > 0.0f ? std::numeric_limits<float>::quiet_NaN() : 1.0f); }), "NaN");
		CHECK(MeasureFaceAt(renderer, scene, cube, corner, between) == doctest::Approx(0.0f).epsilon(0.001));
		component.RoomLight = assets.Add(CreateRoomLight([](const glm::vec3& place, uint32_t)
			{ return glm::vec3(glm::length(place) > 0.0f ? std::numeric_limits<float>::infinity() : 1.0f); }), "Infinity");
		const float bright = MeasureFaceAt(renderer, scene, cube, corner, between);
		CHECK(std::isfinite(bright));
		CHECK(bright > 1000.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Rooms that share a capture keep their own light by place, and one that is no light by place is left out")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		MaterialProperties matte;
		matte.BaseColor = glm::vec4(1.0f);
		matte.Roughness = 1.0f;
		const AssetHandle capture = AddCapture(assets, glm::vec3(1.0f));
		const auto addUniform = [&assets](float more)
		{
			return assets.Add(CreateRoomLight([more](const glm::vec3& place, uint32_t) { return glm::vec3(1.0f + (glm::length(place) > 0.0f ? more : 0.0f)); }), "RoomLight");
		};
		Scene scene;
		AddNeutralPostProcess(scene);
		const glm::vec3 extents(4.0f, 1.5f, 3.0f);
		Entity probe = AddProbe(scene, capture, glm::vec3(0.0f), extents);
		probe.GetComponent<ReflectionProbeComponent>().Room = true;
		Entity cube = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(matte), glm::vec3(0.0f), "Cube");
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const auto measure = [&]() { return MeasureFaceAt(renderer, scene, cube, glm::vec3(-3.5f, 0.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f)); };
		const float middle = measure(); // No light baked: the middle's
		CHECK(renderer.GetStats().ReflectionProbeConversions == 1);
		REQUIRE(middle > 0.1f);

		// The light comes with its own conversion, once.
		probe.GetComponent<ReflectionProbeComponent>().RoomLight = addUniform(1.0f);
		CHECK(measure() / middle == doctest::Approx(2.0f).epsilon(0.005));
		CHECK(renderer.GetStats().ReflectionProbeConversions == 1);
		CHECK(measure() / middle == doctest::Approx(2.0f).epsilon(0.005));
		CHECK(renderer.GetStats().ReflectionProbeConversions == 0);

		// A second room over the first with the same capture and another light: a slot each.
		Entity second = AddProbe(scene, capture, glm::vec3(0.0f), extents, 0.0f, 1);
		second.GetComponent<ReflectionProbeComponent>().Room = true;
		second.GetComponent<ReflectionProbeComponent>().RoomLight = addUniform(-0.5f);
		CHECK(measure() / middle == doctest::Approx(0.5f).epsilon(0.005));
		CHECK(renderer.GetStats().ReflectionProbes == 2);
		CHECK(renderer.GetStats().ReflectionProbeConversions == 1);
		second.GetComponent<ReflectionProbeComponent>().Priority = -1;
		CHECK(measure() / middle == doctest::Approx(2.0f).epsilon(0.005));
		CHECK(renderer.GetStats().ReflectionProbeConversions == 0);
		scene.DestroyEntity(second);

		// A texture of another size (a file of something else) and one that does not exist: the middle's light, nothing pending.
		for (const AssetHandle wrong : { capture, AssetHandle(0xDEAD) })
		{
			probe.GetComponent<ReflectionProbeComponent>().RoomLight = wrong;
			CHECK(measure() / middle == doctest::Approx(1.0f).epsilon(0.002));
			CHECK(renderer.GetStats().ReflectionProbes == 1);
			CHECK(renderer.GetStats().RoomLights == 0);
			CHECK(renderer.GetStats().ReflectionProbesPending == 0);
		}

		// A bake's memory textures replace both.
		const Ref<Texture> given = CreateCapture([](const glm::vec3&) { return glm::vec3(1.0f); }, 64);
		assets.Add(given, "Given");
		const Ref<Texture> givenLight = CreateRoomLight([](const glm::vec3& place, uint32_t) { return glm::vec3(1.0f + 0.5f * glm::length(place)); });
		assets.Add(givenLight, "Given light");
		probe.GetComponent<ReflectionProbeComponent>().RoomLight = addUniform(1.0f);
		for (const bool lit : { true, false })
		{
			const std::vector<ReflectionProbeCaptureOverride> captures = { { probe, given, AssetHandle(), lit ? givenLight : nullptr } };
			SceneRenderOptions options;
			options.LightingView = SceneLightingView::Diffuse;
			options.HDROutput = true;
			options.PreExposure = 1.0f;
			options.ReflectionProbeCaptures = captures;
			REQUIRE(renderer.Render(scene, LookAt(glm::vec3(-3.1f, 0.0f, 0.0f), glm::vec3(-3.5f, 0.0f, 0.0f)), nullptr, options));
			ReadbackImage image;
			REQUIRE(Strata::Renderer::ReadTexture(renderer.GetHDRTexture(), image));
			CHECK(ReadHalfTexel(image, c_Size / 2, c_Size / 2).g / middle == doctest::Approx(lit ? 1.0f + 0.5f * 3.5f / 4.0f : 1.0f).epsilon(0.02));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A probe's irradiance turns without creases through a window's terminator")
	{
		// Bilinear filtering of the irradiance cube changed its slope at every texel's center, so smooth curved surfaces
		// creased along the window's terminator (DeveloperGuide "Reflections"). Normals sweep through the terminator at the
		// window's middle height, 2 degrees apart, and the probe's irradiance (over the furnace's, as above) must turn as the
		// brute-force integral does: its second differences depart from the integral's by at most the integral's largest, and
		// every reading is within 5% of the integral. Measured: the B-spline departs by 0.35 times it and reads within 3.2%;
		// bilinear filtering departed by 2.3 times it and read up to 7.7% over below the window.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		constexpr uint32_t width = 512;
		const auto uniform = [](const glm::vec3&) { return glm::vec3(1.0f); };
		const AssetHandle windowCapture = assets.Add(CreateCapture(WindowRadiance, width), "Window");
		const AssetHandle furnaceCapture = assets.Add(CreateCapture(uniform, width), "Furnace");
		MaterialProperties matte;
		matte.BaseColor = glm::vec4(1.0f);
		matte.Metallic = 0.0f;
		matte.Roughness = 1.0f;
		Scene scene;
		AddNeutralPostProcess(scene);
		Entity probe = AddProbe(scene, windowCapture, glm::vec3(0.0f), glm::vec3(10.0f));
		Entity cube = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(matte), glm::vec3(0.0f), "Cube");
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);

		constexpr int steps = 31;
		const float elevation = glm::radians(10.0f);
		std::vector<float> measured;
		std::vector<float> expected;
		for (int step = 0; step < steps; step++)
		{
			const float azimuth = glm::radians(-30.0f + 2.0f * static_cast<float>(step));
			const glm::vec3 normal(std::sin(azimuth) * std::cos(elevation), std::sin(elevation), std::cos(azimuth) * std::cos(elevation));
			probe.GetComponent<ReflectionProbeComponent>().Capture = furnaceCapture;
			const glm::vec3 furnace = MeasureFace(renderer, scene, cube, normal);
			REQUIRE(furnace.g > 0.1f);
			probe.GetComponent<ReflectionProbeComponent>().Capture = windowCapture;
			const glm::vec3 lit = MeasureFace(renderer, scene, cube, normal);
			CHECK(renderer.GetStats().ReflectionProbes == 1);
			measured.push_back(lit.g / furnace.g);
			expected.push_back(IntegrateIrradiance(WindowRadiance, normal, width).g);
			CAPTURE(step);
			CHECK(measured.back() == doctest::Approx(expected.back()).epsilon(0.05).scale(0.0));
		}
		float largest = 0.0f;
		float departure = 0.0f;
		int worst = 0;
		for (int step = 1; step + 1 < steps; step++)
		{
			const float truth = expected[step - 1] - 2.0f * expected[step] + expected[step + 1];
			const float read = measured[step - 1] - 2.0f * measured[step] + measured[step + 1];
			largest = std::max(largest, std::abs(truth));
			if (std::abs(read - truth) > departure)
			{
				departure = std::abs(read - truth);
				worst = step;
			}
		}
		CAPTURE(worst);
		CAPTURE(largest);
		CHECK(largest > 0.0f);
		CHECK(departure <= largest);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A probe fading out into the constant ambient meets it without a step")
	{
		// Without an environment the sky light's constant ambient lights diffuse surfaces only (no specular share). A probe of
		// almost no weight (its blend distance far beyond its box) must leave a matte ball as the ambient alone lights it, so
		// that its box's faces show no seam.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		MaterialProperties matte;
		matte.BaseColor = glm::vec4(1.0f);
		matte.Metallic = 0.0f;
		matte.Roughness = 1.0f;
		const AssetHandle material = assets.AddMaterial(matte);
		const AssetHandle black = AddCapture(assets, glm::vec3(0.0f));
		Scene scene;
		AddNeutralPostProcess(scene);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.AmbientColor = glm::vec3(0.6f);
		AddMesh(scene, BuiltinAssets::SphereMesh, material, glm::vec3(0.0f), "Ball");
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const ReadbackImage reference = RenderToImage(renderer, scene, camera);
		const glm::vec3 lit = LinearPixel(reference, glm::uvec2(c_Size / 2, c_Size / 2));
		CAPTURE(lit);
		REQUIRE(lit.r > 0.3f);

		AddProbe(scene, black, glm::vec3(0.0f), glm::vec3(10.0f), 1.0e5f);
		const ReadbackImage image = RenderToImage(renderer, scene, camera);
		CHECK(renderer.GetStats().ReflectionProbes == 1);
		uint32_t compared = 0;
		for (uint32_t y = 0; y < c_Size; y++)
		{
			for (uint32_t x = 0; x < c_Size; x++)
			{
				const glm::vec3 expected = LinearPixel(reference, glm::uvec2(x, y));
				if (expected.r < 0.1f)
					continue; // The background
				const glm::vec3 actual = LinearPixel(image, glm::uvec2(x, y));
				CAPTURE(x);
				CAPTURE(y);
				CHECK(std::abs(actual.r - expected.r) <= 0.01f * expected.r + 1.0f / 255.0f);
				compared++;
			}
		}
		CHECK(compared > 100);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("With more probes in view than slots the nearest are kept, the stronger of equally near ones")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		// Three probes side by side, each around a mirror ball, the camera in front of the middle one: the nearest box, kept
		// although it is the weakest (the lowest priority). The two beside it are as near as each other: the weaker is left out.
		const glm::vec3 colors[3] = { glm::vec3(0.8f, 0.0f, 0.0f), glm::vec3(0.0f, 0.8f, 0.0f), glm::vec3(0.0f, 0.0f, 0.8f) };
		const float positions[3] = { -1.2f, 0.0f, 1.2f };
		const int32_t priorities[3] = { 2, 0, 1 };
		for (int index = 0; index < 3; index++)
		{
			AddProbe(scene, AddCapture(assets, colors[index]), glm::vec3(positions[index], 0.0f, 0.0f), glm::vec3(0.55f), 0.0f, priorities[index]);
			AddMirrorBall(scene, assets, glm::vec3(positions[index], 0.0f, 0.0f)).GetComponent<TransformComponent>().Scale = glm::vec3(0.8f);
		}
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f));
		SceneRendererSpecification specification = ExactSpecification();
		specification.MaxReflectionProbes = 2;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		const ReadbackImage image = RenderToImage(renderer, scene, camera);
		CHECK(renderer.GetStats().ReflectionProbes == 2);
		CHECK(renderer.GetReflectionProbeArray()->getDesc().arraySize == 12);
		for (int index = 0; index < 3; index++)
		{
			CAPTURE(index);
			const glm::uvec2 pixel = ProjectToPixel(camera, glm::vec3(positions[index], 0.0f, 0.4f), c_Size);
			const glm::vec3 color = LinearPixel(image, pixel);
			CAPTURE(color);
			if (priorities[index] == 1)
				CHECK(color.r + color.g + color.b < 0.05f); // No probe and no sky: only the dim constant ambient
			else
				CHECK(glm::dot(color, glm::normalize(colors[index])) > 0.4f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("With more probes in view than slots the one holding the camera is kept, whatever its priority")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		// The camera's room: a large box of the lowest priority around the camera and a mirror ball. 29 rooms of a higher
		// priority beyond it, in view. By priority alone the camera's room would be left out and the ball go dark.
		const glm::vec3 green(0.0f, 0.8f, 0.0f);
		const glm::vec3 red(0.8f, 0.0f, 0.0f);
		AddProbe(scene, AddCapture(assets, green), glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(3.0f), 0.0f, -1);
		const AssetHandle redCapture = AddCapture(assets, red);
		for (int index = 0; index < 29; index++)
			AddProbe(scene, redCapture, glm::vec3((static_cast<float>(index) - 14.0f) * 0.9f, 0.0f, -20.0f), glm::vec3(0.4f), 0.0f, 5);
		AddMirrorBall(scene, assets, glm::vec3(0.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f));
		SceneRendererSpecification specification = ExactSpecification();
		specification.SpreadLightingUpdates = false;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		const ReadbackImage image = RenderToImage(renderer, scene, camera);
		CHECK(renderer.GetStats().ReflectionProbes == RenderData::c_MaxReflectionProbes);
		const glm::vec3 pixel = LinearPixel(image, glm::uvec2(c_Size / 2, c_Size / 2));
		CAPTURE(pixel);
		CHECK(pixel.g == doctest::Approx(green.g).epsilon(0.06));
		CHECK(pixel.r < 0.01f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Spread over frames at most two captures convert per frame, else all in the first")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		for (int index = 0; index < 5; index++)
			AddProbe(scene, AddCapture(assets, glm::vec3(0.1f * static_cast<float>(index + 1))), glm::vec3(static_cast<float>(index) - 2.0f, 0.0f, 0.0f),
				glm::vec3(0.4f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 6.0f), glm::vec3(0.0f));

		SceneRenderer spread(ExactSpecification());
		spread.SetViewportSize(c_Size, c_Size);
		const uint32_t expected[3][3] = { { 2, 2, 3 }, { 2, 4, 1 }, { 1, 5, 0 } }; // Conversions, probes shaded, probes pending
		for (const auto& frame : expected)
		{
			REQUIRE(spread.Render(scene, camera));
			const SceneRendererStats stats = spread.GetStats();
			CHECK(stats.ReflectionProbeConversions == frame[0]);
			CHECK(stats.ReflectionProbes == frame[1]);
			CHECK(stats.ReflectionProbesPending == frame[2]);
		}

		SceneRendererSpecification single = ExactSpecification();
		single.SpreadLightingUpdates = false;
		SceneRenderer atOnce(single);
		atOnce.SetViewportSize(c_Size, c_Size);
		const ReadbackImage first = RenderToImage(atOnce, scene, camera);
		CHECK(atOnce.GetStats().ReflectionProbeConversions == 5);
		CHECK(atOnce.GetStats().ReflectionProbes == 5);
		CHECK(atOnce.GetStats().ReflectionProbesPending == 0);
		// The spread renderer's image matches once all are converted.
		const ReadbackImage settled = RenderToImage(spread, scene, camera);
		CHECK(first.Pixels == settled.Pixels);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("ReflectionProbeResolution sizes the cube array, and a new one's cubes take over once the probes in view converted")
	{
		// Medium's 128 texels per face, then High's 256: the cubes of 128 keep shading every probe in view while their captures
		// convert at 256, two per frame as always (also after a change made while no probe was in view, or in a scene without
		// probes), and the cubes of 256 take over in the frame that converts the last of them: the boxes never fall to the sky.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		// A matte ball in each box reads its own probe's diffuse light: uniform captures of 0.2, 0.4 and 0.6 in slots 0 to 2, so
		// the balls read 1 : 2 : 3 (a slot's irradiance read from another slot's layers would not).
		Scene scene;
		AddNeutralPostProcess(scene);
		MaterialProperties matte;
		matte.BaseColor = glm::vec4(1.0f);
		matte.Metallic = 0.0f;
		matte.Roughness = 1.0f;
		const AssetHandle material = assets.AddMaterial(matte);
		std::array<glm::vec3, 3> centers;
		for (int index = 0; index < 3; index++)
		{
			centers[index] = glm::vec3(static_cast<float>(index) * 1.5f - 1.5f, 0.0f, 0.0f);
			// The second is a room whose middle, and so its capture, has 0.5 and every other place the 0.4 its ball reads: with
			// its light by place lost on the way it would read 2.5.
			const float middle = index == 1 ? 0.5f : 0.2f * static_cast<float>(index + 1);
			Entity probe = AddProbe(scene, AddCapture(assets, glm::vec3(middle)), centers[index], glm::vec3(0.6f));
			if (index == 1)
			{
				ReflectionProbeComponent& room = probe.GetComponent<ReflectionProbeComponent>();
				room.Room = true;
				room.RoomLight = assets.Add(CreateRoomLight([](const glm::vec3& place, uint32_t) { return glm::vec3(glm::length(place) > 0.0f ? 0.4f : 0.5f); }), "RoomLight");
			}
			Entity ball = AddMesh(scene, BuiltinAssets::SphereMesh, material, centers[index], "Ball");
			ball.GetComponent<TransformComponent>().Scale = glm::vec3(0.5f);
			ball.GetComponent<MeshRendererComponent>().CastShadows = false;
		}
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 6.0f), glm::vec3(0.0f));
		// Ball 0 also reads the same at 256 as at 128: a uniform capture's irradiance is the capture whatever level the pass
		// reads, while a source size past that level's would sum texels it cannot read.
		std::optional<float> firstBall;
		const auto checkBalls = [&](const ReadbackImage& image)
		{
			std::array<float, 3> read;
			for (int index = 0; index < 3; index++)
				read[index] = LinearPixel(image, ProjectToPixel(camera, centers[index], c_Size)).g;
			CAPTURE(read[0]);
			CAPTURE(read[1]);
			CAPTURE(read[2]);
			REQUIRE(read[0] > 0.1f);
			CHECK(read[1] / read[0] == doctest::Approx(2.0).epsilon(0.03).scale(0.0));
			CHECK(read[2] / read[0] == doctest::Approx(3.0).epsilon(0.03).scale(0.0));
			if (!firstBall)
				firstBall = read[0];
			CHECK(read[0] == doctest::Approx(*firstBall).epsilon(0.02).scale(0.0));
		};
		const SceneCamera away = LookAt(glm::vec3(0.0f, 0.0f, 6.0f), glm::vec3(0.0f, 0.0f, 12.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		CHECK(renderer.GetSpecification().Quality.ReflectionProbeResolution == 128); // Medium, SceneRendererSpecification{}'s
		REQUIRE(renderer.Render(scene, camera));
		checkBalls(RenderToImage(renderer, scene, camera));
		REQUIRE(renderer.GetReflectionProbeArray());
		CHECK(renderer.GetReflectionProbeArray()->getDesc().width == 128);
		CHECK(renderer.GetStats().ReflectionProbes == 3);

		// Nothing is released (and the change alone returns false); a frame looking away converts nothing.
		RendererQualitySettings high = renderer.GetSpecification().Quality;
		high.ReflectionProbeResolution = 256;
		CHECK_FALSE(renderer.SetQuality(high));
		REQUIRE(renderer.GetReflectionProbeArray());
		CHECK(renderer.GetReflectionProbeArray()->getDesc().width == 128);
		REQUIRE(renderer.Render(scene, away));
		CHECK(renderer.GetStats().ReflectionProbeConversions == 0);
		CHECK(renderer.GetReflectionProbeArray()->getDesc().width == 128);

		// Back in view: two conversions under the cubes of 128, then the last one with the takeover. Captures wait for it.
		struct Expected
		{
			uint32_t Conversions, Shaded, Pending, Width;
		};
		for (const Expected& expected : { Expected { 2, 3, 3, 128 }, Expected { 1, 3, 0, 256 } })
		{
			checkBalls(RenderToImage(renderer, scene, camera));
			const SceneRendererStats stats = renderer.GetStats();
			CHECK(stats.ReflectionProbeConversions == expected.Conversions);
			CHECK(stats.ReflectionProbes == expected.Shaded);
			CHECK(stats.ReflectionProbesPending == expected.Pending);
			REQUIRE(renderer.GetReflectionProbeArray());
			CHECK(renderer.GetReflectionProbeArray()->getDesc().width == expected.Width);
		}
		CHECK(renderer.GetReflectionProbeArray()->getDesc().mipLevels == RenderData::c_ReflectionProbeMipCount);
		// The picture is that of a renderer made at 256, and a further frame converts nothing more.
		SceneRendererSpecification atHighSpecification = ExactSpecification();
		atHighSpecification.Quality.ReflectionProbeResolution = 256;
		atHighSpecification.SpreadLightingUpdates = false;
		SceneRenderer atHigh(atHighSpecification);
		atHigh.SetViewportSize(c_Size, c_Size);
		const ReadbackImage expectedImage = RenderToImage(atHigh, scene, camera);
		const ReadbackImage image = RenderToImage(renderer, scene, camera);
		CHECK(renderer.GetStats().ReflectionProbeConversions == 0);
		CHECK(image.Pixels == expectedImage.Pixels);
		checkBalls(image);

		// A change made in a scene without probes (a menu) spreads the conversions too once probes come into view.
		Scene menu;
		AddNeutralPostProcess(menu);
		SceneRenderer fromMenu(ExactSpecification());
		fromMenu.SetViewportSize(c_Size, c_Size);
		REQUIRE(fromMenu.Render(menu, camera));
		CHECK_FALSE(fromMenu.SetQuality(high));
		REQUIRE(fromMenu.Render(menu, camera));
		for (const uint32_t conversions : { 2u, 1u })
		{
			REQUIRE(fromMenu.Render(scene, camera));
			CHECK(fromMenu.GetStats().ReflectionProbeConversions == conversions);
		}
		REQUIRE(fromMenu.GetReflectionProbeArray());
		CHECK(fromMenu.GetReflectionProbeArray()->getDesc().width == 256);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A probe at 256 shows finer detail on a mirror ball")
	{
		// A checker capture reflected by a mirror ball inside the probe's box: at 256 texels per face the reflection keeps more of
		// the checker's edges than at 128 (gradient energy over the ball, the sky's 512 case's method).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::SphereMesh));
		Scene scene;
		AddNeutralPostProcess(scene);
		const AssetHandle checker = assets.Add(CreateCapture([](const glm::vec3& direction)
		{
			const float u = std::atan2(direction.z, direction.x) * 24.0f / glm::two_pi<float>();
			const float v = std::asin(std::clamp(direction.y, -1.0f, 1.0f)) * 12.0f / glm::pi<float>();
			const bool light = (static_cast<int>(std::floor(u)) + static_cast<int>(std::floor(v))) % 2 == 0;
			return glm::vec3(light ? 1.0f : 0.05f);
		}, 1024), "Checker");
		AddProbe(scene, checker, glm::vec3(0.0f), glm::vec3(5.0f));
		Entity ball = AddMirrorBall(scene, assets, glm::vec3(0.0f));
		ball.GetComponent<TransformComponent>().Scale = glm::vec3(2.0f);
		constexpr uint32_t c_BallSize = 256;
		// Half a unit around the ball's center (radius 1), where a pixel spans 0.22 degrees of reflected directions: finer than the
		// probe's texels at either size, so the picture shows what the probe holds.
		const SceneCamera camera = OrthographicLookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f), 0.5f);
		const auto gradientEnergy = [&](uint32_t resolution)
		{
			SceneRendererSpecification specification = ExactSpecification();
			specification.Quality.ReflectionProbeResolution = resolution;
			specification.SpecularAntiAliasing = false;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_BallSize, c_BallSize);
			REQUIRE(renderer.Render(scene, camera));
			REQUIRE(renderer.GetReflectionProbeArray());
			CHECK(renderer.GetReflectionProbeArray()->getDesc().width == resolution);
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
			double energy = 0.0;
			for (uint32_t y = 1; y + 1 < c_BallSize; y++)
			{
				for (uint32_t x = 1; x + 1 < c_BallSize; x++)
				{
					const float center = ReadHalfTexel(image, x, y).g;
					const float dx = ReadHalfTexel(image, x + 1, y).g - center;
					const float dy = ReadHalfTexel(image, x, y + 1).g - center;
					energy += static_cast<double>(dx) * dx + static_cast<double>(dy) * dy;
				}
			}
			return energy;
		};
		const double low = gradientEnergy(128);
		const double high = gradientEnergy(256);
		MESSAGE(fmt::format("Mirror ball gradient energy: 128 {:.2f}, 256 {:.2f} ({:.2f} times)", low, high, high / low));
		CHECK(low > 0.0);
		CHECK(high >= 1.5 * low);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture only the first of a frame's views waits for is still held whole until the streamer raises it")
	{
		// A probe bake renders six views per frame with one renderer. The view that sees the probe holds its capture whole; the
		// next view, which sees no probe, must not end that hold before the streamer's update between frames raises it.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr AssetHandle c_CaptureHandle = AssetHandle(0xA3101);
		const std::filesystem::path pack = WriteStreamingPack({ StreamingPackAsset { c_CaptureHandle, AssetType::Texture, "Lighting/Probe.hdr",
			CookEnvironmentMap(512, 256) } });
		std::string error;
		Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack, &error);
		REQUIRE_MESSAGE(manager, error);
		Scope<Scene> scene = CreateScope<Scene>("Probe");
		AddNeutralPostProcess(*scene);
		AddProbe(*scene, c_CaptureHandle, glm::vec3(0.0f), glm::vec3(5.0f));
		AddMesh(*scene, BuiltinAssets::SphereMesh, BuiltinAssets::DefaultMaterial, glm::vec3(0.0f), "Ball");
		const SceneCamera toward = LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f));
		const SceneCamera away = LookAt(glm::vec3(0.0f, 0.0f, 30.0f), glm::vec3(0.0f, 0.0f, 60.0f));
		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);

		// By the clock, as slow machines take many frames to read the levels on I/O jobs.
		uint32_t conversions = 0;
		const auto start = std::chrono::steady_clock::now();
		while (conversions == 0 && std::chrono::steady_clock::now() - start < std::chrono::seconds(30))
		{
			RunFrame(gpu, manager, renderer, *scene, toward);
			conversions += renderer.GetStats().ReflectionProbeConversions;
			REQUIRE(renderer.Render(*scene, away)); // In the same frame (Renderer::GetFrameNumber)
			CHECK(renderer.GetStats().ReflectionProbes == 0);
		}
		CHECK(conversions == 1);

		AssetManager::SetActive(nullptr);
		scene.reset();
		manager.reset();
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A probe's capture is held whole until converted, then drops to its tail")
	{
		// The capture streams like any texture: requested through the frame's resolve cache, it arrives with its tail; nothing
		// draws it, so only the probe cache's hold raises it whole for the conversion. Once converted the hold ends and its
		// levels drop to the tail again, while the probe keeps lighting from its slot.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr AssetHandle c_CaptureHandle = AssetHandle(0xA3100);
		const std::filesystem::path pack = WriteStreamingPack({ StreamingPackAsset { c_CaptureHandle, AssetType::Texture, "Lighting/Probe.hdr",
			CookEnvironmentMap(512, 256) } });
		std::string error;
		Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack, &error);
		REQUIRE_MESSAGE(manager, error);
		TextureStreamer* streamer = TextureStreamer::Find(*manager);
		REQUIRE(streamer);
		Scope<Scene> scene = CreateScope<Scene>("Probe");
		AddNeutralPostProcess(*scene);
		AddProbe(*scene, c_CaptureHandle, glm::vec3(0.0f), glm::vec3(5.0f));
		AddMesh(*scene, BuiltinAssets::SphereMesh, BuiltinAssets::DefaultMaterial, glm::vec3(0.0f), "Ball");
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f));
		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);

		// Until it converted (its levels load on I/O jobs): by the clock, as slow machines take many frames.
		uint32_t conversions = 0;
		bool sawPending = false;
		const auto loadStart = std::chrono::steady_clock::now();
		while (conversions == 0 && std::chrono::steady_clock::now() - loadStart < std::chrono::seconds(60))
		{
			RunFrame(gpu, manager, renderer, *scene, camera);
			conversions += renderer.GetStats().ReflectionProbeConversions;
			sawPending = sawPending || renderer.GetStats().ReflectionProbesPending > 0;
		}
		REQUIRE(conversions == 1);
		CHECK(sawPending); // It arrived with its tail first
		const Ref<Texture> capture = std::dynamic_pointer_cast<Texture>(manager->PeekLoadedAsset(c_CaptureHandle));
		REQUIRE(capture);
		REQUIRE(capture->GetTailLevel() > 0);
		CHECK(capture->GetResidentLevel() == 0); // Raised whole by the hold
		CHECK(manager->GetStats().Detail.LevelsRaised == capture->GetTailLevel());

		// Released after the conversion: after the streamer's idle drop time its levels drop to the tail, and the probe keeps its
		// slot without converting again.
		streamer->SetIdleDropSeconds(0.2);
		const auto start = std::chrono::steady_clock::now();
		bool dropped = false;
		while (!dropped && std::chrono::steady_clock::now() - start < std::chrono::seconds(30))
		{
			RunFrame(gpu, manager, renderer, *scene, camera);
			CHECK(renderer.GetStats().ReflectionProbeConversions == 0);
			CHECK(renderer.GetStats().ReflectionProbes == 1);
			dropped = capture->GetResidentLevel() == capture->GetTailLevel();
		}
		CHECK(dropped);

		AssetManager::SetActive(nullptr);
		scene.reset();
		manager.reset();
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Automatic exposure starts from the first frame whose probes are there, and waits for them a second at most")
	{
		// A level loaded into a room: the sky lights it until its probe's capture is there. An exposure that settled on those
		// frames left the finished room dark for seconds. The wall's light stands for the room's: far brighter before.
		constexpr int c_MiddleGray = 118; // 0.18 encoded as sRGB
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle before = assets.AddMaterial(Emitting(8.0f));
		const AssetHandle finished = assets.AddMaterial(Emitting(0.5f));
		Scene scene;
		AddNeutralPostProcess(scene).AutoExposure = true;
		Entity wall = AddMesh(scene, BuiltinAssets::QuadMesh, before, glm::vec3(0.0f), "Wall");
		wall.GetComponent<TransformComponent>().Scale = glm::vec3(20.0f); // Fills the view
		Entity probe = AddProbe(scene, AssetHandle(0), glm::vec3(0.0f), glm::vec3(5.0f));
		// Not uploaded yet: the probe waits for it.
		const Ref<Texture> capture = CreateCapture([](const glm::vec3&) { return glm::vec3(0.2f); }, 64);
		const std::vector<ReflectionProbeCaptureOverride> captures = { { probe, capture, AssetHandle() } };
		SceneRenderOptions options;
		options.ReflectionProbeCaptures = captures;
		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f));
		const auto show = [&wall](AssetHandle material)
		{
			wall.GetComponent<MeshRendererComponent>().Material = material;
			wall.MarkModified<MeshRendererComponent>();
		};
		const auto renderCenter = [&](float seconds, uint32_t pending)
		{
			options.AdaptationSeconds = seconds;
			const ReadbackImage image = RenderToImage(renderer, scene, camera, options);
			CHECK(renderer.GetStats().ReflectionProbesPending == pending);
			return static_cast<int>(GetPixelRGBA8(image, c_Size / 2, c_Size / 2).r);
		};

		// The time stands still: whatever the exposure does here is the jump, not the eye's adaptation.
		renderer.ResetExposureAdaptation();
		CHECK(std::abs(renderCenter(0.0f, 1) - c_MiddleGray) <= 4);
		CHECK(std::abs(renderCenter(0.0f, 1) - c_MiddleGray) <= 4);
		assets.Add(capture, "Capture");
		show(finished);
		CHECK(std::abs(renderCenter(0.0f, 0) - c_MiddleGray) <= 4);
		// That was the last jump: from here on it adapts.
		show(before);
		CHECK(renderCenter(0.0f, 0) > 200);

		// A capture that never comes: the jumps end once the wait is over, and each reset has a wait of its own.
		const Ref<Texture> never = CreateCapture([](const glm::vec3&) { return glm::vec3(0.2f); }, 64);
		const std::vector<ReflectionProbeCaptureOverride> missing = { { probe, never, AssetHandle() } };
		options.ReflectionProbeCaptures = missing;
		for (int reset = 0; reset < 2; reset++)
		{
			show(finished);
			renderer.ResetExposureAdaptation();
			for (float waited = 0.0f; waited < SceneRenderer::c_MaxExposureResetWait; waited += 0.25f)
				CHECK(std::abs(renderCenter(0.25f, 1) - c_MiddleGray) <= 4);
			show(before);
			CHECK(renderCenter(0.0f, 1) > 200);
		}
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A loaded scene is ready to show once its probes' captures are whole, so its first frame lights the rooms")
	{
		// The load brings the capture in with its mip tail. Without the preload the renderer asked for the rest in the scene's
		// first frame, and the sky lit the room until it came.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr AssetHandle c_CaptureHandle = AssetHandle(0xA3105);
		const std::filesystem::path pack = WriteStreamingPack({ StreamingPackAsset { c_CaptureHandle, AssetType::Texture, "Lighting/Probe.hdr",
			CookEnvironmentMap(512, 256) } });
		std::string error;
		Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack, &error);
		REQUIRE_MESSAGE(manager, error);
		AssetManager::SetActive(manager);
		const auto frame = [&gpu, &manager](const auto& run)
		{
			REQUIRE(gpu.GetDevice().BeginFrame());
			Strata::Renderer::BeginFrame();
			manager->Update();
			run();
			gpu.GetDevice().EndFrame();
		};
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		// As a scene's load does (SceneLoader), what it uses first.
		manager->RequestLoad(c_CaptureHandle);
		while (!manager->PeekLoadedAsset(c_CaptureHandle) && std::chrono::steady_clock::now() < deadline)
			frame([] {});
		const Ref<Texture> capture = std::dynamic_pointer_cast<Texture>(manager->PeekLoadedAsset(c_CaptureHandle));
		REQUIRE(capture);
		REQUIRE(capture->GetResidentLevel() > 0);

		Scope<Scene> scene = CreateScope<Scene>("Room");
		AddNeutralPostProcess(*scene);
		AddProbe(*scene, c_CaptureHandle, glm::vec3(0.0f), glm::vec3(5.0f));
		AddMesh(*scene, BuiltinAssets::SphereMesh, BuiltinAssets::DefaultMaterial, glm::vec3(0.0f), "Ball");
		const auto start = std::chrono::steady_clock::now();
		bool ready = false;
		while (!ready && std::chrono::steady_clock::now() < deadline)
		{
			frame([&]
			{
				SceneWorkBudget budget = SceneWorkBudget::ForFrame(scene->GetSettings());
				ready = RenderScene::PrepareLoadedScene(*scene, budget);
			});
		}
		REQUIRE(ready);
		// A caller that waits for more goes on calling (the renderer's pipelines): it stays ready, and the capture whole.
		const uint32_t residentLevel = capture->GetResidentLevel();
		for (uint32_t call = 0; call < 20; call++)
		{
			frame([&]
			{
				SceneWorkBudget budget = SceneWorkBudget::ForFrame(scene->GetSettings());
				CHECK(RenderScene::PrepareLoadedScene(*scene, budget));
			});
		}
		CHECK(capture->GetResidentLevel() <= residentLevel);
		// Whole, unless this machine took longer than the preload waits.
		const bool inTime = std::chrono::steady_clock::now() - start < ReflectionProbePreload::c_MaxWait;
		CHECK((capture->GetResidentLevel() == 0 || !inTime));
		if (capture->GetResidentLevel() == 0)
		{
			SceneRenderer renderer;
			renderer.SetViewportSize(c_Size, c_Size);
			RunFrame(gpu, manager, renderer, *scene, LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f)));
			CHECK(renderer.GetStats().ReflectionProbes == 1);
			CHECK(renderer.GetStats().ReflectionProbesPending == 0);
		}
		else
		{
			MESSAGE("the capture took longer than the preload waits");
		}

		AssetManager::SetActive(nullptr);
		scene.reset();
		manager.reset();
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("After a new resolution a probe whose capture dropped to its tail keeps its old cube until converted again")
	{
		// An exported game's captures stream: once converted, a capture drops to its tail. When the player then picks another
		// resolution, the capture must stream in whole again before it converts; the cubes of the old resolution light the box
		// meanwhile, never the sky.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr AssetHandle c_CaptureHandle = AssetHandle(0xA3102);
		const std::filesystem::path pack = WriteStreamingPack({ StreamingPackAsset { c_CaptureHandle, AssetType::Texture, "Lighting/Probe.hdr",
			CookEnvironmentMap(512, 256) } });
		std::string error;
		Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack, &error);
		REQUIRE_MESSAGE(manager, error);
		TextureStreamer* streamer = TextureStreamer::Find(*manager);
		REQUIRE(streamer);
		Scope<Scene> scene = CreateScope<Scene>("Probe");
		AddNeutralPostProcess(*scene);
		AddProbe(*scene, c_CaptureHandle, glm::vec3(0.0f), glm::vec3(5.0f));
		AddMesh(*scene, BuiltinAssets::SphereMesh, BuiltinAssets::DefaultMaterial, glm::vec3(0.0f), "Ball");
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f));
		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		const auto arrayWidth = [&renderer]
		{
			nvrhi::ITexture* array = renderer.GetReflectionProbeArray();
			return array ? array->getDesc().width : 0u;
		};

		// Converted at 128, then dropped to its tail: by the clock, as slow machines take many frames on I/O jobs.
		uint32_t conversions = 0;
		auto start = std::chrono::steady_clock::now();
		while (conversions == 0 && std::chrono::steady_clock::now() - start < std::chrono::seconds(60))
		{
			RunFrame(gpu, manager, renderer, *scene, camera);
			conversions += renderer.GetStats().ReflectionProbeConversions;
		}
		REQUIRE(conversions == 1);
		const Ref<Texture> capture = std::dynamic_pointer_cast<Texture>(manager->PeekLoadedAsset(c_CaptureHandle));
		REQUIRE(capture);
		REQUIRE(capture->GetTailLevel() > 0);
		streamer->SetIdleDropSeconds(0.2);
		start = std::chrono::steady_clock::now();
		bool dropped = false;
		while (!dropped && std::chrono::steady_clock::now() - start < std::chrono::seconds(30))
		{
			RunFrame(gpu, manager, renderer, *scene, camera);
			dropped = capture->GetResidentLevel() == capture->GetTailLevel();
		}
		REQUIRE(dropped);
		CHECK(arrayWidth() == 128);

		// Every frame until the cubes of 256 take over shades the box with the probe.
		RendererQualitySettings high = renderer.GetQuality();
		high.ReflectionProbeResolution = 256;
		CHECK_FALSE(renderer.SetQuality(high));
		uint32_t framesWithoutProbe = 0;
		uint32_t framesPending = 0;
		conversions = 0;
		start = std::chrono::steady_clock::now();
		while (arrayWidth() != 256 && std::chrono::steady_clock::now() - start < std::chrono::seconds(60))
		{
			RunFrame(gpu, manager, renderer, *scene, camera);
			conversions += renderer.GetStats().ReflectionProbeConversions;
			framesWithoutProbe += renderer.GetStats().ReflectionProbes == 1 ? 0u : 1u;
			framesPending += renderer.GetStats().ReflectionProbesPending > 0 ? 1u : 0u;
		}
		CHECK(arrayWidth() == 256);
		CHECK(framesWithoutProbe == 0);
		CHECK(framesPending > 0); // Its capture had to stream in whole again first
		CHECK(conversions == 1);
		CHECK(renderer.GetStats().ReflectionProbesPending == 0);

		AssetManager::SetActive(nullptr);
		scene.reset();
		manager.reset();
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A room is lit once its capture and its light by place are whole, and keeps both when they drop and at a new resolution")
	{
		// The two textures stream apart. Shown by its capture alone while the light by place still loads, a room would change its
		// walls' light as a level opens; and a slot that lost its light on the way to a new resolution would leave the box to the sky.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr AssetHandle c_CaptureHandle = AssetHandle(0xA3103);
		constexpr AssetHandle c_LightHandle = AssetHandle(0xA3104);
		const std::filesystem::path pack = WriteStreamingPack({
			StreamingPackAsset { c_CaptureHandle, AssetType::Texture, "Lighting/Probe.hdr", CookEnvironmentMap(512, 256) },
			StreamingPackAsset { c_LightHandle, AssetType::Texture, "Lighting/Probe light.hdr",
				CookEnvironmentMap(RenderData::c_RoomLightWidth, RenderData::c_RoomLightHeight) } });
		std::string error;
		Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack, &error);
		REQUIRE_MESSAGE(manager, error);
		TextureStreamer* streamer = TextureStreamer::Find(*manager);
		REQUIRE(streamer);
		streamer->SetIdleDropSeconds(3600.0); // Nothing drops before the case asks for it
		Scope<Scene> scene = CreateScope<Scene>("Room");
		AddNeutralPostProcess(*scene);
		Entity probe = AddProbe(*scene, c_CaptureHandle, glm::vec3(0.0f), glm::vec3(5.0f));
		AddMesh(*scene, BuiltinAssets::SphereMesh, BuiltinAssets::DefaultMaterial, glm::vec3(0.0f), "Ball");
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f));
		const auto runUntil = [&](SceneRenderer& renderer, const auto& isDone, const auto& checkFrame)
		{
			// By the clock: slow machines take many frames to read the levels on I/O jobs.
			const auto start = std::chrono::steady_clock::now();
			do
			{
				RunFrame(gpu, manager, renderer, *scene, camera);
				checkFrame();
			} while (!isDone() && std::chrono::steady_clock::now() - start < std::chrono::seconds(60));
			return isDone();
		};

		// The capture arrives first: whole for a renderer that draws the probe without a room's light.
		{
			SceneRenderer first;
			first.SetViewportSize(c_Size, c_Size);
			REQUIRE(runUntil(first, [&first] { return first.GetStats().ReflectionProbes == 1; }, [] {}));
		}
		const Ref<Texture> capture = std::dynamic_pointer_cast<Texture>(manager->PeekLoadedAsset(c_CaptureHandle));
		REQUIRE(capture);
		REQUIRE(capture->GetResidentLevel() == 0);
		REQUIRE_FALSE(manager->PeekLoadedAsset(c_LightHandle));

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		probe.GetComponent<ReflectionProbeComponent>().Room = true;
		probe.GetComponent<ReflectionProbeComponent>().RoomLight = c_LightHandle;
		uint32_t framesWaiting = 0;
		uint32_t conversions = 0;
		REQUIRE(runUntil(renderer, [&conversions] { return conversions > 0; }, [&]
		{
			conversions += renderer.GetStats().ReflectionProbeConversions;
			if (conversions > 0)
				return;
			framesWaiting++;
			CHECK(renderer.GetStats().ReflectionProbes == 0);
			CHECK(renderer.GetStats().ReflectionProbesPending == 1);
		}));
		REQUIRE(conversions == 1);
		CHECK(framesWaiting > 0);
		CHECK(renderer.GetStats().ReflectionProbes == 1);
		CHECK(renderer.GetStats().RoomLights == 1);
		const Ref<Texture> light = std::dynamic_pointer_cast<Texture>(manager->PeekLoadedAsset(c_LightHandle));
		REQUIRE(light);
		REQUIRE(light->GetTailLevel() > 0);
		CHECK(light->GetResidentLevel() == 0);

		// Both drop to their tails; the slot keeps lighting the room.
		streamer->SetIdleDropSeconds(0.2);
		uint32_t framesOtherwise = 0;
		const auto count = [&]
		{
			const SceneRendererStats& stats = renderer.GetStats();
			conversions += stats.ReflectionProbeConversions;
			framesOtherwise += stats.ReflectionProbes == 1 && stats.RoomLights == 1 ? 0u : 1u;
		};
		conversions = 0;
		CHECK(runUntil(renderer, [&]
			{ return capture->GetResidentLevel() == capture->GetTailLevel() && light->GetResidentLevel() == light->GetTailLevel(); }, count));
		CHECK(conversions == 0);
		CHECK(framesOtherwise == 0);

		// A new resolution: every frame until the cubes of 256 take over, and after, shades the room with both.
		RendererQualitySettings high = renderer.GetQuality();
		high.ReflectionProbeResolution = 256;
		CHECK_FALSE(renderer.SetQuality(high));
		CHECK(runUntil(renderer, [&]
			{ return renderer.GetReflectionProbeArray() && renderer.GetReflectionProbeArray()->getDesc().width == 256; }, count));
		CHECK(conversions == 1);
		CHECK(framesOtherwise == 0);
		conversions = 0;
		RunFrame(gpu, manager, renderer, *scene, camera);
		count();
		CHECK(conversions == 0);
		CHECK(framesOtherwise == 0);

		AssetManager::SetActive(nullptr);
		scene.reset();
		manager.reset();
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("ProbeCapture draws no sun disk and changes nothing else")
	{
		// A reflection probe's view (SceneRenderOptions::ProbeCapture): the atmosphere's background without the sun's disk, which
		// in a capture would light surfaces again, unshadowed and in the wrong place, while the directional light lights them.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().Source = SkyLightSource::Atmosphere;
		const glm::vec3 travel = SunDirection(30.0f, 0.0f);
		AddSun(scene, travel, 100000.0f, false);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f) - travel);
		SceneRenderer renderer(ExactSpecification());
		constexpr uint32_t c_DiskSize = 256;
		renderer.SetViewportSize(c_DiskSize, c_DiskSize);
		SceneRenderOptions options;
		options.HDROutput = true;
		options.PreExposure = 1e-5f; // The disk's 1e9 nits stay below the half floats' largest value
		const auto render = [&](bool probeCapture)
		{
			options.ProbeCapture = probeCapture;
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			do
			{
				REQUIRE(renderer.Render(scene, camera, nullptr, options));
				gpu.GetDevice().WaitForIdle();
			} while (!renderer.GetStats().EnvironmentLighting && std::chrono::steady_clock::now() < deadline);
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			return TAA::ReadHDR(renderer.GetHDRTexture());
		};
		const std::vector<glm::vec3> withDisk = render(false);
		const std::vector<glm::vec3> withoutDisk = render(true);
		const glm::vec2 sun = glm::vec2(ProjectToPixel(camera, camera.Position - travel * 100.0f, c_DiskSize)) + glm::vec2(0.5f);
		uint32_t differingOutside = 0;
		float sunWith = 0.0f;
		float sunWithout = 0.0f;
		for (uint32_t y = 0; y < c_DiskSize; y++)
		{
			for (uint32_t x = 0; x < c_DiskSize; x++)
			{
				const size_t pixel = static_cast<size_t>(y) * c_DiskSize + x;
				const float distance = glm::length(glm::vec2(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f) - sun);
				if (distance > 6.0f)
					differingOutside += withDisk[pixel] != withoutDisk[pixel] ? 1u : 0u;
				else if (distance < 1.0f)
				{
					sunWith = std::max(sunWith, withDisk[pixel].r);
					sunWithout = std::max(sunWithout, withoutDisk[pixel].r);
				}
			}
		}
		CAPTURE(sunWith);
		CAPTURE(sunWithout);
		CHECK(differingOutside == 0u);
		CHECK(sunWith > 10.0f * sunWithout);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("ProbeCapture leaves the lights' highlights out and keeps their diffuse light")
	{
		// A light's highlight depends on where it is seen from: baked into a capture from the probe's center and looked up from
		// elsewhere, a polished tank's sun streak showed on wet ground as a bright patch in the wrong place (lookdev.patch). With
		// the sun behind the camera, a polished metal ball's highlight faces it; a matte wall behind the ball is lit head-on.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::vec3(0.0f, 0.0f, -1.0f), 3.0f, false);
		MaterialProperties polished;
		polished.BaseColor = glm::vec4(1.0f);
		polished.Metallic = 1.0f;
		polished.Roughness = 0.2f;
		AddMesh(scene, BuiltinAssets::SphereMesh, assets.AddMaterial(polished), glm::vec3(0.0f), "Ball");
		MaterialProperties matte;
		matte.BaseColor = glm::vec4(1.0f);
		matte.Metallic = 0.0f;
		matte.Roughness = 1.0f;
		Entity wall = AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(matte), glm::vec3(0.0f, 0.0f, -3.0f), "Wall");
		TransformComponent& wallTransform = wall.GetComponent<TransformComponent>();
		wallTransform.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		wallTransform.Scale = glm::vec3(20.0f);
		wall.MarkModified<TransformComponent>();
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.HDROutput = true;
		options.PreExposure = 1.0f;
		const auto render = [&](bool probeCapture)
		{
			options.ProbeCapture = probeCapture;
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			gpu.GetDevice().WaitForIdle();
			return TAA::ReadHDR(renderer.GetHDRTexture());
		};
		const std::vector<glm::vec3> view = render(false);
		const std::vector<glm::vec3> capture = render(true);
		const size_t ball = static_cast<size_t>(c_Size / 2) * c_Size + c_Size / 2;
		// The wall beside the ball, a quarter of the view from its left edge.
		const size_t wallPixel = static_cast<size_t>(c_Size / 2) * c_Size + c_Size / 8;
		CAPTURE(view[ball].r);
		CAPTURE(capture[ball].r);
		CAPTURE(view[wallPixel].r);
		CAPTURE(capture[wallPixel].r);
		CHECK(view[ball].r > 10.0f * capture[ball].r);
		CHECK(view[wallPixel].r > 0.1f);
		CHECK(capture[wallPixel].r == doctest::Approx(view[wallPixel].r).epsilon(0.03));
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
