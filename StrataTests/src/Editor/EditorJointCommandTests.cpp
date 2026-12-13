#include <doctest/doctest.h>

#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/SceneCursor.h"
#include "Editor/UndoStack.h"
#include "Physics/PhysicsTestUtils.h"

#include <Strata/Math/Math.h>
#include <Strata/Physics/PhysicsJointComponents.h>
#include <Strata/Physics/PhysicsJointSetup.h>
#include <Strata/Reflection/ComponentRegistry.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneSerializer.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	bool Near(const glm::vec3& a, const glm::vec3& b, float epsilon = 1e-4f)
	{
		return Math::IsNearlyEqual(a, b, epsilon);
	}

	nlohmann::json Snapshot(const EditorContext& context)
	{
		return SceneSerializer::Serialize(*context.GetEditScene())["Scene"]["Entities"];
	}

	nlohmann::json Ids(std::initializer_list<Entity> entities)
	{
		nlohmann::json ids = nlohmann::json::array();
		for (const Entity entity : entities)
			ids.push_back(UUIDToJson(entity.GetUUID()));
		return ids;
	}

	Entity FindEntity(const Scene& scene, const nlohmann::json& id)
	{
		const std::optional<UUID> uuid = UUIDFromJson(id);
		REQUIRE(uuid);
		const Entity entity = scene.GetEntityByUUID(*uuid);
		REQUIRE(entity);
		return entity;
	}

	// An editor context editing a scene of a door (a dynamic box turned 30 degrees about Y), a frame (a static box), two
	// planks and a weight; nothing runs.
	struct JointScene
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		Scene& Edited = *Context.GetEditScene();
		Entity Door = CreateDynamicBox(Edited, "Door", glm::vec3(2.0f, 1.0f, 0.0f), glm::vec3(0.5f, 1.0f, 0.05f));
		Entity Frame = CreateStaticBox(Edited, "Frame", glm::vec3(1.0f, 1.0f, 0.0f), glm::vec3(0.1f, 1.0f, 0.1f));
		Entity PlankA = CreateDynamicBox(Edited, "Plank A", glm::vec3(0.0f, 3.0f, 0.0f));
		Entity PlankB = CreateDynamicBox(Edited, "Plank B", glm::vec3(4.0f, 3.0f, 0.0f));
		Entity Weight = CreateDynamicBox(Edited, "Weight", glm::vec3(1.0f, 3.0f, 0.0f));

		JointScene()
		{
			Door.GetComponent<TransformComponent>().Rotation = Math::EulerDegreesToQuat(glm::vec3(0.0f, 30.0f, 0.0f));
			Door.MarkModified<TransformComponent>();
		}

		EditorCommandResult Run(const nlohmann::json& parameters)
		{
			return Commands.Execute(Context, "physics.connect", parameters);
		}
	};

}

