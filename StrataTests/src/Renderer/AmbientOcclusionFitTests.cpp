#include <doctest/doctest.h>

#include "Renderer/AmbientOcclusionFitReference.h"
#include "Strata/Renderer/AmbientOcclusionFit.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>

using namespace Strata;
using namespace Strata::Tests;

TEST_SUITE("Renderer.AmbientOcclusion")
{
	TEST_CASE("GTAO's slice integral written with the horizons' sines and cosines is the paper's")
	{
		// The paper's (Jimenez et al. 2016): (cos n - cos(2 h - n) + 2 h sin n) / 4 for each side's horizon h, the angle to the view
		// vector, the normal at the angle n; h within a right angle of n. Effects/GTAO.comp has the closed form below, line for line:
		// change both.
		constexpr double c_RightAngle = 1.5707963267948966;
		constexpr int c_Steps = 40;
		double largest = 0.0;
		double least = 1.0;
		double most = 0.0;
		for (int normalStep = 0; normalStep <= c_Steps; normalStep++)
		{
			const double n = -c_RightAngle + 2.0 * c_RightAngle * normalStep / c_Steps;
			for (int right = 0; right <= c_Steps; right++)
			{
				for (int left = 0; left <= c_Steps; left++)
				{
					// From the view vector to the edge of the normal's hemisphere on either side.
					const double h1 = (n + c_RightAngle) * right / c_Steps;
					const double h0 = (n - c_RightAngle) * left / c_Steps;
					const auto arc = [n](double h) { return 0.25 * (std::cos(n) - std::cos(2.0 * h - n) + 2.0 * h * std::sin(n)); };
					const double expected = arc(h0) + arc(h1);

					const glm::vec2 horizonCos(static_cast<float>(std::cos(h1)), static_cast<float>(std::cos(h0)));
					const float cosNormal = static_cast<float>(std::cos(n));
					const float sinNormal = static_cast<float>(std::sin(n));
					const glm::vec2 angle = glm::acos(glm::clamp(horizonCos, -1.0f, 1.0f));
					const glm::vec2 sine = glm::sqrt(glm::max(1.0f - horizonCos * horizonCos, 0.0f));
					const glm::vec2 turned = angle - sine * horizonCos;
					const float visibility = 0.5f * (glm::dot(sine, sine) * cosNormal + (turned.x - turned.y) * sinNormal);
					largest = std::max(largest, std::abs(visibility - expected));
					least = std::min(least, expected);
					most = std::max(most, expected);
				}
			}
		}
		CHECK(largest < 1e-3); // Under a quarter of a code
		CHECK(least < 0.01);   // From closed...
		CHECK(most > 0.99);    // ...to open slices
	}

	TEST_CASE("The multi-bounce fit matches its radiosity reference and keeps its bounds")
	{
		// The reference's conditional means (Tools/FitAOMultiBounce.py): the fit within 0.03 of each.
		for (const AOMultiBounceSample& sample : c_AOMultiBounceReference)
		{
			CAPTURE(sample.Visibility);
			CAPTURE(sample.Albedo);
			const float fitted = AOMultiBounce(sample.Visibility, glm::vec3(sample.Albedo)).x;
			CHECK(std::abs(fitted - sample.Reference) <= 0.03f);
		}

		// Nothing occluded keeps all its light; black walls reflect nothing; walls only ever add light; more visibility and
		// brighter walls never darken.
		for (int albedoStep = 0; albedoStep <= 10; albedoStep++)
		{
			const float albedo = static_cast<float>(albedoStep) / 10.0f;
			CAPTURE(albedo);
			CHECK(AOMultiBounce(1.0f, glm::vec3(albedo)).x == doctest::Approx(1.0f));
			float previous = -1.0f;
			for (int visibilityStep = 0; visibilityStep <= 20; visibilityStep++)
			{
				const float visibility = static_cast<float>(visibilityStep) / 20.0f;
				CAPTURE(visibility);
				const float value = AOMultiBounce(visibility, glm::vec3(albedo)).x;
				CHECK(std::isfinite(value));
				CHECK(value >= visibility - 1e-6f);
				CHECK(value <= 1.0f + 1e-6f);
				CHECK(value >= previous - 1e-6f);
				previous = value;
				if (albedoStep > 0)
					CHECK(value >= AOMultiBounce(visibility, glm::vec3(albedo - 0.1f)).x - 1e-6f);
				if (albedoStep == 0)
					CHECK(value == doctest::Approx(visibility));
			}
		}
		// Each channel of a colored albedo on its own.
		const glm::vec3 colored = AOMultiBounce(0.5f, glm::vec3(0.8f, 0.4f, 0.1f));
		CHECK(colored.x > colored.y);
		CHECK(colored.y > colored.z);
		CHECK(colored.z == doctest::Approx(AOMultiBounce(0.5f, glm::vec3(0.1f)).x));
	}
}
