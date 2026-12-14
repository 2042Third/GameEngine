#include "Editor/ModalTransform.h"

#include "Editor/EditorContext.h"

#include <Strata/Math/Ray.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/quaternion.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <locale>
#include <sstream>
#include <utility>

namespace Strata
{

	namespace
	{

		// Precision makes the mouse count this much of its movement.
		constexpr float c_PreciseMouseScale = 0.1f;
		// Closer to the pivot than this (screen units), the mouse gives no direction: rotation waits, scaling measures from here.
		constexpr float c_MinPivotDistance = 1.0f;
		// More typed characters than this are refused (no amount needs them).
		constexpr size_t c_MaxTypedLength = 24;
		// A typed scale of 0 scales by this much instead.
		constexpr double c_MinTypedScale = 0.0001;

		constexpr const char* c_AxisNames = "XYZ";

		glm::vec3 GetWorldAxis(uint32_t axis)
		{
			glm::vec3 direction(0.0f);
			direction[static_cast<int>(axis)] = 1.0f;
			return direction;
		}

		// The two axes of the plane that excludes `axis`, in order.
		std::pair<uint32_t, uint32_t> GetPlaneAxes(uint32_t axis)
		{
			switch (axis)
			{
				case 0:  return { 1, 2 };
				case 1:  return { 0, 2 };
				default: return { 0, 1 };
			}
		}

		float RoundToStep(float value, float step)
		{
			if (!(step > 0.0f))
				return value;
			return std::round(value / step) * step;
		}

		// An amount as the header shows it: at most three decimals, without trailing zeros.
		std::string FormatAmount(float value)
		{
			std::string text = fmt::format("{:.3f}", value);
			while (!text.empty() && text.back() == '0')
				text.pop_back();
			if (!text.empty() && text.back() == '.')
				text.pop_back();
			if (text == "-0" || text.empty())
				text = "0";
			return text;
		}

		// Where a ray meets the plane through `point` with normal `normal`; nothing when it runs along the plane or away.
		std::optional<glm::vec3> IntersectPlane(const Ray& ray, const glm::vec3& point, const glm::vec3& normal)
		{
			const float facing = glm::dot(ray.Direction, normal);
			if (std::abs(facing) < 1e-6f)
				return std::nullopt;
			const float distance = glm::dot(point - ray.Origin, normal) / facing;
			if (!std::isfinite(distance))
				return std::nullopt;
			return ray.GetPoint(distance);
		}

	}

	ModalTransform::ModalTransform(TransformDrag drag)
		: m_Drag(std::move(drag))
	{
	}

	std::optional<ModalTransform> ModalTransform::Begin(EditorContext& context, GizmoOperation operation, const ModalTransformView& view,
		const glm::vec2& mouse, const ModalTransformSteps& steps, TransformPivot pivot, const std::optional<glm::vec3>& point, ModalAxisKeys axisKeys)
	{
		std::optional<TransformDrag> drag = TransformDrag::Begin(context, operation, pivot, point);
		if (!drag)
			return std::nullopt;
		ModalTransform transform(std::move(*drag));
		transform.m_Operation = operation;
		transform.m_View = view;
		transform.m_Steps = steps;
		transform.m_AxisKeys = axisKeys;
		// A grab follows the mouse over the selection and snaps the selection, whatever the pivot (the cursor only turns and
		// scales).
		transform.m_Pivot = operation == GizmoOperation::Translate ? transform.m_Drag.GetMoveBase() : transform.m_Drag.GetCenter();
		const glm::mat4& start = transform.m_Drag.GetStartTransform();
		for (uint32_t axis = 0; axis < 3; axis++)
		{
			const glm::vec3 column(start[static_cast<int>(axis)]);
			const float length = glm::length(column);
			transform.m_LocalAxes[static_cast<int>(axis)] = length > 1e-8f && std::isfinite(length) ? column / length : GetWorldAxis(axis);
		}
		transform.m_StartMouse = mouse;
		transform.m_LastMouse = mouse;
		transform.m_Mouse = mouse;
		transform.m_AngleMouse = mouse;
		transform.m_Amount = operation == GizmoOperation::Scale ? 1.0f : 0.0f;
		return transform;
	}

