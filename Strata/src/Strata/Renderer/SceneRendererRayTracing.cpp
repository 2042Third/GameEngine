#include "stpch.h"
#include "Strata/Renderer/SceneRenderer.h"

#include "Strata/Renderer/GraphicsDevice.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/RayTracingScene.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RenderSceneGPU.h"
#include "Strata/Renderer/SceneRendererGlobalIllumination.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"

#include <algorithm>
#include <span>
#include <utility>
#include <vector>

// A scene renderer's ray tracing: when a frame has the scene ready to trace (RayTracingScene), and the rays of
// SceneRenderOptions::RayTracing.
namespace Strata
{

	namespace
	{

		constexpr uint32_t c_RayQueryGroupSize = 64; // Debug/ShadeRays.comp's numthreads
		// What global illumination's rays need: they stand for a wide share of what a probe sees, so coarse triangles and textures do.
		constexpr RaySceneSettings c_GlobalIlluminationRays { .Reach = 200.0f, .MinAngle = 0.0035f, .LevelError = 0.02f, .TextureDetail = 0.05f };

	}

	std::optional<RaySceneSettings> SceneRenderer::GetRayTracingSettings(const SceneRenderOptions& options) const
	{
		if (!Renderer::GetGraphicsDevice().GetInfo().SupportsRayQuery)
			return std::nullopt;
		std::optional<RaySceneSettings> settings;
		const auto add = [&settings](const RaySceneSettings& needed) { settings = settings ? RaySceneSettings::Merge(*settings, needed) : needed; };
		if (options.RayTracing.Enabled)
			add(options.RayTracing.Scene);
		if (const std::optional<RaySceneSettings> pathTracing = GetPathTracingScene(options))
			add(*pathTracing);
		if (m_GIFrame && m_GI->Layout.Rays)
			add(c_GlobalIlluminationRays);
		if (m_TracedReflectionsWanted)
			add(RaySceneSettings {});
		return settings;
	}

	bool SceneRenderer::IsRaySceneReady() const
	{
		return m_RayTracingScene && m_RayTracingScene->IsReady() && m_RayTracingRefusal != RayTracingRefusal::Structures;
	}

	void SceneRenderer::ReleaseRayTracing()
	{
		std::vector<nvrhi::ResourceHandle> released;
		const auto release = [&released](nvrhi::BufferHandle& buffer)
		{
			if (buffer)
				released.emplace_back(buffer.Get());
			buffer = nullptr;
		};
		release(m_RayQueryInputs);
		release(m_RayQueryResults);
		if (!released.empty())
			Renderer::ReleaseDeferred(std::move(released));
		m_RayTracingScene.reset(); // Lets go of its own the same way
	}

	void SceneRenderer::PrepareRayTracing(const RenderScene& renderScene, const SceneCamera& camera, const SceneRenderOptions& options, nvrhi::ICommandList* commandList,
		GPUPassTimer& gpuTimer)
	{
		m_RayTracingFrame = false;
		const std::optional<RaySceneSettings> settings = GetRayTracingSettings(options);
		if (!settings)
		{
			if (m_RayTracingScene)
				ReleaseRayTracing();
			m_RayTracingPause = 0;
			m_RayTracingFailed = false;
			return;
		}
		if (m_RayTracingPause > 0)
		{
			m_RayTracingPause--;
			return;
		}
		if (!m_RayTracingPrograms)
			m_RayTracingPrograms = RayTracingPrograms::Create(m_Device);
		if (!m_RayTracingPrograms)
		{
			if (!m_RayTracingFailed)
				m_Errors.Report("failed to create the ray tracing scene's pipelines (see the previous error)");
			m_RayTracingFailed = true;
			m_RayTracingPause = c_RayTracingPauseFrames;
			return;
		}

		ST_PROFILE_STAGE("Render.RayScene");
		const FrameStageID stage = gpuTimer.GetStage();
		gpuTimer.Next(RendererGPUStages::Get().RayScene);
		commandList->beginMarker("RayScene");
		if (!m_RayTracingScene)
			m_RayTracingScene = CreateScope<RayTracingScene>(m_Device, m_RayTracingPrograms, m_Specification.DebugName);
		RayTracingScene::Frame frame;
		frame.Scene = &renderScene;
		frame.SceneGPU = m_SceneGPU;
		frame.Manager = m_Assets.GetManager();
		frame.Assets = &m_Assets;
		frame.Camera = &camera;
		frame.ViewportHeight = static_cast<float>(m_ViewportSize.y);
		frame.Filter = &m_ProxyFilter;
		frame.Textures = &m_VisibleTextures;
		frame.Timer = &gpuTimer;
		std::string error = "the ray tracing scene was refused (SetRayTracingRefusal)";
		m_RayTracingFrame = m_RayTracingRefusal != RayTracingRefusal::Scene && m_RayTracingScene->Update(commandList, frame, *settings, error);
		commandList->endMarker();
		gpuTimer.Next(stage);
		if (!m_RayTracingFrame)
		{
			// The frame is drawn without rays, and the log says why: once, however often it is tried again.
			if (!m_RayTracingFailed)
				m_Errors.Report(error);
			m_RayTracingFailed = true;
			ReleaseRayTracing();
			m_RayTracingPause = c_RayTracingPauseFrames;
			return;
		}
		m_RayTracingFailed = false;
		m_Stats.RayTracing = true;
		m_Stats.RayTracingReady = IsRaySceneReady();
		m_Stats.RayScene = m_RayTracingScene->GetStats();
		bool traced = false;
		if (!options.RayTracing.Queries.empty())
		{
			traced = TraceRayQueries(commandList, options.RayTracing.Queries, gpuTimer);
			gpuTimer.Next(stage);
		}
		if (!traced)
		{
			if (m_RayQueryResults)
				Renderer::ReleaseDeferred({ nvrhi::ResourceHandle(m_RayQueryResults.Get()) });
			m_RayQueryResults = nullptr;
		}
	}

