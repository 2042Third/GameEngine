#include "stpch.h"
#include "Strata/Renderer/SceneRenderer.h"

#include "Strata/Core/Assert.h"
#include "Strata/Renderer/BindlessTextureTable.h"
#include "Strata/Renderer/GraphicsDevice.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/RayTracingScene.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/SceneRenderData.h"
#include "Strata/Renderer/ShaderLibrary.h"

#include <algorithm>
#include <cmath>
#include <string>

// Screen-space reflections (PostProcessComponent::ScreenSpaceReflections; DG "Reflections"): the prepass also writes the surface target
// (Scene/DepthPrepassSurface.frag), compute passes (GPU.Reflections) close the narrow gaps of the frame's depth, trace the reflections against
// it, fetching what the previous frame showed where the rays hit, and average neighbors' rays, and the forward pass mixes them over the
// probes' and the sky's specular light (Scene/Forward.frag, SRV 18).

namespace Strata
{

	namespace
	{

		// The reflected luminance (pre-exposed, within half floats as the HDR target is) multiplied by the confidence, and the
		// confidence.
		constexpr nvrhi::Format c_ScreenReflectionFormat = nvrhi::Format::RGBA16_FLOAT;
		// How rough a surface may be and still send rays at Traced (TracedHigh: any), and over how much more roughness what the probes and
		// the sky hold takes over. Wet asphalt and worn metal, which end near 0.55, lie below: a limit of 0.35 cut through both.
		constexpr float c_TracedReflectionRoughness = 0.5f;
		constexpr float c_TracedReflectionFade = 0.15f;
		constexpr uint32_t c_TracedReflectionLamps = 4; // The strongest at each hit, each with its shadow: without it they light through walls

	}

	nvrhi::ITexture* SceneRenderer::GetBoundScreenReflections() const
	{
		if (m_PlanarFrame)
			return m_PlanarSurfaceTexture;
		return m_ScreenReflectionTexture ? m_ScreenReflectionTexture.Get() : Renderer::GetBlackTexture();
	}

	void SceneRenderer::CreateReflectionResolveLayout()
	{
		if (m_ReflectionResolveLayout)
			return;
		nvrhi::BindingLayoutDesc layout;
		layout.visibility = nvrhi::ShaderType::Compute;
		layout.bindings = {
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
			nvrhi::BindingLayoutItem::Texture_SRV(22),
			nvrhi::BindingLayoutItem::Texture_SRV(23),
			nvrhi::BindingLayoutItem::Texture_SRV(25),
			nvrhi::BindingLayoutItem::Texture_SRV(26),
			nvrhi::BindingLayoutItem::Texture_UAV(0)
		};
		m_ReflectionResolveLayout = Renderer::GetPipelines().GetBindingLayout(layout);
	}

	nvrhi::BindingSetHandle SceneRenderer::CreateReflectionResolveSet(nvrhi::ITexture* traced, nvrhi::ITexture* resolved)
	{
		nvrhi::BindingSetDesc desc;
		desc.bindings = {
			nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
			nvrhi::BindingSetItem::Texture_SRV(22, m_DepthTexture),
			nvrhi::BindingSetItem::Texture_SRV(23, m_SurfaceTexture),
			nvrhi::BindingSetItem::Texture_SRV(25, traced),
			nvrhi::BindingSetItem::Texture_SRV(26, m_NormalTexture),
			nvrhi::BindingSetItem::Texture_UAV(0, resolved)
		};
		return m_Device->createBindingSet(desc, m_ReflectionResolveLayout);
	}

	void SceneRenderer::AddReflectionDepthPipeline(PipelineRequests& pipelines)
	{
		nvrhi::BindingLayoutDesc layout;
		layout.visibility = nvrhi::ShaderType::Compute;
		layout.bindings = {
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
			nvrhi::BindingLayoutItem::Texture_SRV(22),
			nvrhi::BindingLayoutItem::Sampler(10),
			nvrhi::BindingLayoutItem::Texture_UAV(0)
		};
		m_ReflectionNearestLayout = Renderer::GetPipelines().GetBindingLayout(layout);
		AddComputePipeline(pipelines, "Effects/ReflectionNearestDepth.comp", m_ReflectionNearestLayout, m_ReflectionNearestPipeline);
		layout.bindings.push_back(nvrhi::BindingLayoutItem::Texture_UAV(1));
		m_ReflectionDepthLayout = Renderer::GetPipelines().GetBindingLayout(layout);
		AddComputePipeline(pipelines, "Effects/ReflectionDepth.comp", m_ReflectionDepthLayout, m_ReflectionDepthPipeline);
	}

	bool SceneRenderer::EnsureReflectionDepths(bool closed)
	{
		const auto makeDepth = [&](const char* name, glm::uvec2 size)
		{
			nvrhi::TextureDesc desc;
			desc.width = size.x;
			desc.height = size.y;
			desc.format = nvrhi::Format::R32_FLOAT;
			desc.isUAV = true;
			desc.debugName = m_Specification.DebugName + name;
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			return m_Device->createTexture(desc);
		};
		nvrhi::BindingSetDesc desc;
		desc.bindings = {
			nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
			nvrhi::BindingSetItem::Texture_SRV(22, m_DepthTexture),
			nvrhi::BindingSetItem::Sampler(10, m_PointClampSampler)
		};
		if (!m_ReflectionNearestSet)
		{
			nvrhi::TextureHandle nearest = makeDepth(".ReflectionNearestDepth", RenderData::GetReflectionNearestDepthSize(m_ViewportSize));
			if (!nearest)
				return false;
			nvrhi::BindingSetDesc nearestDesc = desc;
			nearestDesc.bindings.push_back(nvrhi::BindingSetItem::Texture_UAV(0, nearest));
			m_ReflectionNearestSet = m_Device->createBindingSet(nearestDesc, m_ReflectionNearestLayout);
			if (!m_ReflectionNearestSet)
				return false;
			m_ReflectionNearestTexture = std::move(nearest);
		}
		if (closed && !m_ReflectionDepthSet)
		{
			nvrhi::TextureHandle depth = makeDepth(".ReflectionDepth", m_ViewportSize);
			if (!depth)
				return false;
			desc.bindings.push_back(nvrhi::BindingSetItem::Texture_UAV(0, depth));
			desc.bindings.push_back(nvrhi::BindingSetItem::Texture_UAV(1, m_ReflectionNearestTexture));
			m_ReflectionDepthSet = m_Device->createBindingSet(desc, m_ReflectionDepthLayout);
			if (!m_ReflectionDepthSet)
				return false;
			m_ReflectionDepthTexture = std::move(depth);
		}
		return true;
	}

	void SceneRenderer::MakeReflectionDepths(nvrhi::ICommandList* commandList, bool closed)
	{
		constexpr uint32_t c_CellsOfGroup = 8;
		nvrhi::ComputeState state;
		state.pipeline = closed ? m_ReflectionDepthPipeline : m_ReflectionNearestPipeline;
		state.bindings = { closed ? m_ReflectionDepthSet : m_ReflectionNearestSet };
		commandList->setComputeState(state);
		const nvrhi::TextureDesc& cells = m_ReflectionNearestTexture->getDesc();
		if (closed)
			commandList->dispatch(cells.width, cells.height, 1); // A group each
		else
			commandList->dispatch((cells.width + c_CellsOfGroup - 1) / c_CellsOfGroup, (cells.height + c_CellsOfGroup - 1) / c_CellsOfGroup, 1);
	}

