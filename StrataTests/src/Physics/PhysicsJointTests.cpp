#include <doctest/doctest.h>

#include "Physics/PhysicsTestUtils.h"
#include "Strata/Core/Log.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Physics/PhysicsJointComponents.h"
#include "Strata/Scene/Prefab.h"
#include "Strata/Scene/SceneSerializer.h"
#include "Strata/Scene/SceneServices.h"
#include "TestHelpers.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr float c_Millimeter = 0.001f;

	// A joint entity of type T named `name` at `position` (world space when `parent` is invalid, else in the parent's space).
	template<typename T>
	Entity CreateJoint(Scene& scene, const std::string& name, const glm::vec3& position, Entity parent = {})
	{
		Entity joint = scene.CreateEntity(name);
		if (parent)
			scene.SetParent(joint, parent);
		joint.GetTransform().Translation = position;
		joint.MarkModified<TransformComponent>();
		joint.AddComponent<T>();
		return joint;
	}

	IJointControl& GetJoints(Scene& scene)
	{
		IJointControl* joints = scene.GetService<IJointControl>();
		REQUIRE(joints != nullptr);
		return *joints;
	}

	PhysicsJointReading ReadJoint(Scene& scene, Entity joint)
	{
		const std::optional<PhysicsJointReading> reading = GetJoints(scene).GetJointState(joint);
		REQUIRE(reading.has_value());
		return *reading;
	}

	// How far the joint's two frames are apart: where it holds, they coincide.
	float GetAnchorGap(Scene& scene, Entity joint)
	{
		const std::optional<PhysicsJointFrames> frames = GetJoints(scene).GetJointFrames(joint);
		REQUIRE(frames.has_value());
		return glm::distance(frames->PositionA, frames->PositionB);
	}

	// A door (1 x 2 m) hanging on a vertical hinge to the world at its left edge: the joint entity is its child.
	struct Door
	{
		Entity Body;
		Entity Hinge;
	};

	Door CreateDoor(Scene& scene)
	{
		Door door;
		door.Body = CreateDynamicBox(scene, "Door", glm::vec3(0.5f, 1.0f, 0.0f), glm::vec3(0.5f, 1.0f, 0.05f));
		door.Hinge = CreateJoint<HingeJointComponent>(scene, "Door Hinge", glm::vec3(-0.5f, 0.0f, 0.0f), door.Body);
		return door;
	}

	size_t CountMessages(const LogCapture& capture, const std::string& text)
	{
		const std::vector<LogEntry> entries = capture.GetEntries();
		return static_cast<size_t>(std::count_if(entries.begin(), entries.end(), [&](const LogEntry& entry) { return entry.Message.find(text) != std::string::npos; }));
	}

	// Collects the break events of a scene's physics.
	struct BreakRecorder
	{
		explicit BreakRecorder(Scene& scene)
			: Events(CreateRef<std::vector<JointBreakEvent>>())
		{
			Ref<std::vector<JointBreakEvent>> events = Events;
			ID = GetJoints(scene).AddJointBreakListener([events](const JointBreakEvent& event) { events->push_back(event); });
		}

		Ref<std::vector<JointBreakEvent>> Events;
		JointBreakListenerID ID = c_InvalidJointBreakListener;
	};

}

