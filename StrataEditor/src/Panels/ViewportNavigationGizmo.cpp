#include "Panels/ViewportNavigationGizmo.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorPreferences.h"
#include "Editor/EditorViewport.h"
#include "Editor/SceneBounds.h"
#include "Editor/SceneView.h"
#include "Editor/SceneViewActions.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>

namespace Strata
{

	namespace
	{

		// In text heights: the ball's radius, a disc's, the margin to the image's edges and between the buttons.
		constexpr float c_RadiusInFontSizes = 2.6f;
		constexpr float c_DiscRadiusInFontSizes = 0.62f;
		constexpr float c_MarginInFontSizes = 0.5f;
		constexpr float c_ButtonGapInFontSizes = 0.3f;
		constexpr float c_LineWidthInFontSizes = 0.1f;
		// The image must be this many gizmo widths wide, and twice as tall, to show it (a tiny view keeps its picture).
		constexpr float c_MinImageInGizmoSizes = 3.0f;
		// How opaque the ball's background is while the mouse is on it, the buttons always, and a negative axis's fill.
		constexpr float c_BallAlpha = 0.55f;
		constexpr float c_ButtonAlpha = 0.75f;
		constexpr float c_HollowAlpha = 0.3f;

		constexpr const char* c_AxisLetters[] = { "X", "Y", "Z" };
		constexpr const char* c_ButtonNames[] = { "Zoom", "Pan", "Projection", "Camera" };

		const ImVec4& GetAxisColor(uint32_t axis)
		{
			const UI::ThemeColors& colors = UI::GetThemeColors();
			return axis == 0 ? colors.AxisX : (axis == 1 ? colors.AxisY : colors.AxisZ);
		}

		ImVec2 ToImVec2(const glm::vec2& value)
		{
			return ImVec2(value.x, value.y);
		}

		// The tooltip of what a click on a disc gives, with the key that does the same ("Top view (Numpad 7)"), by SceneViewAxis.
		struct AxisTip
		{
			const char* Text;
			const char* Action;
		};
		constexpr AxisTip c_AxisTips[] = {
			{ "", "" },
			{ "Top view", KeymapActions::c_ViewTop },
			{ "Bottom view", KeymapActions::c_ViewBottom },
			{ "Front view", KeymapActions::c_ViewFront },
			{ "Back view", KeymapActions::c_ViewBack },
			{ "Right view", KeymapActions::c_ViewRight },
			{ "Left view", KeymapActions::c_ViewLeft }
		};

		bool IsAnyMouseClicked()
		{
			for (int button = 0; button < ImGuiMouseButton_COUNT; button++)
			{
				if (ImGui::IsMouseClicked(button))
					return true;
			}
			return false;
		}

		// A tooltip to the left of the gizmo, at the height of what it explains (under the pointer it would hide the discs aimed
		// at), recorded as the probe `key` at that point.
		void ShowTooltipLeftOf(std::string_view key, float left, float y, const char* text)
		{
			const ImVec2 anchor(left - ImGui::GetStyle().ItemSpacing.x, y);
			ImGui::SetNextWindowPos(anchor, ImGuiCond_Always, ImVec2(1.0f, 0.5f));
			ImGui::SetTooltip("%s", text);
			UI::ItemProbe::RecordRect(key, anchor, anchor, true, 0, text);
		}

	}

	std::optional<NavigationGizmoLayout> NavigationGizmoLayout::Compute(const ViewportImageArea& image, float fontSize, bool locked)
	{
		NavigationGizmoLayout layout;
		layout.Radius = fontSize * c_RadiusInFontSizes;
		layout.DiscRadius = fontSize * c_DiscRadiusInFontSizes;
		layout.ButtonSize = layout.DiscRadius * 2.0f;
		const float margin = fontSize * c_MarginInFontSizes;
		const float gap = fontSize * c_ButtonGapInFontSizes;
		const float width = layout.Radius * 2.0f + margin;
		const float height = layout.Radius * 2.0f + (layout.ButtonSize + gap) * static_cast<float>(NavigationButton::Count) + margin;
		if (image.Size.x < width * c_MinImageInGizmoSizes || image.Size.y < width * 2.0f)
			return std::nullopt;
		const glm::vec2 corner(image.Min.x + image.Size.x - margin, image.Min.y + margin);
		layout.Center = glm::vec2(corner.x - layout.Radius, corner.y + layout.Radius);
		if (locked)
		{
			// A locked view only zooms and pans: its pan button sits where the ball would.
			layout.Buttons[static_cast<size_t>(NavigationButton::Pan)] = glm::vec2(corner.x - layout.ButtonSize, corner.y);
			return layout;
		}
		layout.Ball = true;
		const bool buttonsFit = image.Size.y >= height;
		if (!buttonsFit)
			return layout;
		float y = corner.y + layout.Radius * 2.0f + gap;
		for (size_t button = 0; button < layout.Buttons.size(); button++)
		{
			layout.Buttons[button] = glm::vec2(layout.Center.x - layout.ButtonSize * 0.5f, y);
			y += layout.ButtonSize + gap;
		}
		return layout;
	}

