// Derived from Esoterica (MIT, c99a946): Code/Base/Math/FloatCurve.h, FloatCurve.cpp and Curves.h (CubicHermite::GetPoint)
#include "stpch.h"
#include "Strata/Math/FloatCurve.h"

#include "Strata/Core/Assert.h"

#include <algorithm>
#include <cmath>

namespace Strata
{

	FloatCurve::FloatCurve(std::vector<Point> points)
		: m_Points(std::move(points))
	{
		SortPoints();
	}

	FloatCurve FloatCurve::Constant(float value)
	{
		return FloatCurve({ Point { 0.0f, value, 0.0f, 0.0f, TangentMode::Free } });
	}

	FloatCurve FloatCurve::Linear(std::span<const glm::vec2> points)
	{
		std::vector<Point> curvePoints;
		curvePoints.reserve(points.size());
		for (const glm::vec2& point : points)
			curvePoints.push_back(Point { point.x, point.y, 0.0f, 0.0f, TangentMode::Free });
		FloatCurve curve(std::move(curvePoints));
		MakeLinearTangents(curve.m_Points);
		return curve;
	}

	const FloatCurve::Point& FloatCurve::GetPoint(uint32_t index) const
	{
		ST_CORE_ASSERT(index < m_Points.size(), "FloatCurve::GetPoint: point {} of {}", index, m_Points.size());
		return m_Points[index];
	}

	glm::vec2 FloatCurve::GetParameterRange() const
	{
		if (m_Points.empty())
			return glm::vec2(0.0f);
		// Sorted: the first and the last point.
		return glm::vec2(m_Points.front().Parameter, m_Points.back().Parameter);
	}

	glm::vec2 FloatCurve::GetValueRange(uint32_t samples) const
	{
		if (m_Points.empty())
			return glm::vec2(0.0f);
		glm::vec2 range(m_Points.front().Value);
		for (const Point& point : m_Points)
			range = glm::vec2(std::min(range.x, point.Value), std::max(range.y, point.Value));
		const glm::vec2 parameters = GetParameterRange();
		for (uint32_t sample = 0; sample < samples; sample++)
		{
			const float t = samples > 1 ? static_cast<float>(sample) / static_cast<float>(samples - 1) : 0.0f;
			const float value = Evaluate(parameters.x + (parameters.y - parameters.x) * t);
			range = glm::vec2(std::min(range.x, value), std::max(range.y, value));
		}
		return range;
	}

	float FloatCurve::EvaluateHermite(float p0, float m0, float p1, float m1, float t)
	{
		const float tSquared = t * t;
		const float tCubed = tSquared * t;
		const float threeTSquared = 3.0f * tSquared;
		const float twoTCubed = tCubed * 2.0f;
		const float a = p0 * (twoTCubed - threeTSquared + 1.0f);
		const float b = m0 * (tCubed - (2.0f * tSquared) + t);
		const float c = m1 * (tCubed - tSquared);
		const float d = p1 * (threeTSquared - twoTCubed);
		return a + b + c + d;
	}

	float FloatCurve::Evaluate(float parameter) const
	{
		if (m_Points.empty())
			return 0.0f;
		if (m_Points.size() == 1)
			return m_Points.front().Value;
		if (!std::isfinite(parameter) || parameter <= m_Points.front().Parameter)
			return m_Points.front().Value;
		if (parameter >= m_Points.back().Parameter)
			return m_Points.back().Value;

		// The segment whose end is the first point past the parameter (Esoterica walks the segments in order; at a point's
		// parameter both segments that meet there give its value).
		const auto end = std::upper_bound(m_Points.begin(), m_Points.end(), parameter,
			[](float value, const Point& point) { return value < point.Parameter; });
		const Point& p1 = *end;
		const Point& p0 = *(end - 1);
		const float length = p1.Parameter - p0.Parameter;
		// Points with equal parameters make a step: the later one's value from there on (no division by zero).
		if (!(length > 0.0f))
			return p1.Value;
		const float t = (parameter - p0.Parameter) / length;
		return EvaluateHermite(p0.Value, p0.OutTangent, p1.Value, p1.InTangent, t);
	}

	void FloatCurve::Sample(std::span<float> outSamples, float begin, float end) const
	{
		const size_t count = outSamples.size();
		for (size_t sample = 0; sample < count; sample++)
		{
			const float t = count > 1 ? static_cast<float>(sample) / static_cast<float>(count - 1) : 0.0f;
			outSamples[sample] = Evaluate(begin + (end - begin) * t);
		}
	}

	void FloatCurve::AddPoint(float parameter, float value, float inTangent, float outTangent)
	{
		m_Points.push_back(Point { parameter, value, inTangent, outTangent, TangentMode::Free });
		SortPoints();
	}

	void FloatCurve::EditPoint(uint32_t index, float parameter, float value)
	{
		if (index >= m_Points.size())
			return;
		m_Points[index].Parameter = parameter;
		m_Points[index].Value = value;
		SortPoints();
	}

	void FloatCurve::SetPointTangentMode(uint32_t index, TangentMode mode)
	{
		if (index < m_Points.size())
			m_Points[index].Mode = mode;
	}

	void FloatCurve::SetPointInTangent(uint32_t index, float tangent)
	{
		if (index < m_Points.size())
			m_Points[index].InTangent = tangent;
	}

	void FloatCurve::SetPointOutTangent(uint32_t index, float tangent)
	{
		if (index < m_Points.size())
			m_Points[index].OutTangent = tangent;
	}

	void FloatCurve::SetPoints(std::vector<Point> points)
	{
		m_Points = std::move(points);
		SortPoints();
	}

	void FloatCurve::RemovePoint(uint32_t index)
	{
		if (index < m_Points.size())
			m_Points.erase(m_Points.begin() + index);
	}

	void FloatCurve::MakeLinearTangents(std::vector<Point>& points)
	{
		const size_t count = points.size();
		if (count == 1)
		{
			points[0].InTangent = 0.0f;
			points[0].OutTangent = 0.0f;
			return;
		}
		for (size_t index = 0; index < count; index++)
		{
			const float before = index > 0 ? points[index].Value - points[index - 1].Value : points[1].Value - points[0].Value;
			const float after = index + 1 < count ? points[index + 1].Value - points[index].Value : before;
			points[index].InTangent = before;
			points[index].OutTangent = after;
		}
	}

	void FloatCurve::SortPoints()
	{
		std::stable_sort(m_Points.begin(), m_Points.end(), [](const Point& a, const Point& b) { return a.Parameter < b.Parameter; });
	}

}
