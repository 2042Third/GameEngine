#pragma once

#include "Editor/ModalTransform.h"
#include "Editor/ViewportToolSettings.h"
#include "Panels/ViewportTool.h"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>

namespace Strata
{

	class EditorContext;
	class UndoStack;

	// Blender's modal transform in a Scene view (Editor/ModalTransform with its keys and drawing): with the mouse over the
	// view, G, R or S (viewport.modalMove, modalRotate, modalScale; the Blender preset's) starts moving, turning or scaling
	// the selection from where the mouse is, and Shift+D (viewport.duplicateMove) duplicates it (entity.duplicate) and moves
	// the copy. While it runs it owns the view's mouse and keys: X, Y, Z and Shift+X, Y, Z constrain it (transform.axis*,
	// transform.plane*; Blender's Z-up axes unless the Editor.Keymap preference's BlenderAxisKeys is off), typed digits, a decimal point and a minus give the amount (Backspace: transform.erase), Ctrl inverts
	// snapping (viewport.snapInvert; a move snaps onto the element near the mouse when the Snap To set holds one, drawing a
	// marker on it: ViewportSnap), Shift makes the mouse precise (transform.precise), Enter or a left press confirms it
	// (viewport.confirmOperation) and Esc or a right press cancels it (viewport.cancelOperation). Where the platform can place
	// the cursor (ImGuiBackendFlags_HasSetMousePos), a move wraps it around the view's edges; positions the system reports from
	// before a wrap took effect are no jump. It draws the constraint's line in its axis color and a header strip across the top
	// of the image ("Move X: 2.5 m"; probe "Viewport.ModalHeader"). Alt+G, Alt+R and Alt+S (viewport.clearTranslation,
	// clearRotation, clearScale) clear the selection's position, rotation and scale in one component.set. Shift+R
	// (viewport.repeatLast, Blender's Repeat Last) duplicates the selection again and moves the copies as the last confirmed
	// Shift+D moved, one undo step each, while the history still ends with that step (any other edit, an undo or a redo ends
	// it). Main thread only.
	class ViewportModalTool : public ViewportTool
	{
	public:
		ViewportToolInput HandleInput(const ViewportToolContext& context) override;
		bool Draw(const ViewportToolContext& context) override;
		bool IsActive() const override { return m_Transform.has_value(); }
		// Ends a running transform as it is (one undo step).
		void Reset(EditorContext& context) override;

		// The running transform's header, empty while none runs.
		const std::string& GetHeader() const { return m_Header; }
		const std::optional<ModalTransform>& GetTransform() const { return m_Transform; }
	private:
		void Start(const ViewportToolContext& context, GizmoOperation operation);
		ViewportToolInput Run(const ViewportToolContext& context);
		void Finish(EditorContext& context, bool confirm);
		void Clear(const ViewportToolContext& context, const char* property, const nlohmann::json& value);
		void RepeatLast(const ViewportToolContext& context);
		// Remembers the latest undo step as a duplicate and move by `delta`, for RepeatLast.
		void RecordRepeat(const UndoStack& undo, const TransformDelta& delta, TransformPivot pivot);
	private:
		// A wrap of the cursor around the view's edges: where it was and where it was sent.
		struct CursorWarp
		{
			glm::vec2 From = glm::vec2(0.0f);
			glm::vec2 To = glm::vec2(0.0f);
		};

		std::optional<ModalTransform> m_Transform;
		glm::vec2 m_Mouse = glm::vec2(0.0f);     // Where the mouse counts: its start and its movements, wraps not counted
		glm::vec2 m_LastMouse = glm::vec2(0.0f); // The mouse's last valid position, the next movement's start
		std::optional<CursorWarp> m_Warp;        // A wrap the mouse's positions have not shown yet
		std::string m_Header;
		// What m_Header was built from: the transform's version and the snap step shown.
		uint64_t m_HeaderVersion = 0;
		bool m_HeaderSnap = false;
		float m_HeaderSnapStep = 0.0f;
		SnapTargets m_HeaderSnapTo;
		// A duplicate and move (Shift+D): the duplicate's undo step and the steps recorded when the move began, so that a
		// confirmed move joins it as one step (0: the move did not start with a duplicate).
		uint64_t m_DuplicateSerial = 0;
		uint64_t m_DuplicateStepCount = 0;
		// The last confirmed duplicate and move, which Shift+R repeats: its move, and the undo step and record count it left
		// (the history must still end there).
		struct Repeat
		{
			TransformDelta Delta;
			TransformPivot Pivot = TransformPivot::Median;
			uint64_t Serial = 0;
			uint64_t RecordCount = 0;
		};
		std::optional<Repeat> m_Repeat;
	};

}
