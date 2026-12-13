#include "stpch.h"
#include "Strata/Physics/PhysicsJointComponents.h"

#include "Strata/Physics/PhysicsJointGizmos.h"
#include "Strata/Reflection/ComponentRegistry.h"
#include "Strata/Reflection/PropertyOptions.h"

#include <initializer_list>
#include <string>

namespace Strata
{

	namespace
	{

		constexpr float c_MaxAngle = 178.0f; // box3d's limit of hinge and twist angles (0.99 pi)

		template<typename T>
		void SetInactiveReasons(std::initializer_list<const char*> properties, std::string (*reason)(const T&))
		{
			for (const char* property : properties)
				ComponentRegistry::SetInactiveReason<T>(property, reason);
		}

		// The fields every joint starts with (PhysicsJointComponents.h), in the Inspector's order: whether it is simulated and what
		// it connects first, then the type's own fields, then breaking (the least used) last.
		template<typename T>
		void AddJointBodyProperties(ComponentInfoBuilder<T>& builder)
		{
			// Their own group of the Add Component menu, below Physics: "joint" alone is also a skeleton's. The Inspector groups the
			// fields under Bodies, the type's own sections (Limits, Spring, Motor...) and Breaking.
			builder.Category("Physics > Joints")
				.Section("Bodies")
				.Property("Enabled", &T::Enabled, WithTooltip({}, "Off removes the joint from the simulation; on creates it again"))
				.EntityProperty("BodyA", &T::BodyA, WithTooltip({}, "What the joint hangs from: an entity with a rigid body or collider (a collider child "
					"stands for its body); empty is the world"))
				.EntityProperty("BodyB", &T::BodyB, WithTooltip({}, "What the joint holds; empty is the nearest body at or above the joint entity"))
				.Property("CollideConnected", &T::CollideConnected, WithTooltip({}, "Whether Body A and Body B collide with each other"));
		}

		template<typename T>
		void AddJointBreakingProperties(ComponentInfoBuilder<T>& builder)
		{
			builder.Section("Breaking")
				.Property("Breakable", &T::Breakable, WithTooltip({}, "Whether the joint breaks when it has to hold more than Break Force or Break Torque"))
				.Property("BreakForce", &T::BreakForce, WithTooltip(Range(0.0f, c_Unbounded * 1000.0f, 10.0f), "Newtons"))
				.Property("BreakTorque", &T::BreakTorque, WithTooltip(Range(0.0f, c_Unbounded * 1000.0f, 10.0f), "Newton-meters"));
			SetInactiveReasons<T>({ "BreakForce", "BreakTorque" }, [](const T& joint) { return joint.Breakable ? std::string() : std::string("Breakable is off"); });
		}

		PropertyOptions Stiffness(std::string tooltip)
		{
			return WithTooltip(Range(0.0f, 1000.0f, 0.05f), std::move(tooltip));
		}

		PropertyOptions Damping()
		{
			return WithTooltip(Range(0.0f, 100.0f, 0.01f), "Damping ratio: 1 is critical (no overshoot), below it the spring swings");
		}

		PropertyOptions Angle(std::string tooltip)
		{
			return WithTooltip(Range(-c_MaxAngle, c_MaxAngle, 0.5f), std::move(tooltip));
		}

		PropertyOptions Amount(std::string tooltip)
		{
			return WithTooltip(Range(0.0f, c_Unbounded * 1000.0f, 1.0f), std::move(tooltip));
		}

		PropertyOptions Length(std::string tooltip)
		{
			return WithTooltip(Range(-c_Unbounded, c_Unbounded, 0.01f), std::move(tooltip));
		}

	}

