#include <doctest/doctest.h>

#include "Strata/Renderer/RayTracingCharacters.h"
#include "Strata/Renderer/VertexSkinning.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

using namespace Strata;

namespace
{

	std::vector<CharacterWork> Plan(const std::vector<CharacterBuildState>& states)
	{
		std::vector<CharacterWork> work(states.size());
		PlanCharacterWork(states, work);
		return work;
	}

	size_t Count(const std::vector<CharacterWork>& work, CharacterWork kind)
	{
		return static_cast<size_t>(std::count(work.begin(), work.end(), kind));
	}

	CharacterBuildState MovingCharacter(uint32_t framesSinceBuild, float drift = 0.0f, uint32_t triangles = 10'000)
	{
		CharacterBuildState state;
		state.Built = true;
		state.Moved = true;
		state.FramesSinceBuild = framesSinceBuild;
		state.FramesRefitted = framesSinceBuild;
		state.Drift = drift;
		state.Triangles = triangles;
		return state;
	}

}

TEST_SUITE("Renderer.RayTracingCharacters")
{
	TEST_CASE("A moving character is refitted every frame, and one that stands still costs nothing")
	{
		CharacterBuildState still = MovingCharacter(5);
		still.Moved = false;
		CharacterBuildState old = still;
		old.FramesSinceBuild = 100'000;
		old.FramesRefitted = 0;
		CHECK(Plan({ MovingCharacter(1), still, MovingCharacter(c_CharacterRebuildFrames - 1), old })
			== std::vector<CharacterWork> { CharacterWork::Refit, CharacterWork::None, CharacterWork::Refit, CharacterWork::None });
		// Its first step after a long rest is off a structure as good as new.
		old.Moved = true;
		CHECK(Plan({ old })[0] == CharacterWork::Refit);
		CHECK(Plan({}).empty());
	}

	TEST_CASE("A structure is built anew after its frames, when its pose went far, and for another level of detail")
	{
		CHECK(Plan({ MovingCharacter(c_CharacterRebuildFrames) })[0] == CharacterWork::Build);
		// One that stopped after it was refitted is made good once.
		CharacterBuildState stopped = MovingCharacter(c_CharacterRebuildFrames);
		stopped.Moved = false;
		CHECK(Plan({ stopped })[0] == CharacterWork::Build);
		CHECK(Plan({ MovingCharacter(c_CharacterMinRebuildFrames, c_CharacterMaxDrift * 1.1f) })[0] == CharacterWork::Build);
		CHECK(Plan({ MovingCharacter(c_CharacterMinRebuildFrames, c_CharacterMaxDrift * 0.9f) })[0] == CharacterWork::Refit);
		CHECK(Plan({ MovingCharacter(c_CharacterMinRebuildFrames - 1, c_CharacterMaxDrift * 9.0f) })[0] == CharacterWork::Refit);
		CharacterBuildState other = MovingCharacter(1);
		other.OtherLevel = true;
		CHECK(Plan({ other })[0] == CharacterWork::Build);
		// While there is no memory to build it anew it goes on moving.
		other.Short = true;
		CHECK(Plan({ other })[0] == CharacterWork::Refit);
		other.Moved = false;
		CHECK(Plan({ other })[0] == CharacterWork::None);
	}

	TEST_CASE("A frame builds as many characters anew as its limits allow, the most overdue first, and refits the rest meanwhile")
	{
		// All were built in the same frame.
		const std::vector<CharacterWork> crowd = Plan(std::vector<CharacterBuildState>(64, MovingCharacter(c_CharacterRebuildFrames)));
		CHECK(Count(crowd, CharacterWork::Build) == c_MaxCharacterRebuilds);
		CHECK(Count(crowd, CharacterWork::Refit) == 64 - c_MaxCharacterRebuilds);

		std::vector<CharacterBuildState> states(c_MaxCharacterRebuilds + 8, MovingCharacter(c_CharacterRebuildFrames));
		states[states.size() - 2].FramesRefitted = 3 * c_CharacterRebuildFrames;
		states.back().Drift = 2.0f * c_CharacterMaxDrift;
		const std::vector<CharacterWork> work = Plan(states);
		CHECK(work[states.size() - 2] == CharacterWork::Build);
		CHECK(work.back() == CharacterWork::Build);
		CHECK(work[c_MaxCharacterRebuilds - 3] == CharacterWork::Build);
		CHECK(work[c_MaxCharacterRebuilds - 2] == CharacterWork::Refit);
		CHECK(Count(work, CharacterWork::Build) == c_MaxCharacterRebuilds);

		// Their triangles are limited, too; one beyond the limit is a frame's only one.
		const std::vector<CharacterWork> large = Plan(std::vector<CharacterBuildState>(3, MovingCharacter(c_CharacterRebuildFrames, 0.0f, c_MaxCharacterRebuildTriangles / 2 + 1)));
		CHECK(Count(large, CharacterWork::Build) == 1);
		const std::vector<CharacterWork> huge = Plan(std::vector<CharacterBuildState>(3, MovingCharacter(c_CharacterRebuildFrames, 0.0f, 9 * c_MaxCharacterRebuildTriangles)));
		CHECK(Count(huge, CharacterWork::Build) == 1);
		CHECK(Count(huge, CharacterWork::Refit) == 2);
	}

	TEST_CASE("One that is due takes along those that will be soon, which are no reason of their own")
	{
		const uint32_t half = static_cast<uint32_t>(static_cast<float>(c_CharacterRebuildFrames) * c_CharacterRebuildAlong);
		CharacterBuildState stopped = MovingCharacter(half);
		stopped.Moved = false;
		std::vector<CharacterBuildState> states = { MovingCharacter(half), MovingCharacter(half - 1), stopped,
			MovingCharacter(c_CharacterMinRebuildFrames, c_CharacterMaxDrift * 0.6f), MovingCharacter(c_CharacterMinRebuildFrames - 1, c_CharacterMaxDrift * 0.6f) };
		CHECK(Plan(states) == std::vector<CharacterWork> { CharacterWork::Refit, CharacterWork::Refit, CharacterWork::None, CharacterWork::Refit, CharacterWork::Refit });
		states.push_back(MovingCharacter(c_CharacterRebuildFrames));
		CHECK(Plan(states) == std::vector<CharacterWork> { CharacterWork::Build, CharacterWork::Refit, CharacterWork::Build, CharacterWork::Build, CharacterWork::Refit, CharacterWork::Build });
	}

	TEST_CASE("Sixty-four walking characters are each built anew about every sixty frames, in few frames")
	{
		// They set out at different moments.
		std::vector<CharacterBuildState> states;
		for (uint32_t index = 0; index < 64; index++)
			states.push_back(MovingCharacter(index % c_CharacterRebuildFrames));
		std::vector<uint32_t> longest(states.size(), 0);
		size_t builds = 0;
		uint32_t buildFrames = 0;
		constexpr uint32_t c_Frames = 1000;
		for (uint32_t frame = 0; frame < c_Frames; frame++)
		{
			for (CharacterBuildState& state : states)
			{
				state.FramesSinceBuild++;
				state.FramesRefitted += state.FramesRefitted > 0 ? 1 : 0;
			}
			const std::vector<CharacterWork> work = Plan(states);
			CHECK(Count(work, CharacterWork::Build) <= c_MaxCharacterRebuilds);
			buildFrames += Count(work, CharacterWork::Build) > 0 ? 1 : 0;
			CHECK(Count(work, CharacterWork::None) + Count(work, CharacterWork::Wait) == 0);
			for (size_t index = 0; index < states.size(); index++)
			{
				longest[index] = std::max(longest[index], states[index].FramesSinceBuild);
				if (work[index] != CharacterWork::Build)
				{
					states[index].FramesRefitted = std::max(states[index].FramesRefitted, 1u);
					continue;
				}
				states[index].FramesSinceBuild = 0;
				states[index].FramesRefitted = 0;
				builds++;
			}
		}
		CHECK(*std::max_element(longest.begin(), longest.end()) <= c_CharacterRebuildFrames + 1 + 64 / c_MaxCharacterRebuilds);
		CHECK(builds >= states.size() * (c_Frames / (c_CharacterRebuildFrames + 1 + 64 / c_MaxCharacterRebuilds) - 1));
		// Those that go along are early.
		CHECK(builds <= states.size() * (static_cast<size_t>(static_cast<float>(c_Frames) / (static_cast<float>(c_CharacterRebuildFrames) * c_CharacterRebuildAlong)) + 1));
		CHECK(buildFrames <= 3 * (c_Frames / c_CharacterRebuildFrames + 1));
	}

	TEST_CASE("New characters are built within the frame's limits, in their order, and the others wait")
	{
		CharacterBuildState fresh;
		fresh.Moved = true;
		fresh.Triangles = 10'000;
		const std::vector<CharacterWork> many = Plan(std::vector<CharacterBuildState>(64, fresh));
		CHECK(Count(many, CharacterWork::Build) == c_MaxCharacterFirstBuilds);
		CHECK(many[c_MaxCharacterFirstBuilds - 1] == CharacterWork::Build);
		CHECK(many[c_MaxCharacterFirstBuilds] == CharacterWork::Wait);
		fresh.Triangles = 2 * c_MaxCharacterFirstTriangles;
		CHECK(Plan({ fresh, fresh }) == std::vector<CharacterWork> { CharacterWork::Build, CharacterWork::Wait });
		// Those there are go on as if none had come.
		CHECK(Plan({ MovingCharacter(1), fresh, MovingCharacter(c_CharacterRebuildFrames) })
			== std::vector<CharacterWork> { CharacterWork::Refit, CharacterWork::Build, CharacterWork::Build });
	}

	TEST_CASE("A pose drifts by how far its parts move against each other, not by where the whole goes")
	{
		const std::vector<glm::vec3> built = { glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(1.0f, 1.0f, 0.0f) };
		CHECK(MeasurePoseDrift(built, built, 2.0f) == 0.0f);
		std::vector<glm::vec3> moved = built;
		for (glm::vec3& center : moved)
			center += glm::vec3(5.0f, -3.0f, 100.0f);
		CHECK(MeasurePoseDrift(built, moved, 2.0f) == doctest::Approx(0.0f).epsilon(1e-4));
		moved = built;
		moved[3] += glm::vec3(0.0f, 0.0f, 1.0f); // A quarter of it is the mean's
		CHECK(MeasurePoseDrift(built, moved, 2.0f) == doctest::Approx(0.375f));
		// Another skin's joints, none, and a mesh without a size.
		CHECK(MeasurePoseDrift(built, { built.data(), 2 }, 2.0f) > c_CharacterMaxDrift);
		CHECK(MeasurePoseDrift({}, {}, 2.0f) == 0.0f);
		CHECK(MeasurePoseDrift(built, moved, 0.0f) == 0.0f);
	}

	TEST_CASE("A mesh of more vertices than a dispatch takes is posed in parts that meet without a gap")
	{
		constexpr uint32_t c_Most = 65'535 * 64;
		for (const uint32_t vertices : { 1u, 64u, c_Most, c_Most + 1, 3 * c_Most + 100 })
		{
			CAPTURE(vertices);
			const VertexSkinJob job { 1000, 50, vertices, 7 };
			uint32_t first = 0;
			uint32_t parts = 0;
			while (first < vertices && parts < 10)
			{
				const VertexSkinJob part = GetDispatchPart(job, first);
				CHECK(part.SourceVertex == 1000 + first);
				CHECK(part.DestinationVertex == 50 + first);
				CHECK(part.Palette == 7);
				CHECK(part.VertexCount > 0);
				CHECK(part.VertexCount <= c_Most);
				first += part.VertexCount;
				parts++;
			}
			CHECK(first == vertices);
			CHECK(parts == (vertices + c_Most - 1) / c_Most);
		}
	}
}