	std::array<NavigationGizmoLayout::Disc, 6> NavigationGizmoLayout::GetDiscs(const glm::mat4& view) const
	{
		const glm::mat3 rotation(view);
		std::array<Disc, 6> discs;
		const float reach = Radius - DiscRadius;
		for (uint32_t index = 0; index < 6; index++)
		{
			Disc& disc = discs[index];
			disc.Axis = index / 2;
			disc.Sign = index % 2 == 0 ? 1.0f : -1.0f;
			glm::vec3 direction(0.0f);
			direction[static_cast<int>(disc.Axis)] = disc.Sign;
			// The view matrix may carry a scale (it does not for cameras, but a degenerate one must not grow the ball).
			glm::vec3 inView = rotation * direction;
			const float length = glm::length(inView);
			inView = length > 1e-6f ? inView / length : glm::vec3(0.0f);
			// The screen's Y points down.
			disc.Position = Center + glm::vec2(inView.x, -inView.y) * reach;
			disc.Depth = inView.z;
		}
		std::stable_sort(discs.begin(), discs.end(), [](const Disc& a, const Disc& b) { return a.Depth < b.Depth; });
		return discs;
	}

	NavigationGizmoLayout::Hit NavigationGizmoLayout::Find(const glm::vec2& point, const std::array<Disc, 6>& discs) const
	{
		Hit hit;
		if (Ball)
		{
			// The nearest disc first: they are drawn the farthest first.
			for (size_t index = discs.size(); index-- > 0;)
			{
				if (glm::distance(point, discs[index].Position) <= DiscRadius)
				{
					hit.Disc = index;
					return hit;
				}
			}
			if (glm::distance(point, Center) <= Radius)
			{
				hit.Ball = true;
				return hit;
			}
		}
		for (size_t button = 0; button < Buttons.size(); button++)
		{
			if (!Buttons[button])
				continue;
			const glm::vec2 center = *Buttons[button] + glm::vec2(ButtonSize * 0.5f);
			if (glm::distance(point, center) <= ButtonSize * 0.5f)
			{
				hit.Button = static_cast<NavigationButton>(button);
				return hit;
			}
		}
		return hit;
	}

	SceneViewAxis GetNavigationDiscView(uint32_t axis, float sign)
	{
		const bool positive = sign > 0.0f;
		switch (axis)
		{
			case 0: return positive ? SceneViewAxis::Right : SceneViewAxis::Left;
			case 1: return positive ? SceneViewAxis::Top : SceneViewAxis::Bottom;
			default: return positive ? SceneViewAxis::Front : SceneViewAxis::Back;
		}
	}

	SceneViewAxis GetNavigationDiscClickView(uint32_t axis, float sign, SceneViewAxis current)
	{
		const SceneViewAxis view = GetNavigationDiscView(axis, sign);
		return view == current ? GetOppositeAxis(view) : view;
	}

	const EditorNavigation::Options& ViewportNavigationGizmo::GetOptions(EditorContext& context)
	{
		const EditorPreferences& preferences = context.GetPreferences();
		if (!m_OptionsRead || m_OptionsVersion != preferences.GetVersion())
		{
			m_Options = EditorNavigation::GetOptions(preferences);
			m_OptionsVersion = preferences.GetVersion();
			m_OptionsRead = true;
		}
		return m_Options;
	}

