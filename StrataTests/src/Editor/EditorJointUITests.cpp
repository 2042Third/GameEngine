#include <doctest/doctest.h>

#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/TransformEdit.h"
#include "Panels/JointConnectMenu.h"
#include "TestHelpers.h"
#include "UI/EntityIcons.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Physics/PhysicsJointComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Physics joints in the editor's UI (stream J2): Connect from the Scene view's menus, a joint's Inspector (its bodies named as
// physics takes them, Select and Swap, the setup warning, the live section with Break and Repair), its Hierarchy icon and the
// view's Joints overlay.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// An editor without a project, past the launcher, with a door that can swing on a static frame.
	struct JointEditor : HarnessEditor
	{
		UUID Door;
		UUID Frame;

		JointEditor()
		{
			if (!Context().HasProject())
				Layer->DismissLauncher();
			Frames(2);
			Door = Create("Door", { 1.0, 1.0, 0.0 }, "Dynamic");
			Frame = Create("Frame", { 0.0, 1.0, 0.0 }, "Static");
			Frames(2);
		}

		UUID Create(const std::string& name, const nlohmann::json& position, const char* bodyType)
		{
			nlohmann::json components = { { "Transform", { { "Translation", position } } },
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } }, { "BoxCollider", nlohmann::json::object() } };
			if (bodyType)
				components["RigidBody"] = { { "Type", bodyType } };
			return *UUIDFromJson(Run("entity.create", { { "name", name }, { "components", components } })["id"]);
		}

		Entity Get(UUID id) { return Context().GetActiveScene()->GetEntityByUUID(id); }

		UI::ItemProbe::Item Probe(std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key), " in the last frame");
			return *item;
		}

		// A right click on the Scene view away from its center (where the selection's gizmo is).
		void RightClickView()
		{
			const UI::ItemProbe::Item image = Probe("Viewport.Image");
			Harness.MoveMouse(ImVec2(image.Min.x + (image.Max.x - image.Min.x) * 0.25f, image.Min.y + (image.Max.y - image.Min.y) * 0.7f));
			Frames(2);
			Harness.SetMouseButton(ImGuiMouseButton_Right, true);
			Frames(1);
			Harness.SetMouseButton(ImGuiMouseButton_Right, false);
			Frames(2);
		}
	};

}

