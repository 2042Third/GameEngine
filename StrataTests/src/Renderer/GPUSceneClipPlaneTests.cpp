#include <doctest/doctest.h>

#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Renderer/SceneRendererTestUtils.h"

#include <algorithm>
#include <cstdint>
#include <limits>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = 128;
	constexpr float c_ViewExtent = 8.0f; // Meters the picture shows each way

	// One of every kind of surface the renderer draws, each across the plane x = `origin`.x, seen from above; and a tall block
	// wholly on the plane's hidden side, whose shadow falls over it.
	void FillScene(SceneTestAssets& assets, Scene& scene, TestSkinningPoses& poses, const glm::vec3& origin)
	{
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::vec3(1.0f, -1.0f, 0.0f), 3.0f);
		MaterialProperties surface;
		surface.Roughness = 1.0f;
		surface.BaseColor = glm::vec4(0.7f, 0.6f, 0.5f, 1.0f);
		const AssetHandle opaque = assets.AddMaterial(surface);
		Entity floor = AddMesh(scene, BuiltinAssets::PlaneMesh, opaque, origin, "Floor");
		floor.GetComponent<TransformComponent>().Scale = glm::vec3(20.0f);
		AddMesh(scene, BuiltinAssets::CubeMesh, opaque, origin + glm::vec3(0.0f, 0.5f, -3.0f), "Opaque");

		surface.AlphaMode = MaterialAlphaMode::Mask;
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(surface), origin + glm::vec3(0.0f, 0.5f, -1.5f), "Masked");
		surface.AlphaMode = MaterialAlphaMode::Blend;
		surface.BaseColor.a = 0.5f;
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(surface), origin + glm::vec3(0.0f, 0.5f, 0.0f), "Blended");
		surface.AlphaMode = MaterialAlphaMode::Opaque;
		surface.BaseColor = glm::vec4(0.3f, 0.7f, 0.9f, 1.0f);
		surface.DoubleSided = true;
		Entity mirrored = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(surface), origin + glm::vec3(0.0f, 0.5f, 1.5f), "Mirrored");
		mirrored.GetComponent<TransformComponent>().Scale = glm::vec3(-1.0f, 1.0f, 1.0f);

		surface.DoubleSided = false;
		surface.Roughness = 0.0f; // Seen from straight above, what is behind the glass is what lies under it
		surface.Transmission = 0.8f;
		Entity glass = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(surface), origin + glm::vec3(0.0f, 0.5f, 3.65f), "Glass");
		glass.GetComponent<TransformComponent>().Scale = glm::vec3(1.0f, 1.0f, 0.5f);
		surface.Roughness = 1.0f;
		surface.Transmission = 0.0f;

		// A tube lying along X, its joints from the hidden side to the shown one.
		const AssetHandle tube = assets.Add(CreateSkinnedTube({ .Joints = 3, .RingsPerJoint = 4, .Sides = 12, .JointLength = 1.0f, .Radius = 0.25f }), "Tube");
		Entity arm = AddMesh(scene, tube, assets.AddMaterial(surface), origin + glm::vec3(1.5f, 0.4f, 3.0f), "Arm");
		arm.AddComponent<SkinComponent>().Animator = arm.GetComponent<IDComponent>().ID;
		poses.Poses[arm.GetHandle()] = BentChain(3, 0);

		Entity block = AddMesh(scene, BuiltinAssets::CubeMesh, opaque, origin + glm::vec3(-2.0f, 1.5f, -0.5f), "Block");
		block.GetComponent<TransformComponent>().Scale = glm::vec3(0.5f, 3.0f, 0.5f);
		REQUIRE(scene.RegisterService<ISkinningPoses>(poses));
	}

	// The largest difference of two pictures within the columns [first, last) of the first `rows` rows.
	int GetDifference(const ReadbackImage& a, const ReadbackImage& b, uint32_t first, uint32_t last, uint32_t rows = c_Size)
	{
		int largest = 0;
		for (uint32_t y = 0; y < rows; y++)
		{
			for (uint32_t x = first; x < last; x++)
			{
				const glm::ivec3 difference = glm::abs(glm::ivec3(GetPixelRGBA8(a, x, y)) - glm::ivec3(GetPixelRGBA8(b, x, y)));
				largest = std::max({ largest, difference.x, difference.y, difference.z });
			}
		}
		return largest;
	}

	int GetBrightest(const ReadbackImage& image, uint32_t first, uint32_t last)
	{
		int brightest = 0;
		for (uint32_t y = 0; y < image.Height; y++)
		{
			for (uint32_t x = first; x < last; x++)
			{
				const glm::ivec3 color(GetPixelRGBA8(image, x, y));
				brightest = std::max({ brightest, color.x, color.y, color.z });
			}
		}
		return brightest;
	}

	bool SkipWithoutClipDistances(GPUContext& gpu)
	{
		if (gpu.GetDevice().GetInfo().SupportsClipDistance)
			return false;
		MESSAGE("skipped: the device has no clip distances");
		return true;
	}

}

