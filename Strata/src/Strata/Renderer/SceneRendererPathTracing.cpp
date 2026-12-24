#include "stpch.h"
#include "Strata/Renderer/SceneRenderer.h"

#include "Strata/Renderer/GraphicsDevice.h"
#include "Strata/Renderer/PathTracing.h"
#include "Strata/Renderer/PostProcessMath.h"
#include "Strata/Renderer/RayTracingScene.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RenderSceneGPU.h"
#include "Strata/Renderer/TextureTable.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

// The path-traced view (SceneRenderOptions::PathTracing; Docs/DeveloperGuide.md, "The path-traced view"): the frame's samples
// (RayTracing/PathTrace.comp), their sum, and the average written over the HDR image before the exposure and the post effects.
namespace Strata
{

	namespace
	{

		constexpr uint32_t c_PathGroupSize = 8; // RayTracing/PathTrace.comp's numthreads
		constexpr nvrhi::Format c_AccumulationFormat = nvrhi::Format::RGBA32_FLOAT;
		constexpr uint64_t c_AccumulationTexelBytes = 16;
		// A failure (memory, most likely) is not tried again every frame.
		constexpr uint32_t c_PathTracingPauseFrames = 120;

		// ST_PATH_BACKGROUND_* of RayTracing/PathTrace.comp.
		constexpr uint32_t c_BackgroundColor = 0;
		constexpr uint32_t c_BackgroundEnvironment = 1;
		constexpr uint32_t c_BackgroundAtmosphere = 2;

		// What surfaces must be like for a picture to be compared with: nothing left out for its size or distance, nearly full detail,
		// and the textures' levels the view itself would need.
		constexpr RaySceneSettings c_PathRayScene { .Reach = 0.0f, .MinAngle = 0.0f, .LevelError = 0.002f, .TextureDetail = 1.0f };

		// Mirrors RayTracing/PathTrace.comp's push constants.
		struct PathTraceParameters
		{
			glm::mat4 InverseViewProjection = glm::mat4(1.0f);
			uint32_t FirstSample = 0;
			uint32_t SampleCount = 0;
			uint32_t MaxBounces = PathTracing::c_MaxBounces;
			uint32_t Background = c_BackgroundColor;
			glm::vec3 ClearColor = glm::vec3(0.0f);
			float ConeWidth = 0.0f;
			float ConeSpread = 0.0f;
		};
		static_assert(sizeof(PathTraceParameters) == 100);
		static_assert(sizeof(PathTraceParameters) <= 128, "The push constants every Vulkan device has");

	}

	std::optional<RaySceneSettings> SceneRenderer::GetPathTracingScene(const SceneRenderOptions& options)
	{
		if (!options.PathTracing.Enabled || options.LightingView != SceneLightingView::None || options.ProbeCapture)
			return std::nullopt;
		return c_PathRayScene;
	}

	void SceneRenderer::ReleasePathTracing(std::vector<nvrhi::ResourceHandle>& released)
	{
		if (!m_PathTracing)
			return;
		const auto release = [&released](auto& handle)
		{
			if (handle)
				released.emplace_back(handle.Get());
			handle = nullptr;
		};
		release(m_PathTracing->TraceSet);
		release(m_PathTracing->ShowSet);
		release(m_PathTracing->Target);
		release(m_PathTracing->Accumulation);
		m_PathTracing.reset();
	}

