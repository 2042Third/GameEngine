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
		CheckScriptChecks(system, door.Hinge, "JointDriver", 25);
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

	TEST_CASE("Threshold breaks reach the scripts with the force held; an entity deactivated meanwhile hears nothing, and scripts may destroy theirs")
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
		CHECK(log.find("Weight Weld.JointBreakRecorder.JointBreak;Weight.JointBreakRecorder.JointBreak;") != std::string::npos);

		// The pin's script deactivated the pinned body before its turn.
		CHECK(GetField<int32_t>(system, pin, "JointBreakRecorder", "Breaks") == 1);
		CHECK(GetField<int32_t>(system, pinned, "JointBreakRecorder", "Breaks") == 0);
		CHECK(log.find("Pinned.JointBreakRecorder") == std::string::npos);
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
		CheckScriptChecks(system, hand, "GrabDriver", 13);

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
		RunFrames(scene, 2);

		const ScriptSystem& system = GetScriptSystem(scene);
		CHECK(GetField<bool>(system, tester, "JointMisuse", "Done"));
		CheckScriptChecks(system, tester, "JointMisuse", 15);
		CHECK(CountLogMessages(logStart, "'Tester' is no physics joint") > 0);
		CHECK(CountLogMessages(logStart, "'Ground' owns no dynamic body in the physics simulation") > 0);
		CHECK(CountLogMessages(logStart, "the maximum force must be finite and at least 0") > 0);
		CHECK(CountLogMessages(logStart, "JointGetState (called by script 'JointMisuse' on entity 'Tester'): the output pointer is null") > 0);
		// The script's grab ended with its release; nothing else holds the door.
		CHECK(GetPhysics(scene).GetStats().Joints.Grabs == 0);
		CHECK(scene.GetService<IJointControl>()->GetJointState(door.Hinge)->State == PhysicsJointState::Active);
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
