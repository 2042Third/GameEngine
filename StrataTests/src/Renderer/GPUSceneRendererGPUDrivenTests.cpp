#include "Renderer/SceneRendererTestUtils.h"

#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Scene/InterpolationTestUtils.h"
#include "Strata/Core/JobSystem.h"
#include "Strata/Renderer/LODSelection.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/MeshFactory.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RenderSceneGPU.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/ShaderLibrary.h"
#include "Strata/Renderer/TextureStreamer.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <vector>

// The GPU-driven path (SceneRendererSpecification::GPUDriven) against the CPU path, the reference: the same pixels (within
// 1/255) and the same entity IDs, scene by scene, through every way of issuing the GPU's draws the device allows.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = 128;

	struct PathFrame
	{
		ReadbackImage Color;
		ReadbackImage IDs;
		ReadbackImage Velocity;
		DrawnCounts Counts;
		bool GPUDriven = false;
	};

	// A view of the scene, perspective, reaching 500 units.
	SceneCamera View(const glm::vec3& position, const glm::vec3& target)
	{
		SceneCamera camera = LookAt(position, target);
		camera.Projection = Math::PerspectiveReverseZ(glm::radians(60.0f), 1.0f, 0.1f, 500.0f);
		camera.Far = 500.0f;
		return camera;
	}

	// Pixels whose entity IDs differ (the first one is reported).
	uint32_t CountDifferentIDs(const ReadbackImage& expected, const ReadbackImage& actual)
	{
		REQUIRE(expected.Pixels.size() == actual.Pixels.size());
		uint32_t different = 0;
		for (size_t offset = 0; offset < expected.Pixels.size(); offset += sizeof(uint32_t))
		{
			uint32_t a = 0;
			uint32_t b = 0;
			std::memcpy(&a, expected.Pixels.data() + offset, sizeof(a));
			std::memcpy(&b, actual.Pixels.data() + offset, sizeof(b));
			if (a == b)
				continue;
			if (different++ == 0)
			{
				const size_t pixel = offset / sizeof(uint32_t);
				MESSAGE("First different entity ID at ", pixel % expected.Width, ",", pixel / expected.Width, ": ", a, " instead of ", b);
			}
		}
		return different;
	}

	// The two paths render each scene through the same steps: `frames` frames, `edit` between the first and the second.
	struct Comparison
	{
		SceneRenderer CPU;
		SceneRenderer GPU;
		DrawnCounts LastReference; // The CPU path's counts of the latest Check
		PathFrame LastCPU;         // The CPU path's frame of the latest Check
		PathFrame ShownCPU;        // The CPU path's first frame of the latest CheckShownAgain
		// The debug views both paths draw in a Check (SceneRenderOptions' ShowWireframe and ShowCulled, with their colors), the
		// entities they outline (SelectedEntities) and those they leave out (ExcludeProxyBits, RequireProxyBits).
		SceneRenderOptions DebugViews;

		// `everyLocalShadowView`: every shadow view of every shadowed point and spot light drawn every frame (neither spread
		// over frames nor cached), so that a frame culls more views than one batch of them.
		static SceneRendererSpecification Specification(GPUDrivenMode mode, IndirectDrawMode indirect, float lodErrorPixels, uint32_t maxDrawsPerCall = 0,
			bool everyLocalShadowView = false)
		{
			SceneRendererSpecification specification;
			specification.GPUDriven = mode;
			specification.IndirectMode = indirect;
			specification.Quality.LODErrorPixels = lodErrorPixels;
			// Contact shadows (a Custom quality's 12 steps): their march reads the depth both paths must write alike.
			specification.Quality.ContactShadows = 12;
			specification.MaxDrawsPerIndirectCall = maxDrawsPerCall;
			specification.TextureStreaming = false; // Every level of every texture, on both paths
			// The cascades' occlusion culling goes on wherever it hides a single triangle: casters of every kind go through its
			// second phase.
			specification.ShadowOcclusionTexels = 1u << 24;
			if (everyLocalShadowView)
			{
				specification.SpreadLightingUpdates = false;
				specification.CacheLocalShadows = false;
			}
			return specification;
		}

		explicit Comparison(IndirectDrawMode indirect, float lodErrorPixels = 1.0f, uint32_t maxDrawsPerCall = 0, bool everyLocalShadowView = false)
			: CPU(Specification(GPUDrivenMode::Off, IndirectDrawMode::Auto, lodErrorPixels, 0, everyLocalShadowView)),
			GPU(Specification(GPUDrivenMode::Auto, indirect, lodErrorPixels, maxDrawsPerCall, everyLocalShadowView))
		{
			CPU.SetViewportSize(c_Size, c_Size);
			GPU.SetViewportSize(c_Size, c_Size);
		}

		// With motion vectors, which both paths write with the same shaders through every phase.
		static PathFrame Capture(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& debugViews = {})
		{
			PathFrame frame;
			SceneRenderOptions options;
			options.ShowWireframe = debugViews.ShowWireframe;
			options.WireframeColor = debugViews.WireframeColor;
			options.ShowCulled = debugViews.ShowCulled;
			options.CulledColors = debugViews.CulledColors;
			options.SelectedEntities = debugViews.SelectedEntities;
			options.ExcludeProxyBits = debugViews.ExcludeProxyBits;
			options.RequireProxyBits = debugViews.RequireProxyBits;
			options.MotionVectors = true;
			options.PreExposure = 1.0f; // Both paths' images at one scale, whatever each one metered
			// Both paths step the same time, so neither path's automatic exposure follows its own frame times.
			options.AdaptationSeconds = 1.0f / 60.0f;
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			REQUIRE(Renderer::ReadTexture(renderer.GetOutputTexture(), frame.Color));
			REQUIRE(Renderer::ReadTexture(renderer.GetEntityIDTexture(), frame.IDs));
			REQUIRE(Renderer::ReadTexture(renderer.GetVelocityTexture(), frame.Velocity));
			frame.Counts = GetDrawnCounts(renderer);
			frame.GPUDriven = renderer.GetStats().GPUDriven;
			return frame;
		}

		// Renders with both and checks they agree; returns the GPU path's frame.
		PathFrame Check(Scene& scene, const SceneCamera& camera)
		{
			const PathFrame reference = Capture(CPU, scene, camera, DebugViews);
			const PathFrame frame = Capture(GPU, scene, camera, DebugViews);
			REQUIRE(frame.GPUDriven);
			CHECK_FALSE(reference.GPUDriven);
			CHECK(MaxDifference(reference.Color, frame.Color) <= 1);
			CHECK(CountDifferentIDs(reference.IDs, frame.IDs) == 0);
			CHECK(reference.Velocity.Pixels == frame.Velocity.Pixels);
			if (GPU.GetGPUStats().OccludedProxies == 0)
			{
				CHECK(frame.Counts.Instances == reference.Counts.Instances);
				CHECK(frame.Counts.Draws == reference.Counts.Draws);
				CHECK(frame.Counts.Triangles == reference.Counts.Triangles);
				CHECK(frame.Counts.InstancesPerLOD == reference.Counts.InstancesPerLOD);
				CHECK(frame.Counts.SkinnedInstances == reference.Counts.SkinnedInstances);
			}
			else
			{
				// Occlusion culling leaves out what the CPU path draws behind other things (from the frame after it found them
				// hidden): the same pixels, at most as many instances.
				CHECK(frame.Counts.Instances <= reference.Counts.Instances);
				CHECK(frame.Counts.Triangles <= reference.Counts.Triangles);
				CHECK(frame.Counts.SkinnedInstances <= reference.Counts.SkinnedInstances);
			}
			LastReference = reference.Counts;
			LastCPU = reference;
			if (GPU.GetGPUStats().OccludedCasters == 0 && GPU.GetStats().CachedCascadeMask == 0)
			{
				// The same casters. A caster a cascade did not draw the frame before (one the turned camera brings into its square)
				// is drawn in the cascade's second phase, so its record may draw in both phases: one draw more each.
				CHECK(frame.Counts.ShadowCasters == reference.Counts.ShadowCasters);
				CHECK(frame.Counts.ShadowDraws >= reference.Counts.ShadowDraws);
				CHECK(frame.Counts.ShadowDraws <= reference.Counts.ShadowDraws + GPU.GetGPUStats().SecondPhaseShadowDraws);
			}
			else
			{
				// The cascades' occlusion culling leaves out casters hidden from the light behind others, and cascades kept from
				// the previous frame get no draws: the same shadows.
				CHECK(frame.Counts.ShadowCasters <= reference.Counts.ShadowCasters);
				CHECK(frame.Counts.ShadowDraws <= reference.Counts.ShadowDraws);
			}
			// Point and spot lights' shadow views: the CPU decides which views both paths draw, and each path what they draw.
			CHECK(GPU.GetStats().LocalShadowViewsDrawn == CPU.GetStats().LocalShadowViewsDrawn);
			CHECK(GPU.GetStats().LocalShadowLights == CPU.GetStats().LocalShadowLights);
			CHECK(frame.Counts.LocalShadowCasters == reference.Counts.LocalShadowCasters);
			CHECK(frame.Counts.LocalShadowDraws == reference.Counts.LocalShadowDraws);
			CHECK(frame.Counts.SubTexelCasters == reference.Counts.SubTexelCasters);
			return frame;
		}

		// A frame in which proxies show that the view left out the frame before (made since, or no longer excluded): the GPU
		// path's occlusion culling draws them in its second phase (the previous frame did not see them), one draw more than the
		// CPU path. The same pixels and entity IDs; the next frame is checked whole. Returns the GPU path's first frame.
		PathFrame CheckShownAgain(Scene& scene, const SceneCamera& camera)
		{
			const PathFrame reference = Capture(CPU, scene, camera, DebugViews);
			const PathFrame frame = Capture(GPU, scene, camera, DebugViews);
			REQUIRE(frame.GPUDriven);
			CHECK(MaxDifference(reference.Color, frame.Color) <= 1);
			CHECK(CountDifferentIDs(reference.IDs, frame.IDs) == 0);
			CHECK(frame.Counts.Instances == reference.Counts.Instances);
			ShownCPU = reference;
			Check(scene, camera);
			return frame;
		}
	};

	bool DeviceDrawsGPUDriven()
	{
		return Renderer::GetGraphicsDevice().GetInfo().SupportsDrawIndirectFirstInstance;
	}

	// Pixels of exactly this color (RGBA8 output, alpha ignored).
	uint32_t CountColor(const ReadbackImage& image, const glm::ivec3& color)
	{
		REQUIRE(image.BytesPerPixel == 4);
		uint32_t count = 0;
		for (size_t offset = 0; offset + 4 <= image.Pixels.size(); offset += 4)
			count += image.Pixels[offset] == color.r && image.Pixels[offset + 1] == color.g && image.Pixels[offset + 2] == color.b ? 1u : 0u;
		return count;
	}

	// The debug views' colors in the tests: ones no lit test scene shows.
	constexpr glm::ivec3 c_WireColor(255, 0, 255);
	constexpr glm::ivec3 c_SizeCulledColor(0, 255, 0);
	constexpr glm::ivec3 c_OccludedColor(255, 0, 0);

	SceneRenderOptions DebugViewOptions(bool wireframe, bool culled)
	{
		SceneRenderOptions options;
		options.ShowWireframe = wireframe;
		options.WireframeColor = glm::vec4(glm::vec3(c_WireColor) / 255.0f, 1.0f);
		options.ShowCulled = culled;
		options.CulledColors = { glm::vec4(glm::vec3(c_SizeCulledColor) / 255.0f, 1.0f), glm::vec4(glm::vec3(c_OccludedColor) / 255.0f, 1.0f) };
		return options;
	}

	// A sphere of `segments` segments with three levels of detail, chosen by their errors or (without them) by halving the screen
	// fraction.
	Ref<Mesh> CreateLODSphere(bool withErrors = false, uint32_t segments = 48)
	{
		Ref<Mesh> source = MeshFactory::CreateSphere(0.5f, segments, segments / 2);
		REQUIRE(source);
		std::vector<uint32_t> indices = source->GetIndices();
		const std::vector<MeshUtils::GeneratedLOD> levels = MeshUtils::GenerateLODs(source->GetPositions(), source->GetAttributes(), indices, 2);
		REQUIRE(levels.size() == 2);
		Submesh submesh = source->GetSubmeshes()[0];
		submesh.LODs = { MeshLOD { 0, static_cast<uint32_t>(indices.size()) } };
		for (const MeshUtils::GeneratedLOD& generated : levels)
		{
			const std::vector<uint32_t>& level = generated.Indices;
			submesh.LODs.push_back(MeshLOD { static_cast<uint32_t>(indices.size()), static_cast<uint32_t>(level.size()), withErrors ? generated.Error : 0.0f });
			indices.insert(indices.end(), level.begin(), level.end());
		}
		std::string error;
		Ref<Mesh> mesh = Mesh::Create(source->GetPositions(), source->GetAttributes(), std::move(indices), { submesh }, &error);
		REQUIRE_MESSAGE(mesh, error);
		return mesh;
	}

	// The scenes both paths render. Each fills `scene` (assets through `assets`) and returns the camera; the skinned scene
	// registers `poses`.
	struct TestScene
	{
		const char* Name;
		std::function<SceneCamera(Scene&, SceneTestAssets&, TestSkinningPoses&)> Build;
		float LODErrorPixels = 1.0f; // RendererQualitySettings::LODErrorPixels of both paths
	};

	// The error-based levels' scene draws them with errors of at most this many pixels: small enough that the sphere's
	// nearly lossless first level waits until it is a few units away at c_Size pixels.
	constexpr float c_LODSceneErrorPixels = 0.05f;

	AssetHandle LitMaterial(SceneTestAssets& assets, const glm::vec4& color, float roughness = 0.6f)
	{
		MaterialProperties properties;
		properties.BaseColor = color;
		properties.Roughness = roughness;
		return assets.AddMaterial(properties);
	}

	SceneCamera BuildManyMeshes(Scene& scene, SceneTestAssets& assets, TestSkinningPoses&)
	{
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.3f)), 3.0f, false);
		const AssetHandle meshes[] = { BuiltinAssets::CubeMesh, BuiltinAssets::SphereMesh, BuiltinAssets::CylinderMesh, BuiltinAssets::ConeMesh,
			BuiltinAssets::TorusMesh, BuiltinAssets::CapsuleMesh };
		std::vector<AssetHandle> materials;
		for (uint32_t index = 0; index < 5; index++)
			materials.push_back(LitMaterial(assets, glm::vec4(0.2f + 0.15f * static_cast<float>(index), 0.5f, 0.9f - 0.15f * static_cast<float>(index), 1.0f)));
		for (uint32_t index = 0; index < 60; index++)
		{
			const glm::vec3 position(static_cast<float>(index % 10) * 1.6f - 7.2f, 0.0f, static_cast<float>(index / 10) * 1.6f - 4.0f);
			AddMesh(scene, meshes[index % std::size(meshes)], materials[index % materials.size()], position, "Shape")
				.GetComponent<TransformComponent>().Rotation = glm::vec3(0.0f, static_cast<float>(index) * 0.37f, 0.0f);
		}
		return View(glm::vec3(0.0f, 9.0f, 11.0f), glm::vec3(0.0f));
	}

	SceneCamera BuildAlphaMasked(Scene& scene, SceneTestAssets& assets, TestSkinningPoses&)
	{
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.3f, -1.0f, -0.5f)), 3.0f);
		// A checker of opaque and clear texels, cut out at half alpha, on a double-sided quad and on cubes.
		std::vector<uint8_t> pixels;
		for (uint32_t y = 0; y < 8; y++)
		{
			for (uint32_t x = 0; x < 8; x++)
				AppendPixel(pixels, 230, 120, 40, ((x + y) % 2) == 0 ? 255 : 0);
		}
		MaterialProperties masked;
		masked.BaseColorMap = assets.AddTexture(8, 8, pixels, TextureFormat::RGBA8SRGB);
		masked.AlphaMode = MaterialAlphaMode::Mask;
		masked.AlphaCutoff = 0.5f;
		masked.DoubleSided = true;
		const AssetHandle maskedMaterial = assets.AddMaterial(masked);
		const AssetHandle floor = LitMaterial(assets, glm::vec4(0.8f, 0.8f, 0.8f, 1.0f));
		AddMesh(scene, BuiltinAssets::PlaneMesh, floor, glm::vec3(0.0f, -1.0f, 0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(20.0f);
		for (uint32_t index = 0; index < 6; index++)
		{
			Entity entity = AddMesh(scene, index % 2 == 0 ? BuiltinAssets::QuadMesh : BuiltinAssets::CubeMesh, maskedMaterial,
				glm::vec3(static_cast<float>(index) * 1.7f - 4.25f, 0.2f, 0.0f), "Masked");
			entity.GetComponent<TransformComponent>().Rotation = glm::vec3(0.3f, static_cast<float>(index) * 0.5f, 0.0f);
			entity.GetComponent<TransformComponent>().Scale = glm::vec3(1.3f);
		}
		return View(glm::vec3(0.0f, 4.0f, 8.0f), glm::vec3(0.0f));
	}

	SceneCamera BuildMirrored(Scene& scene, SceneTestAssets& assets, TestSkinningPoses&)
	{
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.6f)), 3.0f);
		const AssetHandle material = LitMaterial(assets, glm::vec4(0.3f, 0.7f, 0.4f, 1.0f));
		const glm::vec3 scales[] = { glm::vec3(1.0f), glm::vec3(-1.0f, 1.0f, 1.0f), glm::vec3(1.0f, -1.0f, 1.0f), glm::vec3(-1.0f, -1.0f, -1.0f),
			glm::vec3(1.0f, 1.0f, -0.6f) };
		const AssetHandle meshes[] = { BuiltinAssets::ConeMesh, BuiltinAssets::TorusMesh, BuiltinAssets::CapsuleMesh };
		for (uint32_t index = 0; index < 15; index++)
		{
			Entity entity = AddMesh(scene, meshes[index % std::size(meshes)], material, glm::vec3(static_cast<float>(index % 5) * 1.8f - 3.6f, 0.0f,
				static_cast<float>(index / 5) * 1.8f - 1.8f), "Shape");
			entity.GetComponent<TransformComponent>().Scale = scales[index % std::size(scales)] * 0.8f;
			entity.GetComponent<TransformComponent>().Rotation = glm::vec3(0.4f, static_cast<float>(index) * 0.6f, 0.0f);
		}
		AddMesh(scene, BuiltinAssets::PlaneMesh, material, glm::vec3(0.0f, -1.0f, 0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(16.0f);
		return View(glm::vec3(0.0f, 6.0f, 8.0f), glm::vec3(0.0f));
	}

	SceneCamera BuildSkinned(Scene& scene, SceneTestAssets& assets, TestSkinningPoses& poses)
	{
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(0.3f, -1.0f, -0.4f)), 3.0f);
		const AssetHandle material = LitMaterial(assets, glm::vec4(0.8f, 0.5f, 0.2f, 1.0f), 0.7f);
		const AssetHandle tube = assets.Add(CreateSkinnedTube({ .Joints = 3, .RingsPerJoint = 4, .Sides = 12, .JointLength = 1.0f, .Radius = 0.25f }), "Tube");
		AddMesh(scene, BuiltinAssets::PlaneMesh, material, glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(12.0f);
		for (uint32_t index = 0; index < 4; index++)
		{
			Entity arm = AddMesh(scene, tube, material, glm::vec3(static_cast<float>(index) * 1.4f - 2.1f, 0.25f, 0.0f), "Arm");
			// Three posed, one in its bind pose (the Skinned arena drawn through the plain pipelines).
			if (index < 3)
			{
				arm.AddComponent<SkinComponent>().Animator = arm.GetComponent<IDComponent>().ID;
				poses.Poses[arm.GetHandle()] = BentChain(3, 1 + index % 2);
			}
		}
		poses.Version++;
		REQUIRE(scene.RegisterService<ISkinningPoses>(poses));
		return View(glm::vec3(0.5f, 3.5f, 7.0f), glm::vec3(0.0f, 1.2f, 0.0f));
	}

	SceneCamera BuildShadowed(Scene& scene, SceneTestAssets& assets, TestSkinningPoses&)
	{
		AddNeutralPostProcess(scene);
		Entity sun = AddSun(scene, glm::normalize(glm::vec3(-0.5f, -1.0f, -0.4f)), 3.0f);
		sun.GetComponent<DirectionalLightComponent>().ShadowDistance = 150.0f;
		const AssetHandle material = LitMaterial(assets, glm::vec4(0.7f, 0.7f, 0.75f, 1.0f));
		AddMesh(scene, BuiltinAssets::PlaneMesh, material, glm::vec3(0.0f, 0.0f, -60.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(200.0f);
		// Pillars from close by to far away, in every cascade, and a grain too small for the far ones.
		for (uint32_t index = 0; index < 40; index++)
		{
			const float distance = 2.0f + static_cast<float>(index) * static_cast<float>(index) * 0.08f;
			Entity pillar = AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(static_cast<float>(index % 2) * 4.0f - 2.0f, 1.0f, -distance), "Pillar");
			pillar.GetComponent<TransformComponent>().Scale = glm::vec3(0.6f + distance * 0.02f, 2.0f + distance * 0.05f, 0.6f);
		}
		AddMesh(scene, BuiltinAssets::SphereMesh, material, glm::vec3(1.0f, 0.3f, -110.0f), "Grain").GetComponent<TransformComponent>().Scale = glm::vec3(0.02f);
		SceneCamera camera = View(glm::vec3(0.0f, 4.0f, 6.0f), glm::vec3(0.0f, 1.0f, -20.0f));
		return camera;
	}

	// Shadowed point and spot lights over shapes of every kind of draw: plain, mirrored, alpha-masked, posed skinned and too
	// small for a texel of their views.
	SceneCamera BuildLocalShadowed(Scene& scene, SceneTestAssets& assets, TestSkinningPoses& poses)
	{
		AddNeutralPostProcess(scene);
		const AssetHandle material = LitMaterial(assets, glm::vec4(0.7f, 0.7f, 0.75f, 1.0f));
		AddMesh(scene, BuiltinAssets::PlaneMesh, material, glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(24.0f);
		const AssetHandle meshes[] = { BuiltinAssets::CubeMesh, BuiltinAssets::SphereMesh, BuiltinAssets::TorusMesh, BuiltinAssets::ConeMesh };
		for (uint32_t index = 0; index < 12; index++)
		{
			Entity shape = AddMesh(scene, meshes[index % std::size(meshes)], material,
				glm::vec3(static_cast<float>(index % 4) * 1.8f - 2.7f, 0.6f, static_cast<float>(index / 4) * 1.8f - 1.8f), "Shape");
			shape.GetComponent<TransformComponent>().Rotation = glm::vec3(0.3f, static_cast<float>(index) * 0.7f, 0.0f);
			if (index % 3 == 1)
				shape.GetComponent<TransformComponent>().Scale = glm::vec3(-0.8f, 0.8f, 0.8f); // Mirrored
		}
		std::vector<uint8_t> pixels;
		for (uint32_t y = 0; y < 8; y++)
		{
			for (uint32_t x = 0; x < 8; x++)
				AppendPixel(pixels, 230, 120, 40, ((x + y) % 2) == 0 ? 255 : 0);
		}
		MaterialProperties masked;
		masked.BaseColorMap = assets.AddTexture(8, 8, pixels, TextureFormat::RGBA8SRGB);
		masked.AlphaMode = MaterialAlphaMode::Mask;
		masked.AlphaCutoff = 0.5f;
		masked.DoubleSided = true;
		Entity screen = AddMesh(scene, BuiltinAssets::QuadMesh, assets.AddMaterial(masked), glm::vec3(0.5f, 1.4f, 2.4f), "Screen");
		screen.GetComponent<TransformComponent>().Scale = glm::vec3(1.6f);
		const AssetHandle tube = assets.Add(CreateSkinnedTube({ .Joints = 3, .RingsPerJoint = 4, .Sides = 12, .JointLength = 0.6f, .Radius = 0.15f }), "Tube");
		Entity arm = AddMesh(scene, tube, material, glm::vec3(-3.5f, 0.2f, 2.0f), "Arm");
		arm.AddComponent<SkinComponent>().Animator = arm.GetComponent<IDComponent>().ID;
		poses.Poses[arm.GetHandle()] = BentChain(3, 1);
		poses.Version++;
		REQUIRE(scene.RegisterService<ISkinningPoses>(poses));
		AddMesh(scene, BuiltinAssets::SphereMesh, material, glm::vec3(2.0f, 0.2f, 3.0f), "Grain").GetComponent<TransformComponent>().Scale = glm::vec3(0.002f);

		Entity lamp = AddPointLight(scene, glm::vec3(0.0f, 2.2f, 0.5f), glm::vec3(1.0f, 0.9f, 0.8f), 30.0f, 7.0f);
		lamp.GetComponent<PointLightComponent>().CastShadows = true;
		const std::pair<glm::vec3, glm::vec3> spots[] = { { glm::vec3(-3.0f, 4.0f, 3.0f), glm::vec3(0.3f, -1.0f, -0.4f) },
			{ glm::vec3(3.5f, 3.0f, -1.0f), glm::vec3(-0.5f, -1.0f, 0.3f) } };
		for (const auto& [position, direction] : spots)
		{
			Entity spot = scene.CreateEntity("Spot");
			spot.GetComponent<TransformComponent>().Translation = position;
			spot.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::normalize(direction));
			SpotLightComponent& light = spot.AddComponent<SpotLightComponent>();
			light.Intensity = 60.0f;
			light.Range = 10.0f;
			light.OuterConeAngle = 40.0f;
			light.CastShadows = true;
		}
		return View(glm::vec3(0.0f, 6.0f, 9.0f), glm::vec3(0.0f, 0.5f, 0.0f));
	}

	SceneCamera BuildTransparent(Scene& scene, SceneTestAssets& assets, TestSkinningPoses&)
	{
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.5f)), 3.0f);
		const AssetHandle opaque = LitMaterial(assets, glm::vec4(0.2f, 0.4f, 0.8f, 1.0f));
		MaterialProperties glass;
		glass.BaseColor = glm::vec4(0.9f, 0.3f, 0.2f, 0.45f);
		glass.AlphaMode = MaterialAlphaMode::Blend;
		const AssetHandle transparent = assets.AddMaterial(glass);
		// Glass too: drawn first in the transparent pass, refracting the scene-color copy, by both paths alike.
		MaterialProperties transmissive;
		transmissive.BaseColor = glm::vec4(0.8f, 0.95f, 0.9f, 1.0f);
		transmissive.Roughness = 0.2f;
		transmissive.Transmission = 1.0f;
		transmissive.Thickness = 0.5f;
		const AssetHandle refracting = assets.AddMaterial(transmissive);
		for (uint32_t index = 0; index < 12; index++)
		{
			const AssetHandle material = index % 4 == 1 ? refracting : index % 2 == 0 ? transparent : opaque;
			AddMesh(scene, index % 3 == 0 ? BuiltinAssets::SphereMesh : BuiltinAssets::CubeMesh, material,
				glm::vec3(static_cast<float>(index % 4) * 1.5f - 2.25f, 0.0f, -static_cast<float>(index / 4) * 1.5f), "Mixed");
		}
		return View(glm::vec3(0.0f, 3.0f, 6.0f), glm::vec3(0.0f, 0.0f, -1.5f));
	}

	SceneCamera BuildLODs(Scene& scene, SceneTestAssets& assets, TestSkinningPoses&)
	{
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.5f)), 3.0f);
		const AssetHandle sphere = assets.Add(CreateLODSphere(), "LODSphere");
		const AssetHandle material = LitMaterial(assets, glm::vec4(0.9f, 0.9f, 0.9f, 1.0f));
		// Spheres from 2 to 40 units away: every level, each chosen well away from its switching distance.
		const float distances[] = { 2.0f, 3.5f, 6.0f, 9.0f, 14.0f, 22.0f, 30.0f, 40.0f };
		for (uint32_t index = 0; index < std::size(distances); index++)
			AddMesh(scene, sphere, material, glm::vec3(static_cast<float>(index % 2) * 1.2f - 0.6f, 0.0f, -distances[index]), "Sphere");
		SceneCamera camera = View(glm::vec3(0.0f, 0.5f, 0.0f), glm::vec3(0.0f, 0.0f, -10.0f));
		return camera;
	}

	SceneCamera BuildLODsByError(Scene& scene, SceneTestAssets& assets, TestSkinningPoses&)
	{
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.5f)), 3.0f);
		// 40 segments: the simplifier's two levels then have errors more than 1.5 times apart (0.0087 and 0.0140; the 48-segment
		// sphere's are 1.38 times apart since its seam and poles weld), which the spheres are spaced by.
		const Ref<Mesh> mesh = CreateLODSphere(true, 40);
		const std::vector<MeshLOD>& lods = mesh->GetSubmeshes()[0].LODs;
		const AssetHandle sphere = assets.Add(mesh, "LODSphereByError");
		const AssetHandle material = LitMaterial(assets, glm::vec4(0.9f, 0.9f, 0.9f, 1.0f));
		SceneCamera camera = View(glm::vec3(0.0f, 0.5f, 0.0f), glm::vec3(0.0f, 0.0f, -10.0f));
		// Level L is drawn from the distance where its error spans the threshold (the fraction's radius and the relative
		// error's cancel: the mesh is not scaled): spheres well inside each level's range of distances.
		const float threshold = LODSelection::GetErrorThreshold(c_LODSceneErrorPixels, static_cast<float>(c_Size));
		const float tangent = std::tan(camera.VerticalFOV * 0.5f);
		const float first = lods[1].Error / (threshold * tangent);
		const float second = lods[2].Error / (threshold * tangent);
		REQUIRE(first > 3.0f);
		REQUIRE(second > first * 1.5f);
		const float distances[] = { first * 0.6f, std::sqrt(first * second), second * 1.6f, second * 3.0f };
		for (uint32_t index = 0; index < std::size(distances); index++)
			AddMesh(scene, sphere, material, glm::vec3(static_cast<float>(index % 2) * 1.2f - 0.6f, 0.0f, -distances[index]), "Sphere");
		return camera;
	}

	SceneCamera BuildOccluded(Scene& scene, SceneTestAssets& assets, TestSkinningPoses&)
	{
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.3f, -1.0f, -0.4f)), 3.0f);
		const AssetHandle wallMaterial = LitMaterial(assets, glm::vec4(0.7f, 0.65f, 0.6f, 1.0f));
		const AssetHandle shapeMaterial = LitMaterial(assets, glm::vec4(0.2f, 0.5f, 0.8f, 1.0f));
		// A wall, shapes in front of it, shapes hidden behind it and shapes rising above it (partly seen).
		AddMesh(scene, BuiltinAssets::CubeMesh, wallMaterial, glm::vec3(0.0f, 1.0f, -4.0f), "Wall").GetComponent<TransformComponent>().Scale = glm::vec3(14.0f, 4.0f, 0.4f);
		for (uint32_t index = 0; index < 24; index++)
		{
			const float height = index % 4 == 3 ? 3.4f : 0.5f;
			AddMesh(scene, index % 2 == 0 ? BuiltinAssets::SphereMesh : BuiltinAssets::CubeMesh, shapeMaterial,
				glm::vec3(static_cast<float>(index % 6) * 2.0f - 5.0f, height, -6.0f - static_cast<float>(index / 6) * 2.0f), "Behind");
		}
		for (uint32_t index = 0; index < 4; index++)
			AddMesh(scene, BuiltinAssets::TorusMesh, shapeMaterial, glm::vec3(static_cast<float>(index) * 2.5f - 3.75f, 0.0f, -1.5f), "Front");
		return View(glm::vec3(0.0f, 1.5f, 6.0f), glm::vec3(0.0f, 1.0f, -6.0f));
	}

	// Every shading path the specular work touches: bumpy normal-mapped metals of roughness 0.2, 0.6 and 1 (their specular
	// anti-aliasing takes screen derivatives of the shading normal), a clear-coated one with its own widened lobe, a sun, a
	// procedural sky and ambient occlusion.
	SceneCamera BuildLitMaterials(Scene& scene, SceneTestAssets& assets, TestSkinningPoses&)
	{
		AddNeutralPostProcess(scene).AmbientOcclusion = true;
		AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.5f)), 3.0f);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().Source = SkyLightSource::Procedural;
		const AssetHandle bumps = assets.AddBumpyNormalMap(256);
		const float roughnesses[] = { 0.2f, 0.6f, 1.0f };
		for (uint32_t index = 0; index < std::size(roughnesses); index++)
		{
			MaterialProperties metal;
			metal.BaseColor = glm::vec4(0.95f, 0.64f, 0.54f, 1.0f);
			metal.Metallic = 1.0f;
			metal.Roughness = roughnesses[index];
			metal.NormalMap = bumps;
			AddMesh(scene, BuiltinAssets::SphereMesh, assets.AddMaterial(metal), glm::vec3(static_cast<float>(index) * 1.2f - 1.2f, 0.5f, 0.0f), "Metal");
		}
		MaterialProperties coated;
		coated.BaseColor = glm::vec4(0.1f, 0.3f, 0.8f, 1.0f);
		coated.Roughness = 0.5f;
		coated.Clearcoat = 1.0f;
		coated.ClearcoatRoughness = 0.05f;
		coated.NormalMap = bumps;
		AddMesh(scene, BuiltinAssets::SphereMesh, assets.AddMaterial(coated), glm::vec3(0.0f, 0.5f, 1.2f), "Coated");
		AddMesh(scene, BuiltinAssets::PlaneMesh, LitMaterial(assets, glm::vec4(0.6f, 0.6f, 0.6f, 1.0f)), glm::vec3(0.0f), "Floor")
			.GetComponent<TransformComponent>().Scale = glm::vec3(8.0f);
		return View(glm::vec3(0.0f, 2.0f, 4.5f), glm::vec3(0.0f, 0.4f, 0.0f));
	}

	// Highlights of sized sources: a 10-degree sun, a point light of source radius 0.1 and a spot light of 0.05 over a mirror floor
	// and a coated sphere (both light paths carry the radius in LightData::SpotAngles.w).
	SceneCamera BuildSizedHighlights(Scene& scene, SceneTestAssets& assets, TestSkinningPoses&)
	{
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.3f, -0.5f, 1.0f)), 3.0f).GetComponent<DirectionalLightComponent>().ShadowSoftness = 10.0f;
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().Source = SkyLightSource::Procedural;
		MaterialProperties polished;
		polished.BaseColor = glm::vec4(0.9f, 0.9f, 0.92f, 1.0f);
		polished.Metallic = 1.0f;
		polished.Roughness = 0.02f;
		AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(polished), glm::vec3(0.0f), "Mirror").GetComponent<TransformComponent>().Scale = glm::vec3(8.0f);
		MaterialProperties coated;
		coated.BaseColor = glm::vec4(0.6f, 0.1f, 0.1f, 1.0f);
		coated.Roughness = 0.6f;
		coated.Clearcoat = 1.0f;
		coated.ClearcoatRoughness = 0.03f;
		AddMesh(scene, BuiltinAssets::SphereMesh, assets.AddMaterial(coated), glm::vec3(0.0f, 0.5f, 0.0f), "Coated");
		AddPointLight(scene, glm::vec3(-1.2f, 1.0f, -1.0f), glm::vec3(1.0f, 0.72f, 0.42f), 4.0f, 6.0f).GetComponent<PointLightComponent>().SourceRadius = 0.1f;
		Entity spot = scene.CreateEntity("Spot");
		spot.GetComponent<TransformComponent>().Translation = glm::vec3(1.2f, 1.5f, -1.0f);
		spot.GetComponent<TransformComponent>().Rotation = glm::vec3(glm::radians(-146.0f), 0.0f, 0.0f); // Down toward the camera's reflection of it
		SpotLightComponent& light = spot.AddComponent<SpotLightComponent>();
		light.Intensity = 8.0f;
		light.Range = 6.0f;
		light.OuterConeAngle = 50.0f;
		light.SourceRadius = 0.05f;
		return View(glm::vec3(0.0f, 1.2f, 3.0f), glm::vec3(0.0f, 0.3f, -0.5f));
	}

	// Dielectrics of other IORs than glass's (their F0 in MaterialData::Absorption.w) over a mirror floor in a reflection probe's
	// box, under a 10-degree sun.
	SceneCamera BuildReflectionsAndDielectrics(Scene& scene, SceneTestAssets& assets, TestSkinningPoses&)
	{
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(0.4f, -0.6f, -0.7f)), 3.0f).GetComponent<DirectionalLightComponent>().ShadowSoftness = 10.0f;
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().Source = SkyLightSource::Procedural;
		Entity probe = scene.CreateEntity("Probe");
		probe.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 1.0f, 0.0f);
		ReflectionProbeComponent& box = probe.AddComponent<ReflectionProbeComponent>();
		box.Capture = assets.Add(CreateEnvironmentTexture(glm::vec3(0.9f, 0.6f, 0.3f), glm::vec3(0.1f, 0.2f, 0.4f)), "Capture");
		box.Extents = glm::vec3(4.0f, 2.0f, 4.0f);
		MaterialProperties polished;
		polished.BaseColor = glm::vec4(0.9f, 0.9f, 0.92f, 1.0f);
		polished.Metallic = 1.0f;
		polished.Roughness = 0.02f;
		AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(polished), glm::vec3(0.0f), "Mirror").GetComponent<TransformComponent>().Scale = glm::vec3(8.0f);
		const float iors[] = { 1.33f, 2.0f };
		for (uint32_t index = 0; index < std::size(iors); index++)
		{
			MaterialProperties dielectric;
			dielectric.BaseColor = glm::vec4(0.05f, 0.1f, 0.2f, 1.0f);
			dielectric.Roughness = 0.1f + 0.2f * static_cast<float>(index);
			dielectric.IOR = iors[index];
			AddMesh(scene, BuiltinAssets::SphereMesh, assets.AddMaterial(dielectric), glm::vec3(static_cast<float>(index) * 1.4f - 0.7f, 0.5f, 0.0f), "Dielectric");
		}
		return View(glm::vec3(0.0f, 1.2f, 3.0f), glm::vec3(0.0f, 0.3f, -0.5f));
	}

	// The atmosphere with aerial perspective (scale 8): shapes from near to 300 m, opaque and alpha-blended, hazed by distance.
	SceneCamera BuildAerialPerspective(Scene& scene, SceneTestAssets& assets, TestSkinningPoses&)
	{
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.5f, -0.6f, -0.4f)), 3.0f);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.Source = SkyLightSource::Atmosphere;
		sky.AerialPerspectiveScale = 8.0f;
		AddMesh(scene, BuiltinAssets::PlaneMesh, LitMaterial(assets, glm::vec4(0.3f, 0.4f, 0.25f, 1.0f)), glm::vec3(0.0f, 0.0f, -150.0f), "Ground")
			.GetComponent<TransformComponent>().Scale = glm::vec3(400.0f);
		const AssetHandle shape = LitMaterial(assets, glm::vec4(0.6f, 0.5f, 0.4f, 1.0f));
		MaterialProperties glassy = UnlitColor({ 0.4f, 0.5f, 0.6f, 0.5f });
		glassy.AlphaMode = MaterialAlphaMode::Blend;
		const AssetHandle blended = assets.AddMaterial(glassy);
		for (uint32_t index = 0; index < 8; index++)
		{
			const float distance = 5.0f * std::pow(1.8f, static_cast<float>(index));
			const glm::vec3 position(static_cast<float>(index % 2) * 6.0f - 3.0f, 1.0f, -distance);
			AddMesh(scene, BuiltinAssets::CubeMesh, index % 3 == 2 ? blended : shape, position, "Shape").GetComponent<TransformComponent>().Scale =
				glm::vec3(0.4f * std::sqrt(distance));
		}
		return View(glm::vec3(0.0f, 2.0f, 6.0f), glm::vec3(0.0f, 1.5f, -100.0f));
	}

	// Twelve rect lights (one-sided, two-sided, tilted, scaled, one under a mirroring parent, one in lumens) with eight point and
	// spot lights over a room of materials: both paths shade them from the same light and shape buffers.
	SceneCamera BuildAreaLights(Scene& scene, SceneTestAssets& assets, TestSkinningPoses&)
	{
		AddNeutralPostProcess(scene);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.002f);
		MaterialProperties floor;
		floor.BaseColor = glm::vec4(0.5f, 0.5f, 0.5f, 1.0f);
		floor.Roughness = 0.35f;
		floor.Clearcoat = 0.5f;
		floor.ClearcoatRoughness = 0.05f;
		AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(floor), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(12.0f);
		MaterialProperties metal;
		metal.BaseColor = glm::vec4(0.95f, 0.8f, 0.6f, 1.0f);
		metal.Metallic = 1.0f;
		metal.Roughness = 0.2f;
		AddMesh(scene, BuiltinAssets::SphereMesh, assets.AddMaterial(metal), glm::vec3(-0.8f, 0.5f, -1.0f), "Metal");
		MaterialProperties paint;
		paint.BaseColor = glm::vec4(0.2f, 0.5f, 0.8f, 1.0f);
		paint.Roughness = 0.6f;
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(paint), glm::vec3(1.0f, 0.5f, -1.5f), "Box");
		MaterialProperties glass;
		glass.BaseColor = glm::vec4(0.9f, 0.95f, 1.0f, 1.0f);
		glass.Roughness = 0.1f;
		glass.Transmission = 0.9f;
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(glass), glm::vec3(0.0f, 0.4f, 0.2f), "Glass").GetComponent<TransformComponent>().Scale = glm::vec3(0.5f, 0.8f, 0.1f);
		Entity mirror = scene.CreateEntity("Mirror");
		mirror.GetComponent<TransformComponent>().Scale = glm::vec3(-1.0f, 1.0f, 1.0f);
		for (int index = 0; index < 12; index++)
		{
			Entity panel = scene.CreateEntity("Panel");
			const float angle = glm::radians(30.0f * static_cast<float>(index));
			TransformComponent& transform = panel.GetComponent<TransformComponent>();
			transform.Translation = glm::vec3(std::cos(angle) * 2.5f, 0.6f + 0.15f * static_cast<float>(index % 4), std::sin(angle) * 2.5f - 1.0f);
			// Facing the room's middle, tilted down by turns.
			transform.Rotation = glm::angleAxis(-angle - glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f))
				* glm::angleAxis(glm::radians(-10.0f * static_cast<float>(index % 3)), glm::vec3(1.0f, 0.0f, 0.0f));
			transform.Scale = glm::vec3(1.0f + 0.25f * static_cast<float>(index % 2), 1.0f, 1.0f);
			RectLightComponent& light = panel.AddComponent<RectLightComponent>();
			light.Width = 0.4f + 0.1f * static_cast<float>(index % 5);
			light.Height = 0.2f + 0.05f * static_cast<float>(index % 3);
			light.Intensity = 60.0f + 15.0f * static_cast<float>(index);
			light.Color = glm::vec3(1.0f, 0.85f + 0.01f * static_cast<float>(index), 0.7f);
			light.Range = 4.0f + 0.5f * static_cast<float>(index % 4);
			light.TwoSided = index % 4 == 1;
			if (index == 7)
			{
				light.Units = AreaLightUnits::Lumens;
				light.Intensity = 400.0f;
			}
			if (index == 10)
				REQUIRE(scene.SetParent(panel, mirror, false));
		}
		for (int index = 0; index < 8; index++)
		{
			const float angle = glm::radians(45.0f * static_cast<float>(index) + 20.0f);
			const glm::vec3 position(std::cos(angle) * 1.6f, 1.2f, std::sin(angle) * 1.6f - 1.0f);
			if (index % 2 == 0)
			{
				AddPointLight(scene, position, glm::vec3(0.8f, 0.9f, 1.0f), 2.0f, 3.0f);
				continue;
			}
			Entity spot = scene.CreateEntity("Spot");
			spot.GetComponent<TransformComponent>().Translation = position;
			spot.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(-80.0f), glm::vec3(1.0f, 0.0f, 0.0f));
			SpotLightComponent& light = spot.AddComponent<SpotLightComponent>();
			light.Intensity = 3.0f;
			light.Range = 4.0f;
		}
		return View(glm::vec3(0.0f, 1.6f, 3.0f), glm::vec3(0.0f, 0.3f, -1.0f));
	}

	const TestScene c_Scenes[] = {
		{ "Many meshes", BuildManyMeshes },
		{ "Alpha-masked", BuildAlphaMasked },
		{ "Mirrored", BuildMirrored },
		{ "Posed skinned", BuildSkinned },
		{ "Shadowed", BuildShadowed },
		{ "Transparent", BuildTransparent },
		{ "LODs", BuildLODs },
		{ "LODs by error", BuildLODsByError, c_LODSceneErrorPixels },
		{ "Occluded", BuildOccluded },
		{ "Local shadows", BuildLocalShadowed },
		{ "Lit materials", BuildLitMaterials },
		{ "Atmosphere and aerial perspective", BuildAerialPerspective },
		{ "Sized highlights", BuildSizedHighlights },
		{ "Reflections and dielectrics", BuildReflectionsAndDielectrics },
		{ "Area lights", BuildAreaLights },
	};

	void CompareScenes(GPUContext& gpu, IndirectDrawMode indirect, uint32_t maxDrawsPerCall = 0)
	{
		uint32_t occludedScenes = 0; // Scenes whose third frame occlusion culling took something from
		for (const TestScene& testScene : c_Scenes)
		{
			const std::string name = testScene.Name;
			CAPTURE(name);
			gpu.ReleaseFinished(); // The two renderers of the scene before
			SceneTestAssets assets;
			for (const AssetHandle mesh : { BuiltinAssets::CubeMesh, BuiltinAssets::SphereMesh, BuiltinAssets::PlaneMesh, BuiltinAssets::QuadMesh,
				BuiltinAssets::CylinderMesh, BuiltinAssets::ConeMesh, BuiltinAssets::TorusMesh, BuiltinAssets::CapsuleMesh, BuiltinAssets::DefaultMaterial })
				REQUIRE(assets.Manager->LoadAssetSync(mesh));
			TestSkinningPoses poses;
			Scene scene;
			const SceneCamera camera = testScene.Build(scene, assets, poses);
			Comparison comparison(indirect, testScene.LODErrorPixels, maxDrawsPerCall);
			const PathFrame frame = comparison.Check(scene, camera);
			CHECK(frame.Counts.Instances > 0);
			if (name == "LODs by error")
			{
				// Each sphere at the level its distance calls for: one at full detail, one at the first level, two at the second.
				CHECK(frame.Counts.InstancesPerLOD[0] == 1);
				CHECK(frame.Counts.InstancesPerLOD[1] == 1);
				CHECK(frame.Counts.InstancesPerLOD[2] == 2);
			}
			if (name == "Area lights")
			{
				// Every light is in view: the GPU counts the rect lights it packed as the CPU path does.
				const LightCounts gpuLights = GetLightCounts(comparison.GPU);
				const LightCounts cpuLights = GetLightCounts(comparison.CPU);
				CHECK(gpuLights.AreaLights == 12);
				CHECK(gpuLights.AreaLights == cpuLights.AreaLights);
				CHECK(gpuLights.Lights == cpuLights.Lights);
			}
			if (name == "Local shadows")
			{
				// Every view of the point light and both spot lights in the first frame, with casters of every kind.
				CHECK(comparison.GPU.GetStats().LocalShadowViewsDrawn == 8);
				CHECK(frame.Counts.LocalShadowCasters > 0);
				CHECK(frame.Counts.SubTexelCasters > 0);
			}
			// The GPU path's second frame takes its requests from the first one's visibility feedback, and looks at only
			// the transparent and skinned proxies of the view itself: it draws the same.
			CHECK_FALSE(comparison.GPU.GetStats().FeedbackRequests);
			comparison.Check(scene, camera);
			CHECK(comparison.GPU.GetStats().FeedbackRequests);
			// The third frame draws first what the second saw, and leaves out what that hides (occlusion culling).
			const PathFrame third = comparison.Check(scene, camera);
			if (comparison.GPU.GetGPUStats().OccludedProxies > 0)
			{
				CHECK(third.Counts.Instances < comparison.LastReference.Instances);
				occludedScenes++;
			}
			// A turning camera: both paths write the same motion vectors.
			SceneCamera turned = camera;
			turned.View = glm::rotate(glm::mat4(1.0f), 0.02f, glm::vec3(0.0f, 1.0f, 0.0f)) * camera.View;
			comparison.Check(scene, turned);
			// The still frames kept the cascades; this one draws them again, in two phases.
			CHECK(comparison.GPU.GetStats().ShadowOcclusionCulled == (comparison.GPU.GetStats().CascadeCount > 0));
			if (scene.GetService<ISkinningPoses>())
			{
				if (name == "Posed skinned")
					CHECK(frame.Counts.SkinnedInstances == 3);
				scene.UnregisterService<ISkinningPoses>(poses);
			}
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(occludedScenes > 0);
	}

}

