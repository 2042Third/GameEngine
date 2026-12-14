// Scripts of the Scripting.Joints tests (StrataTests/src/Scripting/ScriptJointTests.cpp): reading, driving, breaking and
// repairing physics joints, OnJointBreak, grabbing bodies, and misuse.

#include "TestScripts.h"

#include <glm/gtc/quaternion.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>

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
		// Broken by Joint::Break while it held the 25 kg door up: about 245 N.
		Expect(glm::length(jointBreak.Force) > 100.0f, "a break by Joint::Break reports what the hinge held");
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

// Records the breaks of the joints its entity takes part in; on a break it deactivates DeactivateOnBreak and destroys
// DestroyEntityOnBreak (when set), and destroys its own entity (DestroyOnBreak).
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
	Entity DestroyEntityOnBreak;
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
		if (DestroyEntityOnBreak)
			DestroyEntityOnBreak.Destroy();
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
	ST_SCRIPT_FIELD(DestroyEntityOnBreak);
	ST_SCRIPT_FIELD(DestroyOnBreak);
}

// Grabs "Crate" (a dynamic box) by its center, carries it up and turns the target (which a grab without holdRotation
// ignores), lets it drop; grabs it again holding its rotation, turns it, moves it without a rotation (which keeps the last
// one); then destroys it, which ends the grab, and keeps holding "Spare" so the test can see the module's reload let go.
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
		const glm::quat rotation = crate ? crate.GetTransform().GetWorldRotation() : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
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
			Expect(m_Grab.MoveTo(Target, turned), "MoveTo with a rotation");
			NextStage();
		}
		else if (Stage == 2 && Steps == 30)
		{
			Expect(Near(rotation, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), 1e-2f), "a grab without holdRotation ignores the rotation");
			Expect(m_Grab.Release() && !m_Grab.IsValid(), "Release");
			Expect(!m_Grab.MoveTo(Target) && !m_Grab.Release(), "a released grab moves nothing");
			NextStage();
		}
		else if (Stage == 3 && Steps == 30)
		{
			Expect(position.y < Target.y - 0.5f, "released, the crate falls");
			m_Grab = Physics::Grab(crate, position, 0.0f, true);
			Target = position + glm::vec3(0.0f, 1.0f, 0.0f);
			Expect(m_Grab.MoveTo(Target, turned), "a grab holding its rotation");
			NextStage();
		}
		else if (Stage == 4 && Steps == 90)
		{
			Expect(Near(rotation, turned, 1e-2f), "the crate turned with the target");
			Expect(Near(position, Target, 0.05f), "and is where the target is");
			Target += glm::vec3(0.5f, 0.0f, 0.0f);
			Expect(m_Grab.MoveTo(Target), "a move without a rotation");
			NextStage();
		}
		else if (Stage == 5 && Steps == 60)
		{
			Expect(Near(rotation, turned, 1e-2f) && Near(position, Target, 0.05f), "keeps the rotation given last");
			crate.Destroy();
			NextStage();
		}
		else if (Stage == 6 && Steps == 3)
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

// The grab's force and its starting rotation. "Heavy" (50 kg) is held with half its weight, which does not lift it, then
// with three times it, which does. "Turned" (turned 45 degrees about Y) and "Compound" (turned 45 degrees about Y, its only
// collider the child "Compound Part", turned 30 degrees about X on it) are held with holdRotation by a point and moved up
// without a rotation: each keeps its own rotation (a compound's is its body's, not the part's it was grabbed by).
class GrabLimits : public CheckingScript
{
public:
	int32_t Stage = 0;
	int32_t Steps = 0;
	float HeavyHeight = 0.0f; // Where the weak grab left "Heavy"
	bool Done = false;

