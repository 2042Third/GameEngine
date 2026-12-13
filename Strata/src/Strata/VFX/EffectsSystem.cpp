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

#include <algorithm>

namespace Strata
{

	EffectsSystem::EffectsSystem(Scene& scene)
		: m_Scene(scene)
	{
		// The world is made with the first tracked component: a running scene without effects allocates none of it.
		m_World = ParticleWorld::Find(scene);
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

	ParticleWorld& EffectsSystem::GetWorld()
	{
		if (!m_World)
			m_World = &ParticleWorld::Ensure(m_Scene);
		return *m_World;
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
		settings.CullDistance = component.CullDistance;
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
		if (m_World)
		{
			for (const Tracked& tracked : m_Tracked)
				m_World->Destroy(tracked.Instance);
		}
		m_Tracked.clear();
		m_Indices.clear();
		m_Changed.clear();
	}

	EffectInstanceID EffectsSystem::FindInstance(Entity entity) const
	{
		const auto found = m_Indices.find(static_cast<entt::entity>(entity));
		return found != m_Indices.end() ? m_Tracked[found->second].Instance : 0;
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
		const auto found = m_Indices.find(entity);
		if (found == m_Indices.end())
			return;
		const uint32_t index = found->second;
		m_Indices.erase(found);
		m_World->Destroy(m_Tracked[index].Instance);
		// Swap-remove: the last one takes its place.
		if (index + 1 != m_Tracked.size())
		{
			m_Tracked[index] = m_Tracked.back();
			m_Indices[m_Tracked[index].Entity] = index;
		}
		m_Tracked.pop_back();
	}

	void EffectsSystem::Track(entt::entity handle)
	{
		Entity entity(handle, &m_Scene);
		const ParticleSystemComponent& component = entity.GetComponent<ParticleSystemComponent>();
		const ParticleInstanceSettings settings = MakeSettings(component, entity.GetUUID());
		const auto found = m_Indices.find(handle);
		if (found != m_Indices.end())
		{
			if (static_cast<uint64_t>(component.Effect) == 0)
				Untrack(handle);
			else
			{
				m_Tracked[found->second].PlayOnStart = component.PlayOnStart;
				m_World->SetSettings(m_Tracked[found->second].Instance, settings);
			}
			return;
		}
		if (static_cast<uint64_t>(component.Effect) == 0)
			return;
		Tracked tracked;
		tracked.Entity = handle;
		tracked.Matrix = m_Scene.GetWorldTransform(entity);
		ParticlePose pose;
		Math::DecomposeTransform(tracked.Matrix, pose.Position, pose.Rotation, pose.Scale);
		tracked.Position = pose.Position;
		tracked.Active = m_Scene.IsActiveInHierarchy(entity);
		tracked.PlayOnStart = component.PlayOnStart;
		std::string error;
		tracked.Instance = GetWorld().Create(settings, pose, component.PlayOnStart, &error);
		if (tracked.Instance == 0)
		{
			ST_CORE_ERROR("The particle effect of '{}' cannot play: {}", entity.GetName(), error);
			return;
		}
		m_World->SetHeld(tracked.Instance, !tracked.Active);
		m_Indices.emplace(handle, static_cast<uint32_t>(m_Tracked.size()));
		m_Tracked.push_back(tracked);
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

	void EffectsSystem::UpdateInstances(float timestep)
	{
		// The scene's own rule for a teleport (a step faster than anything it blends).
		const float teleportDistance = Scene::c_MaxInterpolatedSpeed * timestep;
		for (Tracked& tracked : m_Tracked)
		{
			const Entity entity(tracked.Entity, &m_Scene);
			// Decomposed only when the world matrix changed: effects on entities that stand still cost a compare.
			const glm::mat4 matrix = m_Scene.GetWorldTransform(entity);
			if (matrix != tracked.Matrix)
			{
				tracked.Matrix = matrix;
				ParticlePose pose;
				Math::DecomposeTransform(matrix, pose.Position, pose.Rotation, pose.Scale);
				const bool teleport = glm::length(pose.Position - tracked.Position) > teleportDistance;
				tracked.Position = pose.Position;
				m_World->SetPose(tracked.Instance, pose, teleport);
			}
			const bool active = m_Scene.IsActiveInHierarchy(entity);
			if (active != tracked.Active)
			{
				tracked.Active = active;
				m_World->SetHeld(tracked.Instance, !active);
				// Reactivated after its effect finished (a pooled one-shot): it plays again.
				if (active && tracked.PlayOnStart && !m_World->IsAlive(tracked.Instance))
					m_World->Play(tracked.Instance);
			}
		}
	}

	void EffectsSystem::OnFixedUpdate(float timestep)
	{
		ST_PROFILE_FUNCTION();
		SyncComponents();
		if (!m_World || m_World->IsIdle())
			return;
		// Every step one update runs must keep its record until a renderer simulated it.
		const uint32_t recordedSteps = std::max(m_Scene.GetMaxFixedSteps() + 1, ParticleWorldSettings().RecordedSteps);
		if (recordedSteps != m_RecordedSteps)
		{
			m_RecordedSteps = recordedSteps;
			m_World->SetRecordedSteps(recordedSteps);
		}
		UpdateInstances(timestep);
		AssetManagerBase* assets = m_Scene.GetAssetManager();
		ParticleStepContext context;
		context.Gravity = m_Scene.GetSettings().Gravity;
		// Physics' colliders as of this step (the system runs after physics), for emitters that collide with them.
		context.CollisionShapes = m_Scene.GetService<ICollisionShapes>();
		m_World->Step(m_Scene.GetFixedStepCount() + 1, timestep, [assets](AssetHandle handle) -> ParticleAssetResolution
		{
			if (!assets)
				return ParticleAssetResolution(nullptr, true);
			if (Ref<ParticleSystemAsset> asset = assets->GetAsset<ParticleSystemAsset>(handle))
				return ParticleAssetResolution(asset);
			// Not loaded: still loading, or it never will (a failed load, no such asset, another type).
			const bool failed = !assets->IsHandleValid(handle) || assets->GetAssetType(handle) != AssetType::ParticleSystem
				|| assets->GetAssetState(handle) == AssetState::Failed;
			return ParticleAssetResolution(nullptr, failed);
		}, context);
		ApplyStopActions();
	}

	void EffectsSystem::ApplyStopActions()
	{
		// Stop actions of effects that played and have finished this step (ParticleWorld::GetEndedInstances). Destroying
		// defers to the end of the scene's update.
		const std::vector<EffectInstanceID>& ended = m_World->GetEndedInstances();
		if (ended.empty())
			return;
		m_Deactivate.clear();
		m_Destroy.clear();
		for (const EffectInstanceID instance : ended)
		{
			const ParticleInstanceSettings* settings = m_World->GetInstanceSettings(instance);
			if (!settings)
				continue;
			const Entity entity = m_Scene.GetEntityByUUID(settings->Entity);
			if (!entity || FindInstance(entity) != instance || !entity.HasComponent<ParticleSystemComponent>())
				continue;
			const ParticleStopAction action = entity.GetComponent<ParticleSystemComponent>().StopAction;
			if (action == ParticleStopAction::Deactivate)
				m_Deactivate.push_back(entity.GetHandle());
			else if (action == ParticleStopAction::Destroy)
				m_Destroy.push_back(entity);
		}
		std::sort(m_Deactivate.begin(), m_Deactivate.end());
		for (const entt::entity handle : m_Deactivate)
			Entity(handle, &m_Scene).SetActive(false);
		if (!m_Destroy.empty())
		{
			std::sort(m_Destroy.begin(), m_Destroy.end(), [](const Entity& a, const Entity& b) { return static_cast<entt::entity>(a) < static_cast<entt::entity>(b); });
			m_Scene.DestroyEntities(m_Destroy);
		}
	}

}
