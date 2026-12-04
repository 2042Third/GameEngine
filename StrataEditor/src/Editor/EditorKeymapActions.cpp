#include "Editor/EditorKeymapActions.h"

#include "Editor/EditorKeymap.h"

#include <Strata/Core/Assert.h>

#include <initializer_list>

namespace Strata
{

	namespace
	{

		using namespace KeymapActions;

		constexpr KeyModifier c_Ctrl = KeyModifier::Ctrl;
		constexpr KeyModifier c_Shift = KeyModifier::Shift;
		constexpr KeyModifier c_Alt = KeyModifier::Alt;
		constexpr KeyModifier c_CtrlShift = KeyModifier::Ctrl | KeyModifier::Shift;

		// An action with its chords in every preset. A registration that fails is a programming error in this file: the
		// keymap tests check that every action registers.
		void Add(EditorKeymap& keymap, const char* id, const char* name, KeymapScope scope, std::initializer_list<KeyChord> chords)
		{
			[[maybe_unused]] const bool added = keymap.AddAction(id, name, scope);
			ST_ASSERT(added, "The keymap action {} is registered twice", id);
			for (const KeyChord& chord : chords)
			{
				[[maybe_unused]] const bool bound = keymap.Bind(id, chord);
				ST_ASSERT(bound, "The keymap action {} binds {} twice", id, chord.ToString());
			}
		}

		// An action's chords in one preset, replacing its chords of every preset there; none leaves it unbound there.
		void BindPreset(EditorKeymap& keymap, const char* id, const char* preset, std::initializer_list<KeyChord> chords)
		{
			[[maybe_unused]] const bool unbound = keymap.Unbind(id, preset);
			ST_ASSERT(unbound, "The keymap action {} or the preset {} is unknown", id, preset);
			for (const KeyChord& chord : chords)
			{
				[[maybe_unused]] const bool bound = keymap.Bind(id, chord, preset);
				ST_ASSERT(bound, "The keymap action {} binds {} twice in {}", id, chord.ToString(), preset);
			}
		}

