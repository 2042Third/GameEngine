#include "stpch.h"
#include "Strata/VFX/ParticleWorld.h"

#include "Strata/Core/Log.h"
#include "Strata/Scene/Scene.h"
#include "Strata/VFX/ParticleSystemAsset.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>

namespace Strata
{

	struct ParticleWorld::BoundAsset
	{
		uint64_t BakeID = 0;
		AssetHandle Handle = UUID::Null();
		uint32_t Users = 0;
		uint32_t ParamsOffset = RangeAllocator::c_InvalidOffset;
		uint32_t CurveOffset = RangeAllocator::c_InvalidOffset;    // Rows
		uint32_t GradientOffset = RangeAllocator::c_InvalidOffset; // Rows
		uint32_t Seed = 0;
		std::vector<ParticleEmitterSpawn> Spawns;
		std::vector<ParticleParameter> Parameters;
	};

	namespace
	{

		constexpr uint32_t c_SlotBits = 24;
		constexpr uint32_t c_SlotMask = (1u << c_SlotBits) - 1;

		void Fail(std::string* outError, std::string message)
		{
			if (outError)
				*outError = std::move(message);
		}

		uint32_t GetSlot(EffectInstanceID instance)
		{
			return static_cast<uint32_t>(instance & c_SlotMask);
		}

		uint32_t HashUUID(UUID uuid)
		{
			const uint64_t value = static_cast<uint64_t>(uuid);
			return ParticleGPU::PCGHash(static_cast<uint32_t>(value) ^ ParticleGPU::PCGHash(static_cast<uint32_t>(value >> 32)));
		}

		glm::vec4 ToVector(const glm::quat& rotation)
		{
			return glm::vec4(rotation.x, rotation.y, rotation.z, rotation.w);
		}

		ParticleGPU::GPUPose ToGPUPose(const ParticlePose& pose, const glm::vec3& origin)
		{
			ParticleGPU::GPUPose result;
			result.Position = pose.Position - origin;
			result.Rotation = ToVector(pose.Rotation);
			result.Scale = pose.Scale;
			return result;
		}

		// Grows an allocator (and the table it allocates in) until `size` units fit; false past `limit` units.
		template<typename T>
		uint32_t AllocateGrowing(RangeAllocator& allocator, std::vector<T>& table, uint32_t size, uint32_t unitSize, uint32_t limit)
		{
			uint32_t offset = allocator.Allocate(size);
			while (offset == RangeAllocator::c_InvalidOffset)
			{
				const uint64_t grown = std::max<uint64_t>(uint64_t(allocator.GetCapacity()) * 2, uint64_t(allocator.GetCapacity()) + size);
				if (grown > limit)
					return RangeAllocator::c_InvalidOffset;
				allocator.Grow(static_cast<uint32_t>(grown));
				table.resize(size_t(allocator.GetCapacity()) * unitSize);
				offset = allocator.Allocate(size);
			}
			if (table.size() < size_t(allocator.GetCapacity()) * unitSize)
				table.resize(size_t(allocator.GetCapacity()) * unitSize);
			return offset;
		}

	}

	ParticleWorld::ParticleWorld(ParticleWorldSettings settings)
		: m_Settings(settings)
		, m_Pool(settings.MaxParticles)
		, m_EmitterBlocks(256)
		, m_ParamBlocks(64)
		, m_CurveBlocks(256)
		, m_GradientBlocks(256)
	{
		m_Settings.RecordedSteps = std::max(m_Settings.RecordedSteps, 1u);
		m_Records.resize(m_Settings.RecordedSteps);
		m_Emitters.resize(m_EmitterBlocks.GetCapacity());
		m_Params.resize(m_ParamBlocks.GetCapacity());
		m_Curves.resize(size_t(m_CurveBlocks.GetCapacity()) * ParticleGPU::c_CurveSamples);
		m_Gradients.resize(size_t(m_GradientBlocks.GetCapacity()) * ParticleGPU::c_CurveSamples);
	}

	ParticleWorld::~ParticleWorld() = default;
	ParticleWorld::ParticleWorld(ParticleWorld&&) noexcept = default;
	ParticleWorld& ParticleWorld::operator=(ParticleWorld&&) noexcept = default;

	ParticleWorld* ParticleWorld::Find(Scene& scene)
	{
		return scene.GetRegistry().ctx().find<ParticleWorld>();
	}

	ParticleWorld& ParticleWorld::Ensure(Scene& scene)
	{
		if (ParticleWorld* world = Find(scene))
			return *world;
		return scene.GetRegistry().ctx().emplace<ParticleWorld>();
	}

	////////////////////////////////////////////////////////////////////////////////
	// Instances
	////////////////////////////////////////////////////////////////////////////////

	ParticleWorld::Instance* ParticleWorld::FindInstance(EffectInstanceID instance)
	{
		const uint32_t slot = GetSlot(instance);
		if (instance == 0 || slot >= m_Instances.size() || m_Instances[slot].ID != instance)
			return nullptr;
		return &m_Instances[slot];
	}

	const ParticleWorld::Instance* ParticleWorld::FindInstance(EffectInstanceID instance) const
	{
		const uint32_t slot = GetSlot(instance);
		if (instance == 0 || slot >= m_Instances.size() || m_Instances[slot].ID != instance)
			return nullptr;
		return &m_Instances[slot];
	}

