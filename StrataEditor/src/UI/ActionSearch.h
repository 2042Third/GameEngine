#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorKeymap;
	class EditorPanelRegistry;
	class SettingsRegistry;
	struct EditorPanelContext;
	enum class KeymapScope : uint8_t;

	// Blender's F3 (Strata: Ctrl+Shift+P): a search field at the top of the window that finds any keymap action, panel or
	// Preferences page by its name, area, id or key, and runs it on Enter or a click. Actions run as if their key was pressed
	// (KeymapInput::Trigger): the Scene view's in the view the mouse was over last, the selection's on the selection. An action
	// whose scope cannot be read from here (a panel's own keys, the keys of a fly or a running operation, held modifiers and
	// mouse gestures) is listed with why, unavailable, so the search also teaches the keys. The list is made from the keymap,
	// the panel registry and the settings registry when the search opens (no registry of its own), with the entries run last
	// first. Drawn by EditorLayer. Probes: "ActionSearch.Field", "ActionSearch.Row.<key>" (the entry's keys as text, disabled
	// when unavailable) with <key> the action's id, "Panel.<id>" or "Preferences.<section>"; in each row "ActionSearch.Name.<key>"
	// (where the name is drawn, its text "cut" when it ends with "...") and "ActionSearch.Keys.<key>" (where its keys are);
	// "ActionSearch.NothingFound" when nothing matches.
	class ActionSearch
	{
	public:
		static constexpr const char* c_Popup = "##ActionSearch";
		// The entries run last, first in the list, at most this many.
		static constexpr size_t c_MaxRecent = 8;

		enum class EntryKind : uint8_t
		{
			Action = 0,
			Panel,
			Preferences
		};

		struct Entry
		{
			EntryKind Kind = EntryKind::Action;
			std::string Id;      // The action's id, the panel's id or the settings section's id
			std::string Key;     // Unique among the entries: the action's id, "Panel.<id>", "Preferences.<id>"
			std::string Name;    // "Toggle Quad View", "Console", "Keymap"
			std::string Area;    // Where it works ("Scene view"), "Panel" or "Preferences"
			std::string Chords;  // The active preset's chords as a person reads them, joined; empty without any
			std::string Reason;  // Why it cannot run from the search; empty when it can
			std::string Search;  // Name, area, id, chords and other words for it (Blender's: "unhide") in lower case
			std::string LowerName; // The name in lower case, for the order
		};

		// Where a row draws its parts, in points from the row's left, within `width`: the name at 0 (cut at NameMax only when the
		// chords leave too little room), the area or reason from DetailMin to DetailMax (ended with "..." when cut; nothing when
		// DetailMax <= DetailMin), the chords from ChordsMin, ending a spacing in from the right.
		struct RowLayout
		{
			float NameMax = 0.0f;
			float DetailMin = 0.0f;
			float DetailMax = 0.0f;
			float ChordsMin = 0.0f;
		};

		// Where the search was opened: which of the panels that read scoped actions are shown.
		struct Places
		{
			bool SceneView = false; // The Scene view is shown (its actions run in the view last hovered)
			bool Hierarchy = false; // The Hierarchy is shown (the selection's actions run there without the Scene view)
		};

		// Opens the search with an empty field, its entries made from what the editor has now.
		void Open(const EditorKeymap& keymap, const EditorPanelRegistry& panels, const SettingsRegistry& settings, const Places& places);
		// Every frame (outside any window): the popup while it is open, and what Enter or a click chose.
		void Draw(EditorPanelContext& context);
		bool IsOpen() const { return m_Open; }

		// The entries shown for the text typed, in their order, for tests.
		const std::vector<const Entry*>& GetShown() const { return m_Shown; }
		const std::vector<std::string>& GetRecent() const { return m_Recent; }
		int GetHighlighted() const { return m_Highlighted; }

		// Why an action of the scope cannot run from the search opened at `places`; empty when it can.
		static std::string GetScopeReason(KeymapScope scope, const Places& places);
		// Whether the text matches the entry: every word of it (split at spaces, case ignored) is in its search text.
		static bool Matches(const Entry& entry, std::string_view text);
		// The other words an action is found by: Blender's names and menu words for what Strata names otherwise ("unhide" for
		// Reveal Hidden, "cube" for the Create menu); empty for most.
		static std::string_view GetOtherWords(std::string_view action);
		static RowLayout LayoutRow(float width, float nameWidth, float chordsWidth, float spacing);
		// What the list says when nothing matches: what the search covers and where the rest is.
		static constexpr const char* c_NothingFound = "No key action, panel or Preferences page is called that. The menus have the "
			"rest: File (export, projects, scenes), Edit, Entity (create) and Scripts, and the Scene view's Add menu.";
	private:
		void BuildEntries(const EditorKeymap& keymap, const EditorPanelRegistry& panels, const SettingsRegistry& settings, const Places& places);
		void Filter();
		void Run(EditorPanelContext& context, const Entry& entry);
	private:
		std::vector<Entry> m_Entries;
		std::vector<const Entry*> m_Shown;
		std::vector<std::string> m_Recent; // Keys, the latest first
		std::string m_Text;
		std::string m_FilteredText;
		int m_Highlighted = 0; // Into m_Shown
		int m_Move = 0;        // Up (-1) and Down (+1) pressed in the field this frame
		bool m_OpenRequested = false;
		bool m_Open = false;
		bool m_Focus = false;  // The field takes the keyboard in the frame the popup appears
		bool m_Scroll = false; // The highlighted row scrolls into view
	};

}
