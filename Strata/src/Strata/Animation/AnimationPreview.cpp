#include "stpch.h"
#include "Strata/Animation/AnimationPreview.h"

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationComponents.h"
#include "Strata/Animation/AnimationController.h"
#include "Strata/Animation/AnimationGraphResources.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/RestPose.h"
#include "Strata/Animation/RootMotion.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <cmath>
#include <algorithm>
#include <cstring>

namespace Strata
{

	namespace
	{

		enum class Arrival : uint8_t
		{
			Ready,
			Loading,
			Failed
		};

		// Requests an asset of a type: here, on its way, or not coming (failed, unknown, another type).
		Arrival RequestAsset(AssetManagerBase& manager, AssetHandle handle, AssetType type, Ref<Asset>& outAsset)
		{
			outAsset = manager.GetAsset(handle);
			if (outAsset)
				return outAsset->GetType() == type ? Arrival::Ready : Arrival::Failed;
			return manager.GetAssetState(handle) == AssetState::Loading ? Arrival::Loading : Arrival::Failed;
		}

		// An entity's scale as graphs take it (AnimationSystem): the mean of its factors, 1 for one that is not positive and finite.
		float GetUniformScale(const glm::mat4& world)
		{
			const float scale = (glm::length(glm::vec3(world[0])) + glm::length(glm::vec3(world[1])) + glm::length(glm::vec3(world[2]))) / 3.0f;
			return std::isfinite(scale) && scale > 0.0f ? scale : 1.0f;
		}

		// The pose of an animator `time` seconds into a state of its controller (`state`), into a clip asked for by handle
		// (`playedClip`, with `state` AnimatorInstance::c_ClipState), or into what it plays on start (neither): AnimatorInstance
		// as the Animation system runs it, holding what it shows (no transitions). `clip` is the state's or the played clip.
		bool EvaluateAnimator(const Skeleton& skeleton, const AnimationController* controller, uint32_t state, const AnimationClip* clip,
			AssetHandle playedClip, float time, bool loop, bool rootMotion, std::vector<JointPose>& scratch, std::vector<glm::mat4>& outPose)
		{
			const RootMotionSetup rootMotionSetup = RootMotionSetup::Create(skeleton);
			const AnimationClipBinding binding = clip ? clip->Bind(skeleton) : AnimationClipBinding();
			const AnimatorClip bound = clip ? AnimatorClip { clip, &binding } : AnimatorClip();
			std::vector<AnimatorClip> stateClips(controller ? controller->GetStates().size() : 1);
			AnimatorAssets assets;
			assets.SkeletonAsset = &skeleton;
			assets.RootMotion = &rootMotionSetup;
			assets.Controller = controller;
			assets.ControllerId = controller ? 1 : 0;

			AnimatorInstance instance;
			if (state != AnimatorInstance::c_ClipState)
			{
				stateClips[state] = bound;
				assets.StateClips = stateClips;
				instance.Play(assets, controller->GetStates()[state].Name);
			}
			else if (playedClip.IsValid())
			{
				assets.StateClips = stateClips;
				assets.PlayedClip = bound;
				instance.PlayClip(playedClip);
			}
			else
			{
				stateClips[0] = bound;
				assets.StateClips = stateClips;
				instance.Start();
			}
			AnimatorSettings settings;
			settings.Loop = loop;
			settings.ApplyRootMotion = rootMotion;
			settings.Transitions = false; // The preview holds what it shows
			std::vector<AnimatorFiredEvent> events;
			return instance.Advance(time, assets, settings, events) && instance.Evaluate(assets, settings, scratch, outPose);
		}

		// Gives a graph parameter a value of a type (Bool also sets a Trigger); false for a name the graph lacks or a type it
		// refuses.
		bool SetPreviewParameter(AnimationGraphInstance& instance, std::string_view name, GraphParameterType type, const GraphParameterValue& value)
		{
			const int32_t found = instance.FindParameter(name);
			if (found < 0)
				return false;
			const uint32_t index = static_cast<uint32_t>(found);
			switch (type)
			{
				case GraphParameterType::Float: return instance.SetFloat(index, value.Float);
				case GraphParameterType::Bool:
				case GraphParameterType::Trigger: return instance.SetBool(index, value.Bool);
				case GraphParameterType::ID: return instance.SetID(index, value.ID);
				case GraphParameterType::Vector: return instance.SetVector(index, value.Vector);
				case GraphParameterType::Target: return instance.SetTarget(index, value.Target);
			}
			return false;
		}

		const AnimationPreviewParameter* FindPreviewParameter(const std::vector<AnimationPreviewParameter>& parameters, std::string_view name)
		{
			for (const AnimationPreviewParameter& parameter : parameters)
			{
				if (parameter.Name == name)
					return &parameter;
			}
			return nullptr;
		}

		// Gives a running graph the values asked for now that differ from those it was given (`applied`), and those no longer
		// asked for their defaults. True when any value was given.
		bool ApplyParameterChanges(AnimationGraphInstance& instance, const std::vector<AnimationPreviewParameter>& applied,
			const std::vector<AnimationPreviewParameter>& asked)
		{
			bool changed = false;
			for (const AnimationPreviewParameter& parameter : asked)
			{
				const AnimationPreviewParameter* previous = FindPreviewParameter(applied, parameter.Name);
				if (previous && previous->Type == parameter.Type && previous->Value == parameter.Value)
					continue;
				SetPreviewParameter(instance, parameter.Name, parameter.Type, parameter.Value);
				changed = true;
			}
			const std::span<const AnimationParameterDefinition> definitions = instance.GetDefinition().GetParameters();
			for (const AnimationPreviewParameter& parameter : applied)
			{
				const int32_t index = instance.FindParameter(parameter.Name);
				if (FindPreviewParameter(asked, parameter.Name) || index < 0)
					continue;
				const AnimationParameterDefinition& definition = definitions[static_cast<size_t>(index)];
				SetPreviewParameter(instance, definition.Name, definition.Type, definition.Default);
				changed = true;
			}
			return changed;
		}

