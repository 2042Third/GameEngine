#include "Panels/ViewportGizmoTool.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Panels/ViewportSnap.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"

#include <Strata/Core/Log.h>
#include <Strata/Math/Math.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <spdlog/fmt/fmt.h>
#include <ImGuizmo.h>

#include <algorithm>
#include <string>

namespace Strata
{

	namespace
	{

		ImGuizmo::OPERATION ToImGuizmo(GizmoOperation operation)
		{
			switch (operation)
			{
				case GizmoOperation::Rotate: return ImGuizmo::ROTATE;
				case GizmoOperation::Scale:  return ImGuizmo::SCALE;
				case GizmoOperation::Translate:
				case GizmoOperation::None:
				case GizmoOperation::Resize:
				case GizmoOperation::Measure: break;
			}
			return ImGuizmo::TRANSLATE;
		}

		// The transform gizmo in the theme's axis colors, its lines as thick and its handles as easy to grab (relative to the
		// text) at every UI scale; the handle under the mouse in the accent, opaque and thicker, so it is clear what a press
		// would take.
		void ApplyGizmoStyle()
		{
			const UI::ThemeColors& colors = UI::GetThemeColors();
			const float scale = ImGui::GetStyle().FontScaleDpi;
			const ImGuizmo::Style defaults;
			ImGuizmo::Style& style = ImGuizmo::GetStyle();
			style.TranslationLineThickness = defaults.TranslationLineThickness * scale;
			style.TranslationLineArrowSize = defaults.TranslationLineArrowSize * scale;
			style.RotationLineThickness = defaults.RotationLineThickness * scale;
			style.RotationOuterLineThickness = defaults.RotationOuterLineThickness * scale;
			style.ScaleLineThickness = defaults.ScaleLineThickness * scale;
			style.ScaleLineCircleSize = defaults.ScaleLineCircleSize * scale;
			style.HatchedAxisLineThickness = defaults.HatchedAxisLineThickness * scale;
			style.CenterCircleSize = defaults.CenterCircleSize * scale;
			style.PickDistanceScale = defaults.PickDistanceScale * scale;
			style.Colors[ImGuizmo::DIRECTION_X] = colors.AxisX;
			style.Colors[ImGuizmo::DIRECTION_Y] = colors.AxisY;
			style.Colors[ImGuizmo::DIRECTION_Z] = colors.AxisZ;
			style.Colors[ImGuizmo::PLANE_X] = UI::WithAlpha(colors.AxisX, defaults.Colors[ImGuizmo::PLANE_X].w);
			style.Colors[ImGuizmo::PLANE_Y] = UI::WithAlpha(colors.AxisY, defaults.Colors[ImGuizmo::PLANE_Y].w);
			style.Colors[ImGuizmo::PLANE_Z] = UI::WithAlpha(colors.AxisZ, defaults.Colors[ImGuizmo::PLANE_Z].w);
			style.Colors[ImGuizmo::SELECTION] = UI::WithAlpha(colors.Accent, 1.0f);
			style.HoveredLineThicknessScale = ViewportGizmoTool::c_GizmoHoveredLineScale;
		}

		// The snapping step of a snapped drag, below the amount ImGuizmo writes next to the gizmo (at 14 pixels right and below
		// its center), with the same shadow; probe "Viewport.GizmoSnap".
		void DrawSnapStep(const ViewportToolContext& context, const glm::vec3& gizmo, const std::string& text)
		{
			const glm::vec4 clip = context.GetProjection() * context.GetViewMatrix() * glm::vec4(gizmo, 1.0f);
			if (!(clip.w > 1e-6f))
				return;
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			const ViewportImageArea& image = context.ImageRect;
			const glm::vec2 center = image.Min + glm::vec2((ndc.x * 0.5f + 0.5f) * image.Size.x, (0.5f - ndc.y * 0.5f) * image.Size.y);
			const float fontSize = ImGui::GetFontSize();
			const ImVec2 position(center.x + fontSize, center.y + fontSize * 2.0f);
			const UI::ThemeColors& colors = UI::GetThemeColors();
			context.DrawList->AddText(ImVec2(position.x + 1.0f, position.y + 1.0f), ImGui::GetColorU32(colors.Chrome), text.c_str());
			context.DrawList->AddText(position, ImGui::GetColorU32(colors.Text), text.c_str());
			const ImVec2 size = ImGui::CalcTextSize(text.c_str());
			UI::ItemProbe::RecordRect("Viewport.GizmoSnap", position, ImVec2(position.x + size.x, position.y + size.y), true, 0, text);
		}

