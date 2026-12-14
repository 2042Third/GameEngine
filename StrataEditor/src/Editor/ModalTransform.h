#pragma once

#include "Editor/TransformEdit.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <string>

namespace Strata
{

	class EditorContext;

	// The camera and image a modal transform reads the mouse through: the view's matrices (reversed-Z, as the renderer's) and
	// where its image is on the screen, in the units of the mouse positions given to it.
	struct ModalTransformView
	{
		glm::mat4 View = glm::mat4(1.0f);
		glm::mat4 Projection = glm::mat4(1.0f);
		bool Orthographic = false;
		glm::vec2 ImageMin = glm::vec2(0.0f);
		glm::vec2 ImageSize = glm::vec2(1.0f);
	};

	// The steps snapping rounds to (ViewportToolSettings' TranslateSnap, RotateSnap and ScaleSnap): world units, degrees and
	// scale factor. With Grid (SnapTarget::Grid), a snapped move puts the pivot on multiples of Translate along the world axes
	// it moves along (TransformEdit::SnapOffsetToGrid) instead of moving it by multiples; a move along the entity's own axis
	// still snaps in increments.
	struct ModalTransformSteps
	{
		float Translate = 0.5f;
		float Rotate = 15.0f;
		float Scale = 0.1f;
		bool Grid = false;
		// Snapped moves round to a step (the Snap To set holds Increment or Grid); off, they follow the mouse unless an element
		// is snapped to.
		bool Moves = true;
	};

	// Element snapping of a snapped modal move (ViewportToolSettings' element targets): where to look this update
	// (TransformDrag::FindSnapTarget; the request's point is the mouse in the view's image) and what lands there. A target
	// found wins over the step; the move keeps to the constraint (G X snaps along X only).
	struct ModalSnapElements
	{
		SnapRequest Request;
		SnapBase Base = SnapBase::Closest;
		bool AlignToSurface = false;
	};

	// What a modal transform is constrained to: nothing (Move follows the mouse in the view's plane, Rotate turns around the
	// view's axis, Scale scales evenly), one axis (X, Y or Z) or the plane that excludes one (Shift+X, Shift+Y, Shift+Z).
	enum class ModalConstraint : uint8_t
	{
		None = 0,
		Axis,
		Plane
	};

	// Which axes the X, Y and Z keys name. Strata's: its own (Y is up, +Z the front). Blender's: Blender's Z-up frame as glTF
	// export maps it, (x, y, z) to Strata's (x, z, -y): X is X, Y is Strata's -Z and Z is Strata's Y (up). The gizmo, the
	// Inspector and the drawn lines keep Strata's axes and colors either way; only the keys and the header's names change.
	enum class ModalAxisKeys : uint8_t
	{
		Strata = 0,
		Blender
	};

	// Blender's modal transform, without the UI: G, R or S starts moving, turning or scaling the selection with the mouse,
	// from where the mouse was, until confirmed or cancelled. X, Y or Z constrains it to that world axis (as ModalAxisKeys
	// names it), the same key again to the primary entity's own axis, a third time frees it; with Shift, to the plane that
	// excludes the axis. Typed digits,
	// a decimal point and a minus give the amount instead of the mouse (metres, degrees or a factor; Backspace takes them back;
	// without a constraint a typed move is along X). Snapping rounds the amount to the steps, precision makes the mouse ten
	// times slower from where it is. Rotation follows the mouse's signed angle around the pivot on the screen (whole turns
	// add up); scaling, the ratio of its distance from the pivot to the start's (negative past the pivot), along the
	// constraint's axes: the world's (a turned entity stretches along the world axis; TransformDelta::ScaleAlongFrame) or,
	// constrained locally, each entity's own; positions move from the pivot along them. The change is applied through a
	// TransformDrag: one undo step, cancelled exactly. The pivot (TransformPivot, or a given point) is read once, at the start.
	// Main thread only.
	class ModalTransform
	{
	public:
		// How far the trackball turns per unit of mouse movement (screen points), as Blender's does by default.
		static constexpr float c_TrackballDegreesPerPixel = 0.5f;

