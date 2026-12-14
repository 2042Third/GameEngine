// The effect API of scripts (ParticleSystem, Effects, EffectInstance) on "Script Effect": a ParticleSystem playing the feature
// effect (Effects/Feature.stparticles), not on start. Its play states, emits, parameters and speed, and the same effect played
// without an entity.

#include "FeatureScript.h"

using namespace Strata;
using namespace FeatureTest;

// The effect's asset streams in (the game runtime loads it in the background) and is bound at the Effects system's next step:
// emits wait for it (they fail while it loads), and every phase waits at most c_MaxWaitSteps fixed steps. State that spans
// steps is kept in fields, since the module is reloaded halfway through play; an EffectInstance is not one (the reload
// drops it), so the effect played without an entity is checked within the phase that plays it.
class EffectFeatures : public FeatureScript
{
public:
	static constexpr int32_t c_MaxWaitSteps = 600;

	int32_t Phase = 0;
	int32_t WaitSteps = 0;
	int32_t LoadedSteps = 0; // Fixed steps since the asset was in

	void OnCreate() override
	{
		Journal(*this, "EffectFeatures", "OnCreate");
		Expect(Assets::RequestLoad(GetEffect()), "request the effect");
	}

	void OnFixedUpdate(float) override
	{
		if (Completed)
			return;

		const ParticleSystem effect = GetEntity().GetParticleSystem();
		if (Phase == 0)
		{
			Expect(effect.GetEntity() == GetEntity(), "ParticleSystem::GetEntity");
			Expect(!effect.IsPlaying() && !effect.IsAlive(), "the effect does not play on start");
			Expect(effect.SetParameter("Intensity", 2.0f) && effect.SetParameter("Wind", glm::vec3(0.5f, 0.0f, 0.0f))
				&& effect.SetParameter("Glow", glm::vec4(1.0f, 0.6f, 0.3f, 1.0f)), "ParticleSystem::SetParameter");
			Expect(effect.SetSimulationSpeed(1.5f), "ParticleSystem::SetSimulationSpeed");
			Expect(effect.Play() && effect.IsPlaying() && effect.IsAlive(), "ParticleSystem::Play");
			Advance();
		}
		else if (Phase == 1)
		{
			// Two steps after the asset is in, the Effects system has bound it.
			if (Assets::IsLoaded(GetEffect()))
				LoadedSteps++;
			if (!Waited(LoadedSteps >= 2, "the effect's asset loads"))
				return;
			Expect(effect.Emit(8) && effect.Emit(4, 0), "ParticleSystem::Emit");
			Expect(effect.Pause() && effect.IsAlive(), "ParticleSystem::Pause");
			Expect(effect.Play() && effect.IsPlaying(), "ParticleSystem::Play resumes");
			Advance();
		}
		else if (Phase == 2)
		{
			Expect(effect.Stop() && !effect.IsPlaying() && effect.IsAlive(), "ParticleSystem::Stop: the particles live on");
			Expect(effect.Restart() && effect.IsPlaying(), "ParticleSystem::Restart");
			Expect(effect.Stop(true) && !effect.IsAlive(), "ParticleSystem::Stop(true) clears");

			const glm::quat turn = glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f));
			const EffectInstance played = Effects::PlayAt(GetEffect(), GetTransform().GetWorldPosition() + glm::vec3(0.0f, 1.0f, 0.0f), turn, 0.5f);
			Expect(played.IsValid() && Effects::IsAlive(played), "Effects::PlayAt");
			Expect(Effects::Stop(played, true) && !Effects::IsAlive(played) && !Effects::Stop(played), "Effects::Stop");

			// The entity's effect plays on to the end of the run.
			Expect(effect.Play(), "the effect plays again");
			Completed = true;
		}
	}
private:
	AssetHandle GetEffect() const
	{
		return GetEntity().GetProperty<AssetHandle>("ParticleSystem", "Effect").value_or(AssetHandle());
	}

	void Advance()
	{
		Phase++;
		WaitSteps = 0;
	}

	// True once `condition` holds; a failed check (and the end of the scenario) after c_MaxWaitSteps steps without it.
	bool Waited(bool condition, std::string_view description)
	{
		if (condition)
			return true;
		if (++WaitSteps < c_MaxWaitSteps)
			return false;
		Expect(false, description);
		Completed = true;
		return false;
	}
};

ST_SCRIPT_CLASS(EffectFeatures)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Completed);
	ST_SCRIPT_FIELD(Phase);
	ST_SCRIPT_FIELD(WaitSteps);
	ST_SCRIPT_FIELD(LoadedSteps);
}
