#include "stpch.h"
#include "Strata/Renderer/SceneRenderer.h"

#include "Strata/Core/Assert.h"
#include "Strata/Renderer/GraphicsDevice.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/SceneRenderData.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

// Ambient occlusion (PostProcessComponent::AmbientOcclusion): at High and Ultra first the depth with two coarser levels, which
// the samples far from their pixel read (Effects/AODepthMips.comp); GTAO from the depth prepass's depth and normals into a raw
// texture (Effects/GTAO.comp: the quality's slices and steps, turned by a fixed 4x4 pattern), then the denoiser that needs no
// history into the texture the forward pass reads (Effects/AODenoise.comp: the pattern resolved, then blurred within edges;
// scene SRV 11), in the GPU.AO stage after the prepass. Both are R16_FLOAT where the device stores it (R32_FLOAT otherwise)
// and of the viewport's size; the passes take their parameters by push constants (RenderData::AOParameters).

namespace Strata
{

	namespace
	{

		// Ambient occlusion lies in [0, 1]: half precision holds it, where the device can store r16f images (an optional
		// feature); r32f storage needs none.
		constexpr nvrhi::Format c_AOFormat = nvrhi::Format::R16_FLOAT;
		constexpr nvrhi::Format c_AOFallbackFormat = nvrhi::Format::R32_FLOAT;

		// Effects/GTAO.comp's groups are 8x8 pixels, Effects/AODenoise.comp's 16x16 (larger groups share their tile's border).
		constexpr uint32_t c_GTAOGroupSize = 8;
		constexpr uint32_t c_DenoiseGroupSize = 16;

		uint32_t DispatchGroups(uint32_t size, uint32_t groupSize)
		{
			return (size + groupSize - 1) / groupSize;
		}

	}

	void SceneRenderer::CreateAmbientOcclusionResources()
	{
		nvrhi::BindingLayoutDesc aoLayout;
		aoLayout.visibility = nvrhi::ShaderType::Compute;
		aoLayout.bindings = {
			nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
			nvrhi::BindingLayoutItem::Texture_SRV(8),
			nvrhi::BindingLayoutItem::Texture_SRV(9),
			nvrhi::BindingLayoutItem::Texture_SRV(10),
			nvrhi::BindingLayoutItem::Texture_UAV(0),
			nvrhi::BindingLayoutItem::PushConstants(1, sizeof(RenderData::AOParameters))
		};
		m_AOBindingLayout = Renderer::GetPipelines().GetBindingLayout(aoLayout);

		const bool halfAO = m_Specification.ExtendedStorageFormats && Renderer::GetGraphicsDevice().GetInfo().SupportsExtendedStorageFormats;
		m_AOFormat = halfAO ? c_AOFormat : c_AOFallbackFormat;
		m_GTAOPipeline = CreateComputePipeline(halfAO ? "Effects/GTAOHalf.comp" : "Effects/GTAO.comp", m_AOBindingLayout);
		m_AODenoisePipeline = CreateComputePipeline(halfAO ? "Effects/AODenoiseHalf.comp" : "Effects/AODenoise.comp", m_AOBindingLayout);
		m_GTAOLevelsPipeline = CreateComputePipeline(halfAO ? "Effects/GTAODepthMipsHalf.comp" : "Effects/GTAODepthMips.comp", m_AOBindingLayout);

		nvrhi::BindingLayoutDesc depthLayout;
		depthLayout.visibility = nvrhi::ShaderType::Compute;
		depthLayout.bindings = { nvrhi::BindingLayoutItem::VolatileConstantBuffer(0), nvrhi::BindingLayoutItem::Texture_SRV(8) };
		for (uint32_t level = 0; level < RenderData::c_AODepthLevels; level++)
			depthLayout.bindings.push_back(nvrhi::BindingLayoutItem::Texture_UAV(level));
		depthLayout.bindings.push_back(nvrhi::BindingLayoutItem::PushConstants(1, sizeof(RenderData::AOParameters)));
		m_AODepthLayout = Renderer::GetPipelines().GetBindingLayout(depthLayout);
		m_AODepthPipeline = CreateComputePipeline("Effects/AODepthMips.comp", m_AODepthLayout);
		ST_CORE_VERIFY(m_AOBindingLayout && m_GTAOPipeline && m_AODenoisePipeline && m_GTAOLevelsPipeline && m_AODepthLayout && m_AODepthPipeline,
			"SceneRenderer: failed to create the ambient occlusion resources");
	}

