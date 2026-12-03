#include "UI/TransformToolbar.h"

#include "Editor/EditorKeymapActions.h"
#include "UI/Icons.h"
#include "UI/KeymapInput.h"
#include "UI/Widgets.h"

#include <imgui.h>

namespace Strata::UI
{

	namespace
	{

		// Fields of the snap steps popup, in text heights.
		constexpr float c_SnapFieldWidthInFontSizes = 8.0f;

	}

	void DrawTransformToolbar(ViewportToolSettings& settings)
	{
		auto gizmoButton = [&settings](const char* id, const char* icon, GizmoOperation operation, const char* tooltip, const char* action)
		{
			ButtonStyle style;
			style.Active = settings.Gizmo == operation;
			if (ToolbarButton(id, icon, nullptr, KeymapInput::WithShortcut(tooltip, action).c_str(), style))
				settings.Gizmo = operation;
			ImGui::SameLine();
		};
		gizmoButton("Toolbar.Select", Icons::MousePointer2, GizmoOperation::None, "Select: no transform gizmo", KeymapActions::c_GizmoNone);
		gizmoButton("Toolbar.Move", Icons::Move3d, GizmoOperation::Translate, "Move the selection", KeymapActions::c_GizmoMove);
		gizmoButton("Toolbar.Rotate", Icons::Rotate3d, GizmoOperation::Rotate, "Rotate the selection", KeymapActions::c_GizmoRotate);
		gizmoButton("Toolbar.Scale", Icons::Scale3d, GizmoOperation::Scale, "Scale the selection", KeymapActions::c_GizmoScale);

		const ImGuiStyle& style = ImGui::GetStyle();
		ImGui::SameLine(0.0f, style.ItemSpacing.x * 3.0f);
		const bool world = settings.Space == GizmoSpace::World;
		if (ToolbarButton("Toolbar.Space", world ? Icons::Globe : Icons::Box, world ? "World" : "Local",
			"Gizmo axes: the world's or the entity's own (scaling always uses the entity's)"))
		{
			settings.Space = world ? GizmoSpace::Local : GizmoSpace::World;
		}
		ImGui::SameLine();
		ButtonStyle snapStyle;
		snapStyle.Active = settings.Snap;
		if (ToolbarButton("Toolbar.Snap", Icons::Magnet, nullptr, "Snap gizmo drags to steps (holding Ctrl inverts this)", snapStyle))
			settings.Snap = !settings.Snap;
		ImGui::SameLine(0.0f, 0.0f);
		if (ToolbarButton("Toolbar.SnapSteps", Icons::ChevronDown, nullptr, "Snapping steps"))
			ImGui::OpenPopup("SnapSettings");
		if (ImGui::BeginPopup("SnapSettings"))
		{
			const float fieldWidth = ImGui::GetFontSize() * c_SnapFieldWidthInFontSizes;
			ImGui::SetNextItemWidth(fieldWidth);
			ImGui::DragFloat("Move (units)", &settings.TranslateSnap, 0.05f, 0.001f, ViewportToolSettings::c_MaxTranslateSnap, "%.3f", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetNextItemWidth(fieldWidth);
			ImGui::DragFloat("Rotate (degrees)", &settings.RotateSnap, 0.5f, 0.1f, ViewportToolSettings::c_MaxRotateSnap, "%.1f", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetNextItemWidth(fieldWidth);
			ImGui::DragFloat("Scale (factor)", &settings.ScaleSnap, 0.01f, 0.001f, ViewportToolSettings::c_MaxScaleSnap, "%.3f", ImGuiSliderFlags_AlwaysClamp);
			ImGui::EndPopup();
		}
	}

}
