#include "Editor/ClipPlayback.h"

#include "Editor/EditorContext.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/EditorAssetManager.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace Strata
{

	const AnimationPreview::Request* ClipPlayback::FindRequest(const std::vector<std::pair<entt::entity, AnimationPreview::Request>>& requests, Entity character)
	{
		const auto found = std::find_if(requests.begin(), requests.end(), [&character](const auto& request) { return request.first == character.GetHandle(); });
		return found != requests.end() ? &found->second : nullptr;
	}

	bool ClipPlayback::Play(EditorContext& context, AssetHandle clip, Entity character, std::string* outError)
	{
		auto fail = [outError](std::string error)
		{
			if (outError)
				*outError = std::move(error);
			return false;
		};
		if (context.IsPlaying())
			return fail("The game plays: stop it to look at a clip (play.stop)");
		const EditorAssetManager* assets = context.GetAssetManager();
		const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(clip) : std::nullopt;
		if (!metadata || metadata->Type != AssetType::AnimationClip)
			return fail("There is no such clip");
		const std::optional<AssetMetadata> model = assets->GetMetadata(metadata->Parent);

		if (character)
		{
			if (!character.HasComponent<AnimatorComponent>())
				return fail(fmt::format("'{}' has no Animator component", character.GetName()));
		}
		else
		{
			const AssetHandle skeleton = DeriveSubAssetHandle(metadata->Parent, "Skeleton");
			auto fits = [&skeleton](Entity entity) { return entity && entity.HasComponent<AnimatorComponent>() && entity.GetComponent<AnimatorComponent>().Skeleton == skeleton; };
			const Entity selected = context.GetPrimarySelection();
			if (fits(selected))
				character = selected;
			else
			{
				Scene& scene = *context.GetEditScene();
				for (const entt::entity handle : scene.GetRegistry().view<AnimatorComponent>())
				{
					const Entity entity(handle, &scene);
					// The oldest one: the registry's order changes as entities come and go.
					if (fits(entity) && (!character || entity.GetUUID() < character.GetUUID()))
						character = entity;
				}
				// A character of another file whose joints have the same names.
				if (!character && selected && selected.HasComponent<AnimatorComponent>())
					character = selected;
			}
			if (!character)
				return fail(fmt::format("The scene has no character to play {} on: drag {} into the Scene view first", metadata->Name, model ? model->Name : "its model"));
		}

		Stop(context);
		const Ref<Scene>& scene = context.GetEditScene();
		const auto requests = context.GetAnimationPreview().GetRequests();
		const AnimationPreview::Request* before = FindRequest(requests, character);
		m_Before = before ? std::optional(*before) : std::nullopt;
		m_Clip = clip;
		m_Entity = character.GetUUID();
		m_Scene = scene;
		m_Time = 0.0f;
		m_Duration = 0.0f;
		m_Shown = false;
		return Pose(context, character) || fail(m_Error);
	}

	bool ClipPlayback::PlayUnsaved(EditorContext& context, AssetHandle clip, Ref<const AnimationClip> made, std::string* outError)
	{
		const Entity shown = m_Unsaved && m_Clip == clip && m_Scene.lock() == context.GetEditScene() ? context.GetEditScene()->GetEntityByUUID(m_Entity) : Entity();
		if (!shown && !Play(context, clip, {}, outError))
			return false;
		m_Unsaved = std::move(made);
		m_Duration = m_Unsaved->GetDuration();
		m_Time = m_Duration > 0.0f ? std::fmod(m_Time, m_Duration) : 0.0f;
		m_Shown = false;
		const Entity character = context.GetEditScene()->GetEntityByUUID(m_Entity);
		if (Pose(context, character))
			return true;
		if (outError)
			*outError = m_Error;
		return false;
	}

	bool ClipPlayback::IsOurs(const AnimationPreview::Request& request) const
	{
		return request.Clip == m_Clip && request.Unsaved == m_Unsaved && request.Time == m_Time && request.State.empty();
	}

	bool ClipPlayback::Pose(EditorContext& context, Entity character)
	{
		AnimationPreview::Request request;
		request.Clip = m_Clip;
		request.Unsaved = m_Unsaved;
		request.Time = m_Time;
		std::string error;
		if (context.GetAnimationPreview().Set(character, request, &error))
			return true;
		End(std::move(error));
		return false;
	}

	void ClipPlayback::Stop(EditorContext& context)
	{
		if (IsPlaying() && m_Scene.lock() == context.GetEditScene())
		{
			AnimationPreview& preview = context.GetAnimationPreview();
			const Entity character = context.GetEditScene()->GetEntityByUUID(m_Entity);
			const auto requests = preview.GetRequests();
			const AnimationPreview::Request* shown = character ? FindRequest(requests, character) : nullptr;
			if (shown && IsOurs(*shown))
			{
				if (!m_Before || !preview.Set(character, *m_Before))
					preview.Clear(character);
			}
		}
		End({});
	}

	void ClipPlayback::End(std::string error)
	{
		m_Clip = UUID::Null();
		m_Unsaved.reset();
		m_Entity = UUID::Null();
		m_Scene.reset();
		m_Before.reset();
		m_Shown = false;
		m_Error = std::move(error);
	}

	void ClipPlayback::Update(EditorContext& context, float deltaTime)
	{
		if (!IsPlaying())
			return;
		if (context.IsPlaying())
		{
			Stop(context);
			m_Error = "The game was started";
			return;
		}
		const Entity character = m_Scene.lock() == context.GetEditScene() ? context.GetEditScene()->GetEntityByUUID(m_Entity) : Entity();
		if (!character || !character.HasComponent<AnimatorComponent>())
			return End("The character is no longer in the scene");
		AnimationPreview& preview = context.GetAnimationPreview();
		const auto requests = preview.GetRequests();
		const AnimationPreview::Request* shown = FindRequest(requests, character);
		// The clip timeline, the graph editor or animation.preview poses it now, or ended every preview.
		if (!shown || !IsOurs(*shown))
			return End("The character shows something else now");

		const Ref<const AnimationClip> clip = m_Unsaved ? m_Unsaved
			: AssetManager::GetAssetType(m_Clip) == AssetType::AnimationClip ? AssetManager::GetAsset<AnimationClip>(m_Clip) : nullptr;
		if (!clip && !AssetManager::IsHandleValid(m_Clip))
			return Stop(context);
		std::string error;
		const AnimationPreview::Status status = preview.GetStatus(character, &error);
		if (status == AnimationPreview::Status::Failed)
		{
			Stop(context);
			m_Error = std::move(error);
			return;
		}
		if (!clip || status != AnimationPreview::Status::Posed)
			return;
		if (!m_Shown)
		{
			const Ref<Skeleton> skeleton = AssetManager::GetAsset<Skeleton>(character.GetComponent<AnimatorComponent>().Skeleton);
			if (!skeleton)
				return;
			if (clip->Bind(*skeleton).BoundChannels == 0)
			{
				Stop(context);
				m_Error = fmt::format("The skeleton of {} has none of the joints the clip moves", character.GetName());
				return;
			}
			m_Shown = true;
		}
		// Its length follows a new version of the clip.
		m_Duration = clip->GetDuration();
		const float time = m_Duration > 0.0f ? std::fmod(m_Time + std::max(deltaTime, 0.0f), m_Duration) : 0.0f;
		if (time != m_Time)
		{
			m_Time = time;
			Pose(context, character);
		}
	}

}