	void ModalTransform::ToggleTrackball()
	{
		if (m_Operation != GizmoOperation::Rotate)
			return;
		m_Version++;
		m_Trackball = !m_Trackball;
		// Each way it goes on from the mouse where it is: the turn the other way made is dropped, as Blender's switch does.
		m_TrackballStart = m_Mouse;
		m_TrackballAngles = glm::vec2(0.0f);
		m_Constraint = ModalConstraint::None;
		m_Local = false;
		m_Typed.clear();
		m_Negative = false;
		m_ScreenAngle = 0.0f;
		m_AngleMouse = m_Mouse;
	}

	void ModalTransform::Cycle(ModalConstraint constraint, uint32_t key)
	{
		if (key > 2)
			return;
		m_Version++;
		if (m_Trackball)
		{
			// Out of the trackball as R leaves it: the turn about the axis starts from the mouse where it is, not from the angle
			// the mouse swept around the pivot meanwhile.
			m_Trackball = false;
			m_ScreenAngle = 0.0f;
			m_AngleMouse = m_Mouse;
		}
		if (m_Constraint == constraint && m_Key == key)
		{
			// World, then the entity's own axes, then free again.
			if (!m_Local)
			{
				m_Local = true;
			}
			else
			{
				m_Constraint = ModalConstraint::None;
				m_Local = false;
			}
			return;
		}
		m_Constraint = constraint;
		m_Key = key;
		m_Axis = MapKey(key).Axis;
		m_Local = false;
	}

	void ModalTransform::ConstrainAxis(uint32_t key)
	{
		Cycle(ModalConstraint::Axis, key);
	}

	void ModalTransform::ConstrainPlane(uint32_t key)
	{
		Cycle(ModalConstraint::Plane, key);
	}

	ModalTransform::KeyAxis ModalTransform::MapKey(uint32_t key) const
	{
		if (m_AxisKeys != ModalAxisKeys::Blender)
			return { key, 1.0f };
		// Blender's (x, y, z) is Strata's (x, z, -y), as glTF export maps it. The same holds for an entity's own axes.
		switch (key)
		{
			case 1:  return { 2, -1.0f };
			case 2:  return { 1, 1.0f };
			default: return { 0, 1.0f };
		}
	}

	glm::vec3 ModalTransform::GetKeyDirection(uint32_t key) const
	{
		const KeyAxis mapped = MapKey(key);
		return GetAxisDirection(mapped.Axis) * mapped.Sign;
	}

	float ModalTransform::SnapToGridAlong(uint32_t key, float amount) const
	{
		// The grid is the world's: snap the move along the Strata axis, then give it back along the key's direction.
		const KeyAxis mapped = MapKey(key);
		return mapped.Sign * TransformEdit::SnapOffsetToGrid(m_Pivot[static_cast<int>(mapped.Axis)], mapped.Sign * amount, m_Steps.Translate);
	}

	std::string ModalTransform::GetStrataAxisName(uint32_t key) const
	{
		const KeyAxis mapped = MapKey(key);
		// A scale along an axis is the same along its opposite: no sign.
		const bool negative = mapped.Sign < 0.0f && m_Operation != GizmoOperation::Scale;
		return std::string(negative ? "-" : "") + c_AxisNames[mapped.Axis];
	}

	bool ModalTransform::Type(char character)
	{
		// The trackball's two turns follow the mouse only.
		if (m_Trackball)
			return false;
		if (character == '-')
		{
			m_Negative = !m_Negative;
			m_Version++;
			return true;
		}
		if (m_Typed.size() >= c_MaxTypedLength)
			return false;
		if ((character >= '0' && character <= '9') || (character == '.' && m_Typed.find('.') == std::string::npos))
		{
			m_Typed.push_back(character);
			m_Version++;
			return true;
		}
		return false;
	}

	bool ModalTransform::Backspace()
	{
		if (!m_Typed.empty())
		{
			m_Typed.pop_back();
			m_Version++;
			return true;
		}
		if (m_Negative)
		{
			m_Negative = false;
			m_Version++;
			return true;
		}
		return false;
	}

