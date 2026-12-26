#include <doctest/doctest.h>

#include "Navigation/NavigationTestUtils.h"
#include "Perf/PerfUtils.h"
#include "Perf/SceneGenerators.h"
#include "Physics/PhysicsTestUtils.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Navigation/NavigationSystem.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr int c_Side = 16;
	constexpr float c_Floor = 64.0f;
	const glm::vec3 c_Center(c_Floor * 0.5f, 0.0f, c_Floor * 0.5f);

	// 256 Transform agents in a 16 x 16 grid 3 m apart on a 64 m floor (nine tiles of 30 m), playing.
	struct Crowd
	{
		Scene Level { "Crowd" };
		std::vector<Entity> Agents;
		NavigationSystem* Navigation = nullptr;

		Crowd()
		{
			CreateNavSurface(Level, c_TestNavMeshHandle);
			for (int row = 0; row < c_Side; row++)
			{
				for (int column = 0; column < c_Side; column++)
				{
					Entity agent = Level.CreateEntity("Agent " + std::to_string(Agents.size()));
					agent.GetTransform().Translation = { 9.5f + 3.0f * static_cast<float>(column), 0.0f, 9.5f + 3.0f * static_cast<float>(row) };
					agent.MarkModified<TransformComponent>();
					agent.AddComponent<NavAgentComponent>().Movement = NavAgentMovement::Transform;
					Agents.push_back(agent);
				}
			}
			Level.OnRuntimeStart(SceneRuntimeMode::Play);
			Navigation = Level.GetSystem<NavigationSystem>();
			REQUIRE(Navigation);
		}

		~Crowd()
		{
			Level.OnRuntimeStop();
		}

		Crowd(const Crowd&) = delete;
		Crowd& operator=(const Crowd&) = delete;

		// Every agent walks to its position mirrored through the floor's center, so that every path crosses the center.
		void SendAcross()
		{
			for (Entity agent : Agents)
			{
				const glm::vec3 position = GetWorldPosition(Level, agent);
				Navigation->SetDestination(agent, { c_Floor - position.x, 0.0f, c_Floor - position.z });
			}
		}

		// The Navigation system's fixed step (the crowd: sync, positions, planning, steering, moving the entities), in ms.
		double Step()
		{
			const float timestep = Level.GetSettings().FixedTimestep;
			const auto start = std::chrono::steady_clock::now();
			Navigation->OnFixedUpdate(timestep);
			const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			Level.UpdateWorldTransforms();
			return elapsed;
		}

		uint32_t CountNearCenter(float radius)
		{
			uint32_t count = 0;
			for (const Entity agent : Agents)
				count += glm::distance(GetWorldPosition(Level, agent), c_Center) <= radius ? 1 : 0;
			return count;
		}
	};

	// The crossing is "dense" while at least this many agents are within c_DenseRadius of the center: twice as many as the
	// grid puts there before anyone moves (about 12), so the steps measured are those of the jam, where avoidance works the
	// hardest (every agent with its six nearest neighbours and the walls near it).
	constexpr float c_DenseRadius = 6.0f;
	constexpr uint32_t c_DenseAgents = 24;

}