	void OnFixedUpdate(float) override
	{
		Steps++;
		Entity heavy = Scene::FindEntityByName("Heavy");
		Entity turned = Scene::FindEntityByName("Turned");
		Entity compound = Scene::FindEntityByName("Compound");
		const glm::vec3 heavyPosition = heavy.GetTransform().GetWorldPosition();
		const float weight = 50.0f * 9.81f;
		if (Stage == 0)
		{
			m_StartRotation = turned.GetTransform().GetWorldRotation();
			m_CompoundRotation = compound.GetTransform().GetWorldRotation();
			m_HeavyTarget = heavyPosition + glm::vec3(0.0f, 2.0f, 0.0f);
			m_Heavy = Physics::Grab(heavy, heavyPosition, 0.5f * weight);
			Expect(m_Heavy.IsValid() && m_Heavy.MoveTo(m_HeavyTarget), "a grab of half the weight");
			const glm::vec3 turnedPoint = turned.GetTransform().GetWorldPosition();
			m_Turned = Physics::Grab(turned, turnedPoint, 0.0f, true);
			Expect(m_Turned.IsValid() && m_Turned.MoveTo(turnedPoint + glm::vec3(0.0f, 1.0f, 0.0f)), "a grab holding a turned body's rotation");
			Entity part = Scene::FindEntityByName("Compound Part");
			const glm::vec3 partPoint = part.GetTransform().GetWorldPosition();
			m_Compound = Physics::Grab(part, partPoint, 0.0f, true);
			Expect(m_Compound.IsValid() && m_Compound.MoveTo(partPoint + glm::vec3(0.0f, 1.0f, 0.0f)), "a grab by a collider child");
			NextStage();
		}
		else if (Stage == 1 && Steps == 90)
		{
			HeavyHeight = heavyPosition.y;
			Expect(heavyPosition.y < 0.6f, "half its weight does not lift it");
			Expect(Near(turned.GetTransform().GetWorldRotation(), m_StartRotation, 1e-2f) && turned.GetTransform().GetWorldPosition().y > 1.3f,
				"a body grabbed holding its rotation keeps the one it had");
			Expect(Near(compound.GetTransform().GetWorldRotation(), m_CompoundRotation, 1e-2f), "a compound keeps its body's rotation");
			Expect(m_Heavy.Release() && m_Turned.Release() && m_Compound.Release(), "Release");
			m_Heavy = Physics::Grab(heavy, heavyPosition, 3.0f * weight);
			Expect(m_Heavy.IsValid() && m_Heavy.MoveTo(m_HeavyTarget), "a grab of three times the weight");
			NextStage();
		}
		else if (Stage == 2 && Steps == 90)
		{
			Expect(Near(heavyPosition, m_HeavyTarget, 0.05f), "three times its weight carries it");
			m_Heavy.Release();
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
	Grab m_Heavy;
	Grab m_Turned;
	Grab m_Compound;
	glm::vec3 m_HeavyTarget = glm::vec3(0.0f);
	glm::quat m_StartRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	glm::quat m_CompoundRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
};

ST_SCRIPT_CLASS(GrabLimits)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Stage);
	ST_SCRIPT_FIELD(Steps);
	ST_SCRIPT_FIELD(HeavyHeight);
	ST_SCRIPT_FIELD(Done);
}

// Misuse of the joint and grab functions, on "Tester" (no joint) beside "Ground" (static), "Door" (dynamic) and its
// "Hinge"; a grab the test made outside the scripts (ForeignGrab, as an editor's drag does); the setters of every joint type
// on disabled joints made for the purpose; and an engine that predates them.
class JointMisuse : public CheckingScript
{
public:
	int32_t ForeignGrab = 0; // A grab id (ids count up from 1 per play)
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
		Expect(!host->PhysicsMoveGrab(context, 777, abiPoint, nullptr) && !host->PhysicsReleaseGrab(context, 777), "a grab no one made");
		Expect(ForeignGrab != 0 && !host->PhysicsMoveGrab(context, static_cast<uint64_t>(ForeignGrab), abiPoint, nullptr)
			&& !host->PhysicsReleaseGrab(context, static_cast<uint64_t>(ForeignGrab)),
			"a live grab the scripts did not make");
		const uint64_t grab = host->PhysicsGrab(context, door.GetID(), abiPoint, 0.0f, false);
		Expect(grab != 0, "PhysicsGrab");
		const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		const float nanPoint[3] = { c_NaN, 0.0f, 0.0f };
		Expect(!host->PhysicsMoveGrab(context, grab, nullptr, nullptr) && !host->PhysicsMoveGrab(context, grab, nanPoint, nullptr)
			&& !host->PhysicsMoveGrab(context, grab, abiPoint, zero), "bad targets");
		Expect(host->PhysicsMoveGrab(context, grab, abiPoint, nullptr) && host->PhysicsReleaseGrab(context, grab), "the grab still works after them");

