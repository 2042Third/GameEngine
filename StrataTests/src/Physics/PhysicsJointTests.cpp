#include <doctest/doctest.h>

#include "Physics/PhysicsTestUtils.h"
#include "Strata/Core/Log.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Physics/PhysicsJointComponents.h"
#include "Strata/Reflection/ComponentRegistry.h"
#include "Strata/Scene/Prefab.h"
#include "Strata/Scene/SceneSerializer.h"
#include "Strata/Scene/SceneServices.h"
#include "TestHelpers.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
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

	// The angle in degrees between the joint's two frames' Y axes (a ball's cone is measured so).
	float GetFramesYAngle(Scene& scene, Entity joint)
	{
		const std::optional<PhysicsJointFrames> frames = GetJoints(scene).GetJointFrames(joint);
		REQUIRE(frames.has_value());
		const glm::vec3 a = frames->RotationA * glm::vec3(0.0f, 1.0f, 0.0f);
		const glm::vec3 b = frames->RotationB * glm::vec3(0.0f, 1.0f, 0.0f);
		return glm::degrees(std::acos(std::clamp(glm::dot(a, b), -1.0f, 1.0f)));
	}

	// Names Body A of whichever joint component the entity has.
	void SetBodyA(Entity joint, UUID body)
	{
		if (joint.HasComponent<FixedJointComponent>())
			joint.GetComponent<FixedJointComponent>().BodyA = body;
		if (joint.HasComponent<HingeJointComponent>())
			joint.GetComponent<HingeJointComponent>().BodyA = body;
		if (joint.HasComponent<SliderJointComponent>())
			joint.GetComponent<SliderJointComponent>().BodyA = body;
		if (joint.HasComponent<BallJointComponent>())
			joint.GetComponent<BallJointComponent>().BodyA = body;
		if (joint.HasComponent<DistanceJointComponent>())
			joint.GetComponent<DistanceJointComponent>().BodyA = body;
		if (joint.HasComponent<WheelJointComponent>())
			joint.GetComponent<WheelJointComponent>().BodyA = body;
		if (joint.HasComponent<MotorJointComponent>())
			joint.GetComponent<MotorJointComponent>().BodyA = body;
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

		// box3d keeps the joint of a body that leaves the simulation: nothing is made again.
		bob.SetActive(false);
		StepScene(scene, 5);
		CHECK(joints.GetJointState(rope)->State == PhysicsJointState::Active);
		bob.SetActive(true);
		StepScene(scene, 60);
		CHECK(joints.GetJointState(rope)->State == PhysicsJointState::Active);
		CHECK(GetPhysics(scene).GetStats().Joints.Creations == creations);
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
		const glm::vec3 fallenAnchor = GetWorldPosition(scene, welds[0]);
		CHECK(glm::distance(fallenAnchor, glm::vec3(0.0f, 2.5f, 0.0f)) > 0.5f); // It fell with its box
		REQUIRE(joints.RepairJoint(welds[0]));
		CHECK(ReadJoint(scene, welds[0]).State == PhysicsJointState::Active);
		CHECK(glm::distance(GetJoints(scene).GetJointFrames(welds[0])->PositionA, fallenAnchor) < c_Millimeter);
		StepScene(scene, 5);
		CHECK(recorder.Events->size() == 3);

		// BreakJoint breaks an active joint, even one that is not breakable, with an event.
		REQUIRE(joints.BreakJoint(welds[2]));
		CHECK(!joints.BreakJoint(welds[2]));
		StepScene(scene, 1);
		REQUIRE(recorder.Events->size() == 4);
		CHECK(recorder.Events->back().Joint == welds[2]);

		// An edit of a broken joint's component beyond its drive makes it again.
		welds[1].GetComponent<FixedJointComponent>().Breakable = false;
		welds[1].MarkModified<FixedJointComponent>();
		StepScene(scene, 1);
		CHECK(ReadJoint(scene, welds[1]).State == PhysicsJointState::Active);

		// So does reactivating a broken joint's entity.
		REQUIRE(ReadJoint(scene, welds[0]).State == PhysicsJointState::Broken);
		welds[0].SetActive(false);
		StepScene(scene, 1);
		welds[0].SetActive(true);
		CHECK(ReadJoint(scene, welds[0]).State == PhysicsJointState::Active);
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
			std::vector<uint32_t> Breaks; // The broken joints' entities, in dispatch order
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
					const glm::vec3 pivot(0.0f, 0.0f, -0.25f);
					Entity joint;
					switch ((chain + link) % 6)
					{
						case 0: joint = CreateJoint<BallJointComponent>(scene, "Joint", pivot, body); break;
						case 1: joint = CreateJoint<HingeJointComponent>(scene, "Joint", pivot, body); break;
						case 2:
							joint = CreateJoint<FixedJointComponent>(scene, "Joint", pivot, body);
							joint.GetComponent<FixedJointComponent>().Breakable = true;
							joint.GetComponent<FixedJointComponent>().BreakTorque = 40.0f;
							break;
						case 3:
							joint = CreateJoint<SliderJointComponent>(scene, "Joint", pivot, body);
							joint.GetComponent<SliderJointComponent>().UseSpring = true;
							joint.GetComponent<SliderJointComponent>().SpringStiffness = 3.0f;
							break;
						case 4:
							joint = CreateJoint<DistanceJointComponent>(scene, "Joint", pivot, body);
							joint.GetComponent<DistanceJointComponent>().Mode = DistanceJointMode::Rope;
							break;
						case 5:
							joint = CreateJoint<WheelJointComponent>(scene, "Joint", pivot, body);
							joint.GetComponent<WheelJointComponent>().UseMotor = true;
							joint.GetComponent<WheelJointComponent>().MotorSpeed = 360.0f;
							joint.GetComponent<WheelJointComponent>().MaxMotorTorque = 5.0f;
							break;
					}
					// Every joint but a chain's first (to the world) names the link before it.
					if (previous)
						SetBodyA(joint, previous.GetUUID());
					previous = body;
				}
			}
			scene.OnRuntimeStart();
			Run result;
			GetJoints(scene).AddJointBreakListener([&result](const JointBreakEvent& event)
			{
				result.Breaks.push_back(static_cast<uint32_t>(entt::to_integral(event.Joint.GetHandle())));
			});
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
		CHECK(!single.Breaks.empty()); // The breaking path is under the comparison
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

