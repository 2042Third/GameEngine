#include <doctest/doctest.h>

#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Core/FrameProfiler.h"
#include "Strata/Core/Profiling.h"
#include "Strata/Renderer/GPUProfiler.h"
#include "Strata/Renderer/Renderer.h"

#include <algorithm>
#include <chrono>
#include <numeric>
#include <optional>
#include <vector>

using namespace Strata;

namespace
{

	// A shadowed scene of a few boxes in front of the camera: every pass of the scene renderer has work.
	struct TimedScene
	{
		Tests::SceneTestAssets Assets;
		Ref<Scene> TestScene = CreateRef<Scene>();
		SceneCamera Camera = Tests::LookAt({ 0.0f, 3.0f, 8.0f }, { 0.0f, 0.0f, 0.0f });

		TimedScene()
		{
			const AssetHandle material = Assets.AddMaterial(Tests::UnlitColor({ 0.8f, 0.4f, 0.2f, 1.0f }));
			for (int x = -2; x <= 2; x++)
			{
				for (int z = -2; z <= 2; z++)
					Tests::AddMesh(*TestScene, BuiltinAssets::CubeMesh, material, { static_cast<float>(x) * 1.5f, 0.0f, static_cast<float>(z) * 1.5f }, "Box");
			}
			Tests::AddSun(*TestScene, glm::normalize(glm::vec3(-0.3f, -1.0f, -0.4f)), 3.0f);
		}
	};

	// One application-like frame: the device's frame pacing, the renderer's frame (which resolves GPU times) and a render.
	void RunFrame(GraphicsDevice& device, FrameProfiler& profiler, SceneRenderer& renderer, TimedScene& timed, const SceneRenderOptions& options = {})
	{
		profiler.BeginFrame();
		REQUIRE(device.BeginFrame());
		Renderer::BeginFrame();
		const auto start = std::chrono::steady_clock::now();
		CHECK(renderer.Render(*timed.TestScene, timed.Camera, nullptr, options));
		const double work = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		device.EndFrame();
		profiler.EndFrame(work);
	}

	nvrhi::TextureHandle CreateTarget(nvrhi::IDevice* device, uint32_t size)
	{
		nvrhi::TextureDesc desc;
		desc.width = size;
		desc.height = size;
		desc.format = nvrhi::Format::RGBA8_UNORM;
		desc.isRenderTarget = true;
		desc.debugName = "TimerTarget";
		desc.initialState = nvrhi::ResourceStates::RenderTarget;
		desc.keepInitialState = true;
		desc.setClearValue(nvrhi::Color(0.0f));
		return device->createTexture(desc);
	}

}