	nvrhi::ComputePipelineDesc SceneRenderer::GetClippedDenoiseDesc() const
	{
		nvrhi::ComputePipelineDesc desc;
		desc.CS = Renderer::GetShaderLibrary().Get(m_AOFormat == c_AOFormat ? "Effects/AODenoiseClippedHalf.comp" : "Effects/AODenoiseClipped.comp");
		desc.bindingLayouts = { m_AOBindingLayout };
		ST_CORE_VERIFY(desc.CS, "SceneRenderer: the ambient occlusion's shader for clipped views is missing");
		return desc;
	}

	bool SceneRenderer::CreateAmbientOcclusionTargets(uint32_t width, uint32_t height)
	{
		const std::string& name = m_Specification.DebugName;
		auto createStorage = [&](const std::string& debugName)
		{
			nvrhi::TextureDesc desc;
			desc.width = width;
			desc.height = height;
			desc.format = m_AOFormat;
			desc.isUAV = true;
			desc.debugName = debugName;
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			return m_Device->createTexture(desc);
		};
		m_AORawTexture = createStorage(name + ".AORaw");
		m_AOTexture = createStorage(name + ".AO");
		if (!m_AORawTexture || !m_AOTexture)
			return false;

		// The GTAO pass reads nothing through slot 10; it binds the denoised texture there, which it does not write.
		m_GTAOBindingSet = CreateAmbientOcclusionSet(m_AOTexture, m_AORawTexture);
		m_AODenoiseBindingSet = CreateAmbientOcclusionSet(m_AORawTexture, m_AOTexture);
		return m_GTAOBindingSet && m_AODenoiseBindingSet;
	}

	nvrhi::BindingSetHandle SceneRenderer::CreateAmbientOcclusionSet(nvrhi::ITexture* input, nvrhi::ITexture* output)
	{
		nvrhi::BindingSetDesc desc;
		desc.bindings = {
			nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
			nvrhi::BindingSetItem::Texture_SRV(8, m_DepthTexture),
			nvrhi::BindingSetItem::Texture_SRV(9, m_NormalTexture),
			nvrhi::BindingSetItem::Texture_SRV(10, input),
			nvrhi::BindingSetItem::Texture_UAV(0, output),
			nvrhi::BindingSetItem::PushConstants(1, sizeof(RenderData::AOParameters))
		};
		return m_Device->createBindingSet(desc, m_AOBindingLayout);
	}