	std::optional<double> ModalTransform::GetTypedValue() const
	{
		if (m_Typed.empty() && !m_Negative)
			return std::nullopt;
		// Without a digit yet (only a minus, or "."), a move or a turn is 0 and a scale 1, so a lone minus mirrors (Blender's
		// numeric input does the same).
		const bool scale = m_Operation == GizmoOperation::Scale;
		double value = scale ? 1.0 : 0.0;
		if (m_Typed.find_first_of("0123456789") != std::string::npos)
		{
			// Apple Clang 15's libc++ has no std::from_chars for floating point; a stream with the classic locale reads the
			// digits and the decimal point independent of the C locale ("5." and ".5" included).
			std::istringstream stream(m_Typed);
			stream.imbue(std::locale::classic());
			double parsed = 0.0;
			stream >> parsed;
			if (!stream.fail() && std::isfinite(parsed))
				value = parsed;
		}
		// A zero factor would flatten the selection beyond what scaling can bring back: the smallest factor instead.
		if (scale && value == 0.0)
			value = c_MinTypedScale;
		return m_Negative ? -value : value;
	}

	glm::vec3 ModalTransform::GetAxisDirection(uint32_t axis) const
	{
		if (axis > 2)
			return glm::vec3(0.0f);
		return m_Local ? m_LocalAxes[static_cast<int>(axis)] : GetWorldAxis(axis);
	}

	std::optional<glm::vec2> ModalTransform::ToScreen(const glm::vec3& world) const
	{
		const glm::vec4 clip = m_View.Projection * m_View.View * glm::vec4(world, 1.0f);
		if (!(clip.w > 1e-6f))
			return std::nullopt;
		const glm::vec2 ndc = glm::vec2(clip) / clip.w;
		return m_View.ImageMin + glm::vec2((ndc.x * 0.5f + 0.5f) * m_View.ImageSize.x, (0.5f - ndc.y * 0.5f) * m_View.ImageSize.y);
	}

	glm::vec3 ModalTransform::GetTowardCamera() const
	{
		const glm::mat4 cameraWorld = glm::inverse(m_View.View);
		const glm::vec3 backward = glm::normalize(glm::vec3(cameraWorld[2]));
		if (m_View.Orthographic)
			return backward;
		const glm::vec3 toCamera = glm::vec3(cameraWorld[3]) - m_Pivot;
		const float length = glm::length(toCamera);
		return length > 1e-6f ? toCamera / length : backward;
	}