	std::optional<NavigationGizmoLayout> ViewportNavigationGizmo::MakeLayout(const ViewportToolContext& context)
	{
		if (!GetOptions(context.GetEditor()).NavigationGizmo)
			return std::nullopt;
		const EditorCamera& camera = context.GetEditor().GetViewport().GetView(context.Slot).GetCamera();
		return NavigationGizmoLayout::Compute(context.ImageRect, ImGui::GetFontSize(), camera.IsRotationLocked());
	}

	ViewportToolInput ViewportNavigationGizmo::HandleInput(const ViewportToolContext& context)
	{
		const std::optional<NavigationGizmoLayout> layout = MakeLayout(context);
		if (!layout)
		{
			m_Drag = DragKind::None;
			m_Hovered = {};
			return {};
		}
		EditorContext& editor = context.GetEditor();
		SceneView& view = editor.GetViewport().GetView(context.Slot);
		EditorCamera& camera = view.GetCamera();
		const ImGuiIO& io = ImGui::GetIO();
		const glm::vec2 mouse(io.MousePos.x, io.MousePos.y);

		if (m_Drag != DragKind::None)
		{
			if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
			{
				m_Drag = DragKind::None;
				return { true, false };
			}
			if (!ImGui::IsMousePosValid())
				return { true, false };
			EditorCameraInput input;
			input.MouseDelta = mouse - m_LastMouse;
			m_LastMouse = mouse;
			input.Orbit = m_Drag == DragKind::Orbit && !camera.IsRotationLocked();
			if (input.Orbit)
				input.OrbitPivot = m_OrbitPivot;
			input.Zoom = m_Drag == DragKind::Zoom;
			input.Pan = m_Drag == DragKind::Pan;
			if (input.MouseDelta != glm::vec2(0.0f))
			{
				camera.Update(input, io.DeltaTime, context.ImageRect.Size);
				view.GetSettings().PilotGameCamera = false;
			}
			return { true, false };
		}

		// Only for the view under the mouse, and never under another tool's operation or what a tool before it took, nor while a
		// button pressed elsewhere is held: a box select or a camera drag that crosses the corner goes on.
		m_Hovered = {};
		if (!context.Hovered || context.MouseClaimed || !ImGui::IsMousePosValid())
			return {};
		const bool pressed = IsAnyMouseClicked();
		if (!pressed && ImGui::IsAnyMouseDown())
			return {};
		m_Hovered = layout->Find(mouse, layout->GetDiscs(context.GetViewMatrix()));
		// A hover takes nothing: the transform gizmo keeps its colors, and only a press decides what the mouse does.
		if (!m_Hovered.Any() || !pressed)
			return {};
		if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		{
			const bool autoPerspective = GetOptions(editor).AutoPerspective;
			if (m_Hovered.Disc)
			{
				const NavigationGizmoLayout::Disc disc = layout->GetDiscs(context.GetViewMatrix())[*m_Hovered.Disc];
				camera.SetAxisView(GetNavigationDiscClickView(disc.Axis, disc.Sign, camera.GetAxis()), autoPerspective);
				view.GetSettings().PilotGameCamera = false;
			}
			else if (m_Hovered.Ball)
			{
				m_Drag = DragKind::Orbit;
				// As an orbit drag: around the selection's center at the press, with Orbit Around Selection.
				m_OrbitPivot.reset();
				if (Scene* scene = editor.GetActiveScene().get(); scene && GetOptions(editor).OrbitAroundSelection)
					m_OrbitPivot = SceneBounds::GetSelectionCenter(*scene, editor.GetSelection());
			}
			else if (m_Hovered.Button == NavigationButton::Zoom)
			{
				m_Drag = DragKind::Zoom;
			}
			else if (m_Hovered.Button == NavigationButton::Pan)
			{
				m_Drag = DragKind::Pan;
			}
			else if (m_Hovered.Button == NavigationButton::Projection)
			{
				camera.ToggleProjection();
				view.GetSettings().PilotGameCamera = false;
			}
			else if (m_Hovered.Button == NavigationButton::Camera)
			{
				view.GetSettings().PilotGameCamera = !view.GetSettings().PilotGameCamera;
			}
			m_LastMouse = mouse;
		}
		// The press is the gizmo's (any button): no pick, box, camera drag or transform handle's drag starts under it. ImGuizmo
		// starts a drag only in the frame of a press, so this frame's claim keeps the handles under the gizmo inert.
		return { true, false };
	}

