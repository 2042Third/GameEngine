#include <doctest/doctest.h>

#include "Strata/Renderer/PathTracing.h"
#include "Strata/Renderer/RayTracingScene.h"

#include <array>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;

namespace
{

	PathTracing::Inputs MakeInputs()
	{
		PathTracing::Inputs inputs;
		inputs.ViewProjection = glm::mat4(1.0f);
		inputs.CameraPosition = glm::vec4(1.0f, 2.0f, 3.0f, 0.1f);
		inputs.Size = glm::uvec2(320, 180);
		inputs.SceneId = 7;
		inputs.Environment = std::make_shared<int>(1);
		inputs.Rooms = { glm::vec4(1.0f) };
		return inputs;
	}

}

// What the path-traced view decides without a GPU (Strata/Renderer/PathTracing.h).
TEST_SUITE("Renderer.PathTracing")
{
	TEST_CASE("The picture starts again when anything its light depends on changes, and only then")
	{
		using Inputs = PathTracing::Inputs;
		const std::vector<std::pair<const char*, void (*)(Inputs&)>> changes = {
			{ "the camera's turn", [](Inputs& inputs) { inputs.ViewProjection[1][0] += 1e-6f; } },
			{ "the camera's place", [](Inputs& inputs) { inputs.CameraPosition.z += 1e-6f; } },
			{ "the size", [](Inputs& inputs) { inputs.Size.x++; } },
			{ "the scene", [](Inputs& inputs) { inputs.SceneId++; } },
			{ "an object that came or went", [](Inputs& inputs) { inputs.ProxyVersion++; } },
			{ "an object", [](Inputs& inputs) { inputs.InstanceVersion++; } },
			{ "what is shown", [](Inputs& inputs) { inputs.VisibilityVersion++; } },
			{ "a material", [](Inputs& inputs) { inputs.TablesVersion++; } },
			{ "a texture's level", [](Inputs& inputs) { inputs.TexturesVersion++; } },
			{ "a mesh rays meet", [](Inputs& inputs) { inputs.GeometryVersion++; } },
			{ "the sky's maps", [](Inputs& inputs) { inputs.Environment = std::make_shared<int>(1); } },
			{ "the sun's direction", [](Inputs& inputs) { inputs.SunDirection.x = 0.5f; } },
			{ "the sun's light", [](Inputs& inputs) { inputs.SunColor.g = 100.0f; } },
			{ "the ambient light", [](Inputs& inputs) { inputs.Ambient.b = 0.1f; } },
			{ "the sky's intensity", [](Inputs& inputs) { inputs.EnvironmentParams.x = 2.0f; } },
			{ "the background", [](Inputs& inputs) { inputs.Background.w = 1.0f; } },
			{ "the sun's size", [](Inputs& inputs) { inputs.Details.y = 0.01f; } },
			{ "a lamp", [](Inputs& inputs) { inputs.LampsVersion++; } },
			{ "the sun's disk", [](Inputs& inputs) { inputs.SunDiskDirection.w = 0.01f; } },
			{ "the light of the sun's disk", [](Inputs& inputs) { inputs.SunDiskColor.r = 1.0f; } },
			{ "the fog", [](Inputs& inputs) { inputs.FogDensity.x = 0.01f; } },
			{ "the fog's color", [](Inputs& inputs) { inputs.FogColor.g = 0.5f; } },
			{ "the fog's light", [](Inputs& inputs) { inputs.FogLight.b = 0.5f; } },
			{ "the haze", [](Inputs& inputs) { inputs.FogParams.z = 100.0f; } },
			{ "a room", [](Inputs& inputs) { inputs.Rooms.emplace_back(1.0f); } },
			{ "a room moved", [](Inputs& inputs) { inputs.Rooms[0].w += 0.5f; } },
			{ "the sun's shadows", [](Inputs& inputs) { inputs.Flags ^= 1u; } },
		};
		for (const auto& [name, change] : changes)
		{
			CAPTURE(name);
			PathTracing::Progress progress;
			Inputs inputs = MakeInputs();
			CHECK(progress.Follow(inputs, false));
			CHECK(progress.GetRestarts() == 0); // The first picture is a start
			CHECK(progress.Take(5) == 0);
			CHECK_FALSE(progress.Follow(inputs, false));
			CHECK(progress.GetSamples() == 5);
			change(inputs);
			CHECK(progress.Follow(inputs, false));
			CHECK(progress.GetSamples() == 0);
			CHECK(progress.GetRestarts() == 1);
			// What it changed to is the picture's from then on.
			CHECK(progress.Take(3) == 0);
			CHECK_FALSE(progress.Follow(inputs, false));
			CHECK(progress.GetSamples() == 3);
		}

		// What changed without a version of its own (the atmosphere's tables) is said by the frame.
		PathTracing::Progress progress;
		progress.Follow(MakeInputs(), false);
		progress.Take(2);
		const Inputs inputs = MakeInputs();
		progress.Follow(inputs, false);
		progress.Take(2);
		CHECK(progress.Follow(inputs, true));
		CHECK(progress.GetSamples() == 0);
		CHECK_FALSE(progress.Follow(inputs, false));
	}

	TEST_CASE("The samples are numbered from 0, each taken once, however the frames share them")
	{
		// A sample's number is the seed of its random numbers (RayTracing/PathTrace.comp).
		for (const std::vector<uint32_t>& frames : { std::vector<uint32_t> { 1, 1, 1, 1, 1, 1, 1, 1 }, std::vector<uint32_t> { 1, 2, 4, 1 }, std::vector<uint32_t> { 8 } })
		{
			PathTracing::Progress progress;
			progress.Follow(MakeInputs(), false);
			std::vector<uint32_t> taken;
			for (const uint32_t count : frames)
			{
				const uint32_t first = progress.Take(count);
				for (uint32_t sample = 0; sample < count; sample++)
					taken.push_back(first + sample);
			}
			CHECK(taken == std::vector<uint32_t> { 0, 1, 2, 3, 4, 5, 6, 7 });
			CHECK(progress.GetSamples() == 8);
		}
	}

	TEST_CASE("A frame takes the samples that fit into its time")
	{
		PathTracing::Budget budget;
		// Nothing is known yet: one, whatever the time.
		CHECK(budget.Choose(25.0f, 1000) == 1);
		CHECK(budget.Choose(0.0f, 1000) == 1);
		CHECK(budget.Choose(25.0f, 0) == 0);
		budget.Record(10, 1);
		CHECK(budget.Choose(25.0f, 1000) == 1); // Not measured yet
		budget.Measure(9, 100.0f); // Another frame's time says nothing
		CHECK(budget.GetSampleMilliseconds() == 0.0f);
		budget.Measure(10, 1.5f);
		CHECK(budget.GetSampleMilliseconds() == doctest::Approx(1.5f));

		// 25 ms hold 16 samples of 1.5 ms: twice as many a frame until then, for the measurement is of a frame long gone.
		std::vector<uint32_t> counts;
		for (uint64_t frame = 11; frame < 17; frame++)
		{
			counts.push_back(budget.Choose(25.0f, 1000));
			budget.Record(frame, counts.back());
		}
		CHECK(counts == std::vector<uint32_t> { 2, 4, 8, 16, 16, 16 });
		// While the editor is busy: one, at once.
		CHECK(budget.Choose(0.0f, 1000) == 1);
		// What is left, and never more than a frame's most.
		CHECK(budget.Choose(25.0f, 3) == 3);
		budget.Measure(16, 0.016f * 16.0f);
		CHECK(budget.Choose(25.0f, 1000) == 32);
		budget.Record(17, 60);
		CHECK(budget.Choose(25.0f, 1000) == PathTracing::c_MaxSamplesPerFrame);
		// A sample longer than the frame's time: still one, so the picture always goes on.
		budget.Record(18, 1);
		budget.Measure(18, 80.0f);
		CHECK(budget.Choose(25.0f, 1000) == 1);
		// No time at all, or none that is a number, changes nothing.
		budget.Record(19, 1);
		budget.Measure(19, 0.0f);
		budget.Measure(19, std::numeric_limits<float>::quiet_NaN());
		CHECK(budget.GetSampleMilliseconds() == doctest::Approx(80.0f));
	}

	TEST_CASE("The view names what of the scene it leaves out")
	{
		std::array<uint32_t, static_cast<size_t>(PathTracingGap::Count)> missing = {};
		CHECK(PathTracing::DescribeMissing(missing).empty());
		const auto set = [&missing](PathTracingGap gap, uint32_t count) { missing[static_cast<size_t>(gap)] = count; };
		set(PathTracingGap::Characters, 2);
		set(PathTracingGap::Clearcoat, 1);
		set(PathTracingGap::Refraction, 3);
		set(PathTracingGap::OcclusionMaps, 2);
		CHECK(PathTracing::DescribeMissing(missing) == "2 character meshes beyond the nearest 64, refraction in glass, clear coat, occlusion maps (on purpose)");
		set(PathTracingGap::Characters, 1);
		set(PathTracingGap::Clearcoat, 0);
		set(PathTracingGap::OcclusionMaps, 0);
		CHECK(PathTracing::DescribeMissing(missing) == "1 character mesh beyond the nearest 64, refraction in glass");

		// The table names every gap once, in the enumeration's order.
		REQUIRE(PathTracing::c_Gaps.size() == static_cast<size_t>(PathTracingGap::Count));
		std::set<std::string> names;
		for (size_t index = 0; index < PathTracing::c_Gaps.size(); index++)
		{
			CHECK(static_cast<size_t>(PathTracing::c_Gaps[index].Gap) == index);
			names.insert(PathTracing::c_Gaps[index].Name);
		}
		CHECK(names.size() == PathTracing::c_Gaps.size());
	}

	TEST_CASE("Two that trace one frame get the farther, finer and sharper scene of both")
	{
		RaySceneSettings game;
		RaySceneSettings view { .Reach = 0.0f, .MinAngle = 0.0f, .LevelError = 0.002f, .TextureDetail = 1.0f };
		for (const RaySceneSettings& merged : { RaySceneSettings::Merge(game, view), RaySceneSettings::Merge(view, game) })
		{
			CHECK(merged.Reach == 0.0f); // No limit
			CHECK(merged.MinAngle == 0.0f);
			CHECK(merged.LevelError == 0.002f);
			CHECK(merged.TextureDetail == 1.0f);
		}
		RaySceneSettings farther = game;
		farther.Reach = game.Reach * 2.0f;
		farther.TextureDetail = game.TextureDetail * 0.5f;
		const RaySceneSettings merged = RaySceneSettings::Merge(game, farther);
		CHECK(merged.Reach == farther.Reach);
		CHECK(merged.TextureDetail == game.TextureDetail);
	}
}
