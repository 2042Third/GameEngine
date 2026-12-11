// Derived from Esoterica (MIT, c99a946): Code/Base/Math/FloatCurve.h, FloatCurve.cpp and Curves.h (CubicHermite::GetPoint)
#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace Strata
{

	// A curve of piecewise cubic Hermite segments that maps a parameter to a value: how a particle's size or alpha changes
	// over its normalized age, a spawn rate over an effect's time. The points are kept sorted by parameter. The segment
	// between points i and i + 1 is a cubic Hermite spline in the segment's own parameter t in [0, 1], whose slopes at its
	// ends are point i's OutTangent and point i + 1's InTangent, measured as value change per whole segment (Esoterica's
	// convention: a tangent equal to the segment's rise makes that end straight). Outside the points' range the curve holds
	// the nearest end point's value. An empty curve is 0 everywhere; one point is its value everywhere.
	class FloatCurve
	{
	public:
		// Free tangents are edited one by one; Locked ones keep InTangent and OutTangent equal (the curve editor moves both
		// together). Evaluation does not depend on the mode.
		enum class TangentMode : uint8_t
		{
			Free = 0,
			Locked
		};

		struct Point
		{
			float Parameter = 0.0f;
			float Value = 0.0f;
			float InTangent = 1.0f;  // Slope arriving at the point: value change over the whole segment before it
			float OutTangent = 1.0f; // Slope leaving the point: value change over the whole segment after it
			TangentMode Mode = TangentMode::Free;

			bool operator==(const Point&) const = default;
		};

		// The most points a curve holds (documents refuse more).
		static constexpr uint32_t c_MaxPoints = 64;

		FloatCurve() = default;
		// The points, sorted by parameter (points with equal parameters keep their order).
		explicit FloatCurve(std::vector<Point> points);
		// One point: the value everywhere.
		static FloatCurve Constant(float value);
		// Points (parameter, value) joined by straight segments (MakeLinearTangents).
		static FloatCurve Linear(std::span<const glm::vec2> points);

		bool HasPoints() const { return !m_Points.empty(); }
		uint32_t GetPointCount() const { return static_cast<uint32_t>(m_Points.size()); }
		const Point& GetPoint(uint32_t index) const;
		const std::vector<Point>& GetPoints() const { return m_Points; }

		// The parameters the points cover (begin, end); (0, 0) for an empty curve.
		glm::vec2 GetParameterRange() const;
		// The smallest and largest values the curve takes over its parameter range, found by evaluating it at `samples`
		// evenly spaced parameters and at every point (overshooting tangents can leave the points' values); (0, 0) when empty.
		glm::vec2 GetValueRange(uint32_t samples = 150) const;

		// The value at `parameter`. A parameter that is not finite evaluates as the range's beginning.
		float Evaluate(float parameter) const;
		// The values at outSamples.size() evenly spaced parameters from begin to end, both included (one sample: begin).
		void Sample(std::span<float> outSamples, float begin = 0.0f, float end = 1.0f) const;

		// Editing (the points stay sorted). Indices past the end are ignored.
		void AddPoint(float parameter, float value, float inTangent = 1.0f, float outTangent = 1.0f);
		void EditPoint(uint32_t index, float parameter, float value);
		void SetPointTangentMode(uint32_t index, TangentMode mode);
		void SetPointInTangent(uint32_t index, float tangent);
		void SetPointOutTangent(uint32_t index, float tangent);
		void SetPoints(std::vector<Point> points);
		void RemovePoint(uint32_t index);
		void Clear() { m_Points.clear(); }

		bool operator==(const FloatCurve&) const = default;

		// The cubic Hermite spline from p0 (slope m0) to p1 (slope m1) at t in [0, 1].
		static float EvaluateHermite(float p0, float m0, float p1, float m1, float t);
		// Sets the tangents of sorted points so that every segment is straight: each point's InTangent is the rise of the
		// segment before it and its OutTangent the rise of the segment after it (the end points take their one segment's).
		static void MakeLinearTangents(std::vector<Point>& points);

	private:
		void SortPoints();

	private:
		std::vector<Point> m_Points;
	};

}
