#include <doctest/doctest.h>

#include "Strata/Math/ColorGradient.h"
#include "Strata/Math/FloatCurve.h"

#include <array>
#include <cmath>
#include <limits>
#include <vector>

using namespace Strata;

namespace
{

	// Esoterica's FloatCurve::Evaluate (c99a946, Code/Base/Math/FloatCurve.cpp) as written there: a walk over the segments
	// in order, the first one containing the parameter evaluated with CubicHermite::GetPoint. The port must agree with it.
	float EvaluateLikeEsoterica(const std::vector<FloatCurve::Point>& points, float parameter)
	{
		if (points.empty())
			return 0.0f;
		if (points.size() == 1)
			return points[0].Value;
		const float begin = points.front().Parameter;
		const float end = points.back().Parameter;
		if (parameter > begin && parameter < end)
		{
			for (size_t i = 0; i + 1 < points.size(); i++)
			{
				if (parameter >= points[i].Parameter && parameter <= points[i + 1].Parameter)
				{
					const float t = (parameter - points[i].Parameter) / (points[i + 1].Parameter - points[i].Parameter);
					const float tSquared = t * t;
					const float tCubed = tSquared * t;
					return points[i].Value * (2.0f * tCubed - 3.0f * tSquared + 1.0f) + points[i].OutTangent * (tCubed - 2.0f * tSquared + t)
						+ points[i + 1].InTangent * (tCubed - tSquared) + points[i + 1].Value * (3.0f * tSquared - 2.0f * tCubed);
				}
			}
		}
		return parameter <= begin ? points.front().Value : points.back().Value;
	}

}

TEST_SUITE("Math.FloatCurve")
{
	TEST_CASE("A curve evaluates its Hermite segments as Esoterica's does")
	{
		const FloatCurve curve({ { 0.0f, 0.0f, 1.0f, 2.0f }, { 0.4f, 1.0f, -0.5f, 0.25f }, { 1.0f, 0.3f, 3.0f, 1.0f } });
		for (int step = -10; step <= 110; step++)
		{
			const float parameter = static_cast<float>(step) / 100.0f;
			CAPTURE(parameter);
			CHECK(curve.Evaluate(parameter) == doctest::Approx(EvaluateLikeEsoterica(curve.GetPoints(), parameter)).epsilon(1.0e-6));
		}
		// The points' own values, and the ends held outside the range.
		CHECK(curve.Evaluate(0.4f) == doctest::Approx(1.0f));
		CHECK(curve.Evaluate(-5.0f) == 0.0f);
		CHECK(curve.Evaluate(7.0f) == doctest::Approx(0.3f));
	}

	TEST_CASE("Empty, single-point and stepped curves stay finite")
	{
		CHECK(FloatCurve().Evaluate(0.5f) == 0.0f);
		CHECK_FALSE(FloatCurve().HasPoints());
		CHECK(FloatCurve().GetParameterRange() == glm::vec2(0.0f));
		CHECK(FloatCurve::Constant(3.0f).Evaluate(-1.0f) == 3.0f);
		CHECK(FloatCurve::Constant(3.0f).Evaluate(10.0f) == 3.0f);
		// Two points at one parameter (a step): no division by zero, the later point's value from there on.
		const FloatCurve step({ { 0.0f, 0.0f, 0.0f, 0.0f }, { 0.5f, 0.0f, 0.0f, 0.0f }, { 0.5f, 1.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 0.0f, 0.0f } });
		CHECK(step.Evaluate(0.25f) == 0.0f);
		CHECK(step.Evaluate(0.75f) == 1.0f);
		CHECK(std::isfinite(step.Evaluate(0.5f)));
		// A parameter that is not finite evaluates as the beginning.
		CHECK(step.Evaluate(std::numeric_limits<float>::quiet_NaN()) == 0.0f);
		CHECK(step.Evaluate(std::numeric_limits<float>::infinity()) == 0.0f);
	}

	TEST_CASE("Points are kept sorted while they are added and edited")
	{
		FloatCurve curve({ { 1.0f, 10.0f }, { 0.0f, 0.0f } });
		CHECK(curve.GetPoint(0).Parameter == 0.0f);
		curve.AddPoint(0.5f, 5.0f);
		REQUIRE(curve.GetPointCount() == 3);
		CHECK(curve.GetPoint(1).Value == 5.0f);
		curve.EditPoint(1, 2.0f, 20.0f);
		CHECK(curve.GetPoint(2).Parameter == 2.0f);
		CHECK(curve.GetParameterRange() == glm::vec2(0.0f, 2.0f));
		curve.SetPointTangentMode(0, FloatCurve::TangentMode::Locked);
		curve.SetPointInTangent(0, 4.0f);
		curve.SetPointOutTangent(0, 4.0f);
		CHECK(curve.GetPoint(0).Mode == FloatCurve::TangentMode::Locked);
		CHECK(curve.GetPoint(0).InTangent == 4.0f);
		curve.RemovePoint(1);
		CHECK(curve.GetPointCount() == 2);
		// Indices past the end change nothing.
		curve.RemovePoint(9);
		curve.EditPoint(9, 0.0f, 0.0f);
		CHECK(curve.GetPointCount() == 2);
		curve.Clear();
		CHECK_FALSE(curve.HasPoints());
	}

	TEST_CASE("Linear curves are straight between their points")
	{
		const std::array<glm::vec2, 3> points = { glm::vec2(0.0f, 1900.0f), glm::vec2(0.5f, 1500.0f), glm::vec2(1.0f, 1200.0f) };
		const FloatCurve curve = FloatCurve::Linear(points);
		CHECK(curve.Evaluate(0.25f) == doctest::Approx(1700.0f));
		CHECK(curve.Evaluate(0.75f) == doctest::Approx(1350.0f));
		CHECK(curve.Evaluate(0.1f) == doctest::Approx(1820.0f));
		const std::array<glm::vec2, 1> single = { glm::vec2(0.3f, 2.0f) };
		CHECK(FloatCurve::Linear(single).Evaluate(0.9f) == 2.0f);
	}

	TEST_CASE("Sampling spaces the samples evenly over the range, ends included")
	{
		const std::array<glm::vec2, 2> points = { glm::vec2(0.0f, 0.0f), glm::vec2(1.0f, 1.0f) };
		const FloatCurve curve = FloatCurve::Linear(points);
		std::array<float, 5> samples {};
		curve.Sample(samples);
		CHECK(samples[0] == 0.0f);
		CHECK(samples[2] == doctest::Approx(0.5f));
		CHECK(samples[4] == 1.0f);
		std::array<float, 1> one {};
		curve.Sample(one, 0.25f, 1.0f);
		CHECK(one[0] == doctest::Approx(0.25f));
		// Overshooting tangents leave the points' values: the value range sees it.
		const FloatCurve overshoot({ { 0.0f, 0.0f, 0.0f, -4.0f }, { 1.0f, 1.0f, -4.0f, 0.0f } });
		const glm::vec2 range = overshoot.GetValueRange();
		CHECK(range.x < 0.0f);
		CHECK(range.y > 1.0f);
	}
}

