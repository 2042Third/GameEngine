// Scripts of the Scripting.Joints tests (StrataTests/src/Scripting/ScriptJointTests.cpp): reading, driving, breaking and
// repairing physics joints, OnJointBreak, grabbing bodies, and misuse.

#include "TestScripts.h"

#include <glm/gtc/quaternion.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

using namespace Strata;
using namespace ScriptTests;

namespace
{

	constexpr float c_NaN = std::numeric_limits<float>::quiet_NaN();

}

// On "Hinge", the hinge (to "Frame", a static body) of "Door", its parent: reads the joint, then drives it stage by stage in
// fixed steps (motor, limits, spring), breaks and repairs it, and turns it off and on. Every OnJointBreak is recorded.
class JointDriver : public CheckingScript
{
public:
	int32_t Stage = 0;
	int32_t Steps = 0; // Fixed steps since the stage began
	int32_t Breaks = 0;
	float Angle = 0.0f; // The hinge's angle at the last check, degrees
	bool Done = false;

	void OnFixedUpdate(float) override
	{
		Joint joint = GetEntity().GetJoint();
		Steps++;
		if (Stage == 0)
			Begin(joint);
		else if (Stage == 1 && Steps == 30)
			CheckMotor(joint);
		else if (Stage == 2 && Steps == 60)
			CheckLimits(joint);
		else if (Stage == 3 && Steps == 90)
			CheckSpring(joint);
		else if (Stage == 4 && (Breaks > 0 || Steps == 10))
			CheckRepair(joint);
	}

	void OnJointBreak(const JointBreak& jointBreak) override
	{
		Breaks++;
		Expect(jointBreak.Joint == GetEntity() && jointBreak.BodyA == Scene::FindEntityByName("Frame") && jointBreak.BodyB == GetEntity().GetParent(),
			"the break names the joint and its bodies");
		Record(*this, "JointDriver", "JointBreak");
	}
private:
	void NextStage()
	{
		Stage++;
		Steps = 0;
	}

	void Begin(const Joint& joint)
	{
		Expect(joint.GetEntity() == GetEntity(), "Joint::GetEntity");
		const std::optional<JointReading> reading = joint.GetReading();
		Expect(reading && reading->Type == JointType::Hinge && reading->Status == JointStatus::Active, "GetReading");
		Expect(joint.GetType() == JointType::Hinge && joint.GetStatus() == JointStatus::Active && !joint.IsBroken(), "the hinge is simulated");
		Expect(joint.GetBodyA() == Scene::FindEntityByName("Frame") && joint.GetBodyB() == GetEntity().GetParent(), "its bodies: the frame and the door");
		Expect(Near(joint.GetAngle(), 0.0f, 0.5f) && joint.GetPosition() == 0.0f, "a hinge has an angle, no position");
		Expect(!joint.SetSteering(10.0f) && !joint.SetLength(1.0f) && !joint.SetDriveVelocity(glm::vec3(1.0f), glm::vec3(0.0f)),
			"a hinge has no steering, length or velocity drive");
		Expect(joint.SetMotor(90.0f, 500.0f), "SetMotor");
		Expect(GetEntity().GetProperty<bool>("HingeJoint", "UseMotor") == true && GetEntity().GetProperty<float>("HingeJoint", "MotorSpeed") == 90.0f
			&& GetEntity().GetProperty<float>("HingeJoint", "MaxMotorTorque") == 500.0f, "SetMotor sets the component");
		NextStage();
	}

	void CheckMotor(const Joint& joint)
	{
		Angle = joint.GetAngle();
		Expect(Near(joint.GetSpeed(), 90.0f, 3.0f), "the motor turns the door at its speed");
		Expect(Angle > 20.0f, "the door turned");
		Expect(glm::length(joint.GetForce()) > 100.0f && glm::length(joint.GetTorque()) > 10.0f, "the hinge holds the door's weight");
		Expect(joint.SetMotorEnabled(false) && joint.SetLimits(-10.0f, 10.0f), "SetMotorEnabled, SetLimits");
		NextStage();
	}

	void CheckLimits(const Joint& joint)
	{
		Angle = joint.GetAngle();
		Expect(Angle >= -10.5f && Angle <= 10.5f, "the limits brought the door back");
		Expect(joint.SetLimitsEnabled(false) && GetEntity().SetProperty("HingeJoint", "SpringStiffness", 4.0f)
			&& GetEntity().SetProperty("HingeJoint", "SpringDamping", 1.0f) && joint.SetSpringEnabled(true) && joint.SetTarget(-30.0f),
			"SetLimitsEnabled, SetSpringEnabled, SetTarget");
		NextStage();
	}

	void CheckSpring(const Joint& joint)
	{
		Angle = joint.GetAngle();
		Expect(Near(Angle, -30.0f, 1.5f), "the spring turned the door to its target");
		Expect(joint.Break(), "Break");
		Expect(joint.IsBroken() && joint.GetStatus() == JointStatus::Broken, "a broken joint reads as broken");
		Expect(!joint.Break(), "a broken joint does not break again");
		Expect(joint.GetForce() == glm::vec3(0.0f) && joint.GetSpeed() == 0.0f, "a broken joint holds nothing");
		Expect(joint.SetTarget(0.0f) && joint.SetMotorEnabled(false) && joint.IsBroken(), "drive edits leave it broken");
		NextStage();
	}

