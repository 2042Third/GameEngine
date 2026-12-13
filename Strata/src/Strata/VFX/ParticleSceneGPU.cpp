#include "stpch.h"
#include "Strata/VFX/ParticleSceneGPU.h"

#include "Strata/Core/Log.h"
#include "Strata/VFX/ParticleSimulation.h"
#include "Strata/VFX/ParticleWorld.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <utility>

namespace Strata
{

	using namespace ParticleGPU;

	namespace
	{

		// The GPU states by (device, world): renderers of one world share one.
		std::mutex s_RegistryMutex;
		std::map<std::pair<nvrhi::IDevice*, uint64_t>, std::weak_ptr<ParticleSceneGPU>> s_Registry;

	}

	Ref<ParticleSceneGPU> ParticleSceneGPU::Acquire(nvrhi::IDevice* device, const ParticleWorld& world)
	{
		if (!device)
			return nullptr;
		std::lock_guard lock(s_RegistryMutex);
		// Forget states every renderer let go of (their worlds may be long gone).
		for (auto it = s_Registry.begin(); it != s_Registry.end();)
			it = it->second.expired() ? s_Registry.erase(it) : std::next(it);
		const std::pair<nvrhi::IDevice*, uint64_t> key(device, world.GetID());
		if (Ref<ParticleSceneGPU> existing = s_Registry[key].lock())
			return existing;
		Ref<ParticleSceneGPU> created = CreateRef<ParticleSceneGPU>(device, world.GetID());
		s_Registry[key] = created;
		return created;
	}

	ParticleSceneGPU::ParticleSceneGPU(nvrhi::IDevice* device, uint64_t worldID)
		: m_Device(device), m_WorldID(worldID)
	{
		m_Kernels = CreateScope<ParticleSimulation::Kernels>(device);
	}

	ParticleSceneGPU::~ParticleSceneGPU() = default;

	nvrhi::BufferHandle ParticleSceneGPU::MakeBuffer(const char* name, uint32_t stride, uint64_t count, bool writable)
	{
		nvrhi::BufferDesc desc;
		desc.byteSize = uint64_t(stride) * std::max<uint64_t>(count, 1);
		desc.structStride = stride;
		desc.canHaveUAVs = writable;
		desc.debugName = name;
		desc.initialState = writable ? nvrhi::ResourceStates::UnorderedAccess : nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		return m_Device->createBuffer(desc);
	}

	bool ParticleSceneGPU::Reserve(nvrhi::ICommandList* commandList, nvrhi::BufferHandle& buffer, uint64_t& capacity, const char* name, uint32_t stride,
		uint64_t count, bool writable, bool keep)
	{
		if (buffer && count <= capacity)
			return true;
		const uint64_t grown = std::max<uint64_t>({ count, capacity * 2, 64 });
		nvrhi::BufferHandle created = MakeBuffer(name, stride, grown, writable);
		if (!created)
		{
			ST_CORE_ERROR("Particles: {} ({} elements) could not be made", name, grown);
			return false;
		}
		if (keep)
		{
			commandList->clearBufferUInt(created, 0);
			if (buffer)
				commandList->copyBuffer(created, 0, buffer, 0, capacity * stride);
		}
		buffer = created;
		capacity = grown;
		m_BindingsChanged = true;
		return true;
	}

	template<typename T>
	bool ParticleSceneGPU::Upload(nvrhi::ICommandList* commandList, nvrhi::BufferHandle& buffer, uint64_t& capacity, const char* name, const std::vector<T>& data)
	{
		if (!Reserve(commandList, buffer, capacity, name, sizeof(T), data.size(), false, false))
			return false;
		if (!data.empty())
			commandList->writeBuffer(buffer, data.data(), data.size() * sizeof(T));
		return true;
	}

