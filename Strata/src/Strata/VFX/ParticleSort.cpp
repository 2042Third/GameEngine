// Derived from FidelityFX Parallel Sort (MIT, 0c539948): ffx-parallelsort/FFX_ParallelSort.h
#include "stpch.h"
#include "Strata/VFX/ParticleSort.h"

#include "Strata/Core/Log.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/ShaderLibrary.h"

#include <algorithm>
#include <utility>

// The dispatch sequence and table sizes follow FidelityFX Parallel Sort (MIT, GPUOpen-Effects/FidelityFX-ParallelSort
// 0c539948, ffx-parallelsort/FFX_ParallelSort.h: FFX_ParallelSort_CalculateScratchResourceSize and the sample's
// indirect dispatches). Copyright (c) 2020-2021 Advanced Micro Devices, Inc.; the license's full text is in
// ThirdPartyNotices.md and in VFX/Sort.comp.slang.

namespace Strata
{

	namespace
	{

		// VFX/Sort.comp's SortParameters (push constants).
		struct SortParameters
		{
			uint32_t Shift = 0;
			uint32_t MaxThreadGroups = 0;
			uint32_t CountIndex = 0;
			uint32_t MaxKeys = 0;
		};

		constexpr uint32_t c_ConstantsBytes = 32; // VFX/Sort.comp's SortConstants
		constexpr uint32_t c_BinCount = 16;
		constexpr uint32_t c_Passes = 8;          // Four bits each
		constexpr uint32_t c_ReduceArgumentsOffset = 3 * sizeof(uint32_t);

		nvrhi::BufferHandle CreateUAVBuffer(nvrhi::IDevice* device, uint64_t elements, uint32_t stride, const std::string& name, bool indirect = false)
		{
			return device->createBuffer(nvrhi::BufferDesc()
				.setByteSize(std::max<uint64_t>(elements, 1) * stride)
				.setStructStride(stride)
				.setCanHaveUAVs(true)
				.setIsDrawIndirectArgs(indirect)
				.setInitialState(nvrhi::ResourceStates::UnorderedAccess)
				.setKeepInitialState(true)
				.setDebugName(name));
		}

	}

