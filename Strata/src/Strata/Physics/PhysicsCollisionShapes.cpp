#include "stpch.h"
#include "Strata/Physics/PhysicsCollisionShapes.h"

#include "Strata/Math/Math.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Physics/PhysicsSystem.h"
#include "Strata/Physics/PhysicsWorld.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <tuple>

namespace Strata
{

	namespace
	{

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		// The world-space bounds of a shape.
		void GetShapeBounds(const CollisionShape& shape, glm::vec3& outMin, glm::vec3& outMax)
		{
			glm::vec3 extents(shape.Radius);
			if (shape.Kind == CollisionShapeKind::Box)
			{
				const glm::mat3 rotation = glm::mat3_cast(shape.Rotation);
				extents = glm::vec3(0.0f);
				for (int axis = 0; axis < 3; axis++)
					extents += glm::abs(rotation[axis]) * shape.HalfExtents[axis];
			}
			else if (shape.Kind == CollisionShapeKind::Capsule)
				extents += glm::abs(shape.Rotation * glm::vec3(0.0f, shape.HalfHeight, 0.0f));
			outMin = shape.Center - extents;
			outMax = shape.Center + extents;
		}

	}

	PhysicsCollisionShapes::PhysicsCollisionShapes(Scene& scene, const PhysicsSystem& physics)
		: m_Scene(scene), m_Physics(physics)
	{
		entt::registry& registry = scene.GetRegistry();
		const auto watch = [&](auto&& sink)
		{
			m_Connections.emplace_back(sink.template connect<&PhysicsCollisionShapes::OnColliderChanged>(*this));
		};
		watch(registry.on_construct<RigidBodyComponent>());
		watch(registry.on_update<RigidBodyComponent>());
		watch(registry.on_destroy<RigidBodyComponent>());
		watch(registry.on_construct<BoxColliderComponent>());
		watch(registry.on_update<BoxColliderComponent>());
		watch(registry.on_destroy<BoxColliderComponent>());
		watch(registry.on_construct<SphereColliderComponent>());
		watch(registry.on_update<SphereColliderComponent>());
		watch(registry.on_destroy<SphereColliderComponent>());
		watch(registry.on_construct<CapsuleColliderComponent>());
		watch(registry.on_update<CapsuleColliderComponent>());
		watch(registry.on_destroy<CapsuleColliderComponent>());
		watch(registry.on_construct<MeshColliderComponent>());
		watch(registry.on_update<MeshColliderComponent>());
		watch(registry.on_destroy<MeshColliderComponent>());
	}

	PhysicsCollisionShapes::~PhysicsCollisionShapes() = default;

	void PhysicsCollisionShapes::OnColliderChanged(entt::registry&, entt::entity)
	{
		m_ColliderChanges++;
	}

	uint64_t PhysicsCollisionShapes::GetStaticVersion() const
	{
		if (m_ColliderChanges != m_SeenColliderChanges || m_Scene.GetTransformsVersion() != m_SeenTransforms || m_Scene.GetHierarchyVersion() != m_SeenHierarchy)
		{
			m_SeenColliderChanges = m_ColliderChanges;
			m_SeenTransforms = m_Scene.GetTransformsVersion();
			m_SeenHierarchy = m_Scene.GetHierarchyVersion();
			m_Version++;
		}
		return m_Version;
	}

	bool PhysicsCollisionShapes::FindMeshBounds(const Ref<const PhysicsMeshData>& data, glm::vec3& outMin, glm::vec3& outMax)
	{
		if (!data || data->Positions.empty())
			return false;
		// Mesh data objects stay the same while their mesh does (PhysicsMeshProvider), so their bounds are kept per object.
		auto it = m_MeshBounds.find(data.get());
		if (it == m_MeshBounds.end() || it->second.Data.expired())
		{
			for (auto entry = m_MeshBounds.begin(); entry != m_MeshBounds.end();)
				entry = entry->second.Data.expired() ? m_MeshBounds.erase(entry) : std::next(entry);
			MeshBounds bounds;
			bounds.Data = data;
			bounds.Min = glm::vec3(std::numeric_limits<float>::max());
			bounds.Max = glm::vec3(-std::numeric_limits<float>::max());
			for (const glm::vec3& position : data->Positions)
			{
				bounds.Min = glm::min(bounds.Min, position);
				bounds.Max = glm::max(bounds.Max, position);
			}
			it = m_MeshBounds.insert_or_assign(data.get(), bounds).first;
		}
		outMin = it->second.Min;
		outMax = it->second.Max;
		return IsFinite(outMin) && IsFinite(outMax);
	}