		// ImGuizmo's state of one view's gizmo is read and changed under the view's ID (IsUsing, Enable).
		class GizmoID
		{
		public:
			explicit GizmoID(uint32_t slot) { ImGuizmo::PushID(static_cast<int>(slot)); }
			~GizmoID() { ImGuizmo::PopID(); }

			GizmoID(const GizmoID&) = delete;
			GizmoID& operator=(const GizmoID&) = delete;
		};

	}

	float ViewportGizmoTool::GetGizmoClipSize(const glm::vec2& imageSize, float uiScale)
	{
		// Clip space spans 2 across the image; ImGuizmo corrects lengths for the aspect ratio so that they are measured
		// across the longer side.
		const float longerSide = std::max(imageSize.x, imageSize.y);
		return longerSide > 0.0f ? 2.0f * c_GizmoPixels * uiScale / longerSide : 0.0f;
	}

	ViewportToolInput ViewportGizmoTool::HandleInput(const ViewportToolContext& context)
	{
		// viewport.cancelOperation (Esc or a right press) cancels a drag, as in Blender. Both are the drag's: the view starts
		// no fly mode on the right press, and the press is over before the gizmo is free again.
		if (!m_Drag || context.MouseClaimed || !KeymapInput::IsPressed(KeymapActions::c_CancelOperation))
			return {};
		Cancel(context.GetEditor());
		return { true, true };
	}