	void ModalTransform::MeasureMouse(bool snap)
	{
		const glm::mat4 inverseViewProjection = glm::inverse(m_View.Projection * m_View.View);
		auto rayAt = [this, &inverseViewProjection](const glm::vec2& screen)
		{
			const glm::vec2 size = glm::max(m_View.ImageSize, glm::vec2(1.0f));
			const glm::vec2 ndc((screen.x - m_View.ImageMin.x) / size.x * 2.0f - 1.0f, 1.0f - (screen.y - m_View.ImageMin.y) / size.y * 2.0f);
			return Ray::FromNDC(ndc, inverseViewProjection);
		};

		switch (m_Operation)
		{
			case GizmoOperation::Translate:
			{
				const bool moveSnap = snap && m_Steps.Moves;
				if (m_Constraint == ModalConstraint::Axis)
				{
					// Along the axis as far as the mouse moved along the axis's line on the screen, per unit at the pivot.
					const glm::vec3 axis = GetKeyDirection(m_Key);
					const std::optional<glm::vec2> origin = ToScreen(m_Pivot);
					const std::optional<glm::vec2> tip = ToScreen(m_Pivot + axis);
					float amount = 0.0f;
					if (origin && tip)
					{
						const glm::vec2 unit = *tip - *origin;
						const float unitSquared = glm::dot(unit, unit);
						if (unitSquared > 1e-6f)
							amount = glm::dot(m_Mouse - m_StartMouse, unit) / unitSquared;
					}
					if (moveSnap && m_Steps.Grid && !m_Local)
						m_Amount = SnapToGridAlong(m_Key, amount);
					else
						m_Amount = moveSnap ? RoundToStep(amount, m_Steps.Translate) : amount;
					m_Offset = axis * m_Amount;
					break;
				}
				// In the view's plane through the pivot, or the constraint's plane: where the mouse's ray meets it, from where the
				// start's met it. A plane seen edge-on keeps the last offset.
				const glm::vec3 normal = m_Constraint == ModalConstraint::Plane ? GetAxisDirection(m_Axis) : GetTowardCamera();
				const std::optional<glm::vec3> from = IntersectPlane(rayAt(m_StartMouse), m_Pivot, normal);
				const std::optional<glm::vec3> to = IntersectPlane(rayAt(m_Mouse), m_Pivot, normal);
				if (!from || !to)
					break;
				glm::vec3 offset = *to - *from;
				if (m_Constraint == ModalConstraint::Plane)
				{
					// The plane's two axes as the keys name them (Blender's Shift+Z: its X and Y, Strata's X and -Z).
					const auto [first, second] = GetPlaneAxes(m_Key);
					m_PlaneAmounts = glm::vec2(glm::dot(offset, GetKeyDirection(first)), glm::dot(offset, GetKeyDirection(second)));
					if (moveSnap && m_Steps.Grid && !m_Local)
					{
						m_PlaneAmounts = glm::vec2(SnapToGridAlong(first, m_PlaneAmounts.x), SnapToGridAlong(second, m_PlaneAmounts.y));
					}
					else if (moveSnap)
					{
						m_PlaneAmounts = glm::vec2(RoundToStep(m_PlaneAmounts.x, m_Steps.Translate), RoundToStep(m_PlaneAmounts.y, m_Steps.Translate));
					}
					offset = GetKeyDirection(first) * m_PlaneAmounts.x + GetKeyDirection(second) * m_PlaneAmounts.y;
				}
				else if (moveSnap && m_Steps.Grid)
				{
					offset = TransformEdit::SnapOffsetToGrid(m_Pivot, offset, m_Steps.Translate);
				}
				else if (moveSnap)
				{
					offset = glm::vec3(RoundToStep(offset.x, m_Steps.Translate), RoundToStep(offset.y, m_Steps.Translate), RoundToStep(offset.z, m_Steps.Translate));
				}
				m_Offset = offset;
				break;
			}
			case GizmoOperation::Rotate:
			{
				if (m_Trackball)
				{
					// Across turns about the view's vertical axis, up and down about its horizontal one (the screen's Y points down).
					const glm::vec2 degrees = (m_Mouse - m_TrackballStart) * c_TrackballDegreesPerPixel;
					m_TrackballAngles = snap ? glm::vec2(RoundToStep(degrees.x, m_Steps.Rotate), RoundToStep(degrees.y, m_Steps.Rotate)) : degrees;
					break;
				}
				// The mouse's angle around the pivot turns the entities as it turns on the screen: around the view's axis, or
				// around the constraint's axis in the direction that matches the screen (the axis may point away).
				float degrees = glm::degrees(m_ScreenAngle);
				if (m_Constraint != ModalConstraint::None && glm::dot(GetKeyDirection(m_Key), GetTowardCamera()) < 0.0f)
					degrees = -degrees;
				m_Amount = snap ? RoundToStep(degrees, m_Steps.Rotate) : degrees;
				break;
			}
			case GizmoOperation::Scale:
			{
				const std::optional<glm::vec2> pivot = ToScreen(m_Pivot);
				if (!pivot)
					break;
				const glm::vec2 start = m_StartMouse - *pivot;
				const glm::vec2 now = m_Mouse - *pivot;
				float factor = glm::length(now) / std::max(glm::length(start), c_MinPivotDistance);
				// Past the pivot, the scale turns negative (a mirror), as Blender's does.
				if (glm::dot(start, now) < 0.0f)
					factor = -factor;
				m_Amount = snap ? RoundToStep(factor, m_Steps.Scale) : factor;
				break;
			}
			case GizmoOperation::None:
			case GizmoOperation::Resize:
			case GizmoOperation::Measure:
				break;
		}
	}

