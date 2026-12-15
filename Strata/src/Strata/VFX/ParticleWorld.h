#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/Base.h"
#include "Strata/Core/RangeAllocator.h"
#include "Strata/Core/UUID.h"
#include "Strata/Renderer/TransientLights.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/VFX/ParticleSceneGPU.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Strata
{

	class ParticleSystemAsset;
	struct ParticleEmitterSpawn;
	class Scene;

	// The most effect instances a scene holds (ParticleWorldSettings::MaxInstances is clamped to it).
	constexpr uint32_t c_MaxWorldInstances = (ParticleGPU::c_ParticleEmitterMask + 1) / ParticleGPU::c_MaxEmitters;

	// Budgets of a scene's particles (the project's VFX.Limits section sets them).
	struct ParticleWorldSettings
	{
		uint32_t MaxParticles = 1u << 20; // Pool slots of all instances together
		// Effect instances at once, at most c_MaxWorldInstances: an instance's emitters take up to c_MaxEmitters entries of the
		// scene's emitter table, whose indices a particle keeps in 16 bits (GPUParticle::Emitter).
		uint32_t MaxInstances = 4096;
		// Steps of records kept (ParticleWorld::FindStep): at least the steps one scene update runs plus one, so that no
		// renderer misses a record of an ordinary update (the Effects system raises it to Scene::GetMaxFixedSteps() + 1).
		uint32_t RecordedSteps = 8;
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
		float CullDistance = 0.0f;  // Meters from the camera beyond which renderers draw none of it (0: the asset's)

		bool operator==(const ParticleInstanceSettings&) const = default;
	};

	// The textures of an entry of the scene's emitter parameters (ParticleWorld::GetParamTextures): its renderer's.
	struct ParticleParamsTextures
	{
		AssetHandle Texture = UUID::Null();
		AssetHandle NormalMap = UUID::Null();
	};

	// What renderers cull an instance by (ParticleWorld::GetCullBounds): its effect's bounds placed by its latest pose, as a
	// sphere in world space, and the distance from the camera beyond which it is not drawn.
	struct ParticleCullBounds
	{
		glm::vec3 Center = glm::vec3(0.0f);
		float Radius = 0.0f;
		float CullDistance = 0.0f;
	};

	enum class ParticleInstanceState : uint8_t
	{
		Stopped = 0, // Not spawning (its particles may still live)
		Playing,
		Paused       // Its time and particles hold still
	};

	// What a step takes from the scene besides the instances' poses (the Effects system fills it).
	struct ParticleStepContext
	{
		glm::vec3 Gravity = glm::vec3(0.0f, -9.81f, 0.0f); // The scene's (SceneSettings::Gravity)
		// The colliders near instances whose emitters collide with them (the Collision module's Colliders), gathered at the
		// step so that every grouping of steps collides alike; null: none.
		ICollisionShapes* CollisionShapes = nullptr;
	};

	// An emitter table entry as it was before a write (ParticleStepRecord::EmitterWrites).
	struct ParticleEmitterWrite
	{
		uint32_t Index = 0;
		ParticleGPU::GPUEmitter Before;
	};

	// The records of one fixed step, which the GPU simulation replays in order (ParticleSimulation): it simulates steps it
	// has not yet simulated from these, so any grouping of steps into frames gives the same particles.
	struct ParticleStepRecord
	{
		uint64_t Step = 0;     // The scene's fixed step count after it
		float Seconds = 0.0f;  // The scene's fixed step
		glm::vec3 Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
		std::vector<ParticleGPU::GPUSpawnRecord> Spawns;
		// The bound instances with something to simulate, as of the step's end (Index: its slot): playing, paused or held
		// with particles alive, or clearing. A finished or stopped instance with nothing alive is left out (the GPU has
		// nothing of it to simulate) until it plays or emits again.
		std::vector<ParticleGPU::GPUInstance> Instances;
		std::vector<glm::vec4> Parameters;                // c_MaxParameters per entry of Instances (GPUInstance::ParameterBase)
		std::vector<glm::uvec2> ClearedRanges;            // Pool ranges (first slot, count) that hold no particle from this step on
		// Per entry of Instances: its colliders in Primitives (at most c_MaxCollisionPrimitives, nearest first) and the offset
		// its world space noise is sampled at.
		std::vector<ParticleGPU::GPUInstanceStep> InstanceSteps;
		std::vector<ParticleGPU::GPUCollisionPrimitive> Primitives;
		// The emitter table's entries written since the record before (in its step or between the two), each once, with the
		// value it had before. The table as of a step is the newest with the later writes undone, so the GPU simulation runs
		// every step of a frame with the emitters it had (ParticleSimulation::Planner) and any grouping of steps is exact.
		std::vector<ParticleEmitterWrite> EmitterWrites;
	};

	// What a resolver answers for an effect's handle: the loaded asset, or none yet (loading), or Failed: it will not load (its
	// load failed, it is missing or it is no particle system).
	struct ParticleAssetResolution
	{
		Ref<const ParticleSystemAsset> Asset;
		bool Failed = false;

		ParticleAssetResolution() = default;
		// Implicit: resolvers that only know loaded assets return them (or null) as they are.
		ParticleAssetResolution(Ref<const ParticleSystemAsset> asset, bool failed = false)
			: Asset(std::move(asset))
			, Failed(failed)
		{
		}
		ParticleAssetResolution(std::nullptr_t)
		{
		}
	};

	// Effect assets by handle (Scene::GetAssetManager's state). Called once per handle per step.
	using ParticleAssetResolver = std::function<ParticleAssetResolution(AssetHandle)>;

	// The CPU bookkeeping of a scene's particle effects (it lives in the scene's registry context): effect instances, their
	// times and play states, the spawns of every step (rates with fractional offsets, rate over distance, bursts, prewarm,
	// script emits), the pool ranges of their emitters (RangeAllocator; spawn index i of an emitter is slot FirstSlot +
	// i % Capacity, GPUSpawnRecord::FirstRingSlot) and the scene's tables of emitter parameters, curve and gradient rows.
	// Nothing here touches the GPU or reads it back: whether an effect plays or lives is answered from its timings, so it is
	// exact headless too. Deterministic: the same steps, poses and calls give the same records. Main thread only, like the
	// scene.
	//
	// Every instance whose effect is set is bound once its asset is in, playing or not (so Emit reaches a stopped one). An
	// instance's emitters get the asset's capacities times the power of two at or above its SpawnScale (at least 1), so a
	// larger SpawnScale never replaces particles early; a SpawnScale that needs more room rebinds it (its particles are
	// cleared, its times kept). A bind the budget refuses, or an asset that fails to load, is logged once: a one-shot (no
	// entity) is then destroyed, an entity's instance waits for its asset or settings to change.
	class ParticleWorld
	{
	public:
		// The fastest an instance's time runs (its SimulationSpeed times SetSpeed's), as the component's range allows.
		static constexpr float c_MaxSpeed = 100.0f;
		// Burst fires one step considers per burst at most, newest first (only the newest can still be alive).
		static constexpr uint32_t c_MaxBurstFiresPerStep = 4096;

		explicit ParticleWorld(ParticleWorldSettings settings = {});
		~ParticleWorld();
		ParticleWorld(ParticleWorld&&) noexcept;
		ParticleWorld& operator=(ParticleWorld&&) noexcept;
		ParticleWorld(const ParticleWorld&) = delete;
		ParticleWorld& operator=(const ParticleWorld&) = delete;

		// The scene's world, or null before the Effects system tracked a component of it (or GetWorld was asked); Ensure
		// makes it.
		static ParticleWorld* Find(Scene& scene);
		static const ParticleWorld* Find(const Scene& scene);
		static ParticleWorld& Ensure(Scene& scene);

		const ParticleWorldSettings& GetSettings() const { return m_Settings; }
		// Unique in the process (never reused): the GPU state of the world's particles is kept by it (ParticleSimulation).
		uint64_t GetID() const { return m_ID; }
		// Resizes the ring of step records (at least 1), keeping the newest records.
		void SetRecordedSteps(uint32_t steps);
		// The ring's size: how many steps' records it keeps.
		uint32_t GetRecordedSteps() const { return static_cast<uint32_t>(m_Records.size()); }

		//////////////////////////////////////////////////////////////////////////
		// Instances
		//////////////////////////////////////////////////////////////////////////

		// A new instance at `pose`, playing or stopped; 0 (with the reason) beyond the instance budget, for no effect or a
		// pose that is not finite.
		EffectInstanceID Create(const ParticleInstanceSettings& settings, const ParticlePose& pose, bool play, std::string* outError = nullptr);
		// Removes it at once with its particles (their ranges are cleared at the next step).
		bool Destroy(EffectInstanceID instance);
		bool Exists(EffectInstanceID instance) const;

		// Changed properties take effect at the next step; another effect asset restarts the instance. A seed edit applies at
		// once (0: the entity's, as a new instance takes it).
		bool SetSettings(EffectInstanceID instance, const ParticleInstanceSettings& settings);
		const ParticleInstanceSettings* GetInstanceSettings(EffectInstanceID instance) const;
		// The pose at the coming step's end; `teleport` (or the first pose) moves without a path: no rate over distance and
		// no spawns along the way. A pose that is not finite is ignored (false): the instance keeps its last one.
		bool SetPose(EffectInstanceID instance, const ParticlePose& pose, bool teleport = false);

		// Play: from the start when stopped and finished, else resumes (a stopped one spawns again). Stop with clear removes
		// its particles at the next step. Restart clears and plays from the start (start delay and prewarm included).
		bool Play(EffectInstanceID instance);
		bool Stop(EffectInstanceID instance, bool clear);
		bool Pause(EffectInstanceID instance);
		bool Restart(EffectInstanceID instance);
		// `count` particles at the next step's end from one emitter (-1: each enabled one), playing or not; what a step
		// emits is capped at the emitter's capacity. False with the reason while the asset loads, for an emitter the effect
		// lacks, a disabled or sub-emitter-only one, or a paused or held instance.
		bool Emit(EffectInstanceID instance, uint32_t count, int32_t emitter, std::string* outError = nullptr);
		// A parameter by name: applied at once when the asset is in, else once it loads (the latest value per name waits; a
		// name it lacks is dropped then, with a log line). False with the reason for a value that is not finite or a loaded
		// asset without the parameter.
		bool SetParameter(EffectInstanceID instance, std::string_view name, const glm::vec4& value, std::string* outError = nullptr);
		// Multiplies the effect's time on top of the settings' SimulationSpeed; clamped to [0, c_MaxSpeed] (the product too).
		bool SetSpeed(EffectInstanceID instance, float speed);
		// Holds the instance still while its entity is inactive (the Effects system's hold, apart from Pause): its time and
		// particles stand still in every play state, and Play, Pause and Stop still apply underneath.
		bool SetHeld(EffectInstanceID instance, bool held);
		bool IsHeld(EffectInstanceID instance) const;

		ParticleInstanceState GetState(EffectInstanceID instance) const;
		// Spawning or about to (start delay, asset loading; not once its asset failed). Exact from the CPU's timings.
		bool IsPlaying(EffectInstanceID instance) const;
		// Playing, or particles (or their children) may still be alive, or a Light module's light is still fading out.
		bool IsAlive(EffectInstanceID instance) const;
		// The instance's time (seconds of the effect's time since it played), and whether its asset is in.
		double GetTime(EffectInstanceID instance) const;
		bool IsLoaded(EffectInstanceID instance) const;
		// Spawns so far of one emitter, or 0.
		uint64_t GetSpawnCount(EffectInstanceID instance, uint32_t emitter) const;
		// The intensity (candela) an emitter's Light module gave the instance at its latest step (0 without a light).
		float GetLightIntensity(EffectInstanceID instance, uint32_t emitter) const;
		// The instance whose entity is `entity`, or 0.
		EffectInstanceID FindByEntity(UUID entity) const;
		// Every instance, in slot order.
		std::vector<EffectInstanceID> GetInstances() const;
		// The scene's play-at count (one-shots' seeds come from it).
		uint64_t NextPlayAtSeed() { return ++m_PlayAtCount; }

		//////////////////////////////////////////////////////////////////////////
		// Steps
		//////////////////////////////////////////////////////////////////////////

		// One fixed step of `seconds`: binds loaded assets, advances times, counts spawns, gathers colliders and records the
		// step. `step` is the scene's fixed step count after it. An idle world (IsIdle) records nothing and returns at once.
		//
		// An instance's origin (GPUInstance::Origin) follows its effect: at the end of every step it moved, the origin is its
		// position and OriginShift the move, so particles are kept relative to the effect wherever it goes (local space
		// particles in its frame, world space ones subtract the shift).
		void Step(uint64_t step, float seconds, const ParticleAssetResolver& resolve, const ParticleStepContext& context = {});
		// No instance and no pool range left to clear: a step has nothing to do, so it records no step (FindStep finds none;
		// the GPU has nothing to simulate) and a scene without effects pays nothing per fixed step.
		bool IsIdle() const { return m_InstanceCount == 0 && m_PendingCleared.empty(); }

		// The records of a recent step, or null. Valid until the next Step, which reuses the oldest record (its vectors keep
		// their memory). A step after GetEvictedThrough() without a record was idle: nothing to simulate. One at or before it
		// may have had a record that left the ring: the GPU catches its instances up (ParticleSceneGPU).
		const ParticleStepRecord* FindStep(uint64_t step) const;
		// The oldest record of a step after `step`, or null (the records after a step, oldest first: FindStepAfter of each
		// one's Step in turn).
		const ParticleStepRecord* FindStepAfter(uint64_t step) const;
		// The newest recorded step (0: none yet).
		uint64_t GetLatestStep() const;
		// The newest step whose record left the ring (0: none).
		uint64_t GetEvictedThrough() const { return m_EvictedThrough; }
		// Per c_PoolAlignment slots of the pool, the newest step whose record cleared them and left the ring (0: none): a GPU
		// state that missed that record clears them when it catches up, so no particle of a destroyed instance outlives it.
		const std::vector<uint64_t>& GetEvictedClears() const { return m_EvictedClears; }
		// Emitter table entries written since the latest record (the next record's EmitterWrites).
		const std::vector<ParticleEmitterWrite>& GetPendingEmitterWrites() const { return m_PendingWrites; }
		// Changes when a step's number is not past the latest record's (the scene's steps started again: it stopped and
		// plays again). The records are dropped then, and the GPU state starts afresh.
		uint64_t GetTimeline() const { return m_Timeline; }
		// Instances that were alive (bound, playing or with particles) after the step before and are not after the latest
		// one: their effect finished or was stopped (the Effects system applies stop actions to these). Valid until the next
		// Step.
		const std::vector<EffectInstanceID>& GetEndedInstances() const { return m_Ended; }

		// The scene's tables (indices of GPUEmitter, GPUEmitterParams, rows), changing only when GetTablesVersion does.
		const std::vector<ParticleGPU::GPUEmitter>& GetEmitters() const { return m_Emitters; }
		const std::vector<ParticleGPU::GPUEmitterParams>& GetParams() const { return m_Params; }
		const std::vector<float>& GetCurveRows() const { return m_Curves; }
		const std::vector<glm::vec4>& GetGradientRows() const { return m_Gradients; }
		uint64_t GetTablesVersion() const { return m_TablesVersion; }
		// Changes only when the params and rows tables do (an asset bound): instances created, destroyed or re-seeded write
		// only emitter entries, which reach the GPU through the write log (GetPendingEmitterWrites).
		uint64_t GetRowsVersion() const { return m_RowsVersion; }
		// The textures of each entry of GetParams (renderers request them), changing with GetTablesVersion too.
		const std::vector<ParticleParamsTextures>& GetParamTextures() const { return m_ParamTextures; }
		// The culling bounds of the instance in slot `slot` (GPUInstance::Index); false for a free slot or an instance whose asset
		// is not bound.
		// World-space effects' bounds are swept over the poses of their latest particle lifetime, so that a trail left behind
		// is culled with its effect, not at its current place.
		bool GetCullBounds(uint32_t slot, ParticleCullBounds& outBounds) const;
		// The pose the instance in slot `slot` is drawn at: between its latest step's start and end by `stepAlpha`
		// (Scene::GetStepAlpha), as entities are drawn; false for a free slot or an instance not stepped yet.
		bool GetDrawnPose(uint32_t slot, float stepAlpha, ParticlePose& outPose) const;

		// Appends the lights of the instances' Light modules (TransientLightRegistry's source for the scene): each where its
		// instance is drawn (GetDrawnPose) and with its intensity between its latest step's start and end by `stepAlpha`,
		// keyed by its entity (or its instance, for one without an entity) and emitter. Lights without intensity are left out.
		void GetTransientLights(float stepAlpha, std::vector<TransientLight>& outLights) const;

		// The share of their spawn rates effects spawn (RendererQualitySettings::EffectsDensity; bursts keep their counts):
		// renderers ask every frame they draw the scene, and the largest a device frame's renderers asked applies from the next
		// step on (the first request of a new frame replaces the previous frame's). 1 until a renderer asks (headless).
		void RequestDensity(uint64_t deviceFrame, float density);
		float GetDensity() const { return m_Density; }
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
			uint32_t Capacity = 0;      // Its range's slots (the asset's capacity times the instance's factor)
			uint32_t PendingEmits = 0;
		};

		// The scene's copy of an asset's baked form: its params and rows in the scene's tables, its spawn settings.
		struct BoundAsset;

		// An emitter's Light module in an instance: its intensity at the latest step's start and end (drawn between them), the
		// same without the flicker (TransientLight::SteadyIntensity) and the fade's level.
		struct LightState
		{
			float Start = 0.0f;
			float End = 0.0f;
			float SteadyStart = 0.0f;
			float SteadyEnd = 0.0f;
			float Level = 0.0f;
		};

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
			bool Held = false;        // SetHeld: still while its entity is inactive
			bool LoadFailed = false;  // Its asset failed to load (logged once)
			bool WasAlive = false;    // Alive (and bound) after the latest step: GetEndedInstances
			float Speed = 1.0f;       // Scripts' speed (SetSpeed)
			double Time = 0.0;        // Effect seconds since it (re)started
			double AliveUntil = 0.0;  // Effect time until which its particles may live
			ParticlePose Pose;
			ParticlePose PreviousPose;
			ParticlePose StepStartPose; // The latest step's (GetDrawnPose)
			ParticlePose StepEndPose;
			bool HasStepPoses = false;
			bool HasTrail = false;
			std::array<glm::vec4, 2> Trail {}; // Bounds spheres swept over the latest lifetimes (SweepBounds)
			double TrailStart = 0.0;           // Effect time Trail[1] started at
			glm::vec3 Origin = glm::vec3(0.0f);
			glm::vec3 OriginShift = glm::vec3(0.0f);
			// Where its world space noise is fixed: the world's origin, moved to the effect only when the effect is more than
			// c_NoiseRebaseDistance from it, so the field stays put in the world while sampled with small numbers.
			glm::vec3 NoiseAnchor = glm::vec3(0.0f);
			uint64_t BakeID = 0;       // The bound asset's (0: none)
			uint32_t CapacityFactor = 1; // Its ranges' multiple of the asset's capacities (a power of two)
			uint64_t RefusedBakeID = 0;  // The asset the budget refused at RefusedFactor (not retried until either changes)
			uint32_t RefusedFactor = 0;
			uint32_t EmitterBlock = RangeAllocator::c_InvalidOffset;
			std::vector<EmitterState> Emitters;
			std::vector<LightState> Lights; // Per emitter while its asset has lights
			std::array<glm::vec4, ParticleGPU::c_MaxParameters> Parameters {};
			std::vector<std::pair<std::string, glm::vec4>> PendingParameters;
		};

		Instance* FindInstance(EffectInstanceID instance);
		const Instance* FindInstance(EffectInstanceID instance) const;
		const BoundAsset* FindBound(uint64_t bakeID) const;
		uint32_t ComputeSeed(const ParticleInstanceSettings& settings);
		// Binds the instance to a loaded asset (allocating its emitters and pool ranges at `factor` times the asset's
		// capacities); false when there is no room.
		bool Bind(Instance& instance, const Ref<const ParticleSystemAsset>& asset, uint32_t factor);
		// Moves a bound instance to an edited asset of the same emitters and capacities, keeping its ranges and times.
		bool Rebind(Instance& instance, const Ref<const ParticleSystemAsset>& asset);
		void Unbind(Instance& instance, std::vector<glm::uvec2>& clearedRanges);
		BoundAsset* AcquireAsset(const Ref<const ParticleSystemAsset>& asset);
		void ReleaseAsset(uint64_t bakeID);
		void ResetTimes(Instance& instance);
		static glm::vec4 GetBoundsSphere(const ParticlePose& pose, const BoundAsset& bound);
		void SweepBounds(Instance& instance, const BoundAsset& bound);
		// Follows the instance's asset: binds it once in, rebinds it when replaced or when it needs more room; false when
		// the instance is done (a one-shot whose asset failed or was refused).
		bool FollowAsset(Instance& instance, const ParticleAssetResolution& resolution, ParticleStepRecord& record);
		void StepInstance(Instance& instance, const BoundAsset& bound, uint32_t slot, float seconds, const ParticleStepContext& context,
			ParticleStepRecord& record);
		// The step's light of every emitter with a Light module (after StepInstance, or in its place when nothing was simulated).
		void StepLights(Instance& instance, const BoundAsset& bound, float seconds);
		void GatherPrimitives(const Instance& instance, const BoundAsset& bound, ICollisionShapes& shapes, ParticleStepRecord& record);
		// Writes an emitter table entry, logging its value before for the next record (once per record).
		void WriteEmitter(uint32_t index, const ParticleGPU::GPUEmitter& value);
		// Frees table rows released while records that may refer to them were in the ring, once those records are gone.
		void FreeReleasedRows(bool all);
		// Records the clears of a record leaving the ring in m_EvictedClears.
		void StampEvictedClears(const ParticleStepRecord& record);
		// Spawns of an emitter over its local time [begin, end) (rate and bursts) as records, with offsets as fractions of the
		// step, which spans local times [stepBegin, stepBegin + stepLength).
		void SpawnWindow(Instance& instance, const BoundAsset& bound, uint32_t emitter, double begin, double end, double stepBegin, double stepLength,
			ParticleStepRecord& record);
		// cycleTime: the emitter's time of the first spawn (GPUSpawnRecord::CycleTime); stepLength: the step's length in the
		// emitter's time.
		void AddRecord(Instance& instance, const ParticleEmitterSpawn& spawn, uint32_t emitter, uint32_t count, float firstOffset, float offsetStep, bool burst, double lastSpawnTime,
			double cycleTime, double stepLength, ParticleStepRecord& record);
		double ComputeAliveUntil(const Instance& instance, const BoundAsset& bound) const;
		bool IsPlaying(const Instance& instance, const BoundAsset* bound) const;
		bool IsAlive(const Instance& instance, const BoundAsset* bound) const;
		const ParticleAssetResolution& Resolve(AssetHandle handle, const ParticleAssetResolver& resolve);

	private:
		uint64_t m_ID = 0;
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
		std::vector<ParticleParamsTextures> m_ParamTextures; // Parallel to m_Params
		uint64_t m_TablesVersion = 1;
		uint64_t m_RowsVersion = 1;
		float m_Density = 1.0f;
		uint64_t m_DensityFrame = 0;
		bool m_DensityRequested = false;
		std::vector<ParticleStepRecord> m_Records; // A ring of RecordedSteps records, the oldest at m_NextRecord once full
		uint32_t m_NextRecord = 0;
		uint32_t m_RecordCount = 0;
		uint64_t m_EvictedThrough = 0;
		// A step's resolved assets (a scene has few effects: searched in order), empty between steps; keeps its memory.
		std::vector<std::pair<AssetHandle, ParticleAssetResolution>> m_Resolved;
		std::vector<EffectInstanceID> m_Finished; // A step's finished one-shots, empty between steps
		std::vector<EffectInstanceID> m_Ended;    // GetEndedInstances
		struct BurstFire
		{
			double Time = 0.0;
			uint32_t Count = 0;
		};
		std::vector<BurstFire> m_BurstFires; // SpawnWindow's newest fires of a burst, newest first
		std::vector<glm::uvec2> m_PendingCleared; // Ranges freed between steps
		std::vector<ParticleEmitterWrite> m_PendingWrites;
		std::vector<uint64_t> m_WriteWindows; // Per emitter entry, the window it was last logged in
		uint64_t m_WriteWindow = 1;           // Counts records: writes between two records share one
		// Parameter, curve and gradient rows released after the step AfterStep was recorded: freed once its record left the
		// ring (the GPU may still replay it with the table of its time).
		struct ReleasedRows
		{
			uint64_t AfterStep = 0;
			uint32_t Params = RangeAllocator::c_InvalidOffset;
			uint32_t Curves = RangeAllocator::c_InvalidOffset;
			uint32_t Gradients = RangeAllocator::c_InvalidOffset;
		};
		std::vector<ReleasedRows> m_ReleasedRows;
		std::vector<uint64_t> m_EvictedClears;
		uint64_t m_Timeline = 0;
		std::vector<CollisionShape> m_Shapes;     // GatherPrimitives' scratch
		uint64_t m_PlayAtCount = 0;
		uint64_t m_Refused = 0;
	};

}
