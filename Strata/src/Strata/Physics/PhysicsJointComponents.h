#pragma once

#include "Strata/Core/UUID.h"

#include <glm/glm.hpp>

#include <cstdint>

namespace Strata
{

	// Physics joints (registered by RegisterPhysicsJointComponents): a joint is an entity of its own with one joint component,
	// and its transform is the joint's anchor and axes, so the joint is moved and turned with the transform tools. Its main axis
	// is always its local Y (a new hinge is a door hinge, a new slider a lift).
	//
	// Every joint connects two bodies:
	//  - BodyA, what it hangs from: an entity owning a body, or one of its collider children (which stand for the body that owns
	//    them); none is the world.
	//  - BodyB, what it holds: none is the nearest body at or above the joint entity (a joint normally sits under the body it
	//    holds, so duplicating or instancing that body brings its joint along).
	// The joint's frames are taken from the joint entity's world pose relative to the bodies when it is created; only a change
	// of the joint entity's own transform (not a move of a body above it) moves the anchor again. Physics never writes a joint
	// component: a joint that breaks stays broken (IJointControl) until it is repaired, it is reactivated or its component is
	// edited beyond what scripts drive every frame (motor speeds and forces, targets, steering, velocities, a length). Angles
	// are in degrees, lengths in meters, stiffness in hertz and damping as a ratio (1 is critical).
	//
	// Every joint starts with the same fields:
	//  - BodyA, BodyB (entity references, see above) and CollideConnected (whether the two bodies collide with each other);
	//  - Breakable, BreakForce (newtons) and BreakTorque (newton-meters): a breakable joint breaks once the force or torque it
	//    has to hold goes past them;
	//  - Enabled: off removes the joint from the simulation, on creates it again.

	// Welds body B to body A, rigidly or (with stiffness) like a spring.
	struct FixedJointComponent
	{
		UUID BodyA = UUID::Null();
		UUID BodyB = UUID::Null();
		bool CollideConnected = false;
		bool Breakable = false;
		float BreakForce = 10000.0f;
		float BreakTorque = 10000.0f;
		bool Enabled = true;

		float LinearStiffness = 0.0f;  // Hz; 0 is rigid
		float AngularStiffness = 0.0f; // Hz; 0 is rigid
		float LinearDamping = 1.0f;
		float AngularDamping = 1.0f;
	};

	// Body B turns about the joint's local Y axis (a door, a lever, a wheel on an axle).
	struct HingeJointComponent
	{
		UUID BodyA = UUID::Null();
		UUID BodyB = UUID::Null();
		bool CollideConnected = false;
		bool Breakable = false;
		float BreakForce = 10000.0f;
		float BreakTorque = 10000.0f;
		bool Enabled = true;

		bool UseLimits = false;
		float LowerAngle = -90.0f; // Degrees, from -178
		float UpperAngle = 90.0f;  // Degrees, up to 178
		bool UseSpring = false;
		float SpringStiffness = 1.0f; // Hz
		float SpringDamping = 0.5f;
		float TargetAngle = 0.0f;     // Degrees: where the spring pulls
		bool UseMotor = false;
		float MotorSpeed = 0.0f;       // Degrees per second
		float MaxMotorTorque = 100.0f; // Newton-meters
		float Friction = 0.0f;         // Newton-meters that resist turning while the motor is off
	};

	// Body B slides along the joint's local Y axis without turning (a lift, a sliding door, a piston).
	struct SliderJointComponent
	{
		UUID BodyA = UUID::Null();
		UUID BodyB = UUID::Null();
		bool CollideConnected = false;
		bool Breakable = false;
		float BreakForce = 10000.0f;
		float BreakTorque = 10000.0f;
		bool Enabled = true;

		bool UseLimits = false;
		float Lower = -1.0f; // Meters
		float Upper = 1.0f;  // Meters
		bool UseSpring = false;
		float SpringStiffness = 1.0f; // Hz
		float SpringDamping = 0.5f;
		float TargetPosition = 0.0f;  // Meters: where the spring pulls
		bool UseMotor = false;
		float MotorSpeed = 0.0f;       // Meters per second
		float MaxMotorForce = 1000.0f; // Newtons
		float Friction = 0.0f;         // Newtons that resist sliding while the motor is off
	};

	// Body B turns about the joint's point, within a cone around the local Y axis and a twist about it (a chain link, a
	// shoulder).
	struct BallJointComponent
	{
		UUID BodyA = UUID::Null();
		UUID BodyB = UUID::Null();
		bool CollideConnected = false;
		bool Breakable = false;
		float BreakForce = 10000.0f;
		float BreakTorque = 10000.0f;
		bool Enabled = true;

