#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/SceneCursor.h"
#include "Editor/SceneEdit.h"
#include "Editor/TransformEdit.h"

#include <Strata/Math/Math.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Physics/PhysicsJointSetup.h>
#include <Strata/Reflection/ComponentRegistry.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneServices.h>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

// The physics joints' commands (DeveloperGuide "Joints"): physics.connect makes joints between bodies as Blender's Connect
// does; physics.jointState reads joints, physics.breakJoint and physics.repairJoint break and repair them in the running
// game. physics.stats and physics.setDetailedStats are EditorWorldCommands.cpp's.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		nlohmann::json ToJson(const glm::vec3& value)
		{
			return nlohmann::json::array({ value.x, value.y, value.z });
		}

		nlohmann::json OptionalId(Entity entity)
		{
			return entity ? UUIDToJson(entity.GetUUID()) : nlohmann::json(nullptr);
		}

		// Where each joint goes (physics.connect's pivot).
		enum class ConnectPivot : uint8_t
		{
			MedianPoint = 0, // Between the two bodies' origins (a joint to the world: its body's origin)
			ActiveElement,   // The origin of the body the joint hangs from (to the world: its body's)
			Cursor,          // The 3D cursor (hidden: as MedianPoint)
			Point            // A point the request gives
		};

		enum class ConnectPattern : uint8_t
		{
			SelectedToActive = 0, // Each other body to the active one
			Chain                 // From the active body on, each body to the one before it, nearest first
		};

		struct Connection
		{
			Entity BodyA; // Invalid for the world
			Entity BodyB; // The joint goes under it
		};

		glm::vec3 GetOrigin(const Scene& scene, Entity entity)
		{
			return glm::vec3(scene.GetWorldTransform(entity)[3]);
		}

		bool IsDynamic(Entity owner)
		{
			const RigidBodyComponent* rigidBody = owner.TryGetComponent<RigidBodyComponent>();
			return rigidBody && rigidBody->Type == RigidBodyType::Dynamic;
		}

		// "Connect 'Door' with a Hinge Joint", "Connect 3 bodies with Hinge Joints".
		std::string DescribeConnect(const std::vector<Connection>& connections, std::string_view jointName)
		{
			if (connections.size() == 1)
				return fmt::format("Connect {} with a {}", SceneEdit::QuoteName(connections.front().BodyB.GetName()), jointName);
			std::unordered_set<UUID> bodies;
			for (const Connection& connection : connections)
			{
				bodies.insert(connection.BodyB.GetUUID());
				if (connection.BodyA)
					bodies.insert(connection.BodyA.GetUUID());
			}
			return fmt::format("Connect {} bodies with {}s", bodies.size(), jointName);
		}

		const char* DescribeJointState(PhysicsJointState state)
		{
			switch (state)
			{
				case PhysicsJointState::Pending: return "pending";
				case PhysicsJointState::Active: return "active";
				case PhysicsJointState::Broken: return "broken";
				case PhysicsJointState::Disabled: return "disabled";
			}
			return "pending";
		}

		// A joint's reading for physics.jointState: the scene's setup, and while the scene runs the simulation's state.
		nlohmann::json DescribeJoint(Scene& scene, Entity joint)
		{
			const std::optional<PhysicsJointSetup> setup = DescribeJointSetup(joint);
			if (!setup)
				return { { "entity", UUIDToJson(joint.GetUUID()) }, { "joint", false } };
			nlohmann::json value = {
				{ "entity", UUIDToJson(joint.GetUUID()) },
				{ "joint", true },
				{ "type", PhysicsJointTypeToString(setup->Type) },
				{ "bodyA", OptionalId(setup->BodyA) },
				{ "bodyB", OptionalId(setup->BodyB) },
				{ "implicitBodyB", setup->ImplicitBodyB },
				{ "problem", setup->Problem.empty() ? nlohmann::json(nullptr) : nlohmann::json(setup->Problem) } };
			IJointControl* joints = scene.IsRunning() ? scene.GetService<IJointControl>() : nullptr;
			const std::optional<PhysicsJointReading> reading = joints ? joints->GetJointState(joint) : std::nullopt;
			if (!reading)
			{
				value["running"] = nullptr;
				return value;
			}
			value["running"] = {
				{ "state", DescribeJointState(reading->State) },
				{ "bodyA", OptionalId(reading->BodyA) },
				{ "bodyB", OptionalId(reading->BodyB) },
				{ "value", reading->Value },
				{ "speed", reading->Speed },
				{ "force", ToJson(reading->Force) },
				{ "torque", ToJson(reading->Torque) } };
			return value;
		}

		// The joint control of the running game, or why there is none.
		IJointControl* FindRunningJoints(EditorContext& context, std::string& outError)
		{
			const Ref<Scene>& scene = context.GetActiveScene();
			IJointControl* joints = scene && scene->IsRunning() ? scene->GetService<IJointControl>() : nullptr;
			if (!joints)
				outError = "Joints break and are repaired only while the game runs (play.start or play.simulate)";
			return joints;
		}

	}

	void RegisterPhysicsCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "physics.connect",
			"Connects bodies with physics joints, as Blender's Connect: each joint is a new entity (named after its type, e.g. 'Hinge Joint') "
			"under the body it holds (its Body B, left empty: the parent), with Body A the body it hangs from. One body: it is held to the world. "
			"Several: pattern SelectedToActive (default) holds each to the active body (default: the last listed, as the selection's primary); "
			"Chain joins them in a chain from the active one, each to the nearest of those left, as Blender's Chain by Distance. Every joint's "
			"main axis is its local Y (a hinge turns about it, a slider slides along it); new joints are aligned with the world (Y up: a door's "
			"hinge) unless rotation is given. Each entity must own a body (a Rigid Body, or a collider: one of a rigid body's collider children "
			"stands for it), a joint never connects a body to itself and needs a dynamic body; the command refuses otherwise, changing "
			"nothing. One undo step (while playing it changes the running copy only). Returns {id: the first joint, joints: [ids], connections: "
			"[{joint, bodyA (null: the world), bodyB}]}.",
			ObjectSchema({
				{ "entities", EntityArraySchema("The bodies to connect, each once (the Scene view's selection, in selection order)") },
				{ "active", EntitySchema("The body the others hang from, one of entities (default: the last of them)") },
				{ "type", [] {
					nlohmann::json schema = StringSchema("The joint: Fixed (a weld), Hinge, Slider, Ball, Distance (a rod, rope or spring), Wheel or Motor");
					schema["enum"] = { "Fixed", "Hinge", "Slider", "Ball", "Distance", "Wheel", "Motor" };
					return schema;
				}() },
				{ "pivot", { { "description", "Where each joint goes: \"MedianPoint\" (default; between the two bodies' origins, or a body held to the world: "
					"its origin), \"ActiveElement\" (the origin of the body it hangs from), \"Cursor\" (the 3D cursor of viewport.setCursor; the median "
					"while it is hidden) or a point [x, y, z] in the world. A chain takes MedianPoint or ActiveElement" },
					{ "oneOf", { { { "type", "string" }, { "enum", { "MedianPoint", "ActiveElement", "Cursor" } } },
						{ { "type", "array" }, { "items", { { "type", "number" } } }, { "minItems", 3 }, { "maxItems", 3 } } } } } },
				{ "pattern", [] {
					nlohmann::json schema = StringSchema("SelectedToActive (default): each body to the active one. Chain: a chain from the active body, "
						"each to the nearest of those left");
					schema["enum"] = { "SelectedToActive", "Chain" };
					return schema;
				}() },
				{ "rotation", Vec3Schema("The joints' rotation in the world as Euler angles in degrees [x, y, z] (default [0, 0, 0]: local Y is the world's up)") },
				{ "properties", AnyObjectSchema("Property values of the joint component for every joint, as component.set takes them, e.g. "
					"{\"UseLimits\": true, \"LowerAngle\": 0, \"UpperAngle\": 110}") } },
				{ "entities", "type" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				std::vector<Entity> entities = arguments.GetEntities(scene, "entities");
				const Entity active = arguments.FindEntity(scene, "active");
				const std::string typeName = arguments.GetString("type");
				const std::string patternName = arguments.GetString("pattern", "SelectedToActive");
				const nlohmann::json* properties = arguments.FindObject("properties");
				if (!arguments.IsValid())
					return arguments.Fail();
				const std::optional<PhysicsJointType> type = PhysicsJointTypeFromString(typeName);
				if (!type)
					return EditorCommandResult::InvalidParameters(fmt::format("Unknown joint type '{}': Fixed, Hinge, Slider, Ball, Distance, Wheel or Motor",
						typeName));
				if (patternName != "SelectedToActive" && patternName != "Chain")
					return EditorCommandResult::InvalidParameters(fmt::format("Unknown pattern '{}': SelectedToActive or Chain", patternName));
				const ConnectPattern pattern = patternName == "Chain" ? ConnectPattern::Chain : ConnectPattern::SelectedToActive;

				ConnectPivot pivot = ConnectPivot::MedianPoint;
				glm::vec3 point(0.0f);
				if (const auto it = parameters.find("pivot"); it != parameters.end() && !it->is_null())
				{
					if (it->is_string())
					{
						const std::string name = it->get<std::string>();
						if (name == "MedianPoint")
							pivot = ConnectPivot::MedianPoint;
						else if (name == "ActiveElement")
							pivot = ConnectPivot::ActiveElement;
						else if (name == "Cursor")
							pivot = ConnectPivot::Cursor;
						else
							return EditorCommandResult::InvalidParameters(fmt::format("Unknown pivot '{}': MedianPoint, ActiveElement, Cursor or [x, y, z]", name));
					}
					else if (const std::optional<glm::vec3> given = ReadVec3(*it))
					{
						pivot = ConnectPivot::Point;
						point = *given;
					}
					else
					{
						return EditorCommandResult::InvalidParameters("'pivot' must be MedianPoint, ActiveElement, Cursor or three finite numbers [x, y, z]");
					}
				}
				// A hidden cursor shows nowhere where the joints would go: the median, as the transform pivot does.
				if (pivot == ConnectPivot::Cursor)
				{
					if (context.GetSceneCursor().Visible)
					{
						pivot = ConnectPivot::Point;
						point = context.GetSceneCursor().Position;
					}
					else
					{
						pivot = ConnectPivot::MedianPoint;
					}
				}
				if (pattern == ConnectPattern::Chain && pivot == ConnectPivot::Point)
					return EditorCommandResult::InvalidParameters("A chain places each joint between its two bodies: its pivot is MedianPoint or ActiveElement");
				glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
				if (const auto it = parameters.find("rotation"); it != parameters.end() && !it->is_null())
				{
					const std::optional<glm::vec3> angles = ReadVec3(*it);
					if (!angles)
						return EditorCommandResult::InvalidParameters("'rotation' must be three finite numbers [x, y, z] (degrees)");
					rotation = Math::EulerDegreesToQuat(*angles);
				}

				// Each entity once, in the order given; the active one is one of them.
				std::unordered_set<UUID> seen;
				std::erase_if(entities, [&seen](const Entity entity) { return !seen.insert(entity.GetUUID()).second; });
				const Entity hub = active ? active : entities.back();
				if (!seen.contains(hub.GetUUID()))
					return EditorCommandResult::InvalidParameters(fmt::format("'active' ('{}') is not one of the entities", hub.GetName()));
				for (const Entity entity : entities)
				{
					if (!FindPhysicsBodyOwner(entity))
						return EditorCommandResult::Fail(fmt::format("'{}' owns no body: give it a Rigid Body or a collider first", entity.GetName()));
				}

				std::vector<Connection> connections;
				if (entities.size() == 1)
				{
					connections.push_back({ Entity(), hub });
				}
				else if (pattern == ConnectPattern::SelectedToActive)
				{
					for (const Entity entity : entities)
					{
						if (entity != hub)
							connections.push_back({ hub, entity });
					}
				}
				else
				{
					// Blender's Chain by Distance: from the active body, each next link the nearest of those left (ties: the order given).
					std::vector<Entity> left;
					for (const Entity entity : entities)
					{
						if (entity != hub)
							left.push_back(entity);
					}
					Entity previous = hub;
					while (!left.empty())
					{
						const glm::vec3 from = GetOrigin(scene, previous);
						const auto nearest = std::min_element(left.begin(), left.end(), [&](const Entity a, const Entity b)
							{ return glm::distance(GetOrigin(scene, a), from) < glm::distance(GetOrigin(scene, b), from); });
						const Entity next = *nearest;
						left.erase(nearest);
						connections.push_back({ previous, next });
						previous = next;
					}
				}

				// Every check before the first entity is made: the command fails without a change.
				for (const Connection& connection : connections)
				{
					const Entity ownerA = FindPhysicsBodyOwner(connection.BodyA);
					const Entity ownerB = FindPhysicsBodyOwner(connection.BodyB);
					if (connection.BodyA && ownerA == ownerB)
						return EditorCommandResult::Fail(fmt::format("'{}' and '{}' are one body: a joint connects two bodies", connection.BodyA.GetName(),
							connection.BodyB.GetName()));
					if (!IsDynamic(ownerB) && !(connection.BodyA && IsDynamic(ownerA)))
					{
						return EditorCommandResult::Fail(connection.BodyA
							? fmt::format("'{}' and '{}' are both static or kinematic: a joint needs a dynamic body (give one a Rigid Body of type Dynamic)",
								connection.BodyA.GetName(), connection.BodyB.GetName())
							: fmt::format("'{}' is static or kinematic: held to the world, it needs to be a dynamic body (a Rigid Body of type Dynamic)",
								connection.BodyB.GetName()));
					}
				}
				if (scene.GetEntityCount() + connections.size() > Scene::c_MaxEntities)
					return EditorCommandResult::Fail(fmt::format("The scene is full: it holds at most {} entities", Scene::c_MaxEntities));

				const char* componentName = GetJointComponentName(*type);
				const ComponentInfo* info = ComponentRegistry::Find(componentName);
				if (!info)
					return EditorCommandResult::Fail(fmt::format("The {} component is not registered", componentName));
				// The command names the bodies: the joint hangs from Body A and sits under Body B.
				if (properties && (properties->contains("BodyA") || properties->contains("BodyB")))
					return EditorCommandResult::InvalidParameters("'properties' cannot set BodyA or BodyB: the command connects the entities it is given");
				nlohmann::json components = { { componentName, properties ? *properties : nlohmann::json::object() } };

				SceneEditTransaction transaction(scene, DescribeConnect(connections, info->DisplayName), {});
				nlohmann::json joints = nlohmann::json::array();
				nlohmann::json described = nlohmann::json::array();
				SceneEdit::NameNumbers numbers;
				for (const Connection& connection : connections)
				{
					glm::vec3 position = point;
					if (pivot == ConnectPivot::MedianPoint)
						position = connection.BodyA ? (GetOrigin(scene, connection.BodyA) + GetOrigin(scene, connection.BodyB)) * 0.5f : GetOrigin(scene, connection.BodyB);
					else if (pivot == ConnectPivot::ActiveElement)
						position = GetOrigin(scene, connection.BodyA ? connection.BodyA : connection.BodyB);
					const glm::mat4 world = glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(rotation);
					const std::optional<TransformComponent> local = TransformEdit::WorldToLocal(scene.GetWorldTransform(connection.BodyB), world);
					if (!local)
						return RollBackEdit(transaction, fmt::format("'{}' has a degenerate transform (a scale of zero): no joint can sit under it",
							connection.BodyB.GetName()), EditorCommandError::Failed);

					Entity joint = scene.CreateChildEntity(connection.BodyB, info->DisplayName);
					if (!joint)
						return RollBackEdit(transaction, fmt::format("The scene is full: it holds at most {} entities", Scene::c_MaxEntities), EditorCommandError::Failed);
					transaction.TrackCreated(joint.GetUUID());
					SceneEdit::MakeNameUnique(scene, joint, &numbers);
					TransformComponent& transform = joint.GetComponent<TransformComponent>();
					transform.Translation = local->Translation;
					transform.Rotation = local->Rotation;
					transform.Scale = local->Scale;
					joint.MarkModified<TransformComponent>();
					std::string error;
					if (!ApplyComponents(joint, components, &error))
						return RollBackEdit(transaction, error, EditorCommandError::InvalidParameters);
					// Body A names the body it hangs from; Body B stays empty: the joint sits under it.
					if (connection.BodyA && !ApplyComponents(joint, { { componentName, { { "BodyA", UUIDToJson(connection.BodyA.GetUUID()) } } } }, &error))
						return RollBackEdit(transaction, error, EditorCommandError::Failed);
					joints.push_back(UUIDToJson(joint.GetUUID()));
					described.push_back({ { "joint", UUIDToJson(joint.GetUUID()) }, { "bodyA", OptionalId(connection.BodyA) },
						{ "bodyB", UUIDToJson(connection.BodyB.GetUUID()) } });
				}
				nlohmann::json first = joints.front();
				return FinishEdit(context, transaction, { { "id", std::move(first) }, { "joints", std::move(joints) }, { "connections", std::move(described) } });
			} });

		registry.Register({ "physics.jointState",
			"Physics joints as they are set up and, while the game runs, as they are: for each entity {entity, joint (false: it has no joint "
			"component), type, bodyA (null: the world) and bodyB as physics resolves them (implicitBodyB: none named, the nearest body above), "
			"problem (why physics would not simulate it, with the fix; null when it would), running: null while editing, else {state: pending, "
			"active, broken or disabled; bodyA, bodyB; value: a hinge's angle and a ball's twist in degrees, a slider's position and a distance "
			"joint's length in meters, a wheel's steering angle; speed per second (a wheel: its spin in degrees per second); force [x, y, z] in "
			"newtons and torque in newton-meters, world space, from the last step}}. Changes nothing.",
			ObjectSchema({ { "entities", EntityArraySchema("The joint entities") } }, { "entities" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				const std::vector<Entity> entities = arguments.GetEntities(scene, "entities");
				if (!arguments.IsValid())
					return arguments.Fail();
				nlohmann::json joints = nlohmann::json::array();
				for (const Entity entity : entities)
					joints.push_back(DescribeJoint(scene, entity));
				return EditorCommandResult::Ok({ { "joints", std::move(joints) } });
			}, EditorCommandKind::Query, EditorCommandResults::Session });

		registry.Register({ "physics.breakJoint",
			"Breaks an active physics joint of the running game as if it had to hold more than its Break Force (its break event follows after the "
			"next update; the scripts' OnJointBreak runs). The joint stays broken until physics.repairJoint, an edit of its component beyond the "
			"drive fields or a reactivation; its component is not changed and play.stop forgets it. Fails while editing or for a joint that is not "
			"active. Returns {broken: true}.",
			ObjectSchema({ { "entity", EntitySchema("The joint entity") } }, { "entity" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				const Entity entity = arguments.GetEntity(scene, "entity");
				if (!arguments.IsValid())
					return arguments.Fail();
				std::string error;
				IJointControl* joints = FindRunningJoints(context, error);
				if (!joints)
					return EditorCommandResult::Fail(error);
				if (!FindJointType(entity))
					return EditorCommandResult::InvalidParameters(fmt::format("'{}' has no joint component", entity.GetName()));
				if (!joints->BreakJoint(entity))
					return EditorCommandResult::Fail(fmt::format("'{}' is not active (physics.jointState says why)", entity.GetName()));
				return EditorCommandResult::Ok({ { "broken", true } });
			}, EditorCommandKind::Session });

		registry.Register({ "physics.repairJoint",
			"Repairs a broken physics joint of the running game: physics makes it again at the joint entity's pose now. Its component is not "
			"changed. Fails while editing or for a joint that is not broken. Returns {repaired: true}.",
			ObjectSchema({ { "entity", EntitySchema("The joint entity") } }, { "entity" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				const Entity entity = arguments.GetEntity(scene, "entity");
				if (!arguments.IsValid())
					return arguments.Fail();
				std::string error;
				IJointControl* joints = FindRunningJoints(context, error);
				if (!joints)
					return EditorCommandResult::Fail(error);
				if (!FindJointType(entity))
					return EditorCommandResult::InvalidParameters(fmt::format("'{}' has no joint component", entity.GetName()));
				if (!joints->RepairJoint(entity))
					return EditorCommandResult::Fail(fmt::format("'{}' is not broken", entity.GetName()));
				return EditorCommandResult::Ok({ { "repaired", true } });
			}, EditorCommandKind::Session });
	}

}
