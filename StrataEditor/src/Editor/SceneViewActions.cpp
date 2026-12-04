#include "Editor/SceneViewActions.h"

#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"

#include <Strata/Core/Assert.h>

#include <initializer_list>
#include <utility>

namespace Strata
{

	namespace
	{

		// An action with the same chords in every preset. A registration that fails is a programming error in this file: the
		// keymap tests check that every action registers.
		void AddViewAction(EditorKeymap& keymap, const char* id, const char* name, std::initializer_list<KeyChord> chords)
		{
			[[maybe_unused]] const bool added = keymap.AddAction(id, name, KeymapScope::Viewport);
			ST_ASSERT(added, "The keymap action {} is registered twice", id);
			for (const KeyChord& chord : chords)
			{
				[[maybe_unused]] const bool bound = keymap.Bind(id, chord);
				ST_ASSERT(bound, "The keymap action {} binds {} twice", id, chord.ToString());
			}
		}

	}

	void RegisterSceneViewActions(EditorKeymap& keymap)
	{
		using namespace KeymapActions;
		constexpr KeyModifier c_Ctrl = KeyModifier::Ctrl;
		AddViewAction(keymap, c_ViewFront, "Front View", { KeyChord::FromKey(Key::KP1) });
		AddViewAction(keymap, c_ViewBack, "Back View", { KeyChord::FromKey(Key::KP1, c_Ctrl) });
		AddViewAction(keymap, c_ViewRight, "Right View", { KeyChord::FromKey(Key::KP3) });
		AddViewAction(keymap, c_ViewLeft, "Left View", { KeyChord::FromKey(Key::KP3, c_Ctrl) });
		AddViewAction(keymap, c_ViewTop, "Top View", { KeyChord::FromKey(Key::KP7) });
		AddViewAction(keymap, c_ViewBottom, "Bottom View", { KeyChord::FromKey(Key::KP7, c_Ctrl) });
		AddViewAction(keymap, c_ToggleProjection, "Perspective / Orthographic", { KeyChord::FromKey(Key::KP5) });
		AddViewAction(keymap, c_OrbitStepLeft, "Orbit Left", { KeyChord::FromKey(Key::KP4) });
		AddViewAction(keymap, c_OrbitStepRight, "Orbit Right", { KeyChord::FromKey(Key::KP6) });
		AddViewAction(keymap, c_OrbitStepUp, "Orbit Up", { KeyChord::FromKey(Key::KP8) });
		AddViewAction(keymap, c_OrbitStepDown, "Orbit Down", { KeyChord::FromKey(Key::KP2) });
		AddViewAction(keymap, c_ViewOpposite, "Opposite Side", { KeyChord::FromKey(Key::KP9) });
		AddViewAction(keymap, c_ZoomStepIn, "Zoom In", { KeyChord::FromKey(Key::KPAdd) });
		AddViewAction(keymap, c_ZoomStepOut, "Zoom Out", { KeyChord::FromKey(Key::KPSubtract) });
		AddViewAction(keymap, c_PanStepLeft, "Pan Left", { KeyChord::FromKey(Key::KP4, c_Ctrl) });
		AddViewAction(keymap, c_PanStepRight, "Pan Right", { KeyChord::FromKey(Key::KP6, c_Ctrl) });
		AddViewAction(keymap, c_PanStepUp, "Pan Up", { KeyChord::FromKey(Key::KP8, c_Ctrl) });
		AddViewAction(keymap, c_PanStepDown, "Pan Down", { KeyChord::FromKey(Key::KP2, c_Ctrl) });
		AddViewAction(keymap, c_ToggleQuadView, "Toggle Quad View", { KeyChord::FromKey(Key::Q, c_Ctrl | KeyModifier::Alt) });
		AddViewAction(keymap, c_MaximizeView, "Maximize View", { KeyChord::FromKey(Key::Space, c_Ctrl) });

		// The numpad's chords of the Scene view's own actions, in every preset, as Blender has them.
		for (const auto& [action, key] : { std::pair<const char*, KeyCode> { c_FrameSelection, Key::KPDecimal }, { c_GameCamera, Key::KP0 } })
		{
			[[maybe_unused]] const bool bound = keymap.Bind(action, KeyChord::FromKey(key));
			ST_ASSERT(bound, "The keymap action {} is not registered before the views' actions", action);
		}
	}

}
