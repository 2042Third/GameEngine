#include "stpch.h"
#include "Strata/Renderer/VertexSkinning.h"

#include "Strata/Core/Log.h"
#include "Strata/Renderer/GeometryPool.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/ShaderLibrary.h"

#include <algorithm>

namespace Strata
{

	namespace
	{

		constexpr uint32_t c_GroupSize = 64;                       // RayTracing/SkinVertices.comp's numthreads
		constexpr uint32_t c_MaxDispatchVertices = 65535 * c_GroupSize; // The work groups every device runs in one dispatch

		static_assert(sizeof(VertexSkinJob) == 16, "The job is the shader's push constants");
		static_assert(GeometryPool::c_PositionStride == 12 && GeometryPool::c_AttributeStride == 36 && GeometryPool::c_SkinStride == 16,
			"RayTracing/SkinVertices.comp's strides");

	}

	VertexSkinJob GetDispatchPart(const VertexSkinJob& job, uint32_t first)
	{
		VertexSkinJob part = job;
		part.SourceVertex += first;
		part.DestinationVertex += first;
		part.VertexCount = std::min(job.VertexCount - first, c_MaxDispatchVertices);
		return part;
	}

	Ref<const VertexSkinning> VertexSkinning::Create()
	{
		const Ref<VertexSkinning> skinning = CreateRef<VertexSkinning>();
		PipelineRequests pipelines;
		skinning->AddPipelines(pipelines);
		if (!pipelines.Create(Renderer::GetPipelines()) || !skinning->IsComplete())
			return nullptr;
		return skinning;
	}

	void VertexSkinning::AddPipelines(PipelineRequests& pipelines)
	{
		using Item = nvrhi::BindingLayoutItem;
		nvrhi::BindingLayoutDesc layout;
		layout.visibility = nvrhi::ShaderType::Compute;
		layout.bindings = {
			Item::RawBuffer_SRV(0),        // Positions
			Item::RawBuffer_SRV(1),        // Attributes
			Item::RawBuffer_SRV(2),        // Joints and weights
			Item::StructuredBuffer_SRV(3), // Palettes
			Item::RawBuffer_UAV(0),        // Posed positions
			Item::RawBuffer_UAV(1),        // Posed attributes
			Item::PushConstants(0, sizeof(VertexSkinJob))
		};
		m_Layout = Renderer::GetPipelines().GetBindingLayout(layout);
		nvrhi::ComputePipelineDesc pipeline;
		pipeline.CS = Renderer::GetShaderLibrary().Get("RayTracing/SkinVertices.comp");
		ST_CORE_VERIFY(pipeline.CS, "VertexSkinning: shader RayTracing/SkinVertices.comp is missing");
		pipeline.bindingLayouts = { m_Layout };
		if (m_Layout)
			pipelines.Add(pipeline, m_Pipeline);
		else
			pipelines.AddMissing();
	}

	nvrhi::BindingSetDesc VertexSkinning::DescribeBindings(const GeometryPool& pool, nvrhi::IBuffer* palettes)
	{
		using Item = nvrhi::BindingSetItem;
		nvrhi::BindingSetDesc desc;
		desc.bindings = {
			Item::RawBuffer_SRV(0, pool.GetPositionBuffer(GeometryArena::Skinned)),
			Item::RawBuffer_SRV(1, pool.GetAttributeBuffer(GeometryArena::Skinned)),
			Item::RawBuffer_SRV(2, pool.GetSkinBuffer()),
			Item::StructuredBuffer_SRV(3, palettes),
			Item::RawBuffer_UAV(0, pool.GetPositionBuffer(GeometryArena::Static)),
			Item::RawBuffer_UAV(1, pool.GetAttributeBuffer(GeometryArena::Static)),
			Item::PushConstants(0, sizeof(VertexSkinJob))
		};
		return desc;
	}

	void VertexSkinning::Record(nvrhi::ICommandList* commandList, const GeometryPool& pool, nvrhi::IBindingSet* bindings, std::span<const VertexSkinJob> jobs) const
	{
		if (jobs.empty())
			return;
		// Every job writes a range of its own.
		nvrhi::IBuffer* const positions = pool.GetPositionBuffer(GeometryArena::Static);
		nvrhi::IBuffer* const attributes = pool.GetAttributeBuffer(GeometryArena::Static);
		commandList->setEnableUavBarriersForBuffer(positions, false);
		commandList->setEnableUavBarriersForBuffer(attributes, false);
		nvrhi::ComputeState state;
		state.pipeline = m_Pipeline;
		state.bindings = { bindings };
		commandList->setComputeState(state);
		for (const VertexSkinJob& job : jobs)
		{
			for (uint32_t first = 0; first < job.VertexCount;)
			{
				const VertexSkinJob part = GetDispatchPart(job, first);
				commandList->setPushConstants(&part, sizeof(part));
				commandList->dispatch((part.VertexCount + c_GroupSize - 1) / c_GroupSize);
				first += part.VertexCount;
			}
		}
		commandList->setEnableUavBarriersForBuffer(positions, true);
		commandList->setEnableUavBarriersForBuffer(attributes, true);
	}

}
