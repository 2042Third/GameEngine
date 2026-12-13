#pragma once

#include "StrataScript/Entity.h"
#include "StrataScript/Host.h"
#include "StrataScript/Value.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <string_view>

namespace Strata
{

	// The kinds of physics joint, one joint component each ("FixedJoint", "HingeJoint", ...).
	enum class JointType : uint32_t
	{
		Fixed = StrataScriptJointType_Fixed,       // Welds body B to body A
		Hinge = StrataScriptJointType_Hinge,       // Turns about the joint's local Y axis (a door, a lever)
		Slider = StrataScriptJointType_Slider,     // Slides along the joint's local Y axis (a sliding door, a lift)
		Ball = StrataScriptJointType_Ball,         // Turns about the joint's point, in a cone around local Y (a chain link)
		Distance = StrataScriptJointType_Distance, // Keeps the anchors at a length: a rod, a rope or a spring
		Wheel = StrataScriptJointType_Wheel,       // Spins about local X, with suspension and steering along local Y
		Motor = StrataScriptJointType_Motor        // Drives body B to the joint's pose and velocities on body A
	};

	// Where a physics joint is in its life.
	enum class JointStatus : uint32_t
	{
		Pending = StrataScriptJointStatus_Pending,  // Not simulated yet: its bodies are not built, or it is set up wrongly (logged)
		Active = StrataScriptJointStatus_Active,    // Simulated
		Broken = StrataScriptJointStatus_Broken,    // Broke; stays broken until Repair, a reactivation or an edit beyond its drives
		Disabled = StrataScriptJointStatus_Disabled // Its component is not Enabled, or its entity is inactive
	};

	// A physics joint as of the last fixed step (Joint::GetReading).
	struct JointReading
	{
		JointType Type = JointType::Fixed;
		JointStatus Status = JointStatus::Pending;
		Entity BodyA; // The entity owning body A as resolved (none: the world, or not resolved yet)
		Entity BodyB; // The entity owning body B as resolved
		// The joint's coordinate along its main axis: a hinge's angle, a ball's twist and a wheel's steering in degrees, a
		// slider's position and a distance joint's length in meters; 0 for fixed and motor joints.
		float Value = 0.0f;
		float Speed = 0.0f;                 // How fast Value changes per second (a wheel: its spin, degrees per second)
		glm::vec3 Force = glm::vec3(0.0f);  // What the joint holds, newtons, world space (zero unless Active)
		glm::vec3 Torque = glm::vec3(0.0f); // Newton-meters
	};

	// A physics joint broke, passed to Script::OnJointBreak (on the joint's entity and the entities owning its bodies).
	struct JointBreak
	{
		Entity Joint;
		Entity BodyA; // None for the world
		Entity BodyB;
		glm::vec3 Force = glm::vec3(0.0f);  // What the joint held when it broke, newtons, world space
		glm::vec3 Torque = glm::vec3(0.0f); // Newton-meters
	};

	// A physics joint while the scene plays: an entity with one of the joint components, whose transform is the joint's
	// anchor and whose local Y is its main axis. Joints are made in the editor (or with AddComponent and SetProperty); this
	// handle reads them, breaks and repairs them, and drives them through their component's properties: drive fields (motors,
	// targets, steering, velocities, a length) are applied in place, so calling a setter every frame costs little. Angles are
	// in degrees, lengths in meters. A setter returns false, changing nothing, for joint types without the field it sets
	// (each names the types it serves), and every call fails while the scene plays without physics or for an entity that is
	// no joint (the engine logs why).
	//
	// A broken joint stays broken through setters of its drives (SetMotor, SetMotorEnabled, SetTarget, SetSteering,
	// SetLength, SetDriveVelocity) and comes back, where its entity is now, with Repair or with any other setter.
	class Joint
	{
	public:
		explicit Joint(Entity entity)
			: m_Entity(entity)
		{
		}

		Entity GetEntity() const { return m_Entity; }

		// The whole state in one call; nothing when the entity is no joint.
		std::optional<JointReading> GetReading() const
		{
			const std::optional<StrataScriptJointState> state = ReadState();
			if (!state)
				return std::nullopt;
			JointReading reading;
			reading.Type = static_cast<JointType>(state->Type);
			reading.Status = static_cast<JointStatus>(state->State);
			reading.BodyA = Entity(state->BodyA);
			reading.BodyB = Entity(state->BodyB);
			reading.Value = state->Value;
			reading.Speed = state->Speed;
			reading.Force = Detail::FromABIVector3(state->Force);
			reading.Torque = Detail::FromABIVector3(state->Torque);
			return reading;
		}

