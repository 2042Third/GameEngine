#include "UI/TransformToolbar.h"

#include "Editor/EditorKeymapActions.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Widgets.h"

#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <string>

namespace Strata::UI
{

	namespace
	{

		// Fields of the snap steps popup, in text heights.
		constexpr float c_SnapFieldWidthInFontSizes = 8.0f;

		struct PivotChoice
		{
			TransformPivot Pivot;
			const char* Label;
			const char* Icon;
			const char* Tooltip;
		};

		constexpr PivotChoice c_PivotChoices[] = {
			{ TransformPivot::Median, "Median Point", Icons::CircleDot, "Pivot: the mean of the selected entities' origins" },
			{ TransformPivot::BoundingBoxCenter, "Bounding Box Center", Icons::SquareDashed, "Pivot: the center of the box around the selected entities' origins" },
			{ TransformPivot::ActiveElement, "Active Element", Icons::Target, "Pivot: the primary selected entity's origin" },
			{ TransformPivot::IndividualOrigins, "Individual Origins", Icons::Group, "Pivot: each entity's own origin (positions stay when scaling)" } };

		const PivotChoice& FindPivotChoice(TransformPivot pivot)
		{
			for (const PivotChoice& choice : c_PivotChoices)
			{
				if (choice.Pivot == pivot)
					return choice;
			}
			return c_PivotChoices[0];
		}

	}

	void DrawPivotMenuItems(ViewportToolSettings& settings, const char* probePrefix)
	{
		for (const PivotChoice& choice : c_PivotChoices)
		{
			if (ImGui::MenuItem(choice.Label, nullptr, settings.Pivot == choice.Pivot))
				settings.Pivot = choice.Pivot;
			ItemProbe::Record(fmt::format("{}.{}", probePrefix, TransformPivotToString(choice.Pivot)));
		}
	}

	void DrawTransformToolbar(ViewportToolSettings& settings)
	{
		auto gizmoButton = [&settings](const char* id, const char* icon, GizmoOperation operation, const char* tooltip, const char* action)
		{
			ButtonStyle style;
			style.Active = settings.Gizmo == operation;
			if (ToolbarButton(id, icon, nullptr, KeymapInput::WithShortcut(tooltip, action), style))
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
		const PivotChoice& pivot = FindPivotChoice(settings.Pivot);
		if (ToolbarButton("Toolbar.Pivot", pivot.Icon, nullptr, KeymapInput::WithShortcut(pivot.Tooltip, KeymapActions::c_PivotMenu)))
			ImGui::OpenPopup("PivotSettings");
		if (ImGui::BeginPopup("PivotSettings"))
		{
			ImGui::TextDisabled("Pivot");
			ImGui::Separator();
			DrawPivotMenuItems(settings, "Toolbar.Pivot");
			ImGui::EndPopup();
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
			// Blender's Snap To: by steps, or onto the grid's lines (moves only).
			ImGui::TextDisabled("Snap moves to");
			for (SnapTarget target : { SnapTarget::Increment, SnapTarget::Grid })
			{
				if (ImGui::RadioButton(target == SnapTarget::Grid ? "Grid (absolute)" : "Increment", settings.SnapTo == target))
					settings.SnapTo = target;
				ItemProbe::Record(fmt::format("Toolbar.SnapTo.{}", SnapTargetToString(target)));
				if (target == SnapTarget::Increment)
					ImGui::SameLine();
			}
			ImGui::Separator();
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
