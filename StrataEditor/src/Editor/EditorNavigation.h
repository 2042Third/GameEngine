#pragma once

#include <Strata/Core/SettingsRegistry.h>

namespace Strata
{

	class EditorPreferences;

	// How the Scene view's camera answers the mouse and the axis keys: the Editor.Navigation preference section, a simple
	// section drawn by the generic Preferences page, with Blender's options and defaults. ViewportPanel reads it whenever
	// the preferences change; commands (camera.set) do not follow it, so that they do the same for every person.
	namespace EditorNavigation
	{

		inline constexpr const char* c_SettingsSection = "Editor.Navigation";
		inline constexpr const char* c_ZoomToMousePositionField = "ZoomToMousePosition";
		inline constexpr const char* c_OrbitAroundSelectionField = "OrbitAroundSelection";
		inline constexpr const char* c_AutoPerspectiveField = "AutoPerspective";
		inline constexpr const char* c_HoverHighlightField = "HoverHighlight";
		inline constexpr const char* c_NavigationGizmoField = "NavigationGizmo";
		inline constexpr const char* c_EmulateNumpadField = "EmulateNumpad";

		struct Options
		{
			bool ZoomToMousePosition = false;  // The wheel dollies toward the point under the cursor, not the view's center
			bool OrbitAroundSelection = false; // Orbit drags turn around the selection's center, not the view's target
			bool AutoPerspective = true;       // The axis keys and menu turn a perspective view orthographic, orbiting turns it back
			// A faint tint on what a click in the Scene view would pick (Unity's): off unless chosen, as Blender has none and a tint
			// that washes over a floor whenever the mouse rests on it changes the image being judged.
			bool HoverHighlight = false;
			// Blender's navigation gizmo at each view's top right (Panels/ViewportNavigationGizmo): on, as in Blender.
			bool NavigationGizmo = true;
			// The top row's digits act as the numpad's over the Scene view (Blender's Emulate Numpad, for laptops): off, as in
			// Blender, where those keys are free otherwise.
			bool EmulateNumpad = false;

			bool operator==(const Options& other) const = default;
		};

		// The section (a user section, registered by EditorPreferences::RegisterSections).
		SettingsSection MakeSettingsSection();
		// The options the preferences choose; the defaults while the section is not set or its stored value is refused.
		Options GetOptions(const EditorPreferences& preferences);

	}

}
