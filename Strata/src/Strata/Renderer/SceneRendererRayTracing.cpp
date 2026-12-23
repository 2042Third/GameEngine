#include "stpch.h"
#include "Strata/Renderer/SceneRenderer.h"

#include "Strata/Renderer/GraphicsDevice.h"
#include "Strata/Renderer/RayTracingScene.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RenderSceneGPU.h"

#include <utility>
#include <vector>

// A scene renderer's ray tracing: when a frame has the scene ready to trace (RayTracingScene), and the rays of
// SceneRenderOptions::RayTracing.
namespace Strata
{

	namespace
	{

		constexpr uint32_t c_RayQueryGroupSize = 64; // Debug/ShadeRays.comp's numthreads

	}

	std::optional<RaySceneSettings> SceneRenderer::GetRayTracingSettings(const SceneRenderOptions& options) const
	{
		if (!options.RayTracing.Enabled || !Renderer::GetGraphicsDevice().GetInfo().SupportsRayQuery)
			return std::nullopt;
		return options.RayTracing.Scene;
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
			return;
		}

		ST_PROFILE_STAGE("Render.RayScene");
		const FrameStageID stage = gpuTimer.GetStage();
		gpuTimer.Next(RendererGPUStages::Get().RayScene);
		commandList->beginMarker("RayScene");
		if (!m_RayTracingScene)
			m_RayTracingScene = CreateScope<RayTracingScene>(m_Device, m_Specification.DebugName);
		RayTracingScene::Frame frame;
		frame.Scene = &renderScene;
		frame.SceneGPU = m_SceneGPU;
		frame.Assets = &m_Assets;
		frame.Camera = &camera;
		frame.ViewportHeight = static_cast<float>(m_ViewportSize.y);
		frame.Filter = &m_ProxyFilter;
		frame.Textures = &m_VisibleTextures;
		std::string error;
		m_RayTracingFrame = m_RayTracingScene->Update(commandList, frame, *settings, error);
		commandList->endMarker();
		gpuTimer.Next(stage);
		if (!m_RayTracingFrame)
		{
			// The frame is drawn without rays, and says why.
			m_Errors.Report(error);
			ReleaseRayTracing();
			return;
		}
		m_Stats.RayTracing = true;
		m_Stats.RayTracingReady = m_RayTracingScene->IsReady();
		m_Stats.RayScene = m_RayTracingScene->GetStats();
		if (options.RayTracing.Queries.empty() || !TraceRayQueries(commandList, options.RayTracing.Queries))
		{
			if (m_RayQueryResults)
				Renderer::ReleaseDeferred({ nvrhi::ResourceHandle(m_RayQueryResults.Get()) });
			m_RayQueryResults = nullptr;
		}
	}

	bool SceneRenderer::TraceRayQueries(nvrhi::ICommandList* commandList, std::span<const RenderData::RayQueryInput> queries)
	{
		if (!m_RayQueryLayout)
		{
			nvrhi::BindingLayoutDesc layout;
			layout.visibility = nvrhi::ShaderType::Compute;
			layout.bindings = { nvrhi::BindingLayoutItem::StructuredBuffer_SRV(90), nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0),
				nvrhi::BindingLayoutItem::PushConstants(5, sizeof(uint32_t)) };
			m_RayQueryLayout = m_Device->createBindingLayout(layout);
		}
		nvrhi::ComputePipelineHandle& pipeline = m_FieldFrame ? m_RayQueryFieldPipeline : m_RayQueryPipeline;
		if (!pipeline)
		{
			const char* shader = m_FieldFrame ? "Debug/ShadeRaysField.comp" : "Debug/ShadeRays.comp";
			nvrhi::ComputePipelineDesc desc;
			desc.CS = Renderer::GetShaderLibrary().Get(shader);
			ST_CORE_VERIFY(desc.CS, "SceneRenderer: shader {} is missing", shader);
			desc.bindingLayouts = { m_SceneBindingLayout, Renderer::GetBindlessTextures().GetLayout(), m_RayTracingScene->GetBindingLayout(), m_RayQueryLayout };
			pipeline = m_Device->createComputePipeline(desc);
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
		nvrhi::ComputeState state;
		state.pipeline = pipeline;
		state.bindings = { m_SceneBindingSet, Renderer::GetBindlessTextures().GetTable(), m_RayTracingScene->GetBindingSet(), set };
		commandList->setComputeState(state);
		commandList->setPushConstants(&count, sizeof(count));
		commandList->dispatch((count + c_RayQueryGroupSize - 1) / c_RayQueryGroupSize);
		return true;
	}

}
