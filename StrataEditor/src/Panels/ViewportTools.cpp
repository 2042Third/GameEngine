#include "Panels/ViewportTool.h"

#include "Editor/EditorPlacement.h"
#include "Panels/ViewportCursorTool.h"
#include "Panels/ViewportGizmoTool.h"
#include "Panels/ViewportMeasureTool.h"
#include "Panels/ViewportModalTool.h"
#include "Panels/ViewportNavigationGizmo.h"
#include "Panels/ViewportToolKeys.h"
#include "Panels/ViewportResizeTool.h"
#include "Panels/ViewportVFXTool.h"
#include "Panels/ViewportMenuTools.h"
#include "UI/EditorPanelRegistry.h"

namespace Strata
{

	EditorContext& ViewportToolContext::GetEditor() const
	{
		return Panel.Context;
	}

	Ray ViewportToolContext::GetRay(const glm::vec2& screenPosition) const
	{
		glm::vec2 ndc(0.0f);
		if (ImageRect.Size.x > 0.0f && ImageRect.Size.y > 0.0f)
		{
			const glm::vec2 uv = (screenPosition - ImageRect.Min) / ImageRect.Size;
			ndc = glm::vec2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
		}
		return EditorPlacement::MakeViewRay(View.Camera, ndc);
	}

	std::vector<Scope<ViewportTool>> CreateViewportTools()
	{
		// The order they run in: a tool sees what the ones before it claimed. One line per tool. The modal transform comes
		// first: while it runs, the keys and the mouse are its own (the gizmo is inert), and its G, R and S start nothing during
		// a gizmo drag (another operation claims the keys).
		std::vector<Scope<ViewportTool>> tools;
		tools.push_back(CreateScope<ViewportModalTool>());
		tools.push_back(CreateScope<ViewportGizmoTool>());
		tools.push_back(CreateScope<ViewportToolKeys>());
		// The cursor before the resize tool: their input never meets (Shift with the right button and Shift+S against left
		// drags on handles and T), and the resize handles draw over the cursor, so the one of a face the cursor sits on
		// stays in sight.
		tools.push_back(CreateScope<ViewportCursorTool>());
		tools.push_back(CreateScope<ViewportResizeTool>());
		// The rulers after the resize handles (the two tools are never on together) and before the menus: a ruler drag owns the
		// mouse until it ends.
		tools.push_back(CreateScope<ViewportMeasureTool>());
		tools.push_back(CreateScope<ViewportContextMenuTool>());
		tools.push_back(CreateScope<ViewportAddMenuTool>());
		tools.push_back(CreateScope<ViewportConnectMenuTool>());
		// The particle preview's bar, over the other tools; it claims presses on itself, so the view never picks through it.
		tools.push_back(CreateScope<ViewportVFXTool>());
		// Last: the navigation gizmo draws over the transform gizmo, and the mouse in its corner is its own (the transform
		// gizmo draws in the same frame with the claim known, so its handles there are inert), unless a drag of another runs.
		tools.push_back(CreateScope<ViewportNavigationGizmo>());
		return tools;
	}

}
