#include "UI/TransformToolbar.h"

#include "Editor/EditorKeymapActions.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Widgets.h"

#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <iterator>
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
			{ TransformPivot::IndividualOrigins, "Individual Origins", Icons::Group, "Pivot: each entity's own origin (positions stay when scaling)" },
			{ TransformPivot::Cursor, "3D Cursor", Icons::Crosshair, "Pivot: the 3D cursor (Shift+right click places it, Shift+S moves it)" } };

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

	std::optional<TransformPivot> DrawPivotMenuItems(const ViewportToolSettings& settings, const char* probePrefix)
	{
		std::optional<TransformPivot> chosen;
		for (const PivotChoice& choice : c_PivotChoices)
		{
			if (ImGui::MenuItem(choice.Label, nullptr, settings.Pivot == choice.Pivot))
				chosen = choice.Pivot;
			ItemProbe::Record(fmt::format("{}.{}", probePrefix, TransformPivotToString(choice.Pivot)));
		}
		return chosen;
	}

	nlohmann::json DrawTransformToolbar(ViewportToolSettings& settings)
	{
		nlohmann::json change = nlohmann::json::object();
		auto gizmoButton = [&settings, &change](const char* id, const char* icon, GizmoOperation operation, const char* tooltip, const char* action)
		{
			ButtonStyle style;
			style.Active = settings.Gizmo == operation;
			if (ToolbarButton(id, icon, nullptr, KeymapInput::WithShortcut(tooltip, action), style))
				change["gizmo"] = GizmoOperationToString(operation);
			ImGui::SameLine();
		};
		gizmoButton("Toolbar.Select", Icons::MousePointer2, GizmoOperation::None, "Select: no transform gizmo", KeymapActions::c_GizmoNone);
		gizmoButton("Toolbar.Move", Icons::Move3d, GizmoOperation::Translate, "Move the selection", KeymapActions::c_GizmoMove);
		gizmoButton("Toolbar.Rotate", Icons::Rotate3d, GizmoOperation::Rotate, "Rotate the selection", KeymapActions::c_GizmoRotate);
		gizmoButton("Toolbar.Scale", Icons::Scale3d, GizmoOperation::Scale, "Scale the selection", KeymapActions::c_GizmoScale);
		gizmoButton("Toolbar.Resize", Icons::SquareDimensions, GizmoOperation::Resize, "Resize from one side: drag a face, the opposite one stays",
			KeymapActions::c_ResizeTool);
		gizmoButton("Toolbar.Measure", Icons::Ruler, GizmoOperation::Measure,
			"Measure: drag from point to point to leave a ruler (Ctrl snaps its ends to vertices and edges)", KeymapActions::c_MeasureTool);

		const ImGuiStyle& style = ImGui::GetStyle();
		ImGui::SameLine(0.0f, style.ItemSpacing.x * 3.0f);
		const bool world = settings.Space == GizmoSpace::World;
		if (ToolbarButton("Toolbar.Space", world ? Icons::Globe : Icons::Box, world ? "World" : "Local",
			"Gizmo axes: the world's or the entity's own (scaling always uses the entity's)"))
		{
			change["space"] = GizmoSpaceToString(world ? GizmoSpace::Local : GizmoSpace::World);
		}
		ImGui::SameLine();
		// The pivot's icon with a chevron, as the snap button's: a dropdown, as Blender's header shows its pivot.
		const PivotChoice& pivot = FindPivotChoice(settings.Pivot);
		if (ToolbarButton("Toolbar.Pivot", pivot.Icon, nullptr, KeymapInput::WithShortcut(pivot.Tooltip, KeymapActions::c_PivotMenu)))
			ImGui::OpenPopup("PivotSettings");
		ImGui::SameLine(0.0f, 0.0f);
		if (ToolbarButton("Toolbar.PivotChoices", Icons::ChevronDown, nullptr, "Pivot point"))
			ImGui::OpenPopup("PivotSettings");
		if (ImGui::BeginPopup("PivotSettings"))
		{
			ImGui::TextDisabled("Pivot");
			ImGui::Separator();
			if (const std::optional<TransformPivot> chosen = DrawPivotMenuItems(settings, "Toolbar.Pivot"))
				change["pivot"] = TransformPivotToString(*chosen);
			ImGui::EndPopup();
		}
		ImGui::SameLine();
		ButtonStyle snapStyle;
		snapStyle.Active = settings.Snap;
		if (ToolbarButton("Toolbar.Snap", Icons::Magnet, nullptr, "Snap moves, turns and scales to steps, and moves to what is near the mouse (holding Ctrl inverts this)", snapStyle))
			change["snap"] = !settings.Snap;
		ImGui::SameLine(0.0f, 0.0f);
		if (ToolbarButton("Toolbar.SnapSteps", Icons::ChevronDown, nullptr, "Snap to: steps, vertices, edges, surfaces, the 3D cursor"))
			ImGui::OpenPopup("SnapSettings");
		if (ImGui::BeginPopup("SnapSettings"))
		{
			// Blender's Snap To: a step (by steps, or onto the grid's lines), and elements near the mouse, which win while one is
			// near. The steps exclude each other; the set keeps at least one target.
			ImGui::TextDisabled("Snap moves to");
			auto targetsParameter = [](const SnapTargets& targets)
			{
				nlohmann::json names = nlohmann::json::array();
				for (const SnapTarget target : c_SnapTargetOrder)
				{
					if (targets.Has(target))
						names.push_back(SnapTargetToString(target));
				}
				return names;
			};
			for (const SnapTarget target : c_SnapTargetOrder)
			{
				const bool step = target == SnapTarget::Increment || target == SnapTarget::Grid;
				bool on = settings.SnapTo.Has(target);
				const bool pressed = step ? ImGui::RadioButton(GetSnapTargetLabel(target), on) : ImGui::Checkbox(GetSnapTargetLabel(target), &on);
				ItemProbe::Record(fmt::format("Toolbar.SnapTo.{}", SnapTargetToString(target)));
				if (pressed)
				{
					SnapTargets targets = settings.SnapTo;
					// A step's radio button pressed again turns the step off (moves then snap to elements only).
					targets.Set(target, step ? !settings.SnapTo.Has(target) : on);
					if (!targets.IsEmpty())
						change["snapTo"] = targetsParameter(targets);
				}
				if (target == SnapTarget::Increment)
					ImGui::SameLine();
				if (target == SnapTarget::Grid)
					ImGui::Separator();
			}
			if (settings.SnapTo.HasElements())
			{
				ImGui::Separator();
				ImGui::TextDisabled("Snap with");
				for (const SnapBase base : c_SnapBaseOrder)
				{
					if (ImGui::RadioButton(SnapBaseToString(base), settings.SnapWith == base))
						change["snapBase"] = SnapBaseToString(base);
					ItemProbe::Record(fmt::format("Toolbar.SnapBase.{}", SnapBaseToString(base)));
					if (base != c_SnapBaseOrder[std::size(c_SnapBaseOrder) - 1])
						ImGui::SameLine();
				}
				bool align = settings.AlignToSurface;
				if (ImGui::Checkbox("Align to surface", &align))
					change["alignToSurface"] = align;
				ItemProbe::Record("Toolbar.AlignToSurface");
				if (ImGui::IsItemHovered())
					ImGui::SetTooltip("A move snapped onto a surface turns the selection's up axis along the surface's normal");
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
		return change;
	}

}
