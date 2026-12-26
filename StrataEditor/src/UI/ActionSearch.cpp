#include "UI/ActionSearch.h"

#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/SceneViewActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/EditorShell.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Core/SettingsRegistry.h>
#include <Strata/Core/StringUtils.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <utility>

namespace Strata
{

	namespace
	{

		// The popup, in text heights: as wide as a long action name with its area and keys, and this many rows at most before
		// the list scrolls.
		constexpr float c_WidthInFontSizes = 38.0f;
		constexpr int c_MaxVisibleRows = 14;
		// Its top, under the menu bar and the toolbar, in frame heights from the top of the work area.
		constexpr float c_TopInFrameHeights = 2.5f;

		bool IsKeyChord(const KeyChord& chord)
		{
			return chord.Kind == KeyChordKind::Key;
		}

		// Why an action bound only to held modifiers or the mouse cannot run from a list; empty for one a key (or nothing) runs.
		std::string GetGestureReason(const EditorKeymap& keymap, std::string_view action)
		{
			bool any = false;
			bool held = false;
			for (const std::string& preset : keymap.GetPresets())
			{
				for (const KeyChord& chord : keymap.GetChords(action, preset))
				{
					if (IsKeyChord(chord))
						return std::string();
					any = true;
					held = held || chord.Kind == KeyChordKind::Modifiers;
				}
			}
			if (!any)
				return std::string();
			return held ? "Held while you work: not run from here" : "Done with the mouse in the view: not run from here";
		}

		// Words a person looks for an action by that its name, area and id do not have: Blender's names for it, and what the
		// menu it opens holds. Lower case.
		struct OtherWords
		{
			const char* Action;
			const char* Words;
		};
		constexpr OtherWords c_OtherWords[] = {
			{ KeymapActions::c_Reveal, "unhide show hidden hide" },
			{ KeymapActions::c_Delete, "remove erase" },
			{ KeymapActions::c_Duplicate, "copy clone" },
			{ KeymapActions::c_FrameSelection, "view selected focus zoom to selection" },
			{ KeymapActions::c_FrameAll, "view all home zoom to all" },
			{ KeymapActions::c_GameCamera, "camera view look through" },
			{ KeymapActions::c_FlipPathTraced, "rendered shading cycles ray tracing reference compare" },
			{ KeymapActions::c_ModalMove, "grab translate" },
			{ KeymapActions::c_ModalRotate, "turn" },
			{ KeymapActions::c_ModalScale, "resize size" },
			{ KeymapActions::c_AddMenu, "create new object entity cube sphere plane cylinder capsule cone wedge light camera empty" },
			{ KeymapActions::c_Play, "run start game" },
			{ KeymapActions::c_OpenManual, "help documentation guide learn first hour words glossary" },
			{ KeymapActions::c_ToggleQuadView, "four split views" },
			{ KeymapActions::c_ToggleProjection, "ortho" }
		};

