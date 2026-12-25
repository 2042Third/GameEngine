#include "UI/MenuFilter.h"

#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"

#include <Strata/Core/StringUtils.h>

#include <imgui_internal.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>

namespace Strata::UI
{

	namespace
	{

		constexpr float c_WidthInFontSizes = 14.0f;

		bool IsModifierKey(ImGuiKey key)
		{
			return key >= ImGuiKey_LeftCtrl && key <= ImGuiKey_RightSuper;
		}

		// The keyboard's named keys come before the gamepad's and the mouse's.
		ImGuiKey FindPressedKey()
		{
			for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_GamepadStart; key++)
			{
				if (!IsModifierKey(static_cast<ImGuiKey>(key)) && ImGui::IsKeyPressed(static_cast<ImGuiKey>(key), false))
					return static_cast<ImGuiKey>(key);
			}
			return ImGuiKey_None;
		}

		// The text without its last character, whatever its length in UTF-8.
		void RemoveCharacter(std::string& text)
		{
			while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80)
				text.pop_back();
			if (!text.empty())
				text.pop_back();
		}

		// Whether a word of the text starts with `word`. Bytes of other scripts are letters.
		bool StartsWord(std::string_view text, std::string_view word)
		{
			size_t found = text.find(word);
			while (found != std::string_view::npos)
			{
				const unsigned char before = found == 0 ? ' ' : static_cast<unsigned char>(text[found - 1]);
				const bool letter = (before >= 'a' && before <= 'z') || (before >= '0' && before <= '9') || before >= 0x80;
				if (!letter)
					return true;
				found = text.find(word, found + 1);
			}
			return false;
		}

	}

	void MenuFilter::Open()
	{
		m_Text.clear();
		m_Highlighted = 0;
		m_LastCount = 0;
		m_OpeningKey = FindPressedKey();
	}

	std::optional<int> MenuFilter::Rank(std::string_view text, std::string_view label, std::string_view group, std::string_view otherWords)
	{
		const std::string words = StringUtils::ToLower(text);
		const std::string name = StringUtils::ToLower(label);
		const std::string others = StringUtils::ToLower(group) + " " + StringUtils::ToLower(otherWords);
		int rank = 0;
		size_t start = 0;
		while (start < words.size())
		{
			const size_t end = std::min(words.find(' ', start), words.size());
			const std::string_view word = std::string_view(words).substr(start, end - start);
			if (!StartsWord(name, word))
			{
				if (StartsWord(others, word))
					rank = std::max(rank, 1);
				else if (name.find(word) != std::string::npos || others.find(word) != std::string::npos)
					rank = 2;
				else
					return std::nullopt;
			}
			start = end + 1;
		}
		return rank;
	}

	void MenuFilter::Begin(std::string_view probePrefix)
	{
		if (ImGui::IsWindowAppearing())
			Open();
		m_Probe = probePrefix;
		m_Count = 0;
		m_Enter = false;
		m_ScrollToHighlighted = false;
		ImGuiContext& imgui = *ImGui::GetCurrentContext();
		if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows))
		{
			// The letters are the menu's: no keymap action takes them, as while a text field types (KeymapInput, ImGui::Shortcut).
			imgui.PlatformImeData.WantTextInput = true;
			const bool wasFiltering = IsFiltering();
			const std::string before = m_Text;
			// Another key ends the opening key's repeats, so fast typing loses nothing.
			if (m_OpeningKey != ImGuiKey_None)
			{
				const ImGuiKey pressed = FindPressedKey();
				if (!ImGui::IsKeyDown(m_OpeningKey) || (pressed != ImGuiKey_None && pressed != m_OpeningKey))
					m_OpeningKey = ImGuiKey_None;
			}
			const KeymapInput::ListTyping typing = KeymapInput::ReadListTyping();
			if (m_OpeningKey == ImGuiKey_None)
			{
				m_Text += typing.Text;
				// A space in front would match everything, and in a menu without a text it chooses the item the keyboard is on.
				m_Text.erase(0, std::min(m_Text.find_first_not_of(' '), m_Text.size()));
			}
			if (wasFiltering)
			{
				if (typing.Erase)
					RemoveCharacter(m_Text);
				const int highlighted = m_Highlighted;
				if (typing.Down && m_Highlighted + 1 < m_LastCount)
					m_Highlighted++;
				if (typing.Up && m_Highlighted > 0)
					m_Highlighted--;
				m_ScrollToHighlighted = m_Highlighted != highlighted;
				m_Enter = typing.Choose;
			}
			if (m_Text != before)
				m_Highlighted = 0;
			if (IsFiltering() && !wasFiltering && imgui.OpenPopupStack.Size > imgui.BeginPopupStack.Size)
				ImGui::ClosePopupToLevel(imgui.BeginPopupStack.Size, true); // A submenu that was open: its items are in the list now
		}
		// Arrows, Enter and Space are the filter's while there is a text; without one they walk the menu as in every other.
		ImGuiWindow* window = ImGui::GetCurrentWindow();
		if (IsFiltering())
			window->Flags |= ImGuiWindowFlags_NoNavInputs;

		// The field: always there, so that the menu says it can be typed in and its rows stay where they are.
		const ThemeColors& colors = GetThemeColors();
		const ImGuiStyle& style = ImGui::GetStyle();
		const ImVec2 size(ImGui::GetFontSize() * c_WidthInFontSizes, ImGui::GetFrameHeight());
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const float width = std::max(size.x, ImGui::GetContentRegionAvail().x);
		const ImVec2 max(min.x + width, min.y + size.y);
		ImGui::Dummy(size);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_FrameBg), style.FrameRounding);
		const ImVec2 textPosition(min.x + style.FramePadding.x, min.y + style.FramePadding.y);
		const std::string shown = std::string(Icons::Search) + "  " + (IsFiltering() ? m_Text : "Type to search");
		drawList->PushClipRect(min, ImVec2(max.x - style.FramePadding.x, max.y), true);
		drawList->AddText(textPosition, ImGui::GetColorU32(IsFiltering() ? colors.Text : colors.TextDisabled), shown.c_str());
		if (IsFiltering())
		{
			const float caret = textPosition.x + ImGui::CalcTextSize(shown.c_str()).x + 1.0f;
			drawList->AddLine(ImVec2(caret, textPosition.y), ImVec2(caret, textPosition.y + ImGui::GetFontSize()), ImGui::GetColorU32(colors.Text));
		}
		drawList->PopClipRect();
		ItemProbe::RecordRect(m_Probe + ".Filter", min, max, true, 0, m_Text);
	}

	bool MenuFilter::Item(const char* icon, std::string_view label, std::string_view group, std::string_view otherWords, bool enabled)
	{
		m_Drawn = false;
		if (Rank(m_Text, label, group, otherWords) != m_Pass)
			return false;
		m_Drawn = true;
		const int index = m_Count++;
		const ImGuiIO& io = ImGui::GetIO();
		// One row is highlighted, the keyboard's: a mouse that rests over the menu (it opens at the pointer) takes it only by moving.
		const ImVec2 start = ImGui::GetCursorScreenPos();
		const ImVec2 end(start.x + ImGui::GetContentRegionAvail().x, start.y + ImGui::GetTextLineHeight());
		if ((io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f) && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(start, end))
			m_Highlighted = index;
		const bool highlighted = index == m_Highlighted;
		if (highlighted)
		{
			const float margin = ImGui::GetStyle().ItemSpacing.y * 0.5f;
			ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(start.x, start.y - margin), ImVec2(end.x, end.y + margin), ImGui::GetColorU32(ImGuiCol_Header));
		}
		ImGui::PushID(index);
		ImGui::PushStyleColor(ImGuiCol_HeaderHovered, WithAlpha(ImGui::GetStyleColorVec4(ImGuiCol_HeaderHovered), 0.0f));
		const std::string text = fmt::format("{}  {}", icon, label);
		const bool clicked = ImGui::MenuItem(text.c_str(), group.empty() ? nullptr : std::string(group).c_str(), false, enabled);
		ImGui::PopStyleColor();
		ImGui::PopID();
		if (highlighted && m_ScrollToHighlighted)
		{
			if (index == 0)
				ImGui::SetScrollY(0.0f); // The text typed shows above the first
			else
				ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
		}
		if (clicked)
			return true;
		if (!highlighted || !m_Enter || !enabled)
			return false;
		m_Enter = false;
		ImGui::CloseCurrentPopup();
		return true;
	}

	void MenuFilter::End()
	{
		if (IsFiltering() && m_Count == 0)
		{
			ImGui::TextDisabled("Nothing here is called that");
			ItemProbe::Record(m_Probe + ".NothingFound");
		}
		m_LastCount = m_Count;
		m_Highlighted = std::clamp(m_Highlighted, 0, std::max(m_Count - 1, 0));
	}

}
