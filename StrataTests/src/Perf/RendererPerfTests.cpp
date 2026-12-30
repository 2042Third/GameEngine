#include "Renderer/SceneRendererTestUtils.h"

#include "Perf/LocalShadowsMemory.h"
#include "Perf/PerfUtils.h"
#include "Perf/RendererPerfUtils.h"
#include "Perf/SceneGenerators.h"
#include "Renderer/CharacterSceneTestUtils.h"
#include "Renderer/GIScenes.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/TextureStreamingTestUtils.h"
#include "Scene/InterpolationTestUtils.h"

#include <Strata/Asset/RuntimeAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/FrameProfiler.h>
#include <Strata/Core/Platform.h>
#include <Strata/Core/Process.h>
#include <Strata/Renderer/GeometryPool.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/PostProcessData.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/SceneRenderData.h>
#include <Strata/Renderer/TextureStreamer.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <vector>

// The scene renderer's own CPU cost on the scaling scenes (PerfGPU: Release and Dist, with a GPU): SceneRenderer::Render
// timed alone, frame after frame as an application runs them (the device's frame around each), with the job system as
// applications start it. The editor's frames on the same scenes are measured by RendererFramePerfTests.cpp.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Width = 1920;
	constexpr uint32_t c_Height = 1080;
	constexpr int c_WarmupFrames = 10;
	constexpr int c_MeasuredFrames = 60;

	// The view of GridView: its eye's height and distance in halves of the grid's extent.
	constexpr float c_GridViewHeight = 1.6f;
	constexpr float c_GridViewDistance = 1.3f;

	// A view of the generated grid of `count` cubes from above, the whole grid in view; `yaw` turns it (radians) about the
	// vertical through its eye.
	SceneCamera GridView(size_t count, float yaw = 0.0f)
	{
		const float half = static_cast<float>(std::ceil(std::sqrt(static_cast<double>(count)))) * Perf::c_GridSpacing * 0.5f;
		const glm::vec3 eye(0.0f, half * c_GridViewHeight, half * c_GridViewDistance);
		const glm::vec3 toCenter = -eye;
		const glm::vec3 turned(toCenter.x * std::cos(yaw) + toCenter.z * std::sin(yaw), toCenter.y, -toCenter.x * std::sin(yaw) + toCenter.z * std::cos(yaw));
		SceneCamera camera = LookAt(eye, eye + turned, static_cast<float>(c_Width) / static_cast<float>(c_Height));
		camera.Projection = Math::PerspectiveReverseZ(glm::radians(60.0f), static_cast<float>(c_Width) / static_cast<float>(c_Height), 0.1f, half * 10.0f);
		camera.Far = half * 10.0f;
		return camera;
	}

	// The median over the profiler's recorded frames (the measured ones) of a GPU stage's time, in milliseconds.
	double MedianGPUStageMs(const char* name)
	{
		const FrameProfiler& profiler = FrameProfiler::Get();
		std::vector<float> samples;
		for (FrameStageID stage = 0; stage < profiler.GetStageCount(); stage++)
		{
			if (profiler.GetStageName(stage) != name)
				continue;
			for (uint32_t age = 0; age < std::min<uint32_t>(profiler.GetRecordedFrameCount(), c_MeasuredFrames); age++)
			{
				const FrameSample frame = profiler.GetFrame(age);
				if (frame.HasGPU)
					samples.push_back(frame.GPUStageMs[stage]);
			}
		}
		if (samples.empty())
			return 0.0;
		std::sort(samples.begin(), samples.end());
		return samples[samples.size() / 2];
	}

	// Moves the meshes that very many of the scene's renderers draw to the next place in the geometry pool. What drawing a small
	// mesh so often costs the GPU depends on its place (GeometryPool::PlaceVertices), and about one place in five stays dearer,
	// which ones changing with the process: every attempt of a check draws them at a place of its own.
	void MoveInstancedMeshes(Scene& scene)
	{
		constexpr uint32_t c_VeryMany = 1000;
		std::map<AssetHandle, uint32_t> renderers;
		for (const auto [entity, component] : scene.GetRegistry().view<const MeshRendererComponent>().each())
			renderers[component.Mesh]++;
		for (const auto& [handle, count] : renderers)
		{
			const Ref<Mesh> mesh = count >= c_VeryMany ? scene.GetAssetManager()->PeekLoadedAsset<Mesh>(handle) : nullptr;
			if (mesh)
				Renderer::GetGeometryPool()->MoveVertices(mesh->GetGeometryHandle());
		}
	}

	// The CPU time of SceneRenderer::Render and the GPU's busy time, frames run like an application's (Perf::MeasureFrames), with
	// the scene's meshes moved first (MoveInstancedMeshes).
	Perf::FrameMeasurement MeasureRender(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, std::string_view name)
	{
		MoveInstancedMeshes(scene);
		const Perf::FrameMeasurement measurement = Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, [&] { REQUIRE(renderer.Render(scene, camera)); });
		const SceneRendererStats& stats = renderer.GetStats();
		const DrawnCounts drawn = GetDrawnCounts(renderer);
		MESSAGE(name, ": ", measurement.CPU.MedianMs, " ms median, GPU ", measurement.GPU ? measurement.GPU->MedianMs : 0.0, " ms busy (",
			std::string(stats.GPUDriven ? "GPU-driven, " : ""), std::string(stats.FeedbackRequests ? "requests from feedback, " : ""), drawn.Instances, " instances, ", drawn.Draws, " draws, ", stats.DrawCommands, " draw commands, ", drawn.Triangles,
			" triangles, extract ", stats.ExtractMs, " ms, sort ", stats.SortMs, " ms; GPU timer ", measurement.TimerCost.MedianMs, " ms per frame)");
		// The GPU stages' medians over the measured frames, to compare builds pass by pass.
		std::string stages;
		const FrameProfiler& profiler = FrameProfiler::Get();
		for (FrameStageID stage = 0; stage < profiler.GetStageCount(); stage++)
		{
			const std::string& stageName = profiler.GetStageName(stage);
			if (stageName.starts_with("GPU."))
				stages += fmt::format(" {} {:.4f}", stageName, MedianGPUStageMs(stageName.c_str()));
		}
		MESSAGE(name, " GPU stages (median ms):", stages);
		return measurement;
	}

	// Render100kCubes' scene at 3840x2160 under High with TAA Sharp and the post chain at its defaults (Filmic, automatic
	// exposure metered center-weighted with the key, bloom at the default radius, the lens vignette, the dither) and a
	// grading that runs (white balance 5600 K, a slope): the median of the GPU stage `stage` over the measured frames,
	// recorded as `key` on devices that write timestamps. `motionBlur` turns the Post Process's motion blur on; the camera
	// turns `turnPixels` pixels a frame at the image's center (0: still); with `lens`, the frames have depth of field; `method`
	// is the anti-aliasing method (the others leave TAA).
	void MeasurePostStage4K(const std::string& key, const char* stage, bool motionBlur, float turnPixels, std::optional<CameraLens> lens = std::nullopt,
		AntiAliasingMode method = AntiAliasingMode::TAA)
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Perf::MeasuresGPU())
		{
			MESSAGE(key, ": not measured, the device writes no timestamps");
			return;
		}
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		constexpr size_t c_Count = 100'000;
		constexpr uint32_t c_Width4K = 3840;
		constexpr uint32_t c_Height4K = 2160;
		Scene scene("PostCubes4K");
		Perf::AddCameraAndLight(scene);
		Perf::CreateCubeGrid(scene, c_Count);
		PostProcessComponent& postProcess = scene.CreateEntity("Post Process").AddComponent<PostProcessComponent>();
		postProcess.AntiAliasingMethod = method;
		postProcess.WhiteBalanceTemperature = 5600.0f;
		postProcess.ColorSlope = glm::vec3(1.05f, 1.0f, 0.95f);
		postProcess.MotionBlur = motionBlur;
		SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
		specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Width4K, c_Height4K);
		// A turn of `turnPixels` at the center: the view's 60 degrees span its height, and a turn about the vertical moves
		// the center by the yaw times the cosine of the view's pitch.
		const float pixelsPerRadian = 0.5f * static_cast<float>(c_Height4K) / std::tan(glm::radians(30.0f));
		const float cosPitch = c_GridViewDistance / std::sqrt(c_GridViewHeight * c_GridViewHeight + c_GridViewDistance * c_GridViewDistance);
		const float yawPerFrame = turnPixels / (pixelsPerRadian * cosPitch);
		uint32_t frame = 0;
		Perf::CheckBudgetsConfirmed({ key }, [&]
		{
			// Every attempt turns from the same view (the jump back is a warm-up frame).
			frame = 0;
			const Perf::FrameMeasurement measurement = Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, [&]
			{
				SceneRenderOptions options;
				options.Lens = lens;
				REQUIRE(renderer.Render(scene, GridView(c_Count, yawPerFrame * static_cast<float>(frame)), nullptr, options));
				frame++;
			});
			const SceneRendererStats& stats = renderer.GetStats();
			CHECK(stats.TemporalAntiAliasing == (method == AntiAliasingMode::TAA));
			CHECK(stats.MorphologicalAntiAliasing == (method == AntiAliasingMode::Morphological));
			CHECK(stats.Dithered);
			CHECK(stats.MotionBlurred == motionBlur);
			if (motionBlur)
				CHECK(stats.MotionBlurSamples == 12u);
			CHECK(stats.DepthOfField == lens.has_value());
			const double stageMs = MedianGPUStageMs(stage);
			MESSAGE(key, ": ", std::string(stage), " ", stageMs, " ms median, GPU ", measurement.GPU ? measurement.GPU->MedianMs : 0.0, " ms busy");
			return Perf::MetricValues { { key, stageMs } };
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// Runs a traced level's frames until its stage's time has come to rest. On the reference machine it halves 9 to 25 s after a
	// process begins to trace (the same picture at the same clocks: the driver's pipelines, it seems; latest in the first process under
	// a new file name: Docs/DeveloperGuide.md, "Global illumination": GI on rays, Cost), for each level's pipelines
	// apart; what lasts is what is budgeted. At rest: c_LeastSeconds from the first frame on, and three measured blocks a second
	// apart within c_Spread of each other. Returns the first block's milliseconds.
	double RunUntilTracedStageRests(GPUContext& gpu, const std::string& key, const std::function<void()>& render)
	{
		constexpr double c_LeastSeconds = 30.0;
		constexpr double c_MostSeconds = 70.0;
		constexpr double c_Spread = 0.05;
		const auto start = std::chrono::steady_clock::now();
		const auto getSeconds = [&start] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
		std::vector<double> blocks;
		std::string series;
		while (getSeconds() < c_MostSeconds)
		{
			(void)Perf::MeasureFrames(gpu, 0, c_MeasuredFrames, render);
			blocks.push_back(MedianGPUStageMs("GPU.RadianceCascades"));
			series += fmt::format(" {:.1f} s {:.2f}", getSeconds(), blocks.back());
			if (getSeconds() >= c_LeastSeconds && blocks.size() >= 3)
			{
				const auto [least, most] = std::minmax_element(blocks.end() - 3, blocks.end());
				if (*most <= (1.0 + c_Spread) * *least)
				{
					MESSAGE(key, ": the stage came to rest (ms):", series);
					return blocks.front();
				}
			}
			const double next = getSeconds() + 1.0;
			while (getSeconds() < next)
			{
				render();
				RunEmptyFrame(gpu);
			}
		}
		FAIL(key << ": the stage's time does not come to rest within " << c_MostSeconds << " s (ms):" << series);
		return blocks.front();
	}

	// Global illumination asked at High (experimental) at 3840x2160 with the camera still and the GI settled, in the sun room (its
	// sunlit patch and window) or the yard: the medians of GPU.RadianceCascades (the voxels' light, the probe cascades and the field) as `key`
	// and of GPU.Opaque (the forward pass with the field's gather) as `key`.Opaque, on devices that write timestamps. `level`
	// replaces the preset's global illumination (Ultra: High's and the near probes; Low: its smaller field of larger voxels).
	// `sunDegrees`: the sun room's sun turns by so much every measured frame, and the stage alone is measured.
	void MeasureGlobalIllumination4K(const std::string& key, bool yard, GlobalIlluminationLevel level = GlobalIlluminationLevel::High, float sunDegrees = 0.0f)
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Perf::MeasuresGPU())
		{
			MESSAGE(key, ": not measured, the device writes no timestamps");
			return;
		}
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		constexpr uint32_t c_Width4K = 3840;
		constexpr uint32_t c_Height4K = 2160;
		constexpr float c_Aspect4K = static_cast<float>(c_Width4K) / static_cast<float>(c_Height4K);
		Scene scene("GlobalIllumination4K");
		SceneCamera camera;
		if (yard)
		{
			BuildYard(scene, assets);
			camera = YardStrafe(0, 0.0f, c_Aspect4K);
		}
		else
		{
			SunRoomOptions room;
			room.SunDirection = SunRoomDirection(-40.0f, 30.0f);
			BuildSunRoom(scene, assets, room);
			camera = LookAt(glm::vec3(-9.0f, 1.5f, -4.5f), glm::vec3(-10.0f, 1.2f, 1.1f), c_Aspect4K);
		}
		GetPostProcess(scene).GlobalIllumination = true;
		SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
		specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
		specification.Quality.GlobalIllumination = level;
		const bool traced = RendererQuality::IsTracedGlobalIllumination(level);
		if (traced && !Renderer::GetGraphicsDevice().GetInfo().SupportsRayQuery)
		{
			MESSAGE(key, ": not measured, the device traces no rays");
			return;
		}
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Width4K, c_Height4K);
		// The structures of a traced level's rays are built from frame to frame.
		constexpr uint32_t c_MaxStructureFrames = 64;
		for (uint32_t frame = 0; traced && !renderer.GetStats().RayTracingReady && frame < c_MaxStructureFrames; frame++)
		{
			REQUIRE(renderer.Render(scene, camera));
			RunEmptyFrame(gpu);
		}
		// Measured settled, as a still view runs after its first seconds: the voxels written, every bounce in and the history
		// grown (SceneRendererStats::GlobalIlluminationSettled, within c_GIMaxSettleFrames of the first frame).
		uint32_t settleFrames = 0;
		do
			REQUIRE(renderer.Render(scene, camera));
		while (!renderer.GetStats().GlobalIlluminationSettled && ++settleFrames < RenderData::c_GIMaxSettleFrames + 16);
		REQUIRE(renderer.GetStats().GlobalIlluminationSettled);
		if (traced)
		{
			const double first = RunUntilTracedStageRests(gpu, key, [&] { REQUIRE(renderer.Render(scene, camera)); });
			MESSAGE(key, ": GPU.RadianceCascades ", first, " ms in the process's first frames of the level");
		}
		if (sunDegrees > 0.0f)
		{
			float yaw = 30.0f;
			const auto turn = [&]
			{
				yaw += sunDegrees;
				for (auto [entity, light, transform] : scene.GetRegistry().view<DirectionalLightComponent, TransformComponent>().each())
				{
					transform.Rotation = Math::LookRotation(SunRoomDirection(-40.0f, yaw));
					Entity(entity, &scene).MarkModified<TransformComponent>();
				}
				REQUIRE(renderer.Render(scene, camera));
			};
			Perf::CheckBudgetsConfirmed({ key }, [&]
			{
				(void)Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, turn);
				CHECK(renderer.GetStats().GlobalIlluminationRays == traced);
				CHECK(renderer.GetStats().GIRayBoost == (traced ? RenderData::c_GIRayBoost : 1u));
				const double giMs = MedianGPUStageMs("GPU.RadianceCascades");
				MESSAGE(key, ": GPU.RadianceCascades ", giMs, " ms median while the sun turns ", sunDegrees, " degrees a frame");
				return Perf::MetricValues { { key, giMs } };
			});
			CHECK(gpu.GetNewErrorCount() == 0);
			return;
		}
		Perf::CheckBudgetsConfirmed({ key, key + ".Opaque" }, [&]
		{
			const Perf::FrameMeasurement measurement = Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, [&] { REQUIRE(renderer.Render(scene, camera)); });
			CHECK(renderer.GetStats().GlobalIllumination);
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationPending);
			CHECK(renderer.GetStats().GlobalIlluminationRays == traced);
			const double giMs = MedianGPUStageMs("GPU.RadianceCascades");
			const double opaqueMs = MedianGPUStageMs("GPU.Opaque");
			MESSAGE(key, ": GPU.RadianceCascades ", giMs, " ms, GPU.Opaque ", opaqueMs, " ms, GPU.RayScene ", MedianGPUStageMs("GPU.RayScene"), " ms median, GPU ",
				measurement.GPU ? measurement.GPU->MedianMs : 0.0, " ms busy");
			return Perf::MetricValues { { key, giMs }, { key + ".Opaque", opaqueMs } };
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// What re-injection (every bounce) adds to GPU.RadianceCascades in the sun room at 3840 x 2160 at High: two renderers of one
	// scene, BounceGain 0 (one bounce) and 1, measured in five interleaved pairs of blocks (A B, B A, ...) in one process, so the two
	// sides share the binary, the device's clocks and the machine's load; the medians of the blocks (three pairs left a 0.1 ms
	// difference to the blocks' noise, whose sign it could take). Reported, not budgeted (GlobalIllumination4KSunRoom budgets the
	// whole stage).
	void MeasureGlobalIlluminationBounces4K()
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Perf::MeasuresGPU())
		{
			MESSAGE("The bounces' cost: not measured, the device writes no timestamps");
			return;
		}
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		constexpr uint32_t c_Width4K = 3840;
		constexpr uint32_t c_Height4K = 2160;
		Scene scene("GlobalIlluminationBounces4K");
		SunRoomOptions room;
		room.SunDirection = SunRoomDirection(-40.0f, 30.0f);
		BuildSunRoom(scene, assets, room);
		const SceneCamera camera = LookAt(glm::vec3(-9.0f, 1.5f, -4.5f), glm::vec3(-10.0f, 1.2f, 1.1f), static_cast<float>(c_Width4K) / static_cast<float>(c_Height4K));
		GetPostProcess(scene).GlobalIllumination = true;
		std::array<Scope<SceneRenderer>, 2> renderers;
		for (uint32_t side = 0; side < 2; side++)
		{
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
			specification.GlobalIllumination.BounceGain = side == 0 ? 0.0f : 1.0f;
			renderers[side] = CreateScope<SceneRenderer>(specification);
			renderers[side]->SetViewportSize(c_Width4K, c_Height4K);
		}
		std::array<std::vector<double>, 2> blocks;
		std::string order;
		for (const uint32_t side : { 0u, 1u, 1u, 0u, 0u, 1u, 1u, 0u, 0u, 1u })
		{
			SceneRenderer& renderer = *renderers[side];
			Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, [&] { REQUIRE(renderer.Render(scene, camera)); });
			CHECK(renderer.GetStats().GlobalIllumination);
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationPending);
			const double giMs = MedianGPUStageMs("GPU.RadianceCascades");
			CHECK(giMs > 0.0);
			blocks[side].push_back(giMs);
			order += fmt::format("{}{} {:.3f}", order.empty() ? "" : ", ", side == 0 ? "one bounce" : "every bounce", giMs);
		}
		for (std::vector<double>& values : blocks)
			std::sort(values.begin(), values.end());
		MESSAGE("The bounces' cost at 3840x2160, High, the sun room: GPU.RadianceCascades median of the blocks ", blocks[0][2], " ms with one bounce, ",
			blocks[1][2], " ms with every bounce (", blocks[1][2] - blocks[0][2], " ms); the blocks in order (ms): ", order);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// What eight moving boxes add to GPU.RadianceCascades in the sun room at 3840 x 2160 at High: the dynamic layer's passes (its
	// bricks put back and written again every frame) and whatever the marches pay for the voxels it fills. One renderer of one
	// scene, the boxes at rest (no pass of the layer runs) and sliding 3 cm a frame, in interleaved blocks (A B, B A, A B) of one
	// process. The moving blocks' median is PerfGPU.Renderer.GlobalIllumination4KMovers (5.43 ms on the reference machine,
	// 2026-12-17, five runs; GlobalIllumination4KSunRoom budgets the still stage).
	void MeasureGlobalIlluminationMovers4K()
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Perf::MeasuresGPU())
		{
			MESSAGE("The moving objects' cost: not measured, the device writes no timestamps");
			return;
		}
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		constexpr uint32_t c_Width4K = 3840;
		constexpr uint32_t c_Height4K = 2160;
		Scene scene("GlobalIlluminationMovers4K");
		SunRoomOptions room;
		room.SunDirection = SunRoomDirection(-40.0f, 30.0f);
		BuildSunRoom(scene, assets, room);
		MaterialProperties properties;
		properties.BaseColor = glm::vec4(0.8f, 0.3f, 0.2f, 1.0f);
		const AssetHandle material = assets.AddMaterial(properties);
		// Eight boxes of 0.5 m on the room's floor (its top is y 0.1), two rows of four.
		std::vector<Entity> boxes;
		for (uint32_t index = 0; index < 8; index++)
		{
			Entity box = AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(-12.0f + 1.2f * static_cast<float>(index % 4), 0.35f, index < 4 ? -3.2f : -1.2f), "Mover");
			box.GetComponent<TransformComponent>().Scale = glm::vec3(0.5f);
			boxes.push_back(box);
		}
		const SceneCamera camera = LookAt(glm::vec3(-9.0f, 1.5f, -4.5f), glm::vec3(-10.0f, 1.2f, 1.1f), static_cast<float>(c_Width4K) / static_cast<float>(c_Height4K));
		GetPostProcess(scene).GlobalIllumination = true;
		SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
		specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Width4K, c_Height4K);
		// The renderer's clock: a fifteenth of a second a frame, whatever the machine's, so the boxes rest and the voxels around
		// them fade (four frames each) within a block's warm-up.
		SceneRenderOptions options;
		options.AdaptationSeconds = 1.0f / 15.0f;
		std::array<std::vector<double>, 2> blocks;
		std::array<uint32_t, 2> bricks = { 0, 0 };
		std::string order;
		uint32_t step = 0;
		for (const uint32_t side : { 0u, 1u, 1u, 0u, 0u, 1u })
		{
			const bool moving = side == 1;
			Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, [&]
			{
				if (moving)
				{
					step++;
					for (size_t index = 0; index < boxes.size(); index++)
					{
						TransformComponent& transform = boxes[index].GetComponent<TransformComponent>();
						transform.Translation.x = -12.0f + 1.2f * static_cast<float>(index % 4) + 0.3f * std::sin(0.1f * static_cast<float>(step));
						boxes[index].MarkModified<TransformComponent>();
					}
				}
				REQUIRE(renderer.Render(scene, camera, nullptr, options));
			});
			CHECK(renderer.GetStats().GlobalIllumination);
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationPending);
			// The measured frames of a block are all of its kind: the warm-up holds the boxes' start, their rest and both fades.
			CHECK(renderer.GetStats().GIMovingProxies == (moving ? 8u : 0u));
			CHECK(renderer.GetStats().GIMoversLeftOut == 0);
			CHECK((renderer.GetStats().GIMoverBricks > 0) == moving);
			bricks[side] = std::max(bricks[side], renderer.GetStats().GIMoverBricks);
			const double giMs = MedianGPUStageMs("GPU.RadianceCascades");
			CHECK(giMs > 0.0);
			blocks[side].push_back(giMs);
			order += fmt::format("{}{} {:.3f}", order.empty() ? "" : ", ", moving ? "moving" : "resting", giMs);
		}
		for (std::vector<double>& values : blocks)
			std::sort(values.begin(), values.end());
		MESSAGE("Eight moving boxes' cost at 3840x2160, High, the sun room: GPU.RadianceCascades median of the blocks ", blocks[0][1], " ms with the boxes at rest, ",
			blocks[1][1], " ms with them moving (", blocks[1][1] - blocks[0][1], " ms, ", bricks[1], " bricks); the blocks in order (ms): ", order);
		Perf::Record("PerfGPU.Renderer.GlobalIllumination4KMovers", blocks[1][1]);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// The same boxes with the rays traced (HighTraced), and with them what only rays see: a character that sways among them and three
	// shadowed lamps, one of which flickers. At rest and moving in interleaved blocks, once the stage has come to rest; the moving
	// blocks' median is PerfGPU.Renderer.GlobalIllumination4KMoversTraced, the structures' stages are reported.
	void MeasureTracedGlobalIlluminationMovers4K()
	{
		constexpr const char* c_Key = "PerfGPU.Renderer.GlobalIllumination4KMoversTraced";
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Perf::MeasuresGPU() || !Renderer::GetGraphicsDevice().GetInfo().SupportsRayQuery)
		{
			MESSAGE(c_Key, ": not measured, the device writes no timestamps or traces no rays");
			return;
		}
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		constexpr uint32_t c_Width4K = 3840;
		constexpr uint32_t c_Height4K = 2160;
		MaterialProperties properties;
		properties.BaseColor = glm::vec4(0.8f, 0.3f, 0.2f, 1.0f);
		const AssetHandle material = assets.AddMaterial(properties);
		CharacterScene characters(assets, SkinSource(CreateSkinnedTube({ .Joints = 6, .RingsPerJoint = 24, .Sides = 64, .JointLength = 0.3f, .Radius = 0.2f })), material);
		Scene& scene = characters.Contents;
		SunRoomOptions room;
		room.SunDirection = SunRoomDirection(-40.0f, 30.0f);
		BuildSunRoom(scene, assets, room);
		std::vector<Entity> boxes;
		for (uint32_t index = 0; index < 8; index++)
		{
			Entity box = AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(-12.0f + 1.2f * static_cast<float>(index % 4), 0.35f, index < 4 ? -3.2f : -1.2f), "Mover");
			box.GetComponent<TransformComponent>().Scale = glm::vec3(0.5f);
			boxes.push_back(box);
		}
		Entity character = characters.Add(glm::vec3(-10.0f, 0.1f, -2.2f));
		std::array<Entity, 3> lamps;
		for (uint32_t index = 0; index < lamps.size(); index++)
		{
			lamps[index] = AddPointLight(scene, glm::vec3(-12.0f + 2.0f * static_cast<float>(index), 2.2f, -2.5f), glm::vec3(1.0f), 200.0f, 6.0f);
			lamps[index].GetComponent<PointLightComponent>().CastShadows = true;
			lamps[index].MarkModified<PointLightComponent>();
		}
		const SceneCamera camera = LookAt(glm::vec3(-9.0f, 1.5f, -4.5f), glm::vec3(-10.0f, 1.2f, 1.1f), static_cast<float>(c_Width4K) / static_cast<float>(c_Height4K));
		// The character's scene and the room bring a Post Process each.
		for (const entt::entity entity : scene.GetRegistry().view<PostProcessComponent>())
			scene.GetRegistry().get<PostProcessComponent>(entity).GlobalIllumination = true;
		SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
		specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
		specification.Quality.GlobalIllumination = GlobalIlluminationLevel::HighTraced;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Width4K, c_Height4K);
		SceneRenderOptions options;
		options.AdaptationSeconds = 1.0f / 15.0f;
		uint32_t step = 0;
		const auto render = [&](bool moving)
		{
			if (moving)
			{
				step++;
				const float turn = 0.1f * static_cast<float>(step);
				for (size_t index = 0; index < boxes.size(); index++)
				{
					boxes[index].GetComponent<TransformComponent>().Translation.x = -12.0f + 1.2f * static_cast<float>(index % 4) + 0.3f * std::sin(turn);
					boxes[index].MarkModified<TransformComponent>();
				}
				characters.SetPose(character, SwayingChain(6, turn, 0.3f, 0.3f));
				scene.GetRegistry().patch<PointLightComponent>(lamps[0].GetHandle(), [&](PointLightComponent& light) { light.Intensity = 200.0f + 30.0f * std::sin(7.0f * turn); });
			}
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
		};
		constexpr uint32_t c_MaxStructureFrames = 64;
		for (uint32_t frame = 0; !renderer.GetStats().RayTracingReady && frame < c_MaxStructureFrames; frame++)
		{
			render(false);
			RunEmptyFrame(gpu);
		}
		(void)RunUntilTracedStageRests(gpu, c_Key, [&] { render(true); });
		std::array<std::vector<double>, 2> blocks;
		std::array<double, 2> structures = {};
		std::array<double, 2> skins = {};
		std::string order;
		for (const uint32_t side : { 0u, 1u, 1u, 0u, 0u, 1u })
		{
			const bool moving = side == 1;
			Perf::MeasureFrames(gpu, 2 * c_WarmupFrames, c_MeasuredFrames, [&] { render(moving); });
			CHECK(renderer.GetStats().GlobalIlluminationRays);
			CHECK((renderer.GetStats().GIHistoryRegions > 0) == moving);
			CHECK(renderer.GetStats().GIHistoryRegionsLeftOut == 0);
			const double giMs = MedianGPUStageMs("GPU.RadianceCascades");
			CHECK(giMs > 0.0);
			blocks[side].push_back(giMs);
			structures[side] = MedianGPUStageMs("GPU.RayScene");
			skins[side] = MedianGPUStageMs("GPU.RayCharacters");
			order += fmt::format("{}{} {:.3f}", order.empty() ? "" : ", ", moving ? "moving" : "resting", giMs);
		}
		for (std::vector<double>& values : blocks)
			std::sort(values.begin(), values.end());
		MESSAGE("Eight moving boxes, a character and three lamps traced at 3840x2160, the sun room: GPU.RadianceCascades median of the blocks ", blocks[0][1],
			" ms at rest, ", blocks[1][1], " ms moving; GPU.RayScene ", structures[0], " and ", structures[1], " ms, GPU.RayCharacters ", skins[0], " and ", skins[1],
			" ms; the blocks in order (ms): ", order);
		Perf::Record(c_Key, blocks[1][1]);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// What the voxels' sub-voxel cells (GlobalIlluminationSettings::SubVoxelCells: the voxelizer's cells and the cell march) add to
	// GPU.RadianceCascades in the sun room at 3840 x 2160 at High where the voxelizer works every frame: the camera strafes (up
	// to 10 cm a frame, so every level's window scrolls and voxelizes its new slabs) and eight boxes slide (the dynamic layer's bricks, cells included, are put back and
	// written again). Two renderers of one scene, without the cells and with them, in five interleaved pairs of blocks (A B, B A,
	// ...) of one process; the medians of the blocks. The cells' side is PerfGPU.Renderer.GlobalIllumination4KCellsStrafe
	// (5.41 ms on the reference machine, 2026-12-17, five runs; GlobalIllumination4KSunRoom budgets the still stage, cells and
	// all, the renderers' default).
	void MeasureGlobalIlluminationCells4K()
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Perf::MeasuresGPU())
		{
			MESSAGE("The cells' cost: not measured, the device writes no timestamps");
			return;
		}
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		constexpr uint32_t c_Width4K = 3840;
		constexpr uint32_t c_Height4K = 2160;
		Scene scene("GlobalIlluminationCells4K");
		SunRoomOptions room;
		room.SunDirection = SunRoomDirection(-40.0f, 30.0f);
		BuildSunRoom(scene, assets, room);
		MaterialProperties properties;
		properties.BaseColor = glm::vec4(0.8f, 0.3f, 0.2f, 1.0f);
		const AssetHandle material = assets.AddMaterial(properties);
		std::vector<Entity> boxes;
		for (uint32_t index = 0; index < 8; index++)
		{
			Entity box = AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(-12.0f + 1.2f * static_cast<float>(index % 4), 0.35f, index < 4 ? -3.2f : -1.2f), "Mover");
			box.GetComponent<TransformComponent>().Scale = glm::vec3(0.5f);
			boxes.push_back(box);
		}
		GetPostProcess(scene).GlobalIllumination = true;
		std::array<Scope<SceneRenderer>, 2> renderers;
		for (uint32_t side = 0; side < 2; side++)
		{
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
			specification.GlobalIllumination.SubVoxelCells = side == 1;
			renderers[side] = CreateScope<SceneRenderer>(specification);
			renderers[side]->SetViewportSize(c_Width4K, c_Height4K);
		}
		const float aspect = static_cast<float>(c_Width4K) / static_cast<float>(c_Height4K);
		// The renderer's clock: a fifteenth of a second a frame, so the boxes never rest.
		SceneRenderOptions options;
		options.AdaptationSeconds = 1.0f / 15.0f;
		std::array<std::vector<double>, 2> blocks;
		std::array<uint32_t, 2> triangles = { 0, 0 };
		std::string order;
		uint32_t step = 0;
		for (const uint32_t side : { 0u, 1u, 1u, 0u, 0u, 1u, 1u, 0u, 0u, 1u })
		{
			SceneRenderer& renderer = *renderers[side];
			Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, [&]
			{
				step++;
				const float sway = std::sin(0.1f * static_cast<float>(step));
				for (size_t index = 0; index < boxes.size(); index++)
				{
					TransformComponent& transform = boxes[index].GetComponent<TransformComponent>();
					transform.Translation.x = -12.0f + 1.2f * static_cast<float>(index % 4) + 0.3f * sway;
					boxes[index].MarkModified<TransformComponent>();
				}
				const glm::vec3 eye(-9.0f + sway, 1.5f, -4.5f);
				REQUIRE(renderer.Render(scene, LookAt(eye, eye + glm::vec3(-1.0f, -0.3f, 5.6f), aspect), nullptr, options));
				triangles[side] = std::max(triangles[side], renderer.GetStats().GIVoxelizedTriangles);
			});
			CHECK(renderer.GetStats().GlobalIllumination);
			CHECK(renderer.GetStats().GIMovingProxies == 8u);
			const double giMs = MedianGPUStageMs("GPU.RadianceCascades");
			CHECK(giMs > 0.0);
			blocks[side].push_back(giMs);
			order += fmt::format("{}{} {:.3f}", order.empty() ? "" : ", ", side == 0 ? "without" : "with", giMs);
		}
		CHECK(triangles[0] > 0);
		CHECK(triangles[1] > 0);
		for (std::vector<double>& values : blocks)
			std::sort(values.begin(), values.end());
		MESSAGE("The cells' cost at 3840x2160, High, the sun room, strafing with eight boxes moving: GPU.RadianceCascades median of the blocks ", blocks[0][2],
			" ms without the cells, ", blocks[1][2], " ms with them (", blocks[1][2] - blocks[0][2], " ms; at most ", triangles[1], " triangles voxelized a frame); the blocks in order (ms): ", order);
		Perf::Record("PerfGPU.Renderer.GlobalIllumination4KCellsStrafe", blocks[1][2]);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// Render100kCubes' scene with the post-processing's defaults but TAA under `preset`: its jitter, motion vectors, motion
	// history and resolve, measured as `key` (its CPU median) and `key`GPU (the GPU's median busy time); with `reflections`,
	// screen-space reflections traced from every surface (the maximum roughness 1).
	void MeasureTemporalCubes(TemporalAntiAliasingPreset preset, const std::string& key, bool reflections = false)
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		constexpr size_t c_Count = 100'000;
		Scene scene("TemporalCubes");
		Perf::AddCameraAndLight(scene);
		Perf::CreateCubeGrid(scene, c_Count);
		PostProcessComponent& postProcess = scene.CreateEntity("Post Process").AddComponent<PostProcessComponent>();
		postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
		postProcess.TAAPreset = preset;
		postProcess.ScreenSpaceReflections = reflections;
		postProcess.ScreenSpaceReflectionsMaxRoughness = 1.0f;
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(c_Width, c_Height);
		const bool measuresGPU = Perf::MeasuresGPU();
		std::vector<std::string> keys = { key };
		if (measuresGPU)
			keys.push_back(key + "GPU");
		Perf::CheckBudgetsConfirmed(keys, [&]
		{
			const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(c_Count), key);
			CHECK(GetDrawnCounts(renderer).Instances == c_Count);
			// A still view: the history goes on from frame to frame, and the motion history copies nothing.
			CHECK(renderer.GetStats().TemporalAntiAliasing);
			CHECK(renderer.GetStats().TemporalFrames > static_cast<uint32_t>(c_MeasuredFrames));
			CHECK(renderer.GetStats().MotionCopiedInstances == 0);
			CHECK(renderer.GetStats().ScreenSpaceReflections == reflections);
			if (measuresGPU)
				MESSAGE(key, ": GPU.Reflections ", MedianGPUStageMs("GPU.Reflections"), " ms, GPU.Opaque ", MedianGPUStageMs("GPU.Opaque"), " ms");
			Perf::MetricValues values { { key, measurement.CPU.MedianMs } };
			if (measuresGPU)
				values.emplace(key + "GPU", Perf::MeasureGPU(measurement));
			return values;
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

}

