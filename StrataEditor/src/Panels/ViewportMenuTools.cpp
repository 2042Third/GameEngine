#include "Panels/ViewportMenuTools.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Panels/SceneHierarchyPanel.h"
#include "UI/EditorShell.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"

#include <Strata/Math/AABB.h>
#include <Strata/Math/Ray.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>

#include <limits>

namespace Strata
{

	namespace
	{

		constexpr const char* c_ContextMenuPopup = "ViewportContextMenu";
		constexpr const char* c_AddMenuPopup = "ViewportAddMenu";

		// The surface under the mouse, as a drop there would land (EditorPlacement::Place: a surface of the scene, else the
		// grid, else in front of the camera).
		EditorPlacement::Surface FindSurfaceUnderMouse(const ViewportToolContext& context)
		{
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			const Ray ray = context.GetRay(glm::vec2(mouse.x, mouse.y));
			EditorContext& editor = context.GetEditor();
			EditorPlacement::PlacementRequest request = EditorPlacement::MakeRayRequest(ray.Origin, ray.Direction,
				std::numeric_limits<float>::max(), EditorPlacement::GetFallbackDistance(&editor.GetViewport().GetCamera()), std::nullopt);
			request.Visibility = editor.GetViewport().GetVisibility().GetViewFilter(context.Slot);
			const std::optional<EditorPlacement::Placement> placement = EditorPlacement::Place(*editor.GetActiveScene(), request, AABB());
			return placement ? placement->RestingOn : EditorPlacement::Surface {};
		}

		// The Create menu as a popup at the mouse, its items recorded under `probePrefix`.
		void DrawCreatePopup(const ViewportToolContext& context, const std::optional<EditorPlacement::Surface>& surface)
		{
			ImGui::TextDisabled("Create");
			ImGui::Separator();
			SceneHierarchyPanel::DrawCreateMenu(context.GetEditor(), context.Panel.Commands, context.Panel.Runner, UUID::Null(), {}, surface);
		}

	}

	ViewportToolInput ViewportContextMenuTool::HandleInput(const ViewportToolContext& context)
	{
		// The release of a press another tool or the camera took opens nothing (a right press cancels a gizmo drag).
		if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
			m_PressOpens = context.Hovered && !context.MouseClaimed;
		if (!m_PressOpens || context.MouseClaimed || !context.Hovered)
			return {};
		if (!KeymapInput::IsPressed(KeymapActions::c_ContextMenu, KeymapInput::Route::Direct, false, KeymapInput::Device::Mouse))
			return {};
		m_PressOpens = false;
		m_Open = true;
		// What the Create menu makes rests on the surface under the mouse, or on the 3D cursor while it shows (the menu's own
		// choice when given none: SceneHierarchyPanel::DrawCreateMenu).
		const bool atCursor = context.GetEditor().GetSceneCursor().Visible;
		m_Surface = context.GetEditor().GetPrimarySelection() || atCursor ? std::nullopt : std::optional(FindSurfaceUnderMouse(context));
		return { true, false };
	}

	bool ViewportContextMenuTool::Draw(const ViewportToolContext& context)
	{
		ImGui::PushID(static_cast<int>(context.Slot));
		if (m_Open)
		{
			ImGui::OpenPopup(c_ContextMenuPopup);
			m_Open = false;
		}
		if (ImGui::BeginPopup(c_ContextMenuPopup))
		{
			EditorContext& editor = context.GetEditor();
			Scene& scene = *editor.GetActiveScene();
			if (const Entity primary = editor.GetPrimarySelection())
			{
				// Rename as F2 does in the view: in the Hierarchy's row.
				SceneHierarchyPanel::EntityMenuHooks hooks;
				if (EditorShell* shell = context.Panel.Shell)
					hooks.Rename = [shell](UUID id) { shell->RenameEntity(id); };
				SceneHierarchyPanel::DrawEntityMenuItems(editor, context.Panel.Commands, context.Panel.Runner, scene, primary, {}, "ViewportMenu",
					context.Panel.Shell, hooks);
			}
			else
			{
				DrawCreatePopup(context, m_Surface);
			}
			ImGui::EndPopup();
		}
		ImGui::PopID();
		return false;
	}

	void ViewportContextMenuTool::Reset(EditorContext&)
	{
		m_PressOpens = false;
		m_Open = false;
		m_Surface.reset();
	}

	ViewportToolInput ViewportAddMenuTool::HandleInput(const ViewportToolContext& context)
	{
		// Shift+A while flying moves left faster: only over a view that is not flying. Nor while a field of another panel types
		// or drags (a capital A typed into a name with the mouse resting over the view), whose keys are its own.
		const ImGuiIO& io = ImGui::GetIO();
		if (context.KeysClaimed || !context.Hovered || KeymapInput::IsDragging(KeymapActions::c_Fly) || io.WantTextInput || ImGui::IsAnyItemActive())
			return {};
		if (!KeymapInput::IsPressed(KeymapActions::c_AddMenu, KeymapInput::Route::Direct, false, KeymapInput::Device::Keyboard))
			return {};
		m_Open = true;
		// On the 3D cursor while it shows, as Blender adds there (the Create menu's choice when given no surface).
		m_Surface = context.GetEditor().GetSceneCursor().Visible ? std::nullopt : std::optional(FindSurfaceUnderMouse(context));
		return { false, true };
	}

	bool ViewportAddMenuTool::Draw(const ViewportToolContext& context)
	{
		ImGui::PushID(static_cast<int>(context.Slot));
		if (m_Open)
		{
			ImGui::OpenPopup(c_AddMenuPopup);
			m_Open = false;
		}
		if (ImGui::BeginPopup(c_AddMenuPopup))
		{
			DrawCreatePopup(context, m_Surface);
			ImGui::EndPopup();
		}
		ImGui::PopID();
		return false;
	}

	void ViewportAddMenuTool::Reset(EditorContext&)
	{
		m_Open = false;
		m_Surface.reset();
	}

}
