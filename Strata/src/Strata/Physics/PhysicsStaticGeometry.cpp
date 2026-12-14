#include "stpch.h"
#include "Strata/Physics/PhysicsStaticGeometry.h"

#include "Strata/Asset/Asset.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Math/Math.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Physics/PhysicsJointSetup.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace Strata
{

	namespace
	{

		// The physics world's smallest extent of a collider (PhysicsWorld's c_MinColliderExtent).
		constexpr float c_MinExtent = 1.0e-4f;

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		// The mesh geometry of one gather, read once per mesh asset however many colliders use it.
		struct MeshReads
		{
			std::unordered_map<AssetHandle, Ref<const MeshGeometry>> Geometry;
		};

		Ref<const MeshGeometry> ReadMesh(Scene& scene, AssetHandle handle, MeshReads& reads, std::vector<AssetHandle>& outPending)
		{
			auto it = reads.Geometry.find(handle);
			if (it != reads.Geometry.end())
				return it->second;

			Ref<const MeshGeometry> result;
			if (AssetManagerBase* manager = scene.GetAssetManager())
			{
				// Requests the load when the mesh is not loaded; never blocks.
				if (const Ref<Asset> asset = manager->GetAsset(handle))
				{
					Ref<MeshGeometry> geometry = CreateRef<MeshGeometry>();
					if (MeshGeometryRegistry::Read(*asset, *geometry) && !geometry->Indices.empty())
						result = std::move(geometry);
				}
				else if (manager->GetAssetState(handle) == AssetState::Loading)
				{
					outPending.push_back(handle);
				}
			}
			reads.Geometry.emplace(handle, result);
			return result;
		}

		AABB MeshBounds(const MeshGeometry& mesh, const glm::mat4& world)
		{
			AABB local;
			for (const glm::vec3& position : mesh.Positions)
				local.Expand(position);
			return local.IsValid() ? local.Transformed(world) : AABB();
		}

		void AddShape(StaticGeometryShape shape, const AABB& region, std::vector<StaticGeometryShape>& outShapes)
		{
			if (!shape.Bounds.IsValid())
				return;
			if (region.IsValid() && !region.Intersects(shape.Bounds))
				return;
			outShapes.push_back(std::move(shape));
		}

		void AddColliders(Scene& scene, Entity entity, uint32_t layer, const AABB& region, MeshReads& reads, std::vector<StaticGeometryShape>& outShapes,
			std::vector<AssetHandle>& outPending)
		{
			const glm::mat4 world = scene.GetWorldTransform(entity);
			glm::vec3 translation;
			glm::quat rotation;
			glm::vec3 scale;
			if (!Math::DecomposeTransform(world, translation, rotation, scale) || !IsFinite(translation) || !IsFinite(scale))
				return;
			const glm::vec3 absoluteScale = glm::abs(scale);
			// Spheres and capsules are placed by rotation and translation only; their sizes scale as the physics world scales them.
			const auto placeRigid = [&](const glm::vec3& offset)
			{
				const glm::vec3 center = translation + rotation * (offset * scale);
				return glm::translate(glm::mat4(1.0f), center) * glm::mat4_cast(rotation);
			};

			StaticGeometryShape base;
			base.Entity = entity.GetUUID();
			base.Layer = layer;

			if (const BoxColliderComponent* box = entity.TryGetComponent<BoxColliderComponent>())
			{
				if (IsFinite(box->HalfExtents) && IsFinite(box->Offset))
				{
					StaticGeometryShape shape = base;
					shape.Type = StaticGeometryShape::Kind::Box;
					shape.World = world * glm::translate(glm::mat4(1.0f), box->Offset);
					shape.Size = glm::max(glm::abs(box->HalfExtents), glm::vec3(c_MinExtent));
					shape.Bounds = AABB(-shape.Size, shape.Size).Transformed(shape.World);
					AddShape(std::move(shape), region, outShapes);
				}
			}

			if (const SphereColliderComponent* sphere = entity.TryGetComponent<SphereColliderComponent>())
			{
				if (std::isfinite(sphere->Radius) && IsFinite(sphere->Offset))
				{
					const float maxScale = std::max({ absoluteScale.x, absoluteScale.y, absoluteScale.z });
					StaticGeometryShape shape = base;
					shape.Type = StaticGeometryShape::Kind::Sphere;
					shape.World = placeRigid(sphere->Offset);
					shape.Size = glm::vec3(std::max(std::abs(sphere->Radius) * maxScale, c_MinExtent), 0.0f, 0.0f);
					const glm::vec3 center = glm::vec3(shape.World[3]);
					shape.Bounds = AABB(center - glm::vec3(shape.Size.x), center + glm::vec3(shape.Size.x));
					AddShape(std::move(shape), region, outShapes);
				}
			}

			if (const CapsuleColliderComponent* capsule = entity.TryGetComponent<CapsuleColliderComponent>())
			{
				if (std::isfinite(capsule->Radius) && std::isfinite(capsule->HalfHeight) && IsFinite(capsule->Offset))
				{
					StaticGeometryShape shape = base;
					shape.Type = StaticGeometryShape::Kind::Capsule;
					shape.World = placeRigid(capsule->Offset);
					const float radius = std::max(std::abs(capsule->Radius) * std::max(absoluteScale.x, absoluteScale.z), c_MinExtent);
					const float halfHeight = std::abs(capsule->HalfHeight) * absoluteScale.y;
					shape.Size = glm::vec3(radius, halfHeight, 0.0f);
					const glm::vec3 center = glm::vec3(shape.World[3]);
					const glm::vec3 axis = glm::abs(glm::vec3(shape.World[1])) * halfHeight;
					shape.Bounds = AABB(center - axis - glm::vec3(radius), center + axis + glm::vec3(radius));
					AddShape(std::move(shape), region, outShapes);
				}
			}

			if (const MeshColliderComponent* meshCollider = entity.TryGetComponent<MeshColliderComponent>())
			{
				AssetHandle mesh = meshCollider->Mesh;
				if (!mesh.IsValid())
				{
					if (const MeshRendererComponent* renderer = entity.TryGetComponent<MeshRendererComponent>())
						mesh = renderer->Mesh;
				}
				if (mesh.IsValid())
				{
					if (Ref<const MeshGeometry> geometry = ReadMesh(scene, mesh, reads, outPending))
					{
						StaticGeometryShape shape = base;
						shape.Type = StaticGeometryShape::Kind::Mesh;
						shape.World = world;
						shape.Bounds = MeshBounds(*geometry, world);
						shape.Mesh = std::move(geometry);
						AddShape(std::move(shape), region, outShapes);
					}
				}
			}
		}

	}

	void GatherStaticColliders(Scene& scene, const AABB& region, std::vector<StaticGeometryShape>& outShapes, std::vector<AssetHandle>& outPending)
	{
		ST_PROFILE_FUNCTION();
		entt::registry& registry = scene.GetRegistry();

		// Every entity with a collider, in UUID order: the same scene gives the same shapes in the same order.
		std::vector<std::pair<UUID, entt::entity>> colliders;
		const auto collect = [&](auto view)
		{
			for (const entt::entity handle : view)
				colliders.emplace_back(registry.get<IDComponent>(handle).ID, handle);
		};
		collect(registry.view<BoxColliderComponent>());
		collect(registry.view<SphereColliderComponent>());
		collect(registry.view<CapsuleColliderComponent>());
		collect(registry.view<MeshColliderComponent>());
		std::sort(colliders.begin(), colliders.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
		colliders.erase(std::unique(colliders.begin(), colliders.end(), [](const auto& a, const auto& b) { return a.second == b.second; }), colliders.end());

		MeshReads reads;
		for (const auto& [id, handle] : colliders)
		{
			const Entity entity(handle, &scene);
			if (!scene.IsActiveInHierarchy(entity))
				continue;
			const Entity owner = FindPhysicsBodyOwner(entity);
			if (!owner)
				continue;
			// Characters move; their colliders are not ground.
			if (owner.HasComponent<CharacterControllerComponent>())
				continue;
			uint32_t layer = 0;
			if (const RigidBodyComponent* rigidBody = owner.TryGetComponent<RigidBodyComponent>())
			{
				if (rigidBody->Type != RigidBodyType::Static || rigidBody->IsTrigger)
					continue;
				layer = rigidBody->Layer;
			}
			AddColliders(scene, entity, layer, region, reads, outShapes, outPending);
		}
		std::sort(outPending.begin(), outPending.end());
		outPending.erase(std::unique(outPending.begin(), outPending.end()), outPending.end());
	}

}
