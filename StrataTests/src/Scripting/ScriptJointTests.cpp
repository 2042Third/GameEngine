#include <doctest/doctest.h>

#include "Physics/PhysicsTestUtils.h"
#include "Scripting/ScriptTestUtils.h"
#include "Strata/Core/Log.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Physics/PhysicsJointComponents.h"
#include "Strata/Physics/PhysicsSystem.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/Scripting/ScriptTypes.h"
#include "TestHelpers.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <string>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// "Door" (1 x 2 x 0.1 m, 25 kg, dynamic) hangs on "Hinge", its child at its left edge, from "Frame" (a static post): the scene
	// of the JointDriver and JointMisuse scripts (StrataTests/Scripts/API/JointScripts.cpp).
	struct DoorScene
	{
		Entity Frame;
		Entity Door;
		Entity Hinge;
	};

	DoorScene CreateDoorScene(Scene& scene)
	{
		CreateLogEntity(scene);
		CreateGround(scene);
		DoorScene door;
		door.Frame = CreateStaticBox(scene, "Frame", glm::vec3(0.0f, 1.5f, 0.0f), glm::vec3(0.05f, 1.0f, 0.05f));
		door.Door = CreateDynamicBox(scene, "Door", glm::vec3(0.6f, 1.5f, 0.0f), glm::vec3(0.5f, 1.0f, 0.05f));
		door.Door.GetComponent<RigidBodyComponent>().Mass = 25.0f;
		door.Hinge = scene.CreateEntity("Hinge");
		scene.SetParent(door.Hinge, door.Door);
		door.Hinge.GetTransform().Translation = glm::vec3(-0.5f, 0.0f, 0.0f);
		door.Hinge.MarkModified<TransformComponent>();
		door.Hinge.AddComponent<HingeJointComponent>().BodyA = door.Frame.GetUUID();
		return door;
	}

	// A body of 50 kg (a 1 m box) welded to the world at `position` by "<name> Weld" (an entity of its own, which outlives
	// the weight), which breaks past 100 N: at the first step.
	Entity CreateWeldedWeight(Scene& scene, const std::string& name, const glm::vec3& position)
	{
		Entity weight = CreateDynamicBox(scene, name, position);
		weight.GetComponent<RigidBodyComponent>().Mass = 50.0f;
		Entity weld = scene.CreateEntity(name + " Weld");
		weld.GetTransform().Translation = position;
		FixedJointComponent& joint = weld.AddComponent<FixedJointComponent>();
		joint.BodyB = weight.GetUUID();
		joint.Breakable = true;
		joint.BreakForce = 100.0f;
		joint.BreakTorque = 100.0f;
		return weight;
	}

	void RunSteps(Scene& scene, int steps)
	{
		RunFrames(scene, steps, scene.GetSettings().FixedTimestep);
	}

}

