#include "stpch.h"
#include "Strata/Renderer/PipelineCache.h"

#include "Strata/Core/Profiling.h"

#include <algorithm>
#include <memory>

namespace Strata
{

	namespace
	{

		// Written out field by field: NVRHI has no comparison for these states. The sizes are asserted so that a field an upgrade
		// adds is noticed here.
		static_assert(sizeof(nvrhi::RasterState) == 56, "RasterState changed: compare its new fields in IsSameRasterState");
		static_assert(sizeof(nvrhi::DepthStencilState) == 16, "DepthStencilState changed: compare its new fields in IsSameDepthStencilState");

		bool IsSameRasterState(const nvrhi::RasterState& a, const nvrhi::RasterState& b)
		{
			return a.fillMode == b.fillMode && a.cullMode == b.cullMode && a.frontCounterClockwise == b.frontCounterClockwise
				&& a.depthClipEnable == b.depthClipEnable && a.scissorEnable == b.scissorEnable && a.multisampleEnable == b.multisampleEnable
				&& a.antialiasedLineEnable == b.antialiasedLineEnable && a.depthBias == b.depthBias && a.depthBiasClamp == b.depthBiasClamp
				&& a.slopeScaledDepthBias == b.slopeScaledDepthBias && a.forcedSampleCount == b.forcedSampleCount
				&& a.programmableSamplePositionsEnable == b.programmableSamplePositionsEnable && a.conservativeRasterEnable == b.conservativeRasterEnable
				&& a.quadFillEnable == b.quadFillEnable && std::ranges::equal(a.samplePositionsX, b.samplePositionsX)
				&& std::ranges::equal(a.samplePositionsY, b.samplePositionsY);
		}

		bool IsSameStencil(const nvrhi::DepthStencilState::StencilOpDesc& a, const nvrhi::DepthStencilState::StencilOpDesc& b)
		{
			return a.failOp == b.failOp && a.depthFailOp == b.depthFailOp && a.passOp == b.passOp && a.stencilFunc == b.stencilFunc;
		}

		bool IsSameDepthStencilState(const nvrhi::DepthStencilState& a, const nvrhi::DepthStencilState& b)
		{
			return a.depthTestEnable == b.depthTestEnable && a.depthWriteEnable == b.depthWriteEnable && a.depthFunc == b.depthFunc
				&& a.stencilEnable == b.stencilEnable && a.stencilReadMask == b.stencilReadMask && a.stencilWriteMask == b.stencilWriteMask
				&& a.stencilRefValue == b.stencilRefValue && a.dynamicStencilRef == b.dynamicStencilRef
				&& IsSameStencil(a.frontFaceStencil, b.frontFaceStencil) && IsSameStencil(a.backFaceStencil, b.backFaceStencil);
		}

		bool AreSameLayouts(const nvrhi::BindingLayoutVector& a, const nvrhi::BindingLayoutVector& b)
		{
			if (a.size() != b.size())
				return false;
			for (size_t index = 0; index < a.size(); index++)
			{
				if (a[index] != b[index])
					return false;
			}
			return true;
		}

		bool IsSameAttribute(const nvrhi::VertexAttributeDesc& a, const nvrhi::VertexAttributeDesc& b)
		{
			return a.format == b.format && a.arraySize == b.arraySize && a.bufferIndex == b.bufferIndex && a.offset == b.offset
				&& a.elementStride == b.elementStride && a.isInstanced == b.isInstanced && a.name == b.name;
		}

	}

	bool PipelineCache::IsSame(const nvrhi::GraphicsPipelineDesc& a, const nvrhi::GraphicsPipelineDesc& b)
	{
		return a.PS == b.PS && a.VS == b.VS && a.HS == b.HS && a.DS == b.DS && a.GS == b.GS && a.inputLayout == b.inputLayout
			&& a.primType == b.primType && a.patchControlPoints == b.patchControlPoints && AreSameLayouts(a.bindingLayouts, b.bindingLayouts)
			&& IsSameRasterState(a.renderState.rasterState, b.renderState.rasterState)
			&& IsSameDepthStencilState(a.renderState.depthStencilState, b.renderState.depthStencilState)
			&& a.renderState.blendState == b.renderState.blendState && a.renderState.singlePassStereo == b.renderState.singlePassStereo
			&& a.shadingRateState == b.shadingRateState;
	}

