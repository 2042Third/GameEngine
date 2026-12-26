#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Audio/AudioComponents.h"
#include "Strata/Core/Base.h"
#include "Strata/Core/Timestep.h"
#include "Strata/Scene/AudioGroup.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/Scene/SceneSystem.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Strata
{

	class AssetManagerBase;
	class AudioClip;
	class AudioSource;
	class Scene;

	struct AudioSystemStats
	{
		uint32_t SourceCount = 0;        // AudioSourceComponents with an AudioSource (those of active entities)
		uint32_t PlayingSourceCount = 0; // Sources playing, or about to (clip still loading, or the scene paused)
		uint32_t WaitingSourceCount = 0; // Sources whose clip is still loading
		uint32_t OneShotCount = 0;       // One-shots playing or waiting for their clip
		uint64_t OneShotsPlayed = 0;     // One-shots accepted since the scene started (PlayOneShot, PlayOneShotAt)
		// One-shots that never played or were cut off: beyond c_MaxOneShots (the oldest goes), a clip that waited longer than
		// c_MaxOneShotClipWait, or a clip that cannot be played. Each logs a warning naming the clip and why (at most once per
		// clip per second).
		uint64_t OneShotsDropped = 0;
		// Times the listener was chosen among several candidates by hierarchy order (the choice is kept while the candidates
		// and the hierarchy stay the same).
		uint64_t ListenerSearchCount = 0;
	};

	// A voice of a running scene (AudioSystem::GetVoices): an entity's source or a one-shot.
	struct AudioVoiceInfo
	{
		UUID Entity = UUID::Null();   // The source's entity; null for one-shots
		AssetHandle Clip = UUID::Null();
		float Volume = 1.0f;          // Its own, without its group's and the master volume
		AudioGroup Group = AudioGroup::Effects;
		float Pitch = 1.0f;
		bool Playing = false;         // Heard now, or about to be (its clip loads, the scene is paused)
		bool Paused = false;          // Paused by the game or with the scene
		bool Waiting = false;         // Its clip is loading
		bool Looping = false;
		bool Spatial = false;
		glm::vec3 Position = glm::vec3(0.0f); // Of spatial voices
		float Seconds = 0.0f;         // Into the clip
	};

	// Plays a running scene's audio: the built-in "Audio" scene system. It runs in Play mode only (like scripts, it is
	// not created in Simulate mode) and updates after scripts and physics, in OnLateUpdate, so it hears the transforms
	// of this frame.
	//
	// Sources: every entity with an AudioSourceComponent that is active in the hierarchy (and not about to be destroyed)
	// owns an AudioSource. It is created when the scene starts, when the component is added or when the entity becomes
	// active, and is stopped and released when the component is removed, the entity is deactivated or destroyed, or the
	// scene stops. A new source plays at once if PlayOnStart is set (so a reactivated entity plays again). Clips are
	// assets loaded asynchronously: a source whose clip is still loading starts playing once it is ready, if PlayOnStart
	// or Play asked for it; a clip that cannot be loaded (unknown, failed, not an audio clip) is reported once. Reloaded
	// clips replace the playing ones.
	//
	// Changes: component values are compared every frame (and before each gameplay call on the entity) with the values
	// last applied, so field writes, ComponentAccess and the inspector all apply without a signal. Changing the clip stops
	// the source (Play starts the new clip). Spatial sources take their position from the entity's world transform every
	// frame. Their velocity (for the Doppler effect) is that of the rigid body they belong to (the entity's own body or an
	// ancestor's, including its rotation), limited to c_MaxDopplerSpeed. Other entities get it from their moves: the
	// distance moved over the time since the position last changed, smoothed over c_VelocitySmoothingTime, so transforms
	// that change only on fixed steps give a steady velocity at any frame rate; moves faster than c_MaxDopplerSpeed count
	// as teleports (no velocity), and an entity that has not moved for two fixed steps has stopped.
	//
	// Listener: the first active AudioListenerComponent (Active set, entity active) in hierarchy order, or else the
	// primary camera; without either, the listener stays at the origin facing -Z. Its position, orientation (forward -Z,
	// up +Y of the entity) and velocity (like a source's) follow the entity every frame. The AudioEngine has one listener, so with several
	// running scenes the last one updated places it.
	//
	// Pause: pausing the scene (Scene::SetPaused, e.g. the editor's pause button) pauses its sources and one-shots and
	// resumes them where they were; IsPlaying does not change. Sounds requested while paused start on resume, and steps
	// of a paused scene (Scene::Step) stay silent.
	//
	// Works whether or not the AudioEngine is initialized (sources are then silent and never playing) and with the null
	// device. Main thread only.
	class AudioSystem : public SceneSystem
	{
	public:
		// Faster than this (world units per second), a move counts as a teleport and gives no Doppler shift. Far below the
		// speed of sound, where the Doppler pitch shift becomes infinite.
		static constexpr float c_MaxDopplerSpeed = 150.0f;
		// Time constant, in seconds, of the smoothing of velocities derived from moves.
		static constexpr float c_VelocitySmoothingTime = 0.1f;
		// One-shots playing at once per scene; beyond, the oldest one is cut off.
		static constexpr uint32_t c_MaxOneShots = 64;
		// Longest wait, in seconds of scene time, of a one-shot for its clip to load; a sound that would come later is
		// dropped.
		static constexpr float c_MaxOneShotClipWait = 0.25f;

		explicit AudioSystem(Scene& scene);
		~AudioSystem() override;

		AudioSystem(const AudioSystem&) = delete;
		AudioSystem& operator=(const AudioSystem&) = delete;

		void OnRuntimeStart() override;
		// The first update of the sources and the listener, after the scripts' OnCreate (they may configure sources there).
		void OnRuntimeStarted() override;
		void OnRuntimeStop() override;
		void OnLateUpdate(Timestep timestep) override;
		void OnPausedChanged(bool paused) override;
		void OnEntityDestroying(const Entity& entity) override;

		//////////////////////////////////////////////////////////////////////////
		// Gameplay API (entities with an AudioSourceComponent)
		//////////////////////////////////////////////////////////////////////////

		// Starts or resumes the entity's source (see AudioSource::Play). A clip that is still loading plays once it is
		// ready; while the scene is paused, the source starts when it resumes. Returns false without an active
		// AudioSourceComponent, without a playable clip, or without audio output (AudioEngine not initialized).
		bool Play(Entity entity);
		// Halts playback and keeps the position (Play resumes). Returns false without an active AudioSourceComponent.
		bool Pause(Entity entity);
		// Halts playback and rewinds (also cancels a start that waits for the clip). Returns false without an active
		// AudioSourceComponent.
		bool Stop(Entity entity);
		// Playing, or about to play (clip still loading, scene paused).
		bool IsPlaying(Entity entity);
		// Moves the playback position (see AudioSource::Seek); before the clip has loaded, the position applies once it
		// has. Returns false without an active AudioSourceComponent or for a non-finite position.
		bool Seek(Entity entity, float seconds);
		// Seconds into the clip (0 without a source).
		float GetPlaybackPosition(Entity entity);

		// Fire-and-forget sounds owned by the scene: they pause with it and stop when it stops. PlayOneShot plays the clip
		// without spatialization (UI, stingers), PlayOneShotAt at a world position. A clip that is still loading plays once
		// it is ready, unless that takes longer than c_MaxOneShotClipWait. Returns false for an unknown or unusable clip,
		// invalid parameters (volume >= 0 and pitch > 0, finite), without audio output or while the scene is not running.
		bool PlayOneShot(AssetHandle clip, float volume = 1.0f, float pitch = 1.0f, AudioGroup group = AudioGroup::Effects);
		bool PlayOneShotAt(AssetHandle clip, const glm::vec3& position, float volume = 1.0f, float pitch = 1.0f, AudioGroup group = AudioGroup::Effects);

		// The engine-wide master volume (AudioEngine::SetMasterVolume): it outlives the scene, like a game's sound option.
		static void SetMasterVolume(float volume);
		static float GetMasterVolume();
		// The volume of a group of the engine's sounds (AudioEngine::SetGroupVolume), which outlives the scene too.
		static void SetGroupVolume(AudioGroup group, float volume);
		static float GetGroupVolume(AudioGroup group);

		//////////////////////////////////////////////////////////////////////////
		// Inspection (tools, tests)
		//////////////////////////////////////////////////////////////////////////

		// The entity the listener followed at the last update (an AudioListener or the primary camera); invalid if none.
		Entity GetListenerEntity() const { return m_ListenerEntity; }
		// The AudioSource playing an entity's AudioSourceComponent; nullptr if it has none.
		const AudioSource* GetAudioSource(Entity entity) const;
		AudioSystemStats GetStats() const;
		// Every source (of active entities with an AudioSourceComponent) and one-shot, sources first in no particular order,
		// then one-shots oldest first: what audio.state reports, so tools can hear a game without a sound card.
		std::vector<AudioVoiceInfo> GetVoices() const;
	private:
		enum class ClipState : uint8_t
		{
			NoClip = 0,  // No clip handle
			Waiting,     // The clip is loading
			Ready,       // The source holds the clip
			Unavailable  // The clip cannot be loaded (reported once); retried when the asset changes
		};

		// Follows an entity's moves to derive its velocity (see UpdateMotion).
		struct MotionTracker
		{
			glm::vec3 Position = glm::vec3(0.0f); // Where the entity was when it last moved
			glm::vec3 Velocity = glm::vec3(0.0f);
			float TimeSinceMove = 0.0f;
			bool HasPosition = false;
		};

		struct SourceRecord
		{
			Scope<AudioSource> Source;
			AudioSourceComponent Applied;        // Component values last applied to the source
			ClipState State = ClipState::NoClip;
			bool PlayRequested = false;          // Start once the clip is ready and the scene runs
			bool PausedByScene = false;          // Was playing when the scene paused; resumes with it
			std::optional<float> PendingSeek;    // Seek requested before the clip was ready
			MotionTracker Motion;
			uint64_t SeenUpdate = 0;             // Last update that found the component (others are released)
		};

		struct OneShot
		{
			Scope<AudioSource> Source;
			AssetHandle Clip = UUID::Null();
			bool Started = false;       // The clip was set and playback started (or held by the paused scene)
			bool PausedByScene = false; // Was playing when the scene paused; resumes with it
			float WaitedTime = 0.0f;    // Scene time spent waiting for the clip
		};

		bool IsAudible(Entity entity) const;
		// The record of an entity's active source (created if needed, with the component's current values applied), or
		// nullptr without an active AudioSourceComponent.
		SourceRecord* PrepareSource(Entity entity);
		SourceRecord& CreateSource(Entity entity, const AudioSourceComponent& component);
		void ApplyComponent(SourceRecord& record, const AudioSourceComponent& component);
		void ResolveClip(SourceRecord& record, Entity entity, const AudioSourceComponent& component);
		void RefreshClip(SourceRecord& record, Entity entity, const AudioSourceComponent& component);
		void StartIfRequested(SourceRecord& record);
		// Moves a spatial source to its entity's position without touching its velocity.
		void PlaceSource(SourceRecord& record, Entity entity);
		void UpdateSourcePosition(SourceRecord& record, Entity entity, float timestep);
		// The velocity of an entity at `position`: its rigid body's, or derived from its moves (see the class comment).
		glm::vec3 UpdateMotion(MotionTracker& motion, Entity entity, const glm::vec3& position, float timestep);
		// The velocity at `position` of the rigid body simulating the entity or its nearest ancestor with a RigidBodyComponent.
		bool GetBodyVelocity(Entity entity, const glm::vec3& position, glm::vec3& outVelocity);
		void UpdateSources(float timestep);
		void ProcessAssetChanges();
		void UpdateListener(float timestep);
		// The first of m_ListenerCandidates in hierarchy order (invalid if there are none).
		Entity SelectListener();
		void UpdateOneShots(float timestep);
		bool StartOneShot(AssetHandle clip, bool spatial, const glm::vec3& position, float volume, float pitch, AudioGroup group);
		// Starts a waiting one-shot whose clip is ready; returns false if it should be dropped (`outReason` says why).
		bool TryStartOneShot(OneShot& oneShot, std::string& outReason);
		// Counts a one-shot that will not play and warns, naming the clip and the reason, at most once per clip per second.
		void DropOneShot(AssetHandle clip, std::string_view reason);
	private:
		Scene& m_Scene;
		class PlaybackService;
		Scope<PlaybackService> m_PlaybackService; // The scene service IAudioPlayback, registered while this system exists
		IBodyMotionQuery* m_Motion = nullptr;     // The scene's physics while it runs (Doppler), if it has any
		bool m_Stopped = false;
		bool m_Paused = false;
		uint64_t m_UpdateIndex = 0;
		std::unordered_map<entt::entity, SourceRecord> m_Sources;
		std::vector<OneShot> m_OneShots; // Oldest first
		uint64_t m_OneShotsPlayed = 0;
		uint64_t m_OneShotsDropped = 0;
		// When a dropped one-shot of each clip was last reported (warnings at most once per clip per second).
		std::unordered_map<AssetHandle, std::chrono::steady_clock::time_point> m_DropWarnings;

		// Asset changes (loads, reloads) of the active asset manager seen so far.
		std::weak_ptr<AssetManagerBase> m_AssetManager;
		uint64_t m_SeenContentVersion = 0;
		std::vector<AssetHandle> m_ChangedAssets; // Scratch

		Entity m_ListenerEntity;
		MotionTracker m_ListenerMotion;
		std::vector<Entity> m_ListenerCandidates; // Scratch
		std::vector<entt::entity> m_CandidateHandles; // Scratch
		std::vector<entt::entity> m_SelectedAmong;    // The candidates m_SelectedListener was chosen among (sorted)
		uint64_t m_SelectedAtVersion = 0;             // The scene's hierarchy version then
		Entity m_SelectedListener;
		uint64_t m_ListenerSearchCount = 0;
		std::vector<size_t> m_FirstPath;              // Scratch
		std::vector<size_t> m_CandidatePath;          // Scratch
	};

}