	const ParticleWorld::BoundAsset* ParticleWorld::FindBound(uint64_t bakeID) const
	{
		const auto found = m_Assets.find(bakeID);
		return found != m_Assets.end() ? found->second.get() : nullptr;
	}

	EffectInstanceID ParticleWorld::Create(const ParticleInstanceSettings& settings, const ParticlePose& pose, bool play, std::string* outError)
	{
		if (static_cast<uint64_t>(settings.Effect) == 0)
		{
			Fail(outError, "no particle system asset");
			return 0;
		}
		if (m_InstanceCount >= m_Settings.MaxInstances)
		{
			m_Refused++;
			Fail(outError, fmt::format("the scene already has {} effect instances (its limit)", m_Settings.MaxInstances));
			return 0;
		}
		uint32_t slot = 0;
		if (!m_FreeSlots.empty())
		{
			slot = m_FreeSlots.back();
			m_FreeSlots.pop_back();
		}
		else
		{
			slot = static_cast<uint32_t>(m_Instances.size());
			m_Instances.emplace_back();
		}
		Instance& instance = m_Instances[slot];
		instance = Instance();
		instance.ID = (uint64_t(m_NextGeneration++) << c_SlotBits) | slot;
		instance.Settings = settings;
		instance.Seed = settings.Seed != 0 ? settings.Seed
			: static_cast<uint64_t>(settings.Entity) != 0 ? HashUUID(settings.Entity) : ParticleGPU::PCGHash(static_cast<uint32_t>(NextPlayAtSeed()));
		instance.Pose = pose;
		instance.PreviousPose = pose;
		instance.HasPose = true;
		instance.Origin = pose.Position;
		instance.State = play ? ParticleInstanceState::Playing : ParticleInstanceState::Stopped;
		instance.Spawning = play;
		m_InstanceCount++;
		return instance.ID;
	}

	bool ParticleWorld::Destroy(EffectInstanceID id)
	{
		Instance* instance = FindInstance(id);
		if (!instance)
			return false;
		Unbind(*instance, m_PendingCleared);
		const uint32_t slot = GetSlot(id);
		m_Instances[slot] = Instance();
		m_FreeSlots.push_back(slot);
		m_InstanceCount--;
		return true;
	}

	bool ParticleWorld::Exists(EffectInstanceID instance) const
	{
		return FindInstance(instance) != nullptr;
	}

	bool ParticleWorld::SetSettings(EffectInstanceID id, const ParticleInstanceSettings& settings)
	{
		Instance* instance = FindInstance(id);
		if (!instance || static_cast<uint64_t>(settings.Effect) == 0)
			return false;
		const bool otherEffect = settings.Effect != instance->Settings.Effect;
		const bool otherSeed = settings.Seed != instance->Settings.Seed;
		instance->Settings = settings;
		if (otherSeed && settings.Seed != 0)
			instance->Seed = settings.Seed;
		if (otherEffect)
		{
			// Another effect: its particles go, and it plays from the start once the new asset is in.
			Unbind(*instance, m_PendingCleared);
			ResetTimes(*instance);
		}
		return true;
	}

	const ParticleInstanceSettings* ParticleWorld::GetInstanceSettings(EffectInstanceID id) const
	{
		const Instance* instance = FindInstance(id);
		return instance ? &instance->Settings : nullptr;
	}

	bool ParticleWorld::SetPose(EffectInstanceID id, const ParticlePose& pose, bool teleport)
	{
		Instance* instance = FindInstance(id);
		if (!instance)
			return false;
		instance->Pose = pose;
		instance->Teleported = instance->Teleported || teleport || !instance->HasPose;
		instance->HasPose = true;
		return true;
	}

	void ParticleWorld::ResetTimes(Instance& instance)
	{
		instance.Time = 0.0;
		instance.AliveUntil = 0.0;
		instance.Started = false;
		for (EmitterState& emitter : instance.Emitters)
		{
			emitter.RateAccumulator = 0.0;
			emitter.DistanceAccumulator = 0.0;
			emitter.LastSpawn = -1.0e30;
			emitter.PendingEmits = 0;
		}
	}

	bool ParticleWorld::Play(EffectInstanceID id)
	{
		Instance* instance = FindInstance(id);
		if (!instance)
			return false;
		// Stopped, or a one-shot that has finished, with nothing left alive: it plays again from the start.
		if (instance->BakeID != 0 && !IsPlaying(id) && !IsAlive(id))
			ResetTimes(*instance);
		instance->State = ParticleInstanceState::Playing;
		instance->Spawning = true;
		return true;
	}

	bool ParticleWorld::Stop(EffectInstanceID id, bool clear)
	{
		Instance* instance = FindInstance(id);
		if (!instance)
			return false;
		instance->State = ParticleInstanceState::Stopped;
		instance->Spawning = false;
		if (clear)
		{
			instance->PendingClear = true;
			instance->AliveUntil = instance->Time;
			for (EmitterState& emitter : instance->Emitters)
			{
				emitter.LastSpawn = -1.0e30;
				emitter.PendingEmits = 0;
			}
		}
		return true;
	}

	bool ParticleWorld::Pause(EffectInstanceID id)
	{
		Instance* instance = FindInstance(id);
		if (!instance)
			return false;
		instance->State = ParticleInstanceState::Paused;
		return true;
	}

	bool ParticleWorld::Restart(EffectInstanceID id)
	{
		Instance* instance = FindInstance(id);
		if (!instance)
			return false;
		instance->PendingClear = true;
		ResetTimes(*instance);
		instance->State = ParticleInstanceState::Playing;
		instance->Spawning = true;
		return true;
	}