	bool ViewportGizmoTool::Draw(const ViewportToolContext& toolContext)
	{
		EditorContext& context = toolContext.GetEditor();
		m_Slot = toolContext.Slot;
		const ViewportToolSettings& settings = context.GetViewport().GetToolSettings();
		Entity primary = context.GetPrimarySelection();
		// No gizmo over a scene that is being replaced (a scene is being opened): it is read-only.
		const bool readOnly = context.IsSceneLoading() && !context.IsPlaying();
		// What the view does not show (hidden for editing, outside its local view; selected from the Hierarchy) gets no gizmo
		// floating over empty space.
		const bool shown = primary && !context.GetViewport().GetVisibility().GetViewFilter(toolContext.Slot).Excludes(
			RenderScene::Get(*context.GetActiveScene()).GetVisibilityBits(primary.GetHandle()));
		// The Resize tool shows its face handles instead of a gizmo.
		if (!shown || settings.Gizmo == GizmoOperation::None || settings.Gizmo == GizmoOperation::Resize
			|| settings.Gizmo == GizmoOperation::Measure || readOnly)
		{
			End(context);
			return false;
		}

		// A selection changed under a drag (a late pick, automation) ends it: the gizmo now belongs to another entity.
		if (m_Drag && !m_Drag->IsForSelection(context))
			End(context);

		const float snapStep = settings.Gizmo == GizmoOperation::Translate ? settings.TranslateSnap
			: (settings.Gizmo == GizmoOperation::Rotate ? settings.RotateSnap : settings.ScaleSnap);
		const float snap[3] = { snapStep, snapStep, snapStep };
		// viewport.snapInvert (Ctrl) inverts the snap toggle for as long as it is held.
		const bool snapping = settings.Snap != KeymapInput::IsDown(KeymapActions::c_SnapInvert);
		const bool moving = settings.Gizmo == GizmoOperation::Translate;
		const std::optional<SnapTarget> step = settings.SnapTo.GetStep();
		// Grid snapping rounds where a move ends (TransformDrag), not how far ImGuizmo moves; so does element snapping, and a
		// move without a step follows the mouse until an element is near.
		const bool gridSnapping = snapping && moving && step == SnapTarget::Grid;
		const bool elementSnapping = snapping && moving && settings.SnapTo.HasElements();
		const bool stepSnapping = snapping && (!moving || step == SnapTarget::Increment);
		// At the pivot with the primary entity's axes; during a drag, where the drag took it (the entities follow the gizmo, and
		// the pivot, which the drag's every frame moves, is not computed again).
		glm::mat4 world = m_GizmoMatrix;
		std::optional<glm::vec3> pivot;
		if (!m_Drag)
		{
			world = context.GetActiveScene()->GetWorldTransform(primary);
			pivot = m_Pivot.Get(context, settings.Pivot);
			if (pivot)
				world[3] = glm::vec4(*pivot, 1.0f);
		}
		const ImGuizmo::MODE mode = settings.Space == GizmoSpace::World ? ImGuizmo::WORLD : ImGuizmo::LOCAL;
		bool changed = false;
		bool overHandle = false;
		bool dragging = false;
		{
			const GizmoID id(toolContext.Slot);
			ApplyGizmoStyle();
			// As large on screen in views of every size (ImGuizmo's default is a fraction of the view).
			ImGuizmo::SetGizmoSizeClipSpace(GetGizmoClipSize(toolContext.ImageRect.Size, ImGui::GetStyle().FontScaleDpi));
			// Shown but inert in a disabled view (a camera drag runs, a tool claimed the mouse, or the mouse is over another view).
			ImGuizmo::Enable(toolContext.GizmoEnabled);
			ImGuizmo::SetOrthographic(toolContext.IsOrthographic());
			ImGuizmo::SetDrawlist(toolContext.DrawList);
			// Manipulate clips its drawing to this rectangle.
			const ViewportImageArea& image = toolContext.ImageRect;
			ImGuizmo::SetRect(image.Min.x, image.Min.y, image.Size.x, image.Size.y);
			// ImGuizmo's hover flag gathers every gizmo of the frame, and a handle of an earlier gizmo under the mouse keeps the
			// later ones from taking it: this view's handle is under the mouse when the flag turned on in its own Manipulate. A
			// gizmo behind the camera (not drawn) has none.
			const bool overBefore = ImGuizmo::IsOverNow();
			changed = ImGuizmo::Manipulate(&toolContext.GetViewMatrix()[0][0], &toolContext.GetProjection()[0][0], ToImGuizmo(settings.Gizmo), mode,
				&world[0][0], nullptr, stepSnapping ? snap : nullptr);
			overHandle = !overBefore && ImGuizmo::IsOverNow();
			dragging = ImGuizmo::IsUsing();
			// A press on a handle while a field of another panel is still being typed into (the Inspector's Translation X)
			// ends that edit now: the panel applies the typed value as its own undo step when it draws in this frame, and
			// ImGuizmo starts the drag in the next one, from the transform the value made (STRATA_CHANGES.md, change 9), so
			// that the drag neither undoes the value nor merges with it.
			if (ImGuizmo::IsPressDeferred())
				ImGui::ClearActiveID();
			// The handle being dragged (asked within the gizmo's ID; the release frame no longer has one): a snapped move keeps
			// to its axes.
			if (const std::optional<uint32_t> axes = GetMoveAxes(static_cast<int>(ImGuizmo::GetActiveHandleType())))
				m_DragAxes = *axes;
		}

		// The frame the mouse is released still carries the last movement (and snap step): apply it, then end the drag.
		// The drag starts at the pivot the gizmo showed (the same point: the gizmo's start matrix is the one ImGuizmo changed).
		if ((dragging || changed) && !m_Drag)
			m_Drag = TransformDrag::Begin(context, settings.Gizmo, settings.Pivot, pivot);
		m_GizmoMatrix = world;
		if (m_Drag)
		{
			m_Drag->SetGridStep(gridSnapping ? settings.TranslateSnap : 0.0f);
			// The element near the mouse, looked for when the gizmo moved (a still mouse keeps what it found).
			if (!elementSnapping)
			{
				m_SnapHit.reset();
			}
			else if (changed)
			{
				const std::optional<SnapRequest> request = ViewportSnap::MakeRequest(toolContext, settings);
				m_SnapHit = request ? m_Drag->FindSnapTarget(*context.GetActiveScene(), *request) : std::nullopt;
			}
			// The gizmo's handles move along the world's axes or the primary entity's own.
			glm::quat frame(1.0f, 0.0f, 0.0f, 0.0f);
			if (settings.Space == GizmoSpace::Local)
			{
				glm::vec3 translation;
				glm::vec3 scale;
				if (!Math::DecomposeTransform(m_Drag->GetGizmoStart(), translation, frame, scale))
					frame = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			}
			m_Drag->SetSnapTarget(m_SnapHit, settings.SnapWith, settings.AlignToSurface, frame, m_DragAxes);
		}
		std::string error;
		if (changed && m_Drag && !m_Drag->Update(context, world, &error))
		{
			ST_WARN("Transform gizmo: {}", error);
			End(context);
			return overHandle;
		}
		// On the grid or an element, the gizmo stays with the entities: where the snapped move took them.
		if (m_Drag && (gridSnapping || m_SnapHit))
			m_GizmoMatrix[3] = glm::vec4(glm::vec3(m_Drag->GetGizmoStart()[3]) + m_Drag->GetLastDelta().Translation, 1.0f);
		if (m_Drag && dragging && m_SnapHit)
			ViewportSnap::DrawMarker(toolContext, *m_SnapHit, m_Drag->GetSnapSource());
		if (m_Drag && dragging && snapping)
		{
			// The label is built again only when what it shows changed, not every frame of the drag.
			const float stepSize = settings.GetSnapStep(settings.Gizmo);
			// Compared as a flag and a target, not as two optionals: GCC 14's -O3 takes a local optional<SnapTarget> compared with
			// another for one read uninitialized (-Wmaybe-uninitialized).
			const bool hitChanged = m_SnapHit.has_value() != m_SnapTextHit.has_value() || (m_SnapHit && m_SnapHit->Target != *m_SnapTextHit);
			if (m_SnapText.empty() || settings.Gizmo != m_SnapTextOperation || stepSize != m_SnapTextStep || settings.SnapTo != m_SnapTextTargets
				|| hitChanged)
			{
				m_SnapText = m_SnapHit ? fmt::format("Snap: {}", GetSnapTargetReadout(m_SnapHit->Target)) : "Snap: " + settings.GetSnapStepText(settings.Gizmo);
				m_SnapTextOperation = settings.Gizmo;
				m_SnapTextStep = stepSize;
				m_SnapTextTargets = settings.SnapTo;
				m_SnapTextHit.reset();
				if (m_SnapHit)
					m_SnapTextHit = m_SnapHit->Target;
			}
			DrawSnapStep(toolContext, glm::vec3(m_GizmoMatrix[3]), m_SnapText);
		}
		if (!dragging)
			End(context);
		return overHandle;
	}