TEST_SUITE("Physics.Joints")
{

	TEST_CASE("A hinge holds its anchor within a millimeter while the door swings, and physics offers IJointControl")
	{
		Scene scene("Hinge");
		Door door = CreateDoor(scene);
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		CHECK(scene.GetService<IJointControl>() == static_cast<IJointControl*>(&GetPhysics(scene)));

		PhysicsJointReading reading = ReadJoint(scene, door.Hinge);
		CHECK(reading.Type == PhysicsJointType::Hinge);
		CHECK(reading.State == PhysicsJointState::Active);
		CHECK(!reading.BodyA.IsValid()); // The world
		CHECK(reading.BodyB == door.Body); // The parent body

		REQUIRE(GetPhysics(scene).SetAngularVelocity(door.Body, glm::vec3(0.0f, 2.0f, 0.0f)));
		float largestGap = 0.0f;
		for (int step = 0; step < 120; step++)
		{
			StepScene(scene, 1);
			largestGap = std::max(largestGap, GetAnchorGap(scene, door.Hinge));
		}
		CHECK(largestGap < c_Millimeter);
		reading = ReadJoint(scene, door.Hinge);
		CHECK(std::abs(reading.Value) > 10.0f); // It swung (degrees)
		// The door turned about the vertical hinge only: its hinge edge stayed where it was.
		const glm::vec3 edge = glm::vec3(scene.GetWorldTransform(door.Hinge)[3]);
		CHECK(glm::distance(edge, glm::vec3(0.0f, 1.0f, 0.0f)) < 0.002f);
	}

	TEST_CASE("Hinge limits hold against a motor, and a motor reaches its speed")
	{
		Scene scene("Limits");
		Door limited = CreateDoor(scene);
		HingeJointComponent& hinge = limited.Hinge.GetComponent<HingeJointComponent>();
		hinge.UseLimits = true;
		hinge.LowerAngle = -30.0f;
		hinge.UpperAngle = 30.0f;
		hinge.UseMotor = true;
		hinge.MotorSpeed = 180.0f;
		hinge.MaxMotorTorque = 50.0f;

		Entity wheel = CreateDynamicSphere(scene, "Wheel", glm::vec3(5.0f, 1.0f, 0.0f), 0.3f);
		Entity axle = CreateJoint<HingeJointComponent>(scene, "Axle", glm::vec3(0.0f), wheel);
		HingeJointComponent& motor = axle.GetComponent<HingeJointComponent>();
		motor.UseMotor = true;
		motor.MotorSpeed = 90.0f;
		motor.MaxMotorTorque = 100.0f;

		scene.OnRuntimeStart();
		float largestAngle = 0.0f;
		for (int step = 0; step < 120; step++)
		{
			StepScene(scene, 1);
			largestAngle = std::max(largestAngle, ReadJoint(scene, limited.Hinge).Value);
		}
		CHECK(largestAngle > 29.0f);
		CHECK(largestAngle < 30.5f);
		CHECK(ReadJoint(scene, axle).Speed == doctest::Approx(90.0f).epsilon(0.01));
	}

	TEST_CASE("A rope never gets longer than its length, and a rod keeps it")
	{
		Scene scene("Rope");
		Entity ropeBob = CreateDynamicSphere(scene, "Rope Bob", glm::vec3(0.0f, 4.0f, 0.0f), 0.1f);
		Entity rope = CreateJoint<DistanceJointComponent>(scene, "Rope", glm::vec3(1.0f, 5.0f, 0.0f));
		DistanceJointComponent& ropeJoint = rope.GetComponent<DistanceJointComponent>();
		ropeJoint.BodyB = ropeBob.GetUUID();
		ropeJoint.Mode = DistanceJointMode::Rope;
		ropeJoint.Length = 2.0f;

		Entity rodBob = CreateDynamicSphere(scene, "Rod Bob", glm::vec3(10.0f, 4.0f, 0.0f), 0.1f);
		Entity rod = CreateJoint<DistanceJointComponent>(scene, "Rod", glm::vec3(11.0f, 5.0f, 0.0f));
		rod.GetComponent<DistanceJointComponent>().BodyB = rodBob.GetUUID(); // Length 0: as placed (sqrt 2)

		scene.OnRuntimeStart();
		float longestRope = 0.0f;
		float shortestRope = 100.0f;
		float rodError = 0.0f;
		for (int step = 0; step < 180; step++)
		{
			StepScene(scene, 1);
			const float ropeLength = glm::distance(GetWorldPosition(scene, ropeBob), glm::vec3(1.0f, 5.0f, 0.0f));
			longestRope = std::max(longestRope, ropeLength);
			shortestRope = std::min(shortestRope, ropeLength);
			CHECK(ReadJoint(scene, rope).Value == doctest::Approx(ropeLength).epsilon(0.001));
			rodError = std::max(rodError, std::abs(glm::distance(GetWorldPosition(scene, rodBob), glm::vec3(11.0f, 5.0f, 0.0f)) - std::sqrt(2.0f)));
		}
		CHECK(shortestRope < 1.5f);  // It started slack
		CHECK(longestRope > 1.99f);  // and went taut
		CHECK(longestRope < 2.0f + c_Millimeter);
		CHECK(rodError < c_Millimeter);
	}

	TEST_CASE("A slider spring returns to its target, and a wheel's suspension settles at m g / k")
	{
		Scene scene("Springs");
		// A horizontal slider (local Y turned onto world X) with a spring to 0.
		Entity carriage = CreateDynamicBox(scene, "Carriage", glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(0.2f));
		Entity rail = CreateJoint<SliderJointComponent>(scene, "Rail", glm::vec3(0.0f), carriage);
		rail.GetTransform().Rotation = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f));
		rail.MarkModified<TransformComponent>();
		SliderJointComponent& slider = rail.GetComponent<SliderJointComponent>();
		slider.UseSpring = true;
		slider.SpringStiffness = 2.0f;
		slider.SpringDamping = 1.0f;

		// A wheel hanging on its suspension from the world.
		Entity wheel = CreateDynamicSphere(scene, "Wheel", glm::vec3(5.0f, 2.0f, 0.0f), 0.3f);
		wheel.GetComponent<RigidBodyComponent>().Mass = 20.0f;
		Entity mount = CreateJoint<WheelJointComponent>(scene, "Mount", glm::vec3(0.0f), wheel);
		WheelJointComponent& suspension = mount.GetComponent<WheelJointComponent>();
		suspension.SuspensionStiffness = 2.0f;
		suspension.SuspensionDamping = 1.0f;

		scene.OnRuntimeStart();
		StepScene(scene, 1);
		REQUIRE(GetPhysics(scene).SetLinearVelocity(carriage, glm::vec3(2.0f, 0.0f, 0.0f)));
		StepScene(scene, 10);
		CHECK(std::abs(ReadJoint(scene, rail).Value) > 0.03f); // Pushed away from its target
		StepScene(scene, 240);
		CHECK(std::abs(ReadJoint(scene, rail).Value) < 0.005f);
		CHECK(GetWorldPosition(scene, carriage).y == doctest::Approx(2.0f).epsilon(0.001)); // The rail holds it up

		// Static deflection m g / k with k = m (2 pi f)^2.
		const float omega = 2.0f * glm::pi<float>() * 2.0f;
		const float expected = 9.81f / (omega * omega);
		const float sag = 2.0f - GetWorldPosition(scene, wheel).y;
		CHECK(sag == doctest::Approx(expected).epsilon(0.05));
	}

	TEST_CASE("Rebuilt bodies make their joints again with the stored frames, and only moving the joint entity re-anchors")
	{
		Scene scene("Rebuild");
		// A rod pendulum: its joint entity, a child of the bob, sits at the pivot 1 m above it, so the bob's swing and spin
		// carry the entity away from the pivot.
		const glm::vec3 pivot(0.0f, 5.0f, 0.0f);
		Entity bob = CreateDynamicSphere(scene, "Bob", pivot - glm::vec3(0.0f, 1.0f, 0.0f), 0.2f);
		Entity rod = CreateJoint<DistanceJointComponent>(scene, "Rod", glm::vec3(0.0f, 1.0f, 0.0f), bob);
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		REQUIRE(GetPhysics(scene).SetLinearVelocity(bob, glm::vec3(3.0f, 0.0f, 0.0f)));
		REQUIRE(GetPhysics(scene).SetAngularVelocity(bob, glm::vec3(0.0f, 0.0f, 4.0f)));
		StepScene(scene, 20);
		std::optional<PhysicsJointFrames> frames = GetJoints(scene).GetJointFrames(rod);
		REQUIRE(frames.has_value());
		CHECK(glm::distance(frames->PositionA, pivot) < c_Millimeter);
		CHECK(glm::distance(GetWorldPosition(scene, rod), pivot) > 0.3f); // Carried away: no move of the joint
		CHECK(glm::distance(GetWorldPosition(scene, bob), pivot) == doctest::Approx(1.0f).epsilon(0.001));

		// A collider edit rebuilds the bob: the joint is made again where it was.
		const uint64_t creations = GetPhysics(scene).GetStats().Joints.Creations;
		bob.GetComponent<SphereColliderComponent>().Radius = 0.25f;
		bob.MarkModified<SphereColliderComponent>();
		StepScene(scene, 30);
		CHECK(GetPhysics(scene).GetStats().Joints.Creations == creations + 1);
		CHECK(ReadJoint(scene, rod).State == PhysicsJointState::Active);
		frames = GetJoints(scene).GetJointFrames(rod);
		REQUIRE(frames.has_value());
		CHECK(glm::distance(frames->PositionA, pivot) < c_Millimeter);
		CHECK(glm::distance(GetWorldPosition(scene, bob), pivot) == doctest::Approx(1.0f).epsilon(0.001));

		// Teleporting the bob (its transform signaled) is no move of the joint either.
		bob.GetTransform().Translation = glm::vec3(0.5f, 4.0f, 0.0f);
		bob.MarkModified<TransformComponent>();
		StepScene(scene, 30);
		frames = GetJoints(scene).GetJointFrames(rod);
		REQUIRE(frames.has_value());
		CHECK(glm::distance(frames->PositionA, pivot) < c_Millimeter);

		// Moving the joint entity does re-anchor: the pivot follows it.
		rod.GetTransform().Translation = glm::vec3(0.0f, 0.5f, 0.0f);
		rod.MarkModified<TransformComponent>();
		const glm::vec3 newPivot = GetWorldPosition(scene, rod);
		StepScene(scene, 1);
		frames = GetJoints(scene).GetJointFrames(rod);
		REQUIRE(frames.has_value());
		CHECK(glm::distance(frames->PositionA, newPivot) < 0.01f);
		CHECK(glm::distance(newPivot, pivot) > 0.1f);
	}

	TEST_CASE("A rebuilt door keeps its hinge's angle: the frames are not taken again")
	{
		Scene scene("Rebuilt door");
		Door door = CreateDoor(scene);
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		REQUIRE(GetPhysics(scene).SetAngularVelocity(door.Body, glm::vec3(0.0f, 2.0f, 0.0f)));
		StepScene(scene, 60);
		const float angle = ReadJoint(scene, door.Hinge).Value;
		CHECK(std::abs(angle) > 20.0f);
		door.Body.GetComponent<BoxColliderComponent>().HalfExtents = glm::vec3(0.5f, 1.0f, 0.06f);
		door.Body.MarkModified<BoxColliderComponent>();
		StepScene(scene, 1);
		CHECK(ReadJoint(scene, door.Hinge).Value == doctest::Approx(angle).epsilon(0.1));
	}

	TEST_CASE("Body references: empty A is the world, empty B the nearest body above, collider children stand for their body")
	{
		Scene scene("References");
		Entity frame = CreateDynamicBox(scene, "Frame", glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(0.5f));
		Entity part = scene.CreateEntity("Frame Part");
		scene.SetParent(part, frame);
		part.GetTransform().Translation = glm::vec3(1.0f, 0.0f, 0.0f);
		part.MarkModified<TransformComponent>();
		part.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(0.25f);

		Entity load = CreateDynamicBox(scene, "Load", glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.3f));
		Entity holder = scene.CreateEntity("Holder");
		scene.SetParent(holder, load);
		Entity weld = CreateJoint<FixedJointComponent>(scene, "Weld", glm::vec3(0.0f, 1.0f, 0.0f), holder);
		weld.GetComponent<FixedJointComponent>().BodyA = part.GetUUID();

		scene.OnRuntimeStart();
		StepScene(scene, 1);
		const PhysicsJointReading reading = ReadJoint(scene, weld);
		CHECK(reading.State == PhysicsJointState::Active);
		CHECK(reading.BodyA == frame); // The collider child's body
		CHECK(reading.BodyB == load);  // The nearest body above the joint entity
		// Welded: the two fall together.
		StepScene(scene, 30);
		CHECK(glm::distance(GetWorldPosition(scene, frame) - GetWorldPosition(scene, load), glm::vec3(0.0f, 2.0f, 0.0f)) < 0.002f);
		CHECK(GetWorldPosition(scene, frame).y < 2.9f);
	}

	TEST_CASE("Deactivating a body keeps its joint; Enabled and the joint entity's activity remove and make it again")
	{
		Scene scene("Activity");
		Entity bob = CreateDynamicSphere(scene, "Bob", glm::vec3(0.0f, 4.0f, 0.0f), 0.2f);
		Entity rope = CreateJoint<DistanceJointComponent>(scene, "Rope", glm::vec3(0.0f, 5.0f, 0.0f));
		rope.GetComponent<DistanceJointComponent>().BodyB = bob.GetUUID();
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		IJointControl& joints = GetJoints(scene);
		const uint64_t creations = GetPhysics(scene).GetStats().Joints.Creations;
		CHECK(creations == 1);

		bob.SetActive(false);
		StepScene(scene, 5);
		bob.SetActive(true);
		StepScene(scene, 60);
		CHECK(joints.GetJointState(rope)->State == PhysicsJointState::Active);
		CHECK(GetWorldPosition(scene, bob).y == doctest::Approx(4.0f).epsilon(0.001));

		rope.GetComponent<DistanceJointComponent>().Enabled = false;
		rope.MarkModified<DistanceJointComponent>();
		StepScene(scene, 1);
		CHECK(joints.GetJointState(rope)->State == PhysicsJointState::Disabled);
		CHECK(!joints.GetJointFrames(rope).has_value());
		StepScene(scene, 30);
		CHECK(GetWorldPosition(scene, bob).y < 3.5f); // It fell

		rope.GetComponent<DistanceJointComponent>().Enabled = true;
		rope.MarkModified<DistanceJointComponent>();
		StepScene(scene, 1);
		CHECK(joints.GetJointState(rope)->State == PhysicsJointState::Active);

		rope.SetActive(false);
		StepScene(scene, 1);
		CHECK(joints.GetJointState(rope)->State == PhysicsJointState::Disabled);
		rope.SetActive(true);
		StepScene(scene, 1);
		CHECK(joints.GetJointState(rope)->State == PhysicsJointState::Active);
		const PhysicsJointStats stats = GetPhysics(scene).GetStats().Joints;
		CHECK(stats.Joints == 1);
		CHECK(stats.Active == 1);
	}

	TEST_CASE("Component edits apply in place; a change of bodies or CollideConnected makes the joint again")
	{
		Scene scene("Edits");
		Door door = CreateDoor(scene);
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		const PhysicsJointStats before = GetPhysics(scene).GetStats().Joints;

		for (int frame = 0; frame < 10; frame++)
		{
			HingeJointComponent& hinge = door.Hinge.GetComponent<HingeJointComponent>();
			hinge.UseMotor = true;
			hinge.MotorSpeed = 10.0f * static_cast<float>(frame + 1);
			door.Hinge.MarkModified<HingeJointComponent>();
			StepScene(scene, 1);
		}
		PhysicsJointStats after = GetPhysics(scene).GetStats().Joints;
		CHECK(after.Creations == before.Creations);
		CHECK(after.InPlaceEdits == before.InPlaceEdits + 10);
		StepScene(scene, 30);
		CHECK(ReadJoint(scene, door.Hinge).Speed == doctest::Approx(100.0f).epsilon(0.02));

		// Marking it modified without a change applies nothing.
		door.Hinge.MarkModified<HingeJointComponent>();
		StepScene(scene, 1);
		CHECK(GetPhysics(scene).GetStats().Joints.InPlaceEdits == after.InPlaceEdits);

		door.Hinge.GetComponent<HingeJointComponent>().CollideConnected = true;
		door.Hinge.MarkModified<HingeJointComponent>();
		StepScene(scene, 1);
		after = GetPhysics(scene).GetStats().Joints;
		CHECK(after.Creations == before.Creations + 1);
		CHECK(ReadJoint(scene, door.Hinge).State == PhysicsJointState::Active);

		// Removing the component removes the joint.
		door.Hinge.RemoveComponent<HingeJointComponent>();
		StepScene(scene, 1);
		CHECK(!GetJoints(scene).GetJointState(door.Hinge).has_value());
		CHECK(GetPhysics(scene).GetStats().Joints.Joints == 0);
	}

	TEST_CASE("Invalid joints stay Pending and report their problem once")
	{
		Scene scene("Invalid");
		Entity wall = CreateStaticBox(scene, "Wall", glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f));
		Entity post = CreateStaticBox(scene, "Post", glm::vec3(3.0f, 1.0f, 0.0f), glm::vec3(0.2f));
		Entity box = CreateDynamicBox(scene, "Box", glm::vec3(6.0f, 1.0f, 0.0f));
		Entity empty = scene.CreateEntity("Empty");

		Entity orphan = CreateJoint<HingeJointComponent>(scene, "Orphan", glm::vec3(10.0f, 0.0f, 0.0f)); // No body B anywhere
		Entity loop = CreateJoint<HingeJointComponent>(scene, "Loop", glm::vec3(0.0f), box);
		loop.GetComponent<HingeJointComponent>().BodyA = box.GetUUID();
		Entity rigid = CreateJoint<FixedJointComponent>(scene, "Rigid", glm::vec3(0.0f), wall);
		rigid.GetComponent<FixedJointComponent>().BodyA = post.GetUUID();
		Entity nobody = CreateJoint<BallJointComponent>(scene, "Nobody", glm::vec3(0.0f), box);
		nobody.GetComponent<BallJointComponent>().BodyA = empty.GetUUID();
		Entity missing = CreateJoint<SliderJointComponent>(scene, "Missing", glm::vec3(0.0f), box);
		missing.GetComponent<SliderJointComponent>().BodyA = UUID(12345);
		Entity reversed = CreateJoint<HingeJointComponent>(scene, "Reversed", glm::vec3(0.0f), box);
		HingeJointComponent& reversedHinge = reversed.GetComponent<HingeJointComponent>();
		reversedHinge.UseLimits = true;
		reversedHinge.LowerAngle = 20.0f;
		reversedHinge.UpperAngle = -20.0f;

		LogCapture capture;
		scene.OnRuntimeStart();
		StepScene(scene, 10);
		// Edits that keep the problem do not report it again.
		loop.GetComponent<HingeJointComponent>().MotorSpeed = 5.0f;
		loop.MarkModified<HingeJointComponent>();
		StepScene(scene, 10);

		IJointControl& joints = GetJoints(scene);
		for (const Entity joint : { orphan, loop, rigid, nobody, missing })
		{
			CAPTURE(joint.GetName());
			CHECK(joints.GetJointState(joint)->State == PhysicsJointState::Pending);
			CHECK(CountMessages(capture, "joint '" + joint.GetName() + "'") == 1);
		}
		CHECK(CountMessages(capture, "joint 'Orphan' has no Body B") == 1);
		CHECK(CountMessages(capture, "joint 'Loop' connects a body to itself") == 1);
		CHECK(CountMessages(capture, "joint 'Rigid' connects no dynamic body") == 1);
		CHECK(CountMessages(capture, "joint 'Nobody' names a Body A without a rigid body") == 1);
		CHECK(CountMessages(capture, "joint 'Missing' names a Body A that does not exist") == 1);
		// Reversed limits are swapped: the joint is simulated.
		CHECK(joints.GetJointState(reversed)->State == PhysicsJointState::Active);
		CHECK(CountMessages(capture, "joint 'Reversed' has a lower limit above its upper limit") == 1);
		const PhysicsJointStats stats = GetPhysics(scene).GetStats().Joints;
		CHECK(stats.Pending == 5);
		CHECK(stats.Active == 1);

		// Fixing a joint makes it: the loop gets the world as body A.
		loop.GetComponent<HingeJointComponent>().BodyA = UUID::Null();
		loop.MarkModified<HingeJointComponent>();
		StepScene(scene, 1);
		CHECK(joints.GetJointState(loop)->State == PhysicsJointState::Active);
	}

	TEST_CASE("Joint components round-trip through scene documents and remap their bodies in prefab instances")
	{
		Ref<Scene> scene = CreateRef<Scene>("Documents");
		Entity frame = CreateDynamicBox(*scene, "Frame", glm::vec3(0.0f, 2.0f, 0.0f));
		Entity arm = CreateDynamicBox(*scene, "Arm", glm::vec3(1.0f, 2.0f, 0.0f));
		scene->SetParent(arm, frame);
		Entity hinge = CreateJoint<HingeJointComponent>(*scene, "Hinge", glm::vec3(-0.5f, 0.0f, 0.0f), arm);
		HingeJointComponent& hingeJoint = hinge.GetComponent<HingeJointComponent>();
		hingeJoint.BodyA = frame.GetUUID();
		hingeJoint.UseLimits = true;
		hingeJoint.LowerAngle = -12.5f;
		hingeJoint.Breakable = true;
		hingeJoint.BreakTorque = 321.0f;
		Entity distance = CreateJoint<DistanceJointComponent>(*scene, "Distance", glm::vec3(0.0f), frame);
		DistanceJointComponent& distanceJoint = distance.GetComponent<DistanceJointComponent>();
		distanceJoint.Mode = DistanceJointMode::Spring;
		distanceJoint.AnchorB = glm::vec3(0.1f, 0.2f, 0.3f);
		distanceJoint.BodyB = arm.GetUUID();
		Entity motor = CreateJoint<MotorJointComponent>(*scene, "Motor", glm::vec3(0.0f), frame);
		motor.GetComponent<MotorJointComponent>().AngularVelocity = glm::vec3(0.0f, 45.0f, 0.0f);
		CreateJoint<FixedJointComponent>(*scene, "Fixed", glm::vec3(0.0f), frame).GetComponent<FixedJointComponent>().LinearStiffness = 3.0f;
		CreateJoint<SliderJointComponent>(*scene, "Slider", glm::vec3(0.0f), frame).GetComponent<SliderJointComponent>().Friction = 2.0f;
		CreateJoint<BallJointComponent>(*scene, "Ball", glm::vec3(0.0f), frame).GetComponent<BallJointComponent>().ConeAngle = 30.0f;
		CreateJoint<WheelJointComponent>(*scene, "Wheel", glm::vec3(0.0f), frame).GetComponent<WheelJointComponent>().UseSteering = true;

		const nlohmann::json document = SceneSerializer::Serialize(*scene);
		Scene loaded;
		std::string error;
		REQUIRE_MESSAGE(SceneSerializer::Deserialize(loaded, document, &error), error);
		CHECK(SceneSerializer::Serialize(loaded) == document);
		const Entity loadedHinge = loaded.GetEntityByUUID(hinge.GetUUID());
		REQUIRE(loadedHinge.HasComponent<HingeJointComponent>());
		CHECK(loadedHinge.GetComponent<HingeJointComponent>().BodyA == frame.GetUUID());
		CHECK(loadedHinge.GetComponent<HingeJointComponent>().BreakTorque == 321.0f);
		CHECK(loaded.GetEntityByUUID(distance.GetUUID()).GetComponent<DistanceJointComponent>().Mode == DistanceJointMode::Spring);

		// A prefab instance's joints name the instance's bodies.
		const Ref<Prefab> prefab = Prefab::CreateFromEntities(*scene, { frame });
		REQUIRE(prefab);
		Scene target("Target");
		const std::vector<Entity> roots = prefab->Instantiate(target, Entity(), &error);
		REQUIRE_MESSAGE(roots.size() == 1, error);
		Entity instanceArm;
		Entity instanceHinge;
		Entity instanceDistance;
		for (const Entity entity : target.GetEntitiesInHierarchyOrder())
		{
			if (entity.GetName() == "Arm")
				instanceArm = entity;
			else if (entity.GetName() == "Hinge")
				instanceHinge = entity;
			else if (entity.GetName() == "Distance")
				instanceDistance = entity;
		}
		REQUIRE(instanceArm);
		REQUIRE(instanceHinge);
		REQUIRE(instanceDistance);
		CHECK(instanceHinge.GetComponent<HingeJointComponent>().BodyA == roots[0].GetUUID());
		CHECK(instanceDistance.GetComponent<DistanceJointComponent>().BodyB == instanceArm.GetUUID());
		CHECK(instanceArm.GetUUID() != arm.GetUUID());
	}

}

