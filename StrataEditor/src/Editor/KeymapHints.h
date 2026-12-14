#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace Strata
{

	class EditorKeymap;

	// Where the mouse is, for the status bar's line of keys (Blender's status bar hints): an area of the editor, or an
	// operation of the Scene view that takes its keys while it runs.
	enum class KeymapHintArea : uint8_t
	{
		None = 0,
		SceneView,
		SceneViewFlying, // The camera flies (the fly drag is held)
		SceneViewLocked, // A view whose rotation is locked (the quad view's axis views): its orbit and fly drags pan
		ModalTransform,  // Blender's G, R or S runs (Panels/ViewportModalTool)
		GizmoDrag,       // A drag of the transform gizmo runs
		ResizeDrag,      // A drag of the Resize tool's face handle runs (Panels/ViewportResizeTool)
		Measure,         // The Measure tool is on over the Scene view, or a ruler is dragged (Panels/ViewportMeasureTool)
		BoxSelect,       // A box selection is dragged, or Blender's B waits for its press
		GameView,
		Hierarchy,
		ContentBrowser,
		Timeline,
		Graph,
		Performance
	};

	// The status bar's hints of an area, built from the keymap: for each of the area's chosen actions bound in the active
	// preset, its first chord as a person reads it and a short label ("G Move", "Alt+Left drag Orbit"); actions of one
	// group share the label ("X/Y/Z Axis"), and actions unbound in the preset are left out, so the line follows the preset.
	// Built again only when the keymap's version or the area changes. Main thread only.
	class KeymapHints
	{
	public:
		// The line's entries for `area`; empty for KeymapHintArea::None.
		static std::vector<std::string> Build(const EditorKeymap& keymap, KeymapHintArea area);

		// The entries of the area, from the cache while the keymap and the area stay.
		const std::vector<std::string>& Get(const EditorKeymap& keymap, KeymapHintArea area);
		// The entries joined with c_Separator.
		const std::string& GetText(const EditorKeymap& keymap, KeymapHintArea area);
		// Where in GetText each entry ends (the length of the line up to and with it).
		const std::vector<size_t>& GetEntryEnds(const EditorKeymap& keymap, KeymapHintArea area);

		static constexpr const char* c_Separator = "   ";
	private:
		void Refresh(const EditorKeymap& keymap, KeymapHintArea area);
	private:
		std::vector<std::string> m_Entries;
		std::string m_Text;
		std::vector<size_t> m_EntryEnds;
		const EditorKeymap* m_Keymap = nullptr;
		uint64_t m_KeymapVersion = 0;
		KeymapHintArea m_Area = KeymapHintArea::None;
		bool m_Valid = false;
	};

}
