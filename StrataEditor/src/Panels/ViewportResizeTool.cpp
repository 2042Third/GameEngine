#include "Panels/ViewportResizeTool.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/SceneRaycast.h"
#include "Editor/ViewportToolSettings.h"
#include "Panels/ViewportSnap.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Core/Log.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <locale>
#include <sstream>
#include <string>

namespace Strata
{

	namespace
	{

		// How often a selection that cannot be measured (a mesh still loading) is measured again, in seconds.
		constexpr double c_RemeasureSeconds = 0.25;
		// While the game plays, a selection moved by physics or scripts changes its transforms every frame: it is measured again
		// at most this often (seconds), not every frame.
		constexpr double c_PlayRemeasureSeconds = 0.1;
		// A handle is pushed out from its face at most this share of the face's distance from the camera.
		constexpr float c_MaxHandleOffsetShare = 0.25f;
		// Rays this close to parallel to the dragged face's axis (1 - cos² of their angle) leave the face where it was: the
		// point of the axis nearest the ray would run off to the horizon.
		constexpr float c_ParallelLimit = 1.0e-4f;
		// A face never moves farther than this in one drag, in meters (entity.resize's largest size).
		constexpr float c_MaxDistance = BoxResize::c_MaxSize;

		constexpr float c_Pi = 3.14159265358979323846f;

		std::optional<glm::vec2> ToScreen(const glm::mat4& viewProjection, const ViewportImageArea& image, const glm::vec3& point)
		{
			const glm::vec4 clip = viewProjection * glm::vec4(point, 1.0f);
			if (!(clip.w > 1.0e-6f) || !std::isfinite(clip.x) || !std::isfinite(clip.y))
				return std::nullopt;
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return image.Min + glm::vec2((ndc.x * 0.5f + 0.5f) * image.Size.x, (0.5f - ndc.y * 0.5f) * image.Size.y);
		}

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
		const ViewportToolSettings& settings = context.GetViewport().GetToolSettings();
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

		// Another operation chosen (its key, the toolbar, a command) ends the tool.
		SetEnabled(settings.Gizmo == GizmoOperation::Resize);

		ViewportToolInput claimed;
		// The view's keys: while it takes them (the view under the mouse, else the active one with the keyboard focus), never
		// while typing, and never while the camera flies (Shift and the fly keys move it: T or Q mean nothing to the tool then).
		const bool keysForView = !toolContext.KeysClaimed && !ImGui::GetIO().WantTextInput && !KeymapInput::IsDragging(KeymapActions::c_Fly)
			&& toolContext.TakesKeys;
		if (keysForView && KeymapInput::IsPressed(KeymapActions::c_ResizeTool, KeymapInput::Route::Direct, false, KeymapInput::Device::Keyboard))
		{
			Toggle(context);
			SetEnabled(settings.Gizmo == GizmoOperation::Resize);
			claimed.Keys = true;
		}

		// A press on a handle takes it, as a press on the gizmo's handles does: a handle is a widget under the mouse, read as
		// ImGui reads its buttons' presses, not a chord. Alt and a press orbit the camera wherever they are.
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

	void ViewportResizeTool::Toggle(EditorContext& context)
	{
		// The tool setting, shared by every view, as Q, W, E and R set it.
		ViewportToolSettings& settings = context.GetViewport().GetToolSettings();
		if (settings.Gizmo == GizmoOperation::Resize)
		{
			settings.Gizmo = settings.ResizeReturn;
		}
		else
		{
			settings.ResizeReturn = settings.Gizmo;
			settings.Gizmo = GizmoOperation::Resize;
		}
	}

	void ViewportResizeTool::SetEnabled(bool enabled)
	{
		if (enabled != m_Enabled)
			m_LayoutValid = false;
		m_Enabled = enabled;
	}

	void ViewportResizeTool::Reset(EditorContext& context)
	{
		End(context);
	}