	bool ViewportNavigationGizmo::Draw(const ViewportToolContext& context)
	{
		const std::optional<NavigationGizmoLayout> layout = MakeLayout(context);
		if (!layout || !context.DrawList)
			return false;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImDrawList* drawList = context.DrawList;
		const float fontSize = ImGui::GetFontSize();
		const float lineWidth = std::max(1.0f, fontSize * c_LineWidthInFontSizes);
		const ImVec2 imageMin = ToImVec2(context.ImageRect.Min);
		const ImVec2 imageMax = ToImVec2(context.ImageRect.Min + context.ImageRect.Size);
		drawList->PushClipRect(imageMin, imageMax, true);
		MakeKeys(context.Slot);
		const SceneView& view = context.GetEditor().GetViewport().GetView(context.Slot);
		const float tooltipLeft = layout->Center.x - (layout->Ball ? layout->Radius : layout->ButtonSize * 0.5f);

		if (layout->Ball)
		{
			const std::array<NavigationGizmoLayout::Disc, 6> discs = layout->GetDiscs(context.GetViewMatrix());
			// The ball shows while the mouse is on it or it orbits, as Blender's does.
			if (m_Hovered.Any() || m_Drag == DragKind::Orbit)
				drawList->AddCircleFilled(ToImVec2(layout->Center), layout->Radius, ImGui::GetColorU32(UI::WithAlpha(colors.Raised, c_BallAlpha)));
			// The positive axes' lines from the center, under the discs.
			for (const NavigationGizmoLayout::Disc& disc : discs)
			{
				if (disc.Sign > 0.0f)
					drawList->AddLine(ToImVec2(layout->Center), ToImVec2(disc.Position), ImGui::GetColorU32(GetAxisColor(disc.Axis)), lineWidth);
			}
			for (size_t index = 0; index < discs.size(); index++)
			{
				const NavigationGizmoLayout::Disc& disc = discs[index];
				const ImVec4& color = GetAxisColor(disc.Axis);
				const ImVec2 position = ToImVec2(disc.Position);
				const bool hovered = m_Hovered.Disc == index;
				if (disc.Sign > 0.0f)
				{
					drawList->AddCircleFilled(position, layout->DiscRadius, ImGui::GetColorU32(color));
					const char* letter = c_AxisLetters[disc.Axis];
					const ImVec2 size = ImGui::CalcTextSize(letter);
					drawList->AddText(ImVec2(position.x - size.x * 0.5f, position.y - size.y * 0.5f), ImGui::GetColorU32(colors.TextOnAccent), letter);
				}
				else
				{
					// Negative axes are hollow, as Blender's.
					drawList->AddCircleFilled(position, layout->DiscRadius, ImGui::GetColorU32(UI::WithAlpha(color, c_HollowAlpha)));
					drawList->AddCircle(position, layout->DiscRadius - lineWidth * 0.5f, ImGui::GetColorU32(color), 0, lineWidth);
				}
				if (hovered)
					drawList->AddCircle(position, layout->DiscRadius, ImGui::GetColorU32(colors.Text), 0, lineWidth);
				const glm::vec2 extent(layout->DiscRadius);
				// The depth as the probe's text, formatted in place.
				std::array<char, 16> depth {};
				const auto written = fmt::format_to_n(depth.data(), depth.size() - 1, "{:.3f}", disc.Depth);
				const std::string& key = m_DiscKeys[static_cast<size_t>(GetNavigationDiscView(disc.Axis, disc.Sign))];
				UI::ItemProbe::RecordRect(key, ToImVec2(disc.Position - extent), ToImVec2(disc.Position + extent), true, 0,
					std::string_view(depth.data(), static_cast<size_t>(written.out - depth.data())));
			}
			const char* hovered = "";
			SceneViewAxis clickView = SceneViewAxis::Free;
			if (m_Hovered.Disc)
			{
				const NavigationGizmoLayout::Disc& disc = discs[*m_Hovered.Disc];
				hovered = GetSceneViewAxisName(GetNavigationDiscView(disc.Axis, disc.Sign));
				clickView = GetNavigationDiscClickView(disc.Axis, disc.Sign, view.GetCamera().GetAxis());
			}
			else if (m_Hovered.Ball)
			{
				hovered = "Orbit";
			}
			const glm::vec2 extent(layout->Radius);
			UI::ItemProbe::RecordRect(m_BallKey, ToImVec2(layout->Center - extent), ToImVec2(layout->Center + extent), true, 0, hovered);
			if (UI::IsTooltipDue())
			{
				if (m_Hovered.Ball)
				{
					ShowTooltipLeftOf(m_TooltipKey, tooltipLeft, layout->Center.y, "Drag to orbit");
				}
				else if (m_Hovered.Disc)
				{
					const AxisTip& tip = c_AxisTips[static_cast<size_t>(clickView)];
					ShowTooltipLeftOf(m_TooltipKey, tooltipLeft, layout->Center.y, KeymapInput::WithShortcut(tip.Text, tip.Action));
				}
			}
		}

		const char* icons[] = { Icons::ZoomIn, Icons::Hand, Icons::Grid, Icons::Camera };
		const char* tooltips[] = { "Drag to zoom", "Drag to pan", "Perspective / Orthographic", "Look through the game's camera" };
		// The keys that do the same, where there are any.
		const char* actions[] = { "", "", KeymapActions::c_ToggleProjection, KeymapActions::c_GameCamera };
		for (size_t button = 0; button < layout->Buttons.size(); button++)
		{
			if (!layout->Buttons[button])
				continue;
			const glm::vec2 min = *layout->Buttons[button];
			const glm::vec2 center = min + glm::vec2(layout->ButtonSize * 0.5f);
			const NavigationButton kind = static_cast<NavigationButton>(button);
			const bool hovered = m_Hovered.Button == kind;
			const bool dragging = (kind == NavigationButton::Zoom && m_Drag == DragKind::Zoom) || (kind == NavigationButton::Pan && m_Drag == DragKind::Pan);
			const bool on = (kind == NavigationButton::Camera && view.GetSettings().PilotGameCamera)
				|| (kind == NavigationButton::Projection && view.GetCamera().IsOrthographic());
			ImVec4 fill = UI::WithAlpha(colors.Raised, c_ButtonAlpha);
			if (on)
				fill = colors.AccentMuted;
			if (hovered || dragging)
				fill = colors.Control;
			drawList->AddCircleFilled(ToImVec2(center), layout->ButtonSize * 0.5f, ImGui::GetColorU32(fill));
			const ImVec2 size = ImGui::CalcTextSize(icons[button]);
			drawList->AddText(ImVec2(center.x - size.x * 0.5f, center.y - size.y * 0.5f), ImGui::GetColorU32(colors.Text), icons[button]);
			UI::ItemProbe::RecordRect(m_ButtonKeys[button], ToImVec2(min), ToImVec2(min + glm::vec2(layout->ButtonSize)), true, 0, on ? "on" : "off");
			if (hovered && UI::IsTooltipDue())
				ShowTooltipLeftOf(m_TooltipKey, std::min(tooltipLeft, min.x), center.y, actions[button][0] != '\0' ? KeymapInput::WithShortcut(tooltips[button], actions[button]) : tooltips[button]);
		}
		drawList->PopClipRect();
		return m_Hovered.Any() || IsActive();
	}

	void ViewportNavigationGizmo::MakeKeys(uint32_t slot)
	{
		if (m_KeysSlot == slot)
			return;
		m_KeysSlot = slot;
		m_BallKey = fmt::format("Viewport.NavGizmo.{}", slot);
		for (size_t axis = 1; axis < m_DiscKeys.size(); axis++)
			m_DiscKeys[axis] = fmt::format("{}.{}", m_BallKey, GetSceneViewAxisName(static_cast<SceneViewAxis>(axis)));
		for (size_t button = 0; button < m_ButtonKeys.size(); button++)
			m_ButtonKeys[button] = fmt::format("{}.{}", m_BallKey, c_ButtonNames[button]);
		m_TooltipKey = m_BallKey + ".Tooltip";
	}

	void ViewportNavigationGizmo::Reset(EditorContext&)
	{
		m_Drag = DragKind::None;
		m_Hovered = {};
		m_OrbitPivot.reset();
	}

}