TEST_SUITE("Editor.Commands")
{
	TEST_CASE("physics.connect holds one body to the world with a joint under it, aligned with the world, in one undo step")
	{
		JointScene scene;
		const nlohmann::json before = Snapshot(scene.Context);
		const EditorCommandResult result = scene.Run({ { "entities", Ids({ scene.Door }) }, { "type", "Hinge" },
			{ "properties", { { "UseLimits", true }, { "LowerAngle", 0.0 }, { "UpperAngle", 110.0 } } } });
		REQUIRE_MESSAGE(result.Success, result.Error);
		REQUIRE(result.Value["joints"].size() == 1);
		CHECK(result.Value["id"] == result.Value["joints"][0]);
		CHECK(result.Value["connections"][0]["bodyA"].is_null());
		CHECK(result.Value["connections"][0]["bodyB"] == UUIDToJson(scene.Door.GetUUID()));

		const Entity joint = FindEntity(scene.Edited, result.Value["id"]);
		CHECK(joint.GetName() == "Hinge Joint");
		CHECK(joint.GetParent() == scene.Door);
		const HingeJointComponent& hinge = joint.GetComponent<HingeJointComponent>();
		CHECK_FALSE(hinge.BodyA.IsValid()); // The world
		CHECK_FALSE(hinge.BodyB.IsValid()); // The parent
		CHECK(hinge.UseLimits);
		CHECK(hinge.UpperAngle == doctest::Approx(110.0f));
		// At the door's origin (a body held to the world: its origin), its axes the world's although the door is turned.
		CHECK(Near(GetWorldPosition(scene.Edited, joint), glm::vec3(2.0f, 1.0f, 0.0f)));
		CHECK(std::abs(glm::dot(GetWorldRotation(scene.Edited, joint), glm::quat(1.0f, 0.0f, 0.0f, 0.0f))) > 0.99999f);

		const std::optional<PhysicsJointSetup> setup = DescribeJointSetup(joint);
		REQUIRE(setup);
		CHECK(setup->Type == PhysicsJointType::Hinge);
		CHECK_FALSE(setup->BodyA);
		CHECK(setup->BodyB == scene.Door);
		CHECK(setup->ImplicitBodyB);
		CHECK(setup->Problem.empty());

		const std::vector<std::string> history = scene.Context.GetUndoStack().GetHistory();
		REQUIRE(history.size() == 1);
		CHECK(history[0] == "Connect 'Door' with a Hinge Joint");
		const UUID jointId = joint.GetUUID();
		REQUIRE(scene.Context.Undo());
		CHECK(Snapshot(scene.Context) == before);
		CHECK_FALSE(scene.Edited.GetEntityByUUID(jointId));
		REQUIRE(scene.Context.Redo());
		CHECK(scene.Edited.GetEntityByUUID(jointId));
	}

	TEST_CASE("physics.connect holds each body to the active one at the pivot: the median, the active element, the cursor or a point")
	{
		JointScene scene;
		const nlohmann::json bodies = Ids({ scene.PlankA, scene.PlankB, scene.Weight });
		const auto positions = [&scene](const EditorCommandResult& result)
		{
			REQUIRE_MESSAGE(result.Success, result.Error);
			std::vector<glm::vec3> found;
			for (const nlohmann::json& id : result.Value["joints"])
				found.push_back(GetWorldPosition(scene.Edited, FindEntity(scene.Edited, id)));
			return found;
		};

		// The active one defaults to the last listed (the selection's primary): each plank hangs from the weight, its joint under
		// it, halfway between their origins.
		EditorCommandResult result = scene.Run({ { "entities", bodies }, { "type", "Ball" }, { "properties", { { "UseConeLimit", true } } } });
		std::vector<glm::vec3> at = positions(result);
		REQUIRE(at.size() == 2);
		CHECK(Near(at[0], glm::vec3(0.5f, 3.0f, 0.0f)));
		CHECK(Near(at[1], glm::vec3(2.5f, 3.0f, 0.0f)));
		for (size_t index = 0; index < 2; index++)
		{
			const Entity joint = FindEntity(scene.Edited, result.Value["joints"][index]);
			CHECK(joint.GetParent() == (index == 0 ? scene.PlankA : scene.PlankB));
			CHECK(joint.GetComponent<BallJointComponent>().BodyA == scene.Weight.GetUUID());
			CHECK(joint.GetComponent<BallJointComponent>().UseConeLimit);
			CHECK(DescribeJointSetup(joint)->Problem.empty());
		}
		CHECK(scene.Context.GetUndoStack().GetHistory().back() == "Connect 3 bodies with Ball Joints");
		REQUIRE(scene.Context.Undo());

		// The named active body, at its origin.
		result = scene.Run({ { "entities", bodies }, { "active", UUIDToJson(scene.PlankA.GetUUID()) }, { "type", "Fixed" }, { "pivot", "ActiveElement" } });
		at = positions(result);
		REQUIRE(at.size() == 2);
		CHECK(Near(at[0], glm::vec3(0.0f, 3.0f, 0.0f)));
		CHECK(Near(at[1], glm::vec3(0.0f, 3.0f, 0.0f)));
		CHECK(FindEntity(scene.Edited, result.Value["joints"][0]).GetParent() == scene.PlankB);
		REQUIRE(scene.Context.Undo());

		// The 3D cursor while it shows; the median while it is hidden.
		scene.Context.GetSceneCursor().Position = glm::vec3(7.0f, 8.0f, 9.0f);
		scene.Context.GetSceneCursor().Visible = true;
		at = positions(scene.Run({ { "entities", bodies }, { "type", "Slider" }, { "pivot", "Cursor" } }));
		CHECK(Near(at[0], glm::vec3(7.0f, 8.0f, 9.0f)));
		CHECK(Near(at[1], glm::vec3(7.0f, 8.0f, 9.0f)));
		REQUIRE(scene.Context.Undo());
		scene.Context.GetSceneCursor().Visible = false;
		at = positions(scene.Run({ { "entities", bodies }, { "type", "Slider" }, { "pivot", "Cursor" } }));
		CHECK(Near(at[0], glm::vec3(0.5f, 3.0f, 0.0f)));
		REQUIRE(scene.Context.Undo());

		// A point, turned: the joints' local Y along the world's X.
		result = scene.Run({ { "entities", Ids({ scene.Door, scene.Frame }) }, { "type", "Hinge" }, { "pivot", { 1.5, 1.0, 0.0 } }, { "rotation", { 0.0, 0.0, -90.0 } } });
		at = positions(result);
		REQUIRE(at.size() == 1);
		CHECK(Near(at[0], glm::vec3(1.5f, 1.0f, 0.0f)));
		const Entity hinge = FindEntity(scene.Edited, result.Value["id"]);
		CHECK(Near(GetWorldRotation(scene.Edited, hinge) * glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f)));
		// A static Body A (the frame) holding a dynamic door is a valid joint.
		CHECK(hinge.GetComponent<HingeJointComponent>().BodyA == scene.Frame.GetUUID());
		CHECK(DescribeJointSetup(hinge)->Problem.empty());
		CHECK(scene.Context.GetUndoStack().GetHistory().size() == 1);
	}

	TEST_CASE("physics.connect chains bodies from the active one, each to the nearest of those left")
	{
		JointScene scene;
		// Listed far to near; from Plank A (x 0) the chain goes to the weight (x 1), the door (x 2), then Plank B (x 4).
		const EditorCommandResult result = scene.Run({ { "entities", Ids({ scene.PlankB, scene.Door, scene.Weight, scene.PlankA }) },
			{ "type", "Distance" }, { "pattern", "Chain" } });
		REQUIRE_MESSAGE(result.Success, result.Error);
		const nlohmann::json& connections = result.Value["connections"];
		REQUIRE(connections.size() == 3);
		const std::vector<std::pair<Entity, Entity>> expected = { { scene.PlankA, scene.Weight }, { scene.Weight, scene.Door }, { scene.Door, scene.PlankB } };
		for (size_t index = 0; index < expected.size(); index++)
		{
			CAPTURE(index);
			CHECK(connections[index]["bodyA"] == UUIDToJson(expected[index].first.GetUUID()));
			CHECK(connections[index]["bodyB"] == UUIDToJson(expected[index].second.GetUUID()));
			const Entity joint = FindEntity(scene.Edited, connections[index]["joint"]);
			CHECK(joint.GetParent() == expected[index].second);
			CHECK(Near(GetWorldPosition(scene.Edited, joint),
				(GetWorldPosition(scene.Edited, expected[index].first) + GetWorldPosition(scene.Edited, expected[index].second)) * 0.5f));
		}
		CHECK(scene.Context.GetUndoStack().GetHistory().size() == 1);

		REQUIRE(scene.Context.Undo());

		// At the active element: each joint on the origin of the body it hangs from.
		EditorCommandResult active = scene.Run({ { "entities", Ids({ scene.PlankB, scene.Door, scene.Weight, scene.PlankA }) }, { "type", "Distance" },
			{ "pattern", "Chain" }, { "pivot", "ActiveElement" } });
		REQUIRE_MESSAGE(active.Success, active.Error);
		REQUIRE(active.Value["connections"].size() == 3);
		for (size_t index = 0; index < expected.size(); index++)
		{
			CAPTURE(index);
			CHECK(Near(GetWorldPosition(scene.Edited, FindEntity(scene.Edited, active.Value["connections"][index]["joint"])),
				GetWorldPosition(scene.Edited, expected[index].first)));
		}
		REQUIRE(scene.Context.Undo());

		// Cursor: a chain's joints still go between their pairs, whether the cursor shows or not (as the menus send it).
		scene.Context.GetSceneCursor().Position = glm::vec3(7.0f, 8.0f, 9.0f);
		for (const bool visible : { true, false })
		{
			CAPTURE(visible);
			scene.Context.GetSceneCursor().Visible = visible;
			const EditorCommandResult cursor = scene.Run({ { "entities", Ids({ scene.PlankB, scene.Door, scene.Weight, scene.PlankA }) }, { "type", "Ball" },
				{ "pattern", "Chain" }, { "pivot", "Cursor" } });
			REQUIRE_MESSAGE(cursor.Success, cursor.Error);
			const Entity first = FindEntity(scene.Edited, cursor.Value["connections"][0]["joint"]);
			CHECK(Near(GetWorldPosition(scene.Edited, first), glm::vec3(0.5f, 3.0f, 0.0f)));
			REQUIRE(scene.Context.Undo());
		}

		// A chain puts each joint between its pair: no single point.
		const EditorCommandResult point = scene.Run({ { "entities", Ids({ scene.PlankA, scene.PlankB }) }, { "type", "Ball" }, { "pattern", "Chain" },
			{ "pivot", { 0.0, 0.0, 0.0 } } });
		CHECK_FALSE(point.Success);
		CHECK(point.ErrorKind == EditorCommandError::InvalidParameters);
	}

	TEST_CASE("physics.connect refuses what makes no working joint, with the reason, and changes nothing")
	{
		JointScene scene;
		Entity empty = scene.Edited.CreateEntity("Empty");
		Entity staticBox = CreateStaticBox(scene.Edited, "Wall", glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(1.0f));
		// A collider child of the door: it stands for the door's body.
		Entity handle = scene.Edited.CreateChildEntity(scene.Door, "Handle");
		handle.AddComponent<BoxColliderComponent>();
		const nlohmann::json before = Snapshot(scene.Context);

		struct Refusal
		{
			nlohmann::json Parameters;
			EditorCommandError Kind;
			const char* Reason;
		};
		const Refusal refusals[] = {
			{ { { "entities", Ids({ empty }) }, { "type", "Hinge" } }, EditorCommandError::Failed, "owns no body" },
			{ { { "entities", Ids({ scene.Door, handle }) }, { "type", "Hinge" } }, EditorCommandError::Failed, "one body" },
			{ { { "entities", Ids({ staticBox, scene.Frame }) }, { "type", "Hinge" } }, EditorCommandError::Failed, "dynamic" },
			{ { { "entities", Ids({ staticBox }) }, { "type", "Hinge" } }, EditorCommandError::Failed, "dynamic" },
			{ { { "entities", Ids({ scene.Door }) }, { "type", "Rope" } }, EditorCommandError::InvalidParameters, "Unknown joint type" },
			{ { { "entities", Ids({ scene.Door }) }, { "type", "Hinge" }, { "pattern", "Star" } }, EditorCommandError::InvalidParameters, "Unknown pattern" },
			{ { { "entities", Ids({ scene.Door }) }, { "type", "Hinge" }, { "pivot", "Center" } }, EditorCommandError::InvalidParameters, "Unknown pivot" },
			{ { { "entities", Ids({ scene.Door }) }, { "type", "Hinge" }, { "pivot", { 1, 2 } } }, EditorCommandError::InvalidParameters, "pivot" },
			{ { { "entities", Ids({ scene.Door }) }, { "type", "Hinge" }, { "rotation", { 1, 2 } } }, EditorCommandError::InvalidParameters, "rotation" },
			{ { { "entities", Ids({ scene.Door }) }, { "active", UUIDToJson(scene.Frame.GetUUID()) }, { "type", "Hinge" } }, EditorCommandError::InvalidParameters,
				"not one of the entities" },
			{ { { "entities", Ids({ scene.Door }) }, { "type", "Hinge" }, { "properties", { { "BodyA", UUIDToJson(scene.Frame.GetUUID()) } } } },
				EditorCommandError::InvalidParameters, "cannot set BodyA" },
			// Property keys are matched in any case (component.set's), so these name the bodies too: the door to itself, a static
			// wall held to the world.
			{ { { "entities", Ids({ scene.Door }) }, { "type", "Hinge" }, { "properties", { { "bodyA", UUIDToJson(scene.Door.GetUUID()) } } } },
				EditorCommandError::InvalidParameters, "cannot set BodyA ('bodyA')" },
			{ { { "entities", Ids({ scene.Door }) }, { "type", "Hinge" }, { "properties", { { "bodyb", UUIDToJson(staticBox.GetUUID()) } } } },
				EditorCommandError::InvalidParameters, "cannot set BodyB ('bodyb')" },
			{ { { "entities", Ids({ scene.Door, scene.PlankA }) }, { "type", "Hinge" }, { "properties", { { "Spin", 3 } } } }, EditorCommandError::InvalidParameters,
				"Spin" },
			{ { { "entities", Ids({ scene.Door }) } }, EditorCommandError::InvalidParameters, "type" },
			{ { { "entities", nlohmann::json::array() }, { "type", "Hinge" } }, EditorCommandError::InvalidParameters, "entities" },
		};
		for (const Refusal& refusal : refusals)
		{
			CAPTURE(refusal.Parameters.dump());
			const EditorCommandResult result = scene.Run(refusal.Parameters);
			CHECK_FALSE(result.Success);
			CHECK(result.ErrorKind == refusal.Kind);
			CHECK_MESSAGE(result.Error.find(refusal.Reason) != std::string::npos, result.Error);
			CHECK(Snapshot(scene.Context) == before);
		}
		CHECK(scene.Context.GetUndoStack().GetHistory().empty());

		// The collider child stands for the door: held to the world, its joint goes under the handle and resolves to the door.
		const EditorCommandResult result = scene.Run({ { "entities", Ids({ handle }) }, { "type", "Fixed" } });
		REQUIRE_MESSAGE(result.Success, result.Error);
		CHECK(DescribeJointSetup(FindEntity(scene.Edited, result.Value["id"]))->BodyB == scene.Door);
	}

	TEST_CASE("physics.connect takes an entity listed twice once, and a joint that cannot be made takes back the ones made before it")
	{
		JointScene scene;
		// Twice: one body, held to the world.
		const EditorCommandResult twice = scene.Run({ { "entities", Ids({ scene.Door, scene.Door }) }, { "type", "Hinge" } });
		REQUIRE_MESSAGE(twice.Success, twice.Error);
		REQUIRE(twice.Value["joints"].size() == 1);
		CHECK(twice.Value["connections"][0]["bodyA"].is_null());
		CHECK(twice.Value["connections"][0]["bodyB"] == UUIDToJson(scene.Door.GetUUID()));
		REQUIRE(scene.Context.Undo());

		// The second joint goes under a body of scale 0, where no joint can sit: the first one, made already, goes too.
		Entity flat = CreateDynamicBox(scene.Edited, "Flat", glm::vec3(2.0f, 3.0f, 0.0f));
		flat.GetComponent<TransformComponent>().Scale = glm::vec3(0.0f);
		flat.MarkModified<TransformComponent>();
		const nlohmann::json before = Snapshot(scene.Context);
		const size_t position = scene.Context.GetUndoStack().GetPosition();
		const EditorCommandResult failed = scene.Run({ { "entities", Ids({ scene.PlankA, flat, scene.Weight }) }, { "type", "Ball" } });
		CHECK_FALSE(failed.Success);
		CHECK_MESSAGE(failed.Error.find("'Flat' has a degenerate transform") != std::string::npos, failed.Error);
		CHECK(Snapshot(scene.Context) == before);
		CHECK(scene.Context.GetUndoStack().GetPosition() == position);
	}

	TEST_CASE("physics.jointState reports joints as they are set up while editing, with their problems")
	{
		JointScene scene;
		Entity loose = scene.Edited.CreateEntity("Loose Joint");
		loose.AddComponent<SliderJointComponent>();
		Entity same = scene.Edited.CreateChildEntity(scene.Door, "Same Joint");
		same.AddComponent<FixedJointComponent>().BodyA = scene.Door.GetUUID();
		Entity missing = scene.Edited.CreateChildEntity(scene.Door, "Missing Joint");
		missing.AddComponent<BallJointComponent>().BodyA = UUID(424242);
		Entity missingB = scene.Edited.CreateChildEntity(scene.Door, "Missing B Joint");
		missingB.AddComponent<HingeJointComponent>().BodyB = UUID(434343);
		Entity bodilessB = scene.Edited.CreateEntity("Bodiless B Joint");
		bodilessB.AddComponent<HingeJointComponent>().BodyB = loose.GetUUID();
		// Under the frame, a collider alone (a static body): held to the world, nothing gives way.
		Entity staticHold = scene.Edited.CreateChildEntity(scene.Frame, "Static Joint");
		staticHold.AddComponent<FixedJointComponent>();
		Entity several = scene.Edited.CreateChildEntity(scene.Door, "Several Joint");
		several.AddComponent<SliderJointComponent>();
		several.AddComponent<HingeJointComponent>();
		const nlohmann::json created = scene.Run({ { "entities", Ids({ scene.Door }) }, { "type", "Wheel" } }).Value;

		const nlohmann::json state = scene.Commands.Execute(scene.Context, "physics.jointState",
			{ { "entities", { created["id"], UUIDToJson(loose.GetUUID()), UUIDToJson(same.GetUUID()), UUIDToJson(missing.GetUUID()),
				UUIDToJson(scene.Frame.GetUUID()) } } }).Value;
		const nlohmann::json& joints = state["joints"];
		REQUIRE(joints.size() == 5);
		CHECK(joints[0]["type"] == "Wheel");
		CHECK(joints[0]["bodyA"].is_null());
		CHECK(joints[0]["bodyB"] == UUIDToJson(scene.Door.GetUUID()));
		CHECK(joints[0]["implicitBodyB"] == true);
		CHECK(joints[0]["problem"].is_null());
		CHECK(joints[0]["running"].is_null());
		CHECK(joints[1]["problem"].get<std::string>().find("has no Body B") != std::string::npos);
		CHECK(joints[2]["problem"].get<std::string>().find("itself") != std::string::npos);
		CHECK(joints[3]["problem"].get<std::string>().find("does not exist") != std::string::npos);
		CHECK(joints[4]["joint"] == false);

		const nlohmann::json more = scene.Commands.Execute(scene.Context, "physics.jointState", { { "entities", Ids({ missingB, bodilessB, staticHold,
			several }) } }).Value["joints"];
		REQUIRE(more.size() == 4);
		CHECK(more[0]["problem"].get<std::string>().find("names a Body B that does not exist") != std::string::npos);
		CHECK(more[1]["problem"].get<std::string>().find("names a Body B without a rigid body or collider (add a Rigid Body or a collider to 'Loose Joint')")
			!= std::string::npos);
		CHECK(more[2]["bodyB"] == UUIDToJson(scene.Frame.GetUUID()));
		CHECK(more[2]["problem"] == "holds 'Frame' to the world, and 'Frame' is not a dynamic body (give it a Rigid Body of type Dynamic)");
		CHECK(more[3]["type"] == "Hinge");
		CHECK(more[3]["problem"].get<std::string>().find("physics simulates only the first, its Hinge Joint") != std::string::npos);

		// Breaking and repairing are the running game's.
		for (const char* command : { "physics.breakJoint", "physics.repairJoint" })
		{
			const EditorCommandResult refused = scene.Commands.Execute(scene.Context, command, { { "entity", created["id"] } });
			CHECK_FALSE(refused.Success);
			CHECK(refused.Error.find("play.start") != std::string::npos);
		}
	}

	TEST_CASE("The joint components share the Add Component menu's Physics > Joints group under their own names")
	{
		for (const char* name : { "FixedJoint", "HingeJoint", "SliderJoint", "BallJoint", "DistanceJoint", "WheelJoint", "MotorJoint" })
		{
			CAPTURE(name);
			const ComponentInfo* info = ComponentRegistry::Find(name);
			REQUIRE(info != nullptr);
			CHECK(info->Category == "Physics > Joints");
			CHECK(info->DisplayName.ends_with(" Joint"));
			const std::optional<PhysicsJointType> type = PhysicsJointTypeFromString(info->DisplayName.substr(0, info->DisplayName.size() - 6));
			REQUIRE(type.has_value());
			CHECK(std::string_view(GetJointComponentName(*type)) == name);
		}
	}
}
