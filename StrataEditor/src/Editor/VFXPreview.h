#pragma once

#include <Strata/Core/UUID.h>
#include <Strata/Scene/SceneServices.h>
#include <Strata/VFX/ParticleWorld.h>

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace Strata
{

	class DebugDraw;
	class Entity;
	class Scene;

	// The particle effects of the edited scene playing in the Scene views while it is edited (the Effects system runs only in
	// Play and Simulate): the selection's effects play (Unity's model), and with PlayAll every effect of the scene (Godot's).
	// Each previewed ParticleSystem component gets an instance of the edited scene's ParticleWorld, which this keeps at its
	// entity's pose and settings and steps at the scene's fixed step with a step count of its own; particles never write the
	// scene, so nothing of the preview is saved, undone or copied into Play. One play state (playing, paused, stopped) and
	// speed apply to every previewed effect; a one-shot that ended plays again while the preview plays. Seek re-simulates from
	// the start in fixed steps, so a capture at a time is the same image every run. Main thread only.
	class VFXPreview
	{
	public:
		enum class State : uint8_t
		{
			Playing = 0,
			Paused,
			Stopped
		};

		// The latest time Seek reaches: steps of the scene's rate up to it run in one frame (CPU bookkeeping only).
		static constexpr double c_MaxSeekSeconds = 60.0;
		// Seconds a finished one-shot waits before it plays again (Unity's preview loops them).
		static constexpr double c_ReplayDelaySeconds = 0.5;

		explicit VFXPreview(Scene& scene);
		~VFXPreview();
		VFXPreview(const VFXPreview&) = delete;
		VFXPreview& operator=(const VFXPreview&) = delete;

		// Keeps the instances of the previewed effects (the selection's, the pinned ones and with PlayAll all of them) and,
		// while playing, steps them by the frame's time. Called once per frame while the scene is edited (not in Play).
		void Update(float timestep, std::span<const UUID> selection);

		void Play();
		void Pause();
		// Stops spawning and removes the particles.
		void Stop();
		// Plays every previewed effect again from its start.
		void Restart();
		// Multiplies the effects' time: [0, ParticleWorld::c_MaxSpeed].
		void SetSpeed(float speed);
		float GetSpeed() const { return m_Speed; }
		State GetState() const { return m_State; }

		// Every effect of the scene plays, not only the selection's (the Scene view's option).
		void SetPlayAll(bool playAll);
		bool GetPlayAll() const { return m_PlayAll; }
		// Effects that play whatever is selected (vfx.preview's entities); an empty list clears them.
		void SetPinned(std::vector<UUID> entities);
		const std::vector<UUID>& GetPinned() const { return m_Pinned; }
		// Whether the Scene views draw the previewed effects' bounds.
		void SetShowBounds(bool show) { m_ShowBounds = show; }
		bool GetShowBounds() const { return m_ShowBounds; }

		enum class SeekResult : uint8_t
		{
			Done = 0,
			Waiting, // An effect's asset is loading: call again in a later frame
			Failed   // Nothing to seek, or an effect's asset will not load (outError says which)
		};
		// Plays the previewed effects (selected as the last Update saw them) from their start to `seconds` in steps of the
		// scene's rate, then pauses there.
		SeekResult Seek(double seconds, std::string* outError = nullptr);

		// Playing with an effect to play: the editor keeps its active frame rate (idle throttling would stutter it).
		bool IsAnimating() const;

		struct EffectStatus
		{
			UUID Entity = UUID::Null();
			EffectInstanceID Instance = 0;
			AssetHandle Effect = UUID::Null();
			double Time = 0.0; // Seconds of the effect's time since it played
			ParticleInstanceState InstanceState = ParticleInstanceState::Stopped;
			bool Loaded = false;
			bool Alive = false;
			uint32_t Capacity = 0;              // Pool slots of its emitters (0 until it is bound)
			std::vector<uint64_t> SpawnCounts; // Per emitter of its asset, spawns so far
		};
		// The previewed effects, in entity order.
		std::vector<EffectStatus> GetStatus() const;
		EffectInstanceID FindInstance(UUID entity) const;
		uint32_t GetPreviewedCount() const { return static_cast<uint32_t>(m_Instances.size()); }
		// The preview's steps so far (its own count: the edited scene's fixed step count does not run while it is edited).
		uint64_t GetStepCount() const { return m_StepCount; }

		// Adds the emitter shapes (and with `bounds` the bounds) of the ParticleSystem components of `entities` to a debug
		// draw list, for effects whose asset is loaded (gizmos never request assets). Reads the scene's cached world
		// transforms. Works on any scene (the running copy's too).
		static void DrawGizmos(DebugDraw& debugDraw, const Scene& scene, std::span<const Entity> entities, bool bounds);
		static constexpr glm::vec4 c_ShapeColor = { 1.0f, 0.62f, 0.25f, 1.0f };
		static constexpr glm::vec4 c_BoundsColor = { 1.0f, 0.85f, 0.4f, 1.0f };
	private:
		struct Previewed
		{
			EffectInstanceID Instance = 0;
			glm::mat4 Matrix = glm::mat4(1.0f);
			bool Active = true;
			bool Seen = false;     // Still previewed in this frame's sync
			double EndedAt = -1.0; // The preview's clock when its one-shot ended (-1: playing or never ended)
		};

		ParticleWorld& GetWorld();
		// Creates, updates and destroys instances to match the previewed effects.
		void Sync(std::span<const UUID> selection);
		void Track(UUID entity);
		void StepWorld(float seconds);
		void ReplayEnded();
		void Forget(UUID entity);
	private:
		Scene& m_Scene;
		std::unordered_map<UUID, Previewed> m_Instances;
		std::vector<UUID> m_Pinned;
		std::vector<UUID> m_Wanted; // Sync's list, kept between frames
		State m_State = State::Playing;
		float m_Speed = 1.0f;
		double m_Accumulator = 0.0;
		double m_Clock = 0.0; // Seconds of preview steps so far
		uint64_t m_StepCount = 0;
		uint32_t m_RecordedSteps = 0;
		bool m_PlayAll = false;
		bool m_ShowBounds = false;
		bool m_RestoreRecordedSteps = false;
	};

}
