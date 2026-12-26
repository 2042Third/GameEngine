#include "Renderer/CharacterSceneTestUtils.h"
#include "Renderer/GIScenes.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Renderer/DeferredReleaseQueue.h"
#include "Strata/Renderer/GlobalIlluminationLayout.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// What only rays against the scene's triangles give global illumination (the quality row's traced levels; Docs/DeveloperGuide.md,
// "Global illumination": GI on rays): lamps at the hits, and characters. What both tracers hold is in the other suites, which run a
// second time with --gi-rays.

namespace
{

	constexpr glm::uvec2 c_ImageSize { 640, 360 };
	// The frames after which light a changed lamp or a walking character no longer sends is gone: short of the 32 of a cycle of turns
	// and far short of the history's 256.
	constexpr uint32_t c_FollowFrames = 24;

	SceneRendererSpecification RaySpecification(GlobalIlluminationLevel level)
	{
		SceneRendererSpecification specification = ExactSpecification();
		specification.Quality.GlobalIllumination = level;
		specification.GlobalIllumination.VoxelizeTrianglesOnCut = 0; // The first frame is complete
		specification.GlobalIllumination.BounceGain = 1.0f;          // Every bounce
		return specification;
	}

	SceneRenderOptions FieldOptions(float preExposure)
	{
		SceneRenderOptions options;
		options.LightingView = SceneLightingView::GlobalIllumination;
		options.HDROutput = true;
		options.PreExposure = preExposure;
		return options;
	}

	float Luminance(const glm::vec3& color)
	{
		return 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
	}

	// The gi view's mean luminance (nits) over the surface points the camera sees, in the frame rendered last.
	float ReadMean(SceneRenderer& renderer, const SceneCamera& camera, float preExposure, const std::vector<TracePoint>& points)
	{
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
		REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
		float sum = 0.0f;
		for (const TracePoint& point : points)
		{
			const glm::uvec2 pixel = ProjectToPixel(camera, point.Point + point.Normal * 0.005f, image.Width, image.Height);
			REQUIRE(pixel.x < image.Width);
			REQUIRE(pixel.y < image.Height);
			sum += Luminance(glm::vec3(ReadHalfTexel(image, pixel.x, pixel.y))) / preExposure;
		}
		return sum / static_cast<float>(points.size());
	}

}