	bool ModalTransform::SnapToElement(EditorContext& context, const ModalSnapElements& elements)
	{
		const Ref<Scene>& scene = context.GetActiveScene();
		if (!scene)
			return false;
		const std::optional<SnapHit> hit = m_Drag.FindSnapTarget(*scene, elements.Request);
		if (!hit)
			return false;
		// Where the mouse would take the selection unsnapped: Closest chooses its point by it.
		MeasureMouse(false);
		SnapConstraint constraint;
		if (m_Constraint == ModalConstraint::Axis)
		{
			constraint.Axes[0] = GetKeyDirection(m_Key);
			constraint.Count = 1;
		}
		else if (m_Constraint == ModalConstraint::Plane)
		{
			const auto [first, second] = GetPlaneAxes(m_Key);
			constraint.Axes[0] = GetKeyDirection(first);
			constraint.Axes[1] = GetKeyDirection(second);
			constraint.Count = 2;
		}
		const SnapMove move = m_Drag.ResolveSnap(*scene, *hit, m_Offset, constraint, elements.Base, elements.AlignToSurface);
		m_Offset = move.Translation;
		m_SnapRotation = move.Rotation;
		m_SnapHit = hit;
		m_SnapSource = move.Source;
		// The header shows the snapped amounts.
		if (m_Constraint == ModalConstraint::Axis)
		{
			m_Amount = glm::dot(m_Offset, constraint.Axes[0]);
		}
		else if (m_Constraint == ModalConstraint::Plane)
		{
			const auto [first, second] = GetPlaneAxes(m_Key);
			m_PlaneAmounts = glm::vec2(glm::dot(m_Offset, GetKeyDirection(first)), glm::dot(m_Offset, GetKeyDirection(second)));
		}
		return true;
	}

	void ModalTransform::MeasureTyped(double value)
	{
		const float amount = static_cast<float>(value);
		m_Amount = amount;
		if (m_Operation != GizmoOperation::Translate)
			return;
		switch (m_Constraint)
		{
			case ModalConstraint::None:
				// Blender types a free move's amount along X.
				m_Offset = GetWorldAxis(0) * amount;
				break;
			case ModalConstraint::Axis:
				m_Offset = GetKeyDirection(m_Key) * amount;
				break;
			case ModalConstraint::Plane:
				m_PlaneAmounts = glm::vec2(amount, 0.0f);
				m_Offset = GetKeyDirection(GetPlaneAxes(m_Key).first) * amount;
				break;
		}
	}

	TransformDelta ModalTransform::MakeDelta() const
	{
		TransformDelta delta;
		switch (m_Operation)
		{
			case GizmoOperation::Translate:
				delta.Translation = m_Offset;
				delta.Rotation = m_SnapRotation;
				break;
			case GizmoOperation::Rotate:
			{
				if (m_Trackball)
				{
					// The view's own axes: dragging right turns what faces the camera to the right, dragging down turns it down.
					const glm::mat4 cameraWorld = glm::inverse(m_View.View);
					const glm::vec3 right = glm::normalize(glm::vec3(cameraWorld[0]));
					const glm::vec3 up = glm::normalize(glm::vec3(cameraWorld[1]));
					if (m_TrackballAngles != glm::vec2(0.0f))
						delta.Rotation = glm::angleAxis(glm::radians(m_TrackballAngles.y), right) * glm::angleAxis(glm::radians(m_TrackballAngles.x), up);
					break;
				}
				const glm::vec3 axis = m_Constraint == ModalConstraint::None ? GetTowardCamera() : GetKeyDirection(m_Key);
				if (m_Amount != 0.0f)
					delta.Rotation = glm::angleAxis(glm::radians(m_Amount), axis);
				break;
			}
			case GizmoOperation::Scale:
				// Positions move from the pivot along the constraint's axes: the entity's own when constrained locally, each
				// entity then scaling along its own axes. Along the world's axes, a turned entity stretches along the world axis
				// too, whichever of its own axes lies along it.
				delta.ScaleAlongFrame = !m_Local;
				if (m_Local)
				{
					// A mirrored entity's axes are a reflection, no rotation: the same lines with one axis turned around are.
					glm::mat3 axes = m_LocalAxes;
					if (glm::determinant(axes) < 0.0f)
						axes[0] = -axes[0];
					delta.ScaleFrame = glm::normalize(glm::quat_cast(axes));
				}
				switch (m_Constraint)
				{
					case ModalConstraint::None:
						delta.Scale = glm::vec3(m_Amount);
						break;
					case ModalConstraint::Axis:
						delta.Scale[static_cast<int>(m_Axis)] = m_Amount;
						break;
					case ModalConstraint::Plane:
					{
						// The plane without the constrained Strata axis: the same two axes whichever keys name them.
						const auto [first, second] = GetPlaneAxes(m_Axis);
						delta.Scale[static_cast<int>(first)] = m_Amount;
						delta.Scale[static_cast<int>(second)] = m_Amount;
						break;
					}
				}
				break;
			case GizmoOperation::None:
			case GizmoOperation::Resize:
			case GizmoOperation::Measure:
				break;
		}
		return delta;
	}

