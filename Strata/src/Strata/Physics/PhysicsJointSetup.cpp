#include "stpch.h"
#include "Strata/Physics/PhysicsJointSetup.h"

#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Physics/PhysicsJointComponents.h"
#include "Strata/Scene/Scene.h"

#include <array>
#include <utility>

namespace Strata
{

	namespace
	{

		struct JointTypeName
		{
			PhysicsJointType Type;
			const char* Name;
			const char* Component;
		};

		// In PhysicsJointType's order, the order physics takes an entity's joint components in.
		constexpr std::array<JointTypeName, 7> c_JointTypeNames = { {
			{ PhysicsJointType::Fixed, "Fixed", "FixedJoint" },
			{ PhysicsJointType::Hinge, "Hinge", "HingeJoint" },
			{ PhysicsJointType::Slider, "Slider", "SliderJoint" },
			{ PhysicsJointType::Ball, "Ball", "BallJoint" },
			{ PhysicsJointType::Distance, "Distance", "DistanceJoint" },
			{ PhysicsJointType::Wheel, "Wheel", "WheelJoint" },
			{ PhysicsJointType::Motor, "Motor", "MotorJoint" } } };

		bool HasCollider(Entity entity)
		{
			return entity.HasAnyComponent<BoxColliderComponent, SphereColliderComponent, CapsuleColliderComponent, MeshColliderComponent>();
		}

		bool IsDynamicBody(Entity owner)
		{
			const RigidBodyComponent* rigidBody = owner ? owner.TryGetComponent<RigidBodyComponent>() : nullptr;
			return rigidBody && rigidBody->Type == RigidBodyType::Dynamic;
		}

		// The references every joint component starts with.
		std::pair<UUID, UUID> GetBodyReferences(Entity joint, PhysicsJointType type)
		{
			const auto read = [&joint]<typename T>() { const T& component = joint.GetComponent<T>(); return std::pair(component.BodyA, component.BodyB); };
			switch (type)
			{
				case PhysicsJointType::Fixed: return read.template operator()<FixedJointComponent>();
				case PhysicsJointType::Hinge: return read.template operator()<HingeJointComponent>();
				case PhysicsJointType::Slider: return read.template operator()<SliderJointComponent>();
				case PhysicsJointType::Ball: return read.template operator()<BallJointComponent>();
				case PhysicsJointType::Distance: return read.template operator()<DistanceJointComponent>();
				case PhysicsJointType::Wheel: return read.template operator()<WheelJointComponent>();
				case PhysicsJointType::Motor: return read.template operator()<MotorJointComponent>();
			}
			return { UUID::Null(), UUID::Null() };
		}

	}

	const char* PhysicsJointTypeToString(PhysicsJointType type)
	{
		for (const JointTypeName& entry : c_JointTypeNames)
		{
			if (entry.Type == type)
				return entry.Name;
		}
		return "Fixed";
	}

	std::optional<PhysicsJointType> PhysicsJointTypeFromString(std::string_view name)
	{
		for (const JointTypeName& entry : c_JointTypeNames)
		{
			if (name == entry.Name)
				return entry.Type;
		}
		return std::nullopt;
	}

	const char* GetJointComponentName(PhysicsJointType type)
	{
		for (const JointTypeName& entry : c_JointTypeNames)
		{
			if (entry.Type == type)
				return entry.Component;
		}
		return "FixedJoint";
	}

	std::optional<PhysicsJointType> FindJointType(Entity entity)
	{
		if (!entity)
			return std::nullopt;
		if (entity.HasComponent<FixedJointComponent>())
			return PhysicsJointType::Fixed;
		if (entity.HasComponent<HingeJointComponent>())
			return PhysicsJointType::Hinge;
		if (entity.HasComponent<SliderJointComponent>())
			return PhysicsJointType::Slider;
		if (entity.HasComponent<BallJointComponent>())
			return PhysicsJointType::Ball;
		if (entity.HasComponent<DistanceJointComponent>())
			return PhysicsJointType::Distance;
		if (entity.HasComponent<WheelJointComponent>())
			return PhysicsJointType::Wheel;
		if (entity.HasComponent<MotorJointComponent>())
			return PhysicsJointType::Motor;
		return std::nullopt;
	}

	Entity FindPhysicsBodyOwner(Entity entity)
	{
		if (!entity)
			return {};
		if (entity.HasComponent<RigidBodyComponent>())
			return entity;
		if (!HasCollider(entity))
			return {};
		for (Entity parent = entity.GetParent(); parent; parent = parent.GetParent())
		{
			if (parent.HasComponent<RigidBodyComponent>())
				return parent;
		}
		return entity;
	}

	std::optional<PhysicsJointSetup> DescribeJointSetup(Entity joint)
	{
		const std::optional<PhysicsJointType> type = FindJointType(joint);
		if (!type)
			return std::nullopt;
		const Scene& scene = *joint.GetScene();
		PhysicsJointSetup setup;
		setup.Type = *type;
		const auto [referenceA, referenceB] = GetBodyReferences(joint, *type);

		const Entity entityA = referenceA.IsValid() ? scene.GetEntityByUUID(referenceA) : Entity();
		const Entity entityB = referenceB.IsValid() ? scene.GetEntityByUUID(referenceB) : Entity();
		setup.BodyA = FindPhysicsBodyOwner(entityA);
		if (referenceB.IsValid())
		{
			setup.BodyB = FindPhysicsBodyOwner(entityB);
		}
		else
		{
			setup.ImplicitBodyB = true;
			for (Entity current = joint; current && !setup.BodyB; current = current.GetParent())
				setup.BodyB = FindPhysicsBodyOwner(current);
		}

		// The checks and words of PhysicsWorld's, in its order.
		if (referenceA.IsValid() && !entityA)
			setup.Problem = "names a Body A that does not exist (name an entity of the scene, or clear Body A to hold the joint to the world)";
		else if (referenceB.IsValid() && !entityB)
			setup.Problem = "names a Body B that does not exist (name an entity of the scene, or clear Body B to hold the nearest body above the joint)";
		else if (entityA && !setup.BodyA)
			setup.Problem = fmt::format("names a Body A without a rigid body or collider (add a Rigid Body or a collider to '{}')", entityA.GetName());
		else if (entityB && !setup.BodyB)
			setup.Problem = fmt::format("names a Body B without a rigid body or collider (add a Rigid Body or a collider to '{}')", entityB.GetName());
		else if (!setup.BodyB)
			setup.Problem = "has no Body B: neither it nor an entity above it owns a body (put the joint under the body it holds, or set Body B)";
		else if (setup.BodyA == setup.BodyB)
			setup.Problem = "connects a body to itself (clear Body A to hold it to the world, or name another body)";
		else if (!IsDynamicBody(setup.BodyA) && !IsDynamicBody(setup.BodyB))
			setup.Problem = "connects no dynamic body: Body A and Body B are static or kinematic (give one of them a Rigid Body of type Dynamic)";
		return setup;
	}

}
