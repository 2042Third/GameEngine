#include "UI/KeymapWindow.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorPreferences.h"
#include "UI/EditorActions.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Core/StringUtils.h>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <utility>

namespace Strata
{

	namespace
	{

		// The table's Where and Keys columns fit their longest text, up to these parts of the table's width (the Action column
		// takes the rest).
		constexpr float c_AreaColumnShare = 0.25f;
		constexpr float c_ChordsColumnShare = 0.35f;
		// The dialog, in text heights, and at least this part of the window's height: the list is what it is for.
		constexpr float c_DialogWidthInFontSizes = 44.0f;
		constexpr float c_DialogHeightInFontSizes = 28.0f;
		constexpr float c_DialogHeightShare = 0.75f;
		constexpr float c_PresetChoiceInFontSizes = 10.0f;
		// The Keymap preferences page's table: at least this tall (about a dozen rows).
		constexpr float c_PageTableHeightInFontSizes = 18.0f;

		constexpr const char* c_Unbound = "Unbound";

		const char* DescribePreset(const std::string& preset)
		{
			if (preset == EditorKeymap::c_BlenderPreset)
			{
				return "Blender's keys: the middle button orbits (Shift pans, Ctrl zooms), G, R and S move, turn and scale at once (X, Y "
					"or Z picks the axis, numbers type the amount), X deletes, A selects all, Shift+D duplicates and moves, Shift+Space "
					"opens the tool menu, period the pivot menu, Play is on F5.";
			}
			return "Strata's keys, close to Unity's: Alt+left drag orbits, the middle button pans, Q, W, E and R pick the gizmos, Delete "
				"deletes, Ctrl+D duplicates, Ctrl+P plays.";
		}

	}

	////////////////////////////////////////////////////////////////////////////////
	// KeymapTable
	////////////////////////////////////////////////////////////////////////////////

	void KeymapTable::Refresh(const EditorKeymap& keymap)
	{
		const float fontSize = ImGui::GetFontSize();
		if (m_Made && m_Keymap == &keymap && m_Version == keymap.GetVersion() && m_RowsSearch == m_Search && m_FontSize == fontSize)
			return;
		m_Made = true;
		m_FontSize = fontSize;
		m_Keymap = &keymap;
		m_Version = keymap.GetVersion();
		m_RowsSearch = m_Search;
		const std::string search = StringUtils::ToLower(m_Search);
		m_Rows.clear();
		m_ChordTexts.clear();
		for (EditorKeymapSettings::Binding& binding : EditorKeymapSettings::ListBindings(keymap, keymap.GetPreset()))
		{
			std::string chords;
			for (const std::string& chord : binding.Chords)
				chords += (chords.empty() ? "" : ", ") + chord;
			if (!search.empty())
			{
				const std::string text = StringUtils::ToLower(binding.Id + '\n' + binding.Name + '\n' + binding.Area + '\n' + chords);
				if (text.find(search) == std::string::npos)
					continue;
			}
			m_ChordTexts.push_back(chords.empty() ? std::string(c_Unbound) : std::move(chords));
			m_Rows.push_back(std::move(binding));
		}
		// Measured here, once per keymap version, search and font: the columns need no walk of the rows per frame.
		m_AreaWidth = ImGui::CalcTextSize("Where").x;
		m_ChordsWidth = ImGui::CalcTextSize("Keys").x;
		for (size_t row = 0; row < m_Rows.size(); row++)
		{
			m_AreaWidth = std::max(m_AreaWidth, ImGui::CalcTextSize(m_Rows[row].Area.c_str()).x);
			m_ChordsWidth = std::max(m_ChordsWidth, ImGui::CalcTextSize(m_ChordTexts[row].c_str()).x);
		}
	}

