#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace Strata
{

	// A color that changes along a parameter in [0, 1] (a particle's age): color stops in linear RGB and, apart from them,
	// alpha stops, each interpolated linearly between its neighbors and held beyond the first and last (Unity's gradients
	// keep colors and alphas apart the same way, so a fade does not need a color at every alpha). Without color stops the
	// color is white; without alpha stops the alpha is 1. Stops are kept sorted by position.
	class ColorGradient
	{
	public:
		struct ColorStop
		{
			float Position = 0.0f;              // In [0, 1]
			glm::vec3 Color = glm::vec3(1.0f);  // Linear RGB

			bool operator==(const ColorStop&) const = default;
		};

		struct AlphaStop
		{
			float Position = 0.0f; // In [0, 1]
			float Alpha = 1.0f;

			bool operator==(const AlphaStop&) const = default;
		};

		// The most stops of each kind a gradient holds (documents refuse more).
		static constexpr uint32_t c_MaxStops = 32;

		ColorGradient() = default;
		// The stops, each kind sorted by position (stops at equal positions keep their order: a hard edge).
		ColorGradient(std::vector<ColorStop> colors, std::vector<AlphaStop> alphas);
		// One color everywhere.
		static ColorGradient Constant(const glm::vec4& color);

		const std::vector<ColorStop>& GetColorStops() const { return m_Colors; }
		const std::vector<AlphaStop>& GetAlphaStops() const { return m_Alphas; }
		void SetColorStops(std::vector<ColorStop> stops);
		void SetAlphaStops(std::vector<AlphaStop> stops);

		// Linear RGB and alpha at `position` (not finite: the first stops' values).
		glm::vec4 Evaluate(float position) const;
		glm::vec3 EvaluateColor(float position) const;
		float EvaluateAlpha(float position) const;
		// The values at outSamples.size() evenly spaced positions from 0 to 1, both included (one sample: 0).
		void Sample(std::span<glm::vec4> outSamples) const;

		bool operator==(const ColorGradient&) const = default;

	private:
		std::vector<ColorStop> m_Colors;
		std::vector<AlphaStop> m_Alphas;
	};

}
