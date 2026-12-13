#include "stpch.h"
#include "Strata/VFX/VFXComponents.h"

#include "Strata/Reflection/ComponentRegistry.h"
#include "Strata/Reflection/PropertyOptions.h"
#include "Strata/VFX/VFXRegistration.h"

namespace Strata
{

	void RegisterVFXComponents()
	{
		// Hidden (not in the Inspector, Add Component or the entity commands) until particles are drawn and edited: the effect
		// integration (VI) removes the flag with the renderer's pass and the effect editor. Scenes keep it either way.
		ComponentRegistry::Register<ParticleSystemComponent>("ParticleSystem")
			.DisplayName("Particle System")
			.Category("Effects")
			.Description("Plays a particle effect (.stparticles) at the entity: fire, smoke, sparks, dust. Its particles are not entities")
			.Flags(ComponentFlags::Hidden)
			.AssetProperty("Effect", &ParticleSystemComponent::Effect, AssetType::ParticleSystem, { .Tooltip = "The particle effect it plays (.stparticles)" })
			.Property("PlayOnStart", &ParticleSystemComponent::PlayOnStart,
				WithTooltip({}, "Plays when the scene starts running, and again when its entity is activated after the effect finished"))
			.Property("Seed", &ParticleSystemComponent::Seed,
				WithTooltip({}, "The seed of its random numbers; 0 takes one from the entity, so copies differ but every run repeats"))
			.Property("SimulationSpeed", &ParticleSystemComponent::SimulationSpeed,
				WithTooltip(Range(0.0f, 100.0f, 0.01f), "Multiplies how fast the effect runs (2: twice as fast, 0: frozen)"))
			.Property("SpawnScale", &ParticleSystemComponent::SpawnScale, WithTooltip(Range(0.0f, 100.0f, 0.01f), "Multiplies every spawn rate and burst count"))
			.Property("SizeScale", &ParticleSystemComponent::SizeScale, WithTooltip(Range(0.0f, 100.0f, 0.01f), "Multiplies every particle's size"))
			.Property("Tint", &ParticleSystemComponent::Tint, WithTooltip(Color(), "Multiplies every particle's color (linear) and alpha"))
			.Property("Brightness", &ParticleSystemComponent::Brightness, WithTooltip(Range(0.0f, c_Unbounded, 0.01f), "Multiplies every particle's emission"))
			.Property("CullDistance", &ParticleSystemComponent::CullDistance,
				WithTooltip(Range(0.0f, c_Unbounded, 1.0f), "Meters from the camera (its bounds' nearest point) beyond which views draw none of it; it keeps simulating, so it "
					"returns as it would have been. 0: the effect's own"))
			.EnumProperty("StopAction", &ParticleSystemComponent::StopAction,
				{ { "None", 0, "None" }, { "Deactivate", 1, "Deactivate" }, { "Destroy", 2, "Destroy" } },
				{ .Tooltip = "What happens to the entity once the effect has finished (looping effects finish only once stopped): nothing, "
					"deactivated (activating it plays it again), or destroyed" });
	}

}