	bool ParticleSort::Add(PipelineRequests& requests, Pipelines& outPipelines)
	{
		ShaderLibrary& shaders = Renderer::GetShaderLibrary();
		nvrhi::BindingLayoutDesc setupLayout;
		setupLayout.visibility = nvrhi::ShaderType::Compute;
		setupLayout.bindings = {
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0),
			nvrhi::BindingLayoutItem::PushConstants(1, sizeof(SortParameters))
		};
		outPipelines.SetupLayout = Renderer::GetPipelines().GetBindingLayout(setupLayout);
		nvrhi::BindingLayoutDesc sortLayout;
		sortLayout.visibility = nvrhi::ShaderType::Compute;
		sortLayout.bindings = {
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(3),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(4),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(5),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0),
			nvrhi::BindingLayoutItem::PushConstants(1, sizeof(SortParameters))
		};
		outPipelines.SortLayout = Renderer::GetPipelines().GetBindingLayout(sortLayout);

		bool complete = true;
		const auto add = [&](const char* name, nvrhi::IBindingLayout* layout, nvrhi::ComputePipelineHandle& outPipeline)
		{
			nvrhi::ComputePipelineDesc desc;
			desc.CS = shaders.Get(name);
			desc.bindingLayouts = { layout };
			if (desc.CS && layout)
				requests.Add(desc, outPipeline);
			else
				complete = false;
		};
		add("VFX/SortSetup.comp", outPipelines.SetupLayout, outPipelines.Setup);
		add("VFX/SortCount.comp", outPipelines.SortLayout, outPipelines.Count);
		add("VFX/SortReduce.comp", outPipelines.SortLayout, outPipelines.Reduce);
		add("VFX/SortScan.comp", outPipelines.SortLayout, outPipelines.Scan);
		add("VFX/SortScanAdd.comp", outPipelines.SortLayout, outPipelines.ScanAdd);
		add("VFX/Sort.comp", outPipelines.SortLayout, outPipelines.Scatter);
		return complete;
	}

	void ParticleSort::AddPipelines(PipelineRequests& pipelines)
	{
		ST_CORE_ASSERT(pipelines.GetPurpose() == PipelineRequests::Purpose::Prepare, "Only prepared: the handles go with this call");
		Pipelines unused; // The renderer's sort asks for its own
		static_cast<void>(Add(pipelines, unused)); // What is missing is reported by the sort that needs it
	}

	ParticleSort::ParticleSort(nvrhi::IDevice* device, std::string debugName)
		: m_Device(device)
		, m_DebugName(std::move(debugName))
	{
		PipelineRequests requests;
		const bool created = Add(requests, m_Pipelines) && requests.Create(Renderer::GetPipelines());
		m_Constants = CreateUAVBuffer(m_Device, 1, c_ConstantsBytes, m_DebugName + ".SortConstants");
		m_Arguments = CreateUAVBuffer(m_Device, 6, sizeof(uint32_t), m_DebugName + ".SortArguments", true);
		m_Valid = created && m_Constants && m_Arguments;
		if (!m_Valid)
			ST_CORE_ERROR("{}: the particle sort's pipelines could not be created; particles are not drawn", m_DebugName);
	}

	ParticleSort::~ParticleSort() = default;

	uint64_t ParticleSort::GetScratchBytes() const
	{
		uint64_t bytes = 0;
		for (const nvrhi::BufferHandle& buffer : { m_ScratchKeys, m_ScratchPayloads, m_SumTable, m_ReduceTable })
		{
			if (buffer)
				bytes += buffer->getDesc().byteSize;
		}
		return bytes;
	}

	bool ParticleSort::EnsureScratch(uint32_t capacity)
	{
		if (capacity <= m_Capacity && m_ScratchKeys)
			return true;
		const uint32_t grown = std::max(capacity, m_Capacity * 2);
		// FidelityFX's table sizes: a histogram of every bin per group, and the reduced sums of every bin per reduce group.
		const uint32_t blocks = (grown + c_BlockSize - 1) / c_BlockSize;
		const uint32_t groups = std::min(blocks, c_MaxThreadGroups);
		const uint32_t reduceGroups = c_BinCount * ((groups + c_BlockSize - 1) / c_BlockSize);
		m_ScratchKeys = CreateUAVBuffer(m_Device, grown, sizeof(uint32_t), m_DebugName + ".SortKeys");
		m_ScratchPayloads = CreateUAVBuffer(m_Device, grown, sizeof(uint32_t), m_DebugName + ".SortPayloads");
		m_SumTable = CreateUAVBuffer(m_Device, uint64_t(c_BinCount) * std::max(groups, 1u), sizeof(uint32_t), m_DebugName + ".SortSums");
		m_ReduceTable = CreateUAVBuffer(m_Device, std::max(reduceGroups, c_BinCount), sizeof(uint32_t), m_DebugName + ".SortReduce");
		m_SortSets[0] = nullptr;
		m_SortSets[1] = nullptr;
		if (!m_ScratchKeys || !m_ScratchPayloads || !m_SumTable || !m_ReduceTable)
		{
			ST_CORE_ERROR("{}: the particle sort's scratch for {} keys could not be created", m_DebugName, grown);
			m_Capacity = 0;
			m_ScratchKeys = nullptr;
			return false;
		}
		m_Capacity = grown;
		return true;
	}

	nvrhi::BindingSetHandle ParticleSort::GetSortSet(uint32_t direction, nvrhi::IBuffer* keys, nvrhi::IBuffer* payloads)
	{
		if (keys != m_SetKeys || payloads != m_SetPayloads)
		{
			m_SetKeys = keys;
			m_SetPayloads = payloads;
			m_SortSets[0] = nullptr;
			m_SortSets[1] = nullptr;
		}
		if (!m_SortSets[direction])
		{
			// Direction 0 reads the caller's buffers and writes the scratch; 1 the other way.
			nvrhi::IBuffer* sourceKeys = direction == 0 ? keys : m_ScratchKeys.Get();
			nvrhi::IBuffer* destinationKeys = direction == 0 ? m_ScratchKeys.Get() : keys;
			nvrhi::IBuffer* sourcePayloads = direction == 0 ? payloads : m_ScratchPayloads.Get();
			nvrhi::IBuffer* destinationPayloads = direction == 0 ? m_ScratchPayloads.Get() : payloads;
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::StructuredBuffer_UAV(0, sourceKeys),
				nvrhi::BindingSetItem::StructuredBuffer_UAV(1, destinationKeys),
				nvrhi::BindingSetItem::StructuredBuffer_UAV(2, sourcePayloads),
				nvrhi::BindingSetItem::StructuredBuffer_UAV(3, destinationPayloads),
				nvrhi::BindingSetItem::StructuredBuffer_UAV(4, m_SumTable),
				nvrhi::BindingSetItem::StructuredBuffer_UAV(5, m_ReduceTable),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(0, m_Constants),
				nvrhi::BindingSetItem::PushConstants(1, sizeof(SortParameters))
			};
			m_SortSets[direction] = m_Device->createBindingSet(desc, m_Pipelines.SortLayout);
		}
		return m_SortSets[direction];
	}

	bool ParticleSort::Record(nvrhi::ICommandList* commandList, nvrhi::IBuffer* keys, nvrhi::IBuffer* payloads, uint32_t capacity, nvrhi::IBuffer* countSource,
		uint32_t countIndex)
	{
		if (!m_Valid || !keys || !payloads || !countSource || capacity == 0 || !EnsureScratch(capacity))
			return false;
		if (countSource != m_SetupSource || !m_SetupSet)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_Constants),
				nvrhi::BindingSetItem::StructuredBuffer_UAV(1, m_Arguments),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(0, countSource),
				nvrhi::BindingSetItem::PushConstants(1, sizeof(SortParameters))
			};
			m_SetupSet = m_Device->createBindingSet(desc, m_Pipelines.SetupLayout);
			m_SetupSource = countSource;
		}
		nvrhi::BindingSetHandle sets[2] = { GetSortSet(0, keys, payloads), GetSortSet(1, keys, payloads) };
		if (!m_SetupSet || !sets[0] || !sets[1])
			return false;

		SortParameters parameters;
		parameters.MaxThreadGroups = c_MaxThreadGroups;
		parameters.CountIndex = countIndex;
		parameters.MaxKeys = capacity;
		nvrhi::ComputeState setup;
		setup.pipeline = m_Pipelines.Setup;
		setup.bindings = { m_SetupSet };
		commandList->setComputeState(setup);
		commandList->setPushConstants(&parameters, sizeof(parameters));
		commandList->dispatch(1);

		// The passes read the constants and the indirect arguments the setup wrote.
		commandList->setBufferState(m_Constants, nvrhi::ResourceStates::ShaderResource);
		commandList->setBufferState(m_Arguments, nvrhi::ResourceStates::IndirectArgument);
		commandList->commitBarriers();
		auto barrier = [&]()
		{
			// Every pass reads what the one before wrote through the same binding set: NVRHI places no barrier there.
			for (nvrhi::IBuffer* buffer : { keys, payloads, m_ScratchKeys.Get(), m_ScratchPayloads.Get(), m_SumTable.Get(), m_ReduceTable.Get() })
				commandList->setBufferState(buffer, nvrhi::ResourceStates::UnorderedAccess);
			commandList->commitBarriers();
		};
		auto run = [&](nvrhi::IComputePipeline* pipeline, nvrhi::IBindingSet* set, uint32_t argumentsOffset, bool indirect)
		{
			nvrhi::ComputeState state;
			state.pipeline = pipeline;
			state.bindings = { set };
			state.indirectParams = m_Arguments;
			commandList->setComputeState(state);
			commandList->setPushConstants(&parameters, sizeof(parameters));
			if (indirect)
				commandList->dispatchIndirect(argumentsOffset);
			else
				commandList->dispatch(1);
			barrier();
		};
		barrier();
		for (uint32_t pass = 0; pass < c_Passes; pass++)
		{
			parameters.Shift = pass * 4;
			nvrhi::IBindingSet* set = sets[pass % 2];
			run(m_Pipelines.Count, set, 0, true);
			run(m_Pipelines.Reduce, set, c_ReduceArgumentsOffset, true);
			run(m_Pipelines.Scan, set, 0, false);
			run(m_Pipelines.ScanAdd, set, c_ReduceArgumentsOffset, true);
			run(m_Pipelines.Scatter, set, 0, true);
		}
		// The constants are written again by the next setup.
		commandList->setBufferState(m_Constants, nvrhi::ResourceStates::UnorderedAccess);
		commandList->setBufferState(m_Arguments, nvrhi::ResourceStates::UnorderedAccess);
		commandList->commitBarriers();
		return true;
	}

}
