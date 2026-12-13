#pragma once

#include "Editor/EditorCamera.h"

#include <imgui.h>

#include <cstdint>
#include <string>

namespace Strata
{

	struct ViewportSettings;

	// What a Scene view's own controls ask of the panel that it does itself (framing needs the view's size and the scene).
	struct SceneViewRequest
	{
		bool FrameSelection = false;
		bool FrameAll = false;
		bool ToggleLocalView = false; // The menu's Local View item (numpad /)
		bool RevealHidden = false;    // The menu's Reveal Hidden item (Alt+H)
		// The label or its menu has the mouse: a click there is no pick.
		bool LabelHovered = false;
	};

	// A Scene view's camera controls that are not drags: Blender's numpad keys and the view's name label with its menu.
	// Main thread, inside the panel's window.
	namespace SceneViewMenu
	{

		// What HandleKeys changed.
		struct KeyResult
		{
			bool Moved = false;  // A zoom or pan step moved the view's camera
			bool Turned = false; // An axis, projection, orbit step or opposite side key turned the turned camera
		};

		// The numpad's view keys (SceneViewActions), read as direct key presses: the caller checked that its view takes the
		// keys (hovered, or focused and active). Zoom and pan steps move `camera`, the view's. Axis views, Numpad 5, orbit
		// steps and the opposite side turn `turned`: the view's camera, or for a view whose rotation is locked the first shown
		// view that is not (Blender's quad view sends them there), or none. `autoPerspective`: an axis key turns a perspective
		// view orthographic.
		KeyResult HandleKeys(EditorCamera& camera, EditorCamera* turned, bool autoPerspective);

		// The view's name as Blender shows it in its corner: "Perspective", "Top · Orthographic", "Game camera" while it looks
		// through the scene's camera. A static string.
		const char* GetLabel(const EditorCamera& camera, bool sceneCamera);

		// The size of the name label DrawLabel draws for the camera (its box, in UI units), with the label's text into `text`
		// (assigned, as DrawLabel's): tools drawing along the image's top edge start beside it. `localView`: the view shows its
		// local view (numpad /), which the label names ("Perspective · Local", as Blender's); `hidden`: how many entities the
		// Scene views hide for editing, which the label counts ("· 12 hidden"), so the view itself says why things are missing.
		ImVec2 MeasureLabel(const EditorCamera& camera, bool sceneCamera, bool localView, uint32_t hidden, std::string& text);

		// The name label at `position` (the image's top left), a box with a chevron whose click opens the view menu: perspective
		// or orthographic, the six axis views, the rotation lock, the view's own overlays (grid, outline, gizmos, joints, stats), framing
		// and the game camera, each with its key, so a keyboard without a numpad reaches them. `active`: the view is the active
		// one of several, whose name shows in the accent (the toolbar's chips act on it). `text` holds the label's text across
		// frames (assigned, so it allocates only when it grows). Probes: Viewport.Label.<slot> and the menu's items under
		// Viewport.ViewMenu.<slot>. Returns what the panel does itself; `outBottom` receives the label's bottom edge, so
		// overlays go below it.
		SceneViewRequest DrawLabel(uint32_t slot, const ImVec2& position, EditorCamera& camera, ViewportSettings& settings, bool sceneCamera,
			bool localView, uint32_t hidden, bool autoPerspective, bool hasSelection, bool active, std::string& text, float& outBottom);

	}

}