	void KeymapTable::Draw(const EditorKeymap& keymap, const char* prefix, float height)
	{
		ImGui::PushID(prefix);
		UI::SearchField(fmt::format("{}.Search", prefix).c_str(), m_Search, "Search actions and keys");
		Refresh(keymap);

		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float fontSize = ImGui::GetFontSize();
		const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit;
		if (ImGui::BeginTable("Keymap", 3, flags, ImVec2(0.0f, height)))
		{
			ImGui::TableSetupScrollFreeze(0, 1);
			const float width = ImGui::GetContentRegionAvail().x;
			ImGui::TableSetupColumn("Where", ImGuiTableColumnFlags_WidthFixed, std::min(m_AreaWidth, width * c_AreaColumnShare));
			ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Keys", ImGuiTableColumnFlags_WidthFixed, std::min(m_ChordsWidth, width * c_ChordsColumnShare));
			ImGui::TableHeadersRow();
			ImGuiListClipper clipper;
			clipper.Begin(static_cast<int>(m_Rows.size()));
			while (clipper.Step())
			{
				for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
				{
					const EditorKeymapSettings::Binding& binding = m_Rows[static_cast<size_t>(row)];
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
					ImGui::TextUnformatted(binding.Area.c_str());
					ImGui::PopStyleColor();
					ImGui::TableNextColumn();
					// The cell's room, recorded with the name, so tests see whether a name is cut; a cut one shows whole in
					// its tooltip.
					const ImVec2 cell = ImGui::GetCursorScreenPos();
					const float room = ImGui::GetContentRegionAvail().x;
					ImGui::TextUnformatted(binding.Name.c_str());
					if (ImGui::CalcTextSize(binding.Name.c_str()).x > room)
						ImGui::SetItemTooltip("%s (%s)", binding.Name.c_str(), binding.Id.c_str());
					else
						ImGui::SetItemTooltip("%s", binding.Id.c_str());
					UI::ItemProbe::RecordRect(fmt::format("{}.Action.{}", prefix, binding.Id), cell, ImVec2(cell.x + room, cell.y + fontSize), true, 0,
						binding.Name);
					ImGui::TableNextColumn();
					const std::string& chords = m_ChordTexts[static_cast<size_t>(row)];
					const bool unbound = binding.Chords.empty();
					if (unbound)
						ImGui::PushStyleColor(ImGuiCol_Text, colors.TextDisabled);
					ImGui::TextUnformatted(chords.c_str());
					if (unbound)
						ImGui::PopStyleColor();
					UI::ItemProbe::Record(fmt::format("{}.Row.{}", prefix, binding.Id), true, 0, chords);
				}
			}
			ImGui::EndTable();
		}
		ImGui::PopID();
	}

	////////////////////////////////////////////////////////////////////////////////
	// The preset choice
	////////////////////////////////////////////////////////////////////////////////

	void DrawKeymapPresetChoice(EditorPanelContext& context, const char* prefix)
	{
		const EditorKeymap& keymap = context.Context.GetKeymap();
		ImGui::PushID(prefix);
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted("Preset");
		ImGui::SameLine();
		ImGui::SetNextItemWidth(ImGui::GetFontSize() * c_PresetChoiceInFontSizes);
		const bool open = ImGui::BeginCombo("##Preset", keymap.GetPreset().c_str());
		UI::ItemProbe::Record(fmt::format("{}.Preset", prefix), true, 0, keymap.GetPreset());
		if (open)
		{
			std::string chosen;
			for (const std::string& preset : keymap.GetPresets())
			{
				const bool selected = preset == keymap.GetPreset();
				if (ImGui::Selectable(preset.c_str(), selected) && !selected)
					chosen = preset;
				UI::ItemProbe::Record(fmt::format("{}.Preset.{}", prefix, preset));
				if (selected)
					ImGui::SetItemDefaultFocus();
			}
			ImGui::EndCombo();
			// The person's preference: the editor applies it to its keymap as the preferences change. The section's other fields
			// stay as they are (preferences.set replaces the whole value).
			if (!chosen.empty())
			{
				RunEditorCommand(context.Context, context.Commands, "preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection },
					{ "value", EditorKeymapSettings::WithField(context.Context.GetPreferences(), EditorKeymapSettings::c_PresetField, chosen) } });
			}
		}

