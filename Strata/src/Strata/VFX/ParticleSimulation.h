#pragma once

#include "Strata/VFX/ParticleSceneGPU.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <vector>

namespace Strata
{

	class ParticleWorld;
	class PipelineRequests;
	struct ParticleStepRecord;

	// The GPU simulation's steps, planned on the CPU from a world's step records: what each kernel of a step runs over, in
	// the packed buffers of one frame. Every number that decides where a particle goes (slots, spawn indices, the order
	// of sub-emitter events) is fixed here or by a prefix sum of the plan's elements, never by the order threads run in,
	// and every step runs with the emitter table it had, so any grouping of steps into frames simulates the same particles
	// (Docs/DeveloperGuide.md, "VFX").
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
		// The most steps a catch-up ages particles by at once (about a minute and a half at 60 steps a second): what is
		// older is long dead in any effect worth keeping on screen.
		constexpr uint64_t c_MaxMissedSteps = 5000;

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

		// A range of one of the plan's lists.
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
			// Emitter table entries written before the step's work, in order: runs (first entry, count) of WriteRuns whose
			// values follow one another in WrittenEmitters from WrittenOffset on. The sub-emitter counters of written entries
			// start again from zero (the entry may hold another emitter now).
			WorkRange Writes;
			uint32_t WrittenOffset = 0;
			WorkRange Clears;  // (first slot, slots up to 64)
			WorkRange Updates; // (emitter, instance entry, first slot within its range)
			WorkRange Events;  // Passes in FramePlan::Events
			WorkRange Spawns;  // (spawn record, first spawn, instance entry, first spawn written)
		};

		// The steps a frame simulates, with their data packed for one upload each.
		struct FramePlan
		{
			std::vector<StepPlan> Steps;
			std::vector<EventPass> Events;
			std::vector<ParticleGPU::GPUInstance> Instances;   // Every step's records' instances; ParameterBase into Parameters
			std::vector<glm::vec4> Parameters;
			std::vector<ParticleGPU::GPUInstanceStep> InstanceSteps; // Per entry of Instances; primitives into Primitives
			std::vector<ParticleGPU::GPUCollisionPrimitive> Primitives;
			std::vector<ParticleGPU::GPUSpawnRecord> Spawns;
			std::vector<glm::uvec4> Work;
			std::vector<glm::uvec2> WriteRuns;
			std::vector<ParticleGPU::GPUEmitter> WrittenEmitters;
			uint32_t ScanElements = 0; // The scan buffer the largest event pass needs (its levels included)
			uint64_t LastStep = 0;     // The step the particles are at afterwards
			// Steps that were not simulated because their records left the world's ring before this frame: one step first
			// clears what they cleared and ages the first record's instances by them (an approximation; their spawns are lost).
			uint64_t MissedSteps = 0;

			// Empties every list, keeping their memory.
			void Clear();
		};

		// Each emitter's depth in its effect's sub-emitter graph (0: emitters nothing spawns; a child is deeper than every
		// parent), for the event passes' order. Entries without an emitter get 0.
		std::vector<uint32_t> ComputeEmitterDepths(const std::vector<ParticleGPU::GPUEmitter>& emitters, const std::vector<ParticleGPU::GPUEmitterParams>& params);

		// Plans a GPU state's frames (ParticleSceneGPU has one). It keeps the emitter table as the GPU holds it, and per
		// frame rebuilds the table as of each step to simulate from the world's newest table and the records' logs of what
		// they overwrote (ParticleStepRecord::EmitterWrites), so every step runs with the emitters it had even when instances
		// came and went between steps of one frame. Its lists keep their memory: a warm frame allocates nothing.
		class Planner
		{
		public:
			// The steps `world` recorded after `simulatedStep`, planned (empty Steps when it recorded none). `lastInstances`
			// are the GPU's instances by slot as of the steps simulated before (the catch-up follows their origins). Valid
			// until the next Plan or Reset.
			const FramePlan& Plan(const ParticleWorld& world, uint64_t simulatedStep, const std::vector<ParticleGPU::GPUInstance>& lastInstances);
			const FramePlan& GetPlan() const { return m_Plan; }
			// The emitter table as of the latest planned step: what the GPU's table holds once the plan's writes are made.
			const std::vector<ParticleGPU::GPUEmitter>& GetEmitters() const { return m_Table; }
			// Starts again from an empty table (a new GPU state): the next plan writes every entry that is not empty.
			void Reset();

		private:
			struct Source
			{
				uint32_t Child = 0;
				uint32_t Parent = 0;
				uint32_t Entry = 0;
			};
			struct Write
			{
				uint32_t Index = 0;
				ParticleGPU::GPUEmitter Value;
			};

			const ParticleGPU::GPUEmitter& ValueOf(uint32_t index, const std::vector<ParticleGPU::GPUEmitter>& newest) const;
			void Undo(uint32_t index, const ParticleGPU::GPUEmitter& before);
			void AddWrites(StepPlan& step, std::vector<Write>& writes);
			void RebuildEmitterLists(const std::vector<ParticleGPU::GPUEmitterParams>& params);
			void PackInstances(const ParticleStepRecord& record, float secondsScale, const std::vector<ParticleGPU::GPUInstance>* catchUpFrom);
			void ForgetInstances(const ParticleStepRecord& record);
			uint32_t FindEntry(uint32_t slot) const;
			void PlanClears(StepPlan& step, const ParticleStepRecord& record);
			void PlanEvictedClears(StepPlan& step, const ParticleWorld& world, uint64_t simulatedStep);
			void PlanUpdates(StepPlan& step);
			void PlanEvents(StepPlan& step, const std::vector<ParticleGPU::GPUEmitterParams>& params);
			void PlanSpawns(StepPlan& step, const ParticleStepRecord& record);

			FramePlan m_Plan;
			std::vector<ParticleGPU::GPUEmitter> m_Table;
			// What the table's lists derive from it: usable entries, sub-emitter sources (deepest first) and depths.
			std::vector<uint32_t> m_Usable;
			std::vector<uint32_t> m_Sources;
			std::vector<uint32_t> m_Depths;
			bool m_ListsValid = false;
			size_t m_ParamCount = 0;
			// The GPU's table is not known (a new state, or a frame that failed after planning): the next plan writes it whole.
			bool m_WriteAll = true;
			// The table as of a step, rebuilt from the newest per frame: values of entries stamped with m_Stamp.
			std::vector<ParticleGPU::GPUEmitter> m_Values;
			std::vector<uint32_t> m_ValueStamps;
			uint32_t m_Stamp = 0;
			std::vector<const ParticleStepRecord*> m_Records;
			std::vector<Write> m_StartWrites;
			std::vector<Write> m_RecordWrites;
			std::vector<WorkRange> m_RecordWriteRanges;
			std::vector<Write> m_StepWrites;
			std::vector<uint32_t> m_SlotToEntry;
			std::vector<Source> m_PassSources;
			std::vector<uint32_t> m_PassBases;
			std::vector<uint32_t> m_PassChildItems;
			std::vector<uint64_t> m_SpawnTotals; // Per emitter entry, zero between steps
			std::vector<uint64_t> m_SpawnsBefore;
		};

		// The scan buffer an exclusive scan of `elements` needs: the elements and every level of block sums.
		uint32_t GetScanBufferSize(uint32_t elements);
		// Groups (x, y) for `groups` groups.
		glm::uvec2 GetDispatchSize(uint32_t groups);

		// The kernels and their binding layout, made from the engine's shader library.
		class Kernels
		{
		public:
			Kernels();

			// Asks for the kernels' pipelines, for a scene that will need them.
			static void AddPipelines(PipelineRequests& pipelines);

			bool IsValid() const { return m_Valid; }
			nvrhi::IBindingLayout* GetLayout() const { return m_Pipelines.Layout; }

			nvrhi::IComputePipeline* GetClear() const { return m_Pipelines.Clear; }
			nvrhi::IComputePipeline* GetUpdate() const { return m_Pipelines.Update; }
			nvrhi::IComputePipeline* GetSpawn() const { return m_Pipelines.Spawn; }
			nvrhi::IComputePipeline* GetEventsCount() const { return m_Pipelines.EventsCount; }
			nvrhi::IComputePipeline* GetEventsSpawn() const { return m_Pipelines.EventsSpawn; }
			nvrhi::IComputePipeline* GetEventsAdvance() const { return m_Pipelines.EventsAdvance; }
			nvrhi::IComputePipeline* GetScanBlock() const { return m_Pipelines.ScanBlock; }
			nvrhi::IComputePipeline* GetScanAdd() const { return m_Pipelines.ScanAdd; }

		private:
			struct Pipelines
			{
				nvrhi::BindingLayoutHandle Layout;
				nvrhi::ComputePipelineHandle Clear;
				nvrhi::ComputePipelineHandle Update;
				nvrhi::ComputePipelineHandle Spawn;
				nvrhi::ComputePipelineHandle EventsCount;
				nvrhi::ComputePipelineHandle EventsSpawn;
				nvrhi::ComputePipelineHandle EventsAdvance;
				nvrhi::ComputePipelineHandle ScanBlock;
				nvrhi::ComputePipelineHandle ScanAdd;
			};
			// Makes the layout and asks for every kernel; false where the layout or a shader is missing.
			static bool Add(PipelineRequests& requests, Pipelines& outPipelines);

			Pipelines m_Pipelines;
			bool m_Valid = false;
		};

	}

}
