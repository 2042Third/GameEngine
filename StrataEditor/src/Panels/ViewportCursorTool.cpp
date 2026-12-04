#include "Panels/ViewportCursorTool.h"

#include "Editor/EditorCamera.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorPlacement.h"
#include "Editor/SceneCursor.h"
#include "Editor/SceneRaycast.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"

#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <limits>

namespace Strata
{

	namespace
	{

		constexpr float c_Pi = 3.14159265358979323846f;
		// The ring is drawn in this many arcs, alternately in the X axis's color and the text's (Blender's red and white).
		constexpr int c_RingArcs = 8;
		// A ray this close to parallel to the ground (its direction's y) misses it.
		constexpr float c_GroundParallel = 1.0e-4f;

		constexpr const char* c_MenuId = "ViewportCursorMenu";

		nlohmann::json ToJson(const glm::vec3& value)
		{
			return nlohmann::json::array({ value.x, value.y, value.z });
		}

		nlohmann::json SelectionToJson(const EditorContext& context)
		{
			nlohmann::json entities = nlohmann::json::array();
			for (const UUID id : context.GetSelection())
				entities.push_back(UUIDToJson(id));
			return entities;
		}

	}

	glm::vec3 ViewportCursorTool::FindCursorPoint(Scene& scene, const Ray& ray, float fallbackDistance)
	{
		if (const std::optional<SceneRayHit> hit = SceneRaycast::Cast(scene, ray))
			return hit->Point;
		if (std::abs(ray.Direction.y) > c_GroundParallel)
		{
			const float distance = -ray.Origin.y / ray.Direction.y;
			// As far as a drop lands on the grid: past it the ground is too flat under the ray to aim at.
			if (distance > 0.0f && distance <= EditorPlacement::c_GridFallbackDistance)
				return ray.Origin + ray.Direction * distance;
		}
		return ray.Origin + ray.Direction * fallbackDistance;
	}

	ViewportToolInput ViewportCursorTool::HandleInput(const ViewportToolContext& toolContext)
	{
		EditorContext& context = toolContext.GetEditor();
		ViewportToolInput claimed;
		const ImGuiIO& io = ImGui::GetIO();
		const bool keysForView = !toolContext.KeysClaimed && !io.WantTextInput
			&& (toolContext.Hovered || ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows));
		if (keysForView && KeymapInput::IsPressed(KeymapActions::c_CursorMenu, KeymapInput::Route::Direct, false, KeymapInput::Device::Keyboard))
		{
			m_OpenMenu = true;
			claimed.Keys = true;
		}

