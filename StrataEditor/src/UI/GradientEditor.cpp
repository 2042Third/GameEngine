#include "UI/GradientEditor.h"

#include "Editor/EditorKeymapActions.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/PropertyWidgets.h"
#include "UI/Theme.h"

#include <Strata/Core/Log.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace Strata::UI
{

	namespace
	{

		constexpr float c_BarHeight = 1.6f;    // Font heights
		constexpr float c_MarkerHeight = 0.9f; // The rows of stops above and below the bar
		constexpr int c_BarSegments = 64;

		ImU32 ToDisplay(const glm::vec4& color)
		{
			const glm::vec4 clamped = glm::clamp(color, 0.0f, 1.0f);
			return ImGui::ColorConvertFloat4ToU32(ImVec4(clamped.r, clamped.g, clamped.b, clamped.a));
		}

		void DrawCheckerboard(ImDrawList* drawList, const ImVec2& min, const ImVec2& max)
		{
			const ThemeColors& colors = GetThemeColors();
			const float cell = std::max(2.0f, (max.y - min.y) * 0.5f);
			drawList->AddRectFilled(min, max, ToColorU32(colors.Control));
			const ImU32 dark = ToColorU32(colors.Chrome);
			int row = 0;
			for (float y = min.y; y < max.y; y += cell, ++row)
			{
				int column = 0;
				for (float x = min.x; x < max.x; x += cell, ++column)
				{
					if ((row + column) % 2 == 0)
						drawList->AddRectFilled(ImVec2(x, y), ImVec2(std::min(x + cell, max.x), std::min(y + cell, max.y)), dark);
				}
			}
		}

		void DrawGradient(ImDrawList* drawList, const ColorGradient& gradient, const ImVec2& min, const ImVec2& max)
		{
			DrawCheckerboard(drawList, min, max);
			std::array<glm::vec4, c_BarSegments + 1> samples;
			gradient.Sample(samples);
			const float width = max.x - min.x;
			for (int i = 0; i < c_BarSegments; ++i)
			{
				const float left = min.x + width * static_cast<float>(i) / static_cast<float>(c_BarSegments);
				const float right = min.x + width * static_cast<float>(i + 1) / static_cast<float>(c_BarSegments);
				const ImU32 from = ToDisplay(samples[static_cast<size_t>(i)]);
				const ImU32 to = ToDisplay(samples[static_cast<size_t>(i) + 1]);
				drawList->AddRectFilledMultiColor(ImVec2(left, min.y), ImVec2(right, max.y), from, to, to, from);
			}
		}

		PropertyInfo MakeField(const char* name, PropertyType type, float min, float max, const char* tooltip)
		{
			PropertyInfo info;
			info.Name = name;
			info.DisplayName = name;
			info.Tooltip = tooltip;
			info.Type = type;
			info.Min = min;
			info.Max = max;
			info.Speed = max > min ? (max - min) * 0.005f : 0.0f;
			return info;
		}

	}

	bool GradientBar(const char* id, const ColorGradient& gradient, const ImVec2& size, std::string_view probeKey)
	{
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const bool clicked = ImGui::InvisibleButton(id, size);
		const bool hovered = ImGui::IsItemHovered();
		if (!probeKey.empty())
			ItemProbe::Record(probeKey, true, 0, fmt::format("{} colors, {} alphas", gradient.GetColorStops().size(), gradient.GetAlphaStops().size()));
		const ImVec2 max(min.x + size.x, min.y + size.y);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		DrawGradient(drawList, gradient, min, max);
		const ThemeColors& colors = GetThemeColors();
		drawList->AddRect(min, max, ToColorU32(hovered ? colors.AccentHover : colors.Border), ImGui::GetStyle().FrameRounding);
		return clicked;
	}

	void GradientEditor::ClearSelection()
	{
		m_SelectedKind = StopKind::None;
		m_Selected = -1;
		m_Dragging = false;
		m_Dragged = false;
	}

	ValueEditResult GradientEditor::Draw(const char* id, ColorGradient& gradient, Scene& scene, std::string_view probeKey)
	{
		ValueEditResult result;
		const ThemeColors& colors = GetThemeColors();
		const float fontSize = ImGui::GetFontSize();
		std::vector<ColorGradient::ColorStop> colorStops = gradient.GetColorStops();
		std::vector<ColorGradient::AlphaStop> alphaStops = gradient.GetAlphaStops();
		if ((m_SelectedKind == StopKind::Color && m_Selected >= static_cast<int32_t>(colorStops.size())) ||
			(m_SelectedKind == StopKind::Alpha && m_Selected >= static_cast<int32_t>(alphaStops.size())))
		{
			ClearSelection();
		}

		ImGui::PushID(id);
		const float markerHeight = fontSize * c_MarkerHeight;
		const float markerHalfWidth = markerHeight * 0.45f;
		const float width = std::max(ImGui::GetContentRegionAvail().x, fontSize * 8.0f);
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		const ImVec2 size(width, markerHeight * 2.0f + fontSize * c_BarHeight);
		ImGui::InvisibleButton("Ramp", size);
		const bool hovered = ImGui::IsItemHovered();
		const bool active = ImGui::IsItemActive();
		const bool activated = ImGui::IsItemActivated();
		const bool deactivated = ImGui::IsItemDeactivated();
		if (!probeKey.empty())
			ItemProbe::Record(probeKey, true, 0, fmt::format("{} colors, {} alphas", colorStops.size(), alphaStops.size()));

		const float barLeft = origin.x + markerHalfWidth;
		const float barRight = origin.x + width - markerHalfWidth;
		const float barTop = origin.y + markerHeight;
		const float barBottom = barTop + fontSize * c_BarHeight;
		const ImGuiIO& io = ImGui::GetIO();
		const auto toX = [&](float position) { return barLeft + position * (barRight - barLeft); };
		const float mousePosition = std::clamp((io.MousePos.x - barLeft) / std::max(1.0f, barRight - barLeft), 0.0f, 1.0f);
		// The row under the mouse: alphas above the bar, colors on and below it.
		const StopKind rowKind = io.MousePos.y < barTop ? StopKind::Alpha : StopKind::Color;
		const auto hitStop = [&](StopKind kind) -> int32_t
		{
			int32_t best = -1;
			float bestDistance = markerHalfWidth * 1.5f;
			const size_t count = kind == StopKind::Color ? colorStops.size() : alphaStops.size();
			for (size_t i = 0; i < count; ++i)
			{
				const float position = kind == StopKind::Color ? colorStops[i].Position : alphaStops[i].Position;
				const float distance = std::abs(io.MousePos.x - toX(position));
				if (distance <= bestDistance)
				{
					best = static_cast<int32_t>(i);
					bestDistance = distance;
				}
			}
			return best;
		};

		if (activated && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		{
			const int32_t index = hitStop(rowKind);
			m_SelectedKind = index >= 0 ? rowKind : StopKind::None;
			m_Selected = index;
			m_Dragging = index >= 0;
			m_Dragged = false;
		}
		if (active && m_Dragging && io.MouseDelta.x != 0.0f && m_Selected >= 0)
		{
			// Stops stay sorted (equal positions keep their order): the moved one is found again after the sort.
			const size_t index = static_cast<size_t>(m_Selected);
			if (m_SelectedKind == StopKind::Color)
			{
				ColorGradient::ColorStop moved = colorStops[index];
				moved.Position = mousePosition;
				colorStops.erase(colorStops.begin() + static_cast<std::ptrdiff_t>(index));
				const auto at = std::upper_bound(colorStops.begin(), colorStops.end(), moved.Position,
					[](float position, const ColorGradient::ColorStop& stop) { return position < stop.Position; });
				m_Selected = static_cast<int32_t>(at - colorStops.begin());
				colorStops.insert(at, moved);
				gradient.SetColorStops(colorStops);
			}
			else
			{
				ColorGradient::AlphaStop moved = alphaStops[index];
				moved.Position = mousePosition;
				alphaStops.erase(alphaStops.begin() + static_cast<std::ptrdiff_t>(index));
				const auto at = std::upper_bound(alphaStops.begin(), alphaStops.end(), moved.Position,
					[](float position, const ColorGradient::AlphaStop& stop) { return position < stop.Position; });
				m_Selected = static_cast<int32_t>(at - alphaStops.begin());
				alphaStops.insert(at, moved);
				gradient.SetAlphaStops(alphaStops);
			}
			result.Changed = true;
			m_Dragged = true;
		}
		if (deactivated && m_Dragging)
		{
			result.Finished = m_Dragged;
			m_Dragging = false;
			m_Dragged = false;
		}
		// Keys act on the bar under the mouse, never while a field takes typing (the selected stop's, typed after Ctrl+click).
		if (hovered && !io.WantTextInput)
		{
			if (KeymapInput::IsPressed(KeymapActions::c_CurveAddPoint) && hitStop(rowKind) < 0)
			{
				const glm::vec4 value = gradient.Evaluate(mousePosition);
				if (rowKind == StopKind::Color && colorStops.size() < ColorGradient::c_MaxStops)
				{
					colorStops.push_back(ColorGradient::ColorStop { mousePosition, glm::vec3(value) });
					gradient.SetColorStops(colorStops);
					result.Changed = result.Finished = true;
				}
				else if (rowKind == StopKind::Alpha && alphaStops.size() < ColorGradient::c_MaxStops)
				{
					alphaStops.push_back(ColorGradient::AlphaStop { mousePosition, value.a });
					gradient.SetAlphaStops(alphaStops);
					result.Changed = result.Finished = true;
				}
				ClearSelection();
			}
			if (m_Selected >= 0 && KeymapInput::IsPressed(KeymapActions::c_CurveDelete))
			{
				if (m_SelectedKind == StopKind::Color && colorStops.size() > 1)
				{
					colorStops.erase(colorStops.begin() + m_Selected);
					gradient.SetColorStops(colorStops);
					result.Changed = result.Finished = true;
				}
				else if (m_SelectedKind == StopKind::Alpha && alphaStops.size() > 1)
				{
					alphaStops.erase(alphaStops.begin() + m_Selected);
					gradient.SetAlphaStops(alphaStops);
					result.Changed = result.Finished = true;
				}
				ClearSelection();
			}
		}

		// Drawing, after this frame's edits.
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		DrawGradient(drawList, gradient, ImVec2(barLeft, barTop), ImVec2(barRight, barBottom));
		drawList->AddRect(ImVec2(barLeft, barTop), ImVec2(barRight, barBottom), ToColorU32(colors.Border));
		const auto drawMarker = [&](float position, const glm::vec4& fill, bool above, bool selected, const std::string& probe, const std::string& text)
		{
			const float x = toX(position);
			const float tipY = above ? barTop : barBottom;
			const float baseY = above ? barTop - markerHeight : barBottom + markerHeight;
			const ImVec2 boxMin(x - markerHalfWidth, std::min(tipY, baseY) + (above ? 0.0f : markerHeight * 0.35f));
			const ImVec2 boxMax(x + markerHalfWidth, std::max(tipY, baseY) - (above ? markerHeight * 0.35f : 0.0f));
			const ImU32 outline = ToColorU32(selected ? colors.AccentHover : colors.Text);
			drawList->AddTriangleFilled(ImVec2(x, tipY), ImVec2(x - markerHalfWidth * 0.6f, above ? boxMax.y : boxMin.y),
				ImVec2(x + markerHalfWidth * 0.6f, above ? boxMax.y : boxMin.y), outline);
			drawList->AddRectFilled(boxMin, boxMax, ToDisplay(fill));
			drawList->AddRect(boxMin, boxMax, outline, 0.0f, selected ? 2.0f : 1.0f);
			if (!probe.empty())
				ItemProbe::RecordRect(probe, boxMin, boxMax, true, 0, text);
		};
		for (size_t i = 0; i < alphaStops.size(); ++i)
		{
			const ColorGradient::AlphaStop& stop = alphaStops[i];
			drawMarker(stop.Position, glm::vec4(glm::vec3(stop.Alpha), 1.0f), true, m_SelectedKind == StopKind::Alpha && m_Selected == static_cast<int32_t>(i),
				probeKey.empty() ? std::string() : fmt::format("{}.Alpha{}", probeKey, i), fmt::format("{:.3f}: {:.3f}", stop.Position, stop.Alpha));
		}
		for (size_t i = 0; i < colorStops.size(); ++i)
		{
			const ColorGradient::ColorStop& stop = colorStops[i];
			drawMarker(stop.Position, glm::vec4(stop.Color, 1.0f), false, m_SelectedKind == StopKind::Color && m_Selected == static_cast<int32_t>(i),
				probeKey.empty() ? std::string() : fmt::format("{}.Color{}", probeKey, i),
				fmt::format("{:.3f}: {:.3f}, {:.3f}, {:.3f}", stop.Position, stop.Color.r, stop.Color.g, stop.Color.b));
		}
		// How to edit, as a line under the bar (a tooltip would cover the selected stop's fields), with the keymap's chords.
		const char* add = KeymapInput::GetShortcutText(KeymapActions::c_CurveAddPoint);
		const char* remove = KeymapInput::GetShortcutText(KeymapActions::c_CurveDelete);
		const std::string hint = fmt::format("Drag a stop to move it. {} above or below the bar adds one, {} deletes the selected one.",
			add ? add : "Unbound", remove ? remove : "Unbound");
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextUnformatted(hint.c_str());
		ImGui::PopTextWrapPos();
		ImGui::PopStyleColor();
		if (!probeKey.empty())
			ItemProbe::Record(fmt::format("{}.Hint", probeKey), true, 0, hint);

		// The selected stop's fields.
		if (m_Selected >= 0 && UI::BeginPropertyTable("GradientStop"))
		{
			static const PropertyInfo s_Position = MakeField("Position", PropertyType::Float, 0.0f, 1.0f, "Where the stop is, from 0 (the start) to 1");
			static const PropertyInfo s_Color = MakeField("Color", PropertyType::Color3, 0.0f, 0.0f, "The stop's color, linear RGB");
			static const PropertyInfo s_Alpha = MakeField("Alpha", PropertyType::Float, 0.0f, 1.0f, "The stop's opacity");
			const size_t index = static_cast<size_t>(m_Selected);
			const bool isColor = m_SelectedKind == StopKind::Color;
			const std::string positionProbe = fmt::format("{}.Position", probeKey);
			PropertyValue position = isColor ? colorStops[index].Position : alphaStops[index].Position;
			UI::PropertyLabel(s_Position.DisplayName, s_Position.Tooltip, positionProbe);
			const PropertyEditResult positionEdit = DrawPropertyWidget(s_Position, position, scene, PropertyWidgetOptions { .ProbeKey = positionProbe });
			const std::string valueProbe = fmt::format("{}.{}", probeKey, isColor ? "Color" : "Alpha");
			PropertyValue value = isColor ? PropertyValue(colorStops[index].Color) : PropertyValue(alphaStops[index].Alpha);
			UI::PropertyLabel(isColor ? s_Color.DisplayName : s_Alpha.DisplayName, isColor ? s_Color.Tooltip : s_Alpha.Tooltip, valueProbe);
			const PropertyEditResult valueEdit = DrawPropertyWidget(isColor ? s_Color : s_Alpha, value, scene, PropertyWidgetOptions { .ProbeKey = valueProbe });
			UI::EndPropertyTable();
			if (positionEdit.Changed || positionEdit.Finished || valueEdit.Changed || valueEdit.Finished)
			{
				const float newPosition = std::clamp(std::get<float>(position), 0.0f, 1.0f);
				if (isColor)
				{
					colorStops[index].Position = newPosition;
					colorStops[index].Color = glm::max(std::get<glm::vec3>(value), glm::vec3(0.0f));
					const ColorGradient::ColorStop edited = colorStops[index];
					gradient.SetColorStops(colorStops);
					const std::vector<ColorGradient::ColorStop>& sorted = gradient.GetColorStops();
					m_Selected = static_cast<int32_t>(std::find(sorted.begin(), sorted.end(), edited) - sorted.begin());
				}
				else
				{
					alphaStops[index].Position = newPosition;
					alphaStops[index].Alpha = std::clamp(std::get<float>(value), 0.0f, 1.0f);
					const ColorGradient::AlphaStop edited = alphaStops[index];
					gradient.SetAlphaStops(alphaStops);
					const std::vector<ColorGradient::AlphaStop>& sorted = gradient.GetAlphaStops();
					m_Selected = static_cast<int32_t>(std::find(sorted.begin(), sorted.end(), edited) - sorted.begin());
				}
				result.Changed |= positionEdit.Changed || valueEdit.Changed;
				result.Finished |= positionEdit.Finished || valueEdit.Finished;
			}
		}
		ImGui::PopID();
		return result;
	}

}
