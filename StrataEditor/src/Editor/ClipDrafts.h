#pragma once

#include <Strata/Animation/ClipDraft.h>
#include <Strata/Animation/ClipFacts.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>

#include <atomic>
#include <memory>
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
			ClipDraftSettings Settings; // It is made with
			std::optional<ClipFacts> Facts;
			std::string Error;       // Then why, in one sentence
		};
		// What a model's import makes of a clip and these settings (ClipDerivation), with the character's usual stride in place of theirs
		// when asked (ClipDerivation::FindUsualStride). Any thread; a few milliseconds.
		Draft Make(const AnimationClip& source, const Skeleton& skeleton, const std::string& name, const ClipDraftSettings& settings, bool usualStride = false);

		// The clip of a model that a strafe or a walk back is drafted from best: one that walks ahead, by its name (LocomotionStart::Guess)
		// or else the first one. A draft or a mirrored clip is none.
		struct Walk
		{
			AssetHandle Clip = UUID::Null(); // Null: the model has none
			bool HasFeet = true;             // False: because nobody knows which joints its feet are (ClipAnalysis::HasFeet)
		};
		// Nothing while the clips that say so still load. For views that ask every frame until it answers.
		std::optional<Walk> FindWalk(const EditorAssetManager& assets, AssetHandle model);

	}

	// Shows a draft on the scene's character while its settings are chosen (ClipPlayback::PlayUnsaved): each change is made in the
	// background and takes the place of the version before it. The Scene view turns to the character when it does not show it well as
	// the first version plays (SceneView::Reveal). Nothing is written. Main thread only.
	class ClipDraftPreview
	{
	public:
		// Every frame the draft is wanted, `usualStride` as in ClipDrafts::Make. The model's clip `source` and its skeleton load on the way;
		// another version of either makes the draft again.
		void Show(EditorContext& context, AssetHandle source, const std::string& name, const ClipDraftSettings& settings, bool usualStride = false);
		// The character shows what it showed before.
		void Stop(EditorContext& context);

		// The settings of the last draft that was tried, with the stride it took: what the problem and the facts belong to, whatever was
		// asked for since. Nothing before the first.
		const std::optional<ClipDraftSettings>& GetSettings() const { return m_Tried; }
		// Why those make no draft; empty when there is one.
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
		bool m_BegunUsual = false;
		std::weak_ptr<const AnimationClip> m_BegunClip; // Of m_Source: another one is another version
		std::weak_ptr<const Skeleton> m_BegunSkeleton;
		std::optional<ClipDraftSettings> m_Tried;
		bool m_Reveals = true; // The view was not turned to the character yet
		Ref<Job> m_Job;
		Ref<const AnimationClip> m_Shown;
		std::optional<ClipFacts> m_Facts;
		std::optional<float> m_CharacterScale;
		std::string m_Problem;
		std::string m_Unseen;
	};

}