		// Records the triggers of `applied` as the graph left them: one it consumed reads false, so giving it true again
		// fires it again (as SetTrigger does in play).
		void KeepConsumedTriggers(const AnimationGraphInstance& instance, std::vector<AnimationPreviewParameter>& applied)
		{
			const std::span<const AnimationParameterDefinition> definitions = instance.GetDefinition().GetParameters();
			for (AnimationPreviewParameter& parameter : applied)
			{
				const int32_t index = instance.FindParameter(parameter.Name);
				if (index >= 0 && definitions[static_cast<size_t>(index)].Type == GraphParameterType::Trigger)
					parameter.Value.Bool = instance.GetParameters()[static_cast<size_t>(index)].Bool;
			}
		}

	}

	size_t AnimationPreview::EditPoseKeyHash::operator()(const EditPoseKey& key) const
	{
		size_t hash = std::hash<uint64_t>()(static_cast<uint64_t>(key.Skeleton));
		for (const uint64_t value : { static_cast<uint64_t>(key.Controller), static_cast<uint64_t>(key.Clip), static_cast<uint64_t>(key.RootMotion) })
			hash ^= std::hash<uint64_t>()(value) + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
		return hash;
	}

	AnimationPreview::AnimationPreview(Scene& scene, const AnimationPreviewSpecification& specification)
		: m_Scene(scene), m_Specification(specification)
	{
		m_Registered = m_Scene.RegisterService<ISkinningPoses>(*this);
		entt::registry& registry = m_Scene.GetRegistry();
		m_Connections.push_back(registry.on_construct<AttachToJointComponent>().connect<&AnimationPreview::OnAttachmentsChanged>(*this));
		m_Connections.push_back(registry.on_update<AttachToJointComponent>().connect<&AnimationPreview::OnAttachmentsChanged>(*this));
		m_Connections.push_back(registry.on_destroy<AttachToJointComponent>().connect<&AnimationPreview::OnAttachmentsChanged>(*this));
		m_Connections.push_back(registry.on_construct<MeshRendererComponent>().connect<&AnimationPreview::OnAttachmentsChanged>(*this));
		m_Connections.push_back(registry.on_destroy<MeshRendererComponent>().connect<&AnimationPreview::OnAttachmentsChanged>(*this));
		if (!m_Specification.RestPoses)
			return;
		m_Connections.push_back(registry.on_construct<AnimatorComponent>().connect<&AnimationPreview::OnAnimatorChanged>(*this));
		m_Connections.push_back(registry.on_update<AnimatorComponent>().connect<&AnimationPreview::OnAnimatorChanged>(*this));
		m_Connections.push_back(registry.on_destroy<AnimatorComponent>().connect<&AnimationPreview::OnAnimatorChanged>(*this));
		// The animators the scene has already; later ones arrive through the signals.
		for (const entt::entity handle : registry.view<AnimatorComponent>())
			m_DirtyAnimators.push_back(handle);
	}

	AnimationPreview::~AnimationPreview()
	{
		for (entt::connection& connection : m_Connections)
			connection.release();
		if (m_Registered)
			m_Scene.UnregisterService<ISkinningPoses>(*this);
	}

	void AnimationPreview::OnAnimatorChanged(entt::registry&, entt::entity entity)
	{
		m_DirtyAnimators.push_back(entity);
	}

	void AnimationPreview::SetEditPose(AnimationEditPose pose)
	{
		if (pose == m_Specification.EditPose)
			return;
		m_Specification.EditPose = pose;
		if (!m_Specification.RestPoses)
			return;
		// Every animator shows another pose now: each is looked at once in the next update.
		for (const entt::entity handle : m_Scene.GetRegistry().view<AnimatorComponent>())
			m_DirtyAnimators.push_back(handle);
	}

	void AnimationPreview::OnAttachmentsChanged(entt::registry&, entt::entity)
	{
		m_AttachmentsRevision++;
	}