	bool SceneRenderer::EnsurePathTracingResources()
	{
		if (!m_PathTraceLayout)
		{
			nvrhi::BindingLayoutDesc layout;
			layout.visibility = nvrhi::ShaderType::Compute;
			layout.bindings = { nvrhi::BindingLayoutItem::Texture_UAV(0), nvrhi::BindingLayoutItem::PushConstants(5, sizeof(PathTraceParameters)) };
			m_PathTraceLayout = m_Device->createBindingLayout(layout);
			nvrhi::BindingLayoutDesc showLayout;
			showLayout.visibility = nvrhi::ShaderType::Pixel;
			showLayout.bindings = { nvrhi::BindingLayoutItem::Texture_SRV(0), nvrhi::BindingLayoutItem::PushConstants(0, sizeof(float)) };
			m_PathShowLayout = m_Device->createBindingLayout(showLayout);
		}
		if (!m_PathTracePipeline)
		{
			nvrhi::ComputePipelineDesc desc;
			desc.CS = Renderer::GetShaderLibrary().Get("RayTracing/PathTrace.comp");
			m_PathShowPixelShader = Renderer::GetShaderLibrary().Get("RayTracing/ShowPathTrace.frag");
			ST_CORE_VERIFY(desc.CS && m_PathShowPixelShader, "SceneRenderer: the path-traced view's shaders are missing");
			desc.bindingLayouts = { m_SceneBindingLayout, Renderer::GetBindlessTextures().GetLayout(), m_RayTracingPrograms->Layout, m_PathTraceLayout };
			m_PathTracePipeline = m_Device->createComputePipeline(desc);
			if (!m_PathTracePipeline)
				return false;
		}
		if (m_PathTracing->Accumulation && m_PathTracing->Size == m_ViewportSize)
			return true;

		// A resize lets go of everything first (ReleaseRenderTargets), so there is nothing to replace here.
		nvrhi::TextureDesc desc;
		desc.width = m_ViewportSize.x;
		desc.height = m_ViewportSize.y;
		desc.format = c_AccumulationFormat;
		desc.debugName = m_Specification.DebugName + ".PathTracing";
		desc.isUAV = true;
		desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
		desc.keepInitialState = true;
		const nvrhi::TextureHandle accumulation = m_Device->createTexture(desc);
		if (!accumulation)
			return false;
		nvrhi::BindingSetDesc traceSet;
		traceSet.bindings = { nvrhi::BindingSetItem::Texture_UAV(0, accumulation), nvrhi::BindingSetItem::PushConstants(5, sizeof(PathTraceParameters)) };
		nvrhi::BindingSetDesc showSet;
		showSet.bindings = { nvrhi::BindingSetItem::Texture_SRV(0, accumulation), nvrhi::BindingSetItem::PushConstants(0, sizeof(float)) };
		m_PathTracing->TraceSet = m_Device->createBindingSet(traceSet, m_PathTraceLayout);
		m_PathTracing->ShowSet = m_Device->createBindingSet(showSet, m_PathShowLayout);
		m_PathTracing->Target = m_Device->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(m_HDRTexture));
		if (!m_PathTracing->TraceSet || !m_PathTracing->ShowSet || !m_PathTracing->Target)
			return false;
		m_PathTracing->Accumulation = accumulation;
		m_PathTracing->Size = m_ViewportSize;
		return true;
	}

	void SceneRenderer::CountPathTracingGaps(const RenderScene& renderScene, const RenderData::FrameConstants& frame)
	{
		auto& missing = m_Stats.PathTracing.Missing;
		const auto set = [&missing](PathTracingGap gap, uint32_t count) { missing[static_cast<size_t>(gap)] = count; };

		// Effects' own lights go with the particles.
		uint32_t lamps = 0;
		for (const RenderData::LightRecord& record : renderScene.GetLights().GetRecords())
			lamps += record.SpotAngles.z == RenderData::c_LightRecordDrawn ? 1u : 0u;
		const uint32_t transient = renderScene.GetLights().GetTransientCount();
		set(PathTracingGap::Lamps, lamps > transient ? lamps - transient : 0u);

		// A character is what one animator poses, however many meshes it wears; a skinned mesh without one stands alone.
		std::vector<entt::entity>& animators = m_PathTracing->Animators;
		animators.clear();
		uint32_t alone = 0;
		for (uint32_t skin = 0; skin < renderScene.GetSkinProxyCount(); skin++)
		{
			const entt::entity animator = renderScene.GetSkinAnimator(renderScene.GetSkinProxy(skin));
			if (animator == entt::null)
				alone++;
			else
				animators.push_back(animator);
		}
		std::sort(animators.begin(), animators.end());
		const auto distinct = std::unique(animators.begin(), animators.end());
		set(PathTracingGap::Characters, alone + static_cast<uint32_t>(distinct - animators.begin()));

		set(PathTracingGap::SunDisk, m_AtmosphereFrame && frame.SkyParams.y > 0.0f && frame.SunDiskDirection.w > 0.0f ? 1u : 0u);
		set(PathTracingGap::Haze, frame.FogParams.z > 0.0f ? 1u : 0u);
		set(PathTracingGap::Fog, frame.FogParams.x > 0.0f ? 1u : 0u);
		const RaySceneStats& scene = m_RayTracingScene->GetStats();
		set(PathTracingGap::Glass, scene.GlassMaterials);
		set(PathTracingGap::Blended, scene.BlendedMaterials);
		set(PathTracingGap::Clearcoat, scene.CoatedMaterials);
		set(PathTracingGap::Decals, renderScene.GetDecals().GetCount());
		set(PathTracingGap::Particles, m_Stats.Effects.AliveParticles);
	}

	bool SceneRenderer::RenderPathTracing(nvrhi::ICommandList* commandList, const RenderScene& renderScene, const SceneCamera& camera, const SceneRenderOptions& options,
		const RenderData::FrameConstants& frame, const PostProcessComponent& postProcess, GPUPassTimer& gpuTimer)
	{
		if (!GetPathTracingScene(options) || !m_RayTracingFrame)
		{
			std::vector<nvrhi::ResourceHandle> released;
			ReleasePathTracing(released);
			if (!released.empty())
				Renderer::ReleaseDeferred(std::move(released));
			m_PathTracingPause = 0;
			return false;
		}
		if (m_PathTracingPause > 0)
		{
			m_PathTracingPause--;
			return false;
		}
		if (!m_PathTracing)
			m_PathTracing = CreateScope<PathTracingState>();
		if (!EnsurePathTracingResources())
		{
			// The normal picture is shown, and the frame says why.
			m_Errors.Report(fmt::format("failed to create the path-traced view's {}x{} image (see the previous error)", m_ViewportSize.x, m_ViewportSize.y));
			std::vector<nvrhi::ResourceHandle> released;
			ReleasePathTracing(released);
			Renderer::ReleaseDeferred(std::move(released));
			m_PathTracingPause = c_PathTracingPauseFrames;
			return false;
		}
		PathTracingState& state = *m_PathTracing;
		PathTracingStats& stats = m_Stats.PathTracing;
		stats.Bytes = static_cast<uint64_t>(state.Size.x) * state.Size.y * c_AccumulationTexelBytes;
		CountPathTracingGaps(renderScene, frame);

		PathTraceParameters parameters;
		parameters.InverseViewProjection = glm::mat4(glm::inverse(glm::dmat4(frame.UnjitteredViewProjection)));
		parameters.ClearColor = glm::vec3(PostProcessMath::SRGBToLinear(camera.ClearColor.r), PostProcessMath::SRGBToLinear(camera.ClearColor.g),
			PostProcessMath::SRGBToLinear(camera.ClearColor.b));
		if (frame.EnvironmentParams.w > 0.0f && frame.SkyParams.y > 0.0f)
			parameters.Background = m_AtmosphereFrame ? c_BackgroundAtmosphere : c_BackgroundEnvironment;
		// What a pixel spans: at every distance alike when orthographic, else a meter away.
		const float pixel = 2.0f / (std::max(std::abs(camera.Projection[1][1]), 1e-6f) * static_cast<float>(m_ViewportSize.y));
		(camera.Orthographic ? parameters.ConeWidth : parameters.ConeSpread) = pixel;

		PathTracing::Inputs inputs;
		inputs.ViewProjection = frame.UnjitteredViewProjection;
		inputs.CameraPosition = frame.CameraPosition;
		inputs.Size = m_ViewportSize;
		inputs.SceneId = renderScene.GetId();
		inputs.ProxyVersion = renderScene.GetProxyVersion();
		inputs.InstanceVersion = renderScene.GetInstanceVersion();
		inputs.VisibilityVersion = renderScene.GetVisibilityVersion();
		inputs.TablesVersion = m_SceneGPU->GetTablesVersion();
		inputs.TexturesVersion = Renderer::GetTextureTable().GetUploadVersion();
		inputs.GeometryVersion = m_RayTracingScene->GetGeometryVersion();
		inputs.Environment = m_Environment;
		inputs.SunDirection = frame.DirectionalLightDirection;
		inputs.SunColor = frame.DirectionalLightColor;
		inputs.Ambient = frame.AmbientColor;
		inputs.EnvironmentParams = frame.EnvironmentParams;
		inputs.Background = glm::vec4(parameters.ClearColor, static_cast<float>(parameters.Background));
		inputs.Details = glm::vec4(frame.SkyParams.x, frame.ShadowParams.x, frame.ReflectionParams.w, frame.MaterialParams.x);
		// The atmosphere's tables are written in place, in frames that say so.
		state.Samples.Follow(inputs, m_Stats.AtmosphereSkyViewUpdates > 0 || m_Stats.AtmosphereTableUpdates > 0);

		if (m_ResolvedGPURecord != 0 && m_ResolvedGPURecord != state.MeasuredRecord)
		{
			state.MeasuredRecord = m_ResolvedGPURecord;
			for (const GPUStageTime& stage : m_GPUStats.StageMs)
			{
				if (stage.Stage == RendererGPUStages::Get().PathTracing)
					state.FrameBudget.Measure(m_ResolvedGPURecord, stage.Milliseconds);
			}
		}

		// Rays would pass through what is still on its way: the normal picture stands in.
		const bool shown = m_RayTracingScene->IsReady() && !options.PathTracing.ShowNormal;
		const uint32_t limit = std::max(options.PathTracing.MaxSamples, 1u);
		uint32_t samples = 0;
		if (shown)
			samples = state.FrameBudget.Choose(options.PathTracing.FrameMilliseconds, limit - std::min(state.Samples.GetSamples(), limit));
		state.FrameBudget.Record(m_GPURecords[m_GPURecordIndex].Slot, samples);
		if (!shown)
		{
			stats.Samples = state.Samples.GetSamples();
			stats.Finished = stats.Samples >= limit;
			stats.Restarts = state.Samples.GetRestarts();
			return false;
		}

		// The exposure meters the normal picture, so both are seen through the same one (and grain does not pump it).
		if (postProcess.AutoExposure && !options.HDROutput && !m_HistogramRecorded)
		{
			nvrhi::IBindingSet* metered = m_TemporalResolved ? m_TemporalExposureSets[m_HistoryIndex].Get() : m_ExposureBindingSet.Get();
			if (metered)
			{
				commandList->beginMarker("ExposureHistogram");
				RecordExposureHistogram(commandList, postProcess, metered);
				commandList->endMarker();
				m_HistogramRecorded = true;
			}
		}

		const FrameStageID stage = gpuTimer.GetStage();
		gpuTimer.Next(RendererGPUStages::Get().PathTracing);
		commandList->beginMarker("PathTracing");
		if (samples > 0)
		{
			parameters.FirstSample = state.Samples.Take(samples);
			parameters.SampleCount = samples;
			nvrhi::ComputeState compute;
			compute.pipeline = m_PathTracePipeline;
			compute.bindings = { m_SceneBindingSet, Renderer::GetBindlessTextures().GetTable(), m_RayTracingScene->GetBindingSet(), state.TraceSet };
			commandList->setComputeState(compute);
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->dispatch((m_ViewportSize.x + c_PathGroupSize - 1) / c_PathGroupSize, (m_ViewportSize.y + c_PathGroupSize - 1) / c_PathGroupSize);
		}
		DrawFullscreen(commandList, GetFullscreenPipeline(m_PathShowPipelines, m_PathShowPixelShader, m_PathShowLayout, state.Target->getFramebufferInfo()), state.Target,
			state.ShowSet, &m_PreExposure, sizeof(m_PreExposure));
		commandList->endMarker();
		gpuTimer.Next(stage);

		stats.Shown = true;
		stats.SamplesAdded = samples;
		stats.Samples = state.Samples.GetSamples();
		stats.Finished = stats.Samples >= limit;
		stats.Restarts = state.Samples.GetRestarts();
		return true;
	}

}
