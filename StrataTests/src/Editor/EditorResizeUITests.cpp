#include <doctest/doctest.h>

#include "Editor/EditorCamera.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/ViewportRenderer.h"
#include "Panels/InspectorPanel.h"
#include "Panels/ViewportPanel.h"
#include "Panels/ViewportResizeTool.h"
#include "Panels/ViewportTool.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/TransformDimensions.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Math/Math.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cmath>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// The Resize tool driven through real ImGui input in the editor's Scene view, as a person drags a face of a box.
namespace
{

	// A beam (a box collider, scaled) at the editor camera's target, selected, with the Resize tool turned on by its key.
	class ResizeRig
	{
	public:
		explicit ResizeRig(const glm::vec3& eulerDegrees = glm::vec3(0.0f))
			: m_Editor(ImGuiHarness::Specification { ImVec2(1920.0f, 1080.0f), 1.0f }, WithFeatureProject("EditorShaping"))
		{
			m_Editor.Frames(2);
			m_Center = m_Editor.Context().GetViewport().GetCamera().GetTarget();
			const nlohmann::json created = m_Editor.Run("entity.create", { { "name", "Beam" },
				{ "components", { { "Transform", { { "Translation", { m_Center.x, m_Center.y, m_Center.z } }, { "Scale", { 2.0, 0.5, 0.5 } } } },
					{ "BoxCollider", { { "HalfExtents", { 0.5, 0.5, 0.5 } } } } } } });
			const std::optional<UUID> id = UUIDFromJson(created["id"]);
			REQUIRE(id);
			m_Entity = *id;
			Entity beam = GetEntity();
			beam.GetComponent<TransformComponent>().Rotation = Math::EulerDegreesToQuat(eulerDegrees);
			beam.MarkModified<TransformComponent>();
			m_Editor.Run("selection.set", { { "entities", { created["id"] } } });
			m_Panel = m_Editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
			REQUIRE(m_Panel);
			for (const Scope<ViewportTool>& tool : m_Panel->GetTools())
			{
				if (ViewportResizeTool* resize = dynamic_cast<ViewportResizeTool*>(tool.get()))
					m_Tool = resize;
			}
			REQUIRE(m_Tool);
			m_Editor.Context().GetViewport().GetToolSettings().Snap = false;
			SetView(30.0f, -25.0f);
			MoveMouse(GetImageCenter());
			Tap(ImGuiKey_T);
			REQUIRE(m_Tool->IsEnabled());
			m_Editor.Context().GetUndoStack().Clear();
		}

		HarnessEditor& GetEditor() { return m_Editor; }
		EditorContext& GetContext() { return m_Editor.Context(); }
		ViewportResizeTool& GetTool() { return *m_Tool; }
		Entity GetEntity() { return m_Editor.Context().GetActiveScene()->GetEntityByUUID(m_Entity); }

		void SetView(float yaw, float pitch)
		{
			EditorCamera& camera = m_Editor.Context().GetViewport().GetCamera();
			camera.SetTarget(m_Center);
			camera.SetOrientation(yaw, pitch);
			m_Editor.Frames(2);
		}

		glm::vec2 GetImageCenter() const
		{
			const ViewportImageArea& image = m_Panel->GetImageArea();
			return image.Min + image.Size * 0.5f;
		}

		// Where a point of the world is drawn in the Scene view, computed from the view's camera.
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

		// The world center of a face of the beam's box.
		glm::vec3 GetFace(int axis, float sign)
		{
			glm::vec3 local(0.0f);
			local[axis] = sign * 0.5f;
			return glm::vec3(m_Editor.Context().GetActiveScene()->GetWorldTransform(GetEntity()) * glm::vec4(local, 1.0f));
		}

		float GetSize(int axis) { return glm::length(GetFace(axis, 1.0f) - GetFace(axis, -1.0f)); }

		int FindHandle(int axis, BoxResize::Side side) const
		{
			const std::vector<ViewportResizeTool::Handle>& handles = m_Tool->GetHandles();
			for (size_t index = 0; index < handles.size(); index++)
			{
				if (handles[index].Axis == axis && handles[index].Side == side)
					return static_cast<int>(index);
			}
			FAIL("No handle for the axis");
			return -1;
		}

		const ViewportResizeTool::Handle& GetHandle(int axis, BoxResize::Side side) const { return m_Tool->GetHandles()[static_cast<size_t>(FindHandle(axis, side))]; }

		void MoveMouse(const glm::vec2& position)
		{
			m_Editor.Harness.MoveMouse(ImVec2(position.x, position.y));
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

		// Presses the left button over a handle (after hovering it), and moves the mouse `offset` away from it in steps, the
		// button held; the caller releases it.
		void PressAndDrag(int axis, BoxResize::Side side, const glm::vec2& offset, int steps = 4)
		{
			const glm::vec2 start = GetHandle(axis, side).Screen;
			MoveMouse(start);
			CHECK(m_Tool->GetHoveredHandle() == FindHandle(axis, side));
			m_Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			m_Editor.Frames(1);
			REQUIRE(m_Tool->IsActive());
			for (int step = 1; step <= steps; step++)
				MoveMouse(start + offset * (static_cast<float>(step) / static_cast<float>(steps)));
		}

		void Release()
		{
			m_Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			m_Editor.Frames(2);
		}

		// The screen direction of the face's axis at its handle: moving the mouse along it moves the face along its axis.
		glm::vec2 GetScreenAxis(int axis, BoxResize::Side side)
		{
			const ViewportResizeTool::Handle& handle = GetHandle(axis, side);
			return glm::normalize(ToScreen(handle.Point + handle.Outward * 0.05f) - handle.Screen);
		}

		TransformComponent GetTransform() { return GetEntity().GetComponent<TransformComponent>(); }

		// The vertices the Scene view drew last in a color (all four channels) within `reach` of a point.
		std::vector<ImDrawVert> FindVertices(ImU32 color, const glm::vec2& center, float reach)
		{
			const ImGuiWindow* window = m_Editor.FindPanelWindow(EditorPanels::c_Viewport);
			REQUIRE(window);
			std::vector<ImDrawVert> vertices;
			for (const ImDrawVert& vertex : window->DrawList->VtxBuffer)
			{
				if (vertex.col == color && glm::length(glm::vec2(vertex.pos.x, vertex.pos.y) - center) < reach)
					vertices.push_back(vertex);
			}
			return vertices;
		}

		// How far from a point the farthest of those vertices lies (0 for none).
		float GetDrawnRadius(ImU32 color, const glm::vec2& center, float reach)
		{
			float radius = 0.0f;
			for (const ImDrawVert& vertex : FindVertices(color, center, reach))
				radius = std::max(radius, glm::length(glm::vec2(vertex.pos.x, vertex.pos.y) - center));
			return radius;
		}

		// A box with a cube mesh (what the editor's raycast hits without a GPU) at a point, as large as `scale`.
		UUID CreateWall(const glm::vec3& translation, const glm::vec3& scale)
		{
			const nlohmann::json created = m_Editor.Run("entity.create", { { "name", "Wall" },
				{ "components", { { "Transform", { { "Translation", { translation.x, translation.y, translation.z } }, { "Scale", { scale.x, scale.y, scale.z } } } } } } });
			const std::optional<UUID> id = UUIDFromJson(created["id"]);
			REQUIRE(id);
			Entity wall = m_Editor.Context().GetActiveScene()->GetEntityByUUID(*id);
			wall.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
			wall.MarkModified<MeshRendererComponent>();
			m_Editor.Run("selection.set", { { "entities", { UUIDToJson(m_Entity) } } });
			m_Editor.Frames(2);
			return *id;
		}

		const glm::vec3& GetCenter() const { return m_Center; }
	private:
		HarnessEditor m_Editor;
		ViewportPanel* m_Panel = nullptr;
		ViewportResizeTool* m_Tool = nullptr;
		glm::vec3 m_Center { 0.0f };
		UUID m_Entity;
	};

	// The Inspector's Dimensions rows under the Transform of the editor's Inspector.
	class DimensionsRig
	{
	public:
		DimensionsRig()
			: m_Editor(ImGuiHarness::Specification { ImVec2(1920.0f, 1080.0f), 1.0f }, WithFeatureProject("EditorDimensions"))
		{
			m_Inspector = m_Editor.Layer->GetPanels().Get<InspectorPanel>(EditorPanels::c_Inspector);
			REQUIRE(m_Inspector);
			Frames(2);
		}

