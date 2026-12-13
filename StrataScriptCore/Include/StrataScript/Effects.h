#pragma once

#include "StrataScript/Entity.h"
#include "StrataScript/Host.h"
#include "StrataScript/Value.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <string_view>

namespace Strata
{

	// Control of an entity's ParticleSystem component (its effect asset, seed, scales, tint and stop action are properties of
	// the "ParticleSystem" component) while the scene plays. Particles are no entities and never touch the scene; what a call
	// changes takes effect at the next fixed step. Whether an effect plays and lives is answered from its timings (durations,
	// the longest lifetimes), so it is exact on any machine. Calls fail on entities without the component or whose component
	// plays no effect, and while the scene plays without effects (the engine logs why); IsPlaying and IsAlive answer false for
	// an effect that plays nothing without a log. After play ended (OnDestroy when play stops) and on an entity being
	// destroyed, calls fail without a log.
	class ParticleSystem
	{
	public:
		explicit ParticleSystem(Entity entity)
			: m_Entity(entity)
		{
		}

		Entity GetEntity() const { return m_Entity; }

		// Starts the effect (from its start, with its start delay and prewarm, when it had finished), or resumes it after Pause.
		// An effect whose asset is still loading starts once it is in.
		bool Play() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(ParticlePlay);
			return host && Call(host->ParticlePlay);
		}

		// Stops spawning: the particles live out their lives, or vanish at once with `clear`.
		bool Stop(bool clear = false) const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(ParticleStop);
			return host && m_Entity.GetID() != 0 && host->ParticleStop(Detail::GetContext(), m_Entity.GetID(), clear);
		}

		// Freezes the effect's time and particles until Play.
		bool Pause() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(ParticlePause);
			return host && Call(host->ParticlePause);
		}

		// Clears the particles and plays from the start.
		bool Restart() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(ParticleRestart);
			return host && Call(host->ParticleRestart);
		}

		// Spawns `count` particles at the next step from the emitter of that index in the effect (-1: from every emitter that
		// spawns by itself), playing or not: a burst on a hit. Fails while the effect's asset loads (request it early:
		// Assets::RequestLoad), for an emitter the effect lacks, and while the effect is paused or its entity inactive.
		bool Emit(uint32_t count, int32_t emitter = -1) const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(ParticleEmit);
			return host && m_Entity.GetID() != 0 && host->ParticleEmit(Detail::GetContext(), m_Entity.GetID(), count, emitter);
		}

		// Spawning, or about to (its start delay running, its asset loading).
		bool IsPlaying() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(ParticleIsPlaying);
			return host && Call(host->ParticleIsPlaying);
		}

		// Spawning, or particles still alive.
		bool IsAlive() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(ParticleIsAlive);
			return host && Call(host->ParticleIsAlive);
		}

		// A user parameter of the effect's asset, by name: a Float parameter. Values given while the asset loads wait for it; a
		// name the asset lacks fails (once the asset is in).
		bool SetParameter(std::string_view name, float value) const
		{
			return SetParameterValue(name, glm::vec4(value, 0.0f, 0.0f, 0.0f));
		}

		// A Vector3 parameter.
		bool SetParameter(std::string_view name, const glm::vec3& value) const
		{
			return SetParameterValue(name, glm::vec4(value, 0.0f));
		}

		// A Color parameter (linear RGBA).
		bool SetParameter(std::string_view name, const glm::vec4& value) const
		{
			return SetParameterValue(name, value);
		}

		// Multiplies how fast the effect runs (on top of its component's SimulationSpeed): 0 holds it, 2 runs it twice as fast.
		// At least 0; clamped to at most 100 (the product with the component's too).
		bool SetSimulationSpeed(float speed) const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(ParticleSetSimulationSpeed);
			return host && m_Entity.GetID() != 0 && host->ParticleSetSimulationSpeed(Detail::GetContext(), m_Entity.GetID(), speed);
		}
	private:
		using EffectFunction = bool (*)(StrataScriptContext*, StrataScriptEntityID);

		bool Call(EffectFunction function) const
		{
			return m_Entity.GetID() != 0 && function(Detail::GetContext(), m_Entity.GetID());
		}

		bool SetParameterValue(std::string_view name, const glm::vec4& value) const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(ParticleSetParameter);
			if (!host || m_Entity.GetID() == 0)
				return false;
			const float abiValue[4] = { value.x, value.y, value.z, value.w };
			return host->ParticleSetParameter(Detail::GetContext(), m_Entity.GetID(), Detail::ToABIString(name), abiValue);
		}
	private:
		Entity m_Entity;
	};

	// An effect played without an entity (Effects::PlayAt). It ends by itself once nothing of it lives (a looping effect when it
	// is stopped), and when play stops; a default EffectInstance is none. It is not a field: a hot reload drops it.
	class EffectInstance
	{
	public:
		EffectInstance() = default;

		// Made by a successful Effects::PlayAt (it may have ended since: Effects::IsAlive).
		bool IsValid() const { return m_ID != 0; }

		bool operator==(const EffectInstance& other) const { return m_ID == other.m_ID; }
		bool operator!=(const EffectInstance& other) const { return m_ID != other.m_ID; }
	private:
		friend class Effects;

		explicit EffectInstance(uint64_t id)
			: m_ID(id)
		{
		}
	private:
		uint64_t m_ID = 0;
	};

	// Effects that belong to no entity: fire and forget (impacts, muzzle flashes, explosions).
	class Effects
	{
	public:
		// Plays a ParticleSystem asset once at a world position and rotation, scaled (scale > 0). Effects open along +Y: an impact
		// on a surface turns +Y to its normal, glm::quat(glm::vec3(0.0f, 1.0f, 0.0f), normal). An invalid instance (reported)
		// for an asset that is no particle system, a pose that is not finite, or the scene's limit of effects. An effect whose
		// asset is still loading starts once it is in: request effects early (Assets::RequestLoad). PlayAt is for effects that
		// end by themselves: a looping one plays until Effects::Stop, which a hot reload (dropping the EffectInstance) makes
		// impossible, so looping effects belong on entities (ParticleSystem).
		static EffectInstance PlayAt(AssetHandle effect, const glm::vec3& position, const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
			float scale = 1.0f)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(EffectPlayAt);
			if (!host)
				return EffectInstance();
			float abiPosition[3];
			float abiRotation[4];
			Detail::ToABIVector3(position, abiPosition);
			Detail::ToABIQuat(rotation, abiRotation);
			return EffectInstance(host->EffectPlayAt(Detail::GetContext(), effect.ID, abiPosition, abiRotation, scale));
		}

		// Stops spawning: the particles live out their lives, or vanish at once with `clear`. False once the effect has ended.
		static bool Stop(EffectInstance instance, bool clear = false)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(EffectStop);
			return host && instance.m_ID != 0 && host->EffectStop(Detail::GetContext(), instance.m_ID, clear);
		}

		// Spawning, or particles still alive.
		static bool IsAlive(EffectInstance instance)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(EffectIsAlive);
			return host && instance.m_ID != 0 && host->EffectIsAlive(Detail::GetContext(), instance.m_ID);
		}
	};

	inline ParticleSystem Entity::GetParticleSystem() const
	{
		return ParticleSystem(*this);
	}

}