		// A click (released where it was pressed): the right button's fly, which started on the press, never moved the camera.
		if (toolContext.Hovered && !toolContext.MouseClaimed && KeymapInput::IsPressed(KeymapActions::c_PlaceCursor, KeymapInput::Route::Direct, false, KeymapInput::Device::Mouse))
		{
			const ImVec2 pressed = io.MouseClickedPos[ImGuiMouseButton_Right];
			const Ray ray = toolContext.GetRay(glm::vec2(pressed.x, pressed.y));
			const float targetDistance = glm::length(context.GetViewport().GetCamera().GetTarget() - ray.Origin);
			const glm::vec3 point = FindCursorPoint(*context.GetActiveScene(), ray, targetDistance);
			RunEditorCommand(context, toolContext.Panel.Commands, "viewport.setCursor", { { "position", ToJson(point) } });
			claimed.Mouse = true;
		}
		return claimed;
	}

	bool ViewportCursorTool::Draw(const ViewportToolContext& toolContext)
	{
		EditorContext& context = toolContext.GetEditor();
		const SceneCursor& cursor = context.GetSceneCursor();
		m_Drawn.reset();
		if (cursor.Visible)
		{
			const glm::vec4 clip = toolContext.GetProjection() * toolContext.GetViewMatrix() * glm::vec4(cursor.Position, 1.0f);
			if (clip.w > 1.0e-6f)
			{
				const ViewportImageArea& image = toolContext.ImageRect;
				const glm::vec2 ndc = glm::vec2(clip) / clip.w;
				m_Drawn = image.Min + glm::vec2((ndc.x * 0.5f + 0.5f) * image.Size.x, (0.5f - ndc.y * 0.5f) * image.Size.y);

				const UI::ThemeColors& colors = UI::GetThemeColors();
				const float font = ImGui::GetFontSize();
				const float radius = font * c_RingRadius;
				const float thickness = font * 0.1f;
				const ImVec2 center(m_Drawn->x, m_Drawn->y);
				ImDrawList* drawList = toolContext.DrawList;
				drawList->PushClipRect(ImVec2(image.Min.x, image.Min.y), ImVec2(image.Min.x + image.Size.x, image.Min.y + image.Size.y), true);
				for (int arc = 0; arc < c_RingArcs; arc++)
				{
					const float start = 2.0f * c_Pi * static_cast<float>(arc) / static_cast<float>(c_RingArcs);
					drawList->PathArcTo(center, radius, start, start + 2.0f * c_Pi / static_cast<float>(c_RingArcs));
					drawList->PathStroke(UI::ToColorU32(arc % 2 == 0 ? colors.AxisX : colors.Text), thickness);
				}
				// The crosshair: four strokes from just inside the ring to past it, leaving its center open.
				const ImU32 cross = UI::ToColorU32(colors.Text, 0.9f);
				const float inner = radius * 0.4f;
				const float outer = font * c_CrossReach;
				const ImVec2 directions[] = { ImVec2(1.0f, 0.0f), ImVec2(-1.0f, 0.0f), ImVec2(0.0f, 1.0f), ImVec2(0.0f, -1.0f) };
				for (const ImVec2& direction : directions)
				{
					drawList->AddLine(ImVec2(center.x + direction.x * inner, center.y + direction.y * inner),
						ImVec2(center.x + direction.x * outer, center.y + direction.y * outer), cross, thickness * 0.6f);
				}
				drawList->PopClipRect();
			}
		}
		DrawMenu(toolContext);
		return false;
	}

	void ViewportCursorTool::DrawMenu(const ViewportToolContext& toolContext)
	{
		ImGui::PushID(static_cast<int>(toolContext.Slot));
		if (m_OpenMenu)
		{
			ImGui::OpenPopup(c_MenuId);
			m_OpenMenu = false;
		}
		if (!ImGui::BeginPopup(c_MenuId))
		{
			ImGui::PopID();
			return;
		}
		EditorContext& context = toolContext.GetEditor();
		const EditorCommandRegistry& commands = toolContext.Panel.Commands;
		const bool selection = !context.GetSelection().empty();
		const bool editable = context.CheckSceneEditable();
		ImGui::TextDisabled("3D Cursor");
		ImGui::Separator();
		if (ImGui::MenuItem("Cursor to Selected", nullptr, false, selection))
			RunEditorCommand(context, commands, "viewport.setCursor", { { "at", "selection" } });
		UI::ItemProbe::Record("Viewport.CursorMenu.ToSelected", selection);
		if (ImGui::MenuItem("Cursor to Active", nullptr, false, static_cast<bool>(context.GetPrimarySelection())))
			RunEditorCommand(context, commands, "viewport.setCursor", { { "at", "active" } });
		UI::ItemProbe::Record("Viewport.CursorMenu.ToActive", static_cast<bool>(context.GetPrimarySelection()));
		if (ImGui::MenuItem("Cursor to World Origin"))
			RunEditorCommand(context, commands, "viewport.setCursor", { { "at", "origin" } });
		UI::ItemProbe::Record("Viewport.CursorMenu.ToOrigin");
		ImGui::Separator();
		const SceneCursor& cursor = context.GetSceneCursor();
		const bool movable = selection && editable;
		if (ImGui::MenuItem("Selection to Cursor", nullptr, false, movable))
			RunEditorCommand(context, commands, "entity.moveTo", { { "entities", SelectionToJson(context) }, { "position", ToJson(cursor.Position) } });
		UI::ItemProbe::Record("Viewport.CursorMenu.SelectionToCursor", movable);
		if (ImGui::MenuItem("Selection to Cursor (Keep Offset)", nullptr, false, movable))
		{
			RunEditorCommand(context, commands, "entity.moveTo", { { "entities", SelectionToJson(context) }, { "position", ToJson(cursor.Position) },
				{ "keepOffsets", true } });
		}
		UI::ItemProbe::Record("Viewport.CursorMenu.SelectionToCursorKeepOffset", movable);
		ImGui::EndPopup();
		ImGui::PopID();
	}

}
