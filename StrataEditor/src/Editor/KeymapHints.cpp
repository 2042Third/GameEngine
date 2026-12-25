#include "Editor/KeymapHints.h"

#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/SceneViewActions.h"

#include <initializer_list>
#include <span>
#include <string_view>

namespace Strata
{

	namespace
	{

		// An entry of the line: the label after the chords of its actions.
		struct Hint
		{
			const char* Label;
			std::initializer_list<const char*> Actions;
		};

		std::span<const Hint> GetHints(KeymapHintArea area)
		{
			using namespace KeymapActions;
			static const Hint s_SceneView[] = {
				{ "Select", { c_Select } },
				{ "Orbit", { c_Orbit } },
				{ "Pan", { c_Pan } },
				{ "Fly", { c_Fly } },
				{ "Move/Rotate/Scale", { c_ModalMove, c_ModalRotate, c_ModalScale } },
				{ "Gizmo", { c_GizmoMove, c_GizmoRotate, c_GizmoScale } },
				{ "Duplicate", { c_DuplicateMove, c_Duplicate } },
				{ "Delete", { c_Delete } },
				{ "Frame", { c_FrameSelection } },
				{ "Box", { c_BoxSelect, c_BoxSelectKey } },
				{ "Hide/Reveal", { c_Hide, c_Reveal } },
				{ "Local view", { c_LocalView } },
				{ "Tools", { c_ToolMenu } },
				{ "Pivot", { c_PivotMenu } },
				{ "Add", { c_AddMenu } },
				{ "Resize", { c_ResizeTool } },
				{ "3D cursor", { c_PlaceCursor } },
				{ "Front/Right/Top", { c_ViewFront, c_ViewRight, c_ViewTop } },
				{ "Quad view", { c_ToggleQuadView } },
				{ "Maximize", { c_MaximizeView } } };
			// A locked view's orbit and fly drags pan it (as Blender's quad view); the keys that turn a view turn another one.
			static const Hint s_Locked[] = {
				{ "Select", { c_Select } },
				{ "Pan", { c_Orbit, c_Pan, c_Fly } },
				{ "Zoom", { c_Dolly } },
				{ "Move/Rotate/Scale", { c_ModalMove, c_ModalRotate, c_ModalScale } },
				{ "Gizmo", { c_GizmoMove, c_GizmoRotate, c_GizmoScale } },
				{ "Add", { c_AddMenu } },
				{ "Resize", { c_ResizeTool } },
				{ "3D cursor", { c_PlaceCursor } },
				{ "Quad view", { c_ToggleQuadView } },
				{ "Maximize", { c_MaximizeView } } };
			static const Hint s_Flying[] = {
				{ "Fly", { c_FlyForward, c_FlyLeft, c_FlyBackward, c_FlyRight } },
				{ "Up/Down", { c_FlyUp, c_FlyDown } },
				{ "Faster", { c_FlyFast } },
				{ "Speed", { c_Dolly } } };
			static const Hint s_ModalTransform[] = {
				{ "Confirm", { c_ConfirmOperation } },
				{ "Cancel", { c_CancelOperation } },
				{ "Axis", { c_TransformAxisX, c_TransformAxisY, c_TransformAxisZ } },
				{ "Plane", { c_TransformPlaneX, c_TransformPlaneY, c_TransformPlaneZ } },
				{ "Invert snapping", { c_SnapInvert } },
				{ "Precise", { c_TransformPrecise } },
				{ "Erase", { c_TransformErase } } };
			static const Hint s_GizmoDrag[] = {
				{ "Cancel", { c_CancelOperation } },
				{ "Invert snapping", { c_SnapInvert } } };
			static const Hint s_BoxSelect[] = {
				{ "Add", { c_BoxSelectExtend } },
				{ "Remove", { c_BoxSelectSubtract } },
				{ "Cancel", { c_CancelOperation } } };
			static const Hint s_ResizeDrag[] = {
				{ "Cancel", { c_CancelOperation } },
				{ "Invert snapping", { c_SnapInvert } },
				{ "Snap to surfaces", { c_SnapSurface } } };
			// A left drag measures (the view's own hint says so); the camera still moves, and the gizmo keys go back to moving.
			static const Hint s_Measure[] = {
				{ "Snap the ends", { c_SnapInvert } },
				{ "Cancel", { c_CancelOperation } },
				{ "Orbit", { c_Orbit } },
				{ "Pan", { c_Pan } },
				{ "Gizmo", { c_GizmoMove, c_GizmoRotate, c_GizmoScale } } };
			static const Hint s_GameView[] = {
				{ "Leave the game", { c_ReleaseGameInput } } };
			static const Hint s_Hierarchy[] = {
				{ "Rename", { c_Rename } },
				{ "Duplicate", { c_Duplicate } },
				{ "Delete", { c_Delete } },
				{ "Copy/Paste", { c_Copy, c_Paste } },
				{ "Select all", { c_SelectAll } } };
			static const Hint s_ContentBrowser[] = {
				{ "Parent folder", { c_BrowserParentFolder } },
				{ "Rename", { c_BrowserRename } },
				{ "Delete", { c_BrowserDelete } } };
			static const Hint s_Timeline[] = {
				{ "Play/Pause", { c_TimelinePlay } },
				{ "Frame", { c_TimelinePreviousFrame, c_TimelineNextFrame } },
				{ "Delete", { c_TimelineDelete } } };
			static const Hint s_Graph[] = {
				{ "Frame all", { c_GraphFrameAll } },
				{ "Enter/Leave", { c_GraphEnterOrLeave } },
				{ "Up a level", { c_GraphUpLevel } },
				{ "Copy/Paste", { c_GraphCopy, c_GraphPaste } },
				{ "Delete", { c_GraphDelete } } };
			static const Hint s_Performance[] = {
				{ "Pause/Resume", { c_PerformancePause } } };
			switch (area)
			{
				case KeymapHintArea::SceneView:       return s_SceneView;
				case KeymapHintArea::SceneViewFlying: return s_Flying;
				case KeymapHintArea::SceneViewLocked: return s_Locked;
				case KeymapHintArea::ModalTransform:  return s_ModalTransform;
				case KeymapHintArea::GizmoDrag:       return s_GizmoDrag;
				case KeymapHintArea::ResizeDrag:      return s_ResizeDrag;
				case KeymapHintArea::Measure:         return s_Measure;
				case KeymapHintArea::BoxSelect:       return s_BoxSelect;
				case KeymapHintArea::GameView:        return s_GameView;
				case KeymapHintArea::Hierarchy:       return s_Hierarchy;
				case KeymapHintArea::ContentBrowser:  return s_ContentBrowser;
				case KeymapHintArea::Timeline:        return s_Timeline;
				case KeymapHintArea::Graph:           return s_Graph;
				case KeymapHintArea::Performance:     return s_Performance;
				case KeymapHintArea::None:            break;
			}
			return {};
		}

	}

