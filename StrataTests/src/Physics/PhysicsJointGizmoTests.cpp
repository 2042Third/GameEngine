#include <doctest/doctest.h>

#include "Physics/PhysicsTestUtils.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Physics/PhysicsJointComponents.h"
#include "Strata/Physics/PhysicsSystem.h"
#include "Strata/Reflection/ComponentGizmo.h"
#include "Strata/Renderer/DebugDraw.h"
#include "Strata/Renderer/SceneGizmos.h"
#include "Strata/Scene/SceneServices.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// Only the joints' gizmos, without a view (no icons, no culling).
	SceneGizmoSettings JointSettings()
	{
		SceneGizmoSettings settings;
		settings.Lights = false;
		settings.Cameras = false;
		settings.Colliders = false;
		return settings;
	}

	std::span<const DebugLineVertex> Draw(DebugDraw& debugDraw, Scene& scene, const SceneGizmoSettings& settings)
	{
		debugDraw.Clear();
		scene.UpdateWorldTransforms();
		DrawSceneGizmos(debugDraw, scene, settings);
		return debugDraw.GetLines(DebugDrawDepth::Tested);
	}

	bool HasVertexNear(std::span<const DebugLineVertex> lines, const glm::vec3& position, float tolerance = 1e-3f)
	{
		return std::any_of(lines.begin(), lines.end(), [&](const DebugLineVertex& vertex) { return glm::distance(vertex.Position, position) < tolerance; });
	}

	// A line from `from` to `to`, in a color.
	bool HasLine(std::span<const DebugLineVertex> lines, const glm::vec3& from, const glm::vec3& to, uint32_t color, float tolerance = 1e-3f)
	{
		for (size_t index = 0; index + 1 < lines.size(); index += 2)
		{
			if (lines[index].Color == color && glm::distance(lines[index].Position, from) < tolerance && glm::distance(lines[index + 1].Position, to) < tolerance)
				return true;
		}
		return false;
	}

	// A door (1 x 2 m) on a vertical hinge to the world at its left edge, (0, 1, 0), limited to -30..90 degrees: its gizmo is
	// 0.25 m (half the distance to the door's center), its arc 0.1875 m.
	struct Door
	{
		Entity Body;
		Entity Hinge;
	};

	Door CreateDoor(Scene& scene)
	{
		Door door;
		door.Body = CreateDynamicBox(scene, "Door", glm::vec3(0.5f, 1.0f, 0.0f), glm::vec3(0.5f, 1.0f, 0.05f));
		door.Hinge = scene.CreateEntity("Door Hinge");
		scene.SetParent(door.Hinge, door.Body);
		door.Hinge.GetTransform().Translation = glm::vec3(-0.5f, 0.0f, 0.0f);
		door.Hinge.MarkModified<TransformComponent>();
		HingeJointComponent& hinge = door.Hinge.AddComponent<HingeJointComponent>();
		hinge.UseLimits = true;
		hinge.LowerAngle = -30.0f;
		hinge.UpperAngle = 90.0f;
		return door;
	}

	constexpr float c_ArcRadius = 0.1875f;
	const glm::vec3 c_Anchor(0.0f, 1.0f, 0.0f);

}

