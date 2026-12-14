#include "stpch.h"
#include "Strata/Navigation/NavigationRegistration.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/Assert.h"
#include "Strata/Navigation/NavMeshAsset.h"

#include <DetourAssert.h>
#include <RecastAssert.h>

namespace Strata
{

	namespace
	{

		// Recast's and Detour's asserts go through the engine's assert handling (logging, debugger break, test handlers), as
		// box3d's do. They are compiled out of Dist with ST_CORE_ASSERT (RC_DISABLE_ASSERTS, Strata/vendor/CMakeLists.txt).
		void NavigationAssertFailed(const char* expression, const char* file, int line)
		{
			const AssertAction action = Detail::HandleAssertFailure(true, false, expression ? expression : "", file ? file : "", line, "Recast/Detour assertion");
			if (action == AssertAction::Break)
				ST_DEBUGBREAK();
		}

	}

	void RegisterNavigationModule()
	{
		// Process-wide hooks, set once while the composition root registers the modules.
		rcAssertFailSetCustom(&NavigationAssertFailed);
		dtAssertFailSetCustom(&NavigationAssertFailed);

		// Navigation meshes are validated and their Detour tiles made on the load job; a large one stops once the load is
		// given up.
		AssetLoaderRegistry::Register(AssetType::NavMesh, [](const AssetMetadata&, AssetLoadData& data, std::string* outError) -> Ref<Asset>
		{
			return NavMeshAsset::Deserialize(data.GetBytes(), outError, [&data]() { return data.IsCancelled(); });
		});
	}

}