	const BoxResize::Layout* ViewportResizeTool::RefreshLayout(EditorContext& context)
	{
		const Scene& scene = *context.GetActiveScene();
		const double now = ImGui::GetTime();
		// A re-imported mesh changes the bounds a box is measured by.
		const AssetManagerBase* assets = scene.GetAssetManager();
		const uint64_t contentVersion = assets ? assets->GetContentVersion() : 0;
		const bool changed = !m_LayoutValid || m_LayoutScene != &scene || m_LayoutSelectionVersion != context.GetSelectionVersion()
			|| m_LayoutUndoVersion != context.GetUndoStack().GetVersion() || m_LayoutContentVersion != contentVersion;
		const bool moved = m_LayoutTransformsVersion != scene.GetTransformsVersion()
			&& (!context.IsPlaying() || now - m_LayoutTime >= c_PlayRemeasureSeconds);
		const bool retry = m_LayoutPending && now - m_LayoutTime >= c_RemeasureSeconds;
		if (changed || moved || retry)
		{
			m_LayoutValid = true;
			m_LayoutScene = &scene;
			m_LayoutSelectionVersion = context.GetSelectionVersion();
			m_LayoutTransformsVersion = scene.GetTransformsVersion();
			m_LayoutUndoVersion = context.GetUndoStack().GetVersion();
			m_LayoutContentVersion = contentVersion;
			m_LayoutTime = now;
			m_LayoutPending = false;
			m_Problem.clear();
			m_Layout.reset();
			if (context.GetSelection().empty())
			{
				m_Problem = "Select a mesh or a collider to resize it";
			}
			else
			{
				m_MeasureCount++;
				m_Layout = BoxResize::Layout::Measure(scene, context.GetSelection(), {}, &m_Problem, &m_LayoutPending);
			}
		}
		return m_Layout ? &*m_Layout : nullptr;
	}

