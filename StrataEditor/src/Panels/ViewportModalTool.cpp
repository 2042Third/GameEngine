#include "Panels/ViewportModalTool.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/TransformEdit.h"
#include "Editor/UndoStack.h"
#include "Editor/ViewportToolSettings.h"
#include "Panels/ViewportSnap.h"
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

		if (IsKeyPressed(c_RepeatLast))
		{
			RepeatLast(context);
			return { false, true };
		}

		std::optional<GizmoOperation> operation;
		uint64_t duplicateSerial = 0;
		if (IsKeyPressed(c_ModalMove))
			operation = GizmoOperation::Translate;
		else if (IsKeyPressed(c_ModalRotate))
			operation = GizmoOperation::Rotate;
		else if (IsKeyPressed(c_ModalScale))
			operation = GizmoOperation::Scale;
		else if (IsKeyPressed(c_DuplicateMove))
		{
			// The copies are selected, and the move takes them from where the mouse is: Esc keeps them where they were made. A
			// duplicate that failed moves nothing (the originals stay where they are).
			const UndoStack& undo = editor.GetUndoStack();
			const uint64_t steps = undo.GetStepCount();
			if (!EditorActions::DuplicateSelection(editor, context.Panel.Commands))
				return { false, true };
			operation = GizmoOperation::Translate;
			// While playing the copies are the running game's: no step to join.
			if (undo.GetStepCount() == steps + 1)
				duplicateSerial = undo.GetLatestSerial();
		}
		if (!operation)
			return {};
		Start(context, *operation);
		if (m_Transform)
		{
			m_DuplicateSerial = duplicateSerial;
			m_DuplicateStepCount = editor.GetUndoStack().GetStepCount();
		}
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
		steps.Grid = settings.SnapTo.GetStep() == SnapTarget::Grid;
		steps.Moves = settings.SnapTo.GetStep().has_value();
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		// The keys name Blender's axes in its preset unless the person turned that off (Editor.Keymap's BlenderAxisKeys).
		const ModalAxisKeys axisKeys = EditorKeymapSettings::UsesBlenderAxisKeys(editor.GetPreferences(), editor.GetKeymap()) ? ModalAxisKeys::Blender
			: ModalAxisKeys::Strata;
		m_Transform = ModalTransform::Begin(editor, operation, view, glm::vec2(mouse.x, mouse.y), steps, settings.Pivot, std::nullopt, axisKeys);
		if (!m_Transform)
			return;
		m_Mouse = glm::vec2(mouse.x, mouse.y);
		m_LastMouse = m_Mouse;
		m_Warp.reset();
		m_Header = m_Transform->GetHeader();
		m_HeaderVersion = m_Transform->GetVersion();
		m_HeaderSnap = false;
		m_HeaderSnapStep = 0.0f;
		m_HeaderSnapTo = settings.SnapTo;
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

		// The transform follows the mouse's movements, added up (m_Mouse), so that wrapping the cursor around the view's edges
		// is no movement. A mouse that left the window has no position (ImGui's -FLT_MAX): the transform stays where the mouse
		// last was until it comes back, rather than taking the missing position as a movement.
		if (ImGui::IsMousePosValid())
		{
			const glm::vec2 reading(io.MousePos.x, io.MousePos.y);
			if (!m_Warp)
			{
				m_Mouse += reading - m_LastMouse;
			}
			else if (reading != m_Warp->To)
			{
				// A wrap was asked of the system: positions near where the cursor was sent come after it went there, the others
				// before (events the system had already queued), or it never went (a system that cannot place the cursor). Each
				// is measured from the nearer of the two, so neither counts as the jump. Until the cursor shows where it was
				// sent, ImGui's position is the one asked for (reading == To), which is no movement.
				if (glm::distance(reading, m_Warp->To) < glm::distance(reading, m_Warp->From))
				{
					m_Mouse += reading - m_Warp->To;
					m_Warp.reset();
				}
				else
				{
					m_Mouse += reading - m_Warp->From;
					m_Warp->From = reading;
				}
			}
			m_LastMouse = reading;

			// A move wraps the cursor around the view's edges, so it goes on as far as the person moves, where the platform can
			// place the cursor (ImGuiBackendFlags_HasSetMousePos). One wrap at a time: another waits until the cursor has come
			// back from the last.
			const glm::vec2 min = context.ImageRect.Min;
			const glm::vec2 size = context.ImageRect.Size;
			if (transform.GetOperation() == GizmoOperation::Translate && !m_Warp && size.x > 1.0f && size.y > 1.0f
				&& (io.BackendFlags & ImGuiBackendFlags_HasSetMousePos))
			{
				glm::vec2 wrapped = reading;
				for (int axis = 0; axis < 2; axis++)
				{
					if (reading[axis] < min[axis] || reading[axis] > min[axis] + size[axis])
						wrapped[axis] = min[axis] + Wrap(reading[axis] - min[axis], size[axis]);
				}
				if (wrapped != reading)
				{
					ImGui::TeleportMousePos(ImVec2(wrapped.x, wrapped.y));
					m_Warp = CursorWarp { reading, wrapped };
					m_LastMouse = wrapped;
				}
			}
		}

		const ViewportToolSettings& settings = editor.GetViewport().GetToolSettings();
		const bool snap = settings.Snap != KeymapInput::IsDown(c_SnapInvert);
		const bool precise = KeymapInput::IsDown(c_TransformPrecise);
		// Element targets near the mouse (where it is, not where its wrapped movements took the amount).
		std::optional<ModalSnapElements> elements;
		if (snap && transform.GetOperation() == GizmoOperation::Translate)
		{
			if (const std::optional<SnapRequest> request = ViewportSnap::MakeRequest(context, settings))
				elements = ModalSnapElements { *request, settings.SnapWith, settings.AlignToSurface };
		}
		std::string error;
		if (!transform.Update(editor, m_Mouse, snap, precise, &error, elements ? &*elements : nullptr))
		{
			// The selection or the scene changed under it (automation, a script): it ends with what it did.
			ST_WARN("Modal transform: {}", error);
			Finish(editor, true);
			return { true, true };
		}
		// The step a snapped amount is rounded to, next to it (a typed amount is not snapped). Built again only when what it
		// shows changed, not every frame.
		const bool showSnap = snap && !transform.IsTyping();
		const float snapStep = settings.GetSnapStep(transform.GetOperation());
		if (transform.GetVersion() != m_HeaderVersion || showSnap != m_HeaderSnap || snapStep != m_HeaderSnapStep || settings.SnapTo != m_HeaderSnapTo)
		{
			m_Header = transform.GetHeader();
			if (showSnap)
				m_Header = fmt::format("{}    Snap: {}", m_Header, settings.GetSnapStepText(transform.GetOperation()));
			m_HeaderVersion = transform.GetVersion();
			m_HeaderSnap = showSnap;
			m_HeaderSnapStep = snapStep;
			m_HeaderSnapTo = settings.SnapTo;
		}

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
			// Shift+D is one step, as in Blender: the move joins the duplicate when it recorded the one step since (nothing else
			// was recorded meanwhile, e.g. by automation) and the history ends with the two.
			UndoStack& undo = context.GetUndoStack();
			const std::optional<size_t> duplicate = m_DuplicateSerial != 0 ? undo.FindSerial(m_DuplicateSerial) : std::nullopt;
			if (duplicate && undo.GetStepCount() == m_DuplicateStepCount + 1 && undo.GetPosition() == *duplicate + 2
				&& undo.CombineLatest(m_DuplicateSerial, fmt::format("{} and Move", undo.GetAction(*duplicate).GetName())))
			{
				RecordRepeat(undo, m_Transform->GetDelta(), context.GetViewport().GetToolSettings().Pivot);
			}
		}
		else
		{
			std::string error;
			if (!m_Transform->Cancel(context, &error))
				ST_WARN("Modal transform: it could not be cancelled: {}", error);
		}
		m_Transform.reset();
		m_Header.clear();
		m_DuplicateSerial = 0;
		m_DuplicateStepCount = 0;
	}

	void ViewportModalTool::RecordRepeat(const UndoStack& undo, const TransformDelta& delta, TransformPivot pivot)
	{
		m_Repeat = Repeat { delta, pivot, undo.GetLatestSerial(), undo.GetRecordCount() };
	}

	void ViewportModalTool::RepeatLast(const ViewportToolContext& context)
	{
		EditorContext& editor = context.GetEditor();
		UndoStack& undo = editor.GetUndoStack();
		// Only right after the duplicate and move it repeats (or its last repeat): any edit, undo or redo since ends it.
		if (!m_Repeat || undo.GetLatestSerial() != m_Repeat->Serial || undo.GetRecordCount() != m_Repeat->RecordCount)
		{
			m_Repeat.reset();
			return;
		}
		const Repeat repeat = *m_Repeat;
		const uint64_t steps = undo.GetStepCount();
		if (!EditorActions::DuplicateSelection(editor, context.Panel.Commands) || undo.GetStepCount() != steps + 1)
		{
			// Nothing was copied, or the copy recorded no step of its own (a game started meanwhile): nothing to repeat onto.
			m_Repeat.reset();
			return;
		}
		const uint64_t duplicateSerial = undo.GetLatestSerial();
		std::optional<TransformDrag> drag = TransformDrag::Begin(editor, GizmoOperation::Translate, repeat.Pivot);
		std::string error;
		if (!drag || !drag->Apply(editor, repeat.Delta, &error))
		{
			// The copies cannot move (a parent of zero scale): they go again, as the person never asked for copies in place.
			ST_WARN("Repeat Last: the copies could not move: {}", error.empty() ? std::string("nothing to move") : error);
			if (drag)
				drag->Cancel(editor);
			editor.Undo();
			m_Repeat.reset();
			return;
		}
		drag->End(editor);
		const std::optional<size_t> duplicate = undo.FindSerial(duplicateSerial);
		if (duplicate && undo.GetPosition() == *duplicate + 2
			&& undo.CombineLatest(duplicateSerial, fmt::format("{} and Move", undo.GetAction(*duplicate).GetName())))
		{
			RecordRepeat(undo, repeat.Delta, repeat.Pivot);
		}
		else
		{
			m_Repeat.reset();
		}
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
		if (const std::optional<SnapHit>& hit = transform.GetSnapHit())
			ViewportSnap::DrawMarker(context, *hit, transform.GetSnapSource());
		// Turning and scaling follow the mouse around the pivot: a line from the pivot to it.
		if (pivot && transform.GetOperation() != GizmoOperation::Translate && ImGui::IsMousePosValid())
		{
			drawList->AddLine(ImVec2(pivot->x, pivot->y), ImGui::GetIO().MousePos, ImGui::GetColorU32(colors.TextSecondary),
				std::max(1.0f, fontSize * c_LineThicknessInFontSizes * 0.5f));
		}

		// The header strip across the image's top: what it does and by how much. Centered, and always clear of the view's name
		// and menu in the top left corner (drawn over the image after the tools): beside the label where the rest of the strip
		// holds the text, else on a line of its own below the label, so the operation and its axis are never covered.
		const float padding = std::round(fontSize * c_HeaderPaddingInFontSizes);
		const float lineHeight = ImGui::GetTextLineHeight();
		const float textWidth = ImGui::CalcTextSize(m_Header.c_str()).x;
		const float centered = std::round((min.x + max.x - textWidth) * 0.5f);
		const bool label = context.LabelMax.x > min.x && context.LabelMax.y > min.y;
		const float besideLabel = label ? context.LabelMax.x + padding * 2.0f : min.x + padding * 2.0f;
		float textX = std::max(besideLabel, centered);
		float textY = min.y + padding;
		if (label && textX + textWidth > max.x - padding * 2.0f)
		{
			textX = std::max(min.x + padding * 2.0f, centered);
			textY = context.LabelMax.y + padding;
		}
		const ImVec2 headerMax(max.x, textY + lineHeight + padding);
		drawList->AddRectFilled(min, headerMax, ImGui::GetColorU32(UI::WithAlpha(colors.Chrome, c_HeaderAlpha)));
		drawList->AddText(ImVec2(textX, textY), ImGui::GetColorU32(colors.Text), m_Header.c_str());
		UI::ItemProbe::RecordRect("Viewport.ModalHeaderText", ImVec2(textX, textY), ImVec2(textX + textWidth, textY + lineHeight));
		drawList->PopClipRect();
		UI::ItemProbe::RecordRect("Viewport.ModalHeader", min, headerMax, true, 0, m_Header);
		return false;
	}

}
