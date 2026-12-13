#include <doctest/doctest.h>

#include "Physics/PhysicsTestUtils.h"
#include "Strata/Core/Log.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Physics/PhysicsJointComponents.h"
#include "Strata/Physics/PhysicsJointSetup.h"
#include "Strata/Scene/SceneServices.h"
#include "TestHelpers.h"

#include <algorithm>
#include <string>
#include <vector>

// DescribeJointSetup (what the editor shows and physics.connect checks without running the scene) against PhysicsWorld, which
// makes the joints: the same bodies, the same problems.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	size_t CountMessages(const LogCapture& capture, const std::string& text)
	{
		const std::vector<LogEntry> entries = capture.GetEntries();
		return static_cast<size_t>(std::count_if(entries.begin(), entries.end(), [&](const LogEntry& entry) { return entry.Message.find(text) != std::string::npos; }));
	}

	// How physics words each problem in the Console, after "joint '<name>' ".
	const char* GetPhysicsWords(JointSetupProblem problem)
	{
		switch (problem)
		{
			case JointSetupProblem::MissingBodyA: return "names a Body A that does not exist";
			case JointSetupProblem::MissingBodyB: return "names a Body B that does not exist";
			case JointSetupProblem::BodyAWithoutBody: return "names a Body A without a rigid body or collider";
			case JointSetupProblem::BodyBWithoutBody: return "names a Body B without a rigid body or collider";
			case JointSetupProblem::NoBodyB: return "has no Body B";
			case JointSetupProblem::SameBody: return "connects a body to itself";
			case JointSetupProblem::NoDynamicBody: return "connects no dynamic body";
			case JointSetupProblem::SeveralJoints: return "has several joint components";
			case JointSetupProblem::None: break;
		}
		return "";
	}

	template<typename T>
	T& AddJoint(Scene& scene, std::vector<std::pair<Entity, JointSetupProblem>>& joints, const std::string& name, Entity parent, JointSetupProblem expected)
	{
		Entity joint = scene.CreateEntity(name);
		if (parent)
			scene.SetParent(joint, parent);
		joints.emplace_back(joint, expected);
		return joint.AddComponent<T>();
	}

}