		HarnessEditor& GetEditor() { return m_Editor; }
		EditorContext& GetContext() { return m_Editor.Context(); }
		TransformDimensions& GetDimensions() { return m_Inspector->GetDimensions(); }

		// A box collider 1 m across, scaled and turned.
		UUID CreateBox(const std::string& name, const glm::vec3& translation, const glm::vec3& scale, float yawDegrees = 0.0f)
		{
			const nlohmann::json created = m_Editor.Run("entity.create", { { "name", name },
				{ "components", { { "Transform", { { "Translation", { translation.x, translation.y, translation.z } }, { "Scale", { scale.x, scale.y, scale.z } },
					{ "Rotation", { 0.0, yawDegrees, 0.0 } } } }, { "BoxCollider", { { "HalfExtents", { 0.5, 0.5, 0.5 } } } } } } });
			const std::optional<UUID> id = UUIDFromJson(created["id"]);
			REQUIRE(id);
			return *id;
		}

		void Select(std::initializer_list<UUID> ids)
		{
			nlohmann::json entities = nlohmann::json::array();
			for (const UUID id : ids)
				entities.push_back(UUIDToJson(id));
			m_Editor.Run("selection.set", { { "entities", entities } });
			Frames(2);
		}

		void Frames(int count) { m_Editor.Frames(count); }

		ImVec2 ProbeCenter(std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key), " in the last frame");
			return item->GetCenter();
		}

		void Click(const ImVec2& position, ImGuiKey modifier = ImGuiKey_None)
		{
			if (modifier != ImGuiKey_None)
			{
				m_Editor.Harness.SetKey(modifier, true);
				Frames(1);
			}
			m_Editor.Harness.MoveMouse(position);
			Frames(1);
			m_Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			Frames(1);
			m_Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			Frames(1);
			if (modifier != ImGuiKey_None)
				m_Editor.Harness.SetKey(modifier, false);
			Frames(1);
		}

		// Types a number into an axis of the field (Ctrl+click turns it into text) in place of its value and presses Enter.
		void TypeSize(const char* axis, std::string_view text)
		{
			Click(ProbeCenter(std::string("Inspector.Dimensions.") + axis + ".Value"), ImGuiMod_Ctrl);
			m_Editor.Harness.SetKey(ImGuiMod_Ctrl, true);
			m_Editor.Harness.SetKey(ImGuiKey_A, true);
			Frames(1);
			m_Editor.Harness.SetKey(ImGuiKey_A, false);
			m_Editor.Harness.SetKey(ImGuiMod_Ctrl, false);
			Frames(1);
			m_Editor.Harness.TypeText(text);
			Frames(1);
			m_Editor.Harness.SetKey(ImGuiKey_Enter, true);
			Frames(1);
			m_Editor.Harness.SetKey(ImGuiKey_Enter, false);
			Frames(2);
		}

		Entity Get(UUID id) { return m_Editor.Context().GetActiveScene()->GetEntityByUUID(id); }

		glm::vec3 GetFace(UUID id, int axis, float sign)
		{
			glm::vec3 local(0.0f);
			local[axis] = sign * 0.5f;
			return glm::vec3(m_Editor.Context().GetActiveScene()->GetWorldTransform(Get(id)) * glm::vec4(local, 1.0f));
		}

		float GetSize(UUID id, int axis) { return glm::length(GetFace(id, axis, 1.0f) - GetFace(id, axis, -1.0f)); }
	private:
		HarnessEditor m_Editor;
		InspectorPanel* m_Inspector = nullptr;
	};

	bool Near(const glm::vec3& a, const glm::vec3& b, float epsilon = 1e-4f)
	{
		return Math::IsNearlyEqual(a, b, epsilon);
	}

	bool Same(const TransformComponent& a, const TransformComponent& b)
	{
		return a.Translation == b.Translation && a.Rotation == b.Rotation && a.Scale == b.Scale;
	}

}