		// Blender's axis keys belong to its preset: the choice shows only there.
		if (keymap.GetPreset() == EditorKeymap::c_BlenderPreset)
		{
			const EditorPreferences& preferences = context.Context.GetPreferences();
			bool axisKeys = EditorKeymapSettings::UsesBlenderAxisKeys(preferences, keymap);
			const bool changed = ImGui::Checkbox("X, Y and Z keys use Blender's axes (Z up)", &axisKeys);
			UI::ItemProbe::Record(fmt::format("{}.BlenderAxisKeys", prefix), true, 0, axisKeys ? "on" : "off");
			if (UI::IsTooltipDue())
			{
				ImGui::SetTooltip("%s", "On: X, Y and Z during G, R and S name Blender's axes (G Z lifts, R Z turns about the vertical, G Y moves "
					"along Strata's -Z). Off: they name Strata's, where Y is up. The gizmo and the Inspector show Strata's axes either way.");
			}
			// What it does not change, in view beside it where the row has room (the tooltip says it everywhere): a Blender hand
			// would take "Z up" for the whole editor.
			const char* note = axisKeys ? "Inspector and gizmo stay Y-up" : "G Y lifts, as in Strata";
			const float spacing = ImGui::GetStyle().ItemSpacing.x;
			ImGui::SameLine();
			if (ImGui::GetContentRegionAvail().x >= ImGui::CalcTextSize(note).x + spacing)
			{
				ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
				ImGui::TextUnformatted(note);
				ImGui::PopStyleColor();
				UI::ItemProbe::Record(fmt::format("{}.BlenderAxisKeys.Note", prefix), true, 0, note);
			}
			else
			{
				ImGui::NewLine();
			}
			if (changed)
			{
				RunEditorCommand(context.Context, context.Commands, "preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection },
					{ "value", EditorKeymapSettings::WithField(preferences, EditorKeymapSettings::c_BlenderAxisKeysField, axisKeys) } });
			}
		}
		ImGui::PopID();
	}

	////////////////////////////////////////////////////////////////////////////////
	// KeymapWindow
	////////////////////////////////////////////////////////////////////////////////

	void KeymapWindow::Draw(EditorPanelContext& context)
	{
		if (m_OpenRequested)
		{
			UI::OpenModal(c_Popup);
			m_OpenRequested = false;
		}
		bool open = true;
		m_Open = UI::BeginModal(c_Popup, "Keyboard Shortcuts", &open);
		if (!m_Open)
			return;
		const bool editing = ImGui::IsAnyItemActive();
		const float fontSize = ImGui::GetFontSize();
		// The rest of the window's height goes to the dialog's title, buttons and padding.
		const float windowHeight = ImGui::GetMainViewport()->WorkSize.y * c_DialogHeightShare - ImGui::GetFrameHeightWithSpacing() * 4.0f;
		const ImVec2 size(fontSize * c_DialogWidthInFontSizes, std::max(fontSize * c_DialogHeightInFontSizes, windowHeight));
		UI::ItemProbe::Record("Keymap.Dialog");
		// A region of a fixed size: the dialog sizes itself to its content, which would otherwise follow the fields' widths.
		if (ImGui::BeginChild("KeymapContent", size))
		{
			DrawKeymapPresetChoice(context, "Keymap");
			ImGui::PushTextWrapPos(0.0f);
			ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
			ImGui::TextUnformatted(DescribePreset(context.Context.GetKeymap().GetPreset()));
			ImGui::PopStyleColor();
			ImGui::PopTextWrapPos();
			ImGui::Spacing();
			const float tableHeight = std::max(ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing(), fontSize * 4.0f);
			m_Table.Draw(context.Context.GetKeymap(), "Keymap", tableHeight);
		}
		ImGui::EndChild();

		ImGui::Spacing();
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(size.x - UI::DialogButtonWidth("Close"), 0.0f));
		const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
		if (UI::DialogButton("Keymap.Close", "Close", true) || (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !editing && focused))
			open = false;
		if (!open)
			ImGui::CloseCurrentPopup();
		UI::EndModal();
	}

	////////////////////////////////////////////////////////////////////////////////
	// KeymapSettingsPage
	////////////////////////////////////////////////////////////////////////////////

	void KeymapSettingsPage::Draw(EditorPanelContext& context, float width)
	{
		const EditorKeymap& keymap = context.Context.GetKeymap();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		DrawKeymapPresetChoice(context, "Preferences.Keymap");
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
		ImGui::TextUnformatted(DescribePreset(keymap.GetPreset()));
		ImGui::PopStyleColor();
		ImGui::PopTextWrapPos();

		// The conflicts of the active preset: none in the built-in presets (Editor.Keymap checks it), listed so a broken one shows.
		if (!m_ConflictsMade || m_ConflictsKeymap != &keymap || m_ConflictsVersion != keymap.GetVersion())
		{
			m_ConflictsMade = true;
			m_ConflictsKeymap = &keymap;
			m_ConflictsVersion = keymap.GetVersion();
			m_Conflicts.clear();
			for (const EditorKeymap::Conflict& conflict : keymap.FindConflicts())
			{
				if (conflict.Preset == keymap.GetPreset())
					m_Conflicts.push_back(keymap.DescribeConflict(conflict));
			}
		}
		ImGui::Spacing();
		if (m_Conflicts.empty())
		{
			ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
			ImGui::TextUnformatted("No conflicts: every key and button does one thing where it is read.");
			ImGui::PopStyleColor();
			UI::ItemProbe::Record("Preferences.Keymap.Conflicts", true, 0, "0");
		}
		else
		{
			ImGui::PushStyleColor(ImGuiCol_Text, colors.Warning);
			for (const std::string& conflict : m_Conflicts)
				ImGui::TextUnformatted(conflict.c_str());
			ImGui::PopStyleColor();
			UI::ItemProbe::Record("Preferences.Keymap.Conflicts", true, 0, std::to_string(m_Conflicts.size()));
		}
		ImGui::Spacing();
		// The rest of the page under the table's search field, so that the page itself never scrolls, and at least a dozen
		// rows: the list is what the page is for.
		const float height = std::max(ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ItemSpacing.y - ImGui::GetFrameHeightWithSpacing(),
			ImGui::GetFontSize() * c_PageTableHeightInFontSizes);
		ImGui::PushItemWidth(width);
		m_Table.Draw(keymap, "Preferences.Keymap", height);
		ImGui::PopItemWidth();
	}

}
