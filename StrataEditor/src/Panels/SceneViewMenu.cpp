#include "Panels/SceneViewMenu.h"

#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorViewport.h"
#include "Editor/SceneViewActions.h"
#include "Panels/ViewportToolbar.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"

#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <array>
#include <string>
#include <vector>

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

	}

	bool SceneViewMenu::HandleKeys(EditorCamera& camera, bool autoPerspective)
	{
		bool changed = false;
		for (const AxisItem& item : c_AxisItems)
		{
			if (KeymapInput::IsPressed(item.Action))
			{
				camera.SetAxisView(item.Axis, autoPerspective);
				changed = true;
			}
		}
		if (KeymapInput::IsPressed(KeymapActions::c_ToggleProjection))
		{
			camera.ToggleProjection();
			changed = true;
		}
		for (const StepItem& item : c_StepItems)
		{
			if (KeymapInput::IsPressed(item.Action, KeymapInput::Route::Direct, true))
			{
				camera.OrbitStep(item.Yaw, item.Pitch);
				changed = true;
			}
		}
		if (KeymapInput::IsPressed(KeymapActions::c_ViewOpposite))
		{
			camera.ShowOppositeSide();
			changed = true;
		}
		return changed;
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

	SceneViewRequest SceneViewMenu::DrawLabel(uint32_t slot, const ImVec2& position, EditorCamera& camera, ViewportSettings& settings, bool sceneCamera,
		bool autoPerspective, bool hasSelection, float& outBottom)
	{
		SceneViewRequest request;
		ImGui::PushID(static_cast<int>(slot));
		// A text box as the other overlays are (the image's colors never hide it), with a button under it that opens the menu:
		// a click on it is the label's, never a pick of what is behind it (ImGui counts the button as the hovered item).
		const std::vector<std::string> lines = { camera.IsRotationLocked() && !sceneCamera
			? fmt::format("{} {}", Icons::Lock, GetLabel(camera, sceneCamera)) : std::string(GetLabel(camera, sceneCamera)) };
		const ImVec2 padding = ImGui::GetStyle().FramePadding;
		const ImVec2 size(ImGui::CalcTextSize(lines[0].c_str()).x + padding.x * 2.0f, ImGui::GetTextLineHeightWithSpacing() + padding.y * 2.0f);
		ImGui::SetCursorScreenPos(position);
		const bool clicked = ImGui::InvisibleButton("ViewLabel", size);
		const bool hovered = ImGui::IsItemHovered();
		request.LabelHovered = hovered || ImGui::IsItemActive();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ViewportToolbar::DrawTextBox(ImGui::GetWindowDrawList(), position, lines, hovered ? colors.Text : colors.TextSecondary);
		UI::ItemProbe::Record(fmt::format("Viewport.Label.{}", slot), true, 0, lines[0]);
		if (hovered)
			ImGui::SetTooltip("The view: perspective or orthographic, the axis views (the numpad keys), the rotation lock, framing and the game camera");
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
			ImGui::SetItemTooltip("Orbit and fly drags pan the view instead");
			UI::ItemProbe::Record(menu + ".Lock");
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
			request.LabelHovered = true;
			ImGui::EndPopup();
		}
		ImGui::PopID();
		return request;
	}

}
