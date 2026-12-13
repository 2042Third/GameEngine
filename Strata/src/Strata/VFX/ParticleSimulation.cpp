#include "stpch.h"
#include "Strata/VFX/ParticleSimulation.h"

#include "Strata/Core/Log.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/ShaderLibrary.h"
#include "Strata/VFX/ParticleWorld.h"

#include <algorithm>
#include <limits>
#include <tuple>

namespace Strata::ParticleSimulation
{

	using namespace ParticleGPU;

	namespace
	{

		constexpr uint32_t c_NoEntry = std::numeric_limits<uint32_t>::max();
		// The most steps a catch-up ages particles by at once (about a minute and a half at 60 steps a second): what is
		// older is long dead in any effect worth keeping on screen.
		constexpr uint64_t c_MaxMissedSteps = 5000;

		bool IsUsable(const GPUEmitter& emitter, size_t paramCount)
		{
			return (emitter.Flags & c_EmitterActive) != 0 && emitter.Capacity > 0 && emitter.Params < paramCount;
		}

		// Appends chunks of 64 of `count` to the plan's work: make(first) gives each item.
		template<typename MakeItem>
		void AddChunks(std::vector<glm::uvec4>& work, uint32_t first, uint32_t count, MakeItem make)
		{
			for (uint64_t chunk = first; chunk < count; chunk += c_GroupSize)
				work.push_back(make(static_cast<uint32_t>(chunk)));
		}

		// The instances of a record in the plan's packed tables; `slotToEntry` maps instance slots to their entries.
		void PackInstances(FramePlan& plan, const ParticleStepRecord& record, float secondsScale, bool shiftOrigins, std::vector<uint32_t>& slotToEntry)
		{
			const uint32_t primitiveBase = static_cast<uint32_t>(plan.Primitives.size());
			for (size_t index = 0; index < record.Instances.size(); index++)
			{
				const uint32_t entry = static_cast<uint32_t>(plan.Instances.size());
				GPUInstance instance = record.Instances[index];
				instance.ParameterBase = entry * c_MaxParameters;
				instance.StepSeconds *= secondsScale;
				if (!shiftOrigins)
					instance.OriginShift = glm::vec3(0.0f);
				plan.Instances.push_back(instance);
				for (uint32_t parameter = 0; parameter < c_MaxParameters; parameter++)
				{
					const size_t source = index * c_MaxParameters + parameter;
					plan.Parameters.push_back(source < record.Parameters.size() ? record.Parameters[source] : glm::vec4(1.0f));
				}
				glm::uvec2 range(0u);
				if (index < record.PrimitiveRanges.size())
				{
					const glm::uvec2 recorded = record.PrimitiveRanges[index];
					if (uint64_t(recorded.x) + recorded.y <= record.Primitives.size())
						range = glm::uvec2(primitiveBase + recorded.x, recorded.y);
				}
				plan.PrimitiveRanges.push_back(range);
				if (instance.Index >= slotToEntry.size())
					slotToEntry.resize(size_t(instance.Index) + 1, c_NoEntry);
				slotToEntry[instance.Index] = entry;
			}
			plan.Primitives.insert(plan.Primitives.end(), record.Primitives.begin(), record.Primitives.end());
		}

		void ForgetInstances(const ParticleStepRecord& record, std::vector<uint32_t>& slotToEntry)
		{
			for (const GPUInstance& instance : record.Instances)
				slotToEntry[instance.Index] = c_NoEntry;
		}

		uint32_t FindEntry(const std::vector<uint32_t>& slotToEntry, uint32_t slot)
		{
			return slot < slotToEntry.size() ? slotToEntry[slot] : c_NoEntry;
		}

