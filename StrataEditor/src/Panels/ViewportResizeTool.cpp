#include "Panels/ViewportResizeTool.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/SceneRaycast.h"
#include "Editor/ViewportToolSettings.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"

#include <Strata/Core/Log.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <string>
#include <system_error>

namespace Strata
{

	namespace
	{

		// How often a selection that cannot be measured (a mesh still loading) is measured again, in seconds.
		constexpr double c_RemeasureSeconds = 0.25;
		// Rays this close to parallel to the dragged face's axis (1 - cos² of their angle) leave the face where it was: the
		// point of the axis nearest the ray would run off to the horizon.
		constexpr float c_ParallelLimit = 1.0e-4f;
		// A face never moves farther than this in one drag, in meters (entity.resize's largest size).
		constexpr float c_MaxDistance = 1.0e6f;

		constexpr float c_Pi = 3.14159265358979323846f;

		bool IsTypedCharacter(ImWchar character)
		{
			return (character >= '0' && character <= '9') || character == '.' || character == ',' || character == '-' || character == '+';
		}

		// The point of a face's axis line nearest the ray, as a distance along the axis from the face's center; nullopt when
		// the ray runs along the axis or the nearest point is behind the camera.
		std::optional<float> GetAxisDistance(const Ray& ray, const glm::vec3& center, const glm::vec3& axis)
		{
			const glm::vec3 offset = center - ray.Origin;
			const float along = glm::dot(axis, ray.Direction);
			const float denominator = 1.0f - along * along;
			if (denominator < c_ParallelLimit)
				return std::nullopt;
			const float onAxis = glm::dot(axis, offset);
			const float onRay = glm::dot(ray.Direction, offset);
			const float distance = (along * onRay - onAxis) / denominator;
			const float rayDistance = (onRay - along * onAxis) / denominator;
			if (rayDistance <= 0.0f || !std::isfinite(distance))
				return std::nullopt;
			return std::clamp(distance, -c_MaxDistance, c_MaxDistance);
		}

	}

	ViewportToolInput ViewportResizeTool::HandleInput(const ViewportToolContext& toolContext)
	{
		EditorContext& context = toolContext.GetEditor();
		if (m_Drag)
		{
			// viewport.cancelOperation (Esc or a right press) puts the box back, as in Blender; both are the drag's.
			if (!toolContext.MouseClaimed && KeymapInput::IsPressed(KeymapActions::c_CancelOperation))
			{
				Cancel(context);
				return { true, true };
			}
			UpdateDrag(toolContext);
			return { true, true };
		}

		ViewportToolSettings& settings = context.GetViewport().GetToolSettings();
		// Another gizmo operation chosen (its key, the toolbar) ends the tool.
		if (m_Enabled && settings.Gizmo != GizmoOperation::None)
			m_Enabled = false;

		ViewportToolInput claimed;
		// The view's keys: while the mouse is over the view or it has the keyboard focus, never while typing.
		const bool keysForView = !toolContext.KeysClaimed && !ImGui::GetIO().WantTextInput
			&& (toolContext.Hovered || ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows));
		if (keysForView && KeymapInput::IsPressed(KeymapActions::c_ResizeTool, KeymapInput::Route::Direct, false, KeymapInput::Device::Keyboard))
		{
			SetEnabled(context, !m_Enabled);
			claimed.Keys = true;
		}