	bool PipelineCache::IsSame(const nvrhi::BindingLayoutDesc& a, const nvrhi::BindingLayoutDesc& b)
	{
		return a.visibility == b.visibility && a.registerSpace == b.registerSpace && a.registerSpaceIsDescriptorSet == b.registerSpaceIsDescriptorSet
			&& a.bindings == b.bindings && a.bindingOffsets.shaderResource == b.bindingOffsets.shaderResource
			&& a.bindingOffsets.sampler == b.bindingOffsets.sampler && a.bindingOffsets.constantBuffer == b.bindingOffsets.constantBuffer
			&& a.bindingOffsets.unorderedAccess == b.bindingOffsets.unorderedAccess;
	}

	PipelineCache::PipelineCache(nvrhi::IDevice* device)
		: m_Device(device)
	{
		ST_CORE_ASSERT(device, "PipelineCache requires a device");
	}

	PipelineCache::~PipelineCache()
	{
		Clear();
	}

	void PipelineCache::Clear()
	{
		for (const GraphicsEntry& entry : m_GraphicsPipelines)
			entry.Job.Wait();
		for (const ComputeEntry& entry : m_ComputePipelines)
			entry.Job.Wait();
		m_GraphicsPipelines.clear();
		m_ComputePipelines.clear();
		m_BindingLayouts.clear();
		m_InputLayouts.clear();
		m_Specializations.clear();
	}

	nvrhi::BindingLayoutHandle PipelineCache::GetBindingLayout(const nvrhi::BindingLayoutDesc& desc)
	{
		for (const auto& [cached, layout] : m_BindingLayouts)
		{
			if (IsSame(cached, desc))
				return layout;
		}
		nvrhi::BindingLayoutHandle layout = m_Device->createBindingLayout(desc);
		if (layout)
		{
			m_BindingLayouts.emplace_back(desc, layout);
			m_Created.BindingLayouts++;
		}
		return layout;
	}

	nvrhi::InputLayoutHandle PipelineCache::GetInputLayout(std::span<const nvrhi::VertexAttributeDesc> attributes, nvrhi::IShader* vertexShader)
	{
		// The shader is not part of the key: only D3D11 matches a layout against one.
		for (const InputLayoutEntry& entry : m_InputLayouts)
		{
			if (std::ranges::equal(entry.Attributes, attributes, IsSameAttribute))
				return entry.Layout;
		}
		nvrhi::InputLayoutHandle layout = m_Device->createInputLayout(attributes.data(), static_cast<uint32_t>(attributes.size()), vertexShader);
		if (layout)
		{
			m_InputLayouts.push_back({ { attributes.begin(), attributes.end() }, layout });
			m_Created.InputLayouts++;
		}
		return layout;
	}

	nvrhi::ShaderHandle PipelineCache::GetShaderSpecialization(nvrhi::IShader* shader, const nvrhi::ShaderSpecialization& constant)
	{
		if (!shader)
			return nullptr;
		for (const SpecializationEntry& entry : m_Specializations)
		{
			if (entry.Base == shader && entry.ConstantID == constant.constantID && entry.Value == constant.value.u)
				return entry.Shader;
		}
		nvrhi::ShaderHandle specialized = m_Device->createShaderSpecialization(shader, &constant, 1);
		if (specialized)
		{
			m_Specializations.push_back({ shader, constant.constantID, constant.value.u, specialized });
			m_Created.ShaderSpecializations++;
		}
		return specialized;
	}

	PipelineCache::ComputeEntry* PipelineCache::FindCompute(const nvrhi::ComputePipelineDesc& desc)
	{
		for (ComputeEntry& entry : m_ComputePipelines)
		{
			if (entry.Desc.CS == desc.CS && AreSameLayouts(entry.Desc.bindingLayouts, desc.bindingLayouts))
				return &entry;
		}
		return nullptr;
	}