	uint32_t PhysicsCollisionShapes::GatherShapes(const glm::vec3& center, const glm::vec3& halfExtents, uint32_t layerMask, uint32_t maxShapes,
		std::vector<CollisionShape>& outShapes)
	{
		ST_PROFILE_FUNCTION();
		const PhysicsWorld* world = m_Physics.GetWorld();
		if (!world || maxShapes == 0 || layerMask == 0 || !IsFinite(center) || !IsFinite(halfExtents))
			return 0;
		const glm::vec3 queryMin = center - glm::abs(halfExtents);
		const glm::vec3 queryMax = center + glm::abs(halfExtents);

		m_Candidates.clear();
		const std::vector<Entity> bodies = world->OverlapBox(center, glm::abs(halfExtents), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), layerMask, false);
		for (const Entity& body : bodies)
		{
			if (!body)
				continue;
			const RigidBodyComponent* rigidBody = body.TryGetComponent<RigidBodyComponent>();
			if (rigidBody && rigidBody->IsTrigger)
				continue;
			const uint32_t layer = rigidBody ? rigidBody->Layer : 0u;
			if (layer >= 32 || ((layerMask >> layer) & 1u) == 0)
				continue;
			const bool moving = rigidBody && rigidBody->Type != RigidBodyType::Static;

			// The body's colliders: its own and those of descendants it merges (their body entity is this one).
			m_Pending.clear();
			m_Pending.push_back(body);
			while (!m_Pending.empty())
			{
				const Entity entity = m_Pending.back();
				m_Pending.pop_back();
				for (const Entity& child : entity.GetChildren())
				{
					if (world->GetBodyEntity(child) == body)
						m_Pending.push_back(child);
				}

				glm::vec3 translation;
				glm::quat rotation;
				glm::vec3 scale;
				if (!Math::DecomposeTransform(m_Scene.GetWorldTransform(entity), translation, rotation, scale))
					continue;
				const glm::vec3 absoluteScale = glm::abs(scale);
				const float maxScale = std::max({ absoluteScale.x, absoluteScale.y, absoluteScale.z });
				const auto placeAt = [&](const glm::vec3& offset) { return translation + rotation * (offset * scale); };
				CollisionShape shape;
				shape.Rotation = rotation;
				shape.Layer = layer;
				shape.EntityID = entity.GetUUID();
				shape.Moving = moving;
				uint32_t order = 0;
				const auto add = [&](const CollisionShape& candidate)
				{
					glm::vec3 shapeMin;
					glm::vec3 shapeMax;
					GetShapeBounds(candidate, shapeMin, shapeMax);
					if (IsFinite(shapeMin) && IsFinite(shapeMax) && glm::all(glm::lessThanEqual(shapeMin, queryMax)) && glm::all(glm::greaterThanEqual(shapeMax, queryMin)))
						m_Candidates.push_back({ candidate, glm::length(candidate.Center - center), order });
					order++;
				};
				if (const BoxColliderComponent* box = entity.TryGetComponent<BoxColliderComponent>(); box && IsFinite(box->HalfExtents) && IsFinite(box->Offset))
				{
					CollisionShape part = shape;
					part.Kind = CollisionShapeKind::Box;
					part.Center = placeAt(box->Offset);
					part.HalfExtents = glm::abs(box->HalfExtents) * absoluteScale;
					add(part);
				}
				if (const SphereColliderComponent* sphere = entity.TryGetComponent<SphereColliderComponent>();
					sphere && std::isfinite(sphere->Radius) && IsFinite(sphere->Offset))
				{
					CollisionShape part = shape;
					part.Kind = CollisionShapeKind::Sphere;
					part.Center = placeAt(sphere->Offset);
					part.Radius = std::abs(sphere->Radius) * maxScale;
					add(part);
				}
				if (const CapsuleColliderComponent* capsule = entity.TryGetComponent<CapsuleColliderComponent>();
					capsule && std::isfinite(capsule->Radius) && std::isfinite(capsule->HalfHeight) && IsFinite(capsule->Offset))
				{
					CollisionShape part = shape;
					part.Kind = CollisionShapeKind::Capsule;
					part.Center = placeAt(capsule->Offset);
					part.Radius = std::abs(capsule->Radius) * std::max(absoluteScale.x, absoluteScale.z);
					part.HalfHeight = std::abs(capsule->HalfHeight) * absoluteScale.y;
					add(part);
				}
				if (const MeshColliderComponent* meshCollider = entity.TryGetComponent<MeshColliderComponent>(); meshCollider && meshCollider->Convex)
				{
					AssetHandle mesh = meshCollider->Mesh;
					if (!mesh.IsValid())
					{
						if (const MeshRendererComponent* renderer = entity.TryGetComponent<MeshRendererComponent>())
							mesh = renderer->Mesh;
					}
					glm::vec3 meshMin;
					glm::vec3 meshMax;
					if (mesh.IsValid() && FindMeshBounds(PhysicsWorld::GetMeshProvider().PeekMeshData(mesh), meshMin, meshMax))
					{
						CollisionShape part = shape;
						part.Kind = CollisionShapeKind::Box;
						part.Center = placeAt((meshMin + meshMax) * 0.5f);
						part.HalfExtents = (meshMax - meshMin) * 0.5f * absoluteScale;
						part.Approximate = true;
						add(part);
					}
				}
			}
		}

		std::sort(m_Candidates.begin(), m_Candidates.end(), [](const Candidate& a, const Candidate& b)
			{ return std::tie(a.Distance, a.Shape.EntityID, a.Order) < std::tie(b.Distance, b.Shape.EntityID, b.Order); });
		const uint32_t count = static_cast<uint32_t>(std::min<size_t>(m_Candidates.size(), maxShapes));
		for (uint32_t index = 0; index < count; index++)
			outShapes.push_back(m_Candidates[index].Shape);
		return count;
	}

}
