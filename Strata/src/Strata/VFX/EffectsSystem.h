#pragma once

#include "Strata/Scene/SceneSystem.h"
#include "Strata/Scene/SceneServices.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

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
	// no steps; Scene::Step records one. Particles never write the scene. Scripts are to reach effects through the scene
	// service IParticleControl (Scene/SceneServices.h), whose calls map onto ParticleWorld's.
	//
	// An inactive entity holds its effect still (ParticleWorld::SetHeld: time and particles, in every play state, apart from
	// Pause); once active again it goes on, and an effect with PlayOnStart that finished meanwhile plays again from the start,
	// so Deactivate and reactivating pools one-shots. An entity that moves faster than Scene::c_MaxInterpolatedSpeed in a step
	// teleported: its effect spawns nothing along the jump.
	class EffectsSystem : public SceneSystem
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
		// Poses of moved entities (decomposed only when their world matrix changed) and holds of inactive ones.
		void UpdateInstances(float timestep);
		void ApplyStopActions();

	private:
		Scene& m_Scene;
		ParticleWorld* m_World = nullptr;
		std::vector<entt::connection> m_Connections;
		std::vector<Tracked> m_Tracked;                       // Dense: walked every step
		std::unordered_map<entt::entity, uint32_t> m_Indices; // Into m_Tracked
		std::unordered_set<entt::entity> m_Changed;
		std::vector<entt::entity> m_Deactivate; // ApplyStopActions' lists, kept between steps
		std::vector<Entity> m_Destroy;
		uint32_t m_RecordedSteps = 0;
		bool m_Running = false;
	};

}