TEST_SUITE("Physics.Joints.Breaking")
{

	TEST_CASE("Breakable joints break once, in joint order, with one event each carrying the force; Repair makes them again")
	{
		Scene scene("Breaking");
		// Two heavy boxes, each held to the world by a weld that cannot hold its weight, and one held by a weld that is not
		// breakable.
		std::vector<Entity> welds;
		std::vector<Entity> boxes;
		for (int index = 0; index < 3; index++)
		{
			Entity box = CreateDynamicBox(scene, "Heavy " + std::to_string(index), glm::vec3(3.0f * static_cast<float>(index), 2.0f, 0.0f));
			box.GetComponent<RigidBodyComponent>().Mass = 100.0f;
			Entity weld = CreateJoint<FixedJointComponent>(scene, "Weld " + std::to_string(index), glm::vec3(0.0f, 0.5f, 0.0f), box);
			FixedJointComponent& fixed = weld.GetComponent<FixedJointComponent>();
			fixed.Breakable = index < 2;
			fixed.BreakForce = 500.0f; // About half the box's weight (981 N)
			fixed.BreakTorque = 1.0e6f;
			boxes.push_back(box);
			welds.push_back(weld);
		}
		scene.OnRuntimeStart();
		BreakRecorder recorder(scene);
		StepScene(scene, 10);

		REQUIRE(recorder.Events->size() == 2);
		for (size_t index = 0; index < 2; index++)
		{
			const JointBreakEvent& event = (*recorder.Events)[index];
			CHECK(event.Joint == welds[index]); // In joint order
			CHECK(event.JointID == welds[index].GetUUID());
			CHECK(!event.BodyA.IsValid()); // The world
			CHECK(!event.BodyAID.IsValid());
			CHECK(event.BodyB == boxes[index]);
			CHECK(event.BodyBID == boxes[index].GetUUID());
			CHECK(glm::length(event.Force) >= 500.0f);
			CHECK(ReadJoint(scene, welds[index]).State == PhysicsJointState::Broken);
		}
		CHECK(ReadJoint(scene, welds[2]).State == PhysicsJointState::Active);
		StepScene(scene, 30);
		CHECK(recorder.Events->size() == 2); // Once
		CHECK(GetWorldPosition(scene, boxes[0]).y < 1.5f);
		CHECK(GetWorldPosition(scene, boxes[2]).y == doctest::Approx(2.0f).epsilon(0.01));
		CHECK(GetPhysics(scene).GetStats().Joints.Broken == 2);

		// Repair makes it again at the joint entity's pose now; under the same load it breaks again, with a new event.
		IJointControl& joints = GetJoints(scene);
		CHECK(!joints.RepairJoint(welds[2])); // Not broken
		REQUIRE(joints.RepairJoint(welds[0]));
		CHECK(ReadJoint(scene, welds[0]).State == PhysicsJointState::Active);
		StepScene(scene, 5);
		CHECK(recorder.Events->size() == 3);

		// BreakJoint breaks an active joint, even one that is not breakable, with an event.
		REQUIRE(joints.BreakJoint(welds[2]));
		CHECK(!joints.BreakJoint(welds[2]));
		StepScene(scene, 1);
		REQUIRE(recorder.Events->size() == 4);
		CHECK(recorder.Events->back().Joint == welds[2]);

		// An edit of a broken joint's component makes it again.
		welds[1].GetComponent<FixedJointComponent>().Breakable = false;
		welds[1].MarkModified<FixedJointComponent>();
		StepScene(scene, 1);
		CHECK(ReadJoint(scene, welds[1]).State == PhysicsJointState::Active);
		CHECK(GetJoints(scene).RemoveJointBreakListener(recorder.ID));
		CHECK(!GetJoints(scene).RemoveJointBreakListener(recorder.ID));
	}

	TEST_CASE("A listener may destroy the joint and its bodies while the event is dispatched")
	{
		Scene scene("Destroying");
		Entity box = CreateDynamicBox(scene, "Box", glm::vec3(0.0f, 2.0f, 0.0f));
		box.GetComponent<RigidBodyComponent>().Mass = 50.0f;
		Entity weld = CreateJoint<FixedJointComponent>(scene, "Weld", glm::vec3(0.0f));
		FixedJointComponent& fixed = weld.GetComponent<FixedJointComponent>();
		fixed.BodyB = box.GetUUID();
		fixed.Breakable = true;
		fixed.BreakForce = 10.0f;
		const UUID boxID = box.GetUUID();
		scene.OnRuntimeStart();
		uint32_t calls = 0;
		GetJoints(scene).AddJointBreakListener([&](const JointBreakEvent& event)
		{
			calls++;
			scene.DestroyEntity(event.Joint);
			scene.DestroyEntity(event.BodyB);
		});
		StepScene(scene, 5);
		CHECK(calls == 1);
		CHECK(!scene.GetEntityByUUID(boxID).IsValid());
		CHECK(GetPhysics(scene).GetStats().Joints.Joints == 0);
	}

}