TEST_SUITE("Perf.Navigation")
{
	TEST_CASE("256 agents crossing in the middle of a floor steer within budget")
	{
		// Every agent walks to the grid's opposite side through the center, with avoidance (Medium) and separation. The median
		// of the Navigation system's fixed step over the steps in which the crowd is dense around the center (c_DenseAgents
		// within c_DenseRadius), out of a run of up to 20 s of steps after 30 of warm-up, against Perf.Navigation.Crowd256.
		Perf::ScopedApplicationJobSystem jobs;
		ScopedNavMeshPack assets(*BakeNavMeshNow({ MakeNavFloor({ 0.0f, 0.0f }, { c_Floor, c_Floor }) }).NavMesh);
		REQUIRE(assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
		Perf::CheckBudgetConfirmed("Perf.Navigation.Crowd256", [&]
		{
			Crowd crowd;
			crowd.SendAcross();
			constexpr uint32_t c_Warmup = 30;
			constexpr uint32_t c_MaxSteps = 1200;
			std::vector<double> dense;
			std::vector<double> all;
			uint32_t mostNearCenter = 0;
			for (uint32_t step = 0; step < c_Warmup + c_MaxSteps; step++)
			{
				const uint32_t nearCenter = crowd.CountNearCenter(c_DenseRadius);
				mostNearCenter = std::max(mostNearCenter, nearCenter);
				const double elapsed = crowd.Step();
				if (step < c_Warmup)
					continue;
				all.push_back(elapsed);
				if (nearCenter >= c_DenseAgents)
					dense.push_back(elapsed);
			}
			CHECK(crowd.Navigation->GetCrowd().GetAgentCount() == 256);
			// The jam happened, and was measured for at least a second.
			CHECK(mostNearCenter >= 2 * c_DenseAgents);
			REQUIRE(dense.size() >= 60);
			const Perf::Measurement jam = Perf::Summarize(dense);
			const Perf::Measurement run = Perf::Summarize(all);
			MESSAGE("256 agents crossing: median step ", jam.MedianMs, " ms over ", dense.size(), " dense steps (p95 ", jam.P95Ms, " ms, max ", jam.MaxMs,
				" ms); whole run median ", run.MedianMs, " ms, max ", run.MaxMs, " ms; at most ", mostNearCenter, " agents within ", c_DenseRadius,
				" m of the center");
			return jam.MedianMs;
		});
	}

	TEST_CASE("256 agents given new destinations in one step plan within budget")
	{
		// The step in which every agent of the crowd receives a new destination (a game sending all its enemies after the
		// player at once): each is snapped to the mesh and Detour runs its quick search for each. The longest of three such
		// steps, during a crossing (after 1, 2 and 3 s of walking), against Perf.Navigation.Crowd256Repath.
		Perf::ScopedApplicationJobSystem jobs;
		ScopedNavMeshPack assets(*BakeNavMeshNow({ MakeNavFloor({ 0.0f, 0.0f }, { c_Floor, c_Floor }) }).NavMesh);
		REQUIRE(assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
		Perf::CheckBudgetConfirmed("Perf.Navigation.Crowd256Repath", [&]
		{
			Crowd crowd;
			crowd.SendAcross();
			double longest = 0.0;
			for (uint32_t burst = 0; burst < 3; burst++)
			{
				for (uint32_t step = 0; step < 60; step++)
					crowd.Step();
				crowd.SendAcross();
				longest = std::max(longest, crowd.Step());
			}
			uint32_t planned = 0;
			for (const Entity agent : crowd.Agents)
			{
				const NavAgentStatus status = crowd.Navigation->GetState(agent)->Status;
				planned += status == NavAgentStatus::Moving || status == NavAgentStatus::Pending ? 1 : 0;
			}
			CHECK(planned == 256);
			MESSAGE("256 agents given new destinations: longest step ", longest, " ms");
			return longest;
		});
	}

	TEST_CASE("A door that shuts or opens among 256 walking agents costs a step within budget")
	{
		// The crossing again, over a floor a wall divides, with eight doorways 2 m wide and a door in each. While the agents walk one
		// door after another shuts or opens, a step in ten (a level full of doors, enemies all over it), then all are shut and
		// opened together: of the steps a door changed in and those after, which plan what is left, the 95th percentile (a longest one
		// is as often the machine's as the crowd's), against Perf.Navigation.Crowd256Doors.
		constexpr int c_Doors = 8;
		std::vector<StaticGeometryShape> shapes = { MakeNavFloor({ 0.0f, 0.0f }, { c_Floor, c_Floor }) };
		std::vector<NavDoorShape> doors;
		const auto doorAt = [](int door) { return glm::vec3(4.0f + 8.0f * static_cast<float>(door), 1.05f, c_Center.z); };
		for (int door = 0; door < c_Doors; door++)
		{
			doors.push_back(MakeNavDoor(UUID(0xD0100 + static_cast<uint64_t>(door)), doorAt(door), { 1.0f, 1.05f, 0.05f }));
			// The wall from this doorway to the next.
			shapes.push_back(MakeNavBox(doorAt(door) + glm::vec3(4.0f, 0.45f, 0.0f), { 3.0f, 1.5f, 0.1f }));
		}
		shapes.push_back(MakeNavBox({ 1.5f, 1.5f, c_Center.z }, { 1.5f, 1.5f, 0.1f }));
		Perf::ScopedApplicationJobSystem jobs;
		const NavMeshBakeResult baked = BakeNavMeshNow(std::move(shapes), {}, AABB(), {}, std::move(doors));
		REQUIRE(baked.NavMesh);
		ScopedNavMeshPack assets(*baked.NavMesh);
		REQUIRE(assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
		Perf::CheckBudgetConfirmed("Perf.Navigation.Crowd256Doors", [&]
		{
			Crowd crowd;
			std::vector<Entity> entities;
			for (int door = 0; door < c_Doors; door++)
			{
				Entity entity = crowd.Level.CreateEntityWithUUID(UUID(0xD0100 + static_cast<uint64_t>(door)), "Door");
				entity.GetTransform().Translation = doorAt(door);
				entity.MarkModified<TransformComponent>();
				entity.AddComponent<NavDoorComponent>().Open = true;
				entities.push_back(entity);
			}
			const auto toggle = [&entities](int door)
			{
				NavDoorComponent& component = entities[static_cast<size_t>(door)].GetComponent<NavDoorComponent>();
				component.Open = !component.Open;
				entities[static_cast<size_t>(door)].MarkModified<NavDoorComponent>();
			};
			crowd.SendAcross();
			for (uint32_t step = 0; step < 30; step++)
				crowd.Step();
			std::vector<double> changed; // Steps a door changed in and the five after, which plan what is left
			std::vector<double> calm;
			for (uint32_t step = 0; step < 320; step++)
			{
				const uint32_t since = step % 10;
				if (since == 0)
					toggle(static_cast<int>(step / 10) % c_Doors);
				const double elapsed = crowd.Step();
				(since < 6 ? changed : calm).push_back(elapsed);
			}
			for (int round = 0; round < 2; round++)
			{
				for (int door = 0; door < c_Doors; door++)
				{
					if (entities[static_cast<size_t>(door)].GetComponent<NavDoorComponent>().Open == (round == 0))
						toggle(door);
				}
				for (uint32_t step = 0; step < 60; step++)
					changed.push_back(crowd.Step());
			}
			CHECK(crowd.Navigation->GetCrowd().GetAgentCount() == 256);
			const Perf::Measurement change = Perf::Summarize(changed);
			const Perf::Measurement rest = Perf::Summarize(calm);
			MESSAGE("256 agents among 8 doors: steps after a door changed at most ", change.MaxMs, " ms (median ", change.MedianMs, " ms, p95 ", change.P95Ms,
				" ms); other steps median ", rest.MedianMs, " ms, at most ", rest.MaxMs, " ms");
			return change.P95Ms;
		});
	}
}