	bool ParticleSceneGPU::UploadTables(nvrhi::ICommandList* commandList, const ParticleWorld& world)
	{
		const std::vector<GPUEmitter>& emitters = world.GetEmitters();
		// Sub-emitter children count their spawns on the GPU: an entry that now holds another emitter starts from zero.
		if (!Upload(commandList, m_Emitters, m_EmitterCapacity, "ParticleEmitters", emitters)
			|| !Upload(commandList, m_Params, m_ParamCapacity, "ParticleParams", world.GetParams())
			|| !Upload(commandList, m_Curves, m_CurveCapacity, "ParticleCurves", world.GetCurveRows())
			|| !Upload(commandList, m_Gradients, m_GradientCapacity, "ParticleGradients", world.GetGradientRows())
			|| !Reserve(commandList, m_Counters, m_CounterCapacity, "ParticleCounters", sizeof(glm::uvec4), emitters.size(), true, true))
			return false;
		m_EmitterCount = static_cast<uint32_t>(emitters.size());
		m_ParamCount = static_cast<uint32_t>(world.GetParams().size());
		m_CurveRows = static_cast<uint32_t>(world.GetCurveRows().size() / c_CurveSamples);
		m_GradientRows = static_cast<uint32_t>(world.GetGradientRows().size() / c_CurveSamples);
		m_Depths = ParticleSimulation::ComputeEmitterDepths(emitters, world.GetParams());
		const glm::uvec4 zero(0u);
		for (size_t index = 0; index < emitters.size(); index++)
		{
			const bool same = index < m_UploadedEmitters.size() && std::memcmp(&m_UploadedEmitters[index], &emitters[index], sizeof(GPUEmitter)) == 0;
			if (!same)
				commandList->writeBuffer(m_Counters, &zero, sizeof(zero), index * sizeof(glm::uvec4));
		}
		m_UploadedEmitters = emitters;
		m_TablesVersion = world.GetTablesVersion();
		return true;
	}

	void ParticleSceneGPU::Barrier(nvrhi::ICommandList* commandList)
	{
		// The kernels go through one binding set, and NVRHI places barriers only when binding sets change: each must see the
		// writes of the one before.
		for (nvrhi::IBuffer* buffer : { m_Particles.Get(), m_Counters.Get(), m_Scan.Get() })
			commandList->setBufferState(buffer, nvrhi::ResourceStates::UnorderedAccess);
		commandList->commitBarriers();
	}

	void ParticleSceneGPU::Dispatch(nvrhi::ICommandList* commandList, nvrhi::IComputePipeline* pipeline, const void* constants, uint32_t groups)
	{
		const glm::uvec2 size = ParticleSimulation::GetDispatchSize(groups);
		if (size.x == 0)
			return;
		nvrhi::ComputeState state;
		state.pipeline = pipeline;
		state.bindings = { m_BindingSet };
		commandList->setComputeState(state);
		commandList->setPushConstants(constants, sizeof(ParticleSimulation::SimulationConstants));
		commandList->dispatch(size.x, size.y);
		m_LastDispatches++;
		Barrier(commandList);
	}