	bool SceneRenderer::EnsureAmbientOcclusionDepth()
	{
		if (m_AODepthTexture)
			return true;

		const glm::uvec2 size = RenderData::GetAODepthSize(m_ViewportSize);
		nvrhi::TextureDesc desc;
		desc.width = size.x;
		desc.height = size.y;
		desc.mipLevels = RenderData::c_AODepthLevels;
		desc.format = nvrhi::Format::R32_FLOAT;
		desc.isUAV = true;
		desc.debugName = m_Specification.DebugName + ".AODepth";
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		nvrhi::TextureHandle levels;
		if (!m_Specification.RefuseAmbientOcclusionDepthLevels)
			levels = m_Device->createTexture(desc);
		nvrhi::BindingSetHandle writeSet;
		nvrhi::BindingSetHandle readSet;
		if (levels)
		{
			nvrhi::BindingSetDesc set;
			set.bindings = { nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer), nvrhi::BindingSetItem::Texture_SRV(8, m_DepthTexture) };
			for (uint32_t level = 0; level < RenderData::c_AODepthLevels; level++)
				set.bindings.push_back(nvrhi::BindingSetItem::Texture_UAV(level, levels, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet(level, 1, 0, 1)));
			set.bindings.push_back(nvrhi::BindingSetItem::PushConstants(1, sizeof(RenderData::AOParameters)));
			writeSet = m_Device->createBindingSet(set, m_AODepthLayout);
			readSet = CreateAmbientOcclusionSet(levels, m_AORawTexture);
		}
		if (!writeSet || !readSet)
		{
			// What was made goes with this scope (no command list used it yet): the next frame that wants it tries again.
			m_Errors.Report(fmt::format("failed to create the ambient occlusion's depth levels for a {}x{} viewport; sampling the full depth",
				m_ViewportSize.x, m_ViewportSize.y));
			return false;
		}
		m_AODepthTexture = std::move(levels);
		m_AODepthBindingSet = std::move(writeSet);
		m_GTAOLevelsBindingSet = std::move(readSet);
		return true;
	}

	void SceneRenderer::ReleaseAmbientOcclusionDepth(std::vector<nvrhi::ResourceHandle>& released)
	{
		auto release = [&released](auto& handle)
		{
			if (handle)
				released.emplace_back(handle.Get());
			handle = nullptr;
		};
		release(m_AODepthTexture);
		release(m_AODepthBindingSet);
		release(m_GTAOLevelsBindingSet);
	}

	void SceneRenderer::ReleaseAmbientOcclusionTargets(std::vector<nvrhi::ResourceHandle>& released)
	{
		auto release = [&released](auto& handle)
		{
			if (handle)
				released.emplace_back(handle.Get());
			handle = nullptr;
		};
		release(m_AORawTexture);
		release(m_AOTexture);
		release(m_GTAOBindingSet);
		release(m_AODenoiseBindingSet);
		ReleaseAmbientOcclusionDepth(released);
	}

	bool SceneRenderer::RenderAmbientOcclusion(nvrhi::ICommandList* commandList, const PostProcessComponent& settings)
	{
		const AmbientOcclusionSamples samples = RendererQuality::GetAmbientOcclusionSamples(m_Specification.Quality.AmbientOcclusionQuality);
		const float height = static_cast<float>(m_ViewportSize.y);
		RenderData::AOParameters parameters = {};
		parameters.Radius = std::isfinite(settings.AmbientOcclusionRadius) ? std::clamp(settings.AmbientOcclusionRadius, 0.01f, 10.0f) : 1.0f;
		parameters.Intensity = std::isfinite(settings.AmbientOcclusionIntensity) ? std::clamp(settings.AmbientOcclusionIntensity, 0.0f, 8.0f) : 1.0f;
		parameters.SliceCount = samples.Slices;
		parameters.StepsPerSide = samples.StepsPerSide;
		parameters.MinRadiusPixels = std::max(RenderData::c_AOMinRadiusFraction * height, RenderData::c_AOMinRadiusPixels);
		parameters.MaxRadiusPixels = std::max(RenderData::c_AOMaxRadiusFraction * height, parameters.MinRadiusPixels);
		// The relaxation per step that keeps the relaxation per meter of 0.1 per step at 6 steps.
		parameters.ThinOccluderDecay = 1.0f - std::pow(0.9f, 6.0f / static_cast<float>(samples.StepsPerSide));
		parameters.DepthTexelFraction = RenderData::c_AODepthTexelFraction;
		parameters.LastDepthLevel = RenderData::c_AODepthLevels - 1;
		constexpr float c_ClippedVisibility = 4.0f; // More than any slice finds
		parameters.MostVisibility = m_ClipPlane ? c_ClippedVisibility : 1.0f;
		m_Stats.AmbientOcclusionSamples = samples.Slices * samples.StepsPerSide * 2;

		nvrhi::ComputeState state;
		const bool levelsWanted = samples.DepthLevels && m_Specification.AmbientOcclusionDepthLevels && RenderData::ReachesAODepthLevels(m_ViewportSize.y);
		const bool depthLevels = levelsWanted && EnsureAmbientOcclusionDepth();
		if (depthLevels)
		{
			state.pipeline = m_AODepthPipeline;
			state.bindings = { m_AODepthBindingSet };
			commandList->setComputeState(state);
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->dispatch(DispatchGroups(m_ViewportSize.x, RenderData::c_AODepthGroupSize), DispatchGroups(m_ViewportSize.y, RenderData::c_AODepthGroupSize), 1);
		}

		state.pipeline = depthLevels ? m_GTAOLevelsPipeline : m_GTAOPipeline;
		state.bindings = { depthLevels ? m_GTAOLevelsBindingSet : m_GTAOBindingSet };
		commandList->setComputeState(state);
		commandList->setPushConstants(&parameters, sizeof(parameters));
		commandList->dispatch(DispatchGroups(m_ViewportSize.x, c_GTAOGroupSize), DispatchGroups(m_ViewportSize.y, c_GTAOGroupSize), 1);

		if (m_ClipPlane && !m_AODenoiseClippedPipeline)
		{
			m_AODenoiseClippedPipeline = Renderer::GetPipelines().GetComputePipeline(GetClippedDenoiseDesc());
			ST_CORE_VERIFY(m_AODenoiseClippedPipeline, "SceneRenderer: failed to create the ambient occlusion's pipeline for clipped views");
		}
		state.pipeline = m_ClipPlane ? m_AODenoiseClippedPipeline : m_AODenoisePipeline;
		state.bindings = { m_AODenoiseBindingSet };
		commandList->setComputeState(state);
		commandList->setPushConstants(&parameters, sizeof(parameters));
		commandList->dispatch(DispatchGroups(m_ViewportSize.x, c_DenoiseGroupSize), DispatchGroups(m_ViewportSize.y, c_DenoiseGroupSize), 1);
		return depthLevels == levelsWanted;
	}

}
