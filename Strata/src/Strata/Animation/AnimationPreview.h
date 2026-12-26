#pragma once

#include "Strata/Animation/AnimationEditPose.h"
#include "Strata/Animation/AnimatorInstance.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/GraphContext.h"
#include "Strata/Animation/Graph/PoseTask.h"
#include "Strata/Animation/RootMotion.h"
#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/Base.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/SceneServices.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Strata
{

	class AnimationClip;
	class AnimationController;

	class Asset;
	class AssetManagerBase;
	class Scene;
	struct AnimatorComponent;
	struct AttachToJointComponent;

	struct AnimationPreviewSpecification
	{
		// Every animator of the scene that no request poses shows its skeleton's rest pose (ComputeRestPose), so skinned
		// meshes stand as their skeleton holds them, oriented by the joints above the skin (a Z_UP node, a rotated and scaled
		// Armature), instead of lying in their mesh's bind space. The editor's edited scene and its thumbnail scenes ask for
		// it.
		bool RestPoses = false;
		// What those animators show (AnimationPreview::SetEditPose changes it): the rest pose, or the first frame of what they
		// play on start (the editor's ViewportSettings::EditPose).
		AnimationEditPose EditPose = AnimationEditPose::Rest;
	};

	// A value a preview gives a parameter of an animator's graph (version 2 controllers): its name, the type the caller means
	// (the graph's parameter must have it; Bool also sets a Trigger) and the value (the field of that type).
	struct AnimationPreviewParameter
	{
		std::string Name;
		GraphParameterType Type = GraphParameterType::Float;
		GraphParameterValue Value;

		bool operator==(const AnimationPreviewParameter&) const = default;
	};

	// What the edit poses cost (tests check that idle updates add nothing).
	struct AnimationPreviewStats
	{
		uint64_t RestPosesComputed = 0; // Edit poses: once per skeleton (and clip), again when a source changed (a reimport)
		uint64_t AssetRequests = 0;     // Skeletons, controllers and clips requested for edit poses
		uint64_t AnimatorsExamined = 0; // Animators looked at for edit poses: added, removed or their component signaled
		uint64_t GraphUpdates = 0;      // Updates of graphs previews ran (a pose at a time counts one per step)
	};

	// Poses of animators in a scene that does not play (the editor's edited scene, thumbnails), for viewports and captures:
	// the scene service ISkinningPoses of that scene while the preview exists, so its skinned meshes show the poses asked
	// for, and its attachments (AttachToJointComponent) and the meshes under them are drawn at their joints
	// (GetRenderTransforms). A pose is a state of the animator's controller, a clip, or what the animator plays on start,
	// at a time. An animator whose controller is an animation graph that compiles plays the graph from its start for the
	// time (in steps of c_GraphStep, at most c_MaxGraphSteps of them, both task stages; probes miss), with the request's
	// parameter values (Request::Parameters) and the others at their defaults; a clip still shows the clip. A live request
	// (Request::Live: the graph editor's) then keeps the graph running by the time Update is given, and SetParameters
	// changes the values of the running graph without starting it over, so transitions, blends and eases answer a change as
	// they do in play; SetPaused holds it and Step advances it by a time. With AnimationPreviewSpecification::RestPoses the other
	// animators show their edit pose: their skeleton's rest pose, or the first frame of what they play on start
	// (AnimationEditPose). Nothing in the scene changes (no transforms move, no root motion, no events). Main thread only.
	//
	// Edit poses cost nothing while nothing changes: one per skeleton (and controller and clip), shared by its animators,
	// computed again only when one of their assets' sources changes (a reimport; an eviction keeps the matrices). Animators
	// are found through their component's signals, so an update looks only at animators that were added, removed or
	// changed.
	class AnimationPreview final : public ISkinningPoses
	{
	public:
		// The time step a graph is played by, and the most updates a pose takes (longer times take longer steps).
		static constexpr float c_GraphStep = 1.0f / 60.0f;
		static constexpr uint32_t c_MaxGraphSteps = 1200;
		// The most time one Update or Step advances a live graph by (a frame that took longer, a debugger's pause).
		static constexpr float c_MaxLiveStep = 0.25f;

		struct Request
		{
			std::string State;                // A state of the animator's controller; empty: Clip, or what it plays on start
			AssetHandle Clip = UUID::Null();  // An animation clip, when no state is named
			Ref<const AnimationClip> Unsaved; // With Clip: what is shown in its place, a clip made from it that is no asset yet
			float Time = 0.0f;                // Seconds into the state or clip (loops follow the state or the component)
			// Graph controllers: parameter values (each name once); the others keep their defaults. A request with values
			// fails for an animator whose controller is no graph.
			std::vector<AnimationPreviewParameter> Parameters;
			// Graph controllers: after the pose at Time, the graph goes on playing by the time each Update is given, and
			// SetParameters changes the running graph's values (those no longer given go back to their defaults) instead of
			// playing it from the start again. Ignored for animators whose controller is no graph.
			bool Live = false;
		};

		enum class Status : uint8_t
		{
			None = 0, // No request for the entity
			Waiting,  // The latest request's pose is not computed yet (its assets are loading); an earlier pose may show meanwhile
			Posed,    // The pose of the latest request is the one shown
			Failed    // An asset did not load, or the request names what the animator does not have (GetStatus says why)
		};

		// Offers ISkinningPoses on `scene` (which must not have a provider: scenes that play have their animation system).
		explicit AnimationPreview(Scene& scene, const AnimationPreviewSpecification& specification = {});
		~AnimationPreview() override;

		AnimationPreview(const AnimationPreview&) = delete;
		AnimationPreview& operator=(const AnimationPreview&) = delete;

		// Whether the scene took the preview as its ISkinningPoses (false when another provider was there first).
		bool IsRegistered() const { return m_Registered; }

		// Poses the animator on `animator` as asked (replacing an earlier request for it) from the next Update on. False, with
		// the reason, for an entity without an AnimatorComponent and for a negative or non-finite time.
		bool Set(Entity animator, const Request& request, std::string* outError = nullptr);
		// Whether the values are finite and each name given once (what Set checks of them); the reason when not.
		static bool CheckParameters(const std::vector<AnimationPreviewParameter>& parameters, std::string* outError = nullptr);
		// Replaces the parameter values of the animator's request (an animator without one gets a request for what it plays on
		// start), which is posed again: what the graph editor's Parameters panel calls. A live request's graph takes the values
		// that changed at the next Update and goes on from where it is. False, with the reason, as Set.
		bool SetParameters(Entity animator, std::vector<AnimationPreviewParameter> parameters, std::string* outError = nullptr);
		// Holds a live request's graph where it is (Update gives it no time) or lets it go on. False without a live request.
		bool SetPaused(Entity animator, bool paused);
		bool IsPaused(Entity animator) const;
		// The values a live request's running graph was given, with its triggers as the graph left them (one it consumed reads
		// false): what the graph editor's Parameters panel shows a fired trigger by. Null without a running graph, and while
		// values given since (SetParameters) wait for the next Update.
		const std::vector<AnimationPreviewParameter>* GetLiveValues(Entity animator) const;
		// Advances a live request's graph by `seconds` (more than 0, at most c_MaxLiveStep) at the next Update, paused or not.
		// False, with the reason, without a live request or for another time.
		bool Step(Entity animator, float seconds, std::string* outError = nullptr);
		bool Clear(Entity animator);
		void ClearAll();
		size_t GetCount() const { return m_Entries.size(); }
		// The animators previewed now with what was asked of them (the viewport names them, so that a preview is never taken
		// for scene data).
		std::vector<std::pair<entt::entity, Request>> GetRequests() const;

		// Requests the assets of every preview and computes the poses whose assets arrived, again when the request, the
		// component's assets or an asset object (a reload) changed, then where the attachments are drawn; with rest poses,
		// also the rest poses of skeletons that arrived or changed. Live graphs that are not paused advance by `deltaTime`
		// (the frame's time; at most c_MaxLiveStep). Once per frame, before rendering.
		void Update(float deltaTime = 0.0f);
		// What animators without a request show (with RestPoses): their skeleton's rest pose, or the first frame of what they
		// play on start. A change looks at every animator again, once; poses already computed for the other choice are let go
		// as their animators leave them.
		void SetEditPose(AnimationEditPose pose);
		AnimationEditPose GetEditPose() const { return m_Specification.EditPose; }
		// Whether an animator waits for its skeleton (or clip) to show its edit pose (thumbnails wait for it like for their
		// meshes).
		bool HasWaitingRestPoses() const { return m_WaitingRestPoses > 0 || !m_DirtyAnimators.empty(); }
		// Whether a live graph plays (not paused): its pose changes every frame, so the editor keeps drawing at its busy rate.
		bool IsAnimating() const;
		const AnimationPreviewStats& GetStats() const { return m_Stats; }
		// `outRequestInvalid`: a failure because the request names what the animator does not have (a state its controller
		// lacks), rather than because an asset did not load.
		Status GetStatus(Entity animator, std::string* outError = nullptr, bool* outRequestInvalid = nullptr) const;
		// The states of a controller as a list for messages ("Idle, Run").
		static std::string DescribeStates(const AnimationController& controller);

		bool GetPose(entt::entity animator, SkeletonPose& outPose) const override;
		uint64_t GetPosesVersion() const override { return m_PosesVersion; }
		bool ReportVisible(entt::entity) override { return false; } // Previews show the pose of their time
		// The mesh renderers of the posed animators' attachments, and of what is under them, at the attachments' joints: each
		// moved by the change from where the scene has its attachment to the animator's world transform times the joint's pose.
		std::span<const RenderTransform> GetRenderTransforms() const override { return m_RenderTransforms; }
		uint64_t GetRenderTransformsVersion() const override { return m_RenderTransformsVersion; }
	private:
		// A live request's running graph.
		struct LiveGraph
		{
			Scope<AnimationGraphInstance> Instance;
			RootMotionSetup RootMotion; // The instance reads it while the animator applies root motion
			bool AppliesRootMotion = false;
			std::vector<JointPose> Local;
			// The values the instance was given (the request's, as of the latest pose; triggers as the graph left them, so one
			// given again after the graph consumed it fires again).
			std::vector<AnimationPreviewParameter> Applied;
		};

		struct Entry
		{
			Request Asked;
			Status State = Status::Waiting;
			std::string Error;
			bool RequestInvalid = false; // The failure is the request's (GetStatus)
			bool Dirty = true;
			// A live request plays from its time again (a new request, other component settings); SetParameters keeps it going.
			bool Restart = true;
			bool Paused = false;
			float PendingTime = 0.0f; // Live: Update's and Step's time not played yet
			Scope<LiveGraph> Live;
			// What the pose was computed from: the component's assets and settings, and the asset objects.
			AssetHandle Skeleton = UUID::Null();
			AssetHandle Controller = UUID::Null();
			AssetHandle ComponentClip = UUID::Null();
			bool Loop = true;
			bool RootMotion = false;
			float Scale = 1.0f; // The entity's in the world: graphs play at the pace of a character of its size
			std::vector<std::weak_ptr<const Asset>> Objects;
			std::vector<glm::mat4> Pose;
			uint64_t Version = 0;
		};

		// What an animator without a request shows, shared by every animator with the same key: its skeleton's rest pose
		// (Controller and Clip null), or with the clip-start edit pose the first frame of what it plays on start (its
		// controller, else its clip; root motion changes how the root joint is posed).
		struct EditPoseKey
		{
			AssetHandle Skeleton = UUID::Null();
			AssetHandle Controller = UUID::Null();
			AssetHandle Clip = UUID::Null();
			bool RootMotion = false;
			bool operator==(const EditPoseKey&) const = default;
		};
		struct EditPoseKeyHash
		{
			size_t operator()(const EditPoseKey& key) const;
		};

		struct RestPose
		{
			enum class State : uint8_t
			{
				Waiting, // Its assets are loading (a pose computed before may show meanwhile)
				Ready,
				Failed   // Its skeleton did not load
			};
			State Status = State::Waiting;
			std::vector<glm::mat4> Model; // Kept while the assets are evicted: data, not held assets
			uint64_t Version = 0;         // 0 until computed
			// The assets it was computed from and their AssetSourceRevisions::Loaded: a reimport of any poses it again.
			std::vector<std::pair<AssetHandle, uint64_t>> Sources;
			// The skeleton's joint names, for attachments, when the pose came from a clip (rest poses place none: the importer
			// put attachments at the rest pose already).
			std::vector<std::string> ClipJoints;
			uint32_t Animators = 0;       // Animators that show it
		};

		// The scene's AnimatorComponent signals (added, changed, removing): the animator is looked at in the next update.
		void OnAnimatorChanged(entt::registry& registry, entt::entity entity);
		// Attachments and mesh renderers added, changed or removing: where attachments are drawn may change.
		void OnAttachmentsChanged(entt::registry& registry, entt::entity entity);
		void UpdateRestPoses(AssetManagerBase& manager);
		EditPoseKey MakeEditPoseKey(const AnimatorComponent& component) const;
		void ExamineAnimator(entt::entity handle);
		void SetRestPoseState(RestPose& pose, RestPose::State state);
		// A pose whose skeleton did not load (or could not be evaluated), with the sources a change of which tries again.
		void FailRestPose(RestPose& pose, std::vector<std::pair<AssetHandle, uint64_t>> sources);
		void ReleaseRestPose(const EditPoseKey& key);
		void UpdateEntry(AssetManagerBase* manager, entt::entity handle, Entry& entry);
		// UpdateEntry for an animator whose controller is a graph that compiles (`objects`: the skeleton and the controller).
		void UpdateGraphEntry(AssetManagerBase& manager, const AnimatorComponent& component, Entry& entry, const Ref<const Skeleton>& skeleton,
			const AnimationController& controller, std::vector<std::weak_ptr<const Asset>> objects);
		// Plays a new (valid) instance from its start for the request's time in c_GraphStep steps, with the request's values.
		void PlayGraphFromStart(AnimationGraphInstance& instance, const Entry& entry, std::vector<JointPose>& local);
		// Updates the instance by `deltaTime` and runs both task stages into `local` (probes miss).
		void StepGraph(AnimationGraphInstance& instance, float deltaTime, float scale, std::vector<JointPose>& local);
		void Fail(Entry& entry, std::string error, bool requestInvalid = false);
		// Where an attachment is drawn: its animator's world transform times its joint's pose, while the animator is posed.
		std::optional<glm::mat4> GetAttachmentWorld(Entity entity, const AttachToJointComponent& attachment) const;
		// Computes the render transforms again (GetRenderTransforms) when what they follow changed; a new list gets a new
		// version.
		void UpdateRenderTransforms();
	private:
		Scene& m_Scene;
		AnimationPreviewSpecification m_Specification;
		bool m_Registered = false;
		std::unordered_map<entt::entity, Entry> m_Entries;
		uint64_t m_PosesVersion = 1;
		uint64_t m_NextVersion = 1;
		std::vector<JointPose> m_Scratch;
		PoseBufferPool m_GraphPool;
		std::vector<RenderTransform> m_RenderTransforms;
		uint64_t m_RenderTransformsVersion = 1;
		// What the render transforms were computed from (UpdateRenderTransforms).
		uint64_t m_RequestsRevision = 1;
		uint64_t m_AttachmentsRevision = 1;
		struct RenderInputs
		{
			uint64_t Poses = 0;
			uint64_t Transforms = 0;
			uint64_t Hierarchy = 0;
			uint64_t Requests = 0;
			uint64_t Attachments = 0;
			bool operator==(const RenderInputs&) const = default;
		};
		RenderInputs m_RenderInputs;

		// Edit poses (AnimationPreviewSpecification::RestPoses).
		std::unordered_map<EditPoseKey, RestPose, EditPoseKeyHash> m_RestPoses;
		std::unordered_map<entt::entity, EditPoseKey> m_RestAnimators; // Animator -> the pose it shows
		std::vector<entt::entity> m_DirtyAnimators;
		uint32_t m_WaitingRestPoses = 0;
		uint64_t m_ContentVersion = 0; // Of the asset manager when the skeletons' sources were last checked
		std::vector<AssetHandle> m_ContentChanges;
		std::vector<entt::connection> m_Connections;
		AnimationPreviewStats m_Stats;
	};

}