TEST_SUITE("Editor.UI.Shaping")
{
	TEST_CASE("T turns the Resize tool on; a drag of the +X handle moves that face under the mouse and the -X face stays, one undo step")
	{
		for (const glm::vec3 euler : { glm::vec3(0.0f), glm::vec3(0.0f, 35.0f, 0.0f) })
		{
			CAPTURE(euler);
			ResizeRig rig(euler);
			CHECK(rig.GetContext().GetViewport().GetToolSettings().Gizmo == GizmoOperation::Resize);
			REQUIRE(rig.GetTool().GetHandles().size() == 6);
			// The handles sit on the faces' axes, outside the faces, about c_HandleOffset font sizes from where the faces' centers
			// are drawn (so the four handles of a thin beam's long faces do not pile up in its middle).
			const float font = ImGui::GetFontSize();
			for (const ViewportResizeTool::Handle& handle : rig.GetTool().GetHandles())
			{
				CHECK(glm::length(handle.Screen - rig.ToScreen(handle.Point)) < 0.5f);
				CHECK(glm::dot(handle.Point - handle.Center, handle.Outward) > 0.0f);
				CHECK(glm::length(glm::cross(handle.Point - handle.Center, handle.Outward)) < 1e-4f);
				if (handle.Visible && handle.Enabled)
					CHECK(glm::length(handle.Screen - rig.ToScreen(handle.Center)) == doctest::Approx(font * ViewportResizeTool::c_HandleOffset).epsilon(0.05));
			}
			const ViewportResizeTool::Handle plusX = rig.GetHandle(0, BoxResize::Side::Max);
			REQUIRE(plusX.Visible);
			REQUIRE(plusX.Enabled);
			CHECK(Near(plusX.Center, rig.GetFace(0, 1.0f)));

			const glm::vec3 minFace = rig.GetFace(0, -1.0f);
			const TransformComponent start = rig.GetTransform();
			const float startSize = rig.GetSize(0);
			const glm::vec2 offset = rig.GetScreenAxis(0, BoxResize::Side::Max) * 90.0f;
			rig.PressAndDrag(0, BoxResize::Side::Max, offset);
			// During the drag the handle's point, as far outside the moved face as it was, is under the mouse, and the read-out
			// tells the size and its change.
			CHECK(glm::length(rig.ToScreen(rig.GetFace(0, 1.0f) + (plusX.Point - plusX.Center)) - (plusX.Screen + offset)) < 1.5f);
			CHECK(rig.GetTool().GetReadout() == fmt::format("{:.2f} m ({:+.2f})", rig.GetSize(0), rig.GetSize(0) - startSize));
			rig.Release();
			CHECK_FALSE(rig.GetTool().IsActive());
			CHECK(rig.GetSize(0) > startSize + 0.2f);
			CHECK(Near(rig.GetFace(0, -1.0f), minFace));
			CHECK(rig.GetTransform().Rotation == start.Rotation);
			CHECK(rig.GetTransform().Scale.y == start.Scale.y);
			const std::vector<std::string> history = rig.GetContext().GetUndoStack().GetHistory();
			REQUIRE(history.size() == 1);
			CHECK(history[0] == "Resize 'Beam'");
			// The press picked nothing: the beam is still the selection.
			REQUIRE(rig.GetContext().GetPrimarySelection());
			CHECK(rig.GetContext().GetPrimarySelection().GetUUID() == rig.GetEntity().GetUUID());
			REQUIRE(rig.GetContext().Undo());
			CHECK(Same(rig.GetTransform(), start));
		}
	}

	TEST_CASE("What is flat has four handles, those along its sides: a planar reflection's drag moves its edge, one undo step, and so a Plane's")
	{
		ResizeRig rig;
		HarnessEditor& editor = rig.GetEditor();
		const glm::vec3 center = rig.GetCenter();
		const nlohmann::json at = { { "Translation", { center.x, center.y, center.z } } };
		const nlohmann::json shapes[] = { { { "Transform", at }, { "PlanarReflection", { { "Size", { 2.0, 1.0 } } } } },
			{ { "Transform", at }, { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::PlaneMesh) } } } } };
		for (const nlohmann::json& components : shapes)
		{
			CAPTURE(components.dump());
			const nlohmann::json id = editor.Run("entity.create", { { "name", "Flat" }, { "components", components } })["id"];
			editor.Run("selection.set", { { "entities", { id } } });
			editor.Frames(2);
			const std::vector<ViewportResizeTool::Handle>& handles = rig.GetTool().GetHandles();
			REQUIRE(handles.size() == 4);
			for (const ViewportResizeTool::Handle& handle : handles)
				CHECK(std::abs(handle.Outward.y) < 1e-4f);
			const auto measure = [&]()
			{
				std::string error;
				const std::optional<BoxResize::Layout> layout = BoxResize::Layout::Measure(*rig.GetContext().GetActiveScene(), std::vector<UUID> { *UUIDFromJson(id) }, {}, &error);
				REQUIRE_MESSAGE(layout, error);
				return glm::vec3(layout->GetSize(0, 0), layout->GetSize(0, 1), layout->GetSize(0, 2));
			};
			const glm::vec3 size = measure();
			const glm::vec3 opposite = rig.GetHandle(0, BoxResize::Side::Min).Center;
			const ViewportResizeTool::Handle grabbed = rig.GetHandle(0, BoxResize::Side::Max);
			const size_t steps = rig.GetContext().GetUndoStack().GetPosition();
			const glm::vec2 offset = rig.GetScreenAxis(0, BoxResize::Side::Max) * 90.0f;
			rig.PressAndDrag(0, BoxResize::Side::Max, offset);
			const glm::vec3 moved = rig.GetHandle(0, BoxResize::Side::Max).Center + (grabbed.Point - grabbed.Center);
			CHECK(glm::length(rig.ToScreen(moved) - (grabbed.Screen + offset)) < 1.5f);
			rig.Release();
			editor.Frames(1);
			const glm::vec3 resized = measure();
			CHECK(resized.x > size.x + 0.1f);
			CHECK(resized.y == 0.0f);
			CHECK(resized.z == doctest::Approx(size.z));
			CHECK(Near(rig.GetHandle(0, BoxResize::Side::Min).Center, opposite));
			CHECK(rig.GetContext().GetUndoStack().GetPosition() == steps + 1);
			REQUIRE(rig.GetContext().Undo());
			CHECK(Near(measure(), size));
		}

		// A surface's own mirror stretches with it, during the drag as after it.
		const nlohmann::json lake = editor.Run("entity.create", { { "name", "Lake" }, { "components", shapes[1] } })["id"];
		const nlohmann::json mirror = editor.Run("entity.create", { { "name", "Mirror" }, { "parent", lake }, { "components", { { "PlanarReflection", { { "Size", { 1.0, 1.0 } } } } } } })["id"];
		editor.Run("selection.set", { { "entities", { lake } } });
		editor.Frames(2);
		Scene& scene = *rig.GetContext().GetActiveScene();
		const auto isWhole = [&]()
		{
			return Near(glm::vec3(scene.GetWorldTransform(scene.GetEntityByUUID(*UUIDFromJson(mirror)))[0]), glm::vec3(scene.GetWorldTransform(scene.GetEntityByUUID(*UUIDFromJson(lake)))[0]));
		};
		REQUIRE(rig.GetTool().GetHandles().size() == 4);
		rig.PressAndDrag(0, BoxResize::Side::Max, rig.GetScreenAxis(0, BoxResize::Side::Max) * 90.0f);
		CHECK(glm::length(glm::vec3(scene.GetWorldTransform(scene.GetEntityByUUID(*UUIDFromJson(lake)))[0])) > 1.1f);
		CHECK(isWhole());
		rig.Release();
		editor.Frames(1);
		CHECK(isWhole());
	}

	TEST_CASE("Ctrl inverts snapping: the face lands on the grid's absolute positions")
	{
		ResizeRig rig;
		const float step = rig.GetContext().GetViewport().GetToolSettings().TranslateSnap;
		const glm::vec3 minFace = rig.GetFace(0, -1.0f);
		const glm::vec2 handle = rig.GetHandle(0, BoxResize::Side::Max).Screen;
		const glm::vec2 offset = rig.GetScreenAxis(0, BoxResize::Side::Max) * 77.0f;
		rig.PressAndDrag(0, BoxResize::Side::Max, offset, 2);
		// Snapping is off: the face follows the mouse wherever it is.
		const float free = rig.GetFace(0, 1.0f).x;
		CHECK(std::abs(free / step - std::round(free / step)) > 1e-3f);
		rig.GetEditor().Harness.SetKey(ImGuiMod_Ctrl, true);
		rig.MoveMouse(handle + offset * 1.05f);
		const float x = rig.GetFace(0, 1.0f).x;
		CHECK(std::abs(x / step - std::round(x / step)) < 1e-3f);
		rig.Release();
		rig.GetEditor().Harness.SetKey(ImGuiMod_Ctrl, false);
		rig.GetEditor().Frames(1);
		CHECK(Near(rig.GetFace(0, -1.0f), minFace));
		CHECK(std::abs(rig.GetFace(0, 1.0f).x / step - std::round(rig.GetFace(0, 1.0f).x / step)) < 1e-3f);
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 1);
	}

	TEST_CASE("A size typed during a drag is applied with Enter; Backspace erases; Esc puts everything back")
	{
		ResizeRig rig(glm::vec3(0.0f, 20.0f, 0.0f));
		const glm::vec3 minFace = rig.GetFace(0, -1.0f);
		const TransformComponent start = rig.GetTransform();
		const glm::vec2 offset = rig.GetScreenAxis(0, BoxResize::Side::Max) * 60.0f;

		rig.PressAndDrag(0, BoxResize::Side::Max, offset);
		rig.GetEditor().Harness.TypeText("27");
		rig.GetEditor().Frames(1);
		CHECK(rig.GetTool().GetTyped() == "27");
		CHECK(rig.GetSize(0) == doctest::Approx(27.0f));
		rig.Tap(ImGuiKey_Backspace);
		CHECK(rig.GetTool().GetTyped() == "2");
		CHECK(rig.GetSize(0) == doctest::Approx(2.0f).epsilon(1e-5));
		CHECK(rig.GetTool().GetReadout() == "[2] 2.00 m (+0.00)");
		rig.Tap(ImGuiKey_Enter);
		CHECK_FALSE(rig.GetTool().IsActive());
		rig.Release();
		// Typed 2: the beam was 2 m long already, so nothing changed and no step.
		CHECK(rig.GetContext().GetUndoStack().GetHistory().empty());

		// A plain number is the size: 5 m, the -X face where it was, one step that undo takes back.
		rig.PressAndDrag(0, BoxResize::Side::Max, offset);
		rig.GetEditor().Harness.TypeText("5");
		rig.Tap(ImGuiKey_Enter);
		rig.Release();
		CHECK(rig.GetSize(0) == doctest::Approx(5.0f));
		CHECK(Near(rig.GetFace(0, -1.0f), minFace));
		REQUIRE(rig.GetContext().GetUndoStack().GetHistory().size() == 1);
		CHECK(rig.GetContext().GetUndoStack().GetHistory()[0] == "Resize 'Beam'");
		REQUIRE(rig.GetContext().Undo());
		CHECK(Same(rig.GetTransform(), start));
		rig.GetContext().GetUndoStack().Clear();
		rig.GetEditor().Frames(2);

		rig.PressAndDrag(0, BoxResize::Side::Max, offset);
		rig.GetEditor().Harness.TypeText("+1.5");
		rig.Tap(ImGuiKey_Enter);
		rig.Release();
		CHECK(rig.GetSize(0) == doctest::Approx(3.5f));
		CHECK(Near(rig.GetFace(0, -1.0f), minFace));
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 1);
		const TransformComponent resized = rig.GetTransform();

		// Esc during a drag: exactly as before, no step.
		rig.PressAndDrag(0, BoxResize::Side::Min, -rig.GetScreenAxis(0, BoxResize::Side::Min) * 50.0f);
		CHECK_FALSE(Same(rig.GetTransform(), resized));
		rig.Tap(ImGuiKey_Escape);
		CHECK_FALSE(rig.GetTool().IsActive());
		CHECK(Same(rig.GetTransform(), resized));
		rig.Release();
		CHECK(Same(rig.GetTransform(), resized));
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 1);

		// A right click cancels too, and starts no fly.
		rig.PressAndDrag(1, BoxResize::Side::Max, rig.GetScreenAxis(1, BoxResize::Side::Max) * 40.0f);
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		rig.GetEditor().Frames(1);
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		rig.Release();
		CHECK(Same(rig.GetTransform(), resized));
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 1);
		REQUIRE(rig.GetContext().Undo());
		CHECK(Same(rig.GetTransform(), start));
	}

	TEST_CASE("Faces seen head-on cannot be dragged, and a drag toward the horizon stays finite")
	{
		ResizeRig rig;
		// Looking straight along the beam's X axis: its X faces are seen head-on, their axis along the view.
		rig.SetView(90.0f, 0.0f);
		const ViewportResizeTool::Handle toward = rig.GetHandle(0, BoxResize::Side::Max);
		const ViewportResizeTool::Handle away = rig.GetHandle(0, BoxResize::Side::Min);
		CHECK_FALSE((toward.Enabled && toward.Visible));
		CHECK_FALSE((away.Enabled && away.Visible));
		const TransformComponent start = rig.GetTransform();
		const ViewportResizeTool::Handle& shown = toward.Visible ? toward : away;
		rig.MoveMouse(shown.Screen);
		CHECK(rig.GetTool().GetHoveredHandle() == -1);
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		rig.GetEditor().Frames(1);
		CHECK_FALSE(rig.GetTool().IsActive());
		rig.Release();
		CHECK(Same(rig.GetTransform(), start));

		// At a grazing angle (the Z axis 20 degrees off the view): a drag far past where the axis vanishes keeps the box finite.
		rig.SetView(20.0f, 0.0f);
		const ViewportResizeTool::Handle& grazing = rig.GetHandle(2, BoxResize::Side::Max);
		REQUIRE(grazing.Visible);
		REQUIRE(grazing.Enabled);
		rig.PressAndDrag(2, BoxResize::Side::Max, rig.GetScreenAxis(2, BoxResize::Side::Max) * 2000.0f, 8);
		rig.Release();
		const TransformComponent dragged = rig.GetTransform();
		CHECK(std::isfinite(dragged.Scale.z));
		CHECK(std::isfinite(dragged.Translation.z));
		CHECK(rig.GetSize(2) > 0.5f);
		CHECK(rig.GetSize(2) <= 1.0e6f);
	}

	TEST_CASE("Resize is a tool setting: the toolbar's button, the command and T choose it, and a face drag through it is one undo step")
	{
		ResizeRig rig;
		ViewportToolSettings& settings = rig.GetContext().GetViewport().GetToolSettings();
		// T chose it: the toolbar shows it chosen, and the gizmo draws no handles of its own.
		REQUIRE(settings.Gizmo == GizmoOperation::Resize);
		const std::optional<UI::ItemProbe::Item> resizeButton = UI::ItemProbe::Find("Toolbar.Resize");
		REQUIRE(resizeButton);
		CHECK(rig.GetEditor().Run("viewport.getSettings")["gizmo"] == "Resize");

		// The toolbar's Move leaves it, its Resize comes back to it (viewport.setSettings, one command each).
		REQUIRE(rig.GetEditor().Click("Toolbar.Move"));
		rig.GetEditor().Frames(2);
		CHECK(settings.Gizmo == GizmoOperation::Translate);
		CHECK_FALSE(rig.GetTool().IsEnabled());
		CHECK(rig.GetTool().GetHandles().empty());
		REQUIRE(rig.GetEditor().Click("Toolbar.Resize"));
		rig.GetEditor().Frames(2);
		CHECK(settings.Gizmo == GizmoOperation::Resize);
		REQUIRE(rig.GetTool().IsEnabled());
		REQUIRE(rig.GetTool().GetHandles().size() == 6);

		// A drag of the +Z face's handle moves that face only, as one undo step.
		rig.GetContext().GetUndoStack().Clear();
		const glm::vec3 minFace = rig.GetFace(2, -1.0f);
		const float startSize = rig.GetSize(2);
		rig.PressAndDrag(2, BoxResize::Side::Max, rig.GetScreenAxis(2, BoxResize::Side::Max) * 60.0f);
		rig.Release();
		CHECK(rig.GetSize(2) > startSize + 0.1f);
		CHECK(Near(rig.GetFace(2, -1.0f), minFace));
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 1);

		// An agent chooses it as the toolbar does; T then goes back to the operation T left (Rotate here).
		rig.GetEditor().Run("viewport.setSettings", { { "gizmo", "Rotate" } });
		rig.Tap(ImGuiKey_T);
		CHECK(settings.Gizmo == GizmoOperation::Resize);
		rig.Tap(ImGuiKey_T);
		CHECK(settings.Gizmo == GizmoOperation::Rotate);
		rig.GetEditor().Run("viewport.setSettings", { { "gizmo", "Resize" } });
		rig.GetEditor().Frames(2);
		CHECK(rig.GetTool().IsEnabled());

		// However Resize is chosen, T goes back to the tool in use before it, and the view's hint says which: the toolbar's
		// Resize from Scale.
		REQUIRE(rig.GetEditor().Click("Toolbar.Scale"));
		rig.GetEditor().Frames(2);
		REQUIRE(rig.GetEditor().Click("Toolbar.Resize"));
		rig.GetEditor().Frames(2);
		CHECK(settings.Gizmo == GizmoOperation::Resize);
		CHECK(settings.ResizeReturn == GizmoOperation::Scale);
		rig.MoveMouse(rig.GetImageCenter());
		const std::optional<UI::ItemProbe::Item> hint = UI::ItemProbe::Find("Viewport.ResizeHint");
		REQUIRE(hint);
		CHECK(hint->Text == std::string(ViewportResizeTool::c_Hint) + " (T: back to Scale)");
		rig.Tap(ImGuiKey_T);
		CHECK(settings.Gizmo == GizmoOperation::Scale);

		// Blender's tool menu (Shift+Space) lists it: chosen from Rotate, a face drag resizes (one step), T goes back to Rotate.
		rig.GetEditor().Run("preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection },
			{ "value", { { EditorKeymapSettings::c_PresetField, EditorKeymap::c_BlenderPreset } } } });
		rig.GetEditor().Run("viewport.setSettings", { { "gizmo", "Rotate" } });
		rig.MoveMouse(rig.GetImageCenter());
		rig.Tap(ImGuiKey_Space, { ImGuiMod_Shift, ImGuiKey_LeftShift });
		REQUIRE(UI::ItemProbe::Find("Viewport.ToolMenu.Resize").has_value());
		REQUIRE(rig.GetEditor().Click("Viewport.ToolMenu.Resize"));
		rig.GetEditor().Frames(2);
		CHECK(settings.Gizmo == GizmoOperation::Resize);
		CHECK(settings.ResizeReturn == GizmoOperation::Rotate);
		REQUIRE(rig.GetTool().GetHandles().size() == 6);
		rig.GetContext().GetUndoStack().Clear();
		const float sizeBefore = rig.GetSize(2);
		const glm::vec3 keptFace = rig.GetFace(2, -1.0f);
		rig.PressAndDrag(2, BoxResize::Side::Max, rig.GetScreenAxis(2, BoxResize::Side::Max) * 60.0f);
		rig.Release();
		CHECK(rig.GetSize(2) > sizeBefore + 0.1f);
		CHECK(Near(rig.GetFace(2, -1.0f), keptFace));
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 1);
		rig.MoveMouse(rig.GetImageCenter());
		rig.Tap(ImGuiKey_T);
		CHECK(settings.Gizmo == GizmoOperation::Rotate);
	}

	TEST_CASE("The resize handles draw over the 3D cursor, so the handle of a face the cursor sits on stays in sight")
	{
		ResizeRig rig;
		REQUIRE(rig.FindHandle(0, BoxResize::Side::Max) >= 0);
		const ViewportResizeTool::Handle handle = rig.GetHandle(0, BoxResize::Side::Max);
		REQUIRE(handle.Visible);
		rig.GetEditor().Run("viewport.setCursor", { { "position", { handle.Center.x, handle.Center.y, handle.Center.z } } });
		rig.GetEditor().Frames(2);
		// The cursor's dark outline (Chrome at 85%) and the handle's rim (Chrome, opaque, around the handle's point) in the
		// view's draw list: every vertex of the cursor comes before the handle's.
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float reach = ImGui::GetFontSize() * ViewportResizeTool::c_FrontRadius * 2.0f;
		const ImU32 cursorOutline = UI::ToColorU32(colors.Chrome, 0.85f);
		const ImU32 handleRim = UI::ToColorU32(colors.Chrome, 1.0f);
		const ImGuiWindow* window = rig.GetEditor().FindPanelWindow(EditorPanels::c_Viewport);
		REQUIRE(window);
		int lastCursor = -1;
		int firstHandle = -1;
		const ImVector<ImDrawVert>& vertices = window->DrawList->VtxBuffer;
		for (int vertex = 0; vertex < vertices.Size; vertex++)
		{
			if (vertices[vertex].col == cursorOutline)
				lastCursor = vertex;
			else if (vertices[vertex].col == handleRim && firstHandle < 0
				&& glm::length(glm::vec2(vertices[vertex].pos.x, vertices[vertex].pos.y) - handle.Screen) < reach)
				firstHandle = vertex;
		}
		REQUIRE(lastCursor >= 0);
		REQUIRE(firstHandle >= 0);
		CHECK(lastCursor < firstHandle);
	}

	TEST_CASE("Another gizmo operation leaves the tool, and T brings back the one it had")
	{
		ResizeRig rig;
		ViewportToolSettings& settings = rig.GetContext().GetViewport().GetToolSettings();
		// Q (no gizmo) leaves it too: Resize is an operation of the tool setting as the gizmo's are.
		rig.Tap(ImGuiKey_Q);
		CHECK_FALSE(rig.GetTool().IsEnabled());
		CHECK(settings.Gizmo == GizmoOperation::None);
		CHECK(rig.GetTool().GetHandles().empty());
		rig.Tap(ImGuiKey_W);
		rig.Tap(ImGuiKey_T);
		REQUIRE(rig.GetTool().IsEnabled());
		rig.Tap(ImGuiKey_T);
		CHECK_FALSE(rig.GetTool().IsEnabled());
		CHECK(settings.Gizmo == GizmoOperation::Translate);
		CHECK(rig.GetTool().GetHandles().empty());
		rig.Tap(ImGuiKey_T);
		CHECK(rig.GetTool().IsEnabled());
		rig.Tap(ImGuiKey_E);
		CHECK_FALSE(rig.GetTool().IsEnabled());
		CHECK(settings.Gizmo == GizmoOperation::Rotate);
		rig.Tap(ImGuiKey_T);
		CHECK(rig.GetTool().IsEnabled());
		rig.Tap(ImGuiKey_T);
		CHECK(settings.Gizmo == GizmoOperation::Rotate);

		// What cannot be resized shows no handles, and says why.
		rig.Tap(ImGuiKey_T);
		REQUIRE(rig.GetTool().IsEnabled());
		CHECK(rig.GetTool().GetProblem().empty());
		const nlohmann::json empty = rig.GetEditor().Run("entity.create", { { "name", "Empty" } });
		rig.GetEditor().Run("selection.set", { { "entities", { empty["id"] } } });
		rig.GetEditor().Frames(2);
		CHECK(rig.GetTool().GetHandles().empty());
		CHECK(rig.GetTool().GetProblem().find("no size") != std::string::npos);
		// Nothing selected: the tool says what it wants.
		rig.GetEditor().Run("selection.set", { { "entities", nlohmann::json::array() } });
		rig.GetEditor().Frames(2);
		CHECK(rig.GetTool().GetProblem().find("Select a mesh") != std::string::npos);

		// Hidden behind another tab (Reset), the tool keeps its setting: Resize is what the tool settings save, and the view
		// shows the handles again when it comes back.
		rig.Tap(ImGuiKey_T);
		rig.Tap(ImGuiKey_T);
		REQUIRE(rig.GetTool().IsEnabled());
		REQUIRE(settings.Gizmo == GizmoOperation::Resize);
		rig.GetTool().Reset(rig.GetContext());
		CHECK(settings.Gizmo == GizmoOperation::Resize);
		rig.GetEditor().Frames(2);
		CHECK(rig.GetTool().IsEnabled());
		nlohmann::json saved = nlohmann::json::object();
		settings.WriteJson(saved);
		CHECK(saved["Gizmo"] == "Resize");
	}

	TEST_CASE("A clicked handle leaves the face on the mouse until a left press or Enter; a typed size works without a held button")
	{
		ResizeRig rig(glm::vec3(0.0f, 25.0f, 0.0f));
		const glm::vec3 minFace = rig.GetFace(0, -1.0f);
		const TransformComponent start = rig.GetTransform();
		const ViewportResizeTool::Handle plusX = rig.GetHandle(0, BoxResize::Side::Max);
		const glm::vec2 axis = rig.GetScreenAxis(0, BoxResize::Side::Max);

		// A click on the handle: the operation goes on with no button held.
		rig.MoveMouse(plusX.Screen);
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		rig.GetEditor().Frames(1);
		rig.Release();
		REQUIRE(rig.GetTool().IsActive());
		CHECK(rig.GetTool().IsModal());
		CHECK(Same(rig.GetTransform(), start));
		// The face follows the mouse.
		rig.MoveMouse(plusX.Screen + axis * 40.0f);
		rig.MoveMouse(plusX.Screen + axis * 80.0f);
		CHECK(glm::length(rig.ToScreen(rig.GetFace(0, 1.0f) + (plusX.Point - plusX.Center)) - (plusX.Screen + axis * 80.0f)) < 1.5f);
		CHECK(Near(rig.GetFace(0, -1.0f), minFace));
		// Typed 3 and Enter: a 3 m beam, one step.
		rig.GetEditor().Harness.TypeText("3");
		rig.GetEditor().Frames(1);
		CHECK(rig.GetSize(0) == doctest::Approx(3.0f));
		rig.Tap(ImGuiKey_Enter);
		CHECK_FALSE(rig.GetTool().IsActive());
		CHECK(rig.GetSize(0) == doctest::Approx(3.0f));
		CHECK(Near(rig.GetFace(0, -1.0f), minFace));
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 1);
		const TransformComponent typed = rig.GetTransform();

		// Clicked again, moved and placed with a left press; the release after it picks nothing.
		rig.GetEditor().Frames(2);
		const ViewportResizeTool::Handle again = rig.GetHandle(0, BoxResize::Side::Max);
		rig.MoveMouse(again.Screen);
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		rig.GetEditor().Frames(1);
		rig.Release();
		REQUIRE(rig.GetTool().IsModal());
		rig.MoveMouse(again.Screen + rig.GetScreenAxis(0, BoxResize::Side::Max) * 50.0f);
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		rig.GetEditor().Frames(1);
		CHECK_FALSE(rig.GetTool().IsActive());
		rig.Release();
		CHECK(rig.GetSize(0) > 3.2f);
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 2);
		REQUIRE(rig.GetContext().GetPrimarySelection());
		CHECK(rig.GetContext().GetPrimarySelection().GetUUID() == rig.GetEntity().GetUUID());

		// Clicked, moved, and a right click: everything back, no step.
		REQUIRE(rig.GetContext().Undo());
		rig.GetEditor().Frames(2);
		CHECK(Same(rig.GetTransform(), typed));
		const ViewportResizeTool::Handle third = rig.GetHandle(0, BoxResize::Side::Max);
		rig.MoveMouse(third.Screen);
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		rig.GetEditor().Frames(1);
		rig.Release();
		rig.MoveMouse(third.Screen + rig.GetScreenAxis(0, BoxResize::Side::Max) * 60.0f);
		CHECK_FALSE(Same(rig.GetTransform(), typed));
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		rig.GetEditor().Frames(1);
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		rig.GetEditor().Frames(2);
		CHECK_FALSE(rig.GetTool().IsActive());
		CHECK(Same(rig.GetTransform(), typed));
		// No step of its own, and the one undone before it can still be redone.
		CHECK(rig.GetContext().GetUndoStack().GetPosition() == 1);
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 2);
		REQUIRE(rig.GetContext().Redo());
		CHECK(rig.GetSize(0) > 3.2f);
	}

	TEST_CASE("Shift lands the dragged face on the surface under the mouse, never on the box being resized")
	{
		ResizeRig rig;
		// Seen from the -X side, a wall 3 m off along +X shows its face toward the beam.
		rig.SetView(-35.0f, -20.0f);
		const glm::vec3 center = rig.GetCenter();
		rig.CreateWall(center + glm::vec3(3.0f, 0.0f, 0.0f), glm::vec3(0.2f, 4.0f, 4.0f));
		rig.GetContext().GetUndoStack().Clear();
		const glm::vec3 minFace = rig.GetFace(0, -1.0f);
		const glm::vec3 wallPoint = center + glm::vec3(2.9f, 1.2f, 0.6f);

		rig.PressAndDrag(0, BoxResize::Side::Max, rig.GetScreenAxis(0, BoxResize::Side::Max) * 30.0f, 2);
		rig.GetEditor().Harness.SetKey(ImGuiMod_Shift, true);
		rig.MoveMouse(rig.ToScreen(wallPoint));
		CHECK(rig.GetFace(0, 1.0f).x == doctest::Approx(center.x + 2.9f).epsilon(1e-3));
		CHECK(rig.GetTool().GetReadout().ends_with("| surface"));
		// Over the beam itself: the beam is left out, so its own top never catches the face.
		rig.MoveMouse(rig.ToScreen(center + glm::vec3(0.4f, 0.25f, 0.0f)));
		CHECK(std::abs(rig.GetFace(0, 1.0f).x - (center.x + 0.4f)) > 0.05f);
		rig.MoveMouse(rig.ToScreen(wallPoint));
		rig.Release();
		rig.GetEditor().Harness.SetKey(ImGuiMod_Shift, false);
		rig.GetEditor().Frames(1);
		CHECK(rig.GetFace(0, 1.0f).x == doctest::Approx(center.x + 2.9f).epsilon(1e-3));
		CHECK(Near(rig.GetFace(0, -1.0f), minFace));
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 1);
	}

	TEST_CASE("Shift never lands the dragged face on a surface the view leaves out (hidden for editing)")
	{
		ResizeRig rig;
		rig.SetView(-35.0f, -20.0f);
		const glm::vec3 center = rig.GetCenter();
		const UUID wall = rig.CreateWall(center + glm::vec3(3.0f, 0.0f, 0.0f), glm::vec3(0.2f, 4.0f, 4.0f));
		rig.GetEditor().Run("viewport.hide", { { "entities", { UUIDToJson(wall) } } });
		rig.GetEditor().Frames(1);
		const glm::vec3 wallPoint = center + glm::vec3(2.9f, 1.2f, 0.6f);

		rig.PressAndDrag(0, BoxResize::Side::Max, rig.GetScreenAxis(0, BoxResize::Side::Max) * 30.0f, 2);
		rig.GetEditor().Harness.SetKey(ImGuiMod_Shift, true);
		rig.MoveMouse(rig.ToScreen(wallPoint));
		// The ray goes on through the hidden wall (to what lies behind it, if anything): the face is not on the wall.
		CHECK(std::abs(rig.GetFace(0, 1.0f).x - (center.x + 2.9f)) > 0.05f);
		// Shown again, the same pointer lands it on the wall's face.
		rig.GetEditor().Run("viewport.reveal");
		rig.MoveMouse(rig.ToScreen(wallPoint) + glm::vec2(1.0f, 0.0f));
		CHECK(rig.GetTool().GetReadout().ends_with("| surface"));
		CHECK(rig.GetFace(0, 1.0f).x == doctest::Approx(center.x + 2.9f).epsilon(1e-2));
		rig.Release();
		rig.GetEditor().Harness.SetKey(ImGuiMod_Shift, false);
		rig.GetEditor().Frames(1);
	}

	TEST_CASE("At grazing angles the dragged face follows the mouse at every step")
	{
		ResizeRig rig;
		// Views where the +Z face's normal is 11 to 25 degrees off the view direction (the study's edge-on views, where the
		// gizmo's handles went dead), with and without pitch.
		for (const glm::vec2 view : { glm::vec2(15.0f, 0.0f), glm::vec2(20.0f, -10.0f), glm::vec2(12.0f, -6.0f), glm::vec2(-18.0f, 8.0f) })
		{
			CAPTURE(view);
			rig.SetView(view.x, view.y);
			const ViewportResizeTool::Handle handle = rig.GetHandle(2, BoxResize::Side::Max);
			REQUIRE(handle.Visible);
			REQUIRE(handle.Enabled);
			const TransformComponent start = rig.GetTransform();
			const glm::vec2 axis = rig.GetScreenAxis(2, BoxResize::Side::Max);
			rig.MoveMouse(handle.Screen);
			rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			rig.GetEditor().Frames(1);
			REQUIRE(rig.GetTool().IsActive());
			float last = rig.GetSize(2);
			for (int step = 1; step <= 6; step++)
			{
				rig.MoveMouse(handle.Screen + axis * (15.0f * static_cast<float>(step)));
				// Where the tool saw the mouse: ImGui floors its position, which at these angles moves the axis point nearest the
				// ray by up to a few pixels along the axis from the point asked for (2.05 pixels in one view of 1080 pixels).
				const glm::vec2 mouse(ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y);
				CHECK(glm::length(rig.ToScreen(rig.GetFace(2, 1.0f) + (handle.Point - handle.Center)) - mouse) < 2.0f);
				CHECK(rig.GetSize(2) > last);
				last = rig.GetSize(2);
			}
			rig.Release();
			REQUIRE(rig.GetContext().Undo());
			CHECK(Same(rig.GetTransform(), start));
			rig.GetEditor().Frames(2);
		}
	}

	TEST_CASE("The handles, the box and the read-out are drawn in the theme's colors at their sizes")
	{
		ResizeRig rig;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float font = ImGui::GetFontSize();
		const std::array<ImVec4, 3> axisColors = { colors.AxisX, colors.AxisY, colors.AxisZ };
		rig.MoveMouse(rig.GetImageCenter() + glm::vec2(300.0f, 250.0f));
		int front = 0;
		int back = 0;
		for (const ViewportResizeTool::Handle& handle : rig.GetTool().GetHandles())
		{
			if (!handle.Visible || handle.Covered)
				continue;
			CAPTURE(handle.Axis);
			CAPTURE(static_cast<int>(handle.Side));
			// A filled dot in its axis's color, full for a face toward the camera, fainter and smaller for one turned away.
			const float alpha = !handle.Enabled ? 0.3f : (handle.Front ? 1.0f : 0.6f);
			const float radius = font * (handle.Front ? ViewportResizeTool::c_FrontRadius : ViewportResizeTool::c_BackRadius);
			const float drawn = rig.GetDrawnRadius(UI::ToColorU32(axisColors[static_cast<size_t>(handle.Axis)], alpha), handle.Screen, radius + 3.0f);
			CHECK(drawn == doctest::Approx(radius).epsilon(0.15));
			(handle.Front ? front : back)++;
		}
		CHECK(front >= 3);
		CHECK(back >= 1);

		// The box's twelve edges in the accent: lines through every corner.
		const ImU32 edge = UI::ToColorU32(colors.Accent, 0.8f);
		for (int corner = 0; corner < 8; corner++)
		{
			const glm::vec3 local((corner & 1) ? 0.5f : -0.5f, (corner & 2) ? 0.5f : -0.5f, (corner & 4) ? 0.5f : -0.5f);
			const glm::vec3 world(rig.GetContext().GetActiveScene()->GetWorldTransform(rig.GetEntity()) * glm::vec4(local, 1.0f));
			CHECK_FALSE(rig.FindVertices(edge, rig.ToScreen(world), 3.0f).empty());
		}

		// The hovered handle in the accent's hover color, larger.
		const ViewportResizeTool::Handle plusX = rig.GetHandle(0, BoxResize::Side::Max);
		rig.MoveMouse(plusX.Screen);
		REQUIRE(rig.GetTool().GetHoveredHandle() == rig.FindHandle(0, BoxResize::Side::Max));
		CHECK(rig.GetDrawnRadius(UI::ToColorU32(colors.AccentHover), plusX.Screen, font * 2.0f)
			== doctest::Approx(font * ViewportResizeTool::c_FrontRadius * 1.25f).epsilon(0.15));
		CHECK(rig.FindVertices(UI::ToColorU32(colors.AxisX), plusX.Screen, font * 0.3f).empty());

		// A face seen head-on is faded.
		rig.SetView(90.0f, 0.0f);
		const ViewportResizeTool::Handle headOn = rig.GetHandle(0, BoxResize::Side::Max);
		REQUIRE(headOn.Visible);
		REQUIRE_FALSE(headOn.Enabled);
		CHECK_FALSE(rig.FindVertices(UI::ToColorU32(colors.AxisX, 0.3f), headOn.Screen, font).empty());

		// During a drag: the read-out's box at the mouse, in the overlay's color.
		rig.SetView(30.0f, -25.0f);
		rig.PressAndDrag(0, BoxResize::Side::Max, rig.GetScreenAxis(0, BoxResize::Side::Max) * 40.0f, 2);
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		CHECK_FALSE(rig.FindVertices(UI::ToColorU32(colors.Overlay), glm::vec2(mouse.x, mouse.y) + glm::vec2(font), font * 1.5f).empty());
		rig.Release();
	}

	TEST_CASE("The end faces of a beam seen from the front or level are toward the camera, and full size")
	{
		ResizeRig rig;
		// Near, and far enough that the view is almost orthographic (the end faces exactly square to it).
		for (const float distance : { rig.GetContext().GetViewport().GetCamera().GetDistance(), 60.0f })
		{
			CAPTURE(distance);
			rig.GetContext().GetViewport().GetCamera().SetDistance(distance);
			rig.SetView(0.0f, 0.0f);
			for (const BoxResize::Side side : { BoxResize::Side::Min, BoxResize::Side::Max })
			{
				const ViewportResizeTool::Handle& end = rig.GetHandle(0, side);
				REQUIRE(end.Visible);
				CHECK(end.Front);
				CHECK(end.Enabled);
				CHECK_FALSE(end.Covered);
			}
		}
	}

	TEST_CASE("The selection is measured only when something changed: never while idle or while a drag holds still")
	{
		ResizeRig rig;
		ViewportResizeTool& tool = rig.GetTool();
		// The project's assets finish loading first (each changes the asset manager's content version, which a mesh's bounds
		// may depend on): then nothing changes.
		uint64_t measured = tool.GetMeasureCount();
		int still = 0;
		REQUIRE(rig.GetEditor().FramesUntil([&]()
		{
			still = tool.GetMeasureCount() == measured ? still + 1 : 0;
			measured = tool.GetMeasureCount();
			return still >= 20;
		}));
		rig.GetEditor().Frames(5);
		CHECK(tool.GetMeasureCount() == measured);

		// A transform changed: measured once.
		Entity beam = rig.GetEntity();
		beam.GetComponent<TransformComponent>().Translation.y += 0.5f;
		beam.MarkModified<TransformComponent>();
		rig.GetEditor().Frames(3);
		CHECK(tool.GetMeasureCount() == measured + 1);
		measured = tool.GetMeasureCount();

		// A drag that holds still writes nothing and measures nothing; a moving one draws the drag's box, not a new measure.
		rig.PressAndDrag(0, BoxResize::Side::Max, rig.GetScreenAxis(0, BoxResize::Side::Max) * 40.0f, 2);
		rig.GetEditor().Frames(1);
		const uint64_t transforms = rig.GetContext().GetActiveScene()->GetTransformsVersion();
		const uint64_t undo = rig.GetContext().GetUndoStack().GetVersion();
		rig.GetEditor().Frames(4);
		CHECK(rig.GetContext().GetActiveScene()->GetTransformsVersion() == transforms);
		CHECK(rig.GetContext().GetUndoStack().GetVersion() == undo);
		CHECK(tool.GetMeasureCount() == measured);
		rig.Release();
		rig.GetEditor().Frames(2);
		CHECK(tool.GetMeasureCount() == measured + 1);
	}

	TEST_CASE("While the game plays a selection that moves every frame is measured a few times a second, not every frame")
	{
		ResizeRig rig;
		rig.GetEditor().Run("play.start");
		rig.GetEditor().Frames(3);
		ViewportResizeTool& tool = rig.GetTool();
		const uint64_t measured = tool.GetMeasureCount();
		// Half a second at 60 frames a second, the beam moved by the game every frame.
		for (int frame = 0; frame < 30; frame++)
		{
			Entity beam = rig.GetContext().GetActiveScene()->GetEntityByUUID(rig.GetEntity().GetUUID());
			REQUIRE(beam);
			beam.GetComponent<TransformComponent>().Translation.x += 0.01f;
			beam.MarkModified<TransformComponent>();
			rig.GetEditor().Frames(1);
		}
		const uint64_t during = tool.GetMeasureCount() - measured;
		CHECK(during >= 3);
		CHECK(during <= 7);
		rig.GetEditor().Run("play.stop");
	}

	TEST_CASE("The tool's keys wait while the camera flies: T and Q change nothing")
	{
		ResizeRig rig;
		EditorCamera& camera = rig.GetContext().GetViewport().GetCamera();
		const glm::vec3 eye = camera.GetPosition();
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		rig.GetEditor().Frames(2);
		rig.Tap(ImGuiKey_T);
		CHECK(rig.GetTool().IsEnabled());
		rig.Tap(ImGuiKey_Q);
		CHECK(rig.GetTool().IsEnabled());
		rig.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		rig.GetEditor().Frames(2);
		// Q flew the camera down meanwhile.
		CHECK(camera.GetPosition().y < eye.y);
	}
}

