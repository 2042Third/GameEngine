#include <doctest/doctest.h>

#include "Editor/EditorCamera.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Panels/ViewportPanel.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/KeymapInput.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Input/InputNames.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	std::string Print(std::string_view text)
	{
		const std::optional<KeyChord> chord = KeyChord::Parse(text);
		return chord ? chord->ToString() : std::string("<invalid>");
	}

	std::string ParseError(std::string_view text)
	{
		std::string error;
		CHECK_FALSE(KeyChord::Parse(text, &error).has_value());
		return error;
	}

	// The Scene view of an editor at 1920 x 1080 in a new project (whose example script no scene uses, so Play builds
	// nothing) with an entity at the camera's target, its image hovered away from the entity's gizmo, and keys and drags as a
	// person gives them.
	class ViewportKeys
	{
	public:
		ViewportKeys()
			: m_Editor(ImGuiHarness::Specification { ImVec2(1920.0f, 1080.0f), 1.0f })
		{
			m_Editor.Frames(1);
			const std::filesystem::path directory = CreateTemporaryDirectory("EditorKeymap") / "Keys";
			m_Editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Keys" }, { "template", "basic3d" } });
			m_Editor.Frames(2);
			const glm::vec3 target = GetCamera().GetTarget();
			const nlohmann::json created = m_Editor.Run("entity.create", { { "name", "KeymapTarget" },
				{ "components", { { "Transform", { { "Translation", { target.x, target.y, target.z } } } } } } });
			m_Entity = created["id"];
			m_Editor.Run("selection.set", { { "entities", nlohmann::json::array({ m_Entity }) } });
			m_Panel = m_Editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
			REQUIRE(m_Panel);
			m_Editor.Frames(2);
			Hover();
		}

		HarnessEditor& GetEditor() { return m_Editor; }
		EditorContext& GetContext() { return m_Editor.Context(); }
		EditorCamera& GetCamera() { return m_Editor.Context().GetViewport().GetCamera(); }
		const nlohmann::json& GetEntity() const { return m_Entity; }

		// A point of the image a fifth in from its top left: on the image, off the gizmo at its center.
		ImVec2 GetPoint() const
		{
			const ViewportImageArea& image = m_Panel->GetImageArea();
			return ImVec2(image.Min.x + image.Size.x * 0.2f, image.Min.y + image.Size.y * 0.2f);
		}

		void Hover()
		{
			m_Editor.Harness.MoveMouse(GetPoint());
			m_Editor.Frames(2);
		}

		// Presses and releases a key, with modifiers held around it.
		void Tap(ImGuiKey key, std::initializer_list<ImGuiKey> modifiers = {})
		{
			for (ImGuiKey modifier : modifiers)
				m_Editor.Harness.SetKey(modifier, true);
			m_Editor.Harness.SetKey(key, true);
			m_Editor.Frames(1);
			m_Editor.Harness.SetKey(key, false);
			for (ImGuiKey modifier : modifiers)
				m_Editor.Harness.SetKey(modifier, false);
			m_Editor.Frames(2);
		}

		// Presses the button on the image, moves the mouse in three steps and releases it; `during` runs with the button held.
		void Drag(ImGuiMouseButton button, const std::function<void()>& during = {})
		{
			const ImVec2 from = GetPoint();
			m_Editor.Harness.MoveMouse(from);
			m_Editor.Frames(1);
			m_Editor.Harness.SetMouseButton(button, true);
			m_Editor.Frames(1);
			for (int step = 1; step <= 3; step++)
			{
				m_Editor.Harness.MoveMouse(ImVec2(from.x + 12.0f * static_cast<float>(step), from.y + 8.0f * static_cast<float>(step)));
				m_Editor.Frames(1);
			}
			if (during)
				during();
			m_Editor.Harness.SetMouseButton(button, false);
			m_Editor.Frames(2);
			Hover();
		}

		size_t CountEntities()
		{
			return m_Editor.Context().GetActiveScene()->GetAllEntitiesWith<IDComponent>().size();
		}
	private:
		HarnessEditor m_Editor;
		nlohmann::json m_Entity;
		ViewportPanel* m_Panel = nullptr;
	};

}

