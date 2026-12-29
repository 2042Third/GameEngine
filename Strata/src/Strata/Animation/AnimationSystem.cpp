#include "stpch.h"
#include "Strata/Animation/AnimationSystem.h"

#include "Strata/Animation/AnimationClipSource.h"
#include "Strata/Animation/AnimationComponents.h"
#include "Strata/Animation/AnimationController.h"
#include "Strata/Animation/AnimationGraphResources.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/PoseNodeResults.h"
#include "Strata/Animation/Graph/StateMachineNode.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/JobSystem.h"
#include "Strata/Core/Log.h"
#include "Strata/Core/Profiling.h"
#include "Strata/Math/Math.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace Strata
{

	namespace
	{

		// The highest speed an animator accepts (AnimatorComponent::Speed's range, AnimationController::c_MaxSpeed).
		constexpr float c_MaxAnimatorSpeed = AnimationController::c_MaxSpeed;
		// Parameters that fill themselves, of an entity without a character controller: its motion is measured over a few
		// frames, and an entity that is suddenly elsewhere did not walk there (metres per second).
		constexpr float c_MotionWindow = 0.05f;
		constexpr float c_MaxFilledSpeed = 50.0f;

		// A graph animator's state for IAnimatorControl's queries: a state forced for the instance it will have (none made yet,
		// or one of an older graph to be made again; from its start, fading when it fades), else its instance's.
		std::optional<AnimationGraphStates::Info> CurrentGraphState(const AnimationGraphInstance* instance, const std::optional<std::string>* pending, float pendingFade)
		{
			if (pending && *pending)
				return AnimationGraphStates::Info { **pending, 0.0, pendingFade > 0.0f };
			if (instance)
				return AnimationGraphStates::GetCurrent(*instance);
			return std::nullopt;
		}

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		// Whether a graph parameter value of the type is one the graph takes (graphs never see NaN or infinity).
		bool IsFiniteGraphValue(GraphParameterType type, const GraphParameterValue& value)
		{
			switch (type)
			{
				case GraphParameterType::Float: return std::isfinite(value.Float);
				case GraphParameterType::Vector: return IsFinite(value.Vector);
				case GraphParameterType::Target:
				{
					const glm::quat& rotation = value.Target.Transform.Rotation;
					return IsFinite(value.Target.Transform.Translation) && std::isfinite(rotation.x) && std::isfinite(rotation.y) && std::isfinite(rotation.z)
						&& std::isfinite(rotation.w) && std::isfinite(value.Target.Transform.Scale);
				}
				case GraphParameterType::Bool:
				case GraphParameterType::Trigger:
				case GraphParameterType::ID: return true;
			}
			return false;
		}

		// A target's transform from a position and a rotation (normalized; nothing for a rotation of no length or values that
		// are not finite).
		std::optional<AnimationTransform> MakeTargetTransform(const glm::vec3& position, const glm::quat& rotation)
		{
			const float lengthSquared = glm::dot(rotation, rotation);
			if (!IsFinite(position) || !std::isfinite(lengthSquared) || !(lengthSquared > 1.0e-12f))
				return std::nullopt;
			AnimationTransform transform;
			transform.Translation = position;
			transform.Rotation = rotation / std::sqrt(lengthSquared);
			return transform;
		}

		bool SameMatrix(const glm::mat4& a, const glm::mat4& b)
		{
			return std::memcmp(&a, &b, sizeof(glm::mat4)) == 0;
		}

		// The asset's object of type T (requesting the load), or null; outLoading tells a load in progress from an asset that
		// will not come (failed, unknown, of another type).
		template<typename T>
		Ref<T> RequestAsset(AssetHandle handle, bool& outLoading)
		{
			outLoading = false;
			const Ref<AssetManagerBase>& manager = AssetManager::GetActive();
			if (!manager || !handle.IsValid())
				return nullptr;
			if (Ref<Asset> asset = manager->GetAsset(handle))
				return asset->GetType() == T::GetStaticType() ? std::static_pointer_cast<T>(asset) : nullptr;
			outLoading = manager->GetAssetState(handle) == AssetState::Loading;
			return nullptr;
		}

		std::string DescribeAsset(AssetHandle handle)
		{
			const Ref<AssetManagerBase>& manager = AssetManager::GetActive();
			if (manager)
			{
				if (const std::optional<AssetMetadata> metadata = manager->GetMetadata(handle))
					return metadata->SubAssetKey.empty() ? metadata->Path : fmt::format("{} ({})", metadata->Path, metadata->SubAssetKey);
			}
			return fmt::format("{:016X}", static_cast<uint64_t>(handle));
		}

		std::string DescribeFailure(AssetHandle handle, AssetType expected)
		{
			const Ref<AssetManagerBase>& manager = AssetManager::GetActive();
			if (!manager)
				return "no asset manager is active";
			if (!manager->IsHandleValid(handle))
				return "it is not a known asset";
			if (manager->GetAssetType(handle) != expected)
				return fmt::format("it is not a {}", AssetTypeToString(expected));
			const std::string error = manager->GetAssetError(handle);
			return error.empty() ? std::string("it did not load") : error;
		}

		// The relative difference between an entity's scale factors past which a graph's uniform scale (their mean) is reported.
		constexpr float c_NonUniformScaleTolerance = 1.0e-3f;

		// An entity's world transform as graphs take it: its position, rotation and uniform scale (the poses are in the
		// entity's model space, which its scale scales, so world-space probes and targets come into it through the scale).
		// A non-uniform scale is taken as the mean of its factors (outNonUniform); one that is not finite or positive as 1.
		AnimationTransform ToAnimationTransform(const glm::mat4& world, bool* outNonUniform = nullptr)
		{
			AnimationTransform transform;
			transform.Translation = glm::vec3(world[3]);
			glm::vec3 translation;
			glm::quat rotation;
			glm::vec3 scale;
			if (outNonUniform)
				*outNonUniform = false;
			if (Math::DecomposeTransform(world, translation, rotation, scale) && std::isfinite(rotation.x) && std::isfinite(rotation.y)
				&& std::isfinite(rotation.z) && std::isfinite(rotation.w))
			{
				transform.Rotation = glm::normalize(rotation);
				const glm::vec3 factors = glm::abs(scale);
				transform.Scale = AnimationMath::GetUniformScale(factors);
				const float spread = std::max({ factors.x, factors.y, factors.z }) - std::min({ factors.x, factors.y, factors.z });
				if (outNonUniform)
					*outNonUniform = IsFinite(factors) && spread > c_NonUniformScaleTolerance * transform.Scale;
			}
			if (!IsFinite(transform.Translation))
				transform.Translation = glm::vec3(0.0f);
			return transform;
		}

		// Carries a probe a node asked for in the world of the update's transform (`from`) along with the animator to where
		// the frame draws it (`to`): a ray placed relative to the character stays where it was relative to it.
		GraphProbeRequest MoveProbe(const GraphProbeRequest& request, const AnimationTransform& from, const AnimationTransform& to)
		{
			const AnimationTransform toCharacter = from.GetInverse();
			GraphProbeRequest moved = request;
			moved.Origin = to.TransformPoint(toCharacter.TransformPoint(request.Origin));
			moved.Direction = to.TransformDirection(toCharacter.TransformDirection(request.Direction));
			moved.MaxDistance = request.MaxDistance * (to.Scale / from.Scale);
			return moved;
		}

	}

	AnimationSystem::AnimationSystem(Scene& scene)
		: m_Scene(scene)
	{
		m_Scene.RegisterService<ISkinningPoses>(*this);
		m_Scene.RegisterService<IAnimatorControl>(*this);
		m_Scene.RegisterService<IAnimationEventSource>(*this);
		entt::registry& registry = m_Scene.GetRegistry();
		m_Connections.emplace_back(registry.on_construct<AnimatorComponent>().connect<&AnimationSystem::OnAnimatorAdded>(*this));
		m_Connections.emplace_back(registry.on_destroy<AnimatorComponent>().connect<&AnimationSystem::OnAnimatorRemoved>(*this));
		m_Connections.emplace_back(registry.on_destroy<AttachToJointComponent>().connect<&AnimationSystem::OnAttachmentRemoved>(*this));
		m_Connections.emplace_back(registry.on_construct<SkinComponent>().connect<&AnimationSystem::OnSkinChanged>(*this));
		m_Connections.emplace_back(registry.on_update<SkinComponent>().connect<&AnimationSystem::OnSkinChanged>(*this));
		m_Connections.emplace_back(registry.on_destroy<SkinComponent>().connect<&AnimationSystem::OnSkinRemoved>(*this));
	}

	AnimationSystem::~AnimationSystem()
	{
		OnRuntimeStop();
		m_Connections.clear();
		m_Scene.UnregisterService<IAnimationEventSource>(*this);
		m_Scene.UnregisterService<IAnimatorControl>(*this);
		m_Scene.UnregisterService<ISkinningPoses>(*this);
	}

	void AnimationSystem::OnRuntimeStart()
	{
		ST_PROFILE_FUNCTION();
		m_Running = true;
		entt::registry& registry = m_Scene.GetRegistry();
		for (const auto [handle, skin] : registry.view<SkinComponent>().each())
			CountSkinUser(handle, skin.Animator);
		for (const auto [handle, component] : registry.view<AnimatorComponent>().each())
			AddRecord(handle);
		// By entity (the order a scene that was just loaded created them in), whatever order the registry keeps them in;
		// animators added later follow in the order they were added. Results and events go out animator by animator in
		// this order.
		std::sort(m_Records.begin(), m_Records.end(), [](const AnimatorRecord& a, const AnimatorRecord& b)
		{
			return entt::to_entity(a.Handle) < entt::to_entity(b.Handle);
		});
		for (uint32_t index = 0; index < m_Records.size(); index++)
			m_RecordIndices[m_Records[index].Handle] = index;
		// Started before any script's OnCreate, which may play other states.
		for (AnimatorRecord& record : m_Records)
			SyncRecord(record, registry.get<AnimatorComponent>(record.Handle), m_Scene.IsActiveInHierarchy(Entity(record.Handle, &m_Scene)));
	}

	void AnimationSystem::OnRuntimeStop()
	{
		if (!m_Running && m_Records.empty())
			return;
		m_Running = false;
		m_Records.clear();
		m_RecordIndices.clear();
		m_RemovedRecords = 0;
		m_Sets.clear();
		m_FreeSets.clear();
		m_SetIndices.clear();
		m_Attachments.clear();
		m_LateAttachments.clear();
		m_SkinAnimators.clear();
		m_SkinUsers.clear();
		m_PendingSkins.clear();
		m_PendingEvents.clear();
		m_PostPhysicsPending = 0;
		m_PosesVersion++;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Records
	////////////////////////////////////////////////////////////////////////////////

	void AnimationSystem::OnAnimatorAdded(entt::registry&, entt::entity handle)
	{
		if (m_Running)
			AddRecord(handle);
	}

	void AnimationSystem::OnAnimatorRemoved(entt::registry&, entt::entity handle)
	{
		auto it = m_RecordIndices.find(handle);
		if (it == m_RecordIndices.end())
			return;
		// Nothing finds the record any more; it leaves the list at the next compaction (CompactRecords), which keeps the
		// others in their order. An update works on the records by index meanwhile, skipping removed ones.
		AnimatorRecord& record = m_Records[it->second];
		m_RecordIndices.erase(it);
		record.Removed = true;
		if (record.PoseVersion != 0)
		{
			record.PoseVersion = 0;
			m_PosesVersion++;
		}
		m_RemovedRecords++;
	}

	void AnimationSystem::OnAttachmentRemoved(entt::registry&, entt::entity handle)
	{
		m_Attachments.erase(handle);
	}

	void AnimationSystem::OnSkinChanged(entt::registry&, entt::entity handle)
	{
		// Read at the next update, so a value written right after AddComponent (without a signal) is seen.
		if (m_Running)
			m_PendingSkins.push_back(handle);
	}

	void AnimationSystem::OnSkinRemoved(entt::registry&, entt::entity handle)
	{
		if (m_Running)
			CountSkinUser(handle, UUID::Null());
	}

	void AnimationSystem::ReadPendingSkins()
	{
		const entt::registry& registry = m_Scene.GetRegistry();
		for (const entt::entity handle : m_PendingSkins)
		{
			const SkinComponent* skin = registry.valid(handle) ? registry.try_get<SkinComponent>(handle) : nullptr;
			CountSkinUser(handle, skin ? skin->Animator : UUID::Null());
		}
		m_PendingSkins.clear();
	}

	void AnimationSystem::CountSkinUser(entt::entity skin, UUID animator)
	{
		// The animator it counted for loses it, the one it names now (if any) gains it.
		if (auto it = m_SkinAnimators.find(skin); it != m_SkinAnimators.end())
		{
			if (it->second == animator)
				return;
			auto users = m_SkinUsers.find(it->second);
			if (users != m_SkinUsers.end() && --users->second == 0)
				m_SkinUsers.erase(users);
			m_SkinAnimators.erase(it);
		}
		if (!animator.IsValid())
			return;
		m_SkinAnimators[skin] = animator;
		m_SkinUsers[animator]++;
	}

	bool AnimationSystem::HasSkinUsers(UUID animator) const
	{
		return m_SkinUsers.contains(animator);
	}

	void AnimationSystem::AddRecord(entt::entity handle)
	{
		if (m_RecordIndices.contains(handle))
			return;
		const AnimatorComponent& component = m_Scene.GetRegistry().get<AnimatorComponent>(handle);
		m_RecordIndices[handle] = static_cast<uint32_t>(m_Records.size());
		AnimatorRecord& record = m_Records.emplace_back();
		record.Handle = handle;
		const IDComponent* id = m_Scene.GetRegistry().try_get<IDComponent>(handle);
		record.ID = id ? id->ID : UUID::Null();
		// Commands work right away (a script that adds the component and plays a state); the first update starts it.
		record.Set = AcquireSet(component.Skeleton, component.Controller, component.Clip);
	}

	void AnimationSystem::CompactRecords()
	{
		if (m_RemovedRecords == 0)
			return;
		// One pass that closes the gaps: the remaining records keep their order (the order updates process them in), and
		// removing many animators costs one pass, not one per animator.
		size_t kept = 0;
		for (size_t index = 0; index < m_Records.size(); index++)
		{
			AnimatorRecord& record = m_Records[index];
			if (record.Removed)
			{
				if (record.Set != c_NoSet)
					ReleaseSet(record.Set);
				continue;
			}
			if (kept != index)
			{
				m_Records[kept] = std::move(record);
				m_RecordIndices[m_Records[kept].Handle] = static_cast<uint32_t>(kept);
			}
			kept++;
		}
		m_Records.erase(m_Records.begin() + static_cast<std::ptrdiff_t>(kept), m_Records.end());
		m_RemovedRecords = 0;
	}

	AnimationSystem::AnimatorRecord* AnimationSystem::FindRecord(entt::entity handle)
	{
		auto it = m_RecordIndices.find(handle);
		return it != m_RecordIndices.end() ? &m_Records[it->second] : nullptr;
	}

	const AnimationSystem::AnimatorRecord* AnimationSystem::FindRecord(entt::entity handle) const
	{
		auto it = m_RecordIndices.find(handle);
		return it != m_RecordIndices.end() ? &m_Records[it->second] : nullptr;
	}

	bool AnimationSystem::SyncRecord(AnimatorRecord& record, const AnimatorComponent& component, bool active)
	{
		// What the reach was worked out from may change here: another asset set, or a played clip bound again after this.
		record.ReachKnown = false;
		auto clearPose = [this](AnimatorRecord& target)
		{
			if (target.PoseVersion != 0)
			{
				target.PoseVersion = 0;
				m_PosesVersion++;
			}
		};
		if (!active)
		{
			if (record.Active)
			{
				// Deactivated: it starts over when it is active again (a graph with its parameters at their defaults).
				record.Active = false;
				record.Instance.Reset();
				ClearPlayedClip(record);
				record.Graph.reset();
				ClearPendingGraph(record);
				clearPose(record);
			}
			return false;
		}

		// The assets follow the component; new ones start the animator over.
		const bool hasSet = record.Set != c_NoSet;
		if (!hasSet || m_Sets[record.Set].SkeletonHandle != component.Skeleton || m_Sets[record.Set].ControllerHandle != component.Controller
			|| m_Sets[record.Set].ClipHandle != component.Clip)
		{
			const bool wasPlaying = record.Instance.IsPlaying();
			const uint32_t set = AcquireSet(component.Skeleton, component.Controller, component.Clip);
			if (hasSet)
				ReleaseSet(record.Set);
			record.Set = set;
			if (hasSet && record.Active)
			{
				record.Instance.Reset();
				ClearPlayedClip(record);
				record.Graph.reset();
				ClearPendingGraph(record);
				clearPose(record);
				if (wasPlaying || component.PlayOnStart)
					record.Instance.Start();
			}
		}
		if (!record.Active)
		{
			record.Active = true;
			// A script may have played a state already (after adding the component, or in its OnCreate).
			if (component.PlayOnStart && !record.Instance.IsPlaying())
				record.Instance.Start();
		}
		return true;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Asset sets
	////////////////////////////////////////////////////////////////////////////////

	uint32_t AnimationSystem::AcquireSet(AssetHandle skeleton, AssetHandle controller, AssetHandle clip)
	{
		const std::array<uint64_t, 3> key = { static_cast<uint64_t>(skeleton), static_cast<uint64_t>(controller), static_cast<uint64_t>(clip) };
		auto it = m_SetIndices.find(key);
		if (it != m_SetIndices.end())
		{
			m_Sets[it->second].Users++;
			return it->second;
		}
		uint32_t index;
		if (!m_FreeSets.empty())
		{
			index = m_FreeSets.back();
			m_FreeSets.pop_back();
		}
		else
		{
			index = static_cast<uint32_t>(m_Sets.size());
			m_Sets.emplace_back();
		}
		AssetSet& set = m_Sets[index];
		set = AssetSet();
		set.SkeletonHandle = skeleton;
		set.ControllerHandle = controller;
		set.ClipHandle = clip;
		set.Users = 1;
		m_SetIndices[key] = index;
		return index;
	}

	void AnimationSystem::ReleaseSet(uint32_t index)
	{
		AssetSet& set = m_Sets[index];
		ST_CORE_ASSERT(set.Users > 0, "AnimationSystem: asset set {} released more often than acquired", index);
		if (--set.Users > 0)
			return;
		m_SetIndices.erase({ static_cast<uint64_t>(set.SkeletonHandle), static_cast<uint64_t>(set.ControllerHandle), static_cast<uint64_t>(set.ClipHandle) });
		set = AssetSet(); // Drops the assets
		m_FreeSets.push_back(index);
	}

	void AnimationSystem::ResolveSet(AssetSet& set)
	{
		if (set.ResolvedUpdate == m_UpdateIndex)
			return;
		set.ResolvedUpdate = m_UpdateIndex;
		std::vector<std::string> failures;

		// A load in progress keeps the object held (an evicted or reloading asset comes back as a new object).
		bool loading = false;
		bool skeletonChanged = false;
		if (Ref<Skeleton> skeleton = RequestAsset<Skeleton>(set.SkeletonHandle, loading))
		{
			if (skeleton != set.SkeletonAsset)
			{
				set.SkeletonAsset = std::move(skeleton);
				set.SkeletonId = m_NextObjectId++;
				set.RootMotion = CreateRef<const RootMotionSetup>(RootMotionSetup::Create(*set.SkeletonAsset));
				skeletonChanged = true;
			}
		}
		else if (!loading && set.SkeletonAsset)
		{
			set.SkeletonAsset.reset();
			set.SkeletonId = 0;
			set.RootMotion.reset();
			skeletonChanged = true;
		}
		if (!set.SkeletonAsset && !loading && set.SkeletonHandle.IsValid())
			failures.push_back(fmt::format("the skeleton {} did not load ({})", DescribeAsset(set.SkeletonHandle), DescribeFailure(set.SkeletonHandle, AssetType::Skeleton)));

		bool controllerChanged = false;
		Ref<AnimationController> requestedController = RequestAsset<AnimationController>(set.ControllerHandle, loading);
		// A graph controller (version 2) that does not compile (being edited) is reported with its problem, and the animator
		// plays its clip, as with a controller that failed to load.
		const bool controllerIsGraph = requestedController && requestedController->IsGraph();
		std::string graphProblem;
		if (controllerIsGraph && !requestedController->GetGraph())
		{
			graphProblem = requestedController->GetGraphProblem();
			requestedController.reset();
		}
		if (Ref<AnimationController> controller = std::move(requestedController))
		{
			if (controller != set.Controller)
			{
				set.Controller = std::move(controller);
				set.ControllerId = m_NextObjectId++;
				controllerChanged = true;
			}
			set.ControllerFailed = false;
		}
		else
		{
			set.ControllerFailed = set.ControllerHandle.IsValid() && (!loading || controllerIsGraph);
			if (set.ControllerFailed && set.Controller)
			{
				set.Controller.reset();
				set.ControllerId = 0;
				controllerChanged = true;
			}
			if (set.ControllerFailed && controllerIsGraph)
				failures.push_back(fmt::format("the animation graph {} does not compile ({}); the animator plays its clip", DescribeAsset(set.ControllerHandle), graphProblem));
			else if (set.ControllerFailed)
				failures.push_back(fmt::format("the animation controller {} did not load ({}); the animator plays its clip", DescribeAsset(set.ControllerHandle),
					DescribeFailure(set.ControllerHandle, AssetType::AnimationController)));
		}

		// One clip per controller state, or the component's clip; none for a graph (its resources are its clips).
		const bool isGraph = set.Controller && set.Controller->IsGraph();
		if (controllerChanged || (set.ClipHandles.empty() && !isGraph))
		{
			std::vector<AssetHandle> handles;
			if (set.Controller && !isGraph)
			{
				for (const AnimationState& state : set.Controller->GetStates())
					handles.push_back(state.Clip);
			}
			else if (!isGraph)
			{
				handles.push_back(set.ClipHandle);
			}
			if (handles != set.ClipHandles)
			{
				set.ClipHandles = std::move(handles);
				set.Clips.assign(set.ClipHandles.size(), nullptr);
				set.Bindings.assign(set.ClipHandles.size(), AnimationClipBinding());
				set.Reaches.assign(set.ClipHandles.size(), AnimationReach());
			}
		}
		// The clips and reaches StateClips names below follow the skeleton, the controller and the clips: animators work out
		// their reach again only when one of them changed (StepRecord).
		bool reachesChanged = skeletonChanged || controllerChanged;
		set.ClipsLoading = false;
		set.StateClips.assign(set.ClipHandles.size(), AnimatorClip());
		for (size_t index = 0; index < set.ClipHandles.size(); index++)
		{
			const AssetHandle handle = set.ClipHandles[index];
			Ref<AnimationClip> clip = RequestAsset<AnimationClip>(handle, loading);
			bool rebind = skeletonChanged;
			if (clip && clip != set.Clips[index])
			{
				set.Clips[index] = std::move(clip);
				rebind = true;
			}
			else if (!clip && !loading && set.Clips[index])
			{
				set.Clips[index].reset();
				reachesChanged = true;
			}
			if (!set.Clips[index])
			{
				// Waits for a clip on its way; one that will not come plays the rest pose.
				if (loading)
					set.ClipsLoading = true;
				else if (handle.IsValid())
					failures.push_back(fmt::format("the clip {} did not load ({})", DescribeAsset(handle), DescribeFailure(handle, AssetType::AnimationClip)));
				continue;
			}
			if (!set.SkeletonAsset)
				continue;
			if (rebind)
			{
				set.Bindings[index] = set.Clips[index]->Bind(*set.SkeletonAsset);
				set.Reaches[index] = AnimationReach::Compute(*set.Clips[index], set.Bindings[index], *set.SkeletonAsset, *set.RootMotion);
				reachesChanged = true;
			}
			set.StateClips[index] = AnimatorClip { set.Clips[index].get(), &set.Bindings[index], &set.Reaches[index] };
		}
		if (ResolveGraph(set, skeletonChanged || controllerChanged, failures))
			reachesChanged = true;
		if (reachesChanged)
			set.ReachVersion++;

		if (!failures.empty() && !set.Reported)
		{
			set.Reported = true;
			for (const std::string& failure : failures)
				ST_CORE_WARN("Animator: {}", failure);
		}
	}

	bool AnimationSystem::ResolveGraph(AssetSet& set, bool rebuild, std::vector<std::string>& failures)
	{
		const Ref<const AnimationGraphDefinition> graph = set.Controller && set.Controller->IsGraph() ? set.Controller->GetGraph() : nullptr;
		if (graph != set.Graph)
		{
			set.Graph = graph;
			set.GraphResources.assign(graph ? graph->GetResources().size() : 0, nullptr);
			rebuild = true;
		}
		set.GraphResourcesLoading = false;
		if (!set.Graph)
		{
			if (!rebuild)
				return false;
			set.GraphBinding.reset();
			set.GraphReach = AnimatorReach();
			set.GraphRootMotionReach = AnimatorReach();
			set.GraphVersion = m_NextObjectId++;
			return true;
		}

		// The resources by handle, of any type the graph's registry accepts for the property naming them (a clip setup where
		// a clip is asked for, bound to its clip once that is in too: AnimationGraphResources). A load in progress keeps the
		// object held, as clips do; instances are made only once every resource is in or will not come (a node then gets
		// null for it).
		const AnimationNodeRegistry* registry = set.Controller->GetRegistry();
		if (!registry)
			registry = &AnimationNodeRegistry::GetProcessRegistry();
		const Ref<AssetManagerBase>& manager = AssetManager::GetActive();
		const std::span<const AnimationGraphResource> resources = set.Graph->GetResources();
		for (size_t index = 0; index < resources.size(); index++)
		{
			const AnimationGraphResource& resource = resources[index];
			AnimationGraphResolvedResource resolved = AnimationGraphResources::Resolve(manager.get(), *registry, resource);
			if (resolved.State == AnimationGraphResourceState::Loading)
			{
				set.GraphResourcesLoading = true;
				continue;
			}
			if (resolved.State == AnimationGraphResourceState::Failed)
			{
				if (set.GraphResources[index])
				{
					set.GraphResources[index].reset();
					rebuild = true;
				}
				// The setup's clip, or the resource itself.
				const std::string what = resolved.FailedHandle == resource.Handle
					? DescribeAsset(resource.Handle)
					: fmt::format("the clip setup {}, whose clip {}", DescribeAsset(resource.Handle), DescribeAsset(resolved.FailedHandle));
				if (resolved.ActualType != AssetType::None)
				{
					failures.push_back(fmt::format("the animation graph {} names {}, which is a {}, not a {}", DescribeAsset(set.ControllerHandle), what,
						AssetTypeToString(resolved.ActualType), AssetTypeToString(resolved.ExpectedType)));
				}
				else
				{
					failures.push_back(fmt::format("the animation graph {} names {}, which did not load ({})", DescribeAsset(set.ControllerHandle), what,
						DescribeFailure(resolved.FailedHandle, resolved.ExpectedType)));
				}
				continue;
			}
			Ref<Asset> asset = std::move(resolved.LoadedAsset);
			if (asset != set.GraphResources[index])
			{
				set.GraphResources[index] = std::move(asset);
				rebuild = true;
			}
		}
		if (!rebuild)
			return false;

		// The binding and the reaches follow the skeleton, the graph and its resources.
		set.GraphVersion = m_NextObjectId++;
		set.GraphReach = AnimatorReach();
		set.GraphRootMotionReach = AnimatorReach();
		set.GraphBinding.reset();
		if (!set.SkeletonAsset)
			return true;
		set.GraphBinding = AnimationGraphBinding::Create(*set.Graph, set.SkeletonAsset);
		for (const std::string& problem : set.GraphBinding->GetProblems())
			failures.push_back(fmt::format("the animation graph {} on the skeleton {}: {}", DescribeAsset(set.ControllerHandle), DescribeAsset(set.SkeletonHandle), problem));
		// Not all the clips are in yet: no bound until they are (an instance of the graph before may play on meanwhile, and
		// a bound of the clips that are in could cull it while part of it shows). The last one to come rebuilds this.
		if (set.GraphResourcesLoading)
			return true;
		// Where the graph's clips take the joints, whatever plays, grown by how far its nodes may move joints beyond their clips
		// (IK by its chains, foot IK also by its pelvis drop). A graph with a node whose reach has no bound (additive and
		// model-space layers), or with a clip that has no reach, has none (no culling bound, as version 1 has for a clip
		// without one): an animator the bound would cull while part of it shows would stay frozen.
		float extension = 0.0f;
		for (const AnimationNodeDefinition& node : set.Graph->GetNodes())
		{
			if (!node.Descriptor || !node.Descriptor->ExtendReach)
				continue;
			const std::optional<float> distance = node.Descriptor->ExtendReach(node, *set.SkeletonAsset);
			if (!distance || !std::isfinite(*distance))
				return true;
			extension = std::max(extension, *distance);
		}
		for (const Ref<Asset>& asset : set.GraphResources)
		{
			const AnimationClipSource* source = dynamic_cast<const AnimationClipSource*>(asset.get());
			const AnimationClip* clip = source ? source->GetAnimationClip() : nullptr;
			if (!clip)
				continue;
			const AnimationClipBinding binding = clip->Bind(*set.SkeletonAsset);
			const AnimationReach reach = AnimationReach::Compute(*clip, binding, *set.SkeletonAsset, *set.RootMotion);
			if (!reach.Bounds.IsValid())
			{
				set.GraphReach = AnimatorReach();
				set.GraphRootMotionReach = AnimatorReach();
				return true;
			}
			set.GraphReach.Bounds.Expand(reach.Bounds);
			set.GraphRootMotionReach.Bounds.Expand(reach.RootMotionBounds);
			set.GraphReach.Scale = std::max(set.GraphReach.Scale, reach.MaxScale);
			set.GraphRootMotionReach.Scale = set.GraphReach.Scale;
		}
		if (extension > 0.0f && set.GraphReach.Bounds.IsValid())
		{
			// Chains are measured in the rest pose: joints the clips scale up stretch them as much.
			const glm::vec3 grow(extension * std::max(set.GraphReach.Scale, 1.0f));
			set.GraphReach.Bounds = AABB(set.GraphReach.Bounds.Min - grow, set.GraphReach.Bounds.Max + grow);
			if (set.GraphRootMotionReach.Bounds.IsValid())
				set.GraphRootMotionReach.Bounds = AABB(set.GraphRootMotionReach.Bounds.Min - grow, set.GraphRootMotionReach.Bounds.Max + grow);
		}
		return true;
	}

	void AnimationSystem::PrepareGraph(AnimatorRecord& record, const AssetSet& set)
	{
		if (!set.Graph)
		{
			// The controller is not (or no longer) a graph: values given while it loaded were the state machine's.
			record.Graph.reset();
			ClearPendingGraph(record);
			if (record.Extras && record.Extras->Debug)
			{
				// Nothing of a graph to show any more: the snapshot goes, and a recording ends with what it has (whoever holds it
				// reads it as stopped).
				GraphDebugState& debug = *record.Extras->Debug;
				debug.HasSnapshot = false;
				debug.PostPhysicsPending = false;
				if (debug.Recording)
				{
					debug.Recording->SetActive(false);
					debug.Recording.reset();
				}
				UpdateDebugState(record);
			}
			return;
		}
		if (record.Graph && record.Graph->Instance && record.Graph->Version == set.GraphVersion)
			return;

		// A graph made again (a hot reload, other resources) takes over from the instance that played meanwhile (it went on
		// while the new graph's assets loaded): it keeps the values of the parameters the new one has with the same name and
		// type; values given before the instance existed come after them.
		Scope<GraphPlayback> previous;
		if (record.Graph && record.Graph->Instance)
			previous = std::move(record.Graph);
		record.Graph.reset();
		std::vector<GraphParameterSetting> settings;
		if (previous)
		{
			const AnimationGraphInstance& old = *previous->Instance;
			const std::span<const AnimationParameterDefinition> parameters = old.GetDefinition().GetParameters();
			for (size_t index = 0; index < parameters.size(); index++)
			{
				const bool fromGame = previous->FromGame[index] != 0;
				settings.push_back(GraphParameterSetting { parameters[index].Name, parameters[index].Type, old.GetParameters()[index], fromGame,
					!fromGame && parameters[index].Fill != GraphParameterFill::None });
			}
		}
		if (record.Extras)
		{
			for (GraphParameterSetting& pending : record.Extras->PendingGraphParameters)
				settings.push_back(std::move(pending));
			record.Extras->PendingGraphParameters.clear();
		}
		// So does where its state machines are and how far through their states (AnimationGraphStates::Resume): a reload or a
		// re-imported clip neither sends the character back to its entry states nor starts its clips over. A graph without
		// state machines goes on from where its root was.
		std::vector<AnimationGraphStates::HeldState> heldStates;
		SyncTrackTime rootTime;
		if (previous)
		{
			heldStates = AnimationGraphStates::GetHeldStates(*previous->Instance);
			rootTime = previous->Instance->GetRootTime();
		}

		// A state played while the controller loaded (the version 1 instance kept it, not knowing the controller is a graph)
		// is the graph's to play, unless one was forced on the graph since.
		if (!(record.Extras && record.Extras->PendingGraphState) && record.Instance.GetPendingState())
		{
			RecordExtras& extras = GetExtras(record);
			extras.PendingGraphState = *record.Instance.GetPendingState();
			extras.PendingGraphFade = record.Instance.GetPendingFade();
		}
		record.Instance.Reset();
		Scope<GraphPlayback> graph = CreateScope<GraphPlayback>();
		graph->Instance = CreateScope<AnimationGraphInstance>(set.Graph, set.SkeletonAsset, set.GraphResources, set.GraphBinding);
		graph->Version = set.GraphVersion;
		graph->MotionSetup = set.RootMotion;
		graph->Local = set.SkeletonAsset->GetRestPose();
		graph->NewEvents.reserve(c_GraphEventCapacity);
		graph->WorldTransform = ToAnimationTransform(m_Scene.GetWorldTransform(Entity(record.Handle, &m_Scene)));
		AnimationGraphInstance& instance = *graph->Instance;
		if (!instance.IsValid())
			ST_CORE_WARN("Animator: the animation graph {} could not be made for its skeleton; the animator shows the rest pose", DescribeAsset(set.ControllerHandle));
		const std::span<const AnimationParameterDefinition> parameters = set.Graph->GetParameters();
		graph->FromGame.assign(parameters.size(), 0);
		if (previous)
		{
			graph->Motion = previous->Motion;
			graph->Facing = previous->Facing;
		}
		for (const GraphParameterSetting& setting : settings)
		{
			const int32_t index = instance.FindParameter(setting.Name);
			if (index < 0 || parameters[static_cast<size_t>(index)].Type != setting.Type)
				continue;
			// The value a parameter had by itself is the new one's only if that fills itself too.
			if (setting.Filled && parameters[static_cast<size_t>(index)].Fill == GraphParameterFill::None)
				continue;
			graph->FromGame[static_cast<size_t>(index)] = setting.FromGame ? 1 : 0;
			switch (setting.Type)
			{
				case GraphParameterType::Float: instance.SetFloat(static_cast<uint32_t>(index), setting.Value.Float); break;
				case GraphParameterType::Bool:
				case GraphParameterType::Trigger: instance.SetBool(static_cast<uint32_t>(index), setting.Value.Bool); break;
				case GraphParameterType::ID: instance.SetID(static_cast<uint32_t>(index), setting.Value.ID); break;
				case GraphParameterType::Vector: instance.SetVector(static_cast<uint32_t>(index), setting.Value.Vector); break;
				case GraphParameterType::Target: instance.SetTarget(static_cast<uint32_t>(index), setting.Value.Target); break;
			}
		}
		// The held states first (a machine the new graph lacks, or a state it renamed, starts as the graph says), then a state
		// forced while the instance was not made: the machines it names start in it, from its start.
		instance.SetStartTime(rootTime);
		for (const AnimationGraphStates::HeldState& held : heldStates)
			AnimationGraphStates::Resume(instance, held);
		if (record.Extras && record.Extras->PendingGraphState)
		{
			const std::string& state = *record.Extras->PendingGraphState;
			AnimationGraphStates::RequestProblem problem = AnimationGraphStates::RequestProblem::None;
			if (!AnimationGraphStates::Request(instance, state, record.Extras->PendingGraphFade, &problem))
				ST_CORE_WARN("Animator: the state '{}' played while the animation graph {} loaded does not play: {}", state, DescribeAsset(set.ControllerHandle),
					AnimationGraphStates::RequestProblemToString(problem));
			record.Extras->PendingGraphState.reset();
		}
		// The events the previous instance was receiving go on rather than start again (listeners heard them once). Their names
		// view its assets: it is kept until the tracker no longer holds them.
		if (previous)
		{
			graph->Tracker.TakeOver(previous->Tracker);
			graph->Replaced = std::move(previous->Instance);
			graph->ReplacedUpdates = 2;
		}
		record.Graph = std::move(graph);
		if (record.Extras && record.Extras->Debug)
		{
			// A debugger watching the animator follows the new graph: timed tasks, and a recording of it from here on.
			GraphDebugState& debug = *record.Extras->Debug;
			debug.HasSnapshot = false;
			debug.PostPhysicsPending = false;
			if (debug.Recording && debug.Recording->GetDefinition() != set.Graph)
				debug.Recording->Restart(set.Graph);
			UpdateDebugState(record);
		}
		DropEmptyExtras(record);
	}

	bool AnimationSystem::SetGraphParameter(AnimatorRecord& record, const AssetSet& set, std::string_view name, GraphParameterType type, const GraphParameterValue& value)
	{
		const int32_t index = set.Graph->FindParameter(name);
		if (index < 0 || set.Graph->GetParameters()[static_cast<size_t>(index)].Type != type || !IsFiniteGraphValue(type, value))
			return false;
		if (record.Graph && record.Graph->Instance)
		{
			// An instance of an older graph (a reload not taken yet) takes the value if it has the parameter; it carries over.
			AnimationGraphInstance& instance = *record.Graph->Instance;
			const int32_t current = instance.FindParameter(name);
			if (current >= 0 && instance.GetDefinition().GetParameters()[static_cast<size_t>(current)].Type == type)
			{
				const uint32_t parameter = static_cast<uint32_t>(current);
				record.Graph->FromGame[parameter] = 1;
				switch (type)
				{
					case GraphParameterType::Float: return instance.SetFloat(parameter, value.Float);
					case GraphParameterType::Bool:
					case GraphParameterType::Trigger: return instance.SetBool(parameter, value.Bool);
					case GraphParameterType::ID: return instance.SetID(parameter, value.ID);
					case GraphParameterType::Vector: return instance.SetVector(parameter, value.Vector);
					case GraphParameterType::Target: return instance.SetTarget(parameter, value.Target);
				}
				return false;
			}
		}
		KeepGraphParameter(record, name, type, value);
		return true;
	}

	void AnimationSystem::ResolvePlayedClip(AnimatorRecord& record, const AssetSet& set)
	{
		const AssetHandle handle = record.Instance.GetPlayedClip();
		record.PlayedClipLoading = false;
		if (handle != record.PlayedClipHandle)
		{
			ClearPlayedClip(record);
			record.PlayedClipHandle = handle;
		}
		if (!handle.IsValid())
			return;
		bool loading = false;
		Ref<AnimationClip> clip = RequestAsset<AnimationClip>(handle, loading);
		if (clip && (!record.Extras || clip != record.Extras->PlayedClip))
		{
			RecordExtras& extras = GetExtras(record);
			extras.PlayedClip = std::move(clip);
			extras.PlayedBindingSkeletonId = 0;
		}
		if (!record.Extras || !record.Extras->PlayedClip)
		{
			// One that will not come plays the rest pose (PlayClip checked the handle's type).
			record.PlayedClipLoading = loading;
			return;
		}
		RecordExtras& extras = *record.Extras;
		if (set.SkeletonAsset && extras.PlayedBindingSkeletonId != set.SkeletonId)
		{
			extras.PlayedBinding = extras.PlayedClip->Bind(*set.SkeletonAsset);
			extras.PlayedReach = AnimationReach::Compute(*extras.PlayedClip, extras.PlayedBinding, *set.SkeletonAsset, *set.RootMotion);
			extras.PlayedBindingSkeletonId = set.SkeletonId;
		}
	}

	AnimatorAssets AnimationSystem::MakeAssets(const AnimatorRecord& record) const
	{
		AnimatorAssets assets;
		if (record.Set == c_NoSet)
			return assets;
		const AssetSet& set = m_Sets[record.Set];
		assets.SkeletonAsset = set.SkeletonAsset.get();
		assets.RootMotion = set.SkeletonAsset ? set.RootMotion.get() : nullptr;
		// A graph is not a state machine of version 1: the instance of version 1 plays nothing for it.
		assets.Controller = set.Graph ? nullptr : set.Controller.get();
		assets.ControllerId = set.ControllerId;
		assets.ControllerLoading = !set.Controller && set.ControllerHandle.IsValid() && !set.ControllerFailed;
		assets.StateClips = set.StateClips;
		if (const RecordExtras* extras = record.Extras.get(); extras && extras->PlayedClip && set.SkeletonAsset && extras->PlayedBindingSkeletonId == set.SkeletonId)
			assets.PlayedClip = AnimatorClip { extras->PlayedClip.get(), &extras->PlayedBinding, &extras->PlayedReach };
		return assets;
	}

	AnimatorAssets AnimationSystem::CommandAssets(AnimatorRecord& record)
	{
		if (record.Set != c_NoSet)
			ResolveSet(m_Sets[record.Set]);
		return MakeAssets(record);
	}

	bool AnimationSystem::IsReady(const AnimatorRecord& record) const
	{
		if (record.Set == c_NoSet)
			return false;
		const AssetSet& set = m_Sets[record.Set];
		const bool controllerLoading = !set.Controller && set.ControllerHandle.IsValid() && !set.ControllerFailed;
		// A graph waits for its resources (instances are made with all of them) and its binding.
		if (set.Graph && (set.GraphResourcesLoading || !set.GraphBinding))
			return false;
		return set.SkeletonAsset && !controllerLoading && !set.ClipsLoading && !record.PlayedClipLoading;
	}

	bool AnimationSystem::KeepsPlayingGraph(const AnimatorRecord& record) const
	{
		if (record.Set == c_NoSet || !record.Graph || !record.Graph->Instance)
			return false;
		const AssetSet& set = m_Sets[record.Set];
		// The instance holds its graph, skeleton, resources, binding and root motion setup: it needs nothing the set loads.
		// It goes on only while the set is a graph whose next instance waits for its resources (a controller that loads,
		// fails or is no graph, or a skeleton that does not come, starts the animator over as before).
		const bool controllerLoading = !set.Controller && set.ControllerHandle.IsValid() && !set.ControllerFailed;
		return set.Graph && (set.GraphResourcesLoading || !set.GraphBinding) && set.SkeletonAsset && !controllerLoading;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Update
	////////////////////////////////////////////////////////////////////////////////

	void AnimationSystem::OnUpdate(Timestep timestep)
	{
		ST_PROFILE_FUNCTION();
		m_UpdateIndex++;
		const float deltaTime = timestep;
		AnimationSystemStats& stats = m_Stats;
		stats.ActiveAnimators = 0;
		stats.Advanced = 0;
		stats.Evaluated = 0;
		stats.Culled = 0;
		stats.ReachUpdates = 0;
		stats.Waiting = 0;
		stats.Attachments = 0;
		stats.Graphs = 0;
		stats.PostPhysics = 0;
		stats.Probes = 0;
		m_PostPhysicsPending = 0;
		// Animators removed since the previous update leave first; skins created or changed meanwhile are counted.
		CompactRecords();
		ReadPendingSkins();
		// Without animators there is nothing to resolve, step, place or dispatch (records go with their components, events
		// with the update that fired them), so scenes that do not animate pay next to nothing per frame.
		if (m_Records.empty())
			return;

		const entt::registry& registry = m_Scene.GetRegistry();
		// The shared assets first, once per set: requests and bindings (main thread). Sets without users are free slots.
		bool graphs = false;
		for (AssetSet& set : m_Sets)
		{
			if (set.Users == 0)
				continue;
			ResolveSet(set);
			graphs = graphs || set.Graph;
		}
		// Where graph animators are (main thread: the scene computes world transforms of entities that moved), which their
		// nodes and tasks read; jobs only read it. Only graphs of sets that still have one step (the others are synchronized
		// first, which makes the instance again or drops it), so scenes without graphs skip the walk over the records.
		if (graphs)
		{
			for (AnimatorRecord& record : m_Records)
			{
				if (record.Removed || !record.Graph)
					continue;
				bool nonUniform = false;
				record.Graph->WorldTransform = ToAnimationTransform(m_Scene.GetWorldTransform(Entity(record.Handle, &m_Scene)), &nonUniform);
				if (nonUniform && !record.Graph->ScaleReported)
				{
					// Graphs place joints at world-space targets through one scale; once per graph instance.
					record.Graph->ScaleReported = true;
					const NameComponent* name = m_Scene.GetRegistry().try_get<NameComponent>(record.Handle);
					ST_CORE_WARN("Animator '{}': its animation graph takes the entity's non-uniform scale as the uniform scale {}",
						name ? name->Name : std::string(), record.Graph->WorldTransform.Scale);
				}
				if (record.Active && record.Graph->Instance && record.Graph->Instance->GetDefinition().FillsParameters())
					FillGraphParameters(record, deltaTime);
			}
		}

		// On the job system, every animator at once: those whose activity, assets and played clip are as they were step right
		// there; the others (activated, deactivated, given other assets or a clip to play) are queued for the main thread. Each
		// job only reads the registry and the asset sets and writes its own records, so the results do not depend on the
		// threads.
		if (m_SyncQueue.size() < m_Records.size())
			m_SyncQueue.resize(m_Records.size());
		std::atomic<uint32_t> queued = 0;
		JobSystem::ParallelFor(static_cast<uint32_t>(m_Records.size()), c_EvaluationBatchSize, [this, &registry, &queued, deltaTime](uint32_t begin, uint32_t end)
		{
			ST_PROFILE_SCOPE("AnimationSystem::Evaluate");
			thread_local EvaluationScratch t_Scratch;
			for (uint32_t index = begin; index < end; index++)
			{
				AnimatorRecord& record = m_Records[index];
				record.Update = record.Removed ? RecordUpdate::None : ClassifyRecord(record, registry);
				if (record.Update == RecordUpdate::Sync)
					m_SyncQueue[queued.fetch_add(1, std::memory_order_relaxed)] = index;
				else if (record.Update == RecordUpdate::Step)
					StepRecord(record, deltaTime, t_Scratch);
			}
		});

		// The queued animators, in record order: synchronized with their components here, then stepped on the job system.
		const std::span<uint32_t> synced(m_SyncQueue.data(), queued.load());
		std::sort(synced.begin(), synced.end());
		m_Work.clear();
		for (const uint32_t index : synced)
		{
			AnimatorRecord& record = m_Records[index];
			const AnimatorComponent& component = registry.get<AnimatorComponent>(record.Handle);
			const WorldTransformComponent* world = registry.try_get<WorldTransformComponent>(record.Handle);
			if (!SyncRecord(record, component, world && world->ActiveInHierarchy))
			{
				record.Update = RecordUpdate::None;
				continue;
			}
			ResolveSet(m_Sets[record.Set]);
			ResolvePlayedClip(record, m_Sets[record.Set]);
			if (!IsReady(record))
			{
				record.Update = RecordUpdate::Waiting;
				continue;
			}
			PrepareGraph(record, m_Sets[record.Set]);
			PrepareStep(record, component);
			record.Update = RecordUpdate::Step;
			m_Work.push_back(index);
		}
		JobSystem::ParallelFor(static_cast<uint32_t>(m_Work.size()), c_EvaluationBatchSize, [this, deltaTime](uint32_t begin, uint32_t end)
		{
			ST_PROFILE_SCOPE("AnimationSystem::Evaluate");
			thread_local EvaluationScratch t_Scratch;
			for (uint32_t item = begin; item < end; item++)
				StepRecord(m_Records[m_Work[item]], deltaTime, t_Scratch);
		});

		// The results, animator by animator in record order.
		bool posesChanged = false;
		for (uint32_t index = 0; index < m_Records.size(); index++)
		{
			AnimatorRecord& record = m_Records[index];
			if (record.Removed || record.Update == RecordUpdate::None)
				continue;
			stats.ActiveAnimators++;
			if (record.Update != RecordUpdate::Step)
			{
				stats.Waiting++;
				continue;
			}
			stats.Advanced++;
			stats.ReachUpdates += record.ReachComputed ? 1u : 0u;
			GraphPlayback* graph = record.Graph.get();
			if (graph)
			{
				stats.Graphs++;
				// Its pose comes after physics (OnLateUpdate); the one before shows until then.
				if (graph->PostPhysicsPending)
					m_PostPhysicsPending++;
				// Here, on the main thread: the instance a reload replaced may hold the last references to old assets.
				if (graph->Replaced && --graph->ReplacedUpdates == 0)
					graph->Replaced.reset();
			}
			if (record.Evaluated)
			{
				record.PoseVersion = m_NextPoseVersion++;
				record.PoseStale = false;
				posesChanged = true;
				stats.Evaluated++;
			}
			else
			{
				if (!record.Evaluate)
				{
					stats.Culled++;
					record.PoseStale = true;
				}
				// The pose stays, where its clips take it changed (a transition while unseen).
				if (record.ReachChanged && record.PoseVersion != 0)
				{
					record.PoseVersion = m_NextPoseVersion++;
					posesChanged = true;
				}
			}
			if (graph && !graph->NewEvents.empty())
			{
				// Names are copied (they view the instance's assets): listeners may change or remove the animator. A graph's
				// events name no state, nor a time in a clip. Events without a name (a clip setup's transition windows that
				// carry no ID) are for the graph's transitions only: a listener could not tell them apart.
				const UUID id = registry.get<IDComponent>(record.Handle).ID;
				for (const SampledEvent& event : graph->NewEvents)
				{
					if (!event.Name.empty())
						m_PendingEvents.push_back(PendingEvent { record.Handle, id, std::string(event.Name), std::string(), 0.0f });
				}
			}
			if (!record.Events.empty())
			{
				// Names are copied: listeners may change or remove the animator.
				const AnimationController* controller = m_Sets[record.Set].Controller.get();
				const UUID id = registry.get<IDComponent>(record.Handle).ID;
				for (const AnimatorFiredEvent& fired : record.Events)
				{
					if (!controller || fired.State >= controller->GetStates().size() || fired.Event >= controller->GetStates()[fired.State].Events.size())
						continue;
					const AnimationState& state = controller->GetStates()[fired.State];
					m_PendingEvents.push_back(PendingEvent { record.Handle, id, state.Events[fired.Event].Name, state.Name, fired.Time });
				}
			}
			// Last: the transform's signal reaches listeners, which must not find the record half processed.
			if (record.Settings.ApplyRootMotion)
				ApplyRootMotion(Entity(record.Handle, &m_Scene), graph ? graph->RootMotion : record.Instance.GetRootMotion());
		}
		if (posesChanged)
			m_PosesVersion++;

		PlaceAttachments();
		// Animators that listeners of the transforms written above removed.
		CompactRecords();
		DispatchEvents();
	}

	void AnimationSystem::OnLateUpdate(Timestep)
	{
		if (m_PostPhysicsPending == 0)
			return;
		ST_PROFILE_FUNCTION();
		m_PostPhysicsPending = 0;
		// The graphs whose tasks wait for physics, in record order (indices: nothing compacts the records until the next
		// update; animators removed meanwhile are flagged).
		m_Work.clear();
		for (uint32_t index = 0; index < m_Records.size(); index++)
		{
			const AnimatorRecord& record = m_Records[index];
			if (!record.Removed && record.Graph && record.Graph->PostPhysicsPending)
				m_Work.push_back(index);
		}
		if (m_Work.empty())
			return;

		// On the main thread, before the jobs: where the frame draws each animator after the physics steps (interpolated when
		// the scene interpolates: the skinned mesh is drawn there, so joints placed at probe hits land on them on screen), and
		// its probes, carried there and cast in one batch.
		IPhysicsQueries* physics = m_Scene.GetService<IPhysicsQueries>();
		for (size_t item = 0; item < m_Work.size(); item++)
		{
			AnimatorRecord& record = m_Records[m_Work[item]];
			record.Graph->PostPhysicsTransform = ToAnimationTransform(m_Scene.GetDrawnTransform(Entity(record.Handle, &m_Scene)));
			m_Stats.Probes += CastProbes(record, physics);
		}

		JobSystem::ParallelFor(static_cast<uint32_t>(m_Work.size()), c_EvaluationBatchSize, [this](uint32_t begin, uint32_t end)
		{
			ST_PROFILE_SCOPE("AnimationSystem::PostPhysics");
			for (uint32_t item = begin; item < end; item++)
			{
				AnimatorRecord& record = m_Records[m_Work[item]];
				GraphPlayback& graph = *record.Graph;
				AnimationGraphInstance& instance = *graph.Instance;
				// Complete, or failed (the rest pose is written): either way the pose is the update's.
				instance.ExecutePostPhysicsTasks(graph.PostPhysicsTransform, graph.Local);
				graph.PostPhysicsPending = false;
				graph.PostPhysicsUpdate = m_UpdateIndex;
				const Skeleton& skeleton = instance.GetSkeleton();
				record.Pose.resize(skeleton.GetJointCount());
				skeleton.ComputeModelTransforms(graph.Local, record.Pose);
				if (record.Extras && record.Extras->Debug && record.Extras->Debug->PostPhysicsPending)
				{
					// The update is complete now: its snapshot takes the tasks the stage ran and goes to the recording.
					record.Extras->Debug->Snapshot.CaptureTasks(instance);
					FinishDebugSnapshot(record);
				}
			}
		});

		// Published after the stage, then the attachments follow the poses (before anything is drawn).
		for (const uint32_t index : m_Work)
		{
			AnimatorRecord& record = m_Records[index];
			record.PoseVersion = m_NextPoseVersion++;
			record.PoseStale = false;
			m_Stats.Evaluated++;
			m_Stats.PostPhysics++;
		}
		m_PosesVersion++;
		PlaceAttachments(AttachmentPass::PostPhysics);
	}

	uint32_t AnimationSystem::CastProbes(AnimatorRecord& record, IPhysicsQueries* physics)
	{
		GraphPlayback& graph = *record.Graph;
		AnimationGraphInstance& instance = *graph.Instance;
		const std::span<const GraphProbeRequest> requests = instance.GetProbeRequests();
		const std::span<GraphProbeResult> results = instance.GetProbeResults();
		if (requests.empty())
			return 0;
		// The animator's own body is not the ground it stands on, nor is the character it rides (a mesh under the entity of a
		// character controller, whose capsule a foot's ray may cross): the nearest of the entity and those above it that has a
		// character controller, else the entity (the physics owner of its colliders).
		const Entity animator(record.Handle, &m_Scene);
		const Entity character = FindCharacter(animator);
		const Entity ignored = character ? character : animator;
		// Whether one of those a probe comes after found what makes it needless: the one before it, or the one before that, for which
		// neither was cast.
		const float grown = graph.PostPhysicsTransform.Scale / graph.WorldTransform.Scale;
		const auto isAnswered = [&](size_t probe)
		{
			for (GraphProbeIndex after = requests[probe].After; after != c_NoGraphProbe && static_cast<size_t>(after) < probe;)
			{
				const GraphProbeResult& result = results[static_cast<size_t>(after)];
				if (result.Hit && result.Distance <= requests[probe].AfterDistance * grown)
					return true;
				probe = static_cast<size_t>(after);
				after = requests[probe].After;
			}
			return false;
		};
		uint32_t cast = 0;
		for (size_t probe = 0; probe < requests.size() && probe < results.size(); probe++)
		{
			// A miss unless the ray is cast and hits; rays a node asked for with values that are no ray are not cast.
			results[probe] = GraphProbeResult();
			if (isAnswered(probe))
				continue;
			const GraphProbeRequest request = MoveProbe(requests[probe], graph.WorldTransform, graph.PostPhysicsTransform);
			if (!physics || !IsFinite(request.Origin) || !IsFinite(request.Direction) || !(glm::dot(request.Direction, request.Direction) > 0.0f)
				|| !std::isfinite(request.MaxDistance) || !(request.MaxDistance > 0.0f))
				continue;
			cast++;
			const std::optional<RaycastHit> hit = physics->Raycast(request.Origin, request.Direction, request.MaxDistance, request.LayerMask, ignored, false);
			if (!hit)
				continue;
			results[probe].Hit = true;
			results[probe].Position = hit->Point;
			results[probe].Normal = hit->Normal;
			results[probe].Distance = hit->Distance;
		}
		return cast;
	}

	Entity AnimationSystem::FindCharacter(Entity animator) const
	{
		ICharacterControl* characters = m_Scene.GetService<ICharacterControl>();
		for (Entity entity = animator; characters && entity; entity = entity.GetParent())
		{
			if (characters->HasCharacterController(entity))
				return entity;
		}
		return Entity();
	}

	std::optional<glm::vec3> AnimationSystem::FindGroundVelocity(Entity animator, MotionEstimate& motion, float deltaTime) const
	{
		if (const Entity character = FindCharacter(animator))
		{
			motion = MotionEstimate();
			if (const std::optional<CharacterState> state = m_Scene.GetService<ICharacterControl>()->GetCharacterState(character))
				return state->Velocity - state->GroundVelocity;
			return std::nullopt;
		}
		// Where it is drawn: fixed steps move an entity by leaps between which most frames see it stand still.
		const glm::vec3 position = glm::vec3(m_Scene.GetDrawnTransform(animator)[3]);
		const glm::vec3 moved = position - motion.Position;
		const bool hadPosition = std::exchange(motion.HasPosition, true);
		motion.Position = position;
		// One that is drawn where its fixed step put it moves by a whole step in one frame.
		const float longest = std::max(deltaTime, m_Scene.GetFixedTimestep());
		if (!hadPosition || !(deltaTime > 0.0f) || !(glm::length(moved) <= c_MaxFilledSpeed * longest))
			return std::nullopt;
		motion.Moved += moved;
		motion.Elapsed += deltaTime;
		if (motion.Elapsed < c_MotionWindow)
			return std::nullopt;
		const glm::vec3 velocity = motion.Moved / motion.Elapsed;
		motion.Moved = glm::vec3(0.0f);
		motion.Elapsed = 0.0f;
		return velocity;
	}

	void AnimationSystem::FillGraphParameters(AnimatorRecord& record, float deltaTime)
	{
		GraphPlayback& graph = *record.Graph;
		graph.Unwatched += deltaTime;
		const std::optional<glm::vec3> velocity = FindGroundVelocity(Entity(record.Handle, &m_Scene), graph.Motion, deltaTime);
		if (!velocity || !IsFinite(*velocity))
			return;
		const glm::vec3 local = glm::conjugate(graph.WorldTransform.Rotation) * *velocity;
		graph.Facing.Update(local, *velocity, std::exchange(graph.Unwatched, 0.0f));
		const std::span<const AnimationParameterDefinition> parameters = graph.Instance->GetDefinition().GetParameters();
		for (size_t index = 0; index < parameters.size(); index++)
		{
			if (parameters[index].Fill != GraphParameterFill::None && !graph.FromGame[index])
				graph.Instance->SetFloat(static_cast<uint32_t>(index), ComputeGraphParameterFill(parameters[index].Fill, local));
		}
	}

	AnimationSystem::RecordUpdate AnimationSystem::ClassifyRecord(AnimatorRecord& record, const entt::registry& registry) const
	{
		const AnimatorComponent& component = registry.get<AnimatorComponent>(record.Handle);
		const WorldTransformComponent* world = registry.try_get<WorldTransformComponent>(record.Handle);
		if (!(world && world->ActiveInHierarchy))
			return record.Active ? RecordUpdate::Sync : RecordUpdate::None;
		if (!record.Active || record.Set == c_NoSet)
			return RecordUpdate::Sync;
		const AssetSet& set = m_Sets[record.Set];
		if (set.SkeletonHandle != component.Skeleton || set.ControllerHandle != component.Controller || set.ClipHandle != component.Clip)
			return RecordUpdate::Sync;
		// A clip played directly that is new, still loading or bound to another version of the skeleton.
		const AssetHandle played = record.Instance.GetPlayedClip();
		if (played != record.PlayedClipHandle
			|| (played.IsValid() && (record.PlayedClipLoading || !record.Extras || !record.Extras->PlayedClip || record.Extras->PlayedBindingSkeletonId != set.SkeletonId)))
			return RecordUpdate::Sync;
		if (!IsReady(record))
		{
			// A graph made again (a hot reload, a re-imported clip) whose new clips load: the instance it has plays on until the
			// new one can be made, so the character never freezes for a load.
			if (!KeepsPlayingGraph(record))
				return RecordUpdate::Waiting;
			PrepareStep(record, component);
			return RecordUpdate::Step;
		}
		// A graph instance is made (again) on the main thread: none yet, one of another version of the set's graph (a reload),
		// or one the set no longer has a graph for.
		if (set.Graph ? !record.Graph || record.Graph->Version != set.GraphVersion : record.Graph != nullptr)
			return RecordUpdate::Sync;
		PrepareStep(record, component);
		return RecordUpdate::Step;
	}

	void AnimationSystem::PrepareStep(AnimatorRecord& record, const AnimatorComponent& component) const
	{
		record.Settings.Speed = std::isfinite(component.Speed) ? std::clamp(component.Speed, -c_MaxAnimatorSpeed, c_MaxAnimatorSpeed) : 0.0f;
		record.Settings.Loop = component.Loop;
		record.Settings.ApplyRootMotion = component.ApplyRootMotion;
		// Unseen WhenVisible animators skip their poses, except for a first one (renderers then have something to draw until
		// they report it). One that skins no mesh but places attachments (a model of rigid parts) has no mesh a renderer could
		// see it by: it poses every update, or its parts would stand still.
		record.MayCull = component.CullingMode == AnimatorCullingMode::WhenVisible;
		const bool seen = record.SeenUpdate != 0 && record.SeenUpdate + 1 >= m_UpdateIndex;
		const bool rigidParts = record.AttachedUpdate != 0 && record.AttachedUpdate + 1 >= m_UpdateIndex && !HasSkinUsers(record.ID);
		record.Evaluate = !record.MayCull || seen || rigidParts || record.PoseVersion == 0;
		record.Evaluated = false;
		record.ReachChanged = false;
		record.ReachComputed = false;
		record.Events.clear();
	}

	void AnimationSystem::StepGraph(AnimatorRecord& record, float deltaTime, EvaluationScratch& scratch) const
	{
		GraphPlayback& graph = *record.Graph;
		AnimationGraphInstance& instance = *graph.Instance;
		// The setup of the instance's skeleton (shared with its set when it was made: its address stays while tasks recorded now
		// wait for physics).
		instance.SetRootMotion(record.Settings.ApplyRootMotion ? graph.MotionSetup.get() : nullptr);
		GraphDebugState* debug = record.Extras ? record.Extras->Debug.get() : nullptr;
		// Graphs play forwards only: a negative speed holds them.
		const PoseNodeResult result = instance.Update(deltaTime * std::max(record.Settings.Speed, 0.0f), graph.WorldTransform);
		graph.RootMotion = record.Settings.ApplyRootMotion ? PoseNodeResults::ToRootMotionDelta(result.RootMotionDelta) : RootMotionDelta();
		// Listeners hear each event the root passes on once: immediate ones when sampled, duration and graph events when they
		// start.
		graph.Tracker.Update(instance.GetSampledEvents().GetEvents(result.Events));
		graph.NewEvents.clear();
		for (const SampledEvent& event : graph.Tracker.GetNewEvents())
		{
			if (event.IsFromActiveBranch && !event.IsIgnored && graph.NewEvents.size() < graph.NewEvents.capacity())
				graph.NewEvents.push_back(event);
		}
		graph.PostPhysicsPending = false;
		const float graphDeltaTime = deltaTime * std::max(record.Settings.Speed, 0.0f);
		if (!record.Evaluate)
		{
			if (debug)
				CaptureDebugSnapshot(record, graphDeltaTime, false);
			return;
		}
		const PoseTaskStatus status = instance.ExecutePrePhysicsTasks(scratch.Pool, graph.Local);
		if (status == PoseTaskStatus::PostPhysicsPending)
		{
			graph.PostPhysicsPending = true;
			if (debug)
				CaptureDebugSnapshot(record, graphDeltaTime, true);
			return;
		}
		// Complete, or failed (the rest pose is written).
		const Skeleton& skeleton = instance.GetSkeleton();
		record.Pose.resize(skeleton.GetJointCount());
		skeleton.ComputeModelTransforms(graph.Local, record.Pose);
		record.Evaluated = true;
		if (debug)
			CaptureDebugSnapshot(record, graphDeltaTime, true);
	}

	void AnimationSystem::CaptureDebugSnapshot(AnimatorRecord& record, float deltaTime, bool posed) const
	{
		GraphDebugState& debug = *record.Extras->Debug;
		GraphPlayback& graph = *record.Graph;
		AnimationGraphSnapshot::UpdateInfo info;
		info.Update = m_UpdateIndex;
		info.DeltaTime = deltaTime;
		info.Posed = posed;
		info.WorldTransform = graph.WorldTransform;
		// Prepared for the graph when it was made (PrepareGraph): the capture copies without allocating.
		debug.Snapshot.Capture(*graph.Instance, graph.Tracker, info);
		debug.HasSnapshot = true;
		debug.PostPhysicsPending = graph.PostPhysicsPending;
		if (!debug.PostPhysicsPending)
			FinishDebugSnapshot(record);
	}

	void AnimationSystem::FinishDebugSnapshot(AnimatorRecord& record) const
	{
		GraphDebugState& debug = *record.Extras->Debug;
		debug.PostPhysicsPending = false;
		if (debug.Recording && debug.Recording->IsActive())
			debug.Recording->Add(debug.Snapshot);
	}

	void AnimationSystem::StepRecord(AnimatorRecord& record, float deltaTime, EvaluationScratch& scratch) const
	{
		const AnimatorAssets assets = MakeAssets(record);
		if (record.Graph)
			StepGraph(record, deltaTime, scratch);
		else
		{
			if (!record.Instance.Advance(deltaTime, assets, record.Settings, record.Events))
				return;
			if (record.Evaluate)
				record.Evaluated = record.Instance.Evaluate(assets, record.Settings, scratch.Joints, record.Pose);
		}
		// An animator that may skip its poses publishes where its clips take the joints, so renderers find its meshes there
		// whatever pose they show (a change publishes the pose again). That changes only with what plays, the clips and their
		// reaches (the set's version; a sync forgets the rest, such as a played clip's reach) and the settings it depends on:
		// worked out again only then, so unseen animators pay a few comparisons per update for it.
		// A graph's reach is its set's (the union of its clips'): it changes only with the set.
		const uint32_t playRevision = record.Graph ? 0u : record.Instance.GetPlayRevision();
		const uint32_t setVersion = record.Set != c_NoSet ? m_Sets[record.Set].ReachVersion : 0;
		if (record.ReachKnown && record.ReachPlayRevision == playRevision && record.ReachSetVersion == setVersion && record.ReachMayCull == record.MayCull
			&& record.ReachRootMotion == record.Settings.ApplyRootMotion)
			return;
		record.ReachKnown = true;
		record.ReachPlayRevision = playRevision;
		record.ReachSetVersion = setVersion;
		record.ReachMayCull = record.MayCull;
		record.ReachRootMotion = record.Settings.ApplyRootMotion;
		record.ReachComputed = true;
		AnimatorReach reach;
		if (record.MayCull && record.Graph)
			reach = record.Settings.ApplyRootMotion ? m_Sets[record.Set].GraphRootMotionReach : m_Sets[record.Set].GraphReach;
		else if (record.MayCull)
			reach = record.Instance.GetReach(assets, record.Settings);
		if (std::memcmp(&reach.Bounds, &record.Reach, sizeof(AABB)) != 0 || reach.Scale != record.ReachScale)
		{
			record.Reach = reach.Bounds;
			record.ReachScale = reach.Scale;
			record.ReachChanged = true;
		}
	}

	void AnimationSystem::ApplyRootMotion(Entity animator, const RootMotionDelta& delta)
	{
		if (!animator.IsValid() || animator.GetScene() != &m_Scene || delta.IsZero())
			return;
		// The move is in the entity's space: its world transform takes it to the world (scale included, so a model scaled up
		// travels as far as its feet do), the parent's inverse into the space of the local translation.
		const glm::mat4 world = m_Scene.GetWorldTransform(animator);
		glm::vec3 move = glm::vec3(world * glm::vec4(delta.Translation, 0.0f));
		TransformComponent& transform = animator.GetTransform();
		const glm::quat rotation = glm::normalize(transform.Rotation * glm::angleAxis(delta.Yaw, glm::vec3(0.0f, 1.0f, 0.0f)));
		if (!std::isfinite(rotation.x) || !std::isfinite(rotation.y) || !std::isfinite(rotation.z) || !std::isfinite(rotation.w))
			return;

		// A character controller walks the move at its next fixed step, colliding as it walks (it stops at walls, climbs steps,
		// keeps to the ground), instead of being placed there: only the turn is written to the entity. The controller writes
		// its position back and keeps the entity's rotation.
		if (ICharacterControl* characters = m_Scene.GetService<ICharacterControl>(); characters && characters->AddCharacterMotion(animator, move))
		{
			if (delta.Yaw != 0.0f)
			{
				transform.Rotation = rotation;
				animator.MarkModified<TransformComponent>();
			}
			return;
		}

		if (const Entity parent = animator.GetParent())
		{
			const glm::mat4 parentWorld = m_Scene.GetWorldTransform(parent);
			if (!(std::abs(glm::determinant(glm::mat3(parentWorld))) > Scene::c_MinInvertibleDeterminant))
				return;
			move = glm::vec3(glm::inverse(parentWorld) * glm::vec4(move, 0.0f));
		}
		const glm::vec3 translation = transform.Translation + move;
		if (!std::isfinite(translation.x) || !std::isfinite(translation.y) || !std::isfinite(translation.z))
			return;
		transform.Translation = translation;
		transform.Rotation = rotation;
		animator.MarkModified<TransformComponent>();
	}

	void AnimationSystem::PlaceAttachments(AttachmentPass pass)
	{
		entt::registry& registry = m_Scene.GetRegistry();
		if (pass == AttachmentPass::PostPhysics)
		{
			// Only what the Posed pass left: the stage runs for a few animators, the scene may hold many attachments. The list
			// is taken first (a placement never adds to it, but it is not walked while it may change).
			const std::vector<entt::entity> late = std::move(m_LateAttachments);
			m_LateAttachments.clear();
			for (const entt::entity handle : late)
			{
				if (const AttachToJointComponent* attachment = registry.valid(handle) ? registry.try_get<AttachToJointComponent>(handle) : nullptr)
					PlaceAttachment(handle, *attachment, pass);
			}
			return;
		}
		m_LateAttachments.clear();
		for (const auto [handle, attachment] : registry.view<AttachToJointComponent>().each())
			PlaceAttachment(handle, attachment, pass);
	}

	void AnimationSystem::PlaceAttachment(entt::entity handle, const AttachToJointComponent& attachment, AttachmentPass pass)
	{
		Entity entity(handle, &m_Scene);
		if (!m_Scene.IsActiveInHierarchy(entity))
			return;
		const Entity animator = m_Scene.GetEntityByUUID(attachment.Animator);
		if (!animator || animator == entity)
			return;
		AnimatorRecord* record = FindRecord(animator.GetHandle());
		if (!record)
			return;
		record->AttachedUpdate = m_UpdateIndex; // It places parts: posed every update even when WhenVisible (PrepareStep)
		if (!record->Active || record->PoseVersion == 0 || record->Set == c_NoSet)
			return;
		// A pose that waits for the post-physics stage is placed once it is final (the previous one would be placed in vain);
		// the post-physics pass places only what that stage finished.
		if (pass == AttachmentPass::Posed && record->Graph && record->Graph->PostPhysicsPending)
		{
			m_LateAttachments.push_back(handle);
			return;
		}
		if (pass == AttachmentPass::PostPhysics && !(record->Graph && record->Graph->PostPhysicsUpdate == m_UpdateIndex))
			return;
		const Skeleton* skeleton = m_Sets[record->Set].SkeletonAsset.get();
		if (!skeleton)
			return;
		const JointIndex joint = skeleton->FindJoint(attachment.Joint);
		if (joint == c_NoJoint || joint >= record->Pose.size())
			return;
		// An entity above its animator would move it along: the transforms would chase each other.
		if (m_Scene.IsDescendantOf(animator, entity))
			return;
		// The local transform that puts the entity at the joint: the pose itself under the animator (the usual case, which then
		// does not change when the animator moves), else through the parent's world transform.
		glm::mat4 local = record->Pose[joint];
		const Entity parent = entity.GetParent();
		if (parent != animator)
		{
			const glm::mat4 parentWorld = parent ? m_Scene.GetWorldTransform(parent) : glm::mat4(1.0f);
			if (!(std::abs(glm::determinant(glm::mat3(parentWorld))) > Scene::c_MinInvertibleDeterminant))
				return;
			local = glm::inverse(parentWorld) * m_Scene.GetWorldTransform(animator) * local;
		}
		TransformComponent& transform = entity.GetTransform();
		AttachmentState& state = m_Attachments[handle];
		// The same placement as last time, and nobody moved the entity since: nothing to write, no transform to update.
		if (state.Valid && SameMatrix(local, state.Local) && transform.Translation == state.Translation && transform.Rotation == state.Rotation
			&& transform.Scale == state.Scale)
			return;
		glm::vec3 translation;
		glm::quat rotation;
		glm::vec3 scale;
		if (!Math::DecomposeTransform(local, translation, rotation, scale))
			return;
		transform.Translation = translation;
		transform.Rotation = rotation;
		transform.Scale = scale;
		entity.MarkModified<TransformComponent>();
		state.Valid = true;
		state.Local = local;
		state.Translation = translation;
		state.Rotation = rotation;
		state.Scale = scale;
		m_Stats.Attachments++;
	}

	void AnimationSystem::DispatchEvents()
	{
		if (m_PendingEvents.empty())
			return;
		ST_PROFILE_FUNCTION();
		const std::vector<PendingEvent> events = std::move(m_PendingEvents);
		m_PendingEvents.clear();
		m_Stats.EventsDispatched += events.size();
		// Listeners may add or remove listeners while being called; iterate over a snapshot.
		const std::vector<Ref<EventListener>> listeners = m_Listeners;
		for (const PendingEvent& event : events)
		{
			const Entity animator(event.Animator, &m_Scene);
			if (!animator.IsValid())
				continue;
			AnimationEventInfo info;
			info.Animator = animator;
			info.AnimatorID = event.AnimatorID;
			info.Name = event.Name;
			info.State = event.State;
			info.Time = event.Time;
			for (const Ref<EventListener>& listener : listeners)
			{
				if (!listener->Removed)
					listener->Callback(info);
			}
		}
	}

	////////////////////////////////////////////////////////////////////////////////
	// ISkinningPoses
	////////////////////////////////////////////////////////////////////////////////

	bool AnimationSystem::GetPose(entt::entity animator, SkeletonPose& outPose) const
	{
		const AnimatorRecord* record = FindRecord(animator);
		if (!record || !record->Active || record->PoseVersion == 0)
			return false;
		outPose.Joints = record->Pose;
		outPose.Version = record->PoseVersion;
		outPose.Reach = record->Reach;
		outPose.ReachScale = record->ReachScale;
		return true;
	}

	bool AnimationSystem::ReportVisible(entt::entity animator)
	{
		AnimatorRecord* record = FindRecord(animator);
		if (!record)
			return false;
		record->SeenUpdate = m_UpdateIndex;
		return record->PoseStale && record->Active && record->PoseVersion != 0;
	}

	void AnimationSystem::OnPausedUpdate()
	{
		ST_PROFILE_FUNCTION();
		// Reported since the latest update (SeenUpdate is that update's index while no update runs): few, on the main thread.
		bool posesChanged = false;
		std::vector<JointPose> scratch;
		for (AnimatorRecord& record : m_Records)
		{
			if (record.Removed || !record.Active || !record.PoseStale || record.PoseVersion == 0 || record.SeenUpdate != m_UpdateIndex || !IsReady(record))
				continue;
			// At its time, with the settings of its latest update: nothing advances, so no events, transitions or root motion.
			if (record.Graph)
			{
				// A graph is not updated again (an update, even of no time, consumes triggers and may take transitions): the
				// tasks its latest update recorded and did not run (it was unseen) run now, both stages, its probes cast against
				// the paused world where the frame draws it.
				const AssetSet& set = m_Sets[record.Set];
				if (!set.Graph || record.Graph->Version != set.GraphVersion)
					continue;
				GraphPlayback& graph = *record.Graph;
				AnimationGraphInstance& instance = *graph.Instance;
				if (instance.ExecutePrePhysicsTasks(m_MainScratch.Pool, graph.Local) == PoseTaskStatus::PostPhysicsPending)
				{
					graph.PostPhysicsTransform = ToAnimationTransform(m_Scene.GetDrawnTransform(Entity(record.Handle, &m_Scene)));
					m_Stats.Probes += CastProbes(record, m_Scene.GetService<IPhysicsQueries>());
					instance.ExecutePostPhysicsTasks(graph.PostPhysicsTransform, graph.Local);
				}
				const Skeleton& skeleton = instance.GetSkeleton();
				record.Pose.resize(skeleton.GetJointCount());
				skeleton.ComputeModelTransforms(graph.Local, record.Pose);
			}
			else if (!record.Instance.Evaluate(MakeAssets(record), record.Settings, scratch, record.Pose))
			{
				continue;
			}
			record.PoseVersion = m_NextPoseVersion++;
			record.PoseStale = false;
			posesChanged = true;
			m_Stats.PausedEvaluations++;
		}
		if (!posesChanged)
			return;
		m_PosesVersion++;
		// Parts attached to the joints follow the new poses.
		PlaceAttachments();
		CompactRecords();
	}

	////////////////////////////////////////////////////////////////////////////////
	// IAnimatorControl
	////////////////////////////////////////////////////////////////////////////////

	bool AnimationSystem::RequestGraphState(AnimatorRecord& record, const AssetSet& set, std::string_view state, float fadeSeconds)
	{
		if (!std::isfinite(fadeSeconds) || fadeSeconds < 0.0f)
			return false;
		if (record.Graph && record.Graph->Instance && record.Graph->Version == set.GraphVersion)
			return AnimationGraphStates::Request(*record.Graph->Instance, state, fadeSeconds);
		// No instance yet, or one of an older version (a reload or re-import whose new instance waits for its resources): a
		// state the new graph has.
		bool known = false;
		const size_t slash = state.rfind('/');
		const std::string_view unqualified = slash != std::string_view::npos ? state.substr(slash + 1) : state;
		for (const AnimationStateMachineDefinition& machine : set.Graph->GetStateMachines())
		{
			for (const AnimationStateDefinition& candidate : machine.States)
				known = known || candidate.Name == state || candidate.Name == unqualified;
		}
		if (!known)
			return false;
		// The older instance plays on until the new one is made: it plays the state now if it has it (the character reacts
		// during the load), and the new instance takes it over where it is (GetHeldStates), as it does parameters. A state
		// forced earlier and still waiting is replaced by this one.
		if (record.Graph && record.Graph->Instance && AnimationGraphStates::Request(*record.Graph->Instance, state, fadeSeconds))
		{
			if (record.Extras)
			{
				record.Extras->PendingGraphState.reset();
				DropEmptyExtras(record);
			}
			return true;
		}
		// Else the request waits for the new instance (which checks the rest when it applies it).
		RecordExtras& extras = GetExtras(record);
		extras.PendingGraphState = std::string(state);
		extras.PendingGraphFade = fadeSeconds;
		return true;
	}

	bool AnimationSystem::Play(Entity animator, std::string_view state)
	{
		AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record)
			return false;
		const AnimatorAssets assets = CommandAssets(*record);
		const AssetSet* set = FindSet(*record);
		if (set && set->Graph)
			return RequestGraphState(*record, *set, state, 0.0f);
		return record->Instance.Play(assets, state);
	}

	bool AnimationSystem::PlayClip(Entity animator, AssetHandle clip)
	{
		AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record || !clip.IsValid() || AssetManager::GetAssetType(clip) != AssetType::AnimationClip)
			return false;
		CommandAssets(*record);
		const AssetSet* set = FindSet(*record);
		if (set && set->Graph)
			return false;
		record->Instance.PlayClip(clip);
		return true;
	}

	bool AnimationSystem::CrossFade(Entity animator, std::string_view state, float seconds)
	{
		AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record)
			return false;
		const AnimatorAssets assets = CommandAssets(*record);
		const AssetSet* set = FindSet(*record);
		if (set && set->Graph)
			return RequestGraphState(*record, *set, state, seconds);
		return record->Instance.CrossFade(assets, state, seconds);
	}

	template<typename SetStateMachineParameter>
	bool AnimationSystem::SetControllerParameter(Entity animator, std::string_view name, GraphParameterType type, const GraphParameterValue& value,
		const SetStateMachineParameter& setStateMachineParameter)
	{
		AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record)
			return false;
		const AnimatorAssets assets = CommandAssets(*record);
		const AssetSet* set = FindSet(*record);
		if (set && set->Graph)
			return SetGraphParameter(*record, *set, name, type, value);
		if (!setStateMachineParameter(record->Instance, assets))
			return false;
		// While the controller loads it may turn out a graph: the value waits for either (PrepareGraph drops it otherwise).
		if (assets.ControllerLoading)
			KeepGraphParameter(*record, name, type, value);
		return true;
	}

	void AnimationSystem::KeepGraphParameter(AnimatorRecord& record, std::string_view name, GraphParameterType type, const GraphParameterValue& value)
	{
		std::vector<GraphParameterSetting>& pending = GetExtras(record).PendingGraphParameters;
		auto it = std::find_if(pending.begin(), pending.end(), [name](const GraphParameterSetting& setting) { return setting.Name == name; });
		if (it == pending.end())
			it = pending.insert(pending.end(), GraphParameterSetting { std::string(name), type, GraphParameterValue() });
		it->Type = type;
		it->Value = value;
	}

	bool AnimationSystem::SetFloat(Entity animator, std::string_view parameter, float value)
	{
		GraphParameterValue graphValue;
		graphValue.Float = value;
		return SetControllerParameter(animator, parameter, GraphParameterType::Float, graphValue,
			[parameter, value](AnimatorInstance& instance, const AnimatorAssets& assets) { return instance.SetFloat(assets, parameter, value); });
	}

	bool AnimationSystem::SetBool(Entity animator, std::string_view parameter, bool value)
	{
		GraphParameterValue graphValue;
		graphValue.Bool = value;
		return SetControllerParameter(animator, parameter, GraphParameterType::Bool, graphValue,
			[parameter, value](AnimatorInstance& instance, const AnimatorAssets& assets) { return instance.SetBool(assets, parameter, value); });
	}

	bool AnimationSystem::SetTrigger(Entity animator, std::string_view parameter)
	{
		GraphParameterValue graphValue;
		graphValue.Bool = true;
		return SetControllerParameter(animator, parameter, GraphParameterType::Trigger, graphValue,
			[parameter](AnimatorInstance& instance, const AnimatorAssets& assets) { return instance.SetTrigger(assets, parameter, true); });
	}

	bool AnimationSystem::ResetTrigger(Entity animator, std::string_view parameter)
	{
		return SetControllerParameter(animator, parameter, GraphParameterType::Trigger, GraphParameterValue(),
			[parameter](AnimatorInstance& instance, const AnimatorAssets& assets) { return instance.SetTrigger(assets, parameter, false); });
	}

	// Vector, ID and Target parameters exist only in graphs: a version 1 controller refuses them, one that still loads keeps
	// them for the graph it may turn out to be.
	bool AnimationSystem::SetVector(Entity animator, std::string_view parameter, const glm::vec3& value)
	{
		if (!IsFinite(value))
			return false;
		GraphParameterValue graphValue;
		graphValue.Vector = value;
		return SetControllerParameter(animator, parameter, GraphParameterType::Vector, graphValue,
			[](AnimatorInstance&, const AnimatorAssets& assets) { return assets.ControllerLoading; });
	}

	bool AnimationSystem::SetID(Entity animator, std::string_view parameter, std::string_view id)
	{
		GraphParameterValue graphValue;
		graphValue.ID = MakeAnimationID(id);
		return SetControllerParameter(animator, parameter, GraphParameterType::ID, graphValue,
			[](AnimatorInstance&, const AnimatorAssets& assets) { return assets.ControllerLoading; });
	}

	bool AnimationSystem::SetTarget(Entity animator, std::string_view parameter, const glm::vec3& position, const glm::quat& rotation)
	{
		const std::optional<AnimationTransform> transform = MakeTargetTransform(position, rotation);
		if (!transform)
			return false;
		GraphParameterValue graphValue;
		graphValue.Target.TargetKind = AnimationTarget::Kind::Transform;
		graphValue.Target.Transform = *transform;
		return SetControllerParameter(animator, parameter, GraphParameterType::Target, graphValue,
			[](AnimatorInstance&, const AnimatorAssets& assets) { return assets.ControllerLoading; });
	}

	bool AnimationSystem::SetJointTarget(Entity animator, std::string_view parameter, std::string_view joint, const glm::vec3& offsetPosition,
		const glm::quat& offsetRotation)
	{
		const std::optional<AnimationTransform> offset = MakeTargetTransform(offsetPosition, offsetRotation);
		if (!offset || joint.empty())
			return false;
		// A joint the skeleton lacks is refused once the skeleton is in (a node would quietly leave the target unresolved).
		AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record)
			return false;
		CommandAssets(*record);
		if (const AssetSet* set = FindSet(*record); set && set->SkeletonAsset && set->SkeletonAsset->FindJoint(joint) == c_NoJoint)
			return false;
		GraphParameterValue graphValue;
		graphValue.Target.TargetKind = AnimationTarget::Kind::Joint;
		graphValue.Target.Joint = MakeAnimationID(joint);
		graphValue.Target.Transform = *offset;
		graphValue.Target.UseJointOffset = true;
		graphValue.Target.IsOffsetRelativeToJoint = true;
		return SetControllerParameter(animator, parameter, GraphParameterType::Target, graphValue,
			[](AnimatorInstance&, const AnimatorAssets& assets) { return assets.ControllerLoading; });
	}

	bool AnimationSystem::ClearTarget(Entity animator, std::string_view parameter)
	{
		return SetControllerParameter(animator, parameter, GraphParameterType::Target, GraphParameterValue(),
			[](AnimatorInstance&, const AnimatorAssets& assets) { return assets.ControllerLoading; });
	}

	bool AnimationSystem::SetSpeed(Entity animator, float speed)
	{
		AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record || !std::isfinite(speed) || std::abs(speed) > c_MaxAnimatorSpeed)
			return false;
		animator.GetComponent<AnimatorComponent>().Speed = speed;
		record->Settings.Speed = speed;
		return true;
	}

	std::optional<std::string> AnimationSystem::GetCurrentState(Entity animator)
	{
		const AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record)
			return std::nullopt;
		if (const AssetSet* set = FindSet(*record); set && set->Graph)
		{
			const std::optional<AnimationGraphStates::Info> current = CurrentGraphState(record->Graph ? record->Graph->Instance.get() : nullptr, record->Extras ? &record->Extras->PendingGraphState : nullptr,
				record->Extras ? record->Extras->PendingGraphFade : 0.0f);
			return current ? std::string(current->State) : std::string();
		}
		// A state played while the controller loads is the one the animator is in, as far as callers can tell.
		if (record->Instance.GetPendingState())
			return *record->Instance.GetPendingState();
		const uint32_t state = record->Instance.GetCurrentState();
		const AnimationController* controller = record->Set != c_NoSet ? m_Sets[record->Set].Controller.get() : nullptr;
		if (state == AnimatorInstance::c_ClipState || !controller || state >= controller->GetStates().size())
			return std::string();
		return controller->GetStates()[state].Name;
	}

	float AnimationSystem::GetNormalizedTime(Entity animator)
	{
		const AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record)
			return 0.0f;
		if (const AssetSet* set = FindSet(*record); set && set->Graph)
		{
			const std::optional<AnimationGraphStates::Info> current = CurrentGraphState(record->Graph ? record->Graph->Instance.get() : nullptr, record->Extras ? &record->Extras->PendingGraphState : nullptr,
				record->Extras ? record->Extras->PendingGraphFade : 0.0f);
			return current ? static_cast<float>(current->NormalizedTime) : 0.0f;
		}
		return static_cast<float>(record->Instance.GetNormalizedTime());
	}

	bool AnimationSystem::IsInTransition(Entity animator)
	{
		const AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record)
			return false;
		if (const AssetSet* set = FindSet(*record); set && set->Graph)
		{
			const std::optional<AnimationGraphStates::Info> current = CurrentGraphState(record->Graph ? record->Graph->Instance.get() : nullptr, record->Extras ? &record->Extras->PendingGraphState : nullptr,
				record->Extras ? record->Extras->PendingGraphFade : 0.0f);
			return current && current->IsInTransition;
		}
		return record->Instance.IsInTransition();
	}

	std::optional<std::string> AnimationSystem::GetBlendSource(Entity animator) const
	{
		const AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record || !record->Instance.IsInTransition())
			return std::nullopt;
		// The newest entry is the state faded to; the one before it the state faded from.
		const std::span<const AnimatorInstance::Playing> playing = record->Instance.GetPlaying();
		const uint32_t state = playing[playing.size() - 2].State;
		const AnimationController* controller = record->Set != c_NoSet ? m_Sets[record->Set].Controller.get() : nullptr;
		if (state == AnimatorInstance::c_ClipState || !controller || state >= controller->GetStates().size())
			return std::string();
		return controller->GetStates()[state].Name;
	}

	bool AnimationSystem::HasAnimator(Entity entity)
	{
		return entity.IsValid() && entity.HasComponent<AnimatorComponent>();
	}

	std::optional<glm::mat4> AnimationSystem::GetJointTransform(Entity animator, std::string_view joint)
	{
		const AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record || !record->Active || record->PoseVersion == 0 || record->Set == c_NoSet)
			return std::nullopt;
		const Skeleton* skeleton = m_Sets[record->Set].SkeletonAsset.get();
		if (!skeleton)
			return std::nullopt;
		const JointIndex index = skeleton->FindJoint(joint);
		if (index == c_NoJoint || index >= record->Pose.size())
			return std::nullopt;
		return m_Scene.GetWorldTransform(animator) * record->Pose[index];
	}

	////////////////////////////////////////////////////////////////////////////////
	// IAnimationEventSource
	////////////////////////////////////////////////////////////////////////////////

	AnimationEventListenerID AnimationSystem::AddAnimationEventListener(AnimationEventCallback callback)
	{
		if (!callback)
			return 0;
		Ref<EventListener> listener = CreateRef<EventListener>();
		listener->ID = m_NextListenerID++;
		listener->Callback = std::move(callback);
		m_Listeners.push_back(listener);
		return listener->ID;
	}

	bool AnimationSystem::RemoveAnimationEventListener(AnimationEventListenerID id)
	{
		auto it = std::find_if(m_Listeners.begin(), m_Listeners.end(), [id](const Ref<EventListener>& listener) { return listener->ID == id; });
		if (it == m_Listeners.end())
			return false;
		// A dispatch in progress holds its own references; the flag stops it from calling this listener again.
		(*it)->Removed = true;
		m_Listeners.erase(it);
		return true;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Inspection
	////////////////////////////////////////////////////////////////////////////////

	const AnimatorInstance* AnimationSystem::FindInstance(Entity animator) const
	{
		const AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		return record && record->Active ? &record->Instance : nullptr;
	}

	const AnimationGraphInstance* AnimationSystem::FindGraphInstance(Entity animator) const
	{
		const AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		return record && record->Active && record->Graph ? record->Graph->Instance.get() : nullptr;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Graph debugging
	////////////////////////////////////////////////////////////////////////////////

	AnimationSystem::RecordExtras& AnimationSystem::GetExtras(AnimatorRecord& record)
	{
		if (!record.Extras)
			record.Extras = CreateScope<RecordExtras>();
		return *record.Extras;
	}

	void AnimationSystem::ClearPendingGraph(AnimatorRecord& record)
	{
		if (!record.Extras)
			return;
		record.Extras->PendingGraphParameters.clear();
		record.Extras->PendingGraphState.reset();
		DropEmptyExtras(record);
	}

	void AnimationSystem::ClearPlayedClip(AnimatorRecord& record)
	{
		record.PlayedClipHandle = UUID::Null();
		if (!record.Extras)
			return;
		record.Extras->PlayedClip.reset();
		record.Extras->PlayedBinding = AnimationClipBinding();
		record.Extras->PlayedReach = AnimationReach();
		record.Extras->PlayedBindingSkeletonId = 0;
		DropEmptyExtras(record);
	}

	void AnimationSystem::DropEmptyExtras(AnimatorRecord& record)
	{
		if (record.Extras && record.Extras->IsEmpty())
			record.Extras.reset();
	}

	void AnimationSystem::UpdateDebugState(AnimatorRecord& record)
	{
		if (!record.Extras || !record.Extras->Debug)
			return;
		GraphDebugState& debug = *record.Extras->Debug;
		const bool watched = debug.Debugging || debug.Recording;
		if (record.Graph && record.Graph->Instance)
			record.Graph->Instance->SetDebugging(watched);
		if (!watched)
		{
			record.Extras->Debug.reset();
			DropEmptyExtras(record);
			return;
		}
		// Sized for the graph here, on the main thread, so the update's jobs copy into it without allocating.
		if (record.Graph && record.Graph->Instance && !debug.Snapshot.IsPreparedFor(record.Graph->Instance->GetDefinition()))
		{
			debug.Snapshot.Prepare(record.Graph->Instance->GetSharedDefinition());
			debug.HasSnapshot = false;
		}
	}

	bool AnimationSystem::SetGraphDebugging(Entity animator, bool debugging)
	{
		AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record)
			return false;
		if (debugging && !(record->Extras && record->Extras->Debug))
			GetExtras(*record).Debug = CreateScope<GraphDebugState>();
		if (record->Extras && record->Extras->Debug)
			record->Extras->Debug->Debugging = debugging;
		UpdateDebugState(*record);
		return true;
	}

	bool AnimationSystem::IsGraphDebugging(Entity animator) const
	{
		const AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		return record && record->Extras && record->Extras->Debug && record->Extras->Debug->Debugging;
	}

	const AnimationGraphSnapshot* AnimationSystem::FindGraphSnapshot(Entity animator) const
	{
		const AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		// An inactive animator's last snapshot, or one of a graph it no longer plays, is no latest update.
		const GraphDebugState* debug = record && record->Extras ? record->Extras->Debug.get() : nullptr;
		return debug && record->Active && record->Graph && debug->HasSnapshot ? &debug->Snapshot : nullptr;
	}

	std::vector<AssetHandle> AnimationSystem::FindAlwaysFacing() const
	{
		std::vector<AssetHandle> always;
		std::vector<AssetHandle> strafed;
		for (const AnimatorRecord& record : m_Records)
		{
			const AssetSet* set = record.Graph ? FindSet(record) : nullptr;
			if (!set || (!record.Graph->Facing.HasStrafed() && !record.Graph->Facing.AlwaysFacesItsWay()))
				continue;
			std::vector<AssetHandle>& found = record.Graph->Facing.HasStrafed() ? strafed : always;
			if (std::find(found.begin(), found.end(), set->ControllerHandle) == found.end())
				found.push_back(set->ControllerHandle);
		}
		std::erase_if(always, [&strafed](AssetHandle controller) { return std::find(strafed.begin(), strafed.end(), controller) != strafed.end(); });
		return always;
	}

	bool AnimationSystem::CaptureGraphSnapshot(Entity animator, AnimationGraphSnapshot& outSnapshot)
	{
		AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record || !record->Active || !record->Graph || !record->Graph->Instance)
			return false;
		GraphPlayback& graph = *record->Graph;
		AnimationGraphSnapshot::UpdateInfo info;
		info.Update = m_UpdateIndex;
		info.Posed = record->PoseVersion != 0 && !record->PoseStale;
		info.WorldTransform = graph.WorldTransform;
		if (record->Extras && record->Extras->Debug && record->Extras->Debug->HasSnapshot)
			info.DeltaTime = record->Extras->Debug->Snapshot.DeltaTime;
		outSnapshot.Capture(*graph.Instance, graph.Tracker, info);
		return true;
	}

	Ref<AnimationGraphRecording> AnimationSystem::StartGraphRecording(Entity animator, uint32_t capacity)
	{
		AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record || !record->Active || !record->Graph || !record->Graph->Instance)
			return nullptr;
		RecordExtras& extras = GetExtras(*record);
		if (!extras.Debug)
			extras.Debug = CreateScope<GraphDebugState>();
		if (extras.Debug->Recording)
			extras.Debug->Recording->SetActive(false);
		Ref<AnimationGraphRecording> recording = CreateRef<AnimationGraphRecording>(record->Graph->Instance->GetSharedDefinition(), capacity);
		extras.Debug->Recording = recording;
		UpdateDebugState(*record);
		return recording;
	}

	Ref<AnimationGraphRecording> AnimationSystem::StopGraphRecording(Entity animator)
	{
		AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record || !record->Extras || !record->Extras->Debug || !record->Extras->Debug->Recording)
			return nullptr;
		Ref<AnimationGraphRecording> recording = std::move(record->Extras->Debug->Recording);
		recording->SetActive(false);
		UpdateDebugState(*record);
		return recording;
	}

	Ref<AnimationGraphRecording> AnimationSystem::FindGraphRecording(Entity animator) const
	{
		const AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		return record && record->Extras && record->Extras->Debug ? record->Extras->Debug->Recording : nullptr;
	}

	bool AnimationSystem::SetGraphParameterValue(Entity animator, std::string_view name, GraphParameterType type, const GraphParameterValue& value)
	{
		AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record)
			return false;
		CommandAssets(*record);
		const AssetSet* set = FindSet(*record);
		return set && set->Graph && SetGraphParameter(*record, *set, name, type, value);
	}

	std::vector<AnimatorParameterValue> AnimationSystem::GetParameters(Entity animator) const
	{
		std::vector<AnimatorParameterValue> parameters;
		const AnimatorRecord* record = animator.GetScene() == &m_Scene ? FindRecord(animator.GetHandle()) : nullptr;
		if (!record || record->Set == c_NoSet || !m_Sets[record->Set].Controller)
			return parameters;
		if (const Ref<const AnimationGraphDefinition>& graph = m_Sets[record->Set].Graph)
		{
			// The instance's values; before it is made, what it will take: the defaults, the values of the instance that plays
			// until it is made (an older version of the graph) and the values kept for it, in that order (PrepareGraph).
			const AnimationGraphInstance* running = record->Graph ? record->Graph->Instance.get() : nullptr;
			const AnimationGraphInstance* instance = running && record->Graph->Version == m_Sets[record->Set].GraphVersion ? running : nullptr;
			const std::span<const AnimationParameterDefinition> declared = graph->GetParameters();
			for (size_t index = 0; index < declared.size(); index++)
			{
				const AnimationParameterDefinition& parameter = declared[index];
				GraphParameterValue value = instance ? instance->GetParameters()[index] : parameter.Default;
				if (!instance && running)
				{
					const int32_t previous = running->FindParameter(parameter.Name);
					if (previous >= 0 && running->GetDefinition().GetParameters()[static_cast<size_t>(previous)].Type == parameter.Type)
						value = running->GetParameters()[static_cast<size_t>(previous)];
				}
				if (!instance && record->Extras)
				{
					for (const GraphParameterSetting& setting : record->Extras->PendingGraphParameters)
					{
						if (setting.Name == parameter.Name && setting.Type == parameter.Type)
							value = setting.Value;
					}
				}
				switch (parameter.Type)
				{
					case GraphParameterType::Float: parameters.push_back(AnimatorParameterValue { parameter.Name, AnimationParameterType::Float, value.Float }); break;
					case GraphParameterType::Bool: parameters.push_back(AnimatorParameterValue { parameter.Name, AnimationParameterType::Bool, value.Bool ? 1.0f : 0.0f }); break;
					case GraphParameterType::Trigger: parameters.push_back(AnimatorParameterValue { parameter.Name, AnimationParameterType::Trigger, value.Bool ? 1.0f : 0.0f }); break;
					case GraphParameterType::ID:
					case GraphParameterType::Vector:
					case GraphParameterType::Target: break;
				}
			}
			return parameters;
		}
		// Before the animator bound the controller (it has not played yet) its parameters have their defaults.
		const std::vector<AnimationParameter>& declared = m_Sets[record->Set].Controller->GetParameters();
		const std::span<const float> values = record->Instance.GetParameterValues();
		for (size_t index = 0; index < declared.size(); index++)
		{
			const AnimationParameter& parameter = declared[index];
			float value = parameter.Type == AnimationParameterType::Float ? parameter.DefaultFloat : (parameter.Type == AnimationParameterType::Bool && parameter.DefaultBool ? 1.0f : 0.0f);
			if (values.size() == declared.size())
				value = values[index];
			parameters.push_back(AnimatorParameterValue { parameter.Name, parameter.Type, value });
		}
		return parameters;
	}

	AnimationSystemStats AnimationSystem::GetStats() const
	{
		AnimationSystemStats stats = m_Stats;
		stats.Animators = static_cast<uint32_t>(m_RecordIndices.size());
		stats.AssetSets = static_cast<uint32_t>(m_SetIndices.size());
		return stats;
	}

}
