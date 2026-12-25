#pragma once

#include "Editor/EditorViewport.h"
#include "Editor/ViewportRenderer.h"

#include <Strata/Core/Base.h>
#include <Strata/Math/Ray.h>

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <vector>

struct ImDrawList;

namespace Strata
{

	class EditorContext;
	struct EditorPanelContext;

	// What a Scene view gives its tools for one frame. A view builds it every frame; its fields are this frame's.
	struct ViewportToolContext
	{
		// The editor (Panel.Context), its commands and runner, and the shell.
		EditorPanelContext& Panel;
		// The view's slot (1 to 4; 1 is the Scene panel's first view). A tool's ImGuizmo state and per-view data go by it.
		uint32_t Slot = 1;
		// Where the view's image is, in UI units, and its framebuffer pixels per unit. Tools draw clipped to it.
		ViewportImageArea ImageRect;
		// The camera the view shows this frame (the editor camera, or the scene's with "Game camera").
		const ViewportView& View;
		// The mouse is over the view's image (and over no other window).
		bool Hovered = false;
		// The view takes the keys this frame: the one under the mouse, else the active view while the panel has the keyboard
		// focus (one view at a time, so a key never acts in two views).
		bool TakesKeys = false;
		// An action run from the action search (F3) is for this view this frame: the tools read their keys as if the mouse
		// were over it (KeymapInput::Trigger answers the action's reader whatever the keyboard does).
		bool ActionTarget = false;
		// A tool's hint line shows in this view: the one taking the keys, else the active view, so a layout shows it once
		// and a single view always.
		bool ShowsHints = false;
		// Whether the view's gizmo takes the mouse: only one view's at a time (the hovered one, or the one a drag started in),
		// never during a camera drag, never once a tool claimed the mouse this frame, and never while another tool's
		// operation runs.
		bool GizmoEnabled = true;
		// What tools before this one claimed this frame (ViewportToolInput), or all of it while another tool's operation
		// runs (IsActive: a gizmo drag owns the mouse and keys until it ends): a tool leaves claimed input alone.
		bool MouseClaimed = false;
		bool KeysClaimed = false;
		// The view's window draw list.
		ImDrawList* DrawList = nullptr;
		// The bottom right corner of the view's name label in the image's top left corner (SceneViewMenu::DrawLabel, drawn over
		// the tools), so that what a tool draws along the image's top edge starts beside it or below it; the image's top left
		// when the view shows no label (the canvas mode).
		glm::vec2 LabelMax = glm::vec2(0.0f);

		EditorContext& GetEditor() const;
		const glm::mat4& GetViewMatrix() const { return View.Camera.View; }
		const glm::mat4& GetProjection() const { return View.Camera.Projection; }
		bool IsOrthographic() const { return View.Camera.Orthographic; }
		// The world ray under a point of the screen (UI units), through the view's camera; under the image's center for an
		// empty image.
		Ray GetRay(const glm::vec2& screenPosition) const;
	};

	// What a tool claims of a frame's input in HandleInput: claimed mouse presses and drags are the tool's (no pick, no camera
	// drag, no gizmo, nothing for the tools after it), claimed keys too (no shortcut of the view: its gizmo, framing and
	// selection keys). The editor's global shortcuts (EditorLayer: undo, save, play) are no view's and stay. A tool whose
	// operation runs (IsActive) need not claim: the view waits for it, and the other tools see everything claimed.
	struct ViewportToolInput
	{
		bool Mouse = false;
		bool Keys = false;
	};

	// A tool of the Scene view: the transform gizmo, and whatever else works on the scene in the view through the mouse and
	// keys (handles, modal operations, menus). Each view has its own tools (CreateViewportTools), so a tool's state is its
	// view's; the view calls them in registration order. Tools change the scene only through commands or a TransformDrag
	// (one undo step each). Main thread only.
	class ViewportTool
	{
	public:
		virtual ~ViewportTool() = default;

		// Every frame the view is shown, before its gizmo, picking and camera navigation: the tool reads the input it acts on
		// and claims what it takes.
		virtual ViewportToolInput HandleInput(const ViewportToolContext&) { return {}; }
		// After the view's image is drawn (the gizmo tool draws the gizmo and applies its drag here; tools after it draw over
		// the gizmo). True when a handle of the tool is under the mouse: a press there is the tool's, never a pick.
		virtual bool Draw(const ViewportToolContext&) { return false; }
		// Where the bar the tool drew last in the view's bottom left corner begins (its top, in UI units): the debug views' legend
		// goes above it. Empty while the tool shows none.
		virtual std::optional<float> GetCornerBarTop() const { return std::nullopt; }
		// An operation of the tool runs (a drag): the view keeps drawing at full rate and its shortcuts wait.
		virtual bool IsActive() const = 0;
		// Ends what the tool holds (the view is hidden, its canvas mode shows): a running operation stays as it is. Uses no
		// ImGui function, so it also works after the ImGui context is gone.
		virtual void Reset(EditorContext& context) = 0;
	};

	// The tools of one Scene view, in the order they run: the registration list of Panels/ViewportTools.cpp, where each tool
	// adds its line.
	std::vector<Scope<ViewportTool>> CreateViewportTools();

}