		std::optional<JointType> GetType() const
		{
			const std::optional<StrataScriptJointState> state = ReadState();
			return state ? std::optional<JointType>(static_cast<JointType>(state->Type)) : std::nullopt;
		}

		// Pending also when the entity is no joint (the wrong entity, e.g. the door instead of its hinge child): GetType() tells
		// them apart, nullopt for an entity that is no joint.
		JointStatus GetStatus() const
		{
			const std::optional<StrataScriptJointState> state = ReadState();
			return state ? static_cast<JointStatus>(state->State) : JointStatus::Pending;
		}

		bool IsBroken() const { return GetStatus() == JointStatus::Broken; }

		Entity GetBodyA() const { return GetReading().value_or(JointReading()).BodyA; }
		Entity GetBodyB() const { return GetReading().value_or(JointReading()).BodyB; }

		// A hinge's angle, a ball's twist or a wheel's steering, in degrees; 0 for other types.
		float GetAngle() const
		{
			const std::optional<JointReading> reading = GetReading();
			return reading && (reading->Type == JointType::Hinge || reading->Type == JointType::Ball || reading->Type == JointType::Wheel) ? reading->Value : 0.0f;
		}

		// A slider's position or a distance joint's length, in meters; 0 for other types.
		float GetPosition() const
		{
			const std::optional<JointReading> reading = GetReading();
			return reading && (reading->Type == JointType::Slider || reading->Type == JointType::Distance) ? reading->Value : 0.0f;
		}

		float GetSpeed() const { return GetReading().value_or(JointReading()).Speed; }
		glm::vec3 GetForce() const { return GetReading().value_or(JointReading()).Force; }
		glm::vec3 GetTorque() const { return GetReading().value_or(JointReading()).Torque; }

		// Breaks an Active joint as if its threshold had been passed: OnJointBreak follows after the next physics update. False
		// for a joint that is not Active.
		bool Break() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(JointBreak);
			return host && m_Entity.GetID() != 0 && host->JointBreak(Detail::GetContext(), m_Entity.GetID());
		}

