#pragma once

#include "Panels/ViewportTool.h"

#include <Strata/Renderer/ProxyVisibility.h>

#include <glm/glm.hpp>

#include <optional>

namespace Strata
{

	class EditorContext;
	class Scene;

	// The 3D cursor in a Scene view (Editor/SceneCursor): Shift and a right click that neither moved the mouse nor flew the
	// camera (viewport.placeCursor) put it on the surface under the mouse, else on the ground plane within the placement's
	// reach (500 m), else at the cursor's depth in the view, as Blender does (a right drag with Shift still flies, faster);
	// Shift+S (viewport.cursorMenu) opens its menu, showing the cursor: Cursor to Selected, to Active, to World Origin, and
	// Selection to Cursor (each, or keeping their offsets; one undo step). Its keys wait while the camera flies (Shift and S
	// fly backward faster then). Everything it changes goes through commands (viewport.setCursor, entity.moveTo) as the
	// person's. Draws the cursor as a ring in the X axis's and the text's colors around a crosshair, over a dark outline that
	// keeps it readable on light and dark surfaces, as large on screen at every distance. Main thread only.
	class ViewportCursorTool : public ViewportTool
	{
	public:
		// The ring's radius and the crosshair's reach, relative to the font's size.
		static constexpr float c_RingRadius = 1.0f;
		static constexpr float c_CrossReach = 1.6f;
		// The ring's stroke, relative to the font's size; its outline is this much wider.
		static constexpr float c_Thickness = 0.16f;
		static constexpr float c_OutlineWidth = 2.2f;
		// A click with nothing under it and no ground in reach puts the cursor this far along the ray (meters) when the cursor
		// is hidden or behind the camera.
		static constexpr float c_FallbackDistance = 10.0f;

		ViewportToolInput HandleInput(const ViewportToolContext& context) override;
		bool Draw(const ViewportToolContext& context) override;
		bool IsActive() const override { return false; }
		void Reset(EditorContext&) override
		{
			m_OpenMenu = false;
			m_PressView.reset();
		}

		// Where a click at a point of the view puts the cursor: the surface the ray hits (not one `visibility` leaves out: what
		// is hidden for editing, and outside the view's local view), else the ground plane (y = 0) within
		// EditorPlacement::c_GridFallbackDistance, else the point of the ray `fallbackDistance` away.
		static glm::vec3 FindCursorPoint(Scene& scene, const Ray& ray, float fallbackDistance,
			const ProxyVisibilityFilter& visibility = ProxyVisibilityFilter { ProxyVisibilityBits::EditorHidden, 0 });
		// Where the last Draw drew the cursor (nullopt: hidden or behind the camera).
		const std::optional<glm::vec2>& GetDrawnPosition() const { return m_Drawn; }
	private:
		void DrawMenu(const ViewportToolContext& context);
	private:
		bool m_OpenMenu = false;
		std::optional<glm::vec2> m_Drawn;
		// The view's camera when the right button went down over the view: a release counts as a click only if it did not fly.
		std::optional<glm::mat4> m_PressView;
	};

}
