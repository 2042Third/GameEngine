#include "Panels/SceneViewMenu.h"

#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorViewport.h"
#include "Editor/SceneView.h"
#include "Editor/SceneViewActions.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"

#include <glm/glm.hpp>
#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <array>
#include <initializer_list>
#include <iterator>
#include <string>
#include <tuple>
#include <utility>

namespace Strata
{

	namespace
	{

		struct AxisItem
		{
			SceneViewAxis Axis;
			const char* Action;
			const char* Perspective;  // The label of a perspective view along the axis
			const char* Orthographic; // Of an orthographic one
		};

		// In Blender's numpad order: front, back, right, left, top, bottom.
		constexpr std::array<AxisItem, 6> c_AxisItems = { {
			{ SceneViewAxis::Front, KeymapActions::c_ViewFront, "Front \xC2\xB7 Perspective", "Front \xC2\xB7 Orthographic" },
			{ SceneViewAxis::Back, KeymapActions::c_ViewBack, "Back \xC2\xB7 Perspective", "Back \xC2\xB7 Orthographic" },
			{ SceneViewAxis::Right, KeymapActions::c_ViewRight, "Right \xC2\xB7 Perspective", "Right \xC2\xB7 Orthographic" },
			{ SceneViewAxis::Left, KeymapActions::c_ViewLeft, "Left \xC2\xB7 Perspective", "Left \xC2\xB7 Orthographic" },
			{ SceneViewAxis::Top, KeymapActions::c_ViewTop, "Top \xC2\xB7 Perspective", "Top \xC2\xB7 Orthographic" },
			{ SceneViewAxis::Bottom, KeymapActions::c_ViewBottom, "Bottom \xC2\xB7 Perspective", "Bottom \xC2\xB7 Orthographic" } } };

		struct StepItem
		{
			const char* Action;
			float Yaw;
			float Pitch;
		};

		// As a drag of the scene to that side turns it (EditorCamera::Orbit): left turns the yaw up, up turns the pitch up.
		constexpr std::array<StepItem, 4> c_StepItems = { {
			{ KeymapActions::c_OrbitStepLeft, KeymapActions::c_OrbitStepDegrees, 0.0f },
			{ KeymapActions::c_OrbitStepRight, -KeymapActions::c_OrbitStepDegrees, 0.0f },
			{ KeymapActions::c_OrbitStepUp, 0.0f, KeymapActions::c_OrbitStepDegrees },
			{ KeymapActions::c_OrbitStepDown, 0.0f, -KeymapActions::c_OrbitStepDegrees } } };

		struct PanItem
		{
			const char* Action;
			glm::vec2 Direction; // As EditorCamera::Pan's mouse movement (+Y down): the scene follows it, the view moves the other way
		};

		// The labels' probes, one per view (made once: the label is drawn every frame).
		constexpr std::array<const char*, 4> c_LabelProbes = { "Viewport.Label.1", "Viewport.Label.2", "Viewport.Label.3", "Viewport.Label.4" };

		// Pan Left moves the view to the left, so the scene moves right with it.
		const std::array<PanItem, 4> c_PanItems = { {
			{ KeymapActions::c_PanStepLeft, { 1.0f, 0.0f } },
			{ KeymapActions::c_PanStepRight, { -1.0f, 0.0f } },
			{ KeymapActions::c_PanStepUp, { 0.0f, 1.0f } },
			{ KeymapActions::c_PanStepDown, { 0.0f, -1.0f } } } };

	}

	SceneViewMenu::KeyResult SceneViewMenu::HandleKeys(EditorCamera& camera, EditorCamera* turned, bool autoPerspective)
	{
		KeyResult result;
		// Zooming and panning never turn a view: a locked one takes them too.
		for (const auto& [action, steps] : { std::pair<const char*, float> { KeymapActions::c_ZoomStepIn, 1.0f }, { KeymapActions::c_ZoomStepOut, -1.0f } })
		{
			if (KeymapInput::IsPressed(action, KeymapInput::Route::Direct, true))
			{
				camera.Dolly(steps);
				result.Moved = true;
			}
		}
		for (const PanItem& item : c_PanItems)
		{
			if (KeymapInput::IsPressed(item.Action, KeymapInput::Route::Direct, true))
			{
				// In a view one unit high: the step is its share of the view's height.
				camera.Pan(item.Direction * KeymapActions::c_PanStepFraction, 1.0f);
				result.Moved = true;
			}
		}
		if (!turned)
			return result;
		for (const AxisItem& item : c_AxisItems)
		{
			if (KeymapInput::IsPressed(item.Action))
			{
				turned->SetAxisView(item.Axis, autoPerspective);
				result.Turned = true;
			}
		}
		if (KeymapInput::IsPressed(KeymapActions::c_ToggleProjection))
		{
			turned->ToggleProjection();
			result.Turned = true;
		}
		for (const StepItem& item : c_StepItems)
		{
			if (KeymapInput::IsPressed(item.Action, KeymapInput::Route::Direct, true))
			{
				turned->OrbitStep(item.Yaw, item.Pitch);
				result.Turned = true;
			}
		}
		if (KeymapInput::IsPressed(KeymapActions::c_ViewOpposite))
		{
			turned->ShowOppositeSide();
			result.Turned = true;
		}
		return result;
	}

