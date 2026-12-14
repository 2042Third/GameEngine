#include "stpch.h"
#include "Strata/Navigation/NavigationRegistration.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/Assert.h"
#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Navigation/NavigationSystem.h"
#include "Strata/Scene/SceneSystem.h"

#include <DetourAssert.h>
#include <RecastAssert.h>

namespace Strata
{

#if !defined(RC_DISABLE_ASSERTS)
	namespace
	{

		// Recast's and Detour's asserts go through the engine's assert handling (logging, debugger break, test handlers), as
		// box3d's do. They are compiled out of Dist with ST_CORE_ASSERT (RC_DISABLE_ASSERTS, Strata/vendor/CMakeLists.txt),
		// and Detour then has no hook to set.
		void NavigationAssertFailed(const char* expression, const char* file, int line)
		{
			const AssertAction action = Detail::HandleAssertFailure(true, false, expression ? expression : "", file ? file : "", line, "Recast/Detour assertion");
			if (action == AssertAction::Break)
				ST_DEBUGBREAK();
		}

	}
#endif

	void RegisterNavigationModule()
	{
#if !defined(RC_DISABLE_ASSERTS)
		// Process-wide hooks, set once while the composition root registers the modules.
		rcAssertFailSetCustom(&NavigationAssertFailed);
		dtAssertFailSetCustom(&NavigationAssertFailed);
#endif

		// Navigation meshes are validated and their Detour tiles made on the load job; a large one stops once the load is
		// given up.
		AssetLoaderRegistry::Register(AssetType::NavMesh, [](const AssetMetadata&, AssetLoadData& data, std::string* outError) -> Ref<Asset>
		{
			return NavMeshAsset::Deserialize(data.GetBytes(), outError, [&data]() { return data.IsCancelled(); });
		});

		RegisterNavigationComponents();

		// After the scripts, whose requests it answers within their step, and before physics, which moves what it steers.
		SceneSystemDescriptor descriptor = MakeSceneSystemDescriptor<NavigationSystem>("Navigation", false, [](Scene& scene) { return CreateScope<NavigationSystem>(scene); });
		descriptor.AfterIfPresent = { "Scripting" };
		descriptor.BeforeIfPresent = { "Physics" };
		descriptor.ProfileStage = "Scene.Navigation";
		const bool registered = SceneSystemRegistry::Register(std::move(descriptor));
		ST_CORE_VERIFY(registered, "The navigation module could not register its scene system");
	}

}