TEST_SUITE("GPU.SceneRenderer.ClipPlane")
{
	TEST_CASE("Every kind of surface is cut off at the frame's clip plane, and what lies behind it still casts shadows")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		for (const glm::vec3 origin : { glm::vec3(0.0f), glm::vec3(10000.0f, 0.0f, -10000.0f) })
		{
			SceneTestAssets assets;
			TestSkinningPoses poses;
			Scene scene;
			FillScene(assets, scene, poses, origin);
			SceneCamera camera = OrthographicLookAt(origin + glm::vec3(0.0f, 10.0f, 0.0f), origin, c_ViewExtent);
			const uint32_t glassRow = ProjectToPixel(camera, origin + glm::vec3(0.0f, 1.0f, 3.4f), c_Size).y; // Its edge is at 3.4 m
			for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
			{
				for (const bool motion : { false, true })
				{
					CAPTURE(origin.x);
					CAPTURE(mode == GPUDrivenMode::Auto);
					CAPTURE(motion);
					SceneRendererSpecification specification = ExactSpecification();
					specification.GPUDriven = mode;
					SceneRenderer renderer(specification);
					renderer.SetViewportSize(c_Size, c_Size);
					SceneRenderOptions options;
					options.MotionVectors = motion;
					const ReadbackImage whole = RenderToImage(renderer, scene, camera, options);
					options.ClipPlane = SceneClipPlane { .Point = glm::dvec3(origin), .Normal = glm::vec3(3.0f, 0.0f, 0.0f) };
					const ReadbackImage clipped = RenderToImage(renderer, scene, camera, options);
					// The camera looks down with +X to the right: the plane is the picture's middle.
					CHECK(GetBrightest(whole, 0, c_Size / 2) > 60);
					CHECK(GetBrightest(clipped, 0, c_Size / 2) == 0);
					// Glass shows what lies behind it smoothed over a pixel, so that its column at the plane takes in some of the cut half.
					CHECK(GetDifference(whole, clipped, c_Size / 2, c_Size, glassRow) <= 1);
					CHECK(GetDifference(whole, clipped, c_Size / 2 + 1, c_Size) <= 1);
					// The block's shadow reaches over the plane.
					const glm::uvec2 shadowed = ProjectToPixel(camera, origin + glm::vec3(0.7f, 0.0f, -0.62f), c_Size);
					const glm::uvec2 lit = ProjectToPixel(camera, origin + glm::vec3(3.0f, 0.0f, -0.62f), c_Size);
					CHECK(Red(clipped, shadowed) < Red(clipped, lit) / 2);

					// The plane turned over shows the other half.
					options.ClipPlane->Normal = glm::vec3(-1.0f, 0.0f, 0.0f);
					const ReadbackImage other = RenderToImage(renderer, scene, camera, options);
					CHECK(GetBrightest(other, c_Size / 2, c_Size) == 0);
					CHECK(GetDifference(whole, other, 0, c_Size / 2, glassRow) <= 1);
					CHECK(GetDifference(whole, other, 0, c_Size / 2 - 1) <= 1);

					// And a frame without a plane is what it was.
					options.ClipPlane.reset();
					CHECK(MaxDifference(RenderToImage(renderer, scene, camera, options), whole) == 0);
				}
			}
			scene.UnregisterService<ISkinningPoses>(poses);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("What lies behind the frame's clip plane is culled")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		const AssetHandle material = assets.AddMaterial(UnlitColor(glm::vec4(1.0f)));
		for (int index = 0; index < 8; index++)
			AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(static_cast<float>(index) * 2.0f - 7.0f, 0.0f, 0.0f), "Cube");
		Entity light = AddPointLight(scene, glm::vec3(-6.0f, 2.0f, 0.0f), glm::vec3(1.0f), 100.0f, 2.0f);
		REQUIRE(light);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 20.0f), glm::vec3(0.0f));
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			CAPTURE(mode == GPUDrivenMode::Auto);
			SceneRendererSpecification specification = ExactSpecification();
			specification.GPUDriven = mode;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			REQUIRE(renderer.Render(scene, camera));
			CHECK(GetDrawnCounts(renderer).Instances == 8);
			CHECK(GetLightCounts(renderer).Lights == 1);
			SceneRenderOptions options;
			options.ClipPlane = SceneClipPlane { .Point = glm::dvec3(2.0, 0.0, 0.0), .Normal = glm::vec3(1.0f, 0.0f, 0.0f) };
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			CHECK(GetDrawnCounts(renderer).Instances == 3);
			CHECK(GetLightCounts(renderer).Lights == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A frame with a clip plane fails where it cannot be drawn")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(1.0f))), glm::vec3(0.0f), "Cube");
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		for (const glm::vec3 normal : { glm::vec3(0.0f), glm::vec3(std::numeric_limits<float>::quiet_NaN()), glm::vec3(std::numeric_limits<float>::infinity()) })
		{
			options.ClipPlane = SceneClipPlane { .Point = glm::dvec3(0.0), .Normal = normal };
			CHECK_FALSE(renderer.Render(scene, camera, nullptr, options));
		}
		// On a device without clip distances (this suite's run with --no-clip-distances) no plane can be drawn, and a frame without
		// one follows as ever.
		options.ClipPlane = SceneClipPlane { .Point = glm::dvec3(0.0), .Normal = glm::vec3(1.0f, 0.0f, 0.0f) };
		CHECK(renderer.Render(scene, camera, nullptr, options) == gpu.GetDevice().GetInfo().SupportsClipDistance);
		options.ClipPlane.reset();
		CHECK(renderer.Render(scene, camera, nullptr, options));
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