	bool ParticleWorld::Emit(EffectInstanceID id, uint32_t count, int32_t emitter, std::string* outError)
	{
		Instance* instance = FindInstance(id);
		if (!instance)
		{
			Fail(outError, "no such effect instance");
			return false;
		}
		if (instance->State == ParticleInstanceState::Paused)
		{
			Fail(outError, "the effect is paused");
			return false;
		}
		const BoundAsset* bound = FindBound(instance->BakeID);
		if (!bound)
		{
			Fail(outError, "the effect is still loading");
			return false;
		}
		if (emitter >= static_cast<int32_t>(bound->Spawns.size()) || emitter < -1)
		{
			Fail(outError, fmt::format("the effect has {} emitters (index {} asked)", bound->Spawns.size(), emitter));
			return false;
		}
		if (emitter >= 0 && bound->Spawns[static_cast<size_t>(emitter)].Child)
		{
			Fail(outError, "the emitter spawns only from sub-emitter events");
			return false;
		}
		for (size_t index = 0; index < instance->Emitters.size(); index++)
		{
			if ((emitter < 0 || static_cast<size_t>(emitter) == index) && !bound->Spawns[index].Child)
				instance->Emitters[index].PendingEmits += count;
		}
		return true;
	}

	bool ParticleWorld::SetParameter(EffectInstanceID id, std::string_view name, const glm::vec4& value, std::string* outError)
	{
		Instance* instance = FindInstance(id);
		if (!instance)
		{
			Fail(outError, "no such effect instance");
			return false;
		}
		const BoundAsset* bound = FindBound(instance->BakeID);
		if (!bound)
		{
			instance->PendingParameters.emplace_back(std::string(name), value);
			return true;
		}
		for (size_t index = 0; index < bound->Parameters.size(); index++)
		{
			if (bound->Parameters[index].Name == name)
			{
				instance->Parameters[index] = value;
				return true;
			}
		}
		Fail(outError, fmt::format("the effect has no parameter \"{}\"", name));
		return false;
	}

	bool ParticleWorld::SetSpeed(EffectInstanceID id, float speed)
	{
		Instance* instance = FindInstance(id);
		if (!instance || !std::isfinite(speed))
			return false;
		instance->Speed = std::max(speed, 0.0f);
		return true;
	}

	ParticleInstanceState ParticleWorld::GetState(EffectInstanceID id) const
	{
		const Instance* instance = FindInstance(id);
		return instance ? instance->State : ParticleInstanceState::Stopped;
	}

	bool ParticleWorld::IsPlaying(EffectInstanceID id) const
	{
		const Instance* instance = FindInstance(id);
		if (!instance || instance->State == ParticleInstanceState::Stopped || !instance->Spawning)
			return false;
		const BoundAsset* bound = FindBound(instance->BakeID);
		if (!bound)
			return true; // Loading: it starts once its asset is in
		for (const ParticleEmitterSpawn& spawn : bound->Spawns)
		{
			if (!spawn.Enabled || spawn.Child)
				continue;
			if (spawn.Looping || (instance->Time - spawn.StartDelay) * spawn.Speed < spawn.Duration)
				return true;
		}
		return false;
	}

	bool ParticleWorld::IsAlive(EffectInstanceID id) const
	{
		const Instance* instance = FindInstance(id);
		if (!instance)
			return false;
		return IsPlaying(id) || instance->Time < instance->AliveUntil;
	}

	double ParticleWorld::GetTime(EffectInstanceID id) const
	{
		const Instance* instance = FindInstance(id);
		return instance ? instance->Time : 0.0;
	}

	bool ParticleWorld::IsLoaded(EffectInstanceID id) const
	{
		const Instance* instance = FindInstance(id);
		return instance && instance->BakeID != 0;
	}

	uint64_t ParticleWorld::GetSpawnCount(EffectInstanceID id, uint32_t emitter) const
	{
		const Instance* instance = FindInstance(id);
		return instance && emitter < instance->Emitters.size() ? instance->Emitters[emitter].SpawnCount : 0;
	}

	EffectInstanceID ParticleWorld::FindByEntity(UUID entity) const
	{
		if (static_cast<uint64_t>(entity) == 0)
			return 0;
		for (const Instance& instance : m_Instances)
		{
			if (instance.ID != 0 && instance.Settings.Entity == entity)
				return instance.ID;
		}
		return 0;
	}

	std::vector<EffectInstanceID> ParticleWorld::GetInstances() const
	{
		std::vector<EffectInstanceID> instances;
		instances.reserve(m_InstanceCount);
		for (const Instance& instance : m_Instances)
		{
			if (instance.ID != 0)
				instances.push_back(instance.ID);
		}
		return instances;
	}

