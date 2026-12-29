#include <doctest/doctest.h>

#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/TransformEdit.h"
#include "Editor/ViewportRenderer.h"
#include "Panels/JointConnectMenu.h"
#include "TestHelpers.h"
#include "UI/EntityIcons.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Renderer/SceneGizmos.h>
#include <Strata/Physics/PhysicsJointComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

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

		// An entity under `parent` with the components given (component.set's form).
		UUID CreateChild(const std::string& name, UUID parent, const nlohmann::json& components = nlohmann::json::object())
		{
			return *UUIDFromJson(Run("entity.create", { { "name", name }, { "parent", UUIDToJson(parent) }, { "components", components } })["id"]);
		}

		Entity Get(UUID id) { return Context().GetActiveScene()->GetEntityByUUID(id); }

		// A command that may fail, run to its end.
		EditorCommandResult Try(std::string_view name, const nlohmann::json& parameters)
		{
			return Tests::CompleteCommand(Context(), Layer->GetCommands().Execute(Context(), name, parameters));
		}

		void Select(UUID id, int frames = 3)
		{
			Context().SetSelection({ id });
			Frames(frames);
		}

		// Ctrl+J over the Scene view, away from its center: the Connect Menu once a test binds it there.
		void PressConnectMenuKey()
		{
			const UI::ItemProbe::Item image = Probe("Viewport.Image");
			Harness.MoveMouse(ImVec2(image.Min.x + (image.Max.x - image.Min.x) * 0.25f, image.Min.y + (image.Max.y - image.Min.y) * 0.7f));
			Frames(2);
			Harness.SetKey(ImGuiMod_Ctrl, true);
			Harness.SetKey(ImGuiKey_LeftCtrl, true);
			Frames(1);
			Harness.SetKey(ImGuiKey_J, true);
			Frames(1);
			Harness.SetKey(ImGuiKey_J, false);
			Harness.SetKey(ImGuiKey_LeftCtrl, false);
			Harness.SetKey(ImGuiMod_Ctrl, false);
			Frames(2);
		}

		void PressEscape()
		{
			Harness.SetKey(ImGuiKey_Escape, true);
			Frames(1);
			Harness.SetKey(ImGuiKey_Escape, false);
			Frames(2);
		}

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
		CHECK_FALSE(JointConnectMenu::CheckSelection(context, true).has_value());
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

		// A selection the command would refuse: the popup says why and offers no joint.
		const UUID marker = *UUIDFromJson(editor.Run("entity.create", { { "name", "Marker" } })["id"]);
		context.SetSelection({ marker });
		editor.PressConnectMenuKey();
		CHECK(editor.Probe("ViewportConnectMenu.Problem").Text == "'Marker' owns no body: give it a Rigid Body or a collider first");
		CHECK_FALSE(UI::ItemProbe::Find("ViewportConnectMenu.Slider").has_value());
		editor.PressEscape();

		context.SetSelection({ editor.Door });
		editor.PressConnectMenuKey();
		CHECK_FALSE(UI::ItemProbe::Find("ViewportConnectMenu.Problem").has_value());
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

		// Body B's picker: its empty row is what clearing it would hold, the door the joint sits under, not the frame it names.
		editor.Select(joint);
		REQUIRE(editor.Click("Inspector.HingeJoint.BodyB"));
		editor.Frames(2);
		CHECK(editor.Probe("Inspector.HingeJoint.BodyB.PickerNone").Text == "Door (parent)");
		editor.PressEscape();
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

	TEST_CASE("While the game runs, a door that stops short of its hinge's target names what it stands against")
	{
		JointEditor editor;
		const UUID gate = editor.Create("Gate", { 5.0, 1.0, 0.0 }, "Dynamic");
		const UUID joint = *UUIDFromJson(editor.Run("physics.connect", { { "entities", { UUIDToJson(gate) } }, { "type", "Hinge" },
			{ "pivot", { 5.5, 1.0, 0.0 } }, { "properties", { { "UseSpring", true }, { "TargetAngle", 95.0 }, { "SpringStiffness", 1.5 },
			{ "SpringDamping", 1.0 } } } })["id"]);
		// The gate's far edge sweeps toward +Z and meets the wall on its way.
		const UUID post = editor.Create("Hall South 2", { 4.4, 1.0, 1.2 }, nullptr);
		editor.Run("play.start");
		editor.Select(joint);
		// While it is under way the line has its room already: it moves nothing when it comes and when it goes.
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.HingeJoint.Live.Held").has_value());
		const auto measure = [&editor]()
		{
			return std::vector<float> { editor.Probe("Inspector.HingeJoint.Live.Break").Min.y, editor.Probe("Inspector.HingeJoint.UseLimits").Min.y };
		};
		const std::vector<float> places = measure();
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Inspector.HingeJoint.Live.Held").has_value(); }));
		CHECK(measure() == places);
		const nlohmann::json running = editor.Run("physics.jointState", { { "entities", { UUIDToJson(joint) } } })["joints"][0]["running"];
		CHECK(running["heldBy"] == UUIDToJson(post));
		CHECK(running["target"].get<float>() == doctest::Approx(95.0f));
		const float value = running["value"].get<float>();
		CHECK(value > 5.0f);
		CHECK(value < 90.0f);
		editor.Frames(1);
		CHECK(editor.Probe("Inspector.HingeJoint.Live.Held").Text == fmt::format("Held at {:.0f} of 95 degrees by 'Hall South 2'", value));
		// The gate itself, which a click in the Scene view selects, says it too; the wall it stands against says nothing.
		const std::string held = "Inspector.RigidBody.Held." + joint.ToString();
		editor.Select(gate);
		CHECK(editor.Probe(held).Text.starts_with("Held at "));
		CHECK(editor.Probe(held).Text.ends_with(" of 95 degrees by 'Hall South 2'"));
		REQUIRE(editor.Click(held));
		editor.Frames(2);
		CHECK(editor.Context().GetPrimarySelection().GetUUID() == post);
		CHECK_FALSE(UI::ItemProbe::Find(held).has_value());
		editor.Select(joint);

		// Clicking it leads to what is in the way.
		REQUIRE(editor.Click("Inspector.HingeJoint.Live.Held"));
		editor.Frames(2);
		CHECK(editor.Context().GetPrimarySelection().GetUUID() == post);
		editor.Select(joint);

		// The way free, the door opens and the line goes.
		editor.Run("entity.delete", { { "entities", { UUIDToJson(post) } } });
		REQUIRE(editor.FramesUntil([]() { return !UI::ItemProbe::Find("Inspector.HingeJoint.Live.Held").has_value(); }));
		CHECK(measure() == places);
		editor.Run("play.stop");
	}

	TEST_CASE("A body two joints hold says of each what holds it, by the joint's name; a wall whose child is a hinge says nothing")
	{
		JointEditor editor;
		// The gate hangs in a post and carries a flap, with both hinges as its children; a second door hangs in a wall, its hinge the wall's child.
		const UUID post = editor.Create("Post", { 6.6, 1.0, 0.0 }, "Static");
		const UUID gate = editor.Create("Gate", { 5.0, 1.0, 0.0 }, "Dynamic");
		const UUID flap = editor.Create("Flap", { 3.95, 1.0, 0.0 }, "Dynamic");
		const UUID wall = editor.Create("Wall", { 1.6, 1.0, 20.0 }, "Static");
		const UUID door = editor.Create("Second Door", { 0.0, 1.0, 20.0 }, "Dynamic");
		const auto hinge = [&editor](const char* name, UUID parent, const nlohmann::json& pivot, UUID a, UUID b)
		{
			const nlohmann::json drive = { { "BodyA", UUIDToJson(a) }, { "BodyB", UUIDToJson(b) }, { "UseSpring", true }, { "TargetAngle", 95.0 },
				{ "SpringStiffness", 1.5 }, { "SpringDamping", 1.0 } };
			return editor.CreateChild(name, parent, { { "Transform", { { "Translation", pivot } } }, { "HingeJoint", drive } });
		};
		const UUID outer = hinge("Outer", gate, { 0.5, 0.0, 0.0 }, post, gate);
		const UUID inner = hinge("Inner", gate, { -0.5, 0.0, 0.0 }, gate, flap);
		const UUID lone = hinge("Lone", wall, { -1.1, 0.0, 0.0 }, wall, door);
		editor.Create("In The Way", { 4.4, 1.0, 1.4 }, nullptr);
		editor.Create("In The Flap's Way", { 3.4, 1.0, 1.4 }, nullptr);
		editor.Create("In The Door's Way", { -0.6, 1.0, 21.4 }, nullptr);
		editor.Run("play.start");
		const auto key = [](UUID joint) { return "Inspector.RigidBody.Held." + joint.ToString(); };
		editor.Select(gate);
		REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find(key(outer)).has_value() || UI::ItemProbe::Find(key(inner)).has_value(); }));
		for (const auto& [joint, name] : { std::pair(outer, "Outer: Held at "), std::pair(inner, "Inner: Held at ") })
		{
			if (const std::optional<UI::ItemProbe::Item> held = UI::ItemProbe::Find(key(joint)))
				CHECK_MESSAGE(held->Text.starts_with(name), held->Text);
		}
		// The wall never moves: no joint holds it, though its own hinge is held.
		REQUIRE(editor.FramesUntil([&]() { return !editor.Run("physics.jointState", { { "entities", { UUIDToJson(lone) } } })["joints"][0]["running"]["heldBy"].is_null(); }));
		editor.Select(wall);
		CHECK_FALSE(UI::ItemProbe::Find(key(lone)).has_value());
		editor.Run("play.stop");
	}

	TEST_CASE("A door that is its hinge's Body A names what it stands against, never the frame it hangs in and touches")
	{
		JointEditor editor;
		const UUID jamb = editor.Create("Jamb", { 6.05, 1.0, 0.0 }, "Static");
		const UUID gate = editor.Create("Gate", { 5.0, 1.0, 0.0 }, "Dynamic");
		editor.Run("component.set", { { "entity", UUIDToJson(jamb) }, { "component", "Transform" }, { "values", { { "Scale", { 0.12, 1.0, 0.12 } } } } });
		const UUID joint = *UUIDFromJson(editor.Run("entity.create", { { "name", "Hinge" }, { "components", { { "Transform",
			{ { "Translation", { 5.5, 1.0, 0.0 } } } }, { "HingeJoint", { { "BodyA", UUIDToJson(gate) }, { "BodyB", UUIDToJson(jamb) }, { "CollideConnected", true },
			{ "UseSpring", true }, { "TargetAngle", -95.0 }, { "SpringStiffness", 1.5 }, { "SpringDamping", 1.0 } } } } } })["id"]);
		const UUID post = editor.Create("Post", { 4.4, 1.0, 1.2 }, nullptr);
		editor.Run("play.start");
		editor.Select(joint);
		nlohmann::json running;
		REQUIRE(editor.FramesUntil([&]()
		{
			running = editor.Run("physics.jointState", { { "entities", { UUIDToJson(joint) } } })["joints"][0]["running"];
			return !running["heldBy"].is_null();
		}));
		CHECK(running["heldBy"] == UUIDToJson(post));
		editor.Run("play.stop");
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
		// What the view draws follows (ViewportRenderer: MakeViewGizmoSettings).
		CHECK_FALSE(MakeViewGizmoSettings(viewport.GetView(1).GetSettings(), {}).Joints);
		editor.Run("viewport.setSettings", { { "joints", true } });
		CHECK(viewport.GetView(1).GetSettings().ShowJoints);

		// Joints are gizmos: without Gizmos the item is disabled rather than toggling nothing.
		editor.Run("viewport.setSettings", { { "sceneGizmos", false } });
		REQUIRE(editor.Click("Viewport.Label.1"));
		editor.Frames(1);
		CHECK_FALSE(editor.Probe("Viewport.ViewMenu.1.Joints").Enabled);
		CHECK(editor.Probe("Viewport.ViewMenu.1.Gizmos").Enabled);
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
		// The body under which the joints sit keeps its own icon (its mesh's), and so does a body that carries a joint itself.
		const std::string_view doorIcon = UI::GetEntityIcon(scene.GetRegistry(), editor.Get(editor.Door).GetHandle());
		CHECK(doorIcon == Icons::Box);
		editor.Run("component.add", { { "entity", UUIDToJson(editor.Door) }, { "component", "HingeJoint" } });
		CHECK(std::string_view(UI::GetEntityIcon(scene.GetRegistry(), editor.Get(editor.Door).GetHandle())) == doorIcon);
		// A body without a mesh reads as a body, a joint on it or not.
		const UUID weight = *UUIDFromJson(editor.Run("entity.create", { { "name", "Weight" }, { "components", { { "RigidBody", nlohmann::json::object() },
			{ "HingeJoint", nlohmann::json::object() } } } })["id"]);
		CHECK(std::string_view(UI::GetEntityIcon(scene.GetRegistry(), editor.Get(weight).GetHandle())) == Icons::Weight);
		// Several joint components: the icon of the one physics simulates, the first in its order (Hinge before Slider).
		const UUID both = editor.CreateChild("Both", editor.Frame, { { "SliderJoint", nlohmann::json::object() }, { "HingeJoint", nlohmann::json::object() } });
		CHECK(std::string_view(UI::GetEntityIcon(scene.GetRegistry(), editor.Get(both).GetHandle())) == Icons::DoorOpen);
	}

	TEST_CASE("The Entity menu connects too, and Connect is disabled with the command's own reason")
	{
		JointEditor editor;
		EditorContext& context = editor.Context();
		context.SetSelection({});
		CHECK(JointConnectMenu::CheckSelection(context, false) == std::optional<std::string>("Select the bodies to connect: the last one selected is the one "
			"the others hang from"));

		// Two static bodies: what physics.connect refuses, before choosing a joint.
		const UUID post = editor.Create("Post", { 3.0, 1.0, 0.0 }, "Static");
		context.SetSelection({ editor.Frame, post });
		editor.Frames(2);
		REQUIRE(editor.Click("Menu.Entity"));
		editor.Frames(2);
		CHECK_FALSE(editor.Probe("Menu.Entity.Connect").Enabled);
		CHECK(editor.Probe("Menu.Entity.Connect").Text.find("'Post' and 'Frame' are both static or kinematic") != std::string::npos);
		editor.PressEscape();

		// Four links, one of them without a body: the chain's reason is that one, not a count.
		const UUID marker = *UUIDFromJson(editor.Run("entity.create", { { "name", "Marker" } })["id"]);
		context.SetSelection({ marker, editor.Door, editor.Frame, post });
		editor.Frames(2);
		REQUIRE(editor.Click("Menu.Entity"));
		editor.Frames(2);
		CHECK(editor.Probe("Menu.Entity.Connect.Chain").Text.find("'Marker' owns no body") != std::string::npos);
		editor.PressEscape();

		context.SetSelection({ editor.Door });
		editor.Frames(2);
		REQUIRE(editor.Click("Menu.Entity"));
		editor.Frames(1);
		REQUIRE(editor.Click("Menu.Entity.Connect"));
		editor.Frames(1);
		REQUIRE(editor.Click("Menu.Entity.Connect.Fixed"));
		editor.Frames(2);
		const Entity joint = context.GetPrimarySelection();
		REQUIRE(joint);
		CHECK(joint.HasComponent<FixedJointComponent>());
		CHECK(joint.GetParent().GetUUID() == editor.Door);
	}

	TEST_CASE("A joint's Inspector names what an empty Body B holds: the body above, or the entity itself; several joints say which one is simulated")
	{
		JointEditor editor;
		EditorContext& context = editor.Context();
		// Under an empty child of the door: the door, above.
		const UUID holder = editor.CreateChild("Holder", editor.Door);
		const UUID above = editor.CreateChild("Hinge Joint", holder, { { "HingeJoint", nlohmann::json::object() } });
		editor.Select(above);
		CHECK(editor.Probe("Inspector.HingeJoint.BodyB").Text == "Door (above)");
		// Select on an empty Body B selects the body it stands for.
		REQUIRE(editor.Probe("Inspector.HingeJoint.BodyB.Select").Enabled);
		REQUIRE(editor.Click("Inspector.HingeJoint.BodyB.Select"));
		editor.Frames(2);
		CHECK(context.GetPrimarySelection().GetUUID() == editor.Door);

		// On the body itself; naming the body as Body A too is the body to itself.
		editor.Run("component.add", { { "entity", UUIDToJson(editor.Door) }, { "component", "HingeJoint" }, { "values", { { "BodyA", UUIDToJson(editor.Door) } } } });
		editor.Select(editor.Door);
		CHECK(editor.Probe("Inspector.HingeJoint.BodyB").Text == "Door (this entity)");
		CHECK(editor.Probe("Inspector.HingeJoint.Problem").Text.find("connects a body to itself") != std::string::npos);

		// Two joint components: the first in physics' order is simulated, the other says it is not.
		const UUID both = editor.CreateChild("Both", editor.Door, { { "SliderJoint", nlohmann::json::object() }, { "HingeJoint", nlohmann::json::object() } });
		editor.Select(both);
		CHECK(editor.Probe("Inspector.HingeJoint.Problem").Text.starts_with("Physics simulates this joint only"));
		CHECK(editor.Probe("Inspector.SliderJoint.Problem").Text == "Not simulated: physics simulates only this entity's Hinge Joint (move this joint to an "
			"entity of its own).");
		CHECK(editor.Run("physics.jointState", { { "entities", { UUIDToJson(both) } } })["joints"][0]["problem"].get<std::string>().find("only the first") !=
			std::string::npos);
	}

	TEST_CASE("Under a scaled body a joint's Inspector says where it sits in the world")
	{
		JointEditor editor;
		// A door stretched from a unit cube, as primitives are: the joint's Transform is in its stretched space.
		editor.Run("component.set", { { "entities", { UUIDToJson(editor.Door) } }, { "component", "Transform" }, { "values", { { "Scale", { 1.0, 2.0, 0.08 } } } } });
		const UUID joint = *UUIDFromJson(editor.Run("physics.connect", { { "entities", { UUIDToJson(editor.Door) } }, { "type", "Hinge" },
			{ "pivot", { 0.5, 1.5, 0.0 } } })["id"]);
		editor.Select(joint);
		const std::string note = editor.Probe("Inspector.HingeJoint.Scaled").Text;
		CHECK(note.find("'Door' is scaled (1, 2, 0.08)") != std::string::npos);
		CHECK(note.find("(0.50, 1.50, 0.00) m") != std::string::npos);
		CHECK(note.find("local Y along (0.00, 1.00, 0.00)") != std::string::npos);
		// Not under a body of scale 1.
		const UUID lamp = editor.Create("Lamp", { -2.0, 2.0, 0.0 }, "Dynamic");
		editor.Select(*UUIDFromJson(editor.Run("physics.connect", { { "entities", { UUIDToJson(lamp) } }, { "type", "Ball" } })["id"]));
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.BallJoint.Scaled").has_value());
	}

	TEST_CASE("While playing, joint readings are in degrees, only of held joints; a waiting joint says why; break and repair refuse what they cannot do")
	{
		JointEditor editor;
		EditorContext& context = editor.Context();
		const UUID plank = editor.Create("Plank", { 3.0, 1.0, 0.0 }, "Dynamic");
		const UUID lamp = editor.Create("Lamp", { -2.0, 3.0, 0.0 }, "Dynamic");
		const UUID hinge = *UUIDFromJson(editor.Run("physics.connect", { { "entities", { UUIDToJson(editor.Door) } }, { "type", "Hinge" },
			{ "pivot", { 0.5, 1.0, 0.0 } }, { "properties", { { "UseMotor", true }, { "MotorSpeed", 90.0 }, { "MaxMotorTorque", 100000.0 } } } })["id"]);
		const UUID weld = *UUIDFromJson(editor.Run("physics.connect", { { "entities", { UUIDToJson(plank) } }, { "type", "Fixed" } })["id"]);
		const UUID off = *UUIDFromJson(editor.Run("physics.connect", { { "entities", { UUIDToJson(lamp) } }, { "type", "Ball" },
			{ "properties", { { "Enabled", false } } } })["id"]);
		const UUID bad = editor.CreateChild("Bad Joint", editor.Frame, { { "HingeJoint", nlohmann::json::object() } });
		editor.Run("play.start");
		editor.Frames(30);

		// The hinge's motor turned it about 45 degrees in half a second: its reading is in degrees, its bodies the world and the door.
		const nlohmann::json running = editor.Run("physics.jointState", { { "entities", { UUIDToJson(hinge) } } })["joints"][0]["running"];
		CHECK(running["state"] == "active");
		CHECK(running["bodyA"].is_null());
		CHECK(running["bodyB"] == UUIDToJson(editor.Door));
		CHECK(running["value"].get<float>() > 10.0f);
		CHECK(running["value"].get<float>() < 90.0f);
		CHECK(running["speed"].get<float>() > 30.0f);
		CHECK(running["force"].size() == 3);
		CHECK(running["torque"].size() == 3);
		editor.Select(hinge);
		CHECK(editor.Probe("Inspector.HingeJoint.Live.Value").Text.ends_with("\xC2\xB0"));
		CHECK(editor.Probe("Inspector.HingeJoint.Live.Speed").Text.ends_with("\xC2\xB0/s"));

		// A weld has no coordinate; a disabled ball reads nothing; a hinge on the static frame alone waits and says why.
		editor.Select(weld);
		CHECK(editor.Probe("Inspector.FixedJoint.Live.State").Text == "Active");
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.FixedJoint.Live.Value").has_value());
		editor.Select(off);
		CHECK(editor.Probe("Inspector.BallJoint.Live.State").Text == "Disabled");
		CHECK(editor.Probe("Inspector.BallJoint.Live.Force").Text == "\xE2\x80\x93");
		CHECK(editor.Probe("Inspector.BallJoint.Live.Value").Text == "\xE2\x80\x93");
		editor.Select(bad);
		CHECK(editor.Probe("Inspector.HingeJoint.Live.State").Text == "Waiting");
		CHECK(editor.Probe("Inspector.HingeJoint.Problem").Text.find("is not a dynamic body") != std::string::npos);

		// Break and repair refuse an entity without a joint, a joint that is not active or not broken.
		EditorCommandResult result = editor.Try("physics.breakJoint", { { "entity", UUIDToJson(editor.Door) } });
		CHECK(result.ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(result.Error.find("has no joint component") != std::string::npos);
		result = editor.Try("physics.repairJoint", { { "entity", UUIDToJson(hinge) } });
		CHECK_FALSE(result.Success);
		CHECK(result.Error.find("is not broken") != std::string::npos);
		result = editor.Try("physics.breakJoint", { { "entity", UUIDToJson(bad) } });
		CHECK_FALSE(result.Success);
		CHECK(result.Error.find("is not active") != std::string::npos);
		editor.Run("physics.breakJoint", { { "entity", UUIDToJson(hinge) } });
		editor.Select(hinge);
		CHECK(editor.Probe("Inspector.HingeJoint.Live.State").Text == "Broken");
		CHECK(editor.Probe("Inspector.HingeJoint.Live.Value").Text == "\xE2\x80\x93");
		CHECK(editor.Probe("Inspector.HingeJoint.Live.Torque").Text == "\xE2\x80\x93");

		// Connected while paused, a joint waits for physics' next step: the scene has physics.
		editor.Run("play.pause", { { "paused", true } });
		const nlohmann::json made = editor.Run("physics.connect", { { "entities", { UUIDToJson(plank) } }, { "type", "Slider" } });
		CHECK(made.contains("warning")); // The running copy only
		const UUID slider = *UUIDFromJson(made["id"]);
		editor.Select(slider);
		CHECK(editor.Probe("Inspector.SliderJoint.Live.State").Text == "Waiting");
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.SliderJoint.Problem").has_value());
		editor.Run("play.stop");
		editor.Frames(2);
		CHECK_FALSE(context.GetActiveScene()->GetEntityByUUID(slider));
		CHECK(context.GetActiveScene()->GetEntityByUUID(hinge));
	}
}