	bool ModalTransform::Update(EditorContext& context, const glm::vec2& mouse, bool snap, bool precise, std::string* outError,
		const ModalSnapElements* elements)
	{
		m_Mouse += (mouse - m_LastMouse) * (precise ? c_PreciseMouseScale : 1.0f);
		m_LastMouse = mouse;

		// The angle adds up every update, also while typing, so whole turns count and a later return to the mouse does not jump.
		if (m_Operation == GizmoOperation::Rotate)
		{
			if (const std::optional<glm::vec2> pivot = ToScreen(m_Pivot))
			{
				const glm::vec2 from = m_AngleMouse - *pivot;
				const glm::vec2 to = m_Mouse - *pivot;
				if (glm::length(to) >= c_MinPivotDistance)
				{
					if (glm::length(from) >= c_MinPivotDistance)
					{
						// Counter-clockwise on the screen is positive: the screen's Y points down.
						const glm::vec2 a(from.x, -from.y);
						const glm::vec2 b(to.x, -to.y);
						m_ScreenAngle += std::atan2(a.x * b.y - a.y * b.x, glm::dot(a, b));
					}
					m_AngleMouse = m_Mouse;
				}
			}
		}

		const glm::vec3 offset = m_Offset;
		const float amount = m_Amount;
		const glm::vec2 planeAmounts = m_PlaneAmounts;
		const glm::vec2 trackballAngles = m_TrackballAngles;
		// What snapped before this frame, as a flag and a target: GCC 14's -O3 takes an optional<SnapTarget> compared below for
		// one read uninitialized (-Wmaybe-uninitialized).
		const bool wasSnapped = m_SnapHit.has_value();
		const SnapTarget snappedTo = wasSnapped ? m_SnapHit->Target : SnapTarget::Increment;
		m_SnapHit.reset();
		m_SnapRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		if (m_Trackball)
			MeasureMouse(snap);
		else if (const std::optional<double> typed = GetTypedValue())
			MeasureTyped(*typed);
		else if (!(snap && elements && m_Operation == GizmoOperation::Translate && SnapToElement(context, *elements)))
			MeasureMouse(snap);
		const bool snapChanged = m_SnapHit.has_value() != wasSnapped || (wasSnapped && m_SnapHit->Target != snappedTo);
		if (m_Offset != offset || m_Amount != amount || m_PlaneAmounts != planeAmounts || m_TrackballAngles != trackballAngles
			|| snapChanged)
			m_Version++;

		// A frame that changes nothing (the mouse still, nothing typed) writes nothing: no scene edit, no transform change the
		// views and physics would follow. The drag is still checked, so a selection changed under it ends it at once.
		const TransformDelta delta = MakeDelta();
		if (delta.IsSameChange(m_Delta))
			return m_Drag.CanApply(context, outError);
		if (!m_Drag.Apply(context, delta, outError))
			return false;
		m_Delta = delta;
		return true;
	}