	uint32_t ParticleWorld::GetPendingCount() const
	{
		uint32_t pending = 0;
		for (const Instance& instance : m_Instances)
		{
			if (instance.ID != 0 && instance.BakeID == 0 && instance.State == ParticleInstanceState::Playing)
				pending++;
		}
		return pending;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Assets and ranges
	////////////////////////////////////////////////////////////////////////////////

	ParticleWorld::BoundAsset* ParticleWorld::AcquireAsset(const Ref<const ParticleSystemAsset>& asset)
	{
		const auto found = m_Assets.find(asset->GetBakeID());
		if (found != m_Assets.end())
		{
			found->second->Users++;
			return found->second.get();
		}
		const uint32_t emitterCount = static_cast<uint32_t>(asset->GetEmitterParams().size());
		const uint32_t curveRows = asset->GetCurveRowCount();
		const uint32_t gradientRows = asset->GetGradientRowCount();
		Scope<BoundAsset> bound = CreateScope<BoundAsset>();
		bound->BakeID = asset->GetBakeID();
		bound->Handle = asset->Handle;
		bound->Users = 1;
		bound->Seed = asset->GetData().Seed;
		bound->Spawns = asset->GetEmitterSpawns();
		bound->Parameters = asset->GetData().Parameters;
		constexpr uint32_t c_TableLimit = 1u << 24;
		if (emitterCount > 0)
		{
			bound->ParamsOffset = AllocateGrowing(m_ParamBlocks, m_Params, emitterCount, 1, c_TableLimit);
			if (bound->ParamsOffset == RangeAllocator::c_InvalidOffset)
				return nullptr;
			std::copy(asset->GetEmitterParams().begin(), asset->GetEmitterParams().end(), m_Params.begin() + bound->ParamsOffset);
		}
		if (curveRows > 0)
		{
			bound->CurveOffset = AllocateGrowing(m_CurveBlocks, m_Curves, curveRows, ParticleGPU::c_CurveSamples, c_TableLimit);
			if (bound->CurveOffset == RangeAllocator::c_InvalidOffset)
			{
				if (bound->ParamsOffset != RangeAllocator::c_InvalidOffset)
					m_ParamBlocks.Free(bound->ParamsOffset);
				return nullptr;
			}
			std::copy(asset->GetCurveRows().begin(), asset->GetCurveRows().end(), m_Curves.begin() + size_t(bound->CurveOffset) * ParticleGPU::c_CurveSamples);
		}
		if (gradientRows > 0)
		{
			bound->GradientOffset = AllocateGrowing(m_GradientBlocks, m_Gradients, gradientRows, ParticleGPU::c_CurveSamples, c_TableLimit);
			if (bound->GradientOffset == RangeAllocator::c_InvalidOffset)
			{
				if (bound->ParamsOffset != RangeAllocator::c_InvalidOffset)
					m_ParamBlocks.Free(bound->ParamsOffset);
				if (bound->CurveOffset != RangeAllocator::c_InvalidOffset)
					m_CurveBlocks.Free(bound->CurveOffset);
				return nullptr;
			}
			std::copy(asset->GetGradientRows().begin(), asset->GetGradientRows().end(),
				m_Gradients.begin() + size_t(bound->GradientOffset) * ParticleGPU::c_CurveSamples);
		}
		m_TablesVersion++;
		BoundAsset* result = bound.get();
		m_Assets.emplace(result->BakeID, std::move(bound));
		return result;
	}

	void ParticleWorld::ReleaseAsset(uint64_t bakeID)
	{
		const auto found = m_Assets.find(bakeID);
		if (found == m_Assets.end() || --found->second->Users > 0)
			return;
		const BoundAsset& bound = *found->second;
		if (bound.ParamsOffset != RangeAllocator::c_InvalidOffset)
			m_ParamBlocks.Free(bound.ParamsOffset);
		if (bound.CurveOffset != RangeAllocator::c_InvalidOffset)
			m_CurveBlocks.Free(bound.CurveOffset);
		if (bound.GradientOffset != RangeAllocator::c_InvalidOffset)
			m_GradientBlocks.Free(bound.GradientOffset);
		m_Assets.erase(found);
		m_TablesVersion++;
	}

	bool ParticleWorld::Bind(Instance& instance, const Ref<const ParticleSystemAsset>& asset)
	{
		const std::vector<ParticleEmitterSpawn>& spawns = asset->GetEmitterSpawns();
		const uint32_t emitterCount = static_cast<uint32_t>(spawns.size());
		BoundAsset* bound = AcquireAsset(asset);
		if (!bound)
			return false;
		uint32_t block = RangeAllocator::c_InvalidOffset;
		if (emitterCount > 0)
		{
			block = AllocateGrowing(m_EmitterBlocks, m_Emitters, emitterCount, 1, m_Settings.MaxInstances * ParticleGPU::c_MaxEmitters);
			if (block == RangeAllocator::c_InvalidOffset)
			{
				ReleaseAsset(bound->BakeID);
				return false;
			}
		}
		std::vector<EmitterState> emitters(emitterCount);
		for (uint32_t index = 0; index < emitterCount; index++)
		{
			if (!spawns[index].Enabled)
				continue;
			emitters[index].FirstSlot = m_Pool.Allocate(spawns[index].Capacity, ParticleGPU::c_PoolAlignment);
			if (emitters[index].FirstSlot == RangeAllocator::c_InvalidOffset)
			{
				for (uint32_t allocated = 0; allocated < index; allocated++)
				{
					if (emitters[allocated].FirstSlot != RangeAllocator::c_InvalidOffset)
						m_Pool.Free(emitters[allocated].FirstSlot);
				}
				if (block != RangeAllocator::c_InvalidOffset)
					m_EmitterBlocks.Free(block);
				ReleaseAsset(bound->BakeID);
				return false;
			}
		}

		const uint32_t slot = GetSlot(instance.ID);
		const uint32_t assetSeed = ParticleGPU::PCGHash(bound->Seed);
		for (uint32_t index = 0; index < emitterCount; index++)
		{
			ParticleGPU::GPUEmitter& emitter = m_Emitters[block + index];
			emitter = ParticleGPU::GPUEmitter();
			emitter.FirstSlot = emitters[index].FirstSlot;
			emitter.Capacity = emitters[index].FirstSlot != RangeAllocator::c_InvalidOffset ? spawns[index].Capacity : 0;
			emitter.Params = bound->ParamsOffset + index;
			emitter.Instance = slot;
			emitter.CurveBase = bound->CurveOffset != RangeAllocator::c_InvalidOffset ? bound->CurveOffset : 0;
			emitter.GradientBase = bound->GradientOffset != RangeAllocator::c_InvalidOffset ? bound->GradientOffset : 0;
			emitter.Seed = ParticleGPU::PCGHash(instance.Seed ^ assetSeed ^ ParticleGPU::PCGHash(index + 1));
			emitter.Flags = (emitter.Capacity > 0 ? ParticleGPU::c_EmitterActive : 0u) | (spawns[index].Child ? ParticleGPU::c_EmitterChild : 0u);
			emitter.FirstChild = block;
		}
		instance.BakeID = bound->BakeID;
		instance.EmitterBlock = block;
		instance.Emitters = std::move(emitters);
		for (size_t index = 0; index < ParticleGPU::c_MaxParameters; index++)
			instance.Parameters[index] = index < bound->Parameters.size() ? bound->Parameters[index].Default : glm::vec4(1.0f);
		for (const auto& [name, value] : instance.PendingParameters)
		{
			const auto found = std::find_if(bound->Parameters.begin(), bound->Parameters.end(), [&name](const ParticleParameter& parameter) { return parameter.Name == name; });
			if (found != bound->Parameters.end())
				instance.Parameters[static_cast<size_t>(found - bound->Parameters.begin())] = value;
			else
				ST_CORE_WARN("Particle effect {:016X}: no parameter \"{}\" to set", static_cast<uint64_t>(bound->Handle), name);
		}
		instance.PendingParameters.clear();
		m_TablesVersion++;
		return true;
	}

	bool ParticleWorld::Rebind(Instance& instance, const Ref<const ParticleSystemAsset>& asset)
	{
		const uint64_t previous = instance.BakeID;
		const BoundAsset* old = FindBound(previous);
		BoundAsset* bound = AcquireAsset(asset);
		if (!old || !bound)
			return false;
		const uint32_t assetSeed = ParticleGPU::PCGHash(bound->Seed);
		for (uint32_t index = 0; index < instance.Emitters.size(); index++)
		{
			ParticleGPU::GPUEmitter& emitter = m_Emitters[instance.EmitterBlock + index];
			emitter.Params = bound->ParamsOffset + index;
			emitter.CurveBase = bound->CurveOffset != RangeAllocator::c_InvalidOffset ? bound->CurveOffset : 0;
			emitter.GradientBase = bound->GradientOffset != RangeAllocator::c_InvalidOffset ? bound->GradientOffset : 0;
			emitter.Seed = ParticleGPU::PCGHash(instance.Seed ^ assetSeed ^ ParticleGPU::PCGHash(index + 1));
			emitter.Flags = (emitter.Capacity > 0 ? ParticleGPU::c_EmitterActive : 0u) | (bound->Spawns[index].Child ? ParticleGPU::c_EmitterChild : 0u);
		}
		// Parameters keep their values where the edited asset still has them by name.
		std::array<glm::vec4, ParticleGPU::c_MaxParameters> parameters {};
		for (size_t index = 0; index < ParticleGPU::c_MaxParameters; index++)
		{
			parameters[index] = index < bound->Parameters.size() ? bound->Parameters[index].Default : glm::vec4(1.0f);
			for (size_t oldIndex = 0; index < bound->Parameters.size() && oldIndex < old->Parameters.size(); oldIndex++)
			{
				if (old->Parameters[oldIndex].Name == bound->Parameters[index].Name)
					parameters[index] = instance.Parameters[oldIndex];
			}
		}
		instance.Parameters = parameters;
		instance.BakeID = bound->BakeID;
		ReleaseAsset(previous);
		m_TablesVersion++;
		return true;
	}

	void ParticleWorld::Unbind(Instance& instance, std::vector<glm::uvec2>& clearedRanges)
	{
		if (instance.BakeID == 0)
			return;
		for (size_t index = 0; index < instance.Emitters.size(); index++)
		{
			const uint32_t first = instance.Emitters[index].FirstSlot;
			if (first == RangeAllocator::c_InvalidOffset)
				continue;
			clearedRanges.push_back(glm::uvec2(first, m_Pool.GetSize(first)));
			m_Pool.Free(first);
			m_Emitters[instance.EmitterBlock + index] = ParticleGPU::GPUEmitter();
		}
		if (instance.EmitterBlock != RangeAllocator::c_InvalidOffset)
			m_EmitterBlocks.Free(instance.EmitterBlock);
		ReleaseAsset(instance.BakeID);
		instance.BakeID = 0;
		instance.EmitterBlock = RangeAllocator::c_InvalidOffset;
		instance.Emitters.clear();
		m_TablesVersion++;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Steps
	////////////////////////////////////////////////////////////////////////////////

	void ParticleWorld::Step(uint64_t step, float seconds, const ParticleAssetResolver& resolve)
	{
		ST_PROFILE_FUNCTION();
		if (IsIdle())
			return;
		// The oldest record is reused: its vectors keep their memory, so a step allocates nothing once the ring is warm (an
		// idle scene steps its empty world every fixed step).
		ParticleStepRecord& record = m_Records[m_NextRecord];
		m_NextRecord = (m_NextRecord + 1) % static_cast<uint32_t>(m_Records.size());
		m_RecordCount = std::min(m_RecordCount + 1, static_cast<uint32_t>(m_Records.size()));
		record.Step = step;
		record.Seconds = seconds;
		record.Spawns.clear();
		record.Instances.clear();
		record.Parameters.clear();
		record.ClearedRanges.assign(m_PendingCleared.begin(), m_PendingCleared.end());
		m_PendingCleared.clear();

		std::unordered_map<AssetHandle, Ref<const ParticleSystemAsset>>& resolved = m_Resolved;
		std::vector<EffectInstanceID>& finished = m_Finished;
		for (uint32_t slot = 0; slot < m_Instances.size(); slot++)
		{
			Instance& instance = m_Instances[slot];
			if (instance.ID == 0)
				continue;
			// Follow the asset: bind it once it is in, rebind it when it was replaced (an edit, a reload).
			if (instance.State == ParticleInstanceState::Playing || instance.BakeID != 0)
			{
				auto found = resolved.find(instance.Settings.Effect);
				if (found == resolved.end())
					found = resolved.emplace(instance.Settings.Effect, resolve ? resolve(instance.Settings.Effect) : nullptr).first;
				const Ref<const ParticleSystemAsset>& asset = found->second;
				if (asset && asset->GetBakeID() != instance.BakeID)
				{
					const BoundAsset* old = FindBound(instance.BakeID);
					bool sameShape = old && old->Spawns.size() == asset->GetEmitterSpawns().size();
					for (size_t index = 0; sameShape && index < old->Spawns.size(); index++)
						sameShape = old->Spawns[index].Capacity == asset->GetEmitterSpawns()[index].Capacity
							&& old->Spawns[index].Enabled == asset->GetEmitterSpawns()[index].Enabled;
					// Edited in place (the same emitters and capacities): the ranges keep their particles, the instance its times.
					// Otherwise its particles go and it plays from the start.
					if (!sameShape || !Rebind(instance, asset))
					{
						Unbind(instance, record.ClearedRanges);
						ResetTimes(instance);
						if (!Bind(instance, asset))
						{
							m_Refused++;
							ST_CORE_ERROR("Particle effect {:016X} does not fit the scene's particle budget ({} particles): it is not played",
								static_cast<uint64_t>(instance.Settings.Effect), m_Settings.MaxParticles);
							instance.State = ParticleInstanceState::Stopped;
							instance.Spawning = false;
						}
					}
				}
			}
			if (instance.BakeID == 0)
				continue;
			StepInstance(instance, slot, seconds, record);
			if (static_cast<uint64_t>(instance.Settings.Entity) == 0 && !IsAlive(instance.ID))
				finished.push_back(instance.ID);
		}
		// One-shots without an entity go once they have nothing alive.
		for (EffectInstanceID instance : finished)
			Destroy(instance);
		finished.clear();
		resolved.clear();
		record.ClearedRanges.insert(record.ClearedRanges.end(), m_PendingCleared.begin(), m_PendingCleared.end());
		m_PendingCleared.clear();
	}

	const ParticleStepRecord* ParticleWorld::FindStep(uint64_t step) const
	{
		const uint32_t size = static_cast<uint32_t>(m_Records.size());
		for (uint32_t age = 0; age < m_RecordCount; age++)
		{
			const ParticleStepRecord& record = m_Records[(m_NextRecord + size - 1 - age) % size];
			if (record.Step == step)
				return &record;
		}
		return nullptr;
	}

	uint64_t ParticleWorld::GetLatestStep() const
	{
		if (m_RecordCount == 0)
			return 0;
		const uint32_t size = static_cast<uint32_t>(m_Records.size());
		return m_Records[(m_NextRecord + size - 1) % size].Step;
	}

	void ParticleWorld::StepInstance(Instance& instance, uint32_t slot, float seconds, ParticleStepRecord& record)
	{
		const BoundAsset& bound = *FindBound(instance.BakeID);
		const bool paused = instance.State == ParticleInstanceState::Paused;
		const double instanceSpeed = std::max(0.0, double(instance.Settings.SimulationSpeed) * instance.Speed);
		const double stepSeconds = paused ? 0.0 : double(seconds) * instanceSpeed;

		// Rebase far from the origin, so that positions relative to it keep their precision.
		instance.OriginShift = glm::vec3(0.0f);
		if (glm::length(instance.Pose.Position - instance.Origin) > c_RebaseDistance)
		{
			instance.OriginShift = instance.Pose.Position - instance.Origin;
			instance.Origin = instance.Pose.Position;
		}
		if (instance.Teleported)
			instance.PreviousPose = instance.Pose;

		uint32_t flags = 0;
		if (instance.PendingClear)
		{
			flags |= ParticleGPU::c_InstanceClear;
			for (const EmitterState& emitter : instance.Emitters)
			{
				if (emitter.FirstSlot != RangeAllocator::c_InvalidOffset)
					record.ClearedRanges.push_back(glm::uvec2(emitter.FirstSlot, m_Pool.GetSize(emitter.FirstSlot)));
			}
			instance.PendingClear = false;
		}
		if (paused)
			flags |= ParticleGPU::c_InstancePaused;

		if (!paused)
		{
			const double begin = instance.Time;
			for (uint32_t index = 0; index < instance.Emitters.size(); index++)
			{
				const ParticleEmitterSpawn& spawn = bound.Spawns[index];
				EmitterState& emitter = instance.Emitters[index];
				if (emitter.FirstSlot == RangeAllocator::c_InvalidOffset)
					continue;
				if (spawn.Local)
					flags |= ParticleGPU::c_InstanceLocalSpace;
				if (!spawn.Child && instance.Spawning && stepSeconds > 0.0)
				{
					const double stepBegin = (begin - spawn.StartDelay) * spawn.Speed;
					const double stepLength = stepSeconds * spawn.Speed;
					if (stepLength > 0.0)
					{
						if (!instance.Started && spawn.Prewarm && spawn.Looping && spawn.StartDelay <= 0.0f)
							SpawnWindow(instance, index, -std::min(double(spawn.Duration), double(spawn.MaxLifetime)), 0.0, stepBegin, stepLength, record);
						const double windowBegin = std::max(stepBegin, 0.0);
						const double windowEnd = spawn.Looping ? stepBegin + stepLength : std::min(stepBegin + stepLength, double(spawn.Duration));
						if (windowEnd > windowBegin)
						{
							SpawnWindow(instance, index, windowBegin, windowEnd, stepBegin, stepLength, record);
							// Rate over distance: along the emitter's path over the step, evenly by distance.
							const float distance = glm::length(instance.Pose.Position - instance.PreviousPose.Position);
							if (distance > 0.0f)
							{
								const double cycle = spawn.Looping ? std::fmod(windowBegin, double(spawn.Duration)) : windowBegin;
								const float random = ParticleGPU::ParticleRandom(m_Emitters[instance.EmitterBlock + index].Seed,
									static_cast<uint32_t>(static_cast<int64_t>(std::floor(windowBegin / spawn.Duration))), ParticleGPU::RandomStream::SpawnRate);
								const double perMeter = std::max(0.0f, ParticleGPU::EvaluateValue(spawn.RateOverDistance, static_cast<float>(cycle / spawn.Duration),
									random, m_Curves.data() + size_t(m_Emitters[instance.EmitterBlock + index].CurveBase) * ParticleGPU::c_CurveSamples,
									instance.Parameters.data())) * instance.Settings.SpawnScale;
								if (perMeter > 0.0)
								{
									const double start = emitter.DistanceAccumulator;
									const double total = start + distance * perMeter;
									const uint32_t count = static_cast<uint32_t>(std::floor(total));
									emitter.DistanceAccumulator = total - count;
									if (count > 0)
									{
										const double step = 1.0 / (distance * perMeter);
										AddRecord(instance, index, count, static_cast<float>((1.0 - start) * step), static_cast<float>(step), false,
											begin + stepSeconds, record);
									}
								}
							}
						}
					}
				}
				if (emitter.PendingEmits > 0)
				{
					AddRecord(instance, index, emitter.PendingEmits, 1.0f, 0.0f, true, begin + stepSeconds, record);
					emitter.PendingEmits = 0;
				}
			}
			instance.Time = begin + stepSeconds;
			instance.Started = true;
		}
		instance.AliveUntil = ComputeAliveUntil(instance);

		ParticleGPU::GPUInstance gpu;
		gpu.Origin = instance.Origin;
		gpu.Seed = instance.Seed;
		gpu.Rotation = ToVector(instance.Pose.Rotation);
		gpu.Scale = instance.Pose.Scale;
		gpu.SizeScale = instance.Settings.SizeScale;
		gpu.Tint = instance.Settings.Tint;
		gpu.Brightness = instance.Settings.Brightness;
		gpu.Time = static_cast<float>(instance.Time);
		gpu.StepSeconds = static_cast<float>(stepSeconds);
		gpu.Flags = flags;
		gpu.OriginShift = instance.OriginShift;
		gpu.ParameterBase = static_cast<uint32_t>(record.Instances.size()) * ParticleGPU::c_MaxParameters;
		gpu.Velocity = seconds > 0.0f ? (instance.Pose.Position - instance.PreviousPose.Position) / seconds : glm::vec3(0.0f);
		gpu.Index = slot;
		record.Instances.push_back(gpu);
		record.Parameters.insert(record.Parameters.end(), instance.Parameters.begin(), instance.Parameters.end());

		instance.PreviousPose = instance.Pose;
		instance.Teleported = false;
	}

	void ParticleWorld::SpawnWindow(Instance& instance, uint32_t index, double begin, double end, double stepBegin, double stepLength, ParticleStepRecord& record)
	{
		const BoundAsset& bound = *FindBound(instance.BakeID);
		const ParticleEmitterSpawn& spawn = bound.Spawns[index];
		EmitterState& emitter = instance.Emitters[index];
		const ParticleGPU::GPUEmitter& gpu = m_Emitters[instance.EmitterBlock + index];
		const float* curves = m_Curves.data() + size_t(gpu.CurveBase) * ParticleGPU::c_CurveSamples;
		const double duration = spawn.Duration;
		auto toEffectTime = [&spawn](double local) { return spawn.StartDelay + local / spawn.Speed; };

		// The rate of the cycle position at the window's start (a window never spans more than a step).
		const int64_t cycle = static_cast<int64_t>(std::floor(begin / duration));
		const double position = spawn.Looping ? (begin - double(cycle) * duration) / duration : begin / duration;
		const float rateRandom = ParticleGPU::ParticleRandom(gpu.Seed, static_cast<uint32_t>(cycle), ParticleGPU::RandomStream::SpawnRate);
		const double rate = std::max(0.0f, ParticleGPU::EvaluateValue(spawn.Rate, static_cast<float>(position), rateRandom, curves, instance.Parameters.data()))
			* std::max(0.0f, instance.Settings.SpawnScale);
		if (rate > 0.0)
		{
			// Godot's fractional delta: spawn k lands where the accumulator crosses k + 1, not at the step's start.
			const double start = emitter.RateAccumulator;
			const double total = start + rate * (end - begin);
			const double whole = std::floor(total);
			emitter.RateAccumulator = total - whole;
			if (whole >= 1.0)
			{
				const uint32_t count = static_cast<uint32_t>(std::min(whole, 4294967295.0));
				const double first = begin + (1.0 - start) / rate;
				const double last = begin + (whole - start) / rate;
				AddRecord(instance, index, count, static_cast<float>((first - stepBegin) / stepLength), static_cast<float>(1.0 / (rate * stepLength)), false,
					toEffectTime(last), record);
			}
		}

		for (uint32_t burstIndex = 0; burstIndex < spawn.Bursts.size(); burstIndex++)
		{
			const ParticleBurst& burst = spawn.Bursts[burstIndex];
			const int64_t firstCycle = spawn.Looping ? static_cast<int64_t>(std::floor(begin / duration)) : 0;
			const int64_t lastCycle = spawn.Looping ? static_cast<int64_t>(std::ceil(end / duration)) - 1 : 0;
			const uint32_t burstSeed = gpu.Seed ^ ParticleGPU::PCGHash(burstIndex + 1);
			for (int64_t cycleIndex = firstCycle; cycleIndex <= lastCycle; cycleIndex++)
			{
				const double base = double(cycleIndex) * duration;
				const double firstFire = std::max(0.0, std::ceil((begin - base - burst.Time) / burst.Interval));
				for (double fire = firstFire;; fire += 1.0)
				{
					const double within = burst.Time + fire * burst.Interval;
					const double time = base + within;
					if (time >= end || within >= duration || (burst.Cycles > 0 && fire >= burst.Cycles))
						break;
					if (time < begin)
						continue;
					const uint32_t key = static_cast<uint32_t>(cycleIndex) * 4096u + static_cast<uint32_t>(fire);
					if (burst.Probability < 1.0f && ParticleGPU::ParticleRandom(burstSeed, key, ParticleGPU::RandomStream::BurstProbability) >= burst.Probability)
						continue;
					const float countRandom = ParticleGPU::ParticleRandom(burstSeed, key, ParticleGPU::RandomStream::BurstCount);
					const double count = std::max(0.0f, ParticleGPU::EvaluateValue(burst.Count, static_cast<float>(within / duration), countRandom, curves,
						instance.Parameters.data())) * std::max(0.0f, instance.Settings.SpawnScale);
					const uint32_t rounded = static_cast<uint32_t>(std::min(std::round(count), 4294967295.0));
					if (rounded > 0)
						AddRecord(instance, index, rounded, static_cast<float>((time - stepBegin) / stepLength), 0.0f, true, toEffectTime(time), record);
				}
			}
		}
	}

	void ParticleWorld::AddRecord(Instance& instance, uint32_t index, uint32_t count, float firstOffset, float offsetStep, bool burst, double lastSpawnTime,
		ParticleStepRecord& record)
	{
		EmitterState& emitter = instance.Emitters[index];
		const ParticleGPU::GPUEmitter& gpu = m_Emitters[instance.EmitterBlock + index];
		// More spawns than slots: only the last Capacity survive the ring, so the others only advance the spawn count.
		if (gpu.Capacity > 0 && count > gpu.Capacity)
		{
			const uint32_t skipped = count - gpu.Capacity;
			emitter.SpawnCount += skipped;
			firstOffset += offsetStep * static_cast<float>(skipped);
			count = gpu.Capacity;
		}
		ParticleGPU::GPUSpawnRecord spawn;
		spawn.Emitter = instance.EmitterBlock + index;
		spawn.FirstSpawn = static_cast<uint32_t>(emitter.SpawnCount);
		spawn.Count = count;
		spawn.Burst = burst ? 1u : 0u;
		spawn.FirstOffset = firstOffset;
		spawn.OffsetStep = offsetStep;
		spawn.Start = ToGPUPose(instance.PreviousPose, instance.Origin);
		spawn.End = ToGPUPose(instance.Pose, instance.Origin);
		record.Spawns.push_back(spawn);
		emitter.SpawnCount += count;
		emitter.LastSpawn = std::max(emitter.LastSpawn, lastSpawnTime);
	}

	double ParticleWorld::ComputeAliveUntil(const Instance& instance) const
	{
		const BoundAsset* bound = FindBound(instance.BakeID);
		if (!bound)
			return 0.0;
		double until = 0.0;
		for (size_t index = 0; index < instance.Emitters.size(); index++)
		{
			const EmitterState& emitter = instance.Emitters[index];
			if (emitter.LastSpawn > -1.0e29)
				until = std::max(until, emitter.LastSpawn + bound->Spawns[index].TrailingSeconds);
		}
		return until;
	}

}
