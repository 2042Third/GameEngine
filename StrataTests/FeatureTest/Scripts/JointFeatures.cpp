// The joint API of scripts (Joint, Grab, OnJointBreak) on a door hung from a post by a hinge: reading the joint, driving
// its motor, limits and spring, breaking and repairing it, the setters of the other joint types, and dragging the door open
// with a grab.

#include "FeatureScript.h"

#include <optional>
#include <string>

using namespace Strata;
using namespace FeatureTest;

// On "Script Joint Door": a dynamic door of 1 x 2 m hung by its child "Script Door Hinge" (a hinge about the vertical axis)
// from the static "Script Joint Post". The first physics steps can be held (the game runtime streams meshes in, and physics
// waits for them), so each phase waits for what it drove to happen, up to c_MaxWaitSteps fixed steps. The module is reloaded
// halfway through play, which lets go of the scripts' grabs: the grab phase picks the door up again when its grab is gone.
class JointFeatures : public FeatureScript
{
public:
	static constexpr int32_t c_MaxWaitSteps = 120;
	static constexpr float c_GrabAngle = 20.0f; // Degrees the grab opens the door by

	int32_t Phase = 0;
	int32_t WaitSteps = 0;
	int32_t Breaks = 0;

	void OnCreate() override
	{
		Journal(*this, "JointFeatures", "OnCreate");
	}

	void OnFixedUpdate(float) override
	{
		if (Completed)
			return;

		Entity hingeEntity = Scene::FindEntityByName("Script Door Hinge");
		const Joint hinge = hingeEntity.GetJoint();
		const float angle = hinge.GetAngle();
		const glm::vec3 edge = GetTransform().GetWorldPosition() + GetTransform().GetRight() * 0.5f;
		if (Phase == 0)
		{
			CheckReading(hinge);
			Expect(hinge.SetMotor(180.0f, 2000.0f), "SetMotor");
			Advance();
		}
		else if (Phase == 1 && Waited(angle > 15.0f, "the motor opens the door"))
		{
			Expect(hinge.GetSpeed() > 90.0f, "GetSpeed: the door turns at the motor's speed");
			Expect(glm::length(hinge.GetForce()) > 1.0f && glm::length(hinge.GetTorque()) > 1.0f, "GetForce, GetTorque: the hinge holds the door");
			Expect(hinge.SetMotorEnabled(false), "SetMotorEnabled");
			Expect(hinge.SetLimits(-30.0f, 30.0f) && hingeEntity.GetProperty<float>("HingeJoint", "UpperAngle") == 30.0f, "SetLimits");
			Expect(hinge.SetLimitsEnabled(false) && hingeEntity.GetProperty<bool>("HingeJoint", "UseLimits") == false, "SetLimitsEnabled");
			Expect(hingeEntity.SetProperty("HingeJoint", "SpringStiffness", 4.0f) && hinge.SetSpringEnabled(true) && hinge.SetTarget(-10.0f),
				"SetSpringEnabled, SetTarget");
			Advance();
		}
		else if (Phase == 2 && Waited(Near(angle, -10.0f, 2.0f), "the spring turns the door to its target"))
		{
			Expect(hinge.Break() && hinge.IsBroken() && hinge.GetStatus() == JointStatus::Broken, "Break");
			Advance();
		}
		else if (Phase == 3 && Waited(Breaks > 0, "OnJointBreak follows a break"))
		{
			Expect(hinge.Repair() && hinge.GetStatus() == JointStatus::Active, "Repair");
			Expect(hinge.SetEnabled(false) && hinge.GetStatus() == JointStatus::Disabled, "SetEnabled(false)");
			Expect(hinge.SetEnabled(true) && hinge.GetStatus() == JointStatus::Active, "SetEnabled(true)");
			Expect(hinge.SetSpringEnabled(false), "the spring off");
			CheckOtherTypes();
			Advance();
		}
		else if (Phase == 4)
		{
			// The door's far edge is dragged ahead around the hinge by what is left to c_GrabAngle (the repair anchored the hinge
			// where the door stood). A grab ends when the module is reloaded (the new instance holds a default one): the door is
			// picked up again where its edge is.
			const glm::vec3 pivot = hingeEntity.GetTransform().GetWorldPosition();
			const glm::vec3 target = pivot + glm::angleAxis(glm::radians(c_GrabAngle - angle), glm::vec3(0.0f, 1.0f, 0.0f)) * (edge - pivot);
			if (!m_Grab.IsValid() || !m_Grab.MoveTo(target))
			{
				m_Grab = Physics::Grab(GetEntity(), edge);
				Expect(m_Grab.IsValid() && m_Grab.MoveTo(target), "Physics::Grab, Grab::MoveTo");
			}
			if (Waited(Near(angle, c_GrabAngle, 3.0f), "the grab drags the door open"))
			{
				Expect(m_Grab.MoveTo(target, GetTransform().GetWorldRotation()), "Grab::MoveTo with a rotation");
				Expect(m_Grab.Release() && !m_Grab.IsValid() && !m_Grab.MoveTo(target), "Grab::Release");
				Completed = true;
			}
			else if (Completed)
			{
				m_Grab.Release(); // The wait failed: let go of the door
			}
		}
	}

