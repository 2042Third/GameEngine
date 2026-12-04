#pragma once

#include "Panels/ViewportTool.h"

#include <glm/glm.hpp>

#include <optional>

namespace Strata
{

	class EditorContext;
	class Scene;

	// The 3D cursor in a Scene view (Editor/SceneCursor): Shift and a right click without moving the mouse (viewport.placeCursor)
	// put it on the surface under the mouse, else on the ground plane within the placement's reach (500 m), else as far as the camera's target (a right drag with
	// Shift still flies, faster); Shift+S (viewport.cursorMenu) opens its menu: Cursor to Selected, to Active, to World Origin,
	// and Selection to Cursor (each, or keeping their offsets; one undo step). Everything it changes goes through commands
	// (viewport.setCursor, entity.moveTo) as the person's. Draws the cursor as a ring in the X axis's and the text's colors
	// around a crosshair, as large on screen at every distance. Main thread only.
	class ViewportCursorTool : public ViewportTool
	{
	public:
		// The ring's radius and the crosshair's reach, relative to the font's size.
		static constexpr float c_RingRadius = 0.7f;
		static constexpr float c_CrossReach = 1.2f;

		ViewportToolInput HandleInput(const ViewportToolContext& context) override;
		bool Draw(const ViewportToolContext& context) override;
		bool IsActive() const override { return false; }
		void Reset(EditorContext&) override { m_OpenMenu = false; }

		// Where a click at a point of the view puts the cursor: the surface the ray hits, else the ground plane (y = 0) within
		// EditorPlacement::c_GridFallbackDistance, else
		// the point of the ray `fallbackDistance` away (as far as the camera's target).
		static glm::vec3 FindCursorPoint(Scene& scene, const Ray& ray, float fallbackDistance);
		// Where the last Draw drew the cursor (nullopt: hidden or behind the camera).
		const std::optional<glm::vec2>& GetDrawnPosition() const { return m_Drawn; }
	private:
		void DrawMenu(const ViewportToolContext& context);
	private:
		bool m_OpenMenu = false;
		std::optional<glm::vec2> m_Drawn;
	};

}
