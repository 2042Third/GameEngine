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
#include <cmath>
#include <string>
#include <utility>

namespace Strata
{

	namespace
	{

		void Fail(std::string* outError, std::string message)
		{
			if (outError)
				*outError = std::move(message);
		}

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

	}

	EffectsSystem::EffectsSystem(Scene& scene)
		: m_Scene(scene)
	{
		// The world is made with the first tracked component: a running scene without effects allocates none of it.
		m_World = ParticleWorld::Find(scene);
		entt::registry& registry = scene.GetRegistry();
		m_Connections.push_back(registry.on_construct<ParticleSystemComponent>().connect<&EffectsSystem::OnComponentChanged>(*this));
		m_Connections.push_back(registry.on_update<ParticleSystemComponent>().connect<&EffectsSystem::OnComponentChanged>(*this));
		m_Connections.push_back(registry.on_destroy<ParticleSystemComponent>().connect<&EffectsSystem::OnComponentDestroyed>(*this));
		m_Scene.RegisterService<IParticleControl>(*this);
	}

	EffectsSystem::~EffectsSystem()
	{
		m_Scene.UnregisterService<IParticleControl>(*this);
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
		m_Stopped = false;
		for (const entt::entity entity : m_Scene.GetRegistry().view<ParticleSystemComponent>())
			m_Changed.insert(entity);
		SyncComponents();
	}

	void EffectsSystem::OnRuntimeStop()
	{
		// Systems stop in reverse update order, so scripts' OnDestroy runs after this: their calls are answered quietly.
		m_Running = false;
		m_Stopped = true;
		if (m_World)
		{
			for (const Tracked& tracked : m_Tracked)
				m_World->Destroy(tracked.Instance);
			// PlayAt's one-shots belong to this run: a scene started again plays none of them.
			for (const EffectInstanceID instance : m_World->GetInstances())
			{
				if (FindOneShot(instance))
					m_World->Destroy(instance);
			}
		}
		m_Tracked.clear();
		m_Indices.clear();
		m_Changed.clear();
		m_Refused.clear();
		m_Dying.clear();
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
		m_Dying.erase(entity);
	}

	void EffectsSystem::OnEntityDestroying(const Entity& entity)
	{
		const entt::entity handle = static_cast<entt::entity>(entity);
		// Remembered until its component goes with it: calls made meanwhile (other scripts' OnDestroy) are answered quietly.
		if (m_Running && entity.HasComponent<ParticleSystemComponent>())
			m_Dying.insert(handle);
		Untrack(handle);
	}

