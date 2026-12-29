// Derived from FidelityFX Parallel Sort (MIT, 0c539948): ffx-parallelsort/FFX_ParallelSort.h
#pragma once

#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <string>

namespace Strata
{

	class PipelineRequests;

	// A stable GPU radix sort of 32-bit keys with 32-bit payloads (VFX/Sort.comp, ported from FidelityFX Parallel Sort):
	// ascending keys, equal keys in their input order, the key count read on the GPU from a buffer another pass wrote, so no
	// count comes back to the CPU. Eight passes of four bits; the result lands back in the keys and payloads buffers it was
	// given. Its scratch (the ping-pong copies, the histograms) is sized for a key capacity and made again when a larger one is
	// asked. Main thread, one command list at a time.
	class ParticleSort
	{
	public:
		// The most work groups Count and Scatter run (FidelityFX's sample's value): more keys per group past it.
		static constexpr uint32_t c_MaxThreadGroups = 800;
		static constexpr uint32_t c_BlockSize = 512; // Keys a group handles per block (4 per thread, 128 threads)

		ParticleSort(nvrhi::IDevice* device, std::string debugName);
		~ParticleSort();

		ParticleSort(const ParticleSort&) = delete;
		ParticleSort& operator=(const ParticleSort&) = delete;

		// Asks for the sort's pipelines, for a scene that will need them.
		static void AddPipelines(PipelineRequests& pipelines);

		// Whether the shaders and pipelines exist (false: logged when made, Record does nothing).
		bool IsValid() const { return m_Valid; }

		// Sorts the first count keys of `keys` with their `payloads` (structured buffers of uint32_t, UAV-capable, `capacity`
		// elements each), count being the uint32_t at element `countIndex` of `countSource` (clamped to capacity). False when
		// the scratch cannot be made (nothing recorded).
		bool Record(nvrhi::ICommandList* commandList, nvrhi::IBuffer* keys, nvrhi::IBuffer* payloads, uint32_t capacity, nvrhi::IBuffer* countSource,
			uint32_t countIndex);

		// GPU memory of the scratch, bytes.
		uint64_t GetScratchBytes() const;

	private:
		struct Pipelines
		{
			nvrhi::BindingLayoutHandle SetupLayout;
			nvrhi::BindingLayoutHandle SortLayout;
			nvrhi::ComputePipelineHandle Setup;
			nvrhi::ComputePipelineHandle Count;
			nvrhi::ComputePipelineHandle Reduce;
			nvrhi::ComputePipelineHandle Scan;
			nvrhi::ComputePipelineHandle ScanAdd;
			nvrhi::ComputePipelineHandle Scatter;
		};
		// Makes the layouts and asks for every pass; false where a layout or a shader is missing.
		static bool Add(PipelineRequests& requests, Pipelines& outPipelines);
		bool EnsureScratch(uint32_t capacity);
		nvrhi::BindingSetHandle GetSortSet(uint32_t direction, nvrhi::IBuffer* keys, nvrhi::IBuffer* payloads);

	private:
		nvrhi::IDevice* m_Device = nullptr;
		std::string m_DebugName;
		bool m_Valid = false;

		Pipelines m_Pipelines;

		uint32_t m_Capacity = 0;
		nvrhi::BufferHandle m_Constants;      // One SortConstants
		nvrhi::BufferHandle m_Arguments;      // The indirect dispatches: Count and Scatter, then Reduce and ScanAdd
		nvrhi::BufferHandle m_ScratchKeys;
		nvrhi::BufferHandle m_ScratchPayloads;
		nvrhi::BufferHandle m_SumTable;
		nvrhi::BufferHandle m_ReduceTable;

		// Binding sets of the given buffers (made again when they change): setup, and both directions of the passes.
		nvrhi::IBuffer* m_SetupSource = nullptr;
		nvrhi::BindingSetHandle m_SetupSet;
		nvrhi::IBuffer* m_SetKeys = nullptr;
		nvrhi::IBuffer* m_SetPayloads = nullptr;
		nvrhi::BindingSetHandle m_SortSets[2];
	};

}