TEST_SUITE("Physics.Joints.Determinism")
{

	TEST_CASE("Jointed bodies simulate bit for bit alike on 1 and 7 worker threads")
	{
		struct Run
		{
			std::vector<glm::mat4> Poses;
			uint64_t Breaks = 0;
		};
		const auto run = []()
		{
			Scene scene("Chains");
			CreateGround(scene);
			for (int chain = 0; chain < 6; chain++)
			{
				Entity previous;
				for (int link = 0; link < 8; link++)
				{
					const glm::vec3 position(static_cast<float>(chain) * 2.0f, 8.0f, static_cast<float>(link) * 0.5f);
					Entity body = CreateDynamicBox(scene, "Link", position, glm::vec3(0.1f, 0.1f, 0.2f));
					Entity joint;
					switch ((chain + link) % 3)
					{
						case 0: joint = CreateJoint<BallJointComponent>(scene, "Joint", glm::vec3(0.0f, 0.0f, -0.25f), body); break;
						case 1: joint = CreateJoint<HingeJointComponent>(scene, "Joint", glm::vec3(0.0f, 0.0f, -0.25f), body); break;
						case 2:
							joint = CreateJoint<FixedJointComponent>(scene, "Joint", glm::vec3(0.0f, 0.0f, -0.25f), body);
							joint.GetComponent<FixedJointComponent>().Breakable = true;
							joint.GetComponent<FixedJointComponent>().BreakTorque = 40.0f;
							break;
					}
					// Every joint but a chain's first (to the world) names the link before it.
					if (previous)
					{
						if (joint.HasComponent<BallJointComponent>())
							joint.GetComponent<BallJointComponent>().BodyA = previous.GetUUID();
						else if (joint.HasComponent<HingeJointComponent>())
							joint.GetComponent<HingeJointComponent>().BodyA = previous.GetUUID();
						else
							joint.GetComponent<FixedJointComponent>().BodyA = previous.GetUUID();
					}
					previous = body;
				}
			}
			scene.OnRuntimeStart();
			Run result;
			GetJoints(scene).AddJointBreakListener([&result](const JointBreakEvent&) { result.Breaks++; });
			StepScene(scene, 120);
			for (const Entity entity : scene.GetEntitiesInHierarchyOrder())
				result.Poses.push_back(scene.GetWorldTransform(entity));
			scene.OnRuntimeStop();
			return result;
		};

		Run single;
		{
			ScopedJobSystem jobs(1);
			single = run();
		}
		Run many;
		{
			ScopedJobSystem jobs(7);
			many = run();
		}
		REQUIRE(single.Poses.size() == many.Poses.size());
		CHECK(single.Breaks == many.Breaks);
		uint32_t different = 0;
		for (size_t index = 0; index < single.Poses.size(); index++)
			different += std::memcmp(&single.Poses[index], &many.Poses[index], sizeof(glm::mat4)) != 0 ? 1u : 0u;
		CHECK(different == 0);
	}

}

