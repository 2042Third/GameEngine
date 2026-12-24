#pragma once

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationController.h"
#include "Strata/Animation/AnimatorInstance.h"
#include "Strata/Animation/FacingWatch.h"
#include "Strata/Animation/Graph/AnimationGraphBinding.h"
#include "Strata/Animation/Graph/AnimationGraphDebug.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/PoseTask.h"
#include "Strata/Animation/Graph/SampledEvents.h"
#include "Strata/Animation/RootMotion.h"
#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/Base.h"
#include "Strata/Core/Timestep.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/Scene/SceneSystem.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Strata
{

	class Scene;
	class Skeleton;
	struct AnimatorComponent;
	struct AttachToJointComponent;

	// A parameter of an animator's controller and its value (bools and triggers: 0 or 1).
	struct AnimatorParameterValue
	{
		std::string Name;
		AnimationParameterType Type = AnimationParameterType::Float;
		float Value = 0.0f;
	};

	struct AnimationSystemStats
	{
		uint32_t Animators = 0;        // AnimatorComponents the system follows
		uint32_t ActiveAnimators = 0;  // Of entities active in the hierarchy, at the latest update
		uint32_t Advanced = 0;         // Animators whose time advanced in the latest update
		uint32_t Evaluated = 0;        // Poses computed in the latest update
		uint32_t Culled = 0;           // WhenVisible animators the latest update advanced without computing their pose
		// Poses computed while the scene was paused, of animators a renderer reported with a pose older than their time
		// (OnPausedUpdate), since the scene started.
		uint64_t PausedEvaluations = 0;
		// Animators whose reach (published while WhenVisible) the latest update worked out: only those whose played states or
		// clips, clip assets, culling mode or root motion setting changed.
		uint32_t ReachUpdates = 0;
		uint32_t Waiting = 0;          // Active animators that waited for assets (skeleton, controller, clips) in the latest update
		uint32_t AssetSets = 0;        // Distinct skeleton, controller and clip combinations
		uint32_t Attachments = 0;      // AttachToJointComponents the latest update moved
		uint64_t EventsDispatched = 0; // Animation events since the scene started (each counted once, whatever the listeners)
		uint32_t Graphs = 0;           // Active animators playing an animation graph (version 2 controllers), at the latest update
		uint32_t PostPhysics = 0;      // Graph animators whose pose the latest update finished after physics (OnLateUpdate)
		uint32_t Probes = 0;           // Probes graph nodes asked for that the latest update cast (IPhysicsQueries::Raycast)
	};

	// Plays the animators of a running scene: the built-in "Animation" scene system (Play mode only). It updates after the
	// scripts (which set parameters and play states in their OnUpdate) and before physics (root motion moves bodies and
	// characters before the step), in OnUpdate:
	//  1. Animators: every entity with an AnimatorComponent that is active in the hierarchy has an AnimatorInstance (created
	//     when the scene starts or the component is added; reset when the entity is deactivated, started again on
	//     activation with PlayOnStart). Animators with the same skeleton, controller and clip share an asset set: the assets
	//     are requested once per update for all of them, and clip bindings are made once per skeleton and clip.
	//  2. Evaluation, on the job system (JobSystem::ParallelFor over every animator; the jobs read the registry and the asset
	//     sets and write only their own animator's record): an animator whose activity, assets and played clip are as they
	//     were advances its time and state machine (AnimatorInstance::Advance) and computes its pose (Evaluate) right there;
	//     the others (activated, deactivated, given other assets or a clip to play) are brought up to date on the main
	//     thread and then stepped on the job system too. A WhenVisible animator computes its pose only when a renderer drew
	//     a mesh it skins since the previous update (ReportVisible) or when it has none yet; time, transitions, events and
	//     root motion go on while it is unseen. Results do not depend on the number of threads.
	//  3. On the main thread, animator by animator: root motion moves the entity (ApplyRootMotion), the poses' versions
	//     change, attachments (AttachToJointComponent) are placed at their joints, and the events the playheads passed are
	//     dispatched to the listeners (IAnimationEventSource; the scripts' OnAnimationEvent), each animator's in order.
	// Poses are model-space joint transforms (relative to the animator's entity) that renderers read through
	// ISkinningPoses; joints are not entities, so animating adds no transform changes to the scene except root motion and
	// attachments. The system offers ISkinningPoses, IAnimatorControl and IAnimationEventSource while it exists. Main thread
	// only.
	//
	// Animators whose controller is an animation graph (version 2) that compiles play it beside the others, through the same
	// steps: their asset set also holds the graph's resources (loaded by handle, of a type the graph's registry accepts) and
	// its binding to the skeleton, and the animator waits until all of them are in. Each has an AnimationGraphInstance, made
	// on the main thread and made again when the set's graph, skeleton or resources change (a hot reload): the instance it
	// has plays on while the new graph's resources load, and the new one takes over its parameter values (those whose name
	// and type the new graph has), its root's time, its state machines' states and how far through them, and the events it
	// was receiving. In its job it updates the graph by the time step (scaled by
	// its speed; graphs do not play backwards), takes the root's root motion and its new events (SampledEventTracker:
	// immediate events and the start of duration and graph events, from the active branch and not ignored), and runs the
	// pre-physics tasks with the worker's pose pool. Graphs see the entity's world transform with its uniform scale (a
	// non-uniform one is taken as the mean of its factors, with one warning), so world-space hits and targets come into the
	// scaled model space of the pose. A graph whose tasks wait for physics (IK) is finished in OnLateUpdate: the post-physics
	// stage runs at the transform the frame draws the entity at (Scene::GetDrawnTransform: interpolated when the scene
	// interpolates), the probes its nodes asked for (in the world of the update's transform) are carried there with the
	// entity and cast on the main thread through IPhysicsQueries::Raycast (all of them, before the jobs; ignoring the nearest
	// character controller at or above the entity, else the entity's body), the post-physics tasks run on the job system, and
	// the pose and its attachments are published after them, so a frame never draws a pose the graph did not finish. A
	// WhenVisible graph that is not seen updates its nodes (time, events, root motion) but runs no tasks and casts no probes;
	// a paused frame that needs its pose runs the tasks its latest update recorded (no update: triggers and transitions wait
	// for the game to go on). The reach of a
	// graph animator is the union of the reaches of the clips its graph names. PlayOnStart, Loop and Clip are version 1's:
	// a graph runs while its animator is active. IAnimatorControl sets a graph's Float, Bool and Trigger parameters by name;
	// Play and CrossFade force a state of its state machines by name (AnimationGraphStates::Request: the graph's next
	// update starts the fade, Play cuts; a state several machines have is named "<machine id>/<state>"), also while the
	// graph loads (the request waits for its instance); PlayClip refuses graphs. The state queries answer for the graph's
	// first running root-graph state machine (AnimationGraphStates::GetCurrent), or as for an animator that plays no state.
	class AnimationSystem final : public SceneSystem, public ISkinningPoses, public IAnimatorControl, public IAnimationEventSource
	{
	public:
		// Animators per job of the evaluation.
		static constexpr uint32_t c_EvaluationBatchSize = 8;
		// The distinct events a graph animator's tracker follows at once (SampledEventTracker: new, continuing and ended ones;
		// more are dropped and counted). Each animator holds five lists of this many events, so it stays small: a character
		// receives a few footsteps, sounds and markers at a time, not the instance's whole buffer.
		static constexpr uint32_t c_GraphEventCapacity = 64;

		explicit AnimationSystem(Scene& scene);
		~AnimationSystem() override;

		AnimationSystem(const AnimationSystem&) = delete;
		AnimationSystem& operator=(const AnimationSystem&) = delete;

		// Creates the animators of the scene and starts those with PlayOnStart, before any script's OnCreate (which may
		// play states).
		void OnRuntimeStart() override;
		void OnRuntimeStop() override;
		void OnUpdate(Timestep timestep) override;
		// After physics: finishes the graph animators whose tasks wait for physics (their probes, the post-physics tasks, the
		// poses and the attachments). Nothing to do in scenes without such graphs.
		void OnLateUpdate(Timestep timestep) override;
		// While the scene is paused no time passes, but an animator that skipped its poses while unseen still shows an older
		// one: those a renderer reported since are posed at their time, so the paused frame shows what the game is at.
		void OnPausedUpdate() override;

		//////////////////////////////////////////////////////////////////////////
		// ISkinningPoses
		//////////////////////////////////////////////////////////////////////////

		bool GetPose(entt::entity animator, SkeletonPose& outPose) const override;
		uint64_t GetPosesVersion() const override { return m_PosesVersion; }
		bool ReportVisible(entt::entity animator) override;

		//////////////////////////////////////////////////////////////////////////
		// IAnimatorControl (see Scene/SceneServices.h)
		//////////////////////////////////////////////////////////////////////////

		bool Play(Entity animator, std::string_view state) override;
		bool PlayClip(Entity animator, AssetHandle clip) override;
		bool CrossFade(Entity animator, std::string_view state, float seconds) override;
		bool SetFloat(Entity animator, std::string_view parameter, float value) override;
		bool SetBool(Entity animator, std::string_view parameter, bool value) override;
		bool SetTrigger(Entity animator, std::string_view parameter) override;
		bool ResetTrigger(Entity animator, std::string_view parameter) override;
		bool SetVector(Entity animator, std::string_view parameter, const glm::vec3& value) override;
		bool SetID(Entity animator, std::string_view parameter, std::string_view id) override;
		bool SetTarget(Entity animator, std::string_view parameter, const glm::vec3& position, const glm::quat& rotation) override;
		bool SetJointTarget(Entity animator, std::string_view parameter, std::string_view joint, const glm::vec3& offsetPosition,
			const glm::quat& offsetRotation) override;
		bool ClearTarget(Entity animator, std::string_view parameter) override;
		bool SetSpeed(Entity animator, float speed) override;
		std::optional<std::string> GetCurrentState(Entity animator) override;
		float GetNormalizedTime(Entity animator) override;
		bool IsInTransition(Entity animator) override;
		// The state a cross-fade under way comes from (its name; empty for a clip played without one), or nothing while no
		// cross-fade runs: the Inspector shows "<from> -> <to>".
		std::optional<std::string> GetBlendSource(Entity animator) const;
		std::optional<glm::mat4> GetJointTransform(Entity animator, std::string_view joint) override;
		bool HasAnimator(Entity entity) override;

		//////////////////////////////////////////////////////////////////////////
		// IAnimationEventSource
		//////////////////////////////////////////////////////////////////////////

		AnimationEventListenerID AddAnimationEventListener(AnimationEventCallback callback) override;
		bool RemoveAnimationEventListener(AnimationEventListenerID id) override;

		// Moves an animator's entity by the root motion of an update (AnimatorComponent::ApplyRootMotion): the move, given in
		// the entity's own space, through its world transform (rotation and scale) into its parent's space, and the turn about
		// its own +Y axis, signaled through the transform contract. This is the one place root motion moves entities. An entity
		// with a character controller (ICharacterControl::AddCharacterMotion accepts it: an enabled, active controller) walks
		// the move in world space at its next fixed step instead, colliding as it walks, and only the turn is written.
		void ApplyRootMotion(Entity animator, const RootMotionDelta& delta);

		//////////////////////////////////////////////////////////////////////////
		// Inspection (editor, tests)
		//////////////////////////////////////////////////////////////////////////

		// The playback of an animator (null for entities without an AnimatorComponent, or inactive ones).
		const AnimatorInstance* FindInstance(Entity animator) const;
		// The graph an animator plays (null for animators without a graph controller, inactive ones and while the graph's
		// assets load): its definition, parameters, active nodes and the latest update's events.
		const AnimationGraphInstance* FindGraphInstance(Entity animator) const;
		// The parameters of the animator's controller with their values; empty without a controller. Graphs: their Float, Bool
		// and Trigger parameters (FindGraphInstance has every type).
		std::vector<AnimatorParameterValue> GetParameters(Entity animator) const;
		AnimationSystemStats GetStats() const;
		// Updates since the scene started (what snapshots record as their update).
		uint64_t GetUpdateIndex() const { return m_UpdateIndex; }

		//////////////////////////////////////////////////////////////////////////
		// Graph debugging (the editor's graph debugger, animation.debug and animation.record; main thread)
		//////////////////////////////////////////////////////////////////////////

		// Whether a graph animator is snapshotted at the end of each update (AnimationGraphSnapshot: in the update's job, or
		// after the post-physics stage when its tasks wait for physics; paused frames add none) and its tasks timed. Off by
		// default: animators nobody debugs or records cost nothing more. False for entities without an animator.
		bool SetGraphDebugging(Entity animator, bool debugging);
		bool IsGraphDebugging(Entity animator) const;
		// The snapshot of the latest update of an animator debugged or recorded (null before its first update since, and while
		// the animator is inactive or plays no graph).
		const AnimationGraphSnapshot* FindGraphSnapshot(Entity animator) const;
		// The controllers whose clips to the side cannot show (FacingWatch): an animator that plays one walked for a while without
		// ever stepping aside or back, and none that plays it did. Known for graphs with parameters that fill themselves.
		std::vector<AssetHandle> FindAlwaysFacing() const;
		// Snapshots what a graph animator's latest update left, now (between updates): for questions asked once. Task times
		// are 0 unless the animator is debugged. False for animators without a running graph.
		bool CaptureGraphSnapshot(Entity animator, AnimationGraphSnapshot& outSnapshot);
		// Records a graph animator's updates into a ring of `capacity` (AnimationGraphRecording; fewer for graphs whose updates
		// would take more than its c_MaxBytes; restarted when its graph is made again, a hot reload; stopped when the
		// controller no longer is a graph). An animator recording already starts a new recording. Null for animators without
		// a graph (or whose graph is still loading). The recording is shared: it stays readable after it stops and after the
		// scene.
		Ref<AnimationGraphRecording> StartGraphRecording(Entity animator, uint32_t capacity = AnimationGraphRecording::c_DefaultCapacity);
		// Stops an animator's recording and returns it (null when it was not recording).
		Ref<AnimationGraphRecording> StopGraphRecording(Entity animator);
		Ref<AnimationGraphRecording> FindGraphRecording(Entity animator) const;
		// Sets a graph parameter of any type by name (the debugger's live values; IAnimatorControl covers Float, Bool and
		// Trigger). False for animators without a graph controller, a parameter the graph lacks or of another type, and values
		// the type refuses; kept, like IAnimatorControl's, while the graph instance is being made.
		bool SetGraphParameterValue(Entity animator, std::string_view name, GraphParameterType type, const GraphParameterValue& value);
	private:
		static constexpr uint32_t c_NoSet = ~0u;

		// The assets animators with the same skeleton, controller and clip share. Held while animators use them (they request
		// them every update anyway), so pointers stay valid between updates for commands and queries.
		struct AssetSet
		{
			AssetHandle SkeletonHandle = UUID::Null();
			AssetHandle ControllerHandle = UUID::Null();
			AssetHandle ClipHandle = UUID::Null();
			uint32_t Users = 0;
			uint64_t ResolvedUpdate = ~0ull; // The update the assets were last requested in (none yet)

			Ref<Skeleton> SkeletonAsset;
			uint64_t SkeletonId = 0;     // Changes with the skeleton object (bindings follow it)
			// Of SkeletonAsset. Shared: graph tasks recorded in one stage keep a pointer to it until the next, while m_Sets may
			// grow (and move its sets) in between.
			Ref<const RootMotionSetup> RootMotion;
			Ref<AnimationController> Controller;
			uint64_t ControllerId = 0;   // AnimatorAssets::ControllerId
			bool ControllerFailed = false; // A controller is set but will not load: the animator plays Clip
			// Per controller state (or the one clip of the simple mode): the clip and its binding to the skeleton.
			std::vector<AssetHandle> ClipHandles;
			std::vector<Ref<AnimationClip>> Clips;
			std::vector<AnimationClipBinding> Bindings;
			std::vector<AnimationReach> Reaches; // With the bindings
			std::vector<AnimatorClip> StateClips;
			// Changes whenever StateClips may name other clips or reaches (assets that arrived, went or were bound again).
			uint32_t ReachVersion = 0;
			bool ClipsLoading = false;
			bool Reported = false; // A failed asset was reported (once per set)

			// A graph controller (version 2) that compiles: its definition, the resources its nodes name (loaded, in the
			// definition's order; null where one is missing or of a type the graph's registry does not accept), its binding to
			// the skeleton and where its clips take the joints (without and with root motion). GraphVersion changes whenever
			// one of them does: instances made for another version are made again.
			Ref<const AnimationGraphDefinition> Graph;
			std::vector<Ref<Asset>> GraphResources;
			Ref<const AnimationGraphBinding> GraphBinding;
			uint64_t GraphVersion = 0;
			bool GraphResourcesLoading = false;
			AnimatorReach GraphReach;
			AnimatorReach GraphRootMotionReach;
		};

		// A parameter value given before the animator's graph instance exists (its controller or graph assets load), applied
		// when it is made; hot reloads carry the instance's values over the same way.
		struct GraphParameterSetting
		{
			std::string Name;
			GraphParameterType Type = GraphParameterType::Float;
			GraphParameterValue Value;
			bool FromGame = true; // The game set it (GraphPlayback::FromGame), and
			bool Filled = false;  // else whether the parameter filled itself with it
		};

		// Where an animator without a character controller above it was: its motion, for parameters that fill themselves.
		struct MotionEstimate
		{
			glm::vec3 Position = glm::vec3(0.0f);
			glm::vec3 Moved = glm::vec3(0.0f); // Since the latest value, in Elapsed seconds
			float Elapsed = 0.0f;
			bool HasPosition = false;
		};

		// An animator's running graph.
		struct GraphPlayback
		{
			Scope<AnimationGraphInstance> Instance;
			uint64_t Version = 0; // AssetSet::GraphVersion it was made for
			// The root motion setup of the skeleton the instance was made with (its set's, shared: tasks waiting for physics keep
			// a valid pointer, also while a reload makes the set's anew and this instance plays on until its successor is made).
			Ref<const RootMotionSetup> MotionSetup;
			SampledEventTracker Tracker { c_GraphEventCapacity };
			// The instance this one replaced (a hot reload): kept for the two updates after the swap, while the tracker holds
			// events taken over from it, whose names view its assets (SampledEventTracker::TakeOver).
			Scope<AnimationGraphInstance> Replaced;
			uint32_t ReplacedUpdates = 0; // Updates Replaced is still kept for
			std::vector<JointPose> Local; // The pose the tasks write (parent space, per joint of the skeleton)
			AnimationTransform WorldTransform; // The entity's at the update (with its uniform scale)
			AnimationTransform PostPhysicsTransform; // Where the frame draws it after the physics steps (OnLateUpdate)
			RootMotionDelta RootMotion;        // Of the latest update (with ApplyRootMotion)
			// The latest update's new events for the listeners (their names view the instance's assets; reserved once).
			std::vector<SampledEvent> NewEvents;
			bool PostPhysicsPending = false; // The latest update's tasks wait for OnLateUpdate
			uint64_t PostPhysicsUpdate = 0;  // The update whose pose OnLateUpdate finished last
			bool ScaleReported = false;      // A non-uniform scale was reported (once)
			// Which parameters the game set (one per parameter): those that fill themselves keep what it set.
			std::vector<uint8_t> FromGame;
			MotionEstimate Motion;
			FacingWatch Facing;       // Of how it moved since the graph started
			float Unwatched = 0.0f;   // Seconds since Facing was told
		};

		// An animator's debugging (SetGraphDebugging, StartGraphRecording), made when asked for and dropped when neither is on.
		struct GraphDebugState
		{
			// A recording ends with its animator (removed, or the scene stopped): whoever holds it sees it is no longer active.
			~GraphDebugState()
			{
				if (Recording)
					Recording->SetActive(false);
			}

			bool Debugging = false;
			Ref<AnimationGraphRecording> Recording; // While recording
			AnimationGraphSnapshot Snapshot;        // Of the latest update (HasSnapshot)
			bool HasSnapshot = false;
			bool PostPhysicsPending = false;        // The snapshot waits for the post-physics stage to be complete
		};

		// The rarely used part of an animator's record (AnimatorRecord::Extras): made when one of its fields is given, dropped
		// when none is left (DropEmptyExtras).
		struct RecordExtras
		{
			// Graph controllers: the parameter values given before the graph instance was made, applied when it is.
			std::vector<GraphParameterSetting> PendingGraphParameters;
			// A state Play or CrossFade forced before the graph instance was made (applied when it is).
			std::optional<std::string> PendingGraphState;
			float PendingGraphFade = 0.0f;
			Scope<GraphDebugState> Debug; // While debugged or recorded

			// The clip a script played directly (AnimatorRecord::PlayedClipHandle), once loaded, with its binding to the skeleton
			// and its reach (bound again when the skeleton object changes). Here, the playback's pointers to them stay valid while
			// the records move.
			Ref<AnimationClip> PlayedClip;
			AnimationClipBinding PlayedBinding;
			AnimationReach PlayedReach;
			uint64_t PlayedBindingSkeletonId = 0;

			bool IsEmpty() const { return PendingGraphParameters.empty() && !PendingGraphState && !Debug && !PlayedClip; }
		};

		// What evaluation jobs use per worker.
		struct EvaluationScratch
		{
			std::vector<JointPose> Joints;
			PoseBufferPool Pool;
		};

		// What an update does with an animator.
		enum class RecordUpdate : uint8_t
		{
			None = 0, // Inactive (or removed): nothing
			Waiting,  // Its assets are loading
			Sync,     // Activity, assets or a played clip changed: the main thread brings the record up to date first
			Step      // Advances (and poses)
		};

		struct AnimatorRecord
		{
			entt::entity Handle = entt::null;
			UUID ID = UUID::Null(); // The entity's (what SkinComponents and AttachToJointComponents name)
			bool Removed = false; // The component went away (the record leaves at the next CompactRecords)
			uint32_t Set = c_NoSet;
			// Graph controllers: the graph it plays (made once its set's graph assets are in). Beside the fields every update
			// reads, so animators without a graph pay no other cache line for asking.
			Scope<GraphPlayback> Graph;
			AnimatorInstance Instance;
			bool Active = false;
			std::vector<glm::mat4> Pose; // Model space, per joint of the skeleton
			uint64_t PoseVersion = 0;    // 0: no pose; changes with the pose and with the reach
			// Its time advanced since its pose was computed (a WhenVisible animator unseen): the pose is older than the time.
			bool PoseStale = false;
			uint64_t SeenUpdate = 0;     // The update before which a renderer last drew a mesh it skins
			uint64_t AttachedUpdate = 0; // The update that last placed an attachment of it
			// Published with the pose while the animator may skip poses (SkeletonPose::Reach): where its clips take the joints.
			AABB Reach;
			float ReachScale = 0.0f;
			// What Reach was worked out from (ReachKnown): StepRecord works it out again only when what plays, the set's clips
			// or the settings it depends on changed. A sync of the record forgets it (another set, or a played clip bound again).
			uint32_t ReachPlayRevision = 0; // AnimatorInstance::GetPlayRevision
			uint32_t ReachSetVersion = 0;   // AssetSet::ReachVersion

			// A clip a script played directly, resolved every update (the clip, once loaded, is in Extras).
			AssetHandle PlayedClipHandle = UUID::Null();
			bool PlayedClipLoading = false;

			// The update's work (written by the evaluation jobs).
			RecordUpdate Update = RecordUpdate::None;
			AnimatorSettings Settings;
			bool MayCull = false;      // WhenVisible: it publishes its reach
			bool Evaluate = false;
			bool Evaluated = false;
			bool ReachChanged = false;
			bool ReachComputed = false; // This update worked the reach out (AnimationSystemStats::ReachUpdates)
			bool ReachKnown = false;    // ReachPlayRevision, ReachSetVersion, ReachMayCull and ReachRootMotion hold
			bool ReachMayCull = false;
			bool ReachRootMotion = false;
			std::vector<AnimatorFiredEvent> Events;

			// What few animators have (null while none of it is there: graph values and states waiting for an instance,
			// debugging, a clip played directly): kept out of the record, which every update walks twice, so that its size stays
			// what the walks over thousands of unseen animators can afford (Perf.Animation.CulledAnimators10k).
			Scope<RecordExtras> Extras;
		};

		// What an attachment was last given: the local transform aimed at and the values written for it.
		struct AttachmentState
		{
			bool Valid = false;
			glm::mat4 Local = glm::mat4(1.0f);
			glm::vec3 Translation = glm::vec3(0.0f);
			glm::quat Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			glm::vec3 Scale = glm::vec3(1.0f);
		};

		struct EventListener
		{
			AnimationEventListenerID ID = 0;
			AnimationEventCallback Callback;
			bool Removed = false;
		};

		struct PendingEvent
		{
			entt::entity Animator = entt::null;
			UUID AnimatorID = UUID::Null();
			std::string Name;
			std::string State;
			float Time = 0.0f;
		};

		void OnAnimatorAdded(entt::registry& registry, entt::entity handle);
		void OnAnimatorRemoved(entt::registry& registry, entt::entity handle);
		void OnAttachmentRemoved(entt::registry& registry, entt::entity handle);
		// SkinComponents created or signaled (read at the next update, ReadPendingSkins), and destroyed: the animators they name
		// (m_SkinUsers).
		void OnSkinChanged(entt::registry& registry, entt::entity handle);
		void OnSkinRemoved(entt::registry& registry, entt::entity handle);
		void ReadPendingSkins();
		void CountSkinUser(entt::entity skin, UUID animator);
		// Whether a SkinComponent names the animator: a renderer can then see it by a mesh (WhenVisible).
		bool HasSkinUsers(UUID animator) const;
		void AddRecord(entt::entity handle);
		// Drops the records of removed animators (AnimatorRecord::Removed) in one pass that keeps the others' order.
		void CompactRecords();
		AnimatorRecord* FindRecord(entt::entity handle);
		const AnimatorRecord* FindRecord(entt::entity handle) const;

		uint32_t AcquireSet(AssetHandle skeleton, AssetHandle controller, AssetHandle clip);
		void ReleaseSet(uint32_t set);
		// Requests the set's assets (once per update) and rebuilds what depends on objects that changed.
		void ResolveSet(AssetSet& set);
		// The played clip of a record against its set's skeleton.
		void ResolvePlayedClip(AnimatorRecord& record, const AssetSet& set);
		AnimatorAssets MakeAssets(const AnimatorRecord& record) const;
		// The assets for a command between updates: the set is resolved first if no update did (an animator a script added
		// or played before the first update), so commands are checked against the loaded controller.
		AnimatorAssets CommandAssets(AnimatorRecord& record);
		// Matches the record to its component: activity, asset set, start. False while the animator is inactive.
		bool SyncRecord(AnimatorRecord& record, const AnimatorComponent& component, bool active);
		// On the job system: what the update does with the record (preparing its step when it can take one). Reads the
		// registry and the asset sets only.
		RecordUpdate ClassifyRecord(AnimatorRecord& record, const entt::registry& registry) const;
		// The settings and work of a step from the component.
		void PrepareStep(AnimatorRecord& record, const AnimatorComponent& component) const;
		// Advances the animator and computes its pose when it is to (thread-safe across records).
		void StepRecord(AnimatorRecord& record, float deltaTime, EvaluationScratch& scratch) const;
		// StepRecord for a graph: updates it and runs its pre-physics tasks (when it poses).
		void StepGraph(AnimatorRecord& record, float deltaTime, EvaluationScratch& scratch) const;
		// The debugged record's snapshot of the update just done, added to its recording unless the post-physics stage is
		// still to run (thread-safe across records).
		void CaptureDebugSnapshot(AnimatorRecord& record, float deltaTime, bool posed) const;
		// Adds the snapshot to the record's recording once the update is complete.
		void FinishDebugSnapshot(AnimatorRecord& record) const;
		// Times the record's graph tasks while it is debugged or recorded; drops the state when neither is on.
		void UpdateDebugState(AnimatorRecord& record);
		// The record's extras, made when it has none.
		static RecordExtras& GetExtras(AnimatorRecord& record);
		// Forgets what waits for a graph instance (parameter values and a state); the extras go when nothing else is left.
		static void ClearPendingGraph(AnimatorRecord& record);
		// Forgets the clip played directly (its handle and, in the extras, the clip and its binding).
		static void ClearPlayedClip(AnimatorRecord& record);
		static void DropEmptyExtras(AnimatorRecord& record);
		// Whether a record whose set's graph is being made again (its resources or binding are on their way) keeps stepping
		// the instance it has meanwhile: one is running, and the set's other assets are in.
		bool KeepsPlayingGraph(const AnimatorRecord& record) const;
		bool IsReady(const AnimatorRecord& record) const;
		// Resolves a set's graph: its resources, binding and reaches (ResolveSet; main thread). True when any of them changed.
		bool ResolveGraph(AssetSet& set, bool rebuild, std::vector<std::string>& failures);
		// Makes the record's graph instance for its set (or drops it when the set has no graph), keeping parameter values.
		void PrepareGraph(AnimatorRecord& record, const AssetSet& set);
		// Sets a graph parameter by name: on the instance, or kept until it is made. False for a parameter the graph lacks,
		// of another type, or a value the type refuses.
		bool SetGraphParameter(AnimatorRecord& record, const AssetSet& set, std::string_view name, GraphParameterType type, const GraphParameterValue& value);
		// Keeps a value for the graph instance the record will have (replacing an earlier one for the name).
		void KeepGraphParameter(AnimatorRecord& record, std::string_view name, GraphParameterType type, const GraphParameterValue& value);
		// Play and CrossFade on a graph: forces the state on the instance, or keeps the request until it is made. False for a
		// state no state machine of the graph has (or several, unqualified), one whose machine does not run, or a bad fade.
		bool RequestGraphState(AnimatorRecord& record, const AssetSet& set, std::string_view state, float fadeSeconds);
		// IAnimatorControl's parameter setters: a graph's parameter of the type, else the state machine's (the callable, taking
		// the AnimatorInstance and its AnimatorAssets). A template, not a std::function: scripts set parameters every frame,
		// and a lambda with its captures would not fit libstdc++'s and libc++'s small buffer (a heap allocation per call).
		template<typename SetStateMachineParameter>
		bool SetControllerParameter(Entity animator, std::string_view name, GraphParameterType type, const GraphParameterValue& value,
			const SetStateMachineParameter& setStateMachineParameter);
		// Casts the probes the record's graph asked for (main thread) and returns how many.
		uint32_t CastProbes(AnimatorRecord& record, IPhysicsQueries* physics);
		// The nearest of the entity and those above it that has a character controller; invalid without one.
		Entity FindCharacter(Entity animator) const;
		// Gives the parameters that fill themselves (GraphParameterFill) the character's motion, but for those the game set.
		void FillGraphParameters(AnimatorRecord& record, float deltaTime);
		// The velocity over the ground (world space): the character controller's, else how the entity moved. Nothing before it
		// is known; a jump to another place is no motion.
		std::optional<glm::vec3> FindGroundVelocity(Entity animator, MotionEstimate& motion, float deltaTime) const;
		// The set of a record, or null.
		const AssetSet* FindSet(const AnimatorRecord& record) const { return record.Set != c_NoSet ? &m_Sets[record.Set] : nullptr; }
		// Which animators' attachments a PlaceAttachments call places: all whose pose is final (OnUpdate leaves those whose
		// pose waits for the post-physics stage, listing them in m_LateAttachments), or only those the Posed pass left whose
		// pose the post-physics stage just finished.
		enum class AttachmentPass : uint8_t
		{
			Posed = 0,
			PostPhysics
		};
		void PlaceAttachments(AttachmentPass pass = AttachmentPass::Posed);
		// Puts an attachment at its joint (Posed: unless its animator's pose waits for the post-physics stage; then it is
		// listed for the PostPhysics pass instead).
		void PlaceAttachment(entt::entity handle, const AttachToJointComponent& attachment, AttachmentPass pass);
		void DispatchEvents();
	private:
		Scene& m_Scene;
		std::vector<entt::scoped_connection> m_Connections;
		// In the order updates process them (and publish their results in): by entity when the scene starts, then in the
		// order animators were added. Removed ones stay, flagged, until CompactRecords, so the others never move.
		std::vector<AnimatorRecord> m_Records;
		std::unordered_map<entt::entity, uint32_t> m_RecordIndices; // Of the records not removed
		uint32_t m_RemovedRecords = 0; // Flagged records CompactRecords drops

		std::vector<AssetSet> m_Sets;
		std::vector<uint32_t> m_FreeSets;
		std::map<std::array<uint64_t, 3>, uint32_t> m_SetIndices; // By skeleton, controller and clip handle
		uint64_t m_NextObjectId = 1; // SkeletonId and ControllerId

		std::vector<uint32_t> m_SyncQueue; // Records the update's jobs left to the main thread
		std::vector<uint32_t> m_Work;      // Records stepped after the main thread synchronized them
		std::unordered_map<entt::entity, AttachmentState> m_Attachments;
		// The attachments the latest Posed pass left for the post-physics stage (the PostPhysics pass walks only these).
		std::vector<entt::entity> m_LateAttachments;
		// The animators SkinComponents name, while the scene runs: per skin entity the animator it counts for, per animator
		// how many name it.
		std::unordered_map<entt::entity, UUID> m_SkinAnimators;
		std::unordered_map<UUID, uint32_t> m_SkinUsers;
		std::vector<entt::entity> m_PendingSkins;
		std::vector<Ref<EventListener>> m_Listeners;
		AnimationEventListenerID m_NextListenerID = 1;
		std::vector<PendingEvent> m_PendingEvents;

		// Graph animators the latest update left for OnLateUpdate, and the scratch of the main thread's graph work (paused
		// poses).
		uint32_t m_PostPhysicsPending = 0;
		EvaluationScratch m_MainScratch;

		uint64_t m_UpdateIndex = 0;
		uint64_t m_PosesVersion = 1;
		uint64_t m_NextPoseVersion = 1;
		bool m_Running = false;
		AnimationSystemStats m_Stats;
	};

}