		// Makes a Broken joint again where its entity is now. False for a joint that is not Broken.
		bool Repair() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(JointRepair);
			return host && m_Entity.GetID() != 0 && host->JointRepair(Detail::GetContext(), m_Entity.GetID());
		}

		// Off removes the joint from the simulation; on makes it again with its frames. Every type.
		bool SetEnabled(bool enabled) const
		{
			const std::optional<JointType> type = GetType();
			return type && m_Entity.SetProperty(GetComponentName(*type), "Enabled", enabled);
		}

		// Turns the motor on at a speed (hinge and wheel: degrees per second; slider: meters per second) with at most
		// maxTorqueOrForce (newton-meters; a slider's newtons). Hinge, slider and wheel.
		bool SetMotor(float speed, float maxTorqueOrForce) const
		{
			const std::optional<JointType> type = GetType();
			if (!type || (*type != JointType::Hinge && *type != JointType::Slider && *type != JointType::Wheel))
				return false;
			const std::string_view component = GetComponentName(*type);
			return m_Entity.SetProperty(component, "MotorSpeed", speed)
				&& m_Entity.SetProperty(component, *type == JointType::Slider ? "MaxMotorForce" : "MaxMotorTorque", maxTorqueOrForce)
				&& m_Entity.SetProperty(component, "UseMotor", true);
		}

		// Hinge, slider and wheel.
		bool SetMotorEnabled(bool enabled) const
		{
			const std::optional<JointType> type = GetType();
			if (!type || (*type != JointType::Hinge && *type != JointType::Slider && *type != JointType::Wheel))
				return false;
			return m_Entity.SetProperty(GetComponentName(*type), "UseMotor", enabled);
		}

		// Where the spring pulls: a hinge's angle (degrees) or a slider's position (meters). The spring works only while it is
		// on (SetSpringEnabled, or the component's UseSpring).
		bool SetTarget(float value) const
		{
			const std::optional<JointType> type = GetType();
			if (type == JointType::Hinge)
				return m_Entity.SetProperty("HingeJoint", "TargetAngle", value);
			if (type == JointType::Slider)
				return m_Entity.SetProperty("SliderJoint", "TargetPosition", value);
			return false;
		}

		// Hinge, slider and ball (a ball's spring pulls back to the pose it was placed in).
		bool SetSpringEnabled(bool enabled) const
		{
			const std::optional<JointType> type = GetType();
			if (!type || (*type != JointType::Hinge && *type != JointType::Slider && *type != JointType::Ball))
				return false;
			return m_Entity.SetProperty(GetComponentName(*type), "UseSpring", enabled);
		}

		// Turns the limits on at lower and upper: a hinge's angles, a slider's positions, a ball's twist (degrees), a wheel's
		// suspension travel (meters along local Y) or a distance spring's lengths (meters). SetLimits(0, 0) locks a hinge.
		bool SetLimits(float lower, float upper) const
		{
			const std::optional<JointType> type = GetType();
			const LimitFields* fields = type ? FindLimitFields(*type) : nullptr;
			if (!fields)
				return false;
			const std::string_view component = GetComponentName(*type);
			return m_Entity.SetProperty(component, fields->Lower, lower) && m_Entity.SetProperty(component, fields->Upper, upper)
				&& m_Entity.SetProperty(component, fields->Use, true);
		}

		// Hinge, slider, ball (its twist), wheel (its suspension) and distance (a spring's lengths).
		bool SetLimitsEnabled(bool enabled) const
		{
			const std::optional<JointType> type = GetType();
			const LimitFields* fields = type ? FindLimitFields(*type) : nullptr;
			return fields && m_Entity.SetProperty(GetComponentName(*type), fields->Use, enabled);
		}

		// Turns a wheel's steering on and steers it to an angle about local Y, in degrees (within its steering limits when they
		// are on). Wheel only.
		bool SetSteering(float degrees) const
		{
			if (GetType() != JointType::Wheel)
				return false;
			return m_Entity.SetProperty("WheelJoint", "SteeringAngle", degrees) && m_Entity.SetProperty("WheelJoint", "UseSteering", true);
		}

		// A distance joint's length in meters (0: the anchors' distance when the joint was made). Distance only.
		bool SetLength(float meters) const
		{
			return GetType() == JointType::Distance && m_Entity.SetProperty("DistanceJoint", "Length", meters);
		}

		// A motor joint's velocity drive: body B's velocity relative to body A (meters per second, world space) and its angular
		// velocity (degrees per second), up to its MaxVelocityForce and MaxVelocityTorque. Motor only.
		bool SetDriveVelocity(const glm::vec3& linear, const glm::vec3& angular) const
		{
			if (GetType() != JointType::Motor)
				return false;
			return m_Entity.SetProperty("MotorJoint", "LinearVelocity", linear) && m_Entity.SetProperty("MotorJoint", "AngularVelocity", angular);
		}
	private:
		struct LimitFields
		{
			const char* Use;
			const char* Lower;
			const char* Upper;
		};

		static std::string_view GetComponentName(JointType type)
		{
			switch (type)
			{
				case JointType::Fixed: return "FixedJoint";
				case JointType::Hinge: return "HingeJoint";
				case JointType::Slider: return "SliderJoint";
				case JointType::Ball: return "BallJoint";
				case JointType::Distance: return "DistanceJoint";
				case JointType::Wheel: return "WheelJoint";
				case JointType::Motor: return "MotorJoint";
			}
			return "FixedJoint";
		}

		static const LimitFields* FindLimitFields(JointType type)
		{
			static constexpr LimitFields c_Hinge { "UseLimits", "LowerAngle", "UpperAngle" };
			static constexpr LimitFields c_Slider { "UseLimits", "Lower", "Upper" };
			static constexpr LimitFields c_Ball { "UseTwistLimit", "LowerTwist", "UpperTwist" };
			static constexpr LimitFields c_Wheel { "UseSuspensionLimits", "Lower", "Upper" };
			static constexpr LimitFields c_Distance { "UseLimits", "MinLength", "MaxLength" };
			switch (type)
			{
				case JointType::Hinge: return &c_Hinge;
				case JointType::Slider: return &c_Slider;
				case JointType::Ball: return &c_Ball;
				case JointType::Wheel: return &c_Wheel;
				case JointType::Distance: return &c_Distance;
				case JointType::Fixed:
				case JointType::Motor:
					return nullptr;
			}
			return nullptr;
		}

		std::optional<StrataScriptJointState> ReadState() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(JointGetState);
			StrataScriptJointState state = {};
			if (!host || m_Entity.GetID() == 0 || !host->JointGetState(Detail::GetContext(), m_Entity.GetID(), &state))
				return std::nullopt;
			return state;
		}
	private:
		Entity m_Entity;
	};

	inline Joint Entity::GetJoint() const
	{
		return Joint(*this);
	}

}
