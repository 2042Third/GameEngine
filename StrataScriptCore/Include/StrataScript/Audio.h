#pragma once

#include "StrataScript/Entity.h"
#include "StrataScript/Host.h"
#include "StrataScript/Value.h"

#include <glm/glm.hpp>

#include <cstdint>

namespace Strata
{

	// The volume groups of a game's sound, each with a volume of its own beside the master volume (Audio::SetGroupVolume): an
	// AudioSource's is its property "Group", a one-shot's an argument.
	enum class AudioGroup : uint32_t
	{
		Effects = StrataScriptAudioGroup_Effects, // Whatever is not music: impacts, footsteps, ambience, the interface
		Music = StrataScriptAudioGroup_Music
	};

	// Playback of an entity's AudioSource component while the scene plays. The clip, volume, pitch, looping and 3D
	// settings are properties of the "AudioSource" component (Entity::GetProperty/SetProperty; they apply at once).
	// Calls fail on entities without an AudioSource component, on inactive entities and while the scene plays without
	// audio (the engine logs why).
	class AudioSource
	{
	public:
		explicit AudioSource(Entity entity)
			: m_Entity(entity)
		{
		}

		Entity GetEntity() const { return m_Entity; }

		// Starts the clip, or resumes it where Pause left it. A clip that is still loading starts once it is ready.
		bool Play()
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AudioPlay);
			return host && Call(host->AudioPlay);
		}

		// Halts playback and keeps the position.
		bool Pause()
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AudioPause);
			return host && Call(host->AudioPause);
		}

		// Halts playback and rewinds.
		bool Stop()
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AudioStop);
			return host && Call(host->AudioStop);
		}

		// Playing, or about to play (the clip is still loading, or the scene is paused).
		bool IsPlaying() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AudioIsPlaying);
			return host && Call(host->AudioIsPlaying);
		}

		// Moves the playback position, in seconds from the start of the clip.
		bool Seek(float seconds)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AudioSeek);
			return host && m_Entity.GetID() != 0 && host->AudioSeek(Detail::GetContext(), m_Entity.GetID(), seconds);
		}

		// Seconds into the clip (0 when the source cannot be reached).
		float GetPlaybackPosition() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AudioGetPlaybackPosition);
			return host && m_Entity.GetID() != 0 ? host->AudioGetPlaybackPosition(Detail::GetContext(), m_Entity.GetID()) : 0.0f;
		}
	private:
		using SourceFunction = bool (*)(StrataScriptContext*, StrataScriptEntityID);

		bool Call(SourceFunction function) const
		{
			return m_Entity.GetID() != 0 && function(Detail::GetContext(), m_Entity.GetID());
		}
	private:
		Entity m_Entity;
	};

	// Sounds of the scene that belong to no entity, and the volumes of the game's sound.
	class Audio
	{
	public:
		// Plays a clip once, without spatialization (interface sounds, music stingers). The sound pauses and stops with the
		// scene. A clip that takes longer than a quarter second to load is dropped: request clips early
		// (Assets::RequestLoad). volume >= 0, pitch > 0 (1 is the clip's own pitch).
		// A music stinger names its group, Music, to follow the players' music volume; an engine that predates the groups plays
		// it all the same.
		static bool PlayOneShot(AssetHandle clip, float volume = 1.0f, float pitch = 1.0f, AudioGroup group = AudioGroup::Effects)
		{
			if (const StrataScriptHostAPI* host = group != AudioGroup::Effects ? ST_SCRIPT_DETAIL_HOST_WITH(AudioPlayOneShotInGroup) : nullptr)
				return host->AudioPlayOneShotInGroup(Detail::GetContext(), clip.ID, nullptr, volume, pitch, static_cast<uint32_t>(group));
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AudioPlayOneShot);
			return host && host->AudioPlayOneShot(Detail::GetContext(), clip.ID, volume, pitch);
		}

		// Plays a clip once at a world position (3D sound heard from the listener).
		static bool PlayOneShotAt(AssetHandle clip, const glm::vec3& position, float volume = 1.0f, float pitch = 1.0f, AudioGroup group = AudioGroup::Effects)
		{
			float abiPosition[3];
			Detail::ToABIVector3(position, abiPosition);
			if (const StrataScriptHostAPI* host = group != AudioGroup::Effects ? ST_SCRIPT_DETAIL_HOST_WITH(AudioPlayOneShotInGroup) : nullptr)
				return host->AudioPlayOneShotInGroup(Detail::GetContext(), clip.ID, abiPosition, volume, pitch, static_cast<uint32_t>(group));
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AudioPlayOneShotAt);
			if (!host)
				return false;
			return host->AudioPlayOneShotAt(Detail::GetContext(), clip.ID, abiPosition, volume, pitch);
		}

		// The volume of everything the game plays (1 = unchanged). It outlives the scene, like a game's sound option; the
		// editor restores its own when play mode stops.
		static void SetMasterVolume(float volume)
		{
			if (const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AudioSetMasterVolume))
				host->AudioSetMasterVolume(Detail::GetContext(), volume);
		}

		static float GetMasterVolume()
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AudioGetMasterVolume);
			return host ? host->AudioGetMasterVolume(Detail::GetContext()) : 1.0f;
		}

		// The volume of every sound of a group (1 = unchanged), those playing included, besides the master volume: what a
		// settings menu's Music and Effects sliders set. Like the master volume it outlives the scene, but not the game: keep it
		// in a save file. Engines that predate the groups ignore it (their volumes read as 1).
		static void SetGroupVolume(AudioGroup group, float volume)
		{
			if (const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AudioSetGroupVolume))
				host->AudioSetGroupVolume(Detail::GetContext(), static_cast<uint32_t>(group), volume);
		}

		static float GetGroupVolume(AudioGroup group)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AudioGetGroupVolume);
			return host ? host->AudioGetGroupVolume(Detail::GetContext(), static_cast<uint32_t>(group)) : 1.0f;
		}
	};

	inline AudioSource Entity::GetAudioSource() const
	{
		return AudioSource(*this);
	}

}