	const char* SceneViewMenu::GetLabel(const EditorCamera& camera, bool sceneCamera)
	{
		if (sceneCamera)
			return "Game camera";
		for (const AxisItem& item : c_AxisItems)
		{
			if (item.Axis == camera.GetAxis())
				return camera.IsOrthographic() ? item.Orthographic : item.Perspective;
		}
		return camera.IsOrthographic() ? "Orthographic" : "Perspective";
	}

	ImVec2 SceneViewMenu::MeasureLabel(const EditorCamera& camera, bool sceneCamera, bool localView, uint32_t hidden, std::string& text)
	{
		text.clear();
		if (camera.IsRotationLocked() && !sceneCamera)
		{
			text += Icons::Lock;
			text += ' ';
		}
		text += GetLabel(camera, sceneCamera);
		if (localView)
			text += " \xc2\xb7 Local";
		if (hidden > 0)
			fmt::format_to(std::back_inserter(text), " \xc2\xb7 {} hidden", hidden);
		const ImGuiStyle& style = ImGui::GetStyle();
		const ImVec2 padding = style.FramePadding;
		const float textWidth = ImGui::CalcTextSize(text.c_str()).x;
		const float chevronWidth = ImGui::CalcTextSize(Icons::ChevronDown).x;
		return ImVec2(textWidth + style.ItemInnerSpacing.x + chevronWidth + padding.x * 2.0f, ImGui::GetTextLineHeightWithSpacing() + padding.y * 2.0f);
	}