TEST_SUITE("GPU.SceneRenderer.GPUDriven")
{
	TEST_CASE("The GPU path draws what the CPU path draws: meshes, masks, mirrors, skins, shadows, transparency, glass and levels of detail")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!DeviceDrawsGPUDriven())
		{
			MESSAGE("skipped: no drawIndirectFirstInstance, the CPU path draws");
			return;
		}
		CompareScenes(gpu, IndirectDrawMode::Auto);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Casters of every kind hidden from the sun are left out of its cascades, and drawn by their second phase in the frame they show")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!DeviceDrawsGPUDriven())
			return;
		SceneTestAssets assets;
		for (const AssetHandle mesh : { BuiltinAssets::CubeMesh, BuiltinAssets::SphereMesh, BuiltinAssets::PlaneMesh, BuiltinAssets::QuadMesh,
			BuiltinAssets::ConeMesh, BuiltinAssets::TorusMesh, BuiltinAssets::DefaultMaterial })
			REQUIRE(assets.Manager->LoadAssetSync(mesh));
		TestSkinningPoses poses;
		Scene scene;
		// Plain, mirrored, alpha-masked and posed casters, all under a slab and a sun almost straight above it.
		SceneCamera camera = BuildLocalShadowed(scene, assets, poses);
		AddSun(scene, glm::normalize(glm::vec3(0.1f, -1.0f, 0.05f)), 3.0f);
		Entity slab = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f, 9.0f, 0.0f), "Slab");
		slab.GetComponent<TransformComponent>().Scale = glm::vec3(16.0f, 0.5f, 16.0f);
		slab.MarkModified<TransformComponent>();
		Comparison comparison(IndirectDrawMode::Auto);
		// The camera turns in every frame: every cascade is drawn in each.
		const auto frame = [&]()
		{
			camera.View = glm::rotate(glm::mat4(1.0f), 0.01f, glm::vec3(0.0f, 1.0f, 0.0f)) * camera.View;
			const PathFrame result = comparison.Check(scene, camera);
			CHECK(comparison.GPU.GetStats().CachedCascadeMask == 0u);
			return result;
		};
		frame();
		CHECK_FALSE(comparison.GPU.GetStats().ShadowOcclusionCulled); // No history yet
		frame();
		CHECK(comparison.GPU.GetStats().ShadowOcclusionCulled);
		const PathFrame hidden = frame();
		CHECK(comparison.GPU.GetStats().ShadowOcclusionCulled);
		// The twelve shapes, the screen and the arm, each in one cascade or more.
		CHECK(comparison.GPU.GetGPUStats().OccludedCasters >= 14);
		CHECK(hidden.Counts.ShadowCasters + 14 <= comparison.LastReference.ShadowCasters);

		slab.SetActive(false);
		frame();
		CHECK(comparison.GPU.GetStats().ShadowOcclusionCulled);
		CHECK(comparison.GPU.GetGPUStats().OccludedCasters == 0);
		CHECK(comparison.GPU.GetGPUStats().SecondPhaseShadowDraws >= 4); // A draw of each kind at least
		scene.UnregisterService<ISkinningPoses>(poses);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Entities created between frames are drawn in their first frame, also when the buffers grow")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!DeviceDrawsGPUDriven())
			return;
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		TestSkinningPoses poses;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.3f)), 3.0f);
		const AssetHandle material = LitMaterial(assets, glm::vec4(0.6f, 0.4f, 0.3f, 1.0f));
		for (uint32_t index = 0; index < 10; index++)
			AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(static_cast<float>(index) * 1.5f - 6.75f, 0.0f, 0.0f), "Cube");
		const SceneCamera camera = View(glm::vec3(0.0f, 40.0f, 30.0f), glm::vec3(0.0f, 0.0f, -10.0f));
		Comparison comparison(IndirectDrawMode::Auto);
		comparison.Check(scene, camera);
		const RenderSceneGPU* mirror = Renderer::GetRenderSceneGPUs().Find(RenderScene::Get(scene).GetId());
		REQUIRE(mirror);
		const uint64_t version = mirror->GetBufferVersion();

		// Five thousand more behind them (none touching another: coplanar faces would leave the winner to the draw order): the
		// instance and proxy buffers grow (by a GPU copy), the draw list too, and all are drawn now.
		for (uint32_t index = 0; index < 5000; index++)
		{
			AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(static_cast<float>(index % 100) * 1.2f - 60.0f, 0.0f,
				-2.0f - static_cast<float>(index / 100) * 1.2f), "New");
		}
		const PathFrame frame = comparison.Check(scene, camera);
		CHECK(mirror->GetBufferVersion() != version);
		CHECK(frame.Counts.Instances > 1000);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Entities a view excludes by their visibility bits are absent from its image, entity IDs, outline and shadows on both paths, and only there")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!DeviceDrawsGPUDriven())
			return;
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		const AssetHandle groundMaterial = LitMaterial(assets, glm::vec4(0.7f, 0.7f, 0.7f, 1.0f));
		const AssetHandle otherMaterial = LitMaterial(assets, glm::vec4(0.2f, 0.4f, 0.8f, 1.0f));
		const AssetHandle hiddenMaterial = LitMaterial(assets, glm::vec4(0.8f, 0.3f, 0.2f, 1.0f));
		MaterialProperties blended;
		blended.BaseColor = glm::vec4(0.9f, 0.8f, 0.2f, 0.45f);
		blended.AlphaMode = MaterialAlphaMode::Blend;
		const AssetHandle transparentMaterial = assets.AddMaterial(blended);
		MaterialProperties transmissive;
		transmissive.BaseColor = glm::vec4(0.8f, 0.95f, 0.9f, 1.0f);
		transmissive.Roughness = 0.2f;
		transmissive.Transmission = 1.0f;
		transmissive.Thickness = 0.5f;
		const AssetHandle glassMaterial = assets.AddMaterial(transmissive);
		const AssetHandle tube = assets.Add(CreateSkinnedTube({ .Joints = 3, .RingsPerJoint = 4, .Sides = 12, .JointLength = 0.5f, .Radius = 0.15f }), "Tube");
		TestSkinningPoses poses;
		// The scene, with or without what an editor view hides (made last, so that every other entity has the same handle in
		// both): an opaque crate, a transparent and a glass box, a posed skinned arm and a world-space label. A sun and a
		// shadowed point light both cast their shadows on the ground.
		struct Built
		{
			Entity Ground;
			Entity Other;
			std::vector<Entity> Hidden;
		};
		const auto build = [&](Scene& scene, bool withHidden)
		{
			Built built;
			AddNeutralPostProcess(scene);
			AddSun(scene, glm::normalize(glm::vec3(-0.5f, -1.0f, -0.3f)), 3.0f);
			Entity lamp = AddPointLight(scene, glm::vec3(3.0f, 2.5f, 1.5f), glm::vec3(1.0f, 0.8f, 0.6f), 60.0f, 12.0f);
			lamp.GetComponent<PointLightComponent>().CastShadows = true;
			built.Ground = AddMesh(scene, BuiltinAssets::CubeMesh, groundMaterial, glm::vec3(0.0f, -0.5f, 0.0f), "Ground");
			built.Ground.GetComponent<TransformComponent>().Scale = glm::vec3(20.0f, 1.0f, 20.0f);
			built.Other = AddMesh(scene, BuiltinAssets::CubeMesh, otherMaterial, glm::vec3(-2.0f, 0.5f, 0.0f), "Other");
			REQUIRE(scene.RegisterService<ISkinningPoses>(poses));
			if (!withHidden)
				return built;
			built.Hidden.push_back(AddMesh(scene, BuiltinAssets::CubeMesh, hiddenMaterial, glm::vec3(1.0f, 0.5f, 0.0f), "Hidden"));
			built.Hidden.push_back(AddMesh(scene, BuiltinAssets::CubeMesh, transparentMaterial, glm::vec3(0.0f, 0.5f, 1.5f), "HiddenTransparent"));
			built.Hidden.push_back(AddMesh(scene, BuiltinAssets::CubeMesh, glassMaterial, glm::vec3(-1.0f, 0.5f, 2.2f), "HiddenGlass"));
			Entity arm = AddMesh(scene, tube, hiddenMaterial, glm::vec3(2.2f, 0.15f, 1.6f), "HiddenArm");
			arm.AddComponent<SkinComponent>().Animator = arm.GetComponent<IDComponent>().ID;
			poses.Poses[arm.GetHandle()] = BentChain(3, 1);
			poses.Version++;
			built.Hidden.push_back(arm);
			Entity label = scene.CreateEntity("HiddenLabel");
			label.GetComponent<TransformComponent>().Translation = glm::vec3(-1.0f, 2.0f, 0.5f);
			TextComponent& text = label.AddComponent<TextComponent>();
			text.Text = "Hidden";
			text.ScreenSpace = false;
			text.FontSize = 0.6f;
			built.Hidden.push_back(label);
			return built;
		};
		Scene scene;
		const Built present = build(scene, true);
		Scene absentScene;
		const Built absent = build(absentScene, false);
		REQUIRE(absent.Other.GetHandle() == present.Other.GetHandle());
		const SceneCamera camera = View(glm::vec3(0.0f, 6.0f, 8.0f), glm::vec3(0.0f, 0.0f, 0.0f));
		RenderScene& renderScene = RenderScene::Get(scene);
		const auto countIDs = [](const ReadbackImage& ids, uint32_t wanted)
		{
			uint32_t count = 0;
			for (size_t offset = 0; offset + sizeof(uint32_t) <= ids.Pixels.size(); offset += sizeof(uint32_t))
			{
				uint32_t id = 0;
				std::memcpy(&id, ids.Pixels.data() + offset, sizeof(id));
				count += id == wanted ? 1u : 0u;
			}
			return count;
		};
		const uint32_t hiddenID = static_cast<uint32_t>(present.Hidden[0].GetHandle()) + 1;
		const uint32_t groundID = static_cast<uint32_t>(present.Ground.GetHandle()) + 1;
		// Frames until the point light's shadow has faded in (SceneRenderer::c_LocalShadowFadeSeconds) and every shadow view is
		// drawn, on both paths: a condition, with a cap.
		const auto settle = [&camera](Comparison& comparison, Scene& settled)
		{
			bool done = false;
			for (int frame = 0; frame < 240 && !done; frame++)
			{
				Comparison::Capture(comparison.CPU, settled, camera, comparison.DebugViews);
				Comparison::Capture(comparison.GPU, settled, camera, comparison.DebugViews);
				done = frame >= 2;
				for (const SceneRenderer* renderer : { &comparison.CPU, &comparison.GPU })
				{
					const SceneRendererStats& stats = renderer->GetStats();
					done = done && stats.LocalShadowLights == 1 && stats.LocalShadowFading == 0 && stats.LocalShadowFadingIn == 0 && stats.LocalShadowViewsPending == 0;
				}
			}
			REQUIRE(done);
		};
		// Selected in every view: the hidden crate and the other one (the absent scene: the other one).
		const std::vector<Entity> selection = { present.Hidden[0], present.Other };
		const std::vector<Entity> absentSelection = { absent.Other };

		Comparison view(IndirectDrawMode::Auto);
		view.DebugViews.SelectedEntities = selection;
		settle(view, scene);
		const PathFrame before = view.Check(scene, camera);
		const PathFrame cpuBefore = view.LastCPU;
		REQUIRE(countIDs(before.IDs, hiddenID) > 0);
		CHECK(view.GPU.GetStats().Texts == 1);
		Comparison absentView(IndirectDrawMode::Auto);
		absentView.DebugViews.SelectedEntities = absentSelection;
		settle(absentView, absentScene);
		const PathFrame absentFrame = absentView.Check(absentScene, camera);
		const DrawnCounts absentCounts = absentView.LastReference;
		REQUIRE(absentFrame.Color.Pixels != before.Color.Pixels);
		// The hidden things' shadows fall on the ground where nothing of theirs is drawn: the shadow checks below have teeth.
		uint32_t shadowedGround = 0;
		for (size_t pixel = 0; pixel * sizeof(uint32_t) < before.IDs.Pixels.size(); pixel++)
		{
			uint32_t beforeID = 0;
			uint32_t absentID = 0;
			std::memcpy(&beforeID, before.IDs.Pixels.data() + pixel * sizeof(uint32_t), sizeof(uint32_t));
			std::memcpy(&absentID, absentFrame.IDs.Pixels.data() + pixel * sizeof(uint32_t), sizeof(uint32_t));
			if (beforeID == groundID && absentID == groundID && std::memcmp(before.Color.Pixels.data() + pixel * 4, absentFrame.Color.Pixels.data() + pixel * 4, 4) != 0)
				shadowedGround++;
		}
		REQUIRE(shadowedGround > 20);
		// The game's view of the scene (it excludes nothing), beside the editor's.
		Comparison gameView(IndirectDrawMode::Auto);
		gameView.DebugViews.SelectedEntities = selection;
		settle(gameView, scene);
		const PathFrame gameBefore = gameView.Check(scene, camera);
		CHECK(gameBefore.Color.Pixels == before.Color.Pixels);

		// An editor view's exclusion that no entity has costs nothing and changes nothing: the cached shadows stay.
		REQUIRE(view.GPU.GetStats().LocalShadowViewsDrawn == 0);
		REQUIRE(view.GPU.GetStats().CachedCascadeMask != 0);
		const uint32_t cachedCascades = view.GPU.GetStats().CachedCascadeMask;
		view.DebugViews.ExcludeProxyBits = ProxyVisibilityBits::EditorHidden;
		PathFrame editor = view.Check(scene, camera);
		CHECK(editor.Color.Pixels == before.Color.Pixels);
		CHECK(view.GPU.GetStats().LocalShadowViewsDrawn == 0);
		CHECK(view.CPU.GetStats().LocalShadowViewsDrawn == 0);
		CHECK(view.GPU.GetStats().CachedCascadeMask == cachedCascades);

		// Hidden for editing, the editor's view leaves them out as if they were not there: the scene without them, their
		// shadows in the sun's cascades and the point light's views gone too, no entity ID, no outline, no text.
		for (const Entity& entity : present.Hidden)
			renderScene.SetVisibilityBits(entity.GetHandle(), ProxyVisibilityBits::EditorHidden);
		CHECK(renderScene.GetVisibilityBits(present.Hidden[0].GetHandle()) == ProxyVisibilityBits::EditorHidden);
		editor = view.Check(scene, camera);
		CHECK(countIDs(editor.IDs, hiddenID) == 0);
		CHECK(editor.Color.Pixels == absentFrame.Color.Pixels);
		CHECK(editor.IDs.Pixels == absentFrame.IDs.Pixels);
		CHECK(view.LastCPU.Color.Pixels == absentView.LastCPU.Color.Pixels);
		CHECK(view.LastReference.Instances == absentCounts.Instances);
		CHECK(view.LastReference.SkinnedInstances == absentCounts.SkinnedInstances);
		CHECK(view.LastReference.ShadowCasters == absentCounts.ShadowCasters);
		// (The point light's casters count only in frames that draw its views: the absent scene's are cached by now, the editor
		// view's were drawn again for the change. The image above holds their shadows.)
		CHECK(view.GPU.GetStats().ExcludedTexts == 1);
		CHECK(view.GPU.GetStats().Texts == 0);
		// The game's view of the same frame draws them as before, to the bit.
		const PathFrame game = gameView.Check(scene, camera);
		CHECK(game.Color.Pixels == gameBefore.Color.Pixels);
		CHECK(game.IDs.Pixels == gameBefore.IDs.Pixels);
		CHECK(countIDs(game.IDs, hiddenID) > 0);
		CHECK(gameView.GPU.GetStats().Texts == 1);
		CHECK(gameView.GPU.GetStats().ExcludedTexts == 0);

		// Shown again by their bits (a proxy change the cached shadows follow): the image comes back to the bit, on both paths.
		for (const Entity& entity : present.Hidden)
			renderScene.SetVisibilityBits(entity.GetHandle(), 0);
		CHECK(renderScene.GetVisibilityEntityCount() == 0);
		PathFrame shown = view.CheckShownAgain(scene, camera);
		CHECK(shown.Color.Pixels == before.Color.Pixels);
		CHECK(shown.IDs.Pixels == before.IDs.Pixels);
		CHECK(view.ShownCPU.Color.Pixels == cpuBefore.Color.Pixels);
		CHECK(view.ShownCPU.IDs.Pixels == cpuBefore.IDs.Pixels);
		CHECK(view.LastCPU.Color.Pixels == cpuBefore.Color.Pixels);
		// Hidden again, then the view stops excluding (a change of what the shadow caches hold): back to the bit as well.
		for (const Entity& entity : present.Hidden)
			renderScene.SetVisibilityBits(entity.GetHandle(), ProxyVisibilityBits::EditorHidden);
		editor = view.Check(scene, camera);
		CHECK(editor.Color.Pixels == absentFrame.Color.Pixels);
		view.DebugViews.ExcludeProxyBits = 0;
		shown = view.CheckShownAgain(scene, camera);
		CHECK(shown.Color.Pixels == before.Color.Pixels);
		CHECK(shown.IDs.Pixels == before.IDs.Pixels);
		CHECK(view.ShownCPU.Color.Pixels == cpuBefore.Color.Pixels);
		CHECK(view.LastCPU.Color.Pixels == cpuBefore.Color.Pixels);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A local view in one view leaves the others unchanged to the bit, and bits follow proxies made later")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!DeviceDrawsGPUDriven())
			return;
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		const AssetHandle material = LitMaterial(assets, glm::vec4(0.6f, 0.5f, 0.4f, 1.0f));
		Scene scene;
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.3f)), 3.0f);
		std::vector<Entity> crates;
		for (int index = 0; index < 5; index++)
			crates.push_back(AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(static_cast<float>(index) * 1.5f - 3.0f, 0.5f, 0.0f), "Crate"));
		const SceneCamera camera = View(glm::vec3(0.0f, 5.0f, 7.0f), glm::vec3(0.0f));
		// Two panes of the Scene view, each hiding what is hidden for editing.
		Comparison first(IndirectDrawMode::Auto);
		Comparison second(IndirectDrawMode::Auto);
		first.DebugViews.ExcludeProxyBits = ProxyVisibilityBits::EditorHidden;
		second.DebugViews.ExcludeProxyBits = ProxyVisibilityBits::EditorHidden;
		const PathFrame firstBefore = first.Check(scene, camera);
		const PathFrame secondBefore = second.Check(scene, camera);
		CHECK(firstBefore.Color.Pixels == secondBefore.Color.Pixels);

		// The second pane isolates the middle crate: only it is marked, and the pane requires the mark.
		RenderScene& renderScene = RenderScene::Get(scene);
		renderScene.SetVisibilityBits(crates[2].GetHandle(), ProxyVisibilityBits::InLocalView(1));
		second.DebugViews.RequireProxyBits = ProxyVisibilityBits::InLocalView(1);
		const PathFrame firstAfter = first.Check(scene, camera);
		const PathFrame secondAfter = second.Check(scene, camera);
		CHECK(firstAfter.Color.Pixels == firstBefore.Color.Pixels);
		CHECK(firstAfter.IDs.Pixels == firstBefore.IDs.Pixels);
		CHECK(secondAfter.Color.Pixels != secondBefore.Color.Pixels);
		CHECK(secondAfter.Counts.Instances == 1);

		// A proxy made while the second pane leaves it out (no mark) is never seen by that pane, so only the GPU path's second
		// phases (CullSecondPhase, CullShadowSecondPhase) can draw it: this arms their exclusion.
		Entity late = scene.CreateEntity("Late");
		late.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.5f, 2.0f);
		late.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		CHECK(second.Check(scene, camera).Counts.Instances == 1);
		CHECK(first.CheckShownAgain(scene, camera).Counts.Instances == 6);
		// An entity's bits reach a proxy made after them (its mesh renderer added later).
		Entity marked = scene.CreateEntity("Marked");
		marked.GetComponent<TransformComponent>().Translation = glm::vec3(1.5f, 0.5f, 2.0f);
		renderScene.SetVisibilityBits(marked.GetHandle(), ProxyVisibilityBits::InLocalView(1));
		marked.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		CHECK(second.CheckShownAgain(scene, camera).Counts.Instances == 2);
		CHECK(first.CheckShownAgain(scene, camera).Counts.Instances == 7);
		std::string error;
		CHECK_MESSAGE(renderScene.Validate(&error), error);
		// Cleared while the pane still requires its mark: nothing has it, so the pane draws nothing; leaving the local view
		// draws everything again.
		renderScene.ClearVisibilityBits();
		CHECK(renderScene.GetVisibilityEntityCount() == 0);
		CHECK(second.Check(scene, camera).Counts.Instances == 0);
		second.DebugViews.RequireProxyBits = 0;
		CHECK(second.CheckShownAgain(scene, camera).Counts.Instances == 7);
		CHECK(first.Check(scene, camera).Counts.Instances == 7);
		CHECK_MESSAGE(renderScene.Validate(&error), error);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Mesh renderers below half a pixel are left out by both paths; MinProjectedPixels 0 draws them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!DeviceDrawsGPUDriven())
			return;
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		Scene scene;
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.3f)), 3.0f, false);
		// A field of small cubes reaching far: the far ones are far below a pixel.
		for (uint32_t index = 0; index < 4000; index++)
		{
			Entity cube = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(static_cast<float>(index % 40) - 20.0f, 0.0f,
				-static_cast<float>(index / 40) * 4.0f), "Grain");
			cube.GetComponent<TransformComponent>().Scale = glm::vec3(0.1f);
		}
		const SceneCamera camera = View(glm::vec3(0.0f, 2.0f, 2.0f), glm::vec3(0.0f, 0.0f, -50.0f));
		Comparison comparison(IndirectDrawMode::Auto);
		const PathFrame culled = comparison.Check(scene, camera);
		REQUIRE(comparison.GPU.GetGPUStats().HasCounters);
		const uint32_t sizeCulled = comparison.GPU.GetGPUStats().SizeCulledProxies;
		CHECK(sizeCulled > 0);
		CHECK(comparison.CPU.GetStats().SizeCulledProxies == sizeCulled);

		SceneRendererSpecification everything = Comparison::Specification(GPUDrivenMode::Auto, IndirectDrawMode::Auto, 1.0f);
		everything.Quality.MinProjectedPixels = 0.0f;
		SceneRenderer all(everything);
		all.SetViewportSize(c_Size, c_Size);
		const PathFrame allFrame = Comparison::Capture(all, scene, camera);
		CHECK(allFrame.Counts.Instances == culled.Counts.Instances + sizeCulled);
		CHECK(all.GetGPUStats().SizeCulledProxies == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The wireframe view draws the same edges on both paths: meshes, masks, mirrors, skins, transparency and levels of detail")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!DeviceDrawsGPUDriven())
			return;
		if (!Renderer::GetGraphicsDevice().GetInfo().SupportsWireframe)
		{
			MESSAGE("skipped: no non-solid fill mode, the wireframe view draws nothing");
			return;
		}
		for (const TestScene& testScene : c_Scenes)
		{
			const std::string name = testScene.Name;
			if (name != "Many meshes" && name != "Alpha-masked" && name != "Mirrored" && name != "Posed skinned" && name != "Transparent" && name != "LODs")
				continue;
			CAPTURE(name);
			SceneTestAssets assets;
			for (const AssetHandle mesh : { BuiltinAssets::CubeMesh, BuiltinAssets::SphereMesh, BuiltinAssets::PlaneMesh, BuiltinAssets::QuadMesh,
				BuiltinAssets::CylinderMesh, BuiltinAssets::ConeMesh, BuiltinAssets::TorusMesh, BuiltinAssets::CapsuleMesh, BuiltinAssets::DefaultMaterial })
				REQUIRE(assets.Manager->LoadAssetSync(mesh));
			TestSkinningPoses poses;
			Scene scene;
			const SceneCamera camera = testScene.Build(scene, assets, poses);
			Comparison comparison(IndirectDrawMode::Auto, testScene.LODErrorPixels);
			// The image without the view, then with it: the lines are the view's alone, drawn alike by both paths.
			const PathFrame lit = comparison.Check(scene, camera);
			CHECK(CountColor(lit.Color, c_WireColor) == 0);
			const auto litCommands = comparison.CPU.GetStats().DrawCommands;
			comparison.DebugViews = DebugViewOptions(true, false);
			const PathFrame wired = comparison.Check(scene, camera);
			const uint32_t lines = CountColor(wired.Color, c_WireColor);
			CHECK(lines > 200);
			// Only the output's color changes: what the frame drew, its IDs and its counts are those of a frame without the view.
			CHECK(CountDifferentIDs(lit.IDs, wired.IDs) == 0);
			CHECK(wired.Counts.Instances == lit.Counts.Instances);
			CHECK(comparison.CPU.GetStats().DrawCommands == litCommands);
			// Edges lie on what was drawn: most line pixels have a surface (an entity ID), the rest along silhouettes. Blended
			// surfaces write no entity IDs, so the transparent scene's edges over the background have none.
			// Mirrored instances keep their winding: their front faces' edges show on them (with the wrong winding only back faces'
			// edges would be drawn, hidden behind their own front faces).
			uint32_t onSurfaces = 0;
			uint32_t onMirrored = 0;
			for (size_t offset = 0; offset + 4 <= wired.Color.Pixels.size(); offset += 4)
			{
				const bool line = wired.Color.Pixels[offset] == c_WireColor.r && wired.Color.Pixels[offset + 1] == c_WireColor.g
					&& wired.Color.Pixels[offset + 2] == c_WireColor.b;
				uint32_t id = 0;
				std::memcpy(&id, wired.IDs.Pixels.data() + offset, sizeof(id));
				if (!line || id == 0)
					continue;
				onSurfaces++;
				const entt::entity handle = static_cast<entt::entity>(id - 1);
				if (scene.GetRegistry().valid(handle) && scene.GetRegistry().all_of<TransformComponent>(handle))
				{
					const glm::vec3 scale = scene.GetRegistry().get<TransformComponent>(handle).Scale;
					onMirrored += scale.x * scale.y * scale.z < 0.0f ? 1u : 0u;
				}
			}
			if (name != "Transparent")
				CHECK(onSurfaces * 10 >= lines * 6);
			if (name == "Mirrored")
				CHECK(onMirrored > 100);
			if (scene.GetService<ISkinningPoses>())
				scene.UnregisterService<ISkinningPoses>(poses);
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The culled view boxes what both paths leave out by size and, on the GPU-driven path, what occlusion culling hides")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!DeviceDrawsGPUDriven())
			return;
		SceneTestAssets assets;
		for (const AssetHandle mesh : { BuiltinAssets::CubeMesh, BuiltinAssets::SphereMesh, BuiltinAssets::TorusMesh, BuiltinAssets::DefaultMaterial })
			REQUIRE(assets.Manager->LoadAssetSync(mesh));

		SUBCASE("Below their smallest size: the same boxes on both paths")
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.3f)), 3.0f, false);
			for (uint32_t index = 0; index < 4000; index++)
			{
				Entity cube = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(static_cast<float>(index % 40) - 20.0f, 0.0f,
					-static_cast<float>(index / 40) * 4.0f), "Grain");
				cube.GetComponent<TransformComponent>().Scale = glm::vec3(0.1f);
			}
			const SceneCamera camera = View(glm::vec3(0.0f, 2.0f, 2.0f), glm::vec3(0.0f, 0.0f, -50.0f));
			Comparison comparison(IndirectDrawMode::Auto);
			const PathFrame lit = comparison.Check(scene, camera);
			CHECK(CountColor(lit.Color, c_SizeCulledColor) == 0);
			comparison.DebugViews = DebugViewOptions(false, true);
			const PathFrame boxed = comparison.Check(scene, camera);
			REQUIRE(comparison.GPU.GetGPUStats().HasCounters);
			CHECK(comparison.CPU.GetStats().SizeCulledProxies > 0);
			CHECK(comparison.GPU.GetGPUStats().OccludedProxies == 0);
			// Each box grown to six pixels across its diagonal: the far grains' boxes cover a good part of the image's far half.
			CHECK(CountColor(boxed.Color, c_SizeCulledColor) > 300);
			CHECK(CountColor(boxed.Color, c_OccludedColor) == 0);
			CHECK(CountDifferentIDs(lit.IDs, boxed.IDs) == 0);
			// Without the view the next frames show no box.
			comparison.DebugViews = SceneRenderOptions();
			CHECK(CountColor(comparison.Check(scene, camera).Color, c_SizeCulledColor) == 0);
		}

		SUBCASE("Behind a wall: the GPU-driven path boxes what its occlusion culling left out, the CPU path draws it")
		{
			TestSkinningPoses poses;
			Scene scene;
			const SceneCamera camera = BuildOccluded(scene, assets, poses);
			Comparison comparison(IndirectDrawMode::Auto);
			const SceneRenderOptions views = DebugViewOptions(false, true);
			// The first frames find what the wall hides; the third leaves it out (as CompareScenes' third frame).
			PathFrame frame;
			for (uint32_t index = 0; index < 3; index++)
				frame = Comparison::Capture(comparison.GPU, scene, camera, views);
			REQUIRE(comparison.GPU.GetGPUStats().HasCounters);
			REQUIRE(comparison.GPU.GetGPUStats().OccludedProxies > 0);
			CHECK(CountColor(frame.Color, c_OccludedColor) > 100);
			const PathFrame reference = Comparison::Capture(comparison.CPU, scene, camera, views);
			CHECK(CountColor(reference.Color, c_OccludedColor) == 0);
			// Over everything: the boxes show where the wall is (the shapes behind it have no pixel of their own).
			const ReadbackImage& ids = frame.IDs;
			uint32_t overWall = 0;
			const uint32_t wall = static_cast<uint32_t>(scene.FindEntityByName("Wall").GetHandle()) + 1;
			for (size_t offset = 0; offset + 4 <= frame.Color.Pixels.size(); offset += 4)
			{
				uint32_t id = 0;
				std::memcpy(&id, ids.Pixels.data() + offset, sizeof(id));
				overWall += id == wall && frame.Color.Pixels[offset] == c_OccludedColor.r && frame.Color.Pixels[offset + 1] == c_OccludedColor.g
					&& frame.Color.Pixels[offset + 2] == c_OccludedColor.b ? 1u : 0u;
			}
			CHECK(overWall > 100);
			// Switched off, the next frame of the GPU path has no box.
			CHECK(CountColor(Comparison::Capture(comparison.GPU, scene, camera).Color, c_OccludedColor) == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A scene without mesh renderers records no culling, its lights still counted; its first mesh renderer is drawn in its first frame")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!DeviceDrawsGPUDriven())
			return;
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		const AssetHandle material = LitMaterial(assets, glm::vec4(0.6f, 0.4f, 0.3f, 1.0f));
		const SceneCamera camera = View(glm::vec3(0.0f, 6.0f, 9.0f), glm::vec3(0.0f));
		// A sun with shadows and three shadowed point lights in view: the GPU culls the point lights (its counters say what it
		// found), and their 18 shadow views are more than one batch culls (c_CullMaxLocalShadowViews).
		constexpr uint32_t c_Lamps = 3;
		static_assert(c_Lamps * RenderData::c_LocalShadowFaces > RenderData::c_CullMaxLocalShadowViews);
		const auto addLights = [](Scene& scene)
		{
			AddNeutralPostProcess(scene);
			AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.3f)), 3.0f);
			for (uint32_t index = 0; index < c_Lamps; index++)
			{
				Entity lamp = AddPointLight(scene, glm::vec3(static_cast<float>(index) * 2.0f - 2.0f, 1.5f, 1.0f), glm::vec3(1.0f, 0.8f, 0.6f), 5.0f, 10.0f);
				lamp.GetComponent<PointLightComponent>().CastShadows = true;
			}
		};
		Scene meshes;
		addLights(meshes);
		for (uint32_t index = 0; index < 6; index++)
			AddMesh(meshes, BuiltinAssets::CubeMesh, material, glm::vec3(static_cast<float>(index) * 1.5f - 3.75f, 0.0f, 0.0f), "Cube");
		// Lights and entities without mesh renderers, as the editor's scenes of nested entities.
		Scene empty;
		addLights(empty);
		for (uint32_t index = 0; index < 100; index++)
			empty.CreateEntity("Empty");

		// Every shadow view of every lamp drawn every frame.
		Comparison comparison(IndirectDrawMode::Auto, 1.0f, 0, true);
		const PathFrame first = comparison.Check(meshes, camera);
		CHECK(comparison.GPU.GetStats().GPUCulled);
		CHECK(first.Counts.Instances > 0);
		CHECK(first.Counts.ShadowCasters > 0);
		CHECK(first.Counts.LocalShadowCasters > 0);

		// More frames than the visibility feedback takes to come back: the scene has no proxy, so none culls (and none gives
		// feedback), yet every frame's counters arrive, of that frame (none of the meshes drawn before, and the point lights
		// counted once each, as the CPU path counts them), and the lamps' shadow views are drawn (empty) as the CPU path's.
		for (uint32_t frame = 0; frame < 6; frame++)
		{
			CAPTURE(frame);
			const PathFrame lights = comparison.Check(empty, camera);
			CHECK(comparison.GPU.GetStats().GPUDriven);
			CHECK_FALSE(comparison.GPU.GetStats().GPUCulled);
			CHECK_FALSE(comparison.GPU.GetStats().FeedbackRequests);
			CHECK(comparison.GPU.GetStats().LocalShadowViewsDrawn == c_Lamps * RenderData::c_LocalShadowFaces);
			CHECK(lights.Counts.Instances == 0);
			CHECK(lights.Counts.ShadowCasters == 0);
			CHECK(lights.Counts.LocalShadowCasters == 0);
			const LightCounts gpuLights = GetLightCounts(comparison.GPU);
			const LightCounts cpuLights = GetLightCounts(comparison.CPU);
			CHECK(gpuLights.Lights == 1 + c_Lamps);
			CHECK(gpuLights.Lights == cpuLights.Lights);
			CHECK(gpuLights.CulledLights == cpuLights.CulledLights);
		}

		// The scene's first mesh renderer: culled, and drawn (and casting) in its first frame, as the CPU path draws it.
		AddMesh(empty, BuiltinAssets::CubeMesh, material, glm::vec3(0.0f), "First");
		const PathFrame drawn = comparison.Check(empty, camera);
		CHECK(comparison.GPU.GetStats().GPUCulled);
		CHECK(drawn.Counts.Instances == 1);
		CHECK(drawn.Counts.ShadowCasters > 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A frame of a scene without mesh renderers starts no job to find the sun's shadow casters")
	{
		// Such frames walk the view on the CPU, whose search for the cascades' casters queried the empty spatial index in a
		// job per cascade: in the editor's scenes of nested entities that was more than half of Render.Extract.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		REQUIRE_FALSE(JobSystem::IsInitialized());
		Scene empty;
		AddNeutralPostProcess(empty);
		AddSun(empty, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.3f)), 3.0f);
		for (uint32_t index = 0; index < 100; index++)
			empty.CreateEntity("Empty");
		const SceneCamera camera = View(glm::vec3(0.0f, 6.0f, 9.0f), glm::vec3(0.0f));
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			SceneRendererSpecification specification;
			specification.GPUDriven = mode;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			// The first frames make what the renderer keeps, before jobs are counted.
			for (int frame = 0; frame < 4; frame++)
			{
				REQUIRE(renderer.Render(empty, camera));
				gpu.GetDevice().WaitForIdle();
			}

			// One worker, held busy until the frames are rendered: a job they submit stays queued, where the pool counts it.
			std::atomic<bool> release = false;
			std::atomic<bool> holding = false;
			struct JobSystemScope
			{
				std::atomic<bool>& Release;
				explicit JobSystemScope(std::atomic<bool>& release)
					: Release(release)
				{
					JobSystemSpecification jobs;
					jobs.WorkerThreadCount = 1;
					jobs.IOThreadCount = 1;
					jobs.BackgroundThreadCount = 1;
					JobSystem::Init(jobs);
				}
				~JobSystemScope()
				{
					Release = true;
					JobSystem::Shutdown();
				}
			} jobSystem(release);
			JobSystem::Submit([&release, &holding]()
			{
				holding = true;
				while (!release)
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
			});
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			while (!holding && std::chrono::steady_clock::now() < deadline)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			REQUIRE(holding);
			const uint64_t queued = JobSystem::GetStats().Workers.QueuedJobs;
			for (int frame = 0; frame < 3; frame++)
			{
				REQUIRE(renderer.Render(empty, camera));
				CHECK_FALSE(renderer.GetStats().GPUCulled);
			}
			CHECK(JobSystem::GetStats().Workers.QueuedJobs == queued);
			release = true;
		}
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