	void ViewportGizmoTool::Cancel(EditorContext& context)
	{
		// ImGuizmo forgets its drag (it is enabled again before its next Manipulate); the left button, still held, starts no
		// other one.
		const GizmoID id(m_Slot);
		ImGuizmo::Enable(false);
		if (!m_Drag)
			return;
		std::string error;
		if (!m_Drag->Cancel(context, &error))
			ST_WARN("Transform gizmo: the drag could not be cancelled: {}", error);
		m_Drag.reset();
		m_SnapHit.reset();
	}

	std::optional<uint32_t> ViewportGizmoTool::GetMoveAxes(int handleType)
	{
		constexpr uint32_t x = 1u << 0;
		constexpr uint32_t y = 1u << 1;
		constexpr uint32_t z = 1u << 2;
		switch (static_cast<ImGuizmo::MOVETYPE>(handleType))
		{
			case ImGuizmo::MT_MOVE_X:      return x;
			case ImGuizmo::MT_MOVE_Y:      return y;
			case ImGuizmo::MT_MOVE_Z:      return z;
			case ImGuizmo::MT_MOVE_YZ:     return y | z;
			case ImGuizmo::MT_MOVE_ZX:     return z | x;
			case ImGuizmo::MT_MOVE_XY:     return x | y;
			case ImGuizmo::MT_MOVE_SCREEN: return x | y | z;
			default:                       break;
		}
		return std::nullopt;
	}

	void ViewportGizmoTool::End(EditorContext& context)
	{
		// Also cancels ImGuizmo's own drag, which would otherwise stay active while no Manipulate call sees the mouse released
		// (the entity was deleted or the gizmo hidden); the gizmo is enabled again before its next Manipulate.
		const GizmoID id(m_Slot);
		if (ImGuizmo::IsUsing())
			ImGuizmo::Enable(false);
		m_SnapHit.reset();
		m_DragAxes = TransformDrag::c_AllSnapAxes;
		if (!m_Drag)
			return;
		m_Drag->End(context);
		m_Drag.reset();
	}

}
