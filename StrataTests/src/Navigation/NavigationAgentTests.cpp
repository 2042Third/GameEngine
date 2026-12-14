#include <doctest/doctest.h>

#include "Navigation/NavigationTestUtils.h"
#include "Physics/PhysicsTestUtils.h"
#include "Scene/SceneTestUtils.h"
#include "Strata/Core/Log.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Navigation/NavigationSystem.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/Scene/StaticGeometry.h"
#include "TestHelpers.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// The walled level of NavigationTestUtils.h as static colliders: a floor of [2, 30] in X and Z, a wall at z = 16 with a
	// 1.2 m door at x = 16, and an island at [40, 50] x [2, 10].
	void CreateWalledLevelBodies(Scene& scene, bool wall = true)
	{
		CreateStaticBox(scene, "Floor", { 16.0f, -0.25f, 16.0f }, { 14.0f, 0.25f, 14.0f });
		CreateStaticBox(scene, "Island", { 45.0f, -0.25f, 6.0f }, { 5.0f, 0.25f, 4.0f });
		if (wall)
		{
			CreateStaticBox(scene, "Wall West", { 8.7f, 1.5f, 16.0f }, { 6.7f, 1.5f, 0.25f });
			CreateStaticBox(scene, "Wall East", { 23.3f, 1.5f, 16.0f }, { 6.7f, 1.5f, 0.25f });
		}
	}

	// A scene of the walled level whose surface's mesh is a bake of its colliders (the pack's), playing.
	struct AgentLevel
	{
		ScopedNavMeshPack Assets;
		Scene Level;

		explicit AgentLevel(bool bodies = true)
			: Assets(*BakeNavWalledLevel())
			, Level("Agents")
		{
			REQUIRE(Assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
			if (bodies)
				CreateWalledLevelBodies(Level);
			CreateNavSurface(Level, c_TestNavMeshHandle);
		}

		void Start()
		{
			Level.OnRuntimeStart(SceneRuntimeMode::Play);
			REQUIRE(Level.GetService<INavAgentControl>());
		}

		INavAgentControl& Agents() { return *Level.GetService<INavAgentControl>(); }
	};

	Entity CreateAgent(Scene& scene, const std::string& name, const glm::vec3& position, NavAgentMovement movement = NavAgentMovement::Transform)
	{
		Entity agent = scene.CreateEntity(name);
		agent.GetTransform().Translation = position;
		agent.MarkModified<TransformComponent>();
		agent.AddComponent<NavAgentComponent>().Movement = movement;
		return agent;
	}

	NavAgentStatus GetStatus(INavAgentControl& agents, Entity agent)
	{
		const std::optional<NavAgentState> state = agents.GetState(agent);
		REQUIRE(state);
		return state->Status;
	}

	// Steps until the agent's status is `status` or `maxSteps` steps went by; the steps it took.
	uint32_t StepUntil(Scene& scene, INavAgentControl& agents, Entity agent, NavAgentStatus status, uint32_t maxSteps)
	{
		for (uint32_t step = 0; step < maxSteps; step++)
		{
			if (GetStatus(agents, agent) == status)
				return step;
			StepScene(scene, 1);
		}
		return maxSteps;
	}

	// Whether the line from a to b crosses the wall's line (z = 16) within its door (x 15.4 to 16.6).
	bool CrossesDoor(const glm::vec3& a, const glm::vec3& b)
	{
		if ((a.z - 16.0f) * (b.z - 16.0f) > 0.0f || a.z == b.z)
			return false;
		const float x = a.x + (b.x - a.x) * (16.0f - a.z) / (b.z - a.z);
		return x > 15.3f && x < 16.7f;
	}

}