TEST_SUITE("GPU.Renderer.Timers")
{

	TEST_CASE("Timestamps written outside and inside render passes read back in order without waiting")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!gpu.GetDevice().GetInfo().SupportsTimestamps)
		{
			MESSAGE("skipped: no timestamps");
			return;
		}
		nvrhi::IDevice* device = gpu.GetNvrhiDevice();
		Scope<GPUTimestampPool> pool = gpu.GetDevice().CreateTimestampPool(5);
		REQUIRE(pool);
		CHECK(pool->GetCount() == 5);

		constexpr uint32_t size = 512;
		nvrhi::TextureHandle target = CreateTarget(device, size);
		REQUIRE(target);
		nvrhi::FramebufferHandle framebuffer = device->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(target));
		nvrhi::GraphicsPipelineDesc pipelineDesc;
		pipelineDesc.VS = Renderer::GetShaderLibrary().Get("Debug/ColorTriangle.vert");
		pipelineDesc.PS = Renderer::GetShaderLibrary().Get("Debug/ColorTriangle.frag");
		pipelineDesc.primType = nvrhi::PrimitiveType::TriangleList;
		pipelineDesc.renderState.rasterState.setCullNone();
		pipelineDesc.renderState.depthStencilState.setDepthTestEnable(false).setDepthWriteEnable(false);
		pipelineDesc.renderState.blendState.targets[0].setBlendEnable(true).setSrcBlend(nvrhi::BlendFactor::One).setDestBlend(nvrhi::BlendFactor::One);
		nvrhi::GraphicsPipelineHandle pipeline = device->createGraphicsPipeline(pipelineDesc, framebuffer->getFramebufferInfo());
		REQUIRE(pipeline);
		nvrhi::GraphicsState state;
		state.pipeline = pipeline;
		state.framebuffer = framebuffer;
		state.viewport.addViewportAndScissorRect(nvrhi::Viewport(static_cast<float>(size), static_cast<float>(size)));

		// 0 and 4 lie outside render passes (around clears, which end them), 1 to 3 inside one: between draws of a render pass
		// that NVRHI keeps open, as the scene renderer's pass boundaries are.
		nvrhi::CommandListHandle commandList = device->createCommandList();
		commandList->open();
		commandList->clearTextureFloat(target, nvrhi::AllSubresources, nvrhi::Color(0.0f));
		pool->Write(commandList, 0);
		commandList->setGraphicsState(state);
		for (int draw = 0; draw < 200; draw++)
			commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
		pool->Write(commandList, 1);
		for (int draw = 0; draw < 200; draw++)
			commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
		pool->Write(commandList, 2);
		for (int draw = 0; draw < 200; draw++)
			commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
		pool->Write(commandList, 3);
		commandList->clearTextureFloat(target, nvrhi::AllSubresources, nvrhi::Color(0.0f));
		pool->Write(commandList, 4);
		commandList->close();

		std::vector<uint64_t> ticks(5, 0);
		CHECK_FALSE(pool->Read(0, 5, ticks)); // Not executed yet: unavailable, and the read does not wait
		REQUIRE(gpu.ExecuteAndWait(commandList));
		REQUIRE(pool->Read(0, 5, ticks));
		const double period = gpu.GetDevice().GetInfo().TimestampPeriodNs;
		std::vector<double> intervals;
		for (uint32_t index = 1; index < 5; index++)
		{
			CHECK(ticks[index] >= ticks[index - 1]);
			intervals.push_back(static_cast<double>((ticks[index] - ticks[index - 1]) & pool->GetValueMask()) * period * 1.0e-6);
		}
		// Drivers of tile-based GPUs may write a timestamp recorded inside a render pass when the pass ends (MoltenVK samples
		// Metal's counters at encoder boundaries), so the draws' time can fall into any of the first three intervals: only
		// their order and their sum are the same everywhere.
		MESSAGE("Timestamp intervals (ms): draws " << intervals[0] << ", " << intervals[1] << ", " << intervals[2] << "; clear " << intervals[3]);
		CHECK(intervals[0] + intervals[1] + intervals[2] > 0.0);

		// A reset makes them unavailable again, once the GPU ran it: until then Read may still return the earlier values
		// (GPUTimestampPool::Reset).
		pool->Reset(0, 5);
		gpu.GetDevice().WaitForIdle();
		CHECK_FALSE(pool->Read(0, 5, ticks));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("GPU stages resolve within the frames in flight, add up within the frames and never make a frame wait")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		GPUProfiler& gpuProfiler = Renderer::GetGPUProfiler();
		if (!gpuProfiler.IsEnabled())
		{
			MESSAGE("skipped: no timestamps");
			return;
		}
		FrameProfiler& profiler = FrameProfiler::Get();
		profiler.Reset();
		const RendererGPUStages& stages = RendererGPUStages::Get();

		TimedScene timed;
		SceneRenderer renderer;
		renderer.SetViewportSize(Tests::c_SceneTestSize, Tests::c_SceneTestSize);
		// Assets load and upload in the first frames.
		for (int frame = 0; frame < 10; frame++)
			RunFrame(gpu.GetDevice(), profiler, renderer, timed);
		REQUIRE(Tests::GetDrawnCounts(renderer).Instances == 25);

		std::vector<uint64_t> heardFrames;
		std::vector<bool> heardWithGPU;
		const uint32_t listener = profiler.AddFrameListener([&](const FrameSample& sample)
		{
			heardFrames.push_back(sample.Index);
			heardWithGPU.push_back(sample.HasGPU);
		}, FrameListenerTiming::WithGPU);

		const uint64_t firstMeasured = profiler.GetTotalFrameCount();
		const uint32_t latencyLimit = gpu.GetDevice().GetMaxFramesInFlight() + 2;
		const auto start = std::chrono::steady_clock::now();
		constexpr uint32_t c_Frames = 30;
		for (uint32_t frame = 0; frame < c_Frames; frame++)
			RunFrame(gpu.GetDevice(), profiler, renderer, timed);
		gpu.GetDevice().WaitForIdle();
		const double wallMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();

		// Every measured frame but the last few had its GPU times by the time MaxFramesInFlight + 2 frames followed it.
		double busySum = 0.0;
		uint32_t framesWithGPU = 0;
		for (uint32_t age = latencyLimit; age < c_Frames; age++)
		{
			const FrameSample sample = profiler.GetFrame(age);
			REQUIRE(sample.Index >= firstMeasured);
			INFO("frame " << sample.Index);
			CHECK(sample.HasGPU);
			CHECK(sample.GPULatencyFrames <= latencyLimit);
			if (!sample.HasGPU)
				continue;
			framesWithGPU++;
			busySum += sample.GPUBusyMs;
			// A scene that draws takes GPU time in its passes.
			CHECK(sample.GPUStageMs[stages.Shadows] > 0.0f);
			CHECK(sample.GPUStageMs[stages.Prepass] > 0.0f);
			CHECK(sample.GPUStageMs[stages.Opaque] > 0.0f);
			CHECK(sample.GPUStageMs[stages.Post] > 0.0f);
			// Without motion vectors or temporal anti-aliasing the frame has no such pass.
			CHECK(sample.GPUStageMs[stages.TAA] == 0.0f);
			// GPU stages are not CPU time.
			CHECK(sample.StageMs[stages.Opaque] == 0.0f);
			const float stageSum = std::accumulate(sample.GPUStageMs.begin(), sample.GPUStageMs.end(), 0.0f);
			CHECK(stageSum == doctest::Approx(sample.GPUBusyMs).epsilon(1e-4));
		}
		CHECK(framesWithGPU == c_Frames - latencyLimit);
		// The GPU runs the frames one after the other: their busy times fit in the time they took.
		CHECK(busySum <= wallMs);

		// The WithGPU listener heard of the frames in order, with their GPU times.
		REQUIRE(heardFrames.size() >= c_Frames - latencyLimit);
		for (size_t index = 0; index < heardFrames.size(); index++)
		{
			CHECK(heardFrames[index] == firstMeasured + index);
			CHECK(heardWithGPU[index]);
		}
		profiler.RemoveFrameListener(listener);

		// The summary's GPU part.
		const FrameProfileSummary summary = profiler.Summarize(c_Frames);
		CHECK(summary.GPU.Frames >= c_Frames - latencyLimit);
		CHECK(summary.GPU.Busy.P50 > 0.0f);
		CHECK(summary.GPU.LatencyFrames >= 1.0f);
		CHECK(summary.GPU.LatencyFrames <= static_cast<float>(latencyLimit));
		CHECK(summary.GPU.BoundBy != FrameBound::Unknown);

		// The renderer's own times: its stages, of a frame it rendered.
		renderer.ResolveGPUStats(true);
		const SceneRendererGPUStats& own = renderer.GetGPUStats();
		CHECK(own.HasTimes);
		CHECK(own.BusyMs > 0.0f);
		CHECK(own.Frame >= firstMeasured);
		CHECK(gpuProfiler.GetStats().Timestamps > 0);
		const auto findStage = [](const SceneRendererGPUStats& stats, FrameStageID stage)
		{
			return std::find_if(stats.StageMs.begin(), stats.StageMs.end(), [stage](const GPUStageTime& time) { return time.Stage == stage; }) != stats.StageMs.end();
		};
		CHECK_FALSE(findStage(own, stages.TAA));

		// Frames with motion vectors copy the motion history in GPU.TAA.
		SceneRenderOptions motion;
		motion.MotionVectors = true;
		const uint64_t firstMotion = profiler.GetTotalFrameCount();
		for (uint32_t frame = 0; frame < latencyLimit + 2; frame++)
			RunFrame(gpu.GetDevice(), profiler, renderer, timed, motion);
		gpu.GetDevice().WaitForIdle();
		renderer.ResolveGPUStats(true);
		REQUIRE(renderer.GetGPUStats().HasTimes);
		CHECK(renderer.GetGPUStats().Frame >= firstMotion);
		CHECK(findStage(renderer.GetGPUStats(), stages.TAA));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Everything a mirror's view costs the GPU counts as planar reflections, and the view's own stages stay the view's")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Renderer::GetGPUProfiler().IsEnabled())
		{
			MESSAGE("skipped: no timestamps");
			return;
		}
		if (!gpu.GetDevice().GetInfo().SupportsClipDistance)
		{
			MESSAGE("skipped: no clip distances");
			return;
		}
		FrameProfiler& profiler = FrameProfiler::Get();
		profiler.Reset();
		const RendererGPUStages& stages = RendererGPUStages::Get();

		TimedScene timed;
		Entity mirror = timed.TestScene->CreateEntity("Mirror");
		mirror.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
		mirror.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(20.0f);
		SceneRendererSpecification specification;
		specification.MaxPlanarReflections = 1;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(Tests::c_SceneTestSize, Tests::c_SceneTestSize);
		for (int frame = 0; frame < 20; frame++)
			RunFrame(gpu.GetDevice(), profiler, renderer, timed);
		gpu.GetDevice().WaitForIdle();
		REQUIRE(renderer.GetStats().PlanarReflections == 1);

		renderer.ResolveGPUStats(true);
		const SceneRendererGPUStats own = renderer.GetGPUStats();
		REQUIRE(own.HasTimes);
		SceneRenderer* mirrored = renderer.FindPlanarRenderer(mirror.GetHandle());
		REQUIRE(mirrored);
		mirrored->ResolveGPUStats(true);
		const SceneRendererGPUStats reflected = mirrored->GetGPUStats();
		REQUIRE(reflected.HasTimes);
		CHECK(reflected.Frame == own.Frame);
		// The frame's sums arrive with the frames that follow it.
		for (uint32_t frame = 0; frame < gpu.GetDevice().GetMaxFramesInFlight() + 2; frame++)
			RunFrame(gpu.GetDevice(), profiler, renderer, timed);
		const auto getMs = [](const SceneRendererGPUStats& stats, FrameStageID stage)
		{
			const auto found = std::find_if(stats.StageMs.begin(), stats.StageMs.end(), [stage](const GPUStageTime& time) { return time.Stage == stage; });
			return found == stats.StageMs.end() ? 0.0f : found->Milliseconds;
		};
		std::optional<FrameSample> sample;
		for (uint32_t age = 0; age < 20 && !sample; age++)
		{
			const FrameSample candidate = profiler.GetFrame(age);
			if (candidate.Index == own.Frame && candidate.HasGPU)
				sample = candidate;
		}
		REQUIRE(sample);
		// The passes on the surfaces are the view's, and the mirrored view's come on top of them in the frame's sums alone.
		const float surfaces = getMs(own, stages.PlanarReflections);
		CHECK(surfaces > 0.0f);
		CHECK(sample->GPUStageMs[stages.PlanarReflections] > surfaces);
		for (const FrameStageID stage : { stages.Shadows, stages.Prepass, stages.Opaque })
		{
			CHECK(getMs(own, stage) > 0.0f);
			CHECK(sample->GPUStageMs[stage] == doctest::Approx(getMs(own, stage)).epsilon(1e-3));
		}

		// The mirrored view's own record says what it did.
		CHECK(getMs(reflected, stages.Opaque) > 0.0f);
		CHECK(getMs(reflected, stages.PlanarReflections) == 0.0f);
		CHECK(sample->GPUStageMs[stages.PlanarReflections] == doctest::Approx(surfaces + reflected.BusyMs).epsilon(1e-3));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A frame whose timestamps are never executed is dropped without waiting, also in a slot written before")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!gpu.GetDevice().GetInfo().SupportsTimestamps)
		{
			MESSAGE("skipped: no timestamps");
			return;
		}
		// A profiler of its own, driven frame by frame, so the frame's slot is known.
		FrameProfilerSpecification specification;
		specification.SampleJobs = false;
		FrameProfiler frames(specification);
		const FrameStageID stage = frames.RegisterStage("GPU.Test", false, FrameStageKind::GPU);
		uint64_t heard = 0;
		frames.AddFrameListener([&heard](const FrameSample&) { heard++; }, FrameListenerTiming::WithGPU);
		GPUProfiler gpuProfiler(gpu.GetDevice(), frames);
		REQUIRE(gpuProfiler.IsEnabled());
		CHECK(frames.AreGPUTimesExpected());
		nvrhi::IDevice* device = gpu.GetNvrhiDevice();
		nvrhi::TextureHandle target = CreateTarget(device, 16);
		REQUIRE(target);
		nvrhi::CommandListHandle commandList = device->createCommandList();
		const auto recordTimedList = [&]()
		{
			commandList->open();
			{
				GPUPassTimer timer(&gpuProfiler, commandList.Get(), stage);
				commandList->clearTextureFloat(target, nvrhi::AllSubresources, nvrhi::Color(1.0f));
			}
			commandList->close();
		};

		// Every slot times a frame first, read before the slot opens again: the frame below reuses a slot whose timestamps of
		// an earlier frame were written, which stay readable until they are reset.
		for (uint32_t frame = 0; frame < gpuProfiler.GetSlotCount(); frame++)
		{
			frames.BeginFrame();
			gpuProfiler.BeginFrame();
			recordTimedList();
			REQUIRE(gpu.ExecuteAndWait(commandList));
			frames.EndFrame(0.001);
		}

		// This frame records a timed command list that is not executed.
		frames.BeginFrame();
		gpuProfiler.BeginFrame();
		const uint64_t unexecuted = frames.GetTotalFrameCount();
		const uint64_t resolved = gpuProfiler.GetStats().ResolvedFrames;
		CHECK(resolved == gpuProfiler.GetSlotCount());
		recordTimedList();
		frames.EndFrame(0.001);
		const uint64_t heardBefore = heard;

		// Once the GPU finished the frame's work, its times are given one more frame (drivers may make timestamps readable a
		// little after the work completed); still missing then, they can never arrive: the frame is resolved without them (not
		// with its slot's earlier times), without waiting for anything, and the listener hears of it.
		gpu.GetDevice().WaitForIdle();
		frames.BeginFrame();
		auto start = std::chrono::steady_clock::now();
		gpuProfiler.BeginFrame();
		CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(100));
		frames.EndFrame(0.001);
		CHECK(gpuProfiler.GetStats().DroppedFrames == 0);
		CHECK(gpuProfiler.GetStats().ResolvedFrames == resolved);
		CHECK(heard == heardBefore); // Its GPU times are awaited
		frames.BeginFrame();
		start = std::chrono::steady_clock::now();
		gpuProfiler.BeginFrame();
		CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(100));
		frames.EndFrame(0.001);
		CHECK(gpuProfiler.GetStats().DroppedFrames == 1);
		CHECK(gpuProfiler.GetStats().ResolvedFrames == resolved);
		const FrameSample dropped = frames.GetFrame(static_cast<uint32_t>(frames.GetTotalFrameCount() - 1 - unexecuted));
		CHECK(dropped.Index == unexecuted);
		CHECK_FALSE(dropped.HasGPU);
		CHECK(heard > heardBefore);

		// NVRHI frees a command list's buffer only once it was executed: it runs now, into timestamps that were reset and
		// never written, before the profiler goes.
		REQUIRE(gpu.ExecuteAndWait(commandList));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A frame's timed command lists execute in any order, also one whose timer ran on into the frame")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!gpu.GetDevice().GetInfo().SupportsTimestamps)
		{
			MESSAGE("skipped: no timestamps");
			return;
		}
		FrameProfilerSpecification specification;
		specification.SampleJobs = false;
		FrameProfiler frames(specification);
		const FrameStageID first = frames.RegisterStage("GPU.First", false, FrameStageKind::GPU);
		const FrameStageID second = frames.RegisterStage("GPU.Second", false, FrameStageKind::GPU);
		GPUProfiler gpuProfiler(gpu.GetDevice(), frames);
		REQUIRE(gpuProfiler.IsEnabled());
		nvrhi::IDevice* device = gpu.GetNvrhiDevice();
		nvrhi::TextureHandle target = CreateTarget(device, 16);
		REQUIRE(target);
		nvrhi::CommandListHandle commandList = device->createCommandList();
		// Open beside the first one, as the geometry pool's list is beside the upload batch's (NVRHI lets one immediate
		// command list be open at a time).
		nvrhi::CommandListHandle other = device->createCommandList(nvrhi::CommandListParameters().setEnableImmediateExecution(false));
		const auto timedList = [&](FrameStageID stage)
		{
			commandList->open();
			{
				GPUPassTimer timer(&gpuProfiler, commandList.Get(), stage);
				commandList->clearTextureFloat(target, nvrhi::AllSubresources, nvrhi::Color(1.0f));
			}
			commandList->close();
			REQUIRE(gpu.ExecuteAndWait(commandList));
		};
		// Runs frames until the GPU's times of frame `index` arrived, and returns its sample.
		const auto resolvedFrame = [&](uint64_t index)
		{
			for (uint32_t frame = 0; frame < gpuProfiler.GetSlotCount(); frame++)
			{
				frames.BeginFrame();
				gpuProfiler.BeginFrame();
				frames.EndFrame(0.001);
			}
			gpuProfiler.Resolve(true);
			const FrameSample sample = frames.GetFrame(static_cast<uint32_t>(frames.GetTotalFrameCount() - 1 - index));
			REQUIRE(sample.Index == index);
			return sample;
		};

		// Every slot written once (twice over), so a slot opened again holds the timestamps of its earlier frame: the
		// validation layer reports a write into one before its reset ran.
		for (uint32_t frame = 0; frame < 2 * gpuProfiler.GetSlotCount(); frame++)
		{
			frames.BeginFrame();
			gpuProfiler.BeginFrame();
			timedList(first);
			timedList(second);
			frames.EndFrame(0.001);
		}
		CHECK(gpuProfiler.GetStats().ResolvedFrames >= gpuProfiler.GetSlotCount());
		const uint64_t dropped = gpuProfiler.GetStats().DroppedFrames;
		const uint64_t skipped = gpuProfiler.GetStats().SkippedTimestamps;

		// The list whose timer started first executes last: as the upload batch's list, opened by the frame's first upload,
		// runs after the list the geometry pool's growth executes meanwhile.
		frames.BeginFrame();
		gpuProfiler.BeginFrame();
		commandList->open();
		{
			GPUPassTimer late(&gpuProfiler, commandList.Get(), first);
			commandList->clearTextureFloat(target, nvrhi::AllSubresources, nvrhi::Color(0.5f));
			other->open();
			{
				GPUPassTimer early(&gpuProfiler, other.Get(), second);
				other->clearTextureFloat(target, nvrhi::AllSubresources, nvrhi::Color(0.25f));
			}
			other->close();
			REQUIRE(gpu.ExecuteAndWait(other));
		}
		commandList->close();
		REQUIRE(gpu.ExecuteAndWait(commandList));
		const uint64_t reordered = frames.GetTotalFrameCount();
		frames.EndFrame(0.001);
		const FrameSample reorderedSample = resolvedFrame(reordered);
		CHECK(reorderedSample.HasGPU);
		CHECK(reorderedSample.GPUStageMs[first] > 0.0f);
		CHECK(reorderedSample.GPUStageMs[second] > 0.0f);

		// A timer started in one frame runs on into the next, where another list's timer starts before it moves on, and its
		// list executes first: both time the new frame.
		frames.BeginFrame();
		gpuProfiler.BeginFrame();
		commandList->open();
		uint64_t spanned = 0;
		{
			GPUPassTimer timer(&gpuProfiler, commandList.Get(), first);
			commandList->clearTextureFloat(target, nvrhi::AllSubresources, nvrhi::Color(0.5f));
			frames.EndFrame(0.001);
			frames.BeginFrame();
			gpuProfiler.BeginFrame();
			spanned = frames.GetTotalFrameCount();
			other->open();
			{
				GPUPassTimer started(&gpuProfiler, other.Get(), first);
				other->clearTextureFloat(target, nvrhi::AllSubresources, nvrhi::Color(0.75f));
			}
			other->close();
			timer.Next(second);
			commandList->clearTextureFloat(target, nvrhi::AllSubresources, nvrhi::Color(0.25f));
		}
		commandList->close();
		REQUIRE(gpu.ExecuteAndWait(commandList));
		REQUIRE(gpu.ExecuteAndWait(other));
		frames.EndFrame(0.001);
		const FrameSample spannedSample = resolvedFrame(spanned);
		CHECK(spannedSample.HasGPU);
		CHECK(spannedSample.GPUStageMs[first] > 0.0f);
		CHECK(spannedSample.GPUStageMs[second] > 0.0f);
		CHECK(gpuProfiler.GetStats().SkippedTimestamps == skipped);
		CHECK(gpuProfiler.GetStats().DroppedFrames == dropped);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The back buffer's first preparation in a frame is timed as the Present stage, outside the work time")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		FrameProfiler& profiler = FrameProfiler::Get();
		profiler.Reset();
		const FrameStageID present = profiler.FindStage("Present");
		REQUIRE(present != c_InvalidFrameStage);
		CHECK_FALSE(profiler.IsStageInWorkTime(present));
		const FrameStageID ui = profiler.RegisterStage("Test.UI");
		REQUIRE(ui != c_InvalidFrameStage);
		float presentMs = 0.0f;
		const uint32_t listener = profiler.AddFrameListener([&](const FrameSample& frame) { presentMs += frame.StageMs[present]; });

		// The editor's first use of the back buffer is inside its UI stage (where MoltenVK waits for the display's image).
		// Headless, the device has no image and returns at once: a short time, so many frames, as one frame's can be below
		// the clock's resolution.
		double outOfWorkSeconds = 0.0;
		for (int frame = 0; frame < 200; frame++)
		{
			profiler.BeginFrame();
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			{
				ST_PROFILE_STAGE("Test.UI");
				CHECK(Renderer::PrepareBackBuffer() == nullptr);
				CHECK(Renderer::PrepareBackBuffer() == nullptr); // Prepared already: no second wait
				outOfWorkSeconds += profiler.GetOutOfWorkSeconds();
			}
			gpu.GetDevice().EndFrame();
			profiler.EndFrame(0.001);
		}
		profiler.RemoveFrameListener(listener);
		CHECK(presentMs > 0.0f);
		CHECK(outOfWorkSeconds > 0.0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