		void RegisterGlobalActions(EditorKeymap& keymap)
		{
			// Play is per preset: Blender's Ctrl+P parents, so its preset plays on F5.
			Add(keymap, c_Play, "Play / Stop", KeymapScope::Global, {});
			BindPreset(keymap, c_Play, EditorKeymap::c_StrataPreset, { KeyChord::FromKey(Key::P, c_Ctrl) });
			BindPreset(keymap, c_Play, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::F5) });
			Add(keymap, c_Undo, "Undo", KeymapScope::Global, { KeyChord::FromKey(Key::Z, c_Ctrl) });
			// Both presets take both chords; menus show each preset's own first.
			Add(keymap, c_Redo, "Redo", KeymapScope::Global, { KeyChord::FromKey(Key::Y, c_Ctrl), KeyChord::FromKey(Key::Z, c_CtrlShift) });
			BindPreset(keymap, c_Redo, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::Z, c_CtrlShift), KeyChord::FromKey(Key::Y, c_Ctrl) });
			Add(keymap, c_SaveScene, "Save Scene", KeymapScope::Global, { KeyChord::FromKey(Key::S, c_Ctrl) });
			Add(keymap, c_SaveSceneAs, "Save Scene As", KeymapScope::Global, { KeyChord::FromKey(Key::S, c_CtrlShift) });
			Add(keymap, c_OpenScene, "Open Scene", KeymapScope::Global, { KeyChord::FromKey(Key::O, c_Ctrl) });
			Add(keymap, c_BuildScripts, "Build Scripts", KeymapScope::Global, { KeyChord::FromKey(Key::B, c_Ctrl) });
		}

		void RegisterSelectionActions(EditorKeymap& keymap)
		{
			Add(keymap, c_Delete, "Delete", KeymapScope::Selection, { KeyChord::FromKey(Key::Delete) });
			Add(keymap, c_Duplicate, "Duplicate", KeymapScope::Selection, { KeyChord::FromKey(Key::D, c_Ctrl) });
			Add(keymap, c_Copy, "Copy", KeymapScope::Selection, { KeyChord::FromKey(Key::C, c_Ctrl) });
			Add(keymap, c_Cut, "Cut", KeymapScope::Selection, { KeyChord::FromKey(Key::X, c_Ctrl) });
			Add(keymap, c_Paste, "Paste", KeymapScope::Selection, { KeyChord::FromKey(Key::V, c_Ctrl) });
			Add(keymap, c_SelectAll, "Select All", KeymapScope::Selection, { KeyChord::FromKey(Key::A, c_Ctrl) });
			Add(keymap, c_DropToGround, "Drop to Ground", KeymapScope::Selection, { KeyChord::FromKey(Key::End) });
			Add(keymap, c_Rename, "Rename", KeymapScope::Selection, { KeyChord::FromKey(Key::F2) });
		}

		void RegisterViewportActions(EditorKeymap& keymap)
		{
			Add(keymap, c_GizmoNone, "Select (No Gizmo)", KeymapScope::Viewport, { KeyChord::FromKey(Key::Q) });
			Add(keymap, c_GizmoMove, "Move", KeymapScope::Viewport, { KeyChord::FromKey(Key::W) });
			Add(keymap, c_GizmoRotate, "Rotate", KeymapScope::Viewport, { KeyChord::FromKey(Key::E) });
			Add(keymap, c_GizmoScale, "Scale", KeymapScope::Viewport, { KeyChord::FromKey(Key::R) });
			Add(keymap, c_FrameSelection, "Frame Selection", KeymapScope::Viewport, { KeyChord::FromKey(Key::F) });
			Add(keymap, c_FrameAll, "Frame All", KeymapScope::Viewport, { KeyChord::FromKey(Key::Home) });
			Add(keymap, c_GameCamera, "Game Camera", KeymapScope::Viewport, { KeyChord::FromKey(Key::F8) });
			// The camera's drags start whatever else is held (Shift then flies faster from the start), unless a chord with more
			// modifiers takes the press: Alt+right drag zooms, as in Unity, whose navigation Strata's is.
			Add(keymap, c_Orbit, "Orbit", KeymapScope::Viewport, { KeyChord::FromMouseDrag(Mouse::ButtonLeft, c_Alt).WithAnyModifiers() });
			Add(keymap, c_Pan, "Pan", KeymapScope::Viewport, { KeyChord::FromMouseDrag(Mouse::ButtonMiddle).WithAnyModifiers() });
			Add(keymap, c_Fly, "Fly", KeymapScope::Viewport, { KeyChord::FromMouseDrag(Mouse::ButtonRight).WithAnyModifiers() });
			Add(keymap, c_ZoomDrag, "Zoom (Drag)", KeymapScope::Viewport, { KeyChord::FromMouseDrag(Mouse::ButtonRight, c_Alt).WithAnyModifiers() });
			Add(keymap, c_Dolly, "Dolly (Fly Speed While Flying)", KeymapScope::Viewport, { KeyChord::FromWheel().WithAnyModifiers() });
			// A click picks on its release (a drag never picks); Blender's Shift+click toggles, and it has no adding click.
			Add(keymap, c_Select, "Select", KeymapScope::Viewport, { KeyChord::FromMouseClick(Mouse::ButtonLeft) });
			Add(keymap, c_SelectExtend, "Add to the Selection", KeymapScope::Viewport, { KeyChord::FromMouseClick(Mouse::ButtonLeft, c_Shift) });
			BindPreset(keymap, c_SelectExtend, EditorKeymap::c_BlenderPreset, {});
			Add(keymap, c_SelectToggle, "Toggle in the Selection", KeymapScope::Viewport, { KeyChord::FromMouseClick(Mouse::ButtonLeft, c_Ctrl) });
			BindPreset(keymap, c_SelectToggle, EditorKeymap::c_BlenderPreset, { KeyChord::FromMouseClick(Mouse::ButtonLeft, c_Shift) });
			Add(keymap, c_SnapInvert, "Invert Snapping (Hold)", KeymapScope::Viewport, { KeyChord::FromModifiers(c_Ctrl) });
			// The Resize tool (Panels/ViewportResizeTool): T turns it on and off; Shift during its drag lands the face on a surface.
			Add(keymap, c_ResizeTool, "Resize from One Side", KeymapScope::Viewport, { KeyChord::FromKey(Key::T) });
			Add(keymap, c_SnapSurface, "Snap to Surfaces (Hold)", KeymapScope::Viewport, { KeyChord::FromModifiers(c_Shift) });
			// The 3D cursor (Panels/ViewportCursorTool), as in Blender: Shift and a right click put it on a surface (a right drag still
			// flies), Shift+S opens its menu.
			Add(keymap, c_PlaceCursor, "Place the 3D Cursor", KeymapScope::Viewport, { KeyChord::FromMouseClick(Mouse::ButtonRight, c_Shift) });
			Add(keymap, c_CursorMenu, "3D Cursor Menu", KeymapScope::Viewport, { KeyChord::FromKey(Key::S, c_Shift) });

			Add(keymap, c_FlyForward, "Fly Forward", KeymapScope::ViewportFly, { KeyChord::FromKey(Key::W) });
			Add(keymap, c_FlyBackward, "Fly Backward", KeymapScope::ViewportFly, { KeyChord::FromKey(Key::S) });
			Add(keymap, c_FlyLeft, "Fly Left", KeymapScope::ViewportFly, { KeyChord::FromKey(Key::A) });
			Add(keymap, c_FlyRight, "Fly Right", KeymapScope::ViewportFly, { KeyChord::FromKey(Key::D) });
			Add(keymap, c_FlyUp, "Fly Up", KeymapScope::ViewportFly, { KeyChord::FromKey(Key::E) });
			Add(keymap, c_FlyDown, "Fly Down", KeymapScope::ViewportFly, { KeyChord::FromKey(Key::Q) });
			Add(keymap, c_FlyFast, "Fly Faster (Hold)", KeymapScope::ViewportFly, { KeyChord::FromModifiers(c_Shift) });

			// A tool's operation (a gizmo drag) ends without a change, as in Blender.
			Add(keymap, c_CancelOperation, "Cancel the Operation", KeymapScope::ViewportOperation,
				{ KeyChord::FromKey(Key::Escape), KeyChord::FromMousePress(Mouse::ButtonRight) });
			// An operation that runs without a held button (a clicked resize handle) ends with what it did on Enter or a left press.
			Add(keymap, c_ConfirmOperation, "Confirm the Operation", KeymapScope::ViewportOperation,
				{ KeyChord::FromKey(Key::Enter).WithAnyModifiers(), KeyChord::FromKey(Key::KPEnter).WithAnyModifiers(),
					KeyChord::FromMousePress(Mouse::ButtonLeft).WithAnyModifiers() });
			// A size or distance typed during an operation loses its last character.
			Add(keymap, c_TransformErase, "Erase a Typed Character", KeymapScope::ViewportOperation, { KeyChord::FromKey(Key::Backspace).WithAnyModifiers() });
		}

		void RegisterGameViewActions(EditorKeymap& keymap)
		{
			// With any modifiers: a player holding a game key on Ctrl or Alt (crouch, walk) can still leave.
			Add(keymap, c_ReleaseGameInput, "Leave the Game View", KeymapScope::GameView, { KeyChord::FromKey(Key::F1, c_Shift).WithAnyModifiers() });
		}

		void RegisterTimelineActions(EditorKeymap& keymap)
		{
			Add(keymap, c_TimelinePlay, "Play / Pause", KeymapScope::Timeline, { KeyChord::FromKey(Key::Space) });
			Add(keymap, c_TimelinePreviousFrame, "Previous Frame", KeymapScope::Timeline, { KeyChord::FromKey(Key::Left) });
			Add(keymap, c_TimelineNextFrame, "Next Frame", KeymapScope::Timeline, { KeyChord::FromKey(Key::Right) });
			Add(keymap, c_TimelineDelete, "Delete", KeymapScope::Timeline, { KeyChord::FromKey(Key::Delete) });
		}

		void RegisterContentBrowserActions(EditorKeymap& keymap)
		{
			Add(keymap, c_BrowserParentFolder, "Parent Folder", KeymapScope::ContentBrowser, { KeyChord::FromKey(Key::Backspace) });
			Add(keymap, c_BrowserDelete, "Delete", KeymapScope::ContentBrowser, { KeyChord::FromKey(Key::Delete) });
			Add(keymap, c_BrowserRename, "Rename", KeymapScope::ContentBrowser, { KeyChord::FromKey(Key::F2) });
		}

		void RegisterGraphActions(EditorKeymap& keymap)
		{
			Add(keymap, c_GraphDelete, "Delete", KeymapScope::Graph, { KeyChord::FromKey(Key::Delete) });
			Add(keymap, c_GraphCopy, "Copy", KeymapScope::Graph, { KeyChord::FromKey(Key::C, c_Ctrl) });
			Add(keymap, c_GraphPaste, "Paste", KeymapScope::Graph, { KeyChord::FromKey(Key::V, c_Ctrl) });
			Add(keymap, c_GraphFrameAll, "Frame All", KeymapScope::Graph, { KeyChord::FromKey(Key::F) });
		}

		void RegisterPerformanceActions(EditorKeymap& keymap)
		{
			Add(keymap, c_PerformancePause, "Pause / Resume", KeymapScope::Performance, { KeyChord::FromKey(Key::Space) });
		}

	}

	void RegisterEditorKeymapActions(EditorKeymap& keymap)
	{
		RegisterGlobalActions(keymap);
		RegisterSelectionActions(keymap);
		RegisterViewportActions(keymap);
		RegisterGameViewActions(keymap);
		RegisterTimelineActions(keymap);
		RegisterContentBrowserActions(keymap);
		RegisterGraphActions(keymap);
		RegisterPerformanceActions(keymap);
	}

}
