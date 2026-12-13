#include "Panels/ViewportMeasureTool.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorPlacement.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/SceneRaycast.h"
#include "Editor/ViewportRuler.h"
#include "Editor/ViewportToolSettings.h"
#include "Panels/ViewportSnap.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"

#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace Strata
{

	namespace
	{

		// A ray this close to parallel to the ground (its direction's y) misses it.
		constexpr float c_GroundParallel = 1.0e-4f;
		// Points closer to the camera than this (clip space w) are cut off a ruler's line: a ruler that passes behind the camera
		// is drawn up to there.
		constexpr float c_NearW = 1.0e-3f;

		nlohmann::json ToJson(const glm::vec3& value)
		{
			return nlohmann::json::array({ value.x, value.y, value.z });
		}

		glm::vec2 ClipToScreen(const ViewportToolContext& context, const glm::vec4& clip)
		{
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return context.ImageRect.Min + glm::vec2((ndc.x * 0.5f + 0.5f) * context.ImageRect.Size.x, (0.5f - ndc.y * 0.5f) * context.ImageRect.Size.y);
		}

		bool Contains(const glm::vec2& min, const glm::vec2& max, const ImVec2& point)
		{
			return point.x >= min.x && point.x <= max.x && point.y >= min.y && point.y <= max.y;
		}

	}

	std::optional<glm::vec3> ViewportMeasureTool::FindPoint(const ViewportToolContext& context, const glm::vec2& mouse, bool snap,
		std::optional<SnapHit>* outHit)
	{
		EditorContext& editor = context.GetEditor();
		Scene& scene = *editor.GetActiveScene();
		if (outHit)
			outHit->reset();
		if (snap)
		{
			// The element targets only: a ruler measures between things, never to a step or the cursor.
			ViewportToolSettings settings = editor.GetViewport().GetToolSettings();
			settings.SnapTo = SnapTargets { SnapTarget::Vertex, SnapTarget::Edge, SnapTarget::EdgeCenter };
			if (std::optional<SnapRequest> request = ViewportSnap::MakeRequest(context, settings))
			{
				request->Point = mouse - context.ImageRect.Min;
				if (const std::optional<SnapHit> hit = TransformSnap::FindTarget(scene, *request))
				{
					if (outHit)
						*outHit = hit;
					return hit->Point;
				}
			}
		}
		const Ray ray = context.GetRay(mouse);
		const ProxyVisibilityFilter visibility = editor.GetViewport().GetVisibility().GetViewFilter(context.Slot);
		if (const std::optional<SceneRayHit> hit = SceneRaycast::Cast(scene, ray, std::numeric_limits<float>::max(), {}, SceneQueryFilter { visibility, {} }))
			return hit->Point;
		if (std::abs(ray.Direction.y) > c_GroundParallel)
		{
			const float distance = -ray.Origin.y / ray.Direction.y;
			if (distance > 0.0f && distance <= EditorPlacement::c_GridFallbackDistance)
				return ray.Origin + ray.Direction * distance;
		}
		return std::nullopt;
	}

	ViewportToolInput ViewportMeasureTool::HandleInput(const ViewportToolContext& toolContext)
	{
		EditorContext& context = toolContext.GetEditor();
		ViewportToolInput claimed;
		const ImGuiIO& io = ImGui::GetIO();
		const bool keysForView = !toolContext.KeysClaimed && !io.WantTextInput && !KeymapInput::IsDragging(KeymapActions::c_Fly)
			&& toolContext.TakesKeys;
		if (keysForView && KeymapInput::IsPressed(KeymapActions::c_MeasureTool, KeymapInput::Route::Direct, false, KeymapInput::Device::Keyboard))
		{
			RunEditorCommand(context, toolContext.Panel.Commands, "viewport.setSettings", { { "gizmo", GizmoOperationToString(GizmoOperation::Measure) } });
			claimed.Keys = true;
		}
		if (context.GetViewport().GetToolSettings().Gizmo != GizmoOperation::Measure)
		{
			m_Drag.reset();
			m_SnapHit.reset();
			return claimed;
		}

		const glm::vec2 mouse(io.MousePos.x, io.MousePos.y);
		const bool snap = KeymapInput::IsDown(KeymapActions::c_SnapInvert);
		if (m_Drag)
		{
			// The drag owns the mouse and the keys until it ends: Escape or a right press drop it, the release leaves the ruler.
			claimed.Mouse = true;
			claimed.Keys = true;
			if (KeymapInput::IsPressed(KeymapActions::c_CancelOperation))
			{
				m_Drag.reset();
				m_SnapHit.reset();
				return claimed;
			}
			if (ImGui::IsMousePosValid())
			{
				if (const std::optional<glm::vec3> point = FindPoint(toolContext, mouse, snap, &m_SnapHit))
					m_Drag->End = *point;
			}
			if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
			{
				const ViewportRuler ruler { m_Drag->Start, m_Drag->End };
				if (ruler.GetLength() >= c_MinLength)
					RunEditorCommand(context, toolContext.Panel.Commands, "viewport.addRuler", { { "start", ToJson(ruler.Start) }, { "end", ToJson(ruler.End) } });
				m_Drag.reset();
				m_SnapHit.reset();
			}
			return claimed;
		}

		m_SnapHit.reset();
		if (!toolContext.Hovered || toolContext.MouseClaimed)
			return claimed;
		// The marker shows where Ctrl snaps before the press.
		if (snap)
			FindPoint(toolContext, mouse, true, &m_SnapHit);
		if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left) || KeymapInput::IsPressed(KeymapActions::c_Orbit))
			return claimed;
		if (m_HoveredRemove >= 0)
		{
			RunEditorCommand(context, toolContext.Panel.Commands, "viewport.clearRulers", { { "index", m_HoveredRemove } });
			m_HoveredRemove = -1;
			claimed.Mouse = true;
			return claimed;
		}
		if (const std::optional<glm::vec3> start = FindPoint(toolContext, mouse, snap, &m_SnapHit))
		{
			m_Drag = Drag { *start, *start };
			claimed.Mouse = true;
		}
		return claimed;
	}

	bool ViewportMeasureTool::Draw(const ViewportToolContext& toolContext)
	{
		EditorContext& context = toolContext.GetEditor();
		const bool enabled = context.GetViewport().GetToolSettings().Gizmo == GizmoOperation::Measure;
		m_RemoveButtons.clear();
		// The view's Rulers overlay off hides them, except while the tool is on (what it measures shows).
		static const std::vector<ViewportRuler> s_None;
		const bool shown = enabled || context.GetViewport().GetView(toolContext.Slot).GetSettings().ShowRulers;
		const std::vector<ViewportRuler>& rulers = shown ? context.GetViewport().GetRulers() : s_None;
		if (!toolContext.DrawList || (rulers.empty() && !enabled))
		{
			m_HoveredRemove = -1;
			return false;
		}
		const ImVec2 min(toolContext.ImageRect.Min.x, toolContext.ImageRect.Min.y);
		toolContext.DrawList->PushClipRect(min, ImVec2(min.x + toolContext.ImageRect.Size.x, min.y + toolContext.ImageRect.Size.y), true);
		for (size_t index = 0; index < rulers.size(); index++)
		{
			DrawRuler(toolContext, rulers[index].Start, rulers[index].End, fmt::format("Viewport.Ruler.{}", index),
				enabled && !m_Drag ? std::optional<size_t>(index) : std::nullopt);
		}
		if (m_Drag)
			DrawRuler(toolContext, m_Drag->Start, m_Drag->End, "Viewport.Ruler.Drag", std::nullopt);
		if (enabled && m_SnapHit)
			ViewportSnap::DrawMarker(toolContext, *m_SnapHit);
		if (enabled && !m_Drag && toolContext.ShowsHints)
			DrawHint(toolContext);
		toolContext.DrawList->PopClipRect();

		// The remove button under the mouse takes the next press (the tool on, the mouse over this view).
		m_HoveredRemove = -1;
		if (toolContext.Hovered && ImGui::IsMousePosValid())
		{
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			for (const RemoveButton& button : m_RemoveButtons)
			{
				if (Contains(button.Min, button.Max, mouse))
					m_HoveredRemove = static_cast<int>(button.Index);
			}
		}
		return m_HoveredRemove >= 0;
	}

	void ViewportMeasureTool::DrawRuler(const ViewportToolContext& toolContext, const glm::vec3& start, const glm::vec3& end,
		const std::string& probe, std::optional<size_t> removable)
	{
		// The segment in clip space, cut where it passes behind the camera.
		const glm::mat4 viewProjection = toolContext.GetProjection() * toolContext.GetViewMatrix();
		glm::vec4 a = viewProjection * glm::vec4(start, 1.0f);
		glm::vec4 b = viewProjection * glm::vec4(end, 1.0f);
		if (!(a.w > c_NearW) && !(b.w > c_NearW))
			return;
		const bool startShown = a.w > c_NearW;
		const bool endShown = b.w > c_NearW;
		if (!startShown)
			a = glm::mix(a, b, (c_NearW - a.w) / (b.w - a.w));
		else if (!endShown)
			b = glm::mix(b, a, (c_NearW - b.w) / (a.w - b.w));
		const glm::vec2 from = ClipToScreen(toolContext, a);
		const glm::vec2 to = ClipToScreen(toolContext, b);
		if (!std::isfinite(from.x) || !std::isfinite(from.y) || !std::isfinite(to.x) || !std::isfinite(to.y))
			return;

		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float font = ImGui::GetFontSize();
		const float thickness = std::max(1.0f, font * c_ThicknessInFontSizes);
		const ImU32 line = UI::ToColorU32(colors.Text);
		const ImU32 outline = UI::ToColorU32(colors.Chrome, 0.85f);
		ImDrawList* drawList = toolContext.DrawList;
		const ImVec2 p0(from.x, from.y);
		const ImVec2 p1(to.x, to.y);
		// Ticks across the ends (the ends the camera sees), as a tape's.
		glm::vec2 direction = to - from;
		const float pixels = glm::length(direction);
		direction = pixels > 1e-3f ? direction / pixels : glm::vec2(1.0f, 0.0f);
		const glm::vec2 across = glm::vec2(-direction.y, direction.x) * font * c_TickInFontSizes;
		const auto tick = [&](const glm::vec2& at, ImU32 color, float width)
		{
			drawList->AddLine(ImVec2(at.x - across.x, at.y - across.y), ImVec2(at.x + across.x, at.y + across.y), color, width);
		};
		drawList->AddLine(p0, p1, outline, thickness * 2.5f);
		if (startShown)
			tick(from, outline, thickness * 2.5f);
		if (endShown)
			tick(to, outline, thickness * 2.5f);
		drawList->AddLine(p0, p1, line, thickness);
		if (startShown)
			tick(from, line, thickness);
		if (endShown)
			tick(to, line, thickness);

		// The label at the middle: the length, and under it the runs and the slope.
		const ViewportRuler ruler { start, end };
		const std::string length = ruler.GetLengthText();
		const std::string detail = ruler.GetDetailText();
		const ImGuiStyle& style = ImGui::GetStyle();
		const ImVec2 lengthSize = ImGui::CalcTextSize(length.c_str());
		// The details smaller, measured at the size they are drawn at (in pixels, as AddText takes it).
		const float detailFont = font * 0.85f;
		const ImVec2 detailSize = ImGui::GetFont()->CalcTextSizeA(detailFont, std::numeric_limits<float>::max(), 0.0f, detail.c_str());
		const float buttonSize = removable ? font : 0.0f;
		const float width = std::max(lengthSize.x + (removable ? buttonSize + style.ItemInnerSpacing.x : 0.0f), detailSize.x);
		const float height = lengthSize.y + detailSize.y;
		const glm::vec2 middle = (from + to) * 0.5f;
		const ImVec2 padding(style.FramePadding.x, style.FramePadding.y * 0.5f);
		// Under the middle; a short ruler's label would cover its end ticks, so it goes below the ticks it would reach.
		float top = middle.y + font * 0.6f;
		const float reach = font * c_TickInFontSizes + thickness * 2.5f;
		for (const glm::vec2& tip : { from, to })
		{
			const bool under = tip.x + reach >= middle.x - width * 0.5f - padding.x && tip.x - reach <= middle.x + width * 0.5f + padding.x;
			if (under && tip.y + reach + padding.y > top)
				top = tip.y + reach + padding.y;
		}
		const ImVec2 labelMin(middle.x - width * 0.5f, top);
		const ImVec2 boxMin(labelMin.x - padding.x, labelMin.y - padding.y);
		const ImVec2 boxMax(labelMin.x + width + padding.x, labelMin.y + height + padding.y);
		drawList->AddRectFilled(boxMin, boxMax, UI::ToColorU32(colors.Overlay), style.FrameRounding);
		drawList->AddText(labelMin, UI::ToColorU32(colors.Text), length.c_str());
		drawList->AddText(nullptr, detailFont, ImVec2(labelMin.x, labelMin.y + lengthSize.y), UI::ToColorU32(colors.TextSecondary), detail.c_str());
		UI::ItemProbe::RecordRect(probe, boxMin, boxMax, true, 0, length);
		if (removable)
		{
			const glm::vec2 buttonMin(labelMin.x + width - buttonSize, labelMin.y + (lengthSize.y - buttonSize) * 0.5f);
			const glm::vec2 buttonMax = buttonMin + glm::vec2(buttonSize);
			// The one under the mouse (last frame) on the control color, its icon in the text's.
			const bool hovered = m_HoveredRemove == static_cast<int>(*removable);
			if (hovered)
				drawList->AddRectFilled(ImVec2(buttonMin.x, buttonMin.y), ImVec2(buttonMax.x, buttonMax.y), UI::ToColorU32(colors.Control), style.FrameRounding);
			const ImVec2 iconSize = ImGui::CalcTextSize(Icons::X);
			drawList->AddText(ImVec2(buttonMin.x + (buttonSize - iconSize.x) * 0.5f, buttonMin.y + (buttonSize - iconSize.y) * 0.5f),
				UI::ToColorU32(hovered ? colors.Text : colors.TextSecondary), Icons::X);
			UI::ItemProbe::RecordRect(probe + ".Remove", ImVec2(buttonMin.x, buttonMin.y), ImVec2(buttonMax.x, buttonMax.y));
			m_RemoveButtons.push_back({ buttonMin, buttonMax, *removable });
		}
	}

	void ViewportMeasureTool::DrawHint(const ViewportToolContext& toolContext)
	{
		// What the tool does and the way back to moving, at the image's bottom left, as the Resize tool's hint; the short form
		// where the long one would be cut off (a view of the quad layout).
		const EditorKeymap& keymap = KeymapInput::GetKeymap();
		if (m_Hint.empty() || m_HintKeymap != &keymap || m_HintKeymapVersion != keymap.GetVersion())
		{
			m_HintKeymap = &keymap;
			m_HintKeymapVersion = keymap.GetVersion();
			m_Hint = "Measure: drag between points; Ctrl snaps the ends to vertices and edges; x removes a ruler";
			m_ShortHint = "Drag: measure; Ctrl: snap; x: remove";
			if (const char* chord = KeymapInput::GetShortcutText(KeymapActions::c_GizmoMove))
			{
				m_Hint += fmt::format(" ({}: back to Move)", chord);
				m_ShortHint += fmt::format(" ({}: Move)", chord);
			}
		}
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float font = ImGui::GetFontSize();
		const ViewportImageArea& image = toolContext.ImageRect;
		const ImVec2 padding = ImGui::GetStyle().WindowPadding;
		const ImVec2 position(image.Min.x + padding.x, image.Min.y + image.Size.y - padding.y - font);
		const bool fits = ImGui::CalcTextSize(m_Hint.c_str()).x + padding.x * 2.0f <= image.Size.x;
		const char* text = fits ? m_Hint.c_str() : m_ShortHint.c_str();
		const ImVec2 textSize = ImGui::CalcTextSize(text);
		toolContext.DrawList->AddRectFilled(ImVec2(position.x - padding.x * 0.5f, position.y - padding.y * 0.25f),
			ImVec2(position.x + textSize.x + padding.x * 0.5f, position.y + textSize.y + padding.y * 0.25f), UI::ToColorU32(colors.Overlay),
			ImGui::GetStyle().FrameRounding);
		toolContext.DrawList->AddText(position, UI::ToColorU32(colors.TextSecondary), text);
		UI::ItemProbe::RecordRect("Viewport.MeasureHint", position, ImVec2(position.x + textSize.x, position.y + textSize.y), true, 0, text);
	}

}