	void SceneRenderer::AddScreenReflectionPipelines(PipelineRequests& pipelines)
	{
		nvrhi::BindingLayoutDesc layout;
		layout.visibility = nvrhi::ShaderType::Compute;
		layout.bindings = {
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
			nvrhi::BindingLayoutItem::Texture_SRV(22),
			nvrhi::BindingLayoutItem::Texture_SRV(23),
			nvrhi::BindingLayoutItem::Texture_SRV(24),
			nvrhi::BindingLayoutItem::Texture_SRV(25),
			nvrhi::BindingLayoutItem::Texture_SRV(26),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(28),
			nvrhi::BindingLayoutItem::Texture_SRV(29),
			nvrhi::BindingLayoutItem::Texture_SRV(30),
			nvrhi::BindingLayoutItem::Sampler(8),
			nvrhi::BindingLayoutItem::Texture_UAV(0),
			nvrhi::BindingLayoutItem::PushConstants(1, sizeof(RenderData::ScreenReflectionParameters))
		};
		m_ScreenReflectionLayout = Renderer::GetPipelines().GetBindingLayout(layout);
		AddComputePipeline(pipelines, "Effects/ScreenSpaceReflections.comp", m_ScreenReflectionLayout, m_ScreenReflectionPipeline);
		AddComputePipeline(pipelines, "Effects/ScreenSpaceReflectionsLightSurfaces.comp", m_ScreenReflectionLayout, m_ScreenReflectionLightSurfacePipeline);
		AddReflectionDepthPipeline(pipelines);
		CreateReflectionResolveLayout();
		AddComputePipeline(pipelines, "Effects/ReflectionResolveHalf.comp", m_ReflectionResolveLayout, m_ReflectionResolveHalfPipeline);
	}

	bool SceneRenderer::EnsureScreenReflectionResources()
	{
		if (!m_ScreenReflectionPipeline)
		{
			PipelineRequests pipelines;
			AddScreenReflectionPipelines(pipelines);
			const bool created = pipelines.Create(Renderer::GetPipelines());
			ST_CORE_VERIFY(created, "SceneRenderer: failed to create the screen-space reflection pipelines");
		}
		if (m_ScreenReflectionSets[0])
			return true;

		// Made after the motion and temporal resources of the frame (the velocity target and the history), which go with the
		// other targets as these do.
		ST_CORE_ASSERT(m_VelocityTexture && m_HistoryTextures[0] && m_HistoryTextures[1], "Screen-space reflections need the TAA's resources");
		const uint32_t width = m_ViewportSize.x;
		const uint32_t height = m_ViewportSize.y;
		nvrhi::TextureDesc reflectionDesc;
		reflectionDesc.width = std::max(1u, (width + 1) / 2);
		reflectionDesc.height = std::max(1u, (height + 1) / 2);
		reflectionDesc.format = c_ScreenReflectionFormat;
		reflectionDesc.isUAV = true;
		reflectionDesc.debugName = m_Specification.DebugName + ".ScreenReflections";
		reflectionDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		reflectionDesc.keepInitialState = true;
		m_ScreenReflectionTexture = m_Device->createTexture(reflectionDesc);
		reflectionDesc.debugName = m_Specification.DebugName + ".TracedReflections";
		m_TracedReflectionTexture = m_Device->createTexture(reflectionDesc);
		if (!EnsureSurfaceTarget(true) || !EnsurePlanarSurfaceBuffer() || !EnsureReflectionDepths(true) || !m_ScreenReflectionTexture || !m_TracedReflectionTexture || !CreateScreenReflectionSets())
		{
			// No command list used what was made yet: the next frame that wants them tries again.
			m_ScreenReflectionTexture = nullptr;
			m_TracedReflectionTexture = nullptr;
			m_Errors.Report(fmt::format("failed to create the screen-space reflections' targets for a {}x{} viewport; rendering without them", width,
				height));
			return false;
		}
		return true;
	}

