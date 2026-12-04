#include <doctest/doctest.h>

#include "Editor/EditorCamera.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/ViewportRenderer.h"
#include "Panels/ViewportPanel.h"
#include "Panels/ViewportResizeTool.h"
#include "Panels/ViewportTool.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/PropertyWidgets.h"
#include "UI/TransformDimensions.h"

#include <Strata/Core/Timestep.h>
#include <Strata/Math/Math.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>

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
			return glm::normalize(ToScreen(handle.Center + handle.Outward * 0.1f) - handle.Screen);
		}

		TransformComponent GetTransform() { return GetEntity().GetComponent<TransformComponent>(); }
	private:
		HarnessEditor m_Editor;
		ViewportPanel* m_Panel = nullptr;
		ViewportResizeTool* m_Tool = nullptr;
		glm::vec3 m_Center { 0.0f };
		UUID m_Entity;
	};

	// The Inspector's Dimensions rows in a window of their own over the editor, drawn every frame of the editor.
	class DimensionsRig
	{
	public:
		DimensionsRig()
			: m_Editor(ImGuiHarness::Specification { ImVec2(1920.0f, 1080.0f), 1.0f }, WithFeatureProject("EditorDimensions"))
		{
			Frames(2);
		}

		HarnessEditor& GetEditor() { return m_Editor; }
		EditorContext& GetContext() { return m_Editor.Context(); }
		TransformDimensions& GetDimensions() { return m_Dimensions; }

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

		void Frames(int count)
		{
			for (int frame = 0; frame < count; frame++)
			{
				m_Editor.Host->Time += ImGuiHarness::c_DeltaTime;
				m_Editor.Layer->OnUpdate(Timestep(ImGuiHarness::c_DeltaTime));
				m_Editor.Harness.Frame([this]()
				{
					m_Editor.Layer->OnImGuiRender();
					DrawWindow();
				});
				m_Editor.Host->FrameCount++;
			}
		}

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
		void DrawWindow()
		{
			ImGui::SetNextWindowPos(ImVec2(200.0f, 200.0f));
			ImGui::SetNextWindowSize(ImVec2(700.0f, 200.0f));
			ImGui::SetNextWindowFocus();
			if (ImGui::Begin("Dimensions", nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking))
			{
				EditorPanelContext panelContext { m_Editor.Context(), m_Editor.Layer->GetCommands(), m_Editor.Layer->GetCommandRunner() };
				if (UI::BeginPropertyTable("Transform"))
				{
					m_Dimensions.Draw(panelContext);
					UI::EndPropertyTable();
				}
			}
			ImGui::End();
		}
	private:
		HarnessEditor m_Editor;
		TransformDimensions m_Dimensions;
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
			CHECK(rig.GetContext().GetViewport().GetToolSettings().Gizmo == GizmoOperation::None);
			REQUIRE(rig.GetTool().GetHandles().size() == 6);
			// The handles sit where the faces' centers are drawn.
			for (const ViewportResizeTool::Handle& handle : rig.GetTool().GetHandles())
				CHECK(glm::length(handle.Screen - rig.ToScreen(handle.Center)) < 0.5f);
			const ViewportResizeTool::Handle plusX = rig.GetHandle(0, BoxResize::Side::Max);
			REQUIRE(plusX.Visible);
			REQUIRE(plusX.Enabled);
			CHECK(Near(plusX.Center, rig.GetFace(0, 1.0f)));

			const glm::vec3 minFace = rig.GetFace(0, -1.0f);
			const TransformComponent start = rig.GetTransform();
			const float startSize = rig.GetSize(0);
			const glm::vec2 offset = rig.GetScreenAxis(0, BoxResize::Side::Max) * 90.0f;
			rig.PressAndDrag(0, BoxResize::Side::Max, offset);
			// During the drag the face is under the mouse, and the read-out tells the size and its change.
			CHECK(glm::length(rig.ToScreen(rig.GetFace(0, 1.0f)) - (plusX.Screen + offset)) < 1.5f);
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
		// Typed 2: the beam was 2 m long already; type a change instead.
		CHECK(rig.GetContext().GetUndoStack().GetHistory().empty());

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

	TEST_CASE("Faces seen edge-on cannot be dragged, and a drag toward the horizon stays finite")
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

	TEST_CASE("Another gizmo operation leaves the tool, and T brings back the one it had")
	{
		ResizeRig rig;
		ViewportToolSettings& settings = rig.GetContext().GetViewport().GetToolSettings();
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

		// X anchored at its minimum face (the chip cycles: center, the maximum face, the minimum face).
		CHECK(dimensions.GetAnchor(0) == TransformDimensions::Anchor::Center);
		rig.Click(rig.ProbeCenter("Inspector.Dimensions.Anchor.X"));
		CHECK(dimensions.GetAnchor(0) == TransformDimensions::Anchor::Max);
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
		REQUIRE(rig.GetContext().Undo());
		REQUIRE(rig.GetContext().Undo());
		rig.Frames(1);
		CHECK(Near(dimensions.GetSizes(), glm::vec3(2.0f, 1.0f, 0.5f)));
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