	void OnJointBreak(const JointBreak& jointBreak) override
	{
		Breaks++;
		Journal(*this, "JointFeatures", "OnJointBreak");
		Expect(jointBreak.Joint.GetName() == "Script Door Hinge" && jointBreak.BodyA == Scene::FindEntityByName("Script Joint Post")
			&& jointBreak.BodyB == GetEntity(), "the break names the joint and its bodies");
		// Broken by Joint::Break while the hinge held the door's weight.
		Expect(glm::length(jointBreak.Force) > 1.0f, "and what it held");
	}
private:
	void Advance()
	{
		Phase++;
		WaitSteps = 0;
	}

	// True once `condition` holds; a failed check (and the end of the scenario) after c_MaxWaitSteps steps without it.
	bool Waited(bool condition, const char* description)
	{
		if (condition)
			return true;
		if (++WaitSteps < c_MaxWaitSteps)
			return false;
		Expect(false, description);
		Completed = true;
		return false;
	}

	void CheckReading(const Joint& hinge)
	{
		Entity hingeEntity = hinge.GetEntity();
		Expect(hingeEntity.GetName() == "Script Door Hinge", "Joint::GetEntity");
		const std::optional<JointReading> reading = hinge.GetReading();
		Expect(reading.has_value() && reading->Type == JointType::Hinge && reading->Status == JointStatus::Active, "GetReading");
		Expect(hinge.GetType() == JointType::Hinge && !hinge.IsBroken(), "GetType");
		Expect(hinge.GetBodyA() == Scene::FindEntityByName("Script Joint Post") && hinge.GetBodyB() == GetEntity(), "GetBodyA, GetBodyB");
		Expect(Near(hinge.GetAngle(), 0.0f, 1.0f) && hinge.GetPosition() == 0.0f, "a closed hinge, which has no position");
	}

	// Which fields of its component each setter writes, per joint type ("" where the type has none, and the setter refuses).
	struct SetterFields
	{
		const char* Component;
		const char* MotorMax;     // SetMotor's torque or force (MotorSpeed and UseMotor beside it)
		const char* Target;       // SetTarget
		bool Spring;              // SetSpringEnabled (UseSpring)
		const char* LimitsUse;    // SetLimits and SetLimitsEnabled
		const char* LimitsLower;
		const char* LimitsUpper;
	};