TEST_SUITE("Physics.Joints.Gizmos")
{

	TEST_CASE("A joint shows its anchor; the selection's joints and those of selected bodies show their axis, limits and bodies")
	{
		Scene scene("Joint gizmos");
		Door door = CreateDoor(scene);
		const SceneGizmoSettings defaults;
		DebugDraw debugDraw;

		// Unlisted: a muted marker of three crossed lines at the anchor, a fifth of the gizmo's size.
		SceneGizmoSettings settings = JointSettings();
		std::span<const DebugLineVertex> lines = Draw(debugDraw, scene, settings);
		REQUIRE(lines.size() == 2 * 3);
		const uint32_t muted = DebugDraw::PackColor(defaults.JointMutedColor);
		CHECK(lines[0].Color == muted);
		CHECK(HasLine(lines, c_Anchor - glm::vec3(0.025f, 0.0f, 0.0f), c_Anchor + glm::vec3(0.025f, 0.0f, 0.0f), muted));

		// Listed: the marker, the line to the door's center (body B's shade; the world has none), the axis arrow through the
		// anchor both ways (5 lines), the limit arc from -30 to 90 degrees (11 of a circle's 32 segments) and the needle along
		// frame B's X.
		const std::vector<Entity> listed = { door.Hinge };
		settings.JointEntities = listed;
		lines = Draw(debugDraw, scene, settings);
		CHECK(lines.size() == 2 * (3 + 1 + 5 + 11 + 1));
		const uint32_t primary = DebugDraw::PackColor(defaults.JointColor);
		const uint32_t secondary = DebugDraw::PackColor(defaults.JointSecondaryColor);
		CHECK(HasLine(lines, c_Anchor, glm::vec3(0.5f, 1.0f, 0.0f), secondary));
		CHECK(HasLine(lines, c_Anchor - glm::vec3(0.025f, 0.0f, 0.0f), c_Anchor + glm::vec3(0.025f, 0.0f, 0.0f), primary));
		CHECK(HasLine(lines, c_Anchor - glm::vec3(0.0f, 0.25f, 0.0f), c_Anchor + glm::vec3(0.0f, 0.25f, 0.0f), primary));
		// The arc turns about +Y from +X: -30 degrees is toward +Z, 90 degrees is -Z.
		const float lower = glm::radians(-30.0f);
		CHECK(HasVertexNear(lines, c_Anchor + c_ArcRadius * glm::vec3(std::cos(lower), 0.0f, -std::sin(lower))));
		CHECK(HasVertexNear(lines, c_Anchor + c_ArcRadius * glm::vec3(0.0f, 0.0f, -1.0f)));
		CHECK(HasLine(lines, c_Anchor, c_Anchor + glm::vec3(c_ArcRadius, 0.0f, 0.0f), secondary));

		// The door listed (as when it is selected) shows its joint whole too; every joint does with AllJoints.
		const std::vector<Entity> body = { door.Body };
		settings.JointEntities = body;
		CHECK(Draw(debugDraw, scene, settings).size() == 2 * 21);
		settings.JointEntities = {};
		settings.AllJoints = true;
		CHECK(Draw(debugDraw, scene, settings).size() == 2 * 21);

		// Without limits the arc is a whole circle; with the joints' gizmos off, or the joint inactive, nothing is drawn.
		door.Hinge.GetComponent<HingeJointComponent>().UseLimits = false;
		CHECK(Draw(debugDraw, scene, settings).size() == 2 * (3 + 1 + 5 + 32 + 1));
		settings.Joints = false;
		CHECK(Draw(debugDraw, scene, settings).empty());
		settings.Joints = true;
		door.Hinge.SetActive(false);
		CHECK(Draw(debugDraw, scene, settings).empty());
	}

	TEST_CASE("Joints off (a view's Joints overlay) draws no joint, listed or not")
	{
		Scene scene("Joints off");
		Door door = CreateDoor(scene);
		DebugDraw debugDraw;
		const std::vector<Entity> listed = { door.Hinge };
		SceneGizmoSettings settings = JointSettings();
		settings.JointEntities = listed;
		REQUIRE_FALSE(Draw(debugDraw, scene, settings).empty());
		settings.AllJoints = true;
		REQUIRE_FALSE(Draw(debugDraw, scene, settings).empty());
		settings.Joints = false;
		CHECK(Draw(debugDraw, scene, settings).empty());
		CHECK(debugDraw.GetLines(DebugDrawDepth::OnTop).empty());
	}

	TEST_CASE("While physics runs, a joint's gizmo follows its live frames, and a broken joint shows in the warning color with a cross")
	{
		Scene scene("Live joint gizmos");
		Door door = CreateDoor(scene);
		scene.OnRuntimeStart();
		StepScene(scene, 1);
		IJointControl* joints = scene.GetService<IJointControl>();
		REQUIRE(joints);
		REQUIRE(scene.GetRegistry().ctx().contains<PhysicsJointGizmoSource>());

		REQUIRE(GetPhysics(scene).SetAngularVelocity(door.Body, glm::vec3(0.0f, 2.0f, 0.0f)));
		StepScene(scene, 60);
		const std::optional<PhysicsJointFrames> frames = joints->GetJointFrames(door.Hinge);
		REQUIRE(frames.has_value());
		const glm::vec3 needle = frames->RotationB * glm::vec3(c_ArcRadius, 0.0f, 0.0f);
		CHECK(glm::distance(needle, glm::vec3(c_ArcRadius, 0.0f, 0.0f)) > 0.05f); // The door turned

		SceneGizmoSettings settings = JointSettings();
		settings.AllJoints = true;
		const SceneGizmoSettings defaults;
		DebugDraw debugDraw;
		std::span<const DebugLineVertex> lines = Draw(debugDraw, scene, settings);
		// The limit arc stays on frame A (the world's), the needle turns with the door.
		CHECK(HasLine(lines, frames->PositionA, frames->PositionA + needle, DebugDraw::PackColor(defaults.JointSecondaryColor)));
		CHECK(HasVertexNear(lines, frames->PositionA + c_ArcRadius * glm::vec3(0.0f, 0.0f, -1.0f)));
		const uint32_t warning = DebugDraw::PackColor(defaults.JointWarningColor);
		CHECK(std::none_of(lines.begin(), lines.end(), [&](const DebugLineVertex& vertex) { return vertex.Color == warning; }));

		REQUIRE(joints->BreakJoint(door.Hinge));
		lines = Draw(debugDraw, scene, settings);
		REQUIRE_FALSE(lines.empty());
		CHECK(std::all_of(lines.begin(), lines.end(), [&](const DebugLineVertex& vertex) { return vertex.Color == warning; }));
		// The cross, so that the break does not rest on color: in frame A's X and Z plane, 0.3 of the gizmo's size each way.
		const glm::vec3 cross = frames->RotationA * glm::vec3(0.075f, 0.0f, 0.075f);
		CHECK(HasLine(lines, frames->PositionA - cross, frames->PositionA + cross, warning));
		// Unlisted, the broken joint keeps its cross beside its marker.
		settings.AllJoints = false;
		CHECK(Draw(debugDraw, scene, settings).size() == 2 * (3 + 2));
		settings.AllJoints = true;

		// Once physics stops, the gizmos draw from the scene again.
		scene.OnRuntimeStop();
		lines = Draw(debugDraw, scene, settings);
		CHECK(std::none_of(lines.begin(), lines.end(), [&](const DebugLineVertex& vertex) { return vertex.Color == warning; }));
	}

	TEST_CASE("Every joint type draws its shapes: slider ticks, a ball's wide cone, a distance joint's anchors and length, a wheel's axle")
	{
		Scene scene("Joint types");
		Entity bob = CreateDynamicSphere(scene, "Bob", glm::vec3(0.0f, 0.0f, 0.0f), 0.2f);
		const auto addJoint = [&](const std::string& name)
		{
			Entity joint = scene.CreateEntity(name);
			joint.GetTransform().Translation = glm::vec3(0.0f, 2.0f, 0.0f);
			joint.MarkModified<TransformComponent>();
			return joint;
		};
		SceneGizmoSettings settings = JointSettings();
		settings.AllJoints = true;
		const SceneGizmoSettings defaults;
		const uint32_t primary = DebugDraw::PackColor(defaults.JointColor);
		DebugDraw debugDraw;
		const glm::vec3 anchor(0.0f, 2.0f, 0.0f);

		SUBCASE("Slider")
		{
			Entity joint = addJoint("Slider");
			SliderJointComponent& slider = joint.AddComponent<SliderJointComponent>();
			slider.BodyB = bob.GetUUID();
			slider.UseLimits = true;
			slider.Lower = -0.5f;
			slider.Upper = 0.25f;
			const std::span<const DebugLineVertex> lines = Draw(debugDraw, scene, settings);
			// Marker 3, body line 1, segment and two ticks (0.15 of the 1 m gizmo, half each way).
			CHECK(lines.size() == 2 * (3 + 1 + 3));
			CHECK(HasLine(lines, anchor + glm::vec3(0.0f, -0.5f, 0.0f), anchor + glm::vec3(0.0f, 0.25f, 0.0f), primary));
			CHECK(HasLine(lines, anchor + glm::vec3(-0.15f, 0.25f, 0.0f), anchor + glm::vec3(0.15f, 0.25f, 0.0f), primary));
		}
		SUBCASE("Ball")
		{
			// A cone wider than a quarter turn is drawn at 90 degrees, as physics holds it: its rim lies level with the anchor.
			Entity joint = addJoint("Ball");
			BallJointComponent& ball = joint.AddComponent<BallJointComponent>();
			ball.BodyB = bob.GetUUID();
			ball.UseConeLimit = true;
			ball.ConeAngle = 120.0f;
			ball.UseTwistLimit = true;
			const std::span<const DebugLineVertex> lines = Draw(debugDraw, scene, settings);
			CHECK(HasLine(lines, anchor, anchor + glm::vec3(1.0f, 0.0f, 0.0f), primary));
			// Marker 3, body line 1, cone sides 4 and rim 32, twist arc (90 degrees: 8), frame B's Y 1.
			CHECK(lines.size() == 2 * (3 + 1 + 4 + 32 + 8 + 1));
		}
		SUBCASE("Distance")
		{
			// From the joint entity to Anchor B on the bob (0.1 above its center), with a mark at the rod's length.
			Entity joint = addJoint("Rod");
			DistanceJointComponent& rod = joint.AddComponent<DistanceJointComponent>();
			rod.BodyB = bob.GetUUID();
			rod.AnchorB = glm::vec3(0.0f, 0.1f, 0.0f);
			rod.Length = 1.5f;
			const std::span<const DebugLineVertex> lines = Draw(debugDraw, scene, settings);
			CHECK(HasLine(lines, anchor, glm::vec3(0.0f, 0.1f, 0.0f), primary));
			CHECK(HasVertexNear(lines, anchor + glm::vec3(0.0f, -1.5f, 0.07125f)));
			// Marker 3, line from anchor B to the bob's center 1, the segment 1, the length mark 3.
			CHECK(lines.size() == 2 * (3 + 1 + 1 + 3));
		}
		SUBCASE("Wheel, fixed and motor")
		{
			Entity wheel = addJoint("Wheel");
			WheelJointComponent& wheelJoint = wheel.AddComponent<WheelJointComponent>();
			wheelJoint.BodyB = bob.GetUUID();
			wheelJoint.UseSteering = true;
			wheelJoint.UseSteeringLimits = true;
			std::span<const DebugLineVertex> lines = Draw(debugDraw, scene, settings);
			// The axle along local X through the wheel's frame, half the gizmo each way.
			CHECK(HasLine(lines, anchor - glm::vec3(0.5f, 0.0f, 0.0f), anchor + glm::vec3(0.5f, 0.0f, 0.0f), DebugDraw::PackColor(defaults.JointSecondaryColor)));
			// Marker 3, body line 1, suspension 1, steering arc (70 degrees: 7), axle 1.
			CHECK(lines.size() == 2 * (3 + 1 + 1 + 7 + 1));

			wheel.RemoveComponent<WheelJointComponent>();
			wheel.AddComponent<FixedJointComponent>().BodyB = bob.GetUUID();
			CHECK(Draw(debugDraw, scene, settings).size() == 2 * (3 + 1));
			wheel.RemoveComponent<FixedJointComponent>();
			wheel.AddComponent<MotorJointComponent>().BodyB = bob.GetUUID();
			// Marker, body line, the target's X and Z and its Y as an arrow.
			CHECK(Draw(debugDraw, scene, settings).size() == 2 * (3 + 1 + 1 + 5 + 1));
		}
	}

}