	void PipelineCache::CountWait(const nvrhi::ComputePipelineDesc& desc)
	{
		m_Waits++;
		m_LastWait = desc.CS ? desc.CS->getDesc().debugName : std::string();
	}

	void PipelineCache::CountWait(const nvrhi::GraphicsPipelineDesc& desc)
	{
		m_Waits++;
		m_LastWait = desc.VS ? desc.VS->getDesc().debugName : std::string();
		if (desc.PS)
			m_LastWait += " + " + desc.PS->getDesc().debugName;
	}

	nvrhi::ComputePipelineHandle PipelineCache::GetComputePipeline(const nvrhi::ComputePipelineDesc& desc)
	{
		ComputeEntry* entry = FindCompute(desc);
		if (entry)
		{
			if (!entry->Job.IsComplete())
			{
				CountWait(desc);
				entry->Job.Wait();
			}
			if (*entry->Pipeline)
				return *entry->Pipeline;
		}
		else
			CountWait(desc);
		ST_PROFILE_SCOPE("PipelineCache.CreateCompute");
		nvrhi::ComputePipelineHandle pipeline = m_Device->createComputePipeline(desc);
		if (!pipeline)
			return nullptr;
		if (entry)
			*entry->Pipeline = pipeline;
		else
		{
			m_ComputePipelines.push_back({ desc, CreateRef<nvrhi::ComputePipelineHandle>(pipeline), {} });
			m_Created.ComputePipelines++;
		}
		return pipeline;
	}

	bool PipelineCache::PrepareComputePipeline(const nvrhi::ComputePipelineDesc& desc, uint32_t maxPending)
	{
		m_PrepareRequests++;
		return StartCompute(desc, maxPending);
	}

	bool PipelineCache::StartCompute(const nvrhi::ComputePipelineDesc& desc, uint32_t maxPending)
	{
		if (const ComputeEntry* entry = FindCompute(desc))
			return entry->Job.IsComplete();
		if (maxPending != c_Unlimited && GetPendingCount() >= maxPending)
			return false;
		ComputeEntry entry { desc, CreateRef<nvrhi::ComputePipelineHandle>(), {} };
		// The job holds copies: the cache's entries move as it grows.
		entry.Job = JobSystem::Submit([device = m_Device, desc, result = entry.Pipeline]()
		{
			ST_PROFILE_SCOPE("PipelineCache.PrepareCompute");
			*result = device->createComputePipeline(desc);
		});
		const bool complete = entry.Job.IsComplete();
		m_ComputePipelines.push_back(std::move(entry));
		m_Created.ComputePipelines++;
		return complete;
	}

	PipelineCache::GraphicsEntry* PipelineCache::FindGraphics(const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& framebufferInfo)
	{
		for (GraphicsEntry& entry : m_GraphicsPipelines)
		{
			if (IsSame(entry.Desc, desc) && entry.Framebuffer == framebufferInfo)
				return &entry;
		}
		return nullptr;
	}

	nvrhi::GraphicsPipelineHandle PipelineCache::GetGraphicsPipeline(const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& framebufferInfo)
	{
		GraphicsEntry* entry = FindGraphics(desc, framebufferInfo);
		if (entry)
		{
			if (!entry->Job.IsComplete())
			{
				CountWait(desc);
				entry->Job.Wait(); // Runs here if no worker started it yet
			}
			if (*entry->Pipeline)
				return *entry->Pipeline;
		}
		else
			CountWait(desc);
		ST_PROFILE_SCOPE("PipelineCache.CreateGraphics");
		nvrhi::GraphicsPipelineHandle pipeline = m_Device->createGraphicsPipeline(desc, framebufferInfo);
		if (!pipeline)
			return nullptr;
		if (entry)
			*entry->Pipeline = pipeline;
		else
		{
			m_GraphicsPipelines.push_back({ desc, framebufferInfo, CreateRef<nvrhi::GraphicsPipelineHandle>(pipeline), {} });
			m_Created.GraphicsPipelines++;
		}
		return pipeline;
	}

	bool PipelineCache::PrepareGraphicsPipeline(const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& framebufferInfo, uint32_t maxPending)
	{
		m_PrepareRequests++;
		return StartGraphics(desc, framebufferInfo, maxPending);
	}