TEST_SUITE("GPU.SceneRenderer.GPUDrivenFallback")
{
	TEST_CASE("A renderer whose GPU-driven path cannot be set up draws through the CPU path and keeps none of the path's resources")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!DeviceDrawsGPUDriven())
			return;
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		Scene scene;
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.3f)), 3.0f);
		const AssetHandle material = LitMaterial(assets, glm::vec4(0.6f, 0.4f, 0.3f, 1.0f));
		for (uint32_t index = 0; index < 6; index++)
			AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(static_cast<float>(index) * 1.5f - 3.75f, 0.0f, 0.0f), "Cube");
		const SceneCamera camera = View(glm::vec3(0.0f, 6.0f, 9.0f), glm::vec3(0.0f));
		SceneRenderer reference(Comparison::Specification(GPUDrivenMode::Off, IndirectDrawMode::Auto, 1.0f));
		reference.SetViewportSize(c_Size, c_Size);
		const PathFrame expected = Comparison::Capture(reference, scene, camera);

		// One of the path's shaders missing at a time: the culling's, its feedback's, or the cascades' depth pyramid's. The
		// view's depth pyramid (sized with the viewport) is the path's too, and must not be made either.
		ShaderLibrary& shaders = Renderer::GetShaderLibrary();
		for (const std::string shader : { "Scene/Cull.comp", "Scene/CullFeedback.comp", "Scene/HZBBuildArray.comp" })
		{
			CAPTURE(shader);
			shaders.SetUnavailable(shader, true);
			SceneRenderer renderer(Comparison::Specification(GPUDrivenMode::Auto, IndirectDrawMode::Auto, 1.0f));
			shaders.SetUnavailable(shader, false);
			CHECK_FALSE(renderer.IsGPUDriven());
			renderer.SetViewportSize(c_Size, c_Size);
			const PathFrame frame = Comparison::Capture(renderer, scene, camera);
			CHECK_FALSE(frame.GPUDriven);
			CHECK(renderer.GetDepthPyramid() == nullptr);
			CHECK(MaxDifference(expected.Color, frame.Color) == 0);
			CHECK(CountDifferentIDs(expected.IDs, frame.IDs) == 0);
			// A resize builds the render targets again, still without the pyramid.
			renderer.SetViewportSize(c_Size / 2, c_Size);
			RenderToImage(renderer, scene, camera);
			CHECK(renderer.GetStats().Rendered);
			CHECK(renderer.GetDepthPyramid() == nullptr);
		}
		// The library hands the shaders out again.
		CHECK(shaders.Get("Scene/Cull.comp") != nullptr);
		SceneRenderer restored(Comparison::Specification(GPUDrivenMode::Auto, IndirectDrawMode::Auto, 1.0f));
		CHECK(restored.IsGPUDriven());
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

