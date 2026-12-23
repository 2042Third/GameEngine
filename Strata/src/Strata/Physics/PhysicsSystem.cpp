#include "stpch.h"
#include "Strata/Physics/PhysicsSystem.h"

#include "Strata/Math/Math.h"
#include "Strata/Physics/CharacterControllers.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneWorkBudget.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace Strata
{

	namespace
	{

		PhysicsSettings& GetDefaultSettingsStorage()
		{
			static PhysicsSettings s_DefaultSettings;
			return s_DefaultSettings;
		}

		// What the worlds of each scene (by Scene::GetLineageID) needed beyond their capacities, in this process.
		std::unordered_map<UUID, PhysicsCapacityDemand>& GetCapacityDemandStorage()
		{
			static std::unordered_map<UUID, PhysicsCapacityDemand> s_Demands;
			return s_Demands;
		}

		// Bitwise comparison, so that a non-finite gravity is not re-applied (and re-rejected) every step.
		bool IsSameVector(const glm::vec3& a, const glm::vec3& b)
		{
			return std::memcmp(&a, &b, sizeof(glm::vec3)) == 0;
		}

		template<typename Component>
		bool HasAny(const entt::registry& registry)
		{
			const auto* storage = registry.storage<Component>();
			return storage && !storage->empty();
		}

		// Layers collide when both the physics settings and the scene's copy of the project's layer matrix let them.
		std::array<uint32_t, c_PhysicsLayerCount> CombineLayerMasks(const PhysicsSettings& settings, const Scene& scene)
		{
			std::array<uint32_t, c_PhysicsLayerCount> masks;
			const PhysicsLayerSettings& layers = scene.GetPhysicsLayers();
			for (uint32_t layer = 0; layer < c_PhysicsLayerCount; layer++)
				masks[layer] = settings.LayerCollisionMasks[layer] & layers.CollisionMasks[layer];
			return masks;
		}

	}

	PhysicsSystem::PhysicsSystem(Scene& scene)
		: m_Scene(scene), m_Settings(GetDefaultSettings()), m_CollisionShapes(scene, *this)
	{
		m_Scene.RegisterService<ICollisionEventSource>(*this);
		m_Scene.RegisterService<IBodyMotionQuery>(*this);
		m_Scene.RegisterService<IBodyControl>(*this);
		m_Scene.RegisterService<IPhysicsQueries>(*this);
		m_Scene.RegisterService<ICharacterControl>(*this);
		m_Scene.RegisterService<IPhysicsCapacity>(*this);
		m_Scene.RegisterService<IPhysicsDiagnostics>(*this);
		m_Scene.RegisterService<ICollisionShapes>(m_CollisionShapes);
		m_Scene.RegisterService<IJointControl>(*this);
		m_Scene.GetRegistry().ctx().insert_or_assign(PhysicsJointGizmoSource { this });
	}

	PhysicsSystem::~PhysicsSystem()
	{
		OnRuntimeStop();
		m_Scene.UnregisterService<ICollisionShapes>(m_CollisionShapes);
		entt::registry& registry = m_Scene.GetRegistry();
		if (const PhysicsJointGizmoSource* source = registry.ctx().find<PhysicsJointGizmoSource>(); source && source->System == this)
			registry.ctx().erase<PhysicsJointGizmoSource>();
		m_Scene.UnregisterService<IJointControl>(*this);
		m_Scene.UnregisterService<IPhysicsDiagnostics>(*this);
		m_Scene.UnregisterService<IPhysicsCapacity>(*this);
		m_Scene.UnregisterService<ICharacterControl>(*this);
		m_Scene.UnregisterService<IPhysicsQueries>(*this);
		m_Scene.UnregisterService<IBodyControl>(*this);
		m_Scene.UnregisterService<IBodyMotionQuery>(*this);
		m_Scene.UnregisterService<ICollisionEventSource>(*this);
	}

	void PhysicsSystem::SetDefaultSettings(const PhysicsSettings& settings)
	{
		GetDefaultSettingsStorage() = settings;
	}

	const PhysicsSettings& PhysicsSystem::GetDefaultSettings()
	{
		return GetDefaultSettingsStorage();
	}

	void PhysicsSystem::OnRuntimeStart()
	{
		ST_PROFILE_FUNCTION();

		if (m_Running)
			return;

		m_Running = true;
		// A loaded scene whose world was prepared before it ran (PrepareLoadedScene): its bodies exist already, and its
		// signals were connected from the start, so it is exact.
		if (Scope<PreparedPhysicsWorld> prepared = m_Scene.TakePreparedState<PreparedPhysicsWorld>(); prepared && prepared->World)
		{
			while (!prepared->World->BuildSlice(c_PrepareBodiesPerSlice))
				continue;
			const PhysicsSettings settings = prepared->World->GetSettings();
			AdoptWorld(std::move(prepared->World), settings);
			return;
		}
		if (SceneHasPhysicsComponents())
		{
			CreateWorld();
			return;
		}

		// No physics yet: create the world only once a physics component appears.
		entt::registry& registry = m_Scene.GetRegistry();
		m_CreationConnections.emplace_back(registry.on_construct<RigidBodyComponent>().connect<&PhysicsSystem::OnPhysicsComponentAdded>(*this));
		m_CreationConnections.emplace_back(registry.on_construct<BoxColliderComponent>().connect<&PhysicsSystem::OnPhysicsComponentAdded>(*this));
		m_CreationConnections.emplace_back(registry.on_construct<SphereColliderComponent>().connect<&PhysicsSystem::OnPhysicsComponentAdded>(*this));
		m_CreationConnections.emplace_back(registry.on_construct<CapsuleColliderComponent>().connect<&PhysicsSystem::OnPhysicsComponentAdded>(*this));
		m_CreationConnections.emplace_back(registry.on_construct<MeshColliderComponent>().connect<&PhysicsSystem::OnPhysicsComponentAdded>(*this));
		m_CreationConnections.emplace_back(registry.on_construct<CharacterControllerComponent>().connect<&PhysicsSystem::OnPhysicsComponentAdded>(*this));
	}

	PhysicsCapacityDemand PhysicsSystem::GetRememberedCapacityDemand(UUID sceneLineage)
	{
		const auto& demands = GetCapacityDemandStorage();
		auto it = demands.find(sceneLineage);
		return it != demands.end() ? it->second : PhysicsCapacityDemand();
	}

	void PhysicsSystem::ForgetCapacityDemands()
	{
		GetCapacityDemandStorage().clear();
	}

	void PhysicsSystem::OnRuntimeStop()
	{
		m_CreationConnections.clear();
		m_WorldRequested = false;
		m_Running = false;
		m_ReservedBodies = 0;
		if (m_World)
		{
			// What this world lacked, the scene's next world gets.
			const PhysicsCapacityDemand demand = m_World->GetCapacityDemand();
			if (!demand.IsEmpty())
			{
				PhysicsCapacityDemand& remembered = GetCapacityDemandStorage()[m_Scene.GetLineageID()];
				remembered.Bodies = std::max(remembered.Bodies, demand.Bodies);
				remembered.ContactConstraints = std::max(remembered.ContactConstraints, demand.ContactConstraints);
			}
		}
		m_World.reset(); // Bodies are destroyed without collision events: the whole world goes away
	}

	void PhysicsSystem::OnUpdate(Timestep)
	{
		ApplyPendingChanges();
		if (!m_World)
			return;
		DispatchCollisionEvents();
		DispatchJointBreakEvents();
	}

	void PhysicsSystem::OnFixedUpdate(float timestep)
	{
		ST_PROFILE_FUNCTION();

		ApplyPendingChanges();
		if (!m_World)
			return;

		SyncGravity();
		SyncLayers();
		SyncSimulationSettings();
		m_World->Simulate(timestep);
		DispatchCollisionEvents();
		DispatchJointBreakEvents();
	}

	PhysicsCapacityInfo PhysicsSystem::GetCapacityInfo() const
	{
		return m_World ? m_World->GetCapacityInfo() : PhysicsCapacityInfo();
	}

	void PhysicsSystem::Reserve(uint32_t bodies)
	{
		m_ReservedBodies = bodies;
		if (m_World)
			m_World->Reserve(bodies);
	}

	PhysicsStepInfo PhysicsSystem::GetStepInfo() const
	{
		return m_World ? m_World->GetStepInfo() : PhysicsStepInfo();
	}

	void PhysicsSystem::SetDetailedStats(bool detailed)
	{
		m_DetailedStats = detailed;
		if (m_World)
			m_World->SetDetailedStats(detailed);
	}

	CollisionListenerID PhysicsSystem::AddCollisionListener(CollisionCallback callback, CollisionListenerScope scope)
	{
		if (!callback)
			return c_InvalidCollisionListener;

		Ref<CollisionListener> listener = CreateRef<CollisionListener>();
		listener->ID = m_NextListenerID++;
		listener->Callback = std::move(callback);
		listener->Scope = scope;
		m_CollisionListeners.push_back(listener);
		UpdateContactTracking();
		return listener->ID;
	}

	void PhysicsSystem::WatchCollisions(UUID entity)
	{
		if (m_CollisionWatches[entity]++ == 0 && m_World)
			m_World->SetContactInterest(entity, true);
	}

	void PhysicsSystem::UnwatchCollisions(UUID entity)
	{
		auto it = m_CollisionWatches.find(entity);
		if (it == m_CollisionWatches.end())
			return;
		if (--it->second > 0)
			return;
		m_CollisionWatches.erase(it);
		if (m_World)
			m_World->SetContactInterest(entity, false);
	}

	void PhysicsSystem::UpdateContactTracking()
	{
		if (!m_World)
			return;
		const bool trackAll = std::any_of(m_CollisionListeners.begin(), m_CollisionListeners.end(),
			[](const Ref<CollisionListener>& listener) { return listener->Scope == CollisionListenerScope::AllEntities; });
		m_World->SetTrackAllContacts(trackAll);
	}

	bool PhysicsSystem::IsWatchingCollisions(UUID entity) const
	{
		return m_CollisionWatches.find(entity) != m_CollisionWatches.end();
	}

	bool PhysicsSystem::RemoveCollisionListener(CollisionListenerID id)
	{
		auto it = std::find_if(m_CollisionListeners.begin(), m_CollisionListeners.end(), [id](const Ref<CollisionListener>& listener) { return listener->ID == id; });
		if (it == m_CollisionListeners.end())
			return false;

		// A dispatch in progress holds its own references; the flag stops it from calling this listener again.
		(*it)->Removed = true;
		m_CollisionListeners.erase(it);
		UpdateContactTracking();
		return true;
	}

	bool PhysicsSystem::SetGravity(const glm::vec3& gravity)
	{
		if (!std::isfinite(gravity.x) || !std::isfinite(gravity.y) || !std::isfinite(gravity.z))
			return false;

		m_Scene.GetSettings().Gravity = gravity;
		m_AppliedGravity = gravity;
		if (m_World)
			m_World->SetGravity(gravity);
		return true;
	}

	glm::vec3 PhysicsSystem::GetGravity() const
	{
		return m_World ? m_World->GetGravity() : m_Scene.GetSettings().Gravity;
	}

	void PhysicsSystem::SetLayersCollide(uint32_t layerA, uint32_t layerB, bool collide)
	{
		if (layerA >= c_PhysicsLayerCount || layerB >= c_PhysicsLayerCount)
		{
			ST_CORE_WARN("Physics: cannot change the collision of layers {} and {}: layers range from 0 to {}", layerA, layerB, c_PhysicsLayerCount - 1);
			return;
		}
		m_Scene.GetPhysicsLayers().SetCollide(layerA, layerB, collide);
		if (m_World)
			SyncLayers();
	}

	bool PhysicsSystem::DoLayersCollide(uint32_t layerA, uint32_t layerB) const
	{
		return m_Settings.DoLayersCollide(layerA, layerB) && m_Scene.GetPhysicsLayers().DoCollide(layerA, layerB);
	}

	std::array<uint32_t, c_PhysicsLayerCount> PhysicsSystem::GetEffectiveLayerMasks() const
	{
		return CombineLayerMasks(m_Settings, m_Scene);
	}

	void PhysicsSystem::SyncLayers()
	{
		const std::array<uint32_t, c_PhysicsLayerCount> masks = GetEffectiveLayerMasks();
		if (masks == m_AppliedLayerMasks)
			return;
		m_AppliedLayerMasks = masks;
		m_World->SetLayerCollisionMasks(masks);
	}

	void PhysicsSystem::SyncSimulationSettings()
	{
		const uint64_t version = PhysicsSimulationSettings::GetProviderVersion();
		if (m_SimulationVersion == version)
			return;
		m_SimulationVersion = version;
		m_World->SetSimulationTuning(PhysicsSimulationSettings::Apply(m_Settings, &m_SimulationSource));
	}

	PhysicsStats PhysicsSystem::GetStats() const
	{
		PhysicsStats stats = m_World ? m_World->GetStats() : PhysicsStats();
		stats.DroppedSteps = m_Scene.GetDroppedFixedStepCount();
		return stats;
	}

	bool PhysicsSystem::HasBody(Entity entity)
	{
		ApplyPendingChanges();
		return m_World && m_World->HasBody(entity);
	}

	Entity PhysicsSystem::GetBodyEntity(Entity entity)
	{
		ApplyPendingChanges();
		return m_World ? m_World->GetBodyEntity(entity) : Entity();
	}

	glm::vec3 PhysicsSystem::GetLinearVelocity(Entity entity)
	{
		ApplyPendingChanges();
		return m_World ? m_World->GetLinearVelocity(entity) : glm::vec3(0.0f);
	}

	bool PhysicsSystem::SetLinearVelocity(Entity entity, const glm::vec3& velocity)
	{
		ApplyPendingChanges();
		return m_World && m_World->SetLinearVelocity(entity, velocity);
	}

	glm::vec3 PhysicsSystem::GetAngularVelocity(Entity entity)
	{
		ApplyPendingChanges();
		return m_World ? m_World->GetAngularVelocity(entity) : glm::vec3(0.0f);
	}

	bool PhysicsSystem::SetAngularVelocity(Entity entity, const glm::vec3& velocity)
	{
		ApplyPendingChanges();
		return m_World && m_World->SetAngularVelocity(entity, velocity);
	}

	Entity PhysicsSystem::GetSimulatingBody(Entity entity)
	{
		// Entities below a body move with it, rotation included.
		for (Entity current = entity; current.IsValid(); current = current.GetParent())
		{
			if (current.HasComponent<RigidBodyComponent>())
				return current;
		}
		return Entity();
	}

	bool PhysicsSystem::IsDynamicBody(Entity entity)
	{
		const RigidBodyComponent* rigidBody = entity.IsValid() ? entity.TryGetComponent<RigidBodyComponent>() : nullptr;
		return rigidBody && rigidBody->Type == RigidBodyType::Dynamic;
	}

	std::optional<glm::vec3> PhysicsSystem::GetPointVelocity(Entity entity, const glm::vec3& worldPoint)
	{
		ApplyPendingChanges();
		if (!m_World || !m_World->HasBody(entity))
			return std::nullopt;
		const glm::vec3 origin = glm::vec3(m_Scene.GetWorldTransform(entity)[3]);
		return m_World->GetLinearVelocity(entity) + glm::cross(m_World->GetAngularVelocity(entity), worldPoint - origin);
	}

	bool PhysicsSystem::AddForce(Entity entity, const glm::vec3& force)
	{
		ApplyPendingChanges();
		return m_World && m_World->AddForce(entity, force);
	}

	bool PhysicsSystem::AddForceAtPosition(Entity entity, const glm::vec3& force, const glm::vec3& worldPosition)
	{
		ApplyPendingChanges();
		return m_World && m_World->AddForceAtPosition(entity, force, worldPosition);
	}

	bool PhysicsSystem::AddImpulse(Entity entity, const glm::vec3& impulse)
	{
		ApplyPendingChanges();
		return m_World && m_World->AddImpulse(entity, impulse);
	}

	bool PhysicsSystem::AddImpulseAtPosition(Entity entity, const glm::vec3& impulse, const glm::vec3& worldPosition)
	{
		ApplyPendingChanges();
		return m_World && m_World->AddImpulseAtPosition(entity, impulse, worldPosition);
	}

	bool PhysicsSystem::AddTorque(Entity entity, const glm::vec3& torque)
	{
		ApplyPendingChanges();
		return m_World && m_World->AddTorque(entity, torque);
	}

	bool PhysicsSystem::AddAngularImpulse(Entity entity, const glm::vec3& impulse)
	{
		ApplyPendingChanges();
		return m_World && m_World->AddAngularImpulse(entity, impulse);
	}

	bool PhysicsSystem::SetGravityScale(Entity entity, float gravityScale)
	{
		ApplyPendingChanges();
		return m_World && m_World->SetGravityScale(entity, gravityScale);
	}

	bool PhysicsSystem::IsSleeping(Entity entity)
	{
		ApplyPendingChanges();
		return m_World && m_World->IsSleeping(entity);
	}

	bool PhysicsSystem::WakeUp(Entity entity)
	{
		ApplyPendingChanges();
		return m_World && m_World->WakeUp(entity);
	}

	bool PhysicsSystem::Teleport(Entity entity, const glm::vec3& position, const glm::quat& rotation)
	{
		ApplyPendingChanges();
		return m_World && m_World->Teleport(entity, position, rotation);
	}

	std::optional<RaycastHit> PhysicsSystem::Raycast(const glm::vec3& origin, const glm::vec3& direction, float maxDistance, uint32_t layerMask, Entity ignoreEntity, bool includeTriggers)
	{
		ApplyPendingChanges();
		if (!m_World)
			return std::nullopt;
		return m_World->Raycast(origin, direction, maxDistance, layerMask, ignoreEntity, includeTriggers);
	}

	std::vector<RaycastHit> PhysicsSystem::RaycastAll(const glm::vec3& origin, const glm::vec3& direction, float maxDistance, uint32_t layerMask, Entity ignoreEntity, bool includeTriggers)
	{
		ApplyPendingChanges();
		if (!m_World)
			return {};
		return m_World->RaycastAll(origin, direction, maxDistance, layerMask, ignoreEntity, includeTriggers);
	}

	std::vector<Entity> PhysicsSystem::OverlapSphere(const glm::vec3& center, float radius, uint32_t layerMask, bool includeTriggers)
	{
		ApplyPendingChanges();
		if (!m_World)
			return {};
		return m_World->OverlapSphere(center, radius, layerMask, includeTriggers);
	}

	std::vector<Entity> PhysicsSystem::OverlapBox(const glm::vec3& center, const glm::vec3& halfExtents, const glm::quat& rotation, uint32_t layerMask, bool includeTriggers)
	{
		ApplyPendingChanges();
		if (!m_World)
			return {};
		return m_World->OverlapBox(center, halfExtents, rotation, layerMask, includeTriggers);
	}

	std::optional<float> PhysicsSystem::FindFootprintDistance(Entity entity, const glm::vec3& point)
	{
		ApplyPendingChanges();
		if (!entity.IsValid() || !std::isfinite(point.x) || !std::isfinite(point.z))
			return std::nullopt;
		const glm::vec2 from(point.x, point.z);
		// A character's capsule stands upright on the entity's origin whatever its rotation and scale.
		if (m_World && m_World->HasCharacterController(entity))
		{
			const glm::vec3 origin(m_Scene.GetWorldTransform(entity)[3]);
			const float distance = glm::distance(from, glm::vec2(origin.x, origin.z)) - GetCharacterRadius(entity.GetComponent<CharacterControllerComponent>());
			return std::isfinite(distance) ? std::optional<float>(std::max(distance, 0.0f)) : std::nullopt;
		}

		// The entity's body: a trigger is no obstacle (an agent sent to a checkpoint walks into it).
		const RigidBodyComponent* body = entity.TryGetComponent<RigidBodyComponent>();
		if (body && body->IsTrigger)
			return std::nullopt;
		std::optional<float> nearest = FindColliderFootprintDistance(entity, from);
		if (!body)
			return nearest; // A static body of its own colliders: the colliders below it are bodies of their own

		// As PhysicsWorld composes a rigid body: the colliders of its active descendants, down to those with a body of their own.
		m_FootprintStack.clear();
		if (const RelationshipComponent* relationship = entity.TryGetComponent<RelationshipComponent>())
		{
			for (const UUID child : relationship->Children)
			{
				if (const Entity childEntity = m_Scene.GetEntityByUUID(child))
					m_FootprintStack.push_back(childEntity);
			}
		}
		while (!m_FootprintStack.empty())
		{
			const Entity part = m_FootprintStack.back();
			m_FootprintStack.pop_back();
			if (!part.IsValid() || part.HasComponent<RigidBodyComponent>() || !m_Scene.IsActiveInHierarchy(part))
				continue;
			if (const std::optional<float> distance = FindColliderFootprintDistance(part, from))
				nearest = nearest ? std::min(*nearest, *distance) : *distance;
			if (const RelationshipComponent* relationship = part.TryGetComponent<RelationshipComponent>())
			{
				for (const UUID child : relationship->Children)
				{
					if (const Entity childEntity = m_Scene.GetEntityByUUID(child))
						m_FootprintStack.push_back(childEntity);
				}
			}
		}
		return nearest;
	}

	std::optional<float> PhysicsSystem::FindColliderFootprintDistance(Entity entity, const glm::vec2& point) const
	{
		const BoxColliderComponent* box = entity.TryGetComponent<BoxColliderComponent>();
		const SphereColliderComponent* sphere = entity.TryGetComponent<SphereColliderComponent>();
		const CapsuleColliderComponent* capsule = entity.TryGetComponent<CapsuleColliderComponent>();
		if (!box && !sphere && !capsule)
			return std::nullopt;
		glm::vec3 translation(0.0f);
		glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
		glm::vec3 scale(1.0f);
		if (!Math::DecomposeTransform(m_Scene.GetWorldTransform(entity), translation, rotation, scale))
			return std::nullopt;
		// As PhysicsWorld scales colliders: boxes per axis, spheres by the largest axis, capsules' radii by the larger of X and Z.
		const glm::vec3 absoluteScale = glm::abs(scale);
		const auto placeCenter = [&](const glm::vec3& offset)
		{
			const glm::vec3 center = translation + rotation * (offset * scale);
			return glm::vec2(center.x, center.z);
		};
		std::optional<float> nearest;
		const auto add = [&](float distance)
		{
			if (std::isfinite(distance))
				nearest = std::max(nearest ? std::min(*nearest, distance) : distance, 0.0f);
		};
		if (box)
		{
			// Upright: turned only about Y, its local X and Z across the ground (a box tipped on its side keeps its turn).
			glm::vec3 axisX = rotation * glm::vec3(1.0f, 0.0f, 0.0f);
			glm::vec2 across(axisX.x, axisX.z);
			if (glm::length(across) < 1.0e-3f)
			{
				const glm::vec3 axisZ = rotation * glm::vec3(0.0f, 0.0f, 1.0f);
				across = glm::vec2(axisZ.z, -axisZ.x);
			}
			across = glm::length(across) > 1.0e-6f ? glm::normalize(across) : glm::vec2(1.0f, 0.0f);
			const glm::vec2 along(-across.y, across.x);
			const glm::vec2 halfExtents = glm::vec2(std::abs(box->HalfExtents.x) * absoluteScale.x, std::abs(box->HalfExtents.z) * absoluteScale.z);
			const glm::vec2 local = point - placeCenter(box->Offset);
			const glm::vec2 outside = glm::max(glm::abs(glm::vec2(glm::dot(local, across), glm::dot(local, along))) - halfExtents, glm::vec2(0.0f));
			add(glm::length(outside));
		}
		if (sphere)
			add(glm::distance(point, placeCenter(sphere->Offset)) - std::abs(sphere->Radius) * std::max({ absoluteScale.x, absoluteScale.y, absoluteScale.z }));
		if (capsule)
			add(glm::distance(point, placeCenter(capsule->Offset)) - std::abs(capsule->Radius) * std::max(absoluteScale.x, absoluteScale.z));
		return nearest;
	}

	bool PhysicsSystem::HasCharacterController(Entity entity)
	{
		ApplyPendingChanges();
		return m_World && m_World->HasCharacterController(entity);
	}

	bool PhysicsSystem::MoveCharacter(Entity entity, const glm::vec3& velocity)
	{
		ApplyPendingChanges();
		return m_World && m_World->MoveCharacter(entity, velocity);
	}

	bool PhysicsSystem::JumpCharacter(Entity entity, float speed)
	{
		ApplyPendingChanges();
		return m_World && m_World->JumpCharacter(entity, speed);
	}

	bool PhysicsSystem::TeleportCharacter(Entity entity, const glm::vec3& position)
	{
		ApplyPendingChanges();
		return m_World && m_World->TeleportCharacter(entity, position);
	}

	bool PhysicsSystem::AddCharacterMotion(Entity entity, const glm::vec3& displacement)
	{
		ApplyPendingChanges();
		return m_World && m_World->AddCharacterMotion(entity, displacement);
	}

	std::optional<CharacterState> PhysicsSystem::GetCharacterState(Entity entity)
	{
		ApplyPendingChanges();
		return m_World ? m_World->GetCharacterState(entity) : std::nullopt;
	}

	bool PhysicsSystem::HasPhysicsComponents(const Scene& scene)
	{
		const entt::registry& registry = scene.GetRegistry();
		return HasAny<RigidBodyComponent>(registry) || HasAny<BoxColliderComponent>(registry) || HasAny<SphereColliderComponent>(registry)
			|| HasAny<CapsuleColliderComponent>(registry) || HasAny<MeshColliderComponent>(registry) || HasAny<CharacterControllerComponent>(registry);
	}

	bool PhysicsSystem::SceneHasPhysicsComponents() const
	{
		return HasPhysicsComponents(m_Scene);
	}

	PhysicsSettings PhysicsSystem::MakeWorldSettings(const Scene& scene, const PhysicsSettings& defaults)
	{
		// The scene's capacities win over the defaults; those left automatic are sized by the world, for at least what an
		// earlier world of this scene needed.
		PhysicsSettings settings = defaults;
		const PhysicsCapacitySettings& capacity = scene.GetSettings().PhysicsCapacity;
		if (capacity.MaxBodies != 0)
			settings.MaxBodies = capacity.MaxBodies;
		if (capacity.MaxContactConstraints != 0)
			settings.MaxContactConstraints = capacity.MaxContactConstraints;
		// The scene's layer matrix (its copy of the project's) as it is when the world starts.
		settings.LayerCollisionMasks = CombineLayerMasks(defaults, scene);
		// The project's tuning over the defaults' (read on the main thread: the start of play, a load's preparation).
		return PhysicsSimulationSettings::Apply(settings);
	}

	bool PhysicsSystem::PrepareLoadedScene(Scene& scene, SceneWorkBudget& budget)
	{
		if (!HasPhysicsComponents(scene))
			return true;
		ST_PROFILE_FUNCTION();
		PreparedPhysicsWorld* prepared = scene.GetPreparedState<PreparedPhysicsWorld>();
		if (!prepared)
		{
			// Without a free box3d world the scene's start reports it (see CreateWorld).
			if (!PhysicsWorld::HasFreeWorld())
				return true;
			Scope<PreparedPhysicsWorld> state = CreateScope<PreparedPhysicsWorld>();
			state->World = CreateScope<PhysicsWorld>(scene, MakeWorldSettings(scene, GetDefaultSettings()), GetRememberedCapacityDemand(scene.GetLineageID()),
				PhysicsBuildMode::Sliced);
			prepared = &scene.SetPreparedState(std::move(state));
		}
		do
		{
			if (prepared->World->BuildSlice(c_PrepareBodiesPerSlice))
				return true;
		} while (budget.HasTime());
		return false;
	}

	void PhysicsSystem::OnPhysicsComponentAdded(entt::registry&, entt::entity)
	{
		// Created later: the component is usually filled in right after it is added.
		m_WorldRequested = true;
	}

	void PhysicsSystem::CreateWorld()
	{
		if (!PhysicsWorld::HasFreeWorld())
		{
			// box3d holds a fixed number of worlds at once (B3_MAX_WORLDS): the scene plays without physics rather than
			// overrunning it.
			m_WorldRequested = false;
			if (!m_ReportedNoWorld)
				ST_CORE_ERROR("Physics: scene '{}' plays without physics: every physics world the engine can hold at once is in use", m_Scene.GetName());
			m_ReportedNoWorld = true;
			return;
		}
		const PhysicsSettings settings = MakeWorldSettings(m_Scene, m_Settings);
		AdoptWorld(CreateScope<PhysicsWorld>(m_Scene, settings, GetRememberedCapacityDemand(m_Scene.GetLineageID())), settings);
	}

	void PhysicsSystem::AdoptWorld(Scope<PhysicsWorld> world, const PhysicsSettings& settings)
	{
		m_CreationConnections.clear();
		m_WorldRequested = false;
		m_World = std::move(world);
		m_AppliedGravity = m_Scene.GetSettings().Gravity;
		m_AppliedLayerMasks = settings.LayerCollisionMasks;
		if (m_ReservedBodies > 0)
			m_World->Reserve(m_ReservedBodies);
		m_World->SetDetailedStats(m_DetailedStats);
		// The world was made with the project's section as it was then; the next fixed step reads it again (a prepared world
		// may be older than a change), and applies only what differs.
		m_SimulationVersion.reset();
		PhysicsSimulationSettings::Apply(m_Settings, &m_SimulationSource);
		// Contacts are tracked for the listeners and watches registered so far.
		UpdateContactTracking();
		for (const auto& [entity, count] : m_CollisionWatches)
			m_World->SetContactInterest(entity, true);
	}

	void PhysicsSystem::ApplyPendingChanges()
	{
		if (!m_Running)
			return;

		if (!m_World)
		{
			// The components may have been removed again before the world was needed.
			if (m_WorldRequested && SceneHasPhysicsComponents())
				CreateWorld();
			return;
		}
		m_World->ApplyPendingChanges();
	}

	void PhysicsSystem::SyncGravity()
	{
		const glm::vec3 gravity = m_Scene.GetSettings().Gravity;
		if (IsSameVector(gravity, m_AppliedGravity))
			return;

		m_AppliedGravity = gravity;
		if (!m_World->SetGravity(gravity))
			ST_CORE_WARN("Physics: scene '{}' has a non-finite gravity {}; the previous gravity is kept", m_Scene.GetName(), gravity);
	}

	void PhysicsSystem::DispatchCollisionEvents()
	{
		if (!m_World)
			return;

		const std::vector<CollisionEvent> events = m_World->TakeCollisionEvents();
		if (events.empty() || m_CollisionListeners.empty())
			return;

		ST_PROFILE_FUNCTION();

		// Listeners may add or remove listeners while being called; iterate over a snapshot.
		const std::vector<Ref<CollisionListener>> listeners = m_CollisionListeners;
		for (const CollisionEvent& event : events)
		{
			// Watches may change during the dispatch too; each event is judged when its turn comes.
			const bool watched = IsWatchingCollisions(event.AID) || IsWatchingCollisions(event.BID);
			for (const Ref<CollisionListener>& listener : listeners)
			{
				if (listener->Removed || (listener->Scope == CollisionListenerScope::WatchedEntities && !watched))
					continue;
				listener->Callback(event);
			}
		}
	}

	void PhysicsSystem::DispatchJointBreakEvents()
	{
		if (!m_World)
			return;

		// Taken even without listeners: an event belongs to the update that broke the joint.
		const std::vector<JointBreakEvent> events = m_World->TakeJointBreakEvents();
		if (events.empty() || m_JointBreakListeners.empty())
			return;

		ST_PROFILE_FUNCTION();
		// Listeners may add or remove listeners, or destroy entities, while being called; iterate over a snapshot.
		const std::vector<Ref<JointBreakListener>> listeners = m_JointBreakListeners;
		for (const JointBreakEvent& event : events)
		{
			for (const Ref<JointBreakListener>& listener : listeners)
			{
				if (!listener->Removed)
					listener->Callback(event);
			}
		}
	}

	std::optional<PhysicsJointReading> PhysicsSystem::GetJointState(Entity joint)
	{
		ApplyPendingChanges();
		return m_World ? m_World->GetJointState(joint) : std::nullopt;
	}

	PhysicsJointDrive PhysicsSystem::GetJointDrive(Entity joint)
	{
		ApplyPendingChanges();
		return m_World ? m_World->GetJointDrive(joint) : PhysicsJointDrive();
	}

	std::optional<PhysicsJointFrames> PhysicsSystem::GetJointFrames(Entity joint)
	{
		ApplyPendingChanges();
		return m_World ? m_World->GetJointFrames(joint) : std::nullopt;
	}

	std::optional<PhysicsJointReading> PhysicsSystem::PeekJointState(entt::entity joint) const
	{
		return m_World ? m_World->GetJointState(Entity(joint, &m_Scene), false) : std::nullopt;
	}

	std::optional<PhysicsJointFrames> PhysicsSystem::PeekJointFrames(entt::entity joint) const
	{
		return m_World ? m_World->GetJointFrames(Entity(joint, &m_Scene)) : std::nullopt;
	}

	bool PhysicsSystem::BreakJoint(Entity joint)
	{
		ApplyPendingChanges();
		return m_World && m_World->BreakJoint(joint);
	}

	bool PhysicsSystem::RepairJoint(Entity joint)
	{
		ApplyPendingChanges();
		return m_World && m_World->RepairJoint(joint);
	}

	JointBreakListenerID PhysicsSystem::AddJointBreakListener(JointBreakCallback callback)
	{
		if (!callback)
			return c_InvalidJointBreakListener;

		Ref<JointBreakListener> listener = CreateRef<JointBreakListener>();
		listener->ID = m_NextJointBreakListenerID++;
		listener->Callback = std::move(callback);
		m_JointBreakListeners.push_back(listener);
		return listener->ID;
	}

	bool PhysicsSystem::RemoveJointBreakListener(JointBreakListenerID id)
	{
		auto it = std::find_if(m_JointBreakListeners.begin(), m_JointBreakListeners.end(), [id](const Ref<JointBreakListener>& listener) { return listener->ID == id; });
		if (it == m_JointBreakListeners.end())
			return false;

		// A dispatch in progress holds its own references; the flag stops it from calling this listener again.
		(*it)->Removed = true;
		m_JointBreakListeners.erase(it);
		return true;
	}

	PhysicsGrabID PhysicsSystem::Grab(Entity body, const glm::vec3& worldPoint, float maxForce, bool holdRotation)
	{
		ApplyPendingChanges();
		return m_World ? m_World->Grab(body, worldPoint, maxForce, holdRotation) : 0;
	}

	bool PhysicsSystem::MoveGrab(PhysicsGrabID grab, const glm::vec3& position, const glm::quat& rotation)
	{
		return m_World && m_World->MoveGrab(grab, position, rotation);
	}

	bool PhysicsSystem::ReleaseGrab(PhysicsGrabID grab)
	{
		return m_World && m_World->ReleaseGrab(grab);
	}

	bool PhysicsSystem::IsGrabbing(PhysicsGrabID grab)
	{
		ApplyPendingChanges();
		return m_World && m_World->IsGrabbing(grab);
	}

}
