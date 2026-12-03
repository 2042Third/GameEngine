// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_StateMachine.h,
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_State.h,
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Transition.h,
// Code/EngineTools/Animation/ToolsGraph/Nodes/Animation_ToolsGraphNode_StateMachine.cpp,
// Code/EngineTools/Animation/ToolsGraph/Nodes/Animation_ToolsGraphNode_Transition.h
#pragma once

#include "Strata/Animation/AnimationBlender.h"
#include "Strata/Animation/Graph/BoneMaskTask.h"
#include "Strata/Animation/Graph/Easing.h"
#include "Strata/Animation/Graph/GraphContext.h"
#include "Strata/Animation/Graph/GraphNode.h"
#include "Strata/Animation/Graph/PoseTask.h"
#include "Strata/Core/Base.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class AnimationGraphInstance;
	class AnimationNodeRegistry;
	class ClipReferenceNode;
	class ParameterConditionsNode;
	class StateMachineNode;
	class TriggerParameterNode;
	struct AnimationStateDefinition;
	struct AnimationTransitionDefinition;

	// How a transition starts its target and keeps it in step with its source (Esoterica's TransitionToolsNode::TimeMatchMode,
	// which sets the runtime's TransitionOptions).
	enum class TransitionTimeMatch : uint8_t
	{
		None = 0,                               // The target starts at its start (or at TimeOffset sync events)
		Synchronized,                           // Source and target move through blended sync time: feet keep their phase
		MatchSourceSyncEventIndex,              // The target starts at the source's current sync event (its start)
		MatchSourceSyncEventPercentage,         // ... at its first sync event, as far through it as the source is through its
		MatchSourceSyncEventIndexAndPercentage, // ... at the source's sync time
		MatchSyncEventID,                       // ... at the first sync event with the source's event's id (or TargetSyncID's)
		MatchClosestSyncEventID,                // ... at the closest such event
		MatchSyncEventIDAndPercentage,
		MatchClosestSyncEventIDAndPercentage,
		MatchTimeInSeconds,                     // ... at the source's time in seconds (plus TimeOffset seconds)
		OffsetTimeInSeconds                     // ... TimeOffset seconds in, also 0 (no time passes for it in that update)
	};

	// A state of a StateMachineNode (Esoterica's StateNode): it plays its graph's Pose result, emits the state's events (entry,
	// execute, exit and timed ones, as graph events), counts its time and, in a layer, sets the layer's weights and mask. States
	// are not nodes of the instance's block: the machine owns them (they report the machine's node index).
	class StateMachineState final : public PoseNode
	{
	public:
		enum class TransitionState : uint8_t
		{
			None = 0,
			TransitioningIn,
			TransitioningOut
		};

		// How a timed event's time compares with the state's.
		enum class TimedComparison : uint8_t
		{
			LessThanEqual = 0,
			GreaterThanEqual
		};

		StateMachineState(const AnimationNodeInstantiation& machine, uint32_t index, const AnimationStateDefinition& state);

		const SyncTrack& GetSyncTrack() const override;
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;

		uint32_t GetIndex() const { return m_Index; }
		const std::string& GetName() const { return *m_Name; }
		bool IsOffState() const { return m_IsOffState; }
		PoseNode* GetChild() const { return m_Child; }
		BoolValueNode* GetEntryCondition() const { return m_EntryCondition; }
		// The events the state and its graph emitted in the last update (event conditions limited to the source state search it).
		SampledEventRange GetSampledEventRange() const { return m_EventRange; }
		// Seconds since the state started.
		float GetElapsedTime() const { return m_ElapsedTime; }
		// Loops of the state's pose plus the fraction through it (at least 0), after the last update and before it: version 1's
		// normalized time, which exit times compare with.
		double GetNormalizedTime() const { return m_NormalizedTime; }
		double GetPreviousNormalizedTime() const { return m_PreviousNormalizedTime; }
		// Whether the state's pose loops (its graph's Pose result plays one clip that loops).
		bool IsLooping() const;

		TransitionState GetTransitionState() const { return m_TransitionState; }
		bool IsTransitioning() const { return m_TransitionState != TransitionState::None; }
		void SetTransitionState(TransitionState state) { m_TransitionState = state; }
		void StartTransitionIn() { m_TransitionState = TransitionState::TransitioningIn; }
		// Enters the state again while it plays (it fades out in the machine's chain): its pose keeps its time, its elapsed
		// time restarts and it blends in (entry events) as a started state does.
		void Reenter();
		// Starts leaving the state: the events it emitted this update become inactive, and an instant transition (which gives
		// it no further update) emits its exit events now. Returns its event range, which may have grown.
		SampledEventRange StartTransitionOut(GraphContext& context, bool instant);
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		struct TimedEvent
		{
			AnimationID ID = c_NoAnimationID;
			std::string_view Name;
			float Time = 0.0f;
			TimedComparison Comparison = TimedComparison::GreaterThanEqual;
		};
		struct NamedEvent
		{
			AnimationID ID = c_NoAnimationID;
			std::string_view Name;
		};

		void SampleStateEvents(GraphContext& context);
		void AddGraphEvent(GraphContext& context, GraphEventType type, const NamedEvent& event);
		void UpdateLayerContext(GraphContext& context);
	private:
		uint32_t m_Index = 0;
		const std::string* m_Name = nullptr;
		PoseNode* m_Child = nullptr;
		const ClipReferenceNode* m_ChildClip = nullptr; // The child when it plays one clip (loop tracking)
		bool m_ChildPlaysBackwards = false;              // A Clip child of negative speed
		BoolValueNode* m_EntryCondition = nullptr;
		FloatValueNode* m_LayerWeight = nullptr;
		FloatValueNode* m_LayerRootMotionWeight = nullptr;
		BoneMaskValueNode* m_LayerBoneMask = nullptr;
		std::vector<NamedEvent> m_EntryEvents;
		std::vector<NamedEvent> m_ExecuteEvents;
		std::vector<NamedEvent> m_ExitEvents;
		std::vector<TimedEvent> m_TimedElapsedEvents;
		std::vector<TimedEvent> m_TimedRemainingEvents;
		bool m_IsOffState = false;
		bool m_UseElapsedTimeForTimedEvents = false;

		TransitionState m_TransitionState = TransitionState::None;
		SampledEventRange m_EventRange;
		float m_ElapsedTime = 0.0f;
		int64_t m_Loops = 0;
		double m_NormalizedTime = 0.0;
		double m_PreviousNormalizedTime = 0.0;
		bool m_IsFirstUpdate = false;
	};

	// A transition of a StateMachineNode (Esoterica's TransitionNode): blends from its source (the state being left, or a
	// transition it interrupts) to its target state over its duration, shaping the weight with an easing curve, starting and
	// moving the target as its time match says, blending root motion as its mode says and, with a start bone mask, blending
	// the masked joints in first. Its duration is the target's (so that StateCompleted conditions read the target).
	class StateMachineTransition final : public PoseNode
	{
	public:
		enum class SourceType : uint8_t
		{
			State = 0,
			Transition,
			CachedPose // The pose of what played when it started, frozen (Esoterica's cached-pose source)
		};

		// What a transition starts from: the source's result of this update (its task, root motion and events), the machine's
		// sync range when it is updated synchronized, and the source. SourceTasks and SourceProbes mark where the machine's
		// update began recording: an instant transition drops what the source recorded after them (Esoterica's
		// RollbackToTaskIndexMarker). CacheSourcePose ends the source at once, as an instant transition does, but keeps its pose
		// of this update in a cached pose the transition blends from (the machine checks there is room first).
		struct StartOptions
		{
			const PoseNodeResult* SourceResult = nullptr;
			const SyncTrackTimeRange* UpdateRange = nullptr;
			PoseNode* Source = nullptr;
			bool IsSourceATransition = false;
			const PoseTaskList::Marker* SourceTasks = nullptr;
			const GraphProbeBuffer::Marker* SourceProbes = nullptr;
			bool CacheSourcePose = false;
			// In a layer: what the layer gave the machine before its states changed it (its connected weights and mask),
			// which the target's states change in turn.
			const GraphLayerContext* LayerBase = nullptr;
		};

		// A transition of the document (index into the machine's transitions), or, with a null definition, one the machine
		// makes to force a state (ConfigureForced sets its duration).
		StateMachineTransition(const AnimationNodeInstantiation& machine, int32_t index, const AnimationTransitionDefinition* transition, StateMachineState* target);

		const SyncTrack& GetSyncTrack() const override { return m_SyncTrack; }
		// Moves the blend one update (the target and the source; the source transition ends when it completes).
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;
		// Starts the transition (it is initialized): leaves the source, starts the target as the time match says and updates
		// it, and blends (Esoterica's InitializeTargetStateAndUpdateTransition).
		PoseNodeResult Start(GraphContext& context, const StartOptions& options);
		// Starts the transition (it is initialized) to a target that plays already: one the machine took out of its chain of
		// transitions (DetachPlayingState), whose share of the pose was `targetWeight`. The target keeps its time (no time
		// match applies), the blend weight starts at that share and eases to 1 over the duration, and no task is registered:
		// the machine's pose for this update is the chain's. A start bone mask is not applied (the target's joints have
		// their share already). Returns the events of the state being left (with its exit events when the transition is
		// instant, which shuts the source down at once).
		SampledEventRange StartToPlayingTarget(GraphContext& context, const StartOptions& options, float targetWeight);

		// Whether the next update would finish it (an instant transition is complete at once).
		bool IsComplete(const GraphContext& context) const;
		// The seconds it would take if it started now (its duration override read now, else its duration).
		float GetStartDuration(GraphContext& context) const;
		// Ends a source transition early: it shuts down and its target becomes the source (the machine bounds chains of
		// interrupted transitions so).
		void EndSourceTransition(GraphContext& context);
		// A forced transition (null definition): blends over `seconds`, without matching times.
		void ConfigureForced(StateMachineState* target, float seconds);
		// Takes the source of `removed` (the transition this one blends from, whose target leaves the chain): `removed`
		// keeps no source, so shutting it down shuts nothing it blended from.
		void TakeSourceOf(StateMachineTransition& removed);
		// Blends from `state` from now on (the target of the source transition the machine took out of the chain).
		void SetSourceState(StateMachineState* state);
		// Forgets the source without shutting it down (the machine keeps it playing elsewhere).
		void DropSource();

		int32_t GetIndex() const { return m_Index; }
		StateMachineState* GetTarget() const { return m_Target; }
		PoseNode* GetSource() const { return m_Source; }
		bool IsSourceATransition() const { return m_Source && m_SourceType == SourceType::Transition; }
		bool IsSourceACachedPose() const { return m_SourceType == SourceType::CachedPose; }
		StateMachineTransition* GetSourceTransition() const { return IsSourceATransition() ? static_cast<StateMachineTransition*>(m_Source) : nullptr; }
		// How far through it is (0 to 1), its blend weight (the target's share: from its start weight, 0 unless it
		// started to a playing target, to 1) and its length in seconds.
		float GetProgress() const { return m_Progress; }
		float GetBlendWeight() const { return m_BlendWeight; }
		float GetTransitionDuration() const { return m_TransitionDuration; }
		// The setting a StateCompleted condition in its graph subtracts: the duration property (overrides are read when it
		// starts, so conditions read the override node themselves).
		float GetDurationSetting() const { return m_DurationSetting; }
		bool CanTransitionToSelf() const { return m_CanTransitionToSelf; }
		BoolValueNode* GetCondition() const { return m_Condition; }
		FloatValueNode* GetDurationOverride() const { return m_DurationOverride; }
		TransitionTimeMatch GetTimeMatch() const { return m_TimeMatch; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		bool IsSynchronized() const { return m_TimeMatch == TransitionTimeMatch::Synchronized; }
		// Whether the source moves in time with the target: a state or transition that plays (not a cached pose, nor an off
		// state, which has no pose and no time of its own: Esoterica's IsSourceACachedPoseOrOffState).
		bool HasTimedSource() const;
		bool ShouldMatchSourceTime() const;
		bool ShouldMatchSyncEventIndex() const;
		bool ShouldMatchSyncEventID() const;
		bool ShouldMatchSyncEventPercentage() const;
		bool ShouldPreferClosestSyncEventID() const;
		void CalculateBlendWeight();
		void RegisterPoseTasksAndUpdateRootMotion(GraphContext& context, const PoseNodeResult& sourceResult, const PoseNodeResult& targetResult, PoseNodeResult& outResult);
		void UpdateLayerContext(GraphLayerContext& sourceAndResult, const GraphLayerContext& target) const;
		// The source's event range with events the target must follow; the target's range after it (they are contiguous).
		static SampledEventRange BlendEventRanges(GraphContext& context, SampledEventRange source, SampledEventRange target, float weight);
		float ReadFloat(GraphContext& context, FloatValueNode* node, float fallback) const;
	private:
		int32_t m_Index = -1;
		StateMachineState* m_Target = nullptr;
		BoolValueNode* m_Condition = nullptr;
		FloatValueNode* m_DurationOverride = nullptr;
		FloatValueNode* m_TimeOffsetOverride = nullptr;
		BoneMaskValueNode* m_StartBoneMask = nullptr;
		IDValueNode* m_TargetSyncID = nullptr;
		float m_DurationSetting = 0.2f;
		bool m_ClampDuration = false;
		TransitionTimeMatch m_TimeMatch = TransitionTimeMatch::None;
		float m_TimeOffset = 0.0f;
		EasingOperation m_Easing = EasingOperation::Linear;
		RootMotionBlendMode m_RootMotionBlend = RootMotionBlendMode::Blend;
		float m_BoneMaskBlendInTime = 0.33f;
		bool m_CanTransitionToSelf = false;

		PoseNode* m_Source = nullptr;
		SourceType m_SourceType = SourceType::State;
		CachedPoseID m_CachedPose = c_NoCachedPose; // The source's pose (SourceType::CachedPose)
		GraphLayerContext m_CachedLayer;            // ... and, in a layer, the weights and mask it had
		SyncTrack m_SyncTrack;
		float m_Progress = 0.0f;
		float m_TransitionDuration = 0.0f; // Seconds
		float m_SyncEventOffset = 0.0f;
		float m_BlendWeight = 0.0f;
		float m_StartWeight = 0.0f; // The target's share when the transition started (StartToPlayingTarget)
		float m_BlendedDuration = 0.0f;
		BoneMaskTaskList m_BoneMaskTaskList; // The start bone mask's blend; blend tasks point at it
	};

	// "StateMachine": Esoterica's state machine. Its states (each a graph whose Pose result it plays) and transitions (each a
	// graph whose Condition result fires it) are the node's document parts. It starts in its entry state, or the first state
	// whose EntryCondition holds (Esoterica's entry state overrides). After every update of the active branch it tests the
	// active state's transitions in order, its own then those from any state; transitions from any state skip states with a
	// transition of their own to the same target, and the active state itself unless CanTransitionToSelf.
	// GlobalTransitionsFirst tests them as version 1 controllers do: every transition from any state first, then the
	// state's. The first transition whose condition holds starts: the triggers its graph read true in the update are consumed
	// (in Or(Attack, Dodge) firing on Attack, a Dodge that read false stays set) and the blend starts from the state, or from
	// the transition under way, which it interrupts (the blends chain: the pose stays continuous). An instant transition
	// (duration 0) ends in the update it starts, and what its source recorded in that update is dropped (Esoterica's task
	// rollback). Chains are bounded (c_MaxTransitionChain): one more transition starts from a cached pose of the whole chain
	// (it freezes and fades out, the pose stays continuous), or, without a cached pose free, ends the oldest source
	// transition early.
	//
	// A transition to a state that fades out in the chain (a reversal, such as Walk back to Idle while Idle fades to Walk)
	// takes the state out of the chain and blends to it from its share of the pose: the state keeps its time, so the pose
	// stays continuous (each state has one playhead; Esoterica refuses such transitions, version 1 fades in a second copy of
	// the state from its start). Transitions to the state they leave (from the state itself, or from any state with
	// CanTransitionToSelf) and forced states (RequestState) of the active state restart the state and fade to it from a
	// cached pose of what played (Esoterica's cached-pose forced transition: the old pose freezes and fades out); with a
	// duration of 0, or without a cached pose free (c_MaxCachedPoses), they cut. A source that is an off state has no pose
	// or time of its own: transitions from it are never synchronized.
	class StateMachineNode final : public PoseNode
	{
	public:
		static constexpr const char* c_TypeName = "StateMachine";
		static constexpr uint32_t c_MaxTransitionChain = 8;
		// The cached poses a machine holds at once (one per cross-fade from a cached pose; a second covers one starting while
		// another ends).
		static constexpr uint32_t c_MaxCachedPoses = 2;
		// The longest transition in seconds (Esoterica bounds duration overrides so).
		static constexpr float c_MaxTransitionDuration = 10.0f;

		// The node's property.
		static constexpr uint32_t c_GlobalTransitionsFirstProperty = 0;
		// State properties, lists and results.
		static constexpr uint32_t c_IsOffStateProperty = 0;
		static constexpr uint32_t c_UseElapsedTimeProperty = 1;
		static constexpr uint32_t c_EntryEventsList = 0;
		static constexpr uint32_t c_ExecuteEventsList = 1;
		static constexpr uint32_t c_ExitEventsList = 2;
		static constexpr uint32_t c_TimedElapsedEventsList = 3;
		static constexpr uint32_t c_TimedRemainingEventsList = 4;
		static constexpr uint32_t c_PoseResult = 0;
		static constexpr uint32_t c_EntryConditionResult = 1;
		static constexpr uint32_t c_LayerWeightResult = 2;
		static constexpr uint32_t c_LayerRootMotionWeightResult = 3;
		static constexpr uint32_t c_LayerBoneMaskResult = 4;
		// Transition properties and results.
		static constexpr uint32_t c_DurationProperty = 0;
		static constexpr uint32_t c_ClampDurationProperty = 1;
		static constexpr uint32_t c_TimeMatchProperty = 2;
		static constexpr uint32_t c_TimeOffsetProperty = 3;
		static constexpr uint32_t c_EasingProperty = 4;
		static constexpr uint32_t c_RootMotionBlendProperty = 5;
		static constexpr uint32_t c_BoneMaskBlendInTimeProperty = 6;
		static constexpr uint32_t c_CanTransitionToSelfProperty = 7;
		static constexpr uint32_t c_ConditionResult = 0;
		static constexpr uint32_t c_DurationOverrideResult = 1;
		static constexpr uint32_t c_TimeOffsetOverrideResult = 2;
		static constexpr uint32_t c_StartBoneMaskResult = 3;
		static constexpr uint32_t c_TargetSyncIDResult = 4;

		explicit StateMachineNode(const AnimationNodeInstantiation& instantiation);
		~StateMachineNode() override;

		const SyncTrack& GetSyncTrack() const override;
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;

		// The definition's index of this machine.
		int32_t GetMachineIndex() const { return m_MachineIndex; }
		uint32_t GetStateCount() const { return static_cast<uint32_t>(m_States.size()); }
		const StateMachineState& GetState(uint32_t index) const { return *m_States[index]; }
		uint32_t GetTransitionCount() const { return static_cast<uint32_t>(m_Transitions.size()); }
		// A transition of the document by index (the definition's order).
		const StateMachineTransition& GetTransition(uint32_t index) const { return *m_Transitions[index]; }
		// A state by name, or -1.
		int32_t FindState(std::string_view name) const;
		// The state the machine is in (the target of the transition under way), or -1 before it starts.
		int32_t GetActiveState() const { return m_ActiveState; }
		const StateMachineState* GetActiveStateNode() const { return m_ActiveState >= 0 ? m_States[static_cast<size_t>(m_ActiveState)].get() : nullptr; }
		bool IsInTransition() const { return m_ActiveTransition != nullptr; }
		const StateMachineTransition* GetActiveTransition() const { return m_ActiveTransition; }
		// The transitions under way, newest first (the active one, the one it interrupted...).
		uint32_t GetTransitionChainLength() const;

		// Forces a state (IAnimatorControl's Play and CrossFade on graphs): after the next update of the active branch (or
		// when the machine starts) the machine blends to it over `fadeSeconds` (0: at once, from its start), whatever its
		// transitions say. A state fading out in a transition under way blends back from its share of the pose, keeping its
		// time (with a fade of 0 it restarts at once); the active state restarts and fades in from a cached pose of what
		// played (a cut with a fade of 0, or without a cached pose free). False for an index out of range or a fade that is
		// not finite or below 0; a later request replaces an earlier one, and shutting the machine down drops it, as does a
		// machine that does not run starting in a later update than the one after the request (`updateID`: the graph's
		// GraphContext::UpdateID when asked; a request made before the first update waits only for that update). Call it on
		// the main thread between updates (it writes the machine's state with no lock). A machine that starts in the requested
		// state starts it at `startTime` (its start by default, whatever time the machine is started at), so that an instance
		// made again for a hot reload resumes its states where they were (AnimationGraphStates::Resume).
		bool RequestState(int32_t state, float fadeSeconds, uint32_t updateID, const SyncTrackTime& startTime = SyncTrackTime());
		bool HasPendingRequest() const { return m_RequestedState >= 0; }
		// The state a pending request names (-1 without one), and its fade.
		int32_t GetRequestedState() const { return m_RequestedState; }
		float GetRequestedFade() const { return m_RequestedFade; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		struct TransitionTriggers
		{
			std::vector<const TriggerParameterNode*> Triggers;
			std::vector<const ParameterConditionsNode*> Conditions;
		};

		int32_t SelectEntryState(GraphContext& context);
		void InitializeTransitionConditions(GraphContext& context, int32_t state);
		void ShutdownTransitionConditions(GraphContext& context, int32_t state);
		void ShutdownDeferredConditions(GraphContext& context);
		void EvaluateTransitions(GraphContext& context, const SyncTrackTimeRange* updateRange, PoseNodeResult& result);
		void ConsumeTriggers(GraphContext& context, int32_t transition);
		void StartTransition(GraphContext& context, StateMachineTransition& transition, const SyncTrackTimeRange* updateRange, PoseNodeResult& result);
		// Takes a state that fades out in the chain of transitions out of it: the transition that blends to it (or from it,
		// when it is the oldest source) ends and the chain closes around it. Returns the state's share of the pose before.
		float DetachPlayingState(GraphContext& context, StateMachineState& state);
		// Starts `transition` (its target detached from the chain, with that share) from what plays now.
		void ReenterPlayingState(GraphContext& context, StateMachineTransition& transition, float targetWeight, PoseNodeResult& result);
		// The machine's bookkeeping once `transition` started: it is the active transition (unless it was instant, which
		// ends at once) and its target the active state.
		void ActivateTransition(GraphContext& context, StateMachineTransition& transition);
		// Ends everything playing and starts `state` at once (self transitions and forced states that are playing), dropping
		// what the update recorded for what played.
		void RestartInState(GraphContext& context, int32_t state, const SyncTrackTimeRange* updateRange, PoseNodeResult& result);
		// Starts `transition` (to the active state, or any state when the chain is full) from a cached pose of what plays now:
		// everything playing ends, the target starts and blends in. False, with nothing changed, when the transition would be
		// instant or no cached pose is free.
		bool StartFromCachedPose(GraphContext& context, StateMachineTransition& requested, const SyncTrackTimeRange* updateRange, PoseNodeResult& result);
		// Ends the oldest source transition of the chain (its target becomes the oldest source).
		void EndOldestSourceTransition(GraphContext& context);
		// Whether a cached pose is free for StartFromCachedPose.
		bool CanCachePose(const GraphContext& context) const;
		// Drops the tasks and probes the update recorded after it began (what played, when it is cut).
		void RollbackUpdate(GraphContext& context) const;
		void CopyTimes();
		StateMachineTransition* FindFreeForcedTransition() const;
	private:
		int32_t m_MachineIndex = -1;
		uint32_t m_EntryState = 0;
		bool m_GlobalTransitionsFirst = false;
		std::vector<Scope<StateMachineState>> m_States;
		std::vector<Scope<StateMachineTransition>> m_Transitions;       // The document's
		std::vector<Scope<StateMachineTransition>> m_ForcedTransitions; // c_MaxTransitionChain, for RequestState
		std::vector<std::vector<uint16_t>> m_StateTransitions;          // Per state the transitions it tests, in order
		std::vector<TransitionTriggers> m_TransitionTriggers;           // Per document transition

		StateMachineTransition* m_ActiveTransition = nullptr;
		int32_t m_ActiveState = -1;
		int32_t m_DeferredConditionShutdown = -1; // The state whose conditions shut down at the next update (as Esoterica)
		int32_t m_RequestedState = -1;
		float m_RequestedFade = 0.0f;
		uint32_t m_RequestedUpdate = 0; // The graph's update ID when the request was made
		SyncTrackTime m_RequestedTime;  // Where the state starts when the machine starts in it
		// Where the task list and the probes stood when the update began (RollbackUpdate), and in a layer what the layer
		// gave the machine (a transition starting in the update gives it to its target).
		PoseTaskList::Marker m_UpdateTasks;
		GraphProbeBuffer::Marker m_UpdateProbes;
		GraphLayerContext m_LayerBase;
	};

	// The state machines of a running graph as IAnimatorControl addresses them: by state name, in the root graph's machines
	// first (then those nested in states), in the definition's order. That order follows the result's inputs depth first in
	// pin order, so a LayerBlend's Base machine comes before its layers' machines, whatever order the document lists the
	// nodes in. A name several machines have is ambiguous: it is qualified by the StateMachine node's id,
	// "<machine id>/<state>". Main thread, between the instance's updates.
	namespace AnimationGraphStates
	{

		enum class RequestProblem : uint8_t
		{
			None = 0,
			UnknownState,   // No machine has the state
			AmbiguousState, // Several machines have it (qualify it with the machine's id)
			NotRunning,     // Its machine does not run (a state or branch that is not playing), after the graph's first update
			InvalidFade     // Not finite, or below 0
		};
		const char* RequestProblemToString(RequestProblem problem);

		// The machine with a state of this name (and the state's index), or null. With several, the first (outAmbiguous set).
		StateMachineNode* FindMachine(const AnimationGraphInstance& instance, std::string_view state, int32_t* outState = nullptr, bool* outAmbiguous = nullptr);
		// RequestState on the machine with the state; false (and the reason) when no machine or several have it, its machine
		// does not run (machines that are not running take requests only before the graph's first update, when the machines
		// it starts begin in the state), or the fade is invalid.
		bool Request(AnimationGraphInstance& instance, std::string_view state, float fadeSeconds, RequestProblem* outProblem = nullptr);

		struct Info
		{
			std::string_view State;       // The state the machine is in (or a pending request names)
			double NormalizedTime = 0.0;  // Its loops plus the fraction through it
			bool IsInTransition = false;
		};
		// The first root-graph machine that has started (else any that has), or none: with a machine in the base and one in a
		// layer, the base's (a gesture layer's machine is never reported beside it). A state requested of it and not yet
		// applied is the one it is in, at time 0, in transition when it fades (as version 1's Play and CrossFade answer).
		std::optional<Info> GetCurrent(const AnimationGraphInstance& instance);

		// A state a machine of an instance is in, qualified by its machine's id ("<machine id>/<state>"), with the fade of a
		// request not yet applied (0 for the state it plays) and how far through the state the machine is (the state's sync
		// time; its start for a request not yet applied).
		struct HeldState
		{
			std::string State;
			float Fade = 0.0f;
			SyncTrackTime Time;
		};
		// Where every machine of `instance` that runs is: the state it plays, or the one asked of it and not yet applied. A new
		// instance of the graph (made again for a reload) given these through Resume before its first update starts in the
		// same states, as far through them, rather than in its entry states.
		std::vector<HeldState> GetHeldStates(const AnimationGraphInstance& instance);
		// Request of a held state before `instance`'s first update, which starts its machine in the state at its time. False
		// (changing nothing) when the instance lacks the state, has it in several machines, has updated, or the fade is
		// invalid: a machine the new graph lacks, or a state it renamed, starts as the graph says.
		bool Resume(AnimationGraphInstance& instance, const HeldState& held);

	}

	// Registers the StateMachine node type.
	void RegisterStateMachineNode(AnimationNodeRegistry& registry);

}
