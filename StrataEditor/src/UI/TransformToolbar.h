#pragma once

#include "Editor/ViewportToolSettings.h"

namespace Strata::UI
{

	// The main toolbar's transform tools: the gizmo's operation (Select, Move, Rotate, Scale), its space (World or Local), the
	// pivot's dropdown, the snap toggle and the popup of what moves snap to and the snapping steps. They change the viewport's
	// tool settings, shared by every Scene view. Drawn by EditorLayer at the toolbar's left, on one line (the items after them
	// follow on it). Main thread only.
	void DrawTransformToolbar(ViewportToolSettings& settings);

	// The menu items of the pivot choices (Median Point, Bounding Box Center, Active Element, Individual Origins), the chosen
	// one checked; a click changes settings.Pivot. Each item's probe is "<probePrefix>.<TransformPivotToString>". Drawn in
	// the toolbar's pivot dropdown and the Scene view's pivot menu (viewport.pivotMenu).
	void DrawPivotMenuItems(ViewportToolSettings& settings, const char* probePrefix);

}