		int ImGuiCallback(ImGuiInputTextCallbackData* data)
		{
			// Up and Down move the highlight while the field keeps the keyboard (InputText reports them as history keys).
			if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory)
			{
				int* move = static_cast<int*>(data->UserData);
				if (data->EventKey == ImGuiKey_UpArrow)
					*move -= 1;
				else if (data->EventKey == ImGuiKey_DownArrow)
					*move += 1;
			}
			return 0;
		}

	}

	std::string ActionSearch::GetScopeReason(KeymapScope scope, const Places& places)
	{
		switch (scope)
		{
			case KeymapScope::Global:
				return std::string();
			case KeymapScope::Selection:
				return places.SceneView || places.Hierarchy ? std::string() : "Needs the Scene view or the Hierarchy";
			case KeymapScope::Viewport:
				return places.SceneView ? std::string() : "Needs the Scene view";
			case KeymapScope::ViewportFly:
				return "Only while flying in the Scene view (right drag)";
			case KeymapScope::ViewportOperation:
				return "Only while moving, turning or scaling in the Scene view";
			case KeymapScope::GameView:
			case KeymapScope::Hierarchy:
			case KeymapScope::Timeline:
			case KeymapScope::ContentBrowser:
			case KeymapScope::Graph:
			case KeymapScope::Performance:
			case KeymapScope::Inspector:
			case KeymapScope::Curve:
				return fmt::format("{}: use its key there", EditorKeymapSettings::GetScopeTitle(scope));
		}
		return std::string();
	}

	bool ActionSearch::Matches(const Entry& entry, std::string_view text)
	{
		const std::string lower = StringUtils::ToLower(std::string(text));
		size_t start = 0;
		while (start < lower.size())
		{
			size_t end = lower.find(' ', start);
			if (end == std::string::npos)
				end = lower.size();
			if (end > start && entry.Search.find(std::string_view(lower).substr(start, end - start)) == std::string::npos)
				return false;
			start = end + 1;
		}
		return true;
	}

	std::string_view ActionSearch::GetOtherWords(std::string_view action)
	{
		for (const OtherWords& words : c_OtherWords)
		{
			if (action == words.Action)
				return words.Words;
		}
		return {};
	}

	ActionSearch::RowLayout ActionSearch::LayoutRow(float width, float nameWidth, float chordsWidth, float spacing)
	{
		RowLayout layout;
		layout.ChordsMin = width - spacing - chordsWidth;
		const float nameRoom = chordsWidth > 0.0f ? layout.ChordsMin - spacing * 2.0f : width - spacing;
		layout.NameMax = std::max(0.0f, std::min(nameWidth, nameRoom));
		layout.DetailMin = layout.NameMax + spacing * 2.0f;
		layout.DetailMax = (chordsWidth > 0.0f ? layout.ChordsMin : width) - spacing * 2.0f;
		return layout;
	}

	void ActionSearch::Open(const EditorKeymap& keymap, const EditorPanelRegistry& panels, const SettingsRegistry& settings, const Places& places)
	{
		BuildEntries(keymap, panels, settings, places);
		m_Text.clear();
		m_FilteredText.clear();
		Filter();
		m_Highlighted = 0;
		m_Move = 0;
		m_OpenRequested = true;
	}

	void ActionSearch::BuildEntries(const EditorKeymap& keymap, const EditorPanelRegistry& panels, const SettingsRegistry& settings, const Places& places)
	{
		m_Entries.clear();
		m_Shown.clear();
		for (const KeymapAction& action : keymap.GetActions())
		{
			// The search itself is what is open.
			if (action.Id == KeymapActions::c_SearchActions)
				continue;
			Entry entry;
			entry.Kind = EntryKind::Action;
			entry.Id = action.Id;
			entry.Key = action.Id;
			entry.Name = action.DisplayName;
			entry.Area = EditorKeymapSettings::GetScopeTitle(action.Scope);
			for (const KeyChord& chord : keymap.GetChords(action.Id))
				entry.Chords += (entry.Chords.empty() ? "" : ", ") + chord.ToDisplayString();
			entry.Reason = GetGestureReason(keymap, action.Id);
			if (entry.Reason.empty())
				entry.Reason = GetScopeReason(action.Scope, places);
			m_Entries.push_back(std::move(entry));
		}
		for (size_t index = 0; index < panels.GetCount(); index++)
		{
			const EditorPanelDescriptor& descriptor = panels.GetDescriptor(index);
			if (descriptor.Placement != EditorPanelPlacement::Docked)
				continue;
			Entry entry;
			entry.Kind = EntryKind::Panel;
			entry.Id = descriptor.Id;
			entry.Key = "Panel." + descriptor.Id;
			entry.Name = descriptor.Title;
			entry.Area = "Panel";
			m_Entries.push_back(std::move(entry));
		}
		for (const SettingsSection& section : settings.GetAll())
		{
			if (section.Scope != SettingsScope::User)
				continue;
			Entry entry;
			entry.Kind = EntryKind::Preferences;
			entry.Id = section.Id;
			entry.Key = "Preferences." + section.Id;
			entry.Name = section.Title;
			entry.Area = "Preferences";
			m_Entries.push_back(std::move(entry));
		}
		for (Entry& entry : m_Entries)
		{
			const std::string_view other = entry.Kind == EntryKind::Action ? GetOtherWords(entry.Id) : std::string_view();
			entry.Search = StringUtils::ToLower(fmt::format("{}\n{}\n{}\n{}\n{}", entry.Name, entry.Area, entry.Id, entry.Chords, other));
			entry.LowerName = StringUtils::ToLower(entry.Name);
		}
	}

	void ActionSearch::Filter()
	{
		m_FilteredText = m_Text;
		m_Shown.clear();
		for (const Entry& entry : m_Entries)
		{
			if (Matches(entry, m_Text))
				m_Shown.push_back(&entry);
		}
		// What can run before what cannot, the entries run last first among them, then names that start with the text, then the
		// order they were made in (the keymap's, the panels', the pages').
		const std::string lower = StringUtils::ToLower(m_Text);
		const auto recentRank = [this](const Entry* entry)
		{
			const auto found = std::find(m_Recent.begin(), m_Recent.end(), entry->Key);
			return found == m_Recent.end() ? m_Recent.size() : static_cast<size_t>(found - m_Recent.begin());
		};
		const auto startsWith = [&lower](const Entry* entry) { return !lower.empty() && entry->LowerName.starts_with(lower); };
		std::stable_sort(m_Shown.begin(), m_Shown.end(), [&](const Entry* a, const Entry* b)
		{
			if (a->Reason.empty() != b->Reason.empty())
				return a->Reason.empty();
			const size_t rankA = recentRank(a);
			const size_t rankB = recentRank(b);
			if (rankA != rankB)
				return rankA < rankB;
			return startsWith(a) && !startsWith(b);
		});
		m_Highlighted = 0;
		m_Scroll = true;
	}

	void ActionSearch::Run(EditorPanelContext& context, const Entry& entry)
	{
		const auto found = std::find(m_Recent.begin(), m_Recent.end(), entry.Key);
		if (found != m_Recent.end())
			m_Recent.erase(found);
		m_Recent.insert(m_Recent.begin(), entry.Key);
		if (m_Recent.size() > c_MaxRecent)
			m_Recent.resize(c_MaxRecent);
		switch (entry.Kind)
		{
			case EntryKind::Action:
				// From the next frame, as if its key was pressed there: this popup is gone by then, so nothing waits behind it.
				KeymapInput::Trigger(entry.Id);
				break;
			case EntryKind::Panel:
				if (context.Shell)
					context.Shell->ShowPanel(entry.Id);
				break;
			case EntryKind::Preferences:
				if (context.Shell)
					context.Shell->ShowPreferencesDialog(entry.Id);
				break;
		}
	}

	void ActionSearch::Draw(EditorPanelContext& context)
	{
		if (m_OpenRequested)
		{
			ImGui::OpenPopup(c_Popup);
			m_OpenRequested = false;
			m_Focus = true;
		}
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		const float fontSize = ImGui::GetFontSize();
		const float width = std::min(fontSize * c_WidthInFontSizes, viewport->WorkSize.x);
		ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + ImGui::GetFrameHeight() * c_TopInFrameHeights),
			ImGuiCond_Always, ImVec2(0.5f, 0.0f));
		ImGui::SetNextWindowSize(ImVec2(width, 0.0f));
		m_Open = ImGui::BeginPopupModal(c_Popup, nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize
			| ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
		if (!m_Open)
			return;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		bool close = false;
		const Entry* chosen = nullptr;

		if (m_Focus)
		{
			ImGui::SetKeyboardFocusHere();
			m_Focus = false;
		}
		ImGui::SetNextItemWidth(-1.0f);
		const std::string hint = std::string(Icons::Search) + "  Search actions, panels and preferences";
		m_Move = 0;
		const bool entered = ImGui::InputTextWithHint("##Field", hint.c_str(), &m_Text,
			ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory | ImGuiInputTextFlags_AutoSelectAll, ImGuiCallback, &m_Move);
		UI::ItemProbe::Record("ActionSearch.Field", true, 0, m_Text);
		if (m_Text != m_FilteredText)
			Filter();
		const int count = static_cast<int>(m_Shown.size());
		if (m_Move != 0 && count > 0)
		{
			m_Highlighted = std::clamp(m_Highlighted + m_Move, 0, count - 1);
			m_Scroll = true;
		}
		if (entered && m_Highlighted < count && m_Shown[static_cast<size_t>(m_Highlighted)]->Reason.empty())
			chosen = m_Shown[static_cast<size_t>(m_Highlighted)];
		else if (entered)
			ImGui::SetKeyboardFocusHere(-1); // Nothing to run: the field keeps the keyboard for more typing
		if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
			close = true;

		if (count == 0)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
			ImGui::PushTextWrapPos(width - ImGui::GetStyle().WindowPadding.x);
			ImGui::TextUnformatted(c_NothingFound);
			ImGui::PopTextWrapPos();
			ImGui::PopStyleColor();
			UI::ItemProbe::Record("ActionSearch.NothingFound", true, 0, c_NothingFound);
		}
		else
		{
			const float rowHeight = ImGui::GetTextLineHeightWithSpacing();
			const float listHeight = rowHeight * static_cast<float>(std::min(count, c_MaxVisibleRows));
			if (ImGui::BeginChild("Rows", ImVec2(0.0f, listHeight)))
			{
				const float right = ImGui::GetContentRegionAvail().x;
				ImGuiListClipper clipper;
				clipper.Begin(count, rowHeight);
				if (m_Scroll)
					clipper.IncludeItemByIndex(m_Highlighted);
				while (clipper.Step())
				{
					for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
					{
						const Entry& entry = *m_Shown[static_cast<size_t>(row)];
						const bool available = entry.Reason.empty();
						ImGui::PushID(row);
						const ImVec2 start = ImGui::GetCursorScreenPos();
						UI::PushSelectionColors(row == m_Highlighted);
						if (ImGui::Selectable("##Row", row == m_Highlighted, ImGuiSelectableFlags_AllowOverlap, ImVec2(right, 0.0f)) && available)
							chosen = &entry;
						UI::PopSelectionColors();
						if (!available && ImGui::IsItemHovered())
							UI::Tooltip(entry.Reason);
						UI::ItemProbe::Record(fmt::format("ActionSearch.Row.{}", entry.Key), available, 0, entry.Chords);
						if (row == m_Highlighted && m_Scroll)
						{
							ImGui::SetScrollHereY();
							m_Scroll = false;
						}
						// The name, where it works (or why it cannot run from here) and its keys at the right, a spacing in from the
						// edge; what does not fit ends with "...".
						ImDrawList* drawList = ImGui::GetWindowDrawList();
						const ImU32 nameColor = ImGui::GetColorU32(available ? colors.Text : colors.TextDisabled);
						const ImU32 detailColor = ImGui::GetColorU32(available ? colors.TextSecondary : colors.TextDisabled);
						const float spacing = ImGui::GetStyle().ItemSpacing.x;
						const ImVec2 nameSize = ImGui::CalcTextSize(entry.Name.c_str());
						const float chordsWidth = entry.Chords.empty() ? 0.0f : ImGui::CalcTextSize(entry.Chords.c_str()).x;
						const RowLayout layout = LayoutRow(right, nameSize.x, chordsWidth, spacing);
						const float textHeight = ImGui::GetTextLineHeight();
						ImGui::PushStyleColor(ImGuiCol_Text, nameColor);
						ImGui::RenderTextEllipsis(drawList, start, ImVec2(start.x + layout.NameMax, start.y + textHeight), start.x + layout.NameMax,
							entry.Name.c_str(), nullptr, &nameSize);
						ImGui::PopStyleColor();
						const std::string& detail = available ? entry.Area : entry.Reason;
						if (layout.DetailMax > layout.DetailMin && !detail.empty())
						{
							ImGui::PushStyleColor(ImGuiCol_Text, detailColor);
							ImGui::RenderTextEllipsis(drawList, ImVec2(start.x + layout.DetailMin, start.y), ImVec2(start.x + layout.DetailMax, start.y + textHeight),
								start.x + layout.DetailMax, detail.c_str(), nullptr, nullptr);
							ImGui::PopStyleColor();
						}
						if (!entry.Chords.empty())
							drawList->AddText(ImVec2(start.x + layout.ChordsMin, start.y), detailColor, entry.Chords.c_str());
						// Where the name and the keys went: the name's text "cut" when it ends with "...".
						UI::ItemProbe::RecordRect(fmt::format("ActionSearch.Name.{}", entry.Key), start, ImVec2(start.x + layout.NameMax, start.y + textHeight),
							true, 0, layout.NameMax < nameSize.x ? "cut" : "");
						if (!entry.Chords.empty())
						{
							UI::ItemProbe::RecordRect(fmt::format("ActionSearch.Keys.{}", entry.Key), ImVec2(start.x + layout.ChordsMin, start.y),
								ImVec2(start.x + layout.ChordsMin + chordsWidth, start.y + textHeight));
						}
						ImGui::PopID();
					}
				}
			}
			ImGui::EndChild();
		}

		// A click outside closes the search, as a menu's does.
		if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
			close = true;
		if (chosen)
		{
			Run(context, *chosen);
			close = true;
		}
		if (close)
			ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
		if (close)
			m_Open = false;
	}

}
