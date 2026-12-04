#include "Panels/ViewportGizmoTool.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"

#include <Strata/Core/Log.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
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
				case GizmoOperation::None:   break;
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
		if (!primary || settings.Gizmo == GizmoOperation::None || readOnly)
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
		// At the pivot with the primary entity's axes; during a drag, where the drag took it (the entities follow the gizmo).
		const std::optional<glm::vec3> pivot = m_Pivot.Get(context, settings.Pivot);
		glm::mat4 world = context.GetActiveScene()->GetWorldTransform(primary);
		if (pivot)
			world[3] = glm::vec4(*pivot, 1.0f);
		if (m_Drag)
			world = m_GizmoMatrix;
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
				&world[0][0], nullptr, snapping ? snap : nullptr);
			overHandle = !overBefore && ImGuizmo::IsOverNow();
			dragging = ImGuizmo::IsUsing();
		}

		// The frame the mouse is released still carries the last movement (and snap step): apply it, then end the drag.
		// The drag starts at the pivot the gizmo showed (the same point: the gizmo's start matrix is the one ImGuizmo changed).
		if ((dragging || changed) && !m_Drag)
			m_Drag = TransformDrag::Begin(context, settings.Gizmo, settings.Pivot, pivot);
		m_GizmoMatrix = world;
		std::string error;
		if (changed && m_Drag && !m_Drag->Update(context, world, &error))
		{
			ST_WARN("Transform gizmo: {}", error);
			End(context);
			return overHandle;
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
	}

	void ViewportGizmoTool::End(EditorContext& context)
	{
		// Also cancels ImGuizmo's own drag, which would otherwise stay active while no Manipulate call sees the mouse released
		// (the entity was deleted or the gizmo hidden); the gizmo is enabled again before its next Manipulate.
		const GizmoID id(m_Slot);
		if (ImGuizmo::IsUsing())
			ImGuizmo::Enable(false);
		if (!m_Drag)
			return;
		m_Drag->End(context);
		m_Drag.reset();
	}

}
