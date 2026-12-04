#pragma once

#include "Editor/EditorKeymapSettings.h"
#include "UI/SettingsPages.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Strata
{

	class EditorKeymap;

	// The list of an editor keymap's actions and their chords in its active preset, as Help > Keyboard Shortcuts and the Keymap
	// preferences page draw it: one row per action (where it works, what it does, its chords; "Unbound" for an action the
	// preset leaves without chords), filtered by a search text. The rows are made once per keymap version and search text
	// (EditorKeymapSettings::ListBindings, as editor.shortcuts lists them), never per frame. Probe keys: "<prefix>.Row.<id>"
	// with the row's chords as its text, "<prefix>.Search" the search field.
	class KeymapTable
	{
	public:
		// Draws the search field and the table at the cursor, the table `height` tall (scrolling), under ids and probes that
		// start with `prefix`.
		void Draw(const EditorKeymap& keymap, const char* prefix, float height);
		// The rows shown (after the search), for tests. Probes: "<prefix>.Row.<action>" (its keys, as text) and
		// "<prefix>.Action.<action>" (the name's cell: its room and the name).
		const std::vector<EditorKeymapSettings::Binding>& GetRows() const { return m_Rows; }
	private:
		void Refresh(const EditorKeymap& keymap);
	private:
		std::vector<EditorKeymapSettings::Binding> m_Rows;
		std::vector<std::string> m_ChordTexts; // Parallel to m_Rows: the chords joined, or "Unbound"
		std::string m_Search;
		std::string m_RowsSearch;              // The search the rows were made for
		const EditorKeymap* m_Keymap = nullptr; // The keymap and version the rows were made from
		uint64_t m_Version = 0;
		float m_FontSize = 0.0f;                // The font the widths below were measured in
		float m_AreaWidth = 0.0f;               // The longest Where and Keys texts (their headers included)
		float m_ChordsWidth = 0.0f;
		bool m_Made = false;
	};

	// Draws a choice of the keymap's presets that runs preferences.set on the Editor.Keymap section (with the UI's origin) when
	// the person picks another one. Probe "<prefix>.Preset".
	void DrawKeymapPresetChoice(EditorPanelContext& context, const char* prefix);

	// Help > Keyboard Shortcuts: the active keymap's actions in a modal dialog, with the preset choice and a search. Drawn by
	// EditorLayer, so it also opens from the launcher. Close or Escape closes it.
	class KeymapWindow
	{
	public:
		static constexpr const char* c_Popup = "Keyboard Shortcuts";

		void Open() { m_OpenRequested = true; }
		void Draw(EditorPanelContext& context);
		bool IsOpen() const { return m_Open; }
		const KeymapTable& GetTable() const { return m_Table; }
	private:
		KeymapTable m_Table;
		bool m_OpenRequested = false;
		bool m_Open = false;
	};

	// The Editor.Keymap section's page in the Preferences: the preset choice, what each preset is, the conflicts of the active
	// preset (none in the built-in ones) and its whole map.
	class KeymapSettingsPage final : public SettingsPage
	{
	public:
		void Draw(EditorPanelContext& context, float width) override;
		const KeymapTable& GetTable() const { return m_Table; }
	private:
		KeymapTable m_Table;
		std::vector<std::string> m_Conflicts;
		const EditorKeymap* m_ConflictsKeymap = nullptr;
		uint64_t m_ConflictsVersion = 0;
		bool m_ConflictsMade = false;
	};

}