	bool PipelineCache::StartGraphics(const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& framebufferInfo, uint32_t maxPending)
	{
		if (const GraphicsEntry* entry = FindGraphics(desc, framebufferInfo))
			return entry->Job.IsComplete();
		if (maxPending != c_Unlimited && GetPendingCount() >= maxPending)
			return false;
		GraphicsEntry entry { desc, framebufferInfo, CreateRef<nvrhi::GraphicsPipelineHandle>(), {} };
		// The job holds copies: the cache's entries move as it grows.
		entry.Job = JobSystem::Submit([device = m_Device, desc, framebufferInfo, result = entry.Pipeline]()
		{
			ST_PROFILE_SCOPE("PipelineCache.PrepareGraphics");
			*result = device->createGraphicsPipeline(desc, framebufferInfo);
		});
		const bool complete = entry.Job.IsComplete();
		m_GraphicsPipelines.push_back(std::move(entry));
		m_Created.GraphicsPipelines++;
		return complete;
	}

	uint32_t PipelineCache::GetPendingCount() const
	{
		const auto isPending = [](const auto& entry) { return !entry.Job.IsComplete(); };
		return static_cast<uint32_t>(std::ranges::count_if(m_GraphicsPipelines, isPending) + std::ranges::count_if(m_ComputePipelines, isPending));
	}

	void PipelineRequests::Add(const nvrhi::ComputePipelineDesc& desc, nvrhi::ComputePipelineHandle& outPipeline)
	{
		// Not &: NVRHI's handles let go of what they hold when their address is taken that way.
		m_Compute.push_back({ desc, m_Purpose == Purpose::Create ? std::addressof(outPipeline) : nullptr });
	}

	void PipelineRequests::Add(const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& framebufferInfo, nvrhi::GraphicsPipelineHandle& outPipeline)
	{
		m_Graphics.push_back({ desc, framebufferInfo, m_Purpose == Purpose::Create ? std::addressof(outPipeline) : nullptr });
	}

	void PipelineRequests::Add(const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& framebufferInfo)
	{
		m_Graphics.push_back({ desc, framebufferInfo, nullptr });
	}

	bool PipelineRequests::Create(PipelineCache& pipelines) const
	{
		ST_PROFILE_FUNCTION();
		ST_CORE_VERIFY(m_Purpose == Purpose::Create, "These pipelines were asked for to be prepared: there is nowhere to put them");
		// A single one is compiled here: a worker could only do the same while this thread waits.
		if (m_Compute.size() + m_Graphics.size() > 1)
		{
			for (const ComputeRequest& request : m_Compute)
				pipelines.StartCompute(request.Desc, PipelineCache::c_Unlimited);
			for (const GraphicsRequest& request : m_Graphics)
				pipelines.StartGraphics(request.Desc, request.Framebuffer, PipelineCache::c_Unlimited);
		}
		// What no worker started yet is compiled here, in order, while the workers go through the rest.
		bool created = !m_Missing;
		for (const ComputeRequest& request : m_Compute)
		{
			*request.Pipeline = pipelines.GetComputePipeline(request.Desc);
			created = created && *request.Pipeline;
		}
		for (const GraphicsRequest& request : m_Graphics)
		{
			nvrhi::GraphicsPipelineHandle pipeline = pipelines.GetGraphicsPipeline(request.Desc, request.Framebuffer);
			created = created && pipeline;
			if (request.Pipeline)
				*request.Pipeline = std::move(pipeline);
		}
		return created;
	}

	bool PipelineRequests::Prepare(PipelineCache& pipelines, uint32_t maxPending) const
	{
		ST_PROFILE_FUNCTION();
		bool ready = true;
		for (const ComputeRequest& request : m_Compute)
			ready = pipelines.PrepareComputePipeline(request.Desc, maxPending) && ready;
		for (const GraphicsRequest& request : m_Graphics)
			ready = pipelines.PrepareGraphicsPipeline(request.Desc, request.Framebuffer, maxPending) && ready;
		return ready;
	}

}