TEST_SUITE("GPU.SceneRenderer.IndirectFallback")
{
	TEST_CASE("Draws without a GPU-written count, and one draw per slot, draw what the CPU path draws")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!DeviceDrawsGPUDriven())
			return;
		for (const IndirectDrawMode mode : { IndirectDrawMode::NoCount, IndirectDrawMode::PerDraw })
		{
			CAPTURE(static_cast<int>(mode));
			CompareScenes(gpu, mode);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Frames that draw more local shadow views than a batch cull them a batch at a time, drawing what the CPU path draws")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!DeviceDrawsGPUDriven())
			return;
		for (const IndirectDrawMode mode : { IndirectDrawMode::Auto, IndirectDrawMode::NoCount, IndirectDrawMode::PerDraw })
		{
			CAPTURE(static_cast<int>(mode));
			SceneTestAssets assets;
			for (const AssetHandle mesh : { BuiltinAssets::CubeMesh, BuiltinAssets::SphereMesh, BuiltinAssets::PlaneMesh, BuiltinAssets::QuadMesh,
				BuiltinAssets::TorusMesh, BuiltinAssets::ConeMesh, BuiltinAssets::DefaultMaterial })
				REQUIRE(assets.Manager->LoadAssetSync(mesh));
			TestSkinningPoses poses;
			Scene scene;
			const SceneCamera camera = BuildLocalShadowed(scene, assets, poses);
			// Two more point lights: 20 views, two batches.
			for (const glm::vec3& position : { glm::vec3(-2.5f, 1.8f, -1.0f), glm::vec3(2.5f, 1.8f, 1.5f) })
				AddPointLight(scene, position, glm::vec3(1.0f), 20.0f, 6.0f).GetComponent<PointLightComponent>().CastShadows = true;
			Entity mover = scene.CreateEntity("Mover");
			mover.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
			Comparison comparison(mode, 1.0f, 0, true);
			for (uint32_t frame = 0; frame < 3; frame++)
			{
				CAPTURE(frame);
				mover.GetComponent<TransformComponent>().Translation = glm::vec3(-1.0f + static_cast<float>(frame) * 0.4f, 1.0f, 0.5f);
				mover.MarkModified<TransformComponent>();
				const PathFrame drawn = comparison.Check(scene, camera);
				CHECK(comparison.GPU.GetStats().LocalShadowViewsDrawn == 20);
				CHECK(drawn.Counts.LocalShadowCasters > 0);
			}
			// The second and third frames took their requests from the feedback, which every batch's casters reached.
			CHECK(comparison.GPU.GetStats().FeedbackRequests);
			scene.UnregisterService<ISkinningPoses>(poses);
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Buckets with more draws than one indirect call may issue are drawn by several calls, also where the GPU writes the counts")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!DeviceDrawsGPUDriven())
			return;
		// Every scene, with Auto (a GPU-written count where the device has one: its buckets' slots exceed one draw, so the
		// frame draws without it) and NoCount, split into calls of one and of two draws.
		for (const IndirectDrawMode mode : { IndirectDrawMode::Auto, IndirectDrawMode::NoCount })
		{
			for (const uint32_t maxDraws : { 1u, 2u })
			{
				CAPTURE(static_cast<int>(mode));
				CAPTURE(maxDraws);
				CompareScenes(gpu, mode, maxDraws);
			}
		}

		// Six meshes in one bucket: one draw per call issues what a draw per slot issues, two per call fewer, one call fewest.
		SceneTestAssets assets;
		const std::vector<AssetHandle> meshes = { BuiltinAssets::CubeMesh, BuiltinAssets::SphereMesh, BuiltinAssets::CylinderMesh, BuiltinAssets::ConeMesh,
			BuiltinAssets::TorusMesh, BuiltinAssets::CapsuleMesh };
		for (const AssetHandle mesh : meshes)
			REQUIRE(assets.Manager->LoadAssetSync(mesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		Scene scene;
		AddNeutralPostProcess(scene);
		const AssetHandle material = LitMaterial(assets, glm::vec4(0.6f, 0.4f, 0.3f, 1.0f));
		for (size_t index = 0; index < meshes.size(); index++)
			AddMesh(scene, meshes[index], material, glm::vec3(static_cast<float>(index) * 1.5f - 3.75f, 0.0f, 0.0f), "Shape");
		const SceneCamera camera = View(glm::vec3(0.0f, 4.0f, 9.0f), glm::vec3(0.0f));
		const auto drawCommands = [&](IndirectDrawMode mode, uint32_t maxDraws)
		{
			SceneRenderer renderer(Comparison::Specification(GPUDrivenMode::Auto, mode, 1.0f, maxDraws));
			renderer.SetViewportSize(c_Size, c_Size);
			RenderToImage(renderer, scene, camera);
			REQUIRE(renderer.GetStats().GPUDriven);
			return renderer.GetStats().DrawCommands;
		};
		const uint32_t perDraw = drawCommands(IndirectDrawMode::PerDraw, 0);
		CHECK(drawCommands(IndirectDrawMode::NoCount, 1) == perDraw);
		CHECK(drawCommands(IndirectDrawMode::Auto, 1) == perDraw);
		if (Renderer::GetGraphicsDevice().GetInfo().SupportsMultiDrawIndirect)
		{
			const uint32_t pairs = drawCommands(IndirectDrawMode::NoCount, 2);
			CHECK(pairs < perDraw);
			CHECK(drawCommands(IndirectDrawMode::NoCount, 0) < pairs);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

TEST_SUITE("GPU.Renderer.LODSelection")
{
	TEST_CASE("The GPU chooses the CPU's level of detail for 10,000 fractions")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		nvrhi::IDevice* device = gpu.GetNvrhiDevice();
		constexpr uint32_t c_Count = 10'000;
		constexpr uint32_t c_MaxLevels = 32;
		std::mt19937 random(5);
		// Fractions from 2^-24 to 4 (no denormals, which GPUs may flush), with every exact doubling onto the threshold among them.
		std::uniform_real_distribution<float> exponent(-24.0f, 2.0f);
		std::vector<float> fractions(c_Count);
		for (uint32_t index = 0; index < c_Count; index++)
			fractions[index] = index % 100 == 0 ? std::ldexp(0.5f, -static_cast<int>(index / 100 % 20)) : std::exp2(exponent(random));
		// Levels' relative errors growing from 2^-12 to about 1 (a level per entry; entry 0, full detail, is not read).
		std::vector<float> errors(c_MaxLevels, 0.0f);
		for (uint32_t level = 1; level < c_MaxLevels; level++)
			errors[level] = std::exp2(-12.0f + 12.0f * static_cast<float>(level) / c_MaxLevels) * (1.0f + 0.01f * static_cast<float>(random() % 7));
		std::sort(errors.begin() + 1, errors.end());

		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::Compute;
		layoutDesc.bindings = { nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0), nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0), nvrhi::BindingLayoutItem::PushConstants(0, 4 * sizeof(uint32_t)) };
		const nvrhi::BindingLayoutHandle layout = device->createBindingLayout(layoutDesc);
		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.CS = Renderer::GetShaderLibrary().Get("Debug/LODSelection.comp");
		pipelineDesc.bindingLayouts = { layout };
		const nvrhi::ComputePipelineHandle pipeline = device->createComputePipeline(pipelineDesc);
		REQUIRE(pipeline);
		const nvrhi::BufferHandle input = device->createBuffer(nvrhi::BufferDesc().setByteSize(c_Count * sizeof(float)).setStructStride(sizeof(float))
			.setInitialState(nvrhi::ResourceStates::ShaderResource).setKeepInitialState(true).setDebugName("LODFractions"));
		const nvrhi::BufferHandle errorBuffer = device->createBuffer(nvrhi::BufferDesc().setByteSize(c_MaxLevels * sizeof(float)).setStructStride(sizeof(float))
			.setInitialState(nvrhi::ResourceStates::ShaderResource).setKeepInitialState(true).setDebugName("LODErrors"));
		const nvrhi::BufferHandle output = device->createBuffer(nvrhi::BufferDesc().setByteSize(c_Count * sizeof(uint32_t)).setStructStride(sizeof(uint32_t))
			.setCanHaveUAVs(true).setInitialState(nvrhi::ResourceStates::UnorderedAccess).setKeepInitialState(true).setDebugName("LODLevels"));
		REQUIRE(input);
		REQUIRE(errorBuffer);
		REQUIRE(output);
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings = { nvrhi::BindingSetItem::StructuredBuffer_SRV(0, input), nvrhi::BindingSetItem::StructuredBuffer_SRV(1, errorBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(0, output), nvrhi::BindingSetItem::PushConstants(0, 4 * sizeof(uint32_t)) };
		const nvrhi::BindingSetHandle set = device->createBindingSet(setDesc, layout);
		REQUIRE(set);

		const auto run = [&](uint32_t mode, float threshold, uint32_t lodCount)
		{
			nvrhi::CommandListHandle commandList = device->createCommandList();
			commandList->open();
			commandList->writeBuffer(input, fractions.data(), fractions.size() * sizeof(float));
			commandList->writeBuffer(errorBuffer, errors.data(), errors.size() * sizeof(float));
			nvrhi::ComputeState state;
			state.pipeline = pipeline;
			state.bindings = { set };
			commandList->setComputeState(state);
			struct Parameters
			{
				uint32_t Count;
				float Threshold;
				uint32_t LODCount;
				uint32_t Mode;
			} parameters { c_Count, threshold, lodCount, mode };
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->dispatch((c_Count + 63) / 64);
			commandList->close();
			REQUIRE(gpu.ExecuteAndWait(commandList));
			const std::vector<uint8_t> bytes = ReadBufferRange(gpu, output, 0, c_Count * sizeof(uint32_t));
			std::vector<uint32_t> levels(c_Count);
			std::memcpy(levels.data(), bytes.data(), bytes.size());
			return levels;
		};

		// Halving the fraction, for levels without errors.
		const float thresholds[] = { 0.5f, 0.3f, 2.0f };
		const uint32_t lodCounts[] = { 1, 2, 4, 8, 32 };
		uint32_t compared = 0;
		for (const float threshold : thresholds)
		{
			for (const uint32_t lodCount : lodCounts)
			{
				CAPTURE(threshold);
				CAPTURE(lodCount);
				const std::vector<uint32_t> levels = run(0, threshold, lodCount);
				for (uint32_t index = 0; index < c_Count; index++)
				{
					CAPTURE(fractions[index]);
					REQUIRE(levels[index] == LODSelection::SelectLOD(fractions[index], threshold, lodCount));
					compared++;
				}
			}
		}
		CHECK(compared == c_Count * std::size(thresholds) * std::size(lodCounts));

		// By the levels' errors: thresholds of 0.5, 1 and 4 pixels at 1080 and 720 pixels high, with fractions whose products with
		// a level's error lie on or next to a threshold among them.
		for (uint32_t index = 0; index < c_Count; index += 97)
			fractions[index] = std::ldexp(1.0f, -static_cast<int>(index % 13)) * LODSelection::GetErrorThreshold(1.0f, 1080.0f) / errors[1 + index % (c_MaxLevels - 1)];
		uint32_t usedLevels = 0;
		compared = 0;
		for (const float viewportHeight : { 1080.0f, 720.0f })
		{
			for (const float pixels : { 0.5f, 1.0f, 4.0f })
			{
				const float errorThreshold = LODSelection::GetErrorThreshold(pixels, viewportHeight);
				for (const uint32_t lodCount : lodCounts)
				{
					CAPTURE(errorThreshold);
					CAPTURE(lodCount);
					const std::vector<uint32_t> levels = run(1, errorThreshold, lodCount);
					for (uint32_t index = 0; index < c_Count; index++)
					{
						CAPTURE(fractions[index]);
						const uint32_t expected = LODSelection::SelectLODByError(fractions[index], std::span<const float>(errors.data(), lodCount), errorThreshold);
						REQUIRE(levels[index] == expected);
						usedLevels |= 1u << expected;
						compared++;
					}
				}
			}
		}
		CHECK(compared == c_Count * 6 * std::size(lodCounts));
		// The fractions reach every level, full detail included.
		CHECK(std::popcount(usedLevels) == static_cast<int>(c_MaxLevels));
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

namespace
{

	// A frame's color and entity IDs.
	struct FadeFrame
	{
		ReadbackImage Color;
		ReadbackImage IDs;
		DrawnCounts Counts;
	};

	FadeFrame RenderFadeFrame(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera)
	{
		FadeFrame frame;
		SceneRenderOptions options;
		options.PreExposure = 1.0f; // Renderers compared with each other's images
		options.AdaptationSeconds = 1.0f / 60.0f; // Their cascades' fits hold alike, whatever their frames take
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		REQUIRE(Renderer::ReadTexture(renderer.GetOutputTexture(), frame.Color));
		REQUIRE(Renderer::ReadTexture(renderer.GetEntityIDTexture(), frame.IDs));
		frame.Counts = GetDrawnCounts(renderer);
		return frame;
	}

	// Pixels of `actual` that differ from the composite of `incoming` (where a fade with this code draws the new level) and
	// `outgoing` (elsewhere): colors by more than 1/255, entity IDs at all.
	uint32_t CountCompositeDifferences(const FadeFrame& actual, const FadeFrame& incoming, const FadeFrame& outgoing, uint32_t code)
	{
		uint32_t different = 0;
		for (uint32_t y = 0; y < c_Size; y++)
		{
			for (uint32_t x = 0; x < c_Size; x++)
			{
				const FadeFrame& expected = LODSelection::IsLODFadeDrawn(code, x, y) ? incoming : outgoing;
				const glm::ivec4 a(GetPixelRGBA8(actual.Color, x, y));
				const glm::ivec4 b(GetPixelRGBA8(expected.Color, x, y));
				uint32_t idA = 0;
				uint32_t idB = 0;
				const size_t offset = (static_cast<size_t>(y) * c_Size + x) * sizeof(uint32_t);
				std::memcpy(&idA, actual.IDs.Pixels.data() + offset, sizeof(idA));
				std::memcpy(&idB, expected.IDs.Pixels.data() + offset, sizeof(idB));
				const glm::ivec4 difference = glm::abs(a - b);
				if (std::max({ difference.x, difference.y, difference.z, difference.w }) > 1 || idA != idB)
					different++;
			}
		}
		return different;
	}

}

TEST_SUITE("GPU.SceneRenderer.LODFade")
{
	TEST_CASE("A changed level of detail cross-fades through complementary masks on both paths; a camera cut switches at once")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.5f)), 3.0f, false);
		const Ref<Mesh> mesh = CreateLODSphere(true);
		const std::vector<MeshLOD>& lods = mesh->GetSubmeshes()[0].LODs;
		AddMesh(scene, assets.Add(mesh, "FadingSphere"), LitMaterial(assets, glm::vec4(0.8f, 0.7f, 0.6f, 1.0f)), glm::vec3(0.0f), "Sphere");

		// Level 0 at the first distance, level 1 at the second (a step short of a camera cut), level 2 at the third (beyond one).
		const SceneCamera probe = View(glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f));
		const float threshold = LODSelection::GetErrorThreshold(c_LODSceneErrorPixels, static_cast<float>(c_Size));
		const float tangent = std::tan(probe.VerticalFOV * 0.5f);
		const float first = lods[1].Error / (threshold * tangent);
		const float second = lods[2].Error / (threshold * tangent);
		const float nearDistance = first * 0.75f;
		const float middleDistance = std::sqrt(first * second);
		const float farDistance = std::max(second * 1.5f, middleDistance + TextureStreamingPolicy::c_CameraCutDistance * 1.5f);
		REQUIRE(nearDistance > 1.5f);
		REQUIRE(middleDistance - nearDistance < TextureStreamingPolicy::c_CameraCutDistance);
		const auto at = [](float distance) { return View(glm::vec3(0.0f, 0.0f, distance), glm::vec3(0.0f)); };

		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			if (mode == GPUDrivenMode::Auto && !DeviceDrawsGPUDriven())
				continue;
			CAPTURE(mode == GPUDrivenMode::Auto);
			const auto specification = [mode](float lodErrorPixels, bool fades)
			{
				SceneRendererSpecification result = Comparison::Specification(mode, IndirectDrawMode::Auto, lodErrorPixels);
				result.FadeLevelsOfDetail = fades;
				return result;
			};
			// The levels as they are, without fades: full detail and the level the middle distance calls for.
			SceneRenderer full(specification(0.0f, false));
			SceneRenderer chosen(specification(c_LODSceneErrorPixels, false));
			SceneRenderer fading(specification(c_LODSceneErrorPixels, true));
			for (SceneRenderer* renderer : { &full, &chosen, &fading })
				renderer->SetViewportSize(c_Size, c_Size);
			const FadeFrame outgoing = RenderFadeFrame(full, scene, at(middleDistance));
			const FadeFrame incoming = RenderFadeFrame(chosen, scene, at(middleDistance));
			REQUIRE(outgoing.Counts.InstancesPerLOD[0] == 1);
			REQUIRE(incoming.Counts.InstancesPerLOD[1] == 1);
			REQUIRE(CountCompositeDifferences(outgoing, incoming, incoming, 0) > 0); // The levels look different

			const FadeFrame start = RenderFadeFrame(fading, scene, at(nearDistance));
			CHECK(start.Counts.InstancesPerLOD[0] == 1);
			CHECK(start.Counts.Instances == 1);
			// Each frame at the middle distance shows the new level on step / 16 of the pixels and the old one on the rest.
			for (uint32_t step = 1; step < RenderData::c_LODFadeFrames; step++)
			{
				CAPTURE(step);
				const FadeFrame frame = RenderFadeFrame(fading, scene, at(middleDistance));
				CHECK(frame.Counts.Instances == 2);
				CHECK(frame.Counts.InstancesPerLOD[1] == 1);
				CHECK(CountCompositeDifferences(frame, incoming, outgoing, step) == 0);
			}
			const FadeFrame done = RenderFadeFrame(fading, scene, at(middleDistance));
			CHECK(done.Counts.Instances == 1);
			CHECK(CountCompositeDifferences(done, incoming, incoming, 0) == 0);

			// A camera cut to the far distance draws the coarsest level at once.
			const FadeFrame cut = RenderFadeFrame(fading, scene, at(farDistance));
			CHECK(cut.Counts.Instances == 1);
			CHECK(cut.Counts.InstancesPerLOD[2] == 1);
			const FadeFrame farLevel = RenderFadeFrame(chosen, scene, at(farDistance));
			CHECK(CountCompositeDifferences(cut, farLevel, farLevel, 0) == 0);
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Levels that cover the same pixels at the same depth fade by the same mask in the forward pass")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		// A quad facing the camera whose two levels are the same triangles with other normals: both pass the EQUAL depth test
		// everywhere, so only the forward pass's mask keeps the pixels the prepass gave to the other level.
		const float threshold = LODSelection::GetErrorThreshold(c_LODSceneErrorPixels, static_cast<float>(c_Size));
		const SceneCamera probe = View(glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f));
		const float error = 3.0f * threshold * std::tan(probe.VerticalFOV * 0.5f); // Level 1 from 3 units away
		std::vector<glm::vec3> positions;
		std::vector<MeshVertexAttributes> attributes;
		for (const glm::vec3& normal : { glm::vec3(0.0f, 0.0f, 1.0f), glm::normalize(glm::vec3(0.6f, 0.0f, 0.8f)) })
		{
			for (const glm::vec2& corner : { glm::vec2(-0.5f, -0.5f), glm::vec2(0.5f, -0.5f), glm::vec2(0.5f, 0.5f), glm::vec2(-0.5f, 0.5f) })
			{
				positions.push_back(glm::vec3(corner, 0.0f));
				MeshVertexAttributes attribute;
				attribute.Normal = normal;
				attributes.push_back(attribute);
			}
		}
		Submesh submesh;
		submesh.VertexCount = 8;
		submesh.LODs = { MeshLOD { 0, 6, 0.0f }, MeshLOD { 6, 6, error } };
		std::string meshError;
		const Ref<Mesh> quad = Mesh::Create(positions, attributes, { 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7 }, { submesh }, &meshError);
		REQUIRE_MESSAGE(quad, meshError);
		Scene scene;
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(0.5f, -0.3f, -1.0f)), 3.0f, false);
		AddMesh(scene, assets.Add(quad, "CoplanarLevels"), LitMaterial(assets, glm::vec4(0.8f, 0.8f, 0.8f, 1.0f)), glm::vec3(0.0f), "Quad");
		const auto at = [](float distance) { return View(glm::vec3(0.0f, 0.0f, distance), glm::vec3(0.0f)); };

		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			if (mode == GPUDrivenMode::Auto && !DeviceDrawsGPUDriven())
				continue;
			CAPTURE(mode == GPUDrivenMode::Auto);
			SceneRendererSpecification still = Comparison::Specification(mode, IndirectDrawMode::Auto, c_LODSceneErrorPixels);
			still.FadeLevelsOfDetail = false;
			SceneRendererSpecification detailed = still;
			detailed.Quality.LODErrorPixels = 0.0f;
			SceneRenderer full(detailed);
			SceneRenderer chosen(still);
			SceneRenderer fading(Comparison::Specification(mode, IndirectDrawMode::Auto, c_LODSceneErrorPixels));
			for (SceneRenderer* renderer : { &full, &chosen, &fading })
				renderer->SetViewportSize(c_Size, c_Size);
			const FadeFrame outgoing = RenderFadeFrame(full, scene, at(4.0f));
			const FadeFrame incoming = RenderFadeFrame(chosen, scene, at(4.0f));
			REQUIRE(incoming.Counts.InstancesPerLOD[1] == 1);
			REQUIRE(CountCompositeDifferences(outgoing, incoming, incoming, 0) > 100); // The normals shade apart
			RenderFadeFrame(fading, scene, at(2.0f));
			for (uint32_t step = 1; step <= 8; step++)
			{
				CAPTURE(step);
				const FadeFrame frame = RenderFadeFrame(fading, scene, at(4.0f));
				CHECK(frame.Counts.Instances == 2);
				CHECK(CountCompositeDifferences(frame, incoming, outgoing, step) == 0);
			}
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