TEST_SUITE("Scripting.Joints")
{
	TEST_CASE("Scripts read a hinge, drive its motor, limits and spring, break, repair and disable it; OnJointBreak reaches the joint and both bodies")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		DoorScene door = CreateDoorScene(scene);
		AddScriptEntry(door.Hinge, "JointDriver");
		AddScriptEntry(door.Frame, "JointBreakRecorder");
		AddScriptEntry(door.Door, "JointBreakRecorder");
		scene.OnRuntimeStart();
		const ScriptSystem& system = GetScriptSystem(scene);
		for (int step = 0; step < 400 && !GetField<bool>(system, door.Hinge, "JointDriver", "Done"); step++)
			RunSteps(scene, 1);
		CHECK(GetField<bool>(system, door.Hinge, "JointDriver", "Done"));
		CheckScriptChecks(system, door.Hinge, "JointDriver", 26);
		CHECK(GetField<int32_t>(system, door.Hinge, "JointDriver", "Breaks") == 1);

		// Each entity's scripts once, in the order joint, body A, body B, with the joint and its bodies.
		CHECK(GetLog(scene) == "Hinge.JointDriver.JointBreak;Frame.JointBreakRecorder.JointBreak;Door.JointBreakRecorder.JointBreak;");
		for (const Entity body : { door.Frame, door.Door })
		{
			CHECK(GetField<int32_t>(system, body, "JointBreakRecorder", "Breaks") == 1);
			CHECK(GetField<UUID>(system, body, "JointBreakRecorder", "LastJoint") == door.Hinge.GetUUID());
			CHECK(GetField<UUID>(system, body, "JointBreakRecorder", "LastBodyA") == door.Frame.GetUUID());
			CHECK(GetField<UUID>(system, body, "JointBreakRecorder", "LastBodyB") == door.Door.GetUUID());
		}

		// The joint is simulated again, and physics saw the scripts' edits.
		IJointControl* joints = scene.GetService<IJointControl>();
		REQUIRE(joints != nullptr);
		CHECK(joints->GetJointState(door.Hinge)->State == PhysicsJointState::Active);
		const HingeJointComponent& hinge = door.Hinge.GetComponent<HingeJointComponent>();
		CHECK(hinge.UseSpring);
		CHECK(hinge.TargetAngle == 0.0f);
		CHECK_FALSE(hinge.UseMotor);
		CHECK_FALSE(hinge.UseLimits);
		CHECK(hinge.Enabled);
		CHECK_FALSE(engine->IsFaulted());
		scene.OnRuntimeStop();
	}

	TEST_CASE("Threshold breaks reach the scripts with the force held, in joint order; an entity deactivated meanwhile hears nothing, one destroyed "
		"meanwhile still does, and scripts may destroy theirs")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		CreateLogEntity(scene);
		CreateGround(scene);
		Entity weight = CreateWeldedWeight(scene, "Weight", glm::vec3(5.0f, 3.0f, 0.0f));
		Entity weld = scene.FindEntityByName("Weight Weld");
		const UUID weightID = weight.GetUUID();
		AddFieldOverride(AddScriptEntry(weight, "JointBreakRecorder"), "DestroyOnBreak", PropertyType::Bool, true);
		AddScriptEntry(weld, "JointBreakRecorder");
		Entity pinned = CreateWeldedWeight(scene, "Pinned", glm::vec3(-5.0f, 3.0f, 0.0f));
		Entity pin = scene.FindEntityByName("Pinned Weld");
		AddFieldOverride(AddScriptEntry(pin, "JointBreakRecorder"), "DeactivateOnBreak", PropertyType::Entity, pinned.GetUUID());
		AddScriptEntry(pinned, "JointBreakRecorder");
		// The weld's script destroys the weight before the weight's turn: destruction waits for the frame's end, so the weight
		// still hears it, as contacts reach entities destroyed during the frame.
		Entity dropped = CreateWeldedWeight(scene, "Dropped", glm::vec3(0.0f, 3.0f, 5.0f));
		const UUID droppedID = dropped.GetUUID();
		Entity dropWeld = scene.FindEntityByName("Dropped Weld");
		AddFieldOverride(AddScriptEntry(dropWeld, "JointBreakRecorder"), "DestroyEntityOnBreak", PropertyType::Entity, droppedID);
		AddScriptEntry(dropped, "JointBreakRecorder");
		// A joint on its own body (body B is the nearest body at or above the joint entity): the joint and body B are one
		// entity, whose scripts hear the break once.
		Entity selfWelded = CreateDynamicBox(scene, "Self Welded", glm::vec3(0.0f, 3.0f, -5.0f));
		selfWelded.GetComponent<RigidBodyComponent>().Mass = 50.0f;
		FixedJointComponent& selfJoint = selfWelded.AddComponent<FixedJointComponent>();
		selfJoint.Breakable = true;
		selfJoint.BreakForce = 100.0f;
		selfJoint.BreakTorque = 100.0f;
		AddScriptEntry(selfWelded, "JointBreakRecorder");
		scene.OnRuntimeStart();
		RunSteps(scene, 3);

		const ScriptSystem& system = GetScriptSystem(scene);
		CHECK(GetField<int32_t>(system, weld, "JointBreakRecorder", "Breaks") == 1);
		CHECK(GetField<UUID>(system, weld, "JointBreakRecorder", "LastJoint") == weld.GetUUID());
		CHECK(GetField<UUID>(system, weld, "JointBreakRecorder", "LastBodyA") == UUID::Null()); // The world
		CHECK(GetField<UUID>(system, weld, "JointBreakRecorder", "LastBodyB") == weightID);
		const glm::vec3 force = GetField<glm::vec3>(system, weld, "JointBreakRecorder", "LastForce");
		CHECK(glm::length(force) >= 100.0f);
		CHECK(force.y > 0.0f); // The weld held the weight up
		// The weight's script destroyed its entity inside the callback.
		CHECK_FALSE(scene.GetEntityByUUID(weightID).IsValid());
		const std::string log = GetLog(scene);
		INFO("Log: ", log);
		CHECK(log.find("Weight Weld.JointBreakRecorder.JointBreak;Weight.JointBreakRecorder.JointBreak;") != std::string::npos);

		// The pin's script deactivated the pinned body before its turn.
		CHECK(GetField<int32_t>(system, pin, "JointBreakRecorder", "Breaks") == 1);
		CHECK(GetField<int32_t>(system, pinned, "JointBreakRecorder", "Breaks") == 0);
		CHECK(log.find("Pinned.JointBreakRecorder") == std::string::npos);

		// The dropped weight heard its break after the weld's script destroyed it, and is gone now.
		CHECK(log.find("Dropped Weld.JointBreakRecorder.JointBreak;Dropped.JointBreakRecorder.JointBreak;") != std::string::npos);
		CHECK_FALSE(scene.GetEntityByUUID(droppedID).IsValid());

		// Once for the joint that is its own body B.
		CHECK(GetField<int32_t>(system, selfWelded, "JointBreakRecorder", "Breaks") == 1);
		CHECK(GetField<UUID>(system, selfWelded, "JointBreakRecorder", "LastJoint") == selfWelded.GetUUID());
		CHECK(GetField<UUID>(system, selfWelded, "JointBreakRecorder", "LastBodyB") == selfWelded.GetUUID());
		const size_t selfEntry = log.find("Self Welded.JointBreakRecorder.JointBreak;");
		CHECK(selfEntry != std::string::npos);
		CHECK(log.find("Self Welded.JointBreakRecorder.JointBreak;", selfEntry + 1) == std::string::npos);

		// The four broke in one step and are reported in joint entity order (the order they were created in).
		const size_t weightEntry = log.find("Weight Weld.JointBreakRecorder");
		const size_t pinEntry = log.find("Pinned Weld.JointBreakRecorder");
		const size_t dropEntry = log.find("Dropped Weld.JointBreakRecorder");
		CHECK(weightEntry < pinEntry);
		CHECK(pinEntry < dropEntry);
		CHECK(dropEntry < selfEntry);
		CHECK_FALSE(engine->IsFaulted());
		scene.OnRuntimeStop();
	}

	TEST_CASE("Scripts grab a body, carry and turn it within the grab's force and let go; grabs end with their body and with the module")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		CreateGround(scene);
		CreateDynamicBox(scene, "Crate", glm::vec3(0.0f, 0.5f, 0.0f));
		CreateDynamicBox(scene, "Spare", glm::vec3(3.0f, 0.5f, 0.0f));
		Entity hand = scene.CreateEntity("Hand");
		AddScriptEntry(hand, "GrabDriver");
		scene.OnRuntimeStart();
		ScriptSystem& system = GetScriptSystem(scene);
		for (int step = 0; step < 400 && !GetField<bool>(system, hand, "GrabDriver", "Done"); step++)
			RunSteps(scene, 1);
		CHECK(GetField<bool>(system, hand, "GrabDriver", "Done"));
		CheckScriptChecks(system, hand, "GrabDriver", 16);

		// Only the spare is held now; reloading the module lets go of it (the new instances know of no grab).
		PhysicsSystem& physics = GetPhysics(scene);
		CHECK(physics.GetStats().Joints.Grabs == 1);
		CHECK(system.GetGrabCount() == 1);
		std::string error;
		REQUIRE_MESSAGE(engine->Reload(&error), error);
		RunSteps(scene, 1);
		CHECK(physics.GetStats().Joints.Grabs == 0);
		CHECK(system.GetGrabCount() == 0);
		CHECK(GetField<bool>(system, hand, "GrabDriver", "Done")); // The field survived the reload
		CHECK_FALSE(engine->IsFaulted());
		scene.OnRuntimeStop();
	}

	TEST_CASE("A grab pulls with at most its force and starts at its body's rotation, also when held by a collider child")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		CreateGround(scene);
		Entity heavy = CreateDynamicBox(scene, "Heavy", glm::vec3(0.0f, 0.5f, 0.0f));
		heavy.GetComponent<RigidBodyComponent>().Mass = 50.0f;
		const glm::quat yaw = glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		Entity turned = CreateDynamicBox(scene, "Turned", glm::vec3(3.0f, 0.5f, 0.0f));
		turned.GetTransform().Rotation = yaw;
		turned.MarkModified<TransformComponent>();
		Entity compound = scene.CreateEntity("Compound");
		compound.GetTransform().Translation = glm::vec3(-3.0f, 0.6f, 0.0f); // The turned part reaches 0.55 m down
		compound.GetTransform().Rotation = yaw;
		compound.MarkModified<TransformComponent>();
		compound.AddComponent<RigidBodyComponent>();
		Entity part = scene.CreateEntity("Compound Part");
		scene.SetParent(part, compound);
		part.GetTransform().Translation = glm::vec3(0.0f);
		part.GetTransform().Rotation = glm::angleAxis(glm::radians(30.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		part.MarkModified<TransformComponent>();
		part.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(0.4f);
		Entity hand = scene.CreateEntity("Hand");
		AddScriptEntry(hand, "GrabLimits");
		scene.OnRuntimeStart();
		ScriptSystem& system = GetScriptSystem(scene);
		for (int step = 0; step < 300 && !GetField<bool>(system, hand, "GrabLimits", "Done"); step++)
			RunSteps(scene, 1);
		CHECK(GetField<bool>(system, hand, "GrabLimits", "Done"));
		INFO("Heavy, held by half its weight, at ", GetField<float>(system, hand, "GrabLimits", "HeavyHeight"), " m");
		CheckScriptChecks(system, hand, "GrabLimits", 9);
		CHECK(GetPhysics(scene).GetStats().Joints.Grabs == 0);
		CHECK_FALSE(engine->IsFaulted());
		scene.OnRuntimeStop();
	}

	TEST_CASE("The scripts' list of grabs forgets the ended ones once it is long, keeping those still held")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		CreateGround(scene);
		Entity crate = CreateDynamicBox(scene, "Crate", glm::vec3(0.0f, 0.5f, 0.0f));
		scene.OnRuntimeStart();
		RunSteps(scene, 1);
		ScriptSystem& system = GetScriptSystem(scene);
		IJointControl* joints = scene.GetService<IJointControl>();
		REQUIRE(joints != nullptr);
		const PhysicsGrabID held = joints->Grab(crate, GetWorldPosition(scene, crate), 0.0f, false);
		REQUIRE(held != 0);
		const glm::quat identity(1.0f, 0.0f, 0.0f, 0.0f);
		system.AddGrab(held, identity);
		// Grabs that ended without the scripts' word (ids no grab holds).
		for (PhysicsGrabID ended = 1000; ended < 1070; ended++)
		{
			system.AddGrab(ended, identity);
			CHECK(system.GetGrabCount() <= 64);
		}
		CHECK(system.GetGrabCount() < 70);
		CHECK(system.FindGrabRotation(held) != nullptr);
		CHECK(system.FindGrabRotation(1069) != nullptr); // The last one added is kept until the next cleanup
		CHECK(joints->IsGrabbing(held));
		scene.OnRuntimeStop();
	}

	TEST_CASE("Unloading the module lets go of the scripts' grabs")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		CreateGround(scene);
		CreateDynamicBox(scene, "Crate", glm::vec3(0.0f, 0.5f, 0.0f));
		Entity spare = CreateDynamicBox(scene, "Spare", glm::vec3(3.0f, 0.5f, 0.0f));
		Entity hand = scene.CreateEntity("Hand");
		AddScriptEntry(hand, "GrabDriver");
		scene.OnRuntimeStart();
		RunSteps(scene, 60);
		ScriptSystem& system = GetScriptSystem(scene);
		REQUIRE(system.GetGrabCount() == 1); // The crate, held 2 m up
		PhysicsSystem& physics = GetPhysics(scene);
		CHECK(physics.GetStats().Joints.Grabs == 1);
		engine->UnloadModule();
		RunSteps(scene, 1);
		CHECK(physics.GetStats().Joints.Grabs == 0);
		CHECK(system.GetGrabCount() == 0);
		// The crate let go falls back to the ground, the spare stays there.
		RunSteps(scene, 120);
		CHECK(GetWorldPosition(scene, scene.FindEntityByName("Crate")).y < 0.6f);
		CHECK(GetWorldPosition(scene, spare).y < 0.6f);
		scene.OnRuntimeStop();
	}

	TEST_CASE("Joint and grab functions refuse what they cannot do, and modules of older engines go without them")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		DoorScene door = CreateDoorScene(scene);
		Entity tester = scene.CreateEntity("Tester");
		AddScriptEntry(tester, "JointMisuse");
		const uint64_t logStart = Log::GetBuffer().GetLatestSequence();
		scene.OnRuntimeStart();
		// A grab made outside the scripts, as the editor's drag makes them: the scripts may neither move nor release it.
		IJointControl* joints = scene.GetService<IJointControl>();
		REQUIRE(joints != nullptr);
		const PhysicsGrabID foreign = joints->Grab(door.Door, GetWorldPosition(scene, door.Door), 0.0f, false);
		REQUIRE(foreign != 0);
		ScriptSystem& system = GetScriptSystem(scene);
		REQUIRE(system.SetFieldValue(tester, "JointMisuse", "ForeignGrab", PropertyValue(static_cast<int32_t>(foreign))));
		RunFrames(scene, 2);

		CHECK(GetField<bool>(system, tester, "JointMisuse", "Done"));
		CheckScriptChecks(system, tester, "JointMisuse", 93);
		CHECK(CountLogMessages(logStart, "'Tester' is no physics joint") > 0);
		CHECK(CountLogMessages(logStart, "the maximum force must be finite and at least 0") > 0);
		CHECK(CountLogMessages(logStart, "JointGetState (called by script 'JointMisuse' on entity 'Tester'): the output pointer is null") > 0);
		// Grabbing what cannot move (the static ground, an entity without a body) is an answer, not misuse: nothing is logged.
		CHECK(CountLogMessages(logStart, "'Ground'") == 0);
		CHECK(CountLogMessages(logStart, "dynamic body") == 0);
		// The script's grab ended with its release; the test's still holds the door.
		CHECK(GetPhysics(scene).GetStats().Joints.Grabs == 1);
		CHECK(joints->IsGrabbing(foreign));
		CHECK(joints->ReleaseGrab(foreign));
		CHECK(joints->GetJointState(door.Hinge)->State == PhysicsJointState::Active);
		CHECK_FALSE(engine->IsFaulted());
		scene.OnRuntimeStop();
	}

	TEST_CASE("OnJointBreak is read only from class descriptors large enough to hold it")
	{
		// "First" has the descriptor size of an SDK that predates OnJointBreak.
		ScopedEnvironmentVariable scopedCase("STRATA_TEST_MALFORMED_CASE", "OlderJointBreakClass");
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_MALFORMED));
		const ScriptClassInfo* first = engine->FindClass("First");
		const ScriptClassInfo* second = engine->FindClass("Second");
		REQUIRE(first);
		REQUIRE(second);
		CHECK_FALSE(first->Implements(ScriptCallback::OnJointBreak));
		CHECK(second->Implements(ScriptCallback::OnJointBreak));
		CHECK_FALSE(engine->IsFaulted());
	}
}
