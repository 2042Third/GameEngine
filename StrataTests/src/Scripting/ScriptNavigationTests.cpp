#include <doctest/doctest.h>

#include "Navigation/NavigationTestUtils.h"
#include "Scripting/ScriptTestUtils.h"
#include "Strata/Core/Log.h"
#include "Strata/Navigation/NavigationComponents.h"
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
		CHECK(CountLogMessages(logStart, "NavFindPath (called by script 'NavigationQueries' on entity 'Tester'): the start must be finite") == 1);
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
}
