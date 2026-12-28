#include "UI/Widgets.h"

#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"

#include <Strata/Core/Assert.h>
#include <Strata/ImGui/ImGuiRenderer.h>
#include <Strata/Renderer/Texture.h>

#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata::UI
{

	namespace
	{

		// Dialog buttons are at least this many text heights wide, so a row of them looks even.
		constexpr float c_DialogButtonWidthInFontSizes = 7.0f;
		// Action buttons are this many frame heights tall.
		constexpr float c_ActionButtonHeightInFrames = 1.6f;
		// Below this size (in pixels) the brand mark keeps three bands, like its 16 pixel icon.
		constexpr float c_BrandMarkDetailSize = 24.0f;
		// The side of a legend's color swatches, in text heights.
		constexpr float c_LegendSwatchInFontSizes = 0.7f;

		void ShowTooltip(const char* tooltip)
		{
			if (tooltip && *tooltip && IsTooltipDue())
				Tooltip(tooltip);
		}

		// The strip the chips drawn now belong to (ChipStrip), if any.
		ChipStrip* s_ChipStrip = nullptr;

		// The factor ImGui applies to font sizes (UI scale and main scale), for text drawn at an explicit size.
		float GetFontScale()
		{
			const ImGuiStyle& style = ImGui::GetStyle();
			return style.FontScaleMain * style.FontScaleDpi;
		}

		// A color for the draw list: faded like ImGui's items while disabled, unless it must stay vivid.
		ImU32 ToDrawColor(const ImVec4& color, bool vivid = false)
		{
			return vivid ? ImGui::ColorConvertFloat4ToU32(color) : ImGui::GetColorU32(color);
		}

		void AddText(ImDrawList* drawList, const ImVec2& position, const ImVec4& color, std::string_view text, bool vivid = false)
		{
			drawList->AddText(position, ToDrawColor(color, vivid), text.data(), text.data() + text.size());
		}

		// Draws the slots side by side from `position`.
		void AddSlottedText(ImDrawList* drawList, ImVec2 position, const ImVec4& color, std::span<const TextSlot> slots)
		{
			for (const TextSlot& slot : slots)
			{
				const float textWidth = ImGui::CalcTextSize(slot.Text.data(), slot.Text.data() + slot.Text.size()).x;
				const float width = std::max(slot.Width, textWidth);
				const ImVec2 textPosition(position.x + (slot.AlignRight ? width - textWidth : 0.0f), position.y);
				AddText(drawList, textPosition, color, slot.Text);
				if (!slot.ProbeKey.empty())
				{
					ItemProbe::RecordRect(slot.ProbeKey, textPosition, ImVec2(textPosition.x + textWidth, textPosition.y + ImGui::GetFontSize()), true, ToColorU32(color),
						slot.Text);
				}
				position.x += width;
			}
		}

		std::string JoinSlots(std::span<const TextSlot> slots)
		{
			std::string text;
			for (const TextSlot& slot : slots)
				text += slot.Text;
			return text;
		}

		bool DrawButton(const char* id, const char* icon, const char* label, const char* tooltip, const ButtonStyle& style)
		{
			const ImGuiStyle& imguiStyle = ImGui::GetStyle();
			const ThemeColors& colors = GetThemeColors();
			const float height = ImGui::GetFrameHeight();
			const bool hasLabel = label && *label;
			const ImVec2 iconSize = ImGui::CalcTextSize(icon);
			const float width = GetToolbarButtonWidth(icon, label);

			ImGui::BeginDisabled(!style.Enabled);
			const bool pressed = ImGui::InvisibleButton(id, ImVec2(width, height));
			const bool hovered = ImGui::IsItemHovered();
			const bool held = ImGui::IsItemActive();
			const ImVec2 min = ImGui::GetItemRectMin();
			const ImVec2 max = ImGui::GetItemRectMax();

			ImVec4 background = WithAlpha(colors.Control, 0.0f);
			ImVec4 foreground = colors.Text;
			const ImVec4 tint = style.ActiveColor.value_or(colors.Accent);
			if (style.Primary)
			{
				background = held ? colors.AccentActive : (hovered ? colors.AccentHover : colors.Accent);
				foreground = colors.TextOnAccent;
			}
			else if (style.Active)
			{
				background = WithAlpha(tint, held ? 0.34f : (hovered ? 0.26f : 0.18f));
				foreground = tint;
			}
			else if (held)
			{
				background = colors.Border;
			}
			else if (hovered)
			{
				background = colors.Control;
			}

			// An active state stays vivid while the button cannot be clicked (e.g. Play while playing): it shows a state.
			const bool vivid = style.Active && !style.Enabled;
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			if (background.w > 0.0f)
				drawList->AddRectFilled(min, max, ToDrawColor(background, vivid), imguiStyle.FrameRounding);
			const float textY = min.y + (height - ImGui::GetFontSize()) * 0.5f;
			if (hasLabel)
			{
				const float iconX = min.x + imguiStyle.FramePadding.x;
				AddText(drawList, ImVec2(iconX, textY), foreground, icon, vivid);
				AddText(drawList, ImVec2(iconX + iconSize.x + imguiStyle.ItemInnerSpacing.x, textY), style.Primary ? foreground : colors.Text, label, vivid);
			}
			else
			{
				AddText(drawList, ImVec2(min.x + (width - iconSize.x) * 0.5f, textY), foreground, icon, vivid);
			}
			ImGui::RenderNavCursor(ImRect(min, max), ImGui::GetItemID());
			ImGui::EndDisabled();

			ShowTooltip(tooltip);
			ItemProbe::Record(id, style.Enabled, style.Active ? ToColorU32(tint) : 0);
			return pressed;
		}

		bool DrawChip(const char* id, const char* icon, const char* label, const char* tooltip, bool on, bool inEffect = true)
		{
			const ImGuiStyle& style = ImGui::GetStyle();
			const ThemeColors& colors = GetThemeColors();
			const float height = ImGui::GetFrameHeight();
			const bool hasLabel = label && *label;
			const float labeledWidth = ChipWidth(icon, label);
			const float iconWidth = ChipWidth(icon, nullptr);
			const bool showLabel = hasLabel && !(s_ChipStrip && s_ChipStrip->NextIsIcon(labeledWidth, iconWidth));
			const ImVec2 iconSize = ImGui::CalcTextSize(icon);
			const float width = showLabel || !hasLabel ? labeledWidth : iconWidth;

			// Chips lie over what their window shows: a click on one leaves the focus where it was, so that a chip over the
			// game view does not hand the game the input.
			const bool pressed = ImGui::InvisibleButton(id, ImVec2(width, height), ImGuiButtonFlags_NoFocus | ImGuiButtonFlags_NoNavFocus);
			const bool hovered = ImGui::IsItemHovered();
			const bool held = ImGui::IsItemActive();
			// Inside ImGui::BeginDisabled the chip is drawn faded (the theme's colors take the style's alpha) and not clickable.
			const bool enabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) == 0;
			const ImVec2 min = ImGui::GetItemRectMin();
			const ImVec2 max = ImGui::GetItemRectMax();

			// Chips sit on the viewport image: their surfaces are translucent but dark enough for any scene behind them.
			ImVec4 background = colors.Overlay;
			ImVec4 border = WithAlpha(colors.Border, 0.8f);
			ImVec4 iconColor = colors.TextSecondary;
			ImVec4 labelColor = hovered ? colors.Text : colors.TextSecondary;
			if (on && inEffect)
			{
				background = WithAlpha(colors.AccentMuted, held ? 1.0f : (hovered ? 0.95f : 0.85f));
				border = WithAlpha(colors.Accent, 0.6f);
				iconColor = colors.Accent;
				labelColor = colors.Text;
			}
			else if (on)
			{
				// On, but waiting for something to do: the surface of an idle chip, the outline and a quiet icon of an on one.
				background = held ? colors.Control : (hovered ? WithAlpha(colors.Raised, 0.92f) : colors.Overlay);
				border = WithAlpha(colors.Accent, 0.6f);
				iconColor = WithAlpha(colors.Accent, 0.55f);
			}
			else if (held)
			{
				background = colors.Control;
			}
			else if (hovered)
			{
				background = WithAlpha(colors.Raised, 0.92f);
			}

			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const float rounding = height * 0.5f;
			drawList->AddRectFilled(min, max, ToDrawColor(background), rounding);
			drawList->AddRect(min, max, ToDrawColor(border), rounding);
			const float textY = min.y + (height - ImGui::GetFontSize()) * 0.5f;
			const float iconX = min.x + style.FramePadding.x;
			AddText(drawList, ImVec2(iconX, textY), iconColor, icon);
			if (showLabel)
				AddText(drawList, ImVec2(iconX + iconSize.x + style.ItemInnerSpacing.x, textY), labelColor, label);
			ImGui::RenderNavCursor(ImRect(min, max), ImGui::GetItemID());

			if (hasLabel && !showLabel && IsTooltipDue())
				Tooltip(tooltip && *tooltip ? fmt::format("{}\n{}", label, tooltip) : std::string(label));
			else
				ShowTooltip(tooltip);
			ItemProbe::Record(id, enabled, ToColorU32(iconColor), hasLabel ? std::string_view(label) : std::string_view());
			return pressed;
		}

	}

	bool IsTooltipDue()
	{
		return ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled);
	}

	void Tooltip(std::string_view text)
	{
		if (text.empty())
			return;
		// ImGui::SetTooltip's window, which replaces a tooltip shown earlier in the frame.
		if (!ImGui::BeginTooltipEx(ImGuiTooltipFlags_OverridePrevious, ImGuiWindowFlags_None))
			return;
		ImGui::PushTextWrapPos(ImGui::GetFontSize() * c_TooltipWrapInFontSizes);
		ImGui::TextUnformatted(text.data(), text.data() + text.size());
		ImGui::PopTextWrapPos();
		ImGui::EndTooltip();
	}

	void Tooltip(const char* text)
	{
		Tooltip(text ? std::string_view(text) : std::string_view());
	}

	void ItemTooltip(std::string_view text)
	{
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
			Tooltip(text);
	}

	void ItemTooltip(const char* text)
	{
		ItemTooltip(text ? std::string_view(text) : std::string_view());
	}

	bool BeginTooltip()
	{
		if (!ImGui::BeginTooltip())
			return false;
		ImGui::PushTextWrapPos(ImGui::GetFontSize() * c_TooltipWrapInFontSizes);
		return true;
	}

	void EndTooltip()
	{
		ImGui::PopTextWrapPos();
		ImGui::EndTooltip();
	}

	bool IconButton(const char* id, const char* icon, const char* tooltip, bool enabled)
	{
		ButtonStyle style;
		style.Enabled = enabled;
		return DrawButton(id, icon, nullptr, tooltip, style);
	}

	bool ToolbarButton(const char* id, const char* icon, const char* label, const char* tooltip, const ButtonStyle& style)
	{
		return DrawButton(id, icon, label, tooltip, style);
	}

	float GetToolbarButtonWidth(const char* icon, const char* label)
	{
		if (!label || !*label)
			return ImGui::GetFrameHeight();
		const ImGuiStyle& style = ImGui::GetStyle();
		return style.FramePadding.x * 2.0f + ImGui::CalcTextSize(icon).x + style.ItemInnerSpacing.x + ImGui::CalcTextSize(label).x;
	}

	ChipStrip::ChipStrip(ChipStripState& state, float available)
		: m_State(state), m_Available(available), m_Start(ImGui::GetCursorScreenPos())
	{
		ST_CORE_ASSERT(!s_ChipStrip, "Chip strips do not nest");
		s_ChipStrip = this;
	}

	ChipStrip::~ChipStrip()
	{
		s_ChipStrip = nullptr;
		// The chips the next frame draws as icons: from the last one back, as few as make the strip fit.
		m_State.Widths.resize(m_Count);
		const float spacing = ImGui::GetStyle().ItemSpacing.x;
		float width = m_Count > 0 ? spacing * static_cast<float>(m_Count - 1) : 0.0f;
		for (const auto& [labeled, icon] : m_State.Widths)
			width += labeled;
		size_t firstIcon = m_Count;
		while (firstIcon > 0 && width > m_Available)
		{
			firstIcon--;
			width -= m_State.Widths[firstIcon].first - m_State.Widths[firstIcon].second;
		}
		m_State.FirstIcon = firstIcon < m_Count ? firstIcon : SIZE_MAX;

		// When even the icons do not fit, the chips that would pass the strip's width start rows under it.
		m_State.RowStarts.clear();
		float rowWidth = 0.0f;
		for (size_t index = 0; index < m_Count; index++)
		{
			const float chipWidth = index >= firstIcon ? m_State.Widths[index].second : m_State.Widths[index].first;
			if (rowWidth > 0.0f && rowWidth + spacing + chipWidth > m_Available)
			{
				m_State.RowStarts.push_back(index);
				rowWidth = chipWidth;
			}
			else
			{
				rowWidth += (rowWidth > 0.0f ? spacing : 0.0f) + chipWidth;
			}
		}
		m_State.Rows = static_cast<uint32_t>(m_State.RowStarts.size()) + 1;
	}

	bool ChipStrip::NextIsIcon(float labeledWidth, float iconWidth)
	{
		const size_t index = m_Count++;
		if (m_State.Widths.size() < m_Count)
			m_State.Widths.resize(m_Count);
		m_State.Widths[index] = { labeledWidth, iconWidth };
		// The previous frame's rows: a chip that starts one goes to its left end, under the row before.
		if (m_NextRowStart < m_State.RowStarts.size() && m_State.RowStarts[m_NextRowStart] == index)
		{
			m_NextRowStart++;
			m_Row++;
			const ImGuiStyle& style = ImGui::GetStyle();
			ImGui::SetCursorScreenPos(ImVec2(m_Start.x, m_Start.y + static_cast<float>(m_Row) * (ImGui::GetFrameHeight() + style.ItemSpacing.y)));
			// The chip starts a line of the window: a SameLine before it (the strip's chips are drawn one beside the other)
			// would keep the row above as the line, and the next chip's SameLine would go back to it.
			ImGui::GetCurrentWindow()->DC.IsSameLine = false;
		}
		return index >= m_State.FirstIcon;
	}

	float ChipWidth(const char* icon, const char* label)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const bool hasLabel = label && *label;
		return style.FramePadding.x * 2.0f + ImGui::CalcTextSize(icon).x + (hasLabel ? style.ItemInnerSpacing.x + ImGui::CalcTextSize(label).x : 0.0f);
	}

	bool Chip(const char* id, const char* icon, const char* label, const char* tooltip)
	{
		return DrawChip(id, icon, label, tooltip, false);
	}

	bool ToggleChip(const char* id, const char* icon, const char* label, bool* value, const char* tooltip, bool inEffect)
	{
		if (!DrawChip(id, icon, label, tooltip, *value, inEffect))
			return false;
		*value = !*value;
		return true;
	}

	float CalcPillWidth(const char* icon, std::string_view text)
	{
		const TextSlot slot { text };
		return CalcPillWidth(icon, std::span<const TextSlot>(&slot, 1));
	}

	bool Pill(const char* id, const char* icon, std::string_view text, const ImVec4& color, const char* tooltip)
	{
		const TextSlot slot { text };
		return Pill(id, icon, std::span<const TextSlot>(&slot, 1), color, tooltip);
	}

	float CalcDigitsWidth(std::string_view pattern)
	{
		// The pattern with each digit in every digit's place, measured whole as it would be drawn: the widest of them. A digit
		// measured alone would not do, as a text's width is rounded up to whole pixels once, not per character ("4" and "0"
		// both round to 7 pixels where "4444" is a pixel wider than "0000").
		std::string text(pattern);
		float widest = 0.0f;
		for (char digit = '0'; digit <= '9'; digit++)
		{
			for (size_t index = 0; index < pattern.size(); index++)
			{
				if (pattern[index] == '0')
					text[index] = digit;
			}
			widest = std::max(widest, ImGui::CalcTextSize(text.data(), text.data() + text.size()).x);
		}
		return widest;
	}

	float CalcCountWidth(uint64_t largest)
	{
		size_t digits = 1;
		for (uint64_t rest = largest / 10; rest > 0; rest /= 10)
			digits++;
		return CalcDigitsWidth(std::string(digits, '0'));
	}

	float CalcTextSlotsWidth(std::span<const TextSlot> slots)
	{
		float width = 0.0f;
		for (const TextSlot& slot : slots)
			width += std::max(slot.Width, ImGui::CalcTextSize(slot.Text.data(), slot.Text.data() + slot.Text.size()).x);
		return width;
	}

	void SlottedText(std::span<const TextSlot> slots, const ImVec4& color)
	{
		// As ImGui::Text places a line: on the line's text baseline (AlignTextToFramePadding), one item as wide as the slots.
		ImGuiWindow* window = ImGui::GetCurrentWindow();
		if (window->SkipItems)
			return;
		const ImVec2 position(window->DC.CursorPos.x, window->DC.CursorPos.y + window->DC.CurrLineTextBaseOffset);
		const ImVec2 size(CalcTextSlotsWidth(slots), ImGui::GetTextLineHeight());
		const ImRect bounds(position, ImVec2(position.x + size.x, position.y + size.y));
		ImGui::ItemSize(size, 0.0f);
		if (!ImGui::ItemAdd(bounds, 0))
			return;
		AddSlottedText(window->DrawList, position, color, slots);
	}

	float CalcPillWidth(const char* icon, std::span<const TextSlot> slots, float iconWidth)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		return style.FramePadding.x * 2.0f + std::max(iconWidth, ImGui::CalcTextSize(icon).x) + style.ItemInnerSpacing.x + CalcTextSlotsWidth(slots);
	}

	bool Pill(const char* id, const char* icon, std::span<const TextSlot> slots, const ImVec4& color, const char* tooltip, float iconWidth)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const float height = ImGui::GetFrameHeight();
		const float iconTextWidth = ImGui::CalcTextSize(icon).x;
		const float iconSlot = std::max(iconWidth, iconTextWidth);
		const float width = CalcPillWidth(icon, slots, iconWidth);

		const bool pressed = ImGui::InvisibleButton(id, ImVec2(width, height));
		const bool hovered = ImGui::IsItemHovered();
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();

		// Slimmer than a button: the pill is inset in its line.
		const float inset = style.FramePadding.y * 0.5f;
		const ImVec2 pillMin(min.x, min.y + inset);
		const ImVec2 pillMax(max.x, max.y - inset);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(pillMin, pillMax, ToDrawColor(WithAlpha(color, hovered ? 0.24f : 0.13f)), (pillMax.y - pillMin.y) * 0.5f);
		const float textY = min.y + (height - ImGui::GetFontSize()) * 0.5f;
		const float iconX = min.x + style.FramePadding.x;
		AddText(drawList, ImVec2(iconX + (iconSlot - iconTextWidth) * 0.5f, textY), color, icon);
		AddSlottedText(drawList, ImVec2(iconX + iconSlot + style.ItemInnerSpacing.x, textY), color, slots);

		ShowTooltip(tooltip);
		ItemProbe::Record(id, true, ToColorU32(color), JoinSlots(slots));
		return pressed;
	}

	void Banner(const char* id, const char* icon, std::string_view text, const ImVec4& color)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const ThemeColors& colors = GetThemeColors();
		const float width = std::max(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight());
		const ImVec2 padding = style.FramePadding;
		const float iconWidth = ImGui::CalcTextSize(icon).x;
		const float textX = padding.x + iconWidth + style.ItemInnerSpacing.x;
		const float wrapWidth = std::max(width - textX - padding.x, 1.0f);
		const ImVec2 textSize = ImGui::CalcTextSize(text.data(), text.data() + text.size(), false, wrapWidth);
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const ImVec2 size(width, std::max(textSize.y, ImGui::GetFontSize()) + padding.y * 2.0f);
		ImGui::Dummy(size);
		const ImVec2 max(min.x + size.x, min.y + size.y);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, ToDrawColor(WithAlpha(color, 0.14f)), style.FrameRounding);
		drawList->AddRect(min, max, ToDrawColor(WithAlpha(color, 0.45f)), style.FrameRounding);
		AddText(drawList, ImVec2(min.x + padding.x, min.y + padding.y), color, icon);
		drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(min.x + textX, min.y + padding.y), ToDrawColor(colors.Text), text.data(),
			text.data() + text.size(), wrapWidth);
		ItemProbe::Record(id, true, ToColorU32(color), text);
	}

	void CenteredText(const char* id, std::string_view text, const ImVec4& color)
	{
		const float width = std::max(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize());
		ImFont* font = ImGui::GetFont();
		const float size = ImGui::GetFontSize();
		const char* begin = text.data();
		const char* const end = text.data() + text.size();
		ImGui::BeginGroup();
		ImGui::PushStyleColor(ImGuiCol_Text, color);
		// The probe's rectangle is the lines' (a group's starts at the left edge, whatever its lines' centering).
		ImVec2 linesMin(FLT_MAX, FLT_MAX);
		ImVec2 linesMax(-FLT_MAX, -FLT_MAX);
		while (begin < end)
		{
			// A line ends where the font wraps it or at a line break.
			const char* lineEnd = font->CalcWordWrapPosition(size, begin, end, width);
			if (lineEnd <= begin)
			{
				// A word wider than the line: one character (with its UTF-8 continuation bytes) at least.
				lineEnd = begin + 1;
				while (lineEnd < end && (static_cast<unsigned char>(*lineEnd) & 0xC0) == 0x80)
					lineEnd++;
			}
			const char* lineBreak = std::find(begin, lineEnd, '\n');
			const char* next = lineBreak != lineEnd ? lineBreak + 1 : lineEnd;
			lineEnd = lineBreak;
			const char* trimmed = lineEnd;
			while (trimmed > begin && trimmed[-1] == ' ')
				trimmed--;
			const float lineWidth = ImGui::CalcTextSize(begin, trimmed).x;
			ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max((width - lineWidth) * 0.5f, 0.0f));
			ImGui::TextUnformatted(begin, trimmed);
			linesMin = ImMin(linesMin, ImGui::GetItemRectMin());
			linesMax = ImMax(linesMax, ImGui::GetItemRectMax());
			// The spaces the line was wrapped at belong to no line.
			begin = next;
			while (begin < end && *begin == ' ')
				begin++;
		}
		ImGui::PopStyleColor();
		ImGui::EndGroup();
		if (linesMin.x <= linesMax.x)
			ItemProbe::RecordRect(id, linesMin, linesMax, true, 0, text);
		else
			ItemProbe::Record(id, true, 0, text);
	}

	bool SearchField(const char* id, std::string& text, const char* hint, float width, const char* tooltip, bool reload)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		ImGui::PushID(id);
		// An active text field keeps its own copy of the text and writes it back every frame; it reads the caller's again only
		// when asked to, before it is drawn.
		if (reload)
		{
			if (ImGuiInputTextState* state = ImGui::GetInputTextState(ImGui::GetID("##Search")))
				state->ReloadUserBufAndMoveToEnd();
		}
		const float clearWidth = text.empty() ? 0.0f : ImGui::GetFrameHeight() + style.ItemInnerSpacing.x;
		const float fieldWidth = (width < 0.0f ? ImGui::GetContentRegionAvail().x : width) - clearWidth;
		ImGui::SetNextItemWidth(std::max(fieldWidth, ImGui::GetFrameHeight()));
		const std::string fullHint = std::string(Icons::Search) + "  " + (hint ? hint : "");
		bool changed = ImGui::InputTextWithHint("##Search", fullHint.c_str(), &text);
		ShowTooltip(tooltip);
		ItemProbe::Record(id);
		if (!text.empty())
		{
			ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
			const std::string clearId = std::string(id) + ".Clear";
			if (IconButton(clearId.c_str(), Icons::X, "Clear the search"))
			{
				text.clear();
				changed = true;
			}
		}
		ImGui::PopID();
		return changed;
	}

	void PushSelectionColors(bool selected)
	{
		// Always one color, so the pop does not depend on the row.
		const ImVec4 hovered = selected ? GetThemeColors().SelectionHovered : ImGui::GetStyleColorVec4(ImGuiCol_HeaderHovered);
		ImGui::PushStyleColor(ImGuiCol_HeaderHovered, hovered);
	}

	void PopSelectionColors()
	{
		ImGui::PopStyleColor();
	}

	bool SectionHeader(const char* id, const char* label, ImGuiTreeNodeFlags flags, std::string_view summary)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const ThemeColors& colors = GetThemeColors();
		ImGui::PushStyleColor(ImGuiCol_Header, colors.Raised);
		ImGui::PushStyleColor(ImGuiCol_HeaderHovered, colors.Control);
		ImGui::PushStyleColor(ImGuiCol_HeaderActive, colors.Border);
		PushFont(EditorFont::SemiBold);
		ImGui::PushID(id);
		const bool open = ImGui::CollapsingHeader(label, flags);
		ImGui::PopID();
		// Where the label ends, for a summary: the arrow and the label after the frame's padding (CollapsingHeader's layout).
		const float labelEnd = summary.empty() ? 0.0f
			: ImGui::GetItemRectMin().x + style.FramePadding.x * 3.0f + ImGui::GetFontSize() + ImGui::CalcTextSize(label, nullptr, true).x;
		ImGui::PopFont();
		ImGui::PopStyleColor(3);
		if (!summary.empty())
		{
			// At the right end, in the regular font; cut with an ellipsis where it would reach the label.
			const ImVec2 min = ImGui::GetItemRectMin();
			const ImVec2 max = ImGui::GetItemRectMax();
			const float right = max.x - style.FramePadding.x;
			const float left = std::max(labelEnd + style.ItemSpacing.x * 2.0f, right - ImGui::CalcTextSize(summary.data(), summary.data() + summary.size()).x);
			const float y = min.y + (max.y - min.y - ImGui::GetFontSize()) * 0.5f;
			if (right > left)
			{
				ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
				ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), ImVec2(left, y), ImVec2(right, y + ImGui::GetFontSize()), right, summary.data(),
					summary.data() + summary.size(), nullptr);
				ImGui::PopStyleColor();
			}
		}
		ItemProbe::Record(id, true, 0, summary);
		return open;
	}

	void Heading(std::string_view text, TextSize size)
	{
		PushFont(EditorFont::SemiBold, size);
		ImGui::TextUnformatted(text.data(), text.data() + text.size());
		ImGui::PopFont();
	}

	namespace
	{

		// A card's picture (CardPicture) is this many font sizes tall, and at most this share of the card's content wide.
		constexpr float c_CardPictureHeightInFontSizes = 4.5f;
		constexpr float c_CardPictureMaxShare = 0.45f;

		// Where a card's picture goes: from the content's top left, as tall as the font makes it whatever the card's width (a
		// wide card does not get a huge picture), narrower cards making it smaller.
		ImVec2 GetCardPictureSize(float width, const CardPicture& picture)
		{
			const float aspect = std::max(picture.Aspect, 0.1f);
			const float contentWidth = std::max(width - ImGui::GetStyle().WindowPadding.x * 2.0f, 1.0f);
			const float pictureWidth = std::floor(std::min(ImGui::GetFontSize() * c_CardPictureHeightInFontSizes * aspect, contentWidth * c_CardPictureMaxShare));
			return ImVec2(pictureWidth, std::round(pictureWidth / aspect));
		}

	}

	bool Card(const char* id, const char* icon, std::string_view title, std::string_view description, const ImVec2& size, bool selected,
		const CardPicture* picture)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const ThemeColors& colors = GetThemeColors();
		const bool pressed = ImGui::InvisibleButton(id, size);
		const bool hovered = ImGui::IsItemHovered();
		const bool held = ImGui::IsItemActive();
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();

		ImVec4 background = colors.Raised;
		ImVec4 border = colors.Border;
		if (selected)
		{
			background = WithAlpha(colors.AccentMuted, 0.6f);
			border = colors.Accent;
		}
		else if (held)
		{
			background = colors.Border;
		}
		else if (hovered)
		{
			background = colors.Control;
			border = colors.TextDisabled;
		}
		const float rounding = style.FrameRounding * 2.0f;
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, ToDrawColor(background), rounding);
		drawList->AddRect(min, max, ToDrawColor(border), rounding);

		const float fontScale = GetFontScale();
		const ImVec2 padding = style.WindowPadding;
		float textLeft = min.x + padding.x;
		float y = min.y + padding.y;
		drawList->PushClipRect(min, max, true);
		const float iconSize = GetTextSize(TextSize::Display) * fontScale;
		if (picture)
		{
			const ImVec2 pictureSize = GetCardPictureSize(size.x, *picture);
			const ImVec2 pictureMin(min.x + padding.x, min.y + padding.y);
			const ImVec2 pictureMax(pictureMin.x + pictureSize.x, pictureMin.y + pictureSize.y);
			if (picture->Texture)
			{
				// Display colors, drawn as they are (ImGuiTextureDisplay::Direct).
				drawList->AddImage(picture->Texture, pictureMin, pictureMax);
			}
			else
			{
				drawList->AddRectFilled(pictureMin, pictureMax, ToDrawColor(colors.Chrome), style.FrameRounding);
				if (icon && *icon)
				{
					const ImVec2 iconExtent = EditorFonts::Get(EditorFont::Regular)->CalcTextSizeA(iconSize, FLT_MAX, 0.0f, icon);
					drawList->AddText(EditorFonts::Get(EditorFont::Regular), iconSize, ImVec2(std::round((pictureMin.x + pictureMax.x - iconExtent.x) * 0.5f),
						std::round((pictureMin.y + pictureMax.y - iconExtent.y) * 0.5f)), ToDrawColor(colors.Accent), icon);
				}
			}
			drawList->AddRect(pictureMin, pictureMax, ToDrawColor(border));
			ItemProbe::RecordRect(std::string(id) + ".Picture", pictureMin, pictureMax, true, 0, picture->Texture ? "image" : "icon");
			textLeft = pictureMax.x + style.ItemSpacing.x;
		}
		else if (icon && *icon)
		{
			drawList->AddText(EditorFonts::Get(EditorFont::Regular), iconSize, ImVec2(min.x + padding.x, y), ToDrawColor(colors.Accent), icon);
			y += iconSize + style.ItemSpacing.y;
		}
		const float wrapWidth = std::max(max.x - padding.x - textLeft, 1.0f);
		const float titleSize = GetTextSize(TextSize::Body) * fontScale;
		ImFont* titleFont = EditorFonts::Get(EditorFont::SemiBold);
		ImFont* descriptionFont = EditorFonts::Get(EditorFont::Regular);
		const float descriptionSize = GetTextSize(TextSize::Caption) * fontScale;
		// The description goes below the whole title: a title that wraps (a long name, at 150%) takes more than a line, as
		// GetCardHeight counts it.
		const ImVec2 titleExtent = (titleFont ? titleFont : ImGui::GetFont())->CalcTextSizeA(titleSize, FLT_MAX, wrapWidth, title.data(),
			title.data() + title.size());
		drawList->AddText(titleFont, titleSize, ImVec2(textLeft, y), ToDrawColor(colors.Text), title.data(), title.data() + title.size(), wrapWidth);
		ItemProbe::RecordRect(std::string(id) + ".Title", ImVec2(textLeft, y), ImVec2(textLeft + titleExtent.x, y + titleExtent.y), true, 0, title);
		y += std::max(titleExtent.y, titleSize) + style.ItemInnerSpacing.y;
		const ImVec2 descriptionExtent = (descriptionFont ? descriptionFont : ImGui::GetFont())->CalcTextSizeA(descriptionSize, FLT_MAX, wrapWidth,
			description.data(), description.data() + description.size());
		drawList->AddText(descriptionFont, descriptionSize, ImVec2(textLeft, y), ToDrawColor(colors.TextSecondary), description.data(),
			description.data() + description.size(), wrapWidth);
		ItemProbe::RecordRect(std::string(id) + ".Description", ImVec2(textLeft, y), ImVec2(textLeft + descriptionExtent.x, y + descriptionExtent.y), true,
			0, description);
		drawList->PopClipRect();
		ImGui::RenderNavCursor(ImRect(min, max), ImGui::GetItemID());

		ItemProbe::Record(id);
		return pressed;
	}

	float GetCardHeight(float width, bool hasIcon, std::string_view title, std::string_view description, const CardPicture* picture)
	{
		// Card's layout: padding, the icon and a gap, the title, a small gap, the description, padding; or the picture with the
		// title and description beside it.
		const ImGuiStyle& style = ImGui::GetStyle();
		const float fontScale = GetFontScale();
		float wrapWidth = std::max(width - style.WindowPadding.x * 2.0f, 1.0f);
		ImVec2 pictureSize(0.0f, 0.0f);
		if (picture)
		{
			pictureSize = GetCardPictureSize(width, *picture);
			wrapWidth = std::max(wrapWidth - pictureSize.x - style.ItemSpacing.x, 1.0f);
		}
		ImFont* semiBold = EditorFonts::Get(EditorFont::SemiBold);
		ImFont* regular = EditorFonts::Get(EditorFont::Regular);
		const float titleSize = GetTextSize(TextSize::Body) * fontScale;
		const float captionSize = GetTextSize(TextSize::Caption) * fontScale;
		const float titleHeight = (semiBold ? semiBold : ImGui::GetFont())->CalcTextSizeA(titleSize, FLT_MAX, wrapWidth, title.data(), title.data() + title.size()).y;
		const float descriptionHeight = (regular ? regular : ImGui::GetFont())->CalcTextSizeA(captionSize, FLT_MAX, wrapWidth, description.data(),
			description.data() + description.size()).y;
		float textHeight = std::max(titleHeight, titleSize) + style.ItemInnerSpacing.y + descriptionHeight;
		if (hasIcon && !picture)
			textHeight += GetTextSize(TextSize::Display) * fontScale + style.ItemSpacing.y;
		return std::ceil(style.WindowPadding.y * 2.0f + std::max(textHeight, pictureSize.y));
	}

	void OpenModal(const char* name)
	{
		ImGui::OpenPopup(name);
	}

	namespace
	{

		// The dialog that lets what is behind it be looked at, and the frame it said so.
		ImGuiID s_ClearModal = 0;
		int s_ClearModalFrame = -1;

		bool BeginModalWindow(const char* name, std::string_view title, bool* open, ImGuiWindowFlags flags, const ModalAside* aside)
		{
			const ImGuiStyle& style = ImGui::GetStyle();
			const ImGuiViewport* viewport = ImGui::GetMainViewport();
			// Centered for the size it appears with; contents that grow later (more entries, an error) would push it past the
			// viewport's edge, so an open dialog that sticks out is moved back in.
			const ImGuiWindow* window = ImGui::IsPopupOpen(name) ? ImGui::FindWindowByName(name) : nullptr;
			if (window && window->WasActive)
			{
				const ImVec2 limit(std::max(viewport->WorkPos.x, viewport->WorkPos.x + viewport->WorkSize.x - window->Size.x),
					std::max(viewport->WorkPos.y, viewport->WorkPos.y + viewport->WorkSize.y - window->Size.y));
				const ImVec2 inside(std::clamp(window->Pos.x, viewport->WorkPos.x, limit.x), std::clamp(window->Pos.y, viewport->WorkPos.y, limit.y));
				if (inside.x != window->Pos.x || inside.y != window->Pos.y)
					ImGui::SetNextWindowPos(inside);
			}
			else if (aside)
			{
				ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + style.WindowPadding.x * 2.0f, viewport->GetCenter().y), ImGuiCond_Appearing, ImVec2(0.0f, 0.5f));
			}
			else
			{
				ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
			}
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(style.WindowPadding.x * 2.0f, style.WindowPadding.y * 2.0f));
			ImVec4 dimmed = ImGui::GetStyleColorVec4(ImGuiCol_ModalWindowDimBg);
			if (aside && aside->Clear)
				dimmed.w = 0.0f;
			ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, dimmed);
			const bool visible = ImGui::BeginPopupModal(name, nullptr, flags | ImGuiWindowFlags_NoTitleBar);
			ImGui::PopStyleColor();
			ImGui::PopStyleVar();
			if (!visible)
				return false;
			if (aside && aside->Clear)
			{
				s_ClearModal = ImGui::GetCurrentWindow()->ID;
				s_ClearModalFrame = ImGui::GetFrameCount();
			}

			const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
			Heading(title, TextSize::Title);
			if (open)
			{
				// The close button at the right end of the title line.
				ImGui::SameLine();
				ImGui::SetCursorPosX(std::max(right - ImGui::GetFrameHeight(), ImGui::GetCursorPosX()));
				if (IconButton("Modal.Close", Icons::X, "Close"))
				{
					*open = false;
					ImGui::CloseCurrentPopup();
				}
			}
			ImGui::Spacing();
			return true;
		}

	}

	bool BeginModal(const char* name, std::string_view title, bool* open, const ModalAside* aside)
	{
		return BeginModalWindow(name, title, open, ImGuiWindowFlags_AlwaysAutoResize, aside);
	}

	bool IsBesideModal()
	{
		const ImGuiContext& g = *ImGui::GetCurrentContext();
		const ImGuiWindow* modal = ImGui::GetTopMostPopupModal();
		// Dialogs are drawn after the panels: what it said is a frame old. Nor while one of its sliders is dragged or its list is open.
		if (!modal || modal->ID != s_ClearModal || ImGui::GetFrameCount() - s_ClearModalFrame > 1 || g.OpenPopupStack.Size > 1 || g.ActiveId != 0)
			return false;
		return g.HoveredWindowBeforeClear && g.HoveredWindowBeforeClear->RootWindow == ImGui::GetCurrentWindow()->RootWindow;
	}

	bool BeginResizableModal(const char* name, std::string_view title, bool* open, const ImVec2& size, const ImVec2& minimumSize)
	{
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		const ImVec2 work = viewport->WorkSize;
		const ImVec2 minimum(std::min(minimumSize.x, work.x), std::min(minimumSize.y, work.y));
		ImGui::SetNextWindowSize(ImVec2(std::clamp(size.x, minimum.x, work.x), std::clamp(size.y, minimum.y, work.y)), ImGuiCond_Appearing);
		ImGui::SetNextWindowSizeConstraints(minimum, ImVec2(std::max(work.x, minimum.x), std::max(work.y, minimum.y)));
		return BeginModalWindow(name, title, open, ImGuiWindowFlags_None, nullptr);
	}

	void EndModal()
	{
		ImGui::EndPopup();
	}

	bool ActionButton(const char* id, const char* icon, std::string_view label, const char* tooltip, const ButtonStyle& style, float width)
	{
		const ImGuiStyle& imguiStyle = ImGui::GetStyle();
		const ThemeColors& colors = GetThemeColors();
		const float height = std::round(ImGui::GetFrameHeight() * c_ActionButtonHeightInFrames);
		const float padding = std::round(imguiStyle.FramePadding.x * 1.5f);
		const float gap = imguiStyle.ItemInnerSpacing.x * 2.0f;
		const ImVec2 iconSize = ImGui::CalcTextSize(icon);
		const ImVec2 labelSize = ImGui::CalcTextSize(label.data(), label.data() + label.size());
		float buttonWidth = width;
		if (width == 0.0f)
			buttonWidth = padding * 2.0f + iconSize.x + gap + labelSize.x;
		else if (width < 0.0f)
			buttonWidth = std::max(ImGui::GetContentRegionAvail().x, height);

		ImGui::BeginDisabled(!style.Enabled);
		const bool pressed = ImGui::InvisibleButton(id, ImVec2(buttonWidth, height));
		const bool hovered = ImGui::IsItemHovered();
		const bool held = ImGui::IsItemActive();
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();

		ImVec4 background = held ? colors.Raised : (hovered ? colors.Border : colors.Control);
		ImVec4 border = hovered ? colors.TextDisabled : colors.Border;
		ImVec4 iconColor = colors.Accent;
		ImVec4 labelColor = colors.Text;
		if (style.Primary)
		{
			background = held ? colors.AccentActive : (hovered ? colors.AccentHover : colors.Accent);
			border = background;
			iconColor = colors.TextOnAccent;
			labelColor = colors.TextOnAccent;
		}
		else if (style.Active)
		{
			const ImVec4 tint = style.ActiveColor.value_or(colors.Accent);
			background = WithAlpha(tint, held ? 0.34f : (hovered ? 0.26f : 0.18f));
			border = WithAlpha(tint, 0.6f);
			iconColor = tint;
		}

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const float rounding = imguiStyle.FrameRounding * 1.5f;
		drawList->AddRectFilled(min, max, ToDrawColor(background), rounding);
		drawList->AddRect(min, max, ToDrawColor(border), rounding);
		const float textY = min.y + (height - ImGui::GetFontSize()) * 0.5f;
		AddText(drawList, ImVec2(min.x + padding, textY), iconColor, icon);
		drawList->PushClipRect(min, max, true);
		drawList->AddText(EditorFonts::Get(EditorFont::SemiBold), ImGui::GetFontSize(), ImVec2(min.x + padding + iconSize.x + gap, textY), ToDrawColor(labelColor),
			label.data(), label.data() + label.size());
		drawList->PopClipRect();
		ImGui::RenderNavCursor(ImRect(min, max), ImGui::GetItemID());
		ImGui::EndDisabled();

		ShowTooltip(tooltip);
		// The label as the probe's text: tests read what a button says (e.g. the Scale it sets).
		ItemProbe::Record(id, style.Enabled, 0, label);
		return pressed;
	}

	bool LinkButton(const char* id, std::string_view label, const char* icon, const char* tooltip)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const ThemeColors& colors = GetThemeColors();
		const ImVec2 labelSize = ImGui::CalcTextSize(label.data(), label.data() + label.size());
		const float iconWidth = icon ? style.ItemInnerSpacing.x + ImGui::CalcTextSize(icon).x : 0.0f;
		// The text sits where the line's other text does: lowered by the line's text offset (ImGui::AlignTextToFramePadding,
		// or a frame before it on the line), like ImGui::Text.
		const float textOffset = ImGui::GetCurrentWindow()->DC.CurrLineTextBaseOffset;
		const bool pressed = ImGui::InvisibleButton(id, ImVec2(labelSize.x + iconWidth, ImGui::GetTextLineHeight() + textOffset));
		const bool hovered = ImGui::IsItemHovered();
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();

		const ImVec4& color = hovered ? colors.Text : colors.TextSecondary;
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const ImVec2 textMin(min.x, min.y + textOffset);
		AddText(drawList, textMin, color, label);
		if (icon)
			AddText(drawList, ImVec2(textMin.x + labelSize.x + style.ItemInnerSpacing.x, textMin.y), color, icon);
		if (hovered)
		{
			const float underline = std::floor(max.y) - 0.5f;
			drawList->AddLine(ImVec2(min.x, underline), ImVec2(min.x + labelSize.x, underline), ToDrawColor(color));
		}
		ImGui::RenderNavCursor(ImRect(min, max), ImGui::GetItemID());

		ShowTooltip(tooltip);
		ItemProbe::Record(id);
		return pressed;
	}

	bool TextField(const char* id, std::string_view label, std::string& value, const char* hint, float width)
	{
		const ThemeColors& colors = GetThemeColors();
		ImGui::PushID(id);
		PushFont(EditorFont::Regular, TextSize::Caption);
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
		ImGui::TextUnformatted(label.data(), label.data() + label.size());
		ImGui::PopStyleColor();
		ImGui::PopFont();
		ImGui::SetNextItemWidth(width < 0.0f ? -FLT_MIN : width);
		const bool changed = ImGui::InputTextWithHint("##Field", hint ? hint : "", &value);
		ImGui::PopID();
		ItemProbe::Record(id, (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) == 0, 0, value);
		return changed;
	}

	bool CommitTextField::Draw(const char* id, std::string_view value, std::string& outText, float width, uint32_t lines)
	{
		ImGui::PushID(id);
		const ImGuiID field = ImGui::GetID("##Text");
		const ImGuiContext& context = *ImGui::GetCurrentContext();
		// The field typed in went (its item is no longer drawn, so ImGui dropped it): what was typed is dropped too, not shown
		// when the item is drawn again.
		if (m_Key == id && context.ActiveId != field && context.ActiveIdPreviousFrame != field)
			m_Key.clear();
		const bool editing = m_Key == id;
		std::string* buffer = &m_Buffer;
		if (!editing)
		{
			m_Scratch.assign(value.data(), value.size());
			buffer = &m_Scratch;
		}
		ImGui::SetNextItemWidth(width < 0.0f ? -FLT_MIN : width);
		if (lines > 1)
			ImGui::InputTextMultiline("##Text", buffer, ImVec2(width < 0.0f ? -FLT_MIN : width, ImGui::GetTextLineHeight() * static_cast<float>(lines)
				+ ImGui::GetStyle().FramePadding.y * 2.0f));
		else
			ImGui::InputText("##Text", buffer);
		bool committed = false;
		if (ImGui::IsItemActivated())
		{
			// Another field of this object is left for this one; drawn after it, it still ends its edit this frame.
			if (!m_Key.empty() && m_Key != id)
			{
				m_EndedKey = std::move(m_Key);
				m_EndedBuffer = std::move(m_Buffer);
			}
			// ImGui writes what is typed into the buffer: from now on the one kept here, until the edit ends.
			m_Buffer = *buffer;
			m_Key = id;
		}
		else if (ImGui::IsItemDeactivated())
		{
			std::string* text = nullptr;
			if (m_Key == id)
			{
				m_Key.clear();
				text = &m_Buffer;
			}
			else if (m_EndedKey == id)
			{
				m_EndedKey.clear();
				text = &m_EndedBuffer;
			}
			if (text && ImGui::IsItemDeactivatedAfterEdit() && *text != value)
			{
				outText = std::move(*text);
				committed = true;
			}
		}
		ImGui::PopID();
		ItemProbe::Record(id);
		return committed;
	}

	bool NameCombo(const char* id, std::string_view value, std::span<const std::string> names, std::string& outName, bool allowNone,
		const char* missingTooltip, bool onlyNames)
	{
		// One combo is open at a time: its search text, and the names that match it (kept while the text and the names stay:
		// the names are compared by their contents, since a list rebuilt at the same address, a skeleton reimported, may hold
		// others).
		static std::string s_Filter;
		static std::string s_MatchedFilter;
		static uint64_t s_MatchedNames = 0;
		static size_t s_MatchedCount = 0; // With the hash: the matches index into a list of this size
		static bool s_Matched = false;
		static std::vector<uint32_t> s_Matches;
		const ThemeColors& colors = GetThemeColors();
		const bool known = value.empty() || std::find(names.begin(), names.end(), value) != names.end();
		const std::string preview = value.empty() ? std::string("None") : std::string(value);
		bool picked = false;
		ImGui::PushID(id);
		ImGui::SetNextItemWidth(-FLT_MIN);
		if (!known)
			ImGui::PushStyleColor(ImGuiCol_Text, colors.Warning);
		const bool open = ImGui::BeginCombo("##Combo", preview.c_str(), ImGuiComboFlags_HeightLarge);
		if (!known)
			ImGui::PopStyleColor();
		// Recorded before the popup's items, which become the last items while it is open.
		ItemProbe::Record(id, true, 0, preview);
		if (!known && missingTooltip)
			ShowTooltip(missingTooltip);
		if (open)
		{
			if (ImGui::IsWindowAppearing())
			{
				s_Filter.clear();
				s_Matched = false;
				ImGui::SetKeyboardFocusHere();
			}
			const std::string searchId = std::string(id) + ".Search";
			// Enter in the search field picks (the field was typed in up to this frame: Enter ends its edit).
			ImGui::PushID(searchId.c_str());
			const ImGuiID searchField = ImGui::GetID("##Search");
			ImGui::PopID();
			const bool searching = ImGui::GetActiveID() == searchField;
			SearchField(searchId.c_str(), s_Filter, "Search");
			const bool enter = searching && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
			auto lower = [](std::string_view text)
			{
				std::string result(text);
				std::transform(result.begin(), result.end(), result.begin(), [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
				return result;
			};
			// FNV-1a over the names and their ends: a few hundred joints cost microseconds while the combo is open.
			uint64_t namesHash = 14695981039346656037ull;
			for (const std::string& name : names)
			{
				for (const char character : name)
					namesHash = (namesHash ^ static_cast<unsigned char>(character)) * 1099511628211ull;
				namesHash = (namesHash ^ 0xFFu) * 1099511628211ull;
			}
			if (!s_Matched || s_MatchedNames != namesHash || s_MatchedCount != names.size() || s_MatchedFilter != s_Filter)
			{
				s_Matched = true;
				s_MatchedNames = namesHash;
				s_MatchedCount = names.size();
				s_MatchedFilter = s_Filter;
				s_Matches.clear();
				const std::string filter = lower(s_Filter);
				for (size_t index = 0; index < names.size(); index++)
				{
					if (filter.empty() || lower(names[index]).find(filter) != std::string::npos)
						s_Matches.push_back(static_cast<uint32_t>(index));
				}
			}
			// What Enter takes: the name typed exactly (case ignored), else the only match (or the first), else the text as typed.
			std::optional<uint32_t> taken;
			if (!s_Filter.empty() && (enter || onlyNames))
			{
				const std::string filter = lower(s_Filter);
				const auto exact = std::find_if(s_Matches.begin(), s_Matches.end(), [&](uint32_t index) { return lower(names[index]) == filter; });
				if (exact != s_Matches.end())
					taken = *exact;
				else if (s_Matches.size() == 1 || (onlyNames && !s_Matches.empty()))
					taken = s_Matches[0];
			}
			if (enter && !s_Filter.empty() && (taken || !onlyNames))
			{
				outName = taken ? names[*taken] : s_Filter;
				picked = true;
			}
			if (allowNone && s_Filter.empty())
			{
				if (ImGui::Selectable("None", value.empty()))
				{
					outName.clear();
					picked = true;
				}
				ItemProbe::Record(fmt::format("{}.None", id));
			}
			if (!onlyNames && !s_Filter.empty() && std::find(names.begin(), names.end(), s_Filter) == names.end())
			{
				const std::string use = fmt::format("Use '{}'", s_Filter);
				if (ImGui::Selectable(use.c_str()))
				{
					outName = s_Filter;
					picked = true;
				}
				ItemProbe::Record(fmt::format("{}.Use", id));
			}
			if (s_Matches.empty())
			{
				ImGui::TextDisabled("%s", names.empty() ? "No names" : "No name matches");
			}
			else
			{
				ImGuiListClipper clipper;
				clipper.Begin(static_cast<int>(s_Matches.size()));
				while (clipper.Step())
				{
					for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
					{
						const uint32_t index = s_Matches[static_cast<size_t>(row)];
						const std::string& name = names[index];
						ImGui::PushID(row);
						// While something is typed, what Enter takes is marked instead of the value.
						const bool marked = onlyNames && !s_Filter.empty() ? taken == index : name == value;
						if (ImGui::Selectable(name.c_str(), marked))
						{
							outName = name;
							picked = true;
						}
						ItemProbe::Record(fmt::format("{}.Item.{}", id, name));
						ImGui::PopID();
					}
				}
			}
			if (picked)
				ImGui::CloseCurrentPopup();
			ImGui::EndCombo();
		}
		ImGui::PopID();
		return picked && outName != value;
	}

	bool CopyableCode(const char* id, std::string_view code)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const ThemeColors& colors = GetThemeColors();
		const std::string buttonId = std::string(id) + ".Copy";
		ImGui::PushID(id);

		const float buttonSize = ImGui::GetFrameHeight();
		const ImVec2 padding(style.FramePadding.x * 1.5f, style.FramePadding.y * 2.0f);
		const float width = std::max(ImGui::GetContentRegionAvail().x, buttonSize * 4.0f);
		const float wrapWidth = std::max(width - padding.x * 2.0f - buttonSize - style.ItemSpacing.x, 1.0f);
		PushFont(EditorFont::Mono, TextSize::Body);
		const ImVec2 textSize = ImGui::CalcTextSize(code.data(), code.data() + code.size(), false, wrapWidth);
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		const ImVec2 size(width, std::max(textSize.y, buttonSize) + padding.y * 2.0f);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const float rounding = style.FrameRounding * 1.5f;
		drawList->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), ToDrawColor(colors.Chrome), rounding);
		drawList->AddRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), ToDrawColor(colors.Border), rounding);
		drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(origin.x + padding.x, origin.y + (size.y - textSize.y) * 0.5f), ToDrawColor(colors.Text),
			code.data(), code.data() + code.size(), wrapWidth);
		ImGui::PopFont();

		// The moment of the last copy, kept with the widget's state: the button confirms it for a moment.
		ImGuiStorage* storage = ImGui::GetStateStorage();
		const ImGuiID copiedKey = ImGui::GetID("CopiedAt");
		const double copiedAt = static_cast<double>(storage->GetFloat(copiedKey, -1.0e6f));
		const bool confirming = ImGui::GetTime() - copiedAt < c_CopiedFeedbackSeconds;

		ImGui::SetCursorScreenPos(ImVec2(origin.x + size.x - padding.y - buttonSize, origin.y + (size.y - buttonSize) * 0.5f));
		const bool copied = IconButton(buttonId.c_str(), confirming ? Icons::Check : Icons::Copy, confirming ? "Copied" : "Copy to the clipboard");
		if (copied)
		{
			ImGui::SetClipboardText(std::string(code).c_str());
			storage->SetFloat(copiedKey, static_cast<float>(ImGui::GetTime()));
		}
		ImGui::SetCursorScreenPos(origin);
		ImGui::Dummy(size);
		ImGui::PopID();
		return copied;
	}

	bool EntryCard(const char* id, const EntryCardContent& content, const ImVec2& size)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const ThemeColors& colors = GetThemeColors();
		const bool pressed = ImGui::InvisibleButton(id, size);
		const bool hovered = ImGui::IsItemHovered();
		const bool held = ImGui::IsItemActive();
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();

		const ImVec4 background = held ? colors.Border : (hovered ? colors.Control : colors.Raised);
		const ImVec4 border = hovered ? colors.TextDisabled : colors.Border;
		const float rounding = style.FrameRounding * 2.0f;
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, ToDrawColor(background), rounding);
		drawList->AddRect(min, max, ToDrawColor(border), rounding);

		const float fontScale = GetFontScale();
		const ImVec2 padding = style.WindowPadding;
		drawList->PushClipRect(min, max, true);

		// The badge: a square as tall as the card's content; or the picture, as tall, at its aspect (at most a third of the
		// card's width).
		const float badgeSize = std::max(size.y - padding.y * 2.0f, 1.0f);
		const ImVec2 badgeMin(min.x + padding.x, min.y + (size.y - badgeSize) * 0.5f);
		ImVec2 badgeMax(badgeMin.x + badgeSize, badgeMin.y + badgeSize);
		if (content.Image)
		{
			const float imageWidth = std::round(std::min(badgeSize * std::max(content.ImageAspect, 0.1f), size.x / 3.0f));
			badgeMax = ImVec2(badgeMin.x + imageWidth, badgeMin.y + badgeSize);
			// Display colors, drawn as they are (ImGuiTextureDisplay::Direct).
			drawList->AddImage(content.Image, badgeMin, badgeMax);
			drawList->AddRect(badgeMin, badgeMax, ToDrawColor(border));
		}
		else
		{
			drawList->AddRectFilled(badgeMin, badgeMax, ToDrawColor(WithAlpha(content.BadgeColor, 0.16f)), rounding);
			drawList->AddRect(badgeMin, badgeMax, ToDrawColor(WithAlpha(content.BadgeColor, 0.4f)), rounding);
			ImFont* semiBold = EditorFonts::Get(EditorFont::SemiBold);
			PushFont(EditorFont::SemiBold, TextSize::Title);
			const ImVec2 badgeTextSize = ImGui::CalcTextSize(content.Badge.data(), content.Badge.data() + content.Badge.size());
			ImGui::PopFont();
			drawList->AddText(semiBold, GetTextSize(TextSize::Title) * fontScale,
				ImVec2(badgeMin.x + (badgeSize - badgeTextSize.x) * 0.5f, badgeMin.y + (badgeSize - badgeTextSize.y) * 0.5f), ToDrawColor(content.BadgeColor),
				content.Badge.data(), content.Badge.data() + content.Badge.size());
		}

		// Title, subtitle and detail, centered vertically next to it.
		const float textX = badgeMax.x + padding.x;
		const float textWidth = std::max(max.x - padding.x - textX, 1.0f);
		const float titleSize = GetTextSize(TextSize::Body) * fontScale;
		const float captionSize = GetTextSize(TextSize::Caption) * fontScale;
		const float lineGap = style.ItemInnerSpacing.y;
		const float textHeight = titleSize + (captionSize + lineGap) * 2.0f;
		float y = min.y + (size.y - textHeight) * 0.5f;

		PushFont(EditorFont::SemiBold, TextSize::Body);
		ImGui::PushStyleColor(ImGuiCol_Text, colors.Text);
		ImGui::RenderTextEllipsis(drawList, ImVec2(textX, y), ImVec2(textX + textWidth, y + titleSize), textX + textWidth, content.Title.data(),
			content.Title.data() + content.Title.size(), nullptr);
		ImGui::PopStyleColor();
		ImGui::PopFont();
		y += titleSize + lineGap;

		PushFont(EditorFont::Regular, TextSize::Caption);
		const std::string subtitle = ElideStart(content.Subtitle, textWidth);
		AddText(drawList, ImVec2(textX, y), colors.TextSecondary, subtitle);
		y += captionSize + lineGap;
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextDisabled);
		ImGui::RenderTextEllipsis(drawList, ImVec2(textX, y), ImVec2(textX + textWidth, y + captionSize), textX + textWidth, content.Detail.data(),
			content.Detail.data() + content.Detail.size(), nullptr);
		ImGui::PopStyleColor();
		ImGui::PopFont();
		drawList->PopClipRect();
		ImGui::RenderNavCursor(ImRect(min, max), ImGui::GetItemID());

		ItemProbe::Record(id);
		return pressed;
	}

	void BrandMark(float size, bool tile)
	{
		const ThemePalette& palette = GetThemePalette();
		const ImVec2 min = ImGui::GetCursorScreenPos();
		ImGui::Dummy(ImVec2(size, size));
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		if (tile)
		{
			const float corner = size * (size < c_BrandMarkDetailSize ? 0.18f : 0.22f);
			drawList->AddRectFilled(min, ImVec2(min.x + size, min.y + size), ToDrawColor(palette.Basalt, true), corner);
			drawList->AddRect(min, ImVec2(min.x + size, min.y + size), ToDrawColor(palette.Seam, true), corner);
		}

		// The proportions of Tools/GenerateBrandAssets.py: small marks keep three thicker bands.
		const bool compact = size < c_BrandMarkDetailSize;
		const ImVec4 colors[] = { palette.Sandstone, palette.Ochre, palette.Rust, palette.Umber };
		const int count = compact ? 3 : 4;
		const float thickness = compact ? 0.16f : 0.115f;
		const float gap = compact ? 0.10f : 0.06f;
		const float width = compact ? 0.58f : 0.56f;
		const float step = compact ? 0.08f : 0.06f;
		const float top = (1.0f - (static_cast<float>(count) * thickness + static_cast<float>(count - 1) * gap)) * 0.5f;
		for (int index = 0; index < count; index++)
		{
			// Staggered like layers along a fault: upper bands sit further right.
			const float center = 0.5f + (static_cast<float>(count - 1) * 0.5f - static_cast<float>(index)) * step;
			const float bandTop = top + static_cast<float>(index) * (thickness + gap);
			drawList->AddRectFilled(ImVec2(min.x + (center - width * 0.5f) * size, min.y + bandTop * size),
				ImVec2(min.x + (center + width * 0.5f) * size, min.y + (bandTop + thickness) * size), ToDrawColor(colors[index], true), thickness * 0.5f * size);
		}
	}

	std::string ElideStart(std::string_view text, float maxWidth)
	{
		if (ImGui::CalcTextSize(text.data(), text.data() + text.size()).x <= maxWidth)
			return std::string(text);
		constexpr std::string_view ellipsis = "\xE2\x80\xA6";
		const float ellipsisWidth = ImGui::CalcTextSize(ellipsis.data(), ellipsis.data() + ellipsis.size()).x;
		// The longest end of the text that fits after the ellipsis, cut at a character boundary. The width only shrinks as the
		// start moves right, so the start is searched for by bisection.
		auto toBoundary = [text](size_t position)
		{
			while (position < text.size() && (static_cast<unsigned char>(text[position]) & 0xC0) == 0x80)
				position++;
			return position;
		};
		auto fits = [&](size_t start)
		{
			return ellipsisWidth + ImGui::CalcTextSize(text.data() + start, text.data() + text.size()).x <= maxWidth;
		};
		size_t low = 0;           // Does not fit
		size_t high = text.size(); // Fits (the ellipsis alone)
		while (high - low > 1)
		{
			const size_t middle = toBoundary(low + (high - low) / 2);
			if (middle >= high)
				break;
			if (fits(middle))
				high = middle;
			else
				low = middle;
		}
		return std::string(ellipsis) + std::string(text.substr(high));
	}

	std::string ElideEnd(std::string_view text, float maxWidth)
	{
		if (ImGui::CalcTextSize(text.data(), text.data() + text.size()).x <= maxWidth)
			return std::string(text);
		constexpr std::string_view ellipsis = "\xE2\x80\xA6";
		const float ellipsisWidth = ImGui::CalcTextSize(ellipsis.data(), ellipsis.data() + ellipsis.size()).x;
		// The longest start of the text that fits before the ellipsis, cut at a character boundary. The width only grows as
		// the end moves right, so the end is searched for by bisection.
		auto isContinuation = [text](size_t position)
		{
			return position < text.size() && (static_cast<unsigned char>(text[position]) & 0xC0) == 0x80;
		};
		auto fits = [&](size_t end)
		{
			return ImGui::CalcTextSize(text.data(), text.data() + end).x + ellipsisWidth <= maxWidth;
		};
		size_t low = 0;            // Fits (the ellipsis alone)
		size_t high = text.size(); // Does not fit
		while (high - low > 1)
		{
			// A character boundary between the two: the first from the middle on, else the last before it.
			const size_t half = low + (high - low) / 2;
			size_t middle = half;
			while (middle < high && isContinuation(middle))
				middle++;
			if (middle >= high)
			{
				middle = half;
				while (middle > low && isContinuation(middle))
					middle--;
				if (middle <= low)
					break;
			}
			if (fits(middle))
				low = middle;
			else
				high = middle;
		}
		return std::string(text.substr(0, low)) + std::string(ellipsis);
	}

	std::string ElideMiddle(std::string_view text, float maxWidth)
	{
		if (ImGui::CalcTextSize(text.data(), text.data() + text.size()).x <= maxWidth)
			return std::string(text);
		constexpr std::string_view ellipsis = "\xE2\x80\xA6";
		std::vector<size_t> starts; // Of the characters, and the end
		for (size_t position = 0; position < text.size(); position++)
		{
			if ((static_cast<unsigned char>(text[position]) & 0xC0) != 0x80)
				starts.push_back(position);
		}
		const size_t count = starts.size();
		starts.push_back(text.size());
		// `kept` characters: the first half of them (one more when odd) and the last. The width only grows with their number.
		auto shorten = [&](size_t kept)
		{
			const size_t head = kept - kept / 2;
			const size_t tail = kept / 2;
			return std::string(text.substr(0, starts[head])) + std::string(ellipsis) + std::string(text.substr(starts[count - tail]));
		};
		size_t low = 0;      // Fits (the ellipsis alone)
		size_t high = count; // Does not fit
		while (high - low > 1)
		{
			const size_t middle = low + (high - low) / 2;
			if (ImGui::CalcTextSize(shorten(middle).c_str()).x <= maxWidth)
				low = middle;
			else
				high = middle;
		}
		return shorten(low);
	}

	std::string WrapName(std::string_view text, float maxWidth)
	{
		auto fits = [maxWidth](std::string_view part) { return ImGui::CalcTextSize(part.data(), part.data() + part.size()).x <= maxWidth; };
		if (fits(text))
			return std::string(text);
		// The end of the longest first line, never inside a character.
		auto nextCharacter = [text](size_t position)
		{
			position++;
			while (position < text.size() && (static_cast<unsigned char>(text[position]) & 0xC0) == 0x80)
				position++;
			return position;
		};
		size_t full = nextCharacter(0);
		while (full < text.size() && fits(text.substr(0, nextCharacter(full))))
			full = nextCharacter(full);
		// The last break in the line's second half (earlier, the line would look empty) that leaves a rest that fits.
		auto findBreak = [&](auto&& isBreak) -> size_t
		{
			for (size_t split = full; split > full / 2 && split > 0 && split < text.size(); split--)
			{
				if (isBreak(text[split - 1], text[split]))
					return fits(text.substr(split)) ? split : 0;
			}
			return 0;
		};
		// After a separator, else before a capital that starts a word.
		size_t split = findBreak([](char before, char) { return before == '_' || before == '-' || before == '.' || before == ' '; });
		if (split == 0)
			split = findBreak([](char before, char after) { return after >= 'A' && after <= 'Z' && ((before >= 'a' && before <= 'z') || (before >= '0' && before <= '9')); });
		if (split == 0)
			split = full;
		return std::string(text.substr(0, split)) + "\n" + ElideStart(text.substr(split), maxWidth);
	}

	float DialogButtonWidth(const char* label)
	{
		return std::max(ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f, ImGui::GetFontSize() * c_DialogButtonWidthInFontSizes);
	}

	void StrataProgressBar(const char* id, float fraction, std::string_view label, float width)
	{
		const ThemePalette& palette = GetThemePalette();
		const ThemeColors& colors = GetThemeColors();
		const float height = ImGui::GetFrameHeight();
		const float barWidth = width < 0.0f ? ImGui::GetContentRegionAvail().x : width;
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const ImVec2 max(min.x + barWidth, min.y + height);
		ImGui::PushID(id);
		ImGui::Dummy(ImVec2(barWidth, height));
		ImGui::PopID();

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const float rounding = ImGui::GetStyle().FrameRounding;
		drawList->AddRectFilled(min, max, ToDrawColor(colors.Chrome), rounding);
		const float done = std::clamp(std::isfinite(fraction) ? fraction : 0.0f, 0.0f, 1.0f);
		if (done > 0.0f)
		{
			// The bands, clipped to the done share and to the track's rounded shape.
			const ImVec4 bands[] = { palette.Sandstone, palette.Ochre, palette.Rust, palette.Umber };
			const float bandHeight = height / static_cast<float>(std::size(bands));
			const float filled = min.x + barWidth * done;
			drawList->PushClipRect(min, ImVec2(filled, max.y), true);
			for (size_t index = 0; index < std::size(bands); index++)
			{
				const float top = min.y + bandHeight * static_cast<float>(index);
				drawList->AddRectFilled(ImVec2(min.x, top), ImVec2(max.x, top + bandHeight), ToDrawColor(bands[index]), rounding,
					index == 0 ? ImDrawFlags_RoundCornersTop : (index + 1 == std::size(bands) ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersNone));
			}
			drawList->PopClipRect();
		}
		drawList->AddRect(min, max, ToDrawColor(colors.Border), rounding);

		// The label over the bands, on a translucent plate so that it reads on any of them.
		if (!label.empty())
		{
			const ImVec2 size = ImGui::CalcTextSize(label.data(), label.data() + label.size());
			const ImVec2 position(std::round(min.x + (barWidth - size.x) * 0.5f), std::round(min.y + (height - size.y) * 0.5f));
			const ImVec2 padding = ImGui::GetStyle().ItemInnerSpacing;
			drawList->AddRectFilled(ImVec2(position.x - padding.x, position.y), ImVec2(position.x + size.x + padding.x, position.y + size.y),
				ToDrawColor(colors.Overlay), rounding);
			AddText(drawList, position, colors.Text, label);
		}
		ItemProbe::Record(id, true, 0, label);
	}

	bool DialogButton(const char* id, const char* label, bool primary, bool enabled)
	{
		const ThemeColors& colors = GetThemeColors();
		const float width = DialogButtonWidth(label);
		ImGui::BeginDisabled(!enabled);
		if (primary)
		{
			ImGui::PushStyleColor(ImGuiCol_Button, colors.Accent);
			ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.AccentHover);
			ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.AccentActive);
			ImGui::PushStyleColor(ImGuiCol_Text, colors.TextOnAccent);
		}
		ImGui::PushID(id);
		const bool pressed = ImGui::Button(label, ImVec2(width, 0.0f));
		ImGui::PopID();
		if (primary)
			ImGui::PopStyleColor(4);
		ImGui::EndDisabled();
		ItemProbe::Record(id, enabled, 0, label);
		return pressed;
	}

	void Legend(const char* id, const ImVec2& bottomLeft, std::span<const LegendLine> lines, std::string_view note, float wrapWidth)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const ThemeColors& colors = GetThemeColors();
		const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
		const float swatch = ImGui::GetFontSize() * c_LegendSwatchInFontSizes;
		float labelWidth = 0.0f;
		float countWidth = 0.0f;
		for (const LegendLine& line : lines)
		{
			labelWidth = std::max(labelWidth, ImGui::CalcTextSize(line.Label.c_str()).x);
			countWidth = std::max(countWidth, ImGui::CalcTextSize(line.Count.c_str()).x);
		}
		// Two spaces between the widest label and the widest count.
		const float columnGap = ImGui::CalcTextSize("  ").x;
		const ImVec2 noteSize = ImGui::CalcTextSize(note.data(), note.data() + note.size(), false, wrapWidth > 0.0f ? wrapWidth : -1.0f);
		// A legend of a note alone has no columns.
		const float linesWidth = lines.empty() ? 0.0f : swatch + style.ItemInnerSpacing.x + labelWidth + columnGap + countWidth;
		const float width = std::max(linesWidth, noteSize.x);
		const float noteHeight = note.empty() ? 0.0f : noteSize.y + style.ItemSpacing.y;
		const ImVec2 size(width + style.FramePadding.x * 2.0f, lineHeight * static_cast<float>(lines.size()) + noteHeight + style.FramePadding.y * 2.0f);
		const ImVec2 min(bottomLeft.x, bottomLeft.y - size.y);

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, ImVec2(min.x + size.x, min.y + size.y), ToDrawColor(colors.Overlay), style.FrameRounding);
		const float swatchX = min.x + style.FramePadding.x;
		const float labelX = swatchX + swatch + style.ItemInnerSpacing.x;
		const float countRight = labelX + labelWidth + columnGap + countWidth;
		float y = min.y + style.FramePadding.y;
		for (size_t index = 0; index < lines.size(); index++)
		{
			const LegendLine& line = lines[index];
			const float swatchY = y + (ImGui::GetFontSize() - swatch) * 0.5f;
			drawList->AddRectFilled(ImVec2(swatchX, swatchY), ImVec2(swatchX + swatch, swatchY + swatch), ToDrawColor(line.Color, true));
			const ImVec2 labelSize = ImGui::CalcTextSize(line.Label.c_str());
			AddText(drawList, ImVec2(labelX, y), colors.Text, line.Label);
			const ImVec2 countSize = ImGui::CalcTextSize(line.Count.c_str());
			const ImVec2 countMin(countRight - countSize.x, y);
			AddText(drawList, countMin, colors.Text, line.Count);
			ItemProbe::RecordRect(std::string(id) + ".Label" + std::to_string(index), ImVec2(labelX, y), ImVec2(labelX + labelSize.x, y + labelSize.y), true, 0, line.Label);
			ItemProbe::RecordRect(std::string(id) + ".Count" + std::to_string(index), countMin, ImVec2(countMin.x + countSize.x, countMin.y + countSize.y), true, 0, line.Count);
			y += lineHeight;
		}
		if (!note.empty())
		{
			const ImVec2 noteMin(swatchX, y);
			drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), noteMin, ToDrawColor(colors.TextSecondary), note.data(), note.data() + note.size(), wrapWidth);
			ItemProbe::RecordRect(std::string(id) + ".Note", noteMin, ImVec2(noteMin.x + noteSize.x, noteMin.y + noteSize.y), true, 0, std::string(note));
		}
	}

	void Checkerboard(ImDrawList* drawList, const ImVec2& min, const ImVec2& max, float cell, const ImVec4& light, const ImVec4& dark)
	{
		cell = std::max(cell, 2.0f);
		drawList->AddRectFilled(min, max, ToColorU32(light));
		const ImU32 darkColor = ToColorU32(dark);
		int row = 0;
		for (float y = min.y; y < max.y; y += cell, ++row)
		{
			int column = 0;
			for (float x = min.x; x < max.x; x += cell, ++column)
			{
				if ((row + column) % 2 == 0)
					drawList->AddRectFilled(ImVec2(x, y), ImVec2(std::min(x + cell, max.x), std::min(y + cell, max.y)), darkColor);
			}
		}
	}

	void TextureImage(ImDrawList* drawList, ImTextureID texture, const TextureSpecification& specification, const ImVec2& min, const ImVec2& max)
	{
		const ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
		const bool nearest = specification.Filter == TextureFilter::Nearest && platform.DrawCallback_SetSamplerNearest;
		if (nearest)
			drawList->AddCallback(platform.DrawCallback_SetSamplerNearest, nullptr);
		const ImGuiTextureDisplay display = GetImGuiTextureDisplay(specification);
		if (display != ImGuiTextureDisplay::Direct)
			AddImGuiTextureDisplay(drawList, display);
		drawList->AddImage(texture, min, max);
		if (display != ImGuiTextureDisplay::Direct)
			AddImGuiTextureDisplay(drawList, ImGuiTextureDisplay::Direct);
		if (nearest && platform.DrawCallback_SetSamplerLinear)
			drawList->AddCallback(platform.DrawCallback_SetSamplerLinear, nullptr);
	}


	void CancelDragDropOnEscape()
	{
		// The drag makes its source own the keyboard, but IsKeyPressed asks for any owner, so Escape is seen. The active id is
		// cleared too: while the source stays active with the button down, it would start the drag again.
		if (ImGui::IsDragDropActive() && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
		{
			ImGui::ClearDragDrop();
			ImGui::ClearActiveID();
		}
	}

}
