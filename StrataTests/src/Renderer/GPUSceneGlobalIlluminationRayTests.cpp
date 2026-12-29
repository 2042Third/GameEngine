#include "Renderer/CharacterSceneTestUtils.h"
#include "Renderer/GIScenes.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/PathTracingTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "TestHelpers.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Core/Log.h"
#include "Strata/Math/Math.h"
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
#include <glm/gtc/quaternion.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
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

	// The gi view's mean color (nits) over the surface points the camera sees, in the frame rendered last.
	glm::vec3 ReadMeanColor(SceneRenderer& renderer, const SceneCamera& camera, float preExposure, const std::vector<TracePoint>& points)
	{
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
		REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
		glm::vec3 sum(0.0f);
		for (const TracePoint& point : points)
		{
			const glm::uvec2 pixel = ProjectToPixel(camera, point.Point + point.Normal * 0.005f, image.Width, image.Height);
			REQUIRE(pixel.x < image.Width);
			REQUIRE(pixel.y < image.Height);
			sum += glm::vec3(ReadHalfTexel(image, pixel.x, pixel.y)) / preExposure;
		}
		return sum / static_cast<float>(points.size());
	}

	float ReadMean(SceneRenderer& renderer, const SceneCamera& camera, float preExposure, const std::vector<TracePoint>& points)
	{
		return Luminance(ReadMeanColor(renderer, camera, preExposure, points));
	}

	glm::vec3 GetMean(const std::vector<glm::vec3>& values)
	{
		glm::vec3 sum(0.0f);
		for (const glm::vec3& value : values)
			sum += value;
		return sum / static_cast<float>(values.size());
	}

	// The slabs of a closed room whose inside spans `minimum` to `maximum`, and a box.
	Entity AddSlab(Scene& scene, AssetHandle material, const glm::vec3& minimum, const glm::vec3& maximum)
	{
		Entity slab = AddMesh(scene, BuiltinAssets::CubeMesh, material, 0.5f * (minimum + maximum), "Slab");
		slab.GetComponent<TransformComponent>().Scale = maximum - minimum;
		slab.MarkModified<TransformComponent>();
		return slab;
	}

	void AddRoom(Scene& scene, AssetHandle material, const glm::vec3& minimum, const glm::vec3& maximum)
	{
		const glm::vec3 low = minimum - 0.2f;
		const glm::vec3 high = maximum + 0.2f;
		for (int axis = 0; axis < 3; axis++)
		{
			glm::vec3 inner = high;
			inner[axis] = minimum[axis];
			AddSlab(scene, material, low, inner);
			glm::vec3 outer = low;
			outer[axis] = maximum[axis];
			AddSlab(scene, material, outer, high);
		}
	}

	AssetHandle AddDiffuse(SceneTestAssets& assets, const glm::vec3& albedo, float emission = 0.0f)
	{
		MaterialProperties properties;
		properties.BaseColor = glm::vec4(albedo, 1.0f);
		properties.Roughness = 1.0f;
		properties.Metallic = 0.0f;
		properties.EmissiveColor = glm::vec3(1.0f);
		properties.EmissiveIntensity = emission;
		return assets.AddMaterial(properties);
	}

	void SetIntensity(Scene& scene, Entity lamp, float intensity)
	{
		scene.GetRegistry().patch<PointLightComponent>(lamp.GetHandle(), [&](PointLightComponent& light) { light.Intensity = intensity; });
	}

	void MoveTo(Entity entity, const glm::vec3& position)
	{
		entity.GetComponent<TransformComponent>().Translation = position;
		entity.MarkModified<TransformComponent>();
	}

	// The 32 x 32 pixel blocks' mean luminance of the gi view.
	std::vector<float> ReadBlocks(SceneRenderer& renderer)
	{
		constexpr uint32_t c_Block = 32;
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
		REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
		std::vector<float> blocks;
		for (uint32_t y = 0; y + c_Block <= image.Height; y += c_Block)
		{
			for (uint32_t x = 0; x + c_Block <= image.Width; x += c_Block)
			{
				float sum = 0.0f;
				for (uint32_t pixel = 0; pixel < c_Block * c_Block; pixel++)
					sum += Luminance(glm::vec3(ReadHalfTexel(image, x + pixel % c_Block, y + pixel / c_Block)));
				blocks.push_back(sum / static_cast<float>(c_Block * c_Block));
			}
		}
		return blocks;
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
		for (const GlobalIlluminationLevel level : { GlobalIlluminationLevel::LowTraced, GlobalIlluminationLevel::HighTraced, GlobalIlluminationLevel::UltraTraced })
		{
			const std::string name(RendererQuality::GlobalIlluminationLevelToString(level));
			CAPTURE(name);
			uint64_t marchedMemory = 0;
			uint64_t tracedMemory = 0;
			const ReadbackImage marched = render(RendererQuality::GetMarchedGlobalIllumination(level), marchedMemory);
			const ReadbackImage traced = render(level, tracedMemory);
			MESSAGE(name << std::string(rays ? " with" : " without") << " ray queries: " << marchedMemory << " bytes marched, " << tracedMemory << " traced");
			CHECK((marched.Pixels == traced.Pixels) == !rays);
			CHECK((tracedMemory == marchedMemory) == !rays);
		}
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
		SetIntensity(scene, lamp, 0.1f * c_Candela);
		REQUIRE(RenderGIFrame(renderer, scene, camera, options));
		CHECK(renderer.GetStats().GIHistoryRegions == 1);
		CHECK_FALSE(renderer.GetStats().GlobalIlluminationSettled);
		for (uint32_t frame = 1; frame < c_FollowFrames; frame++)
			REQUIRE(RenderGIFrame(renderer, scene, camera, options));
		const float dimmed = ReadMean(renderer, camera, c_PreExposure, wall);
		MESSAGE("dimmed to a tenth, " << c_FollowFrames << " frames later: " << dimmed);
		CHECK(dimmed == doctest::Approx(0.1f * lit).epsilon(0.1));

		// Off: dark, but for what the halves cannot halve.
		SetIntensity(scene, lamp, 0.0f);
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

		// Without shadows it is lit through the wall: the lamp is there and reaches the room.
		scene.GetRegistry().patch<PointLightComponent>(lamp.GetHandle(), [](PointLightComponent& light) { light.CastShadows = false; });
		(void)RenderUntilSettled(renderer, scene, camera, FieldOptions(c_PreExposure), RenderData::c_GIMaxSettleFrames);
		const float unshadowed = ReadMean(renderer, camera, c_PreExposure, { { glm::vec3(1.0f, 2.0f, -2.0f), glm::vec3(0.0f, 0.0f, 1.0f) } });
		MESSAGE("without shadows: " << unshadowed << " nits");
		CHECK(unshadowed > 10.0f);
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
		const glm::vec3 expectedColor = GetMean(tracer->TraceAll(points, TriangleTracer::c_EveryBounce, 8192, 7));
		const float expected = Luminance(expectedColor);
		REQUIRE(expected > 100.0f);

		const SceneCamera camera = MeasureCamera(glm::vec3(3.5f, 2.5f, 2.0f), glm::vec3(0.6f, 0.3f, 0.0f), 60.0f, c_ImageSize);
		const SceneRenderOptions options = FieldOptions(c_PreExposure);
		SceneRenderer renderer(RaySpecification(GlobalIlluminationLevel::HighTraced));
		renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
		(void)RenderUntilSettled(renderer, scene.Contents, camera, options, RenderData::c_GIMaxSettleFrames);
		CHECK(renderer.GetStats().GIHistoryRegions == 0);
		const glm::vec3 litColor = ReadMeanColor(renderer, camera, c_PreExposure, points);
		const float lit = Luminance(litColor);

		for (uint32_t frame = 1; frame <= c_FollowFrames; frame++)
		{
			scene.SetPose(limb, poseAt(glm::vec3(-0.25f * static_cast<float>(frame), 0.0f, 0.0f)));
			REQUIRE(RenderGIFrame(renderer, scene.Contents, camera, options));
			CHECK(renderer.GetStats().GIHistoryRegions == 2); // Where it is and where it was
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationSettled);
		}
		const float arrived = ReadMean(renderer, camera, c_PreExposure, points);
		(void)RenderUntilSettled(renderer, scene.Contents, camera, options, RenderData::c_GIMaxSettleFrames);
		// What the open ground reads without the limb (77 nits, 0.8% of the sunlit ground's own light, which the probes' harmonics
		// turn upward) is not the limb's. The limb hides a little of it, green and red alike, so its own green measures too low.
		const glm::vec3 aloneColor = ReadMeanColor(renderer, camera, c_PreExposure, points);
		const float alone = Luminance(aloneColor);
		const float limbLight = lit - alone;
		MESSAGE("the limb's light on the ground beside it: " << limbLight << " nits against the tracer's " << expected << "; " << arrived - alone
			<< " in the frame it arrives 6 m away, the ground alone " << alone);
		CHECK(limbLight >= 0.75f * expected);
		CHECK(limbLight <= 1.25f * expected);
		// As red as the tracer's.
		const glm::vec3 limbColor = litColor - aloneColor;
		const float redness = limbColor.r / std::max(limbColor.g, 1e-3f);
		const float expectedRedness = expectedColor.r / expectedColor.g;
		MESSAGE("its red over its green: " << redness << " against the tracer's " << expectedRedness);
		CHECK(redness >= 0.8f * expectedRedness);
		CHECK(redness <= 1.25f * expectedRedness);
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

	TEST_CASE("A character moved in its pose takes its light along")
	{
		// The red limb of the case above, its pose untouched: the entity itself is moved (a character on a lift, a teleport), which
		// changes no palette. Where it was and where it is are followed as if it had run there.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr float c_PreExposure = 1.0f / 4096.0f;
		SceneTestAssets assets;
		CharacterScene scene(assets, SkinSource(CreateSkinnedTube({ .Joints = 4, .RingsPerJoint = 6, .Sides = 16, .JointLength = 0.5f, .Radius = 0.35f })),
			AddDiffuse(assets, glm::vec3(0.8f, 0.05f, 0.05f)));
		AddSun(scene.Contents, glm::normalize(glm::vec3(-1.0f, -0.6f, 0.0f)), 100000.0f);
		AddSlab(scene.Contents, AddDiffuse(assets, glm::vec3(0.6f)), glm::vec3(-20.0f, -0.5f, -20.0f), glm::vec3(20.0f, 0.0f, 20.0f));
		Entity limb = scene.Add(glm::vec3(0.0f));
		scene.SetPose(limb, SwayingChain(4, 1.0f, 0.5f, 0.3f));
		SetGlobalIllumination(scene.Contents, true);
		const std::vector<TracePoint> points = { { glm::vec3(0.8f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f) }, { glm::vec3(1.1f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f) } };
		const SceneCamera camera = MeasureCamera(glm::vec3(3.5f, 2.5f, 2.0f), glm::vec3(0.6f, 0.3f, 0.0f), 60.0f, c_ImageSize);
		const SceneRenderOptions options = FieldOptions(c_PreExposure);
		SceneRenderer renderer(RaySpecification(GlobalIlluminationLevel::HighTraced));
		renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
		(void)RenderUntilSettled(renderer, scene.Contents, camera, options, RenderData::c_GIMaxSettleFrames);
		const float lit = ReadMean(renderer, camera, c_PreExposure, points);
		CHECK(renderer.GetStats().GIHistoryRegions == 0);

		MoveTo(limb, glm::vec3(-6.0f, 0.0f, 0.0f));
		REQUIRE(RenderGIFrame(renderer, scene.Contents, camera, options));
		CHECK(renderer.GetStats().GIHistoryRegions == 2);
		CHECK_FALSE(renderer.GetStats().GlobalIlluminationSettled);
		for (uint32_t frame = 1; frame < c_FollowFrames; frame++)
			REQUIRE(RenderGIFrame(renderer, scene.Contents, camera, options));
		const float followed = ReadMean(renderer, camera, c_PreExposure, points);
		(void)RenderUntilSettled(renderer, scene.Contents, camera, options, RenderData::c_GIMaxSettleFrames);
		CHECK(renderer.GetStats().GIHistoryRegions == 0);
		const float alone = ReadMean(renderer, camera, c_PreExposure, points);
		MESSAGE("the ground beside the limb: " << lit << " nits, " << followed << " " << c_FollowFrames << " frames after it went, " << alone << " settled");
		CHECK(lit > 2.0f * alone);
		// Beyond the limb's own reach the histories keep more frames (measured 0.15; 0.9 where nothing says that it moved).
		CHECK(followed - alone <= 0.2f * (lit - alone));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A character keeps light from what lies behind it")
	{
		// A gray limb in a closed room, between what lights it and the floor beyond. First a glowing block, against the triangle
		// tracer with the limb and without it (what the floor loses is the limb's shade); then a lamp, against the same limb as a mesh
		// without a skin: the hits' rays to the lamp stop at both.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		const auto createLimb = [] { return SkinSource(CreateSkinnedTube({ .Joints = 5, .RingsPerJoint = 4, .Sides = 16, .JointLength = 0.5f, .Radius = 0.35f })); };
		const glm::vec3 minimum(-3.0f, 0.0f, -2.0f);
		const glm::vec3 maximum(3.0f, 3.0f, 2.0f);
		std::vector<TracePoint> points;
		for (const float x : { 0.6f, 0.9f, 1.2f })
		{
			for (const float z : { -0.2f, 0.0f, 0.2f })
				points.push_back({ glm::vec3(x, 0.0f, z), glm::vec3(0.0f, 1.0f, 0.0f) });
		}
		const SceneCamera camera = MeasureCamera(glm::vec3(2.7f, 2.2f, 1.4f), glm::vec3(0.4f, 0.0f, 0.0f), 60.0f, c_ImageSize);
		const auto measure = [&](Scene& scene, SceneRenderer& renderer, float preExposure)
		{
			(void)RenderUntilSettled(renderer, scene, camera, FieldOptions(preExposure), RenderData::c_GIMaxSettleFrames);
			return ReadMean(renderer, camera, preExposure, points);
		};
		const glm::vec3 between(-0.8f, 0.0f, 0.0f);
		const glm::vec3 aside(-0.8f, 0.0f, 1.4f);
		{
			constexpr float c_PreExposure = 1.0f / 64.0f;
			SceneTestAssets assets;
			const AssetHandle wall = AddDiffuse(assets, glm::vec3(0.3f));
			const AssetHandle glow = AddDiffuse(assets, glm::vec3(0.0f), 1000.0f);
			CharacterScene scene(assets, createLimb(), wall);
			const auto build = [&](Scene& target)
			{
				AddRoom(target, wall, minimum, maximum);
				AddSlab(target, glow, glm::vec3(-2.6f, 0.6f, -0.4f), glm::vec3(-2.0f, 1.4f, 0.4f));
			};
			build(scene.Contents);
			SetGlobalIllumination(scene.Contents, true);
			Entity limb = scene.Add(between);
			SceneRenderer renderer(RaySpecification(GlobalIlluminationLevel::HighTraced));
			renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
			float values[2] = {};
			float references[2] = {};
			for (uint32_t side = 0; side < 2; side++)
			{
				MoveTo(limb, side == 0 ? between : aside);
				values[side] = measure(scene.Contents, renderer, c_PreExposure);
				const Ref<Scene> reference = scene.BuildReference();
				build(*reference);
				std::string error;
				const std::optional<TriangleTracer> tracer = TriangleTracer::Build(*reference, &error);
				REQUIRE_MESSAGE(tracer.has_value(), error);
				references[side] = Luminance(GetMean(tracer->TraceAll(points, TriangleTracer::c_EveryBounce, 8192, 11)));
			}
			const float kept = values[0] / values[1];
			const float expected = references[0] / references[1];
			MESSAGE("the floor behind the limb: " << values[0] << " nits against " << references[0] << ", the limb aside " << values[1] << " against " << references[1]
				<< ": it keeps " << kept << " of its light against " << expected);
			REQUIRE(expected < 0.7f);
			CHECK(values[1] == doctest::Approx(references[1]).epsilon(0.2));
			// The probes, half a meter apart, blur the shade (measured 0.56 against 0.40; all of it without the limb).
			CHECK(kept <= 0.65f);
			CHECK(kept >= 0.8f * expected);
		}
		{
			constexpr float c_PreExposure = 1.0f / 256.0f;
			SceneTestAssets assets;
			const AssetHandle wall = AddDiffuse(assets, glm::vec3(0.5f));
			CharacterScene scene(assets, createLimb(), wall);
			// The lamp stands low beside the limb, whose shadow falls on the east wall and the floor before it.
			const auto build = [&](Scene& target)
			{
				AddRoom(target, wall, minimum, maximum);
				Entity lamp = AddPointLight(target, glm::vec3(-1.4f, 1.0f, 0.0f), glm::vec3(1.0f), 2400.0f, 100.0f);
				target.GetRegistry().patch<PointLightComponent>(lamp.GetHandle(), [](PointLightComponent& light) { light.CastShadows = true; });
				SetGlobalIllumination(target, true);
			};
			build(scene.Contents);
			Entity limb = scene.Add(between);
			const auto render = [&](Scene& target)
			{
				SceneRenderer renderer(RaySpecification(GlobalIlluminationLevel::HighTraced));
				renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
				return measure(target, renderer, c_PreExposure);
			};
			const float skinned = render(scene.Contents);
			const Ref<Scene> reference = scene.BuildReference();
			build(*reference);
			const float unskinned = render(*reference);
			MoveTo(limb, aside);
			const float open = render(scene.Contents);
			MESSAGE("a lamp's bounces behind the limb: " << skinned << " nits, " << unskinned << " behind the same mesh without a skin, " << open << " with the limb aside");
			CHECK(unskinned < 0.85f * open);
			CHECK(skinned == doctest::Approx(unskinned).epsilon(0.1));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A lamp that moves, goes or comes takes its light along")
	{
		// A closed hall 12 m long with a lamp of 4 m reach at its west end: moved to the east end, taken out, put back in the west.
		// Each time both ends read what the hall settles to within c_FollowFrames, and as many regions as the lamp has places.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr float c_PreExposure = 1.0f / 256.0f;
		const glm::vec3 west(-4.0f, 1.5f, 0.0f);
		const glm::vec3 east(4.0f, 1.5f, 0.0f);
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		SetGlobalIllumination(scene, true);
		AddRoom(scene, AddDiffuse(assets, glm::vec3(0.5f)), glm::vec3(-6.0f, 0.0f, -2.0f), glm::vec3(6.0f, 3.0f, 2.0f));
		Entity lamp = AddPointLight(scene, west, glm::vec3(1.0f), 2400.0f, 4.0f);
		const SceneCamera camera = MeasureCamera(glm::vec3(0.0f, 1.5f, 1.9f), glm::vec3(0.0f, 1.5f, -2.0f), 125.0f, c_ImageSize);
		const auto wallAt = [](float x)
		{
			return std::vector<TracePoint> { { glm::vec3(x - 0.5f, 1.5f, -2.0f), glm::vec3(0.0f, 0.0f, 1.0f) }, { glm::vec3(x + 0.5f, 1.5f, -2.0f), glm::vec3(0.0f, 0.0f, 1.0f) } };
		};
		const SceneRenderOptions options = FieldOptions(c_PreExposure);
		SceneRenderer renderer(RaySpecification(GlobalIlluminationLevel::HighTraced));
		renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
		(void)RenderUntilSettled(renderer, scene, camera, options, RenderData::c_GIMaxSettleFrames);
		const float lit = ReadMean(renderer, camera, c_PreExposure, wallAt(-3.5f));
		REQUIRE(lit > 10.0f);
		CHECK(ReadMean(renderer, camera, c_PreExposure, wallAt(3.5f)) < 0.1f * lit);
		const auto follow = [&](const char* step, uint32_t regions)
		{
			CAPTURE(step);
			REQUIRE(RenderGIFrame(renderer, scene, camera, options));
			CHECK(renderer.GetStats().GIHistoryRegions == regions);
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationSettled);
			for (uint32_t frame = 1; frame < c_FollowFrames; frame++)
				REQUIRE(RenderGIFrame(renderer, scene, camera, options));
			const float followed[2] = { ReadMean(renderer, camera, c_PreExposure, wallAt(-3.5f)), ReadMean(renderer, camera, c_PreExposure, wallAt(3.5f)) };
			(void)RenderUntilSettled(renderer, scene, camera, options, RenderData::c_GIMaxSettleFrames);
			CHECK(renderer.GetStats().GIHistoryRegions == 0);
			const float settled[2] = { ReadMean(renderer, camera, c_PreExposure, wallAt(-3.5f)), ReadMean(renderer, camera, c_PreExposure, wallAt(3.5f)) };
			MESSAGE(std::string(step) << ": west " << followed[0] << " nits after " << c_FollowFrames << " frames, " << settled[0] << " settled; east " << followed[1] << ", " << settled[1]);
			CHECK(std::abs(followed[0] - settled[0]) <= 0.1f * lit);
			CHECK(std::abs(followed[1] - settled[1]) <= 0.1f * lit);
			return glm::vec2(settled[0], settled[1]);
		};
		MoveTo(lamp, east);
		const glm::vec2 moved = follow("moved to the east", 2);
		CHECK(moved.y > 0.8f * lit);
		CHECK(moved.x < 0.1f * lit);
		scene.DestroyEntity(lamp);
		const glm::vec2 gone = follow("taken out", 1);
		CHECK(gone.y < 0.01f * lit);
		(void)AddPointLight(scene, west, glm::vec3(1.0f), 2400.0f, 4.0f);
		const glm::vec2 back = follow("put back in the west", 1);
		CHECK(back.x > 0.9f * lit);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A lamp that flickers makes no sunlit room shimmer, and one that fades is followed")
	{
		// The sun room with a lamp inside, a hundredth of the room's light, which flickers by 15% every frame. Histories as short as
		// beside a mover showed the turning rays: the whole room shimmered. Each has one region however often it changed. Measured is
		// the 32 px blocks' second difference from frame to frame (a flicker, not a drift) over their light, the largest of 32 frames,
		// against the same frames with the lamp still.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr uint32_t c_Frames = 32;
		const auto flicker = [](uint32_t frame) { return 1.0f + 0.15f * std::sin(static_cast<float>(frame) * 1.7f) * std::cos(static_cast<float>(frame) * 0.61f); };
		{
			constexpr float c_PreExposure = 1.0f / 1024.0f;
			SceneTestAssets assets;
			Scene scene;
			SunRoomOptions room;
			room.SunDirection = SunRoomDirection(-40.0f, 30.0f);
			BuildSunRoom(scene, assets, room);
			SetGlobalIllumination(scene, true);
			constexpr float c_Candela = 100.0f;
			Entity lamp = AddPointLight(scene, glm::vec3(-10.0f, 2.0f, -2.0f), glm::vec3(1.0f), c_Candela, 10.0f);
			const SceneCamera camera = MeasureCamera(glm::vec3(-9.0f, 1.5f, -4.5f), glm::vec3(-10.0f, 1.2f, 1.1f), 70.0f, c_ImageSize);
			const SceneRenderOptions options = FieldOptions(c_PreExposure);
			SceneRenderer renderer(RaySpecification(GlobalIlluminationLevel::HighTraced));
			renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
			(void)RenderUntilSettled(renderer, scene, camera, options, RenderData::c_GIMaxSettleFrames);
			const auto measure = [&](bool flickers)
			{
				std::vector<std::vector<float>> frames;
				float largest = 0.0f;
				for (uint32_t frame = 0; frame < c_Frames; frame++)
				{
					if (flickers)
						SetIntensity(scene, lamp, c_Candela * flicker(frame));
					REQUIRE(RenderGIFrame(renderer, scene, camera, options));
					CHECK(renderer.GetStats().GIHistoryRegions <= (flickers ? 1u : 0u));
					CHECK(renderer.GetStats().GIHistoryRegionsLeftOut == 0);
					frames.push_back(ReadBlocks(renderer));
					if (frames.size() < 3)
						continue;
					const std::vector<float>& a = frames[frames.size() - 3];
					const std::vector<float>& b = frames[frames.size() - 2];
					const std::vector<float>& c = frames.back();
					for (size_t block = 0; block < c.size(); block++)
					{
						if (b[block] > 0.0f)
							largest = std::max(largest, std::abs(a[block] - 2.0f * b[block] + c[block]) / b[block]);
					}
				}
				return largest;
			};
			const float still = measure(false);
			const std::vector<float> stillBlocks = ReadBlocks(renderer);
			const float flickering = measure(true);
			MESSAGE("the largest second difference of a block: " << 100.0f * still << "% with the lamp still, " << 100.0f * flickering << "% flickering");
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationSettled); // Whether it flickers or fades shows in two windows
			CHECK(flickering <= 0.004f);
			// It never stands still, but it goes nowhere: the light settles beside it, so a capture does not wait for its limit.
			uint32_t waited = 0;
			while (!renderer.GetStats().GlobalIlluminationSettled && waited < RenderData::c_GIMaxSettleFrames + 2 * RenderData::c_GILampWindowFrames)
			{
				SetIntensity(scene, lamp, c_Candela * flicker(c_Frames + waited));
				REQUIRE(RenderGIFrame(renderer, scene, camera, options));
				waited++;
			}
			MESSAGE("the light settles beside the flickering lamp after " << c_Frames + waited << " frames");
			CHECK(renderer.GetStats().GlobalIlluminationSettled);
			// It stays so, and what is drawn is the still lamp's light but for what the lamp's shorter histories keep of the turns (3.4%).
			float furthest = 0.0f;
			for (uint32_t frame = 0; frame < c_Frames; frame++)
			{
				SetIntensity(scene, lamp, c_Candela * flicker(c_Frames + waited + frame));
				REQUIRE(RenderGIFrame(renderer, scene, camera, options));
				CHECK(renderer.GetStats().GlobalIlluminationSettled);
				const std::vector<float> blocks = ReadBlocks(renderer);
				for (size_t block = 0; block < blocks.size(); block++)
				{
					if (stillBlocks[block] > 0.0f)
						furthest = std::max(furthest, std::abs(blocks[block] / stillBlocks[block] - 1.0f));
				}
			}
			MESSAGE("a block lies at most " << 100.0f * furthest << "% off the still lamp's light");
			CHECK(furthest <= 0.05f);
			// Still again it settles.
			(void)RenderUntilSettled(renderer, scene, camera, options, 2 * RenderData::c_GIMaxSettleFrames);
			// A flame that holds each brightness for ten frames is a flame all the same: it stood still between its steps, was forgotten
			// at each and followed closely, and the room shimmered.
			constexpr uint32_t c_Held = 10;
			std::vector<std::vector<float>> frames;
			float largest = 0.0f;
			std::string seconds;
			for (uint32_t frame = 0; frame < 4 * RenderData::c_GILampWindowFrames; frame++)
			{
				if (frame % c_Held == 0)
					SetIntensity(scene, lamp, c_Candela * flicker(frame));
				REQUIRE(RenderGIFrame(renderer, scene, camera, options));
				if (frame < 2 * RenderData::c_GILampWindowFrames)
					continue;
				frames.push_back(ReadBlocks(renderer));
				if (frames.size() < 3)
					continue;
				const std::vector<float>& before = frames[frames.size() - 3];
				const std::vector<float>& between = frames[frames.size() - 2];
				float second = 0.0f;
				for (size_t block = 0; block < between.size(); block++)
				{
					if (between[block] > 0.0f)
						second = std::max(second, std::abs(before[block] - 2.0f * between[block] + frames.back()[block]) / between[block]);
				}
				largest = std::max(largest, second);
				seconds += fmt::format(" {:.2f}", 100.0f * second);
			}
			MESSAGE("flickering in steps of " << c_Held << " frames: the largest second difference of a block " << 100.0f * largest << "%; frame by frame (%):" << seconds);
			CHECK(largest <= 0.004f);
			// A lamp that fades beside the flame is not settled light until it stands, and once it flickers where the fade ended the
			// light settles as after any change.
			Entity other = AddPointLight(scene, glm::vec3(-8.5f, 2.0f, -2.0f), glm::vec3(1.0f), c_Candela, 10.0f);
			uint32_t frame = 0;
			const auto render = [&](float brightness)
			{
				SetIntensity(scene, lamp, c_Candela * flicker(frame));
				SetIntensity(scene, other, c_Candela * brightness);
				REQUIRE(RenderGIFrame(renderer, scene, camera, options));
				frame++;
			};
			while (!renderer.GetStats().GlobalIlluminationSettled || frame == 0)
			{
				REQUIRE(frame < 2 * RenderData::c_GIMaxSettleFrames + 4 * RenderData::c_GILampWindowFrames);
				render(flicker(frame + 7));
			}
			constexpr uint32_t c_Fade = 3 * RenderData::c_GILampWindowFrames;
			for (uint32_t step = 1; step <= c_Fade; step++)
			{
				CAPTURE(step);
				render(1.0f - 0.8f * static_cast<float>(step) / static_cast<float>(c_Fade));
				if (step > RenderData::c_GILampWindowFrames) // What it does shows within a window
					CHECK_FALSE(renderer.GetStats().GlobalIlluminationSettled);
			}
			uint32_t after = 0;
			while (!renderer.GetStats().GlobalIlluminationSettled && after < 2 * RenderData::c_GIMaxSettleFrames + 4 * RenderData::c_GILampWindowFrames)
			{
				render(0.2f * flicker(after));
				after++;
			}
			MESSAGE("two flames, one of which faded first: settled " << after << " frames after the fade");
			CHECK(renderer.GetStats().GlobalIlluminationSettled);
			CHECK(after >= RenderData::c_GIHistoryRaySettleFrames);
		}
		{
			// Alone in a closed room, fading out by a hundredth of its light a frame.
			constexpr float c_PreExposure = 1.0f / 1024.0f;
			constexpr float c_Candela = 2400.0f;
			SceneTestAssets assets;
			Scene scene;
			BuildGlowingBox(scene, assets, glm::vec3(-2.0f, 0.0f, -2.0f), glm::vec3(2.0f, 4.0f, 2.0f), 0.5f, 0.0f);
			Entity lamp = AddPointLight(scene, glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(1.0f), c_Candela, 100.0f);
			const SceneCamera camera = MeasureCamera(glm::vec3(0.0f, 2.0f, 1.9f), glm::vec3(0.0f, 2.0f, -2.0f), 75.0f, c_ImageSize);
			const std::vector<TracePoint> wall = { { glm::vec3(-1.0f, 1.0f, -2.0f), glm::vec3(0.0f, 0.0f, 1.0f) }, { glm::vec3(1.0f, 3.0f, -2.0f), glm::vec3(0.0f, 0.0f, 1.0f) } };
			const SceneRenderOptions options = FieldOptions(c_PreExposure);
			SceneRenderer renderer(RaySpecification(GlobalIlluminationLevel::HighTraced));
			renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
			(void)RenderUntilSettled(renderer, scene, camera, options, RenderData::c_GIMaxSettleFrames);
			const float lit = ReadMean(renderer, camera, c_PreExposure, wall);
			float furthest = 0.0f;
			for (uint32_t frame = 1; frame <= 80; frame++)
			{
				const float share = 1.0f - 0.01f * static_cast<float>(frame);
				SetIntensity(scene, lamp, share * c_Candela);
				REQUIRE(RenderGIFrame(renderer, scene, camera, options));
				CHECK_FALSE(renderer.GetStats().GlobalIlluminationSettled);
				furthest = std::max(furthest, std::abs(ReadMean(renderer, camera, c_PreExposure, wall) / lit - share));
			}
			MESSAGE("a lamp that fades out by a hundredth a frame: its bounces lie at most " << 100.0f * furthest << "% of the light behind");
			CHECK(furthest <= 0.09f);
			// Bright and still again, then a flame about half as bright: known to flicker, its room settles at half the light.
			SetIntensity(scene, lamp, c_Candela);
			(void)RenderUntilSettled(renderer, scene, camera, options, 2 * RenderData::c_GIMaxSettleFrames);
			uint32_t frames = 0;
			do
			{
				SetIntensity(scene, lamp, 0.5f * c_Candela * flicker(frames));
				REQUIRE(RenderGIFrame(renderer, scene, camera, options));
				frames++;
			}
			while (!renderer.GetStats().GlobalIlluminationSettled && frames < RenderData::c_GIMaxSettleFrames + 4 * RenderData::c_GILampWindowFrames);
			CHECK(renderer.GetStats().GlobalIlluminationSettled);
			const float half = ReadMean(renderer, camera, c_PreExposure, wall) / lit;
			MESSAGE("a flame about half as bright as the lamp was: its bounces settle after " << frames << " frames at " << 100.0f * half << "% of the light");
			CHECK(half == doctest::Approx(0.5f).epsilon(0.05));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Movers, characters and lamps change together, each with its regions")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr uint32_t c_Lamps = 24;
		SceneTestAssets assets;
		const AssetHandle gray = AddDiffuse(assets, glm::vec3(0.5f));
		CharacterScene scene(assets, SkinSource(CreateSkinnedTube({ .Joints = 4, .RingsPerJoint = 4, .Sides = 12, .JointLength = 0.4f, .Radius = 0.2f })), gray);
		AddRoom(scene.Contents, gray, glm::vec3(-6.0f, 0.0f, -4.0f), glm::vec3(6.0f, 3.0f, 4.0f));
		SetGlobalIllumination(scene.Contents, true);
		Entity walker = scene.Add(glm::vec3(-2.0f, 0.0f, 0.0f));
		Entity box = AddSlab(scene.Contents, gray, glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(1.5f, 0.5f, 0.5f));
		std::vector<Entity> lamps;
		for (uint32_t lamp = 0; lamp < c_Lamps; lamp++)
			lamps.push_back(AddPointLight(scene.Contents, glm::vec3(-5.0f + 0.4f * static_cast<float>(lamp), 2.0f, 2.0f), glm::vec3(1.0f), 100.0f, 3.0f));
		const SceneCamera camera = MeasureCamera(glm::vec3(0.0f, 1.5f, 3.9f), glm::vec3(0.0f, 1.0f, -4.0f), 75.0f, c_ImageSize);
		SceneRenderOptions options = FieldOptions(1.0f / 256.0f);
		options.AdaptationSeconds = 1.0f / 15.0f; // The renderer's clock, by which a box that stopped joins the still ones
		SceneRenderer renderer(RaySpecification(GlobalIlluminationLevel::HighTraced));
		renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
		(void)RenderUntilSettled(renderer, scene.Contents, camera, options, RenderData::c_GIMaxSettleFrames);
		CHECK(renderer.GetStats().GIHistoryRegions == 0);
		for (uint32_t frame = 1; frame <= 30; frame++)
		{
			CAPTURE(frame);
			const float turn = static_cast<float>(frame);
			for (uint32_t lamp = 0; lamp < c_Lamps; lamp++)
				SetIntensity(scene.Contents, lamps[lamp], 100.0f + 40.0f * std::sin(turn + static_cast<float>(lamp)));
			MoveTo(walker, glm::vec3(-2.0f + 0.03f * turn, 0.0f, 0.0f));
			MoveTo(box, glm::vec3(1.25f + 0.03f * turn, 0.25f, 0.25f));
			REQUIRE(RenderGIFrame(renderer, scene.Contents, camera, options));
			// Where the box is and was, where the character is and was, and each lamp once.
			CHECK(renderer.GetStats().GIHistoryRegions >= 4);
			CHECK(renderer.GetStats().GIHistoryRegions <= c_Lamps + 5);
			CHECK(renderer.GetStats().GIHistoryRegionsLeftOut == 0);
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationSettled);
		}
		(void)RenderUntilSettled(renderer, scene.Contents, camera, options, 2 * RenderData::c_GIMaxSettleFrames);
		CHECK(renderer.GetStats().GIHistoryRegions == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Global illumination settles only once its rays trace, or cannot")
	{
		// The scene's structures held back for longer than the march needs to settle: no frame of the march says it is settled. Then
		// what the rays need refused: the march stands in, says so once, and settles, until the rays come back by themselves.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		BuildGlowingBox(scene, assets, glm::vec3(-2.0f, 0.0f, -2.0f), glm::vec3(2.0f, 3.0f, 2.0f), 0.5f, 100.0f);
		const SceneCamera camera = MeasureCamera(glm::vec3(0.0f, 1.5f, 1.6f), glm::vec3(0.0f, 1.5f, -2.0f), 75.0f, c_ImageSize);
		const SceneRenderOptions options = FieldOptions(1.0f / 256.0f);
		using Refusal = SceneRenderer::RayTracingRefusal;
		SceneRenderer renderer(RaySpecification(GlobalIlluminationLevel::HighTraced));
		renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
		const auto render = [&]
		{
			REQUIRE(RenderGIFrame(renderer, scene, camera, options, false));
			RunEmptyFrame(gpu);
			return renderer.GetStats();
		};
		// Frames until the rays trace, none of them settled.
		const auto countUntilRays = [&](uint32_t most)
		{
			for (uint32_t frame = 1; frame <= most; frame++)
			{
				const SceneRendererStats stats = render();
				CHECK_FALSE(stats.GlobalIlluminationSettled);
				if (stats.GlobalIlluminationRays)
					return frame;
			}
			FAIL("no rays within " << most << " frames");
			return most;
		};
		renderer.SetRayTracingRefusal(Refusal::Structures);
		for (uint32_t frame = 0; frame < RenderData::c_GIMaxSettleFrames + 16; frame++)
		{
			CAPTURE(frame);
			const SceneRendererStats stats = render();
			CHECK(stats.GlobalIllumination);
			CHECK_FALSE(stats.GlobalIlluminationRays);
			CHECK_FALSE(stats.GlobalIlluminationSettled);
			CHECK(stats.GlobalIlluminationWaitsForRays);
		}
		renderer.SetRayTracingRefusal(Refusal::None);
		(void)countUntilRays(8);
		CHECK_FALSE(renderer.GetStats().GlobalIlluminationWaitsForRays);
		CHECK(renderer.GetStats().GIHistoryFrames <= 1);
		(void)RenderUntilSettled(renderer, scene, camera, options, RenderData::c_GIMaxSettleFrames);

		for (const Refusal refusal : { Refusal::Scene, Refusal::GlobalIllumination })
		{
			CAPTURE(static_cast<int>(refusal));
			SceneRenderer refused(RaySpecification(GlobalIlluminationLevel::HighTraced));
			refused.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
			refused.SetRayTracingRefusal(refusal);
			size_t reports = 0;
			{
				const LogCapture log;
				bool settled = false;
				for (uint32_t frame = 0; frame < 2 * RenderData::c_GIMaxSettleFrames && !settled; frame++)
				{
					REQUIRE(RenderGIFrame(refused, scene, camera, options, false));
					RunEmptyFrame(gpu);
					REQUIRE(refused.GetStats().GlobalIllumination);
					CHECK_FALSE(refused.GetStats().GlobalIlluminationRays);
					CHECK_FALSE(refused.GetStats().GlobalIlluminationPending);
					settled = refused.GetStats().GlobalIlluminationSettled;
				}
				CHECK(settled);
				CHECK_FALSE(refused.GetStats().GlobalIlluminationWaitsForRays);
				for (uint32_t frame = 0; frame < 160; frame++) // Tried again, and refused again
					REQUIRE(RenderGIFrame(refused, scene, camera, options, false));
				for (const LogEntry& entry : log.GetEntries())
					reports += entry.Level >= LogLevel::Error ? 1 : 0;
			}
			CHECK(reports == 1);
			// Back within the pause; the first traced frame starts the history again.
			refused.SetRayTracingRefusal(Refusal::None);
			bool rays = false;
			for (uint32_t frame = 0; frame < 160 && !rays; frame++)
			{
				REQUIRE(RenderGIFrame(refused, scene, camera, options, false));
				RunEmptyFrame(gpu);
				rays = refused.GetStats().GlobalIlluminationRays;
			}
			CHECK(rays);
			CHECK_FALSE(refused.GetStats().GlobalIlluminationSettled);
			CHECK(refused.GetStats().GIHistoryFrames <= 1);
			(void)RenderUntilSettled(refused, scene, camera, options, RenderData::c_GIMaxSettleFrames);
			CHECK(refused.GetStats().GlobalIlluminationRays);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The voxels view shows its light at a traced level")
	{
		// Rays light what they hit and leave the voxels dark, but where they are shown: from the first frame of the view, and in the
		// frame a view of the traced light gives way to it.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		const AssetHandle white = AddDiffuse(assets, glm::vec3(0.8f));
		AddSlab(scene, white, glm::vec3(-30.0f, -0.9f, -30.0f), glm::vec3(30.0f, 0.1f, 30.0f));
		AddSlab(scene, white, glm::vec3(-2.2f, 3.8f, 2.0f), glm::vec3(-0.2f, 4.2f, 4.0f)); // Out of view, its shadow around (0, 0.1, 3.8)
		AddSun(scene, glm::normalize(glm::vec3(0.3f, -1.0f, 0.2f)), 10.0f, false);
		const SceneCamera camera = MeasureCamera(glm::vec3(0.0f, 2.0f, -1.0f), glm::vec3(0.0f, 0.1f, 4.0f), 60.0f, glm::uvec2(256));
		SceneRenderOptions options;
		options.LightingView = SceneLightingView::Voxels;
		options.PreExposure = 1.0f;
		const auto read = [&](SceneRenderer& renderer)
		{
			CHECK(renderer.GetStats().GlobalIlluminationRays);
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetOutputTexture(), image));
			const glm::uvec2 lit = ProjectToPixel(camera, glm::vec3(1.8f, 0.1f, 2.0f), image.Width, image.Height);
			const glm::uvec2 shadowed = ProjectToPixel(camera, glm::vec3(0.0f, 0.1f, 3.8f), image.Width, image.Height);
			return glm::ivec2(GetPixelRGBA8(image, lit.x, lit.y).g, GetPixelRGBA8(image, shadowed.x, shadowed.y).g);
		};
		SceneRendererSpecification marched = RaySpecification(GlobalIlluminationLevel::High);
		marched.GlobalIllumination.BounceGain = 0.0f; // The shadow keeps none of the floor's light
		SceneRendererSpecification traced = RaySpecification(GlobalIlluminationLevel::HighTraced);
		traced.GlobalIllumination.BounceGain = 0.0f;
		glm::ivec2 expected(0);
		{
			SceneRenderer renderer(marched);
			renderer.SetViewportSize(256, 256);
			for (uint32_t frame = 0; frame < 3; frame++)
				REQUIRE(RenderGIFrame(renderer, scene, camera, options));
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetOutputTexture(), image));
			const glm::uvec2 lit = ProjectToPixel(camera, glm::vec3(1.8f, 0.1f, 2.0f), image.Width, image.Height);
			const glm::uvec2 shadowed = ProjectToPixel(camera, glm::vec3(0.0f, 0.1f, 3.8f), image.Width, image.Height);
			expected = glm::ivec2(GetPixelRGBA8(image, lit.x, lit.y).g, GetPixelRGBA8(image, shadowed.x, shadowed.y).g);
		}
		REQUIRE(expected.x > 200);
		REQUIRE(expected.y < 60);
		for (const bool fromField : { false, true })
		{
			CAPTURE(fromField);
			SceneRenderer renderer(traced);
			renderer.SetViewportSize(256, 256);
			for (uint32_t frame = 0; fromField && frame < 4; frame++)
				REQUIRE(RenderGIFrame(renderer, scene, camera, FieldOptions(1.0f)));
			REQUIRE(RenderGIFrame(renderer, scene, camera, options));
			const glm::ivec2 value = read(renderer);
			MESSAGE("the voxels view traced: lit " << value.x << " against " << expected.x << ", shadowed " << value.y << " against " << expected.y);
			CHECK(value == expected);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The traced Low level lights a floor the sun does not reach")
	{
		// The sun room's floor beside the sun's patch: the march's coarse voxels give it light at Low with one bounce, exact rays
		// leave it to what bounces twice (it was black, and the traced levels take every bounce).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr float c_PreExposure = 1.0f / 1024.0f;
		SceneTestAssets assets;
		Scene scene;
		SunRoomOptions room;
		room.SunDirection = SunRoomDirection(-40.0f, 30.0f);
		BuildSunRoom(scene, assets, room);
		SetGlobalIllumination(scene, true);
		const SceneCamera camera = MeasureCamera(glm::vec3(-9.0f, 1.5f, -4.5f), glm::vec3(-10.0f, 0.4f, 0.5f), 80.0f, c_ImageSize);
		std::vector<TracePoint> floor;
		for (const float x : { -11.5f, -11.0f, -8.5f, -8.0f })
		{
			for (const float z : { -2.5f, -2.0f, -1.5f })
				floor.push_back({ glm::vec3(x, 0.1f, z), glm::vec3(0.0f, 1.0f, 0.0f) });
		}
		float values[2] = {};
		for (uint32_t side = 0; side < 2; side++)
		{
			SceneRenderer renderer(RaySpecification(side == 0 ? GlobalIlluminationLevel::Low : GlobalIlluminationLevel::LowTraced));
			renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
			(void)RenderUntilSettled(renderer, scene, camera, FieldOptions(c_PreExposure), RenderData::c_GIMaxSettleFrames);
			values[side] = ReadMean(renderer, camera, c_PreExposure, floor);
		}
		const std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, nullptr);
		REQUIRE(tracer.has_value());
		const float expected = Luminance(GetMean(tracer->TraceAll(floor, TriangleTracer::c_EveryBounce, 8192, 3)));
		MESSAGE("the floor beside the sun's patch: " << values[0] << " nits at Low, " << values[1] << " at LowTraced, " << expected << " by the triangle tracer");
		CHECK(values[1] >= values[0]);
		CHECK(values[1] == doctest::Approx(expected).epsilon(0.2));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A window's shutter that goes or comes back is followed at once")
	{
		// A plaster room whose only light is the sun through its window. The shutter over the window is no mover: it is destroyed, and put
		// back, in a room that rested long before. The rays meet the change in its first frame, and c_Frames after it every block lies
		// near the light of a renderer that settled there: by its difference over the settled light with the window open. With the sun
		// still, and on its course (a day of 24 minutes, 0.004 degrees a frame).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr float c_PreExposure = 1.0f / 1024.0f;
		constexpr uint32_t c_Frames = 20;
		for (const float sunDegrees : { 0.0f, 0.004f })
		{
			CAPTURE(sunDegrees);
			SceneTestAssets assets;
			Scene scene;
			AddNeutralPostProcess(scene);
			SetGlobalIllumination(scene, true);
			const AssetHandle plaster = AddDiffuse(assets, glm::vec3(0.58f));
			AddSlab(scene, plaster, { -2.4f, -0.4f, -3.4f }, { 2.4f, 0.0f, 3.4f });
			AddSlab(scene, plaster, { -2.4f, 2.6f, -3.4f }, { 2.4f, 3.0f, 3.4f });
			AddSlab(scene, plaster, { -2.4f, 0.0f, -3.4f }, { -2.0f, 2.6f, 3.4f });
			AddSlab(scene, plaster, { -2.0f, 0.0f, -3.4f }, { 2.0f, 2.6f, -3.0f });
			AddSlab(scene, plaster, { -2.0f, 0.0f, 3.0f }, { 2.0f, 2.6f, 3.4f });
			AddSlab(scene, plaster, { 2.0f, 0.0f, -3.4f }, { 2.4f, 2.6f, -1.0f }); // The east wall about the window
			AddSlab(scene, plaster, { 2.0f, 0.0f, 0.6f }, { 2.4f, 2.6f, 3.4f });
			AddSlab(scene, plaster, { 2.0f, 0.0f, -1.0f }, { 2.4f, 0.8f, 0.6f });
			AddSlab(scene, plaster, { 2.0f, 2.2f, -1.0f }, { 2.4f, 2.6f, 0.6f });
			const auto addShutter = [&] { return AddSlab(scene, plaster, { 2.0f, 0.8f, -1.0f }, { 2.4f, 2.2f, 0.6f }); };
			Entity shutter = addShutter();
			Entity sun = AddSun(scene, glm::normalize(glm::vec3(-1.0f, -0.8f, -0.2f)), 100000.0f);
			const glm::quat start = sun.GetComponent<TransformComponent>().Rotation;
			const SceneCamera camera = MeasureCamera(glm::vec3(1.7f, 1.4f, 2.4f), glm::vec3(-2.0f, 1.25f, -1.5f), 75.0f, c_ImageSize);
			const SceneRenderOptions options = FieldOptions(c_PreExposure);
			const auto settle = [&]
			{
				SceneRenderer settled(RaySpecification(GlobalIlluminationLevel::HighTraced));
				settled.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
				(void)RenderUntilSettled(settled, scene, camera, options, RenderData::c_GIMaxSettleFrames);
				return ReadBlocks(settled);
			};
			SceneRenderer renderer(RaySpecification(GlobalIlluminationLevel::HighTraced));
			renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
			(void)RenderUntilSettled(renderer, scene, camera, options, RenderData::c_GIMaxSettleFrames);
			uint32_t frames = 0;
			const auto render = [&](uint32_t count)
			{
				for (uint32_t frame = 0; frame < count; frame++)
				{
					if (sunDegrees > 0.0f)
					{
						sun.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(sunDegrees * static_cast<float>(++frames)), glm::vec3(0.0f, 1.0f, 0.0f)) * start;
						sun.MarkModified<TransformComponent>();
					}
					REQUIRE(RenderGIFrame(renderer, scene, camera, options));
				}
				return ReadBlocks(renderer);
			};
			(void)render(200);
			scene.DestroyEntity(shutter);
			const std::vector<float> opened = render(c_Frames);
			const std::vector<float> open = settle();
			(void)render(200);
			shutter = addShutter();
			const std::vector<float> closed = render(c_Frames);
			REQUIRE(opened.size() == open.size());
			float mean = 0.0f;
			float left = 0.0f;
			float whole = 0.0f;
			for (size_t block = 0; block < open.size(); block++)
			{
				mean += std::abs(opened[block] - open[block]);
				left += closed[block];
				whole += open[block];
			}
			MESSAGE("a sun of " << sunDegrees << " degrees a frame: " << c_Frames << " frames after the shutter went the blocks lie " << 100.0f * mean / whole
				<< "% of the light off the settled ones; as long after it came back " << 100.0f * left / whole << "% of the light is left");
			CHECK(mean / whole <= 0.1f);
			CHECK(left / whole <= 0.02f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A thin partition's probes keep to their side")
	{
		// Two rooms with a lamp in one, parted by a panel of 4 cm or by a double-sided plane that has no thickness at all. Wherever the
		// partition stands between the probes (on them, just before them, just behind), a probe whose rays start on its lit side is not
		// read on the dark one: next to none of the lit room's light is there.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr float c_PreExposure = 1.0f / 256.0f;
		for (const GlobalIlluminationLevel level : { GlobalIlluminationLevel::HighTraced, GlobalIlluminationLevel::LowTraced })
		{
			const std::string name(RendererQuality::GlobalIlluminationLevelToString(level));
			CAPTURE(name);
			for (const bool panel : { true, false })
			{
				CAPTURE(panel);
				for (const float place : { 0.0f, 0.03f, -0.03f, 0.12f, -0.12f, 0.25f })
				{
					CAPTURE(place);
					SceneTestAssets assets;
					Scene scene;
					AddNeutralPostProcess(scene);
					SetGlobalIllumination(scene, true);
					const AssetHandle gray = AddDiffuse(assets, glm::vec3(0.5f));
					AddRoom(scene, gray, glm::vec3(-3.0f, 0.0f, -2.0f), glm::vec3(3.0f, 3.0f, 2.0f));
					if (panel)
						AddSlab(scene, gray, glm::vec3(place - 0.02f, 0.0f, -2.0f), glm::vec3(place + 0.02f, 3.0f, 2.0f));
					else
					{
						MaterialProperties properties;
						properties.BaseColor = glm::vec4(0.5f, 0.5f, 0.5f, 1.0f);
						properties.Roughness = 1.0f;
						properties.DoubleSided = true;
						Entity plane = AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(properties), glm::vec3(place, 1.5f, 0.0f), "Partition");
						TransformComponent& transform = plane.GetComponent<TransformComponent>();
						transform.Rotation = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f));
						transform.Scale = glm::vec3(8.0f);
						plane.MarkModified<TransformComponent>();
					}
					Entity lamp = AddPointLight(scene, glm::vec3(1.8f, 1.5f, 0.0f), glm::vec3(1.0f), 1000.0f, 10.0f);
					scene.GetRegistry().patch<PointLightComponent>(lamp.GetHandle(), [](PointLightComponent& light) { light.CastShadows = true; });
					const auto measure = [&](float side)
					{
						const SceneCamera camera = MeasureCamera(glm::vec3(side * 2.8f, 1.5f, 1.2f), glm::vec3(0.0f, 1.2f, -0.6f), 75.0f, c_ImageSize);
						const SceneRenderOptions options = FieldOptions(c_PreExposure);
						SceneRenderer renderer(RaySpecification(level));
						renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
						(void)RenderUntilSettled(renderer, scene, camera, options, RenderData::c_GIMaxSettleFrames);
						const std::vector<float> blocks = ReadBlocks(renderer);
						float sum = 0.0f;
						for (const float block : blocks)
							sum += block;
						return glm::vec2(sum / static_cast<float>(blocks.size()), *std::max_element(blocks.begin(), blocks.end()));
					};
					const glm::vec2 lit = measure(1.0f);
					const glm::vec2 dark = measure(-1.0f);
					MESSAGE(name << ", " << std::string(panel ? "a panel" : "a plane") << " at " << place << " m: the dark room holds " << 100.0f * dark.x / lit.x
						<< "% of the lit one's light, its brightest block " << 100.0f * dark.y / lit.x << "%");
					CHECK(dark.x <= 0.01f * lit.x);
				}
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The atmosphere's sky moves on with its sun and starts no history again")
	{
		// The sun room under the atmosphere, the sun turning by 0.01 degrees a frame. Every half degree the sky is computed anew: the
		// same sky a little later, neither a jump of the light, which the whole room shows, nor a reason for more rays.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr float c_Degrees = 0.01f;
		constexpr uint32_t c_Frames = 160;
		SceneTestAssets assets;
		Scene scene;
		SunRoomOptions room;
		room.SunDirection = SunRoomDirection(-40.0f, 30.0f);
		BuildSunRoom(scene, assets, room);
		SetGlobalIllumination(scene, true);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().Source = SkyLightSource::Atmosphere;
		const SceneCamera camera = MeasureCamera(glm::vec3(-9.0f, 1.5f, -4.5f), glm::vec3(-10.0f, 1.2f, 1.1f), 70.0f, c_ImageSize);
		const SceneRenderOptions options = FieldOptions(1.0f / 1024.0f);
		SceneRenderer renderer(RaySpecification(GlobalIlluminationLevel::HighTraced));
		renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
		CHECK(renderer.GetStats().GIRayBoost == 0);
		REQUIRE(RenderGIFrame(renderer, scene, camera, options));
		CHECK(renderer.GetStats().GIRayBoost == RenderData::c_GIRayBoost); // The first light: no history yet
		(void)RenderUntilSettled(renderer, scene, camera, options, RenderData::c_GIMaxSettleFrames);
		CHECK(renderer.GetStats().GIRayBoost == 1);
		std::vector<float> previous = ReadBlocks(renderer);
		const nvrhi::ITexture* environment = renderer.GetEnvironmentCube();
		uint32_t refreshes = 0;
		float largest = 0.0f;
		for (uint32_t frame = 1; frame <= c_Frames; frame++)
		{
			CAPTURE(frame);
			for (auto [entity, light, transform] : scene.GetRegistry().view<DirectionalLightComponent, TransformComponent>().each())
			{
				transform.Rotation = Math::LookRotation(SunRoomDirection(-40.0f, 30.0f + c_Degrees * static_cast<float>(frame)));
				Entity(entity, &scene).MarkModified<TransformComponent>();
			}
			REQUIRE(RenderGIFrame(renderer, scene, camera, options));
			CHECK(renderer.GetStats().GIRayBoost == 1);
			refreshes += renderer.GetEnvironmentCube() != environment ? 1u : 0u;
			environment = renderer.GetEnvironmentCube();
			const std::vector<float> blocks = ReadBlocks(renderer);
			for (size_t block = 0; block < blocks.size(); block++)
			{
				if (previous[block] > 0.0f)
					largest = std::max(largest, std::abs(blocks[block] / previous[block] - 1.0f));
			}
			previous = blocks;
		}
		MESSAGE(refreshes << " skies in " << c_Frames << " frames; the largest step of a block " << 100.0f * largest << "%");
		CHECK(refreshes >= 2);
		CHECK(largest <= 0.01f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A smooth wall beside a sunlit doorway has no squares of light")
	{
		// A plaster hut, 4 x 6 m and 2.6 m high inside, whose doorway and window let the sun onto its floor: its walls take their light from
		// two small bright patches, and a probe hands its rays on to parents some meters aside, which see a patch elsewhere or not at
		// all: squares of light of the parents' spacing lay on the wall. Measured are blocks of 16 x 16 pixels of the west wall, how far
		// the field's ratio to the path-traced picture steps from a block to the next one and how far it lies from it, in stops:
		// 0.0275 and 0.077 at High, 0.0257 and 0.067 at Ultra. With the rays' intervals ending at 1, 4 and 16 m (c_RayIntervalEnds)
		// they were 0.0353 and 0.145, 0.0282 and 0.123.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr float c_PreExposure = 1.0f / 1024.0f;
		constexpr float c_Albedo = 0.58f;
		constexpr uint32_t c_Block = 16;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		SetGlobalIllumination(scene, true);
		const AssetHandle plaster = AddDiffuse(assets, glm::vec3(c_Albedo));
		AddSlab(scene, AddDiffuse(assets, glm::vec3(0.35f)), { -30.0f, -0.4f, -30.0f }, { 30.0f, 0.0f, 30.0f });
		AddSlab(scene, plaster, { -2.4f, 0.0f, -3.4f }, { -2.0f, 2.6f, 3.4f });  // West wall
		AddSlab(scene, plaster, { -2.0f, 0.0f, -3.4f }, { 2.0f, 2.6f, -3.0f });  // North wall
		AddSlab(scene, plaster, { -2.0f, 0.0f, 3.0f }, { -0.6f, 2.6f, 3.4f });   // South wall, west of the doorway
		AddSlab(scene, plaster, { 0.4f, 0.0f, 3.0f }, { 2.0f, 2.6f, 3.4f });     // East of it
		AddSlab(scene, plaster, { -0.6f, 2.1f, 3.0f }, { 0.4f, 2.6f, 3.4f });    // Over it
		AddSlab(scene, plaster, { 2.0f, 0.0f, -3.4f }, { 2.4f, 2.6f, -1.5f });   // East wall, north of the window
		AddSlab(scene, plaster, { 2.0f, 0.0f, -0.7f }, { 2.4f, 2.6f, 3.4f });    // South of it
		AddSlab(scene, plaster, { 2.0f, 0.0f, -1.5f }, { 2.4f, 1.0f, -0.7f });   // Below it
		AddSlab(scene, plaster, { 2.0f, 1.8f, -1.5f }, { 2.4f, 2.6f, -0.7f });   // Above it
		AddSlab(scene, plaster, { -2.4f, 2.6f, -3.4f }, { 2.4f, 3.0f, 3.4f });   // Roof
		AddSun(scene, glm::normalize(glm::vec3(-0.45f, -1.0f, -0.75f)), 100000.0f);
		AddAuditSky(scene);
		const SceneCamera camera = MeasureCamera(glm::vec3(1.7f, 1.4f, 0.4f), glm::vec3(-2.0f, 1.25f, 0.2f), 75.0f, c_ImageSize);

		SceneRenderer tracer(ExactSpecification());
		tracer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
		const std::vector<glm::vec3> reference = TracePicture(gpu, tracer, scene, camera, PathOptions(1024));
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::HighTraced, GlobalIlluminationLevel::UltraTraced })
		{
			CAPTURE(RendererQuality::GlobalIlluminationLevelToString(level));
			SceneRenderer renderer(RaySpecification(level));
			renderer.SetViewportSize(c_ImageSize.x, c_ImageSize.y);
			const MeasuredView view = RenderMeasuredView(renderer, scene, camera, FieldOptions(c_PreExposure), RenderData::c_GIMaxSettleFrames + 4);
			const glm::uvec2 blocks = c_ImageSize / c_Block;
			std::vector<std::optional<float>> ratios(static_cast<size_t>(blocks.x) * blocks.y);
			for (uint32_t index = 0; index < blocks.x * blocks.y; index++)
			{
				float field = 0.0f;
				float traced = 0.0f;
				bool onWall = true;
				for (uint32_t pixel = 0; pixel < c_Block * c_Block && onWall; pixel++)
				{
					const uint32_t x = index % blocks.x * c_Block + pixel % c_Block;
					const uint32_t y = index / blocks.x * c_Block + pixel / c_Block;
					const std::optional<glm::vec3>& position = view.Positions[static_cast<size_t>(y) * c_ImageSize.x + x];
					// A quarter of a meter short of the corners, whose shade is no square.
					onWall = position && std::abs(position->x + 2.0f) < 0.01f && position->y > 0.25f && position->y < 2.35f && std::abs(position->z) < 2.75f;
					field += Luminance(glm::vec3(ReadHalfTexel(view.Image, x, y))) / c_PreExposure;
					traced += Luminance(reference[static_cast<size_t>(y) * c_ImageSize.x + x]) / c_Albedo;
				}
				if (onWall)
					ratios[index] = std::log2(std::max(field, 1e-3f) / traced);
			}
			float steps = 0.0f;
			float largest = 0.0f;
			float distances = 0.0f;
			uint32_t stepCount = 0;
			uint32_t count = 0;
			for (uint32_t index = 0; index < ratios.size(); index++)
			{
				if (!ratios[index])
					continue;
				count++;
				distances += std::abs(*ratios[index]);
				for (const uint32_t next : { index % blocks.x + 1 < blocks.x ? index + 1 : index, index + blocks.x < ratios.size() ? index + blocks.x : index })
				{
					if (next == index || !ratios[next])
						continue;
					const float step = std::abs(*ratios[next] - *ratios[index]);
					steps += step;
					largest = std::max(largest, step);
					stepCount++;
				}
			}
			REQUIRE(count > 150);
			MESSAGE(std::string(RendererQuality::GlobalIlluminationLevelToString(level)) << ": " << count << " blocks, the mean step between two " << steps / static_cast<float>(stepCount)
				<< " stops, the largest " << largest << "; " << distances / static_cast<float>(count) << " stops off the path tracer's light");
			CHECK(steps / static_cast<float>(stepCount) <= (level == GlobalIlluminationLevel::HighTraced ? 0.031f : 0.027f));
			CHECK(distances / static_cast<float>(count) <= (level == GlobalIlluminationLevel::HighTraced ? 0.09f : 0.078f));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