	bool AnimationPreview::Set(Entity animator, const Request& request, std::string* outError)
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};
		if (!animator.IsValid() || animator.GetScene() != &m_Scene || !animator.HasComponent<AnimatorComponent>())
			return fail("the entity has no Animator component");
		if (!std::isfinite(request.Time) || request.Time < 0.0f)
			return fail("the time must be finite and not negative");
		if (!CheckParameters(request.Parameters, outError))
			return false;
		Entry& entry = m_Entries[animator.GetHandle()];
		m_RequestsRevision++;
		entry.Asked = request;
		entry.Dirty = true;
		entry.Restart = true;
		entry.Paused = false;
		// Posed only once this request's pose is computed; an earlier pose keeps showing meanwhile (Version and Pose stay).
		entry.State = Status::Waiting;
		entry.Error.clear();
		return true;
	}

	bool AnimationPreview::CheckParameters(const std::vector<AnimationPreviewParameter>& parameters, std::string* outError)
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};
		for (size_t index = 0; index < parameters.size(); index++)
		{
			const AnimationPreviewParameter& parameter = parameters[index];
			if (parameter.Type == GraphParameterType::Float && !std::isfinite(parameter.Value.Float))
				return fail(fmt::format("the parameter '{}' must be finite", parameter.Name));
			if (parameter.Type == GraphParameterType::Vector && !(std::isfinite(parameter.Value.Vector.x) && std::isfinite(parameter.Value.Vector.y)
				&& std::isfinite(parameter.Value.Vector.z)))
				return fail(fmt::format("the parameter '{}' must be finite", parameter.Name));
			for (size_t other = 0; other < index; other++)
			{
				if (parameters[other].Name == parameter.Name)
					return fail(fmt::format("the parameter '{}' is given twice", parameter.Name));
			}
		}
		return true;
	}

	bool AnimationPreview::SetParameters(Entity animator, std::vector<AnimationPreviewParameter> parameters, std::string* outError)
	{
		auto it = m_Entries.find(animator.GetHandle());
		if (it == m_Entries.end() || !it->second.Asked.Live)
		{
			Request request = it != m_Entries.end() ? it->second.Asked : Request();
			request.Parameters = std::move(parameters);
			return Set(animator, request, outError);
		}
		// A live request goes on: its graph takes the values that changed at the next update.
		if (!animator.IsValid() || animator.GetScene() != &m_Scene || !animator.HasComponent<AnimatorComponent>())
		{
			if (outError)
				*outError = "the entity has no Animator component";
			return false;
		}
		if (!CheckParameters(parameters, outError))
			return false;
		Entry& entry = it->second;
		m_RequestsRevision++;
		entry.Asked.Parameters = std::move(parameters);
		entry.Dirty = true;
		entry.State = Status::Waiting;
		entry.Error.clear();
		return true;
	}

	bool AnimationPreview::SetPaused(Entity animator, bool paused)
	{
		auto it = m_Entries.find(animator.GetHandle());
		if (it == m_Entries.end() || !it->second.Asked.Live)
			return false;
		it->second.Paused = paused;
		return true;
	}

	bool AnimationPreview::IsAnimating() const
	{
		for (const auto& [handle, entry] : m_Entries)
		{
			if (entry.Asked.Live && entry.Live && !entry.Paused)
				return true;
		}
		return false;
	}

	bool AnimationPreview::IsPaused(Entity animator) const
	{
		auto it = m_Entries.find(animator.GetHandle());
		return it != m_Entries.end() && it->second.Asked.Live && it->second.Paused;
	}

	const std::vector<AnimationPreviewParameter>* AnimationPreview::GetLiveValues(Entity animator) const
	{
		auto it = m_Entries.find(animator.GetHandle());
		if (it == m_Entries.end() || !it->second.Asked.Live || !it->second.Live || it->second.Dirty)
			return nullptr;
		return &it->second.Live->Applied;
	}

	bool AnimationPreview::Step(Entity animator, float seconds, std::string* outError)
	{
		auto it = m_Entries.find(animator.GetHandle());
		if (it == m_Entries.end() || !it->second.Asked.Live)
		{
			if (outError)
				*outError = "the animator has no live preview";
			return false;
		}
		if (!std::isfinite(seconds) || !(seconds > 0.0f) || seconds > c_MaxLiveStep)
		{
			if (outError)
				*outError = fmt::format("the step must be more than 0 and at most {} seconds", c_MaxLiveStep);
			return false;
		}
		it->second.PendingTime = std::min(it->second.PendingTime + seconds, c_MaxLiveStep);
		return true;
	}

	bool AnimationPreview::Clear(Entity animator)
	{
		auto it = m_Entries.find(animator.GetHandle());
		if (it == m_Entries.end())
			return false;
		if (it->second.Version != 0)
			m_PosesVersion++;
		m_Entries.erase(it);
		m_RequestsRevision++;
		UpdateRenderTransforms();
		return true;
	}

	void AnimationPreview::ClearAll()
	{
		if (!m_Entries.empty())
		{
			m_PosesVersion++;
			m_RequestsRevision++;
		}
		m_Entries.clear();
		UpdateRenderTransforms();
	}

	void AnimationPreview::Fail(Entry& entry, std::string error, bool requestInvalid)
	{
		if (entry.Version != 0)
		{
			entry.Version = 0;
			m_PosesVersion++;
		}
		entry.State = Status::Failed;
		entry.Error = std::move(error);
		entry.RequestInvalid = requestInvalid;
		entry.Dirty = false;
		// A live graph starts over once the request works again.
		entry.Live.reset();
		entry.PendingTime = 0.0f;
	}

	std::vector<std::pair<entt::entity, AnimationPreview::Request>> AnimationPreview::GetRequests() const
	{
		std::vector<std::pair<entt::entity, Request>> requests;
		requests.reserve(m_Entries.size());
		for (const auto& [handle, entry] : m_Entries)
			requests.emplace_back(handle, entry.Asked);
		// In a fixed order: entity handles, not the map's.
		std::sort(requests.begin(), requests.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
		return requests;
	}

	std::string AnimationPreview::DescribeStates(const AnimationController& controller)
	{
		std::string names;
		for (const AnimationState& state : controller.GetStates())
		{
			if (!names.empty())
				names += ", ";
			names += state.Name;
		}
		return names.empty() ? std::string("none") : names;
	}

	void AnimationPreview::Update(float deltaTime)
	{
		AssetManagerBase* manager = m_Scene.GetAssetManager();
		if (m_Specification.RestPoses && manager)
			UpdateRestPoses(*manager);
		const float advance = std::isfinite(deltaTime) && deltaTime > 0.0f ? std::min(deltaTime, c_MaxLiveStep) : 0.0f;
		for (auto& [handle, entry] : m_Entries)
		{
			// Live graphs that run take the frame's time (kept while their assets reload, up to one long step).
			if (entry.Live && !entry.Paused && advance > 0.0f)
				entry.PendingTime = std::min(entry.PendingTime + advance, c_MaxLiveStep);
			UpdateEntry(manager, handle, entry);
		}
		UpdateRenderTransforms();
	}

	void AnimationPreview::SetRestPoseState(RestPose& pose, RestPose::State state)
	{
		if (pose.Status == RestPose::State::Waiting && state != RestPose::State::Waiting)
			m_WaitingRestPoses--;
		else if (pose.Status != RestPose::State::Waiting && state == RestPose::State::Waiting)
			m_WaitingRestPoses++;
		pose.Status = state;
	}

	void AnimationPreview::FailRestPose(RestPose& pose, std::vector<std::pair<AssetHandle, uint64_t>> sources)
	{
		// Its animators show no pose (the skinned meshes their bind pose, as without a provider) until a source changes.
		pose.Sources = std::move(sources);
		pose.ClipJoints.clear();
		SetRestPoseState(pose, RestPose::State::Failed);
		if (pose.Version != 0)
		{
			pose.Model.clear();
			pose.Version = 0;
			m_PosesVersion++;
		}
	}

	void AnimationPreview::ReleaseRestPose(const EditPoseKey& key)
	{
		auto it = m_RestPoses.find(key);
		if (it == m_RestPoses.end() || --it->second.Animators > 0)
			return;
		SetRestPoseState(it->second, RestPose::State::Ready); // Counts as waiting no more
		m_RestPoses.erase(it);
	}

	AnimationPreview::EditPoseKey AnimationPreview::MakeEditPoseKey(const AnimatorComponent& component) const
	{
		EditPoseKey key;
		key.Skeleton = component.Skeleton;
		if (m_Specification.EditPose == AnimationEditPose::ClipStart && (component.Controller.IsValid() || component.Clip.IsValid()))
		{
			// What it plays on start: its controller's default state, or (no controller, or one that does not load) its clip.
			key.Controller = component.Controller;
			key.Clip = component.Clip;
			key.RootMotion = component.ApplyRootMotion;
		}
		return key;
	}

	void AnimationPreview::ExamineAnimator(entt::entity handle)
	{
		m_Stats.AnimatorsExamined++;
		const entt::registry& registry = m_Scene.GetRegistry();
		const AnimatorComponent* component = registry.valid(handle) ? registry.try_get<AnimatorComponent>(handle) : nullptr;
		const EditPoseKey key = component ? MakeEditPoseKey(*component) : EditPoseKey();
		auto it = m_RestAnimators.find(handle);
		const EditPoseKey previous = it != m_RestAnimators.end() ? it->second : EditPoseKey();
		if (previous == key)
			return;
		// What the animator shows changes (a request still wins over it).
		m_PosesVersion++;
		if (previous.Skeleton.IsValid())
		{
			m_RestAnimators.erase(it);
			ReleaseRestPose(previous);
		}
		if (!key.Skeleton.IsValid())
			return;
		m_RestAnimators.emplace(handle, key);
		auto [pose, added] = m_RestPoses.try_emplace(key);
		pose->second.Animators++;
		if (added)
			m_WaitingRestPoses++; // A new entry starts out waiting for its skeleton
	}

	void AnimationPreview::UpdateRestPoses(AssetManagerBase& manager)
	{
		// Animators that were added, removed or changed since the last update; each once.
		if (!m_DirtyAnimators.empty())
		{
			std::sort(m_DirtyAnimators.begin(), m_DirtyAnimators.end());
			m_DirtyAnimators.erase(std::unique(m_DirtyAnimators.begin(), m_DirtyAnimators.end()), m_DirtyAnimators.end());
			for (const entt::entity handle : m_DirtyAnimators)
				ExamineAnimator(handle);
			m_DirtyAnimators.clear();
		}

		// Poses whose assets' sources changed (a reimport) are posed again; loads and evictions change nothing.
		const uint64_t contentVersion = manager.GetContentVersion();
		if (contentVersion != m_ContentVersion && !m_RestPoses.empty())
		{
			m_ContentChanges.clear();
			const bool known = manager.GetContentChanges(m_ContentVersion, m_ContentChanges);
			for (auto& [key, pose] : m_RestPoses)
			{
				if (pose.Status == RestPose::State::Waiting)
					continue;
				for (const auto& [handle, revision] : pose.Sources)
				{
					const bool changed = !known || std::find(m_ContentChanges.begin(), m_ContentChanges.end(), handle) != m_ContentChanges.end();
					if (changed && manager.GetSourceRevisions(handle).Current != revision)
					{
						SetRestPoseState(pose, RestPose::State::Waiting);
						break;
					}
				}
			}
		}
		m_ContentVersion = contentVersion;

		if (m_WaitingRestPoses == 0)
			return;
		for (auto& [key, pose] : m_RestPoses)
		{
			if (pose.Status != RestPose::State::Waiting)
				continue;
			// Each asset as it is loaded now, from the source it has now: one whose reimport is still loading counts as on its
			// way (its previous version shows meanwhile). The sources of assets that arrived or did not load are recorded, so
			// that a reimport (or a first import of a missing one) poses the animators again.
			std::vector<std::pair<AssetHandle, uint64_t>> sources;
			auto request = [this, &manager, &sources](AssetHandle handle, AssetType type, Ref<Asset>& outAsset)
			{
				m_Stats.AssetRequests++;
				Arrival arrival = RequestAsset(manager, handle, type, outAsset);
				const AssetSourceRevisions revisions = manager.GetSourceRevisions(handle);
				if (arrival == Arrival::Ready && revisions.Loaded != revisions.Current)
					arrival = Arrival::Loading;
				if (arrival != Arrival::Loading)
					sources.emplace_back(handle, revisions.Current);
				return arrival;
			};
			Ref<Asset> skeletonAsset;
			const Arrival skeletonArrival = request(key.Skeleton, AssetType::Skeleton, skeletonAsset);
			if (skeletonArrival == Arrival::Failed)
			{
				FailRestPose(pose, std::move(sources));
				continue;
			}
			// What it plays on start, as in play mode: without its controller (one that does not load) its clip, and a clip that
			// does not load shows the rest pose.
			Ref<Asset> controllerAsset;
			bool loading = skeletonArrival == Arrival::Loading;
			if (key.Controller.IsValid())
				loading = request(key.Controller, AssetType::AnimationController, controllerAsset) == Arrival::Loading || loading;
			if (loading)
				continue;
			const Skeleton& skeleton = static_cast<const Skeleton&>(*skeletonAsset);
			// Graph controllers (version 2) play nothing here, as in play mode: the animator shows its clip.
			const AnimationController* controller = controllerAsset ? static_cast<const AnimationController*>(controllerAsset.get()) : nullptr;
			if (controller && controller->IsGraph())
				controller = nullptr;
			const uint32_t state = controller ? controller->GetDefaultState() : AnimatorInstance::c_ClipState;
			const AssetHandle clipHandle = controller ? controller->GetStates()[state].Clip : key.Clip;
			Ref<Asset> clipAsset;
			if (clipHandle.IsValid() && request(clipHandle, AssetType::AnimationClip, clipAsset) == Arrival::Loading)
				continue;

			const AnimationClip* clip = clipAsset ? static_cast<const AnimationClip*>(clipAsset.get()) : nullptr;
			pose.ClipJoints.clear();
			if (clip)
			{
				if (!EvaluateAnimator(skeleton, controller, state, clip, UUID::Null(), 0.0f, true, key.RootMotion, m_Scratch, pose.Model))
				{
					FailRestPose(pose, std::move(sources));
					continue;
				}
				pose.ClipJoints = skeleton.GetJointNames();
			}
			else
			{
				ComputeRestPose(skeleton, pose.Model);
			}
			pose.Version = m_NextVersion++;
			pose.Sources = std::move(sources);
			SetRestPoseState(pose, RestPose::State::Ready);
			m_Stats.RestPosesComputed++;
			m_PosesVersion++;
		}
	}

	std::optional<glm::mat4> AnimationPreview::GetAttachmentWorld(Entity entity, const AttachToJointComponent& attachment) const
	{
		const Entity animator = m_Scene.GetEntityByUUID(attachment.Animator);
		// An entity above its animator would carry the animator along (as in play, it is not placed).
		if (!animator || animator == entity || m_Scene.IsDescendantOf(animator, entity))
			return std::nullopt;
		auto it = m_Entries.find(animator.GetHandle());
		if (it == m_Entries.end())
		{
			// A clip-start edit pose places attachments like a request does (rest poses leave them where the importer put them).
			const auto animatorIt = m_RestAnimators.find(animator.GetHandle());
			const auto pose = animatorIt != m_RestAnimators.end() ? m_RestPoses.find(animatorIt->second) : m_RestPoses.end();
			if (pose == m_RestPoses.end() || pose->second.Version == 0 || pose->second.ClipJoints.empty())
				return std::nullopt;
			const std::vector<std::string>& joints = pose->second.ClipJoints;
			const auto joint = std::find(joints.begin(), joints.end(), attachment.Joint);
			if (joint == joints.end() || static_cast<size_t>(joint - joints.begin()) >= pose->second.Model.size())
				return std::nullopt;
			return m_Scene.GetWorldTransform(animator) * pose->second.Model[static_cast<size_t>(joint - joints.begin())];
		}
		if (it->second.Version == 0 || it->second.Objects.empty())
			return std::nullopt;
		// The skeleton the pose was computed with (requested every update, so it is loaded while the pose shows).
		const std::shared_ptr<const Asset> skeleton = it->second.Objects[0].lock();
		if (!skeleton || skeleton->GetType() != AssetType::Skeleton)
			return std::nullopt;
		const JointIndex joint = static_cast<const Skeleton&>(*skeleton).FindJoint(attachment.Joint);
		if (joint == c_NoJoint || joint >= it->second.Pose.size())
			return std::nullopt;
		return m_Scene.GetWorldTransform(animator) * it->second.Pose[joint];
	}

	void AnimationPreview::UpdateRenderTransforms()
	{
		// Attachments are placed by requests only (the importer put them at the rest pose already), so nothing to do unless
		// the requests, their poses or what the attachments hang from changed.
		const RenderInputs inputs { m_PosesVersion, m_Scene.GetTransformsVersion(), m_Scene.GetHierarchyVersion(), m_RequestsRevision,
			m_AttachmentsRevision };
		if (inputs == m_RenderInputs)
			return;
		m_RenderInputs = inputs;
		std::vector<RenderTransform> transforms;
		bool posed = false;
		for (const auto& [handle, entry] : m_Entries)
			posed = posed || entry.Version != 0;
		for (const auto& [key, pose] : m_RestPoses)
			posed = posed || (pose.Version != 0 && !pose.ClipJoints.empty());
		if (posed)
		{
			const entt::registry& registry = m_Scene.GetRegistry();
			std::vector<Entity> stack;
			for (const auto [handle, attachment] : registry.view<AttachToJointComponent>().each())
			{
				const Entity entity(handle, &m_Scene);
				if (!m_Scene.IsActiveInHierarchy(entity))
					continue;
				const std::optional<glm::mat4> world = GetAttachmentWorld(entity, attachment);
				if (!world)
					continue;
				const glm::mat4 sceneWorld = m_Scene.GetWorldTransform(entity);
				if (!(std::abs(glm::determinant(glm::mat3(sceneWorld))) > Scene::c_MinInvertibleDeterminant))
					continue;
				// The attachment and what is under it move together: by the change from where the scene has the attachment to
				// its joint. An attachment below it that is placed itself starts its own subtree.
				const glm::mat4 change = *world * glm::inverse(sceneWorld);
				stack.assign(1, entity);
				while (!stack.empty())
				{
					const Entity current = stack.back();
					stack.pop_back();
					if (current != entity)
					{
						const AttachToJointComponent* inner = current.TryGetComponent<AttachToJointComponent>();
						if (inner && m_Scene.IsActiveInHierarchy(current) && GetAttachmentWorld(current, *inner))
							continue;
					}
					if (current.HasComponent<MeshRendererComponent>())
						transforms.push_back(RenderTransform { current.GetHandle(), current == entity ? *world : change * m_Scene.GetWorldTransform(current) });
					for (const Entity child : current.GetChildren())
						stack.push_back(child);
				}
			}
		}

		bool same = transforms.size() == m_RenderTransforms.size();
		for (size_t index = 0; same && index < transforms.size(); index++)
		{
			same = transforms[index].Entity == m_RenderTransforms[index].Entity
				&& std::memcmp(&transforms[index].World, &m_RenderTransforms[index].World, sizeof(glm::mat4)) == 0;
		}
		if (same)
			return;
		m_RenderTransforms = std::move(transforms);
		m_RenderTransformsVersion++;
	}

	void AnimationPreview::UpdateEntry(AssetManagerBase* manager, entt::entity handle, Entry& entry)
	{
		const Entity entity(handle, &m_Scene);
		const AnimatorComponent* component = entity.IsValid() ? entity.TryGetComponent<AnimatorComponent>() : nullptr;
		if (!component)
		{
			Fail(entry, "the entity has no Animator component");
			return;
		}
		// What the pose depends on in the component.
		if (component->Skeleton != entry.Skeleton || component->Controller != entry.Controller || component->Clip != entry.ComponentClip
			|| component->Loop != entry.Loop || component->ApplyRootMotion != entry.RootMotion)
		{
			entry.Skeleton = component->Skeleton;
			entry.Controller = component->Controller;
			entry.ComponentClip = component->Clip;
			entry.Loop = component->Loop;
			entry.RootMotion = component->ApplyRootMotion;
			entry.Dirty = true;
			entry.Restart = true;
		}
		if (const float scale = GetUniformScale(m_Scene.GetWorldTransform(entity)); std::abs(scale - entry.Scale) > 1.0e-4f * entry.Scale)
		{
			entry.Scale = scale;
			entry.Dirty = true;
		}
		if (entry.State == Status::Failed && !entry.Dirty)
			return;

		if (!manager)
		{
			Fail(entry, "no asset manager is active");
			return;
		}
		if (!component->Skeleton.IsValid())
		{
			Fail(entry, "the Animator has no skeleton");
			return;
		}
		bool loading = false;
		Ref<Asset> skeletonAsset;
		switch (RequestAsset(*manager, component->Skeleton, AssetType::Skeleton, skeletonAsset))
		{
			case Arrival::Ready: break;
			case Arrival::Loading: loading = true; break;
			case Arrival::Failed: Fail(entry, "the Animator's skeleton did not load"); return;
		}
		// Without its controller (none, or one that did not load) the animator plays its clip, like in play mode.
		Ref<Asset> controllerAsset;
		if (component->Controller.IsValid() && RequestAsset(*manager, component->Controller, AssetType::AnimationController, controllerAsset) == Arrival::Loading)
			loading = true;
		if (loading)
		{
			// The pose computed before (if any) shows until the assets arrive; it is not the one asked for yet.
			entry.State = Status::Waiting;
			return;
		}
		const Ref<Skeleton> skeleton = std::static_pointer_cast<Skeleton>(skeletonAsset);
		Ref<AnimationController> controller = controllerAsset ? std::static_pointer_cast<AnimationController>(controllerAsset) : nullptr;
		// A graph that compiles plays (a clip asked for still shows the clip); one that does not plays the animator's clip, as
		// in play mode.
		if (controller && controller->IsGraph() && controller->GetGraph() && !entry.Asked.Clip.IsValid())
		{
			if (!entry.Asked.State.empty())
			{
				Fail(entry, fmt::format("the controller is an animation graph: it is previewed by its parameters and a time, not by a state ('{}')",
					entry.Asked.State), true);
				return;
			}
			UpdateGraphEntry(*manager, *component, entry, skeleton, *controller, { skeletonAsset, controllerAsset });
			return;
		}
		if (controller && controller->IsGraph())
			controller.reset();
		// No graph plays (Live is ignored): a running one is let go.
		entry.Live.reset();
		entry.PendingTime = 0.0f;
		if (!entry.Asked.Parameters.empty())
		{
			Fail(entry, "parameter values are for an animator whose controller is an animation graph that compiles, previewed without a clip", true);
			return;
		}

		// The clip the request shows: a named state's, a clip, or what the animator plays on start.
		uint32_t state = AnimatorInstance::c_ClipState;
		AssetHandle clipHandle = UUID::Null();
		if (!entry.Asked.State.empty())
		{
			if (!controller)
			{
				Fail(entry, fmt::format("the Animator has no controller with a state '{}'", entry.Asked.State), true);
				return;
			}
			state = controller->FindState(entry.Asked.State);
			if (state == ~0u)
			{
				Fail(entry, fmt::format("the controller has no state '{}' (its states: {})", entry.Asked.State, DescribeStates(*controller)), true);
				return;
			}
			clipHandle = controller->GetStates()[state].Clip;
		}
		else if (entry.Asked.Clip.IsValid())
		{
			clipHandle = entry.Asked.Clip;
		}
		else if (controller)
		{
			state = controller->GetDefaultState();
			clipHandle = controller->GetStates()[state].Clip;
		}
		else
		{
			clipHandle = component->Clip;
		}
		Ref<Asset> clipAsset;
		if (clipHandle.IsValid())
		{
			switch (RequestAsset(*manager, clipHandle, AssetType::AnimationClip, clipAsset))
			{
				case Arrival::Ready: break;
				case Arrival::Loading: entry.State = Status::Waiting; return;
				case Arrival::Failed:
					// A clip asked for by name must exist; a state's clip that did not load shows the rest pose, as in play.
					if (entry.Asked.State.empty() && entry.Asked.Clip.IsValid())
					{
						Fail(entry, fmt::format("asset {} is not an animation clip that loads", clipHandle.ToString()));
						return;
					}
					break;
			}
		}

		// Nothing changed since the pose was computed: no work.
		const std::vector<std::weak_ptr<const Asset>> objects = { skeletonAsset, controllerAsset, clipAsset };
		bool sameObjects = entry.Objects.size() == objects.size();
		for (size_t index = 0; sameObjects && index < objects.size(); index++)
			sameObjects = !entry.Objects[index].owner_before(objects[index]) && !objects[index].owner_before(entry.Objects[index]);
		if (!entry.Dirty && sameObjects && entry.State == Status::Posed)
			return;

		const AnimationClip* clip = clipAsset ? static_cast<const AnimationClip*>(clipAsset.get()) : nullptr;
		if (!EvaluateAnimator(*skeleton, controller.get(), state, clip, entry.Asked.Clip, entry.Asked.Time, component->Loop, component->ApplyRootMotion,
			m_Scratch, entry.Pose))
		{
			Fail(entry, "the pose could not be computed");
			return;
		}
		entry.Objects = objects;
		entry.Version = m_NextVersion++;
		entry.State = Status::Posed;
		entry.Dirty = false;
		entry.Error.clear();
		m_PosesVersion++;
	}

	void AnimationPreview::UpdateGraphEntry(AssetManagerBase& manager, const AnimatorComponent& component, Entry& entry, const Ref<const Skeleton>& skeleton,
		const AnimationController& controller, std::vector<std::weak_ptr<const Asset>> objects)
	{
		const Ref<const AnimationGraphDefinition>& graph = controller.GetGraph();
		const std::span<const AnimationParameterDefinition> declared = graph->GetParameters();
		// The values must fit the graph's parameters (Bool also sets a Trigger).
		for (const AnimationPreviewParameter& parameter : entry.Asked.Parameters)
		{
			const int32_t index = graph->FindParameter(parameter.Name);
			if (index < 0)
			{
				std::string names;
				for (const AnimationParameterDefinition& definition : declared)
					names += (names.empty() ? "" : ", ") + definition.Name;
				Fail(entry, fmt::format("the graph has no parameter '{}' (its parameters: {})", parameter.Name, names.empty() ? "none" : names), true);
				return;
			}
			const GraphParameterType type = declared[static_cast<size_t>(index)].Type;
			if (type != parameter.Type && !(type == GraphParameterType::Trigger && parameter.Type == GraphParameterType::Bool))
			{
				Fail(entry, fmt::format("the graph's parameter '{}' is a {}, not a {}", parameter.Name, GraphParameterTypeToString(type),
					GraphParameterTypeToString(parameter.Type)), true);
				return;
			}
		}

		// The assets its nodes name, by handle, of a type the graph's registry accepts, clip setups bound to their clips
		// (AnimationGraphResources; others, and those that do not load, are missing: their nodes play nothing).
		const AnimationNodeRegistry& registry = controller.GetRegistry() ? *controller.GetRegistry() : AnimationNodeRegistry::GetProcessRegistry();
		const std::span<const AnimationGraphResource> resources = graph->GetResources();
		std::vector<Ref<Asset>> loaded(resources.size());
		for (size_t index = 0; index < resources.size(); index++)
		{
			AnimationGraphResolvedResource resolved = AnimationGraphResources::Resolve(&manager, registry, resources[index]);
			if (resolved.State == AnimationGraphResourceState::Loading)
			{
				entry.State = Status::Waiting;
				return;
			}
			loaded[index] = std::move(resolved.LoadedAsset);
			objects.push_back(loaded[index]);
		}

		bool sameObjects = entry.Objects.size() == objects.size();
		for (size_t index = 0; sameObjects && index < objects.size(); index++)
			sameObjects = !entry.Objects[index].owner_before(objects[index]) && !objects[index].owner_before(entry.Objects[index]);

		std::vector<JointPose>* local = nullptr;
		std::vector<JointPose> replayed;
		if (entry.Asked.Live)
		{
			LiveGraph* live = entry.Live.get();
			if (!live || entry.Restart || !sameObjects || live->AppliesRootMotion != component.ApplyRootMotion)
			{
				// Made (again) and played to the request's time; from then on it goes on by the time updates give it.
				entry.Live.reset();
				Scope<LiveGraph> made = CreateScope<LiveGraph>();
				made->Instance = CreateScope<AnimationGraphInstance>(graph, skeleton, loaded);
				if (!made->Instance->IsValid())
				{
					Fail(entry, "the graph could not be made for the animator's skeleton");
					return;
				}
				made->RootMotion = RootMotionSetup::Create(*skeleton);
				made->AppliesRootMotion = component.ApplyRootMotion;
				if (made->AppliesRootMotion)
					made->Instance->SetRootMotion(&made->RootMotion);
				made->Local = skeleton->GetRestPose();
				PlayGraphFromStart(*made->Instance, entry, made->Local);
				made->Applied = entry.Asked.Parameters;
				entry.Live = std::move(made);
				entry.PendingTime = 0.0f;
				entry.Restart = false;
			}
			else
			{
				// Values asked since the latest pose (SetParameters) that changed go into the running graph, which goes on from
				// where it is.
				bool changed = false;
				if (entry.Dirty)
				{
					changed = ApplyParameterChanges(*live->Instance, live->Applied, entry.Asked.Parameters);
					live->Applied = entry.Asked.Parameters;
				}
				const float deltaTime = entry.PendingTime;
				entry.PendingTime = 0.0f;
				if (!changed && !(deltaTime > 0.0f))
				{
					// Nothing to play: the pose shown is the request's.
					entry.State = Status::Posed;
					entry.Dirty = false;
					return;
				}
				StepGraph(*live->Instance, deltaTime, entry.Scale, live->Local);
			}
			KeepConsumedTriggers(*entry.Live->Instance, entry.Live->Applied);
			local = &entry.Live->Local;
		}
		else
		{
			entry.Live.reset();
			entry.PendingTime = 0.0f;
			if (!entry.Dirty && sameObjects && entry.State == Status::Posed)
				return;
			// From the graph's start to the time, as an animator plays it.
			AnimationGraphInstance instance(graph, skeleton, loaded);
			if (!instance.IsValid())
			{
				Fail(entry, "the graph could not be made for the animator's skeleton");
				return;
			}
			const RootMotionSetup rootMotion = RootMotionSetup::Create(*skeleton);
			if (component.ApplyRootMotion)
				instance.SetRootMotion(&rootMotion);
			replayed = skeleton->GetRestPose();
			PlayGraphFromStart(instance, entry, replayed);
			local = &replayed;
		}
		entry.Pose.resize(skeleton->GetJointCount());
		skeleton->ComputeModelTransforms(*local, entry.Pose);

		entry.Objects = std::move(objects);
		entry.Version = m_NextVersion++;
		entry.State = Status::Posed;
		entry.Dirty = false;
		entry.Error.clear();
		m_PosesVersion++;
	}

	void AnimationPreview::PlayGraphFromStart(AnimationGraphInstance& instance, const Entry& entry, std::vector<JointPose>& local)
	{
		// The request's values (checked against the graph's parameters), then the time in c_GraphStep steps (both stages; the
		// probes miss), with the root's motion held out of the pose when the animator applies root motion (the caller's setup).
		for (const AnimationPreviewParameter& parameter : entry.Asked.Parameters)
			SetPreviewParameter(instance, parameter.Name, parameter.Type, parameter.Value);
		const uint32_t steps = entry.Asked.Time > 0.0f
			? std::clamp(static_cast<uint32_t>(std::ceil(entry.Asked.Time / c_GraphStep)), 1u, c_MaxGraphSteps) : 0u;
		const float step = steps > 0 ? entry.Asked.Time / static_cast<float>(steps) : 0.0f;
		for (uint32_t update = 0; update < std::max(steps, 1u); update++)
			StepGraph(instance, step, entry.Scale, local);
	}

	void AnimationPreview::StepGraph(AnimationGraphInstance& instance, float deltaTime, float scale, std::vector<JointPose>& local)
	{
		instance.Update(deltaTime, AnimationTransform { .Scale = scale });
		if (instance.ExecutePrePhysicsTasks(m_GraphPool, local) == PoseTaskStatus::PostPhysicsPending)
			instance.ExecutePostPhysicsTasks(AnimationTransform(), local);
		m_Stats.GraphUpdates++;
	}

	AnimationPreview::Status AnimationPreview::GetStatus(Entity animator, std::string* outError, bool* outRequestInvalid) const
	{
		auto it = m_Entries.find(animator.GetHandle());
		if (it == m_Entries.end())
			return Status::None;
		if (outError)
			*outError = it->second.Error;
		if (outRequestInvalid)
			*outRequestInvalid = it->second.State == Status::Failed && it->second.RequestInvalid;
		return it->second.State;
	}

	bool AnimationPreview::GetPose(entt::entity animator, SkeletonPose& outPose) const
	{
		// A request's pose wins; without one (or before its first pose), the skeleton's rest pose.
		if (auto it = m_Entries.find(animator); it != m_Entries.end() && it->second.Version != 0)
		{
			outPose.Joints = it->second.Pose;
			outPose.Version = it->second.Version;
			return true;
		}
		const auto animatorIt = m_RestAnimators.find(animator);
		if (animatorIt == m_RestAnimators.end())
			return false;
		const auto pose = m_RestPoses.find(animatorIt->second);
		if (pose == m_RestPoses.end() || pose->second.Version == 0)
			return false;
		outPose.Joints = pose->second.Model;
		outPose.Version = pose->second.Version;
		return true;
	}

}
