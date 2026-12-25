#pragma once

#include "Editor/EditorPlacement.h"
#include "Panels/ViewportTool.h"
#include "UI/MenuFilter.h"

#include <optional>

namespace Strata
{

	// The Scene view's menus at the mouse, as Blender's. Each opens its popup in Draw (the view's window) and closes it like
	// any menu; what they create or change goes through commands (one undo step each).

	// A right click that did not move (KeymapActions::c_ContextMenu; a right drag flies) opens the menu of the selection
	// (SceneHierarchyPanel::DrawEntityMenuItems, recorded as "ViewportMenu.<Item>", then Connect and Connect as Chain:
	// JointConnectMenu, recorded as "ViewportMenu.Connect.<Type>"), or the Create menu when nothing is
	// selected, whose entity rests on the surface under the click; typing filters it, recorded as "ViewportContextMenu.Filter".
	// A right press another tool took (it cancels a gizmo drag) opens nothing on its release.
	class ViewportContextMenuTool : public ViewportTool
	{
	public:
		ViewportToolInput HandleInput(const ViewportToolContext& context) override;
		bool Draw(const ViewportToolContext& context) override;
		bool IsActive() const override { return false; }
		void Reset(EditorContext& context) override;
	private:
		bool m_PressOpens = false; // The right button went down over the view with the mouse unclaimed
		bool m_Open = false;       // Open the popup in the next Draw
		std::optional<EditorPlacement::Surface> m_Surface; // Under the click (the Create menu's entity rests on it)
		UI::MenuFilter m_Filter;           // The Create menu's
	};

	// The keymap's Connect Menu over the view (KeymapActions::c_ConnectMenu, unbound in both presets) opens the joint types at
	// the mouse, recorded as "ViewportConnectMenu.<Type>": physics joints between the selected bodies (JointConnectMenu).
	class ViewportConnectMenuTool : public ViewportTool
	{
	public:
		ViewportToolInput HandleInput(const ViewportToolContext& context) override;
		bool Draw(const ViewportToolContext& context) override;
		bool IsActive() const override { return false; }
		void Reset(EditorContext& context) override;
	private:
		bool m_Open = false;
	};

	// Shift+A over the view (KeymapActions::c_AddMenu) opens the Create menu at the mouse, recorded as "Create.<Preset>" as every Create menu:
	// the new entity rests on the surface under the mouse. Typing leaves the items the text names (UI::MenuFilter, recorded as
	// "ViewportAddMenu.Filter").
	class ViewportAddMenuTool : public ViewportTool
	{
	public:
		ViewportToolInput HandleInput(const ViewportToolContext& context) override;
		bool Draw(const ViewportToolContext& context) override;
		bool IsActive() const override { return false; }
		void Reset(EditorContext& context) override;
	private:
		bool m_Open = false;
		std::optional<EditorPlacement::Surface> m_Surface;
		UI::MenuFilter m_Filter;
	};

}
