#pragma once

#include "Strata/Scene/SceneSystem.h"
#include "Strata/Scene/SceneServices.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Strata
{

	class ParticleWorld;
	struct ParticleInstanceSettings;
	struct ParticleSystemComponent;

	// The "Effects" scene system (Play and Simulate modes): keeps an effect instance of the scene's ParticleWorld per
	// ParticleSystem component, gives it its entity's pose and steps the world at every fixed step (after physics and
	// animation, so emitters on bodies and joints read the step's poses), then applies stop actions. Paused scenes record
	// no steps; Scene::Step records one. Particles never write the scene. Scripts reach effects through the scene service
	// IParticleControl (Scene/SceneServices.h), which this system offers while the scene runs: its calls map onto
	// ParticleWorld's, a component added or changed since the last step gets its instance at the call, and PlayAt's one-shots
	// (instances without an entity) end once nothing of them lives, or when play stops. Calls that come after the effects
	// ended (scripts' OnDestroy when play stops, a parent stopping its child's effect while both are destroyed) fail without
	// a reason: they are not misuse. It keeps no transient decals, so SpawnDecal fails.
	//
	// An inactive entity holds its effect still (ParticleWorld::SetHeld: time and particles, in every play state, apart from
	// Pause); once active again it goes on, and an effect with PlayOnStart that finished meanwhile plays again from the start,
	// so Deactivate and reactivating pools one-shots. An entity that moves faster than Scene::c_MaxInterpolatedSpeed in a step
	// teleported: its effect spawns nothing along the jump.
	class EffectsSystem : public SceneSystem, public IParticleControl
	{
	public:
		explicit EffectsSystem(Scene& scene);
		~EffectsSystem() override;

		EffectsSystem(const EffectsSystem&) = delete;
		EffectsSystem& operator=(const EffectsSystem&) = delete;

		void OnRuntimeStart() override;
		void OnRuntimeStop() override;
		// Steps the world, then applies the stop actions of effects that finished: lives change only at steps (CPU timings),
		// so the system takes part in no other phase and an idle frame of a scene without effects calls it once per step.
		void OnFixedUpdate(float timestep) override;
		void OnEntityDestroying(const Entity& entity) override;

		// The scene's world (made on first use: a scene whose components never had an effect has none).
		ParticleWorld& GetWorld();
		// The effect instance of an entity's ParticleSystem component, or 0.
		EffectInstanceID FindInstance(Entity entity) const;

		// The settings an instance of the component takes (ParticleWorld::Create takes a seed from the entity when the
		// component's is 0).
		static ParticleInstanceSettings MakeSettings(const ParticleSystemComponent& component, UUID entity);

		// IParticleControl
		bool Play(Entity entity, std::string* outError = nullptr) override;
		bool Stop(Entity entity, bool clear, std::string* outError = nullptr) override;
		bool Pause(Entity entity, std::string* outError = nullptr) override;
		bool Restart(Entity entity, std::string* outError = nullptr) override;
		bool Emit(Entity entity, uint32_t count, int32_t emitter, std::string* outError = nullptr) override;
		bool IsPlaying(Entity entity, std::string* outError = nullptr) override;
		bool IsAlive(Entity entity, std::string* outError = nullptr) override;
		bool SetParameter(Entity entity, std::string_view name, const glm::vec4& value, std::string* outError = nullptr) override;
		bool SetSimulationSpeed(Entity entity, float speed, std::string* outError = nullptr) override;
		EffectInstanceID PlayAt(AssetHandle effect, const glm::vec3& position, const glm::quat& rotation, float scale,
			std::string* outError = nullptr) override;
		bool StopInstance(EffectInstanceID instance, bool clear, std::string* outError = nullptr) override;
		bool IsInstanceAlive(EffectInstanceID instance) override;
		bool SpawnDecal(AssetHandle material, const glm::vec3& position, const glm::quat& rotation, const glm::vec3& size, float lifetime,
			float fadeSeconds, std::string* outError = nullptr) override;
		void ClearDecals() override;

	private:
		// A component the system follows: its instance, the world matrix its pose was taken from, activity, PlayOnStart.
		struct Tracked
		{
			entt::entity Entity = entt::null;
			EffectInstanceID Instance = 0;
			glm::mat4 Matrix = glm::mat4(1.0f);
			glm::vec3 Position = glm::vec3(0.0f);
			bool Active = true;
			bool PlayOnStart = true;
		};

		void OnComponentChanged(entt::registry& registry, entt::entity entity);
		void OnComponentDestroyed(entt::registry& registry, entt::entity entity);
		// Creates or updates the instances of components added or changed since the last call.
		void SyncComponents();
		void Track(entt::entity entity);
		void Untrack(entt::entity entity);
		// The step of a scene that has effects, or changes of them to take in.
		void Step(float timestep);
		// Poses of moved entities (decomposed only when their world matrix changed) and holds of inactive ones.
		void UpdateInstances(float timestep);
		void ApplyStopActions();
		// The instance of an entity's component for IParticleControl (syncing changed components first), or 0 with the reason.
		EffectInstanceID RequireInstance(Entity entity, std::string* outError);
		// As RequireInstance for queries: the reason only for misuse (no such entity, no component).
		EffectInstanceID QueryInstance(Entity entity, std::string* outError);
		// A PlayAt instance (one without an entity), or null.
		const ParticleInstanceSettings* FindOneShot(EffectInstanceID instance) const;

	private:
		Scene& m_Scene;
		ParticleWorld* m_World = nullptr;
		std::vector<entt::connection> m_Connections;
		std::vector<Tracked> m_Tracked;                       // Dense: walked every step
		std::unordered_map<entt::entity, uint32_t> m_Indices; // Into m_Tracked
		std::unordered_set<entt::entity> m_Changed;
		// Why components' effects could not start (ParticleWorld::Create's reason: the scene's limit), by entity.
		std::unordered_map<entt::entity, std::string> m_Refused;
		// Entities announced as destroyed whose instance went with the announcement. Those still here at the next step
		// survived it (a script moved them out of the destroyed hierarchy) and get their instance again.
		std::unordered_set<entt::entity> m_Dying;
		std::vector<entt::entity> m_Deactivate; // ApplyStopActions' lists, kept between steps
		std::vector<Entity> m_Destroy;
		uint32_t m_RecordedSteps = 0;
		bool m_Running = false;
		bool m_Stopped = false; // Play has ended (OnRuntimeStop): later calls are answered without a reason
	};

}