	void RegisterPhysicsJointComponents()
	{
		{
			auto builder = ComponentRegistry::Register<FixedJointComponent>("FixedJoint");
			builder.Gizmo(ComponentGizmoGroup::Joint, GetJointGizmo(PhysicsJointType::Fixed));
			builder.DisplayName("Fixed Joint")
				.Description("Welds Body B to Body A at the joint entity's pose, rigidly or, with stiffness, like a spring");
			AddJointBodyProperties(builder);
			builder.Section("Spring")
				.Property("LinearStiffness", &FixedJointComponent::LinearStiffness, Stiffness("Hz; 0 is rigid"))
				.Property("AngularStiffness", &FixedJointComponent::AngularStiffness, Stiffness("Hz; 0 is rigid"))
				.Property("LinearDamping", &FixedJointComponent::LinearDamping, Damping())
				.Property("AngularDamping", &FixedJointComponent::AngularDamping, Damping());
			AddJointBreakingProperties(builder);
			SetInactiveReasons<FixedJointComponent>({ "LinearDamping" },
				[](const FixedJointComponent& joint) { return joint.LinearStiffness > 0.0f ? std::string() : std::string("Linear Stiffness is 0 (rigid)"); });
			SetInactiveReasons<FixedJointComponent>({ "AngularDamping" },
				[](const FixedJointComponent& joint) { return joint.AngularStiffness > 0.0f ? std::string() : std::string("Angular Stiffness is 0 (rigid)"); });
		}

		{
			auto builder = ComponentRegistry::Register<HingeJointComponent>("HingeJoint");
			builder.Gizmo(ComponentGizmoGroup::Joint, GetJointGizmo(PhysicsJointType::Hinge));
			builder.DisplayName("Hinge Joint")
				.Description("Body B turns about the joint entity's local Y axis on Body A: a door, a lever, a wheel on an axle");
			AddJointBodyProperties(builder);
			builder.Section("Limits")
				.Property("UseLimits", &HingeJointComponent::UseLimits, WithTooltip({}, "Keeps the angle between Lower Angle and Upper Angle"))
				.Property("LowerAngle", &HingeJointComponent::LowerAngle, Angle("Degrees from the pose the joint was placed in"))
				.Property("UpperAngle", &HingeJointComponent::UpperAngle, Angle("Degrees"))
				.Section("Spring")
				.Property("UseSpring", &HingeJointComponent::UseSpring, WithTooltip({}, "Pulls the angle to Target Angle"))
				.Property("SpringStiffness", &HingeJointComponent::SpringStiffness, Stiffness("Hz"))
				.Property("SpringDamping", &HingeJointComponent::SpringDamping, Damping())
				.Property("TargetAngle", &HingeJointComponent::TargetAngle, Angle("Degrees: where the spring pulls"))
				.Section("Motor")
				.Property("UseMotor", &HingeJointComponent::UseMotor, WithTooltip({}, "Turns Body B at Motor Speed with at most Max Motor Torque"))
				.Property("MotorSpeed", &HingeJointComponent::MotorSpeed, WithTooltip(Range(-c_Unbounded, c_Unbounded, 1.0f), "Degrees per second"))
				.Property("MaxMotorTorque", &HingeJointComponent::MaxMotorTorque, Amount("Newton-meters"))
				.Property("Friction", &HingeJointComponent::Friction, Amount("Newton-meters that resist turning while the motor is off"));
			AddJointBreakingProperties(builder);
			SetInactiveReasons<HingeJointComponent>({ "LowerAngle", "UpperAngle" },
				[](const HingeJointComponent& joint) { return joint.UseLimits ? std::string() : std::string("Use Limits is off"); });
			SetInactiveReasons<HingeJointComponent>({ "SpringStiffness", "SpringDamping", "TargetAngle" },
				[](const HingeJointComponent& joint) { return joint.UseSpring ? std::string() : std::string("Use Spring is off"); });
			SetInactiveReasons<HingeJointComponent>({ "MotorSpeed", "MaxMotorTorque" },
				[](const HingeJointComponent& joint) { return joint.UseMotor ? std::string() : std::string("Use Motor is off"); });
			SetInactiveReasons<HingeJointComponent>({ "Friction" },
				[](const HingeJointComponent& joint) { return joint.UseMotor ? std::string("Use Motor is on (the motor holds the speed)") : std::string(); });
		}

		{
			auto builder = ComponentRegistry::Register<SliderJointComponent>("SliderJoint");
			builder.Gizmo(ComponentGizmoGroup::Joint, GetJointGizmo(PhysicsJointType::Slider));
			builder.DisplayName("Slider Joint")
				.Description("Body B slides along the joint entity's local Y axis on Body A without turning: a lift, a sliding door, a piston");
			AddJointBodyProperties(builder);
			builder.Section("Limits")
				.Property("UseLimits", &SliderJointComponent::UseLimits, WithTooltip({}, "Keeps the position between Lower and Upper"))
				.Property("Lower", &SliderJointComponent::Lower, Length("Meters from the pose the joint was placed in"))
				.Property("Upper", &SliderJointComponent::Upper, Length("Meters"))
				.Section("Spring")
				.Property("UseSpring", &SliderJointComponent::UseSpring, WithTooltip({}, "Pulls the position to Target Position"))
				.Property("SpringStiffness", &SliderJointComponent::SpringStiffness, Stiffness("Hz"))
				.Property("SpringDamping", &SliderJointComponent::SpringDamping, Damping())
				.Property("TargetPosition", &SliderJointComponent::TargetPosition, Length("Meters: where the spring pulls"))
				.Section("Motor")
				.Property("UseMotor", &SliderJointComponent::UseMotor, WithTooltip({}, "Moves Body B at Motor Speed with at most Max Motor Force"))
				.Property("MotorSpeed", &SliderJointComponent::MotorSpeed, WithTooltip(Range(-c_Unbounded, c_Unbounded, 0.01f), "Meters per second"))
				.Property("MaxMotorForce", &SliderJointComponent::MaxMotorForce, Amount("Newtons"))
				.Property("Friction", &SliderJointComponent::Friction, Amount("Newtons that resist sliding while the motor is off"));
			AddJointBreakingProperties(builder);
			SetInactiveReasons<SliderJointComponent>({ "Lower", "Upper" },
				[](const SliderJointComponent& joint) { return joint.UseLimits ? std::string() : std::string("Use Limits is off"); });
			SetInactiveReasons<SliderJointComponent>({ "SpringStiffness", "SpringDamping", "TargetPosition" },
				[](const SliderJointComponent& joint) { return joint.UseSpring ? std::string() : std::string("Use Spring is off"); });
			SetInactiveReasons<SliderJointComponent>({ "MotorSpeed", "MaxMotorForce" },
				[](const SliderJointComponent& joint) { return joint.UseMotor ? std::string() : std::string("Use Motor is off"); });
			SetInactiveReasons<SliderJointComponent>({ "Friction" },
				[](const SliderJointComponent& joint) { return joint.UseMotor ? std::string("Use Motor is on (the motor holds the speed)") : std::string(); });
		}

		{
			auto builder = ComponentRegistry::Register<BallJointComponent>("BallJoint");
			builder.Gizmo(ComponentGizmoGroup::Joint, GetJointGizmo(PhysicsJointType::Ball));
			builder.DisplayName("Ball Joint")
				.Description("Body B turns about the joint entity's position on Body A, within a cone around local Y and a twist about it: a chain "
					"link, a shoulder");
			AddJointBodyProperties(builder);
			builder.Section("Limits")
				.Property("UseConeLimit", &BallJointComponent::UseConeLimit, WithTooltip({}, "Keeps Body B's local Y axis within Cone Angle of the joint's"))
				.Property("ConeAngle", &BallJointComponent::ConeAngle, WithTooltip(Range(0.0f, 90.0f, 0.5f), "Degrees from local Y, at most 90 (a quarter turn)"))
				.Property("UseTwistLimit", &BallJointComponent::UseTwistLimit, WithTooltip({}, "Keeps the twist about local Y between Lower Twist and Upper Twist"))
				.Property("LowerTwist", &BallJointComponent::LowerTwist, Angle("Degrees"))
				.Property("UpperTwist", &BallJointComponent::UpperTwist, Angle("Degrees"))
				.Section("Spring")
				.Property("UseSpring", &BallJointComponent::UseSpring, WithTooltip({}, "Pulls Body B back to the pose the joint was placed in"))
				.Property("SpringStiffness", &BallJointComponent::SpringStiffness, Stiffness("Hz"))
				.Property("SpringDamping", &BallJointComponent::SpringDamping, Damping())
				.Section("Friction")
				.Property("Friction", &BallJointComponent::Friction, Amount("Newton-meters that resist turning"));
			AddJointBreakingProperties(builder);
			SetInactiveReasons<BallJointComponent>({ "ConeAngle" },
				[](const BallJointComponent& joint) { return joint.UseConeLimit ? std::string() : std::string("Use Cone Limit is off"); });
			SetInactiveReasons<BallJointComponent>({ "LowerTwist", "UpperTwist" },
				[](const BallJointComponent& joint) { return joint.UseTwistLimit ? std::string() : std::string("Use Twist Limit is off"); });
			SetInactiveReasons<BallJointComponent>({ "SpringStiffness", "SpringDamping" },
				[](const BallJointComponent& joint) { return joint.UseSpring ? std::string() : std::string("Use Spring is off"); });
		}

		{
			auto builder = ComponentRegistry::Register<DistanceJointComponent>("DistanceJoint");
			builder.Gizmo(ComponentGizmoGroup::Joint, GetJointGizmo(PhysicsJointType::Distance));
			builder.DisplayName("Distance Joint")
				.Description("Keeps the joint entity's position on Body A and Anchor B on Body B at a length: a rod, a rope or a spring");
			AddJointBodyProperties(builder);
			builder.Section("Length")
				.EnumProperty("Mode", &DistanceJointComponent::Mode, { { "Rod", 0 }, { "Rope", 1 }, { "Spring", 2 } },
					WithTooltip({}, "Rod: exactly Length apart. Rope: never farther than Length. Spring: pulled to Length"))
				.Property("Length", &DistanceJointComponent::Length, WithTooltip(Range(0.0f, c_Unbounded, 0.01f), "Meters; 0 is the anchors' distance when "
					"the joint is created"))
				.Property("AnchorB", &DistanceJointComponent::AnchorB, WithTooltip(Range(0.0f, 0.0f, 0.01f), "Body B's anchor in its local space (meters)"))
				.Section("Spring")
				.Property("SpringStiffness", &DistanceJointComponent::SpringStiffness, Stiffness("Hz"))
				.Property("SpringDamping", &DistanceJointComponent::SpringDamping, Damping())
				.Property("UseLimits", &DistanceJointComponent::UseLimits, WithTooltip({}, "Keeps the spring's length between Min Length and Max Length"))
				.Property("MinLength", &DistanceJointComponent::MinLength, WithTooltip(Range(0.0f, c_Unbounded, 0.01f), "Meters"))
				.Property("MaxLength", &DistanceJointComponent::MaxLength, WithTooltip(Range(0.0f, c_Unbounded, 0.01f), "Meters"));
			AddJointBreakingProperties(builder);
			SetInactiveReasons<DistanceJointComponent>({ "SpringStiffness", "SpringDamping", "UseLimits" },
				[](const DistanceJointComponent& joint) { return joint.Mode == DistanceJointMode::Spring ? std::string() : std::string("Mode is not Spring"); });
			SetInactiveReasons<DistanceJointComponent>({ "MinLength", "MaxLength" }, [](const DistanceJointComponent& joint)
			{
				if (joint.Mode != DistanceJointMode::Spring)
					return std::string("Mode is not Spring");
				return joint.UseLimits ? std::string() : std::string("Use Limits is off");
			});
		}

		{
			auto builder = ComponentRegistry::Register<WheelJointComponent>("WheelJoint");
			builder.Gizmo(ComponentGizmoGroup::Joint, GetJointGizmo(PhysicsJointType::Wheel));
			builder.DisplayName("Wheel Joint")
				.Description("Body B, a wheel, spins about the joint entity's local X axis (the axle) on Body A, the chassis, with suspension along "
					"local Y and optional steering about it");
			AddJointBodyProperties(builder);
			builder.Section("Suspension")
				.Property("UseSuspension", &WheelJointComponent::UseSuspension, WithTooltip({}, "A spring along local Y; off is rigid"))
				.Property("SuspensionStiffness", &WheelJointComponent::SuspensionStiffness, Stiffness("Hz"))
				.Property("SuspensionDamping", &WheelJointComponent::SuspensionDamping, Damping())
				.Property("UseSuspensionLimits", &WheelJointComponent::UseSuspensionLimits, WithTooltip({}, "Keeps the suspension between Lower and Upper"))
				.Property("Lower", &WheelJointComponent::Lower, Length("Meters along local Y"))
				.Property("Upper", &WheelJointComponent::Upper, Length("Meters along local Y"))
				.Section("Motor")
				.Property("UseMotor", &WheelJointComponent::UseMotor, WithTooltip({}, "Spins the wheel at Motor Speed with at most Max Motor Torque"))
				.Property("MotorSpeed", &WheelJointComponent::MotorSpeed, WithTooltip(Range(-c_Unbounded, c_Unbounded, 1.0f), "Degrees per second about the axle"))
				.Property("MaxMotorTorque", &WheelJointComponent::MaxMotorTorque, Amount("Newton-meters"))
				.Section("Steering")
				.Property("UseSteering", &WheelJointComponent::UseSteering, WithTooltip({}, "Steers the wheel about local Y to Steering Angle; off keeps it straight"))
				.Property("SteeringAngle", &WheelJointComponent::SteeringAngle, Angle("Degrees about local Y"))
				.Property("SteeringStiffness", &WheelJointComponent::SteeringStiffness, Stiffness("Hz"))
				.Property("SteeringDamping", &WheelJointComponent::SteeringDamping, Damping())
				.Property("MaxSteeringTorque", &WheelJointComponent::MaxSteeringTorque, Amount("Newton-meters"))
				.Property("UseSteeringLimits", &WheelJointComponent::UseSteeringLimits, WithTooltip({}, "Keeps the steering between Lower Steering and Upper Steering"))
				.Property("LowerSteering", &WheelJointComponent::LowerSteering, Angle("Degrees"))
				.Property("UpperSteering", &WheelJointComponent::UpperSteering, Angle("Degrees"));
			AddJointBreakingProperties(builder);
			SetInactiveReasons<WheelJointComponent>({ "SuspensionStiffness", "SuspensionDamping" },
				[](const WheelJointComponent& joint) { return joint.UseSuspension ? std::string() : std::string("Use Suspension is off"); });
			SetInactiveReasons<WheelJointComponent>({ "Lower", "Upper" },
				[](const WheelJointComponent& joint) { return joint.UseSuspensionLimits ? std::string() : std::string("Use Suspension Limits is off"); });
			SetInactiveReasons<WheelJointComponent>({ "MotorSpeed", "MaxMotorTorque" },
				[](const WheelJointComponent& joint) { return joint.UseMotor ? std::string() : std::string("Use Motor is off"); });
			SetInactiveReasons<WheelJointComponent>({ "SteeringAngle", "SteeringStiffness", "SteeringDamping", "MaxSteeringTorque", "UseSteeringLimits" },
				[](const WheelJointComponent& joint) { return joint.UseSteering ? std::string() : std::string("Use Steering is off"); });
			SetInactiveReasons<WheelJointComponent>({ "LowerSteering", "UpperSteering" }, [](const WheelJointComponent& joint)
			{
				if (!joint.UseSteering)
					return std::string("Use Steering is off");
				return joint.UseSteeringLimits ? std::string() : std::string("Use Steering Limits is off");
			});
		}

		{
			auto builder = ComponentRegistry::Register<MotorJointComponent>("MotorJoint");
			builder.Gizmo(ComponentGizmoGroup::Joint, GetJointGizmo(PhysicsJointType::Motor));
			builder.DisplayName("Motor Joint")
				.Description("Drives Body B to the joint entity's pose on Body A with springs, and to velocities relative to Body A: a platform "
					"that can be pushed, a hovering crate, a powered arm");
			AddJointBodyProperties(builder);
			builder.Section("Drive")
				.Property("LinearStiffness", &MotorJointComponent::LinearStiffness, Stiffness("Hz of the spring to the joint's position; 0 is none"))
				.Property("AngularStiffness", &MotorJointComponent::AngularStiffness, Stiffness("Hz of the spring to the joint's rotation; 0 is none"))
				.Property("LinearDamping", &MotorJointComponent::LinearDamping, Damping())
				.Property("AngularDamping", &MotorJointComponent::AngularDamping, Damping())
				.Property("MaxForce", &MotorJointComponent::MaxForce, Amount("Newtons the position spring may use"))
				.Property("MaxTorque", &MotorJointComponent::MaxTorque, Amount("Newton-meters the rotation spring may use"))
				.Section("Velocity")
				.Property("LinearVelocity", &MotorJointComponent::LinearVelocity, WithTooltip(Range(0.0f, 0.0f, 0.01f), "Meters per second of Body B "
					"relative to Body A, in world space"))
				.Property("AngularVelocity", &MotorJointComponent::AngularVelocity, WithTooltip(Range(0.0f, 0.0f, 1.0f), "Degrees per second of Body B "
					"relative to Body A, in world space"))
				.Property("MaxVelocityForce", &MotorJointComponent::MaxVelocityForce, Amount("Newtons the velocity drive may use; 0 is none"))
				.Property("MaxVelocityTorque", &MotorJointComponent::MaxVelocityTorque, Amount("Newton-meters the velocity drive may use; 0 is none"));
			AddJointBreakingProperties(builder);
		}
	}

}
