// The joint API of scripts (Joint, Grab, OnJointBreak) on a door hung from a post by a hinge: reading the joint, driving
// its motor, limits and spring, breaking and repairing it, the setters of the other joint types, and dragging the door open
// with a grab.

#include "FeatureScript.h"

#include <optional>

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
		Expect(glm::length(jointBreak.Force) >= 0.0f && glm::length(jointBreak.Torque) >= 0.0f, "and what it held");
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

	// The setters of the joint types the door does not have, on joints made for the purpose, turned off before physics sees
	// them (they hold no body).
	void CheckOtherTypes()
	{
		Entity wheel = MakeDisabledJoint("WheelJoint");
		Expect(wheel.GetJoint().SetSteering(15.0f) && wheel.GetProperty<float>("WheelJoint", "SteeringAngle") == 15.0f
			&& wheel.GetProperty<bool>("WheelJoint", "UseSteering") == true, "SetSteering");
		Entity rope = MakeDisabledJoint("DistanceJoint");
		Expect(rope.GetJoint().SetLength(2.5f) && rope.GetProperty<float>("DistanceJoint", "Length") == 2.5f, "SetLength");
		Expect(rope.GetJoint().GetPosition() == 0.0f, "a disabled joint has no position");
		Entity motor = MakeDisabledJoint("MotorJoint");
		Expect(motor.GetJoint().SetDriveVelocity(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 45.0f, 0.0f))
			&& motor.GetProperty<glm::vec3>("MotorJoint", "AngularVelocity") == glm::vec3(0.0f, 45.0f, 0.0f), "SetDriveVelocity");
		Expect(!motor.GetJoint().SetSteering(1.0f) && !wheel.GetJoint().SetLength(1.0f) && !rope.GetJoint().SetDriveVelocity(glm::vec3(1.0f), glm::vec3(0.0f)),
			"setters of other types refuse");
		wheel.Destroy();
		rope.Destroy();
		motor.Destroy();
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
