#pragma once

namespace Strata
{

	// Registers the VFX module with the engine's registries: the ParticleSystem component, the ParticleSystem asset loader,
	// the built-in particle module types (ParticleModuleRegistry's process registry), the "Effects" scene system
	// (EffectsSystem) and the particle renderer's effect pass (ParticleRenderer). Called by Engine::RegisterBuiltinModules only.
	void RegisterVFXModule();

	// Registers the ParticleSystem component (VFXComponents.cpp); part of RegisterVFXModule.
	void RegisterVFXComponents();

}