TEST_SUITE("Physics.Joints")
{

	TEST_CASE("A ball's cone holds about local Y, a cone wider than a quarter turn is held at 90 degrees, and its twist stays within its limits")
	{
		// Pendulums hanging 1 m below ball joints to the world (the joint entity is the bob's child at the pivot), under a
		// gravity pulling up and to the side: free, a bob would swing to 135 degrees from where it hangs and over.
		Scene scene("Cones");
		scene.GetSettings().Gravity = glm::vec3(1.0f, 1.0f, 0.0f) * (9.81f / std::sqrt(2.0f));
		const auto createPendulum = [&](const std::string& name, float x, bool useCone, float cone)
		{
			Entity bob = CreateDynamicSphere(scene, name, glm::vec3(x, 4.0f, 0.0f), 0.1f);
			Entity joint = CreateJoint<BallJointComponent>(scene, name + " Joint", glm::vec3(0.0f, 1.0f, 0.0f), bob);
			BallJointComponent& ball = joint.GetComponent<BallJointComponent>();
			ball.UseConeLimit = useCone;
			ball.ConeAngle = cone;
			return joint;
		};
		Entity narrow = createPendulum("Narrow", 0.0f, true, 30.0f);
		Entity wide = createPendulum("Wide", 3.0f, true, 120.0f);
		Entity unlimited = createPendulum("Free", 6.0f, false, 120.0f);

		LogCapture capture;
		scene.OnRuntimeStart();
		float wideLargest = 0.0f;
		float freeLargest = 0.0f;
		for (int step = 0; step < 180; step++)
		{
			StepScene(scene, 1);
			wideLargest = std::max(wideLargest, GetFramesYAngle(scene, wide));
			freeLargest = std::max(freeLargest, GetFramesYAngle(scene, unlimited));
		}
		// At rest against their limits.
		CHECK(GetFramesYAngle(scene, narrow) == doctest::Approx(30.0f).epsilon(0.05));
		CHECK(GetFramesYAngle(scene, wide) == doctest::Approx(90.0f).epsilon(0.03));
		CHECK(wideLargest < 100.0f);
		CHECK(freeLargest > 120.0f);
		CHECK(CountMessages(capture, "joint 'Wide Joint' has a cone angle above 90 degrees") == 1);
		CHECK(CountMessages(capture, "joint 'Free Joint'") == 0); // Its cone is not used

		// A bob spun about the joint's Y stays within its twist limits.
		Scene twistScene("Twist");
		Entity twistBob = CreateDynamicSphere(twistScene, "Twist", glm::vec3(0.0f, 4.0f, 0.0f), 0.1f);
		Entity twist = CreateJoint<BallJointComponent>(twistScene, "Twist Joint", glm::vec3(0.0f, 1.0f, 0.0f), twistBob);
		BallJointComponent& twistJoint = twist.GetComponent<BallJointComponent>();
		twistJoint.UseTwistLimit = true;
		twistJoint.LowerTwist = -20.0f;
		twistJoint.UpperTwist = 20.0f;
		twistScene.OnRuntimeStart();
		StepScene(twistScene, 1);
		REQUIRE(GetPhysics(twistScene).SetAngularVelocity(twistBob, glm::vec3(0.0f, 6.0f, 0.0f)));
		float twistLow = 0.0f;
		float twistHigh = 0.0f;
		for (int step = 0; step < 90; step++)
		{
			StepScene(twistScene, 1);
			twistLow = std::min(twistLow, ReadJoint(twistScene, twist).Value);
			twistHigh = std::max(twistHigh, ReadJoint(twistScene, twist).Value);
		}
		CHECK(twistHigh > 15.0f);
		CHECK(twistHigh < 22.0f);
		CHECK(twistLow > -22.0f);
	}

	TEST_CASE("A wheel's motor spins it about the joint's X axis, and its steering settles at its angle within its limits")
	{
		Scene scene("Wheels");
		scene.GetSettings().Gravity = glm::vec3(0.0f);
		const auto createWheel = [&](const std::string& name, float x)
		{
			Entity wheel = CreateDynamicSphere(scene, name, glm::vec3(x, 2.0f, 0.0f), 0.3f);
			Entity joint = CreateJoint<WheelJointComponent>(scene, name + " Mount", glm::vec3(0.0f), wheel);
			return std::pair<Entity, Entity>(wheel, joint);
		};
		auto [driven, drive] = createWheel("Driven", 0.0f);
		WheelJointComponent& motor = drive.GetComponent<WheelJointComponent>();
		motor.UseMotor = true;
		motor.MotorSpeed = 180.0f;
		motor.MaxMotorTorque = 100.0f;
		auto [steered, steer] = createWheel("Steered", 3.0f);
		WheelJointComponent& steering = steer.GetComponent<WheelJointComponent>();
		steering.UseSteering = true;
		steering.SteeringAngle = 30.0f;
		steering.MaxSteeringTorque = 100.0f;
		auto [limitedWheel, limited] = createWheel("Limited", 6.0f);
		WheelJointComponent& limitedSteering = limited.GetComponent<WheelJointComponent>();
		limitedSteering.UseSteering = true;
		limitedSteering.SteeringAngle = 30.0f;
		limitedSteering.MaxSteeringTorque = 100.0f;
		limitedSteering.UseSteeringLimits = true;
		limitedSteering.LowerSteering = -10.0f;
		limitedSteering.UpperSteering = 10.0f;

		scene.OnRuntimeStart();
		float largestLimited = 0.0f;
		for (int step = 0; step < 120; step++)
		{
			StepScene(scene, 1);
			largestLimited = std::max(largestLimited, ReadJoint(scene, limited).Value);
		}
		CHECK(ReadJoint(scene, drive).Speed == doctest::Approx(180.0f).epsilon(0.02));
		const glm::vec3 spin = GetPhysics(scene).GetAngularVelocity(driven);
		CHECK(spin.x == doctest::Approx(glm::pi<float>()).epsilon(0.02));
		CHECK(std::abs(spin.y) < 0.05f);
		CHECK(std::abs(spin.z) < 0.05f);
		CHECK(ReadJoint(scene, steer).Value == doctest::Approx(30.0f).epsilon(0.03));
		CHECK(largestLimited > 9.0f);
		CHECK(largestLimited < 11.0f);
		(void)steered;
		(void)limitedWheel;
	}

	TEST_CASE("A motor joint pulls Body B back to the joint's pose and drives it at its velocities")
	{
		Scene scene("Motor joints");
		Entity crate = CreateDynamicBox(scene, "Crate", glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(0.25f));
		crate.GetComponent<RigidBodyComponent>().Mass = 10.0f;
		Entity hold = CreateJoint<MotorJointComponent>(scene, "Hold", glm::vec3(0.0f), crate);
		MotorJointComponent& holdMotor = hold.GetComponent<MotorJointComponent>();
		holdMotor.LinearStiffness = 5.0f;
		holdMotor.MaxForce = 10000.0f;

		Entity spinner = CreateDynamicBox(scene, "Spinner", glm::vec3(5.0f, 3.0f, 0.0f), glm::vec3(0.25f));
		Entity spin = CreateJoint<MotorJointComponent>(scene, "Spin", glm::vec3(0.0f), spinner);
		MotorJointComponent& spinMotor = spin.GetComponent<MotorJointComponent>();
		spinMotor.LinearStiffness = 5.0f;
		spinMotor.AngularStiffness = 0.0f; // The velocity drive alone turns it
		spinMotor.MaxForce = 10000.0f;
		spinMotor.AngularVelocity = glm::vec3(0.0f, 90.0f, 0.0f);
		spinMotor.MaxVelocityTorque = 100.0f;

		scene.OnRuntimeStart();
		StepScene(scene, 1);
		REQUIRE(GetPhysics(scene).SetLinearVelocity(crate, glm::vec3(4.0f, 0.0f, 0.0f)));
		// Critically damped at 5 Hz, the push carries it about v / (omega e), 5 cm, in 2 steps.
		StepScene(scene, 2);
		CHECK(GetWorldPosition(scene, crate).x > 0.03f);
		StepScene(scene, 180);
		// A 5 Hz spring sags by g / omega^2 (1 cm) under the crate's weight.
		CHECK(glm::distance(GetWorldPosition(scene, crate), glm::vec3(0.0f, 3.0f, 0.0f)) < 0.02f);
		CHECK(GetPhysics(scene).GetAngularVelocity(spinner).y == doctest::Approx(glm::half_pi<float>()).epsilon(0.03));
	}

	TEST_CASE("A soft weld sags by g over omega squared under its body's weight, where a rigid one holds and reads the weight it holds")
	{
		Scene scene("Welds");
		Entity softBox = CreateDynamicBox(scene, "Soft", glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(0.25f));
		FixedJointComponent& soft = CreateJoint<FixedJointComponent>(scene, "Soft Weld", glm::vec3(0.0f), softBox).GetComponent<FixedJointComponent>();
		soft.LinearStiffness = 2.0f;
		soft.LinearDamping = 1.0f;
		Entity rigidBox = CreateDynamicBox(scene, "Rigid", glm::vec3(3.0f, 3.0f, 0.0f), glm::vec3(0.25f));
		rigidBox.GetComponent<RigidBodyComponent>().Mass = 100.0f;
		Entity rigid = CreateJoint<FixedJointComponent>(scene, "Rigid Weld", glm::vec3(0.0f), rigidBox);

		scene.OnRuntimeStart();
		StepScene(scene, 240);
		const float omega = 2.0f * glm::pi<float>() * 2.0f;
		CHECK(3.0f - GetWorldPosition(scene, softBox).y == doctest::Approx(9.81f / (omega * omega)).epsilon(0.05));
		CHECK(std::abs(3.0f - GetWorldPosition(scene, rigidBox).y) < c_Millimeter);
		const PhysicsJointReading reading = ReadJoint(scene, rigid);
		CHECK(glm::length(reading.Force) == doctest::Approx(981.0f).epsilon(0.02));
		CHECK(std::abs(reading.Force.y) == doctest::Approx(981.0f).epsilon(0.02));
	}

	TEST_CASE("A slider stops at its limits under its motor; a hinge's spring returns it to its target, friction slows it, and its lower limit holds")
	{
		Scene scene("Drives");
		// A horizontal slider (local Y turned onto world X) driven by its motor between -0.2 and 0.3 m.
		Entity carriage = CreateDynamicBox(scene, "Carriage", glm::vec3(0.0f, 2.0f, -5.0f), glm::vec3(0.2f));
		Entity rail = CreateJoint<SliderJointComponent>(scene, "Rail", glm::vec3(0.0f), carriage);
		rail.GetTransform().Rotation = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f));
		rail.MarkModified<TransformComponent>();
		SliderJointComponent& slider = rail.GetComponent<SliderJointComponent>();
		slider.UseLimits = true;
		slider.Lower = -0.2f;
		slider.Upper = 0.3f;
		slider.UseMotor = true;
		slider.MotorSpeed = 1.0f;
		slider.MaxMotorForce = 1000.0f;

		const auto placeDoor = [&](float x)
		{
			Door door = CreateDoor(scene);
			door.Body.GetTransform().Translation = glm::vec3(x, 1.0f, 0.0f);
			door.Body.MarkModified<TransformComponent>();
			return door;
		};
		Door sprung = placeDoor(0.5f);
		HingeJointComponent& spring = sprung.Hinge.GetComponent<HingeJointComponent>();
		spring.UseSpring = true;
		spring.TargetAngle = 30.0f;
		spring.SpringStiffness = 2.0f;
		spring.SpringDamping = 1.0f;
		Door rubbing = placeDoor(5.5f);
		rubbing.Hinge.GetComponent<HingeJointComponent>().Friction = 20.0f;
		Door swinging = placeDoor(10.5f);
		Door limited = placeDoor(15.5f);
		HingeJointComponent& lower = limited.Hinge.GetComponent<HingeJointComponent>();
		lower.UseLimits = true;
		lower.LowerAngle = -30.0f;
		lower.UpperAngle = 30.0f;
		lower.UseMotor = true;
		lower.MotorSpeed = -180.0f;
		lower.MaxMotorTorque = 50.0f;

		scene.OnRuntimeStart();
		StepScene(scene, 1);
		REQUIRE(GetPhysics(scene).SetAngularVelocity(rubbing.Body, glm::vec3(0.0f, 2.0f, 0.0f)));
		REQUIRE(GetPhysics(scene).SetAngularVelocity(swinging.Body, glm::vec3(0.0f, 2.0f, 0.0f)));
		// A negative motor speed turns body B about -Y in world space (clockwise seen from above).
		StepScene(scene, 3);
		CHECK(GetPhysics(scene).GetAngularVelocity(limited.Body).y < -0.5f);
		StepScene(scene, 17);
		CHECK(std::abs(ReadJoint(scene, rubbing.Hinge).Speed) < 0.5f * std::abs(ReadJoint(scene, swinging.Hinge).Speed));

		float highest = -1.0f;
		float smallestAngle = 0.0f;
		for (int step = 0; step < 220; step++)
		{
			StepScene(scene, 1);
			highest = std::max(highest, ReadJoint(scene, rail).Value);
			smallestAngle = std::min(smallestAngle, ReadJoint(scene, limited.Hinge).Value);
		}
		CHECK(highest > 0.29f);
		CHECK(highest < 0.31f);
		CHECK(smallestAngle < -29.0f);
		CHECK(smallestAngle > -31.0f);
		CHECK(ReadJoint(scene, sprung.Hinge).Value == doctest::Approx(30.0f).epsilon(0.03));

		// Reversed, the slider stops at its lower limit.
		slider.MotorSpeed = -1.0f;
		rail.MarkModified<SliderJointComponent>();
		float lowest = 1.0f;
		for (int step = 0; step < 120; step++)
		{
			StepScene(scene, 1);
			lowest = std::min(lowest, ReadJoint(scene, rail).Value);
		}
		CHECK(lowest < -0.19f);
		CHECK(lowest > -0.21f);
	}

	TEST_CASE("A driven joint at rest short of its target names what it stands against")
	{
		Scene scene("Held");
		const auto placeDoor = [&scene](float x)
		{
			Door door = CreateDoor(scene);
			door.Body.GetTransform().Translation = glm::vec3(x, 1.0f, 0.0f);
			door.Body.MarkModified<TransformComponent>();
			return door;
		};
		const auto open = [](Door& door, float target)
		{
			HingeJointComponent& hinge = door.Hinge.GetComponent<HingeJointComponent>();
			hinge.UseSpring = true;
			hinge.TargetAngle = target;
			hinge.SpringStiffness = 1.5f;
			hinge.SpringDamping = 1.0f;
			hinge.UseLimits = true;
			hinge.LowerAngle = -80.0f;
			hinge.UpperAngle = 80.0f;
		};
		// Two doors open away from the viewer (-Z) and toward them, each past its limit's reach and against a wall that stops it
		// near 45 degrees; the second also touches a post it swings away from. A third is free, and a fourth rubs on nothing
		// it is driven against: it has no drive.
		Door blocked = placeDoor(0.5f);
		open(blocked, 120.0f);
		Entity wall = CreateStaticBox(scene, "Wall", glm::vec3(0.75f, 1.0f, -1.25f), glm::vec3(0.75f, 1.0f, 0.5f));
		Door other = placeDoor(5.5f);
		open(other, -70.0f);
		Entity block = CreateStaticBox(scene, "Block", glm::vec3(5.75f, 1.0f, 1.25f), glm::vec3(0.75f, 1.0f, 0.5f));
		CreateStaticBox(scene, "Post", glm::vec3(5.9f, 1.0f, -0.1501f), glm::vec3(0.05f, 1.0f, 0.1f));
		Door free = placeDoor(10.5f);
		open(free, 60.0f);
		Door undriven = placeDoor(15.5f);
		// One whose lower edge drags on the floor until its friction stops it.
		Door dragging = placeDoor(20.5f);
		open(dragging, 60.0f);
		Entity floor = CreateStaticBox(scene, "Floor", glm::vec3(20.0f, -0.495f, 0.0f), glm::vec3(2.0f, 0.5f, 2.0f));
		// One that reaches a wall with its edge on the ground: the wall stops it.
		Door grounded = placeDoor(25.5f);
		open(grounded, 80.0f);
		grounded.Hinge.GetComponent<HingeJointComponent>().SpringStiffness = 1.65f; // Just past what the ground's friction holds
		CreateStaticBox(scene, "Ground", glm::vec3(25.0f, -0.5f, 0.0f), glm::vec3(2.0f, 0.5f, 2.0f));
		Entity corner = CreateStaticBox(scene, "Corner", glm::vec3(25.75f, 1.0f, -1.25f), glm::vec3(0.75f, 1.0f, 0.5f));
		// A slider pushed by its motor against a block, half way to its limit.
		Entity carriage = CreateDynamicBox(scene, "Carriage", glm::vec3(0.0f, 2.0f, -5.0f), glm::vec3(0.2f));
		Entity rail = CreateJoint<SliderJointComponent>(scene, "Rail", glm::vec3(0.0f), carriage);
		rail.GetTransform().Rotation = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f));
		rail.MarkModified<TransformComponent>();
		SliderJointComponent& slider = rail.GetComponent<SliderJointComponent>();
		slider.UseLimits = true;
		slider.Lower = -1.0f;
		slider.Upper = 1.0f;
		slider.UseMotor = true;
		slider.MotorSpeed = 1.0f;
		slider.MaxMotorForce = 100.0f;
		Entity buffer = CreateStaticBox(scene, "Buffer", glm::vec3(0.8f, 2.0f, -5.0f), glm::vec3(0.1f, 0.5f, 0.5f));

		scene.OnRuntimeStart();
		IJointControl& joints = GetJoints(scene);
		StepScene(scene, 10);
		// Under way: nothing holds them.
		PhysicsJointReading reading = ReadJoint(scene, blocked.Hinge);
		PhysicsJointDrive drive = joints.GetJointDrive(blocked.Hinge);
		CHECK(reading.Speed > 1.0f);
		CHECK_FALSE(drive.HeldBy);
		StepScene(scene, 290);

		reading = ReadJoint(scene, blocked.Hinge);
		drive = joints.GetJointDrive(blocked.Hinge);
		CHECK(reading.Value > 30.0f);
		CHECK(reading.Value < 60.0f);
		REQUIRE(drive.Target.has_value());
		CHECK(*drive.Target == doctest::Approx(80.0f)); // The spring's 120 within the limits
		CHECK(drive.HeldBy == wall);
		reading = ReadJoint(scene, other.Hinge);
		drive = joints.GetJointDrive(other.Hinge);
		CHECK(reading.Value < -30.0f);
		CHECK(*drive.Target == doctest::Approx(-70.0f));
		CHECK(drive.HeldBy == block);
		reading = ReadJoint(scene, free.Hinge);
		drive = joints.GetJointDrive(free.Hinge);
		CHECK(reading.Value == doctest::Approx(60.0f).epsilon(0.02));
		CHECK_FALSE(drive.HeldBy);
		reading = ReadJoint(scene, dragging.Hinge);
		drive = joints.GetJointDrive(dragging.Hinge);
		CHECK(reading.Value < 58.0f);
		CHECK(drive.HeldBy == floor);
		reading = ReadJoint(scene, grounded.Hinge);
		drive = joints.GetJointDrive(grounded.Hinge);
		CHECK(reading.Value > 40.0f);
		CHECK(reading.Value < 60.0f);
		CHECK(drive.HeldBy == corner);
		reading = ReadJoint(scene, undriven.Hinge);
		drive = joints.GetJointDrive(undriven.Hinge);
		CHECK_FALSE(drive.Target.has_value());
		CHECK_FALSE(drive.HeldBy);
		reading = ReadJoint(scene, rail);
		drive = joints.GetJointDrive(rail);
		CHECK(reading.Value == doctest::Approx(0.5f).epsilon(0.03));
		CHECK(*drive.Target == doctest::Approx(1.0f));
		CHECK(drive.HeldBy == buffer);

		// A motor without limits has no target and is held all the same; the wall gone, the door goes on and is free.
		slider.UseLimits = false;
		rail.MarkModified<SliderJointComponent>();
		StepScene(scene, 30);
		reading = ReadJoint(scene, rail);
		drive = joints.GetJointDrive(rail);
		CHECK_FALSE(drive.Target.has_value());
		CHECK(drive.HeldBy == buffer);
		scene.DestroyEntity(wall);
		StepScene(scene, 240);
		reading = ReadJoint(scene, blocked.Hinge);
		drive = joints.GetJointDrive(blocked.Hinge);
		CHECK(reading.Value == doctest::Approx(80.0f).epsilon(0.02));
		CHECK_FALSE(drive.HeldBy);
	}

	TEST_CASE("What presses on the body a joint hangs from does not hold it, and a slow motor under way is not held")
	{
		Scene scene("Not held");
		// Two lifts on the wall of a building, whose springs sag under their cars' weight: short of the target and at rest. A crate
		// heavier than either stands on the building, which it cannot move. The second car also stands under a beam.
		Entity building = CreateStaticBox(scene, "Building", glm::vec3(0.0f, 1.0f, 2.0f), glm::vec3(6.0f, 1.0f, 0.5f));
		Entity crate = CreateDynamicBox(scene, "Crate", glm::vec3(0.0f, 2.25f, 2.0f), glm::vec3(0.25f));
		crate.GetComponent<RigidBodyComponent>().Mass = 5000.0f;
		const auto createLift = [&](const std::string& name, float x)
		{
			Entity car = CreateDynamicBox(scene, name, glm::vec3(x, 3.0f, 0.0f), glm::vec3(0.2f));
			Entity rail = CreateJoint<SliderJointComponent>(scene, name + " Rail", glm::vec3(0.0f), car);
			SliderJointComponent& slider = rail.GetComponent<SliderJointComponent>();
			slider.BodyA = building.GetUUID();
			slider.UseSpring = true;
			slider.TargetPosition = 1.0f;
			slider.SpringStiffness = 1.0f; // Sags by g / (2 pi)^2, about 0.25 m
			slider.SpringDamping = 1.0f;
			return rail;
		};
		Entity free = createLift("Free", -3.0f);
		Entity stopped = createLift("Stopped", 3.0f);
		Entity beam = CreateStaticBox(scene, "Beam", glm::vec3(3.0f, 3.6f, 0.0f), glm::vec3(0.5f, 0.1f, 0.5f));
		// A door driven at half a degree a second, its lower edge on the floor: slower than what counts as rest for a spring.
		Door slow = CreateDoor(scene);
		slow.Body.GetTransform().Translation = glm::vec3(0.5f, 1.0f, -5.0f);
		slow.Body.MarkModified<TransformComponent>();
		HingeJointComponent& hinge = slow.Hinge.GetComponent<HingeJointComponent>();
		hinge.UseMotor = true;
		hinge.MotorSpeed = 0.5f;
		hinge.MaxMotorTorque = 100000.0f;
		CreateStaticBox(scene, "Floor", glm::vec3(0.0f, -0.4995f, -5.0f), glm::vec3(2.0f, 0.5f, 2.0f));

		scene.OnRuntimeStart();
		IJointControl& joints = GetJoints(scene);
		// Looked at before the door falls asleep: so slow a body does after half a second. The floor slows it, but it is under way,
		// at less than the degree a second that counts as rest for a spring.
		StepScene(scene, 10);
		const float before = ReadJoint(scene, slow.Hinge).Value;
		StepScene(scene, 10);
		PhysicsJointReading reading = ReadJoint(scene, slow.Hinge);
		CHECK(reading.Value > before);
		CHECK(reading.Speed > 0.25f);
		CHECK(reading.Speed < 1.0f);
		CHECK_FALSE(joints.GetJointDrive(slow.Hinge).HeldBy);
		StepScene(scene, 280);
		reading = ReadJoint(scene, free);
		CHECK(reading.Value == doctest::Approx(0.75f).epsilon(0.05));
		CHECK(*joints.GetJointDrive(free).Target == doctest::Approx(1.0f));
		CHECK_FALSE(joints.GetJointDrive(free).HeldBy);
		CHECK(ReadJoint(scene, stopped).Value < 0.4f);
		CHECK(joints.GetJointDrive(stopped).HeldBy == beam);
		// Nothing for what is no joint.
		CHECK_FALSE(joints.GetJointDrive(crate).Target.has_value());
	}

	TEST_CASE("A distance spring with limits stays within its lengths")
	{
		Scene scene("Spring limits");
		Entity bob = CreateDynamicSphere(scene, "Bob", glm::vec3(0.0f, 4.0f, 0.0f), 0.1f);
		Entity spring = CreateJoint<DistanceJointComponent>(scene, "Spring", glm::vec3(0.0f, 5.0f, 0.0f));
		DistanceJointComponent& joint = spring.GetComponent<DistanceJointComponent>();
		joint.BodyB = bob.GetUUID();
		joint.Mode = DistanceJointMode::Spring;
		joint.Length = 1.0f;
		joint.SpringStiffness = 0.5f; // Its own stretch under the bob's weight would be g / omega^2, about 1 m
		joint.SpringDamping = 0.2f;
		joint.UseLimits = true;
		joint.MinLength = 0.5f;
		joint.MaxLength = 1.2f;
		scene.OnRuntimeStart();
		float longest = 0.0f;
		for (int step = 0; step < 240; step++)
		{
			StepScene(scene, 1);
			longest = std::max(longest, glm::distance(GetWorldPosition(scene, bob), glm::vec3(0.0f, 5.0f, 0.0f)));
		}
		CHECK(longest > 1.19f);
		CHECK(longest < 1.2f + 0.005f);
	}

	TEST_CASE("Every joint type applies an edit in place, and a threshold edit does not wake its sleeping bodies")
	{
		Scene scene("In place");
		std::vector<Entity> joints;
		const auto addJoint = [&]<typename T>(const std::string& name, float x)
		{
			Entity body = CreateDynamicSphere(scene, name, glm::vec3(x, 2.0f, 0.0f), 0.2f);
			Entity joint = CreateJoint<T>(scene, name + " Joint", glm::vec3(0.0f, 0.5f, 0.0f), body);
			joints.push_back(joint);
			return joint;
		};
		addJoint.operator()<FixedJointComponent>("Fixed", 0.0f);
		addJoint.operator()<HingeJointComponent>("Hinge", 2.0f);
		addJoint.operator()<SliderJointComponent>("Slider", 4.0f).GetComponent<SliderJointComponent>().UseLimits = true;
		addJoint.operator()<BallJointComponent>("Ball", 6.0f);
		Entity rod = addJoint.operator()<DistanceJointComponent>("Rod", 8.0f);
		DistanceJointComponent& rodJoint = rod.GetComponent<DistanceJointComponent>();
		rodJoint.Breakable = true;
		rodJoint.BreakForce = 1.0e6f;
		addJoint.operator()<WheelJointComponent>("Wheel", 10.0f).GetComponent<WheelJointComponent>().UseSuspension = false;
		addJoint.operator()<MotorJointComponent>("Motor", 12.0f);
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		const PhysicsJointStats before = GetPhysics(scene).GetStats().Joints;
		REQUIRE(before.Active == 7);

		joints[0].GetComponent<FixedJointComponent>().AngularStiffness = 5.0f;
		joints[1].GetComponent<HingeJointComponent>().UseMotor = true;
		joints[2].GetComponent<SliderJointComponent>().Upper = 0.1f;
		joints[3].GetComponent<BallJointComponent>().Friction = 1.0f;
		rodJoint.Length = 0.4f;
		joints[5].GetComponent<WheelJointComponent>().MotorSpeed = 90.0f;
		joints[6].GetComponent<MotorJointComponent>().AngularVelocity = glm::vec3(0.0f, 10.0f, 0.0f);
		joints[0].MarkModified<FixedJointComponent>();
		joints[1].MarkModified<HingeJointComponent>();
		joints[2].MarkModified<SliderJointComponent>();
		joints[3].MarkModified<BallJointComponent>();
		rod.MarkModified<DistanceJointComponent>();
		joints[5].MarkModified<WheelJointComponent>();
		joints[6].MarkModified<MotorJointComponent>();
		StepScene(scene, 1);
		const PhysicsJointStats after = GetPhysics(scene).GetStats().Joints;
		CHECK(after.Creations == before.Creations);
		CHECK(after.InPlaceEdits == before.InPlaceEdits + 7);
		CHECK(after.Active == 7);
		// The rod took its new length in place.
		StepScene(scene, 120);
		CHECK(ReadJoint(scene, rod).Value == doctest::Approx(0.4f).epsilon(0.01));

		// The rod's bob at rest falls asleep; a script raising its break force every step leaves it asleep.
		Entity bob = rod.GetParent();
		for (int step = 0; step < 300 && !GetPhysics(scene).IsSleeping(bob); step++)
			StepScene(scene, 1);
		REQUIRE(GetPhysics(scene).IsSleeping(bob));
		const uint64_t edits = GetPhysics(scene).GetStats().Joints.InPlaceEdits;
		for (int step = 0; step < 10; step++)
		{
			rodJoint.BreakForce += 1000.0f;
			rod.MarkModified<DistanceJointComponent>();
			StepScene(scene, 1);
		}
		CHECK(GetPhysics(scene).GetStats().Joints.InPlaceEdits == edits + 10);
		CHECK(GetPhysics(scene).IsSleeping(bob));
	}

	TEST_CASE("Problems: several joint components, Body B references that do not resolve, a degenerate transform; bodies built later complete joints")
	{
		Scene scene("More problems");
		Entity box = CreateDynamicBox(scene, "Box", glm::vec3(0.0f, 2.0f, 0.0f));
		Entity empty = scene.CreateEntity("Empty");
		Entity twice = CreateJoint<HingeJointComponent>(scene, "Twice", glm::vec3(0.0f), box);
		twice.AddComponent<BallJointComponent>();
		Entity lost = CreateJoint<HingeJointComponent>(scene, "Lost", glm::vec3(0.0f), box);
		lost.GetComponent<HingeJointComponent>().BodyB = UUID(424242);
		Entity bodiless = CreateJoint<HingeJointComponent>(scene, "Bodiless", glm::vec3(0.0f), box);
		bodiless.GetComponent<HingeJointComponent>().BodyB = empty.GetUUID();
		Entity flat = CreateJoint<HingeJointComponent>(scene, "Flat", glm::vec3(0.0f), box);
		flat.GetTransform().Scale = glm::vec3(0.0f);
		flat.MarkModified<TransformComponent>();
		// Body A is an entity that gets its body only once the game runs.
		Entity later = scene.CreateEntity("Later");
		later.GetTransform().Translation = glm::vec3(3.0f, 2.0f, 0.0f);
		later.MarkModified<TransformComponent>();
		Entity waiting = CreateJoint<HingeJointComponent>(scene, "Waiting", glm::vec3(0.0f), box);
		waiting.GetComponent<HingeJointComponent>().BodyA = later.GetUUID();
		// Body B is implicit: the nearest body above, which appears while running.
		Entity frame = scene.CreateEntity("Frame");
		frame.GetTransform().Translation = glm::vec3(6.0f, 2.0f, 0.0f);
		frame.MarkModified<TransformComponent>();
		Entity implicit = CreateJoint<HingeJointComponent>(scene, "Implicit", glm::vec3(0.0f), frame);

		LogCapture capture;
		scene.OnRuntimeStart();
		StepScene(scene, 5);
		IJointControl& joints = GetJoints(scene);
		CHECK(joints.GetJointState(twice)->State == PhysicsJointState::Active); // The first component (the hinge) is simulated
		CHECK(joints.GetJointState(twice)->Type == PhysicsJointType::Hinge);
		CHECK(CountMessages(capture, "joint 'Twice' has several joint components") == 1);
		CHECK(CountMessages(capture, "(move the others to entities of their own)") == 1);
		CHECK(joints.GetJointState(lost)->State == PhysicsJointState::Pending);
		CHECK(CountMessages(capture, "joint 'Lost' names a Body B that does not exist") == 1);
		CHECK(joints.GetJointState(bodiless)->State == PhysicsJointState::Pending);
		CHECK(CountMessages(capture, "joint 'Bodiless' names a Body B without a rigid body or collider ('Empty')") == 1);
		CHECK(CountMessages(capture, "(add a Rigid Body or a collider to 'Empty')") == 1);
		CHECK(joints.GetJointState(flat)->State == PhysicsJointState::Pending);
		CHECK(CountMessages(capture, "joint 'Flat' or one of its bodies has a degenerate world transform") == 1);
		CHECK(joints.GetJointState(waiting)->State == PhysicsJointState::Pending);
		CHECK(joints.GetJointState(implicit)->State == PhysicsJointState::Pending);
		CHECK(CountMessages(capture, "joint 'Implicit' has no Body B") == 1);

		// The bodies appear: the joints are made without an edit of theirs.
		later.AddComponent<RigidBodyComponent>().Type = RigidBodyType::Static;
		later.AddComponent<BoxColliderComponent>();
		frame.AddComponent<RigidBodyComponent>();
		frame.AddComponent<BoxColliderComponent>();
		StepScene(scene, 1);
		CHECK(joints.GetJointState(waiting)->State == PhysicsJointState::Active);
		CHECK(joints.GetJointState(waiting)->BodyA == later);
		CHECK(joints.GetJointState(implicit)->State == PhysicsJointState::Active);
		CHECK(joints.GetJointState(implicit)->BodyB == frame);
		// A body nearer the joint (on the joint entity itself) becomes its Body B, as on a fresh start.
		implicit.AddComponent<RigidBodyComponent>();
		implicit.AddComponent<SphereColliderComponent>().Radius = 0.1f;
		StepScene(scene, 1);
		CHECK(joints.GetJointState(implicit)->BodyB == implicit);
	}

	TEST_CASE("A body the game destroys leaves its joint waiting without a warning")
	{
		Scene scene("Destroyed body");
		Entity plank = CreateDynamicBox(scene, "Plank", glm::vec3(0.0f, 2.0f, 0.0f));
		Entity weld = CreateJoint<FixedJointComponent>(scene, "Weld", glm::vec3(0.0f, 2.0f, 0.0f));
		weld.GetComponent<FixedJointComponent>().BodyB = plank.GetUUID();
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		BreakRecorder recorder(scene);
		REQUIRE(ReadJoint(scene, weld).State == PhysicsJointState::Active);
		LogCapture capture;
		scene.DestroyEntity(plank);
		StepScene(scene, 5);
		CHECK(ReadJoint(scene, weld).State == PhysicsJointState::Pending);
		CHECK(CountMessages(capture, "joint 'Weld'") == 0);
		CHECK(recorder.Events->empty());
	}

	TEST_CASE("A joint on its own body keeps its anchor when the body is moved; a distance joint's new Anchor B moves frame B")
	{
		Scene scene("Own body");
		// The hinge component sits on the door itself: its Body B is the door, and teleporting the door is no move of the joint.
		Entity door = CreateDynamicBox(scene, "Door", glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.5f, 1.0f, 0.05f));
		door.AddComponent<HingeJointComponent>();
		Entity bob = CreateDynamicSphere(scene, "Bob", glm::vec3(5.0f, 3.0f, 0.0f), 0.2f);
		Entity rod = CreateJoint<DistanceJointComponent>(scene, "Rod", glm::vec3(5.0f, 5.0f, 0.0f));
		rod.GetComponent<DistanceJointComponent>().BodyB = bob.GetUUID();
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		CHECK(ReadJoint(scene, door).BodyB == door);
		door.GetTransform().Translation = glm::vec3(0.3f, 1.0f, 0.0f);
		door.MarkModified<TransformComponent>();
		StepScene(scene, 1);
		CHECK(glm::distance(GetJoints(scene).GetJointFrames(door)->PositionA, glm::vec3(0.0f, 1.0f, 0.0f)) < c_Millimeter);

		CHECK(glm::distance(GetJoints(scene).GetJointFrames(rod)->PositionB, GetWorldPosition(scene, bob)) < c_Millimeter);
		rod.GetComponent<DistanceJointComponent>().AnchorB = glm::vec3(0.2f, 0.0f, 0.0f);
		rod.MarkModified<DistanceJointComponent>();
		StepScene(scene, 1);
		const std::optional<PhysicsJointFrames> frames = GetJoints(scene).GetJointFrames(rod);
		REQUIRE(frames.has_value());
		const glm::vec3 expected = GetWorldPosition(scene, bob) + GetWorldRotation(scene, bob) * glm::vec3(0.2f, 0.0f, 0.0f);
		CHECK(glm::distance(frames->PositionB, expected) < c_Millimeter);
	}

	TEST_CASE("Activating or deactivating an ancestor of a joint refreshes it, whether its subtree is small or large")
	{
		for (const uint32_t siblings : { 0u, 20u })
		{
			CAPTURE(siblings);
			Scene scene("Scopes");
			Entity bob = CreateDynamicSphere(scene, "Bob", glm::vec3(0.0f, 4.0f, 0.0f), 0.2f);
			Entity holder = scene.CreateEntity("Holder");
			for (uint32_t index = 0; index < siblings; index++)
				scene.SetParent(scene.CreateEntity("Sibling"), holder);
			Entity rope = CreateJoint<DistanceJointComponent>(scene, "Rope", glm::vec3(0.0f, 5.0f, 0.0f), holder);
			rope.GetComponent<DistanceJointComponent>().BodyB = bob.GetUUID();
			scene.OnRuntimeStart();
			StepScene(scene, 1);
			REQUIRE(ReadJoint(scene, rope).State == PhysicsJointState::Active);
			holder.SetActive(false);
			StepScene(scene, 1);
			CHECK(ReadJoint(scene, rope).State == PhysicsJointState::Disabled);
			holder.SetActive(true);
			StepScene(scene, 1);
			CHECK(ReadJoint(scene, rope).State == PhysicsJointState::Active);
		}
	}

	TEST_CASE("Every joint property another switch turns off says why, and breaking comes last in the Inspector")
	{
		const auto checkReason = [](const char* component, const char* property, const void* value, const std::string& expected)
		{
			const ComponentInfo* info = ComponentRegistry::Find(component);
			REQUIRE(info);
			const PropertyInfo* propertyInfo = info->FindProperty(property);
			REQUIRE(propertyInfo);
			CAPTURE(component);
			CAPTURE(property);
			CHECK(propertyInfo->GetInactiveReason(value) == expected);
		};
		HingeJointComponent hinge;
		checkReason("HingeJoint", "BreakForce", &hinge, "Breakable is off");
		checkReason("HingeJoint", "LowerAngle", &hinge, "Use Limits is off");
		checkReason("HingeJoint", "TargetAngle", &hinge, "Use Spring is off");
		checkReason("HingeJoint", "MotorSpeed", &hinge, "Use Motor is off");
		checkReason("HingeJoint", "Friction", &hinge, "");
		hinge.Breakable = true;
		hinge.UseLimits = true;
		hinge.UseSpring = true;
		hinge.UseMotor = true;
		checkReason("HingeJoint", "BreakTorque", &hinge, "");
		checkReason("HingeJoint", "UpperAngle", &hinge, "");
		checkReason("HingeJoint", "SpringDamping", &hinge, "");
		checkReason("HingeJoint", "MaxMotorTorque", &hinge, "");
		checkReason("HingeJoint", "Friction", &hinge, "Use Motor is on (the motor holds the speed)");

		SliderJointComponent slider;
		checkReason("SliderJoint", "Lower", &slider, "Use Limits is off");
		checkReason("SliderJoint", "TargetPosition", &slider, "Use Spring is off");
		checkReason("SliderJoint", "MaxMotorForce", &slider, "Use Motor is off");
		slider.UseMotor = true;
		checkReason("SliderJoint", "Friction", &slider, "Use Motor is on (the motor holds the speed)");

		BallJointComponent ball;
		checkReason("BallJoint", "ConeAngle", &ball, "Use Cone Limit is off");
		checkReason("BallJoint", "UpperTwist", &ball, "Use Twist Limit is off");
		checkReason("BallJoint", "SpringStiffness", &ball, "Use Spring is off");
		ball.UseConeLimit = true;
		ball.UseTwistLimit = true;
		checkReason("BallJoint", "ConeAngle", &ball, "");
		checkReason("BallJoint", "LowerTwist", &ball, "");

		DistanceJointComponent distance;
		checkReason("DistanceJoint", "SpringStiffness", &distance, "Mode is not Spring");
		checkReason("DistanceJoint", "MinLength", &distance, "Mode is not Spring");
		distance.Mode = DistanceJointMode::Spring;
		checkReason("DistanceJoint", "UseLimits", &distance, "");
		checkReason("DistanceJoint", "MaxLength", &distance, "Use Limits is off");
		distance.UseLimits = true;
		checkReason("DistanceJoint", "MaxLength", &distance, "");

		WheelJointComponent wheel;
		wheel.UseSuspension = false;
		checkReason("WheelJoint", "SuspensionStiffness", &wheel, "Use Suspension is off");
		checkReason("WheelJoint", "Upper", &wheel, "Use Suspension Limits is off");
		checkReason("WheelJoint", "MotorSpeed", &wheel, "Use Motor is off");
		checkReason("WheelJoint", "SteeringAngle", &wheel, "Use Steering is off");
		checkReason("WheelJoint", "LowerSteering", &wheel, "Use Steering is off");
		wheel.UseSteering = true;
		checkReason("WheelJoint", "MaxSteeringTorque", &wheel, "");
		checkReason("WheelJoint", "UpperSteering", &wheel, "Use Steering Limits is off");
		wheel.UseSteeringLimits = true;
		checkReason("WheelJoint", "UpperSteering", &wheel, "");

		FixedJointComponent fixed;
		checkReason("FixedJoint", "LinearDamping", &fixed, "Linear Stiffness is 0 (rigid)");
		checkReason("FixedJoint", "AngularDamping", &fixed, "Angular Stiffness is 0 (rigid)");
		fixed.LinearStiffness = 1.0f;
		checkReason("FixedJoint", "LinearDamping", &fixed, "");

		// The Inspector's order: what the joint connects first, its own fields, breaking last.
		const ComponentInfo* info = ComponentRegistry::Find("HingeJoint");
		REQUIRE(info);
		REQUIRE(info->Properties.size() > 4);
		CHECK(info->Properties[0].Name == "Enabled");
		CHECK(info->Properties[1].Name == "BodyA");
		CHECK(info->Properties[info->Properties.size() - 3].Name == "Breakable");
		CHECK(info->Properties.back().Name == "BreakTorque");
	}

}

