// Scripts of the Scripting.Effects tests (StrataTests/src/Scripting/ScriptEffectsTests.cpp): an entity's ParticleSystem
// driven through its play states, emits, parameters and speed, effects played without an entity, misuse, and scenes and
// engines without effects, a ParticleSystem a script adds by name; and of GPU.VFX.EndToEnd
// (StrataTests/src/VFX/GPUParticleEndToEndTests.cpp): effects a script plays and clears, drawn.

#include "TestScripts.h"

#include <glm/gtc/quaternion.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

using namespace Strata;
using namespace ScriptTests;

namespace
{

	constexpr float c_NaN = std::numeric_limits<float>::quiet_NaN();

}

// On "Fire": a ParticleSystem with Effect (a looping effect of one emitter, not played on start, with the parameters
// "Intensity" (Float), "Wind" (Vector3) and "Glow" (Color)). Drives it stage by stage in fixed steps, then plays Burst (a
// one-shot) and Effect without an entity. Steps counts this script's fixed steps; the Effects system steps after the scripts
// in each, so what a call changes shows from the next step on.
class EffectDriver : public CheckingScript
{
public:
	AssetHandle Effect;
	AssetHandle Burst;
	int32_t Steps = 0;
	int32_t Stage = 0;
	int32_t StageStart = 0;
	int32_t BurstSteps = 0; // Steps the one-shot lived
	bool Done = false;

	void OnFixedUpdate(float) override
	{
		if (Done)
			return;
		Steps++;
		ParticleSystem effect = GetEntity().GetParticleSystem();
		if (Stage == 0)
			Begin(effect);
		else if (Stage == 1)
			Drive(effect);
		else if (Stage == 2)
			StopAndWait(effect);
		else if (Stage == 3)
			PlayWithoutEntity();
		else if (Stage == 4)
			WaitForOneShot();
	}
private:
	void NextStage()
	{
		Stage++;
		StageStart = Steps;
	}

	void Begin(const ParticleSystem& effect)
	{
		Expect(effect.GetEntity() == GetEntity(), "ParticleSystem::GetEntity");
		Expect(!effect.IsPlaying() && !effect.IsAlive(), "not played on start");
		// The asset is bound at the Effects system's first step: values wait for it, emits cannot.
		Expect(effect.SetParameter("Intensity", 2.0f) && effect.SetParameter("Wind", glm::vec3(1.0f, 2.0f, 3.0f))
			&& effect.SetParameter("Glow", glm::vec4(0.5f, 0.25f, 1.0f, 1.0f)), "SetParameter waits for the asset");
		Expect(!effect.Emit(4), "Emit fails while the asset loads");
		Expect(effect.SetSimulationSpeed(2.0f), "SetSimulationSpeed");
		Expect(effect.Play() && effect.IsPlaying() && effect.IsAlive(), "Play");
		NextStage();
	}

	void Drive(const ParticleSystem& effect)
	{
		if (Steps - StageStart < 2)
			return;
		Expect(effect.Emit(5) && effect.Emit(2, 0), "Emit from every emitter and from the first");
		Expect(!effect.Emit(1, 3) && !effect.Emit(1, -2), "Emit from an emitter the effect lacks");
		Expect(!effect.SetParameter("Missing", 1.0f), "a parameter the effect lacks");
		Expect(effect.SetParameter("Intensity", 3.0f), "SetParameter once the asset is in");
		Expect(effect.Pause() && effect.IsAlive(), "Pause");
		Expect(!effect.Emit(1), "a paused effect emits nothing");
		Expect(effect.Play() && effect.IsPlaying(), "Play resumes");
		NextStage();
	}

	void StopAndWait(const ParticleSystem& effect)
	{
		const int32_t steps = Steps - StageStart;
		if (steps == 1)
		{
			Expect(effect.Stop() && !effect.IsPlaying() && effect.IsAlive(), "Stop: the particles live on");
			return;
		}
		if (effect.IsAlive() && steps < 120)
			return;
		Expect(!effect.IsAlive(), "the particles die");
		Expect(effect.Restart() && effect.IsPlaying(), "Restart");
		Expect(effect.Stop(true) && !effect.IsPlaying() && !effect.IsAlive(), "Stop(true) clears at once");
		NextStage();
	}