	void EffectsSystem::Untrack(entt::entity entity)
	{
		m_Changed.erase(entity);
		m_Refused.erase(entity);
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
		{
			m_Refused.erase(handle);
			return;
		}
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
			m_Refused[handle] = std::move(error);
			return;
		}
		m_Refused.erase(handle);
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
		// Every step of every playing scene comes here: one without effects leaves before the step sets anything up.
		if (m_Dying.empty() && m_Changed.empty() && (!m_World || m_World->IsIdle()))
			return;
		Step(timestep);
	}

	void EffectsSystem::Step(float timestep)
	{
		ST_PROFILE_FUNCTION();
		// Entities that survived their announced destruction play again.
		if (!m_Dying.empty())
		{
			m_Changed.insert(m_Dying.begin(), m_Dying.end());
			m_Dying.clear();
		}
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

	//////////////////////////////////////////////////////////////////////////
	// IParticleControl
	//////////////////////////////////////////////////////////////////////////

	EffectInstanceID EffectsSystem::RequireInstance(Entity entity, std::string* outError)
	{
		if (!entity || entity.GetScene() != &m_Scene)
		{
			Fail(outError, "the entity does not exist in this scene");
			return 0;
		}
		const ParticleSystemComponent* component = entity.TryGetComponent<ParticleSystemComponent>();
		if (!component)
		{
			Fail(outError, fmt::format("'{}' has no ParticleSystem component", entity.GetName()));
			return 0;
		}
		// A component added or changed since the last step (an instantiated prefab, a new Effect) is reached at once.
		SyncComponents();
		const EffectInstanceID instance = FindInstance(entity);
		if (instance != 0)
			return instance;
		// No reason once play has ended, or for an entity being destroyed: its effect ended with it, which is no misuse.
		if (!m_Running)
		{
			if (!m_Stopped)
				Fail(outError, "the scene is not running");
		}
		else if (static_cast<uint64_t>(component->Effect) == 0)
			Fail(outError, fmt::format("'{}' plays no effect (its ParticleSystem has no Effect asset)", entity.GetName()));
		else if (const auto refused = m_Refused.find(static_cast<entt::entity>(entity)); refused != m_Refused.end())
			Fail(outError, fmt::format("the effect of '{}' could not start: {}", entity.GetName(), refused->second));
		return 0;
	}

	const ParticleInstanceSettings* EffectsSystem::FindOneShot(EffectInstanceID instance) const
	{
		const ParticleInstanceSettings* settings = m_World && instance != 0 ? m_World->GetInstanceSettings(instance) : nullptr;
		return settings && static_cast<uint64_t>(settings->Entity) == 0 ? settings : nullptr;
	}

	bool EffectsSystem::Play(Entity entity, std::string* outError)
	{
		const EffectInstanceID instance = RequireInstance(entity, outError);
		return instance != 0 && m_World->Play(instance);
	}

	bool EffectsSystem::Stop(Entity entity, bool clear, std::string* outError)
	{
		const EffectInstanceID instance = RequireInstance(entity, outError);
		return instance != 0 && m_World->Stop(instance, clear);
	}

	bool EffectsSystem::Pause(Entity entity, std::string* outError)
	{
		const EffectInstanceID instance = RequireInstance(entity, outError);
		return instance != 0 && m_World->Pause(instance);
	}

	bool EffectsSystem::Restart(Entity entity, std::string* outError)
	{
		const EffectInstanceID instance = RequireInstance(entity, outError);
		return instance != 0 && m_World->Restart(instance);
	}

	bool EffectsSystem::Emit(Entity entity, uint32_t count, int32_t emitter, std::string* outError)
	{
		const EffectInstanceID instance = RequireInstance(entity, outError);
		return instance != 0 && m_World->Emit(instance, count, emitter, outError);
	}

	EffectInstanceID EffectsSystem::QueryInstance(Entity entity, std::string* outError)
	{
		std::string error;
		const EffectInstanceID instance = RequireInstance(entity, &error);
		// An effect that does not play (no Effect asset, refused by the budget) answers false: only misuse is an error.
		if (instance == 0 && (!entity || entity.GetScene() != &m_Scene || !entity.HasComponent<ParticleSystemComponent>()))
			Fail(outError, std::move(error));
		return instance;
	}

	bool EffectsSystem::IsPlaying(Entity entity, std::string* outError)
	{
		const EffectInstanceID instance = QueryInstance(entity, outError);
		return instance != 0 && m_World->IsPlaying(instance);
	}

	bool EffectsSystem::IsAlive(Entity entity, std::string* outError)
	{
		const EffectInstanceID instance = QueryInstance(entity, outError);
		return instance != 0 && m_World->IsAlive(instance);
	}

	bool EffectsSystem::SetParameter(Entity entity, std::string_view name, const glm::vec4& value, std::string* outError)
	{
		const EffectInstanceID instance = RequireInstance(entity, outError);
		return instance != 0 && m_World->SetParameter(instance, name, value, outError);
	}

	bool EffectsSystem::SetSimulationSpeed(Entity entity, float speed, std::string* outError)
	{
		if (!std::isfinite(speed) || speed < 0.0f)
		{
			Fail(outError, "the simulation speed must be finite and at least 0");
			return false;
		}
		const EffectInstanceID instance = RequireInstance(entity, outError);
		return instance != 0 && m_World->SetSpeed(instance, speed);
	}

	EffectInstanceID EffectsSystem::PlayAt(AssetHandle effect, const glm::vec3& position, const glm::quat& rotation, float scale, std::string* outError)
	{
		if (!m_Running)
		{
			// After play ended (a death effect in OnDestroy when play stops) nothing plays, and that is no misuse.
			if (!m_Stopped)
				Fail(outError, "the scene is not running");
			return 0;
		}
		AssetManagerBase* assets = m_Scene.GetAssetManager();
		if (static_cast<uint64_t>(effect) == 0 || !assets || !assets->IsHandleValid(effect) || assets->GetAssetType(effect) != AssetType::ParticleSystem)
		{
			Fail(outError, fmt::format("asset {} is no particle system", effect.ToString()));
			return 0;
		}
		const float rotationLength = glm::length(rotation);
		if (!IsFinite(position) || !std::isfinite(rotationLength) || !(rotationLength > 1e-6f))
		{
			Fail(outError, "the position must be finite and the rotation a finite, non-zero quaternion");
			return 0;
		}
		if (!std::isfinite(scale) || !(scale > 0.0f))
		{
			Fail(outError, "the scale must be finite and positive");
			return 0;
		}
		ParticleInstanceSettings settings;
		settings.Effect = effect;
		ParticlePose pose;
		pose.Position = position;
		pose.Rotation = rotation / rotationLength;
		pose.Scale = glm::vec3(scale);
		return GetWorld().Create(settings, pose, true, outError);
	}

	bool EffectsSystem::StopInstance(EffectInstanceID instance, bool clear, std::string* outError)
	{
		if (!FindOneShot(instance))
		{
			Fail(outError, m_World && m_World->Exists(instance) ? "the instance belongs to an entity's ParticleSystem (stop it through the entity)"
				: "the effect has ended");
			return false;
		}
		return m_World->Stop(instance, clear);
	}

	bool EffectsSystem::IsInstanceAlive(EffectInstanceID instance)
	{
		return FindOneShot(instance) && m_World->IsAlive(instance);
	}

	bool EffectsSystem::SpawnDecal(AssetHandle, const glm::vec3&, const glm::quat&, const glm::vec3&, float, float, std::string* outError)
	{
		// IParticleControl lets a provider whose renderer keeps no transient decals fail these: this engine's keeps none yet.
		Fail(outError, "transient decals are not available (the renderer keeps none)");
		return false;
	}

	void EffectsSystem::ClearDecals()
	{
		// No transient decals are kept (SpawnDecal fails), so there are none to clear.
	}

}
