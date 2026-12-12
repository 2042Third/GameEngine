#include "stpch.h"
#include "Strata/Math/ColorGradient.h"

#include <algorithm>
#include <cmath>

namespace Strata
{

	namespace
	{

		// Linear interpolation between the stops around `position`, holding the ends; stops are sorted.
		template<typename Stop, typename Value, typename Get>
		Value EvaluateStops(const std::vector<Stop>& stops, float position, Value fallback, Get get)
		{
			if (stops.empty())
				return fallback;
			if (!std::isfinite(position) || position <= stops.front().Position)
				return get(stops.front());
			if (position >= stops.back().Position)
				return get(stops.back());
			const auto next = std::upper_bound(stops.begin(), stops.end(), position, [](float value, const Stop& stop) { return value < stop.Position; });
			const Stop& b = *next;
			const Stop& a = *(next - 1);
			const float length = b.Position - a.Position;
			// Stops at one position make a hard edge: the later stop's value from there on.
			if (!(length > 0.0f))
				return get(b);
			const float t = (position - a.Position) / length;
			return get(a) + (get(b) - get(a)) * t;
		}

		template<typename Stop>
		void SortStops(std::vector<Stop>& stops)
		{
			std::stable_sort(stops.begin(), stops.end(), [](const Stop& a, const Stop& b) { return a.Position < b.Position; });
		}

	}

	ColorGradient::ColorGradient(std::vector<ColorStop> colors, std::vector<AlphaStop> alphas)
		: m_Colors(std::move(colors)), m_Alphas(std::move(alphas))
	{
		SortStops(m_Colors);
		SortStops(m_Alphas);
	}

	ColorGradient ColorGradient::Constant(const glm::vec4& color)
	{
		return ColorGradient({ ColorStop { 0.0f, glm::vec3(color) } }, { AlphaStop { 0.0f, color.a } });
	}

	void ColorGradient::SetColorStops(std::vector<ColorStop> stops)
	{
		m_Colors = std::move(stops);
		SortStops(m_Colors);
	}

	void ColorGradient::SetAlphaStops(std::vector<AlphaStop> stops)
	{
		m_Alphas = std::move(stops);
		SortStops(m_Alphas);
	}

	glm::vec3 ColorGradient::EvaluateColor(float position) const
	{
		return EvaluateStops(m_Colors, position, glm::vec3(1.0f), [](const ColorStop& stop) { return stop.Color; });
	}

	float ColorGradient::EvaluateAlpha(float position) const
	{
		return EvaluateStops(m_Alphas, position, 1.0f, [](const AlphaStop& stop) { return stop.Alpha; });
	}

	glm::vec4 ColorGradient::Evaluate(float position) const
	{
		return glm::vec4(EvaluateColor(position), EvaluateAlpha(position));
	}

	void ColorGradient::Sample(std::span<glm::vec4> outSamples) const
	{
		const size_t count = outSamples.size();
		for (size_t sample = 0; sample < count; sample++)
		{
			const float position = count > 1 ? static_cast<float>(sample) / static_cast<float>(count - 1) : 0.0f;
			outSamples[sample] = Evaluate(position);
		}
	}

}