TEST_SUITE("Physics.Joints.Grab")
{

	TEST_CASE("A grabbed body follows its target within the grab's force and falls when released")
	{
		Scene scene("Grab");
		CreateGround(scene);
		Entity crate = CreateDynamicBox(scene, "Crate", glm::vec3(0.0f, 0.5f, 0.0f));
		crate.GetComponent<RigidBodyComponent>().Mass = 10.0f;
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		IJointControl& joints = GetJoints(scene);

		const PhysicsGrabID grab = joints.Grab(crate, glm::vec3(0.0f, 0.5f, 0.0f), 0.0f, false);
		REQUIRE(grab != 0);
		CHECK(joints.IsGrabbing(grab));
		CHECK(GetPhysics(scene).GetStats().Joints.Grabs == 1);
		const glm::vec3 target(1.0f, 2.0f, 0.5f);
		REQUIRE(joints.MoveGrab(grab, target, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
		StepScene(scene, 120);
		// A 7.5 Hz spring sags by g / omega^2 (4.4 mm) under the crate's weight.
		CHECK(glm::distance(GetWorldPosition(scene, crate), target) < 0.01f);
		const PhysicsStats stats = GetPhysics(scene).GetStats();
		CHECK(stats.ActiveBodyCount == 1); // The grab's own body is not counted

		REQUIRE(joints.ReleaseGrab(grab));
		CHECK(!joints.IsGrabbing(grab));
		CHECK(!joints.ReleaseGrab(grab));
		CHECK(!joints.MoveGrab(grab, target, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
		StepScene(scene, 60);
		CHECK(GetWorldPosition(scene, crate).y < 0.6f);

		// A grab too weak to lift the crate leaves it on the ground.
		const PhysicsGrabID weak = joints.Grab(crate, GetWorldPosition(scene, crate), 20.0f, false);
		REQUIRE(weak != 0);
		joints.MoveGrab(weak, GetWorldPosition(scene, crate) + glm::vec3(0.0f, 2.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
		StepScene(scene, 60);
		CHECK(GetWorldPosition(scene, crate).y < 0.6f);
		CHECK(joints.ReleaseGrab(weak));
	}

	TEST_CASE("A grab holds rotation when asked, refuses what it cannot hold, and lets go when its body goes")
	{
		Scene scene("Grab");
		Entity crate = CreateDynamicBox(scene, "Crate", glm::vec3(0.0f, 2.0f, 0.0f));
		Entity wall = CreateStaticBox(scene, "Wall", glm::vec3(5.0f, 1.0f, 0.0f), glm::vec3(1.0f));
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		IJointControl& joints = GetJoints(scene);
		CHECK(joints.Grab(wall, glm::vec3(5.0f, 1.0f, 0.0f), 0.0f, false) == 0); // Not dynamic
		CHECK(joints.Grab(crate, glm::vec3(NAN, 0.0f, 0.0f), 0.0f, false) == 0);
		CHECK(joints.Grab(crate, glm::vec3(0.0f), -1.0f, false) == 0);
		CHECK(joints.Grab(Entity(), glm::vec3(0.0f), 0.0f, false) == 0);

		const PhysicsGrabID grab = joints.Grab(crate, glm::vec3(0.0f, 2.0f, 0.0f), 0.0f, true);
		REQUIRE(grab != 0);
		const glm::quat turned = glm::angleAxis(0.7f, glm::vec3(0.0f, 1.0f, 0.0f));
		joints.MoveGrab(grab, glm::vec3(0.0f, 2.0f, 0.0f), turned);
		StepScene(scene, 120);
		CHECK(std::abs(glm::dot(GetWorldRotation(scene, crate), turned)) > 0.999f);

		// Deactivating the body lets go.
		crate.SetActive(false);
		StepScene(scene, 1);
		CHECK(!joints.IsGrabbing(grab));
		crate.SetActive(true);
		StepScene(scene, 1);

		// So does destroying it.
		const PhysicsGrabID second = joints.Grab(crate, GetWorldPosition(scene, crate), 0.0f, false);
		REQUIRE(second != 0);
		scene.DestroyEntity(crate);
		StepScene(scene, 1);
		CHECK(!joints.IsGrabbing(second));
		CHECK(GetPhysics(scene).GetStats().Joints.Grabs == 0);
	}

}
