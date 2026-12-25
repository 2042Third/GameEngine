#include "Editor/EditorKeymapActions.h"

#include "Editor/EditorKeymap.h"
#include "Editor/SceneViewActions.h"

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
			// Bakes the scene's navigation surface (navigation.bake); unbound in both presets: neither Strata nor Blender has a key
			// for it, and a bake is a deliberate step.
			Add(keymap, c_BakeNavigation, "Bake Navigation", KeymapScope::Global, {});
			Add(keymap, c_BuildScripts, "Build Scripts", KeymapScope::Global, { KeyChord::FromKey(Key::B, c_Ctrl) });
			// Blender's F3 menu search in both presets; Strata's shows Ctrl+Shift+P first, as code editors' command palettes have it.
			Add(keymap, c_SearchActions, "Search Actions", KeymapScope::Global, { KeyChord::FromKey(Key::F3) });
			BindPreset(keymap, c_SearchActions, EditorKeymap::c_StrataPreset, { KeyChord::FromKey(Key::P, c_CtrlShift), KeyChord::FromKey(Key::F3) });
			Add(keymap, c_OpenManual, "Open the Manual", KeymapScope::Global, { KeyChord::FromKey(Key::F1) });
		}

		void RegisterSelectionActions(EditorKeymap& keymap)
		{
			// Blender deletes on X as well, and selects all on A; its Ctrl+A applies transforms, which Strata has not.
			Add(keymap, c_Delete, "Delete", KeymapScope::Selection, { KeyChord::FromKey(Key::Delete) });
			BindPreset(keymap, c_Delete, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::Delete), KeyChord::FromKey(Key::X) });
			// Blender duplicates with Shift+D and grabs the copy at once (the Scene view's modal transform: viewport.duplicateMove,
			// over the view only); Ctrl+D, which Blender leaves free, still duplicates where the mouse is not over the view (the
			// Hierarchy).
			Add(keymap, c_Duplicate, "Duplicate", KeymapScope::Selection, { KeyChord::FromKey(Key::D, c_Ctrl) });
			Add(keymap, c_Copy, "Copy", KeymapScope::Selection, { KeyChord::FromKey(Key::C, c_Ctrl) });
			Add(keymap, c_Cut, "Cut", KeymapScope::Selection, { KeyChord::FromKey(Key::X, c_Ctrl) });
			Add(keymap, c_Paste, "Paste", KeymapScope::Selection, { KeyChord::FromKey(Key::V, c_Ctrl) });
			Add(keymap, c_SelectAll, "Select All", KeymapScope::Selection, { KeyChord::FromKey(Key::A, c_Ctrl) });
			BindPreset(keymap, c_SelectAll, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::A) });
			Add(keymap, c_DropToGround, "Drop to Ground", KeymapScope::Selection, { KeyChord::FromKey(Key::End) });
			Add(keymap, c_Rename, "Rename", KeymapScope::Selection, { KeyChord::FromKey(Key::F2) });
			// Blender's own: Alt+A deselects, Ctrl+P parents to the active object, Alt+P clears the parent. Strata's Esc
			// deselects (as Unity's does not, but as the Scene view's tools cancel), and parenting has no key there (Ctrl+P plays).
			Add(keymap, c_DeselectAll, "Deselect All", KeymapScope::Selection, {});
			BindPreset(keymap, c_DeselectAll, EditorKeymap::c_StrataPreset, { KeyChord::FromKey(Key::Escape) });
			BindPreset(keymap, c_DeselectAll, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::A, c_Alt) });
			Add(keymap, c_ParentToActive, "Parent to Active", KeymapScope::Selection, {});
			BindPreset(keymap, c_ParentToActive, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::P, c_Ctrl) });
			Add(keymap, c_ClearParent, "Clear Parent", KeymapScope::Selection, {});
			BindPreset(keymap, c_ClearParent, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::P, c_Alt) });
			// Hiding for editing, Blender's keys in both presets (Unity's H also toggles scene visibility): H hides the selection,
			// Shift+H everything else, Alt+H shows everything again. Blender's Shift+L selects the linked (here: the selection's
			// prefabs' instances); Strata's preset has it in the row menu only.
			Add(keymap, c_Hide, "Hide", KeymapScope::Selection, { KeyChord::FromKey(Key::H) });
			Add(keymap, c_HideUnselected, "Hide Unselected", KeymapScope::Selection, { KeyChord::FromKey(Key::H, c_Shift) });
			Add(keymap, c_Reveal, "Reveal Hidden", KeymapScope::Selection, { KeyChord::FromKey(Key::H, c_Alt) });
			Add(keymap, c_SelectLinked, "Select Linked", KeymapScope::Selection, {});
			BindPreset(keymap, c_SelectLinked, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::L, c_Shift) });
		}

		void RegisterViewportActions(EditorKeymap& keymap)
		{
			// Blender has no keys for the gizmos: G, R and S transform at once (the modal transform), and its tool menu
			// (Shift+Space) picks the gizmo.
			Add(keymap, c_GizmoNone, "Select (No Gizmo)", KeymapScope::Viewport, { KeyChord::FromKey(Key::Q) });
			BindPreset(keymap, c_GizmoNone, EditorKeymap::c_BlenderPreset, {});
			Add(keymap, c_GizmoMove, "Move", KeymapScope::Viewport, { KeyChord::FromKey(Key::W) });
			BindPreset(keymap, c_GizmoMove, EditorKeymap::c_BlenderPreset, {});
			Add(keymap, c_GizmoRotate, "Rotate", KeymapScope::Viewport, { KeyChord::FromKey(Key::E) });
			BindPreset(keymap, c_GizmoRotate, EditorKeymap::c_BlenderPreset, {});
			Add(keymap, c_GizmoScale, "Scale", KeymapScope::Viewport, { KeyChord::FromKey(Key::R) });
			BindPreset(keymap, c_GizmoScale, EditorKeymap::c_BlenderPreset, {});
			Add(keymap, c_FrameSelection, "Frame Selection", KeymapScope::Viewport, { KeyChord::FromKey(Key::F) });
			Add(keymap, c_FrameAll, "Frame All", KeymapScope::Viewport, { KeyChord::FromKey(Key::Home) });
			Add(keymap, c_GameCamera, "Game Camera", KeymapScope::Viewport, { KeyChord::FromKey(Key::F8) });
			// Opens the path-traced view, then flips between it and the normal picture (SceneView::FlipPathTraced).
			Add(keymap, c_FlipPathTraced, "Path Traced / Normal Picture", KeymapScope::Viewport, { KeyChord::FromKey(Key::F9) });
			// The camera's drags start whatever else is held (Shift then flies faster from the start), unless a chord with more
			// modifiers takes the press: Alt+right drag zooms, as in Unity, whose navigation Strata's is.
			Add(keymap, c_Orbit, "Orbit", KeymapScope::Viewport, { KeyChord::FromMouseDrag(Mouse::ButtonLeft, c_Alt).WithAnyModifiers() });
			Add(keymap, c_Pan, "Pan", KeymapScope::Viewport, { KeyChord::FromMouseDrag(Mouse::ButtonMiddle).WithAnyModifiers() });
			Add(keymap, c_Fly, "Fly", KeymapScope::Viewport, { KeyChord::FromMouseDrag(Mouse::ButtonRight).WithAnyModifiers() });
			Add(keymap, c_ZoomDrag, "Zoom (Drag)", KeymapScope::Viewport, { KeyChord::FromMouseDrag(Mouse::ButtonRight, c_Alt).WithAnyModifiers() });
			// Blender's: the middle button orbits, with Shift it pans and with Ctrl it zooms (exactly those, so Ctrl+Shift+middle
			// orbits rather than tie), and Alt+left orbits as its "Emulate 3 Button Mouse" lets a laptop's touchpad do. The right
			// drag flies in both (Blender's walk mode has no drag; its right click is a menu, which a click stays).
			BindPreset(keymap, c_Orbit, EditorKeymap::c_BlenderPreset,
				{ KeyChord::FromMouseDrag(Mouse::ButtonMiddle).WithAnyModifiers(), KeyChord::FromMouseDrag(Mouse::ButtonLeft, c_Alt).WithAnyModifiers() });
			BindPreset(keymap, c_Pan, EditorKeymap::c_BlenderPreset, { KeyChord::FromMouseDrag(Mouse::ButtonMiddle, c_Shift) });
			BindPreset(keymap, c_ZoomDrag, EditorKeymap::c_BlenderPreset, { KeyChord::FromMouseDrag(Mouse::ButtonMiddle, c_Ctrl) });
			Add(keymap, c_Dolly, "Dolly (Fly Speed While Flying)", KeymapScope::Viewport, { KeyChord::FromWheel().WithAnyModifiers() });
			// A click picks on its release (a drag never picks); Blender's Shift+click toggles, and it has no adding click.
			Add(keymap, c_Select, "Select", KeymapScope::Viewport, { KeyChord::FromMouseClick(Mouse::ButtonLeft) });
			Add(keymap, c_SelectExtend, "Add to the Selection", KeymapScope::Viewport, { KeyChord::FromMouseClick(Mouse::ButtonLeft, c_Shift) });
			BindPreset(keymap, c_SelectExtend, EditorKeymap::c_BlenderPreset, {});
			Add(keymap, c_SelectToggle, "Toggle in the Selection", KeymapScope::Viewport, { KeyChord::FromMouseClick(Mouse::ButtonLeft, c_Ctrl) });
			BindPreset(keymap, c_SelectToggle, EditorKeymap::c_BlenderPreset, { KeyChord::FromMouseClick(Mouse::ButtonLeft, c_Shift) });
			Add(keymap, c_SnapInvert, "Invert Snapping (Hold)", KeymapScope::Viewport, { KeyChord::FromModifiers(c_Ctrl) });
			// Blender's snapping toggle and tool menu; Strata's toolbar has both (the magnet, and the gizmo buttons with their keys).
			Add(keymap, c_ToggleSnap, "Toggle Snapping", KeymapScope::Viewport, {});
			BindPreset(keymap, c_ToggleSnap, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::Tab, c_Shift) });
			Add(keymap, c_ToolMenu, "Tool Menu", KeymapScope::Viewport, {});
			BindPreset(keymap, c_ToolMenu, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::Space, c_Shift) });
			// Blender's Tab enters and leaves the edit mode of the active object, over the 3D view: here prefab edit mode of the
			// selection's prefab. Over the view only, since ImGui's Tab moves between the fields of other panels. Strata's
			// preset leaves it to the menus and the Hierarchy's breadcrumb (Unity opens prefabs by double click).
			Add(keymap, c_TogglePrefabEdit, "Edit Prefab / Back", KeymapScope::Viewport, {});
			BindPreset(keymap, c_TogglePrefabEdit, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::Tab) });
			// Blender's pivot menu (the period key); Strata's toolbar has the pivot's dropdown.
			Add(keymap, c_PivotMenu, "Pivot Menu", KeymapScope::Viewport, {});
			BindPreset(keymap, c_PivotMenu, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::Period) });
			// Blender's modal transform: G, R and S move, turn and scale from where the mouse is (Strata's W, E and R pick the
			// gizmo instead), Shift+D duplicates and moves the copy, Alt+G, Alt+R and Alt+S clear the position, rotation and scale.
			Add(keymap, c_ModalMove, "Move (Modal)", KeymapScope::Viewport, {});
			BindPreset(keymap, c_ModalMove, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::G) });
			Add(keymap, c_ModalRotate, "Rotate (Modal)", KeymapScope::Viewport, {});
			BindPreset(keymap, c_ModalRotate, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::R) });
			Add(keymap, c_ModalScale, "Scale (Modal)", KeymapScope::Viewport, {});
			BindPreset(keymap, c_ModalScale, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::S) });
			Add(keymap, c_DuplicateMove, "Duplicate and Move", KeymapScope::Viewport, {});
			BindPreset(keymap, c_DuplicateMove, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::D, c_Shift) });
			// Blender's Repeat Last: the last duplicate and move again (Shift+D, G X 2, Enter, then Shift+R lays out a row).
			Add(keymap, c_RepeatLast, "Repeat Last (Duplicate and Move)", KeymapScope::Viewport, {});
			BindPreset(keymap, c_RepeatLast, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::R, c_Shift) });
			Add(keymap, c_ClearTranslation, "Clear Position", KeymapScope::Viewport, {});
			BindPreset(keymap, c_ClearTranslation, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::G, c_Alt) });
			Add(keymap, c_ClearRotation, "Clear Rotation", KeymapScope::Viewport, {});
			BindPreset(keymap, c_ClearRotation, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::R, c_Alt) });
			Add(keymap, c_ClearScale, "Clear Scale", KeymapScope::Viewport, {});
			BindPreset(keymap, c_ClearScale, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::S, c_Alt) });
			// The Resize tool (Panels/ViewportResizeTool): T turns it on and off; Shift during its drag lands the face on a surface.
			Add(keymap, c_ResizeTool, "Resize from One Side", KeymapScope::Viewport, { KeyChord::FromKey(Key::T) });
			// The Measure tool (Panels/ViewportMeasureTool): no key in either preset, as Blender has none; the toolbar and the tool
			// menu pick it.
			Add(keymap, c_MeasureTool, "Measure", KeymapScope::Viewport, {});
			Add(keymap, c_SnapSurface, "Snap to Surfaces (Hold)", KeymapScope::Viewport, { KeyChord::FromModifiers(c_Shift) });
			// The 3D cursor (Panels/ViewportCursorTool), as in Blender: Shift and a right click put it on a surface (a right drag still
			// flies), Shift+S opens its menu.
			Add(keymap, c_PlaceCursor, "Place the 3D Cursor", KeymapScope::Viewport, { KeyChord::FromMouseClick(Mouse::ButtonRight, c_Shift) });
			Add(keymap, c_CursorMenu, "3D Cursor Menu", KeymapScope::Viewport, { KeyChord::FromKey(Key::S, c_Shift) });
			// A right click that did not move opens the menu of what is selected (a right drag flies); Shift+A the Create
			// menu at the mouse, as in Blender.
			Add(keymap, c_ContextMenu, "Context Menu", KeymapScope::Viewport, { KeyChord::FromMouseClick(Mouse::ButtonRight) });
			Add(keymap, c_AddMenu, "Add (Create Menu)", KeymapScope::Viewport, { KeyChord::FromKey(Key::A, c_Shift) });
			// Numpad / shows the selection alone in the view under the mouse, and everything again (Blender's local view).
			Add(keymap, c_LocalView, "Local View", KeymapScope::Viewport, { KeyChord::FromKey(Key::KPDivide) });
			// A left drag from empty space draws a rectangle that selects what shows in it (Shift adds, Ctrl removes), in both
			// presets; Blender's B starts one without a drag from empty space. Select Through takes what hides behind too (Blender's
			// X-ray select, Alt+Z; Strata's view menu has it). Blender's Alt+click lists what is under the mouse (Alt+left drag still
			// orbits: the drag threshold tells them apart) and Shift+G selects the similar.
			Add(keymap, c_BoxSelect, "Box Select", KeymapScope::Viewport, { KeyChord::FromMouseDrag(Mouse::ButtonLeft) });
			Add(keymap, c_BoxSelectExtend, "Box Select (Add)", KeymapScope::Viewport, { KeyChord::FromMouseDrag(Mouse::ButtonLeft, c_Shift) });
			Add(keymap, c_BoxSelectSubtract, "Box Select (Remove)", KeymapScope::Viewport, { KeyChord::FromMouseDrag(Mouse::ButtonLeft, c_Ctrl) });
			Add(keymap, c_BoxSelectKey, "Box Select (Key)", KeymapScope::Viewport, {});
			BindPreset(keymap, c_BoxSelectKey, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::B) });
			Add(keymap, c_SelectThrough, "Toggle Select Through", KeymapScope::Viewport, {});
			BindPreset(keymap, c_SelectThrough, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::Z, c_Alt) });
			Add(keymap, c_SelectMenu, "Select Menu (What Is Under the Mouse)", KeymapScope::Viewport, {});
			BindPreset(keymap, c_SelectMenu, EditorKeymap::c_BlenderPreset, { KeyChord::FromMouseClick(Mouse::ButtonLeft, c_Alt) });
			Add(keymap, c_SelectSimilar, "Select Similar", KeymapScope::Viewport, {});
			BindPreset(keymap, c_SelectSimilar, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::G, c_Shift) });
			// Physics joints between the selected bodies at the mouse (Panels/JointConnectMenu); unbound, as Blender has no key for
			// its Connect either.
			Add(keymap, c_ConnectMenu, "Connect (Joints Menu)", KeymapScope::Viewport, {});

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
			// A modal transform, or an operation that runs without a held button (a clicked resize handle), ends with what it did on
			// Enter or a left press. Its keys hold with any modifiers (Ctrl snaps meanwhile), but Shift+X, Shift+Y and Shift+Z, more
			// specific, take the planes.
			Add(keymap, c_ConfirmOperation, "Confirm the Operation", KeymapScope::ViewportOperation,
				{ KeyChord::FromKey(Key::Enter).WithAnyModifiers(), KeyChord::FromKey(Key::KPEnter).WithAnyModifiers(),
					KeyChord::FromMousePress(Mouse::ButtonLeft).WithAnyModifiers() });
			Add(keymap, c_TransformAxisX, "Constrain to X", KeymapScope::ViewportOperation, { KeyChord::FromKey(Key::X).WithAnyModifiers() });
			Add(keymap, c_TransformAxisY, "Constrain to Y", KeymapScope::ViewportOperation, { KeyChord::FromKey(Key::Y).WithAnyModifiers() });
			Add(keymap, c_TransformAxisZ, "Constrain to Z", KeymapScope::ViewportOperation, { KeyChord::FromKey(Key::Z).WithAnyModifiers() });
			Add(keymap, c_TransformPlaneX, "Constrain to the YZ Plane", KeymapScope::ViewportOperation, { KeyChord::FromKey(Key::X, c_Shift) });
			Add(keymap, c_TransformPlaneY, "Constrain to the XZ Plane", KeymapScope::ViewportOperation, { KeyChord::FromKey(Key::Y, c_Shift) });
			Add(keymap, c_TransformPlaneZ, "Constrain to the XY Plane", KeymapScope::ViewportOperation, { KeyChord::FromKey(Key::Z, c_Shift) });
			Add(keymap, c_TransformErase, "Erase a Typed Character", KeymapScope::ViewportOperation, { KeyChord::FromKey(Key::Backspace).WithAnyModifiers() });
			Add(keymap, c_TransformPrecise, "Precise Movement (Hold)", KeymapScope::ViewportOperation, { KeyChord::FromModifiers(c_Shift) });
			// Blender's R R: R again during a modal rotation turns it into the trackball and back. Strata's keys have no modal
			// rotation, so nothing to bind there.
			Add(keymap, c_TransformTrackball, "Trackball (During a Rotation)", KeymapScope::ViewportOperation, {});
			BindPreset(keymap, c_TransformTrackball, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::R) });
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
			Add(keymap, c_GraphAddNode, "Add Node", KeymapScope::Graph, { KeyChord::FromKey(Key::A, c_Shift) });
			// Blender's Tab enters and leaves a node group; Strata's preset enters with a double click.
			Add(keymap, c_GraphUpLevel, "Up a Level", KeymapScope::Graph, { KeyChord::FromKey(Key::Up, c_Alt) });
			Add(keymap, c_GraphEnterOrLeave, "Enter or Leave", KeymapScope::Graph, {});
			BindPreset(keymap, c_GraphEnterOrLeave, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::Tab) });
		}

		void RegisterCurveActions(EditorKeymap& keymap)
		{
			// Blender's Graph Editor: X or Delete deletes, Home frames (F here, as the other canvases), the middle button pans,
			// the wheel zooms (Ctrl+wheel only time, Alt+wheel only values, as Esoterica's curve editor).
			Add(keymap, c_CurveDelete, "Delete Point or Stop", KeymapScope::Curve, { KeyChord::FromKey(Key::Delete) });
			BindPreset(keymap, c_CurveDelete, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::X), KeyChord::FromKey(Key::Delete) });
			Add(keymap, c_CurveFrameAll, "Frame All", KeymapScope::Curve, { KeyChord::FromKey(Key::F) });
			BindPreset(keymap, c_CurveFrameAll, EditorKeymap::c_BlenderPreset, { KeyChord::FromKey(Key::Home), KeyChord::FromKey(Key::F) });
			Add(keymap, c_CurveAddPoint, "Add Point or Stop", KeymapScope::Curve, { KeyChord::FromMouseClick(Mouse::ButtonLeft, c_Ctrl) });
			Add(keymap, c_CurvePan, "Pan", KeymapScope::Curve, { KeyChord::FromMouseDrag(Mouse::ButtonMiddle).WithAnyModifiers() });
			Add(keymap, c_CurveZoom, "Zoom", KeymapScope::Curve, { KeyChord::FromWheel() });
			Add(keymap, c_CurveZoomHorizontal, "Zoom Time", KeymapScope::Curve, { KeyChord::FromWheel(c_Ctrl) });
			Add(keymap, c_CurveZoomVertical, "Zoom Values", KeymapScope::Curve, { KeyChord::FromWheel(c_Alt) });
		}

		void RegisterPerformanceActions(EditorKeymap& keymap)
		{
			Add(keymap, c_PerformancePause, "Pause / Resume", KeymapScope::Performance, { KeyChord::FromKey(Key::Space) });
		}

		void RegisterInspectorActions(EditorKeymap& keymap)
		{
			// Over a field of the Inspector (the mouse decides, not the keyboard focus): its value is copied, pasted or reset,
			// as Blender's buttons do; elsewhere the same chords copy and paste the selection.
			Add(keymap, c_FieldCopy, "Copy Value", KeymapScope::Inspector, { KeyChord::FromKey(Key::C, c_Ctrl) });
			Add(keymap, c_FieldPaste, "Paste Value", KeymapScope::Inspector, { KeyChord::FromKey(Key::V, c_Ctrl) });
			Add(keymap, c_FieldReset, "Reset to Default", KeymapScope::Inspector, { KeyChord::FromKey(Key::Backspace) });
		}

	}

	void RegisterEditorKeymapActions(EditorKeymap& keymap)
	{
		RegisterGlobalActions(keymap);
		RegisterSelectionActions(keymap);
		RegisterViewportActions(keymap);
		RegisterSceneViewActions(keymap);
		RegisterGameViewActions(keymap);
		RegisterTimelineActions(keymap);
		RegisterContentBrowserActions(keymap);
		RegisterGraphActions(keymap);
		RegisterCurveActions(keymap);
		RegisterPerformanceActions(keymap);
		RegisterInspectorActions(keymap);
	}

}