TEST_SUITE("Math.ColorGradient")
{
	TEST_CASE("A gradient interpolates its color and alpha stops apart and holds its ends")
	{
		const ColorGradient gradient({ { 1.0f, glm::vec3(0.0f, 0.0f, 1.0f) }, { 0.0f, glm::vec3(1.0f, 0.0f, 0.0f) } }, { { 0.0f, 0.0f }, { 0.25f, 1.0f } });
		CHECK(gradient.GetColorStops().front().Position == 0.0f);
		const glm::vec4 middle = gradient.Evaluate(0.5f);
		CHECK(middle.r == doctest::Approx(0.5f));
		CHECK(middle.b == doctest::Approx(0.5f));
		CHECK(middle.a == 1.0f);
		CHECK(gradient.EvaluateAlpha(0.125f) == doctest::Approx(0.5f));
		CHECK(gradient.Evaluate(-1.0f) == glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
		CHECK(gradient.Evaluate(2.0f) == glm::vec4(0.0f, 0.0f, 1.0f, 1.0f));
		CHECK(gradient.Evaluate(std::numeric_limits<float>::quiet_NaN()) == glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
	}

	TEST_CASE("Gradients without stops are opaque white, and one stop is constant")
	{
		CHECK(ColorGradient().Evaluate(0.3f) == glm::vec4(1.0f));
		const ColorGradient constant = ColorGradient::Constant(glm::vec4(0.2f, 0.4f, 0.6f, 0.5f));
		CHECK(constant.Evaluate(0.9f) == glm::vec4(0.2f, 0.4f, 0.6f, 0.5f));
		// Stops at one position make a hard edge.
		ColorGradient edge;
		edge.SetColorStops({ { 0.5f, glm::vec3(1.0f) }, { 0.5f, glm::vec3(0.0f) } });
		CHECK(edge.EvaluateColor(0.4f) == glm::vec3(1.0f));
		CHECK(edge.EvaluateColor(0.6f) == glm::vec3(0.0f));
		std::array<glm::vec4, 3> samples {};
		edge.Sample(samples);
		CHECK(samples[0] == glm::vec4(1.0f));
		CHECK(samples[2] == glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
	}
}