	bool SceneRenderer::CreateScreenReflectionSets()
	{
		// By the history texture the trace reads: the one holding the newest image when the frame starts.
		std::array<nvrhi::BindingSetHandle, 2> sets;
		for (uint32_t index = 0; index < 2; index++)
		{
			nvrhi::BindingSetDesc set;
			set.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
				nvrhi::BindingSetItem::Texture_SRV(22, m_DepthTexture),
				nvrhi::BindingSetItem::Texture_SRV(23, m_SurfaceTexture),
				nvrhi::BindingSetItem::Texture_SRV(24, m_VelocityTexture),
				nvrhi::BindingSetItem::Texture_SRV(25, m_HistoryTextures[index]),
				nvrhi::BindingSetItem::Texture_SRV(26, m_NormalTexture),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(28, m_PlanarSurfaceBuffer),
				nvrhi::BindingSetItem::Texture_SRV(29, m_ReflectionNearestTexture),
				nvrhi::BindingSetItem::Texture_SRV(30, m_ReflectionDepthTexture),
				nvrhi::BindingSetItem::Sampler(8, m_LinearClampSampler),
				nvrhi::BindingSetItem::Texture_UAV(0, m_TracedReflectionTexture),
				nvrhi::BindingSetItem::PushConstants(1, sizeof(RenderData::ScreenReflectionParameters))
			};
			sets[index] = m_Device->createBindingSet(set, m_ScreenReflectionLayout);
		}
		nvrhi::BindingSetHandle resolveSet = CreateReflectionResolveSet(m_TracedReflectionTexture, m_ScreenReflectionTexture);
		if (!sets[0] || !sets[1] || !resolveSet)
			return false;
		m_ScreenReflectionSets = std::move(sets);
		m_ReflectionResolveSet = std::move(resolveSet);
		return true;
	}

	void SceneRenderer::LoadSurfaceShaders()
	{
		if (m_PrepassSurfacePixelShader)
			return;
		ShaderLibrary& shaders = Renderer::GetShaderLibrary();
		const bool entityIDs = m_Specification.EntityIDs;
		m_PrepassSurfacePixelShader = shaders.Get(entityIDs ? "Scene/DepthPrepassSurface.frag" : "Scene/DepthPrepassNoEntityIDsSurface.frag");
		m_PrepassSurfaceAreaPixelShader = shaders.Get(entityIDs ? "Scene/DepthPrepassSurfaceLightSurfaces.frag"
			: "Scene/DepthPrepassNoEntityIDsSurfaceLightSurfaces.frag");
		m_PrepassSurfaceStillPixelShader = shaders.Get(entityIDs ? "Scene/DepthPrepassSurfaceStill.frag" : "Scene/DepthPrepassNoEntityIDsSurfaceStill.frag");
		ST_CORE_VERIFY(m_PrepassSurfacePixelShader && m_PrepassSurfaceAreaPixelShader && m_PrepassSurfaceStillPixelShader,
			"SceneRenderer: the prepass's surface shaders are missing");
	}

	bool SceneRenderer::EnsureSurfaceTarget(bool motion)
	{
		if (!m_SurfaceTexture)
		{
			nvrhi::TextureDesc desc;
			desc.width = m_ViewportSize.x;
			desc.height = m_ViewportSize.y;
			desc.format = c_SurfaceFormat;
			desc.isRenderTarget = true;
			desc.debugName = m_Specification.DebugName + ".Surface";
			desc.initialState = nvrhi::ResourceStates::RenderTarget;
			desc.keepInitialState = true;
			m_SurfaceTexture = m_Device->createTexture(desc);
			if (!m_SurfaceTexture)
				return false;
		}
		nvrhi::FramebufferHandle& framebuffer = motion ? m_SurfacePrepassFramebuffer : m_SurfaceStillFramebuffer;
		if (framebuffer)
			return true;
		LoadSurfaceShaders();
		nvrhi::FramebufferDesc desc;
		desc.addColorAttachment(m_NormalTexture);
		if (m_EntityIDTexture)
			desc.addColorAttachment(m_EntityIDTexture);
		if (motion)
		{
			ST_CORE_ASSERT(m_VelocityTexture, "The surface target of a frame with motion vectors needs the velocity target");
			desc.addColorAttachment(m_VelocityTexture);
		}
		desc.addColorAttachment(m_SurfaceTexture);
		desc.setDepthAttachment(m_DepthTexture);
		framebuffer = m_Device->createFramebuffer(desc);
		return framebuffer != nullptr;
	}

	RenderData::ScreenReflectionParameters SceneRenderer::GetScreenReflectionParameters(const PostProcessComponent& settings, float historyScale) const
	{
		const auto finiteIn = [](float value, float fallback) { return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : fallback; };
		const ScreenReflectionSteps steps = RendererQuality::GetScreenReflectionSteps(m_Specification.Quality.Reflections);
		RenderData::ScreenReflectionParameters parameters;
		parameters.Intensity = finiteIn(settings.ScreenSpaceReflectionsIntensity, 0.0f);
		parameters.MaxRoughness = finiteIn(settings.ScreenSpaceReflectionsMaxRoughness, 0.0f);
		parameters.HistoryScale = historyScale;
		parameters.Steps = steps.Steps;
		parameters.RefineSteps = steps.RefineSteps;
		parameters.MaxCandidates = steps.MaxCandidates;
		parameters.ColorLevels = m_SceneColorTexture ? m_SceneColorTexture->getDesc().mipLevels : 1; // Checkerboard reads none
		parameters.FetchAll = m_Specification.SpatialReflectionSkips ? 0u : 1u;
		return parameters;
	}

	void SceneRenderer::TraceScreenReflections(nvrhi::ICommandList* commandList, const PostProcessComponent& settings)
	{
		ST_PROFILE_FUNCTION();
		// The trace reads the history's newest image, the previous frame's, at its own pre-exposure.
		RenderData::ScreenReflectionParameters parameters = GetScreenReflectionParameters(settings, m_PreExposure / m_HistoryPreExposure);
		MakeReflectionDepths(commandList, true);
		nvrhi::ComputeState state;
		state.pipeline = m_AreaLightsFrame ? m_ScreenReflectionLightSurfacePipeline : m_ScreenReflectionPipeline;
		state.bindings = { m_ScreenReflectionSets[m_HistoryIndex] };
		commandList->setComputeState(state);
		commandList->setPushConstants(&parameters, sizeof(parameters));
		const nvrhi::TextureDesc& desc = m_ScreenReflectionTexture->getDesc();
		commandList->dispatch((desc.width + 7) / 8, (desc.height + 7) / 8, 1);
		ResolveScreenReflections(commandList, m_ReflectionResolveHalfPipeline);
	}

	void SceneRenderer::AddSpatialReflectionPipelines(PipelineRequests& pipelines)
	{
		nvrhi::BindingLayoutDesc traceLayout;
		traceLayout.visibility = nvrhi::ShaderType::Compute;
		traceLayout.bindings = {
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
			nvrhi::BindingLayoutItem::Texture_SRV(22),
			nvrhi::BindingLayoutItem::Texture_SRV(23),
			nvrhi::BindingLayoutItem::Texture_SRV(24),
			nvrhi::BindingLayoutItem::Texture_SRV(25),
			nvrhi::BindingLayoutItem::Texture_SRV(26),
			nvrhi::BindingLayoutItem::Texture_SRV(27),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(28),
			nvrhi::BindingLayoutItem::Texture_SRV(29),
			nvrhi::BindingLayoutItem::Texture_SRV(30),
			nvrhi::BindingLayoutItem::Sampler(8),
			nvrhi::BindingLayoutItem::Texture_UAV(0),
			nvrhi::BindingLayoutItem::PushConstants(1, sizeof(RenderData::ScreenReflectionParameters))
		};
		m_SpatialReflectionLayout = Renderer::GetPipelines().GetBindingLayout(traceLayout);
		AddComputePipeline(pipelines, "Effects/ScreenSpaceReflectionsSpatialNoOffset.comp", m_SpatialReflectionLayout, m_SpatialReflectionPipelines[0]);
		AddComputePipeline(pipelines, "Effects/ScreenSpaceReflectionsSpatial.comp", m_SpatialReflectionLayout, m_SpatialReflectionPipelines[1]);
		AddComputePipeline(pipelines, "Effects/ScreenSpaceReflectionsSpatialNoOffsetLightSurfaces.comp", m_SpatialReflectionLayout, m_SpatialReflectionLightSurfacePipelines[0]);
		AddComputePipeline(pipelines, "Effects/ScreenSpaceReflectionsSpatialLightSurfaces.comp", m_SpatialReflectionLayout, m_SpatialReflectionLightSurfacePipelines[1]);
		AddReflectionDepthPipeline(pipelines);
		CreateReflectionResolveLayout();
		AddComputePipeline(pipelines, "Effects/ReflectionResolve.comp", m_ReflectionResolveLayout, m_ReflectionResolvePipeline);
	}

	bool SceneRenderer::EnsureSpatialReflectionResources()
	{
		if (!m_SpatialReflectionPipelines[0])
		{
			PipelineRequests pipelines;
			AddSpatialReflectionPipelines(pipelines);
			const bool created = pipelines.Create(Renderer::GetPipelines());
			ST_CORE_VERIFY(created, "SceneRenderer: failed to create the spatial screen-space reflection pipelines");
		}
		if (m_SpatialReflectionResources)
			return true;
		// The previous frame's color: the scene-color copy's blurred levels.
		if (!EnsureSceneColorResources())
			return false;

		// Made after the motion resources of the frame (the velocity target), which go with the other targets as these do.
		ST_CORE_ASSERT(m_VelocityTexture, "Spatial screen-space reflections need the motion vectors");
		if (m_TracedReflectionResources)
		{
			std::vector<nvrhi::ResourceHandle> released;
			ReleaseScreenReflections(released);
			Renderer::ReleaseDeferred(std::move(released));
		}
		ST_CORE_ASSERT(!m_ScreenReflectionTexture, "The Checkerboard mode's targets are released before the spatial ones are made");
		const auto makeTarget = [&](const char* name)
		{
			nvrhi::TextureDesc desc;
			desc.width = m_ViewportSize.x;
			desc.height = m_ViewportSize.y;
			desc.format = c_ScreenReflectionFormat;
			desc.isUAV = true;
			desc.debugName = m_Specification.DebugName + name;
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			return m_Device->createTexture(desc);
		};
		nvrhi::TextureHandle traced = makeTarget(".TracedReflections");
		nvrhi::TextureHandle resolved = makeTarget(".ScreenReflections");
		nvrhi::BindingSetHandle resolveSet;
		if (EnsureSurfaceTarget(true) && EnsurePlanarSurfaceBuffer() && EnsureReflectionDepths(false) && traced && resolved)
			resolveSet = CreateReflectionResolveSet(traced, resolved);
		if (!resolveSet)
		{
			// What was made goes with this scope (no command list used it yet): the next frame that wants them tries again.
			m_Errors.Report(fmt::format("failed to create the spatial screen-space reflections' targets for a {}x{} viewport; rendering without them",
				m_ViewportSize.x, m_ViewportSize.y));
			return false;
		}
		m_TracedReflectionTexture = std::move(traced);
		m_ScreenReflectionTexture = std::move(resolved);
		m_ReflectionResolveSet = std::move(resolveSet);
		m_SpatialReflectionResources = true;
		m_ReflectionColorRender = 0; // No picture is kept yet
		return true;
	}

	bool SceneRenderer::EnsureReflectionColorSource()
	{
		// What the frames before this one read, once the last of them kept its picture as this one does.
		const bool historyRead = m_ReflectionSource != c_ReflectionColorCopy;
		if (historyRead == m_TemporalFrame && (historyRead ? m_ReflectionColorTexture : m_ReflectionDepthTexture))
		{
			std::vector<nvrhi::ResourceHandle> released;
			ReleaseReflectionSource(historyRead ? c_ReflectionColorCopy : c_ReflectionHistory, released);
			Renderer::ReleaseDeferred(std::move(released));
		}
		bool made = true;
		if (m_TemporalFrame)
		{
			made = EnsureReflectionDepths(true);
			for (uint32_t index = 0; index < 2 && made; index++)
			{
				nvrhi::BindingSetHandle& levels = m_ReflectionLevelSets[index];
				if (!levels)
				{
					levels = m_Device->createBindingSet(nvrhi::BindingSetDesc()
						.addItem(nvrhi::BindingSetItem::Texture_SRV(0, m_HistoryTextures[index]))
						.addItem(nvrhi::BindingSetItem::Texture_UAV(0, m_SceneColorTexture, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet(0, 1, 0, 1))),
						m_SceneColorLayout);
				}
				nvrhi::BindingSetHandle& trace = m_SpatialReflectionSets[c_ReflectionHistory + index];
				if (!trace)
					trace = CreateSpatialReflectionSet(m_HistoryTextures[index], m_ReflectionDepthTexture);
				made = levels && trace;
			}
		}
		else if (!m_SpatialReflectionSets[c_ReflectionColorCopy])
		{
			nvrhi::TextureDesc desc;
			desc.width = m_ViewportSize.x;
			desc.height = m_ViewportSize.y;
			desc.format = m_SceneColorFormat;
			desc.isUAV = true;
			desc.debugName = m_Specification.DebugName + ".ReflectionColor";
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			nvrhi::TextureHandle color = m_Device->createTexture(desc);
			nvrhi::BindingSetHandle copySet;
			nvrhi::BindingSetHandle traceSet;
			if (color)
			{
				// With the scene-color copy's pipeline (a destination of the source's size).
				copySet = m_Device->createBindingSet(nvrhi::BindingSetDesc()
					.addItem(nvrhi::BindingSetItem::Texture_SRV(0, m_HDRTexture))
					.addItem(nvrhi::BindingSetItem::Texture_UAV(0, color)), m_SceneColorLayout);
				traceSet = CreateSpatialReflectionSet(color, m_DepthTexture); // None of whose gaps are closed
			}
			made = copySet && traceSet;
			if (made)
			{
				m_ReflectionColorTexture = std::move(color);
				m_ReflectionColorCopySet = std::move(copySet);
				m_SpatialReflectionSets[c_ReflectionColorCopy] = std::move(traceSet);
			}
		}
		if (!made)
		{
			m_Errors.Report(fmt::format("failed to create what spatial screen-space reflections read of a {}x{} frame; rendering without them", m_ViewportSize.x,
				m_ViewportSize.y));
		}
		return made;
	}

	void SceneRenderer::KeepReflectionColor(nvrhi::ICommandList* commandList, uint64_t sceneId)
	{
		if (m_TemporalResolved)
			m_ReflectionSource = c_ReflectionHistory + m_HistoryIndex;
		else
		{
			m_ReflectionSource = c_ReflectionColorCopy;
			nvrhi::ComputeState state;
			state.pipeline = m_SceneColorPipeline;
			state.bindings = { m_ReflectionColorCopySet };
			commandList->setComputeState(state);
			commandList->dispatch((m_ViewportSize.x + 7) / 8, (m_ViewportSize.y + 7) / 8, 1);
		}
		m_ReflectionColorRender = m_RenderCount + 1;
		m_ReflectionColorSceneId = sceneId;
		m_ReflectionColorPreExposure = m_PreExposure;
	}

	nvrhi::BindingSetHandle SceneRenderer::CreateSpatialReflectionSet(nvrhi::ITexture* color, nvrhi::ITexture* depth)
	{
		nvrhi::BindingSetDesc desc;
		desc.bindings = {
			nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
			nvrhi::BindingSetItem::Texture_SRV(22, m_DepthTexture),
			nvrhi::BindingSetItem::Texture_SRV(23, m_SurfaceTexture),
			nvrhi::BindingSetItem::Texture_SRV(24, m_VelocityTexture),
			nvrhi::BindingSetItem::Texture_SRV(25, color),
			nvrhi::BindingSetItem::Texture_SRV(26, m_NormalTexture),
			nvrhi::BindingSetItem::Texture_SRV(27, m_SceneColorTexture),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(28, m_PlanarSurfaceBuffer),
			nvrhi::BindingSetItem::Texture_SRV(29, m_ReflectionNearestTexture),
			nvrhi::BindingSetItem::Texture_SRV(30, depth),
			nvrhi::BindingSetItem::Sampler(8, m_LinearClampSampler),
			nvrhi::BindingSetItem::Texture_UAV(0, m_TracedReflectionTexture),
			nvrhi::BindingSetItem::PushConstants(1, sizeof(RenderData::ScreenReflectionParameters))
		};
		return m_Device->createBindingSet(desc, m_SpatialReflectionLayout);
	}

	void SceneRenderer::TraceSpatialReflections(nvrhi::ICommandList* commandList, const PostProcessComponent& settings)
	{
		ST_PROFILE_FUNCTION();
		constexpr uint32_t c_GroupSize = 8;
		// The picture is the previous frame's, at its own pre-exposure.
		RenderData::ScreenReflectionParameters parameters = GetScreenReflectionParameters(settings, m_PreExposure / m_ReflectionColorPreExposure);
		// The first frame after temporal anti-aliasing went off still reads the history, and the depth with its gaps closed.
		const bool closed = m_ReflectionSource != c_ReflectionColorCopy;
		const size_t form = closed || m_TemporalFrame ? 1 : 0;
		MakeReflectionDepths(commandList, closed);
		nvrhi::ComputeState state;
		state.pipeline = m_AreaLightsFrame ? m_SpatialReflectionLightSurfacePipelines[form] : m_SpatialReflectionPipelines[form];
		state.bindings = { m_SpatialReflectionSets[m_ReflectionSource] };
		commandList->setComputeState(state);
		commandList->setPushConstants(&parameters, sizeof(parameters));
		const uint32_t groupsX = (m_ViewportSize.x + c_GroupSize - 1) / c_GroupSize;
		const uint32_t groupsY = (m_ViewportSize.y + c_GroupSize - 1) / c_GroupSize;
		commandList->dispatch(groupsX, groupsY, 1);

		ResolveScreenReflections(commandList, m_ReflectionResolvePipeline);
	}

	void SceneRenderer::ResolveScreenReflections(nvrhi::ICommandList* commandList, nvrhi::IComputePipeline* pipeline)
	{
		// A capture without the resolve (SceneRendererSpecification::SpatialReflectionResolve) shows each pixel's traced
		// reflection as the march found it: the traced target holds what the resolve writes, premultiplied alike.
		if (!m_Specification.SpatialReflectionResolve)
		{
			commandList->copyTexture(m_ScreenReflectionTexture, nvrhi::TextureSlice(), m_TracedReflectionTexture, nvrhi::TextureSlice());
			return;
		}
		nvrhi::ComputeState state;
		state.pipeline = pipeline;
		state.bindings = { m_ReflectionResolveSet };
		commandList->setComputeState(state);
		const nvrhi::TextureDesc& desc = m_ScreenReflectionTexture->getDesc();
		commandList->dispatch((desc.width + 7) / 8, (desc.height + 7) / 8, 1);
	}

	nvrhi::ComputePipelineDesc SceneRenderer::GetTraceReflectionDesc(size_t form) const
	{
		constexpr const char* c_Shaders[] = { "Effects/TracedReflections.comp", "Effects/TracedReflectionsField.comp", "Effects/TracedReflectionsFieldNear.comp" };
		nvrhi::ComputePipelineDesc desc;
		desc.CS = Renderer::GetShaderLibrary().Get(c_Shaders[form]);
		ST_CORE_VERIFY(desc.CS, "SceneRenderer: shader {} is missing", c_Shaders[form]);
		desc.bindingLayouts = { m_SceneBindingLayout, Renderer::GetBindlessTextures().GetLayout(), m_RayTracingPrograms->Layout, m_TraceReflectionLayout };
		return desc;
	}

	bool SceneRenderer::PrepareTracedReflectionPipelines()
	{
		PipelineCache& pipelines = Renderer::GetPipelines();
		if (!m_ReflectionGatherLayout)
		{
			nvrhi::BindingLayoutDesc raysLayout;
			raysLayout.visibility = nvrhi::ShaderType::Compute;
			raysLayout.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
				nvrhi::BindingLayoutItem::Texture_SRV(22),
				nvrhi::BindingLayoutItem::Texture_SRV(23),
				nvrhi::BindingLayoutItem::Texture_SRV(26),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(27),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::Texture_UAV(1),
				nvrhi::BindingLayoutItem::PushConstants(5, sizeof(RenderData::TracedReflectionParameters))
			};
			m_ReflectionRaysLayout = pipelines.GetBindingLayout(raysLayout);
			nvrhi::BindingLayoutDesc traceLayout;
			traceLayout.visibility = nvrhi::ShaderType::Compute;
			traceLayout.bindings = {
				nvrhi::BindingLayoutItem::Texture_SRV(91),
				nvrhi::BindingLayoutItem::Texture_SRV(92),
				nvrhi::BindingLayoutItem::Texture_SRV(93),
				nvrhi::BindingLayoutItem::Texture_SRV(94),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::PushConstants(5, sizeof(RenderData::TracedReflectionParameters))
			};
			m_TraceReflectionLayout = pipelines.GetBindingLayout(traceLayout);
			nvrhi::BindingLayoutDesc airLayout;
			airLayout.visibility = nvrhi::ShaderType::Compute;
			airLayout.bindings = {
				nvrhi::BindingLayoutItem::Texture_SRV(91),
				nvrhi::BindingLayoutItem::Texture_SRV(92),
				nvrhi::BindingLayoutItem::Texture_SRV(93),
				nvrhi::BindingLayoutItem::Texture_SRV(94),
				nvrhi::BindingLayoutItem::ConstantBuffer(6),
				nvrhi::BindingLayoutItem::Texture_UAV(0)
			};
			m_ReflectionAirLayout = pipelines.GetBindingLayout(airLayout);
			nvrhi::BindingLayoutDesc gatherLayout;
			gatherLayout.visibility = nvrhi::ShaderType::Compute;
			gatherLayout.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
				nvrhi::BindingLayoutItem::Texture_SRV(22),
				nvrhi::BindingLayoutItem::Texture_SRV(23),
				nvrhi::BindingLayoutItem::Texture_SRV(25),
				nvrhi::BindingLayoutItem::Texture_SRV(26),
				nvrhi::BindingLayoutItem::Texture_SRV(27),
				nvrhi::BindingLayoutItem::Texture_SRV(28),
				nvrhi::BindingLayoutItem::Texture_SRV(32),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::PushConstants(5, sizeof(RenderData::TracedReflectionParameters))
			};
			m_ReflectionGatherLayout = pipelines.GetBindingLayout(gatherLayout);
			nvrhi::BindingLayoutDesc filterLayout;
			filterLayout.visibility = nvrhi::ShaderType::Compute;
			filterLayout.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
				nvrhi::BindingLayoutItem::Texture_SRV(22),
				nvrhi::BindingLayoutItem::Texture_SRV(23),
				nvrhi::BindingLayoutItem::Texture_SRV(25),
				nvrhi::BindingLayoutItem::Texture_SRV(26),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::PushConstants(5, sizeof(RenderData::TracedReflectionParameters))
			};
			m_ReflectionFilterLayout = pipelines.GetBindingLayout(filterLayout);
			nvrhi::BindingLayoutDesc pictureLayout;
			pictureLayout.visibility = nvrhi::ShaderType::Compute;
			pictureLayout.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
				nvrhi::BindingLayoutItem::Texture_SRV(22),
				nvrhi::BindingLayoutItem::Texture_SRV(25),
				nvrhi::BindingLayoutItem::Texture_SRV(26),
				nvrhi::BindingLayoutItem::Texture_SRV(27),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::PushConstants(5, sizeof(uint32_t))
			};
			m_ReflectionPictureLayouts[0] = pipelines.GetBindingLayout(pictureLayout);
			pictureLayout.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
				nvrhi::BindingLayoutItem::Texture_SRV(28),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::PushConstants(5, sizeof(uint32_t))
			};
			m_ReflectionPictureLayouts[1] = pipelines.GetBindingLayout(pictureLayout);
			pictureLayout.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
				nvrhi::BindingLayoutItem::Texture_SRV(22),
				nvrhi::BindingLayoutItem::Texture_SRV(23),
				nvrhi::BindingLayoutItem::Texture_SRV(25),
				nvrhi::BindingLayoutItem::Texture_SRV(26),
				nvrhi::BindingLayoutItem::Texture_SRV(27),
				nvrhi::BindingLayoutItem::Texture_SRV(28),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::Texture_UAV(1)
			};
			m_ReflectionPictureLayouts[2] = pipelines.GetBindingLayout(pictureLayout);
			pictureLayout.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
				nvrhi::BindingLayoutItem::Texture_SRV(28),
				nvrhi::BindingLayoutItem::Texture_SRV(32),
				nvrhi::BindingLayoutItem::Texture_SRV(33),
				nvrhi::BindingLayoutItem::Texture_UAV(0)
			};
			m_ReflectionPictureLayouts[3] = pipelines.GetBindingLayout(pictureLayout);
			const bool pictures = m_ReflectionPictureLayouts[0] && m_ReflectionPictureLayouts[1] && m_ReflectionPictureLayouts[2] && m_ReflectionPictureLayouts[3];
			ST_CORE_VERIFY(pictures && m_ReflectionRaysLayout && m_TraceReflectionLayout && m_ReflectionAirLayout && m_ReflectionGatherLayout
				&& m_ReflectionFilterLayout,
				"SceneRenderer: failed to create the traced reflections' binding layouts");
		}
		if (m_TraceReflectionPipelines[0] && m_ReflectionFilterPipelines.back())
			return true;
		// The passes after the trace, in their order.
		constexpr const char* c_Filters[] = { "Effects/ReflectionGather.comp", "Effects/ReflectionResolveTraced.comp", "Effects/ReflectionSpread.comp" };
		std::array<nvrhi::ComputePipelineDesc, 3> filters;
		static_assert(std::size(c_Filters) == std::tuple_size_v<decltype(m_ReflectionFilterPipelines)>);
		for (size_t index = 0; index < filters.size(); index++)
		{
			nvrhi::ShaderHandle shader = Renderer::GetShaderLibrary().Get(c_Filters[index]);
			ST_CORE_VERIFY(shader, "SceneRenderer: shader {} is missing", c_Filters[index]);
			filters[index].setComputeShader(shader).addBindingLayout(index == 0 ? m_ReflectionGatherLayout : m_ReflectionFilterLayout);
		}
		nvrhi::ShaderHandle raysShader = Renderer::GetShaderLibrary().Get("Effects/ReflectionRays.comp");
		ST_CORE_VERIFY(raysShader, "SceneRenderer: shader Effects/ReflectionRays.comp is missing");
		nvrhi::ComputePipelineDesc chooseRays;
		chooseRays.setComputeShader(raysShader).addBindingLayout(m_ReflectionRaysLayout);
		nvrhi::ComputePipelineDesc air;
		air.CS = Renderer::GetShaderLibrary().Get("Effects/ReflectionAir.comp");
		ST_CORE_VERIFY(air.CS, "SceneRenderer: shader Effects/ReflectionAir.comp is missing");
		air.bindingLayouts = { m_SceneBindingLayout, Renderer::GetBindlessTextures().GetLayout(), m_RayTracingPrograms->Layout, m_ReflectionAirLayout };
		constexpr const char* c_Pictures[] = { "Effects/ReflectionPicture.comp", "Effects/ReflectionPictureDownsample.comp", "Effects/ReflectionFill.comp",
			"Effects/ReflectionFillSpread.comp" };
		std::array<nvrhi::ComputePipelineDesc, 4> pictures;
		for (size_t index = 0; index < pictures.size(); index++)
		{
			nvrhi::ShaderHandle shader = Renderer::GetShaderLibrary().Get(c_Pictures[index]);
			ST_CORE_VERIFY(shader, "SceneRenderer: shader {} is missing", c_Pictures[index]);
			pictures[index].setComputeShader(shader).addBindingLayout(m_ReflectionPictureLayouts[index]);
		}
		if (m_Specification.SpreadLightingUpdates)
		{
			// The form the frames so far would take with them: a frame that joins global illumination's field takes the first until then.
			bool ready = pipelines.PrepareComputePipeline(GetTraceReflectionDesc(0));
			ready = pipelines.PrepareComputePipeline(chooseRays) && ready;
			ready = pipelines.PrepareComputePipeline(air) && ready;
			for (const nvrhi::ComputePipelineDesc& filter : filters)
				ready = pipelines.PrepareComputePipeline(filter) && ready;
			for (const nvrhi::ComputePipelineDesc& picture : pictures)
				ready = pipelines.PrepareComputePipeline(picture) && ready;
			if (m_FieldFrame)
				ready = pipelines.PrepareComputePipeline(GetTraceReflectionDesc(m_NearFieldFrame ? 2 : 1)) && ready;
			// The planes that show join them in another form.
			if (m_PlanarMergeLayout)
				ready = pipelines.PrepareComputePipeline(GetPlanarMergeDesc(true)) && ready;
			if (!ready)
				return false;
		}
		m_TraceReflectionPipelines[0] = pipelines.GetComputePipeline(GetTraceReflectionDesc(0));
		m_ReflectionRaysPipeline = pipelines.GetComputePipeline(chooseRays);
		m_ReflectionAirPipeline = pipelines.GetComputePipeline(air);
		bool made = m_TraceReflectionPipelines[0] && m_ReflectionRaysPipeline && m_ReflectionAirPipeline;
		for (size_t index = 0; made && index < pictures.size(); index++)
		{
			m_ReflectionPicturePipelines[index] = pipelines.GetComputePipeline(pictures[index]);
			made = m_ReflectionPicturePipelines[index] != nullptr;
		}
		for (size_t index = 0; made && index < filters.size(); index++)
		{
			m_ReflectionFilterPipelines[index] = pipelines.GetComputePipeline(filters[index]);
			made = m_ReflectionFilterPipelines[index] != nullptr;
		}
		if (made)
			return true;
		m_Errors.Report("failed to create the traced reflections' pipelines (see the previous error); screen-space ones show");
		return false;
	}

	bool SceneRenderer::EnsureTracedReflectionResources()
	{
		if (m_TracedReflectionResources)
			return EnsureSurfaceTarget(m_MotionFrame);
		if (m_ScreenReflectionTexture)
		{
			std::vector<nvrhi::ResourceHandle> released;
			ReleaseScreenReflections(released);
			Renderer::ReleaseDeferred(std::move(released));
		}
		const auto makeTarget = [&](const char* name, nvrhi::Format format = c_ScreenReflectionFormat)
		{
			nvrhi::TextureDesc desc;
			desc.width = m_ViewportSize.x;
			desc.height = m_ViewportSize.y;
			desc.format = format;
			desc.isUAV = true;
			desc.debugName = m_Specification.DebugName + name;
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			return m_Device->createTexture(desc);
		};
		nvrhi::TextureHandle traced = makeTarget(".TracedReflections");
		nvrhi::TextureHandle rays = makeTarget(".ReflectionRays", nvrhi::Format::R32_UINT);
		nvrhi::TextureHandle gathered = makeTarget(".GatheredReflections", nvrhi::Format::RGBA16_UINT);
		nvrhi::TextureHandle resolved = makeTarget(".ScreenReflections");
		nvrhi::TextureDesc pictureDesc;
		const RendererQuality::ReflectionPictureSize pictureSize = RendererQuality::GetReflectionPictureSize(m_ViewportSize);
		pictureDesc.width = pictureSize.Size.x;
		pictureDesc.height = pictureSize.Size.y;
		pictureDesc.mipLevels = pictureSize.Levels;
		pictureDesc.format = nvrhi::Format::RGBA32_UINT;
		pictureDesc.isUAV = true;
		pictureDesc.debugName = m_Specification.DebugName + ".ReflectionPicture";
		pictureDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		pictureDesc.keepInitialState = true;
		nvrhi::TextureHandle picture = m_Device->createTexture(pictureDesc);
		nvrhi::TextureDesc fillDesc = pictureDesc;
		fillDesc.width = pictureSize.Tiles.x;
		fillDesc.height = pictureSize.Tiles.y;
		fillDesc.mipLevels = 1;
		fillDesc.debugName = m_Specification.DebugName + ".ReflectionFillTiles";
		nvrhi::TextureHandle fillTiles = m_Device->createTexture(fillDesc);
		nvrhi::TextureDesc missingDesc = fillDesc;
		missingDesc.width *= 4; // A texel for every ray that a tile may send
		missingDesc.height *= 4;
		missingDesc.debugName = m_Specification.DebugName + ".ReflectionMissingRays";
		nvrhi::TextureHandle missing = m_Device->createTexture(missingDesc);
		fillDesc.format = c_ScreenReflectionFormat;
		fillDesc.debugName = m_Specification.DebugName + ".ReflectionFill";
		nvrhi::TextureHandle fill = m_Device->createTexture(fillDesc);
		std::array<nvrhi::BindingSetHandle, 2> fillSets;
		std::vector<nvrhi::BindingSetHandle> pictureSets;
		nvrhi::BindingSetHandle raysSet;
		nvrhi::BindingSetHandle traceSet;
		std::array<nvrhi::BindingSetHandle, 3> filterSets;
		if (EnsureSurfaceTarget(m_MotionFrame) && EnsurePlanarSurfaceBuffer() && traced && rays && gathered && resolved && picture && fillTiles && missing && fill)
		{
			nvrhi::BindingSetDesc choose;
			choose.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
				nvrhi::BindingSetItem::Texture_SRV(22, m_DepthTexture),
				nvrhi::BindingSetItem::Texture_SRV(23, m_SurfaceTexture),
				nvrhi::BindingSetItem::Texture_SRV(26, m_NormalTexture),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(27, m_PlanarSurfaceBuffer),
				nvrhi::BindingSetItem::Texture_UAV(0, traced),
				nvrhi::BindingSetItem::Texture_UAV(1, rays),
				nvrhi::BindingSetItem::PushConstants(5, sizeof(RenderData::TracedReflectionParameters))
			};
			raysSet = m_Device->createBindingSet(choose, m_ReflectionRaysLayout);
			nvrhi::BindingSetDesc trace;
			trace.bindings = {
				nvrhi::BindingSetItem::Texture_SRV(91, m_DepthTexture),
				nvrhi::BindingSetItem::Texture_SRV(92, m_SurfaceTexture),
				nvrhi::BindingSetItem::Texture_SRV(93, m_NormalTexture),
				nvrhi::BindingSetItem::Texture_SRV(94, rays),
				nvrhi::BindingSetItem::Texture_UAV(0, traced),
				nvrhi::BindingSetItem::PushConstants(5, sizeof(RenderData::TracedReflectionParameters))
			};
			traceSet = m_Device->createBindingSet(trace, m_TraceReflectionLayout);
			nvrhi::BindingSetDesc gather;
			gather.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
				nvrhi::BindingSetItem::Texture_SRV(22, m_DepthTexture),
				nvrhi::BindingSetItem::Texture_SRV(23, m_SurfaceTexture),
				nvrhi::BindingSetItem::Texture_SRV(25, traced),
				nvrhi::BindingSetItem::Texture_SRV(26, m_NormalTexture),
				nvrhi::BindingSetItem::Texture_SRV(27, rays),
				nvrhi::BindingSetItem::Texture_SRV(28, picture),
				nvrhi::BindingSetItem::Texture_SRV(32, fill),
				nvrhi::BindingSetItem::Texture_UAV(0, gathered),
				nvrhi::BindingSetItem::PushConstants(5, sizeof(RenderData::TracedReflectionParameters))
			};
			filterSets[0] = m_Device->createBindingSet(gather, m_ReflectionGatherLayout);
			const auto level = [](uint32_t index) { return nvrhi::TextureSubresourceSet(index, 1, 0, 1); };
			for (uint32_t index = 0; index < pictureDesc.mipLevels; index++)
			{
				nvrhi::BindingSetDesc set;
				set.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer));
				if (index == 0)
				{
					set.addItem(nvrhi::BindingSetItem::Texture_SRV(22, m_DepthTexture));
					set.addItem(nvrhi::BindingSetItem::Texture_SRV(25, traced));
					set.addItem(nvrhi::BindingSetItem::Texture_SRV(26, m_NormalTexture));
					set.addItem(nvrhi::BindingSetItem::Texture_SRV(27, rays));
				}
				else
				{
					set.addItem(nvrhi::BindingSetItem::Texture_SRV(28, picture, nvrhi::Format::UNKNOWN, level(index - 1)));
				}
				set.addItem(nvrhi::BindingSetItem::Texture_UAV(0, picture, nvrhi::Format::UNKNOWN, level(index)));
				set.addItem(nvrhi::BindingSetItem::PushConstants(5, sizeof(uint32_t)));
				if (nvrhi::BindingSetHandle created = m_Device->createBindingSet(set, m_ReflectionPictureLayouts[index == 0 ? 0 : 1]))
					pictureSets.push_back(std::move(created));
			}
			nvrhi::BindingSetDesc fillSetDesc;
			fillSetDesc.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
				nvrhi::BindingSetItem::Texture_SRV(22, m_DepthTexture),
				nvrhi::BindingSetItem::Texture_SRV(23, m_SurfaceTexture),
				nvrhi::BindingSetItem::Texture_SRV(25, traced),
				nvrhi::BindingSetItem::Texture_SRV(26, m_NormalTexture),
				nvrhi::BindingSetItem::Texture_SRV(27, rays),
				nvrhi::BindingSetItem::Texture_SRV(28, picture),
				nvrhi::BindingSetItem::Texture_UAV(0, fillTiles),
				nvrhi::BindingSetItem::Texture_UAV(1, missing)
			};
			fillSets[0] = m_Device->createBindingSet(fillSetDesc, m_ReflectionPictureLayouts[2]);
			fillSetDesc.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
				nvrhi::BindingSetItem::Texture_SRV(28, picture),
				nvrhi::BindingSetItem::Texture_SRV(32, fillTiles),
				nvrhi::BindingSetItem::Texture_SRV(33, missing),
				nvrhi::BindingSetItem::Texture_UAV(0, fill)
			};
			fillSets[1] = m_Device->createBindingSet(fillSetDesc, m_ReflectionPictureLayouts[3]);
			// The rays' light served the gather: its texture takes what the next pass makes of that.
			const auto makeFilterSet = [this](nvrhi::ITexture* source, nvrhi::ITexture* target)
			{
				nvrhi::BindingSetDesc filter;
				filter.bindings = {
					nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
					nvrhi::BindingSetItem::Texture_SRV(22, m_DepthTexture),
					nvrhi::BindingSetItem::Texture_SRV(23, m_SurfaceTexture),
					nvrhi::BindingSetItem::Texture_SRV(25, source),
					nvrhi::BindingSetItem::Texture_SRV(26, m_NormalTexture),
					nvrhi::BindingSetItem::Texture_UAV(0, target),
					nvrhi::BindingSetItem::PushConstants(5, sizeof(RenderData::TracedReflectionParameters))
				};
				return m_Device->createBindingSet(filter, m_ReflectionFilterLayout);
			};
			filterSets[1] = makeFilterSet(gathered, traced);
			filterSets[2] = makeFilterSet(traced, resolved);
		}
		if (!raysSet || !traceSet || !fillSets[0] || !fillSets[1] || pictureSets.size() != pictureDesc.mipLevels || !filterSets[0] || !filterSets[1] || !filterSets[2])
		{
			m_Errors.Report(fmt::format("failed to create the traced reflections' targets for a {}x{} viewport; rendering without them", m_ViewportSize.x, m_ViewportSize.y));
			return false;
		}
		m_TracedReflectionTexture = std::move(traced);
		m_ReflectionRayTexture = std::move(rays);
		m_GatheredReflectionTexture = std::move(gathered);
		m_ReflectionRaysSet = std::move(raysSet);
		m_ReflectionPictureTexture = std::move(picture);
		m_ReflectionFillTilesTexture = std::move(fillTiles);
		m_ReflectionMissingTexture = std::move(missing);
		m_ReflectionFillTexture = std::move(fill);
		m_ReflectionFillSets = std::move(fillSets);
		m_ReflectionPictureSets = std::move(pictureSets);
		m_ScreenReflectionTexture = std::move(resolved);
		m_TraceReflectionSet = std::move(traceSet);
		m_ReflectionFilterSets = std::move(filterSets);
		m_TracedReflectionResources = true;
		return true;
	}

	bool SceneRenderer::AddReflectionAir(nvrhi::ICommandList* commandList)
	{
		constexpr uint32_t c_GroupPixels = 16; // Eight threads of 2x2 pixels each way
		const AirBindings air = GetAirBindings();
		nvrhi::BindingSetDesc desc;
		desc.bindings = {
			nvrhi::BindingSetItem::Texture_SRV(91, air.Transmittance),
			nvrhi::BindingSetItem::Texture_SRV(92, air.MultipleScattering),
			nvrhi::BindingSetItem::Texture_SRV(93, m_DepthTexture),
			nvrhi::BindingSetItem::Texture_SRV(94, m_ReflectionRayTexture),
			nvrhi::BindingSetItem::ConstantBuffer(6, air.Constants),
			nvrhi::BindingSetItem::Texture_UAV(0, m_TracedReflectionTexture)
		};
		const bool refused = m_RayTracingRefusal == RayTracingRefusal::ReflectionAir;
		if (refused || !m_ReflectionAirSet || *m_ReflectionAirSet->getDesc() != desc)
			m_ReflectionAirSet = air.Constants && !refused ? m_Device->createBindingSet(desc, m_ReflectionAirLayout) : nullptr;
		if (!m_ReflectionAirSet)
		{
			m_Errors.Report("failed to bind the air along the traced reflections' rays (see the previous error); what they show is without haze and fog");
			return false;
		}
		nvrhi::ComputeState state;
		state.pipeline = m_ReflectionAirPipeline;
		state.bindings = { m_SceneBindingSet, Renderer::GetBindlessTextures().GetTable(), m_RayTracingScene->GetBindingSet(), m_ReflectionAirSet };
		commandList->setComputeState(state);
		commandList->dispatch((m_ViewportSize.x + c_GroupPixels - 1) / c_GroupPixels, (m_ViewportSize.y + c_GroupPixels - 1) / c_GroupPixels, 1);
		return true;
	}

	bool SceneRenderer::TraceReflections(nvrhi::ICommandList* commandList, const PostProcessComponent& settings, bool outdoorAir)
	{
		ST_PROFILE_FUNCTION();
		constexpr uint32_t c_GroupSize = 8;
		// Asked for before the frame's structures were built: when they could not be, its surfaces take the probes and the sky.
		if (!m_RayTracingFrame || !IsRaySceneReady())
		{
			commandList->clearTextureFloat(m_ScreenReflectionTexture, nvrhi::AllSubresources, nvrhi::Color(0.0f));
			m_Stats.TracedReflections = false;
			m_Stats.TracedReflectionsPending = true;
			return false;
		}
		RenderData::TracedReflectionParameters parameters;
		parameters.Intensity = std::isfinite(settings.ScreenSpaceReflectionsIntensity) ? std::clamp(settings.ScreenSpaceReflectionsIntensity, 0.0f, 1.0f) : 0.0f;
		parameters.MaxRoughness = m_Specification.Quality.Reflections == ReflectionsQuality::TracedHigh ? 1.0f : c_TracedReflectionRoughness;
		parameters.RoughnessFade = c_TracedReflectionFade;
		parameters.Reach = RaySceneSettings().Reach;
		parameters.LightFlags = RenderData::c_HitLightSun | RenderData::c_HitLightSunShadow | RenderData::c_HitLightEmission | RenderData::c_HitLightIndirect
			| RenderData::c_HitLightSpecular;
		parameters.MaxLamps = c_TracedReflectionLamps;
		parameters.ShadowedLamps = c_TracedReflectionLamps;
		parameters.LevelError = m_RayTracingScene->GetLevelError();
		// Hits read global illumination's field where the frame joins it, once that form's pipeline is there.
		size_t form = m_NearFieldFrame ? 2 : m_FieldFrame ? 1 : 0;
		if (!m_TraceReflectionPipelines[form])
		{
			PipelineCache& pipelines = Renderer::GetPipelines();
			const nvrhi::ComputePipelineDesc desc = GetTraceReflectionDesc(form);
			if (!m_Specification.SpreadLightingUpdates || pipelines.PrepareComputePipeline(desc))
				m_TraceReflectionPipelines[form] = pipelines.GetComputePipeline(desc);
			if (!m_TraceReflectionPipelines[form])
				form = 0;
		}
		const uint32_t groupsX = (m_ViewportSize.x + c_GroupSize - 1) / c_GroupSize;
		const uint32_t groupsY = (m_ViewportSize.y + c_GroupSize - 1) / c_GroupSize;
		nvrhi::ComputeState choose;
		choose.pipeline = m_ReflectionRaysPipeline;
		choose.bindings = { m_ReflectionRaysSet };
		commandList->setComputeState(choose);
		commandList->setPushConstants(&parameters, sizeof(parameters));
		commandList->dispatch((groupsX + 1) / 2, (groupsY + 1) / 2, 1); // 2x2 pixels a thread, as the next
		nvrhi::ComputeState state;
		state.pipeline = m_TraceReflectionPipelines[form];
		state.bindings = { m_SceneBindingSet, Renderer::GetBindlessTextures().GetTable(), m_RayTracingScene->GetBindingSet(), m_TraceReflectionSet };
		commandList->setComputeState(state);
		commandList->setPushConstants(&parameters, sizeof(parameters));
		commandList->dispatch((groupsX + 1) / 2, (groupsY + 1) / 2, 1);

		const bool complete = !outdoorAir || AddReflectionAir(commandList);

		const auto dispatchOver = [commandList](uint32_t width, uint32_t height)
		{
			commandList->dispatch((width + c_GroupSize - 1) / c_GroupSize, (height + c_GroupSize - 1) / c_GroupSize, 1);
		};
		const nvrhi::TextureDesc& pictureDesc = m_ReflectionPictureTexture->getDesc();
		for (uint32_t index = 0; index < pictureDesc.mipLevels; index++)
		{
			nvrhi::ComputeState picture;
			picture.pipeline = m_ReflectionPicturePipelines[index == 0 ? 0 : 1];
			picture.bindings = { m_ReflectionPictureSets[index] };
			commandList->setComputeState(picture);
			const uint32_t level = index + 1;
			commandList->setPushConstants(&level, sizeof(level));
			dispatchOver(std::max(1u, pictureDesc.width >> index), std::max(1u, pictureDesc.height >> index));
		}
		for (size_t index = 0; index < m_ReflectionFillSets.size(); index++)
		{
			nvrhi::ComputeState fill;
			fill.pipeline = m_ReflectionPicturePipelines[2 + index];
			fill.bindings = { m_ReflectionFillSets[index] };
			commandList->setComputeState(fill);
			const nvrhi::TextureDesc& tiles = m_ReflectionFillTexture->getDesc();
			if (index == 0)
				dispatchOver(tiles.width, tiles.height);
			else
				commandList->dispatch(tiles.width, tiles.height, 1); // A group for each: the tiles around it are its threads
		}
		for (size_t index = 0; index < m_ReflectionFilterPipelines.size(); index++)
		{
			nvrhi::ComputeState filter;
			filter.pipeline = m_ReflectionFilterPipelines[index];
			filter.bindings = { m_ReflectionFilterSets[index] };
			commandList->setComputeState(filter);
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->dispatch(groupsX, groupsY, 1);
		}
		return complete;
	}

	void SceneRenderer::ReleaseReflectionSource(uint32_t source, std::vector<nvrhi::ResourceHandle>& released)
	{
		const auto release = [&released](auto& handle)
		{
			if (handle)
				released.emplace_back(handle.Get());
			handle = nullptr;
		};
		if (source == c_ReflectionColorCopy)
		{
			release(m_SpatialReflectionSets[c_ReflectionColorCopy]);
			release(m_ReflectionColorCopySet);
			release(m_ReflectionColorTexture);
			return;
		}
		for (uint32_t index = 0; index < 2; index++)
		{
			release(m_SpatialReflectionSets[c_ReflectionHistory + index]);
			release(m_ReflectionLevelSets[index]);
		}
		release(m_ReflectionDepthSet);
		release(m_ReflectionDepthTexture);
	}

	void SceneRenderer::ReleaseScreenReflections(std::vector<nvrhi::ResourceHandle>& released)
	{
		auto release = [&released](auto& handle)
		{
			if (handle)
				released.emplace_back(handle.Get());
			handle = nullptr;
		};
		release(m_SurfaceTexture);
		release(m_ScreenReflectionTexture);
		release(m_SurfacePrepassFramebuffer);
		release(m_SurfaceStillFramebuffer);
		// Planar reflections read the surface target too; a frame that shows them makes both again.
		release(m_PlanarSurfaceSet);
		m_PlanarSetBound = {};
		release(m_PlanarMergeSet);
		m_PlanarMergeBound = nullptr;
		for (nvrhi::BindingSetHandle& set : m_PlanarTemporalSets)
			release(set);
		for (nvrhi::BindingSetHandle& set : m_ScreenReflectionSets)
			release(set);
		release(m_TracedReflectionTexture);
		ReleaseReflectionSource(c_ReflectionColorCopy, released);
		ReleaseReflectionSource(c_ReflectionHistory, released);
		release(m_ReflectionNearestSet);
		release(m_ReflectionNearestTexture);
		release(m_ReflectionResolveSet);
		m_SpatialReflectionResources = false;
		m_ReflectionColorRender = 0;
		release(m_ReflectionRayTexture);
		release(m_GatheredReflectionTexture);
		release(m_ReflectionRaysSet);
		release(m_TraceReflectionSet);
		release(m_ReflectionAirSet);
		release(m_ReflectionPictureTexture);
		release(m_ReflectionFillTilesTexture);
		release(m_ReflectionMissingTexture);
		release(m_ReflectionFillTexture);
		for (nvrhi::BindingSetHandle& set : m_ReflectionFillSets)
			release(set);
		for (nvrhi::BindingSetHandle& set : m_ReflectionPictureSets)
			release(set);
		m_ReflectionPictureSets.clear();
		for (nvrhi::BindingSetHandle& set : m_ReflectionFilterSets)
			release(set);
		m_TracedReflectionResources = false;
	}

}
