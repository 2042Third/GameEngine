#include "stpch.h"
#include "Strata/Renderer/SceneRenderer.h"

#include "Strata/Core/Assert.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/SceneRenderData.h"
#include "Strata/Renderer/ShaderLibrary.h"

#include <algorithm>
#include <cmath>
#include <string>

// Screen-space reflections (PostProcessComponent::ScreenSpaceReflections; DG "Reflections"): with temporal anti-aliasing the
// prepass also writes the surface target (Scene/DepthPrepassSurface.frag), a compute pass traces the reflections at half
// resolution against the frame's depth and fetches what the previous frame's resolved image showed where the rays hit
// (Effects/ScreenSpaceReflections.comp, in GPU.Reflections), and the forward pass mixes them over the probes' and the sky's
// specular light (Scene/Forward.frag, SRV 18).

namespace Strata
{

	namespace
	{

		// The normal-mapped view-space normal (octahedral), the roughness and the metallic factor of the prepass's surfaces.
		constexpr nvrhi::Format c_SurfaceFormat = nvrhi::Format::RGBA16_FLOAT;
		// The reflected luminance (pre-exposed, within half floats as the HDR target is) multiplied by the confidence, and the
		// confidence.
		constexpr nvrhi::Format c_ScreenReflectionFormat = nvrhi::Format::RGBA16_FLOAT;

	}

	nvrhi::ITexture* SceneRenderer::GetBoundScreenReflections() const
	{
		if (m_PlanarFrame)
			return m_PlanarSurfaceTexture;
		return m_ScreenReflectionTexture ? m_ScreenReflectionTexture.Get() : Renderer::GetBlackTexture();
	}

