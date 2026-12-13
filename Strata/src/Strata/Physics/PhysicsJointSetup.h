#pragma once

#include "Strata/Core/UUID.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/SceneServices.h"

#include <optional>
#include <string>
#include <string_view>

namespace Strata
{

	// A physics joint as the scene sets it up (Physics/PhysicsJointComponents.h), its bodies resolved as physics resolves them
	// when it makes the joint: for tools that show or check joints without running the scene (the editor's Inspector,
	// physics.connect). Reads only the scene.
	struct PhysicsJointSetup
	{
		PhysicsJointType Type = PhysicsJointType::Fixed;
		// The entities owning the joint's bodies (FindPhysicsBodyOwner). An invalid BodyA is the world when the component names
		// none; a reference to a missing entity or to one without a body resolves to nothing (Problem says so).
		Entity BodyA;
		Entity BodyB;
		// The component names no Body B: BodyB is the nearest body at or above the joint entity.
		bool ImplicitBodyB = false;
		// Why physics would not simulate the joint as it is set up, ending with the fix, as physics words it when it reports it
		// (without the joint's name); empty when nothing is wrong. Physics' own report also covers what it finds only while it
		// runs (a degenerate transform, bodies it could not build).
		std::string Problem;
	};

	// "Fixed", "Hinge", "Slider", "Ball", "Distance", "Wheel", "Motor".
	const char* PhysicsJointTypeToString(PhysicsJointType type);
	std::optional<PhysicsJointType> PhysicsJointTypeFromString(std::string_view name);
	// The registered name of the type's component ("HingeJoint").
	const char* GetJointComponentName(PhysicsJointType type);

	// The type of the entity's joint component; with several, the first in PhysicsJointType's order (the one physics
	// simulates). Nullopt for an entity without one.
	std::optional<PhysicsJointType> FindJointType(Entity entity);

	// The entity owning the body an entity stands for, as physics builds bodies: the entity with a rigid body, the nearest
	// rigid body above an entity with a collider (its colliders belong to that body), or the collider entity itself (a static
	// body); invalid for an entity with neither.
	Entity FindPhysicsBodyOwner(Entity entity);

	// The joint of an entity with a joint component, its bodies resolved; nullopt for an entity without one.
	std::optional<PhysicsJointSetup> DescribeJointSetup(Entity joint);

}