		void PlanUpdates(FramePlan& plan, StepPlan& step, const std::vector<GPUEmitter>& emitters, size_t paramCount, const std::vector<uint32_t>& slotToEntry)
		{
			step.Updates.Offset = static_cast<uint32_t>(plan.Work.size());
			for (uint32_t index = 0; index < emitters.size(); index++)
			{
				const GPUEmitter& emitter = emitters[index];
				const uint32_t entry = FindEntry(slotToEntry, emitter.Instance);
				if (!IsUsable(emitter, paramCount) || entry == c_NoEntry)
					continue;
				AddChunks(plan.Work, 0, emitter.Capacity, [&](uint32_t first) { return glm::uvec4(index, entry, first, 0u); });
			}
			step.Updates.Count = static_cast<uint32_t>(plan.Work.size()) - step.Updates.Offset;
		}

		void PlanEvents(FramePlan& plan, StepPlan& step, const std::vector<GPUEmitter>& emitters, const std::vector<GPUEmitterParams>& params,
			const std::vector<uint32_t>& depths, const std::vector<uint32_t>& slotToEntry)
		{
			struct Source
			{
				uint32_t Child = 0;
				uint32_t Parent = 0;
				uint32_t Entry = 0;
			};

			uint32_t deepest = 0;
			for (uint32_t depth : depths)
				deepest = std::max(deepest, depth);
			std::vector<Source> sources;
			for (uint32_t depth = deepest + 1; depth-- > 0;)
			{
				sources.clear();
				for (uint32_t index = 0; index < emitters.size() && index < depths.size(); index++)
				{
					const GPUEmitter& emitter = emitters[index];
					if (depths[index] != depth || !IsUsable(emitter, params.size()))
						continue;
					const GPUEmitterParams& emitterParams = params[emitter.Params];
					const uint32_t entry = FindEntry(slotToEntry, emitter.Instance);
					if ((emitterParams.ModuleFlags & c_ModuleSubEmitters) == 0 || entry == c_NoEntry || (plan.Instances[entry].Flags & c_InstancePaused) != 0)
						continue;
					const uint32_t count = std::min(emitterParams.SubEmitters.Count, c_MaxSubEmitters);
					for (uint32_t sub = 0; sub < count; sub++)
					{
						const uint64_t child = uint64_t(emitter.FirstChild) + emitterParams.SubEmitters.Entries[sub].Emitter;
						if (child >= emitters.size() || child == index || !IsUsable(emitters[child], params.size()) || emitters[child].Instance != emitter.Instance)
							continue;
						sources.push_back({ static_cast<uint32_t>(child), index, sub });
					}
				}
				if (sources.empty())
					continue;
				std::sort(sources.begin(), sources.end(), [](const Source& a, const Source& b)
					{ return std::tie(a.Child, a.Parent, a.Entry) < std::tie(b.Child, b.Parent, b.Entry); });

				// Children first (items refer to them), then the sources' items.
				EventPass pass;
				std::vector<uint32_t> bases(sources.size());
				std::vector<uint32_t> childItems(sources.size());
				pass.Children.Offset = static_cast<uint32_t>(plan.Work.size());
				uint64_t elements = 0;
				for (size_t index = 0; index < sources.size(); index++)
				{
					const Source& source = sources[index];
					if (index == 0 || sources[index - 1].Child != source.Child)
					{
						const uint32_t entry = FindEntry(slotToEntry, emitters[source.Child].Instance);
						plan.Work.push_back(glm::uvec4(source.Child, static_cast<uint32_t>(elements), 0u, entry));
					}
					childItems[index] = static_cast<uint32_t>(plan.Work.size()) - 1;
					bases[index] = static_cast<uint32_t>(elements);
					elements += emitters[source.Parent].Capacity;
					plan.Work.back().z = static_cast<uint32_t>(elements);
				}
				// Each element is a parent slot and the scan's total follows them: both must stay 32-bit indices.
				if (elements >= std::numeric_limits<uint32_t>::max() / 2)
				{
					ST_CORE_ERROR("Particles: {} sub-emitter sources in one pass are too many; their events are skipped", elements);
					plan.Work.resize(pass.Children.Offset);
					continue;
				}
				pass.Children.Count = static_cast<uint32_t>(plan.Work.size()) - pass.Children.Offset;
				pass.Items.Offset = static_cast<uint32_t>(plan.Work.size());
				for (size_t index = 0; index < sources.size(); index++)
				{
					const Source& source = sources[index];
					AddChunks(plan.Work, 0, emitters[source.Parent].Capacity, [&](uint32_t first)
						{ return glm::uvec4(source.Parent | (source.Entry << c_EventEntryShift), first, bases[index] + first, childItems[index]); });
				}
				pass.Items.Count = static_cast<uint32_t>(plan.Work.size()) - pass.Items.Offset;
				pass.Elements = static_cast<uint32_t>(elements);
				plan.ScanElements = std::max(plan.ScanElements, GetScanBufferSize(pass.Elements + 1));
				step.Events.push_back(pass);
			}
		}