		// A press on a handle drags it; Alt and a press orbit the camera wherever they are.
		if (!m_Enabled || !toolContext.GizmoEnabled || !toolContext.Hovered || toolContext.MouseClaimed)
			return claimed;
		if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left) || KeymapInput::IsPressed(KeymapActions::c_Orbit))
			return claimed;
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		const int handle = FindHandle(glm::vec2(mouse.x, mouse.y));
		if (handle < 0)
			return claimed;
		Begin(toolContext, handle);
		claimed.Mouse = m_Drag.has_value();
		return claimed;
	}

	void ViewportResizeTool::SetEnabled(EditorContext& context, bool enabled)
	{
		ViewportToolSettings& settings = context.GetViewport().GetToolSettings();
		if (enabled && !m_Enabled)
		{
			// The gizmo's handles would sit among the faces' handles: it rests while the tool is on.
			m_PreviousGizmo = settings.Gizmo != GizmoOperation::None ? settings.Gizmo : m_PreviousGizmo;
			settings.Gizmo = GizmoOperation::None;
		}
		else if (!enabled && m_Enabled && settings.Gizmo == GizmoOperation::None)
		{
			settings.Gizmo = m_PreviousGizmo;
		}
		m_Enabled = enabled;
		m_LayoutValid = false;
	}

	const BoxResize::Layout* ViewportResizeTool::RefreshLayout(EditorContext& context)
	{
		const Scene& scene = *context.GetActiveScene();
		const double now = ImGui::GetTime();
		const bool changed = !m_LayoutValid || m_LayoutScene != &scene || m_LayoutSelectionVersion != context.GetSelectionVersion()
			|| m_LayoutTransformsVersion != scene.GetTransformsVersion() || m_LayoutUndoVersion != context.GetUndoStack().GetVersion();
		const bool retry = !m_Layout && !context.GetSelection().empty() && now - m_LayoutTime >= c_RemeasureSeconds;
		if (changed || retry)
		{
			m_LayoutValid = true;
			m_LayoutScene = &scene;
			m_LayoutSelectionVersion = context.GetSelectionVersion();
			m_LayoutTransformsVersion = scene.GetTransformsVersion();
			m_LayoutUndoVersion = context.GetUndoStack().GetVersion();
			m_LayoutTime = now;
			m_Problem.clear();
			m_Layout.reset();
			if (!context.GetSelection().empty())
				m_Layout = BoxResize::Layout::Measure(scene, context.GetSelection(), {}, &m_Problem);
		}
		return m_Layout ? &*m_Layout : nullptr;
	}

	void ViewportResizeTool::PlaceHandles(const ViewportToolContext& toolContext, const BoxResize::Layout& layout)
	{
		m_Handles.clear();
		const glm::mat4 viewProjection = toolContext.GetProjection() * toolContext.GetViewMatrix();
		const ViewportImageArea& image = toolContext.ImageRect;
		const float disabledCosine = std::cos(c_DisabledDegrees * c_Pi / 180.0f);
		for (int axis = 0; axis < 3; axis++)
		{
			for (const BoxResize::Side side : { BoxResize::Side::Min, BoxResize::Side::Max })
			{
				Handle handle;
				handle.Axis = axis;
				handle.Side = side;
				handle.Center = layout.GetFaceCenter(0, axis, side);
				handle.Outward = layout.GetAxis(0, axis) * (side == BoxResize::Side::Max ? 1.0f : -1.0f);
				const glm::vec4 clip = viewProjection * glm::vec4(handle.Center, 1.0f);
				handle.Visible = clip.w > 1.0e-6f && std::isfinite(clip.x) && std::isfinite(clip.y);
				if (handle.Visible)
				{
					const glm::vec2 ndc = glm::vec2(clip) / clip.w;
					handle.Screen = image.Min + glm::vec2((ndc.x * 0.5f + 0.5f) * image.Size.x, (0.5f - ndc.y * 0.5f) * image.Size.y);
					const float facing = glm::dot(handle.Outward, toolContext.GetRay(handle.Screen).Direction);
					handle.Front = facing < 0.0f;
					handle.Enabled = std::abs(facing) < disabledCosine;
				}
				m_Handles.push_back(handle);
			}
		}
	}

	int ViewportResizeTool::FindHandle(const glm::vec2& mouse) const
	{
		// The nearest handle the mouse reaches, a face toward the camera before one turned away that is drawn behind it.
		const float font = ImGui::GetFontSize();
		int best = -1;
		float bestScore = std::numeric_limits<float>::max();
		for (size_t index = 0; index < m_Handles.size(); index++)
		{
			const Handle& handle = m_Handles[index];
			if (!handle.Visible || !handle.Enabled)
				continue;
			const float radius = font * (handle.Front ? c_FrontRadius : c_BackRadius);
			const float distance = glm::length(mouse - handle.Screen);
			if (distance > radius * c_PickReach)
				continue;
			const float score = distance + (handle.Front ? 0.0f : font);
			if (score < bestScore)
			{
				bestScore = score;
				best = static_cast<int>(index);
			}
		}
		return best;
	}

	void ViewportResizeTool::Begin(const ViewportToolContext& toolContext, int index)
	{
		EditorContext& context = toolContext.GetEditor();
		const Handle handle = m_Handles[static_cast<size_t>(index)];
		std::string error;
		m_Drag = BoxResizeDrag::Begin(context, context.GetSelection(), handle.Axis, handle.Side, {}, &error);
		if (!m_Drag)
		{
			ST_WARN("Resize: {}", error);
			return;
		}
		m_DragHandle = handle;
		m_Hovered = index;
		m_DragSelectionVersion = context.GetSelectionVersion();
		m_Typed.clear();
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		m_GrabDistance = GetAxisDistance(toolContext.GetRay(glm::vec2(mouse.x, mouse.y)), handle.Center, handle.Outward).value_or(0.0f);
		m_LastDistance = 0.0f;
		// The surface snap looks past what is being resized (and the children it keeps in place).
		m_Ignored = m_Drag->GetLayout().GetEntities();
		for (const UUID child : m_Drag->GetLayout().GetKeptChildren())
			m_Ignored.push_back(child);
	}

	std::optional<float> ViewportResizeTool::GetTypedSize() const
	{
		if (m_Typed.empty())
			return std::nullopt;
		// A sign makes it a change of the size; a plain number is the size. Commas are decimal points.
		std::string text = m_Typed;
		std::replace(text.begin(), text.end(), ',', '.');
		const bool relative = text[0] == '+' || text[0] == '-';
		const char* first = text.data() + (text[0] == '+' ? 1 : 0);
		float value = 0.0f;
		const std::from_chars_result parsed = std::from_chars(first, text.data() + text.size(), value);
		if (parsed.ec != std::errc() || parsed.ptr != text.data() + text.size() || !std::isfinite(value))
			return m_Drag->GetStartSize();
		return relative ? m_Drag->GetStartSize() + value : value;
	}

	std::optional<float> ViewportResizeTool::GetMouseSize(const ViewportToolContext& toolContext)
	{
		EditorContext& context = toolContext.GetEditor();
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		const Ray ray = toolContext.GetRay(glm::vec2(mouse.x, mouse.y));
		if (const std::optional<float> distance = GetAxisDistance(ray, m_DragHandle.Center, m_DragHandle.Outward))
			m_LastDistance = *distance - m_GrabDistance;

		BoxResize::Snap snap;
		const ViewportToolSettings& settings = context.GetViewport().GetToolSettings();
		if (KeymapInput::IsDown(KeymapActions::c_SnapSurface))
		{
			Scene& scene = *context.GetActiveScene();
			std::vector<Entity> ignored;
			ignored.reserve(m_Ignored.size());
			for (const UUID id : m_Ignored)
			{
				if (Entity entity = scene.GetEntityByUUID(id))
					ignored.push_back(entity);
			}
			if (const std::optional<SceneRayHit> hit = SceneRaycast::Cast(scene, ray, std::numeric_limits<float>::max(), ignored))
				snap.SurfacePoint = hit->Point;
		}
		if (!snap.SurfacePoint && settings.Snap != KeymapInput::IsDown(KeymapActions::c_SnapInvert) && settings.TranslateSnap > 0.0f)
			snap.GridStep = settings.TranslateSnap;
		return m_Drag->GetLayout().GetDraggedSize(m_DragHandle.Axis, m_DragHandle.Side, m_LastDistance, snap);
	}

	void ViewportResizeTool::UpdateDrag(const ViewportToolContext& toolContext)
	{
		EditorContext& context = toolContext.GetEditor();
		// The selection changed under the drag (automation, an undo): it ends as it is.
		if (context.GetSelectionVersion() != m_DragSelectionVersion)
		{
			End(context);
			return;
		}

		ImGuiIO& io = ImGui::GetIO();
		for (const ImWchar character : io.InputQueueCharacters)
		{
			if (IsTypedCharacter(character) && m_Typed.size() < c_MaxTypedLength)
				m_Typed.push_back(static_cast<char>(character));
		}
		if (!m_Typed.empty() && KeymapInput::IsPressed(KeymapActions::c_TransformErase, KeymapInput::Route::Direct, true, KeymapInput::Device::Keyboard))
			m_Typed.pop_back();

		const std::optional<float> size = m_Typed.empty() ? GetMouseSize(toolContext) : GetTypedSize();
		std::string error;
		if (size && !m_Drag->Update(context, *size, &error))
		{
			ST_WARN("Resize: {}", error);
			End(context);
			return;
		}
		// Enter applies what was typed; releasing the button applies the drag (or what was typed).
		const bool confirmed = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
		if (confirmed || !ImGui::IsMouseDown(ImGuiMouseButton_Left))
			End(context);
	}

	void ViewportResizeTool::End(EditorContext& context)
	{
		if (!m_Drag)
			return;
		m_Drag->End(context);
		m_Drag.reset();
		m_Typed.clear();
		m_Ignored.clear();
		m_Hovered = -1;
	}

	void ViewportResizeTool::Cancel(EditorContext& context)
	{
		if (!m_Drag)
			return;
		std::string error;
		if (!m_Drag->Cancel(context, &error))
			ST_WARN("Resize: the drag could not be cancelled: {}", error);
		m_Drag.reset();
		m_Typed.clear();
		m_Ignored.clear();
		m_Hovered = -1;
	}

	std::string ViewportResizeTool::GetReadout() const
	{
		if (!m_Drag)
			return {};
		const float size = m_Drag->GetSize();
		// A change smaller than the read-out shows is none (never "-0.00").
		float change = size - m_Drag->GetStartSize();
		if (std::abs(change) < 0.005f)
			change = 0.0f;
		const std::string readout = fmt::format("{:.2f} m ({:+.2f})", size, change);
		return m_Typed.empty() ? readout : fmt::format("[{}] {}", m_Typed, readout);
	}

	bool ViewportResizeTool::Draw(const ViewportToolContext& toolContext)
	{
		EditorContext& context = toolContext.GetEditor();
		// Nothing to resize in a scene that is being replaced (it is read-only).
		const bool readOnly = context.IsSceneLoading() && !context.IsPlaying();
		if (!m_Enabled || readOnly)
		{
			End(context);
			m_Handles.clear();
			m_Hovered = -1;
			return false;
		}

		const BoxResize::Layout* layout = RefreshLayout(context);
		if (!layout)
		{
			m_Handles.clear();
			m_Hovered = -1;
		}
		else
		{
			PlaceHandles(toolContext, *layout);
			if (!m_Drag)
			{
				const ImVec2 mouse = ImGui::GetIO().MousePos;
				m_Hovered = toolContext.GizmoEnabled && toolContext.Hovered ? FindHandle(glm::vec2(mouse.x, mouse.y)) : -1;
			}
		}

		ImDrawList* drawList = toolContext.DrawList;
		const ViewportImageArea& image = toolContext.ImageRect;
		drawList->PushClipRect(ImVec2(image.Min.x, image.Min.y), ImVec2(image.Min.x + image.Size.x, image.Min.y + image.Size.y), true);
		if (layout)
			DrawBox(toolContext, *layout);

		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float font = ImGui::GetFontSize();
		const ImVec4 axisColors[3] = { colors.AxisX, colors.AxisY, colors.AxisZ };
		// Faces turned away first, so that those toward the camera are drawn over them.
		for (const bool front : { false, true })
		{
			for (size_t index = 0; index < m_Handles.size(); index++)
			{
				const Handle& handle = m_Handles[index];
				if (!handle.Visible || handle.Front != front)
					continue;
				const bool hot = static_cast<int>(index) == m_Hovered;
				float radius = font * (front ? c_FrontRadius : c_BackRadius);
				if (hot)
					radius *= 1.25f;
				const float alpha = !handle.Enabled ? 0.3f : (front ? 1.0f : 0.6f);
				const ImVec4& fill = hot ? colors.AccentHover : axisColors[handle.Axis];
				const ImVec2 center(handle.Screen.x, handle.Screen.y);
				drawList->AddCircleFilled(center, radius, UI::ToColorU32(fill, alpha));
				drawList->AddCircle(center, radius, UI::ToColorU32(colors.Chrome, alpha), 0, font * 0.08f);
			}
		}

		if (m_Drag)
		{
			DrawReadout(toolContext);
		}
		else if (!m_Problem.empty() && toolContext.Hovered)
		{
			// Why the selection shows no handles, at the image's bottom left.
			const ImVec2 padding = ImGui::GetStyle().WindowPadding;
			const ImVec2 position(image.Min.x + padding.x, image.Min.y + image.Size.y - padding.y - font);
			const ImVec2 textSize = ImGui::CalcTextSize(m_Problem.c_str());
			drawList->AddRectFilled(ImVec2(position.x - padding.x * 0.5f, position.y - padding.y * 0.25f),
				ImVec2(position.x + textSize.x + padding.x * 0.5f, position.y + textSize.y + padding.y * 0.25f), UI::ToColorU32(colors.Overlay),
				ImGui::GetStyle().FrameRounding);
			drawList->AddText(position, UI::ToColorU32(colors.TextSecondary), m_Problem.c_str());
		}
		drawList->PopClipRect();
		return m_Drag.has_value() || m_Hovered >= 0;
	}

	void ViewportResizeTool::DrawBox(const ViewportToolContext& toolContext, const BoxResize::Layout& layout) const
	{
		// The box's twelve edges in the accent: what the handles resize.
		const glm::mat4 viewProjection = toolContext.GetProjection() * toolContext.GetViewMatrix();
		const ViewportImageArea& image = toolContext.ImageRect;
		const std::array<glm::vec3, 8> corners = layout.GetCorners(0);
		std::array<std::optional<ImVec2>, 8> screen;
		for (size_t corner = 0; corner < corners.size(); corner++)
		{
			const glm::vec4 clip = viewProjection * glm::vec4(corners[corner], 1.0f);
			if (clip.w <= 1.0e-6f)
				continue;
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			screen[corner] = ImVec2(image.Min.x + (ndc.x * 0.5f + 0.5f) * image.Size.x, image.Min.y + (0.5f - ndc.y * 0.5f) * image.Size.y);
		}
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImU32 color = UI::ToColorU32(colors.Accent, 0.8f);
		const float thickness = ImGui::GetFontSize() * 0.07f;
		for (size_t corner = 0; corner < corners.size(); corner++)
		{
			for (const size_t bit : { size_t(1), size_t(2), size_t(4) })
			{
				const size_t other = corner | bit;
				if (other == corner || !screen[corner] || !screen[other])
					continue;
				toolContext.DrawList->AddLine(*screen[corner], *screen[other], color, thickness);
			}
		}
	}

	void ViewportResizeTool::DrawReadout(const ViewportToolContext& toolContext) const
	{
		const std::string readout = GetReadout();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		const float font = ImGui::GetFontSize();
		const ImVec2 padding(font * 0.4f, font * 0.2f);
		const ImVec2 position(mouse.x + font, mouse.y + font);
		const ImVec2 textSize = ImGui::CalcTextSize(readout.c_str());
		toolContext.DrawList->AddRectFilled(ImVec2(position.x - padding.x, position.y - padding.y),
			ImVec2(position.x + textSize.x + padding.x, position.y + textSize.y + padding.y), UI::ToColorU32(colors.Overlay), ImGui::GetStyle().FrameRounding);
		toolContext.DrawList->AddText(position, UI::ToColorU32(colors.Text), readout.c_str());
	}

}