	void ModalTransform::Confirm(EditorContext& context)
	{
		m_Drag.End(context);
	}

	bool ModalTransform::Cancel(EditorContext& context, std::string* outError)
	{
		return m_Drag.Cancel(context, outError);
	}

	std::string ModalTransform::GetHeader() const
	{
		const char* name = "Move";
		const char* unit = " m";
		if (m_Operation == GizmoOperation::Rotate)
		{
			name = "Rotate";
			unit = "\xc2\xb0"; // Degree sign
		}
		else if (m_Operation == GizmoOperation::Scale)
		{
			name = "Scale";
			unit = "";
		}

		std::string label;
		const char* space = m_Local ? " Local " : " ";
		switch (m_Constraint)
		{
			case ModalConstraint::None:
				// A typed free move goes along X.
				if (IsTyping() && m_Operation == GizmoOperation::Translate)
					label = " X";
				break;
			case ModalConstraint::Axis:
				label = std::string(space) + c_AxisNames[m_Key];
				if (m_AxisKeys == ModalAxisKeys::Blender)
				{
					// The keys name Blender's axes: where Strata names the axis otherwise, the header names both frames before Enter,
					// so the Inspector's numbers and the gizmo's colors (Strata's) never contradict it. X is the same in both.
					if (!m_Local && m_Key == 2)
						label += " (up)";
					if (MapKey(m_Key).Axis != m_Key)
						label += fmt::format(" = Strata{}{}", space, GetStrataAxisName(m_Key));
				}
				// Strata's up is Y and its Z points to the front (Blender's are Z and -Y): the header names both world axes before
				// Enter, where hands used to Blender's G Z or R Z look for it. X is the same in both.
				else if (!m_Local && m_Key == 1)
				{
					label += " (up)";
				}
				else if (!m_Local && m_Key == 2)
				{
					label += " (front)";
				}
				break;
			case ModalConstraint::Plane:
			{
				const auto [first, second] = GetPlaneAxes(m_Key);
				label = std::string(space) + c_AxisNames[first] + c_AxisNames[second];
				if (m_AxisKeys == ModalAxisKeys::Blender && (MapKey(first).Axis != first || MapKey(second).Axis != second))
					label += fmt::format(" = Strata{}{} and {}", space, GetStrataAxisName(first), GetStrataAxisName(second));
				break;
			}
		}

		if (m_Trackball)
			return fmt::format("Trackball (the mouse turns it): {}{}, {}{}", FormatAmount(m_TrackballAngles.x), unit, FormatAmount(m_TrackballAngles.y), unit);
		std::string value;
		if (IsTyping())
			value = (m_Negative ? "-" : "") + (m_Typed.empty() ? std::string(m_Operation == GizmoOperation::Scale ? "1" : "0") : m_Typed);
		else if (m_Operation == GizmoOperation::Translate && m_Constraint == ModalConstraint::None && m_AxisKeys == ModalAxisKeys::Blender)
		{
			// Hands used to Blender read a bare triple as its X, Y, Z (Z up): the numbers are the Inspector's, so they say whose.
			value = fmt::format("Strata X {}, Y (up) {}, Z {}", FormatAmount(m_Offset.x), FormatAmount(m_Offset.y), FormatAmount(m_Offset.z));
		}
		else if (m_Operation == GizmoOperation::Translate && m_Constraint == ModalConstraint::None)
		{
			value = fmt::format("{}, {}, {}", FormatAmount(m_Offset.x), FormatAmount(m_Offset.y), FormatAmount(m_Offset.z));
		}
		else if (m_Operation == GizmoOperation::Translate && m_Constraint == ModalConstraint::Plane)
			value = fmt::format("{}, {}", FormatAmount(m_PlaneAmounts.x), FormatAmount(m_PlaneAmounts.y));
		else
			value = FormatAmount(m_Amount);
		if (m_SnapHit)
			return fmt::format("{}{}: {}{} | {}", name, label, value, unit, GetSnapTargetReadout(m_SnapHit->Target));
		return fmt::format("{}{}: {}{}", name, label, value, unit);
	}

}