	void ViewportResizeTool::PlaceHandles(const ViewportToolContext& toolContext, const BoxResize::Layout& layout,
		const std::optional<BoxResize::BoxChange>& change)
	{
		m_Handles.clear();
		const glm::mat4 viewProjection = toolContext.GetProjection() * toolContext.GetViewMatrix();
		const ViewportImageArea& image = toolContext.ImageRect;
		const glm::vec3 eye = toolContext.View.Camera.Position;
		const float font = ImGui::GetFontSize();
		const float disabledCosine = std::cos(c_DisabledDegrees * c_Pi / 180.0f);
		for (int axis = 0; axis < 3; axis++)
		{
			// A flat box (a plane, a planar reflection) has nothing to resize across it.
			if (!(layout.GetSize(0, axis) > 0.0f))
				continue;
			for (const BoxResize::Side side : { BoxResize::Side::Min, BoxResize::Side::Max })
			{
				Handle handle;
				handle.Axis = axis;
				handle.Side = side;
				handle.Center = layout.GetFaceCenter(0, axis, side, change);
				handle.Outward = layout.GetAxis(0, axis) * (side == BoxResize::Side::Max ? 1.0f : -1.0f);
				handle.Point = handle.Center;
				const std::optional<glm::vec2> center = ToScreen(viewProjection, image, handle.Center);
				handle.Visible = center.has_value();
				if (handle.Visible)
				{
					handle.Screen = *center;
					const float facing = glm::dot(handle.Outward, toolContext.GetRay(handle.Screen).Direction);
					handle.Front = facing < c_SideOnCosine;
					handle.Enabled = std::abs(facing) < disabledCosine;
					// Out along the face's axis as it is drawn, by a fixed distance on the screen: the point of the axis under the
					// screen point that far from the face's center (never farther out than a share of its distance from the camera).
					const float distance = glm::length(handle.Center - eye);
					const std::optional<glm::vec2> ahead = ToScreen(viewProjection, image, handle.Center + handle.Outward * (std::max(distance, 1.0f) * 1.0e-3f));
					const glm::vec2 direction = ahead ? *ahead - handle.Screen : glm::vec2(0.0f);
					if (glm::length(direction) > 1.0e-6f)
					{
						const glm::vec2 wanted = handle.Screen + glm::normalize(direction) * (font * c_HandleOffset);
						const std::optional<float> along = GetAxisDistance(toolContext.GetRay(wanted), handle.Center, handle.Outward);
						if (along && *along > 0.0f)
						{
							const glm::vec3 point = handle.Center + handle.Outward * std::min(*along, distance * c_MaxHandleOffsetShare);
							if (const std::optional<glm::vec2> screen = ToScreen(viewProjection, image, point))
							{
								handle.Point = point;
								handle.Screen = *screen;
							}
						}
					}
				}
				m_Handles.push_back(handle);
			}
		}

		// A handle of a face turned away that lies under one of a face toward the camera is left out: the mouse would take the
		// one on top anyway, and two dots on one another read as one.
		for (Handle& back : m_Handles)
		{
			if (!back.Visible || back.Front)
				continue;
			for (const Handle& front : m_Handles)
			{
				if (front.Visible && front.Front && glm::length(front.Screen - back.Screen) < font * c_FrontRadius * c_PickReach)
					back.Covered = true;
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
			if (!handle.Visible || !handle.Enabled || handle.Covered)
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
		m_Moved = false;
		m_Modal = false;
		m_Snapped.reset();
		m_SnapHit.reset();
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		// Where the mouse took the face's axis (the handle sits outside the face): the face moves as far as that point does.
		m_GrabDistance = GetAxisDistance(toolContext.GetRay(glm::vec2(mouse.x, mouse.y)), handle.Center, handle.Outward)
			.value_or(glm::dot(handle.Point - handle.Center, handle.Outward));
		m_LastDistance = 0.0f;
		// The surface snap looks past what is being resized (GetEntities lists the children kept in place too).
		Scene& scene = *context.GetActiveScene();
		m_Ignored.clear();
		for (const UUID id : m_Drag->GetLayout().GetEntities())
		{
			if (Entity entity = scene.GetEntityByUUID(id))
				m_Ignored.push_back(entity);
		}
	}

	std::optional<float> ViewportResizeTool::GetTypedSize() const
	{
		if (m_Typed.empty())
			return std::nullopt;
		// A sign makes it a change of the size; a plain number is the size. Commas are decimal points.
		std::string text = m_Typed;
		std::replace(text.begin(), text.end(), ',', '.');
		const bool relative = text[0] == '+' || text[0] == '-';
		if (text[0] == '+')
			text.erase(0, 1);
		// Apple Clang 15's libc++ has no std::from_chars for floating point; a stream with the classic locale reads the number
		// whatever the C locale. The whole text must be the number; until it is (a lone sign), the size stays as it started.
		std::istringstream stream(text);
		stream.imbue(std::locale::classic());
		float value = 0.0f;
		stream >> value;
		if (text.empty() || stream.fail() || stream.peek() != std::istringstream::traits_type::eof() || !std::isfinite(value))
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
			// Not on what the view leaves out (hidden, outside its local view); a locked surface still catches the face.
			const SceneQueryFilter filter { context.GetViewport().GetVisibility().GetViewFilter(toolContext.Slot), {} };
			if (const std::optional<SceneRayHit> hit = SceneRaycast::Cast(*context.GetActiveScene(), ray, std::numeric_limits<float>::max(), m_Ignored,
				filter))
				snap.SurfacePoint = hit->Point;
		}
		const bool snapping = settings.Snap != KeymapInput::IsDown(KeymapActions::c_SnapInvert);
		m_Snapped = snap.SurfacePoint ? std::optional<SnapTarget>(SnapTarget::Surface) : std::nullopt;
		m_SnapHit.reset();
		// The face goes where an element near the mouse lies along its axis (a vertex, an edge, the cursor...), as moves snap.
		if (!snap.SurfacePoint && snapping)
		{
			if (const std::optional<SnapRequest> request = ViewportSnap::MakeRequest(toolContext, settings))
			{
				const std::vector<Entity>& ignored = m_Ignored;
				const SceneQueryExclude resized = [&ignored](Entity entity)
				{
					// What is resized and its descendants (the children kept in place are listed themselves).
					for (Entity walk = entity; walk; walk = walk.GetParent())
					{
						if (std::find(ignored.begin(), ignored.end(), walk) != ignored.end())
							return true;
					}
					return false;
				};
				m_SnapHit = TransformSnap::FindTarget(*context.GetActiveScene(), *request, resized);
				if (m_SnapHit)
				{
					snap.SurfacePoint = m_SnapHit->Point;
					m_Snapped = m_SnapHit->Target;
				}
			}
		}
		if (!snap.SurfacePoint && snapping && settings.SnapTo.GetStep() && settings.TranslateSnap > 0.0f)
		{
			snap.GridStep = settings.TranslateSnap;
			m_Snapped = SnapTarget::Grid;
		}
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
		// The handle's press (read as the press that took it): whether the button moved far enough to be a drag.
		const bool held = !m_Modal && ImGui::IsMouseDown(ImGuiMouseButton_Left);
		if (held && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
			m_Moved = true;

		const std::optional<float> size = m_Typed.empty() ? GetMouseSize(toolContext) : GetTypedSize();
		std::string error;
		if (size && !m_Drag->Update(context, *size, &error))
		{
			ST_WARN("Resize: {}", error);
			End(context);
			return;
		}
		// Enter (or a left press, once the handle was clicked) applies what was typed or where the face is.
		if (KeymapInput::IsPressed(KeymapActions::c_ConfirmOperation))
		{
			End(context);
			return;
		}
		// The release of a drag applies it (or what was typed). A click leaves the face on the mouse instead, with no button
		// held, as Blender's tools do: then a size can be typed, or the face placed with a left press.
		if (!m_Modal && !held)
		{
			if (m_Moved || !m_Typed.empty())
				End(context);
			else
				m_Modal = true;
		}
	}

	void ViewportResizeTool::End(EditorContext& context)
	{
		if (!m_Drag)
			return;
		m_Drag->End(context);
		m_Drag.reset();
		m_Typed.clear();
		m_Ignored.clear();
		m_SnapHit.reset();
		m_Snapped.reset();
		m_Modal = false;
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
		m_SnapHit.reset();
		m_Snapped.reset();
		m_Modal = false;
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
		if (!m_Typed.empty())
			return fmt::format("[{}] {}", m_Typed, readout);
		if (m_Snapped)
			return fmt::format("{} | {}", readout, GetSnapTargetReadout(*m_Snapped));
		return readout;
	}

	bool ViewportResizeTool::Draw(const ViewportToolContext& toolContext)
	{
		EditorContext& context = toolContext.GetEditor();
		// The toolbar or a command may have chosen another operation since the input.
		SetEnabled(context.GetViewport().GetToolSettings().Gizmo == GizmoOperation::Resize);
		// Nothing to resize in a scene that is being replaced (it is read-only).
		const bool readOnly = context.IsSceneLoading() && !context.IsPlaying();
		if (!m_Enabled || readOnly)
		{
			End(context);
			m_Handles.clear();
			m_Hovered = -1;
			return false;
		}

		// During a drag the box is the one measured at its start, as the drag sizes it: nothing is measured again per frame.
		const BoxResize::Layout* layout = nullptr;
		std::optional<BoxResize::BoxChange> change;
		if (m_Drag)
		{
			layout = &m_Drag->GetLayout();
			change = BoxResize::BoxChange { m_Drag->GetAxis(), m_Drag->GetSide(), m_Drag->GetSize() };
		}
		else
		{
			layout = RefreshLayout(context);
		}
		if (!layout)
		{
			m_Handles.clear();
			m_Hovered = -1;
		}
		else
		{
			PlaceHandles(toolContext, *layout, change);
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
			DrawBox(toolContext, *layout, change);

		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float font = ImGui::GetFontSize();
		const ImVec4 axisColors[3] = { colors.AxisX, colors.AxisY, colors.AxisZ };
		const glm::mat4 viewProjection = toolContext.GetProjection() * toolContext.GetViewMatrix();
		// Faces turned away first, so that those toward the camera are drawn over them.
		for (const bool front : { false, true })
		{
			for (size_t index = 0; index < m_Handles.size(); index++)
			{
				const Handle& handle = m_Handles[index];
				if (!handle.Visible || handle.Covered || handle.Front != front)
					continue;
				const bool hot = static_cast<int>(index) == m_Hovered;
				float radius = font * (front ? c_FrontRadius : c_BackRadius);
				if (hot)
					radius *= 1.25f;
				const float alpha = !handle.Enabled ? 0.3f : (front ? 1.0f : 0.6f);
				const ImVec4& fill = hot ? colors.AccentHover : axisColors[handle.Axis];
				const ImVec2 center(handle.Screen.x, handle.Screen.y);
				// A short stem from the face to its handle shows which face the handle moves.
				if (const std::optional<glm::vec2> face = ToScreen(viewProjection, image, handle.Center))
					drawList->AddLine(ImVec2(face->x, face->y), center, UI::ToColorU32(fill, alpha * 0.8f), font * 0.08f);
				drawList->AddCircleFilled(center, radius, UI::ToColorU32(fill, alpha));
				drawList->AddCircle(center, radius, UI::ToColorU32(colors.Chrome, alpha), 0, font * 0.1f);
			}
		}

		if (m_Drag && m_SnapHit)
			ViewportSnap::DrawMarker(toolContext, *m_SnapHit);
		if (m_Drag)
			DrawReadout(toolContext);
		else if (toolContext.ShowsHints)
			DrawHint(toolContext, m_Problem.empty() ? std::string_view(GetHint(context)) : std::string_view(m_Problem));
		drawList->PopClipRect();
		return m_Drag.has_value() || m_Hovered >= 0;
	}

	const std::string& ViewportResizeTool::GetHint(const EditorContext& context)
	{
		const EditorKeymap& keymap = KeymapInput::GetKeymap();
		const GizmoOperation back = context.GetViewport().GetToolSettings().ResizeReturn;
		if (!m_Hint.empty() && m_HintKeymap == &keymap && m_HintKeymapVersion == keymap.GetVersion() && m_HintReturn == back)
			return m_Hint;
		m_HintKeymap = &keymap;
		m_HintKeymapVersion = keymap.GetVersion();
		m_HintReturn = back;
		m_Hint = c_Hint;
		if (const char* chord = KeymapInput::GetShortcutText(KeymapActions::c_ResizeTool))
		{
			const char* name = "Move";
			switch (back)
			{
				case GizmoOperation::None:      name = "Select"; break;
				case GizmoOperation::Translate: name = "Move"; break;
				case GizmoOperation::Rotate:    name = "Rotate"; break;
				case GizmoOperation::Scale:     name = "Scale"; break;
				case GizmoOperation::Measure:   name = "Measure"; break;
				case GizmoOperation::Resize:    break;
			}
			m_Hint += fmt::format(" ({}: back to {})", chord, name);
		}
		return m_Hint;
	}

	void ViewportResizeTool::DrawHint(const ViewportToolContext& toolContext, std::string_view text) const
	{
		// What the tool does, or why the selection shows no handles, at the image's bottom left: while nothing can be resized
		// the tool shows nothing else.
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float font = ImGui::GetFontSize();
		const ViewportImageArea& image = toolContext.ImageRect;
		const ImVec2 padding = ImGui::GetStyle().WindowPadding;
		const ImVec2 position(image.Min.x + padding.x, image.Min.y + image.Size.y - padding.y - font);
		const ImVec2 textSize = ImGui::CalcTextSize(text.data(), text.data() + text.size());
		toolContext.DrawList->AddRectFilled(ImVec2(position.x - padding.x * 0.5f, position.y - padding.y * 0.25f),
			ImVec2(position.x + textSize.x + padding.x * 0.5f, position.y + textSize.y + padding.y * 0.25f), UI::ToColorU32(colors.Overlay),
			ImGui::GetStyle().FrameRounding);
		toolContext.DrawList->AddText(position, UI::ToColorU32(colors.TextSecondary), text.data(), text.data() + text.size());
		UI::ItemProbe::RecordRect("Viewport.ResizeHint", position, ImVec2(position.x + textSize.x, position.y + textSize.y), true, 0, text);
	}

	void ViewportResizeTool::DrawBox(const ViewportToolContext& toolContext, const BoxResize::Layout& layout,
		const std::optional<BoxResize::BoxChange>& change) const
	{
		// The box's twelve edges in the accent: what the handles resize.
		const glm::mat4 viewProjection = toolContext.GetProjection() * toolContext.GetViewMatrix();
		const ViewportImageArea& image = toolContext.ImageRect;
		const std::array<glm::vec3, 8> corners = layout.GetCorners(0, change);
		std::array<std::optional<ImVec2>, 8> screen;
		for (size_t corner = 0; corner < corners.size(); corner++)
		{
			if (const std::optional<glm::vec2> point = ToScreen(viewProjection, image, corners[corner]))
				screen[corner] = ImVec2(point->x, point->y);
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
