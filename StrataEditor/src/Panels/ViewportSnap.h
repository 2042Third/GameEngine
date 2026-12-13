#pragma once

#include "Editor/TransformSnap.h"
#include "Editor/ViewportToolSettings.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>

namespace Strata
{

	class EditorContext;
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
		// The same for a point of view `slot`'s image (its units, from the image's top left) seen through `view`, at a text
		// height of `fontSize`: what MakeRequest builds from the view and the mouse (no ImGui call).
		std::optional<SnapRequest> MakeRequest(const EditorContext& editor, const ViewportToolSettings& settings, uint32_t slot, const SceneQueryView& view,
			const glm::vec2& point, float fontSize);

		// A ring on the target in the accent (an edge's target also its edge, a surface's a short stem along its normal) and a
		// thin line to it from `source`, where the selection's point that lands there was; probes "Viewport.SnapMarker" (its
		// text the target's read-out name), "Viewport.SnapMarker.Edge" (the edge's line: from its start to its end) and
		// "Viewport.SnapMarker.Source" (the line's start, a point).
		void DrawMarker(const ViewportToolContext& context, const SnapHit& hit, const std::optional<glm::vec3>& source = std::nullopt);

	}

}
