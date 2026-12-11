#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/Base.h"
#include "Strata/Core/RangeAllocator.h"
#include "Strata/Core/UUID.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/VFX/ParticleSceneGPU.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Strata
{

	class ParticleSystemAsset;
	class Scene;

	// Budgets of a scene's particles (the project's VFX.Limits section sets them).
	struct ParticleWorldSettings
	{
		uint32_t MaxParticles = 1u << 20; // Pool slots of all instances together
		uint32_t MaxInstances = 4096;     // Effect instances at once
		uint32_t RecordedSteps = 8;       // Steps of records kept for the GPU to catch up (ParticleWorld::FindStep)
	};

	// Where an effect is at a step's end, in world space.
	struct ParticlePose
	{
		glm::vec3 Position = glm::vec3(0.0f);
		glm::quat Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		glm::vec3 Scale = glm::vec3(1.0f);

		bool operator==(const ParticlePose&) const = default;
	};

	// What an instance plays and how (a ParticleSystem component's properties, or PlayAt's).
	struct ParticleInstanceSettings
	{
		AssetHandle Effect = UUID::Null();
		UUID Entity = UUID::Null(); // The entity it belongs to (Null for PlayAt)
		uint32_t Seed = 0;          // 0: from the entity (or the scene's play-at count)
		float SimulationSpeed = 1.0f;
		float SpawnScale = 1.0f;
		float SizeScale = 1.0f;
		glm::vec4 Tint = glm::vec4(1.0f);
		float Brightness = 1.0f;

		bool operator==(const ParticleInstanceSettings&) const = default;
	};

	enum class ParticleInstanceState : uint8_t
	{
		Stopped = 0, // Not spawning (its particles may still live)
		Playing,
		Paused       // Its time and particles hold still
	};

	// The records of one fixed step, which the GPU simulation replays in order (V1's ParticleSceneGPU): it simulates steps
	// it has not yet simulated from these, so any grouping of steps into frames gives the same particles.
	struct ParticleStepRecord
	{
		uint64_t Step = 0;     // The scene's fixed step count after it
		float Seconds = 0.0f;  // The scene's fixed step
		std::vector<ParticleGPU::GPUSpawnRecord> Spawns;
		std::vector<ParticleGPU::GPUInstance> Instances; // Every instance with emitters, as of the step's end (Index: its slot)
		std::vector<glm::vec4> Parameters;                // c_MaxParameters per entry of Instances (GPUInstance::ParameterBase)
		std::vector<glm::uvec2> ClearedRanges;            // Pool ranges (first slot, count) that hold no particle from this step on
	};

	// Loaded effect assets by handle; null while one is loading (or is not a particle system). Called once per handle per step.
	using ParticleAssetResolver = std::function<Ref<const ParticleSystemAsset>(AssetHandle)>;

	// The CPU bookkeeping of a scene's particle effects (it lives in the scene's registry context): effect instances, their
	// times and play states, the spawns of every step (rates with fractional offsets, rate over distance, bursts, prewarm,
	// script emits), the pool ranges of their emitters (RangeAllocator; spawn index i of an emitter is slot FirstSlot +
	// i % Capacity) and the scene's tables of emitter parameters, curve and gradient rows. Nothing here touches the GPU or
	// reads it back: whether an effect plays or lives is answered from its timings, so it is exact headless too.
	// Deterministic: the same steps, poses and calls give the same records. Main thread only, like the scene.
	class ParticleWorld
	{
	public:
		// Instances further from their origin than this are rebased (GPUInstance::OriginShift).
		static constexpr float c_RebaseDistance = 1024.0f;

		explicit ParticleWorld(ParticleWorldSettings settings = {});
		~ParticleWorld();
		ParticleWorld(ParticleWorld&&) noexcept;
		ParticleWorld& operator=(ParticleWorld&&) noexcept;
		ParticleWorld(const ParticleWorld&) = delete;
		ParticleWorld& operator=(const ParticleWorld&) = delete;

		// The scene's world, or null before any effect played in it; Ensure makes it.
		static ParticleWorld* Find(Scene& scene);
		static ParticleWorld& Ensure(Scene& scene);

		const ParticleWorldSettings& GetSettings() const { return m_Settings; }

		//////////////////////////////////////////////////////////////////////////
		// Instances
		//////////////////////////////////////////////////////////////////////////

		// A new instance at `pose`, playing or stopped; 0 (with the reason) beyond the instance budget or for no effect.
		EffectInstanceID Create(const ParticleInstanceSettings& settings, const ParticlePose& pose, bool play, std::string* outError = nullptr);
		// Removes it at once with its particles (their ranges are cleared at the next step).
		bool Destroy(EffectInstanceID instance);
		bool Exists(EffectInstanceID instance) const;

		// Changed properties take effect at the next step; another effect asset restarts the instance.
		bool SetSettings(EffectInstanceID instance, const ParticleInstanceSettings& settings);
		const ParticleInstanceSettings* GetInstanceSettings(EffectInstanceID instance) const;
		// The pose at the coming step's end; `teleport` (or the first pose) moves without a path: no rate over distance and
		// no spawns along the way.
		bool SetPose(EffectInstanceID instance, const ParticlePose& pose, bool teleport = false);

		// Play: from the start when stopped and finished, else resumes (a stopped one spawns again). Stop with clear removes
		// its particles at the next step. Restart clears and plays from the start (start delay and prewarm included).
		bool Play(EffectInstanceID instance);
		bool Stop(EffectInstanceID instance, bool clear);
		bool Pause(EffectInstanceID instance);
		bool Restart(EffectInstanceID instance);
		// `count` particles at the next step's end from one emitter (-1: each), playing or not. False for an emitter the
		// effect lacks (once loaded) or a paused instance.
		bool Emit(EffectInstanceID instance, uint32_t count, int32_t emitter, std::string* outError = nullptr);
		// A parameter by name: applied at once when the asset is in, else once it loads (a name it lacks is dropped then,
		// with a log line). False with the reason for a loaded asset without the parameter.
		bool SetParameter(EffectInstanceID instance, std::string_view name, const glm::vec4& value, std::string* outError = nullptr);
		// Times the effect's time on top of the settings' SimulationSpeed; at least 0.
		bool SetSpeed(EffectInstanceID instance, float speed);

		ParticleInstanceState GetState(EffectInstanceID instance) const;
		// Spawning or about to (start delay, asset loading). Exact from the CPU's timings.
		bool IsPlaying(EffectInstanceID instance) const;
		// Playing, or particles (or their children) may still be alive.
		bool IsAlive(EffectInstanceID instance) const;
		// The instance's time (seconds of the effect's time since it played), and whether its asset is in.
		double GetTime(EffectInstanceID instance) const;
		bool IsLoaded(EffectInstanceID instance) const;
		// Spawns so far of one emitter, or 0.
		uint64_t GetSpawnCount(EffectInstanceID instance, uint32_t emitter) const;
		// The instance whose entity is `entity`, or 0.
		EffectInstanceID FindByEntity(UUID entity) const;
		// Every instance, in slot order.
		std::vector<EffectInstanceID> GetInstances() const;
		// The scene's play-at count (one-shots' seeds come from it).
		uint64_t NextPlayAtSeed() { return ++m_PlayAtCount; }

		//////////////////////////////////////////////////////////////////////////
		// Steps
		//////////////////////////////////////////////////////////////////////////

		// One fixed step of `seconds`: binds loaded assets, advances times, counts spawns and records the step. `step` is the
		// scene's fixed step count after it. An idle world (IsIdle) records nothing and returns at once.
		void Step(uint64_t step, float seconds, const ParticleAssetResolver& resolve);
		// No instance and no pool range left to clear: a step has nothing to do, so it records no step (FindStep finds none;
		// the GPU has nothing to simulate) and a scene without effects pays nothing per fixed step.
		bool IsIdle() const { return m_InstanceCount == 0 && m_PendingCleared.empty(); }

		// The records of a recent step, or null once it left the ring (the GPU then catches up: ParticleSceneGPU). Valid until
		// the next Step, which reuses the oldest record (its vectors keep their memory, so steps allocate nothing once warm).
		const ParticleStepRecord* FindStep(uint64_t step) const;
		// The newest recorded step (0: none yet).
		uint64_t GetLatestStep() const;

		// The scene's tables (indices of GPUEmitter, GPUEmitterParams, rows), changing only when GetTablesVersion does.
		const std::vector<ParticleGPU::GPUEmitter>& GetEmitters() const { return m_Emitters; }
		const std::vector<ParticleGPU::GPUEmitterParams>& GetParams() const { return m_Params; }
		const std::vector<float>& GetCurveRows() const { return m_Curves; }
		const std::vector<glm::vec4>& GetGradientRows() const { return m_Gradients; }
		uint64_t GetTablesVersion() const { return m_TablesVersion; }
		// Pool slots the GPU must hold (the highest end of any range so far).
		uint32_t GetPoolSize() const { return m_Pool.GetHighWaterMark(); }

		// Counts for statistics: instances, those waiting for their assets, pool slots allocated, instances refused for want
		// of room.
		uint32_t GetInstanceCount() const { return m_InstanceCount; }
		uint32_t GetPendingCount() const;
		uint32_t GetAllocatedParticles() const { return m_Pool.GetUsedUnits(); }
		uint64_t GetRefusedCount() const { return m_Refused; }

	private:
		struct EmitterState
		{
			uint64_t SpawnCount = 0;
			double RateAccumulator = 0.0;
			double DistanceAccumulator = 0.0;
			double LastSpawn = -1.0e30; // Effect time of its latest spawn
			uint32_t FirstSlot = RangeAllocator::c_InvalidOffset;
			uint32_t PendingEmits = 0;
		};

		// The scene's copy of an asset's baked form: its params and rows in the scene's tables, its spawn settings.
		struct BoundAsset;

		struct Instance
		{
			EffectInstanceID ID = 0;
			ParticleInstanceSettings Settings;
			uint32_t Seed = 0;
			ParticleInstanceState State = ParticleInstanceState::Stopped;
			bool Spawning = false;    // Stop ends spawning; Play starts it
			bool PendingClear = false;
			bool Started = false;     // Has stepped since it last (re)started: prewarm runs at the first step
			bool HasPose = false;
			bool Teleported = true;
			float Speed = 1.0f;       // Scripts' speed (SetSpeed)
			double Time = 0.0;        // Effect seconds since it (re)started
			double AliveUntil = 0.0;  // Effect time until which its particles may live
			ParticlePose Pose;
			ParticlePose PreviousPose;
			glm::vec3 Origin = glm::vec3(0.0f);
			glm::vec3 OriginShift = glm::vec3(0.0f);
			uint64_t BakeID = 0;       // The bound asset's (0: none)
			uint32_t EmitterBlock = RangeAllocator::c_InvalidOffset;
			std::vector<EmitterState> Emitters;
			std::array<glm::vec4, ParticleGPU::c_MaxParameters> Parameters {};
			std::vector<std::pair<std::string, glm::vec4>> PendingParameters;
		};

		Instance* FindInstance(EffectInstanceID instance);
		const Instance* FindInstance(EffectInstanceID instance) const;
		const BoundAsset* FindBound(uint64_t bakeID) const;
		// Binds the instance to a loaded asset (allocating its emitters and pool ranges); false when there is no room.
		bool Bind(Instance& instance, const Ref<const ParticleSystemAsset>& asset);
		// Moves a bound instance to an edited asset of the same emitters and capacities, keeping its ranges and times.
		bool Rebind(Instance& instance, const Ref<const ParticleSystemAsset>& asset);
		void Unbind(Instance& instance, std::vector<glm::uvec2>& clearedRanges);
		BoundAsset* AcquireAsset(const Ref<const ParticleSystemAsset>& asset);
		void ReleaseAsset(uint64_t bakeID);
		void ResetTimes(Instance& instance);
		void StepInstance(Instance& instance, uint32_t slot, float seconds, ParticleStepRecord& record);
		// Spawns of an emitter over its local time [begin, end) (rate and bursts) as records, with offsets as fractions of the
		// step, which spans local times [stepBegin, stepBegin + stepLength).
		void SpawnWindow(Instance& instance, uint32_t emitter, double begin, double end, double stepBegin, double stepLength, ParticleStepRecord& record);
		void AddRecord(Instance& instance, uint32_t emitter, uint32_t count, float firstOffset, float offsetStep, bool burst, double lastSpawnTime,
			ParticleStepRecord& record);
		double ComputeAliveUntil(const Instance& instance) const;

	private:
		ParticleWorldSettings m_Settings;
		std::vector<Instance> m_Instances;   // By slot; ID 0 is a free slot
		std::vector<uint32_t> m_FreeSlots;
		uint32_t m_InstanceCount = 0;
		uint32_t m_NextGeneration = 1;
		std::unordered_map<uint64_t, Scope<BoundAsset>> m_Assets; // By bake ID
		RangeAllocator m_Pool;
		RangeAllocator m_EmitterBlocks;
		RangeAllocator m_ParamBlocks;
		RangeAllocator m_CurveBlocks;
		RangeAllocator m_GradientBlocks;
		std::vector<ParticleGPU::GPUEmitter> m_Emitters;
		std::vector<ParticleGPU::GPUEmitterParams> m_Params;
		std::vector<float> m_Curves;
		std::vector<glm::vec4> m_Gradients;
		uint64_t m_TablesVersion = 1;
		std::vector<ParticleStepRecord> m_Records; // A ring of RecordedSteps records, the oldest at m_NextRecord once full
		uint32_t m_NextRecord = 0;
		uint32_t m_RecordCount = 0;
		std::unordered_map<AssetHandle, Ref<const ParticleSystemAsset>> m_Resolved; // A step's resolved assets, empty between steps
		std::vector<EffectInstanceID> m_Finished;                                  // A step's finished one-shots, empty between steps
		std::vector<glm::uvec2> m_PendingCleared; // Ranges freed between steps
		uint64_t m_PlayAtCount = 0;
		uint64_t m_Refused = 0;
	};

}
