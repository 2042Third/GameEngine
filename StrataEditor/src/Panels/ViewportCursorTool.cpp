#include "Panels/ViewportCursorTool.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorPlacement.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/SceneCursor.h"
#include "Editor/SceneRaycast.h"
#include "Editor/ViewportToolSettings.h"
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

		// The camera did not move between two frames (beyond float noise).
		bool IsSameView(const glm::mat4& a, const glm::mat4& b)
		{
			for (int column = 0; column < 4; column++)
			{
				for (int row = 0; row < 4; row++)
				{
					if (std::abs(a[column][row] - b[column][row]) > 1.0e-5f)
						return false;
				}
			}
			return true;
		}

		nlohmann::json SelectionToJson(const EditorContext& context)
		{
			nlohmann::json entities = nlohmann::json::array();
			for (const UUID id : context.GetSelection())
				entities.push_back(UUIDToJson(id));
			return entities;
		}

	}

	glm::vec3 ViewportCursorTool::FindCursorPoint(Scene& scene, const Ray& ray, float fallbackDistance, const ProxyVisibilityFilter& visibility)
	{
		if (const std::optional<SceneRayHit> hit = SceneRaycast::Cast(scene, ray, std::numeric_limits<float>::max(), {}, SceneQueryFilter { visibility, {} }))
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
		// Never while the camera flies: Shift+S is how a person flies backward fast.
		const bool keysForView = !toolContext.KeysClaimed && !io.WantTextInput && !KeymapInput::IsDragging(KeymapActions::c_Fly)
			&& toolContext.TakesKeys;
		if (keysForView && KeymapInput::IsPressed(KeymapActions::c_CursorMenu, KeymapInput::Route::Direct, false, KeymapInput::Device::Keyboard))
		{
			m_OpenMenu = true;
			claimed.Keys = true;
		}

		// The right press starts the camera's fly: the camera as it was then tells whether the release ends a click or a flight
		// (the fly keys move the camera with the mouse held still).
		if (toolContext.Hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
			m_PressView = toolContext.GetViewMatrix();
		// A click: released where it was pressed, the camera where it was.
		if (toolContext.Hovered && !toolContext.MouseClaimed && KeymapInput::IsPressed(KeymapActions::c_PlaceCursor, KeymapInput::Route::Direct, false, KeymapInput::Device::Mouse))
		{
			const bool flew = !m_PressView || !IsSameView(*m_PressView, toolContext.GetViewMatrix());
			m_PressView.reset();
			if (!flew)
			{
				const ImVec2 pressed = io.MouseClickedPos[ImGuiMouseButton_Right];
				const Ray ray = toolContext.GetRay(glm::vec2(pressed.x, pressed.y));
				// Without a surface or ground: at the cursor's depth in this view, as Blender does.
				const SceneCursor& cursor = context.GetSceneCursor();
				const float depth = glm::dot(cursor.Position - toolContext.View.Camera.Position, ray.Direction);
				const float fallback = cursor.Visible && depth > 0.0f ? depth : c_FallbackDistance;
				const glm::vec3 point = FindCursorPoint(*context.GetActiveScene(), ray, fallback,
					context.GetViewport().GetVisibility().GetViewFilter(toolContext.Slot));
				RunEditorCommand(context, toolContext.Panel.Commands, "viewport.setCursor", { { "position", ToJson(point) } });
			}
			claimed.Mouse = true;
		}
		else if (!ImGui::IsMouseDown(ImGuiMouseButton_Right))
		{
			m_PressView.reset();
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
				const float thickness = font * c_Thickness;
				const ImVec2 center(m_Drawn->x, m_Drawn->y);
				ImDrawList* drawList = toolContext.DrawList;
				drawList->PushClipRect(ImVec2(image.Min.x, image.Min.y), ImVec2(image.Min.x + image.Size.x, image.Min.y + image.Size.y), true);
				// The crosshair: four strokes from just inside the ring to past it, leaving its center open.
				const float inner = radius * 0.4f;
				const float outer = font * c_CrossReach;
				const ImVec2 directions[] = { ImVec2(1.0f, 0.0f), ImVec2(-1.0f, 0.0f), ImVec2(0.0f, 1.0f), ImVec2(0.0f, -1.0f) };
				// A dark outline under the ring and the crosshair first, so they read on light surfaces and selection outlines.
				const ImU32 outline = UI::ToColorU32(colors.Chrome, 0.85f);
				drawList->AddCircle(center, radius, outline, 0, thickness * c_OutlineWidth);
				for (const ImVec2& direction : directions)
				{
					drawList->AddLine(ImVec2(center.x + direction.x * inner, center.y + direction.y * inner),
						ImVec2(center.x + direction.x * outer, center.y + direction.y * outer), outline, thickness * c_OutlineWidth * 0.75f);
				}
				for (int arc = 0; arc < c_RingArcs; arc++)
				{
					const float start = 2.0f * c_Pi * static_cast<float>(arc) / static_cast<float>(c_RingArcs);
					drawList->PathArcTo(center, radius, start, start + 2.0f * c_Pi / static_cast<float>(c_RingArcs));
					drawList->PathStroke(UI::ToColorU32(arc % 2 == 0 ? colors.AxisX : colors.Text), thickness);
				}
				const ImU32 cross = UI::ToColorU32(colors.Text);
				for (const ImVec2& direction : directions)
				{
					drawList->AddLine(ImVec2(center.x + direction.x * inner, center.y + direction.y * inner),
						ImVec2(center.x + direction.x * outer, center.y + direction.y * outer), cross, thickness * 0.75f);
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
			// The menu is about where the cursor is: a hidden one shows (at the origin until placed), as Blender always shows it.
			EditorContext& context = toolContext.GetEditor();
			if (!context.GetSceneCursor().Visible)
				RunEditorCommand(context, toolContext.Panel.Commands, "viewport.setCursor", { { "visible", true } });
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
		// Blender's Snap menu: the grid is the one moves snap to (the move step).
		if (ImGui::MenuItem("Cursor to Grid"))
			RunEditorCommand(context, commands, "viewport.setCursor", { { "at", "grid" } });
		UI::ItemProbe::Record("Viewport.CursorMenu.ToGrid");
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
		if (ImGui::MenuItem("Selection to Grid", nullptr, false, movable))
		{
			RunEditorCommand(context, commands, "entity.moveTo", { { "entities", SelectionToJson(context) },
				{ "grid", context.GetViewport().GetToolSettings().TranslateSnap } });
		}
		UI::ItemProbe::Record("Viewport.CursorMenu.SelectionToGrid", movable);
		// The other selected entities to the active one's origin.
		const Entity active = context.GetPrimarySelection();
		const bool toActive = movable && active && context.GetSelection().size() > 1;
		if (ImGui::MenuItem("Selection to Active", nullptr, false, toActive))
		{
			nlohmann::json others = nlohmann::json::array();
			for (const UUID id : context.GetSelection())
			{
				if (id != active.GetUUID())
					others.push_back(UUIDToJson(id));
			}
			RunEditorCommand(context, commands, "entity.moveTo", { { "entities", std::move(others) },
				{ "position", ToJson(glm::vec3(context.GetActiveScene()->GetWorldTransform(active)[3])) } });
		}
		UI::ItemProbe::Record("Viewport.CursorMenu.SelectionToActive", toActive);
		ImGui::EndPopup();
		ImGui::PopID();
	}

}
