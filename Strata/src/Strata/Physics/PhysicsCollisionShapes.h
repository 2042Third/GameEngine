#pragma once

#include "Strata/Core/Base.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/SceneServices.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace Strata
{

	class PhysicsSystem;
	class Scene;
	struct PhysicsMeshData;

	// The running physics world's colliders as particles collide with them (ICollisionShapes, which PhysicsSystem registers
	// for its scene): the bodies a box overlaps (PhysicsWorld::OverlapBox, as of the last step) and the box, sphere and
	// capsule colliders that make them, in world space with the world's scaling rules. Convex mesh colliders are given as the
	// oriented box of their mesh (Approximate); other mesh colliders are left out. Static bodies' shapes are kept until their
	// colliders, bodies, transforms or the hierarchy change (or their mesh data goes); moving bodies' are made again every
	// call. Main thread only.
	class PhysicsCollisionShapes final : public ICollisionShapes
	{
	public:
		PhysicsCollisionShapes(Scene& scene, const PhysicsSystem& physics);
		~PhysicsCollisionShapes() override;
		PhysicsCollisionShapes(const PhysicsCollisionShapes&) = delete;
		PhysicsCollisionShapes& operator=(const PhysicsCollisionShapes&) = delete;

		uint32_t GatherShapes(const glm::vec3& center, const glm::vec3& halfExtents, uint32_t layerMask, uint32_t maxShapes,
			std::vector<CollisionShape>& outShapes) override;

		// Static bodies whose shapes are kept (tests).
		size_t GetCachedBodyCount() const { return m_StaticBodies.size(); }

	private:
		// A static body's shapes, in world space, and the mesh data its convex colliders' boxes came from.
		struct BodyShapes
		{
			std::vector<CollisionShape> Shapes;
			std::vector<std::weak_ptr<const PhysicsMeshData>> Meshes;
		};

		struct MeshBounds
		{
			std::weak_ptr<const PhysicsMeshData> Data;
			glm::vec3 Min = glm::vec3(0.0f);
			glm::vec3 Max = glm::vec3(0.0f);
		};

		void OnColliderChanged(entt::registry& registry, entt::entity entity);
		// Forgets the kept shapes of static bodies that changed since the last call.
		void ForgetChangedBodies();
		// The shapes of `body` (its colliders and those of descendants it merges), appended; false when a convex collider's
		// mesh is not available yet (the shapes are then not kept).
		bool MakeBodyShapes(Entity body, uint32_t layer, bool moving, BodyShapes& outShapes);
		// The mesh-space bounds of a convex collider's mesh, or false while its data is not available.
		bool FindMeshBounds(const Ref<const PhysicsMeshData>& data, glm::vec3& outMin, glm::vec3& outMax);

		Scene& m_Scene;
		const PhysicsSystem& m_Physics;
		std::vector<entt::scoped_connection> m_Connections;
		uint64_t m_ColliderChanges = 0;
		uint64_t m_SeenColliderChanges = 0;
		uint64_t m_SeenTransforms = 0;
		uint64_t m_SeenHierarchy = 0;
		std::unordered_map<const PhysicsMeshData*, MeshBounds> m_MeshBounds;
		std::unordered_map<entt::entity, BodyShapes> m_StaticBodies;

		// Scratch of GatherShapes.
		struct Candidate
		{
			CollisionShape Shape;
			float Distance = 0.0f;
			uint32_t Order = 0; // Of the shape within its body
		};
		std::vector<Candidate> m_Candidates;
		std::vector<Entity> m_Pending;
		std::vector<entt::entity> m_Changed;
		BodyShapes m_MovingShapes;
	};

}
