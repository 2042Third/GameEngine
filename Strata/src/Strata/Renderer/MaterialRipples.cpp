#include "stpch.h"
#include "Strata/Renderer/MaterialRipples.h"

#include "Strata/Renderer/Material.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace Strata::MaterialRipples
{

	namespace
	{

		// The shortest wave's length is the longest one's over 2 to this.
		constexpr double c_Octaves = 4.0;
		// Waves run up to this far to either side of the direction, most of them near it.
		constexpr double c_SpreadDegrees = 80.0;
		constexpr double c_Gravity = 9.81;           // m/s^2
		constexpr double c_SurfaceTension = 7.28e-5; // Water's over its density, m^3/s^2: what drives waves under 2 cm
		// Fractions that never line up (the golden ratio's and its two-dimensional kin's): no two waves share a length, a way or a start.
		constexpr double c_GoldenRatio = 0.6180339887498949;
		constexpr double c_PlasticRatio = 0.7548776662466927;
		constexpr double c_PlasticRatio2 = 0.5698402909980532;

		// The gusts: their lengths over the longest wave's, their ways against the wind's, and how much each changes the waves. They
		// drift as fast as the longest waves carry their energy, half the speed of their crests.
		struct Gust
		{
			double Length;
			double Degrees;
			double Amount;
		};
		constexpr Gust c_Gusts[c_GustCount] = { { 7.9, 24.0, 0.3 }, { 14.7, -57.0, 0.3 }, { 26.3, 81.0, 0.25 } };

		// A wave's phase at the camera within half a turn of 0, where a float is finest. A camera or a time that is no number leaves the wave
		// where it starts.
		float GetPhase(const glm::dvec2& wave, const glm::vec3& cameraPosition, double turnsPerSecond, double time, double start)
		{
			const double fullTurn = glm::two_pi<double>();
			const double turns = (wave.x * cameraPosition.x + wave.y * cameraPosition.z) / fullTurn - turnsPerSecond * time + start;
			return std::isfinite(turns) ? static_cast<float>((turns - std::round(turns)) * fullTurn) : 0.0f;
		}

		double GetFraction(double value)
		{
			return value - std::floor(value);
		}

		// Radians a second a wave of `number` radians a meter turns by, on deep water: long waves run faster, and ripples under 2 cm too.
		double GetFrequency(double number)
		{
			return std::sqrt(c_Gravity * number + c_SurfaceTension * number * number * number);
		}

		float Sanitize(float value, float least, float most, float otherwise)
		{
			return std::isfinite(value) ? std::clamp(value, least, most) : otherwise;
		}

	}

	bool HasRipples(const MaterialProperties& properties)
	{
		return !properties.Unlit && properties.Ripples > 0.0f;
	}

	Settings GetSettings(const MaterialProperties& properties)
	{
		Settings settings;
		settings.Strength = Sanitize(properties.Ripples, 0.0f, 1.0f, 0.0f);
		settings.Size = Sanitize(properties.RippleSize, 0.01f, 100.0f, 1.0f);
		settings.Speed = Sanitize(properties.RippleSpeed, 0.0f, 10.0f, 1.0f);
		settings.Direction = Sanitize(properties.RippleDirection, -360.0f, 360.0f, 0.0f);
		return settings;
	}

	void Build(const Settings& settings, const glm::vec3& cameraPosition, double time, std::span<RenderData::RippleWave, c_WaveCount> waves)
	{
		const double fullTurn = glm::two_pi<double>();
		// Waves of every length are as steep, as the wind leaves them; together they make the strength's slope.
		double gustPower = 1.0;
		for (const Gust& gust : c_Gusts)
			gustPower += 0.5 * gust.Amount * gust.Amount;
		const double slope = static_cast<double>(settings.Strength) * c_SteepestSlope * std::sqrt(2.0 / c_WaveCount / gustPower);
		for (uint32_t index = 0; index < c_WaveCount; index++)
		{
			const double octave = (index + 0.8 * GetFraction(index * c_PlasticRatio)) * c_Octaves / c_WaveCount;
			const double length = static_cast<double>(settings.Size) * std::exp2(-octave);
			const double side = 2.0 * GetFraction(0.5 + index * c_GoldenRatio) - 1.0;
			const double angle = glm::radians(static_cast<double>(settings.Direction) + side * std::sqrt(std::abs(side)) * c_SpreadDegrees);
			const double number = fullTurn / length;
			const double x = std::cos(angle) * number;
			const double z = -std::sin(angle) * number;
			const double turnsPerSecond = static_cast<double>(settings.Speed) * GetFrequency(number) / fullTurn;
			waves[index] = RenderData::RippleWave(static_cast<float>(x), static_cast<float>(z), static_cast<float>(slope / number),
				GetPhase({ x, z }, cameraPosition, turnsPerSecond, time, index * c_PlasticRatio2));
		}
	}

	void BuildGusts(const Settings& settings, const glm::vec3& cameraPosition, double time, std::span<glm::vec4, c_GustCount> gusts)
	{
		const double fullTurn = glm::two_pi<double>();
		const double longest = fullTurn / static_cast<double>(settings.Size);
		const double drift = 0.5 * static_cast<double>(settings.Speed) * GetFrequency(longest) / longest; // Meters a second
		for (uint32_t index = 0; index < c_GustCount; index++)
		{
			const Gust& gust = c_Gusts[index];
			const double length = gust.Length * static_cast<double>(settings.Size);
			const double angle = glm::radians(static_cast<double>(settings.Direction) + gust.Degrees);
			const glm::dvec2 wave = glm::dvec2(std::cos(angle), -std::sin(angle)) * (fullTurn / length);
			gusts[index] = glm::vec4(static_cast<float>(wave.x), static_cast<float>(wave.y), static_cast<float>(gust.Amount),
				GetPhase(wave, cameraPosition, drift / length, time, index * c_PlasticRatio));
		}
	}

	void BuildTurns(const Settings& settings, double seconds, std::span<const RenderData::RippleWave, c_WaveCount> waves, std::span<glm::vec4, c_WaveCount / 2> turns)
	{
		for (uint32_t index = 0; index < c_WaveCount; index++)
		{
			const double angle = seconds * static_cast<double>(settings.Speed) * GetFrequency(glm::length(glm::dvec2(waves[index])));
			// 1 - cos without the loss of digits a small angle has
			const double half = std::sin(0.5 * angle);
			glm::vec4& row = turns[index / 2];
			row[index % 2 == 0 ? 0 : 2] = static_cast<float>(-2.0 * half * half);
			row[index % 2 == 0 ? 1 : 3] = static_cast<float>(std::sin(angle));
		}
	}

}
