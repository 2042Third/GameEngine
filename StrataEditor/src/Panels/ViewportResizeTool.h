#pragma once

#include "Editor/BoxResize.h"
#include "Panels/ViewportTool.h"

#include <Strata/Core/UUID.h>

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	class EditorContext;
	class Scene;

	// The Resize tool of a Scene view (viewport.resizeTool, T): six handles on the faces of the selection's box (one entity's
	// own box, or one around several: BoxResize::Layout), and a drag of one moves that face while the opposite face stays
	// (a BoxResizeDrag: one undo step). The dragged face follows the point of its axis nearest the mouse's ray; it lands on
	// the grid's absolute positions while snapping is on (Ctrl inverts it, viewport.snapInvert) and on the surface under the
	// mouse while Shift is held (viewport.snapSurface). During a drag, digits, a decimal point and a sign type the size
	// ("2" makes it 2 m; "+1" or "-0.5" change it), Backspace erases (transform.erase), Enter or the release applies, and Esc
	// or a right click (viewport.cancelOperation) puts everything back. Handles of faces seen edge-on (their axis within
	// c_DisabledDegrees of the view direction) cannot be dragged; those of faces turned away are drawn smaller. Choosing
	// another gizmo operation (Q, W, E, R, the toolbar) leaves the tool. Main thread only.
	class ViewportResizeTool : public ViewportTool
	{
	public:
		// A face whose axis is within this angle of the direction the camera looks along it cannot be dragged: the mouse could
		// not move it along its axis.
		static constexpr float c_DisabledDegrees = 10.0f;
		// Radii of the handles relative to the font's size: faces toward the camera, faces turned away, and how much farther
		// than its radius the mouse may be from a handle and take it.
		static constexpr float c_FrontRadius = 0.38f;
		static constexpr float c_BackRadius = 0.26f;
		static constexpr float c_PickReach = 1.6f;
		// The longest size a person can type, in characters.
		static constexpr size_t c_MaxTypedLength = 24;

		// One face's handle as the last Draw placed it.
		struct Handle
		{
			int Axis = 0;
			BoxResize::Side Side = BoxResize::Side::Max;
			glm::vec3 Center { 0.0f };  // The face's center in the world
			glm::vec3 Outward { 0.0f }; // Its normal (unit), away from the box
			glm::vec2 Screen { 0.0f };  // Where it is drawn, in UI units
			bool Visible = false;       // In front of the camera
			bool Front = false;         // The face is turned toward the camera
			bool Enabled = false;       // Not seen edge-on: a press can take it
		};

		ViewportToolInput HandleInput(const ViewportToolContext& context) override;
		bool Draw(const ViewportToolContext& context) override;
		bool IsActive() const override { return m_Drag.has_value(); }
		// Ends a drag (it stays as it is, one undo step); the tool stays on.
		void Reset(EditorContext& context) override { End(context); }

		// The tool is on in this view (T turns it on and off).
		bool IsEnabled() const { return m_Enabled; }
		// The handles of the last Draw (none while the tool is off or nothing can be resized), the one under the mouse or
		// dragged (-1 for none), and why nothing can be resized (empty when something can).
		const std::vector<Handle>& GetHandles() const { return m_Handles; }
		int GetHoveredHandle() const { return m_Hovered; }
		const std::string& GetProblem() const { return m_Problem; }
		// During a drag: what was typed, and the read-out drawn at the mouse ("4.00 m (+1.50)").
		const std::string& GetTyped() const { return m_Typed; }
		std::string GetReadout() const;
	private:
		void SetEnabled(EditorContext& context, bool enabled);
		// The box of the selection, measured again when the selection, the scene, a transform or an undo step changed (and
		// while measuring fails, now and then: a mesh may have loaded).
		const BoxResize::Layout* RefreshLayout(EditorContext& context);
		void PlaceHandles(const ViewportToolContext& context, const BoxResize::Layout& layout);
		int FindHandle(const glm::vec2& mouse) const;
		void Begin(const ViewportToolContext& context, int handle);
		void UpdateDrag(const ViewportToolContext& context);
		// The size the mouse asks for this frame (snapped), or the typed one.
		std::optional<float> GetMouseSize(const ViewportToolContext& context);
		std::optional<float> GetTypedSize() const;
		void End(EditorContext& context);
		void Cancel(EditorContext& context);
		void DrawBox(const ViewportToolContext& context, const BoxResize::Layout& layout) const;
		void DrawReadout(const ViewportToolContext& context) const;
	private:
		bool m_Enabled = false;
		// The operation the gizmo had before the tool turned on; it gets it back when the tool turns off.
		GizmoOperation m_PreviousGizmo = GizmoOperation::Translate;

		std::optional<BoxResize::Layout> m_Layout;
		std::string m_Problem;
		const Scene* m_LayoutScene = nullptr;
		uint64_t m_LayoutSelectionVersion = 0;
		uint64_t m_LayoutTransformsVersion = 0;
		uint64_t m_LayoutUndoVersion = 0;
		double m_LayoutTime = 0.0;
		bool m_LayoutValid = false;

		std::vector<Handle> m_Handles;
		int m_Hovered = -1;

		// The drag: the face, where the mouse took it on its axis line, and what the surface snap leaves out.
		std::optional<BoxResizeDrag> m_Drag;
		Handle m_DragHandle;
		float m_GrabDistance = 0.0f;
		float m_LastDistance = 0.0f;
		uint64_t m_DragSelectionVersion = 0;
		std::vector<UUID> m_Ignored;
		std::string m_Typed;
	};

}
