#pragma once

namespace Strata
{

	class EditorKeymap;

	// The keymap actions of the Scene view's views: Blender's numpad axis views, projection, orbit, zoom and pan steps, and
	// the views' layout. Registered by RegisterSceneViewActions (a line of RegisterEditorKeymapActions) with the same chords in every
	// preset, as the stream that owns the views defines them.
	namespace KeymapActions
	{

		// Axis views (Numpad 1, 3, 7; with Ctrl the opposite side), as Blender's.
		constexpr const char* c_ViewFront = "viewport.viewFront";
		constexpr const char* c_ViewBack = "viewport.viewBack";
		constexpr const char* c_ViewRight = "viewport.viewRight";
		constexpr const char* c_ViewLeft = "viewport.viewLeft";
		constexpr const char* c_ViewTop = "viewport.viewTop";
		constexpr const char* c_ViewBottom = "viewport.viewBottom";
		// Perspective and orthographic (Numpad 5).
		constexpr const char* c_ToggleProjection = "viewport.toggleProjection";
		// Orbit steps of c_OrbitStepDegrees (Numpad 4, 6, 8, 2), as a drag of the scene to that side does.
		constexpr const char* c_OrbitStepLeft = "viewport.orbitStepLeft";
		constexpr const char* c_OrbitStepRight = "viewport.orbitStepRight";
		constexpr const char* c_OrbitStepUp = "viewport.orbitStepUp";
		constexpr const char* c_OrbitStepDown = "viewport.orbitStepDown";
		// The other side of the target (Numpad 9).
		constexpr const char* c_ViewOpposite = "viewport.viewOpposite";
		// Dolly one wheel step in and out (Numpad + and -).
		constexpr const char* c_ZoomStepIn = "viewport.zoomStepIn";
		constexpr const char* c_ZoomStepOut = "viewport.zoomStepOut";
		// Pan steps of c_PanStepFraction of the view's height (Ctrl+Numpad 4, 6, 8, 2): the view moves to that side.
		constexpr const char* c_PanStepLeft = "viewport.panStepLeft";
		constexpr const char* c_PanStepRight = "viewport.panStepRight";
		constexpr const char* c_PanStepUp = "viewport.panStepUp";
		constexpr const char* c_PanStepDown = "viewport.panStepDown";
		// The quad view on and off (Ctrl+Alt+Q), and the view under the mouse alone and back (Ctrl+Space), as Blender's.
		constexpr const char* c_ToggleQuadView = "viewport.toggleQuadView";
		constexpr const char* c_MaximizeView = "viewport.maximizeView";

		// Degrees an orbit step turns.
		constexpr float c_OrbitStepDegrees = 15.0f;
		// The share of the view's height a pan step moves it.
		constexpr float c_PanStepFraction = 0.1f;

	}

	// Registers the actions above in every preset, and the numpad's second chords of the Scene view's Frame Selection
	// (Numpad .) and Game Camera (Numpad 0). Runs after the Scene view's own actions are registered.
	void RegisterSceneViewActions(EditorKeymap& keymap);

}