TEST_SUITE("Editor.UI.Daily.Joints")
{
	TEST_CASE("The Scene view's context menu connects the selection to the active body with one undo step, the new joint selected to move")
	{
		JointEditor editor;
		EditorContext& context = editor.Context();
		context.SetSelection({ editor.Door, editor.Frame });
		REQUIRE(context.GetPrimarySelection().GetUUID() == editor.Frame);
		REQUIRE(editor.Run("viewport.setSettings", { { "gizmo", "Rotate" } })["gizmo"] == "Rotate");
		editor.Frames(2);
		const size_t position = context.GetUndoStack().GetPosition();

		editor.RightClickView();
		REQUIRE(editor.Probe("ViewportMenu.Connect").Enabled);
		// Two bodies are no chain.
		CHECK_FALSE(editor.Probe("ViewportMenu.Connect.Chain").Enabled);
		REQUIRE(editor.Click("ViewportMenu.Connect"));
		editor.Frames(1);
		REQUIRE(editor.Click("ViewportMenu.Connect.Hinge"));
		editor.Frames(2);

		const Entity joint = context.GetPrimarySelection();
		REQUIRE(joint);
		CHECK(context.GetSelection().size() == 1);
		REQUIRE(joint.HasComponent<HingeJointComponent>());
		CHECK(joint.GetName() == "Hinge Joint");
		CHECK(joint.GetParent().GetUUID() == editor.Door);
		CHECK(joint.GetComponent<HingeJointComponent>().BodyA == editor.Frame);
		// At the median of the two bodies (the toolbar's default pivot).
		const glm::vec3 world = glm::vec3(context.GetActiveScene()->GetWorldTransform(joint)[3]);
		CHECK(world.x == doctest::Approx(0.5f));
		CHECK(world.y == doctest::Approx(1.0f));
		CHECK(context.GetViewport().GetToolSettings().Gizmo == GizmoOperation::Translate);
		CHECK(context.GetUndoStack().GetPosition() == position + 1);
		bool connectedByUI = false;
		for (const auto& entry : context.GetJournal().GetEntries())
			connectedByUI = connectedByUI || (entry.Command == "physics.connect" && entry.Source == CommandSource::UI);
		CHECK(connectedByUI);

		const UUID jointId = joint.GetUUID();
		editor.Run("edit.undo");
		CHECK_FALSE(context.GetActiveScene()->GetEntityByUUID(jointId));
	}

	TEST_CASE("Connect is disabled, with the reason, while a selected entity owns no body; Connect as Chain needs three bodies")
	{
		JointEditor editor;
		EditorContext& context = editor.Context();
		const UUID empty = *UUIDFromJson(editor.Run("entity.create", { { "name", "Marker" } })["id"]);
		context.SetSelection({ empty, editor.Door });
		editor.Frames(2);
		CHECK(JointConnectMenu::CheckSelection(context, false) == std::optional<std::string>("'Marker' owns no body: give it a Rigid Body or a collider first"));
		editor.RightClickView();
		CHECK_FALSE(editor.Probe("ViewportMenu.Connect").Enabled);
		CHECK_FALSE(editor.Probe("ViewportMenu.Connect.Chain").Enabled);

		const UUID third = editor.Create("Plank", { 2.0, 1.0, 0.0 }, "Dynamic");
		context.SetSelection({ editor.Frame, editor.Door, third });
		CHECK_FALSE(JointConnectMenu::CheckSelection(context, false).has_value());
		// The request the menu sends: the selection in order, the primary active, a chain at the median under the cursor pivot.
		editor.Run("viewport.setSettings", { { "pivot", "Cursor" } });
		const nlohmann::json request = JointConnectMenu::MakeRequest(context, PhysicsJointType::Ball, true);
		CHECK(request["entities"] == nlohmann::json { UUIDToJson(editor.Frame), UUIDToJson(editor.Door), UUIDToJson(third) });
		CHECK(request["active"] == UUIDToJson(third));
		CHECK(request["type"] == "Ball");
		CHECK(request["pattern"] == "Chain");
		CHECK(request["pivot"] == "MedianPoint");
		CHECK(JointConnectMenu::MakeRequest(context, PhysicsJointType::Ball, false)["pivot"] == "Cursor");
		editor.Run("viewport.setSettings", { { "pivot", "ActiveElement" } });
		CHECK(JointConnectMenu::MakeRequest(context, PhysicsJointType::Ball, false)["pivot"] == "ActiveElement");
		editor.Run("viewport.setSettings", { { "pivot", "IndividualOrigins" } });
		CHECK(JointConnectMenu::MakeRequest(context, PhysicsJointType::Ball, false)["pivot"] == "MedianPoint");

		// Escape closes the first menu; a new right click opens it for the new selection.
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("ViewportMenu.Connect").has_value());
		editor.RightClickView();
		REQUIRE(editor.Probe("ViewportMenu.Connect.Chain").Enabled);
		REQUIRE(editor.Click("ViewportMenu.Connect.Chain"));
		editor.Frames(1);
		REQUIRE(editor.Click("ViewportMenu.Connect.Chain.Ball"));
		editor.Frames(2);
		// Plank to Door, Door to Frame: two joints, both selected.
		CHECK(context.GetSelection().size() == 2);
		for (const UUID id : context.GetSelection())
			CHECK(editor.Get(id).HasComponent<BallJointComponent>());
	}

	TEST_CASE("The keymap's Connect Menu is unbound in both presets and opens the joint types at the mouse once bound")
	{
		JointEditor editor;
		EditorContext& context = editor.Context();
		EditorKeymap& keymap = context.GetKeymap();
		REQUIRE(keymap.FindAction(KeymapActions::c_ConnectMenu) != nullptr);
		CHECK(keymap.GetChords(KeymapActions::c_ConnectMenu, EditorKeymap::c_StrataPreset).empty());
		CHECK(keymap.GetChords(KeymapActions::c_ConnectMenu, EditorKeymap::c_BlenderPreset).empty());
		const std::optional<KeyChord> chord = KeyChord::Parse("Ctrl+J");
		REQUIRE(chord.has_value());
		REQUIRE(keymap.Bind(KeymapActions::c_ConnectMenu, *chord));

		context.SetSelection({ editor.Door });
		const UI::ItemProbe::Item image = editor.Probe("Viewport.Image");
		editor.Harness.MoveMouse(ImVec2(image.Min.x + (image.Max.x - image.Min.x) * 0.25f, image.Min.y + (image.Max.y - image.Min.y) * 0.7f));
		editor.Frames(2);
		editor.Harness.SetKey(ImGuiMod_Ctrl, true);
		editor.Harness.SetKey(ImGuiKey_LeftCtrl, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_J, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_J, false);
		editor.Harness.SetKey(ImGuiKey_LeftCtrl, false);
		editor.Harness.SetKey(ImGuiMod_Ctrl, false);
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("ViewportConnectMenu.Slider").has_value());
		REQUIRE(editor.Click("ViewportConnectMenu.Slider"));
		editor.Frames(2);
		const Entity joint = context.GetPrimarySelection();
		REQUIRE(joint);
		CHECK(joint.HasComponent<SliderJointComponent>());
		// Alone, the door hangs from the world.
		CHECK_FALSE(joint.GetComponent<SliderJointComponent>().BodyA.IsValid());
	}

	TEST_CASE("A joint's Inspector names the bodies physics takes, selects them and swaps them in one step")
	{
		JointEditor editor;
		EditorContext& context = editor.Context();
		const nlohmann::json connected = editor.Run("physics.connect", { { "entities", { UUIDToJson(editor.Door) } }, { "type", "Hinge" } });
		const UUID joint = *UUIDFromJson(connected["id"]);
		context.SetSelection({ joint });
		editor.Frames(3);
		// Empty Body A is the world; empty Body B is the body above, the door.
		CHECK(editor.Probe("Inspector.HingeJoint.BodyA").Text == "World");
		CHECK(editor.Probe("Inspector.HingeJoint.BodyB").Text == "Door (parent)");
		CHECK_FALSE(editor.Probe("Inspector.HingeJoint.BodyA.Select").Enabled);
		CHECK_FALSE(editor.Probe("Inspector.HingeJoint.BodyA.Swap").Enabled);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.HingeJoint.Problem").has_value());
		REQUIRE(editor.Probe("Inspector.HingeJoint.BodyB.Select").Enabled);

		// Hung from the frame instead: Swap makes the door Body A and the frame Body B, one undo step.
		editor.Run("component.set", { { "entities", { UUIDToJson(joint) } }, { "component", "HingeJoint" }, { "values", { { "BodyA", UUIDToJson(editor.Frame) } } } });
		editor.Frames(2);
		CHECK(editor.Probe("Inspector.HingeJoint.BodyA").Text == "Frame");
		const size_t position = context.GetUndoStack().GetPosition();
		REQUIRE(editor.Probe("Inspector.HingeJoint.BodyA.Swap").Enabled);
		REQUIRE(editor.Click("Inspector.HingeJoint.BodyA.Swap"));
		editor.Frames(2);
		const HingeJointComponent& hinge = editor.Get(joint).GetComponent<HingeJointComponent>();
		CHECK(hinge.BodyA == editor.Door);
		CHECK(hinge.BodyB == editor.Frame);
		CHECK(context.GetUndoStack().GetPosition() == position + 1);
		CHECK(editor.Probe("Inspector.HingeJoint.BodyB").Text == "Frame");

		// Select goes to the body the row names.
		REQUIRE(editor.Click("Inspector.HingeJoint.BodyA.Select"));
		editor.Frames(2);
		CHECK(context.GetPrimarySelection().GetUUID() == editor.Door);
	}

	TEST_CASE("A joint physics would not simulate says why in its Inspector before anything runs")
	{
		JointEditor editor;
		EditorContext& context = editor.Context();
		const UUID marker = *UUIDFromJson(editor.Run("entity.create", { { "name", "Marker" } })["id"]);
		const nlohmann::json connected = editor.Run("physics.connect", { { "entities", { UUIDToJson(editor.Door) } }, { "type", "Hinge" } });
		const UUID joint = *UUIDFromJson(connected["id"]);
		editor.Run("component.set", { { "entities", { UUIDToJson(joint) } }, { "component", "HingeJoint" }, { "values", { { "BodyA", UUIDToJson(marker) } } } });
		context.SetSelection({ joint });
		editor.Frames(3);
		const UI::ItemProbe::Item problem = editor.Probe("Inspector.HingeJoint.Problem");
		CHECK(problem.Text.find("Body A") != std::string::npos);
		CHECK(problem.Text.find("Marker") != std::string::npos);
	}

	TEST_CASE("While the game runs a joint's Inspector shows its state and readings, and breaks and repairs it")
	{
		JointEditor editor;
		EditorContext& context = editor.Context();
		const nlohmann::json connected = editor.Run("physics.connect", { { "entities", { UUIDToJson(editor.Door) } }, { "type", "Hinge" },
			{ "pivot", { 0.5, 1.0, 0.0 } } });
		const UUID joint = *UUIDFromJson(connected["id"]);
		editor.Run("play.start");
		context.SetSelection({ joint });
		editor.Frames(10);
		CHECK(editor.Probe("Inspector.HingeJoint.Live.State").Text == "Active");
		CHECK(editor.Probe("Inspector.HingeJoint.Live.Value").Text.ends_with("\xC2\xB0"));
		CHECK(editor.Probe("Inspector.HingeJoint.Live.Force").Text.ends_with(" N"));
		CHECK(editor.Probe("Inspector.HingeJoint.Live.Torque").Text.ends_with(" N\xC2\xB7m"));
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.HingeJoint.Live.Repair").has_value());

		REQUIRE(editor.Click("Inspector.HingeJoint.Live.Break"));
		editor.Frames(3);
		CHECK(editor.Probe("Inspector.HingeJoint.Live.State").Text == "Broken");
		CHECK(editor.Run("physics.jointState", { { "entities", { UUIDToJson(joint) } } })["joints"][0]["running"]["state"] == "broken");
		REQUIRE(editor.Click("Inspector.HingeJoint.Live.Repair"));
		editor.Frames(3);
		CHECK(editor.Probe("Inspector.HingeJoint.Live.State").Text == "Active");
		editor.Run("play.stop");
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.HingeJoint.Live.State").has_value());
	}

	TEST_CASE("The view menu's Joints overlay turns the view's joint gizmos off and on")
	{
		JointEditor editor;
		const EditorViewport& viewport = editor.Context().GetViewport();
		REQUIRE(viewport.GetView(1).GetSettings().ShowJoints);
		REQUIRE(editor.Click("Viewport.Label.1"));
		REQUIRE(editor.Click("Viewport.ViewMenu.1.Joints"));
		editor.Frames(2);
		CHECK_FALSE(viewport.GetView(1).GetSettings().ShowJoints);
		CHECK(editor.Run("viewport.getSettings")["joints"] == false);
		editor.Run("viewport.setSettings", { { "joints", true } });
		CHECK(viewport.GetView(1).GetSettings().ShowJoints);
	}

	TEST_CASE("The Hierarchy shows each joint with the icon of its kind")
	{
		JointEditor editor;
		Scene& scene = *editor.Context().GetActiveScene();
		const std::vector<std::pair<const char*, const char*>> kinds = { { "Fixed", Icons::Paperclip }, { "Hinge", Icons::DoorOpen },
			{ "Slider", Icons::MoveVertical }, { "Ball", Icons::Orbit }, { "Distance", Icons::Cable }, { "Wheel", Icons::Disc3 }, { "Motor", Icons::Cog } };
		for (const auto& [type, icon] : kinds)
		{
			CAPTURE(type);
			const nlohmann::json connected = editor.Run("physics.connect", { { "entities", { UUIDToJson(editor.Door) } }, { "type", type } });
			const Entity joint = editor.Get(*UUIDFromJson(connected["id"]));
			REQUIRE(joint);
			CHECK(std::string_view(UI::GetEntityIcon(scene.GetRegistry(), joint.GetHandle())) == icon);
		}
		// The body under which the joints sit keeps its own icon.
		CHECK(std::string_view(UI::GetEntityIcon(scene.GetRegistry(), editor.Get(editor.Door).GetHandle())) != Icons::DoorOpen);
	}
}