	void CheckRepair(const Joint& joint)
	{
		Expect(Breaks == 1, "OnJointBreak came after the physics update");
		Expect(joint.Repair() && joint.GetStatus() == JointStatus::Active, "Repair");
		Expect(!joint.Repair(), "an active joint is not repaired");
		Expect(joint.SetEnabled(false) && joint.GetStatus() == JointStatus::Disabled, "SetEnabled(false) takes it out");
		Expect(joint.SetEnabled(true) && joint.GetStatus() == JointStatus::Active, "SetEnabled(true) makes it again");
		Done = true;
		NextStage();
	}
};

ST_SCRIPT_CLASS(JointDriver)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Stage);
	ST_SCRIPT_FIELD(Steps);
	ST_SCRIPT_FIELD(Breaks);
	ST_SCRIPT_FIELD(Angle);
	ST_SCRIPT_FIELD(Done);
}

// Records the breaks of the joints its entity takes part in; on a break it deactivates DeactivateOnBreak (when set) and
// destroys its own entity (DestroyOnBreak).
class JointBreakRecorder : public Script
{
public:
	int32_t Breaks = 0;
	Entity LastJoint;
	Entity LastBodyA;
	Entity LastBodyB;
	glm::vec3 LastForce = glm::vec3(0.0f);
	glm::vec3 LastTorque = glm::vec3(0.0f);
	Entity DeactivateOnBreak;
	bool DestroyOnBreak = false;

	void OnJointBreak(const JointBreak& jointBreak) override
	{
		Breaks++;
		LastJoint = jointBreak.Joint;
		LastBodyA = jointBreak.BodyA;
		LastBodyB = jointBreak.BodyB;
		LastForce = jointBreak.Force;
		LastTorque = jointBreak.Torque;
		Record(*this, "JointBreakRecorder", "JointBreak");
		if (DeactivateOnBreak)
			DeactivateOnBreak.SetActive(false);
		if (DestroyOnBreak)
			GetEntity().Destroy();
	}
};

ST_SCRIPT_CLASS(JointBreakRecorder)
{
	ST_SCRIPT_FIELD(Breaks);
	ST_SCRIPT_FIELD(LastJoint);
	ST_SCRIPT_FIELD(LastBodyA);
	ST_SCRIPT_FIELD(LastBodyB);
	ST_SCRIPT_FIELD(LastForce);
	ST_SCRIPT_FIELD(LastTorque);
	ST_SCRIPT_FIELD(DeactivateOnBreak);
	ST_SCRIPT_FIELD(DestroyOnBreak);
}

// Grabs "Crate" (a dynamic box) by its center, carries it up, lets it drop; grabs it again holding its rotation and turns it;
// then destroys it, which ends the grab, and keeps holding "Spare" so the test can see the module's reload let go.
class GrabDriver : public CheckingScript
{
public:
	int32_t Stage = 0;
	int32_t Steps = 0;
	glm::vec3 Target = glm::vec3(0.0f);
	bool Done = false;

	void OnFixedUpdate(float) override
	{
		Steps++;
		Entity crate = Scene::FindEntityByName("Crate");
		const glm::vec3 position = crate ? crate.GetTransform().GetWorldPosition() : glm::vec3(0.0f);
		const glm::quat turned = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		if (Stage == 0)
		{
			m_Grab = Physics::Grab(crate, position);
			Expect(m_Grab.IsValid(), "Physics::Grab");
			Target = position + glm::vec3(0.0f, 2.0f, 0.0f);
			Expect(m_Grab.MoveTo(Target), "MoveTo");
			NextStage();
		}
		else if (Stage == 1 && Steps == 90)
		{
			Expect(Near(position, Target, 0.05f), "the grabbed crate reached its target");
			Expect(m_Grab.MoveTo(Target, turned), "MoveTo with a rotation (a grab without holdRotation ignores it)");
			Expect(m_Grab.Release() && !m_Grab.IsValid(), "Release");
			Expect(!m_Grab.MoveTo(Target) && !m_Grab.Release(), "a released grab moves nothing");
			NextStage();
		}
		else if (Stage == 2 && Steps == 30)
		{
			Expect(position.y < Target.y - 0.5f, "released, the crate falls");
			m_Grab = Physics::Grab(crate, position, 0.0f, true);
			Target = position + glm::vec3(0.0f, 1.0f, 0.0f);
			Expect(m_Grab.MoveTo(Target, turned), "a grab holding its rotation");
			NextStage();
		}
		else if (Stage == 3 && Steps == 90)
		{
			Expect(Near(crate.GetTransform().GetWorldRotation(), turned, 1e-2f), "the crate turned with the target");
			Expect(Near(position, Target, 0.05f), "and is where the target is");
			Expect(m_Grab.MoveTo(Target), "a move without a rotation keeps it");
			crate.Destroy();
			NextStage();
		}
		else if (Stage == 4 && Steps == 3)
		{
			Expect(m_Grab.IsValid() && !m_Grab.MoveTo(Target), "a grab ends with its body");
			Expect(!m_Grab.Release(), "an ended grab is not released again");
			Entity spare = Scene::FindEntityByName("Spare");
			m_Held = Physics::Grab(spare, spare.GetTransform().GetWorldPosition());
			Expect(m_Held.IsValid(), "a grab to hold across the reload");
			Done = true;
			NextStage();
		}
	}
private:
	void NextStage()
	{
		Stage++;
		Steps = 0;
	}
private:
	Grab m_Grab;
	Grab m_Held;
};

