#pragma once

#include "Editor/EditorCamera.h"
#include "Editor/EditorNavigation.h"
#include "Panels/ViewportTool.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <optional>

namespace Strata
{

	// The buttons under the navigation gizmo's ball, top to bottom.
	enum class NavigationButton : uint8_t
	{
		Zoom = 0,   // Drag up and down to zoom
		Pan,        // Drag to pan
		Projection, // Click: perspective and orthographic
		Camera,     // Click: look through the game's camera and back
		Count
	};

	// Where the navigation gizmo of a view is, in UI units: Blender's ball at the image's top right with the world's axes as
	// discs on it, and buttons below. A view whose rotation is locked (the quad view's axis views) shows only the Pan button,
	// where the ball would be. Sizes follow the font.
	struct NavigationGizmoLayout
	{
		glm::vec2 Center = glm::vec2(0.0f);
		float Radius = 0.0f;     // The ball's
		float DiscRadius = 0.0f; // An axis disc's
		bool Ball = false;       // The ball and its discs show (not in a locked view)
		// Each button's top left corner and size (Count: none shows); a locked view shows Pan only.
		std::array<std::optional<glm::vec2>, static_cast<size_t>(NavigationButton::Count)> Buttons;
		float ButtonSize = 0.0f;

		// Nothing when the image is too small to hold it beside what a person looks at.
		static std::optional<NavigationGizmoLayout> Compute(const ViewportImageArea& image, float fontSize, bool locked);

		// The axis disc of the world's axis (0, 1, 2) and side (+1, -1) on the ball, for the view's rotation: where it is and how
		// far toward the viewer (view space z: larger is nearer).
		struct Disc
		{
			uint32_t Axis = 0;
			float Sign = 1.0f;
			glm::vec2 Position = glm::vec2(0.0f);
			float Depth = 0.0f;
		};
		// The six discs, the farthest first (the order they are drawn in; hits go to the nearest).
		std::array<Disc, 6> GetDiscs(const glm::mat4& view) const;

		// What is under a point: a disc (its index into GetDiscs' result), else the ball, else a button.
		struct Hit
		{
			std::optional<size_t> Disc;
			bool Ball = false;
			std::optional<NavigationButton> Button;

			bool Any() const { return Disc || Ball || Button; }
		};
		Hit Find(const glm::vec2& point, const std::array<Disc, 6>& discs) const;
	};

	// The axis view a disc gives, as Blender's gizmo does: looking along the disc's axis toward the center, from the disc's
	// side (+Y: Top, +Z: Front, +X: Right; the hollow negative discs the opposite views).
	SceneViewAxis GetNavigationDiscView(uint32_t axis, float sign);

	// Blender's navigation gizmo in each Scene view (Preferences > Navigation > Navigation Gizmo, on by default): a click on an
	// axis disc turns the view to look along it, a drag of the ball orbits, and the buttons below zoom and pan while dragged,
	// switch perspective and orthographic, and look through the game's camera and back. It works on the view's own editor
	// camera only (nothing is added to the renderer), as the numpad's keys do, and leaves the game's camera when it turns the
	// view. Last of the view's tools, so it draws over the transform gizmo; its corner takes the mouse before the gizmo does,
	// unless a gizmo drag runs. Probes: "Viewport.NavGizmo.<slot>" (the ball, its text the hovered part), each disc as
	// "Viewport.NavGizmo.<slot>.<the view it gives: Top, Front...>" (its text its depth toward the viewer) and the buttons as
	// "Viewport.NavGizmo.<slot>.<Zoom|Pan|Projection|Camera>" (their text "on" or "off").
	class ViewportNavigationGizmo final : public ViewportTool
	{
	public:
		ViewportToolInput HandleInput(const ViewportToolContext& context) override;
		bool Draw(const ViewportToolContext& context) override;
		bool IsActive() const override { return m_Drag != DragKind::None; }
		void Reset(EditorContext& context) override;
	private:
		enum class DragKind : uint8_t
		{
			None = 0,
			Orbit,
			Zoom,
			Pan
		};

		// The preferences' options, read again when the preferences change.
		const EditorNavigation::Options& GetOptions(EditorContext& context);
		std::optional<NavigationGizmoLayout> MakeLayout(const ViewportToolContext& context);
	private:
		DragKind m_Drag = DragKind::None;
		glm::vec2 m_LastMouse = glm::vec2(0.0f);
		NavigationGizmoLayout::Hit m_Hovered;
		EditorNavigation::Options m_Options;
		uint64_t m_OptionsVersion = 0;
		bool m_OptionsRead = false;
	};

}
