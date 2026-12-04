#include "UI/KeymapWindow.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymap.h"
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

		// The table's columns and the dialog, in text heights.
		constexpr float c_AreaColumnInFontSizes = 12.0f;
		constexpr float c_ChordsColumnInFontSizes = 14.0f;
		constexpr float c_DialogWidthInFontSizes = 44.0f;
		constexpr float c_DialogHeightInFontSizes = 28.0f;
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
		if (m_Made && m_Keymap == &keymap && m_Version == keymap.GetVersion() && m_RowsSearch == m_Search)
			return;
		m_Made = true;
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
			ImGui::TableSetupColumn("Where", ImGuiTableColumnFlags_WidthFixed, fontSize * c_AreaColumnInFontSizes);
			ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Keys", ImGuiTableColumnFlags_WidthFixed, fontSize * c_ChordsColumnInFontSizes);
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
					ImGui::TextUnformatted(binding.Name.c_str());
					ImGui::SetItemTooltip("%s", binding.Id.c_str());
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
			// The person's preference: the editor applies it to its keymap as the preferences change.
			if (!chosen.empty())
			{
				RunEditorCommand(context.Context, context.Commands, "preferences.set",
					{ { "section", EditorKeymapSettings::c_SettingsSection }, { "value", { { EditorKeymapSettings::c_PresetField, chosen } } } });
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
		const ImVec2 size(fontSize * c_DialogWidthInFontSizes, fontSize * c_DialogHeightInFontSizes);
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
		// The rest of the page, and at least a dozen rows: the list is what the page is for.
		const float height = std::max(ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ItemSpacing.y, ImGui::GetFontSize() * c_PageTableHeightInFontSizes);
		ImGui::PushItemWidth(width);
		m_Table.Draw(keymap, "Preferences.Keymap", height);
		ImGui::PopItemWidth();
	}

}
