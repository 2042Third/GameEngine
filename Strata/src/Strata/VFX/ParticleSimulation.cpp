#include "stpch.h"
#include "Strata/VFX/ParticleSimulation.h"

#include "Strata/Core/Log.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/ShaderLibrary.h"
#include "Strata/VFX/ParticleWorld.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <tuple>

namespace Strata::ParticleSimulation
{

	using namespace ParticleGPU;

	namespace
	{

		constexpr uint32_t c_NoEntry = std::numeric_limits<uint32_t>::max();

		bool IsUsable(const GPUEmitter& emitter, size_t paramCount)
		{
			return (emitter.Flags & c_EmitterActive) != 0 && emitter.Capacity > 0 && emitter.Params < paramCount;
		}

		bool IsSame(const GPUEmitter& a, const GPUEmitter& b)
		{
			return std::memcmp(&a, &b, sizeof(GPUEmitter)) == 0;
		}

		// Appends chunks of 64 of `count` to the plan's work: make(first) gives each item.
		template<typename MakeItem>
		void AddChunks(std::vector<glm::uvec4>& work, uint32_t first, uint32_t count, MakeItem make)
		{
			for (uint64_t chunk = first; chunk < count; chunk += c_GroupSize)
				work.push_back(make(static_cast<uint32_t>(chunk)));
		}

	}

	void FramePlan::Clear()
	{
		Steps.clear();
		Events.clear();
		Instances.clear();
		Parameters.clear();
		InstanceSteps.clear();
		Primitives.clear();
		Spawns.clear();
		Work.clear();
		WriteRuns.clear();
		WrittenEmitters.clear();
		ScanElements = 0;
		LastStep = 0;
		MissedSteps = 0;
	}