	void SceneRenderer::ReportTracedAnimators(Scene& scene)
	{
		const std::span<const entt::entity> animators = m_RayTracingScene->GetAnimators();
		ISkinningPoses* poses = animators.empty() ? nullptr : scene.GetService<ISkinningPoses>();
		if (!poses)
			return;
		for (const entt::entity animator : animators)
		{
			// Those the view shows were reported (ReportVisibleAnimators, which sorted them).
			if (!std::binary_search(m_VisibleAnimators.begin(), m_VisibleAnimators.end(), animator) && poses->ReportVisible(animator))
				m_Stats.StalePoses++;
		}
	}

	bool SceneRenderer::TraceRayQueries(nvrhi::ICommandList* commandList, std::span<const RenderData::RayQueryInput> queries, GPUPassTimer& gpuTimer)
	{
		if (!m_RayQueryLayout)
		{
			nvrhi::BindingLayoutDesc layout;
			layout.visibility = nvrhi::ShaderType::Compute;
			layout.bindings = { nvrhi::BindingLayoutItem::StructuredBuffer_SRV(90), nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0),
				nvrhi::BindingLayoutItem::PushConstants(5, sizeof(uint32_t)) };
			m_RayQueryLayout = Renderer::GetPipelines().GetBindingLayout(layout);
		}
		nvrhi::ComputePipelineHandle& pipeline = m_NearFieldFrame ? m_RayQueryNearFieldPipeline : m_FieldFrame ? m_RayQueryFieldPipeline : m_RayQueryPipeline;
		if (!pipeline)
		{
			const char* shader = m_NearFieldFrame ? "Debug/ShadeRaysFieldNear.comp" : m_FieldFrame ? "Debug/ShadeRaysField.comp" : "Debug/ShadeRays.comp";
			nvrhi::ComputePipelineDesc desc;
			desc.CS = Renderer::GetShaderLibrary().Get(shader);
			ST_CORE_VERIFY(desc.CS, "SceneRenderer: shader {} is missing", shader);
			desc.bindingLayouts = { m_SceneBindingLayout, Renderer::GetBindlessTextures().GetLayout(), m_RayTracingPrograms->Layout, m_RayQueryLayout };
			pipeline = Renderer::GetPipelines().GetComputePipeline(desc);
		}
		bool recreated = false;
		if (!pipeline || !EnsureBufferCapacity(m_RayQueryInputs, queries.size(), sizeof(RenderData::RayQueryInput), "RayQueryInputs", recreated)
			|| !EnsureBufferCapacity(m_RayQueryResults, queries.size(), sizeof(RenderData::RayQueryResult), "RayQueryResults", recreated, BufferKind::StructuredUAV))
			return false;
		const uint32_t count = static_cast<uint32_t>(queries.size());
		nvrhi::BindingSetDesc desc;
		desc.bindings = { nvrhi::BindingSetItem::StructuredBuffer_SRV(90, m_RayQueryInputs), nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_RayQueryResults),
			nvrhi::BindingSetItem::PushConstants(5, sizeof(uint32_t)) };
		// Of this frame alone: the command list keeps it while the GPU needs it.
		const nvrhi::BindingSetHandle set = m_Device->createBindingSet(desc, m_RayQueryLayout);
		if (!set)
			return false;
		commandList->writeBuffer(m_RayQueryInputs, queries.data(), queries.size_bytes());
		gpuTimer.Next(RendererGPUStages::Get().RayQueries); // The rays alone, not their upload
		nvrhi::ComputeState state;
		state.pipeline = pipeline;
		state.bindings = { m_SceneBindingSet, Renderer::GetBindlessTextures().GetTable(), m_RayTracingScene->GetBindingSet(), set };
		commandList->setComputeState(state);
		commandList->setPushConstants(&count, sizeof(count));
		commandList->dispatch((count + c_RayQueryGroupSize - 1) / c_RayQueryGroupSize);
		return true;
	}

}