		CheckSetters();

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
private:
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

	// Every setter on a disabled joint of every type (the SDK names the fields as strings, so a renamed field fails here).
	void CheckSetters()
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
			Entity entity = Scene::CreateEntity("Spare " + component);
			const bool made = entity.AddComponent(component) && entity.SetProperty(component, "Enabled", false);
			Expect(made, "a disabled spare joint");
			if (!made)
				continue;
			const Joint joint = entity.GetJoint();
			const bool motor = fields.MotorMax[0] != '\0';
			Expect(joint.SetMotor(5.0f, 50.0f) == motor && (!motor || (entity.GetProperty<float>(component, "MotorSpeed") == 5.0f
				&& entity.GetProperty<float>(component, fields.MotorMax) == 50.0f && entity.GetProperty<bool>(component, "UseMotor") == true)), "SetMotor per type");
			Expect(joint.SetMotorEnabled(false) == motor && (!motor || entity.GetProperty<bool>(component, "UseMotor") == false), "SetMotorEnabled per type");
			const bool target = fields.Target[0] != '\0';
			Expect(joint.SetTarget(0.25f) == target && (!target || entity.GetProperty<float>(component, fields.Target) == 0.25f), "SetTarget per type");
			Expect(joint.SetSpringEnabled(true) == fields.Spring && (!fields.Spring || entity.GetProperty<bool>(component, "UseSpring") == true),
				"SetSpringEnabled per type");
			const bool limits = fields.LimitsUse[0] != '\0';
			Expect(joint.SetLimits(0.25f, 0.5f) == limits && (!limits || (entity.GetProperty<float>(component, fields.LimitsLower) == 0.25f
				&& entity.GetProperty<float>(component, fields.LimitsUpper) == 0.5f && entity.GetProperty<bool>(component, fields.LimitsUse) == true)),
				"SetLimits per type");
			Expect(joint.SetLimitsEnabled(false) == limits && (!limits || entity.GetProperty<bool>(component, fields.LimitsUse) == false),
				"SetLimitsEnabled per type");
			const bool wheel = component == "WheelJoint";
			Expect(joint.SetSteering(15.0f) == wheel && (!wheel || (entity.GetProperty<float>(component, "SteeringAngle") == 15.0f
				&& entity.GetProperty<bool>(component, "UseSteering") == true)), "SetSteering per type");
			const bool distance = component == "DistanceJoint";
			Expect(joint.SetLength(2.5f) == distance && (!distance || entity.GetProperty<float>(component, "Length") == 2.5f), "SetLength per type");
			const bool motorJoint = component == "MotorJoint";
			Expect(joint.SetDriveVelocity(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 45.0f, 0.0f)) == motorJoint
				&& (!motorJoint || (entity.GetProperty<glm::vec3>(component, "LinearVelocity") == glm::vec3(1.0f, 0.0f, 0.0f)
				&& entity.GetProperty<glm::vec3>(component, "AngularVelocity") == glm::vec3(0.0f, 45.0f, 0.0f))), "SetDriveVelocity per type");
			Expect(joint.GetStatus() == JointStatus::Disabled, "the setters leave a disabled joint disabled");
			entity.Destroy();
		}
	}
};

ST_SCRIPT_CLASS(JointMisuse)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(ForeignGrab);
	ST_SCRIPT_FIELD(Done);
}
