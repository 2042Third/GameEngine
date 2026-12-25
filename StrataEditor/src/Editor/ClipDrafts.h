#pragma once

#include <Strata/Animation/ClipDraft.h>
#include <Strata/Animation/ClipFacts.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>

#include <atomic>
#include <optional>
#include <string>

namespace Strata
{

	class AnimationClip;
	class EditorAssetManager;
	class EditorContext;
	class Skeleton;

	namespace ClipDrafts
	{

		struct Draft
		{
			Ref<AnimationClip> Clip; // Null when it cannot be made
			std::optional<ClipFacts> Facts;
			std::string Error;       // Then why, in one sentence
		};
		// What a model's import makes of a clip and these settings (ClipDerivation). Any thread; a few milliseconds.
		Draft Make(const AnimationClip& source, const Skeleton& skeleton, const std::string& name, const ClipDraftSettings& settings);

		// The clip of a model that a strafe or a walk back is drafted from best: one that walks ahead, by its name (LocomotionStart::Guess)
		// or else the first one. A draft or a mirrored clip is none. Null without one; nothing while the clips that say so still load. For
		// views that ask every frame until it answers.
		std::optional<AssetHandle> FindWalk(const EditorAssetManager& assets, AssetHandle model);

	}

	// Shows a draft on the scene's character while its settings are chosen (ClipPlayback::PlayUnsaved): each change is made in the
	// background and takes the place of the version before it. Nothing is written. Main thread only.
	class ClipDraftPreview
	{
	public:
		// Every frame the draft is wanted. The model's clip `source` and its skeleton load on the way.
		void Show(EditorContext& context, AssetHandle source, const std::string& name, const ClipDraftSettings& settings);
		// The character shows what it showed before.
		void Stop(EditorContext& context);

		// Why these settings make no draft; empty while it is made and when there is one.
		const std::string& GetProblem() const { return m_Problem; }
		// Why the draft that is there is not seen: the scene has no character, or the game plays.
		const std::string& GetUnseen() const { return m_Unseen; }
		// How fast and where the last draft goes, in the model's units; nothing before the first.
		const std::optional<ClipFacts>& GetFacts() const { return m_Facts; }
		// How large the character that shows it is, times the model's size; nothing while none does.
		const std::optional<float>& GetCharacterScale() const { return m_CharacterScale; }
	private:
		struct Job
		{
			ClipDrafts::Draft Made; // Written by the job, then Done
			std::atomic<bool> Done = false;
		};
	private:
		AssetHandle m_Source = UUID::Null();
		std::string m_Name;
		std::optional<ClipDraftSettings> m_Begun; // The settings that are made or being made
		Ref<Job> m_Job;
		Ref<const AnimationClip> m_Shown;
		std::optional<ClipFacts> m_Facts;
		std::optional<float> m_CharacterScale;
		std::string m_Problem;
		std::string m_Unseen;
	};

}
