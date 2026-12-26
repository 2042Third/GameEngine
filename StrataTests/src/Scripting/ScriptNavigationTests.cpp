#include <doctest/doctest.h>

#include "Navigation/NavigationTestUtils.h"
#include "Scripting/ScriptTestUtils.h"
#include "Strata/Core/Log.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scripting/ScriptSystem.h"
#include "TestHelpers.h"

using namespace Strata;
using namespace Strata::Tests;

TEST_SUITE("Scripting.Navigation")
{
	TEST_CASE("Scripts find paths, closest points, walls and random points on the scene's navigation mesh; misuse is reported and older engines "
		"answer nothing")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		ScopedNavMeshPack assets(*BakeNavWalledLevel());
		REQUIRE(assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
		Scene scene("Navigation");
		CreateNavSurface(scene, c_TestNavMeshHandle);
		Entity tester = scene.CreateEntity("Tester");
		AddScriptEntry(tester, "NavigationQueries");
		const uint64_t logStart = Log::GetBuffer().GetLatestSequence();
		scene.OnRuntimeStart();
		RunFrames(scene, 2);

		const ScriptSystem& system = GetScriptSystem(scene);
		CHECK(GetField<bool>(system, tester, "NavigationQueries", "Done"));
		CheckScriptChecks(system, tester, "NavigationQueries", 31);
		CHECK(CountLogMessages(logStart, "NavFindPathAndDoor (called by script 'NavigationQueries' on entity 'Tester'): the start must be finite") == 1);
		CHECK(CountLogMessages(logStart, "the goal pointer is null") == 1);
		CHECK(CountLogMessages(logStart, "the points pointer is null but the capacity is not 0") == 1);
		CHECK(CountLogMessages(logStart, "the distance must be finite and above 0") == 2);
		CHECK(CountLogMessages(logStart, "the radius must be finite and not negative") == 2);
		CHECK(CountLogMessages(logStart, "the output pointer is null") == 2);
		CHECK(CountLogMessages(logStart, "the position pointer is null") == 2);
		CHECK(CountLogMessages(logStart, "the start pointer is null") == 1);
		CHECK_FALSE(engine->IsFaulted());
		scene.OnRuntimeStop();
	}

	TEST_CASE("Before the scene has a navigation mesh, paths are not ready, walks stop at once and the other queries answer nothing, without a report")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene("Navigation");
		CreateNavSurface(scene, AssetHandle());
		Entity tester = scene.CreateEntity("Tester");
		AddScriptEntry(tester, "NavigationNotReady");
		const uint64_t logStart = Log::GetBuffer().GetLatestSequence();
		scene.OnRuntimeStart();
		RunFrames(scene, 2);

		const ScriptSystem& system = GetScriptSystem(scene);
		CHECK(GetField<bool>(system, tester, "NavigationNotReady", "Done"));
		CheckScriptChecks(system, tester, "NavigationNotReady", 4);
		CHECK(CountLogMessages(logStart, "NavigationNotReady") == 0);
		CHECK_FALSE(engine->IsFaulted());
		scene.OnRuntimeStop();
	}

	TEST_CASE("Scripts learn which shut door is in the way of a path and of an agent, and open it; an engine that predates doors names none")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		ScopedNavMeshPack assets(*BakeNavDoorLevel());
		REQUIRE(assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
		Scene scene("Navigation");
		CreateNavSurface(scene, c_TestNavMeshHandle);
		CreateNavDoor(scene);
		Entity walker = scene.CreateEntity("Walker");
		walker.GetTransform().Translation = { 14.0f, 0.0f, 13.0f };
		walker.MarkModified<TransformComponent>();
		walker.AddComponent<NavAgentComponent>().Movement = NavAgentMovement::Transform;
		AddScriptEntry(walker, "NavigationDoorDriver");
		const uint64_t logStart = Log::GetBuffer().GetLatestSequence();
		scene.OnRuntimeStart();
		const ScriptSystem& system = GetScriptSystem(scene);
		const float step = scene.GetSettings().FixedTimestep;
		for (int frame = 0; frame < 4000 && !GetField<bool>(system, walker, "NavigationDoorDriver", "Done"); frame++)
			RunFrames(scene, 1, step);

		CHECK(GetField<bool>(system, walker, "NavigationDoorDriver", "Done"));
		CheckScriptChecks(system, walker, "NavigationDoorDriver", 13);
		// Half a second at most.
		CHECK(GetField<int32_t>(system, walker, "NavigationDoorDriver", "StepsToMove") <= 30);
		CHECK(CountLogMessages(logStart, "NavFindPathAndDoor (called by script 'NavigationDoorDriver' on entity 'Walker'): the goal pointer is null") == 1);
		CHECK(CountLogMessages(logStart, "'Door' is no navigation agent") == 1);
		CHECK_FALSE(engine->IsFaulted());
		scene.OnRuntimeStop();
	}

	TEST_CASE("Scripts send a navigation agent behind the wall, stop, resume and warp it; misuse is reported and older engines answer nothing")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		ScopedNavMeshPack assets(*BakeNavWalledLevel());
		REQUIRE(assets.Manager->LoadAssetSync(c_TestNavMeshHandle));
		Scene scene("Navigation");
		CreateNavSurface(scene, c_TestNavMeshHandle);
		Entity walker = scene.CreateEntity("Walker");
		walker.GetTransform().Translation = { 8.0f, 0.0f, 8.0f };
		walker.MarkModified<TransformComponent>();
		walker.AddComponent<NavAgentComponent>().Movement = NavAgentMovement::Transform;
		AddScriptEntry(walker, "NavigationAgentDriver");
		Entity tester = scene.CreateEntity("Tester");
		AddScriptEntry(tester, "NavigationAgentMisuse");
		const uint64_t logStart = Log::GetBuffer().GetLatestSequence();
		scene.OnRuntimeStart();
		const ScriptSystem& system = GetScriptSystem(scene);
		const float step = scene.GetSettings().FixedTimestep;
		for (int frame = 0; frame < 4000 && !GetField<bool>(system, walker, "NavigationAgentDriver", "Done"); frame++)
			RunFrames(scene, 1, step);

		CHECK(GetField<bool>(system, walker, "NavigationAgentDriver", "Done"));
		CheckScriptChecks(system, walker, "NavigationAgentDriver", 13);
		CHECK(GetField<bool>(system, tester, "NavigationAgentMisuse", "Done"));
		CheckScriptChecks(system, tester, "NavigationAgentMisuse", 10);
		CHECK(CountLogMessages(logStart, "'Tester' is no navigation agent (an active entity with an enabled NavAgent component)") > 0);
		CHECK(CountLogMessages(logStart, "NavAgentSetDestination (called by script 'NavigationAgentMisuse' on entity 'Tester'): the destination must be finite") == 1);
		CHECK(CountLogMessages(logStart, "the destination pointer is null") == 1);
		CHECK(CountLogMessages(logStart, "NavAgentGetState (called by script 'NavigationAgentMisuse' on entity 'Tester'): the output pointer is null") == 1);
		CHECK(CountLogMessages(logStart, "NavAgentGetPath (called by script 'NavigationAgentMisuse' on entity 'Tester'): the points pointer is null") == 1);
		CHECK(CountLogMessages(logStart, "NavigationAgentDriver") == 0);
		CHECK_FALSE(engine->IsFaulted());
		scene.OnRuntimeStop();
	}
}