TEST_SUITE("Physics.Joints.Setup")
{
	TEST_CASE("A joint's setup names the bodies and the problem physics finds when it makes the joint")
	{
		Scene scene("Setup");
		Entity door = CreateDynamicBox(scene, "Door", glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.5f, 1.0f, 0.05f));
		Entity wall = CreateStaticBox(scene, "Wall", glm::vec3(3.0f, 1.0f, 0.0f), glm::vec3(0.5f)); // A collider alone: a static body
		Entity lift = CreateDynamicBox(scene, "Lift", glm::vec3(6.0f, 1.0f, 0.0f));
		lift.GetComponent<RigidBodyComponent>().Type = RigidBodyType::Kinematic;
		Entity handle = scene.CreateEntity("Handle"); // A collider child stands for the door's body
		scene.SetParent(handle, door);
		handle.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(0.05f);
		Entity holder = scene.CreateEntity("Holder"); // An empty child of the door: a joint under it holds the door
		scene.SetParent(holder, door);
		Entity empty = scene.CreateEntity("Empty");

		std::vector<std::pair<Entity, JointSetupProblem>> joints;
		AddJoint<HingeJointComponent>(scene, joints, "World Hold", door, JointSetupProblem::None);
		AddJoint<HingeJointComponent>(scene, joints, "Static A", door, JointSetupProblem::None).BodyA = wall.GetUUID();
		AddJoint<BallJointComponent>(scene, joints, "Collider Child", handle, JointSetupProblem::None).BodyA = wall.GetUUID();
		AddJoint<SliderJointComponent>(scene, joints, "Above", holder, JointSetupProblem::None);
		AddJoint<FixedJointComponent>(scene, joints, "Kinematic A", door, JointSetupProblem::None).BodyA = lift.GetUUID();
		AddJoint<FixedJointComponent>(scene, joints, "Missing A", door, JointSetupProblem::MissingBodyA).BodyA = UUID(4242);
		AddJoint<FixedJointComponent>(scene, joints, "Missing B", door, JointSetupProblem::MissingBodyB).BodyB = UUID(4343);
		AddJoint<HingeJointComponent>(scene, joints, "A Without Body", door, JointSetupProblem::BodyAWithoutBody).BodyA = empty.GetUUID();
		AddJoint<HingeJointComponent>(scene, joints, "B Without Body", {}, JointSetupProblem::BodyBWithoutBody).BodyB = empty.GetUUID();
		AddJoint<DistanceJointComponent>(scene, joints, "No B", {}, JointSetupProblem::NoBodyB);
		AddJoint<HingeJointComponent>(scene, joints, "Same Body", handle, JointSetupProblem::SameBody).BodyA = door.GetUUID();
		AddJoint<WheelJointComponent>(scene, joints, "Static World", wall, JointSetupProblem::NoDynamicBody);
		AddJoint<MotorJointComponent>(scene, joints, "Static Kinematic", wall, JointSetupProblem::NoDynamicBody).BodyA = lift.GetUUID();
		AddJoint<SliderJointComponent>(scene, joints, "Several", door, JointSetupProblem::SeveralJoints);
		joints.back().first.AddComponent<HingeJointComponent>();

		LogCapture capture;
		scene.OnRuntimeStart();
		StepScene(scene, 2);
		IJointControl* control = scene.GetService<IJointControl>();
		REQUIRE(control != nullptr);
		for (const auto& [joint, expected] : joints)
		{
			CAPTURE(joint.GetName());
			const std::optional<PhysicsJointSetup> setup = DescribeJointSetup(joint);
			REQUIRE(setup.has_value());
			CHECK(setup->Kind == expected);
			CHECK(setup->Problem.empty() == (expected == JointSetupProblem::None));
			const std::optional<PhysicsJointReading> reading = control->GetJointState(joint);
			REQUIRE(reading.has_value());
			CHECK(reading->Type == setup->Type);
			const bool simulated = expected == JointSetupProblem::None || expected == JointSetupProblem::SeveralJoints;
			CHECK((reading->State == PhysicsJointState::Active) == simulated);
			if (simulated)
			{
				// The bodies physics joined are the ones the setup names.
				CHECK(reading->BodyA == setup->BodyA);
				CHECK(reading->BodyB == setup->BodyB);
			}
			if (expected != JointSetupProblem::None)
				CHECK(CountMessages(capture, "joint '" + joint.GetName() + "' " + GetPhysicsWords(expected)) == 1);
		}

		// The owners the setup resolved are physics' bodies: the door for its collider child and for the joint under the
		// empty holder, the wall's collider for itself.
		CHECK(DescribeJointSetup(joints[2].first)->BodyB == door);
		CHECK(DescribeJointSetup(joints[2].first)->BodyA == wall);
		CHECK(DescribeJointSetup(joints[3].first)->BodyB == door);
		CHECK(DescribeJointSetup(joints[3].first)->ImplicitBodyB);
		CHECK(FindImplicitBodyB(holder) == door);
		CHECK_FALSE(FindImplicitBodyB(empty));
		CHECK(FindPhysicsBodyOwner(handle) == door);
		CHECK(FindPhysicsBodyOwner(wall) == wall);
		CHECK_FALSE(FindPhysicsBodyOwner(holder));
		// The several components' entity reports its first type, the one physics simulates.
		CHECK(FindJointType(joints.back().first) == PhysicsJointType::Hinge);
		CHECK(DescribeJointSetup(joints.back().first)->Problem.find("its Hinge Joint") != std::string::npos);
	}

	TEST_CASE("A joint without a dynamic body names the bodies and the field to change")
	{
		Scene scene("Static");
		Entity post = CreateDynamicBox(scene, "Post", glm::vec3(0.0f), glm::vec3(0.2f));
		post.GetComponent<RigidBodyComponent>().Type = RigidBodyType::Static;
		Entity wall = CreateStaticBox(scene, "Wall", glm::vec3(2.0f, 0.0f, 0.0f), glm::vec3(0.5f));
		Entity held = scene.CreateEntity("Held");
		scene.SetParent(held, post);
		held.AddComponent<HingeJointComponent>();
		Entity pair = scene.CreateEntity("Pair");
		scene.SetParent(pair, post);
		pair.AddComponent<HingeJointComponent>().BodyA = wall.GetUUID();
		Entity collider = scene.CreateEntity("Collider Only");
		scene.SetParent(collider, wall);
		collider.AddComponent<FixedJointComponent>();

		CHECK(DescribeJointSetup(held)->Problem == "holds 'Post' to the world, and 'Post' is not a dynamic body (set its Rigid Body's Type to Dynamic)");
		CHECK(DescribeJointSetup(pair)->Problem == "connects 'Wall' and 'Post', and neither is a dynamic body (set one's Rigid Body Type to Dynamic)");
		CHECK(DescribeJointSetup(collider)->Problem == "holds 'Wall' to the world, and 'Wall' is not a dynamic body (give it a Rigid Body of type Dynamic)");
	}
}