		void PlanSpawns(FramePlan& plan, StepPlan& step, const ParticleStepRecord& record, const std::vector<GPUEmitter>& emitters, size_t paramCount,
			const std::vector<uint32_t>& slotToEntry)
		{
			// The step's spawns of each emitter: when they outnumber its capacity, only the newest are written (the ring
			// keeps the newest), so no two threads write one slot.
			std::vector<uint64_t> totals(emitters.size(), 0);
			for (const GPUSpawnRecord& spawn : record.Spawns)
			{
				if (spawn.Emitter < emitters.size())
					totals[spawn.Emitter] += spawn.Count;
			}
			std::vector<uint64_t> before(emitters.size(), 0);
			step.Spawns.Offset = static_cast<uint32_t>(plan.Work.size());
			for (const GPUSpawnRecord& spawn : record.Spawns)
			{
				if (spawn.Emitter >= emitters.size() || spawn.Count == 0)
					continue;
				const GPUEmitter& emitter = emitters[spawn.Emitter];
				const uint32_t entry = FindEntry(slotToEntry, emitter.Instance);
				const uint64_t earlier = before[spawn.Emitter];
				before[spawn.Emitter] += spawn.Count;
				if (!IsUsable(emitter, paramCount) || entry == c_NoEntry)
					continue;
				const uint64_t total = totals[spawn.Emitter];
				const uint64_t overwritten = total > emitter.Capacity ? total - emitter.Capacity : 0;
				const uint32_t firstWritten = overwritten > earlier ? static_cast<uint32_t>(std::min<uint64_t>(overwritten - earlier, spawn.Count)) : 0u;
				if (firstWritten >= spawn.Count)
					continue;
				const uint32_t recordIndex = static_cast<uint32_t>(plan.Spawns.size());
				plan.Spawns.push_back(spawn);
				AddChunks(plan.Work, firstWritten - firstWritten % c_GroupSize, spawn.Count,
					[&](uint32_t first) { return glm::uvec4(recordIndex, first, entry, firstWritten); });
			}
			step.Spawns.Count = static_cast<uint32_t>(plan.Work.size()) - step.Spawns.Offset;
		}

		void PlanClears(FramePlan& plan, StepPlan& step, const ParticleStepRecord& record)
		{
			step.Clears.Offset = static_cast<uint32_t>(plan.Work.size());
			for (const glm::uvec2& range : record.ClearedRanges)
			{
				AddChunks(plan.Work, 0, range.y, [&](uint32_t first)
					{ return glm::uvec4(range.x + first, std::min(c_GroupSize, range.y - first), 0u, 0u); });
			}
			step.Clears.Count = static_cast<uint32_t>(plan.Work.size()) - step.Clears.Offset;
		}

		nvrhi::ComputePipelineHandle MakePipeline(nvrhi::IDevice* device, nvrhi::IBindingLayout* layout, const char* shader)
		{
			nvrhi::ComputePipelineDesc desc;
			desc.CS = Renderer::GetShaderLibrary().Get(shader);
			if (!desc.CS)
				return nullptr;
			desc.bindingLayouts = { layout };
			return device->createComputePipeline(desc);
		}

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

