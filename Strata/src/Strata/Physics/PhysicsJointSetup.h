#pragma once

#include "Strata/Core/UUID.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/SceneServices.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace Strata
{

	// What keeps physics from simulating a joint as it is set up: the checks PhysicsWorld makes when it makes the joint, in its
	// order (Physics.Joints.Setup holds the two together).
	enum class JointSetupProblem : uint8_t
	{
		None = 0,
		MissingBodyA,     // Body A names an entity the scene does not have
		MissingBodyB,     // Body B names an entity the scene does not have
		BodyAWithoutBody, // Body A names an entity with neither a rigid body nor a collider
		BodyBWithoutBody, // Body B names an entity with neither a rigid body nor a collider
		NoBodyB,          // Body B is empty and no body is at or above the joint entity
		SameBody,         // Body A and Body B are one body
		NoDynamicBody,    // Neither body is dynamic (the world is not)
		SeveralJoints     // The entity has several joint components: physics simulates the first only (reported with no other problem)
	};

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
		// Why physics would not simulate the joint as it is set up (Kind), worded for a person reading it after "this joint"
		// and ending with the fix; empty when nothing is wrong. Physics' Console words the same checks its own way, and its
		// report also covers what it finds only while it runs (a degenerate transform, bodies it could not build).
		JointSetupProblem Kind = JointSetupProblem::None;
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

	// The entity owning the body an entity stands for, as physics builds bodies (PhysicsWorld finds owners through it): the
	// entity with a rigid body, the nearest rigid body above an entity with a collider (its colliders belong to that body), or
	// the collider entity itself (a static body); invalid for an entity with neither.
	Entity FindPhysicsBodyOwner(Entity entity);

	// The body an empty Body B stands for: the nearest body at or above the joint entity (invalid when there is none).
	Entity FindImplicitBodyB(Entity joint);

	// The joint of an entity with a joint component, its bodies resolved; nullopt for an entity without one.
	std::optional<PhysicsJointSetup> DescribeJointSetup(Entity joint);

}
