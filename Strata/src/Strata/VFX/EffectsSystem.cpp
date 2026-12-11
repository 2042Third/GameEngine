#include "stpch.h"
#include "Strata/VFX/EffectsSystem.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Math/Math.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/VFX/ParticleSystemAsset.h"
#include "Strata/VFX/ParticleWorld.h"
#include "Strata/VFX/VFXComponents.h"

namespace Strata
{

	EffectsSystem::EffectsSystem(Scene& scene)
		: m_Scene(scene)
	{
		m_World = &ParticleWorld::Ensure(scene);
		entt::registry& registry = scene.GetRegistry();
		m_Connections.push_back(registry.on_construct<ParticleSystemComponent>().connect<&EffectsSystem::OnComponentChanged>(*this));
		m_Connections.push_back(registry.on_update<ParticleSystemComponent>().connect<&EffectsSystem::OnComponentChanged>(*this));
		m_Connections.push_back(registry.on_destroy<ParticleSystemComponent>().connect<&EffectsSystem::OnComponentDestroyed>(*this));
	}

	EffectsSystem::~EffectsSystem()
	{
		for (entt::connection& connection : m_Connections)
			connection.release();
	}

	ParticleInstanceSettings EffectsSystem::MakeSettings(const ParticleSystemComponent& component, UUID entity)
	{
		ParticleInstanceSettings settings;
		settings.Effect = component.Effect;
		settings.Entity = entity;
		settings.Seed = component.Seed;
		settings.SimulationSpeed = component.SimulationSpeed;
		settings.SpawnScale = component.SpawnScale;
		settings.SizeScale = component.SizeScale;
		settings.Tint = component.Tint;
		settings.Brightness = component.Brightness;
		return settings;
	}

	void EffectsSystem::OnRuntimeStart()
	{
		m_Running = true;
		for (const entt::entity entity : m_Scene.GetRegistry().view<ParticleSystemComponent>())
			m_Changed.insert(entity);
		SyncComponents();
	}

	void EffectsSystem::OnRuntimeStop()
	{
		m_Running = false;
		for (const auto& [entity, instance] : m_Instances)
			m_World->Destroy(instance);
		m_Instances.clear();
		m_Changed.clear();
		m_SeenAlive.clear();
	}

	EffectInstanceID EffectsSystem::FindInstance(Entity entity) const
	{
		const auto found = m_Instances.find(static_cast<entt::entity>(entity));
		return found != m_Instances.end() ? found->second : 0;
	}

	void EffectsSystem::OnComponentChanged(entt::registry&, entt::entity entity)
	{
		m_Changed.insert(entity);
	}

	void EffectsSystem::OnComponentDestroyed(entt::registry&, entt::entity entity)
	{
		Untrack(entity);
	}

	void EffectsSystem::OnEntityDestroying(const Entity& entity)
	{
		Untrack(static_cast<entt::entity>(entity));
	}

	void EffectsSystem::Untrack(entt::entity entity)
	{
		m_Changed.erase(entity);
		const auto found = m_Instances.find(entity);
		if (found == m_Instances.end())
			return;
		m_World->Destroy(found->second);
		m_SeenAlive.erase(found->second);
		m_Instances.erase(found);
	}

	void EffectsSystem::Track(entt::entity handle)
	{
		Entity entity(handle, &m_Scene);
		const ParticleSystemComponent& component = entity.GetComponent<ParticleSystemComponent>();
		const ParticleInstanceSettings settings = MakeSettings(component, entity.GetUUID());
		const auto found = m_Instances.find(handle);
		if (found != m_Instances.end())
		{
			if (static_cast<uint64_t>(component.Effect) == 0)
				Untrack(handle);
			else
				m_World->SetSettings(found->second, settings);
			return;
		}
		if (static_cast<uint64_t>(component.Effect) == 0)
			return;
		ParticlePose pose;
		Math::DecomposeTransform(m_Scene.GetWorldTransform(entity), pose.Position, pose.Rotation, pose.Scale);
		std::string error;
		const EffectInstanceID instance = m_World->Create(settings, pose, component.PlayOnStart, &error);
		if (instance == 0)
		{
			ST_CORE_ERROR("The particle effect of '{}' cannot play: {}", entity.GetName(), error);
			return;
		}
		m_Instances.emplace(handle, instance);
	}

	void EffectsSystem::SyncComponents()
	{
		if (m_Changed.empty() || !m_Running)
			return;
		entt::registry& registry = m_Scene.GetRegistry();
		// In entity order, so that instance slots (and seeds from the play-at count) do not depend on hashing.
		std::vector<entt::entity> changed(m_Changed.begin(), m_Changed.end());
		m_Changed.clear();
		std::sort(changed.begin(), changed.end());
		for (const entt::entity entity : changed)
		{
			if (registry.valid(entity) && registry.all_of<ParticleSystemComponent>(entity))
				Track(entity);
		}
	}

	void EffectsSystem::OnFixedUpdate(float timestep)
	{
		ST_PROFILE_FUNCTION();
		SyncComponents();
		if (m_World->IsIdle())
			return;
		for (const auto& [handle, instance] : m_Instances)
		{
			Entity entity(handle, &m_Scene);
			ParticlePose pose;
			Math::DecomposeTransform(m_Scene.GetWorldTransform(entity), pose.Position, pose.Rotation, pose.Scale);
			m_World->SetPose(instance, pose);
			// Inactive entities hold their effects still until they are active again.
			const bool active = m_Scene.IsActiveInHierarchy(entity);
			const ParticleInstanceState state = m_World->GetState(instance);
			if (!active && state == ParticleInstanceState::Playing)
				m_World->Pause(instance);
			else if (active && state == ParticleInstanceState::Paused)
				m_World->Play(instance);
		}
		AssetManagerBase* assets = m_Scene.GetAssetManager();
		m_World->Step(m_Scene.GetFixedStepCount() + 1, timestep, [assets](AssetHandle handle) -> Ref<const ParticleSystemAsset>
		{
			return assets ? assets->GetAsset<ParticleSystemAsset>(handle) : nullptr;
		});
		ApplyStopActions();
	}

	void EffectsSystem::ApplyStopActions()
	{
		// Stop actions of effects that played and have finished. Destroying defers to the end of the scene's update.
		std::vector<Entity> deactivate;
		std::vector<Entity> destroy;
		for (const auto& [handle, instance] : m_Instances)
		{
			if (m_World->IsAlive(instance))
			{
				m_SeenAlive.insert(instance);
				continue;
			}
			if (!m_SeenAlive.erase(instance))
				continue;
			Entity entity(handle, &m_Scene);
			const ParticleStopAction action = entity.GetComponent<ParticleSystemComponent>().StopAction;
			if (action == ParticleStopAction::Deactivate)
				deactivate.push_back(entity);
			else if (action == ParticleStopAction::Destroy)
				destroy.push_back(entity);
		}
		for (Entity entity : deactivate)
			entity.SetActive(false);
		if (!destroy.empty())
		{
			std::sort(destroy.begin(), destroy.end(), [](const Entity& a, const Entity& b) { return static_cast<entt::entity>(a) < static_cast<entt::entity>(b); });
			m_Scene.DestroyEntities(destroy);
		}
	}

}
