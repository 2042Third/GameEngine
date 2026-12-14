#include "stpch.h"
#include "Strata/Physics/PhysicsRegistration.h"

#include "Strata/Core/SettingsRegistry.h"
#include "Strata/Physics/PhysicsSimulationSettings.h"
#include "Strata/Physics/PhysicsStaticGeometry.h"
#include "Strata/Physics/PhysicsSystem.h"
#include "Strata/Scene/SceneSystem.h"
#include "Strata/Scene/StaticGeometry.h"

namespace Strata
{

	void RegisterPhysicsModule()
	{
		RegisterPhysicsComponents();
		const bool sectionRegistered = SettingsRegistry::GetProcessRegistry().Register(PhysicsSimulationSettings::MakeSection());
		ST_CORE_VERIFY(sectionRegistered, "The physics module could not register its settings section");

		// Physics simulates what the scripts moved this frame (another module's system: a soft constraint). It also runs in the
		// editor's simulate mode.
		SceneSystemDescriptor descriptor = MakeSceneSystemDescriptor<PhysicsSystem>("Physics", true, [](Scene& scene) { return CreateScope<PhysicsSystem>(scene); });
		descriptor.AfterIfPresent = { "Scripting" };
		descriptor.ProfileStage = "Scene.Physics";
		// A loaded scene's bodies are built while its load prepares it, so that the frame it starts in builds none.
		descriptor.PrepareLoadedScene = &PhysicsSystem::PrepareLoadedScene;
		const bool registered = SceneSystemRegistry::Register(std::move(descriptor));
		ST_CORE_VERIFY(registered, "The physics module could not register its scene system");

		// Static colliders are the solid ground other modules (navigation) bake from.
		const bool gathererRegistered = StaticGeometryRegistry::Register("Colliders", &GatherStaticColliders);
		ST_CORE_VERIFY(gathererRegistered, "The physics module could not register its static geometry");
	}

}
