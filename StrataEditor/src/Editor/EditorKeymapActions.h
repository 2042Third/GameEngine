#pragma once

namespace Strata
{

	class EditorKeymap;

	// The ids of the editor's keymap actions. Each area registers its own in Editor/EditorKeymapActions.cpp
	// (Register<Area>Actions, collected by RegisterEditorKeymapActions) with its display name, scope and chords.
	namespace KeymapActions
	{

		// Global (EditorLayer)
		constexpr const char* c_Play = "editor.play";
		constexpr const char* c_Undo = "edit.undo";
		constexpr const char* c_Redo = "edit.redo";
		constexpr const char* c_SaveScene = "file.saveScene";
		constexpr const char* c_SaveSceneAs = "file.saveSceneAs";
		constexpr const char* c_OpenScene = "file.openScene";
		constexpr const char* c_BuildScripts = "scripts.build";
		// The action search (UI/ActionSearch): any action, panel or Preferences page by name, as Blender's F3
		constexpr const char* c_SearchActions = "editor.searchActions";
		constexpr const char* c_BakeNavigation = "navigation.bake";
		// The Manual's pages in the browser (Help > Manual), as Blender's F1 opens its own
		constexpr const char* c_OpenManual = "help.openManual";

		// The selection (the Scene view and the Hierarchy: EditorActions::HandleSelectionShortcuts)
		constexpr const char* c_Delete = "selection.delete";
		constexpr const char* c_Duplicate = "selection.duplicate";
		constexpr const char* c_Copy = "selection.copy";
		constexpr const char* c_Cut = "selection.cut";
		constexpr const char* c_Paste = "selection.paste";
		constexpr const char* c_SelectAll = "selection.selectAll";
		constexpr const char* c_DropToGround = "selection.dropToGround";
		constexpr const char* c_Rename = "selection.rename";
		constexpr const char* c_DeselectAll = "selection.deselectAll";
		constexpr const char* c_ParentToActive = "selection.parentToActive";
		constexpr const char* c_ClearParent = "selection.clearParent";
		// Hiding for editing (EditorVisibility): over the Scene view and the Hierarchy
		constexpr const char* c_Hide = "selection.hide";
		constexpr const char* c_HideUnselected = "selection.hideUnselected";
		constexpr const char* c_Reveal = "selection.reveal";
		constexpr const char* c_SelectLinked = "selection.selectLinked";

		// The Scene view
		constexpr const char* c_GizmoNone = "viewport.gizmoNone";
		constexpr const char* c_GizmoMove = "viewport.gizmoMove";
		constexpr const char* c_GizmoRotate = "viewport.gizmoRotate";
		constexpr const char* c_GizmoScale = "viewport.gizmoScale";
		constexpr const char* c_FrameSelection = "viewport.frameSelection";
		constexpr const char* c_FrameAll = "viewport.frameAll";
		constexpr const char* c_GameCamera = "viewport.gameCamera";
		constexpr const char* c_FlipPathTraced = "viewport.flipPathTraced";
		constexpr const char* c_Orbit = "viewport.orbit";
		constexpr const char* c_Pan = "viewport.pan";
		constexpr const char* c_Fly = "viewport.fly";
		constexpr const char* c_Dolly = "viewport.dolly";
		constexpr const char* c_ZoomDrag = "viewport.zoomDrag";
		constexpr const char* c_Select = "viewport.select";
		constexpr const char* c_SelectExtend = "viewport.selectExtend";
		constexpr const char* c_SelectToggle = "viewport.selectToggle";
		constexpr const char* c_SnapInvert = "viewport.snapInvert";
		constexpr const char* c_ToggleSnap = "viewport.toggleSnap";
		constexpr const char* c_ToolMenu = "viewport.toolMenu";
		constexpr const char* c_PivotMenu = "viewport.pivotMenu";
		// Prefab edit mode: the selection's prefab alone, or Back to the scene while a prefab is edited (Blender's Tab)
		constexpr const char* c_TogglePrefabEdit = "viewport.togglePrefabEdit";
		// Blender's modal transform (Panels/ViewportModalTool), and its clearing keys
		constexpr const char* c_ModalMove = "viewport.modalMove";
		constexpr const char* c_ModalRotate = "viewport.modalRotate";
		constexpr const char* c_ModalScale = "viewport.modalScale";
		constexpr const char* c_DuplicateMove = "viewport.duplicateMove";
		constexpr const char* c_RepeatLast = "viewport.repeatLast";
		constexpr const char* c_ClearTranslation = "viewport.clearTranslation";
		constexpr const char* c_ClearRotation = "viewport.clearRotation";
		constexpr const char* c_ClearScale = "viewport.clearScale";
		constexpr const char* c_ResizeTool = "viewport.resizeTool";
		constexpr const char* c_MeasureTool = "viewport.measureTool";
		constexpr const char* c_SnapSurface = "viewport.snapSurface";
		constexpr const char* c_PlaceCursor = "viewport.placeCursor";
		constexpr const char* c_CursorMenu = "viewport.cursorMenu";
		constexpr const char* c_ContextMenu = "viewport.contextMenu";
		constexpr const char* c_AddMenu = "viewport.addMenu";
		// Local view and selection in the view (Panels/ViewportSelectTool)
		constexpr const char* c_LocalView = "viewport.localView";
		constexpr const char* c_BoxSelect = "viewport.boxSelect";
		constexpr const char* c_BoxSelectExtend = "viewport.boxSelectExtend";
		constexpr const char* c_BoxSelectSubtract = "viewport.boxSelectSubtract";
		constexpr const char* c_BoxSelectKey = "viewport.boxSelectKey";
		constexpr const char* c_SelectThrough = "viewport.selectThrough";
		constexpr const char* c_SelectMenu = "viewport.selectMenu";
		constexpr const char* c_SelectSimilar = "viewport.selectSimilar";