		// Starts on the context's selection: nullopt without a primary selection or for GizmoOperation::None and Resize. Nothing moves
		// until Update. `axisKeys` says which axes the keys of ConstrainAxis and ConstrainPlane name.
		static std::optional<ModalTransform> Begin(EditorContext& context, GizmoOperation operation, const ModalTransformView& view,
			const glm::vec2& mouse, const ModalTransformSteps& steps = {}, TransformPivot pivot = TransformPivot::ActiveElement,
			const std::optional<glm::vec3>& point = std::nullopt, ModalAxisKeys axisKeys = ModalAxisKeys::Strata);

		// The X, Y or Z key (0, 1, 2): the axis it names (GetAxisKeys), again the primary entity's own, a third time none. A key
		// of another axis starts over at its world axis. A key that names a negative Strata axis (Blender's Y, Strata's -Z)
		// moves and turns along it: G Y 2 moves 2 along Strata's -Z.
		void ConstrainAxis(uint32_t key);
		// Shift+X, Shift+Y or Shift+Z: the plane without the key's axis, cycled as ConstrainAxis cycles.
		void ConstrainPlane(uint32_t key);
		// R pressed again during a rotation (Blender's R R): the trackball, which turns about the view's horizontal and vertical
		// axes as the mouse moves across and up and down (c_TrackballDegreesPerPixel each), from where the rotation is, or the
		// rotation about one axis again. A constraint key leaves the trackball for that axis, from the mouse where it is (the
		// turn the mouse made meanwhile is dropped either way). Nothing for a move or a scale.
		void ToggleTrackball();
		bool IsTrackball() const { return m_Trackball; }
		// A typed character: a digit or a decimal point adds to the amount, a minus negates it. False for other characters (and
		// a second decimal point), which change nothing. Before a digit, a typed scale is 1 (so a lone minus mirrors); a typed
		// scale of 0 scales by 0.0001 instead, as Blender's does. False in the trackball, whose turns follow the mouse only.
		bool Type(char character);
		// Takes back the last typed character (then the minus); false when nothing was typed.
		bool Backspace();

		// Applies the amount for the mouse at `mouse` (or the typed one), rounded to the steps while `snap`; `precise` makes
		// the mouse's movement since the last Update count a tenth. While `snap`, a move with `elements` lands on the element
		// near the mouse instead when there is one (GetSnapHit). Writes nothing when the change is the one applied last.
		// Fails (changing nothing) where TransformDrag::Apply does, also when nothing changed (TransformDrag::CanApply).
		bool Update(EditorContext& context, const glm::vec2& mouse, bool snap, bool precise, std::string* outError = nullptr,
			const ModalSnapElements* elements = nullptr);
		// Keeps what was applied: one undo step.
		void Confirm(EditorContext& context);
		// Puts everything back exactly as it was (TransformDrag::Cancel).
		bool Cancel(EditorContext& context, std::string* outError = nullptr);

		GizmoOperation GetOperation() const { return m_Operation; }
		ModalConstraint GetConstraint() const { return m_Constraint; }
		ModalAxisKeys GetAxisKeys() const { return m_AxisKeys; }
		// The constrained axis (the plane's excluded one) as Strata names it, what the drawn line and its color show; meaningful
		// unless GetConstraint is None.
		uint32_t GetConstraintAxis() const { return m_Axis; }
		// The key that constrained it (0, 1, 2 for X, Y, Z), which names GetConstraintAxis through GetAxisKeys.
		uint32_t GetConstraintKey() const { return m_Key; }
		// Whether the constraint is along the primary entity's own axes (the key pressed twice).
		bool IsLocal() const { return m_Local; }
		// The world direction of an axis (0, 1, 2) in the constraint's space (the world's or the primary entity's).
		glm::vec3 GetAxisDirection(uint32_t axis) const;
		// Where the change turns and scales around, in the world.
		const glm::vec3& GetPivot() const { return m_Pivot; }
		// Something was typed: the amount is the typed one, not the mouse's.
		bool IsTyping() const { return !m_Typed.empty() || m_Negative; }
		// The header a person reads while it runs, e.g. "Move X: 2.5 m", "Rotate Local Z: 90°", "Scale XY: 0.5". With Strata's
		// keys the world's Y is named "Y (up)" and Z "Z (front)" (Strata is Y-up, Blender Z-up); with Blender's, a key that names
		// another Strata axis names both frames: "Move Z (up) = Strata Y: 2 m", "Rotate Y = Strata -Z: 90°".
		std::string GetHeader() const;
		// Changes whenever what GetHeader shows may have changed (the constraint, the typed text, the amount): a header is
		// built again only then.
		uint64_t GetVersion() const { return m_Version; }
		// The element the last update snapped onto (nullopt: none), and the point of the selection that landed on it, where it
		// was when the move started.
		const std::optional<SnapHit>& GetSnapHit() const { return m_SnapHit; }
		const glm::vec3& GetSnapSource() const { return m_SnapSource; }
		// The change it applied last.
		const TransformDelta& GetDelta() const { return m_Delta; }
		const TransformDrag& GetDrag() const { return m_Drag; }
	private:
		explicit ModalTransform(TransformDrag drag);