	FramePlan PlanFrame(const ParticleWorld& world, uint64_t simulatedStep, const std::vector<uint32_t>& depths)
	{
		ST_PROFILE_FUNCTION();
		FramePlan plan;
		const ParticleStepRecord* record = world.FindStepAfter(simulatedStep);
		if (!record)
			return plan;
		const std::vector<GPUEmitter>& emitters = world.GetEmitters();
		const std::vector<GPUEmitterParams>& params = world.GetParams();
		std::vector<uint32_t> slotToEntry;

		// Steps whose records left the ring: one update of their length catches the first step's instances up.
		if (simulatedStep != 0)
		{
			const uint64_t lastMissed = std::min(world.GetEvictedThrough(), record->Step - 1);
			if (lastMissed > simulatedStep)
				plan.MissedSteps = lastMissed - simulatedStep;
		}
		if (plan.MissedSteps > 0)
		{
			StepPlan catchUp;
			catchUp.Step = record->Step - 1;
			catchUp.Gravity = record->Gravity;
			PackInstances(plan, *record, static_cast<float>(std::min(plan.MissedSteps, c_MaxMissedSteps)), false, slotToEntry);
			PlanUpdates(plan, catchUp, emitters, params.size(), slotToEntry);
			ForgetInstances(*record, slotToEntry);
			plan.Steps.push_back(std::move(catchUp));
		}

		for (; record; record = world.FindStepAfter(record->Step))
		{
			StepPlan step;
			step.Step = record->Step;
			step.Gravity = record->Gravity;
			PackInstances(plan, *record, 1.0f, true, slotToEntry);
			PlanClears(plan, step, *record);
			PlanUpdates(plan, step, emitters, params.size(), slotToEntry);
			PlanEvents(plan, step, emitters, params, depths, slotToEntry);
			PlanSpawns(plan, step, *record, emitters, params.size(), slotToEntry);
			ForgetInstances(*record, slotToEntry);
			plan.LastStep = record->Step;
			plan.Steps.push_back(std::move(step));
		}
		return plan;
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

	Kernels::Kernels(nvrhi::IDevice* device)
	{
		nvrhi::BindingLayoutDesc layout;
		layout.visibility = nvrhi::ShaderType::Compute;
		for (uint32_t slot = 0; slot <= 9; slot++)
			layout.bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(slot));
		for (uint32_t slot = 0; slot <= 2; slot++)
			layout.bindings.push_back(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(slot));
		layout.bindings.push_back(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(SimulationConstants)));
		m_Layout = device->createBindingLayout(layout);
		if (!m_Layout)
		{
			ST_CORE_ERROR("Particles: the simulation's binding layout could not be made");
			return;
		}
		m_Clear = MakePipeline(device, m_Layout, "VFX/Clear.comp");
		m_Update = MakePipeline(device, m_Layout, "VFX/Update.comp");
		m_Spawn = MakePipeline(device, m_Layout, "VFX/Spawn.comp");
		m_EventsCount = MakePipeline(device, m_Layout, "VFX/EventsCount.comp");
		m_EventsSpawn = MakePipeline(device, m_Layout, "VFX/Events.comp");
		m_EventsAdvance = MakePipeline(device, m_Layout, "VFX/EventsAdvance.comp");
		m_ScanBlock = MakePipeline(device, m_Layout, "VFX/Scan.comp");
		m_ScanAdd = MakePipeline(device, m_Layout, "VFX/ScanAdd.comp");
		m_Valid = m_Clear && m_Update && m_Spawn && m_EventsCount && m_EventsSpawn && m_EventsAdvance && m_ScanBlock && m_ScanAdd;
		if (!m_Valid)
			ST_CORE_ERROR("Particles: the simulation's kernels could not be made; effects show no particles");
	}

}