	void PlayWithoutEntity()
	{
		const glm::quat rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		m_Burst = Effects::PlayAt(Burst, glm::vec3(1.0f, 2.0f, 3.0f), rotation, 2.0f);
		Expect(m_Burst.IsValid() && Effects::IsAlive(m_Burst), "Effects::PlayAt");
		m_Loop = Effects::PlayAt(Effect, glm::vec3(-1.0f, 0.0f, 0.0f));
		Expect(m_Loop.IsValid() && m_Loop != m_Burst && Effects::IsAlive(m_Loop), "Effects::PlayAt with the default rotation and scale");
		Expect(Effects::Stop(m_Loop, true), "Effects::Stop");
		NextStage();
	}

	void WaitForOneShot()
	{
		if (Steps - StageStart == 1)
			Expect(!Effects::IsAlive(m_Loop) && !Effects::Stop(m_Loop), "a stopped and cleared effect ends at the step");
		if (Effects::IsAlive(m_Burst) && Steps - StageStart < 240)
			return;
		BurstSteps = Steps - StageStart;
		Expect(!Effects::IsAlive(m_Burst) && !Effects::Stop(m_Burst), "a one-shot ends by itself");
		Done = true;
	}
private:
	EffectInstance m_Burst;
	EffectInstance m_Loop;
};

ST_SCRIPT_CLASS(EffectDriver)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Effect);
	ST_SCRIPT_FIELD(Burst);
	ST_SCRIPT_FIELD(Steps);
	ST_SCRIPT_FIELD(Stage);
	ST_SCRIPT_FIELD(StageStart);
	ST_SCRIPT_FIELD(BurstSteps);
	ST_SCRIPT_FIELD(Done);
}

// On "Fire" (at the origin, its effect not played on start): plays it at the first fixed step; at the second (the assets bound
// by then) emits 5 and 2 particles on "Quiet" (an effect that spawns only when told to), sets Fire's three parameters and its
// speed, and plays Burst at (1, 2, 3), turned 90 degrees about Y and scaled 2. The test reads what reached the world.
class EffectValues : public CheckingScript
{
public:
	AssetHandle Burst;
	int32_t Steps = 0;
	bool Done = false;

	void OnFixedUpdate(float) override
	{
		if (Done)
			return;
		Steps++;
		const ParticleSystem fire = GetEntity().GetParticleSystem();
		if (Steps == 1)
		{
			Expect(fire.Play(), "Play");
			return;
		}
		const ParticleSystem quiet = Scene::FindEntityByName("Quiet").GetParticleSystem();
		Expect(quiet.Emit(5) && quiet.Emit(2, 0), "Emit from every emitter and from the first");
		Expect(fire.SetParameter("Intensity", 3.0f) && fire.SetParameter("Wind", glm::vec3(1.0f, 2.0f, 3.0f))
			&& fire.SetParameter("Glow", glm::vec4(0.5f, 0.25f, 1.0f, 1.0f)), "SetParameter of each type");
		Expect(fire.SetSimulationSpeed(2.0f), "SetSimulationSpeed");
		const glm::quat turn = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		Expect(Effects::PlayAt(Burst, glm::vec3(1.0f, 2.0f, 3.0f), turn, 2.0f).IsValid(), "Effects::PlayAt");
		Done = true;
	}
};

ST_SCRIPT_CLASS(EffectValues)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Burst);
	ST_SCRIPT_FIELD(Steps);
	ST_SCRIPT_FIELD(Done);
}

// On "Parent" (a ParticleSystem playing Effect, over "Child", which plays it too): OnDestroy stops its own effect, clears its
// child's and plays Effect where it stood, as a death effect does. A parent destroyed in play finds its child's effect
// ended (descendants are announced first); when play stops, every effect has ended. Neither is misuse: nothing is reported.
class EffectTeardown : public Script
{
public:
	AssetHandle Effect;

	void OnDestroy() override
	{
		GetEntity().GetParticleSystem().Stop();
		Scene::FindEntityByName("Child").GetParticleSystem().Stop(true);
		Effects::PlayAt(Effect, glm::vec3(0.0f, 1.0f, 0.0f));
	}
};