		// The Strata axis a key names and its sign (-1 where the key's axis is Strata's negative one).
		struct KeyAxis
		{
			uint32_t Axis = 0;
			float Sign = 1.0f;
		};

		void Cycle(ModalConstraint constraint, uint32_t key);
		KeyAxis MapKey(uint32_t key) const;
		// The world direction of the key's axis, signed, in the constraint's space.
		glm::vec3 GetKeyDirection(uint32_t key) const;
		// A move of `amount` along a key's world axis snapped so that the pivot lands on the grid (TransformEdit::SnapOffsetToGrid).
		float SnapToGridAlong(uint32_t key, float amount) const;
		// The key's axis as the header names it in Strata's frame ("Y", "-Z"; without the sign for a scale).
		std::string GetStrataAxisName(uint32_t key) const;
		std::optional<double> GetTypedValue() const;
		std::optional<glm::vec2> ToScreen(const glm::vec3& world) const;
		glm::vec3 GetTowardCamera() const;
		// The amount for the mouse (or the typed one): an offset, an angle in degrees or a factor, as the header shows them.
		void MeasureMouse(bool snap);
		void MeasureTyped(double value);
		// Lands the move on the element near the mouse (false when none is near: the move is measured as usual).
		bool SnapToElement(EditorContext& context, const ModalSnapElements& elements);
		TransformDelta MakeDelta() const;
	private:
		TransformDrag m_Drag;
		GizmoOperation m_Operation = GizmoOperation::Translate;
		ModalTransformView m_View;
		ModalTransformSteps m_Steps;
		glm::vec3 m_Pivot = glm::vec3(0.0f);
		glm::mat3 m_LocalAxes = glm::mat3(1.0f); // The primary entity's own axes at the start, normalized
		ModalAxisKeys m_AxisKeys = ModalAxisKeys::Strata;
		ModalConstraint m_Constraint = ModalConstraint::None;
		uint32_t m_Key = 0;  // The key that constrained it
		uint32_t m_Axis = 0; // The Strata axis it names
		bool m_Local = false;

		glm::vec2 m_StartMouse = glm::vec2(0.0f);
		glm::vec2 m_LastMouse = glm::vec2(0.0f);
		glm::vec2 m_Mouse = glm::vec2(0.0f); // Where the mouse counts: its movements added up, precise ones a tenth
		float m_ScreenAngle = 0.0f;          // Radians the mouse turned around the pivot, counter-clockwise on the screen
		glm::vec2 m_AngleMouse = glm::vec2(0.0f); // m_Mouse when m_ScreenAngle was last measured

		std::string m_Typed;
		bool m_Negative = false;

		// The amount: Move's world offset (with its amount along the axis, or along the plane's two axes), Rotate's degrees,
		// Scale's factor.
		glm::vec3 m_Offset = glm::vec3(0.0f);
		float m_Amount = 0.0f;
		glm::vec2 m_PlaneAmounts = glm::vec2(0.0f);
		// The trackball's turns about the view's vertical and horizontal axes, in degrees, and the mouse where it started.
		glm::vec2 m_TrackballAngles = glm::vec2(0.0f);
		glm::vec2 m_TrackballStart = glm::vec2(0.0f);
		bool m_Trackball = false;
		TransformDelta m_Delta;
		uint64_t m_Version = 0;

		std::optional<SnapHit> m_SnapHit;
		glm::vec3 m_SnapSource = glm::vec3(0.0f);
		glm::quat m_SnapRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f); // Align to Surface
	};

}
