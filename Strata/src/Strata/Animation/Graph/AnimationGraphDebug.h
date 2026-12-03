// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_Recording.h (the recording's
// ring of updates), Code/Engine/Animation/Debug/DebugView_Animation.cpp (what a debugger shows of an update)
#pragma once

#include "Strata/Animation/AnimationEventTypes.h"
#include "Strata/Animation/AnimationTypes.h"
#include "Strata/Animation/Graph/AnimationGraphTypes.h"
#include "Strata/Animation/Graph/GraphContext.h"
#include "Strata/Animation/Graph/PoseTask.h"
#include "Strata/Animation/Graph/SampledEvents.h"
#include "Strata/Animation/SyncTrack.h"
#include "Strata/Core/Base.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace Strata
{

	class AnimationGraphDefinition;
	class AnimationGraphInstance;

	// What a node of the graph did in a snapshot's update (by the definition's node index).
	struct AnimationGraphNodeDebug
	{
		bool Active = false; // The update updated it
		// The share of the graph's pose that came through it (pose and layer nodes; 0 when inactive): 1 at the root, divided by
		// the blends, transitions and layers below it, so that the shares of the clips of a blend tree add up to 1.
		float Weight = 0.0f;
		// Pose nodes: the fraction of the duration it is at after and before the update, the duration in seconds and where
		// that is on its sync track.
		float CurrentTime = 0.0f;
		float PreviousTime = 0.0f;
		float Duration = 0.0f;
		SyncTrackTime SyncTime;
		// Value nodes the update used: their value (in the member of their type; bools and triggers: Bool).
		bool HasValue = false;
		GraphParameterValue Value;
	};

	// A transition under way in a state machine.
	struct AnimationGraphTransitionDebug
	{
		int32_t Transition = -1; // The definition's index among the machine's transitions; -1 for a forced state (IAnimatorControl)
		int32_t Target = -1;     // The state it goes to
		float Progress = 0.0f;   // 0 to 1
		float Weight = 0.0f;     // The target's share of the blend
		float Duration = 0.0f;   // Seconds
	};

	// What a state machine was in after a snapshot's update.
	struct AnimationGraphMachineDebug
	{
		static constexpr uint32_t c_MaxTransitions = 8; // StateMachineNode::c_MaxTransitionChain

		GraphNodeIndex Node = c_NoGraphNode;
		int32_t ActiveState = -1; // -1: not started
		float ActiveStateElapsed = 0.0f; // Seconds since the active state started
		double ActiveStateNormalizedTime = 0.0;
		// The transitions under way, newest first (the active one, then the one it interrupted...).
		uint32_t TransitionCount = 0;
		std::array<AnimationGraphTransitionDebug, c_MaxTransitions> Transitions {};
		// Its states' shares of its pose: AnimationGraphSnapshot::StateWeights from FirstState, one per state.
		uint32_t FirstState = 0;
		uint32_t StateCount = 0;
	};

	// A pose task of a snapshot's update, as the task list recorded and ran it.
	struct AnimationGraphTaskDebug
	{
		const char* Name = ""; // The task type's (static text)
		GraphNodeIndex Node = c_NoGraphNode;
		PoseTaskStage Stage = PoseTaskStage::Any;       // When it may run
		PoseTaskStage ActualStage = PoseTaskStage::Any; // When it ran
		bool Complete = false;
		uint8_t DependencyCount = 0;
		std::array<PoseTaskIndex, PoseTask::c_MaxDependencies> Dependencies {};
		float Microseconds = 0.0f; // While the animator is debugged (the list is timed then)
	};

	// What the event tracker saw an event do in an update: received for the first time, still received, or no longer.
	enum class AnimationEventDebugStatus : uint8_t
	{
		Entered = 0,
		Continued,
		Exited
	};

	const char* AnimationEventDebugStatusToString(AnimationEventDebugStatus status);

	// An event of a snapshot's update with its name copied (names of sampled events view their assets, which a recording
	// outlives).
	struct AnimationGraphEventDebug
	{
		static constexpr size_t c_MaxNameLength = 47; // Longer names are cut

		AnimationEventDebugStatus Status = AnimationEventDebugStatus::Entered;
		AnimationID ID = c_NoAnimationID;
		std::array<char, c_MaxNameLength + 1> Name {};
		uint8_t NameLength = 0;
		GraphNodeIndex SourceNode = c_NoGraphNode;
		bool IsGraphEvent = false;
		GraphEventType GraphType = GraphEventType::Generic;
		AnimationEventType EventType = AnimationEventType::ID;
		FootPhase Foot = FootPhase::None;
		float Weight = 1.0f;
		float Duration = 0.0f;
		bool IsFromActiveBranch = true;
		bool IsIgnored = false;

		std::string_view GetName() const { return std::string_view(Name.data(), NameLength); }
	};

	// What the debugger knows of one update of a graph animator (Esoterica's debug view data), copied at the end of the
	// update: which nodes ran and their shares of the pose, the pose nodes' times, the values the value nodes computed, the
	// state machines' states and transitions, the parameters, the pose tasks with their execution times and the events.
	// Prepare sizes it for a definition (it allocates there and only there); Capture then copies an update into it without
	// allocating, so snapshots can be taken in the update's jobs and copied into a recording's ring.
	struct AnimationGraphSnapshot
	{
		static constexpr uint32_t c_MaxEvents = 64; // AnimationSystem::c_GraphEventCapacity: what the tracker follows at once

		// What the caller knows of the update.
		struct UpdateInfo
		{
			uint64_t Update = 0;        // The animation system's update count (AnimationSystem::GetUpdateIndex)
			float DeltaTime = 0.0f;     // The time the graph was updated by
			bool Posed = false;         // Its tasks ran (an unseen WhenVisible animator updates without posing)
			AnimationTransform WorldTransform;
		};

		Ref<const AnimationGraphDefinition> Definition;
		uint64_t Update = 0;
		uint32_t GraphUpdateID = 0;
		float DeltaTime = 0.0f;
		bool Posed = false;
		AnimationTransform WorldTransform;
		AnimationTransform RootMotion; // The root's root motion of the update
		// The definition's parameters, in its order, as the update began (AnimationGraphInstance::GetUpdateParameters: what
		// the update saw; a Trigger it consumed is still set here).
		std::vector<GraphParameterValue> Parameters;
		// Per parameter: 1 for a Trigger that was set as the update began and is no longer (a transition or a clip's reset
		// consumed it), else 0. Known only for instances that keep their update's parameters (debugged ones).
		std::vector<uint8_t> ConsumedTriggers;
		std::vector<AnimationGraphNodeDebug> Nodes;     // The definition's, in its order
		std::vector<AnimationGraphMachineDebug> Machines; // The definition's state machines, in its order
		std::vector<float> StateWeights;
		std::vector<AnimationGraphTaskDebug> Tasks;     // Sized by the definition's task capacity: TaskCount are used
		uint32_t TaskCount = 0;
		float TaskMicroseconds = 0.0f;                  // The tasks' times summed
		std::vector<AnimationGraphEventDebug> Events;   // c_MaxEvents: EventCount are used
		uint32_t EventCount = 0;
		uint32_t DroppedEvents = 0; // Events the snapshot or the tracker had no room for

		// Sizes the snapshot for a definition (allocates) and clears it.
		void Prepare(const Ref<const AnimationGraphDefinition>& definition);
		bool IsPreparedFor(const AnimationGraphDefinition& definition) const { return Definition.get() == &definition; }
		// Copies the state the instance's latest update left, and the events the tracker followed in it. Prepares first for
		// an instance of another definition (only then does it allocate).
		void Capture(AnimationGraphInstance& instance, const SampledEventTracker& tracker, const UpdateInfo& info);
		// Copies the task list again (after the post-physics stage ran the rest of it).
		void CaptureTasks(const AnimationGraphInstance& instance);
		// Copies another snapshot of the definition this one is prepared for into its storage without allocating, and
		// without touching the definition's reference count (recordings copy every update).
		void CopyFrom(const AnimationGraphSnapshot& other);
		// The bytes the snapshot holds (what a recording's slot of its definition costs).
		size_t GetMemoryBytes() const;

		std::span<const AnimationGraphTaskDebug> GetTasks() const { return std::span<const AnimationGraphTaskDebug>(Tasks.data(), TaskCount); }
		std::span<const AnimationGraphEventDebug> GetEvents() const { return std::span<const AnimationGraphEventDebug>(Events.data(), EventCount); }
		std::span<const float> GetStateWeights(const AnimationGraphMachineDebug& machine) const;
	private:
		// How Capture divides a node's share among its inputs.
		enum class WeightRule : uint8_t
		{
			Inputs = 0,   // Every pose and layer input in full (passing a pose on; selectors update only the chosen input)
			Blend1D,
			Blend2D,
			LayerBlend,
			StateMachine
		};

		void ResolveRules(const AnimationGraphInstance& instance);
		void CaptureMachines(const AnimationGraphInstance& instance);
		void ComputeWeights(const AnimationGraphInstance& instance);
		void AddWeight(const AnimationGraphInstance& instance, GraphNodeIndex node, float weight);
		void CaptureEvents(const SampledEventTracker& tracker);
	private:
		std::vector<WeightRule> m_Rules; // Per node, resolved from the first instance captured
		bool m_RulesResolved = false;
	};

	// The recorder's ring of snapshots of one animator (Esoterica's GraphRecording, without the node states its replay
	// restores): the last GetCapacity updates, oldest first, which a debugger scrubs and steps through. Every slot is
	// prepared for the definition when the recording (re)starts, so adding an update copies without allocating.
	// Threads: the animation system adds updates only inside its update's jobs (each recording belongs to one animator,
	// whose job alone writes it); everything else (Restart, SetActive, reading) happens on the main thread between the
	// system's updates, which is when the editor reads it, also after the game stopped.
	class AnimationGraphRecording
	{
	public:
		static constexpr uint32_t c_DefaultCapacity = 600; // Ten seconds at 60 updates per second
		static constexpr uint32_t c_MaxCapacity = 3600;
		// The most memory one recording's slots take: large graphs keep fewer updates (GetCapacityFor).
		static constexpr size_t c_MaxBytes = size_t(64) << 20;

		// The capacity a recording of `capacity` updates of a definition gets: 1 to c_MaxCapacity, and within c_MaxBytes.
		static uint32_t GetCapacityFor(const Ref<const AnimationGraphDefinition>& definition, uint32_t capacity);
		// What one update of a definition takes in a recording (a prepared snapshot's GetMemoryBytes).
		static size_t GetSlotBytes(const Ref<const AnimationGraphDefinition>& definition);

		// A recording of a definition's updates, GetCapacityFor(definition, capacity) of them.
		AnimationGraphRecording(const Ref<const AnimationGraphDefinition>& definition, uint32_t capacity);

		AnimationGraphRecording(const AnimationGraphRecording&) = delete;
		AnimationGraphRecording& operator=(const AnimationGraphRecording&) = delete;

		// Forgets what was recorded and prepares every slot for `definition` (the graph made again: a hot reload).
		void Restart(const Ref<const AnimationGraphDefinition>& definition);
		// Copies an update into the ring (the oldest goes when it is full). Snapshots of another definition are refused.
		bool Add(const AnimationGraphSnapshot& snapshot);

		const Ref<const AnimationGraphDefinition>& GetDefinition() const { return m_Definition; }
		uint32_t GetCapacity() const { return static_cast<uint32_t>(m_Slots.size()); }
		// The memory its slots hold.
		size_t GetMemoryBytes() const;
		uint32_t GetCount() const { return m_Count; }
		// Updates added since it (re)started, the ones the ring dropped included.
		uint64_t GetRecordedCount() const { return m_Recorded; }
		uint32_t GetRestartCount() const { return m_Restarts; }
		// An update by its place in the ring, 0 the oldest (index below GetCount()).
		const AnimationGraphSnapshot& Get(uint32_t index) const;

		// Whether the animation system still adds updates (AnimationSystem::StopGraphRecording ends it).
		bool IsActive() const { return m_Active; }
		void SetActive(bool active) { m_Active = active; }
	private:
		Ref<const AnimationGraphDefinition> m_Definition;
		std::vector<AnimationGraphSnapshot> m_Slots;
		uint32_t m_Next = 0;
		uint32_t m_Count = 0;
		uint64_t m_Recorded = 0;
		uint32_t m_Restarts = 0;
		bool m_Active = true;
	};

}