TEST_SUITE("PerfGPU.Renderer")
{
	TEST_CASE("Render cost of a room under eight rect lights at 4K High, unshadowed and with four casting shadows")
	{
		// The spec's 7.3: a 20 x 20 m room, 3 m high, of matte walls under eight 2 x 1 m rect lights of 1,000 nits on its
		// ceiling whose ranges cover it, seen whole from a corner at 3840 x 2160 and High. AreaLights8: no shadow, so every pixel pays the lights' shading alone (GPU.Opaque). AreaShadows4: eight 1 m
		// boxes on the floor and four of the lights casting shadows (at most four rect lights hold one), their views cached once
		// drawn, so the frame pays the shadows' masks (GPU.ScreenShadows) and the filter.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		constexpr uint32_t c_Width4K = 3840;
		constexpr uint32_t c_Height4K = 2160;
		const bool measuresGPU = Perf::MeasuresGPU();
		for (const bool shadowed : { false, true })
		{
			CAPTURE(shadowed);
			Scene scene(shadowed ? "AreaShadows4" : "AreaLights8");
			AddNeutralPostProcess(scene);
			scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
			MaterialProperties matte;
			matte.BaseColor = glm::vec4(0.7f, 0.68f, 0.65f, 1.0f);
			matte.Roughness = 0.8f;
			const AssetHandle material = assets.AddMaterial(matte);
			const auto addBox = [&](const glm::vec3& center, const glm::vec3& size)
			{
				AddMesh(scene, BuiltinAssets::CubeMesh, material, center, "Box").GetComponent<TransformComponent>().Scale = size;
			};
			addBox({ 0.0f, -0.1f, 0.0f }, { 20.0f, 0.2f, 20.0f });
			addBox({ 0.0f, 3.1f, 0.0f }, { 20.0f, 0.2f, 20.0f });
			addBox({ -10.1f, 1.5f, 0.0f }, { 0.2f, 3.0f, 20.0f });
			addBox({ 10.1f, 1.5f, 0.0f }, { 0.2f, 3.0f, 20.0f });
			addBox({ 0.0f, 1.5f, -10.1f }, { 20.0f, 3.0f, 0.2f });
			addBox({ 0.0f, 1.5f, 10.1f }, { 20.0f, 3.0f, 0.2f });
			const glm::quat facingDown = glm::quat_cast(glm::mat3(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f)));
			for (int index = 0; index < 8; index++)
			{
				Entity light = scene.CreateEntity("Rect Light");
				TransformComponent& transform = light.GetComponent<TransformComponent>();
				transform.Translation = glm::vec3(-7.5f + 5.0f * static_cast<float>(index % 4), 2.99f, index < 4 ? -5.0f : 5.0f);
				transform.Rotation = facingDown;
				RectLightComponent rect;
				rect.Width = 2.0f;
				rect.Height = 1.0f;
				rect.Intensity = 1000.0f;
				rect.Range = 25.0f;
				rect.CastShadows = shadowed && index % 2 == 0;
				light.AddComponent<RectLightComponent>(rect);
				if (shadowed)
					addBox({ -7.5f + 5.0f * static_cast<float>(index % 4), 0.5f, index < 4 ? -3.0f : 3.0f }, glm::vec3(1.0f));
			}
			const SceneCamera camera = LookAt(glm::vec3(9.5f, 2.6f, 9.5f), glm::vec3(-2.0f, 0.5f, -2.0f), static_cast<float>(c_Width4K) / static_cast<float>(c_Height4K));
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Width4K, c_Height4K);
			const std::string key = shadowed ? "PerfGPU.Renderer.AreaShadows4" : "PerfGPU.Renderer.AreaLights8";
			std::vector<std::string> keys = { key };
			if (measuresGPU)
				keys.push_back(key + "GPU");
			Perf::CheckBudgetsConfirmed(keys, [&]
			{
				const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, camera,
					shadowed ? "a room under eight rect lights, four shadowed, at 4K High" : "a room under eight rect lights at 4K High");
				const SceneRendererStats& stats = renderer.GetStats();
				CHECK(GetLightCounts(renderer).AreaLights == 8);
				CHECK(stats.AreaShadowMasks == (shadowed ? 4u : 0u));
				Perf::MetricValues values { { key, measurement.CPU.MedianMs } };
				if (measuresGPU)
					values.emplace(key + "GPU", Perf::MeasureGPU(measurement));
				return values;
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Render cost of a room under eight caged pendant lamps at 1080p High, with the fixed and the soft filter")
	{
		// A 16 x 8 m room, 3 m high, of matte walls with a crate under each of eight pendant lamps (bulbs of 5 cm radius at 2.4 m,
		// a shade 15 cm above and four bars 9 cm around them, as Room 1's), every lamp casting shadows, seen whole from a corner
		// at 1920 x 1080 and High, its views cached once drawn. PendantLamps8Fixed: the fixed filter (Low and Medium's).
		// PendantLamps8Soft: High's LightSize filter, so the frame pays the eight lamps' soft masks
		// (GPU.ScreenShadows), whose evaluation reaches across the shade's wide penumbra.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		constexpr uint32_t c_Width1080 = 1920;
		constexpr uint32_t c_Height1080 = 1080;
		const bool measuresGPU = Perf::MeasuresGPU();
		for (const bool soft : { false, true })
		{
			CAPTURE(soft);
			Scene scene(soft ? "PendantLamps8Soft" : "PendantLamps8Fixed");
			AddNeutralPostProcess(scene);
			scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
			MaterialProperties matte;
			matte.BaseColor = glm::vec4(0.7f, 0.68f, 0.65f, 1.0f);
			matte.Roughness = 0.8f;
			const AssetHandle material = assets.AddMaterial(matte);
			const auto addBox = [&](const glm::vec3& center, const glm::vec3& size)
			{
				AddMesh(scene, BuiltinAssets::CubeMesh, material, center, "Box").GetComponent<TransformComponent>().Scale = size;
			};
			addBox({ 0.0f, -0.1f, 0.0f }, { 16.0f, 0.2f, 8.0f });
			addBox({ 0.0f, 3.1f, 0.0f }, { 16.0f, 0.2f, 8.0f });
			addBox({ -8.1f, 1.5f, 0.0f }, { 0.2f, 3.0f, 8.0f });
			addBox({ 8.1f, 1.5f, 0.0f }, { 0.2f, 3.0f, 8.0f });
			addBox({ 0.0f, 1.5f, -4.1f }, { 16.0f, 3.0f, 0.2f });
			addBox({ 0.0f, 1.5f, 4.1f }, { 16.0f, 3.0f, 0.2f });
			for (int index = 0; index < 8; index++)
			{
				const glm::vec3 bulb(-6.0f + 4.0f * static_cast<float>(index % 4), 2.4f, index < 4 ? -2.0f : 2.0f);
				addBox(bulb + glm::vec3(0.0f, 0.15f, 0.0f), { 0.5f, 0.03f, 0.5f });
				for (const glm::vec2& bar : { glm::vec2(0.09f, 0.0f), glm::vec2(-0.09f, 0.0f), glm::vec2(0.0f, 0.09f), glm::vec2(0.0f, -0.09f) })
					addBox(bulb + glm::vec3(bar.x, 0.0f, bar.y), { 0.01f, 0.3f, 0.01f });
				addBox({ bulb.x + 0.8f, 0.4f, bulb.z + 0.5f }, glm::vec3(0.8f));
				Entity lamp = AddPointLight(scene, bulb, glm::vec3(1.0f, 0.85f, 0.7f), 60.0f, 8.0f);
				PointLightComponent& light = lamp.GetComponent<PointLightComponent>();
				light.CastShadows = true;
				light.SourceRadius = 0.05f;
				lamp.MarkModified<PointLightComponent>();
			}
			const SceneCamera camera = LookAt(glm::vec3(7.5f, 2.2f, 3.6f), glm::vec3(-3.0f, 0.8f, -1.5f), static_cast<float>(c_Width1080) / static_cast<float>(c_Height1080));
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
			specification.Quality.LocalShadowSoftness = soft ? LocalShadowFilter::LightSize : LocalShadowFilter::Fixed;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Width1080, c_Height1080);
			const std::string key = soft ? "PerfGPU.Renderer.PendantLamps8Soft" : "PerfGPU.Renderer.PendantLamps8Fixed";
			std::vector<std::string> keys = { key };
			if (measuresGPU)
				keys.push_back(key + "GPU");
			Perf::CheckBudgetsConfirmed(keys, [&]
			{
				const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, camera,
					soft ? "a room under eight caged pendant lamps, soft filter, at 1080p High" : "a room under eight caged pendant lamps, fixed filter, at 1080p High");
				const SceneRendererStats& stats = renderer.GetStats();
				CHECK(stats.LocalShadowLights == 8);
				CHECK(stats.LocalShadowSoftLights == (soft ? 8u : 0u));
				CHECK(stats.LocalShadowSoftMasks == (soft ? 8u : 0u));
				Perf::MetricValues values { { key, measurement.CPU.MedianMs } };
				if (measuresGPU)
					values.emplace(key + "GPU", Perf::MeasureGPU(measurement));
				return values;
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Render cost of 100,000, 300,000 and 1,000,000 cubes and of 10,000 cubes with unique materials")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;

		for (const size_t count : { size_t(100'000), size_t(300'000), size_t(1'000'000) })
		{
			CAPTURE(count);
			Scene scene("Cubes");
			Perf::AddCameraAndLight(scene);
			Perf::CreateCubeGrid(scene, count);
			SceneRenderer renderer(Perf::MeasuredRendererSpecification());
			renderer.SetViewportSize(c_Width, c_Height);
			// The median frame (every attempt renders its own warm-up and measured frames); for 100,000 cubes also the GPU's
			// median busy time and what timing the GPU costs the CPU per frame (GPUProfiler's own time: writes, resolves). The
			// timer cost is the median frame's too: each frame writes and resolves the same timestamps, so a frame the machine
			// preempted says nothing about it. GPU metrics only on devices that write timestamps.
			const bool measuresGPU = Perf::MeasuresGPU();
			if (count == 100'000)
			{
				std::vector<std::string> keys = { "PerfGPU.Renderer.Render100kCubes", "PerfGPU.Renderer.GPUTimerCost" };
				if (measuresGPU)
					keys.push_back("PerfGPU.Renderer.Render100kCubesGPU");
				Perf::CheckBudgetsConfirmed(keys, [&]
				{
					const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(count), "100k cubes");
					CHECK(GetDrawnCounts(renderer).Instances == count);
					CHECK(renderer.GetStats().InstanceBytesUploaded == 0); // A still frame uploads nothing
					Perf::MetricValues values { { "PerfGPU.Renderer.Render100kCubes", measurement.CPU.MedianMs },
						{ "PerfGPU.Renderer.GPUTimerCost", measurement.TimerCost.MedianMs } };
					if (measuresGPU)
						values.emplace("PerfGPU.Renderer.Render100kCubesGPU", Perf::MeasureGPU(measurement));
					return values;
				});
				continue;
			}
			// A million: the GPU-driven path's CPU cost does not grow with the instances (its frames take their requests from
			// the GPU's visibility feedback); far ones below half a pixel are left out of the draws.
			if (count == 1'000'000)
			{
				std::vector<std::string> keys = { "PerfGPU.Renderer.Render1MCubes" };
				if (measuresGPU)
					keys.push_back("PerfGPU.Renderer.Render1MCubesGPU");
				Perf::CheckBudgetsConfirmed(keys, [&]
				{
					const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(count), "1M cubes");
					CHECK(GetDrawnCounts(renderer).VisibleProxies == count);
					CHECK(renderer.GetStats().InstanceBytesUploaded == 0);
					Perf::MetricValues values { { "PerfGPU.Renderer.Render1MCubes", measurement.CPU.MedianMs } };
					if (measuresGPU)
						values.emplace("PerfGPU.Renderer.Render1MCubesGPU", Perf::MeasureGPU(measurement));
					return values;
				});
				continue;
			}
			Perf::CheckBudgetConfirmed("PerfGPU.Renderer.Render300kCubes", [&]
			{
				const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(count), "300k cubes");
				CHECK(GetDrawnCounts(renderer).Instances == count);
				CHECK(renderer.GetStats().InstanceBytesUploaded == 0); // A still frame uploads nothing
				return measurement.CPU.MedianMs;
			});
		}

		std::vector<AssetHandle> materials;
		for (uint32_t index = 0; index < 10'000; index++)
		{
			MaterialProperties properties;
			properties.BaseColor = glm::vec4(static_cast<float>(index % 101) / 100.0f, 0.5f, static_cast<float>(index % 37) / 36.0f, 1.0f);
			materials.push_back(assets.AddMaterial(properties));
		}
		Scene scene("Materials");
		Perf::AddCameraAndLight(scene);
		Perf::CreateCubeGrid(scene, materials.size(), materials);
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(c_Width, c_Height);
		// The median frame, and the opaque draws of the last one (the GPU's on the GPU-driven path): batching is material-free,
		// so the 10,000 materials share the draws of the cube's pipeline state (a count, the same in every frame).
		Perf::CheckBudgetsConfirmed({ "PerfGPU.Renderer.Render10kMaterials", "PerfGPU.Renderer.Render10kMaterials.OpaqueDrawCalls" }, [&]
		{
			const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(materials.size()), "10k materials");
			CHECK(renderer.GetStats().Materials == materials.size());
			return Perf::MetricValues { { "PerfGPU.Renderer.Render10kMaterials", measurement.CPU.MedianMs },
				{ "PerfGPU.Renderer.Render10kMaterials.OpaqueDrawCalls", static_cast<double>(GetDrawnCounts(renderer).Draws) } };
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Render cost of 100,000 cubes in an editor view that leaves out what is hidden for editing, on both paths")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		// Render100kCubes' scene in a Scene view's renderer, which always asks to leave out what is hidden for editing
		// (SceneRenderOptions::ExcludeProxyBits): with nothing hidden (the mask is then free: no proxy has the bit) and with
		// one cube in a hundred hidden, on the GPU-driven path and on the CPU's (GPUDrivenMode::Off). Provisional: the
		// reference machine sets the budgets.
		constexpr size_t c_Count = 100'000;
		Scene scene("EditorHiddenCubes");
		Perf::AddCameraAndLight(scene);
		const std::vector<Entity> cubes = Perf::CreateCubeGrid(scene, c_Count);
		RenderScene& renderScene = RenderScene::Get(scene);
		const SceneCamera camera = GridView(c_Count);
		SceneRenderOptions options;
		options.ExcludeProxyBits = ProxyVisibilityBits::EditorHidden;
		const bool measuresGPU = Perf::MeasuresGPU();
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.GPUDriven = mode;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Width, c_Height);
			for (const bool hiding : { false, true })
			{
				CAPTURE(hiding);
				for (size_t index = 0; index < cubes.size(); index += 100)
					renderScene.SetVisibilityBits(cubes[index].GetHandle(), hiding ? ProxyVisibilityBits::EditorHidden : 0u);
				const size_t hidden = hiding ? (c_Count + 99) / 100 : 0;
				const std::string key = std::string("PerfGPU.Renderer.Render100kCubesEditorHidden") + (mode == GPUDrivenMode::Off ? "CPUPath" : "")
					+ (hiding ? "1Percent" : "");
				std::vector<std::string> keys = { key };
				if (measuresGPU)
					keys.push_back(key + "GPU");
				Perf::CheckBudgetsConfirmed(keys, [&]
				{
					MoveInstancedMeshes(scene);
					const Perf::FrameMeasurement measurement = Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, [&]
					{
						REQUIRE(renderer.Render(scene, camera, nullptr, options));
					});
					MESSAGE(key, ": ", measurement.CPU.MedianMs, " ms median, GPU ", measurement.GPU ? measurement.GPU->MedianMs : 0.0, " ms busy (",
						std::string(renderer.GetStats().GPUDriven ? "GPU-driven, " : "CPU path, "), hidden, " hidden)");
					CHECK(renderer.GetStats().GPUDriven == (mode != GPUDrivenMode::Off));
					CHECK(GetDrawnCounts(renderer).Instances == c_Count - hidden);
					Perf::MetricValues values { { key, measurement.CPU.MedianMs } };
					if (measuresGPU)
						values.emplace(key + "GPU", Perf::MeasureGPU(measurement));
					return values;
				});
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Main-thread cost of hiding and showing 10,000 of 100,000 cubes, and of the frame that follows")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		// Hide (H) on a tenth of Render100kCubes' scene, then showing it again: the marking (RenderScene::SetVisibilityBits
		// on each entity) and the next frame of a Scene view and of a Game view beside it (which excludes nothing), whose GPU
		// copy uploads only the changed bits. Provisional: the reference machine sets the budgets.
		constexpr size_t c_Count = 100'000;
		constexpr size_t c_Hidden = 10'000;
		Scene scene("HideTenth");
		Perf::AddCameraAndLight(scene);
		const std::vector<Entity> cubes = Perf::CreateCubeGrid(scene, c_Count);
		RenderScene& renderScene = RenderScene::Get(scene);
		const SceneCamera camera = GridView(c_Count);
		SceneRenderer sceneView(Perf::MeasuredRendererSpecification());
		SceneRenderer gameView(Perf::MeasuredRendererSpecification());
		sceneView.SetViewportSize(c_Width, c_Height);
		gameView.SetViewportSize(c_Width, c_Height);
		SceneRenderOptions editorOptions;
		editorOptions.ExcludeProxyBits = ProxyVisibilityBits::EditorHidden;
		const auto frame = [&]()
		{
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			REQUIRE(sceneView.Render(scene, camera, nullptr, editorOptions));
			REQUIRE(gameView.Render(scene, camera));
			gpu.GetDevice().EndFrame();
		};
		for (int warmup = 0; warmup < c_WarmupFrames; warmup++)
			frame();
		const std::string key = "PerfGPU.Renderer.Hide10kOf100k";
		Perf::CheckBudgetsConfirmed({ key, key + "Frame" }, [&]
		{
			std::vector<double> marking;
			std::vector<double> frames;
			for (int round = 0; round < 10; round++)
			{
				const bool hiding = round % 2 == 0;
				const auto start = std::chrono::steady_clock::now();
				for (size_t index = 0; index < c_Hidden; index++)
					renderScene.SetVisibilityBits(cubes[index * (c_Count / c_Hidden)].GetHandle(), hiding ? ProxyVisibilityBits::EditorHidden : 0u);
				marking.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
				const auto frameStart = std::chrono::steady_clock::now();
				frame();
				frames.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frameStart).count());
				// The scene view's GPU copy took the bits alone (the game view shares the copy): no record, 4 bytes a proxy over
				// the changed range (changes a few proxies apart merge into one copy).
				CHECK(sceneView.GetStats().ProxyBytesUploaded == 0);
				CHECK(sceneView.GetStats().VisibilityBytesUploaded >= c_Hidden * sizeof(uint32_t));
				CHECK(sceneView.GetStats().VisibilityBytesUploaded <= c_Count * sizeof(uint32_t));
				CHECK(GetDrawnCounts(sceneView).Instances == (hiding ? c_Count - c_Hidden : c_Count));
				CHECK(GetDrawnCounts(gameView).Instances == c_Count);
			}
			std::sort(marking.begin(), marking.end());
			std::sort(frames.begin(), frames.end());
			MESSAGE(key, ": marking ", marking[marking.size() / 2], " ms median, ", marking.back(), " ms slowest; the frame after (both views) ",
				frames[frames.size() / 2], " ms median, ", frames.back(), " ms slowest");
			return Perf::MetricValues { { key, marking[marking.size() / 2] }, { key + "Frame", frames[frames.size() / 2] } };
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("32,768 moving cubes cost a step frame's proxy work in every interpolated frame")
	{
		// The cube grid, each cube moved every fixed step (1/64 s) as physics writes its poses back, under the sun's shadows. A
		// frame of the harness (the scene's update, the render scene's sync, the render) that runs a step without
		// interpolation (0.7.0's busiest frame), against frames of 1/1024 s with it, whose median is a frame without a step
		// (15 of 16): every such frame now places every moving proxy, as a step frame did.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		ScopedFixedMover moverScope;
		constexpr size_t c_Count = 32'768;
		Scene scene("Moving cubes");
		scene.GetSettings().FixedTimestep = 1.0f / 64.0f;
		Perf::AddCameraAndLight(scene);
		std::mt19937 random(32);
		std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
		for (const Entity cube : Perf::CreateCubeGrid(scene, c_Count))
			AddFixedMover(scene, cube, glm::vec3(unit(random), 0.0f, unit(random)) * 0.5f, unit(random));
		scene.OnRuntimeStart();
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(c_Width, c_Height);
		const SceneCamera camera = GridView(c_Count);
		Perf::CheckBudgetsConfirmed({ "PerfGPU.Renderer.StepFrame32k", "PerfGPU.Renderer.InterpolatedFrame32k", "PerfGPU.Renderer.InterpolatedFrame32k.StepRatio" }, [&]
		{
			scene.SetInterpolation(false);
			const Perf::FrameMeasurement stepping = Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, [&]
			{
				scene.OnUpdateRuntime(Timestep(1.0f / 64.0f));
				REQUIRE(renderer.Render(scene, camera));
			});
			scene.SetInterpolation(true);
			const Perf::FrameMeasurement interpolated = Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, [&]
			{
				scene.OnUpdateRuntime(Timestep(1.0f / 1024.0f));
				REQUIRE(renderer.Render(scene, camera));
			});
			CHECK(scene.GetInterpolationStats().Blended == c_Count);
			if (stepping.GPU && interpolated.GPU)
				MESSAGE("GPU busy: ", stepping.GPU->MedianMs, " ms a step frame, ", interpolated.GPU->MedianMs, " ms an interpolated frame");
			return Perf::MetricValues { { "PerfGPU.Renderer.StepFrame32k", stepping.CPU.MedianMs },
				{ "PerfGPU.Renderer.InterpolatedFrame32k", interpolated.CPU.MedianMs },
				{ "PerfGPU.Renderer.InterpolatedFrame32k.StepRatio", interpolated.CPU.MedianMs / stepping.CPU.MedianMs } };
		});
		scene.OnRuntimeStop();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Starting play on 1,000,000 rendered cubes clones their render scene and its GPU copy")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		constexpr size_t c_Count = 1'000'000;
		Ref<Scene> source = CreateRef<Scene>("Cubes");
		Perf::AddCameraAndLight(*source);
		Perf::CreateCubeGrid(*source, c_Count);
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(c_Width, c_Height);
		const SceneCamera camera = GridView(c_Count);
		// The copy hook's time in Scene::Copy (the render scene's clone), and what the copy's first Render costs beyond the
		// source's median Render (its GPU copy cloned on the GPU, no proxy built or uploaded).
		Perf::CheckBudgetConfirmed("PerfGPU.Renderer.PlayStartRender1MCubes", [&]
		{
			const Perf::FrameMeasurement steady = MeasureRender(gpu, renderer, *source, camera, "1M cubes before play");
			Ref<Scene> copy = Scene::Copy(source);
			const RenderScene* clone = RenderScene::Find(*copy);
			REQUIRE(clone != nullptr);
			const double hookMs = clone->GetStats().CloneMs;
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			const auto start = std::chrono::steady_clock::now();
			REQUIRE(renderer.Render(*copy, camera));
			const double firstMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			gpu.GetDevice().EndFrame();
			CHECK(renderer.GetStats().ProxyBytesUploaded == 0);
			CHECK(renderer.GetStats().ProxyUpdates == 0);
			MESSAGE("Play start of 1M cubes: clone ", hookMs, " ms, first Render ", firstMs, " ms (", steady.CPU.MedianMs, " ms before)");
			Scene::ReleaseInBackground(std::move(copy));
			return hookMs + std::max(0.0, firstMs - steady.CPU.MedianMs);
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Render cost of 10,000 distinct meshes")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		constexpr size_t c_Count = 10'000;
		Scene scene("UniqueMeshes");
		Perf::AddCameraAndLight(scene);
		Perf::CreateUniqueMeshGrid(scene, assets, c_Count);
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(c_Width, c_Height);
		// The median Render (extraction, recording and submitting) and the draws the CPU recorded: the meshes share the
		// geometry pool's buffers, so draws follow pipeline states (buckets), not meshes.
		Perf::CheckBudgetsConfirmed({ "PerfGPU.Renderer.Render10kUniqueMeshes", "PerfGPU.Renderer.Render10kUniqueMeshes.DrawCommands" }, [&]
		{
			const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(c_Count), "10k unique meshes");
			const SceneRendererStats& stats = renderer.GetStats();
			const DrawnCounts drawn = GetDrawnCounts(renderer);
			CHECK(drawn.Instances == c_Count);
			MESSAGE("10k unique meshes: ", drawn.Draws, " draws, ", drawn.ShadowDraws, " shadow draws, ", stats.DrawCommands, " draw commands");
			return Perf::MetricValues { { "PerfGPU.Renderer.Render10kUniqueMeshes", measurement.CPU.MedianMs },
				{ "PerfGPU.Renderer.Render10kUniqueMeshes.DrawCommands", static_cast<double>(stats.DrawCommands) } };
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Render cost of 100,000 cubes with temporal anti-aliasing")
	{
		// The default TAA preset, Sharp (provisional: the reference machine sets the budgets).
		MeasureTemporalCubes(TemporalAntiAliasingPreset::Sharp, "PerfGPU.Renderer.Render100kCubesTAA");
	}

	TEST_CASE("Render cost of 100,000 cubes with temporal anti-aliasing's Original preset")
	{
		// The first TAA, without Sharp's techniques: what Sharp costs against it (provisional).
		MeasureTemporalCubes(TemporalAntiAliasingPreset::Original, "PerfGPU.Renderer.Render100kCubesTAAOriginal");
	}

	TEST_CASE("Render cost of 100,000 cubes with temporal anti-aliasing and screen-space reflections")
	{
		// Render100kCubesTAA's scene with screen-space reflections traced from every surface: the prepass's surface target, the
		// half-resolution trace (GPU.Reflections) and the forward pass's lookups, against Render100kCubesTAA (provisional: the
		// reference machine sets the budgets).
		MeasureTemporalCubes(TemporalAntiAliasingPreset::Sharp, "PerfGPU.Renderer.SSR", true);
	}

	TEST_CASE("The post chain's cost at 3840x2160")
	{
		// GPU.Post with every post effect at its default and a grading, the camera still (provisional: the reference machine
		// sets the budget).
		MeasurePostStage4K("PerfGPU.Renderer.Post4K", "GPU.Post", false, 0.0f);
	}

	TEST_CASE("Global illumination's cost at 3840x2160")
	{
		// Experimental, asked at High: the GI's own stage and the forward pass with the field's gather, in the sun room and the
		// yard (measured on the reference machine, 2026-12-04: 4.40 and 1.13 ms in the sun room, 4.37 and 0.875 ms in the yard; the
		// budgets. With the sub-voxel cells, the whole cycles and the fine step through level 1, 2026-12-17, the medians of five
		// runs: 5.23 and 1.26 ms in the sun room, 5.32 and 1.00 ms in the yard; main's binary 2026-12-15: 4.10 and 4.39 ms).
		MeasureGlobalIllumination4K("PerfGPU.Renderer.GlobalIllumination4KSunRoom", false);
		MeasureGlobalIllumination4K("PerfGPU.Renderer.GlobalIllumination4KYard", true);
	}

	TEST_CASE("Ultra global illumination's cost at 3840x2160")
	{
		// The High preset with Ultra's global illumination (High's and the near probes) in the sun room (measured on the reference
		// machine, 2026-12-04: 7.16 ms, the forward pass 2.10 ms; the budget's measurement. With the sub-voxel cells, the whole
		// cycles and the fine step through level 1, 2026-12-17, the medians of five runs: 8.10 ms, the forward pass 2.27 ms; the
		// yard 8.09 ms; main's binary 2026-12-15: 6.61 and 6.94 ms).
		MeasureGlobalIllumination4K("PerfGPU.Renderer.GlobalIllumination4KSunRoomUltra", false, GlobalIlluminationLevel::Ultra);
		MeasureGlobalIllumination4K("PerfGPU.Renderer.GlobalIllumination4KYardUltra", true, GlobalIlluminationLevel::Ultra);
	}

	TEST_CASE("Traced global illumination's cost at 3840x2160")
	{
		// What lasts, once each level's stage has come to rest (RunUntilTracedStageRests). Measured on the reference machine,
		// 2026-12-25, the medians of three runs: 1.99 ms in the sun room and 1.98 in the yard (3.51 to 3.56 in the first seconds),
		// Ultra's 3.54, Low's 0.37. On 2026-12-28, with the rays' starts and longer intervals: 2.09, 2.11, 3.81 and 0.38 (the code
		// before them the same day 2.07, 2.07, 3.85 and 0.40).
		MeasureGlobalIllumination4K("PerfGPU.Renderer.GlobalIllumination4KSunRoomTraced", false, GlobalIlluminationLevel::HighTraced);
		MeasureGlobalIllumination4K("PerfGPU.Renderer.GlobalIllumination4KYardTraced", true, GlobalIlluminationLevel::HighTraced);
		MeasureGlobalIllumination4K("PerfGPU.Renderer.GlobalIllumination4KSunRoomUltraTraced", false, GlobalIlluminationLevel::UltraTraced);
		MeasureGlobalIllumination4K("PerfGPU.Renderer.GlobalIlluminationLowTraced4K", false, GlobalIlluminationLevel::LowTraced);
	}

	TEST_CASE("Traced global illumination's cost at 3840x2160 while the sun turns")
	{
		// A sun dragged, or a day of a few minutes: the histories are short and the rays more (GlobalIllumination::GetRayBoost).
		MeasureGlobalIllumination4K("PerfGPU.Renderer.GlobalIllumination4KSunRoomTracedBoosted", false, GlobalIlluminationLevel::HighTraced, 0.1f);
		MeasureGlobalIllumination4K("PerfGPU.Renderer.GlobalIllumination4KSunRoomUltraTracedBoosted", false, GlobalIlluminationLevel::UltraTraced, 0.1f);
	}

	TEST_CASE("Low global illumination's cost at 3840x2160")
	{
		// The High preset with Low's global illumination in the sun room: the layout graphics cards get that High's is too dear
		// for. Measured on the reference machine, 2026-12-22, the medians of five runs: 1.20 ms, a quarter of High's 5.01, and
		// the forward pass 1.71 ms against High's 1.26.
		MeasureGlobalIllumination4K("PerfGPU.Renderer.GlobalIlluminationLow4K", false, GlobalIlluminationLevel::Low);
	}

	TEST_CASE("Global illumination's bounces' cost at 3840x2160")
	{
		MeasureGlobalIlluminationBounces4K();
	}

	TEST_CASE("Global illumination's moving objects' cost at 3840x2160")
	{
		MeasureGlobalIlluminationMovers4K();
	}

	TEST_CASE("Traced global illumination's moving objects', characters' and lamps' cost at 3840x2160")
	{
		MeasureTracedGlobalIlluminationMovers4K();
	}

	TEST_CASE("The global illumination's sub-voxel cells' cost at 3840x2160")
	{
		MeasureGlobalIlluminationCells4K();
	}

	TEST_CASE("Motion blur's cost at 3840x2160")
	{
		// GPU.MotionBlur at High (12 samples) with the camera turning 16 pixels a frame, and still: the tile passes and the
		// gather's copy of every pixel (provisional: the reference machine sets the budgets).
		MeasurePostStage4K("PerfGPU.Renderer.MotionBlur4K", "GPU.MotionBlur", true, 16.0f);
		MeasurePostStage4K("PerfGPU.Renderer.MotionBlur4KStill", "GPU.MotionBlur", true, 0.0f);
	}

	TEST_CASE("Morphological anti-aliasing's cost at 3840x2160")
	{
		// GPU.Post with morphological anti-aliasing instead of TAA: the tone mapping into the 10-bit image, the edges, the blend
		// weights and the blend, beside Post4K's TAA (provisional: the reference machine sets the budget).
		MeasurePostStage4K("PerfGPU.Renderer.Morphological4K", "GPU.Post", false, 0.0f, std::nullopt, AntiAliasingMode::Morphological);
	}

	TEST_CASE("Depth of field's cost at 3840x2160")
	{
		// GPU.DepthOfField at its worst: a 100 mm sensor's f/1.4 lens of the grid view focused 2 m away, so the whole grid, hundreds
		// of meters off, blurs at the largest circle (2% of the height) and every pixel gathers (provisional: the reference
		// machine sets the budget).
		CameraLens lens;
		lens.SensorHeight = 100.0f;
		lens.FocalLength = 0.5f * lens.SensorHeight / std::tan(glm::radians(30.0f));
		lens.FNumber = 1.4f;
		lens.FocusDistance = 2.0f;
		REQUIRE(lens.GetCircleOfConfusionScale(2160.0f) > RenderData::c_DepthOfFieldMaxDiameter * 2160.0f);
		MeasurePostStage4K("PerfGPU.Renderer.DepthOfField4K", "GPU.DepthOfField", false, 0.0f, lens);
	}

	TEST_CASE("Render cost of 100,000 cubes in height fog")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		// Render100kCubes' scene with the default height fog over it: its integral, phase function and inscattering in every
		// pixel the forward pass shades, against Render100kCubes (provisional: the reference machine sets the budgets).
		constexpr size_t c_Count = 100'000;
		Scene scene("FoggyCubes");
		Perf::AddCameraAndLight(scene);
		Perf::CreateCubeGrid(scene, c_Count);
		scene.CreateEntity("Height Fog").AddComponent<HeightFogComponent>();
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(c_Width, c_Height);
		const bool measuresGPU = Perf::MeasuresGPU();
		std::vector<std::string> keys = { "PerfGPU.Renderer.HeightFog" };
		if (measuresGPU)
			keys.push_back("PerfGPU.Renderer.HeightFogGPU");
		Perf::CheckBudgetsConfirmed(keys, [&]
		{
			const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(c_Count), "100k cubes in height fog");
			CHECK(GetDrawnCounts(renderer).Instances == c_Count);
			CHECK(renderer.GetStats().HeightFog);
			Perf::MetricValues values { { "PerfGPU.Renderer.HeightFog", measurement.CPU.MedianMs } };
			if (measuresGPU)
				values.emplace("PerfGPU.Renderer.HeightFogGPU", Perf::MeasureGPU(measurement));
			return values;
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Render cost of 100,000 cubes under 16 reflection probes")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		// Render100kCubes' scene under 16 reflection probes tiling the grid, each with a capture of its own, all converted before
		// the measurement: the forward pass's box tests and lookups in every pixel, against Render100kCubes (provisional: the
		// reference machine sets the budgets).
		constexpr size_t c_Count = 100'000;
		constexpr int c_ProbesPerSide = 4;
		Scene scene("ProbedCubes");
		Perf::AddCameraAndLight(scene);
		Perf::CreateCubeGrid(scene, c_Count);
		const float side = static_cast<float>(std::ceil(std::sqrt(static_cast<double>(c_Count)))) * Perf::c_GridSpacing;
		const float cell = side / static_cast<float>(c_ProbesPerSide);
		for (int z = 0; z < c_ProbesPerSide; z++)
		{
			for (int x = 0; x < c_ProbesPerSide; x++)
			{
				const float shade = 0.2f + 0.05f * static_cast<float>(z * c_ProbesPerSide + x);
				Entity probe = scene.CreateEntity("Probe");
				probe.GetComponent<TransformComponent>().Translation = glm::vec3((static_cast<float>(x) + 0.5f) * cell - side * 0.5f, 0.0f,
					(static_cast<float>(z) + 0.5f) * cell - side * 0.5f);
				ReflectionProbeComponent& component = probe.AddComponent<ReflectionProbeComponent>();
				component.Capture = assets.Add(CreateEnvironmentTexture(glm::vec3(shade, shade, 1.0f), glm::vec3(0.1f)), "Capture");
				component.Extents = glm::vec3(cell * 0.6f, 20.0f, cell * 0.6f);
				component.BlendDistance = cell * 0.1f;
			}
		}
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(c_Width, c_Height);
		const SceneCamera camera = GridView(c_Count);
		const bool measuresGPU = Perf::MeasuresGPU();
		const auto measure = [&](const std::string& key, const char* name, uint32_t roomLights)
		{
			// The first frame asks for the captures; then a conversion or two a frame.
			REQUIRE(renderer.Render(scene, camera));
			for (int frame = 0; frame < 32 && renderer.GetStats().ReflectionProbes < c_ProbesPerSide * c_ProbesPerSide; frame++)
				REQUIRE(renderer.Render(scene, camera));
			REQUIRE(renderer.GetStats().ReflectionProbes == c_ProbesPerSide * c_ProbesPerSide);
			std::vector<std::string> keys = { key };
			if (measuresGPU)
				keys.push_back(key + "GPU");
			Perf::CheckBudgetsConfirmed(keys, [&]
			{
				const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, camera, name);
				CHECK(GetDrawnCounts(renderer).Instances == c_Count);
				CHECK(renderer.GetStats().ReflectionProbes == c_ProbesPerSide * c_ProbesPerSide);
				CHECK(renderer.GetStats().RoomLights == roomLights);
				CHECK(renderer.GetStats().ReflectionProbeConversions == 0);
				Perf::MetricValues values { { key, measurement.CPU.MedianMs } };
				if (measuresGPU)
					values.emplace(key + "GPU", Perf::MeasureGPU(measurement));
				return values;
			});
		};
		measure("PerfGPU.Renderer.ReflectionProbes16", "100k cubes under 16 reflection probes", 0);
		// The same probes as rooms lit by place (ReflectionProbeComponent::RoomLight): six more lookups a probe and pixel.
		const AssetHandle roomLight = assets.Add(CreateRoomLight([](const glm::vec3& place, uint32_t) { return glm::vec3(1.0f + 0.3f * place.x); }), "RoomLight");
		for (auto [entity, component] : scene.GetRegistry().view<ReflectionProbeComponent>().each())
		{
			component.Room = true;
			component.RoomLight = roomLight;
		}
		measure("PerfGPU.Renderer.RoomLights16", "100k cubes in 16 rooms lit by place", c_ProbesPerSide * c_ProbesPerSide);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("GPU time of the frames that convert six reflection probes, at 128 and 256 texels per face")
	{
		// Six captures of the bakes' size (1024x512, with their levels) in view, converted with SpreadLightingUpdates (two a frame)
		// and screen-space reflections off, so GPU.Reflections holds only the conversions: its largest frame, at Medium's 128 and
		// High's 256 texels per face (RendererQualitySettings::ReflectionProbeResolution; provisional).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		constexpr int c_Probes = 6;
		const auto createCapture = [](float shade)
		{
			constexpr uint32_t c_CaptureWidth = 1024;
			constexpr uint32_t c_CaptureHeight = 512;
			TextureMip level0;
			level0.Width = c_CaptureWidth;
			level0.Height = c_CaptureHeight;
			level0.Data.resize(static_cast<size_t>(c_CaptureWidth) * c_CaptureHeight * 8);
			for (uint32_t y = 0; y < c_CaptureHeight; y++)
			{
				for (uint32_t x = 0; x < c_CaptureWidth; x++)
				{
					const float value = shade * (0.5f + 0.5f * static_cast<float>((x / 32 + y / 32) % 2));
					const uint16_t texel[4] = { glm::packHalf1x16(value), glm::packHalf1x16(value), glm::packHalf1x16(1.0f), glm::packHalf1x16(1.0f) };
					std::memcpy(level0.Data.data() + (static_cast<size_t>(y) * c_CaptureWidth + x) * sizeof(texel), texel, sizeof(texel));
				}
			}
			std::vector<TextureMip> mips = { level0 };
			REQUIRE(TextureUtils::GenerateMips(mips, TextureFormat::RGBA16F, false));
			TextureSpecification specification;
			specification.Format = TextureFormat::RGBA16F;
			specification.Wrap = TextureWrap::Clamp;
			return Texture::Create(specification, std::move(mips));
		};
		const AssetHandle roomLight = assets.Add(CreateRoomLight([](const glm::vec3& place, uint32_t) { return glm::vec3(1.0f + 0.3f * place.x); }), "RoomLight");
		Scene scene("ProbeConversions");
		Perf::AddCameraAndLight(scene);
		for (int index = 0; index < c_Probes; index++)
		{
			Entity probe = scene.CreateEntity("Probe");
			probe.GetComponent<TransformComponent>().Translation = glm::vec3(static_cast<float>(index) * 3.0f - 7.5f, 0.0f, 0.0f);
			ReflectionProbeComponent& component = probe.AddComponent<ReflectionProbeComponent>();
			component.Capture = assets.Add(createCapture(0.2f + 0.1f * static_cast<float>(index)), "Capture");
			component.Extents = glm::vec3(1.4f);
			// A room's light by place is converted with its capture: the costlier kind of conversion.
			component.Room = true;
			component.RoomLight = roomLight;
		}
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 2.0f, 14.0f), glm::vec3(0.0f), static_cast<float>(c_Width) / static_cast<float>(c_Height));
		const bool measuresGPU = Perf::MeasuresGPU();
		const auto largestConversionFrame = [&](uint32_t resolution)
		{
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.Quality.ReflectionProbeResolution = resolution;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Width, c_Height);
			uint32_t converted = 0;
			Perf::MeasureFrames(gpu, 0, 6, [&]
			{
				REQUIRE(renderer.Render(scene, camera));
				converted += renderer.GetStats().ReflectionProbeConversions;
				CHECK(renderer.GetStats().ReflectionProbeConversions <= SceneRenderer::c_ReflectionProbeConversionsPerFrame);
			});
			CHECK(converted == static_cast<uint32_t>(c_Probes));
			CHECK(renderer.GetStats().ReflectionProbes == static_cast<uint32_t>(c_Probes));
			CHECK_FALSE(renderer.GetStats().ScreenSpaceReflections);
			double largest = 0.0;
			const FrameProfiler& profiler = FrameProfiler::Get();
			for (FrameStageID stage = 0; stage < profiler.GetStageCount(); stage++)
			{
				if (profiler.GetStageName(stage) != "GPU.Reflections")
					continue;
				for (uint32_t age = 0; age < profiler.GetRecordedFrameCount(); age++)
				{
					const FrameSample frame = profiler.GetFrame(age);
					if (frame.HasGPU)
						largest = std::max(largest, static_cast<double>(frame.GPUStageMs[stage]));
				}
			}
			MESSAGE(fmt::format("Probe conversions at {} texels per face: the largest frame's GPU.Reflections {:.3f} ms", resolution, largest));
			return largest;
		};
		if (!measuresGPU)
		{
			MESSAGE("No GPU timing on this device: nothing to measure");
			return;
		}
		Perf::CheckBudgetsConfirmed({ "PerfGPU.Renderer.ProbeConversion128MaxStageGPU", "PerfGPU.Renderer.ProbeConversion256MaxStageGPU" }, [&]
		{
			return Perf::MetricValues { { "PerfGPU.Renderer.ProbeConversion128MaxStageGPU", largestConversionFrame(128) },
				{ "PerfGPU.Renderer.ProbeConversion256MaxStageGPU", largestConversionFrame(256) } };
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Render cost of 100,000 cubes seen through glass")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		// Render100kCubes' scene through a glass pane over the whole view, near the camera: the scene-color copy and its levels,
		// and every pixel shaded as glass reading it, against Render100kCubes (provisional: the reference machine sets the
		// budgets).
		constexpr size_t c_Count = 100'000;
		Scene scene("GlassCubes");
		Perf::AddCameraAndLight(scene);
		Perf::CreateCubeGrid(scene, c_Count);
		const SceneCamera camera = GridView(c_Count);
		MaterialProperties glass;
		glass.BaseColor = glm::vec4(0.9f, 0.95f, 1.0f, 1.0f);
		glass.Roughness = 0.1f;
		glass.Transmission = 1.0f;
		glass.Thickness = 0.05f;
		glass.DoubleSided = true;
		{
			// A tenth of the way to the grid's center, facing the camera, larger than the view there.
			const float distance = glm::length(camera.Position) * 0.1f;
			const glm::vec3 forward = -glm::normalize(camera.Position);
			Entity pane = scene.CreateEntity("Pane");
			TransformComponent& transform = pane.GetComponent<TransformComponent>();
			transform.Translation = camera.Position + forward * distance;
			transform.Rotation = Math::LookRotation(forward);
			transform.Scale = glm::vec3(distance * 4.0f);
			MeshRendererComponent& meshRenderer = pane.AddComponent<MeshRendererComponent>();
			meshRenderer.Mesh = BuiltinAssets::QuadMesh;
			meshRenderer.Material = assets.AddMaterial(glass);
			meshRenderer.CastShadows = false;
		}
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(c_Width, c_Height);
		const bool measuresGPU = Perf::MeasuresGPU();
		std::vector<std::string> keys = { "PerfGPU.Renderer.Transmission" };
		if (measuresGPU)
			keys.push_back("PerfGPU.Renderer.TransmissionGPU");
		Perf::CheckBudgetsConfirmed(keys, [&]
		{
			const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, camera, "100k cubes through glass");
			CHECK(GetDrawnCounts(renderer).Instances == c_Count + 1);
			CHECK(renderer.GetStats().SceneColorCopies == 1u);
			Perf::MetricValues values { { "PerfGPU.Renderer.Transmission", measurement.CPU.MedianMs } };
			if (measuresGPU)
				values.emplace("PerfGPU.Renderer.TransmissionGPU", Perf::MeasureGPU(measurement));
			return values;
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Render cost of 100,000 cubes under the atmosphere, with a still sun and with a moving one over 256 and 512 prefiltered skies")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		// Render100kCubes' scene under the atmosphere (provisional: the reference machine sets the budgets). Still: its
		// background and the light through it, the tables computed once. Moving: the sun turns 0.1 degrees a frame, so the
		// sky-view table is computed every frame and the environment refreshes a step a frame, a new one every 0.5 degrees;
		// the slowest frame is the metric (a hitch is a maximum by nature: the refresh's costliest step).
		constexpr size_t c_Count = 100'000;
		Scene scene("AtmosphereCubes");
		Perf::AddCameraAndLight(scene);
		Perf::CreateCubeGrid(scene, c_Count);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().Source = SkyLightSource::Atmosphere;
		Entity sun;
		for (auto [entity, light] : scene.GetRegistry().view<DirectionalLightComponent>().each())
			sun = Entity(entity, &scene);
		REQUIRE(sun);
		sun.GetComponent<DirectionalLightComponent>().Intensity = 100000.0f;
		sun.MarkModified<DirectionalLightComponent>();
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(c_Width, c_Height);
		const bool measuresGPU = Perf::MeasuresGPU();
		std::vector<std::string> keys = { "PerfGPU.Renderer.Atmosphere", "PerfGPU.Renderer.AtmosphereSunMovingMaxFrame" };
		if (measuresGPU)
		{
			keys.push_back("PerfGPU.Renderer.AtmosphereGPU");
			keys.push_back("PerfGPU.Renderer.AtmosphereSunMovingMaxFrameGPU");
		}
		Perf::CheckBudgetsConfirmed(keys, [&]
		{
			const SceneCamera camera = GridView(c_Count);
			const Perf::FrameMeasurement still = MeasureRender(gpu, renderer, scene, camera, "100k cubes under the atmosphere");
			CHECK(GetDrawnCounts(renderer).Instances == c_Count);
			CHECK(renderer.GetStats().Atmosphere);
			CHECK(renderer.GetStats().AtmosphereSkyViewUpdates == 0);

			float angle = -50.0f;
			uint32_t refreshSteps = 0;
			uint32_t updates = 0;
			const Perf::FrameMeasurement moving = Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, [&]
			{
				angle -= 0.1f;
				sun.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(angle), glm::vec3(1.0f, 0.0f, 0.0f));
				sun.MarkModified<TransformComponent>();
				REQUIRE(renderer.Render(scene, camera));
				refreshSteps += renderer.GetStats().EnvironmentRefreshSteps;
				updates += renderer.GetStats().EnvironmentUpdates;
			});
			MESSAGE("100k cubes under the atmosphere with the sun moving: ", moving.CPU.MaxMs, " ms slowest frame, GPU ", moving.GPU ? moving.GPU->MaxMs : 0.0,
				" ms slowest busy; ", refreshSteps, " refresh steps, ", updates, " new environments");
			CHECK(updates > 0);
			Perf::MetricValues values { { "PerfGPU.Renderer.Atmosphere", still.CPU.MedianMs },
				{ "PerfGPU.Renderer.AtmosphereSunMovingMaxFrame", moving.CPU.MaxMs } };
			if (measuresGPU)
			{
				values.emplace("PerfGPU.Renderer.AtmosphereGPU", Perf::MeasureGPU(still));
				Perf::MeasureGPU(moving); // Checks that its frames' times arrived
				values.emplace("PerfGPU.Renderer.AtmosphereSunMovingMaxFrameGPU", moving.GPU->MaxMs);
			}
			return values;
		});

		// The moving sun again with High's prefiltered sky (RendererQualitySettings::EnvironmentResolution 512, the other knobs
		// Medium's so the environment's refresh is all that differs): its costliest step filters a 512 level.
		SceneRendererSpecification fineSky = Perf::MeasuredRendererSpecification();
		fineSky.Quality.EnvironmentResolution = 512;
		SceneRenderer fineRenderer(fineSky);
		fineRenderer.SetViewportSize(c_Width, c_Height);
		std::vector<std::string> fineKeys = { "PerfGPU.Renderer.AtmosphereSunMovingMaxFrameHigh" };
		if (measuresGPU)
			fineKeys.push_back("PerfGPU.Renderer.AtmosphereSunMovingMaxFrameHighGPU");
		Perf::CheckBudgetsConfirmed(fineKeys, [&]
		{
			MoveInstancedMeshes(scene);
			const SceneCamera camera = GridView(c_Count);
			float angle = -50.0f;
			uint32_t updates = 0;
			const Perf::FrameMeasurement moving = Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, [&]
			{
				angle -= 0.1f;
				sun.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(angle), glm::vec3(1.0f, 0.0f, 0.0f));
				sun.MarkModified<TransformComponent>();
				REQUIRE(fineRenderer.Render(scene, camera));
				updates += fineRenderer.GetStats().EnvironmentUpdates;
			});
			MESSAGE("100k cubes under the atmosphere with the sun moving, a 512 prefiltered sky: ", moving.CPU.MaxMs, " ms slowest frame, GPU ",
				moving.GPU ? moving.GPU->MaxMs : 0.0, " ms slowest busy; ", updates, " new environments");
			CHECK(updates > 0);
			CHECK(fineRenderer.GetStats().Quality.EnvironmentResolution == 512u);
			Perf::MetricValues values { { "PerfGPU.Renderer.AtmosphereSunMovingMaxFrameHigh", moving.CPU.MaxMs } };
			if (measuresGPU)
			{
				Perf::MeasureGPU(moving); // Checks that its frames' times arrived
				values.emplace("PerfGPU.Renderer.AtmosphereSunMovingMaxFrameHighGPU", moving.GPU->MaxMs);
			}
			return values;
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Render cost of 100,000 cubes under 64 shadowed point lights at High, every view drawn each frame and cached")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		// The 16-light case's scene under 64 shadowed point lights, 8 by 8 over the grid, at the High preset (64 shadowed lights,
		// 24 views a frame; provisional: the reference machine sets the budgets): uncached, all 384 views drawn and culled every
		// frame, and cached, a still scene's steady state.
		constexpr size_t c_Count = 100'000;
		Scene scene("ShadowedLampCubes64");
		Perf::AddCameraAndLight(scene);
		Perf::CreateCubeGrid(scene, c_Count);
		Perf::CreateShadowedLampGrid(scene, 64, 30.0f);
		const bool measuresGPU = Perf::MeasuresGPU();
		for (const bool cached : { false, true })
		{
			CAPTURE(cached);
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
			specification.CacheLocalShadows = cached;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Width, c_Height);
			const std::string key = cached ? "PerfGPU.Renderer.LocalShadows64LightsHighCached" : "PerfGPU.Renderer.LocalShadows64LightsHigh";
			std::vector<std::string> keys = { key };
			if (measuresGPU)
				keys.push_back(key + "GPU");
			Perf::CheckBudgetsConfirmed(keys, [&]
			{
				const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(c_Count),
					cached ? "100k cubes under 64 cached shadowed lamps at High" : "100k cubes under 64 shadowed lamps at High, every view drawn");
				const SceneRendererStats& stats = renderer.GetStats();
				CHECK(stats.LocalShadowLights == 64);
				CHECK(stats.LocalShadowViewsDrawn == (cached ? 0u : 384u));
				std::string stages;
				for (const GPUStageTime& stage : renderer.GetGPUStats().StageMs)
					stages += fmt::format(" {} {:.3f} ms", FrameProfiler::Get().GetStageName(stage.Stage), stage.Milliseconds);
				MESSAGE("GPU stages of the latest frame:", stages);
				Perf::MetricValues values { { key, measurement.CPU.MedianMs } };
				if (measuresGPU)
					values.emplace(key + "GPU", Perf::MeasureGPU(measurement));
				return values;
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Render cost of 100,000 cubes under 256 shadowed point lights at Ultra, every view drawn each frame and cached")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		// The 64-light case's scene under 256 shadowed point lights, 16 by 16 over the grid, at the Ultra preset (256 shadowed
		// lights, 48 views a frame; provisional: the reference machine sets the budgets): uncached, all 1536 views drawn and
		// culled every frame, and cached, a still scene's steady state. The cached renderer draws its views over 32 frames, more
		// than the measurement's warm-up, so it runs them first.
		constexpr size_t c_Count = 100'000;
		constexpr uint32_t c_Lamps = 256;
		Scene scene("ShadowedLampCubes256");
		Perf::AddCameraAndLight(scene);
		Perf::CreateCubeGrid(scene, c_Count);
		Perf::CreateShadowedLampGrid(scene, c_Lamps, 15.0f);
		const SceneCamera camera = GridView(c_Count);
		const bool measuresGPU = Perf::MeasuresGPU();
		for (const bool cached : { false, true })
		{
			CAPTURE(cached);
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::Ultra);
			specification.CacheLocalShadows = cached;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Width, c_Height);
			const std::string key = cached ? "PerfGPU.Renderer.LocalShadows256LightsUltraCached" : "PerfGPU.Renderer.LocalShadows256LightsUltra";
			std::vector<std::string> keys = { key };
			if (measuresGPU)
				keys.push_back(key + "GPU");
			Perf::CheckBudgetsConfirmed(keys, [&]
			{
				if (cached)
				{
					const int fillFrames = static_cast<int>(c_Lamps * 6 / specification.Quality.LocalShadowViewsPerFrame);
					Perf::MeasureFrames(gpu, fillFrames, 1, [&] { REQUIRE(renderer.Render(scene, camera)); });
				}
				const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, camera,
					cached ? "100k cubes under 256 cached shadowed lamps at Ultra" : "100k cubes under 256 shadowed lamps at Ultra, every view drawn");
				const SceneRendererStats& stats = renderer.GetStats();
				CHECK(stats.LocalShadowLights == c_Lamps);
				CHECK(stats.LocalShadowViewsDrawn == (cached ? 0u : c_Lamps * 6));
				CHECK(stats.LocalShadowViewsPending == 0);
				Perf::MetricValues values { { key, measurement.CPU.MedianMs } };
				if (measuresGPU)
					values.emplace(key + "GPU", Perf::MeasureGPU(measurement));
				return values;
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Main-thread cost of 1,000 cubes moving under 256 shadowed point lights at Ultra")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		// What moving casters cost the local shadows on the main thread (provisional: the reference machine sets the budgets):
		// 256 shadowed lamps 11 m apart, all in view at the Ultra preset, and 1,000 cubes spread under them that all move in
		// every frame, as falling bodies do. Each cube's change reaches the views of the lamps around it, so far more views
		// wait in every frame than Ultra's 48 draw. Find is the time of deciding the shadows (SceneRendererStats::
		// LocalShadowFindMs: ranks, tiles, change tracking, schedule and the drawn views' casters), the share that grew with
		// lights times moved proxies while every light's views were tested for every change (wave 8's target: 0.5 ms);
		// Extract is the whole extraction around it (ExtractMs: the view's and the sun's too, and the views' draws).
		constexpr size_t c_Count = 1000;
		constexpr uint32_t c_Lamps = 256;
		constexpr float c_LampSpacing = 11.0f;
		constexpr float c_LampFieldSide = 16.0f * c_LampSpacing;
		Scene scene("MovingCubesUnderLamps");
		Perf::AddCameraAndLight(scene);
		const std::vector<Entity> cubes = Perf::CreateCubeGrid(scene, c_Count);
		Perf::CreateShadowedLampGrid(scene, c_Lamps, c_LampSpacing);
		// The cubes' grid, stretched over the lamps' field.
		const float stretch = c_LampFieldSide / (std::ceil(std::sqrt(static_cast<float>(c_Count))) * Perf::c_GridSpacing);
		std::vector<glm::vec3> origins;
		origins.reserve(cubes.size());
		for (Entity cube : cubes)
			origins.push_back(cube.GetComponent<TransformComponent>().Translation * glm::vec3(stretch, 1.0f, stretch));
		// GridView's grid of the lamps' field: the whole field in view.
		const size_t viewSide = static_cast<size_t>(c_LampFieldSide / Perf::c_GridSpacing);
		const SceneCamera camera = GridView(viewSide * viewSide);
		const bool measuresGPU = Perf::MeasuresGPU();
		SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
		specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::Ultra);
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Width, c_Height);
		const std::string key = "PerfGPU.Renderer.LocalShadows256LightsUltraMoving1k";
		std::vector<std::string> keys = { key, key + "Extract", key + "Find" };
		if (measuresGPU)
			keys.push_back(key + "GPU");
		float phase = 0.0f;
		Perf::CheckBudgetsConfirmed(keys, [&]
		{
			MoveInstancedMeshes(scene);
			// Every view is drawn once before the measured frames, so they are the steady state.
			const int fillFrames = static_cast<int>(c_Lamps * 6 / specification.Quality.LocalShadowViewsPerFrame) + c_WarmupFrames;
			int frame = 0;
			std::vector<float> extraction;
			std::vector<float> finding;
			uint32_t fewestDrawn = UINT32_MAX;
			uint32_t fewestPending = UINT32_MAX;
			uint32_t fewestUpdates = UINT32_MAX;
			const Perf::FrameMeasurement measurement = Perf::MeasureFrames(gpu, fillFrames, c_MeasuredFrames, [&]
			{
				phase += 0.05f;
				for (size_t index = 0; index < cubes.size(); index++)
				{
					Entity cube = cubes[index];
					const float angle = phase + static_cast<float>(index);
					cube.GetComponent<TransformComponent>().Translation = origins[index] + glm::vec3(std::cos(angle), 0.0f, std::sin(angle)) * 0.5f;
					cube.MarkModified<TransformComponent>();
				}
				REQUIRE(renderer.Render(scene, camera));
				if (frame++ < fillFrames)
					return;
				const SceneRendererStats& stats = renderer.GetStats();
				extraction.push_back(stats.ExtractMs);
				finding.push_back(stats.LocalShadowFindMs);
				fewestDrawn = std::min(fewestDrawn, stats.LocalShadowViewsDrawn);
				fewestPending = std::min(fewestPending, stats.LocalShadowViewsPending);
				fewestUpdates = std::min(fewestUpdates, stats.ProxyUpdates);
			});
			REQUIRE(extraction.size() == static_cast<size_t>(c_MeasuredFrames));
			std::sort(extraction.begin(), extraction.end());
			std::sort(finding.begin(), finding.end());
			const double extractMs = extraction[extraction.size() / 2];
			const double findMs = finding[finding.size() / 2];
			MESSAGE("1,000 cubes moving under 256 shadowed lamps at Ultra: ", measurement.CPU.MedianMs, " ms median frame (the cubes' writes and the render), extraction ",
				extractMs, " ms median, ", extraction.back(), " ms slowest, of it the local shadows' decisions ", findMs, " ms median, ", finding.back(),
				" ms slowest; GPU ", measurement.GPU ? measurement.GPU->MedianMs : 0.0, " ms busy; a frame draws at least ", fewestDrawn, " views and leaves at least ",
				fewestPending, " waiting, with at least ", fewestUpdates, " proxies updated");
			CHECK(renderer.GetStats().LocalShadowLights == c_Lamps);
			// Every frame moved every cube, had more views to draw again than its budget and drew a budget's worth.
			CHECK(fewestUpdates >= c_Count);
			CHECK(fewestDrawn == specification.Quality.LocalShadowViewsPerFrame);
			CHECK(fewestPending > 0);
			Perf::MetricValues values { { key, measurement.CPU.MedianMs }, { key + "Extract", extractMs }, { key + "Find", findMs } };
			if (measuresGPU)
				values.emplace(key + "GPU", Perf::MeasureGPU(measurement));
			return values;
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Render cost of 100,000 cubes under 16 shadowed point lights, every view drawn each frame and cached")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		// Render100kCubes' scene under 16 point lights that cast shadows, 4 by 4 over the grid (provisional: the reference machine
		// sets the budgets): uncached, all 96 views drawn and culled every frame (the worst case, D8), and cached, a still
		// scene's steady state (no view drawn, every light's shadow sampled).
		constexpr size_t c_Count = 100'000;
		Scene scene("ShadowedLampCubes");
		Perf::AddCameraAndLight(scene);
		Perf::CreateCubeGrid(scene, c_Count);
		Perf::CreateShadowedLampGrid(scene, 16, 60.0f);
		const bool measuresGPU = Perf::MeasuresGPU();
		for (const bool cached : { false, true })
		{
			CAPTURE(cached);
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.CacheLocalShadows = cached;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Width, c_Height);
			const std::string key = cached ? "PerfGPU.Renderer.LocalShadows16LightsCached" : "PerfGPU.Renderer.LocalShadows16Lights";
			std::vector<std::string> keys = { key };
			if (measuresGPU)
				keys.push_back(key + "GPU");
			Perf::CheckBudgetsConfirmed(keys, [&]
			{
				const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(c_Count),
					cached ? "100k cubes under 16 cached shadowed lamps" : "100k cubes under 16 shadowed lamps, every view drawn");
				const SceneRendererStats& stats = renderer.GetStats();
				const DrawnCounts drawn = GetDrawnCounts(renderer);
				CHECK(drawn.Instances == c_Count);
				CHECK(stats.LocalShadowLights == 16);
				CHECK(stats.LocalShadowViewsDrawn == (cached ? 0u : 96u));
				if (!cached)
					CHECK(drawn.LocalShadowCasters > 0);
				// The views draw in GPU.Shadows (with the sun's cascades): its time is what the views add.
				std::string stages;
				for (const GPUStageTime& stage : renderer.GetGPUStats().StageMs)
					stages += fmt::format(" {} {:.3f} ms", FrameProfiler::Get().GetStageName(stage.Stage), stage.Milliseconds);
				MESSAGE("local shadow casters ", drawn.LocalShadowCasters, ", draws ", drawn.LocalShadowDraws, "; GPU stages of the latest frame:", stages);
				Perf::MetricValues values { { key, measurement.CPU.MedianMs } };
				if (measuresGPU)
					values.emplace(key + "GPU", Perf::MeasureGPU(measurement));
				return values;
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Peak memory of a TAA scene of 100,000 cubes under 16 shadowed point lights")
	{
		// What a renderer with motion vectors, the temporal history and the local shadows' atlas needs at once, as a game runs
		// it at 1920x1080 (D2, D8; provisional): in a process of its own, so that no other test's allocations count.
		const std::filesystem::path directory = CreateTemporaryDirectory("LocalShadowsMemory");
		Perf::CheckBudgetConfirmed("PerfGPU.Renderer.TAALocalShadowsPeakMemory", [&]
		{
			const std::filesystem::path resultFile = directory / "Result.json";
			ProcessSpecification process;
			process.Executable = Platform::GetExecutablePath();
			process.Arguments = { "--strata-test-helper=local-shadows-memory", FileSystem::ToUTF8(resultFile) };
			const Process::RunResult run = Process::Run(process, std::chrono::minutes(10));
			INFO("Helper output:\n", run.Output);
			REQUIRE_MESSAGE(run.Started, run.Error);
			REQUIRE_FALSE(run.TimedOut);
			REQUIRE(run.ExitCode == 0);
			std::string error;
			const std::optional<LocalShadowsMemoryResult> result = ReadLocalShadowsMemoryResult(resultFile, error);
			REQUIRE_MESSAGE(result, error);
			REQUIRE_MESSAGE(result->Completed, result->Error);
			REQUIRE_MESSAGE(!result->ValidationEnabled, "the helper's device validates: run PerfGPU with STRATA_TEST_GPU_VALIDATION=0 (ctest -L perf does)");
			CHECK(result->NewErrors == 0);
			CHECK(result->LocalShadowLights == 16);
			CHECK(result->TemporalAntiAliasing);
			MESSAGE("TAA scene of 100k cubes under 16 shadowed lamps: peak private ", result->PeakPrivateMB, " MiB");
			return result->PeakPrivateMB;
		});
	}

	TEST_CASE("Render cost of 100,000 and 300,000 cubes whose shadows cover the view")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;

		for (const size_t count : { size_t(100'000), size_t(300'000) })
		{
			CAPTURE(count);
			// The sun's shadows reach four times the grid's half extent from the camera, as the scale audit's scenes have it:
			// every cube of the view casts into the cascades.
			const float halfExtent = static_cast<float>(std::ceil(std::sqrt(static_cast<double>(count)))) * Perf::c_GridSpacing * 0.5f;
			Scene scene("ShadowedCubes");
			Perf::AddCameraAndLight(scene, 4.0f * halfExtent);
			Perf::CreateCubeGrid(scene, count);
			SceneRenderer renderer(Perf::MeasuredRendererSpecification());
			renderer.SetViewportSize(c_Width, c_Height);
			const char* key = count == 100'000 ? "PerfGPU.Renderer.Render100kCubesShadowed" : "PerfGPU.Renderer.Render300kCubesShadowed";
			Perf::CheckBudgetConfirmed(key, [&]
			{
				const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(count), count == 100'000 ? "100k shadowed cubes"
					: "300k shadowed cubes");
				const DrawnCounts drawn = GetDrawnCounts(renderer);
				CHECK(drawn.Instances == count);
				// Every cube is a caster: drawn into the cascades where it spans a texel, left out of those where it does not (the
				// far cascades' texels are wider than a cube: SubTexelCasters). Both are summed over the cascades.
				CHECK(drawn.ShadowCasters + drawn.SubTexelCasters >= count * 9 / 10);
				CHECK(drawn.ShadowCasters >= count / 10);
				MESSAGE("shadow casters ", drawn.ShadowCasters, ", left out below a texel ", drawn.SubTexelCasters, ", shadow draws ", drawn.ShadowDraws);
				return measurement.CPU.MedianMs;
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Render cost of 100,000 cubes whose shadows cover a 4K view, at Medium and at High")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;

		// Render100kCubesShadowed's scene at 3840x2160 with every cascade drawn each frame (no cascade cache): Medium draws
		// 2048-texel cascades (0.6.0's), High 4096 from 1440 rows. Medium is the reference High's GPU time is held to.
		constexpr size_t c_Count = 100'000;
		constexpr uint32_t c_Width4K = 3840;
		constexpr uint32_t c_Height4K = 2160;
		const float halfExtent = static_cast<float>(std::ceil(std::sqrt(static_cast<double>(c_Count)))) * Perf::c_GridSpacing * 0.5f;
		Scene scene("ShadowedCubes4K");
		Perf::AddCameraAndLight(scene, 4.0f * halfExtent);
		Perf::CreateCubeGrid(scene, c_Count);
		const bool measuresGPU = Perf::MeasuresGPU();
		std::array<double, 2> redrawMs = {}; // GPU.Shadows at Medium and High
		for (const RendererQualityPreset preset : { RendererQualityPreset::Medium, RendererQualityPreset::High })
		{
			CAPTURE(RendererQuality::PresetToString(preset));
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.CacheShadowCascades = false;
			specification.Quality = RendererQuality::GetPreset(preset);
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Width4K, c_Height4K);
			CHECK(renderer.GetShadowMapSize() == (preset == RendererQualityPreset::High ? 8192u : 2048u));
			const bool high = preset == RendererQualityPreset::High;
			const std::string key = high ? "PerfGPU.Renderer.Render100kCubesShadowedHigh4K" : "PerfGPU.Renderer.Render100kCubesShadowed4K";
			// The render cost of the sun's shadows: GPU.ScreenShadows (the mask and its blur; no preset draws contact shadows) and
			// GPU.Shadows with every cascade drawn and its depth ranges built.
			const std::string screenKey = high ? "PerfGPU.Renderer.ScreenShadows4KHigh" : "PerfGPU.Renderer.ScreenShadows4KMedium";
			const std::string redrawKey = high ? "PerfGPU.Renderer.ShadowRedraw4KHigh" : "PerfGPU.Renderer.ShadowRedraw4KMedium";
			std::vector<std::string> keys = { key };
			if (measuresGPU)
				keys.insert(keys.end(), { key + "GPU", screenKey, redrawKey });
			Perf::CheckBudgetsConfirmed(keys, [&]
			{
				const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(c_Count), key);
				CHECK(GetDrawnCounts(renderer).Instances == c_Count);
				CHECK(renderer.GetStats().CachedCascadeMask == 0u);
				CHECK(renderer.GetStats().ScreenShadows);
				Perf::MetricValues values { { key, measurement.CPU.MedianMs } };
				if (measuresGPU)
				{
					values.emplace(key + "GPU", Perf::MeasureGPU(measurement));
					values.emplace(screenKey, MedianGPUStageMs("GPU.ScreenShadows"));
					values.emplace(redrawKey, MedianGPUStageMs("GPU.Shadows"));
				}
				return values;
			});
			if (measuresGPU)
				redrawMs[high ? 1 : 0] = MedianGPUStageMs("GPU.Shadows");
		}
		// High draws sixteen times Medium's texels with the same casters (8192 against 2048 each way at 2160 rows).
		if (measuresGPU && redrawMs[0] > 0.0)
			MESSAGE("GPU.Shadows High / Medium: ", redrawMs[1] / redrawMs[0]);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A planar reflection's cost on 100,000 cubes in a 4K view at High, all of them in the mirror")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!gpu.GetDevice().GetInfo().SupportsClipDistance)
		{
			MESSAGE("skipped: the device has no clip distances");
			return;
		}
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;

		// Render100kCubes' scene on a floor mirror as large as the grid, just under the cubes: the mirrored view, 1920x1080, draws
		// every cube from below (the smallest is 1.7 of its pixels high, over the least it draws), so nothing of it can be left out by
		// the plane's rectangle or by distance. The cost is the frame's with the mirror less the frame's without.
		constexpr size_t c_Count = 100'000;
		const float extent = static_cast<float>(std::ceil(std::sqrt(static_cast<double>(c_Count)))) * Perf::c_GridSpacing;
		Scene scene("MirroredCubes");
		Perf::AddCameraAndLight(scene);
		Perf::CreateCubeGrid(scene, c_Count);
		Entity mirror = scene.CreateEntity("Mirror");
		mirror.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -0.51f, 0.0f);
		mirror.MarkModified<TransformComponent>();
		PlanarReflectionComponent& plane = mirror.AddComponent<PlanarReflectionComponent>();
		plane.Size = glm::vec2(extent * 1.1f);
		plane.MaxDistance = extent * 10.0f;
		SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
		specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
		SceneRenderer without(specification);
		specification.MaxPlanarReflections = 1;
		SceneRenderer with(specification);
		for (SceneRenderer* renderer : { &without, &with })
			renderer->SetViewportSize(3840, 2160);

		const SceneCamera view = GridView(c_Count);
		// The mirror's renderer and its pipelines are made beside the first frames.
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		do
		{
			Perf::MeasureFrames(gpu, 0, 1, [&] { REQUIRE(with.Render(scene, view)); });
		} while ((!with.ArePlanarReflectionsReady() || with.GetStats().PlanarReflections == 0) && std::chrono::steady_clock::now() < deadline);
		REQUIRE(with.GetStats().PlanarReflections == 1);
		CHECK(with.GetPlanarReflections().front().Size == glm::uvec2(1920, 1080));

		const std::string key = "PerfGPU.Renderer.PlanarReflection100kHigh4K";
		std::vector<std::string> keys = { key };
		if (Perf::MeasuresGPU())
			keys.push_back(key + "GPU");
		Perf::CheckBudgetsConfirmed(keys, [&]
		{
			MoveInstancedMeshes(scene);
			const Perf::FrameCostDifference difference = Perf::MeasureDifference(gpu, [&] { REQUIRE(without.Render(scene, view)); },
				[&] { REQUIRE(with.Render(scene, view)); });
			CHECK(GetDrawnCounts(without).Instances == c_Count);
			SceneRenderer* mirrored = with.FindPlanarRenderer(mirror.GetHandle());
			REQUIRE(mirrored);
			CHECK(GetDrawnCounts(*mirrored).Instances == c_Count);
			Perf::MetricValues values { { key, difference.CPUMs } };
			if (keys.size() > 1)
				values.emplace(key + "GPU", difference.GPUMs);
			for (const auto& [name, value] : values)
			{
				MESSAGE(name, ": ", value, " ms");
				CHECK(value > 0.0);
			}
			return values;
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Ambient occlusion's cost on 100,000 cubes in a 4K view, at Medium, High and Ultra")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;

		// Render100kCubesShadowed4K's scene without a Post Process, so ambient occlusion runs with the component's defaults
		// (its 1 m radius): Medium's 2 x 6 samples per side (0.6.0's), High's 3 x 8 and Ultra's 4 x 12, which read the
		// depth's levels. GPU.AO's median is the stage's cost, the levels included. Most of this view is far away, where the
		// radius is small, so the levels save little: 0.37 ms at High and 0.58 at Ultra, 0.40 and 0.66 without them (2026-12-24).
		// The targets lie between the two; the entries are provisional until the next campaign measures them, so they report and
		// never fail: PerfGPU.Samples' First Person cases hold what the levels save (their AOMedianMs). Medium's is recorded for the campaign
		// to compare with 0.6.0's.
		constexpr size_t c_Count = 100'000;
		constexpr uint32_t c_Width4K = 3840;
		constexpr uint32_t c_Height4K = 2160;
		const float halfExtent = static_cast<float>(std::ceil(std::sqrt(static_cast<double>(c_Count)))) * Perf::c_GridSpacing * 0.5f;
		Scene scene("AmbientOcclusionCubes4K");
		Perf::AddCameraAndLight(scene, 4.0f * halfExtent);
		Perf::CreateCubeGrid(scene, c_Count);
		const bool measuresGPU = Perf::MeasuresGPU();
		for (const RendererQualityPreset preset : { RendererQualityPreset::Medium, RendererQualityPreset::High, RendererQualityPreset::Ultra })
		{
			CAPTURE(RendererQuality::PresetToString(preset));
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.Quality = RendererQuality::GetPreset(preset);
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Width4K, c_Height4K);
			const AmbientOcclusionSamples samples = RendererQuality::GetAmbientOcclusionSamples(specification.Quality.AmbientOcclusionQuality);
			const bool high = preset == RendererQualityPreset::High;
			const std::string stageKey = std::string("PerfGPU.Renderer.AO") + RendererQuality::PresetToString(preset) + "4KStageGPU";
			std::vector<std::string> keys;
			if (high)
				keys.push_back("PerfGPU.Renderer.AOHigh4K");
			if (measuresGPU)
			{
				if (high)
					keys.push_back("PerfGPU.Renderer.AOHigh4KGPU");
				keys.push_back(stageKey);
			}
			if (keys.empty())
				continue; // Medium and Ultra without timestamps: nothing of them is recorded
			Perf::CheckBudgetsConfirmed(keys, [&]
			{
				const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(c_Count), std::string("AO ") + RendererQuality::PresetToString(preset) + " 4K");
				CHECK(GetDrawnCounts(renderer).Instances == c_Count);
				CHECK(renderer.GetStats().AmbientOcclusionSamples == samples.Slices * samples.StepsPerSide * 2);
				Perf::MetricValues values;
				if (high)
					values.emplace("PerfGPU.Renderer.AOHigh4K", measurement.CPU.MedianMs);
				if (measuresGPU)
				{
					const double busy = Perf::MeasureGPU(measurement);
					const double stage = MedianGPUStageMs("GPU.AO");
					CHECK(stage > 0.0);
					if (high)
						values.emplace("PerfGPU.Renderer.AOHigh4KGPU", busy);
					values.emplace(stageKey, stage);
				}
				return values;
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Aerial perspective's cost on 100,000 cubes under the atmosphere in a 4K view")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;

		// Render100kCubesShadowed4K's scene under the atmosphere, whose Sky Light draws aerial perspective by default: the
		// frame's volume (GPU.Aerial, target 0.05 ms) and its lookup in the forward pass (GPU.Opaque).
		constexpr size_t c_Count = 100'000;
		constexpr uint32_t c_Width4K = 3840;
		constexpr uint32_t c_Height4K = 2160;
		const float halfExtent = static_cast<float>(std::ceil(std::sqrt(static_cast<double>(c_Count)))) * Perf::c_GridSpacing * 0.5f;
		Scene scene("AerialCubes4K");
		Perf::AddCameraAndLight(scene, 4.0f * halfExtent);
		Perf::CreateCubeGrid(scene, c_Count);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().Source = SkyLightSource::Atmosphere;
		for (auto [entity, light] : scene.GetRegistry().view<DirectionalLightComponent>().each())
		{
			light.Intensity = 100000.0f;
			Entity(entity, &scene).MarkModified<DirectionalLightComponent>();
		}
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(c_Width4K, c_Height4K);
		const bool measuresGPU = Perf::MeasuresGPU();
		std::vector<std::string> keys = { "PerfGPU.Renderer.Aerial4K" };
		if (measuresGPU)
		{
			keys.push_back("PerfGPU.Renderer.Aerial4KGPU");
			keys.push_back("PerfGPU.Renderer.Aerial4KStageGPU");
		}
		Perf::CheckBudgetsConfirmed(keys, [&]
		{
			const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(c_Count), "Aerial perspective 4K");
			CHECK(GetDrawnCounts(renderer).Instances == c_Count);
			CHECK(renderer.GetStats().Atmosphere);
			CHECK(renderer.GetStats().AerialPerspective);
			Perf::MetricValues values { { "PerfGPU.Renderer.Aerial4K", measurement.CPU.MedianMs } };
			if (measuresGPU)
			{
				values.emplace("PerfGPU.Renderer.Aerial4KGPU", Perf::MeasureGPU(measurement));
				const double stage = MedianGPUStageMs("GPU.Aerial");
				CHECK(stage > 0.0);
				values.emplace("PerfGPU.Renderer.Aerial4KStageGPU", stage);
			}
			return values;
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The outdoor air's cost around eight rooms on 100,000 cubes in a 4K view")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;

		// Aerial4K's scene with height fog and eight rooms (ReflectionProbeComponent::Room) that the view looks through, side by
		// side with outdoor air between them: every pixel's box tests and walk along its ray (Include/OutdoorAir.slang), in
		// GPU.Opaque.
		constexpr size_t c_Count = 100'000;
		constexpr uint32_t c_Rooms = 8;
		constexpr uint32_t c_Width4K = 3840;
		constexpr uint32_t c_Height4K = 2160;
		const float side = static_cast<float>(std::ceil(std::sqrt(static_cast<double>(c_Count)))) * Perf::c_GridSpacing;
		Scene scene("RoomCubes4K");
		Perf::AddCameraAndLight(scene, 2.0f * side);
		Perf::CreateCubeGrid(scene, c_Count);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().Source = SkyLightSource::Atmosphere;
		scene.CreateEntity("Height Fog").AddComponent<HeightFogComponent>();
		for (auto [entity, light] : scene.GetRegistry().view<DirectionalLightComponent>().each())
		{
			light.Intensity = 100000.0f;
			Entity(entity, &scene).MarkModified<DirectionalLightComponent>();
		}
		const float cell = side / 4.0f;
		for (uint32_t index = 0; index < c_Rooms; index++)
		{
			Entity room = scene.CreateEntity("Room");
			room.GetComponent<TransformComponent>().Translation = glm::vec3((static_cast<float>(index % 4) + 0.5f) * cell - side * 0.5f, 0.0f,
				(static_cast<float>(index / 4) - 0.5f) * 2.0f * cell);
			ReflectionProbeComponent& probe = room.AddComponent<ReflectionProbeComponent>();
			probe.Extents = glm::vec3(cell * 0.4f, 20.0f, cell * 0.8f);
			probe.Room = true;
		}
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(c_Width4K, c_Height4K);
		const bool measuresGPU = Perf::MeasuresGPU();
		std::vector<std::string> keys = { "PerfGPU.Renderer.Rooms4K" };
		if (measuresGPU)
		{
			keys.push_back("PerfGPU.Renderer.Rooms4KGPU");
			keys.push_back("PerfGPU.Renderer.Rooms4K.Opaque");
		}
		Perf::CheckBudgetsConfirmed(keys, [&]
		{
			const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(c_Count), "Outdoor air around rooms 4K");
			CHECK(GetDrawnCounts(renderer).Instances == c_Count);
			CHECK(renderer.GetStats().AerialPerspective);
			CHECK(renderer.GetStats().HeightFog);
			CHECK(renderer.GetStats().Rooms == c_Rooms);
			Perf::MetricValues values { { "PerfGPU.Renderer.Rooms4K", measurement.CPU.MedianMs } };
			if (measuresGPU)
			{
				values.emplace("PerfGPU.Renderer.Rooms4KGPU", Perf::MeasureGPU(measurement));
				const double opaque = MedianGPUStageMs("GPU.Opaque");
				CHECK(opaque > 0.0);
				values.emplace("PerfGPU.Renderer.Rooms4K.Opaque", opaque);
			}
			return values;
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Spatial screen-space reflections' cost on 100,000 cubes in a 4K view")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;

		// Render100kCubesShadowed4K's scene with screen-space reflections from every surface (the maximum roughness 1) at
		// RendererQualitySettings::Reflections Spatial and SpatialHigh, with FXAA: the full-resolution trace and the resolve
		// (GPU.Reflections, targets 1.2 and 1.8 ms: SpatialHigh marches 48 steps, bisects 8 times and refines up to three
		// candidates a ray) and the color copy the next frame reads (in GPU.Transparent). Clutter is where rejected
		// candidates cost.
		const auto run = [&](ReflectionsQuality reflections, const std::string& name)
		{
			constexpr size_t c_Count = 100'000;
			constexpr uint32_t c_Width4K = 3840;
			constexpr uint32_t c_Height4K = 2160;
			const float halfExtent = static_cast<float>(std::ceil(std::sqrt(static_cast<double>(c_Count)))) * Perf::c_GridSpacing * 0.5f;
			Scene scene("SpatialReflectionCubes4K");
			Perf::AddCameraAndLight(scene, 4.0f * halfExtent);
			Perf::CreateCubeGrid(scene, c_Count);
			PostProcessComponent& postProcess = scene.CreateEntity("Post Process").AddComponent<PostProcessComponent>();
			postProcess.AntiAliasingMethod = AntiAliasingMode::FXAA;
			postProcess.ScreenSpaceReflections = true;
			postProcess.ScreenSpaceReflectionsMaxRoughness = 1.0f;
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.Quality.Reflections = reflections;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Width4K, c_Height4K);
			const bool measuresGPU = Perf::MeasuresGPU();
			const std::string key = "PerfGPU.Renderer." + name + "4K";
			std::vector<std::string> keys = { key };
			if (measuresGPU)
			{
				keys.push_back(key + "GPU");
				keys.push_back(key + "StageGPU");
			}
			Perf::CheckBudgetsConfirmed(keys, [&]
			{
				const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, GridView(c_Count), name + " reflections 4K");
				CHECK(GetDrawnCounts(renderer).Instances == c_Count);
				CHECK(renderer.GetStats().ScreenSpaceReflections);
				CHECK_FALSE(renderer.GetStats().TemporalAntiAliasing);
				Perf::MetricValues values { { key, measurement.CPU.MedianMs } };
				if (measuresGPU)
				{
					values.emplace(key + "GPU", Perf::MeasureGPU(measurement));
					const double stage = MedianGPUStageMs("GPU.Reflections");
					CHECK(stage > 0.0);
					values.emplace(key + "StageGPU", stage);
				}
				return values;
			});
		};
		run(ReflectionsQuality::Spatial, "SSRSpatial");
		run(ReflectionsQuality::SpatialHigh, "SSRSpatialHigh");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Spatial reflections in a 4K view leave out what cannot reflect")
	{
		// What the pass saves without changing a picture (GPU.SceneRenderer.SSR holds that): over wet ground the march leaves unread the depths
		// that lie clear of its rays, judged against the same march reading every depth, in turn and in one run, so the ratio
		// holds on any machine; over dry ground with one puddle the resolve ends early in every group that found nothing.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Perf::MeasuresGPU())
		{
			MESSAGE("not measured, the device writes no timestamps");
			return;
		}
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		constexpr uint32_t c_Width4K = 3840;
		constexpr uint32_t c_Height4K = 2160;
		constexpr uint32_t c_Rounds = 3;
		MaterialProperties wet;
		wet.BaseColor = glm::vec4(0.05f, 0.05f, 0.05f, 1.0f);
		wet.Roughness = 0.12f;
		const AssetHandle wetMaterial = assets.AddMaterial(wet);
		MaterialProperties dry;
		dry.BaseColor = glm::vec4(0.4f, 0.35f, 0.3f, 1.0f);
		dry.Roughness = 0.95f;
		const AssetHandle dryMaterial = assets.AddMaterial(dry);
		// Crates and posts on 60 m of ground, seen by a person.
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.6f, 4.0f), glm::vec3(0.0f, 0.6f, -4.0f), 16.0f / 9.0f);
		const auto build = [&](Scene& scene, AssetHandle ground)
		{
			scene.CreateEntity("Sun").AddComponent<DirectionalLightComponent>().Intensity = 3.0f;
			AddMesh(scene, BuiltinAssets::PlaneMesh, ground, glm::vec3(0.0f), "Ground").GetComponent<TransformComponent>().Scale = glm::vec3(60.0f);
			for (uint32_t index = 0; index < 150; index++)
			{
				// Spread by the golden ratio and its square's: even, without rows.
				const glm::vec2 place(glm::fract(static_cast<float>(index) * 0.7548777f), glm::fract(static_cast<float>(index) * 0.5698403f));
				const glm::vec3 size = index % 3 == 0 ? glm::vec3(0.08f, 2.4f, 0.08f) : glm::vec3(0.6f);
				Entity thing = AddMesh(scene, BuiltinAssets::CubeMesh, dryMaterial, glm::vec3(place.x * 40.0f - 20.0f, 0.5f * size.y, -place.y * 26.0f - 1.0f), "Thing");
				thing.GetComponent<TransformComponent>().Scale = size;
			}
			PostProcessComponent& postProcess = scene.CreateEntity("Post Process").AddComponent<PostProcessComponent>();
			postProcess.AntiAliasingMethod = AntiAliasingMode::FXAA;
			postProcess.ScreenSpaceReflections = true;
		};
		const auto makeSpecification = [](bool skips)
		{
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.Quality.Reflections = ReflectionsQuality::Spatial;
			specification.SpatialReflectionSkips = skips;
			return specification;
		};
		const auto measure = [&](SceneRenderer& renderer, Scene& scene, const std::string& name)
		{
			renderer.SetViewportSize(c_Width4K, c_Height4K);
			REQUIRE(RunFramesUntil(gpu, [&]
			{
				REQUIRE(renderer.Render(scene, camera));
				return renderer.GetStats().ScreenSpaceReflections;
			}));
			(void)MeasureRender(gpu, renderer, scene, camera, name);
			const double stage = MedianGPUStageMs("GPU.Reflections");
			CHECK(stage > 0.0);
			return stage;
		};
		{
			Scene scene("WetGround4K");
			build(scene, wetMaterial);
			SceneRenderer skipping(makeSpecification(true));
			SceneRenderer reading(makeSpecification(false));
			Perf::CheckBudgetsConfirmed({ "PerfGPU.Renderer.SSRSkippingToReading4K" }, [&]
			{
				// The lowest of each: other programs take the graphics card at times, which only adds to a stage.
				double skippingMs = std::numeric_limits<double>::max();
				double readingMs = std::numeric_limits<double>::max();
				for (uint32_t round = 0; round < c_Rounds; round++)
				{
					skippingMs = std::min(skippingMs, measure(skipping, scene, "Wet ground, skipping"));
					readingMs = std::min(readingMs, measure(reading, scene, "Wet ground, reading every depth"));
				}
				MESSAGE("Wet ground at 3840x2160: GPU.Reflections ", skippingMs, " ms, ", readingMs, " ms reading every depth");
				return Perf::MetricValues { { "PerfGPU.Renderer.SSRSkippingToReading4K", skippingMs / readingMs } };
			});
			// Under temporal anti-aliasing the depth that rays meet is made without narrow things, and Checkerboard traces at all.
			GetPostProcess(scene).AntiAliasingMethod = AntiAliasingMode::TAA;
			SceneRendererSpecification halfSpecification = makeSpecification(true);
			halfSpecification.Quality.Reflections = ReflectionsQuality::Checkerboard;
			SceneRenderer half(halfSpecification);
			SceneRenderer temporal(makeSpecification(true));
			Perf::CheckBudgetsConfirmed({ "PerfGPU.Renderer.SSRCheckerboard4KStageGPU", "PerfGPU.Renderer.SSRSpatialTAA4KStageGPU" }, [&]
			{
				double halfMs = std::numeric_limits<double>::max();
				double temporalMs = std::numeric_limits<double>::max();
				for (uint32_t round = 0; round < c_Rounds; round++)
				{
					halfMs = std::min(halfMs, measure(half, scene, "Wet ground, Checkerboard"));
					temporalMs = std::min(temporalMs, measure(temporal, scene, "Wet ground, Spatial with TAA"));
				}
				return Perf::MetricValues { { "PerfGPU.Renderer.SSRCheckerboard4KStageGPU", halfMs }, { "PerfGPU.Renderer.SSRSpatialTAA4KStageGPU", temporalMs } };
			});
		}
		{
			Scene scene("DryGround4K");
			build(scene, dryMaterial);
			AddMesh(scene, BuiltinAssets::PlaneMesh, wetMaterial, glm::vec3(0.0f, 0.005f, 0.0f), "Puddle").GetComponent<TransformComponent>().Scale = glm::vec3(1.0f);
			SceneRenderer renderer(makeSpecification(true));
			Perf::CheckBudgetsConfirmed({ "PerfGPU.Renderer.SSRDryGround4KStageGPU" }, [&]
			{
				double stageMs = std::numeric_limits<double>::max();
				for (uint32_t round = 0; round < c_Rounds; round++)
					stageMs = std::min(stageMs, measure(renderer, scene, "Dry ground"));
				return Perf::MetricValues { { "PerfGPU.Renderer.SSRDryGround4KStageGPU", stageMs } };
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The prepass of a room of box-projected bumps for traced reflections under temporal anti-aliasing")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		Perf::ScopedApplicationJobSystem jobs;
		if (!Perf::MeasuresGPU())
			return;
		// What it reads without the offset it projects anew, and box projections are the dearest: every pixel's here (FXAA would not take that way).
		SceneTestAssets assets;
		std::vector<uint8_t> normals;
		for (uint32_t y = 0; y < 64; y++)
		{
			for (uint32_t x = 0; x < 64; x++)
				AppendPixel(normals, static_cast<uint8_t>(118 + (x * 7 + y * 3) % 20), static_cast<uint8_t>(118 + (x * 5 + y * 11) % 20), 254, 255);
		}
		MaterialProperties concrete;
		concrete.NormalMap = assets.AddTexture(64, 64, normals, TextureFormat::RGBA8);
		concrete.Roughness = 0.5f;
		concrete.UVProjection = MaterialUVProjection::BoxObject;
		const AssetHandle material = assets.AddMaterial(concrete);
		Scene scene("TracedReflectionPrepass4K");
		scene.CreateEntity("Sun").AddComponent<DirectionalLightComponent>().Intensity = 3.0f;
		for (const auto& [center, size] : { std::pair(glm::vec3(0.0f, -0.1f, 0.0f), glm::vec3(8.0f, 0.2f, 8.0f)), std::pair(glm::vec3(0.0f, 3.1f, 0.0f), glm::vec3(8.0f, 0.2f, 8.0f)),
				 std::pair(glm::vec3(-4.1f, 1.5f, 0.0f), glm::vec3(0.2f, 3.0f, 8.0f)), std::pair(glm::vec3(4.1f, 1.5f, 0.0f), glm::vec3(0.2f, 3.0f, 8.0f)),
				 std::pair(glm::vec3(0.0f, 1.5f, -4.1f), glm::vec3(8.0f, 3.0f, 0.2f)) })
			AddMesh(scene, BuiltinAssets::CubeMesh, material, center, "Wall").GetComponent<TransformComponent>().Scale = size;
		PostProcessComponent& postProcess = scene.CreateEntity("Post Process").AddComponent<PostProcessComponent>();
		postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
		postProcess.ScreenSpaceReflections = true;
		SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
		specification.Quality.Reflections = ReflectionsQuality::Traced;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(3840, 2160);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.6f, 3.5f), glm::vec3(0.5f, 1.2f, -4.0f), 16.0f / 9.0f);
		Perf::CheckBudgetsConfirmed({ "PerfGPU.Renderer.TracedReflectionsPrepass4KStageGPU" }, [&]
		{
			REQUIRE(RunFramesUntil(gpu, [&]
			{
				REQUIRE(renderer.Render(scene, camera));
				return renderer.GetStats().TracedReflections;
			}));
			(void)MeasureRender(gpu, renderer, scene, camera, "Traced reflections' prepass 4K");
			CHECK(renderer.GetStats().TracedReflections);
			const double stage = MedianGPUStageMs("GPU.Prepass");
			CHECK(stage > 0.0);
			return Perf::MetricValues { { "PerfGPU.Renderer.TracedReflectionsPrepass4KStageGPU", stage } };
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Traced reflections' cost on 100,000 cubes, and beside 5,000 cards of grass")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		constexpr uint32_t c_Width4K = 3840;
		constexpr uint32_t c_Height4K = 2160;
		// The median of GPU.Reflections over the measured frames, once what the rays meet is there.
		const auto measure = [&](SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, bool traced, const std::string& name)
		{
			REQUIRE(RunFramesUntil(gpu, [&]
			{
				REQUIRE(renderer.Render(scene, camera));
				const SceneRendererStats& stats = renderer.GetStats();
				return traced ? stats.TracedReflections : stats.ScreenSpaceReflections;
			}));
			(void)MeasureRender(gpu, renderer, scene, camera, name);
			CHECK(renderer.GetStats().TracedReflections == traced);
			const double stage = MedianGPUStageMs("GPU.Reflections");
			CHECK(stage > 0.0);
			return stage;
		};
		if (!Perf::MeasuresGPU())
			return;
		{
			// The scene and view of SSRSpatial4K, every pixel rough and flat: large faces send the picture's rays, one in four pixels, those a few
			// pixels wide their lobe's from every other, as curved surfaces do, and hairs none. Their hits are lit by the sun.
			constexpr size_t c_Count = 100'000;
			const float halfExtent = static_cast<float>(std::ceil(std::sqrt(static_cast<double>(c_Count)))) * Perf::c_GridSpacing * 0.5f;
			Scene scene("TracedReflectionCubes4K");
			Perf::AddCameraAndLight(scene, 4.0f * halfExtent);
			Perf::CreateCubeGrid(scene, c_Count);
			PostProcessComponent& postProcess = scene.CreateEntity("Post Process").AddComponent<PostProcessComponent>();
			postProcess.AntiAliasingMethod = AntiAliasingMode::FXAA;
			postProcess.ScreenSpaceReflections = true;
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.Quality.Reflections = ReflectionsQuality::TracedHigh;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Width4K, c_Height4K);
			Perf::CheckBudgetsConfirmed({ "PerfGPU.Renderer.TracedReflections4KStageGPU" }, [&]
			{
				return Perf::MetricValues { { "PerfGPU.Renderer.TracedReflections4KStageGPU", measure(renderer, scene, GridView(c_Count), true, "Traced reflections 4K") } };
			});

			// What the haze and the fog along those rays cost where they cost the most: every room is listed, and all lie about the view.
			Entity sky = scene.CreateEntity("Sky");
			SkyLightComponent& atmosphere = sky.AddComponent<SkyLightComponent>();
			atmosphere.Source = SkyLightSource::Atmosphere;
			atmosphere.AerialPerspective = true;
			Entity fog = scene.CreateEntity("Fog");
			fog.AddComponent<HeightFogComponent>().Density = 0.001f;
			for (uint32_t index = 0; index < RenderData::c_MaxRooms; index++)
			{
				Entity room = scene.CreateEntity("Room");
				room.GetComponent<TransformComponent>().Translation =
					glm::vec3(static_cast<float>(index % 8) - 3.5f, 0.0f, static_cast<float>(index / 8) - 1.5f) * glm::vec3(0.25f * halfExtent, 0.0f, 0.5f * halfExtent);
				room.MarkModified<TransformComponent>();
				ReflectionProbeComponent& probe = room.AddComponent<ReflectionProbeComponent>();
				probe.Extents = glm::vec3(0.1f * halfExtent, 0.05f * halfExtent, 0.2f * halfExtent);
				probe.Room = true;
			}
			Perf::CheckBudgetsConfirmed({ "PerfGPU.Renderer.TracedReflectionsAir4KAddedGPU" }, [&]
			{
				double stages[2] = {};
				for (const bool air : { true, false })
				{
					sky.GetComponent<SkyLightComponent>().AerialPerspective = air;
					sky.MarkModified<SkyLightComponent>();
					if (!air)
						fog.RemoveComponent<HeightFogComponent>();
					stages[air ? 1 : 0] = measure(renderer, scene, GridView(c_Count), true, air ? "Traced reflections 4K through haze, fog and rooms" : "Traced reflections 4K without air");
					CHECK((renderer.GetStats().Rooms > 0) == air);
				}
				MESSAGE("Haze, fog and ", RenderData::c_MaxRooms, " rooms along the traced reflections' rays at 3840x2160: GPU.Reflections ", stages[0], " ms without, ", stages[1], " ms with");
				return Perf::MetricValues { { "PerfGPU.Renderer.TracedReflectionsAir4KAddedGPU", stages[1] - stages[0] } };
			});
		}
		{
			// Cards whose alpha the rays test, where they cost the most: 5,000 on 20 m of wet ground, seen by a person, whose rays
			// pass them close to the ground.
			MaterialProperties grass;
			std::vector<uint8_t> pixels;
			for (uint32_t y = 0; y < 64; y++)
			{
				for (uint32_t x = 0; x < 64; x++)
				{
					// Blades that narrow toward the top.
					const bool blade = std::abs(static_cast<int>(x % 16) - 8) < static_cast<int>(y) / 9;
					pixels.insert(pixels.end(), { uint8_t(60), uint8_t(110), uint8_t(30), uint8_t(blade ? 255 : 0) });
				}
			}
			grass.BaseColorMap = assets.AddTexture(64, 64, pixels, TextureFormat::RGBA8);
			grass.AlphaMode = MaterialAlphaMode::Mask;
			grass.AlphaCutoff = 0.5f;
			grass.DoubleSided = true;
			const AssetHandle grassMaterial = assets.AddMaterial(grass);
			MaterialProperties wet;
			wet.BaseColor = glm::vec4(0.05f, 0.05f, 0.05f, 1.0f);
			wet.Roughness = 0.12f;
			Scene scene("TracedReflectionGrass4K");
			scene.CreateEntity("Sun").AddComponent<DirectionalLightComponent>().Intensity = 3.0f;
			Entity ground = AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(wet), glm::vec3(0.0f), "Ground");
			ground.GetComponent<TransformComponent>().Scale = glm::vec3(60.0f);
			for (uint32_t index = 0; index < 5000; index++)
			{
				// Spread by the golden ratio and its square's: even, without rows.
				const glm::vec2 place(glm::fract(static_cast<float>(index) * 0.7548777f), glm::fract(static_cast<float>(index) * 0.5698403f));
				Entity card = AddMesh(scene, BuiltinAssets::QuadMesh, grassMaterial, glm::vec3(place.x * 20.0f - 10.0f, 0.2f, place.y * 20.0f - 18.0f), "Grass");
				TransformComponent& transform = card.GetComponent<TransformComponent>();
				transform.Scale = glm::vec3(0.4f);
				transform.Rotation = glm::angleAxis(static_cast<float>(index) * 2.4f, glm::vec3(0.0f, 1.0f, 0.0f));
			}
			PostProcessComponent& postProcess = scene.CreateEntity("Post Process").AddComponent<PostProcessComponent>();
			postProcess.AntiAliasingMethod = AntiAliasingMode::FXAA;
			postProcess.ScreenSpaceReflections = true;
			const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.6f, 4.0f), glm::vec3(0.0f, 0.3f, -4.0f), 16.0f / 9.0f);
			Perf::CheckBudgetsConfirmed({ "PerfGPU.Renderer.TracedReflectionsGrass4KAddedGPU" }, [&]
			{
				double stages[2] = {};
				for (const bool traced : { false, true })
				{
					SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
					specification.Quality.Reflections = traced ? ReflectionsQuality::Traced : ReflectionsQuality::Spatial;
					SceneRenderer renderer(specification);
					renderer.SetViewportSize(c_Width4K, c_Height4K);
					stages[traced ? 1 : 0] = measure(renderer, scene, camera, traced, traced ? "Grass, traced" : "Grass, screen-space");
				}
				MESSAGE("5,000 cards of grass on wet ground at 3840x2160: GPU.Reflections ", stages[0], " ms screen-space, ", stages[1], " ms traced");
				return Perf::MetricValues { { "PerfGPU.Renderer.TracedReflectionsGrass4KAddedGPU", stages[1] - stages[0] } };
			});
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Idle frames of 3,000 streamed textures in view")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		// 3,000 textures in an asset pack (64x64 BC7 of a color each, loaded partly: their 32x32 tail first), a material for
		// each and a cube for each, the whole grid in view.
		constexpr size_t c_Textures = 3'000;
		std::vector<StreamingPackAsset> packAssets;
		std::vector<AssetHandle> materials;
		for (size_t index = 0; index < c_Textures; index++)
		{
			const AssetHandle texture(0xB00000 + 2 * index);
			const AssetHandle material(0xB00001 + 2 * index);
			const std::array<uint8_t, 4> color = { static_cast<uint8_t>(index * 7), static_cast<uint8_t>(index / 13), static_cast<uint8_t>(255 - index % 200), 255 };
			packAssets.push_back(StreamingPackAsset { texture, AssetType::Texture, fmt::format("Textures/Color{}.png", index), CookSolidTexture(64, color) });
			MaterialProperties properties;
			properties.BaseColorMap = texture;
			packAssets.push_back(StreamingPackAsset { material, AssetType::Material, fmt::format("Materials/Color{}.stmat", index), SerializeMaterial(properties) });
			materials.push_back(material);
		}
		std::string error;
		const Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(WriteStreamingPack(packAssets), &error);
		REQUIRE_MESSAGE(manager, error);
		AssetManager::SetActive(manager);
		TextureStreamer* streamer = TextureStreamer::Find(*manager);
		REQUIRE(streamer);
		Scene scene("Textures");
		Perf::AddCameraAndLight(scene);
		Perf::CreateCubeGrid(scene, c_Textures, materials);
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(c_Width, c_Height);
		const SceneCamera camera = GridView(c_Textures);

		// An application frame's work for the assets and the view: the manager's update (finalization and its texture
		// streamer) and the renderer's frame, which reports what it drew to the streamer.
		auto runFrame = [&]()
		{
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			const auto start = std::chrono::steady_clock::now();
			manager->Update();
			REQUIRE(renderer.Render(scene, camera));
			const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			gpu.GetDevice().EndFrame();
			return milliseconds;
		};
		// Until every texture is in at the level the view wants and nothing streams.
		bool settled = false;
		for (int frame = 0; frame < 3'000 && !settled; frame++)
		{
			runFrame();
			const AssetManagerStats stats = manager->GetStats();
			settled = renderer.GetStats().PendingAssets == 0 && stats.Detail.Reads == 0 && stats.Detail.Changes == 0 && stats.Detail.AssetsBelowWanted == 0
				&& streamer->GetTexturesLookedAt() == 0;
		}
		REQUIRE(settled);
		CHECK(renderer.GetStats().Materials == c_Textures);

		// The median frame: a still view of settled textures costs what drawing them costs, nothing per texture in the
		// streamer.
		Perf::CheckBudgetConfirmed("PerfGPU.Renderer.IdleFrame3kStreamedTextures", [&]
		{
			std::vector<double> samples;
			for (int frame = 0; frame < c_WarmupFrames + c_MeasuredFrames; frame++)
			{
				const double milliseconds = runFrame();
				if (frame >= c_WarmupFrames)
					samples.push_back(milliseconds);
			}
			CHECK(streamer->GetTexturesLookedAt() == 0);
			const Perf::Measurement measurement = Perf::Summarize(samples);
			MESSAGE("3,000 streamed textures: ", measurement.MedianMs, " ms median frame");
			return measurement.MedianMs;
		});
		AssetManager::SetActive(nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

TEST_SUITE("PerfGPU.VFX")
{
	TEST_CASE("Render cost of 100,000 cubes under 1,000 decals")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		// Render100kCubes' scene under 1,000 decals spread over the grid, each 6 m wide and projecting down onto the cubes' tops
		// with a textured material whose color, normal and surface it lays: the CPU's decal list, the clusters' build and the
		// forward pass's decal loop, against Render100kCubes (provisional: the reference machine sets the budgets).
		constexpr size_t c_Count = 100'000;
		constexpr int c_DecalsPerSide = 32;
		constexpr uint32_t c_Decals = 1'000;
		Scene scene("DecalCubes");
		Perf::AddCameraAndLight(scene);
		Perf::CreateCubeGrid(scene, c_Count);
		MaterialProperties decalProperties;
		std::vector<uint8_t> checker;
		for (uint32_t texel = 0; texel < 64 * 64; texel++)
		{
			const bool dark = ((texel % 64) / 8 + texel / 512) % 2 == 0;
			AppendPixel(checker, dark ? 60 : 200, dark ? 50 : 160, 40, 255);
		}
		decalProperties.BaseColorMap = assets.AddTexture(64, 64, checker, TextureFormat::RGBA8SRGB, TextureFilter::Linear);
		decalProperties.NormalMap = assets.AddBumpyNormalMap(64);
		decalProperties.Roughness = 0.3f;
		const AssetHandle decalMaterial = assets.AddMaterial(decalProperties);
		const float side = static_cast<float>(std::ceil(std::sqrt(static_cast<double>(c_Count)))) * Perf::c_GridSpacing;
		const float cell = side / static_cast<float>(c_DecalsPerSide);
		for (uint32_t index = 0; index < c_Decals; index++)
		{
			const int x = static_cast<int>(index) % c_DecalsPerSide;
			const int z = static_cast<int>(index) / c_DecalsPerSide;
			Entity entity = scene.CreateEntity("Decal");
			entity.GetComponent<TransformComponent>().Translation = glm::vec3((static_cast<float>(x) + 0.5f) * cell - side * 0.5f, 1.0f,
				(static_cast<float>(z) + 0.5f) * cell - side * 0.5f);
			DecalComponent& decal = entity.AddComponent<DecalComponent>();
			decal.Material = decalMaterial;
			decal.Size = glm::vec3(6.0f, 2.0f, 6.0f);
		}
		SceneRenderer renderer(Perf::MeasuredRendererSpecification());
		renderer.SetViewportSize(c_Width, c_Height);
		const SceneCamera camera = GridView(c_Count);
		for (int frame = 0; frame < 32 && renderer.GetStats().Decals < c_Decals; frame++)
			REQUIRE(renderer.Render(scene, camera));
		REQUIRE(renderer.GetStats().Decals == c_Decals);
		const bool measuresGPU = Perf::MeasuresGPU();
		std::vector<std::string> keys = { "PerfGPU.VFX.Decals1k" };
		if (measuresGPU)
			keys.push_back("PerfGPU.VFX.Decals1kGPU");
		Perf::CheckBudgetsConfirmed(keys, [&]
		{
			const Perf::FrameMeasurement measurement = MeasureRender(gpu, renderer, scene, camera, "100k cubes under 1,000 decals");
			CHECK(GetDrawnCounts(renderer).Instances == c_Count);
			CHECK(renderer.GetStats().Decals == c_Decals);
			CHECK(renderer.GetStats().DecalShading);
			Perf::MetricValues values { { "PerfGPU.VFX.Decals1k", measurement.CPU.MedianMs } };
			if (measuresGPU)
				values.emplace("PerfGPU.VFX.Decals1kGPU", Perf::MeasureGPU(measurement));
			return values;
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

TEST_SUITE("Perf.VFX")
{
	TEST_CASE("10,000 decals come and go in one render scene sync each")
	{
		// A world cell or a scene of 10,000 decals streaming in and out: their records are sorted and merged in once per sync, not
		// shifted per decal (RenderDecals). Times only the syncs; the entities are made and destroyed outside them.
		constexpr uint32_t c_Decals = 10'000;
		const AssetHandle stain;
		const AssetHandle sign;
		Scene scene("DecalSync");
		RenderScene& renderScene = RenderScene::Get(scene);
		renderScene.Sync(nullptr);
		std::mt19937 random(7);
		std::uniform_int_distribution<int32_t> order(-DecalComponent::c_SortOrderRange, DecalComponent::c_SortOrderRange);
		std::vector<Entity> decals;
		std::vector<double> addTimes;
		std::vector<double> removeTimes;
		const auto timeSync = [&]()
		{
			const auto start = std::chrono::steady_clock::now();
			renderScene.Sync(nullptr);
			return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		};
		const auto measure = [&]()
		{
			addTimes.clear();
			removeTimes.clear();
			for (uint32_t sample = 0; sample < 7; sample++)
			{
				decals.clear();
				for (uint32_t index = 0; index < c_Decals; index++)
				{
					Entity entity = scene.CreateEntity("Decal");
					entity.GetComponent<TransformComponent>().Translation = glm::vec3(static_cast<float>(index % 100), 0.0f, static_cast<float>(index / 100));
					DecalComponent& decal = entity.AddComponent<DecalComponent>();
					decal.Material = index % 2 == 0 ? stain : sign;
					decal.SortOrder = order(random);
					decals.push_back(entity);
				}
				addTimes.push_back(timeSync());
				REQUIRE(renderScene.GetDecals().GetCount() == c_Decals);
				scene.DestroyEntities(decals);
				removeTimes.push_back(timeSync());
				REQUIRE(renderScene.GetDecals().GetCount() == 0);
			}
			const Perf::Measurement add = Perf::Summarize(addTimes);
			const Perf::Measurement remove = Perf::Summarize(removeTimes);
			MESSAGE("10,000 decals added: median ", add.MedianMs, " ms; removed: median ", remove.MedianMs, " ms");
			return Perf::MetricValues { { "Perf.VFX.DecalsAdd10k", add.MedianMs }, { "Perf.VFX.DecalsRemove10k", remove.MedianMs } };
		};
		Perf::CheckBudgetsConfirmed({ "Perf.VFX.DecalsAdd10k", "Perf.VFX.DecalsRemove10k" }, measure);
	}
}