TEST_SUITE("Editor.Keymap")
{
	TEST_CASE("Chords read and print as menus show them")
	{
		CHECK(Print("Ctrl+Shift+Z") == "Ctrl+Shift+Z");
		CHECK(Print("shift+ctrl+z") == "Ctrl+Shift+Z");
		CHECK(Print("Super+Alt+Shift+Ctrl+F5") == "Ctrl+Shift+Alt+Super+F5");
		CHECK(Print("F2") == "F2");
		CHECK(Print("Delete") == "Delete");
		CHECK(Print("Left") == "Left");
		CHECK(Print("KPDecimal") == "KPDecimal");
		CHECK(Print("Alt+LeftDrag") == "Alt+LeftDrag");
		CHECK(Print("middledrag") == "MiddleDrag");
		CHECK(Print("RightMouse") == "RightMouse");
		CHECK(Print("Wheel") == "Wheel");
		CHECK(Print("Ctrl+Wheel") == "Ctrl+Wheel");

		const std::optional<KeyChord> redo = KeyChord::Parse("Ctrl+Shift+Z");
		REQUIRE(redo);
		CHECK(*redo == KeyChord::FromKey(Key::Z, KeyModifier::Ctrl | KeyModifier::Shift));
		CHECK(KeyChord::Parse("Alt+LeftDrag") == KeyChord::FromMouseDrag(Mouse::ButtonLeft, KeyModifier::Alt));
		CHECK(KeyChord::Parse("MiddleMouse") == KeyChord::FromMouseButton(Mouse::ButtonMiddle));
		CHECK(KeyChord::Parse("Wheel") == KeyChord::FromWheel());
		// "Left" alone is the arrow key, never the mouse button.
		CHECK(KeyChord::Parse("Left") == KeyChord::FromKey(Key::Left));

		// Every key InputNames names reads back as itself, with and without modifiers.
		for (int code = 0; code <= 400; code++)
		{
			const KeyCode key = static_cast<KeyCode>(code);
			if (!InputNames::GetKeyName(key))
				continue;
			for (uint8_t modifiers : { uint8_t(KeyModifier::None), uint8_t(KeyModifier::Ctrl | KeyModifier::Alt) })
			{
				const KeyChord chord = KeyChord::FromKey(key, modifiers);
				INFO(chord.ToString());
				CHECK(KeyChord::Parse(chord.ToString()) == chord);
			}
		}
	}

	TEST_CASE("Chords that name nothing are refused with the reason")
	{
		CHECK(ParseError("").find("no key") != std::string::npos);
		CHECK(ParseError("Ctrl+").find("no key") != std::string::npos);
		CHECK(ParseError("Hyper+A").find("'Hyper'") != std::string::npos);
		CHECK(ParseError("+A").find("no modifier") != std::string::npos);
		CHECK(ParseError("Ctrl+Ctrl+A").find("twice") != std::string::npos);
		CHECK(ParseError("Ctrl+NoSuchKey").find("'NoSuchKey'") != std::string::npos);
		CHECK(ParseError("ForwardDrag").find("'ForwardDrag'") != std::string::npos);
		CHECK(ParseError("A+Ctrl").find("'A'") != std::string::npos);
		// Without a place for the reason.
		CHECK_FALSE(KeyChord::Parse("Ctrl+").has_value());
	}

	TEST_CASE("Actions bind chords for every preset or one, and lookups follow the active preset")
	{
		EditorKeymap keymap;
		CHECK(keymap.GetPresets() == std::vector<std::string> { "Strata", "Blender" });
		CHECK(keymap.GetPreset() == "Strata");
		REQUIRE(keymap.AddAction("test.run", "Run", KeymapScope::Global));
		CHECK_FALSE(keymap.AddAction("test.run", "Again", KeymapScope::Viewport));
		CHECK_FALSE(keymap.AddAction("", "Empty", KeymapScope::Global));
		CHECK(keymap.FindAction("test.run")->DisplayName == "Run");
		CHECK(keymap.FindAction("test.missing") == nullptr);

		CHECK(keymap.Bind("test.run", KeyChord::FromKey(Key::R, KeyModifier::Ctrl)));
		CHECK_FALSE(keymap.Bind("test.run", KeyChord::FromKey(Key::R, KeyModifier::Ctrl)));
		CHECK_FALSE(keymap.Bind("test.missing", KeyChord::FromKey(Key::R)));
		CHECK_FALSE(keymap.Bind("test.run", KeyChord::FromKey(Key::R), "Maya"));
		CHECK(keymap.GetDisplay("test.run") == "Ctrl+R");
		CHECK(keymap.GetChords("test.run", "Blender").size() == 1);

		// A preset's own chords replace the shared ones there only.
		CHECK(keymap.Bind("test.run", KeyChord::FromKey(Key::F5), "Blender"));
		CHECK(keymap.GetChords("test.run", "Strata").front() == KeyChord::FromKey(Key::R, KeyModifier::Ctrl));
		REQUIRE(keymap.GetChords("test.run", "Blender").size() == 1);
		CHECK(keymap.GetChords("test.run", "Blender").front() == KeyChord::FromKey(Key::F5));
		CHECK(keymap.SetPreset("Blender"));
		CHECK(keymap.GetDisplay("test.run") == "F5");
		CHECK(keymap.GetChords("test.run").front() == KeyChord::FromKey(Key::F5));
		CHECK_FALSE(keymap.SetPreset("Maya"));
		CHECK(keymap.GetPreset() == "Blender");
		CHECK(keymap.GetDisplay("test.missing").empty());
		CHECK(keymap.GetChords("test.missing").empty());
	}

	TEST_CASE("A chord bound twice where both actions can be read is a conflict")
	{
		CHECK(KeymapScopesOverlap(KeymapScope::Viewport, KeymapScope::Viewport));
		CHECK(KeymapScopesOverlap(KeymapScope::Global, KeymapScope::Graph));
		CHECK(KeymapScopesOverlap(KeymapScope::Timeline, KeymapScope::Global));
		CHECK(KeymapScopesOverlap(KeymapScope::Selection, KeymapScope::Viewport));
		CHECK(KeymapScopesOverlap(KeymapScope::Hierarchy, KeymapScope::Selection));
		CHECK_FALSE(KeymapScopesOverlap(KeymapScope::Selection, KeymapScope::Graph));
		CHECK_FALSE(KeymapScopesOverlap(KeymapScope::Viewport, KeymapScope::ViewportFly));
		CHECK_FALSE(KeymapScopesOverlap(KeymapScope::Timeline, KeymapScope::Performance));

		EditorKeymap keymap;
		keymap.AddAction("global.save", "Save", KeymapScope::Global);
		keymap.AddAction("graph.save", "Save Graph", KeymapScope::Graph);
		keymap.AddAction("timeline.delete", "Delete Key", KeymapScope::Timeline);
		keymap.AddAction("graph.delete", "Delete Node", KeymapScope::Graph);
		keymap.Bind("global.save", KeyChord::FromKey(Key::S, KeyModifier::Ctrl));
		keymap.Bind("graph.save", KeyChord::FromKey(Key::S, KeyModifier::Ctrl), "Strata");
		keymap.Bind("graph.save", KeyChord::FromKey(Key::S, KeyModifier::Ctrl | KeyModifier::Alt), "Blender");
		// Delete in two panels that are never read together: no conflict.
		keymap.Bind("timeline.delete", KeyChord::FromKey(Key::Delete));
		keymap.Bind("graph.delete", KeyChord::FromKey(Key::Delete));

		const std::vector<EditorKeymap::Conflict> conflicts = keymap.FindConflicts();
		REQUIRE(conflicts.size() == 1);
		CHECK(conflicts[0].Preset == "Strata");
		CHECK(conflicts[0].First == "global.save");
		CHECK(conflicts[0].Second == "graph.save");
		CHECK(keymap.DescribeConflict(conflicts[0]) == "Strata: Ctrl+S is bound to global.save (global) and graph.save (graph)");
	}

	TEST_CASE("The built-in presets bind every action without a conflict, and differ only in Play")
	{
		const EditorKeymap keymap = EditorKeymap::CreateDefault();
		for (const EditorKeymap::Conflict& conflict : keymap.FindConflicts())
			FAIL_CHECK(keymap.DescribeConflict(conflict));
		CHECK(keymap.GetActions().size() >= 40);
		for (const KeymapAction& action : keymap.GetActions())
		{
			INFO(action.Id);
			CHECK_FALSE(action.DisplayName.empty());
			CHECK_FALSE(keymap.GetChords(action.Id, EditorKeymap::c_StrataPreset).empty());
			const std::span<const KeyChord> strata = keymap.GetChords(action.Id, EditorKeymap::c_StrataPreset);
			const std::span<const KeyChord> blender = keymap.GetChords(action.Id, EditorKeymap::c_BlenderPreset);
			if (action.Id != KeymapActions::c_Play)
				CHECK(std::vector<KeyChord>(strata.begin(), strata.end()) == std::vector<KeyChord>(blender.begin(), blender.end()));
		}

		// Today's keys.
		CHECK(keymap.GetDisplay(KeymapActions::c_Play) == "Ctrl+P");
		CHECK(keymap.GetDisplay(KeymapActions::c_Undo) == "Ctrl+Z");
		CHECK(keymap.GetChords(KeymapActions::c_Redo).size() == 2);
		CHECK(keymap.GetChords(KeymapActions::c_Redo)[1].ToString() == "Ctrl+Shift+Z");
		CHECK(keymap.GetDisplay(KeymapActions::c_Delete) == "Delete");
		CHECK(keymap.GetDisplay(KeymapActions::c_Rename) == "F2");
		CHECK(keymap.GetDisplay(KeymapActions::c_GizmoMove) == "W");
		CHECK(keymap.GetDisplay(KeymapActions::c_Orbit) == "Alt+LeftDrag");
		CHECK(keymap.GetDisplay(KeymapActions::c_Fly) == "RightDrag");
		CHECK(keymap.GetDisplay(KeymapActions::c_Dolly) == "Wheel");
		CHECK(keymap.GetDisplay(KeymapActions::c_ReleaseGameInput) == "Shift+F1");
		CHECK(keymap.GetDisplay(KeymapActions::c_TimelinePreviousFrame) == "Left");
		// Blender's Ctrl+P parents: its preset plays on F5.
		CHECK(keymap.GetChords(KeymapActions::c_Play, EditorKeymap::c_BlenderPreset).front().ToString() == "F5");
	}
}