TEST_SUITE("Physics.Joints.Breaking")
{

	TEST_CASE("Break events come in joint entity order, whatever order box3d made the joints in or BreakJoint was called in")
	{
		Scene scene("Order");
		std::vector<Entity> welds;
		for (int index = 0; index < 3; index++)
		{
			Entity box = CreateDynamicBox(scene, "Heavy " + std::to_string(index), glm::vec3(3.0f * static_cast<float>(index), 2.0f, 0.0f));
			box.GetComponent<RigidBodyComponent>().Mass = 100.0f;
			Entity weld = CreateJoint<FixedJointComponent>(scene, "Weld " + std::to_string(index), glm::vec3(0.0f), box);
			FixedJointComponent& fixed = weld.GetComponent<FixedJointComponent>();
			fixed.Breakable = true;
			fixed.BreakForce = 1.0e6f;
			fixed.Enabled = index != 0; // The first entity's joint is made last, so box3d lists it after the others
			welds.push_back(weld);
		}
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		welds[0].GetComponent<FixedJointComponent>().Enabled = true;
		welds[0].MarkModified<FixedJointComponent>();
		StepScene(scene, 1);
		BreakRecorder recorder(scene);
		// All three go past their thresholds in the same step.
		for (Entity weld : welds)
		{
			weld.GetComponent<FixedJointComponent>().BreakForce = 500.0f;
			weld.MarkModified<FixedJointComponent>();
		}
		StepScene(scene, 1);
		REQUIRE(recorder.Events->size() == 3);
		for (size_t index = 0; index < 3; index++)
			CHECK((*recorder.Events)[index].Joint == welds[index]);

		// Repaired by the edit of their thresholds, then broken by hand in reverse order within one update: still dispatched in
		// joint order.
		IJointControl& joints = GetJoints(scene);
		for (Entity weld : welds)
		{
			weld.GetComponent<FixedJointComponent>().BreakForce = 1.0e6f;
			weld.MarkModified<FixedJointComponent>();
		}
		StepScene(scene, 1);
		for (Entity weld : welds)
			REQUIRE(ReadJoint(scene, weld).State == PhysicsJointState::Active);
		recorder.Events->clear();
		REQUIRE(joints.BreakJoint(welds[2]));
		REQUIRE(joints.BreakJoint(welds[0]));
		REQUIRE(joints.BreakJoint(welds[1]));
		StepScene(scene, 1);
		REQUIRE(recorder.Events->size() == 3);
		for (size_t index = 0; index < 3; index++)
			CHECK((*recorder.Events)[index].Joint == welds[index]);
	}

	TEST_CASE("Drive edits leave a broken joint broken; another edit repairs it where the joint entity is now")
	{
		Scene scene("Drive edits");
		Door door = CreateDoor(scene);
		HingeJointComponent& hinge = door.Hinge.GetComponent<HingeJointComponent>();
		hinge.Breakable = true;
		hinge.BreakForce = 1.0e6f;
		hinge.UseMotor = true;
		hinge.MaxMotorTorque = 10.0f;
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		BreakRecorder recorder(scene);
		IJointControl& joints = GetJoints(scene);
		REQUIRE(joints.BreakJoint(door.Hinge));

		// A script driving the motor every frame, then a mark without a change.
		for (int step = 0; step < 30; step++)
		{
			hinge.MotorSpeed = static_cast<float>(step);
			door.Hinge.MarkModified<HingeJointComponent>();
			StepScene(scene, 1);
		}
		door.Hinge.MarkModified<HingeJointComponent>();
		StepScene(scene, 1);
		CHECK(ReadJoint(scene, door.Hinge).State == PhysicsJointState::Broken);
		CHECK(recorder.Events->size() == 1);

		// The door fell; turning its limits on repairs the hinge where the hinge entity has fallen to, not where it was.
		const glm::vec3 fallen = GetWorldPosition(scene, door.Hinge);
		CHECK(fallen.y < 0.5f);
		hinge.UseLimits = true;
		door.Hinge.MarkModified<HingeJointComponent>();
		StepScene(scene, 1);
		CHECK(ReadJoint(scene, door.Hinge).State == PhysicsJointState::Active);
		CHECK(glm::distance(joints.GetJointFrames(door.Hinge)->PositionA, fallen) < c_Millimeter);
		CHECK(recorder.Events->size() == 1);
	}

	TEST_CASE("A weld holding an off-center weight breaks by its torque, and its event carries the torque")
	{
		Scene scene("Torque");
		Entity box = CreateDynamicBox(scene, "Box", glm::vec3(0.0f, 2.0f, 0.0f));
		box.GetComponent<RigidBodyComponent>().Mass = 100.0f;
		// The weld sits 1 m to the side of the box's center: it has to hold about 981 newton-meters.
		Entity weld = CreateJoint<FixedJointComponent>(scene, "Weld", glm::vec3(1.0f, 0.0f, 0.0f), box);
		FixedJointComponent& fixed = weld.GetComponent<FixedJointComponent>();
		fixed.Breakable = true;
		fixed.BreakForce = 1.0e6f;
		fixed.BreakTorque = 200.0f;
		scene.OnRuntimeStart();
		BreakRecorder recorder(scene);
		StepScene(scene, 5);
		REQUIRE(recorder.Events->size() == 1);
		CHECK(glm::length(recorder.Events->front().Torque) >= 200.0f);
		CHECK(glm::length(recorder.Events->front().Force) < 1.0e6f);
	}

	TEST_CASE("Break listeners are called in registration order; one removed in a dispatch is not called again, one added gets later events")
	{
		Scene scene("Listeners");
		std::vector<Entity> welds;
		for (int index = 0; index < 2; index++)
		{
			Entity box = CreateDynamicBox(scene, "Box " + std::to_string(index), glm::vec3(3.0f * static_cast<float>(index), 3.0f, 0.0f));
			welds.push_back(CreateJoint<FixedJointComponent>(scene, "Weld " + std::to_string(index), glm::vec3(0.0f), box));
		}
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		IJointControl& joints = GetJoints(scene);
		std::vector<std::string> calls;
		JointBreakListenerID second = c_InvalidJointBreakListener;
		JointBreakListenerID third = c_InvalidJointBreakListener;
		joints.AddJointBreakListener([&](const JointBreakEvent&)
		{
			calls.push_back("first");
			if (second != c_InvalidJointBreakListener)
			{
				CHECK(joints.RemoveJointBreakListener(second));
				second = c_InvalidJointBreakListener;
				third = joints.AddJointBreakListener([&](const JointBreakEvent&) { calls.push_back("third"); });
			}
		});
		second = joints.AddJointBreakListener([&](const JointBreakEvent&) { calls.push_back("second"); });

		// Both welds break in one update: the first listener's first call removes the second and adds a third.
		REQUIRE(joints.BreakJoint(welds[0]));
		REQUIRE(joints.BreakJoint(welds[1]));
		StepScene(scene, 1);
		CHECK(calls == std::vector<std::string> { "first", "first" });

		REQUIRE(joints.RepairJoint(welds[0]));
		REQUIRE(joints.BreakJoint(welds[0]));
		StepScene(scene, 1);
		CHECK(calls == std::vector<std::string> { "first", "first", "first", "third" });
		CHECK(third != c_InvalidJointBreakListener);
	}

}

