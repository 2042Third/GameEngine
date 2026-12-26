#pragma once

#include "Strata/Renderer/SceneRenderData.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <span>

namespace Strata
{

	struct MaterialProperties;

	// Moving ripples on water (MaterialProperties::Ripples): waves of many lengths that run over the world's level plane, each at the
	// speed real water gives its length, and tilt the normal a surface is shaded with. They are worked out here once a frame; shaders
	// only sum them (AddRipples in Include/MaterialTextures.slang).
	namespace MaterialRipples
	{

		constexpr uint32_t c_WaveCount = 16;                         // ST_RIPPLE_WAVES
		constexpr uint32_t c_GustCount = 3;                          // ST_RIPPLE_GUSTS
		// ST_RIPPLE_ROWS: a material's waves, how far they turned, and the gusts
		constexpr uint32_t c_RowCount = c_WaveCount + c_WaveCount / 2 + c_GustCount;
		// The steepness Ripples 1 stands for: the root mean square of the slope, about 17 degrees (a choppy lake; a breeze has a third).
		constexpr float c_SteepestSlope = 0.3f;

		// A material's ripples with every value in its range.
		struct Settings
		{
			float Strength = 0.0f;  // 0 to 1
			float Size = 1.0f;      // Meters: the longest wave
			float Speed = 1.0f;     // Times real water's; 0: they stand
			float Direction = 0.0f; // Degrees about the world's up axis, from +X toward -Z (as an entity turns)

			bool operator==(const Settings&) const = default;
		};

		// Whether the material's surfaces ripple: it is lit, and Ripples is above 0.
		bool HasRipples(const MaterialProperties& properties);
		Settings GetSettings(const MaterialProperties& properties);

		// The waves for a camera at `cameraPosition` at a scene time in seconds. Each phase is worked out in double and holds the
		// camera's place and the time, so that ripples neither jump nor coarsen far from the origin or after hours.
		void Build(const Settings& settings, const glm::vec3& cameraPosition, double time, std::span<RenderData::RippleWave, c_WaveCount> waves);
		// How far the waves Build gave turned in the last `seconds`, two a row: the cosine of each angle less 1, and its sine. Shaders
		// turn the waves back by it (GetRippleSlopeChange in Include/Ripples.slang).
		void BuildTurns(const Settings& settings, double seconds, std::span<const RenderData::RippleWave, c_WaveCount> waves, std::span<glm::vec4, c_WaveCount / 2> turns);
		// The gusts for the same camera and time: slow swells of the wind, many times as long as the longest wave, that let the waves be
		// steeper in one place than in another, so that a lake seen from above shows no even pattern. In each, x and y are its wave vector
		// (radians per meter), z how much of the steepness it takes away and adds, w its phase at the camera. The waves are Build's times
		// 1 plus the sum of z cos(phase); over a lake that leaves them as steep as the strength says.
		void BuildGusts(const Settings& settings, const glm::vec3& cameraPosition, double time, std::span<glm::vec4, c_GustCount> gusts);

	}

}