		// Physics joints between the selected bodies (Panels/JointConnectMenu)
		constexpr const char* c_ConnectMenu = "viewport.connectMenu";

		// The Scene view while flying
		constexpr const char* c_FlyForward = "viewport.flyForward";
		constexpr const char* c_FlyBackward = "viewport.flyBackward";
		constexpr const char* c_FlyLeft = "viewport.flyLeft";
		constexpr const char* c_FlyRight = "viewport.flyRight";
		constexpr const char* c_FlyUp = "viewport.flyUp";
		constexpr const char* c_FlyDown = "viewport.flyDown";
		constexpr const char* c_FlyFast = "viewport.flyFast";

		// The Scene view while a tool's operation runs (a gizmo drag, a modal transform)
		constexpr const char* c_CancelOperation = "viewport.cancelOperation";
		constexpr const char* c_ConfirmOperation = "viewport.confirmOperation";
		constexpr const char* c_TransformAxisX = "transform.axisX";
		constexpr const char* c_TransformAxisY = "transform.axisY";
		constexpr const char* c_TransformAxisZ = "transform.axisZ";
		constexpr const char* c_TransformPlaneX = "transform.planeX";
		constexpr const char* c_TransformPlaneY = "transform.planeY";
		constexpr const char* c_TransformPlaneZ = "transform.planeZ";
		constexpr const char* c_TransformErase = "transform.erase";
		constexpr const char* c_TransformPrecise = "transform.precise";
		constexpr const char* c_TransformTrackball = "transform.trackball";

		// The Game view
		constexpr const char* c_ReleaseGameInput = "gameView.releaseInput";

		// Timelines
		constexpr const char* c_TimelinePlay = "timeline.play";
		constexpr const char* c_TimelinePreviousFrame = "timeline.previousFrame";
		constexpr const char* c_TimelineNextFrame = "timeline.nextFrame";
		constexpr const char* c_TimelineDelete = "timeline.delete";

		// The Content Browser
		constexpr const char* c_BrowserParentFolder = "contentBrowser.parentFolder";
		constexpr const char* c_BrowserDelete = "contentBrowser.delete";
		constexpr const char* c_BrowserRename = "contentBrowser.rename";

		// The animation graph's canvases
		constexpr const char* c_GraphDelete = "graph.delete";
		constexpr const char* c_GraphCopy = "graph.copy";
		constexpr const char* c_GraphPaste = "graph.paste";
		constexpr const char* c_GraphFrameAll = "graph.frameAll";
		constexpr const char* c_GraphAddNode = "graph.addNode";
		// Up to the graph that holds the one shown, as its breadcrumb; and Blender's Tab on a node group: into the selected state
		// machine, state or transition, else up
		constexpr const char* c_GraphUpLevel = "graph.upLevel";
		constexpr const char* c_GraphEnterOrLeave = "graph.enterOrLeave";

		// The curve and gradient editors (UI/CurveEditor, UI/GradientEditor): read while the mouse is over their canvas
		constexpr const char* c_CurveDelete = "curve.delete";
		constexpr const char* c_CurveFrameAll = "curve.frameAll";
		constexpr const char* c_CurveAddPoint = "curve.addPoint";
		constexpr const char* c_CurvePan = "curve.pan";
		constexpr const char* c_CurveZoom = "curve.zoom";
		constexpr const char* c_CurveZoomHorizontal = "curve.zoomHorizontal";
		constexpr const char* c_CurveZoomVertical = "curve.zoomVertical";

		// The Performance panel
		constexpr const char* c_PerformancePause = "performance.pause";

		// The Inspector's field under the mouse (InspectorPanel), as Blender's buttons take them
		constexpr const char* c_FieldCopy = "inspector.copyValue";
		constexpr const char* c_FieldPaste = "inspector.pasteValue";
		constexpr const char* c_FieldReset = "inspector.resetValue";

	}

	// Registers every editor action with its chords in the built-in presets (EditorKeymap::CreateDefault).
	void RegisterEditorKeymapActions(EditorKeymap& keymap);

}