TEST_SUITE("Editor.UI.Shaping")
{
	TEST_CASE("The Dimensions row shows the world size along the entity's axes; a typed size keeps the anchored face, one undo step")
	{
		DimensionsRig rig;
		const UUID beam = rig.CreateBox("Beam", glm::vec3(1.0f, 0.5f, 0.0f), glm::vec3(2.0f, 1.0f, 0.5f), 30.0f);
		rig.Select({ beam });
		TransformDimensions& dimensions = rig.GetDimensions();
		CHECK(dimensions.GetProblem().empty());
		CHECK(Near(dimensions.GetSizes(), glm::vec3(2.0f, 1.0f, 0.5f)));
		CHECK_FALSE(dimensions.GetMixed()[0]);
		rig.GetContext().GetUndoStack().Clear();

		// X anchored at its minimum face (the chip cycles: center, the minimum face, the maximum face): one click.
		CHECK(dimensions.GetAnchor(0) == TransformDimensions::Anchor::Center);
		rig.Click(rig.ProbeCenter("Inspector.Dimensions.Anchor.X"));
		CHECK(dimensions.GetAnchor(0) == TransformDimensions::Anchor::Min);
		const glm::vec3 minFace = rig.GetFace(beam, 0, -1.0f);
		rig.TypeSize("X", "4");
		CHECK(rig.GetSize(beam, 0) == doctest::Approx(4.0f));
		CHECK(Near(rig.GetFace(beam, 0, -1.0f), minFace));
		CHECK(Near(dimensions.GetSizes(), glm::vec3(4.0f, 1.0f, 0.5f)));
		std::vector<std::string> history = rig.GetContext().GetUndoStack().GetHistory();
		REQUIRE(history.size() == 1);
		CHECK(history[0] == "Resize 'Beam'");

		// Y about its center.
		const glm::vec3 center = (rig.GetFace(beam, 1, 1.0f) + rig.GetFace(beam, 1, -1.0f)) * 0.5f;
		rig.TypeSize("Y", "3");
		CHECK(rig.GetSize(beam, 1) == doctest::Approx(3.0f));
		CHECK(Near((rig.GetFace(beam, 1, 1.0f) + rig.GetFace(beam, 1, -1.0f)) * 0.5f, center));
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 2);

		// Z anchored at its maximum face (two clicks): the +Z face stays.
		rig.Click(rig.ProbeCenter("Inspector.Dimensions.Anchor.Z"));
		rig.Click(rig.ProbeCenter("Inspector.Dimensions.Anchor.Z"));
		CHECK(dimensions.GetAnchor(2) == TransformDimensions::Anchor::Max);
		const glm::vec3 maxFace = rig.GetFace(beam, 2, 1.0f);
		rig.TypeSize("Z", "2");
		CHECK(rig.GetSize(beam, 2) == doctest::Approx(2.0f));
		CHECK(Near(rig.GetFace(beam, 2, 1.0f), maxFace));
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 3);
		REQUIRE(rig.GetContext().Undo());
		REQUIRE(rig.GetContext().Undo());
		REQUIRE(rig.GetContext().Undo());
		rig.Frames(1);
		CHECK(Near(dimensions.GetSizes(), glm::vec3(2.0f, 1.0f, 0.5f)));

		// The mirror of its surface is resized with it.
		Scene& scene = *rig.GetContext().GetActiveScene();
		scene.GetEntityByUUID(beam).AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		Entity mirror = scene.CreateChildEntity(scene.GetEntityByUUID(beam), "Mirror");
		mirror.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(1.0f);
		rig.Frames(3);
		REQUIRE(dimensions.GetProblem().empty());
		rig.TypeSize("X", "6");
		CHECK(glm::length(glm::vec3(scene.GetWorldTransform(mirror)[0])) == doctest::Approx(6.0f));
	}

	TEST_CASE("An entity whose own mesh is still loading is no group: its Dimensions wait for the mesh, not its children's size")
	{
		DimensionsRig rig;
		// A mesh the asset manager does not know (yet: a package still arriving): its bounds are pending.
		const UUID root = *UUIDFromJson(rig.GetEditor().Run("entity.create", { { "name", "Statue" }, { "components", {
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } })["id"]);
		Entity statue = rig.Get(root);
		statue.GetComponent<MeshRendererComponent>().Mesh = UUID();
		statue.MarkModified<MeshRendererComponent>();
		const UUID part = rig.CreateBox("Plinth", glm::vec3(0.0f), glm::vec3(3.0f));
		rig.GetEditor().Run("entity.setParent", { { "entities", { UUIDToJson(part) } }, { "parent", UUIDToJson(root) } });
		rig.Select({ root });
		TransformDimensions& dimensions = rig.GetDimensions();
		CHECK_FALSE(dimensions.IsGroup());
		CHECK(dimensions.GetProblem() != "A group: resize its parts, or scale it");
	}

	TEST_CASE("A group's Dimensions show its parts' size along its axes, read only, with what to do instead in the tooltip")
	{
		DimensionsRig rig;
		// A group turned 90 degrees about Y and scaled 2 along its X, its parts two boxes side by side along its X and a
		// grandchild on top.
		const UUID group = *UUIDFromJson(rig.GetEditor().Run("entity.create", { { "name", "Shelf" }, { "components", { { "Transform", {
			{ "Translation", { 5.0, 0.0, 0.0 } }, { "Rotation", { 0.0, 90.0, 0.0 } }, { "Scale", { 2.0, 1.0, 1.0 } } } } } } })["id"]);
		const UUID left = rig.CreateBox("Left", glm::vec3(0.0f), glm::vec3(1.0f));
		const UUID right = rig.CreateBox("Right", glm::vec3(0.0f), glm::vec3(1.0f));
		const UUID top = rig.CreateBox("Top", glm::vec3(0.0f), glm::vec3(1.0f));
		rig.GetEditor().Run("entity.setParent", { { "entities", { UUIDToJson(left), UUIDToJson(right) } }, { "parent", UUIDToJson(group) } });
		rig.GetEditor().Run("entity.setParent", { { "entities", { UUIDToJson(top) } }, { "parent", UUIDToJson(right) } });
		const auto place = [&](UUID id, const glm::vec3& local)
		{
			Entity entity = rig.Get(id);
			entity.GetComponent<TransformComponent>() = TransformComponent { local, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f) };
			entity.MarkModified<TransformComponent>();
		};
		// Locally: left from -1 to 0 along X, right from 0.5 to 1.5 (the gap counts), top 1 above the right one.
		place(left, glm::vec3(-0.5f, 0.0f, 0.0f));
		place(right, glm::vec3(1.0f, 0.0f, 0.0f));
		place(top, glm::vec3(0.0f, 1.0f, 0.0f));
		REQUIRE(rig.Get(top).GetParent() == rig.Get(right));
		rig.Select({ group });
		TransformDimensions& dimensions = rig.GetDimensions();
		CHECK(dimensions.IsGroup());
		CHECK(dimensions.GetProblem() == "A group: resize its parts, or scale it");
		// 2.5 local units along X, scaled 2: 5 m; Y from -0.5 to 1.5: 2 m; Z 1 m. The world's axes would read X and Z swapped.
		CHECK(Near(dimensions.GetSizes(), glm::vec3(5.0f, 2.0f, 1.0f)));
		CHECK_FALSE(dimensions.GetMixed()[0]);
		// Read only: a typed size changes nothing, and the anchors are off.
		const std::optional<UI::ItemProbe::Item> anchor = UI::ItemProbe::Find("Inspector.Dimensions.Anchor.X");
		REQUIRE(anchor.has_value());
		CHECK_FALSE(anchor->Enabled);
		const size_t steps = rig.GetContext().GetUndoStack().GetHistory().size();
		const glm::vec3 scale = rig.Get(group).GetComponent<TransformComponent>().Scale;
		rig.TypeSize("X", "9");
		rig.Click(rig.ProbeCenter("Inspector.Dimensions.Anchor.X"));
		CHECK(dimensions.GetAnchor(0) == TransformDimensions::Anchor::Center);
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == steps);
		CHECK(rig.Get(group).GetComponent<TransformComponent>().Scale == scale);
		CHECK(Near(dimensions.GetSizes(), glm::vec3(5.0f, 2.0f, 1.0f)));

		// A part moved: the size follows. The part itself, selected, has its own size again.
		place(left, glm::vec3(-1.5f, 0.0f, 0.0f));
		rig.Frames(2);
		CHECK(Near(dimensions.GetSizes(), glm::vec3(7.0f, 2.0f, 1.0f)));
		rig.Select({ left });
		CHECK_FALSE(dimensions.IsGroup());
		CHECK(dimensions.GetProblem().empty());
		CHECK(Near(dimensions.GetSizes(), glm::vec3(2.0f, 1.0f, 1.0f)));
		// An empty group, and two entities one of which is a group: nothing to show.
		const UUID empty = *UUIDFromJson(rig.GetEditor().Run("entity.create", { { "name", "Empty" } })["id"]);
		rig.Select({ empty });
		CHECK_FALSE(dimensions.IsGroup());
		CHECK_FALSE(dimensions.GetProblem().empty());
		rig.Select({ group, empty });
		CHECK_FALSE(dimensions.IsGroup());
	}

	TEST_CASE("Sizes that wait for a mesh still loading are measured again once it can be measured, with nothing else changed")
	{
		DimensionsRig rig;
		// A mesh the project does not know yet: its size is not known, as while it loads.
		const nlohmann::json created = rig.GetEditor().Run("entity.create", { { "name", "Crate" } });
		const std::optional<UUID> id = UUIDFromJson(created["id"]);
		REQUIRE(id);
		Entity crate = rig.Get(*id);
		crate.AddComponent<MeshRendererComponent>().Mesh = AssetHandle(UUID());
		crate.MarkModified<MeshRendererComponent>();
		rig.Select({ *id });
		TransformDimensions& dimensions = rig.GetDimensions();
		CHECK(dimensions.GetProblem().find("still loading") != std::string::npos);
		// Its mesh arrives (no transform, selection, undo step or asset content changed): within half a second the rows know it.
		crate.GetComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		crate.MarkModified<MeshRendererComponent>();
		rig.Frames(30);
		CHECK(dimensions.GetProblem().empty());
		CHECK(Near(dimensions.GetSizes(), glm::vec3(1.0f)));
	}

	TEST_CASE("Several entities show mixed sizes; a typed size gives it to each; the sizes are measured only when something changed")
	{
		DimensionsRig rig;
		const UUID a = rig.CreateBox("A", glm::vec3(-2.0f, 0.5f, 0.0f), glm::vec3(2.0f, 1.0f, 1.0f));
		const UUID b = rig.CreateBox("B", glm::vec3(2.0f, 0.5f, 0.0f), glm::vec3(3.0f, 1.0f, 1.0f), 45.0f);
		rig.Select({ a, b });
		TransformDimensions& dimensions = rig.GetDimensions();
		CHECK(dimensions.GetMixed()[0]);
		CHECK_FALSE(dimensions.GetMixed()[1]);
		CHECK_FALSE(dimensions.GetMixed()[2]);
		// Nothing changed: nothing measured again.
		const uint64_t measured = dimensions.GetMeasureCount();
		rig.Frames(5);
		CHECK(dimensions.GetMeasureCount() == measured);
		rig.GetContext().GetUndoStack().Clear();

		rig.TypeSize("X", "5");
		CHECK(rig.GetSize(a, 0) == doctest::Approx(5.0f));
		CHECK(rig.GetSize(b, 0) == doctest::Approx(5.0f));
		CHECK_FALSE(dimensions.GetMixed()[0]);
		CHECK(dimensions.GetMeasureCount() > measured);
		CHECK(rig.GetContext().GetUndoStack().GetHistory().size() == 1);

		// An entity without a size: no field to edit, and why.
		const nlohmann::json empty = rig.GetEditor().Run("entity.create", { { "name", "Empty" } });
		const std::optional<UUID> emptyId = UUIDFromJson(empty["id"]);
		REQUIRE(emptyId);
		rig.Select({ *emptyId });
		CHECK(dimensions.GetProblem().find("no size") != std::string::npos);
		const std::optional<UI::ItemProbe::Item> field = UI::ItemProbe::Find("Inspector.Dimensions.Anchor.X");
		REQUIRE(field);
		CHECK_FALSE(field->Enabled);
	}
}