	bool SceneRenderer::EnsureScreenReflectionResources()
	{
		if (!m_ScreenReflectionPipeline)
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
				nvrhi::BindingLayoutItem::Texture_SRV(28),
				nvrhi::BindingLayoutItem::Sampler(8),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::PushConstants(1, sizeof(RenderData::ScreenReflectionParameters))
			};
			m_ScreenReflectionLayout = Renderer::GetPipelines().GetBindingLayout(layout);
			ShaderLibrary& shaders = Renderer::GetShaderLibrary();
			nvrhi::ComputePipelineDesc desc;
			desc.CS = shaders.Get("Effects/ScreenSpaceReflections.comp");
			desc.bindingLayouts = { m_ScreenReflectionLayout };
			ST_CORE_VERIFY(desc.CS && m_ScreenReflectionLayout, "SceneRenderer: the screen-space reflection shaders are missing");
			m_ScreenReflectionPipeline = Renderer::GetPipelines().GetComputePipeline(desc);
			nvrhi::ComputePipelineDesc lightSurfaceDesc = desc;
			lightSurfaceDesc.CS = shaders.Get("Effects/ScreenSpaceReflectionsLightSurfaces.comp");
			ST_CORE_VERIFY(lightSurfaceDesc.CS, "SceneRenderer: the screen-space reflection shaders are missing");
			m_ScreenReflectionLightSurfacePipeline = Renderer::GetPipelines().GetComputePipeline(lightSurfaceDesc);
			ST_CORE_VERIFY(m_ScreenReflectionPipeline && m_ScreenReflectionLightSurfacePipeline,
				"SceneRenderer: failed to create the screen-space reflection pipelines");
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
		if (!EnsureSurfaceTarget(true) || !m_ScreenReflectionTexture || !CreateScreenReflectionSets())
		{
			// No command list used what was made yet: the next frame that wants them tries again.
			m_ScreenReflectionTexture = nullptr;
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
				nvrhi::BindingSetItem::Texture_SRV(28, GetTracedPlanarSurfaces()),
				nvrhi::BindingSetItem::Sampler(8, m_LinearClampSampler),
				nvrhi::BindingSetItem::Texture_UAV(0, m_ScreenReflectionTexture),
				nvrhi::BindingSetItem::PushConstants(1, sizeof(RenderData::ScreenReflectionParameters))
			};
			sets[index] = m_Device->createBindingSet(set, m_ScreenReflectionLayout);
		}
		if (!sets[0] || !sets[1])
			return false;
		m_ScreenReflectionSets = std::move(sets);
		m_TracedPlanarSurfaces = GetTracedPlanarSurfaces();
		return true;
	}

	nvrhi::ITexture* SceneRenderer::GetTracedPlanarSurfaces() const
	{
		return m_PlanarSurfaceTexture ? m_PlanarSurfaceTexture.Get() : Renderer::GetBlackTexture();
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
		if (!m_PrepassSurfacePixelShader)
		{
			ShaderLibrary& shaders = Renderer::GetShaderLibrary();
			const bool entityIDs = m_Specification.EntityIDs;
			m_PrepassSurfacePixelShader = shaders.Get(entityIDs ? "Scene/DepthPrepassSurface.frag" : "Scene/DepthPrepassNoEntityIDsSurface.frag");
			m_PrepassSurfaceAreaPixelShader = shaders.Get(entityIDs ? "Scene/DepthPrepassSurfaceLightSurfaces.frag"
				: "Scene/DepthPrepassNoEntityIDsSurfaceLightSurfaces.frag");
			m_PrepassSurfaceStillPixelShader = shaders.Get(entityIDs ? "Scene/DepthPrepassSurfaceStill.frag" : "Scene/DepthPrepassNoEntityIDsSurfaceStill.frag");
			ST_CORE_VERIFY(m_PrepassSurfacePixelShader && m_PrepassSurfaceAreaPixelShader && m_PrepassSurfaceStillPixelShader,
				"SceneRenderer: the prepass's surface shaders are missing");
		}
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

	void SceneRenderer::TraceScreenReflections(nvrhi::ICommandList* commandList, const PostProcessComponent& settings)
	{
		ST_PROFILE_FUNCTION();
		const auto finiteIn = [](float value, float fallback) { return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : fallback; };
		RenderData::ScreenReflectionParameters parameters;
		parameters.Intensity = finiteIn(settings.ScreenSpaceReflectionsIntensity, 0.0f);
		parameters.MaxRoughness = finiteIn(settings.ScreenSpaceReflectionsMaxRoughness, 0.0f);
		// The trace reads the history's newest image, the previous frame's, at its own pre-exposure.
		parameters.HistoryScale = m_PreExposure / m_HistoryPreExposure;
		parameters.Frame = m_TemporalFrames;
		// The planes' target comes and goes with the scene's planes. Without new sets the old one's weights are left alone.
		const bool planes = m_TracedPlanarSurfaces == GetTracedPlanarSurfaces() || CreateScreenReflectionSets();
		parameters.Planes = planes && m_PlanarFrame ? 1u : 0u;

		nvrhi::ComputeState state;
		state.pipeline = m_AreaLightsFrame ? m_ScreenReflectionLightSurfacePipeline : m_ScreenReflectionPipeline;
		state.bindings = { m_ScreenReflectionSets[m_HistoryIndex] };
		commandList->setComputeState(state);
		commandList->setPushConstants(&parameters, sizeof(parameters));
		const nvrhi::TextureDesc& desc = m_ScreenReflectionTexture->getDesc();
		commandList->dispatch((desc.width + 7) / 8, (desc.height + 7) / 8, 1);
	}

	bool SceneRenderer::EnsureSpatialReflectionResources()
	{
		ShaderLibrary& shaders = Renderer::GetShaderLibrary();
		if (!m_SpatialReflectionPipeline)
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
				nvrhi::BindingLayoutItem::Texture_SRV(28),
				nvrhi::BindingLayoutItem::Sampler(8),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::PushConstants(1, sizeof(RenderData::SpatialReflectionParameters))
			};
			m_SpatialReflectionLayout = Renderer::GetPipelines().GetBindingLayout(traceLayout);
			nvrhi::BindingLayoutDesc resolveLayout;
			resolveLayout.visibility = nvrhi::ShaderType::Compute;
			resolveLayout.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
				nvrhi::BindingLayoutItem::Texture_SRV(22),
				nvrhi::BindingLayoutItem::Texture_SRV(23),
				nvrhi::BindingLayoutItem::Texture_SRV(25),
				nvrhi::BindingLayoutItem::Texture_SRV(26),
				nvrhi::BindingLayoutItem::Texture_UAV(0)
			};
			m_ReflectionResolveLayout = Renderer::GetPipelines().GetBindingLayout(resolveLayout);
			nvrhi::ShaderHandle traceShader = shaders.Get("Effects/ScreenSpaceReflectionsSpatial.comp");
			nvrhi::ShaderHandle lightSurfaceTraceShader = shaders.Get("Effects/ScreenSpaceReflectionsSpatialLightSurfaces.comp");
			nvrhi::ShaderHandle resolveShader = shaders.Get("Effects/ReflectionResolve.comp");
			ST_CORE_VERIFY(traceShader && lightSurfaceTraceShader && resolveShader && m_SpatialReflectionLayout && m_ReflectionResolveLayout,
				"SceneRenderer: the spatial screen-space reflection shaders are missing");
			m_ReflectionResolvePipeline = Renderer::GetPipelines().GetComputePipeline(nvrhi::ComputePipelineDesc().setComputeShader(resolveShader)
				.addBindingLayout(m_ReflectionResolveLayout));
			m_SpatialReflectionPipeline = Renderer::GetPipelines().GetComputePipeline(nvrhi::ComputePipelineDesc().setComputeShader(traceShader)
				.addBindingLayout(m_SpatialReflectionLayout));
			m_SpatialReflectionLightSurfacePipeline = Renderer::GetPipelines().GetComputePipeline(nvrhi::ComputePipelineDesc()
				.setComputeShader(lightSurfaceTraceShader).addBindingLayout(m_SpatialReflectionLayout));
			ST_CORE_VERIFY(m_ReflectionResolvePipeline && m_SpatialReflectionPipeline && m_SpatialReflectionLightSurfacePipeline,
				"SceneRenderer: failed to create the spatial screen-space reflection pipelines");
		}
		if (m_SpatialReflectionSet)
			return true;
		// The previous frame's color: the scene-color copy's blurred levels, beside which the full-resolution copy is made.
		if (!EnsureSceneColorResources())
			return false;

		// Made after the motion resources of the frame (the velocity target), which go with the other targets as these do.
		ST_CORE_ASSERT(m_VelocityTexture, "Spatial screen-space reflections need the motion vectors");
		const uint32_t width = m_ViewportSize.x;
		const uint32_t height = m_ViewportSize.y;
		auto makeTarget = [&](nvrhi::Format format, const char* name)
		{
			nvrhi::TextureDesc desc;
			desc.width = width;
			desc.height = height;
			desc.format = format;
			desc.isUAV = true;
			desc.debugName = m_Specification.DebugName + name;
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			return m_Device->createTexture(desc);
		};
		ST_CORE_ASSERT(!m_ScreenReflectionTexture, "The Checkerboard mode's targets are released before the spatial ones are made");
		nvrhi::TextureHandle traced = makeTarget(c_ScreenReflectionFormat, ".TracedReflections");
		nvrhi::TextureHandle resolved = makeTarget(c_ScreenReflectionFormat, ".ScreenReflections");
		nvrhi::TextureHandle color = makeTarget(m_SceneColorFormat, ".ReflectionColor");

		nvrhi::BindingSetHandle colorCopySet;
		nvrhi::BindingSetHandle traceSet;
		nvrhi::BindingSetHandle resolveSet;
		if (EnsureSurfaceTarget(true) && traced && resolved && color)
		{
			// The full-resolution color copy, with the scene-color copy's pipeline (a destination of the source's size).
			colorCopySet = m_Device->createBindingSet(nvrhi::BindingSetDesc()
				.addItem(nvrhi::BindingSetItem::Texture_SRV(0, m_HDRTexture))
				.addItem(nvrhi::BindingSetItem::Texture_UAV(0, color)), m_SceneColorLayout);
			traceSet = CreateSpatialReflectionSet(color, traced);
			nvrhi::BindingSetDesc resolveDesc;
			resolveDesc.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
				nvrhi::BindingSetItem::Texture_SRV(22, m_DepthTexture),
				nvrhi::BindingSetItem::Texture_SRV(23, m_SurfaceTexture),
				nvrhi::BindingSetItem::Texture_SRV(25, traced),
				nvrhi::BindingSetItem::Texture_SRV(26, m_NormalTexture),
				nvrhi::BindingSetItem::Texture_UAV(0, resolved)
			};
			resolveSet = m_Device->createBindingSet(resolveDesc, m_ReflectionResolveLayout);
		}
		if (!colorCopySet || !traceSet || !resolveSet)
		{
			// What was made goes with this scope (no command list used it yet): the next frame that wants them tries again.
			m_Errors.Report(fmt::format("failed to create the spatial screen-space reflections' targets for a {}x{} viewport; rendering without them",
				width, height));
			return false;
		}
		m_TracedReflectionTexture = std::move(traced);
		m_ScreenReflectionTexture = std::move(resolved);
		m_ReflectionColorTexture = std::move(color);
		m_ReflectionColorCopySet = std::move(colorCopySet);
		m_SpatialReflectionSet = std::move(traceSet);
		m_TracedPlanarSurfaces = GetTracedPlanarSurfaces();
		m_ReflectionResolveSet = std::move(resolveSet);
		m_SpatialReflectionResources = true;
		m_ReflectionColorRender = 0; // The new copy holds nothing yet
		return true;
	}

	nvrhi::BindingSetHandle SceneRenderer::CreateSpatialReflectionSet(nvrhi::ITexture* color, nvrhi::ITexture* traced)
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
			nvrhi::BindingSetItem::Texture_SRV(28, GetTracedPlanarSurfaces()),
			nvrhi::BindingSetItem::Sampler(8, m_LinearClampSampler),
			nvrhi::BindingSetItem::Texture_UAV(0, traced),
			nvrhi::BindingSetItem::PushConstants(1, sizeof(RenderData::SpatialReflectionParameters))
		};
		return m_Device->createBindingSet(desc, m_SpatialReflectionLayout);
	}

	void SceneRenderer::TraceSpatialReflections(nvrhi::ICommandList* commandList, const PostProcessComponent& settings)
	{
		ST_PROFILE_FUNCTION();
		constexpr uint32_t c_GroupSize = 8;
		const auto finiteIn = [](float value, float fallback) { return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : fallback; };
		const ScreenReflectionSteps steps = RendererQuality::GetScreenReflectionSteps(m_Specification.Quality.Reflections);
		RenderData::SpatialReflectionParameters parameters;
		parameters.Intensity = finiteIn(settings.ScreenSpaceReflectionsIntensity, 0.0f);
		parameters.MaxRoughness = finiteIn(settings.ScreenSpaceReflectionsMaxRoughness, 0.0f);
		// The copy is the previous frame's, at its own pre-exposure.
		parameters.HistoryScale = m_PreExposure / m_ReflectionColorPreExposure;
		parameters.Steps = steps.Steps;
		parameters.RefineSteps = steps.RefineSteps;
		parameters.MaxCandidates = steps.MaxCandidates;
		parameters.ColorLevels = m_SceneColorTexture->getDesc().mipLevels;
		// The planes' target comes and goes with the scene's planes. Without a new set the old one's weights are left alone.
		bool planes = true;
		if (m_TracedPlanarSurfaces != GetTracedPlanarSurfaces())
		{
			nvrhi::BindingSetHandle traceSet = CreateSpatialReflectionSet(m_ReflectionColorTexture, m_TracedReflectionTexture);
			planes = traceSet != nullptr;
			if (traceSet)
			{
				m_SpatialReflectionSet = std::move(traceSet);
				m_TracedPlanarSurfaces = GetTracedPlanarSurfaces();
			}
		}
		parameters.Planes = planes && m_PlanarFrame ? 1u : 0u;
		nvrhi::ComputeState state;
		state.pipeline = m_AreaLightsFrame ? m_SpatialReflectionLightSurfacePipeline : m_SpatialReflectionPipeline;
		state.bindings = { m_SpatialReflectionSet };
		commandList->setComputeState(state);
		commandList->setPushConstants(&parameters, sizeof(parameters));
		const uint32_t groupsX = (m_ViewportSize.x + c_GroupSize - 1) / c_GroupSize;
		const uint32_t groupsY = (m_ViewportSize.y + c_GroupSize - 1) / c_GroupSize;
		commandList->dispatch(groupsX, groupsY, 1);

		// A capture without the resolve (SceneRendererSpecification::SpatialReflectionResolve) shows each pixel's traced
		// reflection as the march found it: the traced target holds what the resolve writes, premultiplied alike.
		if (!m_Specification.SpatialReflectionResolve)
		{
			commandList->copyTexture(m_ScreenReflectionTexture, nvrhi::TextureSlice(), m_TracedReflectionTexture, nvrhi::TextureSlice());
			return;
		}
		state.pipeline = m_ReflectionResolvePipeline;
		state.bindings = { m_ReflectionResolveSet };
		commandList->setComputeState(state);
		commandList->dispatch(groupsX, groupsY, 1);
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
		release(m_ReflectionColorTexture);
		release(m_ReflectionColorCopySet);
		release(m_SpatialReflectionSet);
		release(m_ReflectionResolveSet);
		m_SpatialReflectionResources = false;
		m_ReflectionColorRender = 0;
	}

}
