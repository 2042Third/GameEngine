#pragma once

#include "Editor/ModalTransform.h"
#include "Panels/ViewportTool.h"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <optional>
#include <string>

namespace Strata
{

	class EditorContext;

	// Blender's modal transform in a Scene view (Editor/ModalTransform with its keys and drawing): with the mouse over the
	// view, G, R or S (viewport.modalMove, modalRotate, modalScale; the Blender preset's) starts moving, turning or scaling
	// the selection from where the mouse is, and Shift+D (viewport.duplicateMove) duplicates it (entity.duplicate) and moves
	// the copy. While it runs it owns the view's mouse and keys: X, Y, Z and Shift+X, Y, Z constrain it (transform.axis*,
	// transform.plane*), typed digits, a decimal point and a minus give the amount (Backspace: transform.erase), Ctrl inverts
	// snapping (viewport.snapInvert), Shift makes the mouse precise (transform.precise), Enter or a left press confirms it
	// (viewport.confirmOperation) and Esc or a right press cancels it (viewport.cancelOperation). A move wraps the mouse
	// around the view's edges. It draws the constraint's line in its axis color and a header strip across the top of the
	// image ("Move X: 2.5 m"; probe "Viewport.ModalHeader"). Alt+G, Alt+R and Alt+S (viewport.clearTranslation,
	// clearRotation, clearScale) clear the selection's position, rotation and scale in one component.set. Main thread only.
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
	private:
		std::optional<ModalTransform> m_Transform;
		glm::vec2 m_WrapOffset = glm::vec2(0.0f); // What the mouse's wraps around the view took away from its position
		glm::vec2 m_LastMouse = glm::vec2(0.0f);  // The mouse's last valid position: where it counts while it is outside the window
		std::string m_Header;
	};

}