	SceneViewRequest SceneViewMenu::DrawLabel(uint32_t slot, const ImVec2& position, EditorCamera& camera, ViewportSettings& settings, bool sceneCamera,
		bool localView, uint32_t hidden, bool autoPerspective, bool hasSelection, bool active, std::string& text, float& outBottom)
	{
		SceneViewRequest request;
		ImGui::PushID(static_cast<int>(slot));
		// The name (with the lock of a locked view) and a chevron, in a box as the other overlays are (the image's colors never
		// hide it), with a button under it that opens the menu: a click on it is the label's, never a pick of what is behind it
		// (ImGui counts the button as the hovered item).
		const ImVec2 size = MeasureLabel(camera, sceneCamera, localView, hidden, text);
		const ImGuiStyle& style = ImGui::GetStyle();
		const ImVec2 padding = style.FramePadding;
		const float textWidth = ImGui::CalcTextSize(text.c_str()).x;
		ImGui::SetCursorScreenPos(position);
		const bool clicked = ImGui::InvisibleButton("ViewLabel", size);
		const bool hovered = ImGui::IsItemHovered();
		request.LabelHovered = hovered || ImGui::IsItemActive();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		// Raised like a control while hovered, so it reads as the menu it opens.
		drawList->AddRectFilled(position, ImVec2(position.x + size.x, position.y + size.y), ImGui::GetColorU32(hovered ? colors.Control : colors.Overlay),
			style.FrameRounding);
		const ImVec4& textColor = active ? colors.Accent : (hovered ? colors.Text : colors.TextSecondary);
		drawList->AddText(ImVec2(position.x + padding.x, position.y + padding.y), ImGui::GetColorU32(textColor), text.c_str());
		drawList->AddText(ImVec2(position.x + padding.x + textWidth + style.ItemInnerSpacing.x, position.y + padding.y),
			ImGui::GetColorU32(hovered ? colors.Text : colors.TextSecondary), Icons::ChevronDown);
		UI::ItemProbe::Record(c_LabelProbes[slot >= 1 && slot <= c_LabelProbes.size() ? slot - 1 : 0], true, ImGui::GetColorU32(textColor), text);
		if (hovered)
		{
			ImGui::SetTooltip("%s", active ? "The active view, whose settings the toolbar's chips change. Click: perspective or orthographic, the axis views "
				"(the numpad keys), the rotation lock, this view's overlays, framing and the game camera"
				: "Click: perspective or orthographic, the axis views (the numpad keys), the rotation lock, this view's overlays, framing and the game camera");
		}
		if (clicked)
			ImGui::OpenPopup("ViewMenu");
		outBottom = position.y + size.y;
		if (ImGui::BeginPopup("ViewMenu"))
		{
			const std::string menu = fmt::format("Viewport.ViewMenu.{}", slot);
			if (ImGui::MenuItem("Perspective", KeymapInput::GetShortcutText(KeymapActions::c_ToggleProjection), !camera.IsOrthographic()))
				camera.SetProjection(CameraProjection::Perspective);
			UI::ItemProbe::Record(menu + ".Perspective");
			if (ImGui::MenuItem("Orthographic", KeymapInput::GetShortcutText(KeymapActions::c_ToggleProjection), camera.IsOrthographic()))
				camera.SetProjection(CameraProjection::Orthographic);
			UI::ItemProbe::Record(menu + ".Orthographic");
			ImGui::Separator();
			for (const AxisItem& item : c_AxisItems)
			{
				const char* name = GetSceneViewAxisName(item.Axis);
				if (ImGui::MenuItem(name, KeymapInput::GetShortcutText(item.Action), camera.GetAxis() == item.Axis))
					camera.SetAxisView(item.Axis, autoPerspective);
				UI::ItemProbe::Record(fmt::format("{}.{}", menu, name));
			}
			ImGui::Separator();
			if (ImGui::MenuItem("Lock rotation", nullptr, camera.IsRotationLocked()))
				camera.SetRotationLocked(!camera.IsRotationLocked());
			ImGui::SetItemTooltip("Orbit and fly drags pan the view instead; the numpad's turning keys turn the first view that is not locked");
			UI::ItemProbe::Record(menu + ".Lock");
			// This view's own overlays, so that a view other than the active one changes without a click into it first.
			ImGui::SeparatorText("This view shows");
			for (const auto& [label, value, probe] : { std::tuple<const char*, bool*, const char*> { "Grid", &settings.ShowGrid, ".Grid" },
				{ "Selection outline", &settings.ShowSelectionOutline, ".Outline" }, { "Gizmos", &settings.ShowSceneGizmos, ".Gizmos" },
				{ "Joints", &settings.ShowJoints, ".Joints" }, { "Stats", &settings.ShowStats, ".Stats" }, { "Rulers", &settings.ShowRulers, ".Rulers" } })
			{
				// The joints are scene gizmos: without Gizmos they show nowhere, which the item says rather than toggling nothing.
				const bool joints = value == &settings.ShowJoints;
				const bool enabled = !joints || settings.ShowSceneGizmos;
				if (ImGui::MenuItem(label, nullptr, *value, enabled))
					*value = !*value;
				if (!enabled)
					ImGui::SetItemTooltip("Shown with Gizmos: turn Gizmos on to see the joints");
				UI::ItemProbe::Record(menu + probe, enabled);
			}
			ImGui::Separator();
			if (ImGui::MenuItem("Frame Selection", KeymapInput::GetShortcutText(KeymapActions::c_FrameSelection), false, hasSelection))
				request.FrameSelection = true;
			UI::ItemProbe::Record(menu + ".FrameSelection", hasSelection);
			if (ImGui::MenuItem("Frame All", KeymapInput::GetShortcutText(KeymapActions::c_FrameAll)))
				request.FrameAll = true;
			UI::ItemProbe::Record(menu + ".FrameAll");
			if (ImGui::MenuItem("Game camera", KeymapInput::GetShortcutText(KeymapActions::c_GameCamera), settings.PilotGameCamera))
				settings.PilotGameCamera = !settings.PilotGameCamera;
			UI::ItemProbe::Record(menu + ".GameCamera");
			// The selection alone in this view (each view has its own), and everything again.
			if (ImGui::MenuItem("Local view", KeymapInput::GetShortcutText(KeymapActions::c_LocalView), localView, localView || hasSelection))
				request.ToggleLocalView = true;
			UI::ItemProbe::Record(menu + ".LocalView", localView || hasSelection);
			if (ImGui::MenuItem("Reveal hidden", KeymapInput::GetShortcutText(KeymapActions::c_Reveal), false, hidden > 0))
				request.RevealHidden = true;
			ImGui::SetItemTooltip("Show what is hidden for editing again, and select it");
			UI::ItemProbe::Record(menu + ".RevealHidden", hidden > 0);
			if (ImGui::MenuItem("Select through", KeymapInput::GetShortcutText(KeymapActions::c_SelectThrough), settings.SelectThrough))
				settings.SelectThrough = !settings.SelectThrough;
			ImGui::SetItemTooltip("A box drawn with a left drag also selects what lies hidden behind other things");
			UI::ItemProbe::Record(menu + ".SelectThrough");
			request.LabelHovered = true;
			ImGui::EndPopup();
		}
		ImGui::PopID();
		return request;
	}

}