		bool UseConeLimit = false;
		float ConeAngle = 45.0f; // Degrees from local Y, 0 to 90 (box3d's limit; wider is held at 90 and reported)
		bool UseTwistLimit = false;
		float LowerTwist = -45.0f; // Degrees about local Y, from -178
		float UpperTwist = 45.0f;  // Degrees, up to 178
		bool UseSpring = false;
		float SpringStiffness = 1.0f; // Hz: pulls back to the pose the joint was placed in
		float SpringDamping = 0.5f;
		float Friction = 0.0f; // Newton-meters that resist turning
	};

	enum class DistanceJointMode : uint8_t
	{
		Rod = 0, // Keeps the anchors exactly Length apart
		Rope,    // Lets them come closer, never farther than Length
		Spring   // Pulls them to Length with a spring, optionally within MinLength and MaxLength
	};

	// Keeps two anchors at a length: the joint entity's position (on body A) and AnchorB, a point in body B's space.
	struct DistanceJointComponent
	{
		UUID BodyA = UUID::Null();
		UUID BodyB = UUID::Null();
		bool CollideConnected = false;
		bool Breakable = false;
		float BreakForce = 10000.0f;
		float BreakTorque = 10000.0f;
		bool Enabled = true;

		DistanceJointMode Mode = DistanceJointMode::Rod;
		float Length = 0.0f;                    // Meters; 0 is the anchors' distance when the joint is created
		glm::vec3 AnchorB = glm::vec3(0.0f);    // Body B's anchor, in its local space (meters, unscaled)
		float SpringStiffness = 2.0f;           // Hz (Spring)
		float SpringDamping = 0.5f;             // (Spring)
		bool UseLimits = false;                 // (Spring)
		float MinLength = 0.0f;                 // Meters (Spring, with limits)
		float MaxLength = 2.0f;                 // Meters (Spring, with limits)
	};

	// Body B (a wheel) spins about the joint's local X axis (the axle), with suspension along local Y and optional steering
	// about it, on body A (the chassis).
	struct WheelJointComponent
	{
		UUID BodyA = UUID::Null();
		UUID BodyB = UUID::Null();
		bool CollideConnected = false;
		bool Breakable = false;
		float BreakForce = 10000.0f;
		float BreakTorque = 10000.0f;
		bool Enabled = true;

		bool UseSuspension = true;
		float SuspensionStiffness = 4.0f; // Hz
		float SuspensionDamping = 0.7f;
		bool UseSuspensionLimits = false;
		float Lower = -0.15f; // Meters along local Y
		float Upper = 0.1f;   // Meters
		bool UseMotor = false;
		float MotorSpeed = 0.0f;       // Degrees per second about the axle
		float MaxMotorTorque = 100.0f; // Newton-meters
		bool UseSteering = false;
		float SteeringAngle = 0.0f;        // Degrees about local Y: where the steering pulls
		float SteeringStiffness = 10.0f;   // Hz
		float SteeringDamping = 0.7f;
		float MaxSteeringTorque = 100.0f;  // Newton-meters
		bool UseSteeringLimits = false;
		float LowerSteering = -35.0f; // Degrees
		float UpperSteering = 35.0f;  // Degrees
	};

	// Drives body B to the joint's pose on body A with springs, and to relative velocities (a moving platform that can be
	// pushed, a hovering crate, a powered arm).
	struct MotorJointComponent
	{
		UUID BodyA = UUID::Null();
		UUID BodyB = UUID::Null();
		bool CollideConnected = false;
		bool Breakable = false;
		float BreakForce = 10000.0f;
		float BreakTorque = 10000.0f;
		bool Enabled = true;

		float LinearStiffness = 4.0f;  // Hz
		float AngularStiffness = 4.0f; // Hz
		float LinearDamping = 1.0f;
		float AngularDamping = 1.0f;
		float MaxForce = 1000.0f;  // Newtons the position spring may use
		float MaxTorque = 1000.0f; // Newton-meters the rotation spring may use
		glm::vec3 LinearVelocity = glm::vec3(0.0f);  // Meters per second of B relative to A, in world space
		glm::vec3 AngularVelocity = glm::vec3(0.0f); // Degrees per second of B relative to A, in world space
		float MaxVelocityForce = 0.0f;  // Newtons the velocity drive may use (0: none)
		float MaxVelocityTorque = 0.0f; // Newton-meters the velocity drive may use (0: none)
	};

	// Registers the joint components (part of RegisterPhysicsComponents).
	void RegisterPhysicsJointComponents();

}
