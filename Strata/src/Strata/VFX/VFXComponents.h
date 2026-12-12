#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/UUID.h"

#include <glm/glm.hpp>

#include <cstdint>

namespace Strata
{

	// What happens to a ParticleSystem's entity once its effect has finished (nothing spawning, nothing alive).
	enum class ParticleStopAction : uint8_t
	{
		None = 0,
		Deactivate, // The entity is deactivated (an InactiveComponent)
		Destroy     // The entity is destroyed, as scripts destroy it (deferred to the frame's end)
	};

	// The VFX module's component (registered by RegisterVFXComponents): plays a particle effect asset at the entity. Its
	// particles are not entities and never write the scene; the scene's ParticleWorld keeps the effect's bookkeeping.
	struct ParticleSystemComponent
	{
		AssetHandle Effect = UUID::Null(); // A ParticleSystem asset (".stparticles")
		bool PlayOnStart = true;           // Plays when the scene starts running (or the component is added while it runs), and when its entity is activated after the effect finished
		uint32_t Seed = 0;                 // 0: from the entity's UUID, so a scene's effects differ but repeat run to run
		float SimulationSpeed = 1.0f;      // Multiplies how fast the effect runs
		float SpawnScale = 1.0f;           // Multiplies every spawn rate and burst count (instances scale their pool ranges with it)
		float SizeScale = 1.0f;            // Multiplies every particle's size
		glm::vec4 Tint = glm::vec4(1.0f);  // Multiplies every particle's color (linear)
		float Brightness = 1.0f;           // Multiplies every particle's emission
		float CullDistance = 0.0f;         // Meters beyond which it neither simulates nor draws; 0: the asset's (read by the renderer's pass, V2)
		ParticleStopAction StopAction = ParticleStopAction::None;
	};

}