TEST_SUITE("Editor.UI.Keymap")
{
	TEST_CASE("The Scene view's keys and camera drags do what they did before the keymap")
	{
		ViewportKeys view;
		EditorContext& context = view.GetContext();
		ViewportToolSettings& tools = context.GetViewport().GetToolSettings();
		EditorCamera& camera = view.GetCamera();

		// Q, W, E and R pick the gizmo; with Ctrl held they are other chords.
		view.Tap(ImGuiKey_E);
		CHECK(tools.Gizmo == GizmoOperation::Rotate);
		view.Tap(ImGuiKey_R);
		CHECK(tools.Gizmo == GizmoOperation::Scale);
		view.Tap(ImGuiKey_Q);
		CHECK(tools.Gizmo == GizmoOperation::None);
		view.Tap(ImGuiKey_W);
		CHECK(tools.Gizmo == GizmoOperation::Translate);
		view.Tap(ImGuiKey_E, { ImGuiMod_Alt });
		CHECK(tools.Gizmo == GizmoOperation::Translate);

		// F8 toggles the game camera.
		const bool pilot = context.GetViewport().GetSettings().PilotGameCamera;
		view.Tap(ImGuiKey_F8);
		CHECK(context.GetViewport().GetSettings().PilotGameCamera != pilot);
		view.Tap(ImGuiKey_F8);
		CHECK(context.GetViewport().GetSettings().PilotGameCamera == pilot);

		// Alt+left drag orbits.
		float yaw = camera.GetYaw();
		view.GetEditor().Harness.SetKey(ImGuiMod_Alt, true);
		view.Drag(ImGuiMouseButton_Left);
		view.GetEditor().Harness.SetKey(ImGuiMod_Alt, false);
		view.GetEditor().Frames(1);
		CHECK(camera.GetYaw() != yaw);

		// A middle drag pans.
		const glm::vec3 target = camera.GetTarget();
		view.Drag(ImGuiMouseButton_Middle);
		CHECK(glm::length(camera.GetTarget() - target) > 1e-4f);

		// A right drag looks around, and W held meanwhile flies forward.
		yaw = camera.GetYaw();
		const glm::vec3 position = camera.GetPosition();
		glm::vec3 forward(0.0f);
		glm::vec3 flown(0.0f);
		view.Drag(ImGuiMouseButton_Right, [&]()
		{
			forward = camera.GetForward();
			const glm::vec3 before = camera.GetPosition();
			view.GetEditor().Harness.SetKey(ImGuiKey_W, true);
			view.GetEditor().Frames(3);
			view.GetEditor().Harness.SetKey(ImGuiKey_W, false);
			view.GetEditor().Frames(1);
			flown = camera.GetPosition() - before;
		});
		CHECK(camera.GetYaw() != yaw);
		CHECK(glm::dot(flown, forward) > 0.0f);
		CHECK(camera.GetPosition() != position);

		// The wheel dollies.
		const float distance = camera.GetDistance();
		view.GetEditor().Harness.ScrollMouse(1.0f);
		view.GetEditor().Frames(2);
		CHECK(camera.GetDistance() < distance);

		// F frames the selection, Home the scene.
		camera.SetTarget(camera.GetTarget() + glm::vec3(50.0f, 0.0f, 0.0f));
		view.Tap(ImGuiKey_F);
		const Entity entity = context.GetActiveScene()->GetEntityByUUID(*UUIDFromJson(view.GetEntity()));
		CHECK(glm::length(camera.GetTarget() - entity.GetComponent<TransformComponent>().Translation) < 1.0f);
		camera.SetTarget(camera.GetTarget() + glm::vec3(50.0f, 0.0f, 0.0f));
		const glm::vec3 away = camera.GetTarget();
		view.Tap(ImGuiKey_Home);
		CHECK(camera.GetTarget() != away);
	}

	TEST_CASE("The global and selection shortcuts still edit, and a preset's chords replace them")
	{
		ViewportKeys view;
		EditorContext& context = view.GetContext();
		// A middle click gives the Scene view the keyboard focus without picking.
		view.Drag(ImGuiMouseButton_Middle);
		const size_t entities = view.CountEntities();

		// Ctrl+D duplicates the selection, Ctrl+Z undoes it, Ctrl+Y and Ctrl+Shift+Z redo.
		view.Tap(ImGuiKey_D, { ImGuiMod_Ctrl });
		CHECK(view.CountEntities() == entities + 1);
		view.Tap(ImGuiKey_Z, { ImGuiMod_Ctrl });
		CHECK(view.CountEntities() == entities);
		view.Tap(ImGuiKey_Y, { ImGuiMod_Ctrl });
		CHECK(view.CountEntities() == entities + 1);
		view.Tap(ImGuiKey_Z, { ImGuiMod_Ctrl });
		view.Tap(ImGuiKey_Z, { ImGuiMod_Ctrl, ImGuiMod_Shift });
		CHECK(view.CountEntities() == entities + 1);

		// Delete removes the selection.
		view.GetEditor().Run("selection.set", { { "entities", nlohmann::json::array({ view.GetEntity() }) } });
		view.Tap(ImGuiKey_Delete);
		CHECK(view.CountEntities() == entities);

		// The menus show the active preset's chords; the Blender preset plays on F5, not on Ctrl+P.
		CHECK(std::string(KeymapInput::GetShortcutText(KeymapActions::c_Play)) == "Ctrl+P");
		REQUIRE(context.GetKeymap().SetPreset(EditorKeymap::c_BlenderPreset));
		CHECK(std::string(KeymapInput::GetShortcutText(KeymapActions::c_Play)) == "F5");
		view.Tap(ImGuiKey_P, { ImGuiMod_Ctrl });
		CHECK_FALSE(context.IsPlaying());
		view.Tap(ImGuiKey_F5);
		CHECK(view.GetEditor().FramesUntil([&context]() { return context.IsPlaying(); }));
		view.Tap(ImGuiKey_F5);
		CHECK(view.GetEditor().FramesUntil([&context]() { return !context.IsPlaying(); }));
		REQUIRE(context.GetKeymap().SetPreset(EditorKeymap::c_StrataPreset));
	}
}
