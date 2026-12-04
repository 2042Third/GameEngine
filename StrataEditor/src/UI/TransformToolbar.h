#pragma once

#include "Editor/ViewportToolSettings.h"

#include <nlohmann/json.hpp>

#include <optional>

namespace Strata::UI
{

	// The main toolbar's transform tools: the gizmo's operation (Select, Move, Rotate, Scale), its space (World or Local), the
	// pivot's dropdown, the snap toggle and the popup of what moves snap to and the snapping steps, for the viewport's tool
	// settings, shared by every Scene view. A choice (operation, space, pivot, snap, snap target) is returned as
	// viewport.setSettings parameters ({"pivot": "Median"}; empty without one) for the caller to run the command, so the
	// activity journal and replays have it; the steps' fields change `settings` as they are dragged. Drawn by EditorLayer at the
	// toolbar's left, on one line (the items after them follow on it). Main thread only.
	nlohmann::json DrawTransformToolbar(ViewportToolSettings& settings);

	// The menu items of the pivot choices (Median Point, Bounding Box Center, Active Element, Individual Origins), the chosen
	// one checked; returns the pivot clicked (the caller runs viewport.setSettings with it). Each item's probe is
	// "<probePrefix>.<TransformPivotToString>". Drawn in the toolbar's pivot dropdown and the Scene view's pivot menu
	// (viewport.pivotMenu).
	std::optional<TransformPivot> DrawPivotMenuItems(const ViewportToolSettings& settings, const char* probePrefix);

}
