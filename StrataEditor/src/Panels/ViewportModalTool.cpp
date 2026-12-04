#include "Panels/ViewportModalTool.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/ViewportToolSettings.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"

#include <Strata/Core/Log.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace Strata
{

	namespace
	{

		// The constraint line's thickness and the header strip's padding, in text heights.
		constexpr float c_LineThicknessInFontSizes = 0.12f;
		constexpr float c_HeaderPaddingInFontSizes = 0.4f;
		constexpr float c_HeaderAlpha = 0.85f;

		bool IsKeyPressed(const char* action)
		{
			return KeymapInput::IsPressed(action, KeymapInput::Route::Direct, false, KeymapInput::Device::Keyboard);
		}

		// `value` wrapped into [0, size).
		float Wrap(float value, float size)
		{
			const float wrapped = std::fmod(value, size);
			return wrapped < 0.0f ? wrapped + size : wrapped;
		}

		ImU32 GetAxisColor(uint32_t axis)
		{
			const UI::ThemeColors& colors = UI::GetThemeColors();
			return ImGui::GetColorU32(axis == 0 ? colors.AxisX : (axis == 1 ? colors.AxisY : colors.AxisZ));
		}

		std::optional<glm::vec2> ToScreen(const ViewportToolContext& context, const glm::vec3& world)
		{
			const glm::vec4 clip = context.GetProjection() * context.GetViewMatrix() * glm::vec4(world, 1.0f);
			if (!(clip.w > 1e-6f))
				return std::nullopt;
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return context.ImageRect.Min + glm::vec2((ndc.x * 0.5f + 0.5f) * context.ImageRect.Size.x, (0.5f - ndc.y * 0.5f) * context.ImageRect.Size.y);
		}

	}

	ViewportToolInput ViewportModalTool::HandleInput(const ViewportToolContext& context)
	{
		if (m_Transform)
			return Run(context);

		// The keys belong to the view under the mouse (Blender's go to the area under it), never while a field takes text, a
		// tool before this one took them, the camera flies (its keys move the camera) or the game takes the keyboard.
		EditorContext& editor = context.GetEditor();
		if (!context.Hovered || context.KeysClaimed || ImGui::GetIO().WantTextInput || KeymapInput::IsDragging(KeymapActions::c_Fly)
			|| !editor.AcceptsEditShortcuts() || !editor.GetPrimarySelection())
		{
			return {};
		}

		using namespace KeymapActions;
		if (IsKeyPressed(c_ClearTranslation))
		{
			Clear(context, "Translation", { 0.0f, 0.0f, 0.0f });
			return { false, true };
		}
		if (IsKeyPressed(c_ClearRotation))
		{
			Clear(context, "Rotation", { 0.0f, 0.0f, 0.0f });
			return { false, true };
		}
		if (IsKeyPressed(c_ClearScale))
		{
			Clear(context, "Scale", { 1.0f, 1.0f, 1.0f });
			return { false, true };
		}

		std::optional<GizmoOperation> operation;
		if (IsKeyPressed(c_ModalMove))
			operation = GizmoOperation::Translate;
		else if (IsKeyPressed(c_ModalRotate))
			operation = GizmoOperation::Rotate;
		else if (IsKeyPressed(c_ModalScale))
			operation = GizmoOperation::Scale;
		else if (IsKeyPressed(c_DuplicateMove))
		{
			// The copies are selected, and the move takes them from where the mouse is: Esc keeps them where they were made.
			EditorActions::DuplicateSelection(editor, context.Panel.Commands);
			operation = GizmoOperation::Translate;
		}
		if (!operation)
			return {};
		Start(context, *operation);
		return { true, true };
	}

	void ViewportModalTool::Start(const ViewportToolContext& context, GizmoOperation operation)
	{
		EditorContext& editor = context.GetEditor();
		const ViewportToolSettings& settings = editor.GetViewport().GetToolSettings();
		ModalTransformView view;
		view.View = context.GetViewMatrix();
		view.Projection = context.GetProjection();
		view.Orthographic = context.IsOrthographic();
		view.ImageMin = context.ImageRect.Min;
		view.ImageSize = context.ImageRect.Size;
		ModalTransformSteps steps;
		steps.Translate = settings.TranslateSnap;
		steps.Rotate = settings.RotateSnap;
		steps.Scale = settings.ScaleSnap;
		steps.Grid = settings.SnapTo == SnapTarget::Grid;
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		m_Transform = ModalTransform::Begin(editor, operation, view, glm::vec2(mouse.x, mouse.y), steps, settings.Pivot);
		if (!m_Transform)
			return;
		m_WrapOffset = glm::vec2(0.0f);
		m_LastMouse = glm::vec2(mouse.x, mouse.y);
		m_Header = m_Transform->GetHeader();
		// The view takes the keyboard, so the keys typed meanwhile (X deletes in the Hierarchy) reach no other panel.
		ImGui::SetWindowFocus();
	}

	ViewportToolInput ViewportModalTool::Run(const ViewportToolContext& context)
	{
		using namespace KeymapActions;
		EditorContext& editor = context.GetEditor();
		ModalTransform& transform = *m_Transform;

		if (IsKeyPressed(c_TransformPlaneX))
			transform.ConstrainPlane(0);
		else if (IsKeyPressed(c_TransformAxisX))
			transform.ConstrainAxis(0);
		if (IsKeyPressed(c_TransformPlaneY))
			transform.ConstrainPlane(1);
		else if (IsKeyPressed(c_TransformAxisY))
			transform.ConstrainAxis(1);
		if (IsKeyPressed(c_TransformPlaneZ))
			transform.ConstrainPlane(2);
		else if (IsKeyPressed(c_TransformAxisZ))
			transform.ConstrainAxis(2);
		// The typed amount: the characters the keys made this frame (letters, such as the X of a constraint, are not amounts).
		const ImGuiIO& io = ImGui::GetIO();
		for (const ImWchar character : io.InputQueueCharacters)
		{
			if (character < 0x80)
				transform.Type(static_cast<char>(character));
		}
		if (KeymapInput::IsPressed(c_TransformErase, KeymapInput::Route::Direct, true, KeymapInput::Device::Keyboard))
			transform.Backspace();

		// A mouse that left the window has no position (ImGui's -FLT_MAX): the transform stays where the mouse last was until
		// it comes back, rather than taking the missing position as a movement.
		const bool mouseValid = ImGui::IsMousePosValid();
		glm::vec2 mouse = mouseValid ? glm::vec2(io.MousePos.x, io.MousePos.y) : m_LastMouse;
		// A move wraps the mouse around the view's edges, so it goes on as far as the person moves; the transform sees the
		// mouse as if it had gone on.
		const glm::vec2 min = context.ImageRect.Min;
		const glm::vec2 size = context.ImageRect.Size;
		if (transform.GetOperation() == GizmoOperation::Translate && size.x > 1.0f && size.y > 1.0f && mouseValid)
		{
			glm::vec2 wrapped = mouse;
			for (int axis = 0; axis < 2; axis++)
			{
				if (mouse[axis] < min[axis] || mouse[axis] > min[axis] + size[axis])
					wrapped[axis] = min[axis] + Wrap(mouse[axis] - min[axis], size[axis]);
			}
			if (wrapped != mouse)
			{
				m_WrapOffset += mouse - wrapped;
				ImGui::TeleportMousePos(ImVec2(wrapped.x, wrapped.y));
				mouse = wrapped;
			}
		}
		m_LastMouse = mouse;

		const ViewportToolSettings& settings = editor.GetViewport().GetToolSettings();
		const bool snap = settings.Snap != KeymapInput::IsDown(c_SnapInvert);
		const bool precise = KeymapInput::IsDown(c_TransformPrecise);
		std::string error;
		if (!transform.Update(editor, mouse + m_WrapOffset, snap, precise, &error))
		{
			// The selection or the scene changed under it (automation, a script): it ends with what it did.
			ST_WARN("Modal transform: {}", error);
			Finish(editor, true);
			return { true, true };
		}
		m_Header = transform.GetHeader();
		// The step a snapped amount is rounded to, next to it (a typed amount is not snapped).
		if (snap && !transform.IsTyping())
			m_Header = fmt::format("{}    Snap: {}", m_Header, settings.GetSnapStepText(transform.GetOperation()));

		if (KeymapInput::IsPressed(c_CancelOperation))
			Finish(editor, false);
		else if (KeymapInput::IsPressed(c_ConfirmOperation))
			Finish(editor, true);
		// Its keys and the mouse are the transform's: no pick, no camera drag, no shortcut of the view.
		return { true, true };
	}

	void ViewportModalTool::Finish(EditorContext& context, bool confirm)
	{
		if (!m_Transform)
			return;
		if (confirm)
		{
			m_Transform->Confirm(context);
		}
		else
		{
			std::string error;
			if (!m_Transform->Cancel(context, &error))
				ST_WARN("Modal transform: it could not be cancelled: {}", error);
		}
		m_Transform.reset();
		m_Header.clear();
	}

	void ViewportModalTool::Reset(EditorContext& context)
	{
		Finish(context, true);
	}

	void ViewportModalTool::Clear(const ViewportToolContext& context, const char* property, const nlohmann::json& value)
	{
		EditorContext& editor = context.GetEditor();
		nlohmann::json entities = nlohmann::json::array();
		for (const UUID id : editor.GetSelection())
			entities.push_back(UUIDToJson(id));
		if (entities.empty())
			return;
		RunEditorCommand(editor, context.Panel.Commands, "component.set",
			{ { "entities", std::move(entities) }, { "component", "Transform" }, { "values", { { property, value } } } });
	}

	bool ViewportModalTool::Draw(const ViewportToolContext& context)
	{
		if (!m_Transform || !context.DrawList)
			return false;
		const ModalTransform& transform = *m_Transform;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float fontSize = ImGui::GetFontSize();
		ImDrawList* drawList = context.DrawList;
		const ImVec2 min(context.ImageRect.Min.x, context.ImageRect.Min.y);
		const ImVec2 max(min.x + context.ImageRect.Size.x, min.y + context.ImageRect.Size.y);
		drawList->PushClipRect(min, max, true);

		// The constraint's axis (or the plane's two) through the pivot, across the whole image, in the axis's color.
		const std::optional<glm::vec2> pivot = ToScreen(context, transform.GetPivot());
		const float reach = context.ImageRect.Size.x + context.ImageRect.Size.y;
		auto drawAxis = [&](uint32_t axis)
		{
			const std::optional<glm::vec2> tip = ToScreen(context, transform.GetPivot() + transform.GetAxisDirection(axis));
			if (!pivot || !tip)
				return;
			const glm::vec2 direction = *tip - *pivot;
			const float length = glm::length(direction);
			// Seen end-on, the axis is a point: no line.
			if (!(length > 1e-3f))
				return;
			const glm::vec2 along = direction / length * reach;
			drawList->AddLine(ImVec2(pivot->x - along.x, pivot->y - along.y), ImVec2(pivot->x + along.x, pivot->y + along.y), GetAxisColor(axis),
				std::max(1.0f, fontSize * c_LineThicknessInFontSizes));
		};
		if (transform.GetConstraint() == ModalConstraint::Axis)
		{
			drawAxis(transform.GetConstraintAxis());
		}
		else if (transform.GetConstraint() == ModalConstraint::Plane)
		{
			for (uint32_t axis = 0; axis < 3; axis++)
			{
				if (axis != transform.GetConstraintAxis())
					drawAxis(axis);
			}
		}
		// Turning and scaling follow the mouse around the pivot: a line from the pivot to it.
		if (pivot && transform.GetOperation() != GizmoOperation::Translate && ImGui::IsMousePosValid())
		{
			drawList->AddLine(ImVec2(pivot->x, pivot->y), ImGui::GetIO().MousePos, ImGui::GetColorU32(colors.TextSecondary),
				std::max(1.0f, fontSize * c_LineThicknessInFontSizes * 0.5f));
		}

		// The header strip across the image's top: what it does and by how much.
		const float padding = std::round(fontSize * c_HeaderPaddingInFontSizes);
		const ImVec2 headerMax(max.x, min.y + ImGui::GetTextLineHeight() + padding * 2.0f);
		drawList->AddRectFilled(min, headerMax, ImGui::GetColorU32(UI::WithAlpha(colors.Chrome, c_HeaderAlpha)));
		drawList->AddText(ImVec2(min.x + padding * 2.0f, min.y + padding), ImGui::GetColorU32(colors.Text), m_Header.c_str());
		drawList->PopClipRect();
		UI::ItemProbe::RecordRect("Viewport.ModalHeader", min, headerMax, true, 0, m_Header);
		return false;
	}

}
