#include "Editor/ClipDrafts.h"

#include "Editor/ClipMotion.h"
#include "Editor/ClipPlayback.h"
#include "Editor/EditorContext.h"
#include "Editor/LocomotionStart.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationTypes.h>
#include <Strata/Animation/ClipAnalysis.h>
#include <Strata/Animation/ClipDerivation.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/GltfImporter.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace Strata
{

	namespace ClipDrafts
	{

		Draft Make(const AnimationClip& source, const Skeleton& skeleton, const std::string& name, const ClipDraftSettings& settings, bool usualStride)
		{
			Draft draft;
			draft.Settings = settings;
			const ClipDerivation derivation(skeleton);
			if (usualStride)
				draft.Settings.Stride = derivation.FindUsualStride(source, settings);
			std::optional<std::vector<AnimationChannelData>> channels = derivation.Derive(source, draft.Settings, {}, &draft.Error);
			draft.Clip = channels ? AnimationClip::Create(name, std::move(*channels), &draft.Error) : nullptr;
			if (draft.Clip)
				draft.Facts = ClipAnalysis(skeleton).Analyze(*draft.Clip);
			return draft;
		}

		std::optional<Walk> FindWalk(const EditorAssetManager& assets, AssetHandle model)
		{
			const nlohmann::json record = assets.GetImportRecord(model).value_or(nlohmann::json());
			std::vector<LocomotionStart::ModelClip> clips = LocomotionStart::FindClips(assets, model);
			std::erase_if(clips, [&](const LocomotionStart::ModelClip& clip)
			{
				const std::optional<AssetMetadata> metadata = assets.GetMetadata(clip.Clip);
				return !metadata || !GltfImporter::FindClipSource(record, metadata->SubAssetKey).empty();
			});
			std::vector<std::string> names;
			for (const LocomotionStart::ModelClip& clip : clips)
				names.push_back(clip.Name);
			// The one its name says first, then the others in their order.
			if (const std::optional<size_t> walk = LocomotionStart::Guess(names)[static_cast<size_t>(LocomotionStart::Use::Walk)]; walk)
				std::rotate(clips.begin(), clips.begin() + static_cast<std::ptrdiff_t>(*walk), clips.begin() + static_cast<std::ptrdiff_t>(*walk) + 1);
			for (const LocomotionStart::ModelClip& clip : clips)
			{
				const std::optional<ClipMotion> motion = ClipMotion::Find(assets, clip.Clip);
				if (ClipMotion::IsLoading(assets, clip.Clip))
					return std::nullopt;
				if (motion && motion->Facts && LocomotionStart::StepsAhead(motion->Facts->GroundVelocity))
					return Walk { clip.Clip };
			}
			const AssetHandle skeletonHandle = DeriveSubAssetHandle(model, "Skeleton");
			const Ref<Skeleton> skeleton = assets.GetAssetType(skeletonHandle) == AssetType::Skeleton ? AssetManager::GetAsset<Skeleton>(skeletonHandle) : nullptr;
			if (!skeleton && assets.IsHandleValid(skeletonHandle) && assets.GetAssetState(skeletonHandle) != AssetState::Failed)
				return std::nullopt;
			return Walk { UUID::Null(), !skeleton || ClipAnalysis(*skeleton).HasFeet() };
		}

	}

	void ClipDraftPreview::Show(EditorContext& context, AssetHandle source, const std::string& name, const ClipDraftSettings& settings, bool usualStride)
	{
		if (m_Job && m_Job->Done.load(std::memory_order_acquire))
		{
			m_Problem = m_Job->Made.Error;
			m_Tried = m_Job->Made.Settings;
			if (m_Job->Made.Clip)
			{
				m_Facts = m_Job->Made.Facts;
				m_Shown = m_Job->Made.Clip;
				m_Unseen.clear();
				context.GetClipPlayback().PlayUnsaved(context, m_Source, m_Shown, &m_Unseen);
			}
			m_Job.reset();
		}
		const Entity character = m_Shown && context.GetClipPlayback().GetUnsaved() == m_Shown ? context.GetEditScene()->GetEntityByUUID(context.GetClipPlayback().GetEntity()) : Entity();
		m_CharacterScale = character ? std::optional(AnimationMath::GetUniformScale(context.GetEditScene()->GetWorldTransform(character))) : std::nullopt;
		if (character && m_Reveals && context.GetClipPlayback().IsShown())
		{
			context.GetViewport().GetActiveView().Reveal(context, character);
			m_Reveals = false;
		}
		if (m_Job)
			return;
		const EditorAssetManager* assets = context.GetAssetManager();
		const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(source) : std::nullopt;
		if (!metadata || metadata->Type != AssetType::AnimationClip)
			return;
		const Ref<AnimationClip> clip = AssetManager::GetAsset<AnimationClip>(source);
		const Ref<Skeleton> skeleton = AssetManager::GetAsset<Skeleton>(ClipMotion::FindSkeleton(*assets, source));
		if (!clip || !skeleton)
			return; // Loading: asked again next frame
		// The stride it took is what was asked for, from then on.
		const bool same = m_Begun == settings && m_BegunUsual == usualStride;
		if ((same || (!usualStride && m_Tried == settings)) && m_Source == source && m_Name == name && m_BegunClip.lock() == clip && m_BegunSkeleton.lock() == skeleton)
			return;
		m_Source = source;
		m_Name = name;
		m_Begun = settings;
		m_BegunUsual = usualStride;
		m_BegunClip = clip;
		m_BegunSkeleton = skeleton;
		const Ref<Job> job = CreateRef<Job>();
		m_Job = job;
		JobSystem::Submit([job, clip, skeleton, name, settings, usualStride]()
		{
			job->Made = ClipDrafts::Make(*clip, *skeleton, name, settings, usualStride);
			job->Done.store(true, std::memory_order_release);
		});
	}

	void ClipDraftPreview::Stop(EditorContext& context)
	{
		if (m_Shown && context.GetClipPlayback().GetUnsaved() == m_Shown)
			context.GetClipPlayback().Stop(context);
		*this = ClipDraftPreview();
	}

}
