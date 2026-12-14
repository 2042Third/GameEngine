#include <doctest/doctest.h>

#include "Navigation/NavigationTestUtils.h"
#include "Perf/PerfUtils.h"
#include "Perf/SceneGenerators.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Navigation/NavigationSystem.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"

#include <glm/glm.hpp>

#include <chrono>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

TEST_SUITE("Perf.Navigation")
{
	TEST_CASE("256 agents crossing a floor steer within budget")
	{
		// A crowd of 256 Transform agents in a 16 x 16 grid 3 m apart on a 64 m floor (four tiles), each walking to the grid's
		// opposite corner, so that they cross in the middle with avoidance (Medium) and separation. The median of the
		// Navigation system's fixed step (the crowd: sync, positions, planning, steering, moving the entities) over 60 steps
		// after 30 of warm-up against Perf.Navigation.Crowd256.
		Perf::ScopedApplicationJobSystem jobs;
		ScopedNavMeshPack assets(*BakeNavMeshNow({ MakeNavFloor({ 0.0f, 0.0f }, { 64.0f, 64.0f }) }).NavMesh);
		REQUIRE(assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
		Perf::CheckBudgetConfirmed("Perf.Navigation.Crowd256", [&]
		{
			constexpr int c_Side = 16;
			Scene scene("Crowd");
			CreateNavSurface(scene, c_TestNavMeshHandle);
			std::vector<Entity> agents;
			for (int row = 0; row < c_Side; row++)
			{
				for (int column = 0; column < c_Side; column++)
				{
					Entity agent = scene.CreateEntity("Agent " + std::to_string(agents.size()));
					agent.GetTransform().Translation = { 9.5f + 3.0f * static_cast<float>(column), 0.0f, 9.5f + 3.0f * static_cast<float>(row) };
					agent.MarkModified<TransformComponent>();
					agent.AddComponent<NavAgentComponent>().Movement = NavAgentMovement::Transform;
					agents.push_back(agent);
				}
			}
			scene.OnRuntimeStart(SceneRuntimeMode::Play);
			NavigationSystem* navigation = scene.GetSystem<NavigationSystem>();
			REQUIRE(navigation);
			for (Entity agent : agents)
			{
				const glm::vec3 position = agent.GetTransform().Translation;
				navigation->SetDestination(agent, { 64.0f - position.x, 0.0f, 64.0f - position.z });
			}

			constexpr uint32_t c_Warmup = 30;
			constexpr uint32_t c_Steps = 60;
			const float timestep = scene.GetSettings().FixedTimestep;
			std::vector<double> samples;
			for (uint32_t step = 0; step < c_Warmup + c_Steps; step++)
			{
				const auto start = std::chrono::steady_clock::now();
				navigation->OnFixedUpdate(timestep);
				const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
				if (step >= c_Warmup)
					samples.push_back(elapsed);
				scene.UpdateWorldTransforms();
			}
			CHECK(navigation->GetCrowd().GetAgentCount() == 256);
			uint32_t moving = 0;
			for (const Entity agent : agents)
				moving += navigation->GetState(agent)->Status == NavAgentStatus::Moving ? 1 : 0;
			CHECK(moving > 200);
			const Perf::Measurement step = Perf::Summarize(samples);
			MESSAGE("256 agents: median step ", step.MedianMs, " ms (p95 ", step.P95Ms, " ms)");
			scene.OnRuntimeStop();
			return step.MedianMs;
		});
	}
}
