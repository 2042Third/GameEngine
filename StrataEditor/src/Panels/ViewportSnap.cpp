#include "Panels/ViewportSnap.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/SceneCursor.h"
#include "Panels/ViewportTool.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"

#include <imgui.h>

#include <algorithm>

namespace Strata
{

	namespace
	{

		std::optional<glm::vec2> ToScreen(const ViewportToolContext& context, const glm::vec3& world)
		{
			const glm::vec4 clip = context.GetProjection() * context.GetViewMatrix() * glm::vec4(world, 1.0f);
			if (!(clip.w > 1e-6f))
				return std::nullopt;
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return context.ImageRect.Min + glm::vec2((ndc.x * 0.5f + 0.5f) * context.ImageRect.Size.x, (0.5f - ndc.y * 0.5f) * context.ImageRect.Size.y);
		}

	}

	namespace ViewportSnap
	{

		std::optional<SnapRequest> MakeRequest(const ViewportToolContext& context, const ViewportToolSettings& settings)
		{
			if (!ImGui::IsMousePosValid())
				return std::nullopt;
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			return MakeRequest(context.GetEditor(), settings, context.Slot, { &context.View.Camera, context.ImageRect.Size },
				glm::vec2(mouse.x, mouse.y) - context.ImageRect.Min, ImGui::GetFontSize());
		}

		std::optional<SnapRequest> MakeRequest(const EditorContext& editor, const ViewportToolSettings& settings, uint32_t slot, const SceneQueryView& view,
			const glm::vec2& point, float fontSize)
		{
			if (!settings.SnapTo.HasElements())
				return std::nullopt;
			SnapRequest request;
			request.View = view;
			request.Point = point;
			// Within about a text height of the mouse at every UI scale, as Blender's.
			request.RadiusPixels = fontSize * TransformSnap::c_RadiusInFontSizes;
			request.Targets = settings.SnapTo;
			// Not onto what the view leaves out; a locked surface still catches a move, as it catches a Resize face.
			request.Visibility = editor.GetViewport().GetVisibility().GetViewFilter(slot);
			const SceneCursor& cursor = editor.GetSceneCursor();
			if (cursor.Visible)
				request.Cursor = cursor.Position;
			if (editor.GetViewport().GetView(slot).GetSettings().SelectThrough)
				request.Occlusion = SceneFeatureOcclusion::Through;
			return request;
		}

		void DrawMarker(const ViewportToolContext& context, const SnapHit& hit, const std::optional<glm::vec3>& source)
		{
			if (!context.DrawList)
				return;
			const std::optional<glm::vec2> target = ToScreen(context, hit.Point);
			if (!target)
				return;
			const UI::ThemeColors& colors = UI::GetThemeColors();
			const float fontSize = ImGui::GetFontSize();
			const float thickness = std::max(1.0f, fontSize * c_MarkerThicknessInFontSizes);
			const float radius = fontSize * c_MarkerRadiusInFontSizes;
			const ImU32 accent = ImGui::GetColorU32(colors.Accent);
			ImDrawList* drawList = context.DrawList;
			const ImVec2 min(context.ImageRect.Min.x, context.ImageRect.Min.y);
			drawList->PushClipRect(min, ImVec2(min.x + context.ImageRect.Size.x, min.y + context.ImageRect.Size.y), true);
			if (source)
			{
				if (const std::optional<glm::vec2> from = ToScreen(context, *source))
				{
					drawList->AddLine(ImVec2(from->x, from->y), ImVec2(target->x, target->y), ImGui::GetColorU32(colors.TextSecondary), std::max(1.0f, thickness * 0.5f));
					UI::ItemProbe::RecordRect("Viewport.SnapMarker.Source", ImVec2(from->x, from->y), ImVec2(from->x, from->y));
				}
			}
			if (hit.Target == SnapTarget::Edge || hit.Target == SnapTarget::EdgeCenter)
			{
				const std::optional<glm::vec2> start = ToScreen(context, hit.EdgeStart);
				const std::optional<glm::vec2> end = ToScreen(context, hit.EdgeEnd);
				if (start && end)
				{
					drawList->AddLine(ImVec2(start->x, start->y), ImVec2(end->x, end->y), accent, thickness);
					UI::ItemProbe::RecordRect("Viewport.SnapMarker.Edge", ImVec2(start->x, start->y), ImVec2(end->x, end->y));
				}
			}
			else if (hit.Target == SnapTarget::Surface)
			{
				// A stem along the normal, as long as the ring is wide on the screen at the target.
				const glm::vec4 clip = context.GetProjection() * context.GetViewMatrix() * glm::vec4(hit.Point, 1.0f);
				const float worldPerPixel = context.IsOrthographic() || context.ImageRect.Size.y <= 0.0f ? 0.0f : clip.w / context.ImageRect.Size.y;
				if (worldPerPixel > 0.0f)
				{
					if (const std::optional<glm::vec2> tip = ToScreen(context, hit.Point + hit.Normal * worldPerPixel * radius * 4.0f))
						drawList->AddLine(ImVec2(target->x, target->y), ImVec2(tip->x, tip->y), accent, thickness);
				}
			}
			// The ring over a darker outline, so it reads on bright and dark surfaces alike.
			drawList->AddCircle(ImVec2(target->x, target->y), radius, ImGui::GetColorU32(colors.Chrome), 0, thickness * 2.0f);
			drawList->AddCircle(ImVec2(target->x, target->y), radius, accent, 0, thickness);
			drawList->PopClipRect();
			UI::ItemProbe::RecordRect("Viewport.SnapMarker", ImVec2(target->x - radius, target->y - radius), ImVec2(target->x + radius, target->y + radius), true,
				0, GetSnapTargetReadout(hit.Target));
		}

	}

}
