#pragma once

namespace Strata
{

	// Registers the navigation module with the engine's registries and routes Recast's and Detour's asserts to the engine's
	// assert handling. Called by Engine::RegisterBuiltinModules only.
	void RegisterNavigationModule();

}
