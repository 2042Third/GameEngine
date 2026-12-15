// Derived from Esoterica (MIT, c99a946): Code/Base/Imgui/ImguiCurveEditor.h and ImguiCurveEditor.cpp
#include "UI/CurveEditor.h"

#include "Editor/EditorKeymapActions.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/PropertyWidgets.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Core/Log.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace Strata::UI
{

	namespace
	{

		// Sizes in font heights (the editor's UI scale reaches them through the font).
		constexpr float c_HandleRadius = 0.3f;    // Point and tangent handles
		constexpr float c_TangentLength = 2.5f;   // From a point to its tangent handles
		constexpr float c_GridSpacing = 3.0f;     // The least distance between grid lines
		constexpr float c_ViewMargin = 0.1f;      // Of the framed range, on each side
		constexpr float c_ZoomStep = 0.1f;        // Of the view per wheel notch
		constexpr float c_MaxTangent = 1.0e6f;    // Tangents stay finite (documents refuse others)
		constexpr float c_MinViewLength = 1.0e-4f;

		float ClampValue(float value, const CurveEditor::Options& options)
		{
			return options.Max > options.Min ? std::clamp(value, options.Min, options.Max) : value;
		}

		float ClampParameter(float parameter, const CurveEditor::Options& options)
		{
			return std::clamp(parameter, options.ParameterMin, std::max(options.ParameterMin, options.ParameterMax));
		}

		// The length of the segment before (out = false) or after a point, 1 where there is none or it is empty: tangents are
		// value changes over their whole segment, slopes value changes per parameter unit.
		float GetSegmentLength(const FloatCurve& curve, uint32_t index, bool out)
		{
			const std::vector<FloatCurve::Point>& points = curve.GetPoints();
			float length = 0.0f;
			if (out && index + 1 < points.size())
				length = points[index + 1].Parameter - points[index].Parameter;
			else if (!out && index > 0 && index < points.size())
				length = points[index].Parameter - points[index - 1].Parameter;
			return length > 1.0e-6f ? length : 1.0f;
		}

		// A grid step of 1, 2 or 5 times a power of ten at least `least` long.
		float GetNiceStep(float least)
		{
			if (!(least > 0.0f) || !std::isfinite(least))
				return 1.0f;
			const float power = std::pow(10.0f, std::floor(std::log10(least)));
			for (const float multiple : { 1.0f, 2.0f, 5.0f, 10.0f })
			{
				if (power * multiple >= least)
					return power * multiple;
			}
			return power * 10.0f;
		}

		// Adds a point on the curve's shape: its tangents follow the curve's slope there, and the neighbors' tangents into the
		// split segment are scaled to its new length so that their slopes stay.
		void InsertPoint(FloatCurve& curve, float parameter, float value)
		{
			std::vector<FloatCurve::Point> points = curve.GetPoints();
			if (points.size() >= FloatCurve::c_MaxPoints)
				return;
			const float delta = 1.0e-3f;
			const float slope = (curve.Evaluate(parameter + delta) - curve.Evaluate(parameter - delta)) / (2.0f * delta);
			size_t next = 0;
			while (next < points.size() && points[next].Parameter <= parameter)
				++next;
			FloatCurve::Point point;
			point.Parameter = parameter;
			point.Value = value;
			point.InTangent = slope;
			point.OutTangent = slope;
			if (next > 0 && next < points.size())
			{
				FloatCurve::Point& before = points[next - 1];
				FloatCurve::Point& after = points[next];
				const float length = after.Parameter - before.Parameter;
				if (length > 1.0e-6f)
				{
					before.OutTangent *= (parameter - before.Parameter) / length;
					after.InTangent *= (after.Parameter - parameter) / length;
				}
				point.InTangent = slope * (parameter - before.Parameter);
				point.OutTangent = slope * (after.Parameter - parameter);
			}
			points.insert(points.begin() + static_cast<std::ptrdiff_t>(next), point);
			curve.SetPoints(std::move(points));
		}

		ImU32 Color(const ImVec4& color, float alpha = 1.0f)
		{
			return ToColorU32(color, alpha);
		}

		// A strip from `min` to `max` in the colors `valueColor` gives the curve's values along it (parameters `begin` to `end`).
		void DrawValueStrip(ImDrawList* drawList, const FloatCurve& curve, const CurveValueColor& valueColor, const ImVec2& min, const ImVec2& max, float begin,
			float end)
		{
			constexpr int c_Segments = 48;
			const auto color = [&](float parameter)
			{
				const glm::vec3 rgb = glm::clamp(valueColor(curve.Evaluate(parameter)), glm::vec3(0.0f), glm::vec3(1.0f));
				return ImGui::ColorConvertFloat4ToU32(ImVec4(rgb.r, rgb.g, rgb.b, 1.0f));
			};
			for (int i = 0; i < c_Segments; ++i)
			{
				const float from = static_cast<float>(i) / static_cast<float>(c_Segments);
				const float to = static_cast<float>(i + 1) / static_cast<float>(c_Segments);
				const ImU32 left = color(begin + (end - begin) * from);
				const ImU32 right = color(begin + (end - begin) * to);
				drawList->AddRectFilledMultiColor(ImVec2(min.x + (max.x - min.x) * from, min.y), ImVec2(min.x + (max.x - min.x) * to, max.y), left, right, right, left);
			}
		}

		PropertyInfo MakePointField(const char* name, float min, float max, std::string tooltip)
		{
			PropertyInfo info;
			info.Name = name;
			info.DisplayName = name;
			info.Tooltip = std::move(tooltip);
			info.Type = PropertyType::Float;
			info.Min = min;
			info.Max = max;
			info.Speed = max > min ? (max - min) * 0.002f : 0.0f;
			return info;
		}

	}

	const char* GetCurvePresetName(CurvePreset preset)
	{
		switch (preset)
		{
			case CurvePreset::LinearUp:   return "Linear Up";
			case CurvePreset::LinearDown: return "Linear Down";
			case CurvePreset::EaseIn:     return "Ease In";
			case CurvePreset::EaseOut:    return "Ease Out";
			case CurvePreset::EaseInOut:  return "Ease In Out";
			case CurvePreset::Bell:       return "Bell";
			case CurvePreset::Count:      break;
		}
		return "Linear Up";
	}

	FloatCurve MakeCurvePreset(CurvePreset preset, float low, float high)
	{
		// Cubic Hermite segments: a zero tangent is flat, twice the rise makes t * t (ease in) or its mirror (ease out).
		const float rise = high - low;
		using Point = FloatCurve::Point;
		switch (preset)
		{
			case CurvePreset::LinearDown:
				return FloatCurve({ Point { 0.0f, high, -rise, -rise }, Point { 1.0f, low, -rise, -rise } });
			case CurvePreset::EaseIn:
				return FloatCurve({ Point { 0.0f, low, 0.0f, 0.0f }, Point { 1.0f, high, 2.0f * rise, 2.0f * rise } });
			case CurvePreset::EaseOut:
				return FloatCurve({ Point { 0.0f, low, 2.0f * rise, 2.0f * rise }, Point { 1.0f, high, 0.0f, 0.0f } });
			case CurvePreset::EaseInOut:
				return FloatCurve({ Point { 0.0f, low, 0.0f, 0.0f }, Point { 1.0f, high, 0.0f, 0.0f } });
			case CurvePreset::Bell:
				return FloatCurve({ Point { 0.0f, low, 0.0f, 0.0f }, Point { 0.5f, high, 0.0f, 0.0f }, Point { 1.0f, low, 0.0f, 0.0f } });
			case CurvePreset::LinearUp:
			case CurvePreset::Count:
				break;
		}
		return FloatCurve({ Point { 0.0f, low, rise, rise }, Point { 1.0f, high, rise, rise } });
	}

	bool MiniCurve(const char* id, std::span<const FloatCurve* const> curves, const ImVec2& size, std::string_view probeKey, const CurveValueColor& valueColor)
	{
		const ThemeColors& colors = GetThemeColors();
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const bool clicked = ImGui::InvisibleButton(id, size);
		const bool hovered = ImGui::IsItemHovered();
		const ImVec2 max(min.x + size.x, min.y + size.y);

		glm::vec2 range(std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest());
		uint32_t pointCount = 0;
		for (const FloatCurve* curve : curves)
		{
			if (!curve || !curve->HasPoints())
				continue;
			const glm::vec2 curveRange = curve->GetValueRange(48);
			range.x = std::min(range.x, curveRange.x);
			range.y = std::max(range.y, curveRange.y);
			pointCount = std::max(pointCount, curve->GetPointCount());
		}
		if (range.x > range.y)
			range = glm::vec2(0.0f, 1.0f);
		if (!probeKey.empty())
			ItemProbe::Record(probeKey, true, 0, fmt::format("{} points, {:.2f} to {:.2f}", pointCount, range.x, range.y));
		if (range.y - range.x < 1.0e-6f)
			range += glm::vec2(-0.5f, 0.5f);

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const float rounding = ImGui::GetStyle().FrameRounding;
		drawList->AddRectFilled(min, max, Color(colors.Control), rounding);
		const float inset = ImGui::GetFontSize() * 0.2f;
		const ImVec2 innerMin(min.x + inset, min.y + inset);
		const ImVec2 innerMax(max.x - inset, max.y - inset);
		if (valueColor && !curves.empty() && curves[0] && curves[0]->HasPoints())
			DrawValueStrip(drawList, *curves[0], valueColor, ImVec2(innerMin.x, innerMax.y - inset * 1.5f), innerMax, 0.0f, 1.0f);
		constexpr int c_Samples = 48;
		std::array<ImVec2, c_Samples> line;
		for (size_t curveIndex = 0; curveIndex < curves.size(); ++curveIndex)
		{
			const FloatCurve* curve = curves[curveIndex];
			if (!curve || !curve->HasPoints())
				continue;
			for (int i = 0; i < c_Samples; ++i)
			{
				const float t = static_cast<float>(i) / static_cast<float>(c_Samples - 1);
				const float share = (curve->Evaluate(t) - range.x) / (range.y - range.x);
				line[static_cast<size_t>(i)] = ImVec2(innerMin.x + t * (innerMax.x - innerMin.x), innerMax.y - share * (innerMax.y - innerMin.y));
			}
			drawList->AddPolyline(line.data(), c_Samples, Color(colors.Accent, curveIndex == 0 ? 1.0f : 0.55f), std::max(1.0f, inset * 0.6f));
		}
		drawList->AddRect(min, max, Color(hovered ? colors.AccentHover : colors.Border), rounding);
		return clicked;
	}

	void CurveEditor::Frame(const FloatCurve& curve, const Options& options)
	{
		m_FrameRequested = false;
		glm::vec2 parameters(options.ParameterMin, std::max(options.ParameterMin, options.ParameterMax));
		glm::vec2 values(0.0f, 1.0f);
		if (curve.HasPoints())
		{
			const glm::vec2 covered = curve.GetParameterRange();
			parameters = glm::vec2(std::min(parameters.x, covered.x), std::max(parameters.y, covered.y));
			values = curve.GetValueRange();
		}
		const auto pad = [](glm::vec2 range)
		{
			const float length = range.y - range.x;
			if (length < 1.0e-6f)
				return range + glm::vec2(-0.5f, 0.5f);
			return range + glm::vec2(-length, length) * c_ViewMargin;
		};
		parameters = pad(parameters);
		values = pad(values);
		m_ViewBegin = glm::vec2(parameters.x, values.x);
		m_ViewEnd = glm::vec2(parameters.y, values.y);
	}

	ImVec2 CurveEditor::ToScreen(const Canvas& canvas, float parameter, float value) const
	{
		const glm::vec2 share = (glm::vec2(parameter, value) - m_ViewBegin) / (m_ViewEnd - m_ViewBegin);
		return ImVec2(canvas.Min.x + share.x * (canvas.Max.x - canvas.Min.x), canvas.Max.y - share.y * (canvas.Max.y - canvas.Min.y));
	}

	glm::vec2 CurveEditor::ToCurve(const Canvas& canvas, const ImVec2& screen) const
	{
		const glm::vec2 share((screen.x - canvas.Min.x) / std::max(1.0f, canvas.Max.x - canvas.Min.x),
			(canvas.Max.y - screen.y) / std::max(1.0f, canvas.Max.y - canvas.Min.y));
		return m_ViewBegin + share * (m_ViewEnd - m_ViewBegin);
	}

	ImVec2 CurveEditor::GetTangentHandle(const Canvas& canvas, const FloatCurve& curve, uint32_t index, bool out) const
	{
		const FloatCurve::Point& point = curve.GetPoint(index);
		const ImVec2 center = ToScreen(canvas, point.Parameter, point.Value);
		const float pixelsPerParameter = (canvas.Max.x - canvas.Min.x) / (m_ViewEnd.x - m_ViewBegin.x);
		const float pixelsPerValue = (canvas.Max.y - canvas.Min.y) / (m_ViewEnd.y - m_ViewBegin.y);
		const float slope = (out ? point.OutTangent : point.InTangent) / GetSegmentLength(curve, index, out);
		// Screen y grows downward: a rising slope points up.
		glm::vec2 direction(pixelsPerParameter, -slope * pixelsPerValue);
		if (!out)
			direction = -direction;
		const float length = glm::length(direction);
		if (!(length > 0.0f) || !std::isfinite(length))
			direction = glm::vec2(out ? 1.0f : -1.0f, 0.0f);
		else
			direction /= length;
		const float handleLength = ImGui::GetFontSize() * c_TangentLength;
		return ImVec2(center.x + direction.x * handleLength, center.y + direction.y * handleLength);
	}

	void CurveEditor::DrawGrid(ImDrawList* drawList, const Canvas& canvas, std::string_view unit) const
	{
		const ThemeColors& colors = GetThemeColors();
		const float spacing = ImGui::GetFontSize() * c_GridSpacing;
		const glm::vec2 viewLength = m_ViewEnd - m_ViewBegin;
		const float width = std::max(1.0f, canvas.Max.x - canvas.Min.x);
		const float height = std::max(1.0f, canvas.Max.y - canvas.Min.y);
		const float parameterStep = GetNiceStep(viewLength.x * spacing / width);
		const float valueStep = GetNiceStep(viewLength.y * spacing / height);
		const ImU32 lineColor = Color(colors.Border);
		const ImU32 axisColor = Color(colors.TextDisabled);
		const ImU32 labelColor = Color(colors.TextSecondary);
		const float textHeight = ImGui::GetTextLineHeight();
		char label[32];
		constexpr int c_MaxLines = 200;

		int lines = 0;
		for (float parameter = std::ceil(m_ViewBegin.x / parameterStep) * parameterStep; parameter <= m_ViewEnd.x && lines < c_MaxLines; parameter += parameterStep, ++lines)
		{
			const float lineX = ToScreen(canvas, parameter, 0.0f).x;
			drawList->AddLine(ImVec2(lineX, canvas.Min.y), ImVec2(lineX, canvas.Max.y), std::abs(parameter) < parameterStep * 0.5f ? axisColor : lineColor);
			const auto end = fmt::format_to_n(label, sizeof(label) - 1, "{:g}", std::abs(parameter) < parameterStep * 0.5f ? 0.0f : parameter);
			*end.out = '\0';
			const float labelWidth = ImGui::CalcTextSize(label).x;
			drawList->AddText(ImVec2(lineX - labelWidth * 0.5f, canvas.Max.y + textHeight * 0.15f), labelColor, label);
		}
		lines = 0;
		for (float value = std::ceil(m_ViewBegin.y / valueStep) * valueStep; value <= m_ViewEnd.y && lines < c_MaxLines; value += valueStep, ++lines)
		{
			const float lineY = ToScreen(canvas, 0.0f, value).y;
			drawList->AddLine(ImVec2(canvas.Min.x, lineY), ImVec2(canvas.Max.x, lineY), std::abs(value) < valueStep * 0.5f ? axisColor : lineColor);
			const float shown = std::abs(value) < valueStep * 0.5f ? 0.0f : value;
			const auto end = unit.empty() ? fmt::format_to_n(label, sizeof(label) - 1, "{:g}", shown) : fmt::format_to_n(label, sizeof(label) - 1, "{:g} {}", shown, unit);
			*end.out = '\0';
			const float labelWidth = ImGui::CalcTextSize(label).x;
			drawList->AddText(ImVec2(canvas.Min.x - labelWidth - textHeight * 0.3f, lineY - textHeight * 0.5f), labelColor, label);
		}
	}

	ValueEditResult CurveEditor::DrawContextMenu(FloatCurve& curve, const Options& options)
	{
		ValueEditResult result;
		if (!ImGui::BeginPopup("CurveMenu"))
			return result;
		const auto edited = [&result]()
		{
			result.Changed = true;
			result.Finished = true;
		};
		const bool hasPoint = m_Selected >= 0 && m_Selected < static_cast<int32_t>(curve.GetPointCount());
		if (ImGui::MenuItem("Add Point Here", KeymapInput::GetShortcutText(KeymapActions::c_CurveAddPoint), false, curve.GetPointCount() < FloatCurve::c_MaxPoints))
		{
			InsertPoint(curve, ClampParameter(m_MenuPosition.x, options), ClampValue(m_MenuPosition.y, options));
			edited();
		}
		if (hasPoint)
		{
			const uint32_t index = static_cast<uint32_t>(m_Selected);
			const FloatCurve::Point point = curve.GetPoint(index);
			const bool locked = point.Mode == FloatCurve::TangentMode::Locked;
			if (ImGui::MenuItem(locked ? "Free Tangents" : "Lock Tangents"))
			{
				curve.SetPointTangentMode(index, locked ? FloatCurve::TangentMode::Free : FloatCurve::TangentMode::Locked);
				if (!locked)
					curve.SetPointInTangent(index, point.OutTangent);
				edited();
			}
			if (ImGui::MenuItem("Flat Tangents"))
			{
				curve.SetPointInTangent(index, 0.0f);
				curve.SetPointOutTangent(index, 0.0f);
				edited();
			}
			if (ImGui::MenuItem("Straight Tangents"))
			{
				std::vector<FloatCurve::Point> points = curve.GetPoints();
				FloatCurve::MakeLinearTangents(points);
				curve.SetPointInTangent(index, points[index].InTangent);
				curve.SetPointOutTangent(index, locked ? points[index].InTangent : points[index].OutTangent);
				edited();
			}
			if (ImGui::MenuItem("Delete Point", KeymapInput::GetShortcutText(KeymapActions::c_CurveDelete), false, curve.GetPointCount() > 1))
			{
				curve.RemovePoint(index);
				m_Selected = -1;
				edited();
			}
		}
		ImGui::Separator();
		if (ImGui::BeginMenu("Presets"))
		{
			glm::vec2 range = curve.HasPoints() ? curve.GetValueRange() : glm::vec2(0.0f, 1.0f);
			if (range.y - range.x < 1.0e-6f)
				range = glm::vec2(ClampValue(0.0f, options), ClampValue(std::max(range.y, 1.0f), options));
			for (uint8_t i = 0; i < static_cast<uint8_t>(CurvePreset::Count); ++i)
			{
				const CurvePreset preset = static_cast<CurvePreset>(i);
				if (ImGui::MenuItem(GetCurvePresetName(preset)))
				{
					curve = MakeCurvePreset(preset, range.x, range.y);
					m_Selected = -1;
					m_FrameRequested = true;
					edited();
				}
			}
			ImGui::EndMenu();
		}
		if (ImGui::MenuItem("Frame All", KeymapInput::GetShortcutText(KeymapActions::c_CurveFrameAll)))
			m_FrameRequested = true;
		ImGui::EndPopup();
		return result;
	}

	ValueEditResult CurveEditor::Draw(const char* id, FloatCurve& curve, const ImVec2& canvasRequest, const Options& options, Scene& scene)
	{
		ValueEditResult result;
		const ThemeColors& colors = GetThemeColors();
		const float fontSize = ImGui::GetFontSize();
		const ImVec2 available = ImGui::GetContentRegionAvail();
		const ImVec2 canvasSize(std::max(canvasRequest.x > 0.0f ? canvasRequest.x : available.x, fontSize * 10.0f),
			std::max(canvasRequest.y > 0.0f ? canvasRequest.y : available.y, fontSize * 6.0f));
		if (m_FrameRequested)
			Frame(curve, options);
		if (m_Selected >= static_cast<int32_t>(curve.GetPointCount()))
			m_Selected = -1;

		ImGui::PushID(id);
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		ImGui::InvisibleButton("Canvas", canvasSize, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle | ImGuiButtonFlags_MouseButtonRight);
		const bool hovered = ImGui::IsItemHovered();
		const bool active = ImGui::IsItemActive();
		const bool activated = ImGui::IsItemActivated();
		const bool deactivated = ImGui::IsItemDeactivated();
		if (!options.ProbeKey.empty())
		{
			ItemProbe::Record(options.ProbeKey, true, 0, fmt::format("{} points, time {:g} to {:g}, values {:g} to {:g}", curve.GetPointCount(), m_ViewBegin.x,
				m_ViewEnd.x, m_ViewBegin.y, m_ViewEnd.y));
		}

		const float textHeight = ImGui::GetTextLineHeight();
		const float gutter = ImGui::CalcTextSize("-00000").x + (options.Unit.empty() ? 0.0f : ImGui::CalcTextSize(options.Unit.data(), options.Unit.data() + options.Unit.size()).x)
			+ textHeight * 0.5f;
		Canvas canvas;
		canvas.Min = ImVec2(origin.x + gutter, origin.y + textHeight * 0.5f);
		canvas.Max = ImVec2(origin.x + canvasSize.x - textHeight * 0.5f, origin.y + canvasSize.y - textHeight * 1.3f);
		canvas.Max = ImVec2(std::max(canvas.Max.x, canvas.Min.x + 1.0f), std::max(canvas.Max.y, canvas.Min.y + 1.0f));

		const ImGuiIO& io = ImGui::GetIO();
		const float radius = fontSize * c_HandleRadius;
		const auto isNear = [&](const ImVec2& position)
		{
			const float dx = io.MousePos.x - position.x;
			const float dy = io.MousePos.y - position.y;
			return dx * dx + dy * dy <= radius * radius * 2.25f;
		};
		// The point (or the selected point's tangent handle) under the mouse.
		const auto hit = [&](DragKind& outKind) -> int32_t
		{
			if (m_Selected >= 0)
			{
				const uint32_t selected = static_cast<uint32_t>(m_Selected);
				if (selected + 1 < curve.GetPointCount() && isNear(GetTangentHandle(canvas, curve, selected, true)))
				{
					outKind = DragKind::OutTangent;
					return m_Selected;
				}
				if (selected > 0 && isNear(GetTangentHandle(canvas, curve, selected, false)))
				{
					outKind = DragKind::InTangent;
					return m_Selected;
				}
			}
			for (uint32_t i = 0; i < curve.GetPointCount(); ++i)
			{
				const FloatCurve::Point& point = curve.GetPoint(i);
				if (isNear(ToScreen(canvas, point.Parameter, point.Value)))
				{
					outKind = DragKind::Point;
					return static_cast<int32_t>(i);
				}
			}
			outKind = DragKind::None;
			return -1;
		};

		// Presses: a handle starts its drag, elsewhere the selection clears.
		if (activated && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		{
			DragKind kind = DragKind::None;
			const int32_t index = hit(kind);
			m_Drag = kind;
			m_Selected = index;
		}
		if (activated && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
		{
			DragKind kind = DragKind::None;
			const int32_t index = hit(kind);
			if (index >= 0)
				m_Selected = index;
			m_MenuPosition = ToCurve(canvas, io.MousePos);
			ImGui::OpenPopup("CurveMenu");
		}
		if (active && m_Drag != DragKind::None && m_Selected >= 0 && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f) &&
			(io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f))
		{
			const uint32_t index = static_cast<uint32_t>(m_Selected);
			const FloatCurve::Point point = curve.GetPoint(index);
			if (m_Drag == DragKind::Point)
			{
				const glm::vec2 target = ToCurve(canvas, io.MousePos);
				const float parameter = ClampParameter(target.x, options);
				const float value = ClampValue(target.y, options);
				curve.EditPoint(index, parameter, value);
				// Points stay sorted: the dragged one may have passed a neighbor.
				for (uint32_t i = 0; i < curve.GetPointCount(); ++i)
				{
					const FloatCurve::Point& moved = curve.GetPoint(i);
					if (moved.Parameter == parameter && moved.Value == value && moved.InTangent == point.InTangent && moved.OutTangent == point.OutTangent)
					{
						m_Selected = static_cast<int32_t>(i);
						break;
					}
				}
			}
			else
			{
				const bool out = m_Drag == DragKind::OutTangent;
				const ImVec2 center = ToScreen(canvas, point.Parameter, point.Value);
				const float pixelsPerParameter = (canvas.Max.x - canvas.Min.x) / (m_ViewEnd.x - m_ViewBegin.x);
				const float pixelsPerValue = (canvas.Max.y - canvas.Min.y) / (m_ViewEnd.y - m_ViewBegin.y);
				// Out handles stay right of their point, in handles left of it (as Esoterica locks them to their half).
				const float offsetX = out ? std::max(io.MousePos.x - center.x, 1.0f) : std::min(io.MousePos.x - center.x, -1.0f);
				const float offsetY = io.MousePos.y - center.y;
				const float slope = (-offsetY / pixelsPerValue) / (offsetX / pixelsPerParameter);
				const float tangent = std::clamp(slope * GetSegmentLength(curve, index, out), -c_MaxTangent, c_MaxTangent);
				if (point.Mode == FloatCurve::TangentMode::Locked)
				{
					curve.SetPointInTangent(index, tangent);
					curve.SetPointOutTangent(index, tangent);
				}
				else if (out)
				{
					curve.SetPointOutTangent(index, tangent);
				}
				else
				{
					curve.SetPointInTangent(index, tangent);
				}
			}
			result.Changed = true;
			m_Dragged = true;
		}
		if (deactivated && m_Drag != DragKind::None)
		{
			result.Finished = m_Dragged;
			m_Drag = DragKind::None;
			m_Dragged = false;
		}

		// Keys act on the canvas under the mouse, never while a field takes typing (the point's fields, a popup's).
		const bool keys = hovered && !io.WantTextInput;
		if (hovered)
		{
			if (KeymapInput::IsPressed(KeymapActions::c_CurvePan))
				m_Panning = true;
			const float zoom = KeymapInput::GetWheel(KeymapActions::c_CurveZoom);
			const float zoomTime = KeymapInput::GetWheel(KeymapActions::c_CurveZoomHorizontal);
			const float zoomValues = KeymapInput::GetWheel(KeymapActions::c_CurveZoomVertical);
			const glm::vec2 wheel(zoom + zoomTime, zoom + zoomValues);
			if (wheel.x != 0.0f || wheel.y != 0.0f)
			{
				// Around the mouse: the point under it stays there.
				const glm::vec2 anchor = ToCurve(canvas, io.MousePos);
				const glm::vec2 scale = glm::clamp(glm::vec2(1.0f) - wheel * c_ZoomStep, glm::vec2(0.5f), glm::vec2(2.0f));
				const glm::vec2 begin = anchor + (m_ViewBegin - anchor) * scale;
				const glm::vec2 end = anchor + (m_ViewEnd - anchor) * scale;
				if (end.x - begin.x > c_MinViewLength && end.y - begin.y > c_MinViewLength && std::isfinite(begin.x + begin.y + end.x + end.y))
				{
					m_ViewBegin = begin;
					m_ViewEnd = end;
				}
			}
			if (keys && KeymapInput::IsPressed(KeymapActions::c_CurveFrameAll))
				m_FrameRequested = true;
			if (keys && m_Selected >= 0 && curve.GetPointCount() > 1 && KeymapInput::IsPressed(KeymapActions::c_CurveDelete))
			{
				curve.RemovePoint(static_cast<uint32_t>(m_Selected));
				m_Selected = -1;
				result.Changed = true;
				result.Finished = true;
			}
			DragKind kind = DragKind::None;
			if (keys && KeymapInput::IsPressed(KeymapActions::c_CurveAddPoint) && hit(kind) < 0 && curve.GetPointCount() < FloatCurve::c_MaxPoints)
			{
				const glm::vec2 position = ToCurve(canvas, io.MousePos);
				InsertPoint(curve, ClampParameter(position.x, options), ClampValue(position.y, options));
				m_Selected = -1;
				result.Changed = true;
				result.Finished = true;
			}
		}
		if (m_Panning)
		{
			if (KeymapInput::IsDragging(KeymapActions::c_CurvePan))
			{
				const float pixelsPerParameter = (canvas.Max.x - canvas.Min.x) / (m_ViewEnd.x - m_ViewBegin.x);
				const float pixelsPerValue = (canvas.Max.y - canvas.Min.y) / (m_ViewEnd.y - m_ViewBegin.y);
				const glm::vec2 shift(-io.MouseDelta.x / pixelsPerParameter, io.MouseDelta.y / pixelsPerValue);
				m_ViewBegin += shift;
				m_ViewEnd += shift;
			}
			else
			{
				m_Panning = false;
			}
		}
		result |= DrawContextMenu(curve, options);
		if (m_FrameRequested)
			Frame(curve, options);

		// Drawing, after the edits of this frame.
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(origin, ImVec2(origin.x + canvasSize.x, origin.y + canvasSize.y), Color(colors.Chrome), ImGui::GetStyle().FrameRounding);
		drawList->PushClipRect(origin, ImVec2(origin.x + canvasSize.x, origin.y + canvasSize.y), true);
		DrawGrid(drawList, canvas, options.Unit);
		drawList->PushClipRect(canvas.Min, canvas.Max, true);
		// The parameters the curve is read over, lighter: outside them values are never asked.
		const ImVec2 usedMin = ToScreen(canvas, options.ParameterMin, m_ViewEnd.y);
		const ImVec2 usedMax = ToScreen(canvas, std::max(options.ParameterMin, options.ParameterMax), m_ViewBegin.y);
		drawList->AddRectFilled(ImVec2(std::max(usedMin.x, canvas.Min.x), canvas.Min.y), ImVec2(std::min(usedMax.x, canvas.Max.x), canvas.Max.y), Color(colors.Panel, 0.6f));
		if (options.ValueColor && curve.HasPoints())
		{
			// The colors the curve's values stand for, along the time the view shows, at the canvas's foot.
			const float stripHeight = fontSize * 0.6f;
			DrawValueStrip(drawList, curve, options.ValueColor, ImVec2(canvas.Min.x, canvas.Max.y - stripHeight), canvas.Max, m_ViewBegin.x, m_ViewEnd.x);
		}
		if (curve.HasPoints())
		{
			const int samples = std::clamp(static_cast<int>((canvas.Max.x - canvas.Min.x) * 0.5f), 2, 2048);
			std::vector<ImVec2> line(static_cast<size_t>(samples));
			for (int i = 0; i < samples; ++i)
			{
				const float parameter = m_ViewBegin.x + (m_ViewEnd.x - m_ViewBegin.x) * static_cast<float>(i) / static_cast<float>(samples - 1);
				line[static_cast<size_t>(i)] = ToScreen(canvas, parameter, curve.Evaluate(parameter));
			}
			drawList->AddPolyline(line.data(), samples, Color(colors.Accent), std::max(1.5f, fontSize * 0.12f));
		}
		for (uint32_t i = 0; i < curve.GetPointCount(); ++i)
		{
			const FloatCurve::Point& point = curve.GetPoint(i);
			const ImVec2 center = ToScreen(canvas, point.Parameter, point.Value);
			const bool selected = static_cast<int32_t>(i) == m_Selected;
			if (selected)
			{
				for (const bool out : { false, true })
				{
					if ((out && i + 1 >= curve.GetPointCount()) || (!out && i == 0))
						continue;
					const ImVec2 handle = GetTangentHandle(canvas, curve, i, out);
					drawList->AddLine(center, handle, Color(colors.Info));
					drawList->AddCircleFilled(handle, radius * 0.8f, Color(colors.Info));
					if (!options.ProbeKey.empty())
					{
						ItemProbe::RecordRect(fmt::format("{}.{}{}", options.ProbeKey, out ? "Out" : "In", i), ImVec2(handle.x - radius, handle.y - radius),
							ImVec2(handle.x + radius, handle.y + radius), true, 0, fmt::format("{:.3f}", out ? point.OutTangent : point.InTangent));
					}
				}
			}
			drawList->AddCircleFilled(center, radius, Color(selected ? colors.AccentHover : colors.Text));
			if (!options.ProbeKey.empty())
			{
				ItemProbe::RecordRect(fmt::format("{}.Point{}", options.ProbeKey, i), ImVec2(center.x - radius, center.y - radius), ImVec2(center.x + radius, center.y + radius),
					true, 0, fmt::format("{:.3f}, {:.3f}", point.Parameter, point.Value));
			}
		}
		drawList->PopClipRect();
		drawList->PopClipRect();
		drawList->AddRect(origin, ImVec2(origin.x + canvasSize.x, origin.y + canvasSize.y), Color(hovered ? colors.AccentMuted : colors.Border), ImGui::GetStyle().FrameRounding);

		if (hovered && m_Drag == DragKind::None)
		{
			DragKind kind = DragKind::None;
			const int32_t index = hit(kind);
			if (index >= 0 && kind == DragKind::Point)
			{
				const FloatCurve::Point& point = curve.GetPoint(static_cast<uint32_t>(index));
				UI::Tooltip(fmt::format("{:.3f}, {:.3f}", point.Parameter, point.Value));
			}
		}

		// The selected point's time and value, typed or dragged (a value from a drag of the canvas would be a pixel's worth off).
		if (m_Selected >= 0 && UI::BeginPropertyTable("CurvePoint"))
		{
			const uint32_t index = static_cast<uint32_t>(m_Selected);
			const FloatCurve::Point point = curve.GetPoint(index);
			const PropertyInfo time = MakePointField("Time", options.ParameterMin, std::max(options.ParameterMin, options.ParameterMax),
				"Where the point is along the curve: 0 is the start, 1 the end");
			const PropertyInfo value = MakePointField("Value", options.Min, options.Max,
				options.Unit.empty() ? std::string("The curve's value at the point") : fmt::format("The curve's value at the point ({})", options.Unit));
			const std::string timeProbe = options.ProbeKey.empty() ? std::string() : fmt::format("{}.Time", options.ProbeKey);
			const std::string valueProbe = options.ProbeKey.empty() ? std::string() : fmt::format("{}.Value", options.ProbeKey);
			PropertyValue parameter = point.Parameter;
			UI::PropertyLabel(time.DisplayName, time.Tooltip, timeProbe);
			const PropertyEditResult timeEdit = DrawPropertyWidget(time, parameter, scene, PropertyWidgetOptions { .ProbeKey = timeProbe });
			PropertyValue number = point.Value;
			UI::PropertyLabel(options.Unit.empty() ? std::string(value.DisplayName) : fmt::format("Value ({})", options.Unit), value.Tooltip, valueProbe);
			const PropertyEditResult valueEdit = DrawPropertyWidget(value, number, scene, PropertyWidgetOptions { .ProbeKey = valueProbe });
			UI::EndPropertyTable();
			if (timeEdit.Changed || timeEdit.Finished || valueEdit.Changed || valueEdit.Finished)
			{
				const float newParameter = ClampParameter(std::get<float>(parameter), options);
				const float newValue = ClampValue(std::get<float>(number), options);
				curve.EditPoint(index, newParameter, newValue);
				// The point keeps its place in the order, or follows it: selected again where it went.
				for (uint32_t i = 0; i < curve.GetPointCount(); ++i)
				{
					const FloatCurve::Point& moved = curve.GetPoint(i);
					if (moved.Parameter == newParameter && moved.Value == newValue)
					{
						m_Selected = static_cast<int32_t>(i);
						break;
					}
				}
				result.Changed |= timeEdit.Changed || valueEdit.Changed;
				result.Finished |= timeEdit.Finished || valueEdit.Finished;
			}
		}

		// How to edit, with the keymap's chords (they follow its preset).
		const std::string hint = fmt::format("{}: add a point   {}: delete it   {}: frame all   Right-click: presets and tangents",
			KeymapInput::GetShortcutText(KeymapActions::c_CurveAddPoint) ? KeymapInput::GetShortcutText(KeymapActions::c_CurveAddPoint) : "Unbound",
			KeymapInput::GetShortcutText(KeymapActions::c_CurveDelete) ? KeymapInput::GetShortcutText(KeymapActions::c_CurveDelete) : "Unbound",
			KeymapInput::GetShortcutText(KeymapActions::c_CurveFrameAll) ? KeymapInput::GetShortcutText(KeymapActions::c_CurveFrameAll) : "Unbound");
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + canvasSize.x);
		ImGui::TextUnformatted(hint.c_str());
		ImGui::PopTextWrapPos();
		ImGui::PopStyleColor();
		if (!options.ProbeKey.empty())
			ItemProbe::Record(fmt::format("{}.Hint", options.ProbeKey), true, 0, hint);
		ImGui::PopID();
		return result;
	}

}
