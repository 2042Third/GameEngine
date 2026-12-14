#include "UI/PreferencesDialog.h"

#include "UI/ItemProbe.h"
#include "UI/Widgets.h"

#include <imgui.h>

#include <algorithm>

namespace Strata
{

	namespace
	{

		// The dialog's content at least, in text heights: room for the list of pages and a page of fields.
		constexpr float c_MinWidthInFontSizes = 46.0f;
		constexpr float c_MinHeightInFontSizes = 26.0f;
		// It opens this large, within these parts of the window: the Keymap page's table shows a few dozen rows, its names
		// whole. The person resizes it from its edges.
		constexpr float c_WidthInFontSizes = 64.0f;
		constexpr float c_HeightInFontSizes = 46.0f;
		constexpr float c_WindowWidthShare = 0.8f;
		constexpr float c_WindowHeightShare = 0.85f;

	}

	void PreferencesDialog::Open(const std::string& section)
	{
		if (!section.empty())
			m_Browser.Select(section);
		// Opening again starts from the preferences as they are: a command typed but not applied before the dialog closed is
		// gone, and the editors on the machine are looked for again.
		if (!m_Open)
			m_Browser.DiscardPage();
		m_OpenRequested = true;
	}

	void PreferencesDialog::Draw(EditorPanelContext& context, const EditorSettingsPageRegistry& pages)
	{
		if (m_OpenRequested)
		{
			UI::OpenModal(c_Popup);
			m_OpenRequested = false;
		}
		bool open = true;
		const float fontSize = ImGui::GetFontSize();
		const ImGuiStyle& style = ImGui::GetStyle();
		const ImVec2 work = ImGui::GetMainViewport()->WorkSize;
		// The window's size around the content: its padding (doubled by modals) and the title.
		const ImVec2 frame(style.WindowPadding.x * 4.0f, style.WindowPadding.y * 4.0f + ImGui::GetFrameHeightWithSpacing() * 2.0f);
		const ImVec2 minimum(fontSize * c_MinWidthInFontSizes + frame.x, fontSize * c_MinHeightInFontSizes + frame.y);
		const ImVec2 size(std::max(minimum.x, std::min(fontSize * c_WidthInFontSizes + frame.x, work.x * c_WindowWidthShare)),
			std::max(minimum.y, std::min(fontSize * c_HeightInFontSizes + frame.y, work.y * c_WindowHeightShare)));
		const ImVec2 kept = m_Width > 0.0f && m_Height > 0.0f ? ImVec2(m_Width, m_Height) : size;
		m_Open = UI::BeginResizableModal(c_Popup, "Preferences", &open, kept, minimum);
		if (!m_Open)
			return;
		const ImVec2 shown = ImGui::GetWindowSize();
		m_Width = shown.x;
		m_Height = shown.y;
		// Escape leaves a field first, then closes the dialog.
		const bool editing = ImGui::IsAnyItemActive();
		UI::ItemProbe::Record("Preferences.Dialog");
		// The pages take what the dialog has, less the line of the Close button.
		const ImVec2 available = ImGui::GetContentRegionAvail();
		const ImVec2 pageSize(std::max(available.x, 1.0f), std::max(available.y - ImGui::GetFrameHeight() - style.ItemSpacing.y * 2.0f, fontSize));
		m_Browser.Draw(context, pages, pageSize);

		ImGui::Spacing();
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(pageSize.x - UI::DialogButtonWidth("Close"), 0.0f));
		const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
		if (UI::DialogButton("Preferences.Close", "Close", true) || (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !editing && focused))
			open = false;
		if (!open)
			ImGui::CloseCurrentPopup();
		UI::EndModal();
	}

}