TEST_SUITE("Physics.Joints.Grab")
{

	TEST_CASE("A grab's default force is a hundred times the body's weight at the world's gravity, also without gravity; bad targets are refused")
	{
		Scene scene("Grab force");
		CreateGround(scene);
		// Gravity scales that make the crates weigh 60 and 150 times what the world's gravity alone gives them.
		Entity light = CreateDynamicBox(scene, "Light", glm::vec3(0.0f, 0.5f, 0.0f));
		light.GetComponent<RigidBodyComponent>().GravityScale = 60.0f;
		Entity heavy = CreateDynamicBox(scene, "Heavy", glm::vec3(3.0f, 0.5f, 0.0f));
		heavy.GetComponent<RigidBodyComponent>().GravityScale = 150.0f;
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		IJointControl& joints = GetJoints(scene);
		const PhysicsGrabID lightGrab = joints.Grab(light, glm::vec3(0.0f, 0.5f, 0.0f), 0.0f, false);
		const PhysicsGrabID heavyGrab = joints.Grab(heavy, glm::vec3(3.0f, 0.5f, 0.0f), 0.0f, false);
		REQUIRE(lightGrab != 0);
		REQUIRE(heavyGrab != 0);
		REQUIRE(joints.MoveGrab(lightGrab, glm::vec3(0.0f, 2.5f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
		REQUIRE(joints.MoveGrab(heavyGrab, glm::vec3(3.0f, 2.5f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
		CHECK(!joints.MoveGrab(lightGrab, glm::vec3(std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
		CHECK(!joints.MoveGrab(lightGrab, glm::vec3(0.0f, 9.0f, 0.0f), glm::quat(0.0f, 0.0f, 0.0f, 0.0f)));
		CHECK(!joints.MoveGrab(PhysicsGrabID(12345), glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
		StepScene(scene, 120);
		CHECK(GetWorldPosition(scene, light).y > 1.5f); // Lifted, the refused targets ignored
		CHECK(GetWorldPosition(scene, light).y < 2.5f);
		CHECK(GetWorldPosition(scene, heavy).y < 0.6f); // Too heavy for the grab

		Scene weightless("Weightless grab");
		weightless.GetSettings().Gravity = glm::vec3(0.0f);
		Entity floating = CreateDynamicBox(weightless, "Floating", glm::vec3(0.0f));
		weightless.OnRuntimeStart();
		StepScene(weightless, 1);
		IJointControl& weightlessJoints = GetJoints(weightless);
		const PhysicsGrabID pull = weightlessJoints.Grab(floating, glm::vec3(0.0f), 0.0f, false);
		REQUIRE(pull != 0);
		REQUIRE(weightlessJoints.MoveGrab(pull, glm::vec3(2.0f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
		StepScene(weightless, 120);
		CHECK(glm::distance(GetWorldPosition(weightless, floating), glm::vec3(2.0f, 0.0f, 0.0f)) < 0.01f);
	}

	TEST_CASE("A grab holds its body again when the body is rebuilt")
	{
		Scene scene("Grab rebuild");
		Entity crate = CreateDynamicBox(scene, "Crate", glm::vec3(0.0f, 2.0f, 0.0f));
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		IJointControl& joints = GetJoints(scene);
		const PhysicsGrabID grab = joints.Grab(crate, GetWorldPosition(scene, crate), 0.0f, false);
		REQUIRE(grab != 0);
		REQUIRE(joints.MoveGrab(grab, glm::vec3(0.0f, 2.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
		StepScene(scene, 10);
		const uint64_t creations = GetPhysics(scene).GetStats().Joints.Creations;
		// A collider edit rebuilds the crate's body.
		crate.GetComponent<BoxColliderComponent>().HalfExtents = glm::vec3(0.4f);
		crate.MarkModified<BoxColliderComponent>();
		StepScene(scene, 1);
		CHECK(joints.IsGrabbing(grab));
		CHECK(GetPhysics(scene).GetStats().Joints.Grabs == 1);
		CHECK(GetPhysics(scene).GetStats().Joints.Creations == creations); // Grabs are not counted as joints
		REQUIRE(joints.MoveGrab(grab, glm::vec3(1.0f, 3.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)));
		StepScene(scene, 120);
		CHECK(glm::distance(GetWorldPosition(scene, crate), glm::vec3(1.0f, 3.0f, 0.0f)) < 0.05f);
		CHECK(joints.ReleaseGrab(grab));
		CHECK(!joints.IsGrabbing(grab));
	}

}
