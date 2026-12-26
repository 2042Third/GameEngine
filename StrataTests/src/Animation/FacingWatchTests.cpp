#include <doctest/doctest.h>

#include <Strata/Animation/FacingWatch.h>

#include <glm/glm.hpp>

using namespace Strata;

namespace
{

	constexpr float c_Step = 1.0f / 60.0f;
	constexpr glm::vec3 c_Ahead(0.0f, 0.0f, 3.0f);
	constexpr glm::vec3 c_Aside(3.0f, 0.0f, 0.0f);

	void Walk(FacingWatch& watch, const glm::vec3& local, const glm::vec3& world, float seconds)
	{
		for (float time = 0.0f; time < seconds; time += c_Step)
			watch.Update(local, world, c_Step);
	}

}

TEST_SUITE("Animation.FacingWatch")
{
	TEST_CASE("A character that turns to every way it walks is told apart from one that strafes or only walks straight on")
	{
		FacingWatch turning;
		Walk(turning, c_Ahead, glm::vec3(3.0f, 0.0f, 0.0f), 3.0f);
		// The turn itself: a moment aside.
		Walk(turning, c_Aside, glm::vec3(0.0f, 0.0f, 3.0f), 0.4f);
		CHECK_FALSE(turning.AlwaysFacesItsWay());
		Walk(turning, c_Ahead, glm::vec3(0.0f, 0.0f, 3.0f), 1.5f);
		CHECK(turning.AlwaysFacesItsWay());
		CHECK_FALSE(turning.HasStrafed());
		// Once it strafes, it can.
		Walk(turning, c_Aside, glm::vec3(3.0f, 0.0f, 0.0f), 1.2f);
		CHECK_FALSE(turning.AlwaysFacesItsWay());
		CHECK(turning.HasStrafed());
		Walk(turning, c_Ahead, glm::vec3(-3.0f, 0.0f, 0.0f), 10.0f);
		CHECK_FALSE(turning.AlwaysFacesItsWay());

		// Straight on for long tells nothing, nor does standing or falling.
		FacingWatch straight;
		Walk(straight, c_Ahead, glm::vec3(3.0f, 0.0f, 0.0f), 20.0f);
		Walk(straight, glm::vec3(0.0f, -9.0f, 0.1f), glm::vec3(0.0f, -9.0f, 0.1f), 5.0f);
		CHECK_FALSE(straight.AlwaysFacesItsWay());
		// Many short turns are still turns.
		FacingWatch busy;
		for (int turn = 0; turn < 10; turn++)
		{
			const glm::vec3 way = turn % 2 == 0 ? glm::vec3(3.0f, 0.0f, 0.0f) : glm::vec3(-3.0f, 0.0f, 0.0f);
			Walk(busy, c_Aside, way, 0.5f);
			Walk(busy, c_Ahead, way, 0.6f);
		}
		CHECK(busy.AlwaysFacesItsWay());
	}
}
