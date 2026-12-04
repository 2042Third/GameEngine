#pragma once

#include "Editor/EditorCamera.h"

#include <imgui.h>

#include <cstdint>

namespace Strata
{

	struct ViewportSettings;

	// What a Scene view's own controls ask of the panel that it does itself (framing needs the view's size and the scene).
	struct SceneViewRequest
	{
		bool FrameSelection = false;
		bool FrameAll = false;
		// The label or its menu has the mouse: a click there is no pick.
		bool LabelHovered = false;
	};

	// A Scene view's camera controls that are not drags: Blender's numpad keys and the view's name label with its menu.
	// Main thread, inside the panel's window.
	namespace SceneViewMenu
	{

		// The numpad's view keys (SceneViewActions: axis views, Numpad 5, orbit steps, the opposite side) on the view's camera,
		// read as direct key presses: the caller checked that its view takes the keys (hovered, or focused and active).
		// `autoPerspective`: an axis key turns a perspective view orthographic. True when one changed the camera.
		bool HandleKeys(EditorCamera& camera, bool autoPerspective);

		// The view's name as Blender shows it in its corner: "Perspective", "Top · Orthographic", "Game camera" while it looks
		// through the scene's camera. A static string.
		const char* GetLabel(const EditorCamera& camera, bool sceneCamera);

		// The name label at `position` (the image's top left), a text box whose click opens the view menu: perspective or
		// orthographic, the six axis views, the rotation lock, framing and the game camera, each with its key, so a keyboard
		// without a numpad reaches them. Probes: Viewport.Label.<slot> and the menu's items under Viewport.ViewMenu.<slot>. Returns
		// what the panel does itself; `outBottom` receives the label's bottom edge, so overlays go below it.
		SceneViewRequest DrawLabel(uint32_t slot, const ImVec2& position, EditorCamera& camera, ViewportSettings& settings, bool sceneCamera,
			bool autoPerspective, bool hasSelection, float& outBottom);

	}

}
