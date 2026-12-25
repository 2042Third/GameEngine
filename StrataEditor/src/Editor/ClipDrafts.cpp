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

		Draft Make(const AnimationClip& source, const Skeleton& skeleton, const std::string& name, const ClipDraftSettings& settings)
		{
			Draft draft;
			std::optional<std::vector<AnimationChannelData>> channels = ClipDerivation(skeleton).Derive(source, settings, {}, &draft.Error);
			draft.Clip = channels ? AnimationClip::Create(name, std::move(*channels), &draft.Error) : nullptr;
			if (draft.Clip)
				draft.Facts = ClipAnalysis(skeleton).Analyze(*draft.Clip);
			return draft;
		}

		std::optional<AssetHandle> FindWalk(const EditorAssetManager& assets, AssetHandle model)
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
				const AssetState state = assets.GetAssetState(clip.Clip);
				const std::optional<ClipMotion> motion = ClipMotion::Find(assets, clip.Clip);
				if (!motion && state != AssetState::Failed)
					return std::nullopt;
				if (motion && motion->Facts && LocomotionStart::StepsAhead(motion->Facts->GroundVelocity))
					return clip.Clip;
			}
			return UUID::Null();
		}

	}

	void ClipDraftPreview::Show(EditorContext& context, AssetHandle source, const std::string& name, const ClipDraftSettings& settings)
	{
		if (m_Job && m_Job->Done.load(std::memory_order_acquire))
		{
			m_Problem = m_Job->Made.Error;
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
		if (m_Job || (m_Begun == settings && m_Source == source && m_Name == name))
			return;
		const EditorAssetManager* assets = context.GetAssetManager();
		const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(source) : std::nullopt;
		if (!metadata || metadata->Type != AssetType::AnimationClip)
			return;
		const Ref<AnimationClip> clip = AssetManager::GetAsset<AnimationClip>(source);
		const Ref<Skeleton> skeleton = AssetManager::GetAsset<Skeleton>(ClipMotion::FindSkeleton(*assets, source));
		if (!clip || !skeleton)
			return; // Loading: asked again next frame
		m_Source = source;
		m_Name = name;
		m_Begun = settings;
		const Ref<Job> job = CreateRef<Job>();
		m_Job = job;
		JobSystem::Submit([job, clip, skeleton, name, settings]()
		{
			job->Made = ClipDrafts::Make(*clip, *skeleton, name, settings);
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
