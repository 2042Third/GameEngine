#include "Panels/ViewportPanel.h"

#include "Editor/AssetBounds.h"
#include "Editor/ClipPlayback.h"
#include "Editor/CommandJournal.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorNavigation.h"
#include "Editor/EditorNotifications.h"
#include "Editor/EditorPlacement.h"
#include "Editor/EditorPreferences.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/SceneBounds.h"
#include "Editor/SceneQuery.h"
#include "Editor/SceneRaycast.h"
#include "Editor/SceneView.h"
#include "Editor/SceneViewActions.h"
#include "Editor/UIRectEdit.h"
#include "Editor/ViewportRenderer.h"
#include "Editor/ViewportSelection.h"
#include "Panels/SceneViewMenu.h"
#include "Panels/ViewportToolbar.h"
#include "UI/AnimationBoneMaskView.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/EditorShell.h"
#include "UI/EntityIcons.h"
#include "UI/FieldDrag.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/PropertyWidgets.h"
#include "UI/TextFormat.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationPreview.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Input/Input.h>
#include <Strata/Navigation/NavigationComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Runtime/GameGraphicsService.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneServices.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	namespace
	{

		// Whether an action of the views is bound to Tab (with any modifiers: Shift+Tab navigates backwards).
		bool ViewBindsTab(const EditorKeymap& keymap)
		{
			for (const std::string_view action : { KeymapActions::c_TogglePrefabEdit, KeymapActions::c_ToggleSnap })
			{
				for (const KeyChord& chord : keymap.GetChords(action))
				{
					if (chord.Kind == KeyChordKind::Key && chord.Key == Key::Tab)
						return true;
				}
			}
			return false;
		}

		// Widths of the camera popup's fields, in text heights.
		constexpr float c_CameraFieldWidthInFontSizes = 11.0f;
		// The scene load card's width, in text heights.
		constexpr float c_SceneLoadCardInFontSizes = 22.0f;
		// The agent flash's outline, in text heights (2 pixels at the base text size), and how many entities it outlines.
		constexpr float c_AgentFlashThicknessInFontSizes = 1.0f / 7.0f;
		constexpr size_t c_MaxAgentFlashEntities = 64;
		// The gap between sub-views (a hairline: 2 pixels at the base text size), how wide a splitter takes the mouse, and the
		// active view's outline, in text heights.
		constexpr float c_SplitterGapInFontSizes = 1.0f / 7.0f;
		constexpr float c_SplitterGrabInFontSizes = 0.5f;
		// The active view's outline (at least two pixels: a hairline does not show at a glance which view the chips change).
		constexpr float c_ActiveOutlineInFontSizes = 1.0f / 7.0f;
		constexpr float c_MinActiveOutlinePixels = 2.0f;
		// The box selection's rectangle: its outline and how opaque its fill is.
		constexpr float c_BoxOutlineInFontSizes = 1.0f / 14.0f;
		constexpr float c_BoxFillAlpha = 0.12f;
		// Hover picking: how often the entity under the mouse is read back, and how strong its tint is.
		constexpr std::chrono::milliseconds c_HoverInterval { 60 };
		constexpr float c_HoverTintAlpha = 0.15f;

		// Per-view ids, made once (the views are drawn every frame).
		constexpr std::array<const char*, EditorViewport::c_MaxViews> c_ImageProbes = { "Viewport.Image", "Viewport.Image.2", "Viewport.Image.3",
			"Viewport.Image.4" };
		constexpr std::array<const char*, EditorViewport::c_MaxViews> c_LegendProbes = { "Viewport.Legend", "Viewport.Legend.2", "Viewport.Legend.3",
			"Viewport.Legend.4" };
		constexpr std::array<const char*, EditorViewport::c_MaxViews> c_SceneImageIds = { "SceneImage1", "SceneImage2", "SceneImage3", "SceneImage4" };

		const char* GetSlotId(const std::array<const char*, EditorViewport::c_MaxViews>& ids, uint32_t slot)
		{
			return ids[slot >= 1 && slot <= EditorViewport::c_MaxViews ? slot - 1 : 0];
		}

		// The layout chip's text while one view is maximized: the layout it returns to, and that one view fills the panel.
		const char* GetMaximizedLayoutName(SceneLayout layout)
		{
			switch (layout)
			{
				case SceneLayout::SideBySide:
					return "Side by Side \xC2\xB7 maximized";
				case SceneLayout::Stacked:
					return "Stacked \xC2\xB7 maximized";
				case SceneLayout::Quad:
					return "Quad \xC2\xB7 maximized";
				default:
					return "Single";
			}
		}

		float GetSplitterGap()
		{
			return std::max(1.0f, std::floor(ImGui::GetFontSize() * c_SplitterGapInFontSizes));
		}

		// Whether an ImGui item of the Scene view's window is hovered or active (a chip being pressed): a press in the image
		// then belongs to it, not to the view. Items of other panels never keep the view from its presses: a field still
		// being edited in the Inspector or a search box ends its edit when the view is clicked (ImGui deactivates it later in
		// the frame), and that click picks, orbits or flies at once, as the wheel turns the camera while the field is active.
		// The window's own move id (set by ImGui while a press on it is held) is no item.
		bool IsAnotherItemInUse()
		{
			const ImGuiContext& g = *ImGui::GetCurrentContext();
			const ImGuiWindow* window = ImGui::GetCurrentWindow();
			const bool activeHere = g.ActiveId != 0 && g.ActiveId != window->MoveId && g.ActiveIdWindow
				&& g.ActiveIdWindow->RootWindow == window->RootWindow;
			return ImGui::IsAnyItemHovered() || activeHere;
		}

		// A length of shadow texels for people: millimeters, centimeters or meters.
		std::string FormatTexelSize(float meters)
		{
			if (meters < 0.01f)
				return fmt::format("{:.1f} mm", meters * 1000.0f);
			if (meters < 1.0f)
				return fmt::format("{:.1f} cm", meters * 100.0f);
			return fmt::format("{:.2f} m", meters);
		}

		// The shadows view's ramp color at a ratio of screen pixels per shadow texel (as Overlay/ShadowView.frag mixes it).
		ImVec4 GetShadowRatioColor(const std::array<glm::vec4, 3>& ramp, float pixelsPerTexel)
		{
			const float t = std::clamp(std::log2(std::max(pixelsPerTexel, 1e-6f)), 0.0f, 2.0f);
			const glm::vec4 color = t < 1.0f ? glm::mix(ramp[0], ramp[1], t) : glm::mix(ramp[1], ramp[2], t - 1.0f);
			return ImVec4(color.r, color.g, color.b, 1.0f);
		}

		// The shadows view's legend: the ramp's three colors with their shares of the covered receivers (each pixel counted at
		// the color nearest its ratio, half a stop either side), then a line per cascade with its slice, texel size and median.
		void AddShadowViewLegend(const ShadowViewStats& stats, const std::array<glm::vec4, 3>& ramp, std::vector<UI::LegendLine>& lines)
		{
			// Bins from the ratio's half stops between the ramp's colors (1.41 and 2.83 pixels per texel).
			constexpr uint32_t c_YellowFirstBin = (4 * 2 + 1) * RenderData::c_ShadowViewBinsPerStop / 2;
			constexpr uint32_t c_RedFirstBin = (4 * 2 + 3) * RenderData::c_ShadowViewBinsPerStop / 2;
			std::array<uint64_t, 3> pixels = {};
			for (uint32_t cascade = 0; cascade < stats.CascadeCount; cascade++)
			{
				for (uint32_t bin = 0; bin < RenderData::c_ShadowViewBins; bin++)
					pixels[bin < c_YellowFirstBin ? 0 : (bin < c_RedFirstBin ? 1 : 2)] += stats.Bins[cascade][bin];
			}
			const double covered = static_cast<double>(std::max(stats.Covered.Pixels, 1u));
			constexpr std::array<const char*, 3> names = { "1 px per texel or finer", "2 px", "4 px or coarser" };
			for (size_t step = 0; step < names.size(); step++)
			{
				const ImVec4 color(ramp[step].r, ramp[step].g, ramp[step].b, 1.0f);
				lines.push_back({ color, names[step], fmt::format("{:.0f}%", 100.0 * static_cast<double>(pixels[step]) / covered) });
			}
			for (uint32_t cascade = 0; cascade < stats.CascadeCount; cascade++)
			{
				const ShadowCascadeStats& layout = stats.Cascades[cascade];
				const ShadowViewRatioStats& ratio = stats.PerCascade[cascade];
				lines.push_back({ GetShadowRatioColor(ramp, ratio.MedianPixelsPerTexel), fmt::format("C{} {:.1f}-{:.1f} m", cascade, layout.Near, layout.Far),
					ratio.Pixels > 0 ? fmt::format("{}, median {:.2f}", FormatTexelSize(layout.WorldPerTexel), ratio.MedianPixelsPerTexel)
						: fmt::format("{}, no receivers", FormatTexelSize(layout.WorldPerTexel)) });
			}
		}

	}

	EditorPanelWindowOptions ViewportPanel::GetWindowOptions(EditorPanelContext&)
	{
		EditorPanelWindowOptions options;
		options.NoPadding = true;
		options.Flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
		return options;
	}

	void ViewportPanel::OnImGuiRender(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		EditorViewport& viewport = context.GetViewport();
		m_Focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
		if (!m_NavigationRead || m_NavigationVersion != context.GetPreferences().GetVersion())
		{
			m_Navigation = EditorNavigation::GetOptions(context.GetPreferences());
			m_NavigationVersion = context.GetPreferences().GetVersion();
			m_NavigationRead = true;
		}

		// The toolbar strip at the top holds the chips (ViewportToolbar), so none of them ever covers an image. The views fill
		// the rest of the panel, each rendered in framebuffer pixels (Retina displays have more than one per unit).
		const ImGuiStyle& style = ImGui::GetStyle();
		// As many rows as the chips took in the last frame (a narrow view wraps them).
		const ViewportToolbar::Layout layout = ViewportToolbar::Compute(m_ChipStrip.Rows);
		m_AreaMin = layout.ImageMin;
		m_AreaSize = ImVec2(std::max(layout.ImageSize.x, 0.0f), std::max(layout.ImageSize.y, 0.0f));
		// The 2D canvas mode is view 1's: it shows alone while the mode is on, and the toolbar acts on it.
		const bool canvasMode = CanvasModeView::IsActive(context);
		if (canvasMode && viewport.GetActiveViewSlot() != 1)
		{
			// Through the layout command, as every layout change the person makes.
			nlohmann::json parameters = { { "activeView", 1 } };
			if (viewport.GetMaximizedFrom())
				parameters["maximized"] = 0;
			RunEditorCommand(context, panelContext.Commands, "viewport.setLayout", parameters);
		}
		// A panel with no room under its toolbar (a window shrunk to almost nothing) draws nothing. The cursor moves to the image
		// area only when it follows: ImGui refuses a window whose cursor was moved past its contents without an item there.
		if (m_AreaSize.x < 1.0f || m_AreaSize.y < 1.0f)
		{
			Reset(context);
			return;
		}
		ImGui::SetCursorScreenPos(m_AreaMin);
		// The images are no ImGui items: ImGuizmo starts a drag only while no item is hovered or active, so an item there would
		// keep a handle from answering in the first frame the mouse is on it. The views take presses at the window's level
		// (when no other item is hovered or active), and presses on the window's background never move it (when it floats).
		// The Dummy only gives the window its content size.
		ImGui::Dummy(m_AreaSize);
		ImGui::GetCurrentWindow()->BgClickFlags = ImGuiWindowBgClickFlags_None;

		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		// The area's background shows in the gaps between the sub-views.
		drawList->AddRectFilled(m_AreaMin, ImVec2(m_AreaMin.x + m_AreaSize.x, m_AreaMin.y + m_AreaSize.y), ImGui::GetColorU32(colors.Chrome));
		if (!canvasMode)
			DrawSplitters(panelContext, m_AreaMin, m_AreaSize);
		const SceneViewList<SubView*> shown = LayOutSubViews(panelContext, m_AreaMin, m_AreaSize, canvasMode);
		UpdateAgentFlash(context);
		m_Drag.reset();
		SubView* keyTarget = FindKeyTarget(context, shown);
		// The active view is outlined while more than one shows.
		const bool outlineActive = shown.size() > 1;
		for (SubView* sub : shown)
		{
			sub->ShowsHints = keyTarget ? sub == keyTarget : sub->Slot == viewport.GetActiveViewSlot();
			DrawSubView(panelContext, *sub, canvasMode, sub == keyTarget, outlineActive && sub->Slot == viewport.GetActiveViewSlot());
		}
		// Without a view taking the keys the selection's shortcuts still work while the panel has the focus.
		if (!keyTarget && !canvasMode)
			HandleShortcuts(panelContext, nullptr);
		// A drag that left every view ends its ghost.
		if (!m_Drag && viewport.GetPlacementPreview().IsActive())
			viewport.GetPlacementPreview().Clear();
		ViewportToolbar::DrawBackground(drawList, layout, context);

		// The chips of the active view, in the toolbar from its left; the agent's at its right. The last chips that do not fit
		// with their labels are drawn as icons (their labels in their tooltips), and those that do not fit even so on the rows
		// under the first.
		ImGui::PushClipRect(layout.Min, layout.Max, true);
		ImGui::SetCursorScreenPos(layout.ChipsMin);
		const float agentWidth = PrepareAgentChip(panelContext);
		{
			const float agentRoom = agentWidth > 0.0f ? agentWidth + style.ItemSpacing.x * 2.0f : 0.0f;
			UI::ChipStrip strip(m_ChipStrip, layout.Max.x - layout.ChipsMin.x - agentRoom);
			DrawChips(panelContext, GetSubView(viewport.GetActiveViewSlot()).Piloting);
			DrawPreviewChip(panelContext);
		}
		if (agentWidth > 0.0f)
			DrawAgentChip(panelContext, layout.Max.x - style.ItemSpacing.x, layout.ChipsMin.y, agentWidth);
		ImGui::PopClipRect();
		DrawPlacementLabel(context);
		DrawSelectMenu(context);
		DrawSimilarMenu(panelContext);
		if (context.IsSceneLoading())
			DrawSceneLoadOverlay(context);
	}

	ViewportPanel::SubView& ViewportPanel::GetSubView(uint32_t slot)
	{
		ST_ASSERT(slot >= 1 && slot <= EditorViewport::c_MaxViews, "No view {}", slot);
		return m_SubViews[slot >= 1 && slot <= EditorViewport::c_MaxViews ? slot - 1 : 0];
	}

	const ViewportPanel::SubView& ViewportPanel::GetSubView(uint32_t slot) const
	{
		ST_ASSERT(slot >= 1 && slot <= EditorViewport::c_MaxViews, "No view {}", slot);
		return m_SubViews[slot >= 1 && slot <= EditorViewport::c_MaxViews ? slot - 1 : 0];
	}

	uint32_t ViewportPanel::GetHoveredSlot() const
	{
		for (const SubView& sub : m_SubViews)
		{
			if (sub.Hovered)
				return sub.Slot;
		}
		return 0;
	}

	bool ViewportPanel::IsBoxSelecting() const
	{
		return std::any_of(m_SubViews.begin(), m_SubViews.end(), [](const SubView& sub) { return sub.BoxKeyArmed || (sub.Box && sub.Box->Active); });
	}

	SceneViewList<ViewportPanel::SubView*> ViewportPanel::LayOutSubViews(EditorPanelContext& panelContext, const ImVec2& areaMin, const ImVec2& areaSize,
		bool canvasMode)
	{
		EditorContext& context = panelContext.Context;
		EditorViewport& viewport = context.GetViewport();
		const float gap = GetSplitterGap();
		const SceneViewRects rects = canvasMode
			? SceneViewRects { SceneViewRect { 1, glm::vec2(areaMin.x, areaMin.y), glm::floor(glm::vec2(areaSize.x, areaSize.y)) } }
			: viewport.ComputeViewRects(glm::vec2(areaMin.x, areaMin.y), glm::vec2(areaSize.x, areaSize.y), gap, ImGui::GetFontSize() * c_MinSubViewInFontSizes);
		const ImVec2 viewportScale = ImGui::GetWindowViewport()->FramebufferScale;
		const ImVec2 displayScale = ImGui::GetIO().DisplayFramebufferScale;
		const glm::vec2 pixelScale = ViewportImageArea::ChoosePixelScale(glm::vec2(viewportScale.x, viewportScale.y), glm::vec2(displayScale.x, displayScale.y));
		const bool windowHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
		const bool beside = UI::IsBesideModal();

		SceneViewList<SubView*> shown;
		for (SubView& sub : m_SubViews)
		{
			const auto rect = std::find_if(rects.begin(), rects.end(), [&sub](const SceneViewRect& candidate) { return candidate.Slot == sub.Slot; });
			if (rect == rects.end() || rect->Size.x < 1.0f || rect->Size.y < 1.0f)
			{
				// Outside the layout (or squeezed to nothing): it renders nothing, and what it held ends. Its GPU memory goes once
				// it was hidden for a while (EditorViewport::ReleaseHiddenViews).
				ResetSubView(context, sub);
				viewport.GetView(sub.Slot).SetSize(glm::uvec2(0, 0));
				continue;
			}
			sub.Image.Min = rect->Min;
			sub.Image.Size = rect->Size;
			sub.Image.PixelScale = pixelScale;
			const ImVec2 min(rect->Min.x, rect->Min.y);
			const ImVec2 max(rect->Min.x + rect->Size.x, rect->Min.y + rect->Size.y);
			sub.Hovered = windowHovered && ImGui::IsMouseHoveringRect(min, max);
			sub.LookedAt = beside && ImGui::IsMouseHoveringRect(min, max);
			UI::ItemProbe::RecordRect(GetSlotId(c_ImageProbes, sub.Slot), min, max);
			shown.Add(&sub);
		}
		// A press in a view makes it the active one, whose settings the toolbar shows (any button: a camera drag too), through
		// the layout command as every layout change the person makes.
		const bool pressed = ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)
			|| ImGui::IsMouseClicked(ImGuiMouseButton_Middle);
		for (SubView* sub : shown)
		{
			if (sub->Hovered && pressed && !IsAnotherItemInUse() && sub->Slot != viewport.GetActiveViewSlot())
				RunEditorCommand(context, panelContext.Commands, "viewport.setLayout", { { "activeView", sub->Slot } });
		}
		m_Hovered = std::any_of(shown.begin(), shown.end(), [](const SubView* sub) { return sub->Hovered; });
		return shown;
	}

	void ViewportPanel::DrawSplitters(EditorPanelContext& panelContext, const ImVec2& areaMin, const ImVec2& areaSize)
	{
		EditorContext& context = panelContext.Context;
		EditorViewport& viewport = context.GetViewport();
		if (viewport.GetMaximizedFrom())
			return;
		const SceneLayout layout = viewport.GetLayout();
		const bool column = layout == SceneLayout::SideBySide || layout == SceneLayout::Quad;
		const bool row = layout == SceneLayout::Stacked || layout == SceneLayout::Quad;
		if (!column && !row)
			return;
		// Where the splits fall: the edges of view 1's rectangle that face another view.
		const float minimum = ImGui::GetFontSize() * c_MinSubViewInFontSizes;
		const SceneViewRects rects = viewport.ComputeViewRects(glm::vec2(areaMin.x, areaMin.y), glm::vec2(areaSize.x, areaSize.y),
			GetSplitterGap(), minimum);
		const auto first = std::find_if(rects.begin(), rects.end(), [](const SceneViewRect& rect) { return rect.Slot == 1; });
		if (first == rects.end())
			return;
		// Quad has view 1 at the upper right: the column is its left edge; elsewhere its right edge. The row is its bottom edge.
		const float gap = GetSplitterGap();
		const float columnAt = layout == SceneLayout::Quad ? first->Min.x - gap * 0.5f : first->Min.x + first->Size.x + gap * 0.5f;
		const float rowAt = first->Min.y + first->Size.y + gap * 0.5f;
		const float grab = std::max(gap, ImGui::GetFontSize() * c_SplitterGrabInFontSizes);
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const ImVec2 areaMax(areaMin.x + areaSize.x, areaMin.y + areaSize.y);
		const auto splitter = [&](const char* id, bool vertical, float at)
		{
			const ImVec2 min = vertical ? ImVec2(at - grab * 0.5f, areaMin.y) : ImVec2(areaMin.x, at - grab * 0.5f);
			const ImVec2 max = vertical ? ImVec2(at + grab * 0.5f, areaMax.y) : ImVec2(areaMax.x, at + grab * 0.5f);
			ImGui::SetCursorScreenPos(min);
			ImGui::InvisibleButton(id, ImVec2(max.x - min.x, max.y - min.y));
			UI::ItemProbe::Record(id);
			const bool active = ImGui::IsItemActive();
			// The drag moved the split as a preview; its release stores it through the layout command, as the person's change.
			if (ImGui::IsItemDeactivated())
			{
				const glm::vec2 split = viewport.GetSplit();
				RunEditorCommand(context, panelContext.Commands, "viewport.setLayout", { { "split", { split.x, split.y } } });
			}
			if (active || ImGui::IsItemHovered())
			{
				ImGui::SetMouseCursor(vertical ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
				const ImVec2 lineMin = vertical ? ImVec2(at - gap * 0.5f, areaMin.y) : ImVec2(areaMin.x, at - gap * 0.5f);
				const ImVec2 lineMax = vertical ? ImVec2(at + gap * 0.5f, areaMax.y) : ImVec2(areaMax.x, at + gap * 0.5f);
				drawList->AddRectFilled(lineMin, lineMax, ImGui::GetColorU32(colors.Accent));
			}
			if (!active)
				return;
			// The split follows the mouse, each side keeping its minimum.
			const float extent = vertical ? areaSize.x : areaSize.y;
			const float mouse = vertical ? ImGui::GetIO().MousePos.x - areaMin.x : ImGui::GetIO().MousePos.y - areaMin.y;
			const float low = extent > minimum * 2.0f ? minimum / extent : 0.5f;
			const float fraction = std::clamp(mouse / extent, std::max(low, EditorViewport::c_MinSplit), std::min(1.0f - low, EditorViewport::c_MaxSplit));
			glm::vec2 split = viewport.GetSplit();
			(vertical ? split.x : split.y) = fraction;
			viewport.SetSplit(split);
		};
		if (column)
			splitter("Viewport.Splitter.Column", true, columnAt);
		if (row)
			splitter("Viewport.Splitter.Row", false, rowAt);
		ImGui::SetCursorScreenPos(areaMin);
	}

	ViewportPanel::SubView* ViewportPanel::FindKeyTarget(EditorContext& context, const SceneViewList<SubView*>& shown)
	{
		for (SubView* sub : shown)
		{
			if (sub->Drag != CameraDrag::None || IsToolActive(*sub))
				return sub;
		}
		for (SubView* sub : shown)
		{
			if (sub->Hovered)
			{
				m_LastHoveredSlot = sub->Slot;
				return sub;
			}
		}
		// An action the search runs (F3) goes to the view the mouse was over last, wherever the mouse and the focus are now.
		if (!KeymapInput::GetTriggered().empty())
		{
			const auto last = std::find_if(shown.begin(), shown.end(), [this](const SubView* sub) { return sub->Slot == m_LastHoveredSlot; });
			if (last != shown.end())
				return *last;
		}
		else if (!m_Focused)
		{
			return nullptr;
		}
		const uint32_t active = context.GetViewport().GetActiveViewSlot();
		const auto found = std::find_if(shown.begin(), shown.end(), [active](const SubView* sub) { return sub->Slot == active; });
		return found != shown.end() ? *found : nullptr;
	}

	bool ViewportPanel::IsOtherSubViewBusy(const SubView& sub) const
	{
		return std::any_of(m_SubViews.begin(), m_SubViews.end(), [&sub](const SubView& other)
		{
			return &other != &sub && (other.Drag != CameraDrag::None || IsToolActive(other));
		});
	}

	void ViewportPanel::DrawSubView(EditorPanelContext& panelContext, SubView& sub, bool canvasMode, bool takesKeys, bool outlined)
	{
		EditorContext& context = panelContext.Context;
		EditorViewport& viewport = context.GetViewport();
		SceneView& sceneView = viewport.GetView(sub.Slot);
		ViewportSettings& settings = sceneView.GetSettings();
		const ImGuiStyle& style = ImGui::GetStyle();
		sub.TakesKeys = takesKeys;
		// The rectangle the layout gave it: the canvas mode letterboxes the image inside.
		const ImVec2 areaMin(sub.Image.Min.x, sub.Image.Min.y);
		const ImVec2 areaMax(sub.Image.Min.x + sub.Image.Size.x, sub.Image.Min.y + sub.Image.Size.y);
		const bool canvas = canvasMode && sub.Slot == 1 && m_CanvasMode.Layout(context, sub.Image);
		if (!canvas && sub.Slot == 1)
			m_CanvasMode.Reset(context);
		const glm::uvec2 size = sub.Image.GetPixelSize();
		// What the view shows of the game is its screen: in canvas mode the canvas at its fit, however it is zoomed (ui.layout,
		// the Inspector's pixels and captures use it).
		const glm::uvec2 screenSize = canvas ? m_CanvasMode.GetScreenPixels() : size;
		sceneView.SetSize(screenSize);
		if (size.x == 0 || size.y == 0 || screenSize.x == 0 || screenSize.y == 0)
		{
			ResetSubView(context, sub);
			return;
		}
		const bool imagePress = sub.Hovered && !IsAnotherItemInUse() && !IsOtherSubViewBusy(sub);
		AcceptAssetDrops(sub);

		// The view's editor camera, on the edited scene and on the running game alike (the Game view shows the game as it
		// is); or, with "Game camera", the scene's primary camera with the editor's overlays, which the editor camera's
		// controls leave alone.
		const float aspectRatio = static_cast<float>(screenSize.x) / static_cast<float>(screenSize.y);
		std::optional<ViewportView> view;
		if (canvas)
		{
			// The canvas over the scene as the game shows it: through the scene's camera, else the editor camera's view, of
			// the part of the screen the zoomed and panned canvas shows.
			view = ResolveViewportView(context, ViewportCameraSource::Scene, aspectRatio, nullptr, 1);
			if (!view)
				view = ResolveViewportView(context, ViewportCameraSource::Editor, aspectRatio, nullptr, 1);
			if (view)
			{
				m_CanvasMode.ApplyView(*view);
				// Still the Scene view: what is hidden for editing (a canvas too) stays out of it.
				view->Visibility = viewport.GetVisibility().GetViewFilter(1);
			}
			sub.Piloting = false;
			sub.Click.reset();
			EndCameraDrag(sub);
			ResetTools(context, sub);
			sub.ToolClaims = {};
			if (!m_CanvasMode.IsDragging())
				HandleSelectionShortcuts(panelContext);
		}
		else
		{
			view = ResolveSceneView(context, aspectRatio, sub.Slot);
			sub.Piloting = view && view->FromScene;
			// The view's tools first: what they claim of the frame's input is theirs, never a shortcut, camera drag or pick.
			const ViewportToolInput claims = view ? HandleToolInput(panelContext, sub, *view) : ViewportToolInput {};
			if (claims.Mouse)
			{
				sub.Click.reset();
				sub.Box.reset();
			}
			if (takesKeys && !claims.Keys && !StopClip(panelContext))
				HandleShortcuts(panelContext, &sub);
			if (!sub.Piloting)
				UpdateCamera(context, sub, (imagePress && !claims.Mouse) || (sub.LookedAt && !IsOtherSubViewBusy(sub)));
			else
				EndCameraDrag(sub);
			UpdateClickPick(context, sub, view, imagePress && !claims.Mouse);
			// The camera may have moved this frame.
			view = ResolveSceneView(context, aspectRatio, sub.Slot);
			if (view)
				UpdateHover(context, sub, *view);
		}
		// An asset dragged over the image: where it would land through the view's final camera (the ghost this view's renderer
		// draws next), and the drop.
		const bool dragged = m_Drag && m_Drag->Slot == sub.Slot;
		if (dragged)
			UpdatePlacement(panelContext, sub, view, canvas);

		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		ViewportRenderer* renderer = sceneView.GetRenderer();
		// The canvas mode draws the game UI, without the editor's overlays, in the letterboxed area.
		ViewportSettings renderSettings = settings;
		renderSettings.ShowGameUI = renderSettings.ShowGameUI || canvas;
		if (renderer)
		{
			renderer->SetPathTracing({ .ShowNormal = sceneView.ShowsNormalPicture() });
			renderer->SetPlanarReflections(sub.Slot == viewport.GetActiveViewSlot());
		}
		// The editor camera at the view's own quality setting (the project's by default, Medium for views 2 to 4), the scene's
		// camera at the game's (the project's, with the players' options while playing).
		const bool rendered = renderer && view && renderer->Render(context, size, *view, renderSettings, view->EditorOverlays && !canvas,
			GetSceneViewQuality(*view, settings.Quality, context.GetGameQuality()), dragged ? &viewport.GetPlacementPreview() : nullptr);
		// A view that shows keeps its GPU memory; one hidden for a while lets it go (EditorViewport::ReleaseHiddenViews).
		if (renderer)
			sceneView.MarkShown(viewport.Now());

		// Everything the view draws stays inside its rectangle.
		ImGui::PushClipRect(areaMin, areaMax, true);
		const ImVec2 imageMin(sub.Image.Min.x, sub.Image.Min.y);
		const ImVec2 imageMax(sub.Image.Min.x + sub.Image.Size.x, sub.Image.Min.y + sub.Image.Size.y);
		if (rendered)
		{
			drawList->AddImage(ViewportToolbar::ToTextureID(renderer->GetOutputTexture()), imageMin, imageMax);
		}
		else
		{
			const ImVec2 padding = style.WindowPadding;
			drawList->AddText(ImVec2(imageMin.x + padding.x, imageMax.y - padding.y - ImGui::GetFontSize()), ImGui::GetColorU32(colors.TextSecondary),
				renderer ? "The scene could not be rendered (see the Console)" : "No GPU: the viewport cannot render");
		}
		// The canvas's outlines and handles, also without an image (a headless editor still edits the layout).
		if (canvas)
			m_CanvasMode.Update(context, sub.Hovered, sub.Hovered || m_Focused);

		if (view)
			DrawAgentFlash(sub, *view);
		// The view's name label goes in its top left corner after the tools (over them): where it ends, so that the tools' strips
		// along the top edge (the modal transform's header) start beside it.
		const float margin = style.ItemSpacing.x;
		sub.LabelMax = ImVec2(sub.Image.Min.x, sub.Image.Min.y);
		if (!canvas)
		{
			const ImVec2 labelSize = SceneViewMenu::MeasureLabel(sceneView.GetCamera(), view && view->FromScene,
				viewport.GetVisibility().IsLocalView(sub.Slot), viewport.GetVisibility().GetHiddenEntityCount(), sub.LabelText);
			sub.LabelMax = ImVec2(sub.Image.Min.x + margin + labelSize.x, sub.Image.Min.y + margin + labelSize.y);
		}
		// The tools draw over the image through the view's final camera: the gizmo first.
		const bool overToolHandle = view && !canvas && DrawTools(panelContext, sub, *view);
		sub.OverToolHandle = overToolHandle;
		// A press on a handle is never a pick: the gizmo takes it as a drag of the handle (ImGuizmo starts drags only in the
		// press's frame, and a handle it drags is under the mouse), or cannot take it while an item of another panel is still
		// active in that frame.
		if (overToolHandle && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		{
			sub.Click.reset();
			sub.Box.reset();
		}
		if (sub.Box && sub.Box->Active)
			DrawBoxSelect(sub);

		if (rendered && settings.DebugView != ViewportDebugView::None)
			DrawDebugViewLegend(context, sub);
		// The view's name in its top left corner, with the view menu (the axes without a numpad). A click on it is never a pick.
		float overlayTop = imageMin.y + margin;
		if (!canvas)
		{
			float labelBottom = overlayTop;
			const SceneViewRequest request = SceneViewMenu::DrawLabel(sub.Slot, ImVec2(imageMin.x + margin, imageMin.y + margin), sceneView.GetCamera(),
				settings, view && view->FromScene, viewport.GetVisibility().IsLocalView(sub.Slot), viewport.GetVisibility().GetHiddenEntityCount(),
				m_Navigation.AutoPerspective, !context.GetSelection().empty(), outlined, sub.LabelText, labelBottom);
			overlayTop = labelBottom + margin;
			if (request.LabelHovered)
				sub.Click.reset();
			if (request.FrameSelection)
				FrameSelection(context, sceneView);
			if (request.FrameAll)
				sceneView.Focus(context, {});
			if (request.ToggleLocalView)
				EditorActions::ToggleLocalView(context, panelContext.Commands, sub.Slot);
			if (request.RevealHidden)
				EditorActions::RevealHidden(context, panelContext.Commands);
		}
		if (!rendered || !renderer->GetSceneRenderer().GetStats().GlobalIlluminationWaitsForPipelines)
			sub.LightWaitsSince.reset();
		else if (!sub.LightWaitsSince)
			sub.LightWaitsSince = viewport.Now();
		if (view)
			DrawOverlays(context, sub, *view, panelContext.Frame, overlayTop);
		if (view && sub.ShowsHints && !canvas)
			DrawPlayingClip(panelContext, sub, view->Notice.empty() ? imageMin.y + margin : imageMin.y + margin * 2.0f + ImGui::GetFrameHeightWithSpacing());
		ImGui::PopClipRect();
		if (outlined)
		{
			// The active view's outline, inside its rectangle so that the splitters stay clear.
			const float thickness = std::max(c_MinActiveOutlinePixels, std::floor(ImGui::GetFontSize() * c_ActiveOutlineInFontSizes));
			drawList->AddRect(ImVec2(areaMin.x + thickness * 0.5f, areaMin.y + thickness * 0.5f), ImVec2(areaMax.x - thickness * 0.5f, areaMax.y - thickness * 0.5f),
				ImGui::GetColorU32(colors.Accent), 0.0f, thickness);
		}
	}

	void ViewportPanel::OnHidden(EditorPanelContext& context)
	{
		// Hidden behind another tab, collapsed or closed: nothing is rendered and held interactions end.
		Reset(context.Context);
	}

	void ViewportPanel::OnDetach(EditorPanelContext& context)
	{
		Reset(context.Context);
	}

	bool ViewportPanel::IsAnimating() const
	{
		const bool cameraDrag = std::any_of(m_SubViews.begin(), m_SubViews.end(), [](const SubView& sub) { return sub.Drag != CameraDrag::None; });
		return cameraDrag || IsToolActive() || m_CanvasMode.IsDragging() || (!m_FlashBounds.empty() && IsFlashing(Now()));
	}

	bool ViewportPanel::IsFlashing(std::chrono::steady_clock::time_point now) const
	{
		// From the clock, not from the last draw: a viewport that stops being drawn mid-flash must not keep the editor at its
		// full frame rate.
		return !m_FlashBounds.empty() && std::chrono::duration<double>(now - m_FlashStart).count() < c_AgentFlashSeconds;
	}

	void ViewportPanel::ResetSubView(EditorContext& context, SubView& sub)
	{
		sub.Hovered = false;
		sub.LookedAt = false;
		sub.Piloting = false;
		sub.Click.reset();
		sub.MenuClick.reset();
		sub.Box.reset();
		sub.BoxKeyArmed = false;
		sub.Hover = {};
		EndCameraDrag(sub);
		ResetTools(context, sub);
		sub.ToolClaims = {};
		sub.OverToolHandle = false;
		sub.Image = {};
	}

	void ViewportPanel::Reset(EditorContext& context)
	{
		m_Focused = false;
		m_Hovered = false;
		m_FlashBounds.clear();
		for (SubView& sub : m_SubViews)
		{
			ResetSubView(context, sub);
			context.GetViewport().GetView(sub.Slot).SetSize(glm::uvec2(0, 0));
		}
		m_CanvasMode.Reset(context);
		m_Drag.reset();
		context.GetViewport().GetPlacementPreview().Clear();
	}

	////////////////////////////////////////////////////////////////////////////////
	// Chips
	////////////////////////////////////////////////////////////////////////////////

	void ViewportPanel::DrawChips(EditorPanelContext& panelContext, bool sceneCamera)
	{
		EditorContext& context = panelContext.Context;
		EditorViewport& viewport = context.GetViewport();
		ViewportSettings& settings = viewport.GetSettings();
		EditorCamera& camera = viewport.GetCamera();

		// Prefab edit mode says so where the person looks, first in the strip: on while the prefab is edited, a click goes back.
		if (context.IsEditingPrefab() && panelContext.Shell)
		{
			bool editing = true;
			const std::string label = fmt::format("Prefab: {}", context.GetEditScene()->GetName());
			const std::string tooltip = fmt::format("Prefab edit mode: the prefab '{}' alone, the scene '{}' waiting behind it. Click to go back to "
				"the scene ({}), asked about unsaved changes first", context.GetEditScene()->GetName(), context.GetParkedScene()->GetName(),
				KeymapInput::WithShortcut("Back", KeymapActions::c_TogglePrefabEdit));
			if (UI::ToggleChip("Viewport.PrefabEdit", Icons::Package, label.c_str(), &editing, tooltip.c_str()))
				panelContext.Shell->LeavePrefabEdit();
			ImGui::SameLine();
		}
		DrawLayoutChip(panelContext);
		ImGui::SameLine();
		if (UI::Chip("Viewport.Camera", Icons::Video, "Camera", "Field of view, clip planes, fly speed and framing"))
			ImGui::OpenPopup("CameraSettings");
		if (ImGui::BeginPopup("CameraSettings"))
		{
			const float fieldWidth = ImGui::GetFontSize() * c_CameraFieldWidthInFontSizes;
			// A drag of these that is cancelled (Undo, Escape, a right click) gives the value back (FieldDrag).
			const float fovBefore = camera.GetFOV();
			float fov = fovBefore;
			ImGui::SetNextItemWidth(fieldWidth);
			if (ImGui::SliderFloat("Field of view", &fov, 10.0f, 120.0f, "%.0f deg"))
				camera.SetFOV(fov);
			if (const std::optional<PropertyValue> start = UI::FieldDrag::TrackLastItem(fovBefore))
				camera.SetFOV(std::get<float>(*start));
			UI::ItemProbe::Record("Viewport.Camera.FieldOfView");
			const glm::vec2 clipBefore(camera.GetNear(), camera.GetFar());
			float clip[2] = { clipBefore.x, clipBefore.y };
			const ImGuiID activeBefore = UI::FieldDrag::GetDrawnActiveItem();
			ImGui::SetNextItemWidth(fieldWidth);
			if (ImGui::DragFloat2("Near / far", clip, 0.1f, EditorCamera::c_MinNear, EditorCamera::c_MaxFar, "%.3g") && !camera.SetClipPlanes(clip[0], clip[1]))
				ST_WARN("The near clip plane must be closer than the far one");
			// Two fields: the pair is the owner of a drag of either.
			if (const std::optional<PropertyValue> start = UI::FieldDrag::Track(ImGui::GetID("ClipPlanes"), clipBefore, activeBefore))
				camera.SetClipPlanes(std::get<glm::vec2>(*start).x, std::get<glm::vec2>(*start).y);
			UI::ItemProbe::Record("Viewport.Camera.ClipPlanes");
			const float speedBefore = camera.GetFlySpeed();
			float speed = speedBefore;
			ImGui::SetNextItemWidth(fieldWidth);
			if (ImGui::DragFloat("Fly speed", &speed, 0.1f, EditorCamera::c_MinFlySpeed, EditorCamera::c_MaxFlySpeed, "%.2f", ImGuiSliderFlags_Logarithmic))
				camera.SetFlySpeed(speed);
			if (const std::optional<PropertyValue> start = UI::FieldDrag::TrackLastItem(speedBefore))
				camera.SetFlySpeed(std::get<float>(*start));
			UI::ItemProbe::Record("Viewport.Camera.FlySpeed");
			ImGui::Separator();
			if (ImGui::MenuItem("Frame Selection", KeymapInput::GetShortcutText(KeymapActions::c_FrameSelection), false, !context.GetSelection().empty()))
				FrameSelection(context, viewport.GetActiveView());
			if (ImGui::MenuItem("Frame All", KeymapInput::GetShortcutText(KeymapActions::c_FrameAll)))
				viewport.GetActiveView().Focus(context, {});
			if (ImGui::MenuItem("Reset View"))
				camera.Reset();
			// What skinned characters of the edited scene show while it does not play (ViewportToolSettings::EditPose).
			ImGui::SeparatorText("Characters while editing");
			// Through the command, as the person's (the activity journal shows the switch); the Animator's Inspector offers the
			// same choices in the same order and words.
			const AnimationEditPose editPose = viewport.GetToolSettings().EditPose;
			for (const AnimationEditPose choice : c_EditPoses)
			{
				const bool clipStart = choice == AnimationEditPose::ClipStart;
				if (ImGui::MenuItem(GetEditPoseLabel(choice), nullptr, editPose == choice) && editPose != choice)
					RunEditorCommand(context, panelContext.Commands, "viewport.setSettings", { { "editPose", AnimationEditPoseToString(choice) } });
				UI::ItemProbe::Record(clipStart ? "Viewport.EditPose.ClipStart" : "Viewport.EditPose.Rest");
				UI::ItemTooltip(clipStart ? "Skinned characters show what they play on start at its first frame (their controller's default "
					"state, else their Animator's clip), as the game shows them before its first update" : "Skinned characters stand in their skeleton's rest pose");
			}
			ImGui::EndPopup();
		}

		ImGui::SameLine();
		UI::ToggleChip("Viewport.Grid", Icons::Grid3x3, "Grid", &settings.ShowGrid, "The grid: the ground, or the plane an axis view faces");
		ImGui::SameLine();
		UI::ToggleChip("Viewport.Outline", Icons::SquareDashed, "Outline", &settings.ShowSelectionOutline, "Outline the selection");
		ImGui::SameLine();
		UI::ToggleChip("Viewport.Gizmos", Icons::Shapes, "Gizmos", &settings.ShowSceneGizmos, "Light, camera and collider shapes");
		ImGui::SameLine();
		UI::ToggleChip("Viewport.SelectThrough", Icons::MousePointerSquareDashed, "Select Through", &settings.SelectThrough,
			"Select Through: a box drawn with a left drag also selects what lies hidden behind other things (Blender's X-ray select)");
		ImGui::SameLine();
		// While a world is open: its cells' squares around the camera.
		if (context.GetWorld())
		{
			UI::ToggleChip("Viewport.CellBounds", Icons::Grid2X2, "Cells", &settings.CellBounds,
				"The squares of the world's cells around the camera: loading (Sulfur), loaded (Ochre) and unloading (gray)");
			ImGui::SameLine();
		}
		// While the scene has a navigation surface: its baked walkable surface around the camera.
		if (const Ref<Scene>& shown = context.GetActiveScene(); shown && !shown->GetRegistry().view<NavMeshSurfaceComponent>().empty())
		{
			// "NavMesh", the component's word: "Navigation" is the camera's in the preferences (Blender's word for moving the view).
			UI::ToggleChip("Viewport.Navigation", Icons::Route, "NavMesh", &settings.Navigation,
				"The walkable surface of the scene's navigation mesh around the camera (its NavMesh Surface's last bake): where agents can go. "
				"Shown anyway while a NavMesh Surface or a NavAgent is selected");
			ImGui::SameLine();
		}
		DrawStatsChip(settings);
		// View settings of the Scene view's editor camera: the Game view always looks the way the game will ship.
		ImGui::SameLine();
		const Ref<Scene>& scene = context.GetActiveScene();
		// Prefab edit mode shows a prefab under the preview sun and sky whatever lights it has (ViewportRenderer).
		const bool prefab = context.IsEditingPrefab();
		SceneRenderOptions previewOptions;
		previewOptions.PreviewEnvironment = true;
		previewOptions.PreviewWhatIsMissing = prefab;
		const bool previewNeeded = scene && SceneRenderer::UsesPreviewLighting(*scene, previewOptions);
		const char* previewTooltip = !settings.PreviewLighting
			? (prefab ? "Show the prefab under a preview sun and sky, its own lights adding to them (editor view only)"
					  : "Light scenes without any light of their own (directional, point, spot, rect or sky light) with a preview sun and sky, so their "
						"shapes read (editor view only: the game stays unlit)")
			: prefab ? "The prefab shows under a preview sun and sky, its own lights adding to them, as it would stand in a scene's daylight. Turn "
					   "it off to see it lit by its own lights alone."
			: (previewNeeded ? "This scene has no light of its own: a preview sun and sky light it here so its shapes read. The game will be unlit "
							   "until it gets lights (the scene camera shows it as the game will)."
							 : "This scene has lights of its own, so it shows as the game will. Preview lighting lights scenes without any light.");
		UI::ToggleChip("Viewport.PreviewLighting", Icons::SunMedium, "Preview lighting", &settings.PreviewLighting, previewTooltip, previewNeeded);
		ImGui::SameLine();
		UI::ToggleChip("Viewport.GameUI", Icons::Gamepad2, "Game UI", &settings.ShowGameUI,
			"Show the game's screen-space UI (its HUD text and UI canvases) in the editor view, where a click selects a UI element; "
			"the game and the scene camera always show it");
		ImGui::SameLine();
		// The canvas mode is view 1's, which shows alone while it is on.
		UI::ToggleChip("Viewport.CanvasMode", Icons::Frame, "2D", &viewport.GetView(1).GetSettings().CanvasMode,
			"Show the selection's UI canvas in 2D at its reference aspect ratio, to place and size its elements with handles");
		ImGui::SameLine();
		DrawDebugViewChip(viewport.GetActiveView());
		ImGui::SameLine();
		DrawQualityChip(panelContext, settings, sceneCamera);
		ImGui::SameLine();
		UI::ToggleChip("Viewport.GameCamera", Icons::Camera, "Game camera", &settings.PilotGameCamera,
			KeymapInput::WithShortcut("Look through the scene's primary camera with the editor's overlays; the editor camera stays where it was",
				KeymapActions::c_GameCamera));
	}

	void ViewportPanel::DrawLayoutChip(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		const EditorViewport& viewport = context.GetViewport();
		const SceneLayout current = viewport.GetMaximizedFrom().value_or(viewport.GetLayout());
		const bool maximized = viewport.GetMaximizedFrom().has_value();
		// A maximized view says so: one view fills the panel, and the chip names the layout it returns to.
		if (UI::Chip("Viewport.Layout", maximized ? Icons::Maximize : Icons::LayoutGrid, maximized ? GetMaximizedLayoutName(current) : GetSceneLayoutName(current),
			KeymapInput::WithShortcut("How many views the Scene view shows, and how; Ctrl+Space shows the view under the mouse alone and back",
				KeymapActions::c_ToggleQuadView)))
		{
			ImGui::OpenPopup("SceneLayout");
		}
		if (!ImGui::BeginPopup("SceneLayout"))
			return;
		DrawLayoutMenuItems(context, panelContext.Commands, "Viewport.Layout");
		ImGui::EndPopup();
	}

	void ViewportPanel::DrawLayoutMenuItems(EditorContext& context, const EditorCommandRegistry& commands, std::string_view probePrefix)
	{
		const EditorViewport& viewport = context.GetViewport();
		const SceneLayout current = viewport.GetMaximizedFrom().value_or(viewport.GetLayout());
		const bool maximized = viewport.GetMaximizedFrom().has_value();
		struct LayoutItem
		{
			SceneLayout Layout;
			const char* Icon;
		};
		static constexpr std::array<LayoutItem, 4> c_Items = { { { SceneLayout::Single, Icons::Square }, { SceneLayout::SideBySide, Icons::Columns2 },
			{ SceneLayout::Stacked, Icons::Rows2 }, { SceneLayout::Quad, Icons::Grid2X2 } } };
		for (const LayoutItem& item : c_Items)
		{
			const std::string label = fmt::format("{}  {}", item.Icon, GetSceneLayoutName(item.Layout));
			const char* shortcut = item.Layout == SceneLayout::Quad ? KeymapInput::GetShortcutText(KeymapActions::c_ToggleQuadView) : nullptr;
			if (ImGui::MenuItem(label.c_str(), shortcut, item.Layout == current))
				RunEditorCommand(context, commands, "viewport.setLayout", { { "layout", SceneLayoutToString(item.Layout) } });
			UI::ItemProbe::Record(fmt::format("{}.{}", probePrefix, SceneLayoutToString(item.Layout)));
		}
		ImGui::Separator();
		// Ctrl+Space from the menu: the active view alone, or back to the layout.
		const char* maximizeShortcut = KeymapInput::GetShortcutText(KeymapActions::c_MaximizeView);
		if (maximized)
		{
			if (ImGui::MenuItem("Show the layout again", maximizeShortcut))
				RunEditorCommand(context, commands, "viewport.setLayout", { { "maximized", 0 } });
		}
		else if (ImGui::MenuItem("Maximize the active view", maximizeShortcut, false, current != SceneLayout::Single))
		{
			RunEditorCommand(context, commands, "viewport.setLayout", { { "maximized", viewport.GetActiveViewSlot() } });
		}
		UI::ItemProbe::Record(fmt::format("{}.Maximize", probePrefix), maximized || current != SceneLayout::Single);
	}

	void ViewportPanel::DrawPreviewChip(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		const AnimationPreview* preview = context.FindAnimationPreview();
		if (!preview || preview->GetCount() == 0 || context.IsPlaying())
			return;
		// Previews are few and rare: the text is made while one shows.
		const std::vector<std::pair<entt::entity, AnimationPreview::Request>> requests = preview->GetRequests();
		std::string text;
		if (requests.size() == 1)
		{
			const auto& [handle, request] = requests.front();
			const Entity animator(handle, context.GetEditScene().get());
			std::string what = request.State;
			if (what.empty() && request.Clip.IsValid())
			{
				const std::optional<AssetMetadata> clip = AssetManager::HasActive() ? AssetManager::GetActive()->GetMetadata(request.Clip) : std::nullopt;
				what = clip ? clip->Name : request.Clip.ToString();
			}
			const std::string name = animator.IsValid() ? animator.GetName() : std::string("an animator");
			text = what.empty() ? fmt::format("Previewing {} at {:.2f} s", name, request.Time)
				: fmt::format("Previewing '{}' at {:.2f} s \xC2\xB7 {}", what, request.Time, name);
		}
		else
		{
			text = fmt::format("Previewing {} animators", requests.size());
		}
		ImGui::SameLine();
		const bool clicked = UI::Chip("Viewport.AnimationPreview", Icons::Bone, text.c_str(), nullptr);
		if (UI::IsTooltipDue())
			UI::Tooltip("Poses shown by animation.preview: the scene is unchanged.\nClick to stop the preview.");
		if (clicked)
			RunEditorCommand(context, panelContext.Commands, "animation.preview", { { "stop", true } });
	}

	float ViewportPanel::PrepareAgentChip(EditorPanelContext& panelContext)
	{
		const AutomationActivity& activity = panelContext.Context.GetJournal().GetLatestAutomationActivity();
		if (activity.Id == 0)
			return 0.0f;
		const double age = std::chrono::duration<double>(Now() - activity.Finished).count();
		const bool connected = panelContext.Shell && panelContext.Shell->GetAutomationState().Clients > 0;
		if (!connected && age >= c_AgentChipSeconds)
			return 0.0f;

		// The text changes once a second at most: it is made again only then.
		const int64_t seconds = static_cast<int64_t>(age);
		if (activity.Id != m_AgentChipActivity || seconds != m_AgentChipSeconds)
		{
			m_AgentChipActivity = activity.Id;
			m_AgentChipSeconds = seconds;
			m_AgentChipText = fmt::format("Agent: {} \xC2\xB7 {}", activity.Command, UI::DescribeSecondsAgo(age));
		}
		return UI::ChipWidth(Icons::Bot, m_AgentChipText.c_str());
	}

	void ViewportPanel::DrawAgentChip(EditorPanelContext& panelContext, float right, float top, float width)
	{
		const AutomationActivity& activity = panelContext.Context.GetJournal().GetLatestAutomationActivity();
		const double age = std::chrono::duration<double>(Now() - activity.Finished).count();
		ImGui::SetCursorScreenPos(ImVec2(right - width, top));
		const bool clicked = UI::Chip("Viewport.Agent", Icons::Bot, m_AgentChipText.c_str(), nullptr);
		if (UI::IsTooltipDue())
		{
			const std::string client = activity.Client.empty() ? std::string("An automation client") : activity.Client;
			UI::Tooltip(fmt::format("{} ran {} {}{}.\nClick to show it in the Activity panel.", client, activity.Command, UI::DescribeSecondsAgo(age),
				activity.Succeeded ? "" : " (it failed)").c_str());
		}
		if (clicked && panelContext.Shell)
			panelContext.Shell->ShowActivity(activity.Id);
	}

	void ViewportPanel::UpdateAgentFlash(EditorContext& context)
	{
		const AutomationActivity& activity = context.GetJournal().GetLatestAutomationActivity();
		if (activity.Id != m_FlashActivity)
		{
			// A new command: its entities' bounds now (at most c_MaxAgentFlashEntities of them). Whether they show depends on
			// the time alone (IsFlashing): a command that finished c_AgentFlashSeconds ago shows nothing.
			m_FlashActivity = activity.Id;
			m_FlashBounds.clear();
			m_FlashStart = activity.Finished;
			Scene& scene = *context.GetActiveScene();
			for (size_t index = 0; index < activity.Entities.size() && m_FlashBounds.size() < c_MaxAgentFlashEntities; index++)
			{
				if (Entity entity = scene.GetEntityByUUID(activity.Entities[index]))
				{
					const AABB bounds = SceneBounds::GetEntityBounds(scene, entity, false);
					if (bounds.IsValid())
						m_FlashBounds.push_back(bounds);
				}
			}
		}
	}

	void ViewportPanel::DrawAgentFlash(const SubView& sub, const ViewportView& view)
	{
		const auto now = Now();
		if (!IsFlashing(now))
			return;
		const double elapsed = std::chrono::duration<double>(now - m_FlashStart).count();

		const ImVec2 imageMin(sub.Image.Min.x, sub.Image.Min.y);
		const ImVec2 imageMax(sub.Image.Min.x + sub.Image.Size.x, sub.Image.Min.y + sub.Image.Size.y);
		const glm::mat4 viewProjection = view.Camera.Projection * view.Camera.View;
		const float alpha = static_cast<float>(1.0 - elapsed / c_AgentFlashSeconds);
		const ImU32 color = UI::ToColorU32(UI::GetThemeColors().Accent, alpha);
		const float thickness = std::max(1.0f, std::floor(ImGui::GetFontSize() * c_AgentFlashThicknessInFontSizes));
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->PushClipRect(imageMin, imageMax, true);
		bool recorded = false;
		for (const AABB& bounds : m_FlashBounds)
		{
			// The screen rectangle of the box's corners; boxes reaching behind the camera are left out.
			glm::vec2 low(std::numeric_limits<float>::max());
			glm::vec2 high(std::numeric_limits<float>::lowest());
			bool visible = true;
			for (int corner = 0; corner < 8 && visible; corner++)
			{
				const glm::vec3 point((corner & 1) ? bounds.Max.x : bounds.Min.x, (corner & 2) ? bounds.Max.y : bounds.Min.y, (corner & 4) ? bounds.Max.z : bounds.Min.z);
				const glm::vec4 clip = viewProjection * glm::vec4(point, 1.0f);
				if (clip.w <= 0.0f)
				{
					visible = false;
					break;
				}
				const glm::vec2 ndc = glm::vec2(clip) / clip.w;
				const glm::vec2 screen(sub.Image.Min.x + (ndc.x * 0.5f + 0.5f) * sub.Image.Size.x, sub.Image.Min.y + (0.5f - ndc.y * 0.5f) * sub.Image.Size.y);
				low = glm::min(low, screen);
				high = glm::max(high, screen);
			}
			if (!visible)
				continue;
			drawList->AddRect(ImVec2(low.x, low.y), ImVec2(high.x, high.y), color, thickness, thickness);
			if (!recorded)
			{
				UI::ItemProbe::RecordRect("Viewport.AgentFlash", ImVec2(low.x, low.y), ImVec2(high.x, high.y), true, color);
				recorded = true;
			}
		}
		drawList->PopClipRect();
	}

	void ViewportPanel::DrawStatsChip(ViewportSettings& settings)
	{
		UI::ToggleChip("Viewport.Stats", Icons::Gauge, "Stats", &settings.ShowStats, "Frame time, draw calls and loading assets");
	}

	void ViewportPanel::DrawDebugViewChip(SceneView& sceneView)
	{
		const ViewportSettings& settings = sceneView.GetSettings();
		// Lit while a debug view colors the image; a click opens the choice rather than toggling.
		const bool active = settings.DebugView != ViewportDebugView::None;
		bool clicked = active;
		// Named after what the image shows, like the menu's items.
		const char* label = "Lit";
		if (settings.DebugView == ViewportDebugView::Streaming)
			label = "Streaming";
		else if (settings.DebugView == ViewportDebugView::LOD)
			label = "LOD";
		else if (settings.DebugView == ViewportDebugView::Mip)
			label = "Mip";
		else if (settings.DebugView == ViewportDebugView::Motion)
			label = "Motion";
		else if (settings.DebugView == ViewportDebugView::Shadows)
			label = "Shadows";
		else if (settings.DebugView == ViewportDebugView::Lighting)
			label = "Lighting";
		else if (settings.DebugView == ViewportDebugView::AmbientOcclusion)
			label = "AO";
		else if (settings.DebugView == ViewportDebugView::Indirect)
			label = "Indirect";
		else if (settings.DebugView == ViewportDebugView::Luminance)
			label = "Luminance";
		else if (settings.DebugView == ViewportDebugView::Albedo)
			label = "Albedo";
		else if (settings.DebugView == ViewportDebugView::Voxels)
			label = "Voxels";
		else if (settings.DebugView == ViewportDebugView::GlobalIllumination)
			label = "GI";
		else if (settings.DebugView == ViewportDebugView::OpenShare)
			label = "Open";
		else if (settings.DebugView == ViewportDebugView::Probes)
			label = "Probes";
		else if (settings.DebugView == ViewportDebugView::Specular)
			label = "Specular";
		else if (settings.DebugView == ViewportDebugView::Diffuse)
			label = "Diffuse";
		else if (settings.DebugView == ViewportDebugView::Clusters)
			label = "Clusters";
		else if (settings.DebugView == ViewportDebugView::Culled)
			label = "Culled";
		else if (settings.DebugView == ViewportDebugView::Wireframe)
			label = "Wireframe";
		else if (settings.DebugView == ViewportDebugView::PathTraced)
			label = "Path Traced";
		static constexpr std::pair<ViewportDebugView, const char*> c_Views[] = {
			{ ViewportDebugView::None, "Lit (no debug view)" },
			{ ViewportDebugView::Streaming, "Streaming: loading and failed assets" },
			{ ViewportDebugView::LOD, "LOD: level of detail drawn" },
			{ ViewportDebugView::Mip, "Mip: texture levels resident against needed" },
			{ ViewportDebugView::Motion, "Motion: movement since the previous frame" },
			{ ViewportDebugView::Shadows, "Shadows: cascades and pixels per texel" },
			{ ViewportDebugView::Lighting, "Lighting: every surface white, lit as the scene lights it" },
			{ ViewportDebugView::AmbientOcclusion, "AO: the occlusion that darkens indirect light" },
			{ ViewportDebugView::Indirect, "Indirect: sky, probe and reflected light only" },
			{ ViewportDebugView::Luminance, "Luminance: EV100 bands of the scene's light" },
			{ ViewportDebugView::Albedo, "Albedo: base colors, out of 0.03-0.85 marked" },
			{ ViewportDebugView::Voxels, "Voxels: the scene as the GI sees it" },
			{ ViewportDebugView::GlobalIllumination, "GI: indirect light on white" },
			{ ViewportDebugView::OpenShare, "Open: the share of sky each surface sees" },
			{ ViewportDebugView::Probes, "Probes: the GI's probes, dead ones red" },
			{ ViewportDebugView::Specular, "Specular: highlights and reflections only" },
			{ ViewportDebugView::Diffuse, "Diffuse: diffuse light only" },
			{ ViewportDebugView::Clusters, "Clusters: lights per light cluster" },
			{ ViewportDebugView::Culled, "Culled: boxes of what culling left out" },
			{ ViewportDebugView::Wireframe, "Wireframe: the edges of the triangles drawn" }
		};
		static constexpr const char* c_PathTracedItem = "Path Traced: light followed ray by ray, a reference";
		// The chosen view first, in its item's words.
		std::string tooltip;
		if (active)
		{
			const auto* chosen = std::find_if(std::begin(c_Views), std::end(c_Views), [&settings](const auto& view) { return view.first == settings.DebugView; });
			tooltip = fmt::format("{}\n\n", chosen != std::end(c_Views) ? chosen->second : c_PathTracedItem);
		}
		tooltip += "Debug views: color the scene by streaming state (meshes, materials and textures still loading or failed), by the level of detail "
			"meshes are drawn at, by the mip levels textures lack against what the view needs, by how each pixel moved since the previous frame, "
			"or by how many screen pixels a texel of the sun's shadow cascades spans; or show its light: surfaces shaded white, ambient "
			"occlusion, indirect light alone, luminance in EV100 bands, or albedo; or the GI's voxels, light, sky share and probes; or the "
			"specular or diffuse light alone, or the lights each pixel's light cluster lists; or box what culling left out, or draw the "
			"triangles' edges; or trace the light's paths, a reference to compare the picture with";
		if (UI::ToggleChip("Viewport.DebugView", Icons::Layers, label, &clicked, tooltip.c_str()))
		{
			ImGui::OpenPopup("DebugView");
		}
		if (!ImGui::BeginPopup("DebugView"))
			return;
		for (const auto& [view, name] : c_Views)
		{
			if (ImGui::MenuItem(name, nullptr, settings.DebugView == view))
				sceneView.SetDebugView(view);
		}
		ImGui::Separator();
		// A reference picture rather than a debug view; without ray tracing the items say why they are gray.
		const std::string unavailable = GetPathTracedViewUnavailable();
		const bool pathTraced = settings.DebugView == ViewportDebugView::PathTraced;
		if (ImGui::MenuItem(c_PathTracedItem, nullptr, pathTraced, unavailable.empty()))
			sceneView.SetDebugView(ViewportDebugView::PathTraced);
		UI::ItemTooltip(unavailable.empty() ? std::string("Follows light paths from the camera through the scene: grainy at once, then clearing "
			"while nothing moves, within seconds outdoors, in minutes in a room that small glowing surfaces light. It names what of the scene it "
			"leaves out. The normal picture sets the exposure of both: a room that lamps light may look too bright here, where light bounces "
			"on. Choose Lit to close it") : unavailable);
		UI::ItemProbe::Record("Viewport.DebugView.PathTraced", unavailable.empty());
		if (ImGui::MenuItem("Flip to the normal picture", KeymapInput::GetShortcutText(KeymapActions::c_FlipPathTraced), pathTraced && sceneView.ShowsNormalPicture(),
			pathTraced && unavailable.empty()))
		{
			sceneView.FlipPathTraced();
		}
		UI::ItemTooltip("Shows the normal picture and back; the samples are kept. Compare only what the note in the view's corner does not list as "
			"missing. Choose Lit to close the view");
		UI::ItemProbe::Record("Viewport.DebugView.Flip", pathTraced && unavailable.empty());
		ImGui::EndPopup();
	}

	void ViewportPanel::DrawQualityChip(EditorPanelContext& panelContext, ViewportSettings& settings, bool sceneCamera)
	{
		// Lit while the view chooses its own preset; named after the preset in effect: the view's for the editor camera, the
		// game's through the scene's camera (the project's, or a player's choice while playing), where the view's own preset
		// does nothing (on, but muted). A click opens the choice.
		EditorContext& context = panelContext.Context;
		QualityChipKey key;
		key.Project = RendererQuality::GetProjectQuality().Preset;
		const bool own = settings.Quality != ViewportQuality::Project;
		RendererQualityPreset preset = own ? ResolveViewportQuality(settings.Quality).Preset : key.Project;
		if (sceneCamera)
		{
			key.Game = context.GetGameQuality().Preset;
			key.GameSource = static_cast<int32_t>(context.GetGameGraphics().GetSource("Preset").value_or(GameGraphicsSource::Project));
			preset = key.Game;
		}
		key.Quality = settings.Quality;
		key.Size = context.GetViewport().GetActiveView().GetSize();
		if (m_QualityChipKey != key)
		{
			const char* name = RendererQuality::PresetToString(key.Project);
			m_QualityTooltip = fmt::format("The Scene view's rendering quality. Project follows Project Settings > Graphics Quality ({}); a preset "
				"here changes only this view. The Game view, captures through the scene camera and the game follow the project and the players' "
				"options.", name);
			if (sceneCamera)
			{
				m_QualityTooltip = fmt::format("Through the scene's camera the view draws as the Game view does, at the game's quality ({}, {}). {}",
					RendererQuality::PresetToString(key.Game), DescribeGraphicsSource(static_cast<GameGraphicsSource>(key.GameSource)), m_QualityTooltip);
			}
			// What the quality holds in this view at its size: the cost of raising a view's quality (four views at High in a GI
			// scene hold about 2.4 GiB).
			const RendererQualitySettings shown = sceneCamera ? context.GetGameQuality()
				: (own ? ResolveViewportQuality(settings.Quality) : RendererQuality::GetProjectQuality());
			const double mebibytes = static_cast<double>(GetQualityMemoryBytes(shown, key.Size)) / (1024.0 * 1024.0);
			m_QualityTooltip += fmt::format(" At {} this view holds about {:.0f} MiB of GPU memory for its shadow maps, reflections, probes "
				"and global illumination at {} x {}.", RendererQuality::PresetToString(preset), mebibytes, key.Size.x, key.Size.y);
			m_QualityProjectItem = fmt::format("Project ({})", name);
			m_QualityChipKey = key;
		}
		bool clicked = own;
		if (UI::ToggleChip("Viewport.Quality", Icons::MonitorCog, RendererQuality::PresetToString(preset), &clicked, m_QualityTooltip.c_str(), !sceneCamera))
			ImGui::OpenPopup("Quality");
		if (!ImGui::BeginPopup("Quality"))
			return;
		const std::pair<ViewportQuality, const char*> items[] = {
			{ ViewportQuality::Project, "Project" },
			{ ViewportQuality::Low, "Low" },
			{ ViewportQuality::Medium, "Medium" },
			{ ViewportQuality::High, "High" },
			{ ViewportQuality::Ultra, "Ultra" }
		};
		for (const auto& [quality, name] : items)
		{
			const char* label = quality == ViewportQuality::Project ? m_QualityProjectItem.c_str() : name;
			if (ImGui::MenuItem(label, nullptr, settings.Quality == quality))
				settings.Quality = quality;
			UI::ItemProbe::Record(fmt::format("Viewport.Quality.{}", name));
		}
		ImGui::Separator();
		if (ImGui::MenuItem("Graphics Quality...", nullptr, false, panelContext.Shell != nullptr))
			panelContext.Shell->ShowProjectSettings(std::string(RendererQuality::c_SectionId));
		UI::ItemProbe::Record("Viewport.Quality.Open", panelContext.Shell != nullptr);
		UI::ItemTooltip("The project's quality, its presets side by side with what each costs (Project Settings)");
		ImGui::EndPopup();
	}

	void ViewportPanel::DrawDebugViewLegend(EditorContext& context, const SubView& sub)
	{
		SceneView& sceneView = context.GetViewport().GetView(sub.Slot);
		ViewportRenderer* renderer = sceneView.FindRenderer();
		if (!renderer)
			return;
		const ViewportSettings& settings = sceneView.GetSettings();
		const ViewportDebugColors& debugColors = context.GetViewport().GetToolSettings().DebugColors;
		const StreamingViewStats& stats = renderer->GetDebugViewStats();
		const auto toColor = [](const glm::vec4& color) { return ImVec4(color.r, color.g, color.b, color.a); };
		std::vector<UI::LegendLine> lines;
		if (settings.DebugView == ViewportDebugView::Streaming)
		{
			lines.push_back({ toColor(debugColors.Pending), "Loading", std::to_string(stats.PendingEntities) });
			lines.push_back({ toColor(debugColors.Failed), "Failed", std::to_string(stats.FailedEntities) });
		}
		else if (settings.DebugView == ViewportDebugView::LOD)
		{
			for (size_t level = 0; level < debugColors.LOD.size(); level++)
			{
				const bool last = level + 1 == debugColors.LOD.size();
				lines.push_back({ toColor(debugColors.LOD[level]), GetLODLegendName(level, last, stats.MaxErrorPixelsPerLOD[level]),
					std::to_string(stats.EntitiesPerLOD[level]) });
			}
		}
		else if (settings.DebugView == ViewportDebugView::Mip)
		{
			// Entities by the mip levels their worst texture lacks against what the view needs.
			constexpr std::array<const char*, 4> names = { "Mips as needed", "1 level short", "2 levels short", "3+ short, loading" };
			static_assert(names.size() == std::tuple_size_v<decltype(ViewportDebugColors::Mip)>);
			for (size_t shortfall = 0; shortfall < debugColors.Mip.size(); shortfall++)
				lines.push_back({ toColor(debugColors.Mip[shortfall]), names[shortfall], std::to_string(stats.EntitiesPerMipShortfall[shortfall]) });
		}
		else if (settings.DebugView == ViewportDebugView::Shadows)
			AddShadowViewLegend(renderer->GetShadowViewStats(), debugColors.ShadowRatio, lines);
		else if (settings.DebugView == ViewportDebugView::Culled)
		{
			// The frame's counts of what its culling left out (occlusion culling only on the GPU-driven path).
			const SceneRendererStats frameStats = AddGPUCounts(renderer->GetSceneRenderer().GetStats(), renderer->GetSceneRenderer().GetGPUStats());
			lines.push_back({ toColor(debugColors.Culled[0]), "Too small", std::to_string(frameStats.SizeCulledProxies) });
			lines.push_back({ toColor(debugColors.Culled[1]), "Occluded", std::to_string(frameStats.OccludedProxies) });
		}
		const std::optional<LightingViewStats>& lighting = renderer->GetLightingViewStats();
		const LightingViewColors& lightingColors = debugColors.Lighting;
		const auto formatShare = [](float share) { return fmt::format("{:.1f}%", share * 100.0f); };
		if (settings.DebugView == ViewportDebugView::Luminance)
		{
			// The bands from the brightest down, each one EV wide (the last and the first take what lies beyond).
			for (size_t band = lightingColors.Luminance.size(); band-- > 0;)
			{
				lines.push_back({ toColor(lightingColors.Luminance[band]), GetLuminanceLegendName(band, lightingColors.Luminance.size(),
					lightingColors.LuminanceFirstEV100), std::string() });
			}
		}
		else if (settings.DebugView == ViewportDebugView::Albedo)
		{
			lines.push_back({ toColor(lightingColors.AlbedoHigh), "Above 0.85", lighting ? formatShare(lighting->AboveRangeShare) : std::string("-") });
			lines.push_back({ toColor(lightingColors.AlbedoLow), "Below 0.03", lighting ? formatShare(lighting->BelowRangeShare) : std::string("-") });
		}
		else if (settings.DebugView == ViewportDebugView::Voxels)
		{
			lines.push_back({ toColor(lightingColors.TwoSided), "Two-sided: no bounce", std::string() });
		}
		else if (settings.DebugView == ViewportDebugView::Clusters)
		{
			// The bands of Overlay/LightingView.frag: none, then one per power of two, up to the one of a full cluster (the counts
			// stop at the capacity).
			const size_t bands = lightingColors.Luminance.size();
			const uint32_t capacity = renderer->GetSceneRenderer().GetSpecification().MaxLightsPerCluster;
			for (size_t band = GetClusterLegendBands(bands, capacity); band-- > 0;)
				lines.push_back({ toColor(lightingColors.Luminance[band]), GetClusterLegendName(band, bands, capacity), std::string() });
		}
		std::string note;
		if (settings.DebugView == ViewportDebugView::Streaming && stats.PlaceholderBoxes > 0)
			note = fmt::format("{} boxes: meshes not there yet", stats.PlaceholderBoxes);
		else if (settings.DebugView == ViewportDebugView::Motion)
			note = "Hue: direction, strength: speed (full at 16 px)";
		else if (settings.DebugView == ViewportDebugView::Shadows)
			note = renderer->GetShadowViewStats().CascadeCount > 0 ? "White: cascade edges. Hatched: blend bands." : "No shadowed directional light";
		else if (settings.DebugView == ViewportDebugView::Culled)
			note = renderer->GetSceneRenderer().GetStats().GPUDriven ? "Boxes over everything" : "Boxes over everything; no occlusion culling on the CPU path";
		else if (settings.DebugView == ViewportDebugView::Wireframe)
		{
			// The triangles the frame drew, whose edges the view shows (on the GPU-driven path its counts, frames late).
			const SceneRenderer& sceneRenderer = renderer->GetSceneRenderer();
			const uint64_t triangles = AddGPUCounts(sceneRenderer.GetStats(), sceneRenderer.GetGPUStats()).Triangles;
			note = Renderer::GetGraphicsDevice().GetInfo().SupportsWireframe ? fmt::format("Edges of {} triangles", triangles)
				: std::string("This GPU draws no wireframes");
		}
		else if (settings.DebugView == ViewportDebugView::Voxels)
			note = GetVoxelLegendNote(renderer->GetSceneRenderer().GetVoxelClipmap());
		else if (settings.DebugView == ViewportDebugView::Probes)
			note = GetProbeLegendNote(renderer->GetSceneRenderer().GetGPUStats(), renderer->GetSceneRenderer().GetGlobalIlluminationLayout());
		else if (GetLightingView(settings.DebugView) != SceneLightingView::None)
			note = GetLightingLegendNote(settings.DebugView, lighting); // The sun to sky ratio on flat ground (a clear day's is 6 to 10)
		else if (settings.DebugView == ViewportDebugView::PathTraced)
		{
			note = GetPathTracedLegendNote(renderer->GetSceneRenderer().GetStats(), renderer->CountTexturesBelowWanted(), sceneView.ShowsNormalPicture(),
				KeymapInput::GetShortcutText(KeymapActions::c_FlipPathTraced), GetPathTracedViewUnavailable());
			if (note.empty())
				return;
		}

		// At the image's bottom left, above a tool's bar there (the tools draw first).
		float bottom = sub.Image.Min.y + sub.Image.Size.y;
		for (const Scope<ViewportTool>& tool : sub.Tools)
			bottom = std::min(bottom, tool->GetCornerBarTop().value_or(bottom));
		UI::PushFont(UI::EditorFont::Mono, UI::TextSize::Caption);
		const ImGuiStyle& style = ImGui::GetStyle();
		const char* id = GetSlotId(c_LegendProbes, sub.Slot);
		UI::Legend(id, ImVec2(sub.Image.Min.x + style.ItemSpacing.x, bottom - style.ItemSpacing.y), lines, note,
			std::max(sub.Image.Size.x - (style.ItemSpacing.x + style.FramePadding.x) * 2.0f, ImGui::GetFontSize()));
		ImGui::PopFont();
	}

	////////////////////////////////////////////////////////////////////////////////
	// Input
	////////////////////////////////////////////////////////////////////////////////

	void ViewportPanel::HandleSelectionShortcuts(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		EditorActions::HandleSelectionShortcuts(context, panelContext.Commands, true);
		const Entity primary = context.GetPrimarySelection();
		if (primary && panelContext.Shell && context.AcceptsEditShortcuts()
			&& KeymapInput::IsPressed(KeymapActions::c_Rename, KeymapInput::Route::Focused))
			panelContext.Shell->RenameEntity(primary.GetUUID());
	}

	void ViewportPanel::HandleShortcuts(EditorPanelContext& panelContext, SubView* target)
	{
		EditorContext& context = panelContext.Context;
		const ImGuiIO& io = ImGui::GetIO();
		const bool flying = std::any_of(m_SubViews.begin(), m_SubViews.end(), [](const SubView& sub) { return sub.Drag == CameraDrag::Fly; });
		// The selection's shortcuts while the viewport has the keyboard focus, never during a camera fly or a gizmo drag. With
		// Blender's keys, also only with the mouse over a view, as G, R and S (Blender's keys belong to the area under the
		// mouse): X or A pressed over the Inspector after a click in the view deletes or selects nothing.
		const bool blenderKeys = context.GetKeymap().GetPreset() == EditorKeymap::c_BlenderPreset;
		// An action the search runs (F3) is read wherever the mouse is.
		const bool searched = !KeymapInput::GetTriggered().empty();
		if (!flying && !IsToolActive() && (m_Hovered || !blenderKeys || searched))
			HandleSelectionShortcuts(panelContext);

		// Tab bound to a view's action (Blender's keys: Edit Prefab / Back, Shift+Tab snapping) is the view's while it takes the
		// keys: owned here, ImGui's keyboard navigation does not also move the focus to a widget of another panel at the next
		// press (the key's owner of this frame is the one that frame reads). The keymap's own reads see the key whatever its owner.
		if (target && !io.WantTextInput && ViewBindsTab(context.GetKeymap()))
			ImGui::SetKeyOwner(ImGuiKey_Tab, ImGui::GetID("ViewportTab"));

		// Only for the view that takes the keys (under the mouse, else the active one while the panel has the focus), never
		// while typing or flying (the fly keys move the camera). Nor during a gizmo drag, whose operation must not change under
		// it.
		if (!target || io.WantTextInput || flying || IsToolActive())
			return;

		using namespace KeymapActions;
		// Emulate Numpad (Editor.Navigation): the view's numpad keys also take the top row's digits, which nothing else of the
		// view reads (a move's typed amounts are the modal tool's, which claims the keys).
		const KeymapInput::EmulateNumpadScope emulateNumpad(m_Navigation.EmulateNumpad);
		EditorViewport& viewport = context.GetViewport();
		SceneView& view = viewport.GetView(target->Slot);
		ViewportSettings& settings = view.GetSettings();
		ViewportToolSettings& toolSettings = viewport.GetToolSettings();
		if (KeymapInput::IsPressed(c_GizmoNone))
			toolSettings.Gizmo = GizmoOperation::None;
		if (KeymapInput::IsPressed(c_GizmoMove))
			toolSettings.Gizmo = GizmoOperation::Translate;
		if (KeymapInput::IsPressed(c_GizmoRotate))
			toolSettings.Gizmo = GizmoOperation::Rotate;
		if (KeymapInput::IsPressed(c_GizmoScale))
			toolSettings.Gizmo = GizmoOperation::Scale;
		if (KeymapInput::IsPressed(c_FrameSelection))
			FrameSelection(context, view);
		if (KeymapInput::IsPressed(c_FrameAll))
			view.Focus(context, {});
		if (KeymapInput::IsPressed(c_GameCamera))
			settings.PilotGameCamera = !settings.PilotGameCamera;
		if (KeymapInput::IsPressed(c_FlipPathTraced))
			FlipPathTraced(context, view);
		if (KeymapInput::IsPressed(c_LocalView))
			EditorActions::ToggleLocalView(context, panelContext.Commands, target->Slot);
		if (KeymapInput::IsPressed(c_SelectThrough))
			settings.SelectThrough = !settings.SelectThrough;
		if (KeymapInput::IsPressed(c_SelectSimilar))
			m_OpenSimilarMenu = true;
		if (KeymapInput::IsPressed(c_TogglePrefabEdit) && panelContext.Shell && context.AcceptsEditShortcuts() && !context.IsPlaying()
			&& !context.IsSceneLoading())
		{
			if (context.IsEditingPrefab())
			{
				panelContext.Shell->LeavePrefabEdit();
			}
			else if (const AssetHandle prefab = EditorActions::FindSelectedPrefab(context); prefab.IsValid())
			{
				panelContext.Shell->EditPrefab(prefab);
			}
			else
			{
				// The key did something the person can see: say why nothing opened.
				EditorNotification notification;
				notification.Title = "No prefab to edit";
				const char* key = KeymapInput::GetShortcutText(c_TogglePrefabEdit);
				notification.Message = fmt::format("{} edits the prefab of the selected instance: select an entity placed from a prefab first (an "
					"imported model changes through its import)", key ? key : "Edit Prefab");
				notification.Group = "viewport.togglePrefabEdit";
				context.GetNotifications().Post(std::move(notification));
			}
		}

		// The numpad's views, only while the mouse is over this view or over no window at all: a key pressed over another
		// panel is that panel's, even while the Scene view kept the keyboard focus. A view key while looking through the
		// game's camera turns the editor camera that way and shows it, as Blender leaves its camera view.
		const bool overOtherWindow = ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) && !ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows);
		if (overOtherWindow && !searched)
			return;
		// A view whose rotation is locked (the quad view's axis views) only zooms and pans: the keys that turn a view turn the
		// first shown view that is not locked, as in Blender's quad view.
		SceneView* turned = &view;
		if (view.GetCamera().IsRotationLocked())
		{
			turned = nullptr;
			for (uint32_t slot : viewport.GetShownViews())
			{
				if (!viewport.GetView(slot).GetCamera().IsRotationLocked())
				{
					turned = &viewport.GetView(slot);
					break;
				}
			}
		}
		const SceneViewMenu::KeyResult keys = SceneViewMenu::HandleKeys(view.GetCamera(), turned ? &turned->GetCamera() : nullptr, m_Navigation.AutoPerspective);
		if (keys.Moved)
			settings.PilotGameCamera = false;
		if (keys.Turned)
			turned->GetSettings().PilotGameCamera = false;
		// The layout's keys, as Blender's: Ctrl+Alt+Q toggles the quad view (leaving it returns to the layout it came from), and
		// Ctrl+Space shows this view alone and back. Both run viewport.setLayout, as the layout chip does. The canvas mode shows
		// view 1 alone and keeps the layout.
		if (CanvasModeView::IsActive(context))
			return;
		if (KeymapInput::IsPressed(c_ToggleQuadView))
		{
			const SceneLayout current = viewport.GetMaximizedFrom().value_or(viewport.GetLayout());
			const SceneLayout next = current == SceneLayout::Quad ? viewport.GetLayoutBeforeQuad() : SceneLayout::Quad;
			RunEditorCommand(context, panelContext.Commands, "viewport.setLayout", { { "layout", SceneLayoutToString(next) } });
		}
		else if (KeymapInput::IsPressed(c_MaximizeView))
		{
			if (viewport.GetMaximizedFrom())
				RunEditorCommand(context, panelContext.Commands, "viewport.setLayout", { { "maximized", 0 } });
			else if (viewport.GetLayout() != SceneLayout::Single)
				RunEditorCommand(context, panelContext.Commands, "viewport.setLayout", { { "maximized", target->Slot } });
		}
	}

	void ViewportPanel::FlipPathTraced(EditorContext& context, SceneView& view)
	{
		const std::string unavailable = GetPathTracedViewUnavailable();
		if (unavailable.empty())
		{
			view.FlipPathTraced();
			return;
		}
		// The key did something the person can see: say why the view did not open.
		EditorNotification notification;
		notification.Title = "No path-traced view";
		notification.Message = unavailable;
		notification.Group = KeymapActions::c_FlipPathTraced;
		context.GetNotifications().Post(std::move(notification));
	}

	void ViewportPanel::FrameSelection(EditorContext& context, SceneView& view)
	{
		std::vector<Entity> selection;
		for (UUID id : context.GetSelection())
		{
			if (Entity entity = context.GetActiveScene()->GetEntityByUUID(id))
				selection.push_back(entity);
		}
		if (!selection.empty())
			view.Focus(context, selection);
	}

	void ViewportPanel::UpdateClickPick(EditorContext& context, SubView& sub, const std::optional<ViewportView>& view, bool imagePress)
	{
		// A plain click picks what is under the cursor in the image that is shown (the running scene's entities while the
		// game plays), as in Blender: on the release, so that a press on a handle or a drag never changes the selection; a
		// press beside the gizmo's handles picks what is behind them. Whether the press is on a handle is known only once
		// the tools drew this frame (ImGuizmo::IsOver is the last frame's), so DrawSubView drops the click after their Draw
		// when it was.
		using namespace KeymapActions;
		const ImGuiIO& io = ImGui::GetIO();
		const glm::vec2 mouse(io.MousePos.x, io.MousePos.y);
		UpdateBoxSelect(context, sub, view, imagePress);
		// Blender's Alt+click lists what is under the mouse; Alt+left drag orbits. The orbit starts with the press, so the
		// click is tracked apart from the pick's: a release that never passed the drag threshold opens the list.
		if (imagePress && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !IsToolActive() && KeymapInput::AreModifiersHeld(c_SelectMenu))
			sub.MenuClick = PendingClick { mouse };
		if (sub.MenuClick)
		{
			if (ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left))
			{
				sub.MenuClick.reset();
			}
			else if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
			{
				const PendingClick click = *std::exchange(sub.MenuClick, std::nullopt);
				if (view && KeymapInput::IsPressed(c_SelectMenu))
					OpenSelectMenu(context, sub, *view, click.Position);
			}
		}
		if (imagePress && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && sub.Drag == CameraDrag::None && !IsToolActive())
		{
			sub.Click = PendingClick { mouse };
			return;
		}
		if (!sub.Click)
			return;
		if (ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left) || sub.Drag != CameraDrag::None)
		{
			sub.Click.reset();
			return;
		}
		if (!ImGui::IsMouseReleased(ImGuiMouseButton_Left))
			return;

		const PendingClick click = *sub.Click;
		sub.Click.reset();
		// The click's modifiers choose how it picks, as the keymap binds the select actions; a click no select action takes
		// (Alt+click in Strata's preset, where Alt orbits) picks nothing.
		std::optional<ViewportPickMode> mode;
		if (KeymapInput::IsPressed(c_SelectToggle))
			mode = ViewportPickMode::Toggle;
		else if (KeymapInput::IsPressed(c_SelectExtend))
			mode = ViewportPickMode::Add;
		else if (KeymapInput::IsPressed(c_Select))
			mode = ViewportPickMode::Replace;
		if (!mode)
			return;
		const std::optional<glm::uvec2> pixel = sub.Image.ToPixel(click.Position);
		if (!pixel)
			return;
		// The game UI the view shows is in front of the scene (its screen-space canvases while Game UI is on, the canvases in
		// the scene always): a click on one of its elements selects it.
		SceneView& sceneView = context.GetViewport().GetView(sub.Slot);
		const glm::uvec2 size = sub.Image.GetPixelSize();
		const UIScreen screen { glm::vec2(size), context.GetGameWindow().GetState().ContentScale };
		const glm::mat4 viewProjection = view ? view->Camera.Projection * view->Camera.View : glm::mat4(1.0f);
		// What the view leaves out (a canvas hidden for editing, outside its local view) or locks takes no click.
		const SceneQueryFilter filter = context.GetViewport().GetVisibility().MakeQueryFilter(sub.Slot);
		const Entity element = UIRectEdit::PickElement(*context.GetActiveScene(), screen, glm::vec2(*pixel) + glm::vec2(0.5f),
			sceneView.GetSettings().ShowGameUI, view ? &viewProjection : nullptr, &filter);
		if (element)
			EditorViewport::ApplyPick(context, element, *mode);
		else
			sceneView.RequestPick(*pixel, size, *mode, view ? std::optional<ViewportPickRay>(MakePickRay(sub, *view, click.Position)) : std::nullopt);
	}

	ViewportPickRay ViewportPanel::MakePickRay(const SubView& sub, const ViewportView& view, const glm::vec2& position)
	{
		const glm::vec2 ndc((position.x - sub.Image.Min.x) / sub.Image.Size.x * 2.0f - 1.0f, 1.0f - (position.y - sub.Image.Min.y) / sub.Image.Size.y * 2.0f);
		return ViewportPickRay { EditorPlacement::MakeViewRay(view.Camera, ndc), view.Camera.Far };
	}

	void ViewportPanel::UpdateBoxSelect(EditorContext& context, SubView& sub, const std::optional<ViewportView>& view, bool imagePress)
	{
		using namespace KeymapActions;
		const ImGuiIO& io = ImGui::GetIO();
		const glm::vec2 mouse(io.MousePos.x, io.MousePos.y);
		// Blender's B: the next left press starts a box wherever it lands (Ctrl removes; cancelling gives up), the mouse a
		// crosshair meanwhile. Cancelling also drops a box being dragged.
		if (sub.TakesKeys && KeymapInput::IsPressed(c_BoxSelectKey))
			sub.BoxKeyArmed = true;
		if ((sub.BoxKeyArmed || sub.Box) && KeymapInput::IsPressed(c_CancelOperation))
		{
			sub.BoxKeyArmed = false;
			sub.Box.reset();
			sub.Click.reset();
		}
		if (sub.BoxKeyArmed && sub.Hovered)
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);

		// A left drag that does not start on a tool's handle: the press starts it (the drag chords press with the button),
		// and only past the drag threshold is it a box (a release before that is the click's pick).
		if (imagePress && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && sub.Drag == CameraDrag::None && !IsToolActive())
		{
			std::optional<BoxSelectMode> mode;
			if (sub.BoxKeyArmed)
				mode = KeymapInput::AreModifiersHeld(c_BoxSelectSubtract) ? BoxSelectMode::Remove : BoxSelectMode::Add;
			else if (KeymapInput::IsPressed(c_BoxSelectSubtract))
				mode = BoxSelectMode::Remove;
			else if (KeymapInput::IsPressed(c_BoxSelectExtend))
				mode = BoxSelectMode::Add;
			else if (KeymapInput::IsPressed(c_BoxSelect))
				mode = BoxSelectMode::Replace;
			sub.BoxKeyArmed = false;
			if (mode)
				sub.Box = BoxDrag { mouse, *mode };
			return;
		}
		if (!sub.Box)
			return;
		if (sub.Drag != CameraDrag::None || IsToolActive() || !view)
		{
			sub.Box.reset();
			return;
		}
		if (!sub.Box->Active && ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left))
			sub.Box->Active = true;
		if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
			return;
		const BoxDrag box = *std::exchange(sub.Box, std::nullopt);
		if (!box.Active)
			return;
		// The rectangle in the image's pixels, clipped to it.
		const glm::vec2 imageMax = sub.Image.Min + sub.Image.Size;
		const glm::vec2 a = (glm::clamp(box.Start, sub.Image.Min, imageMax) - sub.Image.Min) * sub.Image.PixelScale;
		const glm::vec2 b = (glm::clamp(mouse, sub.Image.Min, imageMax) - sub.Image.Min) * sub.Image.PixelScale;
		const SceneScreenRect rect { glm::min(a, b), glm::max(a, b) };
		SceneView& sceneView = context.GetViewport().GetView(sub.Slot);
		const glm::uvec2 size = sub.Image.GetPixelSize();
		const bool through = sceneView.GetSettings().SelectThrough;
		if (through)
		{
			const SceneQueryView queryView { &view->Camera, glm::vec2(size) };
			const std::vector<UUID> found = ViewportSelection::FindThrough(*context.GetActiveScene(), queryView, rect,
				context.GetViewport().GetVisibility(), sub.Slot, ViewportSelection::GetIconDistance(sceneView.GetSettings().ShowSceneGizmos));
			ViewportSelection::Apply(context, found, box.Mode);
		}
		else if (!sceneView.RequestBoxSelect(rect, size, box.Mode, view->Camera))
		{
			ST_WARN("Box selection in view {} could not read its image (the view is being resized)", sub.Slot);
		}
	}

	void ViewportPanel::OpenSelectMenu(EditorContext& context, const SubView& sub, const ViewportView& view, const glm::vec2& position)
	{
		const ViewportPickRay pickRay = MakePickRay(sub, view, position);
		const SceneQueryFilter filter = context.GetViewport().GetVisibility().MakeQueryFilter(sub.Slot);
		m_SelectMenu.clear();
		for (const SceneRayHit& hit : SceneQuery::CastAll(*context.GetActiveScene(), pickRay.CastRay, pickRay.MaxDistance, filter))
			m_SelectMenu.push_back(hit.HitEntity.GetUUID());
		m_OpenSelectMenu = true;
	}

	void ViewportPanel::DrawBoxSelect(const SubView& sub) const
	{
		// The rectangle in the accent color, over the image (clipped to it by the caller's clip rectangle).
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImGuiIO& io = ImGui::GetIO();
		const ImVec2 a(sub.Box->Start.x, sub.Box->Start.y);
		const ImVec2 min(std::min(a.x, io.MousePos.x), std::min(a.y, io.MousePos.y));
		const ImVec2 max(std::max(a.x, io.MousePos.x), std::max(a.y, io.MousePos.y));
		const float thickness = std::max(1.0f, std::floor(ImGui::GetFontSize() * c_BoxOutlineInFontSizes));
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, UI::ToColorU32(colors.Accent, c_BoxFillAlpha));
		drawList->AddRect(min, max, UI::ToColorU32(colors.Accent), 0.0f, thickness);
	}

	void ViewportPanel::UpdateHover(EditorContext& context, SubView& sub, ViewportView& view)
	{
		// A faint tint on what a click would pick, read from the view's entity IDs under the mouse at most every c_HoverInterval
		// while the view is hovered and nothing is pressed or dragged (Unity's; a preference, off by default as Blender has
		// none). It resolves as the click does: a UI element under the mouse is the click's (no tint), and a locked entity lets
		// it through to what is behind. A readback is asked only when what it would read changed (the pixel, the camera, the
		// scene's instances or visibility), so a mouse at rest costs nothing.
		HoverState& hover = sub.Hover;
		Scene& scene = *context.GetActiveScene();
		const EditorVisibility& visibility = context.GetViewport().GetVisibility();
		if (hover.Readback && hover.Readback->IsReady())
		{
			ReadbackImage image;
			uint32_t id = 0;
			if (hover.Readback->GetResult(image) && image.Pixels.size() == sizeof(uint32_t))
				std::memcpy(&id, image.Pixels.data(), sizeof(id));
			const Ref<Scene> pickedScene = hover.PickedScene.lock();
			Entity entity = pickedScene.get() == &scene ? SceneRenderer::GetEntityFromID(scene, id) : Entity();
			if (entity && visibility.IsLockedInScene(entity))
			{
				const std::optional<SceneRayHit> hit = SceneRaycast::Cast(scene, hover.PickRay.CastRay, hover.PickRay.MaxDistance, {},
					visibility.MakeQueryFilter(sub.Slot));
				entity = hit ? hit->HitEntity : Entity();
			}
			hover.Target = entity ? entity.GetUUID() : UUID::Null();
			hover.Readback.reset();
		}
		const bool idle = m_Navigation.HoverHighlight && sub.Hovered && sub.Drag == CameraDrag::None && !sub.Box && !sub.BoxKeyArmed && !IsToolActive()
			&& !m_Drag && !ImGui::IsAnyMouseDown() && !IsAnotherItemInUse() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
		if (!idle)
		{
			hover = {};
			return;
		}
		SceneView& sceneView = context.GetViewport().GetView(sub.Slot);
		ViewportRenderer* renderer = sceneView.FindRenderer();
		const ImGuiIO& io = ImGui::GetIO();
		const glm::vec2 mouse(io.MousePos.x, io.MousePos.y);
		const std::optional<glm::uvec2> pixel = sub.Image.ToPixel(mouse);
		const auto now = std::chrono::steady_clock::now();
		if (!hover.Readback && now - hover.Requested >= c_HoverInterval && pixel && renderer && renderer->GetSize() == sub.Image.GetPixelSize())
		{
			const RenderScene& renderScene = RenderScene::Get(scene);
			const HoverKey key { *pixel, view.Camera.Projection * view.Camera.View, view.Camera.Position, &scene, renderScene.GetInstanceVersion(),
				renderScene.GetVisibilityVersion(), visibility.GetVersion() };
			if (!hover.Key || !(*hover.Key == key))
			{
				hover.Key = key;
				hover.Requested = now;
				// The game UI in front of the scene takes the click there: no tint.
				const glm::uvec2 size = sub.Image.GetPixelSize();
				const UIScreen screen { glm::vec2(size), context.GetGameWindow().GetState().ContentScale };
				const glm::mat4 viewProjection = view.Camera.Projection * view.Camera.View;
				const SceneQueryFilter filter = visibility.MakeQueryFilter(sub.Slot);
				if (UIRectEdit::PickElement(scene, screen, glm::vec2(*pixel) + glm::vec2(0.5f), sceneView.GetSettings().ShowGameUI, &viewProjection, &filter))
				{
					hover.Target = UUID::Null();
				}
				else
				{
					hover.Readback = renderer->GetSceneRenderer().ReadEntityIDAsync(pixel->x, pixel->y);
					hover.PickedScene = renderer->GetRenderedScene();
					hover.PickRay = MakePickRay(sub, view, mouse);
					sub.HoverRequests++;
				}
			}
		}
		const Entity target = hover.Target.IsValid() ? scene.GetEntityByUUID(hover.Target) : Entity();
		// The selection has its outline already.
		if (target && !context.IsSelected(target.GetUUID()))
		{
			const ImVec4 color = UI::WithAlpha(UI::GetThemeColors().AccentHover, c_HoverTintAlpha);
			view.HoverTint = target;
			view.HoverTintColor = glm::vec4(color.x, color.y, color.z, color.w);
		}
	}

	void ViewportPanel::DrawSimilarMenu(EditorPanelContext& panelContext)
	{
		// Blender's Shift+G: what the selection is like.
		if (std::exchange(m_OpenSimilarMenu, false))
			ImGui::OpenPopup("Viewport.SimilarMenu");
		if (!ImGui::BeginPopup("Viewport.SimilarMenu"))
			return;
		EditorContext& context = panelContext.Context;
		UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Caption);
		ImGui::TextDisabled("Select Similar");
		ImGui::PopFont();
		for (const auto& [label, by] : { std::pair<const char*, const char*> { "Prefab", "prefab" }, { "Mesh", "mesh" }, { "Material", "material" },
			{ "Tag", "tag" } })
		{
			// Only what a selected entity has can find others (Blender greys out the rest).
			const bool enabled = EditorActions::CanSelectSimilar(context, by);
			if (ImGui::MenuItem(label, nullptr, false, enabled))
				EditorActions::SelectSimilar(context, panelContext.Commands, by);
			UI::ItemProbe::Record(fmt::format("Viewport.SimilarMenu.{}", label), enabled);
		}
		ImGui::EndPopup();
	}

	void ViewportPanel::DrawSelectMenu(EditorContext& context)
	{
		// What lies under the mouse, nearest first: choosing one selects it alone, as Blender's list does.
		if (std::exchange(m_OpenSelectMenu, false))
			ImGui::OpenPopup("Viewport.SelectMenu");
		if (!ImGui::BeginPopup("Viewport.SelectMenu"))
			return;
		Scene& scene = *context.GetActiveScene();
		UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Caption);
		ImGui::TextDisabled("%s", m_SelectMenu.empty() ? "Nothing under the mouse" : "Select");
		ImGui::PopFont();
		int index = 0;
		for (const UUID id : m_SelectMenu)
		{
			const Entity entity = scene.GetEntityByUUID(id);
			if (!entity)
				continue;
			ImGui::PushID(index++);
			const std::string label = fmt::format("{}  {}", UI::GetEntityIcon(scene.GetRegistry(), entity), entity.GetName());
			if (ImGui::MenuItem(label.c_str(), nullptr, context.IsSelected(id)))
				EditorViewport::ApplyPick(context, entity, ViewportPickMode::Replace);
			UI::ItemProbe::Record(fmt::format("Viewport.SelectMenu.{}", entity.GetName()));
			ImGui::PopID();
		}
		ImGui::EndPopup();
	}

	void ViewportPanel::UpdateCamera(EditorContext& context, SubView& sub, bool hovered)
	{
		using namespace KeymapActions;
		const ImGuiIO& io = ImGui::GetIO();
		EditorCamera& camera = context.GetViewport().GetView(sub.Slot).GetCamera();
		// Drags start on the image (an orbit not on a tool's handle) and continue wherever the mouse goes until the button is
		// released, in the view they started in.
		bool started = false;
		if (sub.Drag == CameraDrag::None && hovered && !IsToolActive())
		{
			// Beside a dialog the view only turns, moves and zooms: flying takes keys, and the dialog has those.
			if (!sub.LookedAt && KeymapInput::IsPressed(c_Fly))
				sub.Drag = CameraDrag::Fly;
			else if (KeymapInput::IsPressed(c_Pan))
				sub.Drag = CameraDrag::Pan;
			else if (KeymapInput::IsPressed(c_ZoomDrag))
				sub.Drag = CameraDrag::Zoom;
			// A left press on a tool's handle is the tool's (Alt+left orbits elsewhere); the middle button orbits anywhere.
			else if (!(sub.OverToolHandle && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) && KeymapInput::IsPressed(c_Orbit))
				sub.Drag = CameraDrag::Orbit;
			started = sub.Drag != CameraDrag::None;
			if (started && !sub.LookedAt) // The focus would close the dialog
				ImGui::SetWindowFocus();
			// Orbit Around Selection: the drag turns around the selection's center as it was when the drag started.
			sub.OrbitPivot.reset();
			if (sub.Drag == CameraDrag::Orbit && m_Navigation.OrbitAroundSelection)
			{
				if (Scene* scene = context.GetActiveScene().get())
					sub.OrbitPivot = SceneBounds::GetSelectionCenter(*scene, context.GetSelection());
			}
		}
		const bool held = (sub.Drag == CameraDrag::Fly && KeymapInput::IsDragging(c_Fly))
			|| (sub.Drag == CameraDrag::Pan && KeymapInput::IsDragging(c_Pan))
			|| (sub.Drag == CameraDrag::Orbit && KeymapInput::IsDragging(c_Orbit))
			|| (sub.Drag == CameraDrag::Zoom && KeymapInput::IsDragging(c_ZoomDrag));
		if (sub.Drag != CameraDrag::None && !held)
			EndCameraDrag(sub);

		// A view whose rotation is locked (the quad view's axis views) pans where it would orbit or fly, as Blender's do.
		const bool locked = camera.IsRotationLocked();
		const bool flying = sub.Drag == CameraDrag::Fly && !locked;
		// Fly mode hides the cursor and frees it from the screen edges once the mouse moves past the drag threshold; it comes
		// back where it was. A right click that does not move (the view's context menu, KeymapActions::c_ContextMenu) leaves
		// the cursor alone: it stays where the menu opens.
		if (flying && IsAnyMouseDragPastThreshold() && !m_CursorLocked)
		{
			Input::SetCursorMode(CursorMode::Locked);
			m_CursorLocked = true;
		}

		EditorCameraInput input;
		// The first frame of a drag has no meaningful delta (the mouse may just have entered the window), nor has a fly before
		// the mouse moved past the threshold (a click's jitter turns nothing).
		if (sub.Drag != CameraDrag::None && !started && (!flying || m_CursorLocked))
			input.MouseDelta = glm::vec2(io.MouseDelta.x, io.MouseDelta.y);
		if (!std::isfinite(input.MouseDelta.x) || !std::isfinite(input.MouseDelta.y))
			input.MouseDelta = glm::vec2(0.0f);
		input.Orbit = sub.Drag == CameraDrag::Orbit && !locked;
		input.Pan = sub.Drag == CameraDrag::Pan || (locked && (sub.Drag == CameraDrag::Orbit || sub.Drag == CameraDrag::Fly));
		input.Fly = flying;
		input.Zoom = sub.Drag == CameraDrag::Zoom;
		if (hovered || input.Fly)
			input.Scroll = KeymapInput::GetWheel(c_Dolly);
		// Zoom to Mouse Position: the wheel dollies toward the cursor's point of the view.
		if (m_Navigation.ZoomToMousePosition && hovered && !input.Fly && sub.Image.Size.x > 0.0f && sub.Image.Size.y > 0.0f)
		{
			const ImVec2 mouse = ImGui::GetMousePos();
			input.ZoomPoint = glm::vec2((mouse.x - sub.Image.Min.x) / sub.Image.Size.x * 2.0f - 1.0f, 1.0f - (mouse.y - sub.Image.Min.y) / sub.Image.Size.y * 2.0f);
		}
		if (input.Orbit)
			input.OrbitPivot = sub.OrbitPivot;
		if (input.Fly)
		{
			input.MoveForward = KeymapInput::IsDown(c_FlyForward);
			input.MoveBackward = KeymapInput::IsDown(c_FlyBackward);
			input.MoveLeft = KeymapInput::IsDown(c_FlyLeft);
			input.MoveRight = KeymapInput::IsDown(c_FlyRight);
			input.MoveUp = KeymapInput::IsDown(c_FlyUp);
			input.MoveDown = KeymapInput::IsDown(c_FlyDown);
			input.Fast = KeymapInput::IsDown(c_FlyFast);
		}
		camera.Update(input, io.DeltaTime, sub.Image.Size);
	}

	bool ViewportPanel::IsAnyMouseDragPastThreshold()
	{
		for (int button = 0; button < ImGuiMouseButton_COUNT; button++)
		{
			if (ImGui::IsMouseDown(button) && ImGui::IsMouseDragPastThreshold(button))
				return true;
		}
		return false;
	}

	void ViewportPanel::EndCameraDrag(SubView& sub)
	{
		const bool flew = sub.Drag == CameraDrag::Fly;
		sub.Drag = CameraDrag::None;
		if (flew && m_CursorLocked)
		{
			Input::SetCursorMode(CursorMode::Normal);
			m_CursorLocked = false;
		}
	}

	////////////////////////////////////////////////////////////////////////////////
	// Tools
	////////////////////////////////////////////////////////////////////////////////

	ViewportToolContext ViewportPanel::MakeToolContext(EditorPanelContext& panelContext, const SubView& sub, const ViewportView& view, const ViewportTool& tool) const
	{
		// While another tool's operation runs (a gizmo drag), the mouse and keys are that operation's: the tool sees them
		// claimed for the whole operation, not only in the frames its owner claims something.
		const bool otherOperation = std::any_of(sub.Tools.begin(), sub.Tools.end(), [&tool](const Scope<ViewportTool>& other)
		{
			return other.get() != &tool && other->IsActive();
		});
		// One view's gizmo takes the mouse at a time: the one whose operation runs, else the hovered view's, unless a camera drag
		// runs, a tool claimed the mouse, or another tool's operation (here or in another view) runs. A handle of one view that
		// reaches over a neighbour's edge is never grabbed from the neighbour. With the mouse over no view the gizmos keep their
		// colors (a disabled gizmo is drawn gray) except in the frame of a press, the only one in which ImGuizmo starts a drag:
		// a press on the toolbar's background or another panel never grabs a handle that reaches there.
		const bool anyHovered = std::any_of(m_SubViews.begin(), m_SubViews.end(), [](const SubView& other) { return other.Hovered; });
		const bool owner = IsToolActive(sub) || sub.Hovered || (!anyHovered && !ImGui::IsMouseClicked(ImGuiMouseButton_Left));
		return ViewportToolContext {
			.Panel = panelContext,
			.Slot = sub.Slot,
			.ImageRect = sub.Image,
			.View = view,
			.Hovered = sub.Hovered,
			.TakesKeys = sub.TakesKeys,
			.ActionTarget = sub.TakesKeys && !KeymapInput::GetTriggered().empty(),
			.ShowsHints = sub.ShowsHints,
			.GizmoEnabled = owner && sub.Drag == CameraDrag::None && !sub.ToolClaims.Mouse && !otherOperation && !IsOtherSubViewBusy(sub),
			.MouseClaimed = sub.ToolClaims.Mouse || otherOperation,
			.KeysClaimed = sub.ToolClaims.Keys || otherOperation,
			.DrawList = ImGui::GetWindowDrawList(),
			.LabelMax = glm::vec2(sub.LabelMax.x, sub.LabelMax.y)
		};
	}

	ViewportToolInput ViewportPanel::HandleToolInput(EditorPanelContext& panelContext, SubView& sub, const ViewportView& view)
	{
		sub.ToolClaims = {};
		for (const Scope<ViewportTool>& tool : sub.Tools)
		{
			// Each tool sees what the ones before it claimed.
			const ViewportToolContext toolContext = MakeToolContext(panelContext, sub, view, *tool);
			const ViewportToolInput claim = tool->HandleInput(toolContext);
			sub.ToolClaims.Mouse = sub.ToolClaims.Mouse || claim.Mouse;
			sub.ToolClaims.Keys = sub.ToolClaims.Keys || claim.Keys;
		}
		return sub.ToolClaims;
	}

	bool ViewportPanel::DrawTools(EditorPanelContext& panelContext, SubView& sub, const ViewportView& view)
	{
		sub.ToolsDrawn = true;
		bool overHandle = false;
		for (const Scope<ViewportTool>& tool : sub.Tools)
			overHandle = tool->Draw(MakeToolContext(panelContext, sub, view, *tool)) || overHandle;
		return overHandle;
	}

	bool ViewportPanel::IsToolActive(const SubView& sub)
	{
		return std::any_of(sub.Tools.begin(), sub.Tools.end(), [](const Scope<ViewportTool>& tool) { return tool->IsActive(); });
	}

	bool ViewportPanel::IsToolActive() const
	{
		return std::any_of(m_SubViews.begin(), m_SubViews.end(), [](const SubView& sub) { return IsToolActive(sub); });
	}

	void ViewportPanel::ResetTools(EditorContext& context, SubView& sub)
	{
		if (!sub.ToolsDrawn)
			return;
		for (const Scope<ViewportTool>& tool : sub.Tools)
			tool->Reset(context);
		sub.ToolsDrawn = false;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Overlays and drops
	////////////////////////////////////////////////////////////////////////////////

	void ViewportPanel::DrawOverlays(EditorContext& context, const SubView& sub, const ViewportView& view, const EditorFrameStats& frame, float top)
	{
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const ImVec2 imageMin(sub.Image.Min.x, sub.Image.Min.y);
		const float margin = ImGui::GetStyle().ItemSpacing.x;
		const UI::ThemeColors& colors = UI::GetThemeColors();

		if (!view.Notice.empty())
		{
			const float width = ImGui::CalcTextSize(view.Notice.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.0f;
			ViewportToolbar::DrawTextBox(drawList, ImVec2(std::max(imageMin.x + (sub.Image.Size.x - width) * 0.5f, imageMin.x), imageMin.y + margin), { view.Notice },
				colors.Warning);
		}
		else if (sub.LightWaitsSince && context.GetViewport().Now() - *sub.LightWaitsSince >= c_LightNoticeDelay)
		{
			// Who switched it on sees nothing change yet.
			const std::string text = "Global illumination is getting ready: it shows in a moment";
			const float width = ImGui::CalcTextSize(text.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.0f;
			ViewportToolbar::DrawTextBox(drawList, ImVec2(std::max(imageMin.x + (sub.Image.Size.x - width) * 0.5f, imageMin.x), imageMin.y + margin), { text }, colors.Text);
			UI::ItemProbe::Record("Viewport.LightNotice", true, 0, text);
		}

		// Each view's own stats: what its renderer drew this frame.
		SceneView& sceneView = context.GetViewport().GetView(sub.Slot);
		ViewportRenderer* renderer = sceneView.FindRenderer();
		if (sceneView.GetSettings().ShowStats && renderer)
			ViewportToolbar::DrawStatsOverlay(drawList, ImVec2(imageMin.x + margin, top), *renderer, view, frame);
		DrawBoneMask(context, sub, view);
	}

	void ViewportPanel::DrawPlayingClip(EditorPanelContext& panelContext, SubView& sub, float top)
	{
		EditorContext& context = panelContext.Context;
		const AssetHandle clip = context.GetClipPlayback().GetClip();
		const std::optional<AssetMetadata> metadata = clip.IsValid() && context.GetAssetManager() ? context.GetAssetManager()->GetMetadata(clip) : std::nullopt;
		if (!metadata || !panelContext.Shell)
			return;
		const Ref<const AnimationClip>& unsaved = context.GetClipPlayback().GetUnsaved();
		const std::string name = unsaved ? unsaved->GetName() : metadata->Name;
		const std::string text = fmt::format("Playing {}", name);
		const ImGuiStyle& style = ImGui::GetStyle();
		const ImVec2 padding = style.FramePadding;
		// A draft plays as long as the dialog that makes it is open.
		const float stop = unsaved ? 0.0f : style.ItemSpacing.x + UI::GetToolbarButtonWidth(Icons::Square, "Stop");
		const ImVec2 size(ImGui::CalcTextSize(text.c_str()).x + padding.x * 2.0f + stop, ImGui::GetFrameHeight());
		const ImVec2 position(std::max(sub.Image.Min.x + (sub.Image.Size.x - size.x) * 0.5f, sub.Image.Min.x), top);
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(position, ImVec2(position.x + size.x, position.y + size.y), ImGui::GetColorU32(colors.Overlay), style.FrameRounding);
		drawList->AddText(ImVec2(position.x + padding.x, position.y + padding.y), ImGui::GetColorU32(colors.Text), text.c_str());
		UI::ItemProbe::RecordRect("Viewport.PlayingClip", position, ImVec2(position.x + size.x, position.y + size.y), true, 0, name);
		if (unsaved)
			return;
		ImGui::SetCursorScreenPos(ImVec2(position.x + size.x - UI::GetToolbarButtonWidth(Icons::Square, "Stop"), position.y));
		if (UI::ToolbarButton("Viewport.StopClip", Icons::Square, "Stop",
			KeymapInput::WithShortcut("The character stands as before again", KeymapActions::c_CancelOperation)))
		{
			panelContext.Shell->RunCommand("clip.play", { { "stop", true } });
		}
		// Never a pick of what is behind it.
		if (ImGui::IsItemHovered() || ImGui::IsItemActive())
			sub.Click.reset();
	}

	bool ViewportPanel::StopClip(EditorPanelContext& panelContext)
	{
		// A clip that plays on a character goes on until it is cancelled, as a tool's operation does.
		if (!panelContext.Context.GetClipPlayback().IsPlaying() || !panelContext.Shell || ImGui::GetIO().WantTextInput || IsToolActive()
			|| ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)
			|| !KeymapInput::IsPressed(KeymapActions::c_CancelOperation, KeymapInput::Route::Direct, false, KeymapInput::Device::Keyboard))
			return false;
		panelContext.Shell->RunCommand("clip.play", { { "stop", true } });
		return true;
	}

	void ViewportPanel::DrawBoneMask(EditorContext& context, const SubView& sub, const ViewportView& view)
	{
		if (!m_AnimationGraph)
			return;
		const AnimationBoneMaskOverlay& overlay = m_AnimationGraph->GetBoneMaskOverlay();
		const Entity selected = context.GetPrimarySelection();
		const Ref<Scene>& scene = context.GetActiveScene();
		if (!overlay.Enabled || !selected || !scene)
			return;
		const AnimatorComponent* animator = selected.TryGetComponent<AnimatorComponent>();
		const ISkinningPoses* poses = scene->GetService<ISkinningPoses>();
		AssetManagerBase* assets = scene->GetAssetManager();
		if (!animator || !poses || !assets)
			return;
		const Ref<Skeleton> skeleton = assets->GetAsset<Skeleton>(animator->Skeleton);
		SkeletonPose& pose = m_MaskPose; // Kept between frames: no allocation per frame
		if (!skeleton || !poses->GetPose(selected.GetHandle(), pose) || pose.Joints.size() != skeleton->GetJointCount())
			return;
		// The mask names joints: look its weights up once per mask change and skeleton, not per frame.
		if (m_MaskWeightsVersion != overlay.Version || m_MaskWeightsSkeleton != animator->Skeleton || m_MaskWeights.size() != skeleton->GetJointCount())
		{
			m_MaskWeights.assign(skeleton->GetJointCount(), overlay.DefaultWeight);
			for (uint32_t joint = 0; joint < skeleton->GetJointCount(); joint++)
			{
				const auto weight = overlay.Weights.find(skeleton->GetJointName(static_cast<JointIndex>(joint)));
				if (weight != overlay.Weights.end())
					m_MaskWeights[joint] = weight->second;
			}
			m_MaskWeightsVersion = overlay.Version;
			m_MaskWeightsSkeleton = animator->Skeleton;
		}

		const glm::mat4* drawn = scene->FindDrawnTransform(selected.GetHandle());
		const glm::mat4 model = drawn ? *drawn : scene->GetWorldTransform(selected);
		const glm::mat4 viewProjection = view.Camera.Projection * view.Camera.View * model;
		// Kept between frames: no allocation per frame.
		std::vector<ImVec2>& screen = m_MaskScreen;
		std::vector<uint8_t>& visible = m_MaskVisible;
		screen.assign(pose.Joints.size(), ImVec2(0.0f, 0.0f));
		visible.assign(pose.Joints.size(), 0);
		for (size_t joint = 0; joint < pose.Joints.size(); joint++)
		{
			const glm::vec4 clip = viewProjection * pose.Joints[joint][3];
			if (clip.w <= 0.0f)
				continue;
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			screen[joint] = ImVec2(sub.Image.Min.x + (ndc.x * 0.5f + 0.5f) * sub.Image.Size.x, sub.Image.Min.y + (0.5f - ndc.y * 0.5f) * sub.Image.Size.y);
			visible[joint] = 1;
		}
		const ImVec2 imageMin(sub.Image.Min.x, sub.Image.Min.y);
		const ImVec2 imageMax(sub.Image.Min.x + sub.Image.Size.x, sub.Image.Min.y + sub.Image.Size.y);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->PushClipRect(imageMin, imageMax, true);
		const float radius = std::max(2.0f, ImGui::GetFontSize() * 0.25f);
		const float thickness = std::max(1.0f, ImGui::GetFontSize() * 0.12f);
		const ImU32 outline = UI::ToColorU32(UI::GetThemeColors().Chrome);
		for (size_t joint = 0; joint < pose.Joints.size(); joint++)
		{
			if (!visible[joint])
				continue;
			const ImU32 color = UI::ToColorU32(AnimationBoneMaskView::GetWeightColor(m_MaskWeights[joint]));
			const JointIndex parent = skeleton->GetParent(static_cast<JointIndex>(joint));
			if (parent != c_NoJoint && parent < pose.Joints.size() && visible[parent])
				drawList->AddLine(screen[parent], screen[joint], color, thickness);
			drawList->AddCircleFilled(screen[joint], radius + 1.0f, outline);
			drawList->AddCircleFilled(screen[joint], radius, color);
		}
		drawList->PopClipRect();
		const auto first = std::find(visible.begin(), visible.end(), 1);
		if (first != visible.end())
		{
			const size_t joint = static_cast<size_t>(first - visible.begin());
			UI::ItemProbe::Record("Viewport.BoneMask", true, UI::ToColorU32(AnimationBoneMaskView::GetWeightColor(m_MaskWeights[joint])),
				fmt::format("{} {}", overlay.Mask, pose.Joints.size()));
		}
	}

	void ViewportPanel::DrawSceneLoadOverlay(EditorContext& context)
	{
		const EditorSceneLoadStatus& status = context.GetSceneLoadStatus();
		const ImGuiStyle& style = ImGui::GetStyle();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const std::string name = DescribeOpeningScene(context);
		// The load's progress counts the scene's document as it is read (SceneReadProgress), then what the scene uses by bytes:
		// the bar moves on in both steps, and the step says what the time goes to (last, the view's render proxies are built).
		// Before it, a project's start scene waits for the scan of the project's assets, whose progress shows then.
		float progress = status.Progress;
		std::string stage;
		if (const std::optional<AssetScanProgress> scan = context.GetAssetScanProgress())
		{
			const bool walking = scan->Phase == AssetScanPhase::Walking || scan->Total == 0;
			progress = walking ? 0.0f : static_cast<float>(scan->Done) / static_cast<float>(scan->Total);
			stage = walking ? fmt::format("Listing the project's files: {}", StringUtils::FormatThousands(scan->Done))
				: fmt::format("Registering the project's assets: {} / {}", StringUtils::FormatThousands(scan->Done), StringUtils::FormatThousands(scan->Total));
		}
		else
		{
			const char* step = status.State == SceneLoadState::LoadingScene ? "Reading the scene"
				: status.State == SceneLoadState::Preparing ? "Preparing the view" : "Loading what it uses";
			stage = fmt::format("{} {:.0f}%", step, std::floor(status.Progress * 100.0f));
		}

		// A card in the middle of the image: the scene's name over the progress bar (no item takes the image's clicks but the
		// bar, which takes none either).
		const float width = std::min(ImGui::GetFontSize() * c_SceneLoadCardInFontSizes, std::max(m_AreaSize.x - style.WindowPadding.x * 2.0f, 0.0f));
		const float height = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetFrameHeight() + style.WindowPadding.y * 2.0f;
		const ImVec2 cardMin(m_AreaMin.x + (m_AreaSize.x - width) * 0.5f, m_AreaMin.y + (m_AreaSize.y - height) * 0.5f);
		const ImVec2 cardMax(cardMin.x + width, cardMin.y + height);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(cardMin, cardMax, ImGui::GetColorU32(colors.Overlay), style.WindowRounding);
		const ImVec2 contentMin(cardMin.x + style.WindowPadding.x, cardMin.y + style.WindowPadding.y);
		const float contentWidth = std::max(width - style.WindowPadding.x * 2.0f, 0.0f);
		UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Body);
		const std::string title = UI::ElideStart(fmt::format("Opening {}", name), contentWidth);
		drawList->AddText(contentMin, ImGui::GetColorU32(colors.Text), title.c_str());
		ImGui::PopFont();
		ImGui::SetCursorScreenPos(ImVec2(contentMin.x, contentMin.y + ImGui::GetTextLineHeightWithSpacing()));
		UI::StrataProgressBar("Viewport.SceneLoad", progress, stage, contentWidth);
	}

	void ViewportPanel::AcceptAssetDrops(const SubView& sub)
	{
		// Over the view's image (the image is no item).
		const ImRect image(ImVec2(sub.Image.Min.x, sub.Image.Min.y), ImVec2(sub.Image.Min.x + sub.Image.Size.x, sub.Image.Min.y + sub.Image.Size.y));
		if (!ImGui::BeginDragDropTargetCustom(image, ImGui::GetID(GetSlotId(c_SceneImageIds, sub.Slot))))
			return;
		// Accepted before the release, so that the view shows where it would land while it hovers: no rectangle around the
		// whole view, and the view's label at the pointer instead of the source's tooltip. Every asset is accepted, so that a
		// release over the view always ends the drag here; those that cannot be placed do nothing (the label said why).
		const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(DragDrop::c_Asset,
			ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect | ImGuiDragDropFlags_AcceptNoPreviewTooltip);
		if (payload && payload->DataSize == static_cast<int>(sizeof(AssetHandle)) && sub.Image.Size.x > 0.0f && sub.Image.Size.y > 0.0f)
		{
			AssetHandle asset = UUID::Null();
			std::memcpy(&asset, payload->Data, sizeof(AssetHandle));
			m_Drag = AssetDrag { asset, sub.Slot, payload->IsDelivery() };
		}
		ImGui::EndDragDropTarget();
	}

	void ViewportPanel::UpdatePlacement(EditorPanelContext& panelContext, const SubView& sub, const std::optional<ViewportView>& view, bool canvasMode)
	{
		EditorContext& context = panelContext.Context;
		PlacementPreview& preview = context.GetViewport().GetPlacementPreview();
		if (!m_Drag || !view)
		{
			if (preview.IsActive())
				preview.Clear();
			return;
		}
		// The pointer's ray through the camera the view shows (the scene's with Game camera), snapping as the gizmo does: the
		// toolbar's Snap, inverted while viewport.snapInvert is held (Ctrl).
		const ViewportToolSettings& toolSettings = context.GetViewport().GetToolSettings();
		const ImGuiIO& io = ImGui::GetIO();
		const glm::vec2 ndc((io.MousePos.x - sub.Image.Min.x) / sub.Image.Size.x * 2.0f - 1.0f, 1.0f - (io.MousePos.y - sub.Image.Min.y) / sub.Image.Size.y * 2.0f);
		PlacementPointer pointer;
		pointer.Asset = m_Drag->Asset;
		pointer.PointerRay = EditorPlacement::MakeViewRay(view->Camera, ndc);
		pointer.MaxDistance = view->Camera.Far;
		pointer.FallbackDistance = EditorPlacement::GetFallbackDistance(view->FromScene ? nullptr : &context.GetViewport().GetView(sub.Slot).GetCamera());
		if (toolSettings.Snap != KeymapInput::IsDown(KeymapActions::c_SnapInvert))
			pointer.Snap = toolSettings.TranslateSnap;
		pointer.CanvasMode = canvasMode;
		pointer.Slot = sub.Slot;
		preview.Update(context, pointer);
		if (!m_Drag->Delivered)
			return;

		// The drop: the same request the ghost was placed by, so it lands where the ghost stood.
		if (preview.GetKind() == PlacementPreview::Kind::Place)
		{
			EditorActions::PlaceAsset(panelContext.Runner, context, panelContext.Commands, preview.MakeDropParameters());
		}
		else if (preview.GetKind() == PlacementPreview::Kind::Material && preview.GetTarget())
		{
			// Onto the mesh under the pointer: its renderer's material (one undo step).
			RunEditorCommand(context, panelContext.Commands, "component.set", { { "entity", UUIDToJson(preview.GetTarget().GetUUID()) },
				{ "component", "MeshRenderer" }, { "values", { { "Material", UUIDToJson(m_Drag->Asset) } } } });
		}
		preview.Clear();
		m_Drag.reset();
	}

	void ViewportPanel::DrawPlacementLabel(EditorContext& context)
	{
		const PlacementPreview& preview = context.GetViewport().GetPlacementPreview();
		if (!m_Drag || !preview.IsActive() || preview.GetLabel().empty())
			return;
		const ViewportImageArea& image = GetSubView(m_Drag->Slot).Image;
		const ImVec2 imageMin(image.Min.x, image.Min.y);
		const ImVec2 imageMax(image.Min.x + image.Size.x, image.Min.y + image.Size.y);
		// The box's lines are made again only when the label changed.
		if (m_PlacementLabelVersion != preview.GetLabelVersion())
		{
			m_PlacementLabel.assign(1, preview.GetLabel());
			m_PlacementLabelVersion = preview.GetLabelVersion();
		}
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImVec4& color = preview.GetLabelStyle() == PlacementPreview::LabelStyle::Warning ? colors.Warning
			: (preview.GetLabelStyle() == PlacementPreview::LabelStyle::Quiet ? colors.TextSecondary : colors.Text);
		// Beside the pointer, kept inside the image.
		const ImVec2 padding = ImGui::GetStyle().FramePadding;
		const ImVec2 size(ImGui::CalcTextSize(preview.GetLabel().c_str()).x + padding.x * 2.0f, ImGui::GetTextLineHeightWithSpacing() + padding.y * 2.0f);
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		const float offset = ImGui::GetFontSize();
		const ImVec2 position(std::max(imageMin.x, std::min(mouse.x + offset, imageMax.x - size.x)),
			std::max(imageMin.y, std::min(mouse.y + offset, imageMax.y - size.y)));
		ViewportToolbar::DrawTextBox(ImGui::GetWindowDrawList(), position, m_PlacementLabel, color);
		UI::ItemProbe::RecordRect("Viewport.PlacementLabel", position, ImVec2(position.x + size.x, position.y + size.y), true, ImGui::GetColorU32(color),
			preview.GetLabel());
	}

}