TEST_SUITE("Navigation.Agents")
{
	TEST_CASE("A Transform agent walks round the wall through its door to a destination behind it, turning as it goes, and arrives")
	{
		AgentLevel level;
		Entity agent = CreateAgent(level.Level, "Walker", { 8.0f, 0.0f, 8.0f });
		level.Start();
		INavAgentControl& agents = level.Agents();
		CHECK(agents.HasAgent(agent));
		CHECK(GetStatus(agents, agent) == NavAgentStatus::Idle);
		REQUIRE(agents.SetDestination(agent, { 8.0f, 0.0f, 24.0f }));
		CHECK(GetStatus(agents, agent) == NavAgentStatus::Pending);
		StepScene(level.Level, 2);
		CHECK(GetStatus(agents, agent) == NavAgentStatus::Moving);
		std::vector<glm::vec3> path;
		REQUIRE(agents.GetPath(agent, path));
		REQUIRE(path.size() >= 3);
		const std::optional<NavAgentState> moving = agents.GetState(agent);
		REQUIRE(moving);
		CHECK(moving->RemainingDistance > 16.0f);
		CHECK(glm::length(moving->Velocity) > 0.0f);
		CHECK(glm::length(moving->DesiredVelocity) > 0.0f);
		CHECK(moving->HasDestination);
		CHECK(glm::distance(moving->Destination, glm::vec3(8.0f, 0.0f, 24.0f)) < 0.2f);

		// About 26 m at 3.5 m/s: well within 30 s of steps, through the door.
		glm::vec3 previous = GetWorldPosition(level.Level, agent);
		bool throughDoor = false;
		uint32_t steps = 0;
		for (; steps < 1800 && GetStatus(agents, agent) != NavAgentStatus::Arrived; steps++)
		{
			StepScene(level.Level, 1);
			const glm::vec3 position = GetWorldPosition(level.Level, agent);
			throughDoor |= CrossesDoor(previous, position);
			previous = position;
		}
		CHECK(steps < 1800);
		CHECK(throughDoor);
		CHECK(GetStatus(agents, agent) == NavAgentStatus::Arrived);
		CHECK(glm::distance(GetWorldPosition(level.Level, agent), glm::vec3(8.0f, 0.0f, 24.0f)) <= 0.25f);
		CHECK(agents.GetState(agent)->RemainingDistance == 0.0f);
		// It turned toward where it walked (its forward, -Z, is no longer the world's).
		CHECK(std::abs(glm::dot(GetWorldRotation(level.Level, agent) * glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 0.0f, -1.0f))) < 0.99f);
		CheckSceneCaches(level.Level);
		level.Level.OnRuntimeStop();
	}

	TEST_CASE("A Character Controller agent walks its controller through the door; blocked by a box the mesh does not know, it plans again "
		"and then gives up")
	{
		AgentLevel level;
		Entity agent = CreateAgent(level.Level, "Walker", { 8.0f, 0.05f, 8.0f }, NavAgentMovement::Auto);
		agent.AddComponent<CharacterControllerComponent>();
		level.Start();
		INavAgentControl& agents = level.Agents();
		REQUIRE(agents.SetDestination(agent, { 8.0f, 0.0f, 24.0f }));
		const uint32_t steps = StepUntil(level.Level, agents, agent, NavAgentStatus::Arrived, 2400);
		CHECK(steps < 2400);
		CHECK(glm::distance(glm::vec2(GetWorldPosition(level.Level, agent).x, GetWorldPosition(level.Level, agent).z), glm::vec2(8.0f, 24.0f)) < 0.5f);

		// Once it braked, the crowd leaves the controller to scripts: a walk they give it is not overridden.
		StepScene(level.Level, 60);
		ICharacterControl& characters = *level.Level.GetService<ICharacterControl>();
		const glm::vec3 arrived = GetWorldPosition(level.Level, agent);
		REQUIRE(characters.MoveCharacter(agent, { 2.0f, 0.0f, 0.0f }));
		StepScene(level.Level, 30);
		CHECK(GetWorldPosition(level.Level, agent).x - arrived.x > 0.8f);
		CHECK(GetStatus(agents, agent) == NavAgentStatus::Arrived);
		REQUIRE(characters.MoveCharacter(agent, glm::vec3(0.0f)));

		// Stopped, it brakes for a moment (the crowd still steers it then) and hands the controller back as well.
		REQUIRE(agents.SetDestination(agent, { 8.0f, 0.0f, 28.0f }));
		StepScene(level.Level, 30);
		REQUIRE(agents.Stop(agent));
		uint32_t braking = 0;
		for (; braking < 120 && glm::length(agents.GetState(agent)->Velocity) >= 0.05f; braking++)
			StepScene(level.Level, 1);
		CHECK(braking < 120);
		StepScene(level.Level, 2);
		const glm::vec3 stopped = GetWorldPosition(level.Level, agent);
		REQUIRE(characters.MoveCharacter(agent, { 2.0f, 0.0f, 0.0f }));
		StepScene(level.Level, 30);
		CHECK(GetWorldPosition(level.Level, agent).x - stopped.x > 0.8f);
		CHECK(GetStatus(agents, agent) == NavAgentStatus::Stopped);
		REQUIRE(characters.MoveCharacter(agent, glm::vec3(0.0f)));
		REQUIRE(agents.Resume(agent));

		// Back through a door a box now blocks: it pushes against it, plans anew three times, then reports that it cannot get there.
		CreateStaticBox(level.Level, "Door Block", { 16.0f, 1.0f, 16.0f }, { 1.0f, 1.0f, 0.6f });
		REQUIRE(agents.SetDestination(agent, { 8.0f, 0.0f, 8.0f }));
		const uint32_t blocked = StepUntil(level.Level, agents, agent, NavAgentStatus::NoPath, 60 * 20);
		CHECK(blocked < 60 * 20);
		// Not at its first sight of the box: four stuck windows of a second each (three plans anew, then it gives up).
		CHECK(blocked >= static_cast<uint32_t>((NavAgentCrowd::c_MaxReplans + 1) * NavAgentCrowd::c_StuckWindow * 60.0f));
		CHECK(GetWorldPosition(level.Level, agent).z > 16.0f);

		// Having given up, it hands the controller back too.
		StepScene(level.Level, 30);
		const glm::vec3 gaveUp = GetWorldPosition(level.Level, agent);
		REQUIRE(characters.MoveCharacter(agent, { 0.0f, 0.0f, 2.0f }));
		StepScene(level.Level, 30);
		CHECK(GetWorldPosition(level.Level, agent).z - gaveUp.z > 0.8f);
		CHECK(GetStatus(agents, agent) == NavAgentStatus::NoPath);
		CheckSceneCaches(level.Level);
		level.Level.OnRuntimeStop();
	}

	TEST_CASE("Two agents crossing keep their radii apart")
	{
		AgentLevel level;
		Entity first = CreateAgent(level.Level, "First", { 6.0f, 0.0f, 8.0f });
		Entity second = CreateAgent(level.Level, "Second", { 14.0f, 0.0f, 8.0f });
		level.Start();
		INavAgentControl& agents = level.Agents();
		REQUIRE(agents.SetDestination(first, { 14.0f, 0.0f, 8.0f }));
		REQUIRE(agents.SetDestination(second, { 6.0f, 0.0f, 8.0f }));
		float closest = 100.0f;
		for (uint32_t step = 0; step < 600; step++)
		{
			StepScene(level.Level, 1);
			closest = std::min(closest, glm::distance(GetWorldPosition(level.Level, first), GetWorldPosition(level.Level, second)));
		}
		CHECK(closest >= 0.6f - 0.05f);
		CHECK(GetStatus(agents, first) == NavAgentStatus::Arrived);
		CHECK(GetStatus(agents, second) == NavAgentStatus::Arrived);
		level.Level.OnRuntimeStop();
	}

	TEST_CASE("An agent follows its Target, planning anew once it moved more than RepathDistance")
	{
		AgentLevel level;
		Entity target = level.Level.CreateEntity("Target");
		target.GetTransform().Translation = { 12.0f, 0.0f, 10.0f };
		target.MarkModified<TransformComponent>();
		Entity agent = CreateAgent(level.Level, "Follower", { 6.0f, 0.0f, 6.0f });
		agent.GetComponent<NavAgentComponent>().Target = target.GetUUID();
		level.Start();
		INavAgentControl& agents = level.Agents();
		StepScene(level.Level, 1);
		CHECK(agents.GetState(agent)->HasDestination);
		CHECK(StepUntil(level.Level, agents, agent, NavAgentStatus::Arrived, 900) < 900);
		CHECK(glm::distance(GetWorldPosition(level.Level, agent), glm::vec3(12.0f, 0.0f, 10.0f)) < 0.3f);

		// A small move is not followed; a larger one is.
		target.GetTransform().Translation = { 12.3f, 0.0f, 10.0f };
		target.MarkModified<TransformComponent>();
		StepScene(level.Level, 2);
		CHECK(GetStatus(agents, agent) == NavAgentStatus::Arrived);
		target.GetTransform().Translation = { 20.0f, 0.0f, 6.0f };
		target.MarkModified<TransformComponent>();
		StepScene(level.Level, 2);
		CHECK(GetStatus(agents, agent) == NavAgentStatus::Moving);
		CHECK(StepUntil(level.Level, agents, agent, NavAgentStatus::Arrived, 900) < 900);
		CHECK(glm::distance(GetWorldPosition(level.Level, agent), glm::vec3(20.0f, 0.0f, 6.0f)) < 0.3f);
		level.Level.OnRuntimeStop();
	}

	TEST_CASE("Stop holds an agent, Resume walks on, Warp teleports it; unreachable and off-mesh destinations report NoPath; Manual agents "
		"move nothing")
	{
		AgentLevel level;
		Entity agent = CreateAgent(level.Level, "Walker", { 6.0f, 0.0f, 6.0f });
		Entity manual = CreateAgent(level.Level, "Manual", { 20.0f, 0.0f, 6.0f }, NavAgentMovement::Manual);
		level.Start();
		INavAgentControl& agents = level.Agents();

		REQUIRE(agents.SetDestination(agent, { 26.0f, 0.0f, 6.0f }));
		StepScene(level.Level, 30);
		REQUIRE(agents.Stop(agent));
		CHECK(GetStatus(agents, agent) == NavAgentStatus::Stopped);
		StepScene(level.Level, 60);
		const glm::vec3 held = GetWorldPosition(level.Level, agent);
		StepScene(level.Level, 30);
		CHECK(glm::distance(GetWorldPosition(level.Level, agent), held) < 0.01f);
		CHECK(GetStatus(agents, agent) == NavAgentStatus::Stopped);
		CHECK(agents.GetState(agent)->HasDestination);
		REQUIRE(agents.Resume(agent));
		CHECK(StepUntil(level.Level, agents, agent, NavAgentStatus::Arrived, 900) < 900);

		// Warp: at once, onto the mesh; far from it, refused.
		REQUIRE(agents.Warp(agent, { 10.0f, 1.0f, 24.0f }));
		const glm::vec3 warped = GetWorldPosition(level.Level, agent);
		CHECK(glm::distance(glm::vec2(warped.x, warped.z), glm::vec2(10.0f, 24.0f)) < 0.01f);
		CHECK(std::abs(warped.y) < 0.3f);
		CHECK_FALSE(agents.Warp(agent, { 100.0f, 0.0f, 100.0f }));
		// It had arrived: warped, it stays where it was put, not walking back to where it arrived.
		StepScene(level.Level, 60);
		CHECK(glm::distance(GetWorldPosition(level.Level, agent), warped) < 0.01f);
		CHECK(GetStatus(agents, agent) == NavAgentStatus::Arrived);

		// The island cannot be reached: it walks to the floor's edge nearest to it and reports NoPath. Off the mesh: NoPath at once.
		REQUIRE(agents.SetDestination(agent, { 45.0f, 0.0f, 6.0f }));
		CHECK(StepUntil(level.Level, agents, agent, NavAgentStatus::NoPath, 1200) < 1200);
		CHECK(GetWorldPosition(level.Level, agent).x > 28.5f);
		REQUIRE(agents.SetDestination(agent, { 100.0f, 0.0f, 100.0f }));
		StepScene(level.Level, 1);
		CHECK(GetStatus(agents, agent) == NavAgentStatus::NoPath);
		CHECK_FALSE(agents.SetDestination(agent, glm::vec3(std::numeric_limits<float>::quiet_NaN())));

		// A Manual agent steers (its desired velocity) but stays where it is.
		REQUIRE(agents.SetDestination(manual, { 26.0f, 0.0f, 6.0f }));
		StepScene(level.Level, 10);
		CHECK(GetStatus(agents, manual) == NavAgentStatus::Moving);
		CHECK(glm::length(agents.GetState(manual)->DesiredVelocity) > 1.0f);
		CHECK(GetWorldPosition(level.Level, manual) == glm::vec3(20.0f, 0.0f, 6.0f));

		// Entities that are no agents.
		Entity plain = level.Level.CreateEntity("Plain");
		CHECK_FALSE(agents.HasAgent(plain));
		CHECK_FALSE(agents.SetDestination(plain, { 8.0f, 0.0f, 8.0f }));
		CHECK_FALSE(agents.GetState(plain));
		std::vector<glm::vec3> path;
		CHECK_FALSE(agents.GetPath(plain, path));
		CHECK_FALSE(agents.Stop(Entity()));
		level.Level.OnRuntimeStop();
	}

	TEST_CASE("Disabled, deactivated and destroyed agents leave the crowd; without a navigation mesh agents wait")
	{
		ScopedNavMeshPack assets(*BakeNavWalledLevel());
		Scene scene("Agents");
		Entity surface = CreateNavSurface(scene, AssetHandle::Null());
		Entity first = CreateAgent(scene, "First", { 6.0f, 0.0f, 6.0f });
		Entity second = CreateAgent(scene, "Second", { 10.0f, 0.0f, 6.0f });
		Entity third = CreateAgent(scene, "Third", { 14.0f, 0.0f, 6.0f });
		scene.OnRuntimeStart(SceneRuntimeMode::Play);
		INavAgentControl& agents = *scene.GetService<INavAgentControl>();
		NavigationSystem& system = *scene.GetSystem<NavigationSystem>();

		// No mesh yet: they wait where they are.
		REQUIRE(agents.SetDestination(first, { 20.0f, 0.0f, 6.0f }));
		StepScene(scene, 5);
		CHECK(GetStatus(agents, first) == NavAgentStatus::Pending);
		CHECK(GetWorldPosition(scene, first) == glm::vec3(6.0f, 0.0f, 6.0f));

		// Once it has loaded, they walk.
		REQUIRE(assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
		surface.GetComponent<NavMeshSurfaceComponent>().NavMesh = c_TestNavMeshHandle;
		StepScene(scene, 5);
		CHECK(system.GetCrowd().GetAgentCount() == 3);
		CHECK(GetStatus(agents, first) == NavAgentStatus::Moving);

		second.GetComponent<NavAgentComponent>().Enabled = false;
		third.AddComponent<InactiveComponent>();
		StepScene(scene, 1);
		CHECK(system.GetCrowd().GetAgentCount() == 1);
		CHECK_FALSE(agents.HasAgent(second));
		CHECK_FALSE(agents.HasAgent(third));
		scene.DestroyEntity(first);
		StepScene(scene, 1);
		CHECK(system.GetCrowd().GetAgentCount() == 0);

		// A replaced mesh (a bake without the wall) makes the crowd anew: agents walk on, straight.
		second.GetComponent<NavAgentComponent>().Enabled = true;
		REQUIRE(agents.SetDestination(second, { 10.0f, 0.0f, 24.0f }));
		StepScene(scene, 2);
		REQUIRE(assets.Manager->ReplaceLoadedAsset(c_TestNavMeshHandle, BakeNavWalledLevel(false)));
		StepScene(scene, 2);
		std::vector<glm::vec3> path;
		REQUIRE(agents.GetPath(second, path));
		CHECK(path.size() == 2);
		CHECK(StepUntil(scene, agents, second, NavAgentStatus::Arrived, 900) < 900);
		scene.OnRuntimeStop();
	}

	TEST_CASE("Two runs of the same scene steer the same, bit for bit")
	{
		const auto run = []()
		{
			AgentLevel level;
			std::vector<Entity> walkers;
			for (int index = 0; index < 6; index++)
				walkers.push_back(CreateAgent(level.Level, "Walker " + std::to_string(index), { 4.0f + 3.0f * static_cast<float>(index), 0.0f, 6.0f }));
			level.Start();
			for (int index = 0; index < 6; index++)
				level.Agents().SetDestination(walkers[static_cast<size_t>(index)], { 26.0f - 3.0f * static_cast<float>(index), 0.0f, 26.0f });
			StepScene(level.Level, 240);
			std::vector<glm::vec3> positions;
			for (const Entity walker : walkers)
				positions.push_back(GetWorldPosition(level.Level, walker));
			level.Level.OnRuntimeStop();
			return positions;
		};
		const std::vector<glm::vec3> first = run();
		const std::vector<glm::vec3> second = run();
		REQUIRE(first.size() == second.size());
		for (size_t index = 0; index < first.size(); index++)
			CHECK(first[index] == second[index]);
	}

	TEST_CASE("Agents that arrived or gave up stay at rest when the crowd grows and when a script moves them off the mesh")
	{
		AgentLevel level;
		Entity arrived = CreateAgent(level.Level, "Arrived", { 6.0f, 0.0f, 6.0f });
		Entity gaveUp = CreateAgent(level.Level, "Gave Up", { 20.0f, 0.0f, 6.0f });
		level.Start();
		INavAgentControl& agents = level.Agents();
		NavigationSystem& system = *level.Level.GetSystem<NavigationSystem>();
		REQUIRE(agents.SetDestination(arrived, { 12.0f, 0.0f, 10.0f }));
		REQUIRE(agents.SetDestination(gaveUp, { 45.0f, 0.0f, 6.0f }));
		CHECK(StepUntil(level.Level, agents, arrived, NavAgentStatus::Arrived, 900) < 900);
		CHECK(StepUntil(level.Level, agents, gaveUp, NavAgentStatus::NoPath, 1200) < 1200);
		StepScene(level.Level, 30);
		const glm::vec3 arrivedAt = GetWorldPosition(level.Level, arrived);
		const glm::vec3 gaveUpAt = GetWorldPosition(level.Level, gaveUp);

		// Forty agents spawned: the crowd grows and places every agent anew, without sending these two on again.
		const uint32_t capacity = system.GetCrowd().GetCapacity();
		for (int index = 0; index < 40; index++)
			CreateAgent(level.Level, "Spawned " + std::to_string(index), { 4.0f + 0.6f * static_cast<float>(index % 20), 0.0f, 20.0f + static_cast<float>(index / 20) });
		StepScene(level.Level, 60);
		CHECK(system.GetCrowd().GetCapacity() > capacity);
		CHECK(glm::distance(GetWorldPosition(level.Level, arrived), arrivedAt) < 0.01f);
		CHECK(glm::distance(GetWorldPosition(level.Level, gaveUp), gaveUpAt) < 0.01f);
		CHECK(GetStatus(agents, arrived) == NavAgentStatus::Arrived);
		CHECK(GetStatus(agents, gaveUp) == NavAgentStatus::NoPath);

		// A script throws the arrived one off the floor's edge (farther than a teleport): it stays where it was put.
		glm::mat4 world = level.Level.GetWorldTransform(arrived);
		world[3] = glm::vec4(0.5f, 0.0f, 10.0f, 1.0f);
		REQUIRE(level.Level.SetWorldTransform(arrived, world));
		StepScene(level.Level, 60);
		CHECK(GetWorldPosition(level.Level, arrived) == glm::vec3(0.5f, 0.0f, 10.0f));
		CHECK(GetStatus(agents, arrived) == NavAgentStatus::Arrived);
		// Put back on the floor and given a destination again, it walks.
		world[3] = glm::vec4(4.0f, 0.0f, 10.0f, 1.0f);
		REQUIRE(level.Level.SetWorldTransform(arrived, world));
		REQUIRE(agents.SetDestination(arrived, { 8.0f, 0.0f, 10.0f }));
		CHECK(StepUntil(level.Level, agents, arrived, NavAgentStatus::Arrived, 900) < 900);
		CheckSceneCaches(level.Level);
		level.Level.OnRuntimeStop();
	}

	TEST_CASE("A teleported agent keeps its destination, one placed off the mesh waits until it is on it, and a small move is walked on from")
	{
		AgentLevel level;
		Entity teleported = CreateAgent(level.Level, "Teleported", { 6.0f, 0.0f, 6.0f });
		Entity nudged = CreateAgent(level.Level, "Nudged", { 22.0f, 0.0f, 4.0f });
		Entity airborne = CreateAgent(level.Level, "Airborne", { 26.0f, 3.0f, 26.0f });
		level.Start();
		INavAgentControl& agents = level.Agents();
		REQUIRE(agents.SetDestination(teleported, { 8.0f, 0.0f, 24.0f }));
		REQUIRE(agents.SetDestination(nudged, { 22.0f, 0.0f, 12.0f }));
		REQUIRE(agents.SetDestination(airborne, { 20.0f, 0.0f, 26.0f }));
		StepScene(level.Level, 30);
		REQUIRE(GetStatus(agents, teleported) == NavAgentStatus::Moving);
		REQUIRE(GetStatus(agents, nudged) == NavAgentStatus::Moving);

		// Above the floor beyond where an agent is placed: it waits, saying so.
		CHECK(GetStatus(agents, airborne) == NavAgentStatus::Pending);
		CHECK(agents.GetState(airborne)->OffMesh);
		CHECK(GetWorldPosition(level.Level, airborne) == glm::vec3(26.0f, 3.0f, 26.0f));

		// Moved 5 m along the floor while walking (a script's respawn), 0.5 m aside (a shove), and the airborne one down.
		glm::mat4 world = level.Level.GetWorldTransform(teleported);
		world[3] += glm::vec4(5.0f, 0.0f, 0.0f, 0.0f);
		REQUIRE(level.Level.SetWorldTransform(teleported, world));
		world = level.Level.GetWorldTransform(nudged);
		world[3] += glm::vec4(0.5f, 0.0f, 0.0f, 0.0f);
		REQUIRE(level.Level.SetWorldTransform(nudged, world));
		world = level.Level.GetWorldTransform(airborne);
		world[3] = glm::vec4(26.0f, 0.0f, 26.0f, 1.0f);
		REQUIRE(level.Level.SetWorldTransform(airborne, world));
		StepScene(level.Level, 1);
		const NavAgentStatus afterTeleport = GetStatus(agents, teleported);
		CHECK((afterTeleport == NavAgentStatus::Pending || afterTeleport == NavAgentStatus::Moving));
		CHECK_FALSE(agents.GetState(airborne)->OffMesh);

		CHECK(StepUntil(level.Level, agents, teleported, NavAgentStatus::Arrived, 1200) < 1200);
		CHECK(glm::distance(GetWorldPosition(level.Level, teleported), glm::vec3(8.0f, 0.0f, 24.0f)) <= 0.25f);
		CHECK(StepUntil(level.Level, agents, nudged, NavAgentStatus::Arrived, 900) < 900);
		CHECK(glm::distance(GetWorldPosition(level.Level, nudged), glm::vec3(22.0f, 0.0f, 12.0f)) <= 0.25f);
		CHECK(StepUntil(level.Level, agents, airborne, NavAgentStatus::Arrived, 900) < 900);
		CHECK(glm::distance(GetWorldPosition(level.Level, airborne), glm::vec3(20.0f, 0.0f, 26.0f)) <= 0.25f);
		CheckSceneCaches(level.Level);
		level.Level.OnRuntimeStop();
	}

	TEST_CASE("Replaced or gone, the mesh a crowd was made on stays valid for Warp and GetPath until the crowd is made anew")
	{
		AgentLevel level;
		Entity agent = CreateAgent(level.Level, "Walker", { 8.0f, 0.0f, 8.0f });
		level.Start();
		INavAgentControl& agents = level.Agents();
		INavigationQueries& queries = *level.Level.GetService<INavigationQueries>();
		REQUIRE(agents.SetDestination(agent, { 8.0f, 0.0f, 24.0f }));
		StepScene(level.Level, 10);
		REQUIRE(GetStatus(agents, agent) == NavAgentStatus::Moving);

		// A bake replaces the asset between two steps; a query makes the new mesh before the crowd's next step.
		REQUIRE(level.Assets.Manager->ReplaceLoadedAsset(c_TestNavMeshHandle, BakeNavWalledLevel(false)));
		REQUIRE(queries.IsReadyAround({ 8.0f, 0.0f, 8.0f }, 1.0f));
		std::vector<glm::vec3> path;
		CHECK(agents.GetPath(agent, path));
		REQUIRE(agents.Warp(agent, { 10.0f, 0.0f, 6.0f }));
		CHECK(agents.GetPath(agent, path));
		// On the new mesh (no wall) it walks straight on to where it was going.
		StepScene(level.Level, 2);
		REQUIRE(agents.GetPath(agent, path));
		CHECK(path.size() == 2);
		CHECK(StepUntil(level.Level, agents, agent, NavAgentStatus::Arrived, 900) < 900);

		// The surface goes away mid-walk: Warp has no mesh to put it on, GetPath answers from what the crowd holds.
		REQUIRE(agents.SetDestination(agent, { 8.0f, 0.0f, 8.0f }));
		StepScene(level.Level, 10);
		const Entity surface = FindNavMeshSurface(level.Level);
		REQUIRE(surface);
		level.Level.DestroyEntity(surface);
		CHECK_FALSE(queries.IsReadyAround({ 8.0f, 0.0f, 8.0f }, 1.0f));
		CHECK(agents.GetPath(agent, path));
		CHECK_FALSE(agents.Warp(agent, { 10.0f, 0.0f, 6.0f }));
		StepScene(level.Level, 2);
		CHECK(GetStatus(agents, agent) == NavAgentStatus::Pending);
		level.Level.OnRuntimeStop();
	}

	TEST_CASE("Agent settings steer: no turning without AutoRotate, a new MaxSpeed at once, a Target destroyed while followed, and a "
		"Character Controller agent without a controller")
	{
		AgentLevel level;
		Entity still = CreateAgent(level.Level, "Still", { 6.0f, 0.0f, 4.0f });
		still.GetComponent<NavAgentComponent>().AutoRotate = false;
		Entity slowed = CreateAgent(level.Level, "Slowed", { 4.0f, 0.0f, 8.0f });
		Entity target = level.Level.CreateEntity("Target");
		target.GetTransform().Translation = { 26.0f, 0.0f, 12.0f };
		target.MarkModified<TransformComponent>();
		Entity follower = CreateAgent(level.Level, "Follower", { 20.0f, 0.0f, 4.0f });
		follower.GetComponent<NavAgentComponent>().Target = target.GetUUID();
		Entity bodiless = CreateAgent(level.Level, "Bodiless", { 12.0f, 0.0f, 12.0f }, NavAgentMovement::CharacterController);
		level.Start();
		INavAgentControl& agents = level.Agents();
		const glm::quat rotation = GetWorldRotation(level.Level, still);
		REQUIRE(agents.SetDestination(still, { 14.0f, 0.0f, 4.0f }));
		REQUIRE(agents.SetDestination(slowed, { 28.0f, 0.0f, 8.0f }));
		REQUIRE(agents.SetDestination(bodiless, { 4.0f, 0.0f, 12.0f }));
		StepScene(level.Level, 60);
		CHECK(std::abs(glm::dot(GetWorldRotation(level.Level, still), rotation)) > 0.99999f);
		CHECK(GetWorldPosition(level.Level, still).x > 7.0f);

		// MaxSpeed 1 while it walks: half a second later it covers 1 m/s.
		slowed.GetComponent<NavAgentComponent>().MaxSpeed = 1.0f;
		StepScene(level.Level, 60);
		const glm::vec3 before = GetWorldPosition(level.Level, slowed);
		StepScene(level.Level, 30);
		const float walked = glm::distance(GetWorldPosition(level.Level, slowed), before);
		CHECK(walked > 0.4f);
		CHECK(walked < 0.55f);

		// The Target destroyed: the follower goes on to where it last was, and arrives.
		level.Level.DestroyEntity(target);
		CHECK(StepUntil(level.Level, agents, follower, NavAgentStatus::Arrived, 900) < 900);
		CHECK(glm::distance(GetWorldPosition(level.Level, follower), glm::vec3(26.0f, 0.0f, 12.0f)) < 0.3f);

		// Told to walk a controller it does not have, it moves nothing and, stuck, gives up.
		CHECK(StepUntil(level.Level, agents, bodiless, NavAgentStatus::NoPath, 60 * 10) < 60 * 10);
		CHECK(glm::distance(GetWorldPosition(level.Level, bodiless), glm::vec3(12.0f, 0.0f, 12.0f)) < 1e-4f);
		CheckSceneCaches(level.Level);
		level.Level.OnRuntimeStop();
	}

	TEST_CASE("Agents without a mesh to walk say so once per play: no surface, or a surface not baked")
	{
		for (const bool surface : { false, true })
		{
			CAPTURE(surface);
			Scene level("Unbaked");
			if (surface)
				CreateNavSurface(level, AssetHandle::Null());
			CreateAgent(level, "Walker", { 8.0f, 0.0f, 8.0f });
			const char* warning = surface ? "of scene 'Unbaked' is not baked, so its NavAgents do not move: select it and click Bake"
				: "the scene 'Unbaked' has NavAgents but no active NavMesh Surface, so they do not move";
			for (int play = 0; play < 2; play++)
			{
				const uint64_t logStart = Log::GetBuffer().GetLatestSequence();
				level.OnRuntimeStart(SceneRuntimeMode::Play);
				StepScene(level, 30);
				CHECK(CountLogMessages(logStart, warning) == 1);
				level.OnRuntimeStop();
			}
		}

		// A scene without agents says nothing.
		Scene empty("Empty");
		const uint64_t logStart = Log::GetBuffer().GetLatestSequence();
		empty.OnRuntimeStart(SceneRuntimeMode::Play);
		StepScene(empty, 30);
		CHECK(CountLogMessages(logStart, "Navigation:") == 0);
		empty.OnRuntimeStop();
	}
}
