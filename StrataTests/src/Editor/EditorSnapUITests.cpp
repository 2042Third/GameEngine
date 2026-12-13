#include <doctest/doctest.h>

#include "Editor/EditorCamera.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/ViewportRenderer.h"
#include "Editor/ViewportToolSettings.h"
#include "Panels/ViewportPanel.h"
#include "Panels/ViewportResizeTool.h"
#include "Panels/ViewportTool.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Math/Math.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <imgui.h>
#include <ImGuizmo.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>

using namespace Strata;
using namespace Strata::Tests;

// Snapping onto vertices while moving and resizing, driven through real ImGui input in the editor's Scene view.
namespace
{

	// Two unit cubes, "Moved" at the editor camera's target (selected) and "Other" 3 m along X, seen from the front and above,
	// with snapping on to vertices only.
	class SnapRig
	{
	public:
		SnapRig()
			: m_Editor(ImGuiHarness::Specification { ImVec2(1920.0f, 1080.0f), 1.0f }, WithFeatureProject("EditorSnap"))
		{
			m_Editor.Frames(2);
			m_Center = m_Editor.Context().GetViewport().GetCamera().GetTarget();
			m_Moved = CreateCube("Moved", m_Center);
			m_Other = CreateCube("Other", m_Center + glm::vec3(3.0f, 0.0f, 0.0f));
			m_Editor.Run("selection.set", { { "entities", { UUIDToJson(m_Moved) } } });
			m_Panel = m_Editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
			REQUIRE(m_Panel);
			EditorCamera& camera = m_Editor.Context().GetViewport().GetCamera();
			camera.SetTarget(m_Center + glm::vec3(1.5f, 0.0f, 0.0f));
			camera.SetOrientation(20.0f, -25.0f);
			camera.SetDistance(9.0f);
			m_Editor.Run("viewport.setSettings", { { "snap", true }, { "snapTo", { "Vertex" } } });
			m_Editor.Frames(3);
			m_Editor.Context().GetUndoStack().Clear();
		}

		HarnessEditor& GetEditor() { return m_Editor; }
		EditorContext& GetContext() { return m_Editor.Context(); }
		Scene& GetScene() { return *m_Editor.Context().GetActiveScene(); }
		Entity GetMoved() { return GetScene().GetEntityByUUID(m_Moved); }
		Entity GetOther() { return GetScene().GetEntityByUUID(m_Other); }
		const glm::vec3& GetCenter() const { return m_Center; }
		ViewportPanel& GetPanel() { return *m_Panel; }

		// The other cube's top corner nearest the camera: the target the tests snap onto.
		glm::vec3 GetTargetCorner()
		{
			const glm::vec3 eye = m_Editor.Context().GetViewport().GetCamera().GetPosition();
			glm::vec3 best(0.0f);
			float nearest = std::numeric_limits<float>::max();
			for (const glm::vec3& corner : GetCorners(GetOther()))
			{
				if (corner.y > m_Center.y && glm::distance(corner, eye) < nearest)
				{
					nearest = glm::distance(corner, eye);
					best = corner;
				}
			}
			return best;
		}

		std::array<glm::vec3, 8> GetCorners(Entity entity)
		{
			const glm::mat4 world = GetScene().GetWorldTransform(entity);
			std::array<glm::vec3, 8> corners;
			for (uint32_t corner = 0; corner < 8; corner++)
			{
				const glm::vec3 local(corner & 1 ? 0.5f : -0.5f, corner & 2 ? 0.5f : -0.5f, corner & 4 ? 0.5f : -0.5f);
				corners[corner] = glm::vec3(world * glm::vec4(local, 1.0f));
			}
			return corners;
		}

		// How far the moved cube's nearest corner is from a point.
		float GetCornerDistance(const glm::vec3& point)
		{
			float best = std::numeric_limits<float>::max();
			for (const glm::vec3& corner : GetCorners(GetMoved()))
				best = std::min(best, glm::distance(corner, point));
			return best;
		}

		glm::vec2 ToScreen(const glm::vec3& point)
		{
			const ViewportImageArea& image = m_Panel->GetImageArea();
			const glm::uvec2 pixels = image.GetPixelSize();
			const std::optional<ViewportView> view = ResolveSceneView(m_Editor.Context(), static_cast<float>(pixels.x) / static_cast<float>(pixels.y));
			REQUIRE(view);
			const glm::vec4 clip = view->Camera.Projection * view->Camera.View * glm::vec4(point, 1.0f);
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return image.Min + glm::vec2((ndc.x * 0.5f + 0.5f) * image.Size.x, (0.5f - ndc.y * 0.5f) * image.Size.y);
		}

		void MoveMouse(const glm::vec2& position, int frames = 1)
		{
			m_Editor.Harness.MoveMouse(ImVec2(position.x, position.y));
			m_Editor.Frames(frames);
		}

		// Moves the mouse in steps from where it is to `to`.
		void MoveMouseTo(const glm::vec2& from, const glm::vec2& to, int steps = 5)
		{
			for (int step = 1; step <= steps; step++)
				MoveMouse(from + (to - from) * (static_cast<float>(step) / static_cast<float>(steps)));
			m_Editor.Frames(1);
		}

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

