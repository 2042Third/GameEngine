#pragma once

#include "Panels/ViewportTool.h"

namespace Strata
{

	class EditorContext;

	// The keys of the Scene view's tool settings that open menus or flip a setting, as Blender has them: Shift+Tab toggles
	// snapping (viewport.toggleSnap), Shift+Space opens the tool menu at the mouse (viewport.toolMenu: no gizmo, Move, Rotate,
	// Scale, Resize), the period key the pivot menu (viewport.pivotMenu: ViewportToolSettings::Pivot). They are the Blender preset's; Strata's toolbar holds the same choices. Read while the mouse is over the view and
	// nothing claimed the keys; a key it takes is claimed. Main thread only.
	class ViewportToolKeys : public ViewportTool
	{
	public:
		// The tool menu's popup, in the view's window.
		static constexpr const char* c_ToolMenu = "ViewportToolMenu";
		static constexpr const char* c_PivotMenu = "ViewportPivotMenu";

		ViewportToolInput HandleInput(const ViewportToolContext& context) override;
		// Draws the menus it opened. Never over a handle.
		bool Draw(const ViewportToolContext& context) override;
		bool IsActive() const override { return false; }
		void Reset(EditorContext&) override
		{
			m_OpenToolMenu = false;
			m_OpenPivotMenu = false;
		}
	private:
		bool m_OpenToolMenu = false;
		bool m_OpenPivotMenu = false;
	};

}
