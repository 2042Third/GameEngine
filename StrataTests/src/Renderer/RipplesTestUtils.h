#pragma once

#include "Strata/Renderer/MaterialRipples.h"

#include <glm/glm.hpp>

#include <array>
#include <cmath>

// Rippling water as a frame draws it (MaterialRipples, Include/Ripples.slang), worked out on the CPU with nothing filtered.
namespace Strata::Tests
{

	struct RippledWater
	{
		std::array<RenderData::RippleWave, MaterialRipples::c_WaveCount> Waves;
		std::array<glm::vec4, MaterialRipples::c_GustCount> Gusts;

		RippledWater(const MaterialRipples::Settings& settings, const glm::vec3& camera, double time)
		{
			MaterialRipples::Build(settings, camera, time, Waves);
			MaterialRipples::BuildGusts(settings, camera, time, Gusts);
		}

		// How much steeper than on average the waves are at a place relative to the camera.
		double GetGust(const glm::dvec2& relative) const
		{
			double gust = 1.0;
			for (const glm::vec4& swell : Gusts)
				gust += swell.z * std::cos(swell.x * relative.x + swell.y * relative.y + swell.w);
			return gust;
		}

		// The slope along X and Z there.
		glm::dvec2 GetSlope(const glm::dvec2& relative) const
		{
			glm::dvec2 slope(0.0);
			for (const RenderData::RippleWave& wave : Waves)
				slope += glm::dvec2(wave.x, wave.y) * (static_cast<double>(wave.z) * std::cos(wave.x * relative.x + wave.y * relative.y + wave.w));
			return slope * GetGust(relative);
		}

		// The normal of level water there.
		glm::vec3 GetNormal(const glm::dvec2& relative) const
		{
			const glm::dvec2 slope = GetSlope(relative);
			return glm::normalize(glm::vec3(-slope.x, 1.0f, -slope.y));
		}

		// The mean square of every wave's slope there: what a pixel far larger than the waves hides.
		double GetHiddenSlopes(const glm::dvec2& relative) const
		{
			double sum = 0.0;
			for (const RenderData::RippleWave& wave : Waves)
				sum += 0.5 * (static_cast<double>(wave.x) * wave.x + static_cast<double>(wave.y) * wave.y) * wave.z * wave.z;
			const double gust = GetGust(relative);
			return sum * gust * gust;
		}
	};

}
