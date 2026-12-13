#pragma once

#include "Editor/TransformSnap.h"
#include "Editor/ViewportToolSettings.h"

#include <glm/glm.hpp>

#include <optional>

namespace Strata
{

	struct ViewportToolContext;

	// What the Scene view's tools share of element snapping (Editor/TransformSnap): the request at the mouse, and the marker
	// that shows what a move snaps onto. Main thread, inside an ImGui frame.
	namespace ViewportSnap
	{

		// The marker's ring, in text heights across, and its lines' thickness.
		constexpr float c_MarkerRadiusInFontSizes = 0.4f;
		constexpr float c_MarkerThicknessInFontSizes = 0.12f;

		// The request for the settings' element targets at the mouse in the view (its visibility, the shown 3D cursor, X-ray
		// while the view selects through, a radius of TransformSnap::c_RadiusInFontSizes); nullopt when the settings snap to no
		// element or the mouse is not over the window.
		std::optional<SnapRequest> MakeRequest(const ViewportToolContext& context, const ViewportToolSettings& settings);

		// A ring on the target in the accent (an edge's target also its edge, a surface's a short stem along its normal) and a
		// thin line to it from `source`, where the selection's point that lands there was; probe "Viewport.SnapMarker" (its
		// text the target's read-out name).
		void DrawMarker(const ViewportToolContext& context, const SnapHit& hit, const std::optional<glm::vec3>& source = std::nullopt);

	}

}