ST_SCRIPT_CLASS(EffectTeardown)
{
	ST_SCRIPT_FIELD(Effect);
}

// On "Plain" (no ParticleSystem): every effect function refused on it, on "Empty" (a ParticleSystem without an effect), on null
// and missing entities, and with bad values on "Fire"; effects played without an entity with bad assets, poses and scales.
// NotEffect names an asset of another type.
class EffectMisuse : public CheckingScript
{
public:
	AssetHandle Effect;
	AssetHandle NotEffect;
	bool Done = false;

	void OnUpdate(float) override
	{
		if (Done)
			return;
		Done = true;

		const StrataScriptHostAPI* host = Detail::GetHost();
		StrataScriptContext* context = Detail::GetContext();
		const ParticleSystem none = GetEntity().GetParticleSystem();
		Expect(!none.Play() && !none.Stop() && !none.Pause() && !none.Restart() && !none.Emit(1) && !none.IsPlaying() && !none.IsAlive()
			&& !none.SetParameter("Intensity", 1.0f) && !none.SetSimulationSpeed(1.0f), "an entity without a ParticleSystem");
		Expect(!ParticleSystem(Entity()).Play() && !ParticleSystem(Entity(0x1234u)).Play() && !ParticleSystem(Entity(0x1234u)).IsAlive(),
			"null and missing entities");
		const ParticleSystem empty = Scene::FindEntityByName("Empty").GetParticleSystem();
		Expect(!empty.Play() && !empty.Emit(1) && !empty.IsPlaying() && !empty.IsAlive(), "a ParticleSystem without an effect");

		Entity fire = Scene::FindEntityByName("Fire");
		const ParticleSystem effect = fire.GetParticleSystem();
		Expect(!effect.SetSimulationSpeed(-1.0f) && !effect.SetSimulationSpeed(c_NaN), "a negative or non-finite speed");
		Expect(!effect.SetParameter("Intensity", c_NaN) && !host->ParticleSetParameter(context, fire.GetID(), Detail::ToABIString("Intensity"), nullptr),
			"a non-finite or missing value");

		const glm::vec3 origin(0.0f);
		Expect(!Effects::PlayAt(AssetHandle(), origin).IsValid() && !Effects::PlayAt(NotEffect, origin).IsValid()
			&& !Effects::PlayAt(AssetHandle { 0x1234u }, origin).IsValid(), "assets that are no particle systems");
		Expect(!Effects::PlayAt(Effect, glm::vec3(c_NaN)).IsValid() && !Effects::PlayAt(Effect, origin, glm::quat(0.0f, 0.0f, 0.0f, 0.0f)).IsValid(),
			"a bad pose");
		Expect(!Effects::PlayAt(Effect, origin, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), 0.0f).IsValid()
			&& !Effects::PlayAt(Effect, origin, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), -1.0f).IsValid()
			&& !Effects::PlayAt(Effect, origin, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), c_NaN).IsValid(), "a zero, negative or non-finite scale");
		const float position[3] = { 0.0f, 1.0f, 0.0f };
		Expect(host->EffectPlayAt(context, Effect.ID, nullptr, nullptr, 1.0f) == 0, "no position");
		const uint64_t played = host->EffectPlayAt(context, Effect.ID, position, nullptr, 1.0f);
		Expect(played != 0 && host->EffectIsAlive(context, played), "no rotation: the identity");
		Expect(host->EffectStop(context, played, true), "stopped through the host");
		Expect(!Effects::Stop(EffectInstance()) && !Effects::IsAlive(EffectInstance()), "a default instance");
		Expect(!host->EffectStop(context, 777, false) && !host->EffectIsAlive(context, 777), "an instance no one played");
	}
};

ST_SCRIPT_CLASS(EffectMisuse)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Effect);
	ST_SCRIPT_FIELD(NotEffect);
	ST_SCRIPT_FIELD(Done);
}

// On "Fire": nothing plays in a scene without its Effects system (Mode 0) or on an engine without the effect functions (Mode 1).
class EffectUnavailable : public CheckingScript
{
public:
	AssetHandle Effect;
	int32_t Mode = 0;
	bool Done = false;

