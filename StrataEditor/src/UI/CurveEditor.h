// Derived from Esoterica (MIT, c99a946): Code/Base/Imgui/ImguiCurveEditor.h and ImguiCurveEditor.cpp
#pragma once

#include <Strata/Math/FloatCurve.h>

#include <imgui.h>

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

namespace Strata
{
	class Scene;
}

namespace Strata::UI
{

	// The display color (RGB in [0, 1]) a curve's value stands for (a temperature's blackbody color), drawn as a strip under
	// the curve along its parameter.
	using CurveValueColor = std::function<glm::vec3(float value)>;

	// What an editing widget of the effect editor did this frame (PropertyEditResult's two flags): Changed while a drag moves
	// the value (the caller previews it), Finished when an edit ends (a drag released, a click, a menu choice: the caller saves
	// it, one undo step).
	struct ValueEditResult
	{
		bool Changed = false;
		bool Finished = false;

		ValueEditResult& operator|=(const ValueEditResult& other)
		{
			Changed |= other.Changed;
			Finished |= other.Finished;
			return *this;
		}
	};

	// Shapes a curve can start from (the curve editor's Presets menu).
	enum class CurvePreset : uint8_t
	{
		LinearUp = 0,
		LinearDown,
		EaseIn,
		EaseOut,
		EaseInOut,
		Bell,
		Count
	};

	// "Linear Up", "Linear Down", "Ease In", "Ease Out", "Ease In Out", "Bell".
	const char* GetCurvePresetName(CurvePreset preset);
	// The preset over the parameters [0, 1] from `low` to `high` (Bell: low at both ends, high in the middle).
	FloatCurve MakeCurvePreset(CurvePreset preset, float low, float high);

	// A small picture of curves over [0, 1] with their value range framed (the second curve of a range dimmer), as a button:
	// true when clicked. With `valueColor`, a strip along its bottom shows the first curve's colors. The probe records it under
	// `probeKey` with the curves' summary ("2 points, 0 to 1").
	bool MiniCurve(const char* id, std::span<const FloatCurve* const> curves, const ImVec2& size, std::string_view probeKey,
		const CurveValueColor& valueColor = {});

	// Edits a FloatCurve on a canvas, as Esoterica's curve editor does (and Blender's Graph Editor): points are dragged
	// (their parameter and value), tangent handles are dragged (their slope, Free or Locked), the keymap's curve actions add
	// a point (Ctrl+click), delete the selected one, frame the curve, pan (middle drag) and zoom (the wheel; Ctrl only the
	// time, Alt only the values), and the context menu sets presets, the tangent mode and straight tangents. Under the canvas
	// the selected point's time and value are fields to type into, and a line says how to edit (with the keymap's chords).
	// Keys act while the mouse is over the canvas and no text field takes typing. Sizes follow the font, colors the theme.
	// The view is the editor's: one editor edits one curve at a time (RequestFrame when another is shown). Main thread only.
	class CurveEditor
	{
	public:
		struct Options
		{
			// Values are kept in [Min, Max] when Max > Min (the field's range), parameters in [ParameterMin, ParameterMax].
			float Min = 0.0f;
			float Max = 0.0f;
			float ParameterMin = 0.0f;
			float ParameterMax = 1.0f;
			// The values' unit ("K", "m/s"): the value axis's labels and the value field say it.
			std::string_view Unit;
			// Draws a strip of the curve's colors along the canvas's bottom (a temperature's blackbody colors).
			CurveValueColor ValueColor;
			// The canvas is recorded under it (with its points and the view: "2 points, time 0 to 1, values 0 to 10"), its
			// points under "<ProbeKey>.Point<i>", their tangent handles under "<ProbeKey>.In<i>" and "<ProbeKey>.Out<i>", the
			// selected point's fields under "<ProbeKey>.Time" and "<ProbeKey>.Value", the hint under "<ProbeKey>.Hint". Empty:
			// nothing is recorded.
			std::string_view ProbeKey;
		};

		// Draws the canvas at the cursor (`canvasRequest`, the space left when a component is 0) and edits `curve` in place.
		// `scene` serves the point's property widgets.
		ValueEditResult Draw(const char* id, FloatCurve& curve, const ImVec2& canvasRequest, const Options& options, Scene& scene);

		// Frames the curve the next time it is drawn.
		void RequestFrame() { m_FrameRequested = true; }
		// The selected point, or -1.
		int32_t GetSelectedPoint() const { return m_Selected; }

	private:
		enum class DragKind : uint8_t
		{
			None = 0,
			Point,
			InTangent,
			OutTangent
		};

		struct Canvas
		{
			ImVec2 Min;
			ImVec2 Max;
		};

		void Frame(const FloatCurve& curve, const Options& options);
		ImVec2 ToScreen(const Canvas& canvas, float parameter, float value) const;
		glm::vec2 ToCurve(const Canvas& canvas, const ImVec2& screen) const;
		ImVec2 GetTangentHandle(const Canvas& canvas, const FloatCurve& curve, uint32_t index, bool out) const;
		void DrawGrid(ImDrawList* drawList, const Canvas& canvas, std::string_view unit) const;
		ValueEditResult DrawContextMenu(FloatCurve& curve, const Options& options);

	private:
		glm::vec2 m_ViewBegin = glm::vec2(0.0f);
		glm::vec2 m_ViewEnd = glm::vec2(1.0f);
		bool m_FrameRequested = true;
		int32_t m_Selected = -1;
		DragKind m_Drag = DragKind::None;
		bool m_Dragged = false; // The drag moved its handle (a click alone edits nothing)
		bool m_Panning = false;
		glm::vec2 m_MenuPosition = glm::vec2(0.0f); // Where the context menu opened, in curve units: Add Point puts it there
	};

}
