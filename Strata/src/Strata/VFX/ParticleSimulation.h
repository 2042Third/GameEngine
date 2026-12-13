#pragma once

#include "Strata/VFX/ParticleSceneGPU.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <vector>

namespace Strata
{

	class ParticleWorld;
	struct ParticleStepRecord;

	// The GPU simulation's steps, planned on the CPU from a world's step records: what each kernel of a step runs over, in
	// the packed buffers of one frame. Every number that decides where a particle goes (slots, spawn indices, the order
	// of sub-emitter events) is fixed here or by a prefix sum of the plan's elements, never by the order threads run in,
	// so any grouping of steps into frames simulates the same particles (Docs/DeveloperGuide.md, "VFX").
	namespace ParticleSimulation
	{

		// Work items are run 64 to a group (one group per item, ScanBlock elements per scan group).
		constexpr uint32_t c_GroupSize = 64;
		constexpr uint32_t c_ScanBlock = 1024;
		// Groups per row of a dispatch; more go along Y (Include/ParticleSimulation.slang's c_ParticleGroupsPerRow).
		constexpr uint32_t c_GroupsPerRow = 32768;
		// Event items pack the parent emitter's index below its sub-emitter entry (c_MaxSubEmitters fits the two bits).
		constexpr uint32_t c_EventEntryShift = 30;
		constexpr uint32_t c_EventParentMask = (1u << c_EventEntryShift) - 1u;
		static_assert(ParticleGPU::c_MaxSubEmitters <= (1u << (32 - c_EventEntryShift)));

		// The push constants of every kernel (Include/ParticleSimulation.slang's SimulationConstants).
		struct SimulationConstants
		{
			uint32_t WorkOffset = 0;
			uint32_t WorkCount = 0;
			uint32_t ScanOffset = 0;
			uint32_t SumOffset = 0;
			glm::vec3 Gravity = glm::vec3(0.0f);
			uint32_t ScanCount = 0;
		};
		static_assert(sizeof(SimulationConstants) == 32);

		// A range of the plan's work items.
		struct WorkRange
		{
			uint32_t Offset = 0;
			uint32_t Count = 0;
		};

		// One pass of sub-emitter events: the sources (parent emitter entries) of the step at one depth of their sub-emitter
		// graphs, deepest first. Items are (parent | entry << c_EventEntryShift, first slot, first element, child entry's item); children
		// (child emitter, first element, end element, instance entry).
		struct EventPass
		{
			WorkRange Items;
			WorkRange Children;
			uint32_t Elements = 0; // One per slot of each source; the scan's total goes after them
		};

		struct StepPlan
		{
			uint64_t Step = 0;
			glm::vec3 Gravity = glm::vec3(0.0f);
			WorkRange Clears;  // (first slot, slots up to 64)
			WorkRange Updates; // (emitter, instance entry, first slot within its range)
			std::vector<EventPass> Events;
			WorkRange Spawns;  // (spawn record, first spawn, instance entry, first spawn written)
		};

		// The steps a frame simulates, with their data packed for one upload each.
		struct FramePlan
		{
			std::vector<StepPlan> Steps;
			std::vector<ParticleGPU::GPUInstance> Instances; // Every step's records' instances; ParameterBase into Parameters
			std::vector<glm::vec4> Parameters;
			std::vector<glm::uvec2> PrimitiveRanges;          // Per entry of Instances, into Primitives
			std::vector<ParticleGPU::GPUCollisionPrimitive> Primitives;
			std::vector<ParticleGPU::GPUSpawnRecord> Spawns;
			std::vector<glm::uvec4> Work;
			uint32_t ScanElements = 0; // The scan buffer the largest event pass needs (its levels included)
			uint64_t LastStep = 0;     // The step the particles are at afterwards
			// Steps that were not simulated because their records left the world's ring before this frame: the first planned
			// step ages its instances by them too (an approximation; their spawns are lost).
			uint64_t MissedSteps = 0;
		};

		// Each emitter's depth in its effect's sub-emitter graph (0: emitters nothing spawns; a child is deeper than every
		// parent), for the event passes' order. Entries without an emitter get 0.
		std::vector<uint32_t> ComputeEmitterDepths(const std::vector<ParticleGPU::GPUEmitter>& emitters, const std::vector<ParticleGPU::GPUEmitterParams>& params);

		// The steps of `world` after `simulatedStep` that it still records, planned. Empty Steps when it recorded none.
		FramePlan PlanFrame(const ParticleWorld& world, uint64_t simulatedStep, const std::vector<uint32_t>& depths);

		// The scan buffer an exclusive scan of `elements` needs: the elements and every level of block sums.
		uint32_t GetScanBufferSize(uint32_t elements);
		// Groups (x, y) for `groups` groups.
		glm::uvec2 GetDispatchSize(uint32_t groups);

		// The kernels and their binding layout, made from the engine's shader library.
		class Kernels
		{
		public:
			explicit Kernels(nvrhi::IDevice* device);

			bool IsValid() const { return m_Valid; }
			nvrhi::IBindingLayout* GetLayout() const { return m_Layout; }

			nvrhi::IComputePipeline* GetClear() const { return m_Clear; }
			nvrhi::IComputePipeline* GetUpdate() const { return m_Update; }
			nvrhi::IComputePipeline* GetSpawn() const { return m_Spawn; }
			nvrhi::IComputePipeline* GetEventsCount() const { return m_EventsCount; }
			nvrhi::IComputePipeline* GetEventsSpawn() const { return m_EventsSpawn; }
			nvrhi::IComputePipeline* GetEventsAdvance() const { return m_EventsAdvance; }
			nvrhi::IComputePipeline* GetScanBlock() const { return m_ScanBlock; }
			nvrhi::IComputePipeline* GetScanAdd() const { return m_ScanAdd; }

		private:
			nvrhi::BindingLayoutHandle m_Layout;
			nvrhi::ComputePipelineHandle m_Clear;
			nvrhi::ComputePipelineHandle m_Update;
			nvrhi::ComputePipelineHandle m_Spawn;
			nvrhi::ComputePipelineHandle m_EventsCount;
			nvrhi::ComputePipelineHandle m_EventsSpawn;
			nvrhi::ComputePipelineHandle m_EventsAdvance;
			nvrhi::ComputePipelineHandle m_ScanBlock;
			nvrhi::ComputePipelineHandle m_ScanAdd;
			bool m_Valid = false;
		};

	}

}