	bool ParticleSceneGPU::Simulate(nvrhi::ICommandList* commandList, const ParticleWorld& world)
	{
		ST_PROFILE_FUNCTION();
		m_LastDispatches = 0;
		if (!commandList || world.GetID() != m_WorldID)
			return false;
		if (!m_Kernels->IsValid())
		{
			if (!m_ReportedMissingKernels)
				ST_CORE_ERROR("Particles: the simulation's kernels are missing; effects show no particles");
			m_ReportedMissingKernels = true;
			return false;
		}
		if (world.GetLatestStep() <= m_SimulatedStep)
			return false;

		using namespace ParticleSimulation;
		// Tables that could not be uploaded are tried again by the next frame (the version stays behind).
		if (world.GetTablesVersion() != m_TablesVersion && !UploadTables(commandList, world))
			return false;
		FramePlan plan = PlanFrame(world, m_SimulatedStep, m_Depths);
		if (plan.Steps.empty())
			return false;

		bool ready = Reserve(commandList, m_Particles, m_ParticleCapacity, "ParticlePool", sizeof(GPUParticle), world.GetPoolSize(), true, true);
		ready = ready && Reserve(commandList, m_Counters, m_CounterCapacity, "ParticleCounters", sizeof(glm::uvec4), world.GetEmitters().size(), true, true);
		ready = ready && Reserve(commandList, m_Emitters, m_EmitterCapacity, "ParticleEmitters", sizeof(GPUEmitter), 1, false, false);
		ready = ready && Reserve(commandList, m_Params, m_ParamCapacity, "ParticleParams", sizeof(GPUEmitterParams), 1, false, false);
		ready = ready && Reserve(commandList, m_Curves, m_CurveCapacity, "ParticleCurves", sizeof(float), 1, false, false);
		ready = ready && Reserve(commandList, m_Gradients, m_GradientCapacity, "ParticleGradients", sizeof(glm::vec4), 1, false, false);
		ready = ready && Reserve(commandList, m_Scan, m_ScanCapacity, "ParticleScan", sizeof(uint32_t), plan.ScanElements, true, false);
		ready = ready && Upload(commandList, m_FrameInstances, m_FrameInstanceCapacity, "ParticleFrameInstances", plan.Instances);
		ready = ready && Upload(commandList, m_FrameParameters, m_FrameParameterCapacity, "ParticleFrameParameters", plan.Parameters);
		ready = ready && Upload(commandList, m_FramePrimitiveRanges, m_FramePrimitiveRangeCapacity, "ParticleFramePrimitiveRanges", plan.PrimitiveRanges);
		ready = ready && Upload(commandList, m_FramePrimitives, m_FramePrimitiveCapacity, "ParticleFramePrimitives", plan.Primitives);
		ready = ready && Upload(commandList, m_FrameSpawns, m_FrameSpawnCapacity, "ParticleFrameSpawns", plan.Spawns);
		ready = ready && Upload(commandList, m_FrameWork, m_FrameWorkCapacity, "ParticleFrameWork", plan.Work);
		if (!ready)
			return false;

		// The renderer's instances by slot, as of the newest step that recorded each.
		for (size_t entry = 0; entry < plan.Instances.size(); entry++)
		{
			GPUInstance instance = plan.Instances[entry];
			const uint32_t slot = instance.Index;
			if (slot >= m_InstanceMirror.size())
			{
				m_InstanceMirror.resize(size_t(slot) + 1, GPUInstance {});
				m_ParameterMirror.resize(m_InstanceMirror.size() * c_MaxParameters, glm::vec4(0.0f));
			}
			instance.ParameterBase = slot * c_MaxParameters;
			m_InstanceMirror[slot] = instance;
			std::copy_n(plan.Parameters.begin() + entry * c_MaxParameters, c_MaxParameters, m_ParameterMirror.begin() + size_t(slot) * c_MaxParameters);
		}
		if (!Upload(commandList, m_Instances, m_InstanceCapacity, "ParticleInstances", m_InstanceMirror)
			|| !Upload(commandList, m_Parameters, m_ParameterCapacity, "ParticleParameters", m_ParameterMirror))
			return false;

		if (m_BindingsChanged || !m_BindingSet)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::StructuredBuffer_SRV(0, m_Params),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(1, m_Curves),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(2, m_Gradients),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(3, m_FrameParameters),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(4, m_FramePrimitives),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(5, m_Emitters),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(6, m_FrameInstances),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(7, m_FramePrimitiveRanges),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(8, m_FrameSpawns),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(9, m_FrameWork),
				nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_Particles),
				nvrhi::BindingSetItem::StructuredBuffer_UAV(1, m_Counters),
				nvrhi::BindingSetItem::StructuredBuffer_UAV(2, m_Scan),
				nvrhi::BindingSetItem::PushConstants(0, sizeof(SimulationConstants))
			};
			m_BindingSet = m_Device->createBindingSet(desc, m_Kernels->GetLayout());
			if (!m_BindingSet)
			{
				ST_CORE_ERROR("Particles: the simulation's binding set could not be made");
				return false;
			}
			m_BindingsChanged = false;
		}

		commandList->beginMarker("Particles.Simulate");
		Barrier(commandList);
		for (const StepPlan& step : plan.Steps)
		{
			SimulationConstants constants;
			constants.Gravity = step.Gravity;
			constants.WorkOffset = step.Clears.Offset;
			constants.WorkCount = step.Clears.Count;
			Dispatch(commandList, m_Kernels->GetClear(), &constants, step.Clears.Count);
			constants.WorkOffset = step.Updates.Offset;
			constants.WorkCount = step.Updates.Count;
			Dispatch(commandList, m_Kernels->GetUpdate(), &constants, step.Updates.Count);
			for (const EventPass& pass : step.Events)
			{
				constants.WorkOffset = pass.Items.Offset;
				constants.WorkCount = pass.Items.Count;
				constants.ScanCount = pass.Elements;
				Dispatch(commandList, m_Kernels->GetEventsCount(), &constants, pass.Items.Count);

				// The exclusive scan of the counts and the total after them, level by level: block sums go after the
				// level they sum, and are scanned in turn before each level adds its blocks' offsets.
				struct Level
				{
					uint32_t Offset = 0;
					uint32_t Count = 0;
					uint32_t SumOffset = 0;
				};
				std::vector<Level> levels;
				Level level { 0, pass.Elements + 1, pass.Elements + 1 };
				while (true)
				{
					const uint32_t blocks = (level.Count + c_ScanBlock - 1) / c_ScanBlock;
					levels.push_back(level);
					if (blocks <= 1)
						break;
					level = Level { level.SumOffset, blocks, level.SumOffset + blocks };
				}
				for (const Level& scan : levels)
				{
					SimulationConstants scanConstants;
					scanConstants.ScanOffset = scan.Offset;
					scanConstants.ScanCount = scan.Count;
					scanConstants.SumOffset = scan.SumOffset;
					scanConstants.WorkCount = (scan.Count + c_ScanBlock - 1) / c_ScanBlock;
					Dispatch(commandList, m_Kernels->GetScanBlock(), &scanConstants, scanConstants.WorkCount);
				}
				for (size_t index = levels.size() - 1; index-- > 0;)
				{
					SimulationConstants addConstants;
					addConstants.ScanOffset = levels[index].Offset;
					addConstants.ScanCount = levels[index].Count;
					addConstants.SumOffset = levels[index].SumOffset;
					addConstants.WorkCount = (levels[index].Count + c_ScanBlock - 1) / c_ScanBlock;
					Dispatch(commandList, m_Kernels->GetScanAdd(), &addConstants, addConstants.WorkCount);
				}

				Dispatch(commandList, m_Kernels->GetEventsSpawn(), &constants, pass.Items.Count);
				constants.WorkOffset = pass.Children.Offset;
				constants.WorkCount = pass.Children.Count;
				Dispatch(commandList, m_Kernels->GetEventsAdvance(), &constants, (pass.Children.Count + c_GroupSize - 1) / c_GroupSize);
				constants.ScanCount = 0;
			}
			constants.WorkOffset = step.Spawns.Offset;
			constants.WorkCount = step.Spawns.Count;
			Dispatch(commandList, m_Kernels->GetSpawn(), &constants, step.Spawns.Count);
		}
		commandList->endMarker();
		m_SimulatedStep = plan.LastStep;
		return true;
	}

	ParticleSceneBuffers ParticleSceneGPU::GetBuffers() const
	{
		ParticleSceneBuffers buffers;
		buffers.Particles = m_Particles;
		buffers.Emitters = m_Emitters;
		buffers.Params = m_Params;
		buffers.Instances = m_Instances;
		buffers.Parameters = m_Parameters;
		buffers.Curves = m_Curves;
		buffers.Gradients = m_Gradients;
		buffers.PoolCapacity = static_cast<uint32_t>(m_ParticleCapacity);
		buffers.EmitterCount = m_EmitterCount;
		buffers.ParamCount = m_ParamCount;
		buffers.InstanceCount = static_cast<uint32_t>(m_InstanceMirror.size());
		buffers.CurveRows = m_CurveRows;
		buffers.GradientRows = m_GradientRows;
		buffers.SimulatedStep = m_SimulatedStep;
		return buffers;
	}

}
