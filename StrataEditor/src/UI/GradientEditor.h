#pragma once

#include "UI/CurveEditor.h"

#include <Strata/Math/ColorGradient.h>

#include <imgui.h>

#include <cstdint>
#include <string_view>

namespace Strata
{

	class Scene;

	namespace UI
	{

		// A gradient as a bar over a checkerboard (alpha shows), as a button: true when clicked. The probe records it under
		// `probeKey` with its stop counts ("3 colors, 2 alphas").
		bool GradientBar(const char* id, const ColorGradient& gradient, const ImVec2& size, std::string_view probeKey);

		// Edits a ColorGradient as Unity's and Blender's color ramps do: the bar with its alpha stops above it and its color
		// stops below it; a stop is selected by a click and moved by dragging it, the keymap's curve actions add one (Ctrl+click
		// on a row, at the color or alpha the gradient has there) and delete the selected one (a gradient keeps one of each),
		// while the mouse is over the bar and no field takes typing; a line under the bar says how, and the selected stop's
		// position, color (a picker) or alpha are fields under it. Sizes follow the font, colors the theme. Main thread only.
		class GradientEditor
		{
		public:
			// Draws the editor at the cursor across the width left and edits `gradient` in place. `scene` serves the property
			// widgets. The bar is recorded under `probeKey`, the stops under "<probeKey>.Color<i>" and "<probeKey>.Alpha<i>", the
			// selected stop's fields under "<probeKey>.Position", "<probeKey>.Color" and "<probeKey>.Alpha", the hint under
			// "<probeKey>.Hint".
			ValueEditResult Draw(const char* id, ColorGradient& gradient, Scene& scene, std::string_view probeKey);

			void ClearSelection();

		private:
			enum class StopKind : uint8_t
			{
				None = 0,
				Color,
				Alpha
			};

		private:
			StopKind m_SelectedKind = StopKind::None;
			int32_t m_Selected = -1;
			bool m_Dragging = false;
			bool m_Dragged = false;
		};

	}

}