	// Every setter on every joint type, on joints made for the purpose, turned off before physics sees them (they hold no
	// body), and destroyed afterwards.
	void CheckOtherTypes()
	{
		const SetterFields types[] = {
			{ "FixedJoint", "", "", false, "", "", "" },
			{ "HingeJoint", "MaxMotorTorque", "TargetAngle", true, "UseLimits", "LowerAngle", "UpperAngle" },
			{ "SliderJoint", "MaxMotorForce", "TargetPosition", true, "UseLimits", "Lower", "Upper" },
			{ "BallJoint", "", "", true, "UseTwistLimit", "LowerTwist", "UpperTwist" },
			{ "DistanceJoint", "", "", false, "UseLimits", "MinLength", "MaxLength" },
			{ "WheelJoint", "MaxMotorTorque", "", false, "UseSuspensionLimits", "Lower", "Upper" },
			{ "MotorJoint", "", "", false, "", "", "" }
		};
		for (const SetterFields& fields : types)
		{
			const std::string component = fields.Component;
			Entity entity = MakeDisabledJoint(component);
			const Joint joint = entity.GetJoint();
			const bool motor = fields.MotorMax[0] != '\0';
			Expect(joint.SetMotor(5.0f, 50.0f) == motor && (!motor || (entity.GetProperty<float>(component, "MotorSpeed") == 5.0f
				&& entity.GetProperty<float>(component, fields.MotorMax) == 50.0f && entity.GetProperty<bool>(component, "UseMotor") == true)),
				component + ": SetMotor");
			Expect(joint.SetMotorEnabled(false) == motor && (!motor || entity.GetProperty<bool>(component, "UseMotor") == false), component + ": SetMotorEnabled");
			const bool target = fields.Target[0] != '\0';
			Expect(joint.SetTarget(0.25f) == target && (!target || entity.GetProperty<float>(component, fields.Target) == 0.25f), component + ": SetTarget");
			Expect(joint.SetSpringEnabled(true) == fields.Spring && (!fields.Spring || entity.GetProperty<bool>(component, "UseSpring") == true),
				component + ": SetSpringEnabled");
			const bool limits = fields.LimitsUse[0] != '\0';
			Expect(joint.SetLimits(0.25f, 0.5f) == limits && (!limits || (entity.GetProperty<float>(component, fields.LimitsLower) == 0.25f
				&& entity.GetProperty<float>(component, fields.LimitsUpper) == 0.5f && entity.GetProperty<bool>(component, fields.LimitsUse) == true)),
				component + ": SetLimits");
			Expect(joint.SetLimitsEnabled(false) == limits && (!limits || entity.GetProperty<bool>(component, fields.LimitsUse) == false),
				component + ": SetLimitsEnabled");
			const bool wheel = component == "WheelJoint";
			Expect(joint.SetSteering(15.0f) == wheel && (!wheel || (entity.GetProperty<float>(component, "SteeringAngle") == 15.0f
				&& entity.GetProperty<bool>(component, "UseSteering") == true)), component + ": SetSteering");
			const bool distance = component == "DistanceJoint";
			Expect(joint.SetLength(2.5f) == distance && (!distance || entity.GetProperty<float>(component, "Length") == 2.5f), component + ": SetLength");
			const bool motorJoint = component == "MotorJoint";
			Expect(joint.SetDriveVelocity(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 45.0f, 0.0f)) == motorJoint
				&& (!motorJoint || (entity.GetProperty<glm::vec3>(component, "LinearVelocity") == glm::vec3(1.0f, 0.0f, 0.0f)
				&& entity.GetProperty<glm::vec3>(component, "AngularVelocity") == glm::vec3(0.0f, 45.0f, 0.0f))), component + ": SetDriveVelocity");
			Expect(joint.GetPosition() == 0.0f && joint.GetStatus() == JointStatus::Disabled, component + ": a disabled joint reads nothing and stays disabled");
			entity.Destroy();
		}
	}

	Entity MakeDisabledJoint(std::string_view component)
	{
		Entity entity = Scene::CreateEntity("Script Spare Joint");
		Expect(entity.AddComponent(component) && entity.SetProperty(component, "Enabled", false) && entity.GetJoint().GetStatus() == JointStatus::Disabled,
			"a disabled joint");
		return entity;
	}
private:
	Grab m_Grab;
};

ST_SCRIPT_CLASS(JointFeatures)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Completed);
	ST_SCRIPT_FIELD(Phase);
	ST_SCRIPT_FIELD(WaitSteps);
	ST_SCRIPT_FIELD(Breaks);
}
