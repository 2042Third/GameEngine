#include <doctest/doctest.h>

#include "Strata/Renderer/RayTracingCharacters.h"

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
		state.RefitsSinceBuild = framesSinceBuild;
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
		old.RefitsSinceBuild = 0;
		CHECK(Plan({ MovingCharacter(1), still, MovingCharacter(c_CharacterRebuildFrames - 1), old })
			== std::vector<CharacterWork> { CharacterWork::Refit, CharacterWork::None, CharacterWork::Refit, CharacterWork::None });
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
	}

	TEST_CASE("A frame builds few characters anew, the most overdue first, and refits the rest meanwhile")
	{
		// All were built in the same frame.
		const std::vector<CharacterWork> crowd = Plan(std::vector<CharacterBuildState>(64, MovingCharacter(c_CharacterRebuildFrames)));
		CHECK(Count(crowd, CharacterWork::Build) == c_MaxCharacterRebuilds);
		CHECK(Count(crowd, CharacterWork::Refit) == 64 - c_MaxCharacterRebuilds);

		std::vector<CharacterBuildState> states(8, MovingCharacter(c_CharacterRebuildFrames));
		states[6].FramesSinceBuild = 3 * c_CharacterRebuildFrames;
		states[7].Drift = 2.0f * c_CharacterMaxDrift;
		const std::vector<CharacterWork> work = Plan(states);
		CHECK(work[6] == CharacterWork::Build);
		CHECK(work[7] == CharacterWork::Build);
		CHECK(work[0] == CharacterWork::Build);
		CHECK(work[1] == CharacterWork::Build);
		CHECK(Count(work, CharacterWork::Build) == c_MaxCharacterRebuilds);

		// Their triangles are limited, too; one beyond the limit is a frame's only one.
		const std::vector<CharacterWork> large = Plan(std::vector<CharacterBuildState>(3, MovingCharacter(c_CharacterRebuildFrames, 0.0f, c_MaxCharacterRebuildTriangles / 2 + 1)));
		CHECK(Count(large, CharacterWork::Build) == 1);
		const std::vector<CharacterWork> huge = Plan(std::vector<CharacterBuildState>(3, MovingCharacter(c_CharacterRebuildFrames, 0.0f, 9 * c_MaxCharacterRebuildTriangles)));
		CHECK(Count(huge, CharacterWork::Build) == 1);
		CHECK(Count(huge, CharacterWork::Refit) == 2);
	}

	TEST_CASE("Sixty-four walking characters are each built anew about every sixty frames, a frame never more than its share")
	{
		std::vector<CharacterBuildState> states(64, MovingCharacter(0));
		std::vector<uint32_t> longest(states.size(), 0);
		size_t builds = 0;
		constexpr uint32_t c_Frames = 1000;
		for (uint32_t frame = 0; frame < c_Frames; frame++)
		{
			for (CharacterBuildState& state : states)
				state.FramesSinceBuild++;
			const std::vector<CharacterWork> work = Plan(states);
			CHECK(Count(work, CharacterWork::Build) <= c_MaxCharacterRebuilds);
			CHECK(Count(work, CharacterWork::None) + Count(work, CharacterWork::Wait) == 0);
			for (size_t index = 0; index < states.size(); index++)
			{
				longest[index] = std::max(longest[index], states[index].FramesSinceBuild);
				if (work[index] != CharacterWork::Build)
				{
					states[index].RefitsSinceBuild++;
					continue;
				}
				states[index].FramesSinceBuild = 0;
				states[index].RefitsSinceBuild = 0;
				builds++;
			}
		}
		// The first round, when all are due at once, takes the longest.
		CHECK(*std::max_element(longest.begin(), longest.end()) <= c_CharacterRebuildFrames + 64 / c_MaxCharacterRebuilds);
		CHECK(builds >= states.size() * (c_Frames / (c_CharacterRebuildFrames + 64 / c_MaxCharacterRebuilds) - 1));
		CHECK(builds <= states.size() * (c_Frames / c_CharacterRebuildFrames + 1));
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
}
