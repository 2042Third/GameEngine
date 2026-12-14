#include "Panels/ViewportToolKeys.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorViewport.h"
#include "Editor/ViewportToolSettings.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/TransformToolbar.h"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <optional>

namespace Strata
{

	ViewportToolInput ViewportToolKeys::HandleInput(const ViewportToolContext& context)
	{
		// The view's keys: only while the mouse is over it (Blender's keys go to the area under the mouse), never while a field
		// takes text, a tool before this one took the keys or the camera flies (its keys move the camera).
		if (!(context.Hovered || context.ActionTarget) || context.KeysClaimed || ImGui::GetIO().WantTextInput || KeymapInput::IsDragging(KeymapActions::c_Fly))
			return {};
		EditorContext& editor = context.GetEditor();
		const ViewportToolSettings& settings = editor.GetViewport().GetToolSettings();
		ViewportToolInput claims;
		if (KeymapInput::IsPressed(KeymapActions::c_ToggleSnap, KeymapInput::Route::Direct, false, KeymapInput::Device::Keyboard))
		{
			// Through the command, as the toolbar's toggle: the activity journal shows it.
			RunEditorCommand(editor, context.Panel.Commands, "viewport.setSettings", { { "snap", !settings.Snap } });
			claims.Keys = true;
		}
		if (KeymapInput::IsPressed(KeymapActions::c_ToolMenu, KeymapInput::Route::Direct, false, KeymapInput::Device::Keyboard))
		{
			m_OpenToolMenu = true;
			claims.Keys = true;
		}
		if (KeymapInput::IsPressed(KeymapActions::c_PivotMenu, KeymapInput::Route::Direct, false, KeymapInput::Device::Keyboard))
		{
			m_OpenPivotMenu = true;
			claims.Keys = true;
		}
		return claims;
	}

	bool ViewportToolKeys::Draw(const ViewportToolContext& context)
	{
		if (m_OpenToolMenu)
		{
			ImGui::OpenPopup(c_ToolMenu);
			m_OpenToolMenu = false;
		}
		if (m_OpenPivotMenu)
		{
			ImGui::OpenPopup(c_PivotMenu);
			m_OpenPivotMenu = false;
		}
		EditorContext& editor = context.GetEditor();
		const ViewportToolSettings& settings = editor.GetViewport().GetToolSettings();
		if (ImGui::BeginPopup(c_PivotMenu))
		{
			ImGui::TextDisabled("Pivot Point");
			ImGui::Separator();
			if (const std::optional<TransformPivot> chosen = UI::DrawPivotMenuItems(settings, "Viewport.PivotMenu"))
				RunEditorCommand(editor, context.Panel.Commands, "viewport.setSettings", { { "pivot", TransformPivotToString(*chosen) } });
			ImGui::EndPopup();
		}
		if (!ImGui::BeginPopup(c_ToolMenu))
			return false;
		ImGui::TextDisabled("Tool");
		ImGui::Separator();
		struct Item
		{
			const char* Probe;
			const char* Label;
			GizmoOperation Operation;
			const char* Action; // Its key in the active preset, when it has one
		};
		const Item items[] = {
			{ "Viewport.ToolMenu.Select", "Select (No Gizmo)", GizmoOperation::None, KeymapActions::c_GizmoNone },
			{ "Viewport.ToolMenu.Move", "Move", GizmoOperation::Translate, KeymapActions::c_GizmoMove },
			{ "Viewport.ToolMenu.Rotate", "Rotate", GizmoOperation::Rotate, KeymapActions::c_GizmoRotate },
			{ "Viewport.ToolMenu.Scale", "Scale", GizmoOperation::Scale, KeymapActions::c_GizmoScale },
			{ "Viewport.ToolMenu.Resize", "Resize", GizmoOperation::Resize, KeymapActions::c_ResizeTool },
			{ "Viewport.ToolMenu.Measure", "Measure", GizmoOperation::Measure, KeymapActions::c_MeasureTool } };
		for (const Item& item : items)
		{
			if (ImGui::MenuItem(item.Label, KeymapInput::GetShortcutText(item.Action), settings.Gizmo == item.Operation))
				RunEditorCommand(editor, context.Panel.Commands, "viewport.setSettings", { { "gizmo", GizmoOperationToString(item.Operation) } });
			UI::ItemProbe::Record(item.Probe);
		}
		// The Measure tool's rulers stay until cleared, whichever tool is on.
		ImGui::Separator();
		const bool rulers = !editor.GetViewport().GetRulers().empty();
		if (ImGui::MenuItem("Clear Rulers", nullptr, false, rulers))
			RunEditorCommand(editor, context.Panel.Commands, "viewport.clearRulers", nlohmann::json::object());
		UI::ItemProbe::Record("Viewport.ToolMenu.ClearRulers", rulers);
		ImGui::EndPopup();
		return false;
	}

}