ST_SCRIPT_CLASS(GrabDriver)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Stage);
	ST_SCRIPT_FIELD(Steps);
	ST_SCRIPT_FIELD(Target);
	ST_SCRIPT_FIELD(Done);
}

// Misuse of the joint and grab functions, on "Tester" (no joint) beside "Ground" (static), "Door" (dynamic) and its
// "Hinge"; and an engine that predates them.
class JointMisuse : public CheckingScript
{
public:
	bool Done = false;

	void OnUpdate(float) override
	{
		if (Done)
			return;
		Done = true;

		const StrataScriptHostAPI* host = Detail::GetHost();
		StrataScriptContext* context = Detail::GetContext();
		Entity ground = Scene::FindEntityByName("Ground");
		Entity door = Scene::FindEntityByName("Door");
		Entity hinge = Scene::FindEntityByName("Hinge");
		const glm::vec3 point = door.GetTransform().GetWorldPosition();
		float abiPoint[3];
		Detail::ToABIVector3(point, abiPoint);

		Joint none = GetEntity().GetJoint();
		Expect(!none.GetReading() && !none.GetType() && none.GetStatus() == JointStatus::Pending && !none.IsBroken() && !none.GetBodyA() && !none.GetBodyB()
			&& none.GetAngle() == 0.0f && none.GetPosition() == 0.0f && none.GetSpeed() == 0.0f && none.GetForce() == glm::vec3(0.0f)
			&& none.GetTorque() == glm::vec3(0.0f), "an entity that is no joint reads nothing");
		Expect(!none.Break() && !none.Repair() && !none.SetMotor(1.0f, 1.0f) && !none.SetLimits(0.0f, 0.0f) && !none.SetEnabled(false), "nor is driven");
		Expect(!Joint(Entity()).Break() && !Joint(Entity(0x1234u)).Repair(), "null and missing entities");
		Expect(!host->JointGetState(context, hinge.GetID(), nullptr), "no state to write");
		Expect(!hinge.GetJoint().Repair(), "an active joint is not repaired");

		Expect(!Physics::Grab(ground, point).IsValid(), "a static body cannot be grabbed");
		Expect(!Physics::Grab(GetEntity(), point).IsValid(), "an entity without a body cannot be grabbed");
		Expect(!Physics::Grab(door, point, -1.0f).IsValid() && !Physics::Grab(door, point, c_NaN).IsValid(), "a negative or non-finite force");
		Expect(!Physics::Grab(door, glm::vec3(c_NaN)).IsValid() && host->PhysicsGrab(context, door.GetID(), nullptr, 0.0f, false) == 0, "a bad point");
		Expect(!host->PhysicsMoveGrab(context, 777, abiPoint, nullptr) && !host->PhysicsReleaseGrab(context, 777), "a grab the scripts did not make");
		const uint64_t grab = host->PhysicsGrab(context, door.GetID(), abiPoint, 0.0f, false);
		Expect(grab != 0, "PhysicsGrab");
		const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		const float nanPoint[3] = { c_NaN, 0.0f, 0.0f };
		Expect(!host->PhysicsMoveGrab(context, grab, nullptr, nullptr) && !host->PhysicsMoveGrab(context, grab, nanPoint, nullptr)
			&& !host->PhysicsMoveGrab(context, grab, abiPoint, zero), "bad targets");
		Expect(host->PhysicsMoveGrab(context, grab, abiPoint, nullptr) && host->PhysicsReleaseGrab(context, grab), "the grab still works after them");

		// An engine without the joint functions: everything fails harmlessly.
		StrataScriptHostAPI older = *host;
		older.StructSize = static_cast<uint32_t>(offsetof(StrataScriptHostAPI, JointGetState));
		bool answered = false;
		{
			ScopedHost scoped(&older);
			Joint joint = hinge.GetJoint();
			answered = joint.GetType().has_value() || joint.Break() || joint.Repair() || joint.SetMotor(1.0f, 1.0f) || Physics::Grab(door, point).IsValid();
		}
		Expect(!answered, "an older engine answers nothing");
		Expect(hinge.GetJoint().GetStatus() == JointStatus::Active, "and changed nothing");
	}
};

ST_SCRIPT_CLASS(JointMisuse)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Done);
}
