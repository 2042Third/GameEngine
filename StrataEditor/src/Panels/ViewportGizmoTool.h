#pragma once

#include "Editor/TransformEdit.h"
#include "Editor/ViewportToolSettings.h"
#include "Panels/ViewportTool.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <string>

namespace Strata
{

	class EditorContext;

	// The transform gizmo (Strata's copy of ImGuizmo) at the selection's pivot (ViewportToolSettings::Pivot, cached while the
	// selection and its transforms stay) with the primary entity's axes, the first tool of a view: it draws the handles of the
	// toolbar's operation, and a drag of one moves, turns or scales the selection through a TransformDrag (one
	// undo step); Esc or a right click during a drag cancels it (claiming the press and the key). Each view's gizmo has an
	// ImGuizmo ID of its own (ImGuizmo::PushID with the view's slot), so a drag belongs to the view it started in. ImGuizmo
	// hit-tests handles against the whole window and clips only their drawing to the view's rectangle: the gizmo takes the
	// mouse only while ViewportToolContext::GizmoEnabled says so. Main thread only.
	class ViewportGizmoTool : public ViewportTool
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
		// The axes a translation handle of ImGuizmo moves along (`handleType` an ImGuizmo::MOVETYPE), as the bits
		// TransformDrag::SetSnapTarget takes: one for an arrow, two for a plane handle, all three for the center; nullopt for a
		// type that is no translation handle (none, a ring, a scale handle).
		static std::optional<uint32_t> GetMoveAxes(int handleType);

		// Esc or a right click during a drag cancels it: the dragged entities go back where the drag started, with no undo step.
		ViewportToolInput HandleInput(const ViewportToolContext& context) override;
		// Draws the gizmo in the view's image and applies its drag. True when a handle of this view's gizmo is under the mouse
		// this frame.
		bool Draw(const ViewportToolContext& context) override;
		// A drag of this view's gizmo runs.
		bool IsActive() const override { return m_Drag.has_value(); }
		// Ends a drag (it stays as it is, one undo step).
		void Reset(EditorContext& context) override { End(context); }
	private:
		void End(EditorContext& context);
		void Cancel(EditorContext& context);
	private:
		std::optional<TransformDrag> m_Drag;
		glm::mat4 m_GizmoMatrix = glm::mat4(1.0f); // The gizmo's matrix during a drag, as ImGuizmo changed it
		PivotCache m_Pivot;
		// The snap label of a snapped drag ("Snap: 0.5 m") and what it was built from.
		std::string m_SnapText;
		GizmoOperation m_SnapTextOperation = GizmoOperation::None;
		float m_SnapTextStep = 0.0f;
		SnapTargets m_SnapTextTargets;
		std::optional<SnapTarget> m_SnapTextHit;
		// The element the drag snaps onto (element snapping: ViewportToolSettings::SnapTo), found when the gizmo moves.
		std::optional<SnapHit> m_SnapHit;
		// The axes of the translation handle being dragged (GetMoveAxes), kept from its first frame to the release.
		uint32_t m_DragAxes = TransformDrag::c_AllSnapAxes;
		uint32_t m_Slot = 1; // The slot of the last Draw: End and Cancel speak to its ImGuizmo ID
	};

}
