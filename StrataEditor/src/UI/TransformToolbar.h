#pragma once

#include "Editor/ViewportToolSettings.h"

namespace Strata::UI
{

	// The main toolbar's transform tools: the gizmo's operation (Select, Move, Rotate, Scale), its space (World or Local),
	// the snap toggle and the popup of the snapping steps. They change the viewport's tool settings, shared by every Scene
	// view. Drawn by EditorLayer at the toolbar's left, on one line (the items after them follow on it). Main thread only.
	void DrawTransformToolbar(ViewportToolSettings& settings);

}