	std::vector<std::string> KeymapHints::Build(const EditorKeymap& keymap, KeymapHintArea area)
	{
		std::vector<std::string> entries;
		for (const Hint& hint : GetHints(area))
		{
			// The first chord of each action the preset binds; a group's actions bound to one chord name it once.
			std::string chords;
			for (const char* action : hint.Actions)
			{
				const std::span<const KeyChord> bound = keymap.GetChords(action);
				if (bound.empty())
					continue;
				const std::string chord = bound.front().ToDisplayString();
				if (chords == chord || chords.ends_with("/" + chord))
					continue;
				if (!chords.empty())
					chords += '/';
				chords += chord;
			}
			if (!chords.empty())
				entries.push_back(chords + " " + hint.Label);
		}
		// Typed amounts are characters, not keymap actions: the modal transform names them after its keys.
		if (area == KeymapHintArea::ModalTransform)
			entries.push_back("0-9 . - Amount");
		return entries;
	}

	void KeymapHints::Refresh(const EditorKeymap& keymap, KeymapHintArea area)
	{
		if (m_Valid && m_Keymap == &keymap && m_KeymapVersion == keymap.GetVersion() && m_Area == area)
			return;
		m_Valid = true;
		m_Keymap = &keymap;
		m_KeymapVersion = keymap.GetVersion();
		m_Area = area;
		m_Entries = Build(keymap, area);
		m_Text.clear();
		m_EntryEnds.clear();
		for (const std::string& entry : m_Entries)
		{
			if (!m_Text.empty())
				m_Text += c_Separator;
			m_Text += entry;
			m_EntryEnds.push_back(m_Text.size());
		}
	}

	const std::vector<std::string>& KeymapHints::Get(const EditorKeymap& keymap, KeymapHintArea area)
	{
		Refresh(keymap, area);
		return m_Entries;
	}

	const std::string& KeymapHints::GetText(const EditorKeymap& keymap, KeymapHintArea area)
	{
		Refresh(keymap, area);
		return m_Text;
	}

	const std::vector<size_t>& KeymapHints::GetEntryEnds(const EditorKeymap& keymap, KeymapHintArea area)
	{
		Refresh(keymap, area);
		return m_EntryEnds;
	}

}