// Interpolation (Scene::SetInterpolation): what the fixed steps move is placed between its poses on every frame, on both paths.
TEST_SUITE("GPU.SceneRenderer.GPUDriven")
{
	TEST_CASE("Both paths draw an interpolated frame alike")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!DeviceDrawsGPUDriven())
			return;
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::PlaneMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		ScopedFixedMover moverScope;
		Scene scene;
		scene.GetSettings().FixedTimestep = 1.0f / 64.0f;
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.3f)), 3.0f);
		const AssetHandle material = LitMaterial(assets, glm::vec4(0.6f, 0.4f, 0.3f, 1.0f));
		Entity ground = AddMesh(scene, BuiltinAssets::PlaneMesh, material, glm::vec3(0.0f, -0.5f, 0.0f), "Ground");
		ground.GetComponent<TransformComponent>().Scale = glm::vec3(40.0f);
		// Eight cubes moved by the steps (blended), eight riding a carrier the steps move (composed).
		Entity carrier = scene.CreateEntity("Carrier");
		AddFixedMover(scene, carrier, glm::vec3(0.0f, 0.0f, 0.25f * 64.0f), 1.5f);
		for (uint32_t index = 0; index < 16; index++)
		{
			Entity cube = AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(static_cast<float>(index % 8) * 1.5f - 5.25f, 0.0f,
				-static_cast<float>(index / 8) * 2.5f), "Cube");
			if (index < 8)
				AddFixedMover(scene, cube, glm::vec3(0.1f * 64.0f, 0.0f, 0.0f), 2.0f);
			else
				REQUIRE(scene.SetParent(cube, carrier, true));
		}
		// A shadowed point light on another mover.
		Entity lamp = scene.CreateEntity("Lamp");
		lamp.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 3.0f, -1.0f);
		PointLightComponent& light = lamp.AddComponent<PointLightComponent>();
		light.CastShadows = true;
		light.Range = 15.0f;
		light.Intensity = 40.0f;
		AddFixedMover(scene, lamp, glm::vec3(0.15f * 64.0f, 0.0f, 0.0f));
		scene.SetInterpolation(true);
		scene.OnRuntimeStart();
		const SceneCamera camera = View(glm::vec3(0.0f, 14.0f, 12.0f), glm::vec3(0.0f, 0.0f, -2.0f));
		Comparison comparison(IndirectDrawMode::Auto);
		// Eight frames between steps of 1/64 s, three steps over.
		uint32_t between = 0;
		for (int frame = 0; frame < 24; frame++)
		{
			const uint64_t steps = scene.GetFixedStepCount();
			scene.OnUpdateRuntime(Timestep(1.0f / 512.0f));
			between += scene.GetFixedStepCount() == steps && !scene.GetInterpolatedEntities().empty() ? 1u : 0u;
			comparison.Check(scene, camera);
		}
		CHECK(between >= 14);
		scene.OnRuntimeStop();
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
