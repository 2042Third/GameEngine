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
		glm::vec3 BoundsCenter = glm::vec3(0.0f);  // In the effect's frame
		glm::vec3 BoundsExtents = glm::vec3(0.0f);
		float CullDistance = 0.0f;
		float MaxLifetime = 0.0f;  // The longest a particle lives (effect seconds)
		bool WorldSpace = false;   // An emitter leaves its particles where they spawned (their trail sweeps the bounds)
		std::vector<ParticleEmitterSpawn> Spawns;
		std::vector<ParticleParameter> Parameters;
		std::vector<std::string> EmitterNames; // For errors
	};

	namespace
	{

		constexpr uint32_t c_SlotBits = 24;
		constexpr uint32_t c_SlotMask = (1u << c_SlotBits) - 1;

		// The smallest sphere holding both (xyz: center, w: radius).
		glm::vec4 MergeSpheres(const glm::vec4& a, const glm::vec4& b)
		{
			const glm::vec3 offset = glm::vec3(b) - glm::vec3(a);
			const float distance = glm::length(offset);
			if (distance + b.w <= a.w)
				return a;
			if (distance + a.w <= b.w)
				return b;
			const float radius = 0.5f * (distance + a.w + b.w);
			return glm::vec4(glm::vec3(a) + offset * ((radius - a.w) / distance), radius);
		}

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

		// The multiple of an asset's capacities an instance's ranges take: the power of two at or above its SpawnScale (so a
		// SpawnScale that changes a little rebinds nothing), at least 1.
		uint32_t GetCapacityFactor(float spawnScale)
		{
			uint32_t factor = 1;
			while (factor < 128 && static_cast<float>(factor) < spawnScale)
				factor *= 2;
			return factor;
		}

		uint32_t ScaleCapacity(uint32_t capacity, uint32_t factor)
		{
			return static_cast<uint32_t>(std::min<uint64_t>(uint64_t(capacity) * factor, ParticleSystemAsset::c_MaxCapacity));
		}

		double Finite(double value)
		{
			return std::isfinite(value) ? value : 0.0;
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
		// The tables grow with the first binds (AllocateGrowing): a scene whose system runs without effects allocates none.
		m_Settings.RecordedSteps = std::max(m_Settings.RecordedSteps, 1u);
		m_Records.resize(m_Settings.RecordedSteps);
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

	void ParticleWorld::SetRecordedSteps(uint32_t steps)
	{
		steps = std::max(steps, 1u);
		const uint32_t size = static_cast<uint32_t>(m_Records.size());
		if (steps == size)
			return;
		// Oldest first into the new ring; the oldest records go when it shrinks below what it holds.
		const uint32_t keep = std::min(m_RecordCount, steps);
		std::vector<ParticleStepRecord> records(steps);
		for (uint32_t age = 0; age < m_RecordCount; age++)
		{
			ParticleStepRecord& record = m_Records[(m_NextRecord + size - 1 - age) % size];
			if (age < keep)
				records[keep - 1 - age] = std::move(record);
			else
				m_EvictedThrough = std::max(m_EvictedThrough, record.Step);
		}
		m_Records = std::move(records);
		m_RecordCount = keep;
		m_NextRecord = keep % steps;
		m_Settings.RecordedSteps = steps;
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
		instance.Seed = ComputeSeed(settings);
		instance.Pose = pose;
		instance.PreviousPose = pose;
		instance.HasPose = true;
		instance.Origin = pose.Position;
		instance.State = play ? ParticleInstanceState::Playing : ParticleInstanceState::Stopped;
		instance.Spawning = play;
		m_InstanceCount++;
		return instance.ID;
	}

	uint32_t ParticleWorld::ComputeSeed(const ParticleInstanceSettings& settings)
	{
		if (settings.Seed != 0)
			return settings.Seed;
		if (static_cast<uint64_t>(settings.Entity) != 0)
			return HashUUID(settings.Entity);
		return ParticleGPU::PCGHash(static_cast<uint32_t>(NextPlayAtSeed()));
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
		const bool otherSeed = settings.Seed != instance->Settings.Seed || settings.Entity != instance->Settings.Entity;
		const bool otherScale = settings.SpawnScale != instance->Settings.SpawnScale;
		instance->Settings = settings;
		if (otherScale || otherEffect)
		{
			// Retried with the new settings even where the budget refused the old ones.
			instance->RefusedBakeID = 0;
			instance->RefusedFactor = 0;
		}
		if (otherSeed && (settings.Seed != 0 || static_cast<uint64_t>(settings.Entity) != 0))
		{
			// The seed a new instance of these settings takes: the same edit gives the same particles as a fresh run.
			instance->Seed = ComputeSeed(settings);
			if (instance->BakeID != 0)
			{
				const uint32_t assetSeed = ParticleGPU::PCGHash(FindBound(instance->BakeID)->Seed);
				for (uint32_t index = 0; index < instance->Emitters.size(); index++)
					m_Emitters[instance->EmitterBlock + index].Seed = ParticleGPU::PCGHash(instance->Seed ^ assetSeed ^ ParticleGPU::PCGHash(index + 1));
				m_TablesVersion++;
			}
		}
		if (otherEffect)
		{
			// Another effect: its particles go, and it plays from the start once the new asset is in.
			Unbind(*instance, m_PendingCleared);
			ResetTimes(*instance);
			instance->LoadFailed = false;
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
		const BoundAsset* bound = FindBound(instance->BakeID);
		if (bound && !IsAlive(*instance, bound))
			ResetTimes(*instance);
		instance->State = ParticleInstanceState::Playing;
		instance->Spawning = true;
		instance->RefusedBakeID = 0;
		instance->RefusedFactor = 0;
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
		instance->RefusedBakeID = 0;
		instance->RefusedFactor = 0;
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
		if (instance->State == ParticleInstanceState::Paused || instance->Held)
		{
			Fail(outError, instance->Held ? "the effect's entity is inactive" : "the effect is paused");
			return false;
		}
		const BoundAsset* bound = FindBound(instance->BakeID);
		if (!bound)
		{
			Fail(outError, instance->LoadFailed ? "the effect's asset failed to load" : "the effect is still loading");
			return false;
		}
		if (emitter >= static_cast<int32_t>(bound->Spawns.size()) || emitter < -1)
		{
			Fail(outError, fmt::format("the effect has {} emitters (index {} asked)", bound->Spawns.size(), emitter));
			return false;
		}
		if (emitter >= 0 && bound->Spawns[static_cast<size_t>(emitter)].Child)
		{
			Fail(outError, fmt::format("the emitter \"{}\" spawns only from sub-emitter events", bound->EmitterNames[static_cast<size_t>(emitter)]));
			return false;
		}
		if (emitter >= 0 && instance->Emitters[static_cast<size_t>(emitter)].FirstSlot == RangeAllocator::c_InvalidOffset)
		{
			Fail(outError, fmt::format("the emitter \"{}\" is disabled", bound->EmitterNames[static_cast<size_t>(emitter)]));
			return false;
		}
		for (size_t index = 0; index < instance->Emitters.size(); index++)
		{
			EmitterState& state = instance->Emitters[index];
			if ((emitter < 0 || static_cast<size_t>(emitter) == index) && !bound->Spawns[index].Child && state.FirstSlot != RangeAllocator::c_InvalidOffset)
			{
				// More than its slots would only replace what this step emits: saturated at its capacity.
				state.PendingEmits = static_cast<uint32_t>(std::min<uint64_t>(uint64_t(state.PendingEmits) + count, state.Capacity));
			}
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
		if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z) || !std::isfinite(value.w))
		{
			Fail(outError, fmt::format("the value of \"{}\" is not finite", name));
			return false;
		}
		const BoundAsset* bound = FindBound(instance->BakeID);
		if (!bound)
		{
			// The latest value per name waits for the asset.
			for (auto& [pendingName, pendingValue] : instance->PendingParameters)
			{
				if (pendingName == name)
				{
					pendingValue = value;
					return true;
				}
			}
			if (instance->PendingParameters.size() >= ParticleGPU::c_MaxParameters)
			{
				Fail(outError, fmt::format("an effect has at most {} parameters (still loading)", ParticleGPU::c_MaxParameters));
				return false;
			}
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
		instance->Speed = std::clamp(speed, 0.0f, c_MaxSpeed);
		return true;
	}

	bool ParticleWorld::SetHeld(EffectInstanceID id, bool held)
	{
		Instance* instance = FindInstance(id);
		if (!instance)
			return false;
		instance->Held = held;
		return true;
	}

	bool ParticleWorld::IsHeld(EffectInstanceID id) const
	{
		const Instance* instance = FindInstance(id);
		return instance && instance->Held;
	}

	ParticleInstanceState ParticleWorld::GetState(EffectInstanceID id) const
	{
		const Instance* instance = FindInstance(id);
		return instance ? instance->State : ParticleInstanceState::Stopped;
	}

	bool ParticleWorld::IsPlaying(const Instance& instance, const BoundAsset* bound) const
	{
		if (instance.State == ParticleInstanceState::Stopped || !instance.Spawning)
			return false;
		if (!bound)
			return !instance.LoadFailed; // Loading: it starts once its asset is in
		for (const ParticleEmitterSpawn& spawn : bound->Spawns)
		{
			if (!spawn.Enabled || spawn.Child)
				continue;
			if (spawn.Looping || (instance.Time - spawn.StartDelay) * spawn.Speed < spawn.Duration)
				return true;
		}
		return false;
	}

	bool ParticleWorld::IsAlive(const Instance& instance, const BoundAsset* bound) const
	{
		return IsPlaying(instance, bound) || instance.Time < instance.AliveUntil;
	}

	bool ParticleWorld::IsPlaying(EffectInstanceID id) const
	{
		const Instance* instance = FindInstance(id);
		return instance && IsPlaying(*instance, FindBound(instance->BakeID));
	}

	bool ParticleWorld::IsAlive(EffectInstanceID id) const
	{
		const Instance* instance = FindInstance(id);
		return instance && IsAlive(*instance, FindBound(instance->BakeID));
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

	bool ParticleWorld::GetCullBounds(uint32_t slot, ParticleCullBounds& outBounds) const
	{
		if (slot >= m_Instances.size() || m_Instances[slot].ID == 0 || m_Instances[slot].BakeID == 0)
			return false;
		const Instance& instance = m_Instances[slot];
		const BoundAsset* bound = FindBound(instance.BakeID);
		if (!bound)
			return false;
		glm::vec4 sphere = GetBoundsSphere(instance.Pose, *bound);
		// World-space particles stay where they spawned: the bounds swept over the latest lifetimes hold the trail.
		if (bound->WorldSpace && instance.HasTrail)
			sphere = MergeSpheres(sphere, MergeSpheres(instance.Trail[0], instance.Trail[1]));
		outBounds.Center = glm::vec3(sphere);
		outBounds.Radius = sphere.w;
		outBounds.CullDistance = instance.Settings.CullDistance > 0.0f ? instance.Settings.CullDistance : bound->CullDistance;
		return true;
	}

	bool ParticleWorld::GetDrawnPose(uint32_t slot, float stepAlpha, ParticlePose& outPose) const
	{
		if (slot >= m_Instances.size() || m_Instances[slot].ID == 0 || !m_Instances[slot].HasStepPoses)
			return false;
		const Instance& instance = m_Instances[slot];
		const float alpha = std::isfinite(stepAlpha) ? std::clamp(stepAlpha, 0.0f, 1.0f) : 1.0f;
		outPose.Position = glm::mix(instance.StepStartPose.Position, instance.StepEndPose.Position, alpha);
		outPose.Rotation = glm::slerp(instance.StepStartPose.Rotation, instance.StepEndPose.Rotation, alpha);
		outPose.Scale = glm::mix(instance.StepStartPose.Scale, instance.StepEndPose.Scale, alpha);
		return true;
	}

	glm::vec4 ParticleWorld::GetBoundsSphere(const ParticlePose& pose, const BoundAsset& bound)
	{
		return glm::vec4(pose.Position + pose.Rotation * (bound.BoundsCenter * pose.Scale), glm::length(bound.BoundsExtents * glm::abs(pose.Scale)));
	}

	void ParticleWorld::SweepBounds(Instance& instance, const BoundAsset& bound)
	{
		// Two spheres, each swept over at least a lifetime once full: the newer one grows from where it started, and when it
		// covers a lifetime it becomes the older and a new one starts. Together they hold every pose of the latest lifetime.
		const glm::vec4 sphere = GetBoundsSphere(instance.Pose, bound);
		if (!instance.HasTrail || instance.Teleported)
		{
			instance.Trail = { sphere, sphere };
			instance.TrailStart = instance.Time;
			instance.HasTrail = true;
			return;
		}
		instance.Trail[1] = MergeSpheres(instance.Trail[1], sphere);
		if (instance.Time - instance.TrailStart >= double(bound.MaxLifetime))
		{
			instance.Trail[0] = instance.Trail[1];
			instance.Trail[1] = sphere;
			instance.TrailStart = instance.Time;
		}
	}

	void ParticleWorld::RequestDensity(uint64_t deviceFrame, float density)
	{
		density = std::isfinite(density) ? std::clamp(density, 0.0f, 1.0f) : 1.0f;
		if (!m_DensityRequested || deviceFrame != m_DensityFrame)
		{
			m_DensityRequested = true;
			m_DensityFrame = deviceFrame;
			m_Density = density;
			return;
		}
		m_Density = std::max(m_Density, density);
	}

	uint32_t ParticleWorld::GetPendingCount() const
	{
		uint32_t pending = 0;
		for (const Instance& instance : m_Instances)
		{
			if (instance.ID != 0 && instance.BakeID == 0 && !instance.LoadFailed && instance.State == ParticleInstanceState::Playing)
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
		bound->BoundsCenter = asset->GetData().BoundsCenter;
		bound->BoundsExtents = asset->GetData().BoundsExtents;
		bound->CullDistance = asset->GetData().CullDistance;
		bound->MaxLifetime = asset->GetMaxLifetime();
		bound->WorldSpace = false;
		for (const ParticleEmitterSpawn& spawn : asset->GetEmitterSpawns())
			bound->WorldSpace = bound->WorldSpace || !spawn.Local;
		bound->Spawns = asset->GetEmitterSpawns();
		bound->Parameters = asset->GetData().Parameters;
		bound->EmitterNames.clear();
		for (const ParticleEmitterData& emitter : asset->GetData().Emitters)
			bound->EmitterNames.push_back(emitter.Name);
		constexpr uint32_t c_TableLimit = 1u << 24;
		if (emitterCount > 0)
		{
			bound->ParamsOffset = AllocateGrowing(m_ParamBlocks, m_Params, emitterCount, 1, c_TableLimit);
			if (bound->ParamsOffset == RangeAllocator::c_InvalidOffset)
				return nullptr;
			std::copy(asset->GetEmitterParams().begin(), asset->GetEmitterParams().end(), m_Params.begin() + bound->ParamsOffset);
			m_ParamTextures.resize(m_Params.size());
			for (uint32_t emitter = 0; emitter < emitterCount && emitter < bound->Spawns.size(); emitter++)
			{
				const ParticleEmitterSpawn& spawn = bound->Spawns[emitter];
				m_ParamTextures[bound->ParamsOffset + emitter] = { spawn.Texture, spawn.NormalMap };
			}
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

	bool ParticleWorld::Bind(Instance& instance, const Ref<const ParticleSystemAsset>& asset, uint32_t factor)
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
			emitters[index].Capacity = ScaleCapacity(spawns[index].Capacity, factor);
			emitters[index].FirstSlot = m_Pool.Allocate(emitters[index].Capacity, ParticleGPU::c_PoolAlignment);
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
			emitter.Capacity = emitters[index].FirstSlot != RangeAllocator::c_InvalidOffset ? emitters[index].Capacity : 0;
			emitter.Params = bound->ParamsOffset + index;
			emitter.Instance = slot;
			emitter.CurveBase = bound->CurveOffset != RangeAllocator::c_InvalidOffset ? bound->CurveOffset : 0;
			emitter.GradientBase = bound->GradientOffset != RangeAllocator::c_InvalidOffset ? bound->GradientOffset : 0;
			emitter.Seed = ParticleGPU::PCGHash(instance.Seed ^ assetSeed ^ ParticleGPU::PCGHash(index + 1));
			emitter.Flags = (emitter.Capacity > 0 ? ParticleGPU::c_EmitterActive : 0u) | (spawns[index].Child ? ParticleGPU::c_EmitterChild : 0u);
			emitter.FirstChild = block;
		}
		instance.BakeID = bound->BakeID;
		instance.CapacityFactor = factor;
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

	const ParticleAssetResolution& ParticleWorld::Resolve(AssetHandle handle, const ParticleAssetResolver& resolve)
	{
		for (const auto& [resolvedHandle, resolution] : m_Resolved)
		{
			if (resolvedHandle == handle)
				return resolution;
		}
		m_Resolved.emplace_back(handle, resolve ? resolve(handle) : ParticleAssetResolution());
		return m_Resolved.back().second;
	}

	bool ParticleWorld::FollowAsset(Instance& instance, const ParticleAssetResolution& resolution, ParticleStepRecord& record)
	{
		const bool oneShot = static_cast<uint64_t>(instance.Settings.Entity) == 0;
		const Ref<const ParticleSystemAsset>& asset = resolution.Asset;
		if (!asset)
		{
			// A failed asset is reported once; a one-shot of it goes, an entity's instance waits for its asset or settings to
			// change (an edit, a reload).
			if (resolution.Failed && instance.BakeID == 0)
			{
				if (!instance.LoadFailed)
				{
					ST_CORE_ERROR("Particle effect {:016X} failed to load: its instances do not play", static_cast<uint64_t>(instance.Settings.Effect));
					instance.LoadFailed = true;
				}
				return !oneShot;
			}
			return true;
		}
		instance.LoadFailed = false;
		const uint32_t factor = GetCapacityFactor(instance.Settings.SpawnScale);
		const bool otherAsset = asset->GetBakeID() != instance.BakeID;
		if (!otherAsset && factor <= instance.CapacityFactor)
			return true;
		if (asset->GetBakeID() == instance.RefusedBakeID && factor >= instance.RefusedFactor)
			return !oneShot;

		// Edited in place (the same emitters and capacities, room enough): the ranges keep their particles, the instance its
		// times. More room for the same asset: new ranges, its times kept. Otherwise its particles go and it plays from the
		// start.
		const BoundAsset* old = FindBound(instance.BakeID);
		bool sameShape = otherAsset && factor <= instance.CapacityFactor && old && old->Spawns.size() == asset->GetEmitterSpawns().size();
		for (size_t index = 0; sameShape && index < old->Spawns.size(); index++)
			sameShape = old->Spawns[index].Capacity == asset->GetEmitterSpawns()[index].Capacity
				&& old->Spawns[index].Enabled == asset->GetEmitterSpawns()[index].Enabled;
		if (sameShape && Rebind(instance, asset))
			return true;
		const uint32_t bindFactor = otherAsset ? factor : std::max(factor, instance.CapacityFactor);
		Unbind(instance, record.ClearedRanges);
		if (otherAsset)
			ResetTimes(instance);
		if (Bind(instance, asset, bindFactor))
			return true;
		m_Refused++;
		instance.RefusedBakeID = asset->GetBakeID();
		instance.RefusedFactor = bindFactor;
		ST_CORE_ERROR("Particle effect {:016X} does not fit the scene's particle budget ({} particles): it is not played",
			static_cast<uint64_t>(instance.Settings.Effect), m_Settings.MaxParticles);
		instance.State = ParticleInstanceState::Stopped;
		instance.Spawning = false;
		return !oneShot;
	}

	void ParticleWorld::Step(uint64_t step, float seconds, const ParticleAssetResolver& resolve)
	{
		ST_PROFILE_FUNCTION();
		m_Ended.clear();
		if (IsIdle())
			return;
		// The oldest record is reused: its vectors keep their memory, so a step allocates nothing once the ring is warm.
		ParticleStepRecord& record = m_Records[m_NextRecord];
		if (m_RecordCount == m_Records.size())
			m_EvictedThrough = std::max(m_EvictedThrough, record.Step);
		m_NextRecord = (m_NextRecord + 1) % static_cast<uint32_t>(m_Records.size());
		m_RecordCount = std::min(m_RecordCount + 1, static_cast<uint32_t>(m_Records.size()));
		record.Step = step;
		record.Seconds = seconds;
		record.Spawns.clear();
		record.Instances.clear();
		record.Parameters.clear();
		record.ClearedRanges.assign(m_PendingCleared.begin(), m_PendingCleared.end());
		m_PendingCleared.clear();

		for (uint32_t slot = 0; slot < m_Instances.size(); slot++)
		{
			Instance& instance = m_Instances[slot];
			if (instance.ID == 0)
				continue;
			// Every instance follows its asset, playing or not: Emit reaches a stopped one, Play starts at once.
			if (!FollowAsset(instance, Resolve(instance.Settings.Effect, resolve), record))
			{
				m_Finished.push_back(instance.ID);
				continue;
			}
			const BoundAsset* bound = FindBound(instance.BakeID);
			if (!bound)
				continue;
			bool pendingEmits = false;
			for (const EmitterState& emitter : instance.Emitters)
				pendingEmits = pendingEmits || emitter.PendingEmits > 0;
			if (instance.PendingClear || pendingEmits || IsAlive(instance, bound))
				StepInstance(instance, *bound, slot, seconds, record);
			else
			{
				// Nothing to simulate: no record (the GPU holds nothing of it), and the next step starts its path here.
				instance.PreviousPose = instance.Pose;
				instance.Teleported = false;
			}
			const bool alive = IsAlive(instance, bound);
			if (instance.WasAlive && !alive)
				m_Ended.push_back(instance.ID);
			instance.WasAlive = alive;
			// One-shots without an entity go once they have nothing alive.
			if (static_cast<uint64_t>(instance.Settings.Entity) == 0 && !alive)
				m_Finished.push_back(instance.ID);
		}
		for (EffectInstanceID instance : m_Finished)
			Destroy(instance);
		m_Finished.clear();
		m_Resolved.clear();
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

	void ParticleWorld::StepInstance(Instance& instance, const BoundAsset& bound, uint32_t slot, float seconds, ParticleStepRecord& record)
	{
		const bool paused = instance.State == ParticleInstanceState::Paused || instance.Held;
		const double instanceSpeed = std::clamp(double(instance.Settings.SimulationSpeed) * instance.Speed, 0.0, double(c_MaxSpeed));
		const double stepSeconds = paused || !std::isfinite(instanceSpeed) ? 0.0 : double(seconds) * instanceSpeed;

		// Rebase far from the origin, so that positions relative to it keep their precision.
		instance.OriginShift = glm::vec3(0.0f);
		if (glm::length(instance.Pose.Position - instance.Origin) > c_RebaseDistance)
		{
			instance.OriginShift = instance.Pose.Position - instance.Origin;
			instance.Origin = instance.Pose.Position;
		}
		if (instance.Teleported)
			instance.PreviousPose = instance.Pose;
		// The step's poses: renderers draw between them (GetDrawnPose), as the scene draws its entities.
		instance.StepStartPose = instance.PreviousPose;
		instance.StepEndPose = instance.Pose;
		instance.HasStepPoses = true;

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
		for (uint32_t index = 0; index < instance.Emitters.size(); index++)
		{
			if (bound.Spawns[index].Local && instance.Emitters[index].FirstSlot != RangeAllocator::c_InvalidOffset)
				flags |= ParticleGPU::c_InstanceLocalSpace;
		}

		if (!paused)
		{
			const double begin = instance.Time;
			for (uint32_t index = 0; index < instance.Emitters.size(); index++)
			{
				const ParticleEmitterSpawn& spawn = bound.Spawns[index];
				EmitterState& emitter = instance.Emitters[index];
				if (emitter.FirstSlot == RangeAllocator::c_InvalidOffset)
					continue;
				if (!spawn.Child && instance.Spawning && stepSeconds > 0.0 && spawn.Duration > 0.0f)
				{
					const double stepBegin = (begin - spawn.StartDelay) * spawn.Speed;
					const double stepLength = stepSeconds * spawn.Speed;
					if (stepLength > 0.0)
					{
						if (!instance.Started && spawn.Prewarm && spawn.Looping && spawn.StartDelay <= 0.0f)
							SpawnWindow(instance, bound, index, -std::min(double(spawn.Duration), double(spawn.MaxLifetime)), 0.0, stepBegin, stepLength, record);
						const double windowBegin = std::max(stepBegin, 0.0);
						const double windowEnd = spawn.Looping ? stepBegin + stepLength : std::min(stepBegin + stepLength, double(spawn.Duration));
						if (windowEnd > windowBegin)
						{
							SpawnWindow(instance, bound, index, windowBegin, windowEnd, stepBegin, stepLength, record);
							// Rate over distance: along the emitter's path over the step, evenly by distance.
							const float distance = glm::length(instance.Pose.Position - instance.PreviousPose.Position);
							if (distance > 0.0f && std::isfinite(distance))
							{
								const double cycle = spawn.Looping ? std::fmod(windowBegin, double(spawn.Duration)) : windowBegin;
								const float random = ParticleGPU::ParticleRandom(m_Emitters[instance.EmitterBlock + index].Seed,
									static_cast<uint32_t>(static_cast<int64_t>(std::floor(windowBegin / spawn.Duration))), ParticleGPU::RandomStream::SpawnRate);
								const double perMeter = Finite(std::max(0.0f, ParticleGPU::EvaluateValue(spawn.RateOverDistance, static_cast<float>(cycle / spawn.Duration),
									random, m_Curves.data() + size_t(m_Emitters[instance.EmitterBlock + index].CurveBase) * ParticleGPU::c_CurveSamples,
									instance.Parameters.data())) * std::max(0.0f, instance.Settings.SpawnScale) * m_Density);
								if (perMeter > 0.0)
								{
									const double start = emitter.DistanceAccumulator;
									const double total = start + distance * perMeter;
									const double whole = std::floor(total);
									emitter.DistanceAccumulator = total - whole;
									if (whole >= 1.0)
									{
										const uint32_t count = static_cast<uint32_t>(std::min(whole, 4294967295.0));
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
		instance.AliveUntil = ComputeAliveUntil(instance, bound);
		SweepBounds(instance, bound);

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

	void ParticleWorld::SpawnWindow(Instance& instance, const BoundAsset& bound, uint32_t index, double begin, double end, double stepBegin, double stepLength,
		ParticleStepRecord& record)
	{
		const ParticleEmitterSpawn& spawn = bound.Spawns[index];
		EmitterState& emitter = instance.Emitters[index];
		const ParticleGPU::GPUEmitter& gpu = m_Emitters[instance.EmitterBlock + index];
		const float* curves = m_Curves.data() + size_t(gpu.CurveBase) * ParticleGPU::c_CurveSamples;
		const double duration = spawn.Duration;
		const float spawnScale = std::max(0.0f, instance.Settings.SpawnScale);
		auto toEffectTime = [&spawn](double local) { return spawn.StartDelay + local / spawn.Speed; };

		// The rate of the cycle position at the window's start (a window never spans more than a step).
		const int64_t cycle = static_cast<int64_t>(std::floor(begin / duration));
		const double position = spawn.Looping ? (begin - double(cycle) * duration) / duration : begin / duration;
		const float rateRandom = ParticleGPU::ParticleRandom(gpu.Seed, static_cast<uint32_t>(cycle), ParticleGPU::RandomStream::SpawnRate);
		// The renderers' effects density thins what the rate spawns (RequestDensity); bursts below keep their counts.
		const double rate = Finite(std::max(0.0f, ParticleGPU::EvaluateValue(spawn.Rate, static_cast<float>(position), rateRandom, curves, instance.Parameters.data()))
			* spawnScale * m_Density);
		if (rate > 0.0)
		{
			// Godot's fractional delta: spawn k lands where the accumulator crosses k + 1, not at the step's start.
			const double start = emitter.RateAccumulator;
			const double total = start + rate * (end - begin);
			const double whole = std::floor(total);
			emitter.RateAccumulator = Finite(total - whole);
			if (whole >= 1.0)
			{
				const uint32_t count = static_cast<uint32_t>(std::min(whole, 4294967295.0));
				const double first = begin + (1.0 - start) / rate;
				const double last = begin + (whole - start) / rate;
				AddRecord(instance, index, count, static_cast<float>((first - stepBegin) / stepLength), static_cast<float>(1.0 / (rate * stepLength)), false,
					toEffectTime(last), record);
			}
		}

		// Bursts. Only the newest fires can matter: those older than the longest lifetime before the window's end are dead by
		// then, and beyond Capacity particles the ring keeps only the newest. So fires are found from the window's end
		// backwards (at most c_MaxBurstFiresPerStep a burst, whatever the speeds) and recorded oldest first; the others never
		// spawn. Random numbers are keyed by the cycle and the fire within it.
		const double oldest = std::max(begin, end - double(spawn.MaxLifetime));
		const uint32_t capacity = std::max(gpu.Capacity, 1u);
		for (uint32_t burstIndex = 0; burstIndex < spawn.Bursts.size(); burstIndex++)
		{
			const ParticleBurst& burst = spawn.Bursts[burstIndex];
			if (!(burst.Interval > 0.0f))
				continue;
			const int64_t firstCycle = spawn.Looping ? static_cast<int64_t>(std::floor(oldest / duration)) : 0;
			const int64_t lastCycle = spawn.Looping ? static_cast<int64_t>(std::ceil(end / duration)) - 1 : 0;
			const uint32_t burstSeed = gpu.Seed ^ ParticleGPU::PCGHash(burstIndex + 1);
			m_BurstFires.clear();
			uint64_t kept = 0;
			uint32_t considered = 0;
			for (int64_t cycleIndex = lastCycle; cycleIndex >= firstCycle && kept < capacity && considered < c_MaxBurstFiresPerStep; cycleIndex--)
			{
				const double base = double(cycleIndex) * duration;
				// Fires k at base + Time + k * Interval in [oldest, end), within the cycle and its Cycles.
				const double lowFire = std::max(0.0, std::ceil((oldest - base - burst.Time) / burst.Interval));
				double highFire = std::min(std::ceil((end - base - burst.Time) / burst.Interval), std::ceil((duration - burst.Time) / burst.Interval)) - 1.0;
				if (burst.Cycles > 0)
					highFire = std::min(highFire, double(burst.Cycles) - 1.0);
				const uint32_t cycleSeed = burstSeed ^ ParticleGPU::PCGHash(static_cast<uint32_t>(cycleIndex));
				for (double fire = highFire; fire >= lowFire && kept < capacity && considered < c_MaxBurstFiresPerStep; fire -= 1.0)
				{
					considered++;
					const double within = burst.Time + fire * burst.Interval;
					const double time = base + within;
					if (time >= end || time < oldest || within >= duration)
						continue;
					const uint32_t key = static_cast<uint32_t>(fire);
					if (burst.Probability < 1.0f && ParticleGPU::ParticleRandom(cycleSeed, key, ParticleGPU::RandomStream::BurstProbability) >= burst.Probability)
						continue;
					const float countRandom = ParticleGPU::ParticleRandom(cycleSeed, key, ParticleGPU::RandomStream::BurstCount);
					const double count = Finite(std::max(0.0f, ParticleGPU::EvaluateValue(burst.Count, static_cast<float>(within / duration), countRandom, curves,
						instance.Parameters.data())) * spawnScale);
					const uint32_t rounded = static_cast<uint32_t>(std::min(std::round(count), 4294967295.0));
					if (rounded == 0)
						continue;
					m_BurstFires.push_back({ time, rounded });
					kept += rounded;
				}
			}
			for (auto fire = m_BurstFires.rbegin(); fire != m_BurstFires.rend(); ++fire)
				AddRecord(instance, index, fire->Count, static_cast<float>((fire->Time - stepBegin) / stepLength), 0.0f, true, toEffectTime(fire->Time), record);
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
		spawn.FirstRingSlot = gpu.Capacity > 0 ? static_cast<uint32_t>(emitter.SpawnCount % gpu.Capacity) : 0;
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

	double ParticleWorld::ComputeAliveUntil(const Instance& instance, const BoundAsset& bound) const
	{
		double until = 0.0;
		for (size_t index = 0; index < instance.Emitters.size(); index++)
		{
			const EmitterState& emitter = instance.Emitters[index];
			if (emitter.LastSpawn > -1.0e29)
				until = std::max(until, emitter.LastSpawn + bound.Spawns[index].TrailingSeconds);
		}
		return until;
	}

}