	std::vector<uint32_t> ComputeEmitterDepths(const std::vector<GPUEmitter>& emitters, const std::vector<GPUEmitterParams>& params)
	{
		std::vector<uint32_t> depths(emitters.size(), 0);
		// Longest paths by relaxation: an effect's graph has at most c_MaxEmitters emitters, so as many rounds settle it
		// (assets reject cycles; a damaged table stops there too).
		for (uint32_t round = 0; round < c_MaxEmitters; round++)
		{
			bool changed = false;
			for (uint32_t index = 0; index < emitters.size(); index++)
			{
				const GPUEmitter& emitter = emitters[index];
				if (!IsUsable(emitter, params.size()) || (params[emitter.Params].ModuleFlags & c_ModuleSubEmitters) == 0)
					continue;
				const GPUSubEmitters& subs = params[emitter.Params].SubEmitters;
				for (uint32_t sub = 0; sub < std::min(subs.Count, c_MaxSubEmitters); sub++)
				{
					const uint64_t child = uint64_t(emitter.FirstChild) + subs.Entries[sub].Emitter;
					if (child < emitters.size() && child != index && depths[child] < depths[index] + 1 && depths[index] + 1 < c_MaxEmitters)
					{
						depths[child] = depths[index] + 1;
						changed = true;
					}
				}
			}
			if (!changed)
				break;
		}
		return depths;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Planner
	////////////////////////////////////////////////////////////////////////////////

	void Planner::Reset()
	{
		m_Table.clear();
		m_ListsValid = false;
		m_WriteAll = true;
		m_Plan.Clear();
	}

	const GPUEmitter& Planner::ValueOf(uint32_t index, const std::vector<GPUEmitter>& newest) const
	{
		return m_ValueStamps[index] == m_Stamp ? m_Values[index] : newest[index];
	}

	void Planner::Undo(uint32_t index, const GPUEmitter& before)
	{
		m_Values[index] = before;
		m_ValueStamps[index] = m_Stamp;
	}

	void Planner::AddWrites(StepPlan& step, std::vector<Write>& writes)
	{
		if (writes.empty())
			return;
		// Runs of consecutive entries: one upload each. An entry listed twice (the start's writes, then the record's) takes
		// the later value.
		std::stable_sort(writes.begin(), writes.end(), [](const Write& a, const Write& b) { return a.Index < b.Index; });
		step.Writes.Offset = static_cast<uint32_t>(m_Plan.WriteRuns.size());
		step.WrittenOffset = static_cast<uint32_t>(m_Plan.WrittenEmitters.size());
		for (size_t index = 0; index < writes.size(); index++)
		{
			const Write& write = writes[index];
			if (index + 1 < writes.size() && writes[index + 1].Index == write.Index)
				continue;
			if (m_Plan.WriteRuns.size() > step.Writes.Offset && m_Plan.WriteRuns.back().x + m_Plan.WriteRuns.back().y == write.Index)
				m_Plan.WriteRuns.back().y++;
			else
				m_Plan.WriteRuns.push_back(glm::uvec2(write.Index, 1u));
			m_Plan.WrittenEmitters.push_back(write.Value);
			m_Table[write.Index] = write.Value;
		}
		step.Writes.Count = static_cast<uint32_t>(m_Plan.WriteRuns.size()) - step.Writes.Offset;
		m_ListsValid = false;
	}

	void Planner::RebuildEmitterLists(const std::vector<GPUEmitterParams>& params)
	{
		m_Usable.clear();
		m_Sources.clear();
		m_Depths.assign(m_Table.size(), 0u);
		for (uint32_t index = 0; index < m_Table.size(); index++)
		{
			const GPUEmitter& emitter = m_Table[index];
			if (!IsUsable(emitter, params.size()))
				continue;
			m_Usable.push_back(index);
			if ((params[emitter.Params].ModuleFlags & c_ModuleSubEmitters) != 0)
				m_Sources.push_back(index);
		}
		// Depths by relaxation over the sources only (ComputeEmitterDepths' rule).
		for (uint32_t round = 0; round < c_MaxEmitters; round++)
		{
			bool changed = false;
			for (uint32_t index : m_Sources)
			{
				const GPUEmitter& emitter = m_Table[index];
				const GPUSubEmitters& subs = params[emitter.Params].SubEmitters;
				for (uint32_t sub = 0; sub < std::min(subs.Count, c_MaxSubEmitters); sub++)
				{
					const uint64_t child = uint64_t(emitter.FirstChild) + subs.Entries[sub].Emitter;
					if (child < m_Table.size() && child != index && m_Depths[child] < m_Depths[index] + 1 && m_Depths[index] + 1 < c_MaxEmitters)
					{
						m_Depths[child] = m_Depths[index] + 1;
						changed = true;
					}
				}
			}
			if (!changed)
				break;
		}
		// Deepest first: a pass never reads a slot another pass of its step writes.
		std::sort(m_Sources.begin(), m_Sources.end(), [this](uint32_t a, uint32_t b)
			{ return m_Depths[a] != m_Depths[b] ? m_Depths[a] > m_Depths[b] : a < b; });
		m_ParamCount = params.size();
		m_ListsValid = true;
	}

	void Planner::PackInstances(const ParticleStepRecord& record, float secondsScale, const std::vector<GPUInstance>* catchUpFrom)
	{
		const uint32_t primitiveBase = static_cast<uint32_t>(m_Plan.Primitives.size());
		for (size_t index = 0; index < record.Instances.size(); index++)
		{
			const uint32_t entry = static_cast<uint32_t>(m_Plan.Instances.size());
			GPUInstance instance = record.Instances[index];
			instance.ParameterBase = entry * c_MaxParameters;
			instance.StepSeconds *= secondsScale;
			if (catchUpFrom)
			{
				// World space particles are relative to the origin the GPU last simulated them with: one shift brings them to
				// the origin of the step before this record's, whatever the effect did in the steps that were missed.
				const glm::vec3 before = instance.Origin - instance.OriginShift;
				instance.OriginShift = instance.Index < catchUpFrom->size() ? before - (*catchUpFrom)[instance.Index].Origin : glm::vec3(0.0f);
			}
			m_Plan.Instances.push_back(instance);
			const size_t source = index * c_MaxParameters;
			if (source + c_MaxParameters <= record.Parameters.size())
				m_Plan.Parameters.insert(m_Plan.Parameters.end(), record.Parameters.begin() + source, record.Parameters.begin() + source + c_MaxParameters);
			else
				m_Plan.Parameters.insert(m_Plan.Parameters.end(), c_MaxParameters, glm::vec4(1.0f));
			GPUInstanceStep step = index < record.InstanceSteps.size() ? record.InstanceSteps[index] : GPUInstanceStep {};
			if (uint64_t(step.FirstPrimitive) + step.PrimitiveCount <= record.Primitives.size())
				step.FirstPrimitive += primitiveBase;
			else
			{
				step.FirstPrimitive = 0;
				step.PrimitiveCount = 0;
			}
			m_Plan.InstanceSteps.push_back(step);
			if (instance.Index >= m_SlotToEntry.size())
				m_SlotToEntry.resize(size_t(instance.Index) + 1, c_NoEntry);
			m_SlotToEntry[instance.Index] = entry;
		}
		m_Plan.Primitives.insert(m_Plan.Primitives.end(), record.Primitives.begin(), record.Primitives.end());
	}

	void Planner::ForgetInstances(const ParticleStepRecord& record)
	{
		for (const GPUInstance& instance : record.Instances)
			m_SlotToEntry[instance.Index] = c_NoEntry;
	}

	uint32_t Planner::FindEntry(uint32_t slot) const
	{
		return slot < m_SlotToEntry.size() ? m_SlotToEntry[slot] : c_NoEntry;
	}

	void Planner::PlanClears(StepPlan& step, const ParticleStepRecord& record)
	{
		step.Clears.Offset = static_cast<uint32_t>(m_Plan.Work.size());
		for (const glm::uvec2& range : record.ClearedRanges)
		{
			AddChunks(m_Plan.Work, 0, range.y, [&](uint32_t first)
				{ return glm::uvec4(range.x + first, std::min(c_GroupSize, range.y - first), 0u, 0u); });
		}
		step.Clears.Count = static_cast<uint32_t>(m_Plan.Work.size()) - step.Clears.Offset;
	}

	void Planner::PlanEvictedClears(StepPlan& step, const ParticleWorld& world, uint64_t simulatedStep)
	{
		static_assert(c_PoolAlignment == c_GroupSize, "a cleared block of the pool is one work item");
		step.Clears.Offset = static_cast<uint32_t>(m_Plan.Work.size());
		const std::vector<uint64_t>& stamps = world.GetEvictedClears();
		for (uint32_t block = 0; block < stamps.size(); block++)
		{
			if (stamps[block] > simulatedStep)
				m_Plan.Work.push_back(glm::uvec4(block * c_PoolAlignment, c_PoolAlignment, 0u, 0u));
		}
		step.Clears.Count = static_cast<uint32_t>(m_Plan.Work.size()) - step.Clears.Offset;
	}

	void Planner::PlanUpdates(StepPlan& step)
	{
		step.Updates.Offset = static_cast<uint32_t>(m_Plan.Work.size());
		for (uint32_t index : m_Usable)
		{
			const GPUEmitter& emitter = m_Table[index];
			const uint32_t entry = FindEntry(emitter.Instance);
			if (entry == c_NoEntry)
				continue;
			AddChunks(m_Plan.Work, 0, emitter.Capacity, [&](uint32_t first) { return glm::uvec4(index, entry, first, 0u); });
		}
		step.Updates.Count = static_cast<uint32_t>(m_Plan.Work.size()) - step.Updates.Offset;
	}

	void Planner::PlanEvents(StepPlan& step, const std::vector<GPUEmitterParams>& params)
	{
		step.Events.Offset = static_cast<uint32_t>(m_Plan.Events.size());
		for (size_t begin = 0; begin < m_Sources.size();)
		{
			// The sources of one depth (m_Sources holds them deepest first).
			const uint32_t depth = m_Depths[m_Sources[begin]];
			size_t end = begin;
			while (end < m_Sources.size() && m_Depths[m_Sources[end]] == depth)
				end++;
			m_PassSources.clear();
			for (size_t source = begin; source < end; source++)
			{
				const uint32_t index = m_Sources[source];
				const GPUEmitter& emitter = m_Table[index];
				const uint32_t entry = FindEntry(emitter.Instance);
				if (entry == c_NoEntry || (m_Plan.Instances[entry].Flags & c_InstancePaused) != 0)
					continue;
				const GPUEmitterParams& emitterParams = params[emitter.Params];
				const uint32_t count = std::min(emitterParams.SubEmitters.Count, c_MaxSubEmitters);
				for (uint32_t sub = 0; sub < count; sub++)
				{
					const uint64_t child = uint64_t(emitter.FirstChild) + emitterParams.SubEmitters.Entries[sub].Emitter;
					if (child >= m_Table.size() || child == index || !IsUsable(m_Table[child], params.size()) || m_Table[child].Instance != emitter.Instance)
						continue;
					m_PassSources.push_back({ static_cast<uint32_t>(child), index, sub });
				}
			}
			begin = end;
			if (m_PassSources.empty())
				continue;
			std::sort(m_PassSources.begin(), m_PassSources.end(), [](const Source& a, const Source& b)
				{ return std::tie(a.Child, a.Parent, a.Entry) < std::tie(b.Child, b.Parent, b.Entry); });

			// Children first (items refer to them), then the sources' items.
			EventPass pass;
			m_PassBases.resize(m_PassSources.size());
			m_PassChildItems.resize(m_PassSources.size());
			pass.Children.Offset = static_cast<uint32_t>(m_Plan.Work.size());
			uint64_t elements = 0;
			for (size_t index = 0; index < m_PassSources.size(); index++)
			{
				const Source& source = m_PassSources[index];
				if (index == 0 || m_PassSources[index - 1].Child != source.Child)
					m_Plan.Work.push_back(glm::uvec4(source.Child, static_cast<uint32_t>(elements), 0u, FindEntry(m_Table[source.Child].Instance)));
				m_PassChildItems[index] = static_cast<uint32_t>(m_Plan.Work.size()) - 1;
				m_PassBases[index] = static_cast<uint32_t>(elements);
				elements += m_Table[source.Parent].Capacity;
				m_Plan.Work.back().z = static_cast<uint32_t>(elements);
			}
			// Each element is a parent slot and the scan's total follows them: both must stay 32-bit indices.
			if (elements >= std::numeric_limits<uint32_t>::max() / 2)
			{
				ST_CORE_ERROR("Particles: {} sub-emitter sources in one pass are too many; their events are skipped", elements);
				m_Plan.Work.resize(pass.Children.Offset);
				continue;
			}
			pass.Children.Count = static_cast<uint32_t>(m_Plan.Work.size()) - pass.Children.Offset;
			pass.Items.Offset = static_cast<uint32_t>(m_Plan.Work.size());
			for (size_t index = 0; index < m_PassSources.size(); index++)
			{
				const Source& source = m_PassSources[index];
				AddChunks(m_Plan.Work, 0, m_Table[source.Parent].Capacity, [&](uint32_t first)
					{ return glm::uvec4(source.Parent | (source.Entry << c_EventEntryShift), first, m_PassBases[index] + first, m_PassChildItems[index]); });
			}
			pass.Items.Count = static_cast<uint32_t>(m_Plan.Work.size()) - pass.Items.Offset;
			pass.Elements = static_cast<uint32_t>(elements);
			m_Plan.ScanElements = std::max(m_Plan.ScanElements, GetScanBufferSize(pass.Elements + 1));
			m_Plan.Events.push_back(pass);
		}
		step.Events.Count = static_cast<uint32_t>(m_Plan.Events.size()) - step.Events.Offset;
	}

	void Planner::PlanSpawns(StepPlan& step, const ParticleStepRecord& record)
	{
		// The step's spawns of each emitter: when they outnumber its capacity, only the newest are written (the ring
		// keeps the newest), so no two threads write one slot.
		if (m_SpawnTotals.size() < m_Table.size())
		{
			m_SpawnTotals.resize(m_Table.size(), 0);
			m_SpawnsBefore.resize(m_Table.size(), 0);
		}
		for (const GPUSpawnRecord& spawn : record.Spawns)
		{
			if (spawn.Emitter < m_Table.size())
				m_SpawnTotals[spawn.Emitter] += spawn.Count;
		}
		step.Spawns.Offset = static_cast<uint32_t>(m_Plan.Work.size());
		for (const GPUSpawnRecord& spawn : record.Spawns)
		{
			if (spawn.Emitter >= m_Table.size() || spawn.Count == 0)
				continue;
			const GPUEmitter& emitter = m_Table[spawn.Emitter];
			const uint32_t entry = FindEntry(emitter.Instance);
			const uint64_t earlier = m_SpawnsBefore[spawn.Emitter];
			m_SpawnsBefore[spawn.Emitter] += spawn.Count;
			if (!IsUsable(emitter, m_ParamCount) || entry == c_NoEntry)
				continue;
			const uint64_t total = m_SpawnTotals[spawn.Emitter];
			const uint64_t overwritten = total > emitter.Capacity ? total - emitter.Capacity : 0;
			const uint32_t firstWritten = overwritten > earlier ? static_cast<uint32_t>(std::min<uint64_t>(overwritten - earlier, spawn.Count)) : 0u;
			if (firstWritten >= spawn.Count)
				continue;
			const uint32_t recordIndex = static_cast<uint32_t>(m_Plan.Spawns.size());
			m_Plan.Spawns.push_back(spawn);
			AddChunks(m_Plan.Work, firstWritten - firstWritten % c_GroupSize, spawn.Count,
				[&](uint32_t first) { return glm::uvec4(recordIndex, first, entry, firstWritten); });
		}
		step.Spawns.Count = static_cast<uint32_t>(m_Plan.Work.size()) - step.Spawns.Offset;
		// Only the entries this step touched go back to zero.
		for (const GPUSpawnRecord& spawn : record.Spawns)
		{
			if (spawn.Emitter < m_Table.size())
			{
				m_SpawnTotals[spawn.Emitter] = 0;
				m_SpawnsBefore[spawn.Emitter] = 0;
			}
		}
	}

	const FramePlan& Planner::Plan(const ParticleWorld& world, uint64_t simulatedStep, const std::vector<GPUInstance>& lastInstances)
	{
		ST_PROFILE_FUNCTION();
		m_Plan.Clear();
		const ParticleStepRecord* first = world.FindStepAfter(simulatedStep);
		if (!first)
			return m_Plan;
		const std::vector<GPUEmitter>& newest = world.GetEmitters();
		const std::vector<GPUEmitterParams>& params = world.GetParams();
		const uint32_t count = static_cast<uint32_t>(newest.size());
		if (m_Table.size() < count)
		{
			m_Table.resize(count);
			m_ListsValid = false;
		}
		if (m_ValueStamps.size() < count)
		{
			m_ValueStamps.resize(count, 0u);
			m_Values.resize(count);
		}
		if (++m_Stamp == 0)
		{
			std::fill(m_ValueStamps.begin(), m_ValueStamps.end(), 0u);
			m_Stamp = 1;
		}

		m_Records.clear();
		for (const ParticleStepRecord* record = first; record; record = world.FindStepAfter(record->Step))
			m_Records.push_back(record);

		// The table as of each step, from the newest back: the writes since the latest record are undone first, then each
		// record's, newest first. A record's writes take the values their entries had as of its step.
		for (const ParticleEmitterWrite& write : world.GetPendingEmitterWrites())
		{
			if (write.Index < count)
				Undo(write.Index, write.Before);
		}
		m_RecordWrites.clear();
		m_RecordWriteRanges.resize(m_Records.size());
		for (size_t index = m_Records.size(); index-- > 0;)
		{
			WorkRange& range = m_RecordWriteRanges[index];
			range.Offset = static_cast<uint32_t>(m_RecordWrites.size());
			for (const ParticleEmitterWrite& write : m_Records[index]->EmitterWrites)
			{
				if (write.Index >= count)
					continue;
				m_RecordWrites.push_back({ write.Index, ValueOf(write.Index, newest) });
				Undo(write.Index, write.Before);
			}
			range.Count = static_cast<uint32_t>(m_RecordWrites.size()) - range.Offset;
		}

		// What the GPU's table lacks before the first step. Records it never saw that left the ring took their logs with
		// them (and a new state holds nothing yet): then every entry that differs is written. Otherwise its table is the
		// one before the first record's writes already.
		m_StartWrites.clear();
		if (m_WriteAll || simulatedStep == 0 || world.GetEvictedThrough() > simulatedStep)
		{
			for (uint32_t index = 0; index < count; index++)
			{
				const GPUEmitter& value = ValueOf(index, newest);
				if (m_WriteAll || !IsSame(m_Table[index], value))
					m_StartWrites.push_back({ index, value });
			}
			m_WriteAll = false;
		}

		// Steps whose records left the ring: one step of their length clears what they cleared and catches the first
		// step's instances up.
		if (simulatedStep != 0)
		{
			const uint64_t lastMissed = std::min(world.GetEvictedThrough(), first->Step - 1);
			if (lastMissed > simulatedStep)
				m_Plan.MissedSteps = lastMissed - simulatedStep;
		}
		if (m_Plan.MissedSteps > 0)
		{
			StepPlan catchUp;
			catchUp.Step = first->Step - 1;
			catchUp.Gravity = first->Gravity;
			AddWrites(catchUp, m_StartWrites);
			if (!m_ListsValid || m_ParamCount != params.size())
				RebuildEmitterLists(params);
			PlanEvictedClears(catchUp, world, simulatedStep);
			PackInstances(*first, static_cast<float>(std::min(m_Plan.MissedSteps, c_MaxMissedSteps)), &lastInstances);
			PlanUpdates(catchUp);
			catchUp.Events.Offset = static_cast<uint32_t>(m_Plan.Events.size());
			catchUp.Spawns.Offset = static_cast<uint32_t>(m_Plan.Work.size());
			ForgetInstances(*first);
			m_Plan.Steps.push_back(catchUp);
		}

		for (size_t index = 0; index < m_Records.size(); index++)
		{
			const ParticleStepRecord& record = *m_Records[index];
			StepPlan step;
			step.Step = record.Step;
			step.Gravity = record.Gravity;
			m_StepWrites.clear();
			if (index == 0 && m_Plan.MissedSteps == 0)
				m_StepWrites.assign(m_StartWrites.begin(), m_StartWrites.end());
			const WorkRange range = m_RecordWriteRanges[index];
			m_StepWrites.insert(m_StepWrites.end(), m_RecordWrites.begin() + range.Offset, m_RecordWrites.begin() + range.Offset + range.Count);
			AddWrites(step, m_StepWrites);
			if (!m_ListsValid || m_ParamCount != params.size())
				RebuildEmitterLists(params);
			PackInstances(record, 1.0f, nullptr);
			PlanClears(step, record);
			PlanUpdates(step);
			PlanEvents(step, params);
			PlanSpawns(step, record);
			ForgetInstances(record);
			m_Plan.LastStep = record.Step;
			m_Plan.Steps.push_back(step);
		}
		return m_Plan;
	}

	uint32_t GetScanBufferSize(uint32_t elements)
	{
		uint64_t total = elements;
		uint64_t level = elements;
		do
		{
			level = (level + c_ScanBlock - 1) / c_ScanBlock;
			total += level;
		} while (level > 1);
		return static_cast<uint32_t>(std::min<uint64_t>(total, std::numeric_limits<uint32_t>::max()));
	}

	glm::uvec2 GetDispatchSize(uint32_t groups)
	{
		if (groups <= c_GroupsPerRow)
			return glm::uvec2(groups, groups > 0 ? 1u : 0u);
		return glm::uvec2(c_GroupsPerRow, (groups + c_GroupsPerRow - 1) / c_GroupsPerRow);
	}

	bool Kernels::Add(PipelineRequests& requests, Pipelines& outPipelines)
	{
		nvrhi::BindingLayoutDesc layout;
		layout.visibility = nvrhi::ShaderType::Compute;
		for (uint32_t slot = 0; slot <= 9; slot++)
			layout.bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(slot));
		for (uint32_t slot = 0; slot <= 2; slot++)
			layout.bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(slot));
		layout.bindings.push_back(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(SimulationConstants)));
		outPipelines.Layout = Renderer::GetPipelines().GetBindingLayout(layout);
		if (!outPipelines.Layout)
			return false;
		bool complete = true;
		const auto add = [&](const char* shader, nvrhi::ComputePipelineHandle& outPipeline)
		{
			nvrhi::ComputePipelineDesc desc;
			desc.CS = Renderer::GetShaderLibrary().Get(shader);
			desc.bindingLayouts = { outPipelines.Layout };
			if (desc.CS)
				requests.Add(desc, outPipeline);
			else
				complete = false;
		};
		add("VFX/Clear.comp", outPipelines.Clear);
		add("VFX/Update.comp", outPipelines.Update);
		add("VFX/Spawn.comp", outPipelines.Spawn);
		add("VFX/EventsCount.comp", outPipelines.EventsCount);
		add("VFX/Events.comp", outPipelines.EventsSpawn);
		add("VFX/EventsAdvance.comp", outPipelines.EventsAdvance);
		add("VFX/Scan.comp", outPipelines.ScanBlock);
		add("VFX/ScanAdd.comp", outPipelines.ScanAdd);
		return complete;
	}

	void Kernels::AddPipelines(PipelineRequests& pipelines)
	{
		ST_CORE_ASSERT(pipelines.GetPurpose() == PipelineRequests::Purpose::Prepare, "Only prepared: the handles go with this call");
		Pipelines unused; // The simulation asks for its own
		static_cast<void>(Add(pipelines, unused)); // What is missing is reported by the simulation that needs it
	}

	Kernels::Kernels()
	{
		PipelineRequests requests;
		m_Valid = Add(requests, m_Pipelines) && requests.Create(Renderer::GetPipelines());
		if (!m_Valid)
			ST_CORE_ERROR("Particles: the simulation's kernels could not be made; effects show no particles");
	}

}
