#pragma once

#include "Strata/Scene/SceneSystem.h"
#include "Strata/Scene/SceneServices.h"

#include <entt/entt.hpp>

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

		ParticleWorld& GetWorld() { return *m_World; }
		// The effect instance of an entity's ParticleSystem component, or 0.
		EffectInstanceID FindInstance(Entity entity) const;

		// The settings an instance of the component takes (its seed from the entity when the component's is 0).
		static ParticleInstanceSettings MakeSettings(const ParticleSystemComponent& component, UUID entity);

	private:
		void OnComponentChanged(entt::registry& registry, entt::entity entity);
		void OnComponentDestroyed(entt::registry& registry, entt::entity entity);
		// Creates or updates the instances of components added or changed since the last call.
		void SyncComponents();
		void Track(entt::entity entity);
		void Untrack(entt::entity entity);
		void ApplyStopActions();

	private:
		Scene& m_Scene;
		ParticleWorld* m_World = nullptr;
		std::vector<entt::connection> m_Connections;
		std::unordered_map<entt::entity, EffectInstanceID> m_Instances;
		std::unordered_set<entt::entity> m_Changed;
		std::unordered_set<EffectInstanceID> m_SeenAlive; // Instances that played: their stop action applies once they finish
		bool m_Running = false;
	};

}