TEST_SUITE("GPU.SceneRenderer.GlobalIlluminationRays")
{
	TEST_CASE("The traced levels march on a graphics card without ray tracing")
	{
		// Run a second time without the device's ray tracing (StrataTests.GPU.NoRayTracing).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const bool rays = gpu.GetDevice().GetInfo().SupportsRayQuery;
		SceneTestAssets assets;
		Scene scene;
		BuildGlowingBox(scene, assets, glm::vec3(-2.0f, 0.0f, -2.0f), glm::vec3(2.0f, 3.0f, 2.0f), 0.5f, 100.0f);
		const SceneCamera camera = MeasureCamera(glm::vec3(0.0f, 1.5f, 1.6f), glm::vec3(0.0f, 1.5f, -2.0f), 75.0f, c_ImageSize);
		constexpr float c_PreExposure = 1.0f / 256.0f;
		const auto render = [&](GlobalIlluminationLevel level, uint64_t& outMemory)
		{
			SceneRenderer renderer(RaySpecification(level));
			renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
			for (uint32_t frame = 0; frame < 4; frame++)
				REQUIRE(RenderGIFrame(renderer, scene, camera, FieldOptions(c_PreExposure)));
			CHECK(renderer.GetStats().GlobalIllumination);
			CHECK(renderer.GetStats().GlobalIlluminationRays == (rays && RendererQuality::IsTracedGlobalIllumination(level)));
			outMemory = renderer.GetGlobalIlluminationMemoryBytes();
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
			return image;
		};
		uint64_t marchedMemory = 0;
		uint64_t tracedMemory = 0;
		const ReadbackImage marched = render(GlobalIlluminationLevel::High, marchedMemory);
		const ReadbackImage traced = render(GlobalIlluminationLevel::HighTraced, tracedMemory);
		MESSAGE((rays ? "with" : "without") << " ray queries: " << marchedMemory << " bytes marched, " << tracedMemory << " traced");
		CHECK((marched.Pixels == traced.Pixels) == !rays);
		CHECK((tracedMemory == marchedMemory) == !rays);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A lamp's light bounces in a closed room, and follows the lamp")
	{
		// A white lamp in the middle of a closed 4 m cube of albedo rho. What it sends out is absorbed by the walls, so over a wall
		// (all six are alike) the light that bounced is rho / (1 - rho) of what the lamp sends there: phi / A on average, phi = 4 pi I.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr float c_Albedo = 0.5f;
		constexpr float c_Candela = 2400.0f;
		constexpr float c_PreExposure = 1.0f / 1024.0f;
		SceneTestAssets assets;
		Scene scene;
		BuildGlowingBox(scene, assets, glm::vec3(-2.0f, 0.0f, -2.0f), glm::vec3(2.0f, 4.0f, 2.0f), c_Albedo, 0.0f);
		Entity lamp = AddPointLight(scene, glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(1.0f), c_Candela, 100.0f);
		const SceneCamera camera = MeasureCamera(glm::vec3(0.0f, 2.0f, 1.9f), glm::vec3(0.0f, 2.0f, -2.0f), 75.0f, c_ImageSize);
		std::vector<TracePoint> wall;
		for (uint32_t row = 0; row < 8; row++)
		{
			for (uint32_t column = 0; column < 8; column++)
				wall.push_back({ glm::vec3(-1.75f + 0.5f * static_cast<float>(column), 0.25f + 0.5f * static_cast<float>(row), -2.0f), glm::vec3(0.0f, 0.0f, 1.0f) });
		}
		const auto setLamp = [&](float intensity)
		{
			scene.GetRegistry().patch<PointLightComponent>(lamp.GetHandle(), [&](PointLightComponent& light) { light.Intensity = intensity; });
		};
		SceneRenderer renderer(RaySpecification(GlobalIlluminationLevel::HighTraced));
		renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
		const SceneRenderOptions options = FieldOptions(c_PreExposure);
		(void)RenderUntilSettled(renderer, scene, camera, options, RenderData::c_GIMaxSettleFrames);
		CHECK(renderer.GetStats().GIHistoryRegions == 0);
		const float expected = 4.0f * glm::pi<float>() * c_Candela * c_Albedo / (1.0f - c_Albedo) / 96.0f / glm::pi<float>();
		const float lit = ReadMean(renderer, camera, c_PreExposure, wall);
		MESSAGE("the wall's mean: " << lit << " nits against " << expected);
		CHECK(lit == doctest::Approx(expected).epsilon(0.15));

		// Dimmed to a tenth: the history of what the lamp reaches starts again, so its old light does not linger.
		setLamp(0.1f * c_Candela);
		REQUIRE(RenderGIFrame(renderer, scene, camera, options));
		CHECK(renderer.GetStats().GIHistoryRegions == 1);
		CHECK_FALSE(renderer.GetStats().GlobalIlluminationSettled);
		for (uint32_t frame = 1; frame < c_FollowFrames; frame++)
			REQUIRE(RenderGIFrame(renderer, scene, camera, options));
		const float dimmed = ReadMean(renderer, camera, c_PreExposure, wall);
		MESSAGE("dimmed to a tenth, " << c_FollowFrames << " frames later: " << dimmed);
		CHECK(dimmed == doctest::Approx(0.1f * lit).epsilon(0.1));

		// Off: dark, but for what the halves cannot halve.
		setLamp(0.0f);
		for (uint32_t frame = 0; frame < 2 * c_FollowFrames; frame++)
			REQUIRE(RenderGIFrame(renderer, scene, camera, options));
		CHECK(ReadMean(renderer, camera, c_PreExposure, wall) < 0.002f * lit);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A lamp behind a wall lights no room beside it")
	{
		// The lamp stands 0.5 m outside the box's west wall: every hit inside takes a shadow ray to it. (A light that casts no shadows
		// lights through walls, its bounces as its direct light.)
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr float c_PreExposure = 1.0f;
		SceneTestAssets assets;
		Scene scene;
		BuildGlowingBox(scene, assets, glm::vec3(-2.0f, 0.0f, -2.0f), glm::vec3(2.0f, 4.0f, 2.0f), 0.5f, 0.0f);
		Entity lamp = AddPointLight(scene, glm::vec3(-2.7f, 2.0f, 0.0f), glm::vec3(1.0f), 2400.0f, 100.0f);
		scene.GetRegistry().patch<PointLightComponent>(lamp.GetHandle(), [](PointLightComponent& light) { light.CastShadows = true; });
		const SceneCamera camera = MeasureCamera(glm::vec3(0.0f, 2.0f, 1.9f), glm::vec3(0.0f, 2.0f, -2.0f), 75.0f, c_ImageSize);
		SceneRenderer renderer(RaySpecification(GlobalIlluminationLevel::HighTraced));
		renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
		(void)RenderUntilSettled(renderer, scene, camera, FieldOptions(c_PreExposure), RenderData::c_GIMaxSettleFrames);
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
		float largest = 0.0f;
		for (uint32_t y = 0; y < image.Height; y++)
		{
			for (uint32_t x = 0; x < image.Width; x++)
				largest = std::max(largest, Luminance(glm::vec3(ReadHalfTexel(image, x, y))) / c_PreExposure);
		}
		MESSAGE("the brightest pixel of the dark room: " << largest << " nits");
		CHECK(largest < 0.01f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A character in the sun reddens the ground beside it, and takes its light along")
	{
		// A red limb on a white ground under a low sun and no sky: what bounces is the limb's sunlit side alone, against the triangle
		// tracer's light of the same pose skinned on the CPU. The march has no characters. Then the limb runs 6 m away in its pose,
		// the entity staying where it was: its light leaves with it.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr float c_PreExposure = 1.0f / 4096.0f;
		constexpr uint32_t c_Joints = 4;
		constexpr float c_JointLength = 0.5f;
		SceneTestAssets assets;
		MaterialProperties red;
		red.BaseColor = glm::vec4(0.8f, 0.05f, 0.05f, 1.0f);
		red.Roughness = 1.0f;
		MaterialProperties white;
		white.BaseColor = glm::vec4(0.6f, 0.6f, 0.6f, 1.0f);
		white.Roughness = 1.0f;
		const AssetHandle ground = assets.AddMaterial(white);
		const auto addGround = [&](Scene& scene)
		{
			AddSun(scene, glm::normalize(glm::vec3(-1.0f, -0.6f, 0.0f)), 100000.0f);
			Entity slab = AddMesh(scene, BuiltinAssets::CubeMesh, ground, glm::vec3(0.0f, -0.25f, 0.0f), "Ground");
			slab.GetComponent<TransformComponent>().Scale = glm::vec3(40.0f, 0.5f, 40.0f);
			slab.MarkModified<TransformComponent>();
		};
		CharacterScene scene(assets, SkinSource(CreateSkinnedTube({ .Joints = c_Joints, .RingsPerJoint = 6, .Sides = 16, .JointLength = c_JointLength, .Radius = 0.35f })),
			assets.AddMaterial(red));
		addGround(scene.Contents);
		Entity limb = scene.Add(glm::vec3(0.0f));
		const auto poseAt = [&](const glm::vec3& place)
		{
			std::vector<glm::mat4> pose = SwayingChain(c_Joints, 1.0f, c_JointLength, 0.3f);
			for (glm::mat4& joint : pose)
				joint = glm::translate(glm::mat4(1.0f), place) * joint;
			return pose;
		};
		scene.SetPose(limb, poseAt(glm::vec3(0.0f)));
		SetGlobalIllumination(scene.Contents, true);

		// The ground on the sun's side of the limb, 0.8 to 1.4 m from its axis.
		std::vector<TracePoint> points;
		for (const float x : { 0.8f, 1.1f, 1.4f })
		{
			for (const float z : { -0.4f, 0.0f, 0.4f })
				points.push_back({ glm::vec3(x, 0.0f, z), glm::vec3(0.0f, 1.0f, 0.0f) });
		}
		const Ref<Scene> reference = scene.BuildReference();
		addGround(*reference);
		std::string error;
		const std::optional<TriangleTracer> tracer = TriangleTracer::Build(*reference, &error);
		REQUIRE_MESSAGE(tracer.has_value(), error);
		float expected = 0.0f;
		for (const glm::vec3& value : tracer->TraceAll(points, TriangleTracer::c_EveryBounce, 8192, 7))
			expected += Luminance(value) / static_cast<float>(points.size());
		REQUIRE(expected > 100.0f);

		const SceneCamera camera = MeasureCamera(glm::vec3(3.5f, 2.5f, 2.0f), glm::vec3(0.6f, 0.3f, 0.0f), 60.0f, c_ImageSize);
		const SceneRenderOptions options = FieldOptions(c_PreExposure);
		SceneRenderer renderer(RaySpecification(GlobalIlluminationLevel::HighTraced));
		renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
		(void)RenderUntilSettled(renderer, scene.Contents, camera, options, RenderData::c_GIMaxSettleFrames);
		CHECK(renderer.GetStats().GIHistoryRegions == 0);
		const float lit = ReadMean(renderer, camera, c_PreExposure, points);

		for (uint32_t frame = 1; frame <= c_FollowFrames; frame++)
		{
			scene.SetPose(limb, poseAt(glm::vec3(-0.25f * static_cast<float>(frame), 0.0f, 0.0f)));
			REQUIRE(RenderGIFrame(renderer, scene.Contents, camera, options));
			CHECK(renderer.GetStats().GIHistoryRegions == 2); // Where it is and where it was
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationSettled);
		}
		const float arrived = ReadMean(renderer, camera, c_PreExposure, points);
		(void)RenderUntilSettled(renderer, scene.Contents, camera, options, RenderData::c_GIMaxSettleFrames);
		// What the open ground reads without the limb (64 nits, 0.7% of the sunlit ground's own light, which the probes' harmonics
		// turn upward) is not the limb's.
		const float alone = ReadMean(renderer, camera, c_PreExposure, points);
		const float limbLight = lit - alone;
		MESSAGE("the limb's light on the ground beside it: " << limbLight << " nits against the tracer's " << expected << "; " << arrived - alone
			<< " in the frame it arrives 6 m away, the ground alone " << alone);
		CHECK(limbLight >= 0.75f * expected);
		CHECK(limbLight <= 1.25f * expected);
		CHECK(alone < 0.25f * expected);
		// At 15 m/s the few rays that met the limb leave the probes' means last (0.29 of it).
		CHECK(arrived - alone < 0.4f * limbLight);
		CHECK(arrived >= alone);

		// Gone: its light goes too, and what settled starts again.
		CHECK(renderer.GetStats().GlobalIlluminationSettled);
		scene.Contents.DestroyEntity(limb);
		for (uint32_t frame = 0; frame < 2 && renderer.GetStats().GlobalIlluminationSettled; frame++)
			REQUIRE(RenderGIFrame(renderer, scene.Contents, camera, options));
		CHECK_FALSE(renderer.GetStats().GlobalIlluminationSettled);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
