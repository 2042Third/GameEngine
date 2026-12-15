#include "stpch.h"
#include "Strata/VFX/VFXRegistration.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/Assert.h"
#include "Strata/Core/Log.h"
#include "Strata/Renderer/TransientLights.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneSystem.h"
#include "Strata/VFX/EffectsSystem.h"
#include "Strata/VFX/ParticleModules.h"
#include "Strata/VFX/ParticleRenderer.h"
#include "Strata/VFX/ParticleSystemAsset.h"
#include "Strata/VFX/ParticleWorld.h"

namespace Strata
{

	void RegisterVFXModule()
	{
		RegisterVFXComponents();
		// The module types effect documents use (the process registry is frozen once every module registered).
		RegisterBuiltinParticleModules(ParticleModuleRegistry::GetProcessRegistry());

		// Effects are stored as their JSON source; what a document has that this engine does not know is logged, not refused.
		AssetLoaderRegistry::Register(AssetType::ParticleSystem, [](const AssetMetadata& metadata, std::span<const uint8_t> data, std::string* outError) -> Ref<Asset>
		{
			std::vector<std::string> warnings;
			Ref<ParticleSystemAsset> asset = ParticleSystemAsset::Deserialize(data, outError, &warnings);
			for (const std::string& warning : warnings)
				ST_CORE_WARN("Particle system '{}': {}", metadata.Name, warning);
			return asset;
		});

		// After physics and animation, so that emitters on bodies and joints read the step's poses; both are other modules'
		// systems (soft constraints). Effects cost no gameplay, so they run in simulate mode too.
		SceneSystemDescriptor descriptor = MakeSceneSystemDescriptor<EffectsSystem>("Effects", true, [](Scene& scene) { return CreateScope<EffectsSystem>(scene); });
		descriptor.AfterIfPresent = { "Physics", "Animation" };
		descriptor.ProfileStage = "Scene.Effects";
		const bool registered = SceneSystemRegistry::Register(std::move(descriptor));
		ST_CORE_VERIFY(registered, "The VFX module could not register its scene system");

		// The particles' pass of every renderer (simulated on the GPU by the simulation it is given) and its GPU stages.
		RegisterParticleRenderer();

		// The Light modules' lights reach the scene's lights through the renderer's registry (the renderer never includes VFX).
		TransientLightRegistry::Register("Effects", [](const Scene& scene, std::vector<TransientLight>& outLights)
		{
			if (const ParticleWorld* world = ParticleWorld::Find(scene))
				world->GetTransientLights(scene.GetStepAlpha(), outLights);
		});
	}

}
