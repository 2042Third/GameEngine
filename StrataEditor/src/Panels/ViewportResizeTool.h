#pragma once

#include "Editor/BoxResize.h"
#include "Editor/TransformSnap.h"
#include "Editor/TransformEdit.h"
#include "Panels/ViewportTool.h"

#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorContext;
	class EditorKeymap;
	class Scene;

	// The Resize tool of a Scene view (GizmoOperation::Resize, the tool setting every view shares: T, the toolbar's Resize
	// button, the tool menu or viewport.setSettings {gizmo: "Resize"} choose it): six handles beside the faces of the selection's box (one entity's
	// own box, or one around several: BoxResize::Layout), and a drag of one moves that face while the opposite face stays
	// (a BoxResizeDrag: one undo step). The dragged face follows the point of its axis nearest the mouse's ray; it lands on
	// the grid's absolute positions while snapping is on (Ctrl inverts it, viewport.snapInvert) and on the surface under the
	// mouse while Shift is held (viewport.snapSurface). A click on a handle (released without a drag) leaves the face on the
	// mouse until Enter or a left press (viewport.confirmOperation), as Blender's tools do. During either, digits, a decimal
	// point and a sign type the size ("2" makes it 2 m; "+1" or "-0.5" change it), Backspace erases (transform.erase), Enter
	// or the release of a drag applies, and Esc or a right click (viewport.cancelOperation) puts everything back. Handles of
	// faces seen head-on (their normal within c_DisabledDegrees of the view direction) cannot be dragged; those of faces
	// turned away are drawn smaller, and not at all where a handle of a face toward the camera covers them. Choosing another
	// gizmo operation (Q, W, E, R, the toolbar's Select, Move, Rotate and Scale) leaves the tool, and T again goes back to
	// the operation T left (ViewportToolSettings::ResizeReturn); its keys wait while the camera flies. Main thread only.
	class ViewportResizeTool : public ViewportTool
	{
	public:
		// A face whose normal is within this angle of the direction the camera looks along it cannot be dragged: the mouse
		// could not move it along its axis.
		static constexpr float c_DisabledDegrees = 10.0f;
		// Radii of the handles relative to the font's size: faces toward the camera, faces turned away, and how much farther
		// than its radius the mouse may be from a handle and take it.
		static constexpr float c_FrontRadius = 0.5f;
		static constexpr float c_BackRadius = 0.34f;
		static constexpr float c_PickReach = 1.5f;
		// How far a handle is drawn outside its face along the face's axis, relative to the font's size: the handles of a
		// thin beam's long faces would otherwise sit on one another in the middle of the beam.
		static constexpr float c_HandleOffset = 1.2f;
		// A face turned away by less than about 15 degrees from square to the view (the cosine of the angle between its normal
		// and the view's ray) counts as one toward the camera: the end faces of a beam seen from the front or level with it,
		// the faces the person reaches for most, are drawn and taken as front faces.
		static constexpr float c_SideOnCosine = 0.26f;
		// The longest size a person can type, in characters.
		static constexpr size_t c_MaxTypedLength = 24;
		// The line at the image's bottom left while the tool is on and something can be resized (else why not), followed by the
		// chord that leaves the tool (GetHint). Drawn only where hints show (ViewportToolContext::ShowsHints), so a layout shows
		// it once (probe "Viewport.ResizeHint", with the text).
		static constexpr const char* c_Hint = "Resize: drag a face's handle, or click it and type a size";

		// One face's handle as the last Draw placed it.
		struct Handle
		{
			int Axis = 0;
			BoxResize::Side Side = BoxResize::Side::Max;
			glm::vec3 Center { 0.0f };  // The face's center in the world
			glm::vec3 Outward { 0.0f }; // Its normal (unit), away from the box
			glm::vec3 Point { 0.0f };   // Where the handle is in the world: on the face's axis, c_HandleOffset outside the face
			glm::vec2 Screen { 0.0f };  // Where it is drawn (Point), in UI units
			bool Visible = false;       // In front of the camera
			bool Front = false;         // The face is turned toward the camera (or seen from the side)
			bool Enabled = false;       // Not seen head-on: a press can take it
			bool Covered = false;       // A face turned away whose handle lies under one of a face toward the camera: not drawn
		};

		ViewportToolInput HandleInput(const ViewportToolContext& context) override;
		bool Draw(const ViewportToolContext& context) override;
		bool IsActive() const override { return m_Drag.has_value(); }
		// Ends a drag (it stays as it is, one undo step): the view is hidden or goes away.
		void Reset(EditorContext& context) override;

		// The tool was on (GizmoOperation::Resize) when the view last ran it.
		bool IsEnabled() const { return m_Enabled; }
		// The handles of the last Draw (none while the tool is off or nothing can be resized), the one under the mouse or
		// dragged (-1 for none), and why nothing can be resized (empty when something can).
		const std::vector<Handle>& GetHandles() const { return m_Handles; }
		int GetHoveredHandle() const { return m_Hovered; }
		const std::string& GetProblem() const { return m_Problem; }
		// The hint line as the tool draws it: c_Hint and the chord back to the tool in use before ("T: back to Move"). Made
		// again only when the keymap or that tool changes.
		const std::string& GetHint(const EditorContext& context);
		// A handle was clicked: its face follows the mouse with no button held, until a confirm or a cancel.
		bool IsModal() const { return m_Drag.has_value() && m_Modal; }
		// During a drag: what was typed, and the read-out drawn at the mouse ("4.00 m (+1.50)", "| grid" or "| surface" after it
		// while the face snaps).
		const std::string& GetTyped() const { return m_Typed; }
		std::string GetReadout() const;
		// How often the selection was measured (tests: only when something changed).
		uint64_t GetMeasureCount() const { return m_MeasureCount; }
	private:
		// T: the Resize tool, or back to the operation T left.
		static void Toggle(EditorContext& context);
		void SetEnabled(bool enabled);
		// The box of the selection, measured again when the selection, the scene, a transform, an undo step or an asset's
		// content changed (while playing, at most every c_PlayRemeasureSeconds for moved transforms), and now and then while
		// a mesh it needs is still loading.
		const BoxResize::Layout* RefreshLayout(EditorContext& context);
		void PlaceHandles(const ViewportToolContext& context, const BoxResize::Layout& layout, const std::optional<BoxResize::BoxChange>& change);
		int FindHandle(const glm::vec2& mouse) const;
		void Begin(const ViewportToolContext& context, int handle);
		void UpdateDrag(const ViewportToolContext& context);
		// The size the mouse asks for this frame (snapped), or the typed one.
		std::optional<float> GetMouseSize(const ViewportToolContext& context);
		std::optional<float> GetTypedSize() const;
		void End(EditorContext& context);
		void Cancel(EditorContext& context);
		void DrawBox(const ViewportToolContext& context, const BoxResize::Layout& layout, const std::optional<BoxResize::BoxChange>& change) const;
		void DrawReadout(const ViewportToolContext& context) const;
		void DrawHint(const ViewportToolContext& context, std::string_view text) const;
	private:
		bool m_Enabled = false;

		std::optional<BoxResize::Layout> m_Layout;
		std::string m_Problem;
		std::string m_Hint;
		uint64_t m_HintKeymapVersion = 0;
		const EditorKeymap* m_HintKeymap = nullptr;
		GizmoOperation m_HintReturn = GizmoOperation::None;
		const Scene* m_LayoutScene = nullptr;
		uint64_t m_LayoutSelectionVersion = 0;
		uint64_t m_LayoutTransformsVersion = 0;
		uint64_t m_LayoutUndoVersion = 0;
		uint64_t m_LayoutContentVersion = 0;
		double m_LayoutTime = 0.0;
		bool m_LayoutValid = false;
		bool m_LayoutPending = false;
		uint64_t m_MeasureCount = 0;

		std::vector<Handle> m_Handles;
		int m_Hovered = -1;

		// The drag: the face, where the mouse took it on its axis line, and what the surface snap leaves out.
		std::optional<BoxResizeDrag> m_Drag;
		Handle m_DragHandle;
		float m_GrabDistance = 0.0f;
		float m_LastDistance = 0.0f;
		uint64_t m_DragSelectionVersion = 0;
		std::vector<Entity> m_Ignored; // Resolved once at the start (no allocation per frame)
		std::string m_Typed;
		bool m_Moved = false;  // The button moved past the drag threshold while held
		bool m_Modal = false;  // Clicked, not dragged: the face follows the mouse until a confirm
		// What the dragged face snapped to this frame (the read-out says it), and the element it snapped onto (the marker).
		std::optional<SnapTarget> m_Snapped;
		std::optional<SnapHit> m_SnapHit;
	};

}
