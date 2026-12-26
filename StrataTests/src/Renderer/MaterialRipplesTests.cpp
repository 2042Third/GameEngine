#include <doctest/doctest.h>

#include "Renderer/RipplesTestUtils.h"
#include "Strata/Renderer/GPUSceneData.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/MaterialData.h"
#include "Strata/Renderer/MaterialRipples.h"
#include "Strata/Renderer/TextureTable.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

// The waves of rippling materials (MaterialRipples) as the CPU works them out for a frame.

using namespace Strata;

namespace
{

	using Waves = std::array<RenderData::RippleWave, MaterialRipples::c_WaveCount>;

	Waves Build(const MaterialRipples::Settings& settings, const glm::vec3& camera, double time)
	{
		Waves waves;
		MaterialRipples::Build(settings, camera, time, waves);
		return waves;
	}

	double GetPhaseDifference(double a, double b)
	{
		const double difference = a - b;
		return std::abs(difference - std::round(difference / glm::two_pi<double>()) * glm::two_pi<double>());
	}

	const MaterialRipples::Settings c_Lake { .Strength = 0.4f, .Size = 2.0f, .Speed = 1.0f, .Direction = 30.0f };

}

TEST_SUITE("Renderer.MaterialRipples")
{
	TEST_CASE("The waves are as steep as the strength says, half of it for half the strength")
	{
		for (const float strength : { 0.2f, 0.4f, 1.0f })
		{
			MaterialRipples::Settings settings = c_Lake;
			settings.Strength = strength;
			const Tests::RippledWater water(settings, glm::vec3(0.0f), 3.0);
			double sum = 0.0;
			uint32_t places = 0;
			// Far more meters than the longest gust, at steps no wave divides.
			for (double x = 0.0; x < 600.0; x += 1.777)
			{
				for (double z = 0.0; z < 600.0; z += 1.711)
				{
					const glm::dvec2 slope = water.GetSlope(glm::dvec2(x, z));
					sum += glm::dot(slope, slope);
					places++;
				}
			}
			CHECK(std::sqrt(sum / places) == doctest::Approx(strength * MaterialRipples::c_SteepestSlope).epsilon(0.03).scale(0.0));
		}
	}

	TEST_CASE("The gusts let the waves be steeper in one place than in another, over many of their lengths, and drift with the wind")
	{
		const Tests::RippledWater water(c_Lake, glm::vec3(0.0f), 0.0);
		double least = 10.0;
		double most = -10.0;
		for (double x = 0.0; x < 600.0; x += 1.777)
		{
			for (double z = 0.0; z < 600.0; z += 1.711)
			{
				const double gust = water.GetGust(glm::dvec2(x, z));
				least = std::min(least, gust);
				most = std::max(most, gust);
				// Even within a wave.
				CHECK(std::abs(water.GetGust(glm::dvec2(x + 0.5 * c_Lake.Size, z)) - gust) < 0.25);
			}
		}
		CHECK(least > 0.1); // Nowhere turned over
		CHECK(least < 0.4);
		CHECK(most > 1.6);
		const Tests::RippledWater later(c_Lake, glm::vec3(0.0f), 0.1);
		const double wave = glm::two_pi<double>() / static_cast<double>(c_Lake.Size);
		for (uint32_t index = 0; index < MaterialRipples::c_GustCount; index++)
		{
			CAPTURE(index);
			const double number = std::hypot(water.Gusts[index].x, water.Gusts[index].y);
			CHECK(glm::two_pi<double>() / number > 5.0 * c_Lake.Size);
			// At the speed the longest waves carry their energy.
			const double turned = water.Gusts[index].w - later.Gusts[index].w;
			CHECK(turned / 0.1 / number == doctest::Approx(0.5 * std::sqrt(9.81 / wave + 7.28e-5 * wave)).epsilon(0.01).scale(0.0));
			// Fixed in the world, as the waves are.
			const glm::vec3 camera(7.0f, 2.0f, -3.0f);
			const Tests::RippledWater elsewhere(c_Lake, camera, 0.0);
			CHECK(GetPhaseDifference(elsewhere.Gusts[index].w, water.Gusts[index].w + water.Gusts[index].x * camera.x + water.Gusts[index].y * camera.z) < 1.0e-4);
		}
	}

	TEST_CASE("The waves run from Size down to a sixteenth of it, around the direction, each at the speed water gives its length")
	{
		const Waves now = Build(c_Lake, glm::vec3(0.0f), 0.0);
		constexpr double c_Step = 0.01; // Seconds: less than half a turn of the fastest wave
		const Waves later = Build(c_Lake, glm::vec3(0.0f), c_Step);
		MaterialRipples::Settings fast = c_Lake;
		fast.Speed = 2.0f;
		const Waves faster = Build(fast, glm::vec3(0.0f), c_Step);
		glm::dvec2 mean(0.0);
		double longest = 0.0;
		double shortest = 100.0;
		for (uint32_t index = 0; index < MaterialRipples::c_WaveCount; index++)
		{
			CAPTURE(index);
			const double number = std::hypot(now[index].x, now[index].y);
			const double length = glm::two_pi<double>() / number;
			longest = std::max(longest, length);
			shortest = std::min(shortest, length);
			mean += glm::dvec2(now[index].x, now[index].y) / number;
			// A crest is where the phase is a whole turn: one that falls with time moves the way the wave points.
			const double turned = now[index].w - later[index].w;
			const double turn = turned - std::round(turned / glm::two_pi<double>()) * glm::two_pi<double>();
			const double speed = turn / c_Step / number;
			CHECK(speed == doctest::Approx(std::sqrt(9.81 / number + 7.28e-5 * number)).epsilon(0.002));
			CHECK(GetPhaseDifference(now[index].w - faster[index].w, 2.0 * turn) < 1.0e-4);
		}
		CHECK(longest == doctest::Approx(c_Lake.Size).epsilon(0.001));
		CHECK(shortest > c_Lake.Size / 16.0);
		CHECK(shortest < c_Lake.Size / 10.0);
		// 30 degrees about up from +X: toward -Z, as an entity turns.
		const double heading = glm::degrees(std::atan2(-mean.y, mean.x));
		CHECK(heading == doctest::Approx(30.0).epsilon(0.1).scale(0.0));
	}

	TEST_CASE("The ripples lie fixed in the world and go on smoothly 20 kilometers out and after a day")
	{
		const glm::dvec2 place(3.25, -7.5);
		for (const glm::dvec3 origin : { glm::dvec3(0.0), glm::dvec3(20'000.0, 0.0, -20'000.0) })
		{
			for (const double time : { 0.0, 86'400.0 })
			{
				CAPTURE(origin.x);
				CAPTURE(time);
				// The same place of the world from two cameras.
				const glm::vec3 first(origin + glm::dvec3(1.0, 2.0, 0.5));
				const glm::vec3 second(origin + glm::dvec3(-2.5, 1.0, 4.0));
				const auto slopeFrom = [&](const glm::vec3& camera, double seconds)
				{
					return Tests::RippledWater(c_Lake, camera, seconds).GetSlope(glm::dvec2(origin.x, origin.z) + place - glm::dvec2(camera.x, camera.z));
				};
				const glm::dvec2 slope = slopeFrom(first, time);
				CHECK(glm::length(slope - slopeFrom(second, time)) < 1.0e-4);
				// A 60th of a second on, a small step; a hundredth of it, a hundredth of the step.
				const double step = glm::length(slopeFrom(first, time + 1.0 / 60.0) - slope);
				CHECK(step > 0.0);
				CHECK(step < 0.05);
				CHECK(glm::length(slopeFrom(first, time + 1.0 / 6000.0) - slope) == doctest::Approx(step / 100.0).epsilon(0.35).scale(0.0));
			}
		}
	}

	TEST_CASE("Any value a file or a script gives makes finite waves, and still water stays as it is")
	{
		constexpr float c_Infinity = std::numeric_limits<float>::infinity();
		constexpr float c_NaN = std::numeric_limits<float>::quiet_NaN();
		MaterialProperties properties;
		CHECK_FALSE(MaterialRipples::HasRipples(properties));
		for (const float bad : { c_NaN, c_Infinity, -c_Infinity, -1.0f, 1.0e30f })
		{
			CAPTURE(bad);
			properties.Ripples = bad;
			properties.RippleSize = bad;
			properties.RippleSpeed = bad;
			properties.RippleDirection = bad;
			const MaterialRipples::Settings settings = MaterialRipples::GetSettings(properties);
			CHECK(settings.Strength >= 0.0f);
			CHECK(settings.Strength <= 1.0f);
			for (const auto& [camera, time] : { std::pair(glm::vec3(0.0f), 0.0), std::pair(glm::vec3(c_NaN), 1.0), std::pair(glm::vec3(1.0f), std::numeric_limits<double>::infinity()) })
			{
				for (const RenderData::RippleWave& wave : Build(settings, camera, time))
				{
					for (int component = 0; component < 4; component++)
						CHECK(std::isfinite(wave[component]));
					CHECK(std::abs(wave.w) <= glm::pi<float>() + 1.0e-5f);
				}
				for (const glm::vec4& gust : Tests::RippledWater(settings, camera, time).Gusts)
				{
					for (int component = 0; component < 4; component++)
						CHECK(std::isfinite(gust[component]));
				}
			}
		}
		properties = {};
		properties.Ripples = c_NaN;
		CHECK_FALSE(MaterialRipples::HasRipples(properties));
		MaterialRipples::Settings still = c_Lake;
		still.Speed = 0.0f;
		CHECK(Build(still, glm::vec3(1.0f), 0.0) == Build(still, glm::vec3(1.0f), 50.0));
		still = c_Lake;
		still.Strength = 0.0f;
		for (const RenderData::RippleWave& wave : Build(still, glm::vec3(0.0f), 1.0))
			CHECK(wave.z == 0.0f);
	}

	TEST_CASE("Turned back, the waves are those of the frame before")
	{
		MaterialRipples::Settings settings = c_Lake;
		settings.Speed = 1.7f;
		const glm::vec3 camera(12.0f, 3.0f, -40.0f);
		for (const double seconds : { 1.0 / 240.0, 1.0 / 60.0, 0.25 })
		{
			CAPTURE(seconds);
			const Waves now = Build(settings, camera, 100.0);
			const Waves before = Build(settings, camera, 100.0 - seconds);
			std::array<glm::vec4, MaterialRipples::c_WaveCount / 2> turns;
			MaterialRipples::BuildTurns(settings, seconds, now, turns);
			for (uint32_t index = 0; index < MaterialRipples::c_WaveCount; index++)
			{
				CAPTURE(index);
				const glm::vec2 turn = index % 2 == 0 ? glm::vec2(turns[index / 2]) : glm::vec2(turns[index / 2].z, turns[index / 2].w);
				// cos(phase + angle), as GetRippleSlopeChange works it out
				const double turned = std::cos(now[index].w) * (1.0 + turn.x) - std::sin(now[index].w) * turn.y;
				CHECK(turned == doctest::Approx(std::cos(before[index].w)).epsilon(1e-5).scale(1.0));
			}
		}
		// Nothing moved: exactly nothing to take back.
		std::array<glm::vec4, MaterialRipples::c_WaveCount / 2> turns;
		MaterialRipples::BuildTurns(settings, 0.0, Build(settings, camera, 100.0), turns);
		for (const glm::vec4& turn : turns)
			CHECK(turn == glm::vec4(0.0f));
	}

	TEST_CASE("The GPU data and the culling flags mark rippling materials, never unlit ones")
	{
		const auto build = [](const MaterialProperties& properties)
		{
			return MaterialGPU::Build(*Material::Create(properties), [](AssetHandle, uint32_t missingIndex, uint32_t) { return missingIndex; });
		};
		MaterialProperties properties;
		CHECK((build(properties).Flags & RenderData::c_MaterialRipples) == 0u);
		CHECK((MaterialGPU::GetFlags(properties) & RenderData::c_CullMaterialRipples) == 0u);
		properties.Ripples = 0.25f;
		CHECK((build(properties).Flags & RenderData::c_MaterialRipples) != 0u);
		CHECK((MaterialGPU::GetFlags(properties) & RenderData::c_CullMaterialRipples) != 0u);
		CHECK((MaterialGPU::GetFlags(properties) & RenderData::c_CullMaterialBoxProjected) == 0u);
		CHECK((RenderData::c_CullMaterialViewSpecialized & RenderData::c_CullMaterialRipples) != 0u);
		CHECK((RenderData::c_CullMaterialViewSpecialized & RenderData::c_CullMaterialBoxProjected) != 0u);
		properties.Unlit = true;
		CHECK((build(properties).Flags & RenderData::c_MaterialRipples) == 0u);
		CHECK((MaterialGPU::GetFlags(properties) & RenderData::c_CullMaterialRipples) == 0u);
	}
}
