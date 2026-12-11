#include "stpch.h"
#include "Strata/VFX/VFXComponents.h"

#include "Strata/Reflection/ComponentRegistry.h"
#include "Strata/Reflection/PropertyOptions.h"
#include "Strata/VFX/VFXRegistration.h"

namespace Strata
{

	void RegisterVFXComponents()
	{
		ComponentRegistry::Register<ParticleSystemComponent>("ParticleSystem")
			.DisplayName("Particle System")
			.Category("Effects")
			.AssetProperty("Effect", &ParticleSystemComponent::Effect, AssetType::ParticleSystem, { .Tooltip = "The particle effect it plays (.stparticles)" })
			.Property("PlayOnStart", &ParticleSystemComponent::PlayOnStart, WithTooltip({}, "Plays when the scene starts running"))
			.Property("Seed", &ParticleSystemComponent::Seed, WithTooltip({}, "Its random numbers; 0: from the entity, so effects differ but repeat run to run"))
			.Property("SimulationSpeed", &ParticleSystemComponent::SimulationSpeed, WithTooltip(Range(0.0f, 100.0f, 0.01f), "Times the effect's time"))
			.Property("SpawnScale", &ParticleSystemComponent::SpawnScale, WithTooltip(Range(0.0f, 100.0f, 0.01f), "Times every spawn rate and burst count"))
			.Property("SizeScale", &ParticleSystemComponent::SizeScale, WithTooltip(Range(0.0f, 100.0f, 0.01f), "Times every particle's size"))
			.Property("Tint", &ParticleSystemComponent::Tint, WithTooltip(Color(), "Times every particle's color (linear) and alpha"))
			.Property("Brightness", &ParticleSystemComponent::Brightness, WithTooltip(Range(0.0f, c_Unbounded, 0.01f), "Times every particle's emission"))
			.Property("CullDistance", &ParticleSystemComponent::CullDistance,
				WithTooltip(Range(0.0f, c_Unbounded, 1.0f), "Meters from the camera beyond which it neither simulates nor draws; 0: the effect's own"))
			.EnumProperty("StopAction", &ParticleSystemComponent::StopAction,
				{ { "None", 0, "None" }, { "Deactivate", 1, "Deactivate" }, { "Destroy", 2, "Destroy" } },
				{ .Tooltip = "What happens to the entity once the effect has finished: nothing, deactivated, or destroyed" });
	}

}
