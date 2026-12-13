#include "Editor/JointConnect.h"

#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Physics/PhysicsJointSetup.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>

namespace Strata::JointConnect
{

	namespace
	{

		glm::vec3 GetOrigin(const Scene& scene, Entity entity)
		{
			return glm::vec3(scene.GetWorldTransform(entity)[3]);
		}

		bool IsDynamic(Entity owner)
		{
			const RigidBodyComponent* rigidBody = owner ? owner.TryGetComponent<RigidBodyComponent>() : nullptr;
			return rigidBody && rigidBody->Type == RigidBodyType::Dynamic;
		}

	}

	std::vector<Connection> Plan(const Scene& scene, std::span<const Entity> entities, Entity active, Pattern pattern)
	{
		std::vector<Connection> connections;
		if (entities.size() == 1)
		{
			connections.push_back({ Entity(), active });
			return connections;
		}
		if (pattern == Pattern::SelectedToActive)
		{
			for (const Entity entity : entities)
			{
				if (entity != active)
					connections.push_back({ active, entity });
			}
			return connections;
		}
		std::vector<Entity> left;
		for (const Entity entity : entities)
		{
			if (entity != active)
				left.push_back(entity);
		}
		Entity previous = active;
		while (!left.empty())
		{
			const glm::vec3 from = GetOrigin(scene, previous);
			const auto nearest = std::min_element(left.begin(), left.end(), [&](const Entity a, const Entity b)
				{ return glm::distance(GetOrigin(scene, a), from) < glm::distance(GetOrigin(scene, b), from); });
			const Entity next = *nearest;
			left.erase(nearest);
			connections.push_back({ previous, next });
			previous = next;
		}
		return connections;
	}

	std::optional<std::string> Check(std::span<const Entity> entities, std::span<const Connection> connections)
	{
		for (const Entity entity : entities)
		{
			if (!FindPhysicsBodyOwner(entity))
				return fmt::format("'{}' owns no body: give it a Rigid Body or a collider first", entity.GetName());
		}
		for (const Connection& connection : connections)
		{
			const Entity ownerA = FindPhysicsBodyOwner(connection.BodyA);
			const Entity ownerB = FindPhysicsBodyOwner(connection.BodyB);
			if (connection.BodyA && ownerA == ownerB)
				return fmt::format("'{}' and '{}' are one body: a joint connects two bodies", connection.BodyA.GetName(), connection.BodyB.GetName());
			if (IsDynamic(ownerB) || (connection.BodyA && IsDynamic(ownerA)))
				continue;
			if (connection.BodyA)
			{
				return fmt::format("'{}' and '{}' are both static or kinematic: a joint needs a dynamic body (set one's Rigid Body Type to Dynamic)",
					connection.BodyA.GetName(), connection.BodyB.GetName());
			}
			return fmt::format("'{}' is static or kinematic: held to the world, it needs to be a dynamic body (a Rigid Body of type Dynamic)",
				connection.BodyB.GetName());
		}
		return std::nullopt;
	}

}