		void ChooseBlenderKeys()
		{
			m_Editor.Run("preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection },
				{ "value", { { EditorKeymapSettings::c_PresetField, EditorKeymap::c_BlenderPreset } } } });
			m_Editor.Frames(1);
			REQUIRE(m_Editor.Context().GetKeymap().GetPreset() == EditorKeymap::c_BlenderPreset);
		}

		ViewportResizeTool* FindResizeTool()
		{
			for (const Scope<ViewportTool>& tool : m_Panel->GetTools())
			{
				if (ViewportResizeTool* resize = dynamic_cast<ViewportResizeTool*>(tool.get()))
					return resize;
			}
			return nullptr;
		}
	private:
		UUID CreateCube(const std::string& name, const glm::vec3& position)
		{
			const nlohmann::json created = m_Editor.Run("entity.create", { { "name", name }, { "components", {
				{ "Transform", { { "Translation", { position.x, position.y, position.z } } } },
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
			const std::optional<UUID> id = UUIDFromJson(created["id"]);
			REQUIRE(id);
			return *id;
		}
	private:
		HarnessEditor m_Editor;
		ViewportPanel* m_Panel = nullptr;
		glm::vec3 m_Center { 0.0f };
		UUID m_Moved;
		UUID m_Other;
	};

}

TEST_SUITE("Editor.UI.Shaping.Snap")
{
	TEST_CASE("G toward a corner lands the cube's corner on it with a marker and the header naming the vertex; Ctrl turns it off")
	{
		SnapRig rig;
		rig.ChooseBlenderKeys();
		const glm::vec3 target = rig.GetTargetCorner();
		const glm::vec2 start = rig.ToScreen(rig.GetCenter());
		rig.MoveMouse(start, 2);
		rig.Tap(ImGuiKey_G);
		const glm::vec2 near = rig.ToScreen(target) + glm::vec2(3.0f, 2.0f);
		rig.MoveMouseTo(start, near);
		CHECK(rig.GetCornerDistance(target) < 1e-4f);
		const std::optional<UI::ItemProbe::Item> marker = UI::ItemProbe::Find("Viewport.SnapMarker");
		REQUIRE(marker);
		CHECK(marker->Text == "vertex");
		// The marker's ring is on the target.
		const glm::vec2 ring = (glm::vec2(marker->Min.x, marker->Min.y) + glm::vec2(marker->Max.x, marker->Max.y)) * 0.5f;
		CHECK(glm::distance(ring, rig.ToScreen(target)) < 1.0f);
		// Its line starts where the corner that lands there was when the move began.
		const std::optional<UI::ItemProbe::Item> source = UI::ItemProbe::Find("Viewport.SnapMarker.Source");
		REQUIRE(source);
		const glm::vec3 moved = glm::vec3(rig.GetScene().GetWorldTransform(rig.GetMoved())[3]) - rig.GetCenter();
		CHECK(glm::distance(glm::vec2(source->Min.x, source->Min.y), rig.ToScreen(target - moved)) < 1.0f);
		const std::optional<UI::ItemProbe::Item> header = UI::ItemProbe::Find("Viewport.ModalHeader");
		REQUIRE(header);
		CHECK(header->Text.find("| vertex") != std::string::npos);

		// Ctrl held inverts snapping: the cube follows the mouse and no marker shows.
		rig.GetEditor().Harness.SetKey(ImGuiMod_Ctrl, true);
		rig.MoveMouse(near + glm::vec2(1.0f, 0.0f), 2);
		CHECK(rig.GetCornerDistance(target) > 0.01f);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.SnapMarker"));
		rig.GetEditor().Harness.SetKey(ImGuiMod_Ctrl, false);
		rig.MoveMouse(near, 2);
		CHECK(rig.GetCornerDistance(target) < 1e-4f);
		rig.Tap(ImGuiKey_Enter);
		CHECK(rig.GetCornerDistance(target) < 1e-4f);
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 1);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.SnapMarker"));
	}

	TEST_CASE("A gizmo drag of the center handle ends with the cube's corner on the other cube's corner")
	{
		SnapRig rig;
		rig.GetEditor().Run("viewport.setSettings", { { "gizmo", "Translate" }, { "space", "World" } });
		rig.GetEditor().Frames(2);
		const glm::vec3 target = rig.GetTargetCorner();
		// The gizmo's center (its screen-plane handle) is at the cube's origin.
		const glm::vec2 start = rig.ToScreen(rig.GetCenter());
		rig.MoveMouse(start, 3);
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		rig.GetEditor().Frames(1);
		REQUIRE(ImGuizmo::IsUsingAny());
		const glm::vec2 near = rig.ToScreen(target) + glm::vec2(-2.0f, 3.0f);
		rig.MoveMouseTo(start, near, 6);
		CHECK(rig.GetCornerDistance(target) < 1e-4f);
		const std::optional<UI::ItemProbe::Item> marker = UI::ItemProbe::Find("Viewport.SnapMarker");
		REQUIRE(marker);
		CHECK(marker->Text == "vertex");
		const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find("Viewport.GizmoSnap");
		REQUIRE(label);
		CHECK(label->Text == "Snap: vertex");
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		rig.GetEditor().Frames(2);
		CHECK(rig.GetCornerDistance(target) < 1e-4f);
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 1);
	}

	TEST_CASE("A Resize face dragged toward a vertex stops where the vertex lies along its axis, the read-out naming it")
	{
		SnapRig rig;
		rig.GetEditor().Run("viewport.setSettings", { { "gizmo", "Resize" } });
		rig.GetEditor().Frames(3);
		ViewportResizeTool* tool = rig.FindResizeTool();
		REQUIRE(tool);
		REQUIRE(tool->IsEnabled());
		const ViewportResizeTool::Handle* handle = nullptr;
		for (const ViewportResizeTool::Handle& candidate : tool->GetHandles())
		{
			if (candidate.Axis == 0 && candidate.Side == BoxResize::Side::Max)
				handle = &candidate;
		}
		REQUIRE(handle);
		const glm::vec2 start = handle->Screen;
		const glm::vec3 target = rig.GetTargetCorner();
		rig.MoveMouse(start, 2);
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		rig.GetEditor().Frames(1);
		REQUIRE(tool->IsActive());
		rig.MoveMouseTo(start, rig.ToScreen(target) + glm::vec2(2.0f, 2.0f));
		CHECK(tool->GetReadout().ends_with("| vertex"));
		REQUIRE(UI::ItemProbe::Find("Viewport.SnapMarker"));
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		rig.GetEditor().Frames(2);
		// The +X face at the corner's X, the -X face where it was.
		const glm::mat4 world = rig.GetScene().GetWorldTransform(rig.GetMoved());
		const float maxX = glm::vec3(world * glm::vec4(0.5f, 0.0f, 0.0f, 1.0f)).x;
		const float minX = glm::vec3(world * glm::vec4(-0.5f, 0.0f, 0.0f, 1.0f)).x;
		CHECK(maxX == doctest::Approx(target.x).epsilon(1e-5));
		CHECK(minX == doctest::Approx(rig.GetCenter().x - 0.5f).epsilon(1e-5));
	}

	TEST_CASE("The snap menu turns targets on and off, keeps one step, and sets the base and alignment")
	{
		SnapRig rig;
		ViewportToolSettings& tools = rig.GetContext().GetViewport().GetToolSettings();
		HarnessEditor& editor = rig.GetEditor();
		REQUIRE(editor.Click("Toolbar.SnapSteps"));
		REQUIRE(editor.Click("Toolbar.SnapTo.Edge"));
		CHECK(tools.SnapTo == SnapTargets { SnapTarget::Vertex, SnapTarget::Edge });
		REQUIRE(editor.Click("Toolbar.SnapTo.Grid"));
		CHECK(tools.SnapTo == SnapTargets { SnapTarget::Grid, SnapTarget::Vertex, SnapTarget::Edge });
		REQUIRE(editor.Click("Toolbar.SnapTo.Increment"));
		CHECK(tools.SnapTo == SnapTargets { SnapTarget::Increment, SnapTarget::Vertex, SnapTarget::Edge });
		REQUIRE(editor.Click("Toolbar.SnapBase.Active"));
		CHECK(tools.SnapWith == SnapBase::Active);
		REQUIRE(editor.Click("Toolbar.AlignToSurface"));
		CHECK(tools.AlignToSurface);
		// The last target is never turned off: the set keeps one.
		REQUIRE(editor.Click("Toolbar.SnapTo.Vertex"));
		REQUIRE(editor.Click("Toolbar.SnapTo.Edge"));
		CHECK(tools.SnapTo == SnapTargets { SnapTarget::Increment });
		REQUIRE(editor.Click("Toolbar.SnapTo.Increment"));
		CHECK(tools.SnapTo == SnapTargets { SnapTarget::Increment });
		// Without element targets, the base and alignment are not offered, nor a step of None (nothing would snap).
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Toolbar.SnapBase.Closest"));
		REQUIRE(UI::ItemProbe::Find("Toolbar.SnapTo.None"));
		CHECK_FALSE(UI::ItemProbe::Find("Toolbar.SnapTo.None")->Enabled);
		// With an element ticked, None drops the step: moves follow the mouse until an element is near.
		REQUIRE(editor.Click("Toolbar.SnapTo.Vertex"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Toolbar.SnapTo.None")->Enabled);
		REQUIRE(editor.Click("Toolbar.SnapTo.None"));
		CHECK(tools.SnapTo == SnapTargets { SnapTarget::Vertex });
		REQUIRE(editor.Click("Toolbar.SnapTo.Grid"));
		CHECK(tools.SnapTo == SnapTargets { SnapTarget::Grid, SnapTarget::Vertex });
		// Ticked elements do nothing while the magnet is off: the menu says so.
		CHECK(tools.Snap);
		CHECK_FALSE(UI::ItemProbe::Find("Toolbar.SnapOff"));
		tools.Snap = false;
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Toolbar.SnapOff"));
	}
}
