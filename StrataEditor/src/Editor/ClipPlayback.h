#pragma once

#include <Strata/Animation/AnimationPreview.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>
#include <Strata/Core/UUID.h>
#include <Strata/Scene/Entity.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Strata
{

	class AnimationClip;
	class EditorContext;

	// Plays one animation clip over and over on a character of the edited scene while the game does not play: clip.play and the Play
	// buttons on clips, for looking at a clip without a clip setup, a graph or a selection. It poses through the AnimationPreview, so
	// nothing of the scene changes. Owned by the EditorContext, which updates it every frame. Main thread only.
	class ClipPlayback
	{
	public:
		// Starts a clip from its beginning, in place of the one that plays. `character`: an entity with an animator, or null for the
		// selected or first animator of the scene with the skeleton of the clip's model, else a selected animator. False, with what the
		// person can do about it, when there is none or the game plays.
		bool Play(EditorContext& context, AssetHandle clip, Entity character, std::string* outError = nullptr);
		// Plays a clip made from `clip` that is no asset yet, on the character `clip` would play on. While it plays, another version
		// takes its place at the same moment of the clip.
		bool PlayUnsaved(EditorContext& context, AssetHandle clip, Ref<const AnimationClip> made, std::string* outError = nullptr);
		// Shows what the character showed before.
		void Stop(EditorContext& context);
		// Goes on with the clip by the frame's time, and ends it when its scene or character is gone, the game starts or something else
		// poses the character.
		void Update(EditorContext& context, float deltaTime);

		bool IsPlaying() const { return m_Clip.IsValid(); }
		AssetHandle GetClip() const { return m_Clip; }
		// What plays in place of GetClip's; null while that clip itself plays.
		const Ref<const AnimationClip>& GetUnsaved() const { return m_Unsaved; }
		UUID GetEntity() const { return m_Entity; }
		// The clip is loaded and the character stands in it.
		bool IsShown() const { return m_Shown; }
		float GetDuration() const { return m_Duration; } // Seconds; 0 until it is shown
		// Why the last clip ended by itself; empty while one plays and after Stop.
		const std::string& GetError() const { return m_Error; }
	private:
		bool Pose(EditorContext& context, Entity character);
		void End(std::string error);
		bool IsOurs(const AnimationPreview::Request& request) const;
		static const AnimationPreview::Request* FindRequest(const std::vector<std::pair<entt::entity, AnimationPreview::Request>>& requests, Entity character);
	private:
		AssetHandle m_Clip = UUID::Null();
		Ref<const AnimationClip> m_Unsaved;
		UUID m_Entity = UUID::Null();
		std::weak_ptr<Scene> m_Scene;
		std::optional<AnimationPreview::Request> m_Before; // What the character showed on request before
		float m_Time = 0.0f;
		float m_Duration = 0.0f;
		bool m_Shown = false;
		std::string m_Error;
	};

}
