#pragma once

#include "Editor/EditorViewport.h"
#include "Editor/TransformEdit.h"
#include "Editor/ViewportRenderer.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>

namespace Strata
{

	class EditorContext;

	// A view the transform gizmo is shown in, for one frame.
	struct ViewportGizmoView
	{
		// The view's slot. Each view's gizmo has an ImGuizmo ID of its own (ImGuizmo::PushID), so a drag belongs to the view
		// it started in.
		uint32_t Slot = 1;
		// Where the view's image is: the gizmo is drawn clipped to it.
		ViewportImageArea Image;
		// The camera the view shows.
		const ViewportView& View;
		// Whether the gizmo takes the mouse in this view. ImGuizmo hit-tests handles against the whole window, not the view's
		// rectangle, so a view whose handles reach into another view's must be disabled while the mouse is over that one.
		bool Enabled = true;
	};

	// The transform gizmo (Strata's copy of ImGuizmo) on the selection's primary entity, in one view: it draws the handles of
	// the toolbar's operation, and a drag of one moves, turns or scales the selection through a TransformDrag (one undo step);
	// Esc or a right click during a drag cancels it. A view holds one. Main thread only.
	class ViewportGizmoTool
	{
	public:
		// The length of the gizmo's axes on screen, in UI units at UI scale 1, in a view of every size (Blender's gizmos are
		// about as large).
		static constexpr float c_GizmoPixels = 75.0f;
		// The handle under the mouse is drawn in the theme's accent and its lines this many times as thick.
		static constexpr float c_GizmoHoveredLineScale = 1.5f;
		// ImGuizmo's size of the gizmo (in clip space across the image's longer side, as ImGuizmo measures it) that draws its
		// axes c_GizmoPixels long at the UI scale, in an image of `imageSize` UI units.
		static float GetGizmoClipSize(const glm::vec2& imageSize, float uiScale);

		// Draws the gizmo in the view's image and applies its drag. True when a handle of this view's gizmo is under the mouse
		// this frame (a press there belongs to the gizmo, never to a pick). Call after the view's image was drawn.
		bool Update(EditorContext& context, const ViewportGizmoView& view);
		// A drag of this view's gizmo runs.
		bool IsDragging() const { return m_Drag.has_value(); }
		// Ends a drag (it stays as it is, one undo step). Uses no other ImGui function than ImGuizmo's state, so it also works
		// after the ImGui context is gone.
		void End(EditorContext& context);
		// Puts the dragged entities back where the drag started, with no undo step.
		void Cancel(EditorContext& context);
	private:
		std::optional<TransformDrag> m_Drag;
		uint32_t m_Slot = 1; // The slot of the last Update: End and Cancel speak to its ImGuizmo ID
	};

}