TEST_SUITE("Physics.Joints.Gizmos")
{

	TEST_CASE("What the scene hides of a joint is drawn again on top, faint, its marker whole; drawn on top already, nothing is doubled")
	{
		Scene scene("Hidden joints");
		Door door = CreateDoor(scene);
		SceneGizmoSettings settings = JointSettings();
		settings.AllJoints = true;
		const SceneGizmoSettings defaults;
		DebugDraw debugDraw;
		const std::span<const DebugLineVertex> tested = Draw(debugDraw, scene, settings);
		const std::span<const DebugLineVertex> onTop = debugDraw.GetLines(DebugDrawDepth::OnTop);
		REQUIRE(tested.size() == 2 * 21);
		REQUIRE(onTop.size() == tested.size());
		const glm::vec4 faint(glm::vec3(defaults.JointColor), defaults.JointColor.a * defaults.JointHiddenAlpha);
		CHECK(HasLine(onTop, c_Anchor - glm::vec3(0.0f, 0.25f, 0.0f), c_Anchor + glm::vec3(0.0f, 0.25f, 0.0f), DebugDraw::PackColor(faint)));
		// The marker's three crossed lines come first, in the joint color at full strength.
		for (size_t index = 0; index < 6; index++)
			CHECK(onTop[index].Color == DebugDraw::PackColor(defaults.JointColor));

		settings.Depth = DebugDrawDepth::OnTop;
		CHECK(Draw(debugDraw, scene, settings).empty());
		CHECK(debugDraw.GetLines(DebugDrawDepth::OnTop).size() == 2 * 21);
		(void)door;
	}

	TEST_CASE("A joint physics cannot simulate as it is set up shows in the warning color before anything runs; a disabled one is muted")
	{
		Scene scene("Joint looks");
		Door door = CreateDoor(scene);
		SceneGizmoSettings settings = JointSettings();
		const SceneGizmoSettings defaults;
		const uint32_t warning = DebugDraw::PackColor(defaults.JointWarningColor);
		const uint32_t muted = DebugDraw::PackColor(defaults.JointMutedColor);
		DebugDraw debugDraw;
		HingeJointComponent& hinge = door.Hinge.GetComponent<HingeJointComponent>();
		const auto allIn = [](std::span<const DebugLineVertex> lines, uint32_t color)
		{
			return !lines.empty() && std::all_of(lines.begin(), lines.end(), [&](const DebugLineVertex& vertex) { return vertex.Color == color; });
		};

		// The door made static: no dynamic body. Even the marker of an unlisted joint warns.
		door.Body.GetComponent<RigidBodyComponent>().Type = RigidBodyType::Static;
		CHECK(allIn(Draw(debugDraw, scene, settings), warning));
		door.Body.GetComponent<RigidBodyComponent>().Type = RigidBodyType::Dynamic;
		CHECK(allIn(Draw(debugDraw, scene, settings), muted)); // Unlisted, fine: a muted marker

		// Body A names an entity without a body; then the door itself (the same body twice).
		Entity empty = scene.CreateEntity("Empty");
		hinge.BodyA = empty.GetUUID();
		CHECK(allIn(Draw(debugDraw, scene, settings), warning));
		hinge.BodyA = door.Body.GetUUID();
		CHECK(allIn(Draw(debugDraw, scene, settings), warning));
		hinge.BodyA = UUID::Null();

		// Disabled, its whole gizmo is muted.
		settings.AllJoints = true;
		hinge.Enabled = false;
		const std::span<const DebugLineVertex> lines = Draw(debugDraw, scene, settings);
		CHECK(lines.size() == 2 * 21);
		CHECK(allIn(lines, muted));
		hinge.Enabled = true;
		CHECK(!allIn(Draw(debugDraw, scene, settings), muted));
	}

	TEST_CASE("With a view, a joint's marker is an icon-sized diamond, and a joint out of the view draws nothing")
	{
		Scene scene("Joint markers");
		CreateDoor(scene);
		SceneGizmoSettings settings = JointSettings();
		SceneGizmoView view;
		view.Position = glm::vec3(0.0f, 1.0f, 5.0f);
		const glm::mat4 projection = glm::perspective(view.VerticalFOV, 16.0f / 9.0f, 100.0f, 0.1f); // Reversed-Z
		view.ViewProjection = projection * glm::lookAt(view.Position, c_Anchor, glm::vec3(0.0f, 1.0f, 0.0f));
		settings.View = view;
		DebugDraw debugDraw;
		std::span<const DebugLineVertex> lines = Draw(debugDraw, scene, settings);
		REQUIRE_FALSE(lines.empty());
		// An icon of IconPixels at 5 m in a 720-pixel-high view of 60 degrees.
		const float icon = settings.IconPixels / view.ViewportHeight * 2.0f * 5.0f * std::tan(view.VerticalFOV * 0.5f);
		float farthest = 0.0f;
		for (const DebugLineVertex& vertex : lines)
			farthest = std::max(farthest, glm::distance(vertex.Position, c_Anchor));
		// The diamond is an icon across (a Point's would be half that).
		CHECK(farthest > 0.45f * icon);
		CHECK(farthest < 0.55f * icon);

		// Turned away from the joint.
		view.ViewProjection = projection * glm::lookAt(view.Position, view.Position + glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		settings.View = view;
		CHECK(Draw(debugDraw, scene, settings).empty());
	}

	TEST_CASE("A dynamic body's moved center of mass shows with the colliders")
	{
		Scene scene("Center of mass");
		Entity crate = CreateDynamicBox(scene, "Crate", glm::vec3(1.0f, 2.0f, 0.0f));
		SceneGizmoSettings settings;
		settings.Lights = false;
		settings.Cameras = false;
		settings.Joints = false;
		const SceneGizmoSettings defaults;
		const uint32_t collider = DebugDraw::PackColor(defaults.ColliderColor);
		DebugDraw debugDraw;
		const size_t boxOnly = Draw(debugDraw, scene, settings).size();

		RigidBodyComponent& rigidBody = crate.GetComponent<RigidBodyComponent>();
		rigidBody.CenterOfMassOffset = glm::vec3(0.0f, -0.3f, 0.0f);
		std::span<const DebugLineVertex> lines = Draw(debugDraw, scene, settings);
		// A point (three crossed lines 0.1 m across) at the center of mass, and the line to it from the body's origin.
		CHECK(lines.size() == boxOnly + 2 * (3 + 1));
		CHECK(HasLine(lines, glm::vec3(1.0f, 2.0f, 0.0f), glm::vec3(1.0f, 1.7f, 0.0f), collider));
		CHECK(HasLine(lines, glm::vec3(0.95f, 1.7f, 0.0f), glm::vec3(1.05f, 1.7f, 0.0f), collider));
		// Inside the body, the point is drawn again on top, whole; the line is not.
		const std::span<const DebugLineVertex> onTop = debugDraw.GetLines(DebugDrawDepth::OnTop);
		CHECK(onTop.size() == 2 * 3);
		CHECK(HasLine(onTop, glm::vec3(0.95f, 1.7f, 0.0f), glm::vec3(1.05f, 1.7f, 0.0f), collider));

		// A kinematic body has no center of mass of its own.
		rigidBody.Type = RigidBodyType::Kinematic;
		CHECK(Draw(debugDraw, scene, settings).size() == boxOnly);
	}

	TEST_CASE("Listing a joint's Body A shows its whole gizmo, with the line to body A's center")
	{
		Scene scene("Body A listed");
		Door door = CreateDoor(scene);
		Entity frame = CreateDynamicBox(scene, "Frame", glm::vec3(-1.0f, 1.0f, 0.0f), glm::vec3(0.5f, 1.0f, 0.1f));
		door.Hinge.GetComponent<HingeJointComponent>().BodyA = frame.GetUUID();
		SceneGizmoSettings settings = JointSettings();
		const SceneGizmoSettings defaults;
		DebugDraw debugDraw;
		CHECK(Draw(debugDraw, scene, settings).size() == 2 * 3);
		const std::vector<Entity> listed = { frame };
		settings.JointEntities = listed;
		const std::span<const DebugLineVertex> lines = Draw(debugDraw, scene, settings);
		CHECK(lines.size() == 2 * (3 + 2 + 5 + 11 + 1));
		CHECK(HasLine(lines, c_Anchor, glm::vec3(-1.0f, 1.0f, 0.0f), DebugDraw::PackColor(defaults.JointColor)));
	}

	TEST_CASE("A gizmo's shape list holds at most c_MaxShapes shapes")
	{
		ComponentGizmoShapes shapes;
		for (uint32_t index = 0; index < ComponentGizmoShapes::c_MaxShapes; index++)
			CHECK(shapes.Add(ComponentGizmoShape::Kind::Segment) != nullptr);
		CHECK(shapes.Add(ComponentGizmoShape::Kind::Segment) == nullptr);
		CHECK(shapes.Count == ComponentGizmoShapes::c_MaxShapes);
	}

}