	void OnUpdate(float) override
	{
		if (Done)
			return;
		Done = true;

		StrataScriptHostAPI older = *Detail::GetHost();
		older.StructSize = static_cast<uint32_t>(offsetof(StrataScriptHostAPI, ParticlePlay));
		bool answered = false;
		{
			ScopedHost scoped(Mode == 1 ? &older : Detail::GetHost());
			const ParticleSystem effect = GetEntity().GetParticleSystem();
			answered = effect.Play() || effect.Stop() || effect.Pause() || effect.Restart() || effect.Emit(1) || effect.IsPlaying() || effect.IsAlive()
				|| effect.SetParameter("Intensity", 1.0f) || effect.SetParameter("Wind", glm::vec3(1.0f)) || effect.SetParameter("Glow", glm::vec4(1.0f))
				|| effect.SetSimulationSpeed(1.0f);
			const EffectInstance played = Effects::PlayAt(Effect, glm::vec3(0.0f));
			answered = answered || played.IsValid() || Effects::IsAlive(played) || Effects::Stop(played);
		}
		// The SDK refuses an invalid EffectInstance before it calls the host: ask the host itself (it has them in Mode 0).
		if (Mode == 0)
		{
			const StrataScriptHostAPI* host = Detail::GetHost();
			answered = answered || host->EffectStop(Detail::GetContext(), 777, false) || host->EffectIsAlive(Detail::GetContext(), 777);
		}
		Expect(!answered, "nothing plays");
	}
};

ST_SCRIPT_CLASS(EffectUnavailable)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Effect);
	ST_SCRIPT_FIELD(Mode);
	ST_SCRIPT_FIELD(Done);
}

// On "Glow" (a ParticleSystem with Effect, not played on start) in GPU.VFX.EndToEnd: plays it at the first fixed step; at
// step 40 stops it, clearing its particles, and plays Effect without an entity at (2, 0, 0); at step 80 stops that one,
// clearing it too. The test draws the scene between the steps: what a script plays and clears reaches the GPU's particles.
class EffectShow : public Script
{
public:
	AssetHandle Effect;
	int32_t Steps = 0;
	bool Done = false;

	// Counts every step, also after Done (the test waits for steps past it).
	void OnFixedUpdate(float) override
	{
		Steps++;
		if (Done)
			return;
		ParticleSystem effect = GetEntity().GetParticleSystem();
		if (Steps == 1)
		{
			effect.Play();
		}
		else if (Steps == 40)
		{
			effect.Stop(true);
			m_Played = Effects::PlayAt(Effect, glm::vec3(2.0f, 0.0f, 0.0f));
		}
		else if (Steps == 80)
		{
			Effects::Stop(m_Played, true);
			Done = true;
		}
	}
private:
	EffectInstance m_Played;
};

ST_SCRIPT_CLASS(EffectShow)
{
	ST_SCRIPT_FIELD(Effect);
	ST_SCRIPT_FIELD(Steps);
	ST_SCRIPT_FIELD(Done);
}

// On "Plain" (no ParticleSystem) in Scripting.Effects: adds a ParticleSystem by name and names Effect in it; the effect plays
// on its own (Play On Start), and the script waits until it is alive.
class EffectAdder : public CheckingScript
{
public:
	AssetHandle Effect;
	int32_t Steps = 0;
	bool Done = false;

	void OnFixedUpdate(float) override
	{
		if (Done)
			return;
		Steps++;
		Entity self = GetEntity();
		if (Steps == 1)
		{
			Expect(!self.HasComponent("ParticleSystem"), "no ParticleSystem before the script adds one");
			Expect(self.AddComponent("ParticleSystem") && self.HasComponent("ParticleSystem"), "AddComponent ParticleSystem by name");
			Expect(self.SetProperty("ParticleSystem", "Effect", Effect), "the effect named by property");
			return;
		}
		const ParticleSystem effect = self.GetParticleSystem();
		if (!effect.IsAlive() && Steps < 120)
			return;
		Expect(effect.IsAlive() && effect.IsPlaying(), "the added effect plays");
		Done = true;
	}
};

ST_SCRIPT_CLASS(EffectAdder)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Effect);
	ST_SCRIPT_FIELD(Steps);
	ST_SCRIPT_FIELD(Done);
}
