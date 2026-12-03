// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_Recording.cpp,
// Code/Engine/Animation/Debug/DebugView_Animation.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/AnimationGraphDebug.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/Blend1DNode.h"
#include "Strata/Animation/Graph/Blend2DNode.h"
#include "Strata/Animation/Graph/GraphNode.h"
#include "Strata/Animation/Graph/LayerNodes.h"
#include "Strata/Animation/Graph/StateMachineNode.h"

#include <algorithm>
#include <cstring>

namespace Strata
{

	static_assert(AnimationGraphMachineDebug::c_MaxTransitions == StateMachineNode::c_MaxTransitionChain,
		"A machine's snapshot holds every transition of its chain");

	const char* AnimationEventDebugStatusToString(AnimationEventDebugStatus status)
	{
		switch (status)
		{
			case AnimationEventDebugStatus::Entered: return "Entered";
			case AnimationEventDebugStatus::Continued: return "Continued";
			case AnimationEventDebugStatus::Exited: return "Exited";
		}
		return "Entered";
	}

	namespace
	{

		bool CarriesPose(const GraphNode* node)
		{
			return node && (node->GetValueType() == GraphValueType::Pose || node->GetValueType() == GraphValueType::Layer);
		}

	}

	void AnimationGraphSnapshot::Prepare(const Ref<const AnimationGraphDefinition>& definition)
	{
		Definition = definition;
		Update = 0;
		GraphUpdateID = 0;
		DeltaTime = 0.0f;
		Posed = false;
		WorldTransform = AnimationTransform();
		RootMotion = AnimationTransform();
		TaskCount = 0;
		TaskMicroseconds = 0.0f;
		EventCount = 0;
		DroppedEvents = 0;
		m_Rules.clear();
		m_RulesResolved = false;
		if (!definition)
		{
			Parameters.clear();
			ConsumedTriggers.clear();
			Nodes.clear();
			Machines.clear();
			StateWeights.clear();
			Tasks.clear();
			Events.clear();
			return;
		}
		Parameters.assign(definition->GetParameters().size(), GraphParameterValue());
		ConsumedTriggers.assign(Parameters.size(), 0);
		Nodes.assign(definition->GetNodes().size(), AnimationGraphNodeDebug());
		// Sized here so that resolving the rules in the first capture (in an update's job) allocates nothing either.
		m_Rules.assign(Nodes.size(), WeightRule::Inputs);
		Machines.assign(definition->GetStateMachines().size(), AnimationGraphMachineDebug());
		uint32_t states = 0;
		for (size_t machine = 0; machine < Machines.size(); machine++)
		{
			const AnimationStateMachineDefinition& source = definition->GetStateMachines()[machine];
			Machines[machine].Node = source.Node;
			Machines[machine].FirstState = states;
			Machines[machine].StateCount = static_cast<uint32_t>(source.States.size());
			states += Machines[machine].StateCount;
		}
		StateWeights.assign(states, 0.0f);
		Tasks.assign(definition->GetTaskCapacity(), AnimationGraphTaskDebug());
		Events.assign(c_MaxEvents, AnimationGraphEventDebug());
	}

	std::span<const float> AnimationGraphSnapshot::GetStateWeights(const AnimationGraphMachineDebug& machine) const
	{
		if (machine.FirstState > StateWeights.size() || machine.StateCount > StateWeights.size() - machine.FirstState)
			return {};
		return std::span<const float>(StateWeights.data() + machine.FirstState, machine.StateCount);
	}

	void AnimationGraphSnapshot::ResolveRules(const AnimationGraphInstance& instance)
	{
		// Once per definition: which nodes blend their inputs by shares of their own (the types the debugger knows).
		m_Rules.assign(Nodes.size(), WeightRule::Inputs);
		for (size_t index = 0; index < Nodes.size(); index++)
		{
			GraphNode* node = instance.GetNode(static_cast<GraphNodeIndex>(index));
			if (dynamic_cast<StateMachineNode*>(node))
				m_Rules[index] = WeightRule::StateMachine;
			else if (dynamic_cast<Blend1DNode*>(node))
				m_Rules[index] = WeightRule::Blend1D;
			else if (dynamic_cast<Blend2DNode*>(node))
				m_Rules[index] = WeightRule::Blend2D;
			else if (dynamic_cast<LayerBlendNode*>(node))
				m_Rules[index] = WeightRule::LayerBlend;
		}
		m_RulesResolved = true;
	}

	void AnimationGraphSnapshot::Capture(AnimationGraphInstance& instance, const SampledEventTracker& tracker, const UpdateInfo& info)
	{
		const AnimationGraphDefinition& definition = instance.GetDefinition();
		if (!IsPreparedFor(definition))
			Prepare(instance.GetSharedDefinition());
		if (!m_RulesResolved)
			ResolveRules(instance);

		Update = info.Update;
		DeltaTime = info.DeltaTime;
		Posed = info.Posed;
		WorldTransform = info.WorldTransform;
		GraphUpdateID = instance.GetUpdateID();
		RootMotion = instance.GetLastResult().RootMotionDelta;

		// What the update saw, and which triggers it consumed (set as it began, no longer).
		const std::span<const GraphParameterValue> began = instance.GetUpdateParameters();
		const std::span<const GraphParameterValue> current = instance.GetParameters();
		const std::span<const AnimationParameterDefinition> definitions = definition.GetParameters();
		const size_t parameterCount = std::min({ began.size(), current.size(), Parameters.size(), definitions.size() });
		for (size_t index = 0; index < parameterCount; index++)
		{
			Parameters[index] = began[index];
			ConsumedTriggers[index] = definitions[index].Type == GraphParameterType::Trigger && began[index].Bool && !current[index].Bool ? 1 : 0;
		}

		const uint32_t updateID = instance.GetUpdateID();
		for (size_t index = 0; index < Nodes.size(); index++)
		{
			AnimationGraphNodeDebug& debug = Nodes[index];
			debug = AnimationGraphNodeDebug();
			const GraphNodeIndex nodeIndex = static_cast<GraphNodeIndex>(index);
			GraphNode* node = instance.GetNode(nodeIndex);
			if (!node || !instance.IsValid())
				continue;
			debug.Active = node->IsNodeActive(updateID);
			if (node->GetValueType() == GraphValueType::Pose)
			{
				if (node->IsInitialized())
				{
					const PoseNode& pose = static_cast<const PoseNode&>(*node);
					debug.CurrentTime = pose.GetCurrentTime();
					debug.PreviousTime = pose.GetPreviousTime();
					debug.Duration = pose.GetDuration();
					const SyncTrack& track = pose.GetSyncTrack();
					if (track.GetEventCount() > 0)
						debug.SyncTime = track.GetTime(pose.GetCurrentTime());
				}
			}
			else if (debug.Active)
			{
				debug.HasValue = instance.ReadNodeValue(nodeIndex, debug.Value);
			}
		}

		CaptureMachines(instance);
		ComputeWeights(instance);
		CaptureTasks(instance);
		CaptureEvents(tracker);
	}

	void AnimationGraphSnapshot::CaptureMachines(const AnimationGraphInstance& instance)
	{
		std::fill(StateWeights.begin(), StateWeights.end(), 0.0f);
		for (AnimationGraphMachineDebug& machine : Machines)
		{
			machine.ActiveState = -1;
			machine.ActiveStateElapsed = 0.0f;
			machine.ActiveStateNormalizedTime = 0.0;
			machine.TransitionCount = 0;
			GraphNode* node = instance.GetNode(machine.Node);
			if (!node || !instance.IsValid() || node->GetValueType() != GraphValueType::Pose || !node->IsInitialized()
				|| m_Rules[static_cast<size_t>(machine.Node)] != WeightRule::StateMachine)
				continue;
			const StateMachineNode& stateMachine = static_cast<const StateMachineNode&>(*node);
			const std::span<float> weights(StateWeights.data() + machine.FirstState, machine.StateCount);
			machine.ActiveState = stateMachine.GetActiveState();
			if (const StateMachineState* active = stateMachine.GetActiveStateNode())
			{
				machine.ActiveStateElapsed = active->GetElapsedTime();
				machine.ActiveStateNormalizedTime = active->GetNormalizedTime();
			}

			// The chain of transitions, newest first: each gives its target its blend weight of what is left, the oldest
			// source state takes the rest.
			const StateMachineTransition* transition = stateMachine.GetActiveTransition();
			if (!transition)
			{
				if (machine.ActiveState >= 0 && static_cast<uint32_t>(machine.ActiveState) < machine.StateCount)
					weights[static_cast<size_t>(machine.ActiveState)] = 1.0f;
				continue;
			}
			float remaining = 1.0f;
			while (transition && machine.TransitionCount < AnimationGraphMachineDebug::c_MaxTransitions)
			{
				const float weight = std::clamp(transition->GetBlendWeight(), 0.0f, 1.0f);
				const StateMachineState* target = transition->GetTarget();
				AnimationGraphTransitionDebug& entry = machine.Transitions[machine.TransitionCount++];
				entry.Transition = transition->GetIndex();
				entry.Target = target ? static_cast<int32_t>(target->GetIndex()) : -1;
				entry.Progress = transition->GetProgress();
				entry.Weight = weight;
				entry.Duration = transition->GetTransitionDuration();
				if (target && target->GetIndex() < machine.StateCount)
					weights[target->GetIndex()] += remaining * weight;
				remaining *= 1.0f - weight;
				if (transition->IsSourceATransition())
				{
					transition = transition->GetSourceTransition();
					continue;
				}
				// A state (the machine keeps only states and transitions as sources).
				if (const PoseNode* source = transition->GetSource())
				{
					const uint32_t state = static_cast<const StateMachineState*>(source)->GetIndex();
					if (state < machine.StateCount)
						weights[state] += remaining;
				}
				transition = nullptr;
			}
		}
	}

	void AnimationGraphSnapshot::AddWeight(const AnimationGraphInstance& instance, GraphNodeIndex node, float weight)
	{
		if (node < 0 || static_cast<size_t>(node) >= Nodes.size() || !(weight > 0.0f))
			return;
		AnimationGraphNodeDebug& debug = Nodes[static_cast<size_t>(node)];
		if (debug.Active && CarriesPose(instance.GetNode(node)))
			debug.Weight += weight;
	}

	void AnimationGraphSnapshot::ComputeWeights(const AnimationGraphInstance& instance)
	{
		if (Nodes.empty() || !instance.IsValid())
			return;
		const AnimationGraphDefinition& definition = *Definition;
		const GraphNodeIndex root = definition.GetRootNode();
		if (root >= 0 && static_cast<size_t>(root) < Nodes.size() && Nodes[static_cast<size_t>(root)].Active)
			Nodes[static_cast<size_t>(root)].Weight = 1.0f;

		// Inputs come before the nodes that read them (the definition's order): from the root down, each node passes its share on.
		for (size_t reverse = Nodes.size(); reverse > 0; reverse--)
		{
			const size_t index = reverse - 1;
			const float weight = Nodes[index].Weight;
			if (!(weight > 0.0f))
				continue;
			const AnimationNodeDefinition& node = definition.GetNode(static_cast<GraphNodeIndex>(index));
			GraphNode* runtime = instance.GetNode(static_cast<GraphNodeIndex>(index));
			switch (m_Rules[index])
			{
				case WeightRule::StateMachine:
				{
					const auto machine = std::find_if(Machines.begin(), Machines.end(),
						[index](const AnimationGraphMachineDebug& item) { return static_cast<size_t>(item.Node) == index; });
					if (machine == Machines.end() || node.StateMachine < 0)
						break;
					const AnimationStateMachineDefinition& states = definition.GetStateMachines()[static_cast<size_t>(node.StateMachine)];
					const std::span<const float> shares = GetStateWeights(*machine);
					for (size_t state = 0; state < states.States.size() && state < shares.size(); state++)
					{
						const std::vector<GraphNodeIndex>& results = states.States[state].Results;
						if (!results.empty())
							AddWeight(instance, results[StateMachineNode::c_PoseResult], weight * shares[state]);
					}
					break;
				}
				case WeightRule::Blend1D:
				{
					const BlendParameterization::Selection& selection = static_cast<const Blend1DNode&>(*runtime).GetSelection();
					if (selection.Source0 >= 0)
					{
						const float share = selection.Source1 >= 0 ? 1.0f - selection.Weight : 1.0f;
						AddWeight(instance, node.GetInput(Blend1DNode::c_FirstSourceInput + static_cast<uint32_t>(selection.Source0)), weight * share);
					}
					if (selection.Source1 >= 0)
						AddWeight(instance, node.GetInput(Blend1DNode::c_FirstSourceInput + static_cast<uint32_t>(selection.Source1)), weight * selection.Weight);
					break;
				}
				case WeightRule::Blend2D:
				{
					std::array<float, BlendSpaceTriangulation::c_MaxPoints> shares {};
					const uint32_t sources = std::min<uint32_t>(node.DynamicInputCount, BlendSpaceTriangulation::c_MaxPoints);
					static_cast<const Blend2DNode&>(*runtime).GetWeights().GetSourceWeights(std::span<float>(shares.data(), sources));
					for (uint32_t source = 0; source < sources; source++)
						AddWeight(instance, node.GetInput(Blend2DNode::c_FirstSourceInput + source), weight * shares[source]);
					break;
				}
				case WeightRule::LayerBlend:
				{
					// The base stays under the layers whole; each layer adds its weight's share over it.
					const LayerBlendNode& blend = static_cast<const LayerBlendNode&>(*runtime);
					AddWeight(instance, node.GetInput(LayerBlendNode::c_BasePin), weight);
					for (uint32_t layer = 0; layer < blend.GetLayerCount(); layer++)
						AddWeight(instance, node.GetInput(LayerBlendNode::c_FirstLayerPin + layer), weight * blend.GetLayerWeight(layer));
					break;
				}
				case WeightRule::Inputs:
				{
					for (const GraphNodeIndex input : node.Inputs)
						AddWeight(instance, input, weight);
					break;
				}
			}
		}
		// Shares that met again (a cached pose read twice) stay within the whole.
		for (AnimationGraphNodeDebug& debug : Nodes)
			debug.Weight = std::min(debug.Weight, 1.0f);
	}

	void AnimationGraphSnapshot::CaptureTasks(const AnimationGraphInstance& instance)
	{
		const PoseTaskList& tasks = instance.GetTaskList();
		TaskCount = std::min<uint32_t>(tasks.GetCount(), static_cast<uint32_t>(Tasks.size()));
		TaskMicroseconds = 0.0f;
		for (uint32_t index = 0; index < TaskCount; index++)
		{
			const PoseTask& task = tasks.GetTask(static_cast<PoseTaskIndex>(index));
			AnimationGraphTaskDebug& debug = Tasks[index];
			debug.Name = task.Name ? task.Name : "";
			debug.Node = task.Node;
			debug.Stage = task.Stage;
			debug.ActualStage = task.ActualStage;
			debug.Complete = task.Complete;
			debug.DependencyCount = task.DependencyCount;
			debug.Dependencies = task.Dependencies;
			debug.Microseconds = task.Complete ? tasks.GetTaskMicroseconds(static_cast<PoseTaskIndex>(index)) : 0.0f;
			TaskMicroseconds += debug.Microseconds;
		}
	}

	void AnimationGraphSnapshot::CaptureEvents(const SampledEventTracker& tracker)
	{
		EventCount = 0;
		DroppedEvents = tracker.GetDroppedCount();
		const auto add = [this](const SampledEvent& event, AnimationEventDebugStatus status)
		{
			if (EventCount >= Events.size())
			{
				DroppedEvents++;
				return;
			}
			AnimationGraphEventDebug& debug = Events[EventCount++];
			debug.Status = status;
			debug.ID = event.ID;
			const size_t length = std::min(event.Name.size(), AnimationGraphEventDebug::c_MaxNameLength);
			std::memcpy(debug.Name.data(), event.Name.data(), length);
			debug.Name[length] = '\0';
			debug.NameLength = static_cast<uint8_t>(length);
			debug.SourceNode = event.SourceNode;
			debug.IsGraphEvent = event.IsGraphEvent;
			debug.GraphType = event.GraphType;
			debug.EventType = event.EventType;
			debug.Foot = event.Foot;
			debug.Weight = event.Weight;
			debug.Duration = event.Duration;
			debug.IsFromActiveBranch = event.IsFromActiveBranch;
			debug.IsIgnored = event.IsIgnored;
		};
		for (const SampledEvent& event : tracker.GetNewEvents())
			add(event, AnimationEventDebugStatus::Entered);
		for (const SampledEvent& event : tracker.GetContinuingEvents())
			add(event, AnimationEventDebugStatus::Continued);
		for (const SampledEvent& event : tracker.GetEndedEvents())
			add(event, AnimationEventDebugStatus::Exited);
	}

	void AnimationGraphSnapshot::CopyFrom(const AnimationGraphSnapshot& other)
	{
		// Same pointer, same reference: assigning it anyway would count it up and down (atomically) for every update copied.
		if (Definition != other.Definition)
			Definition = other.Definition;
		Update = other.Update;
		GraphUpdateID = other.GraphUpdateID;
		DeltaTime = other.DeltaTime;
		Posed = other.Posed;
		WorldTransform = other.WorldTransform;
		RootMotion = other.RootMotion;
		// Sized alike for the definition: these reuse the storage they have.
		Parameters = other.Parameters;
		ConsumedTriggers = other.ConsumedTriggers;
		Nodes = other.Nodes;
		Machines = other.Machines;
		StateWeights = other.StateWeights;
		Tasks = other.Tasks;
		TaskCount = other.TaskCount;
		TaskMicroseconds = other.TaskMicroseconds;
		Events = other.Events;
		EventCount = other.EventCount;
		DroppedEvents = other.DroppedEvents;
		m_Rules = other.m_Rules;
		m_RulesResolved = other.m_RulesResolved;
	}

	size_t AnimationGraphSnapshot::GetMemoryBytes() const
	{
		return sizeof(AnimationGraphSnapshot) + Parameters.capacity() * sizeof(GraphParameterValue) + ConsumedTriggers.capacity()
			+ Nodes.capacity() * sizeof(AnimationGraphNodeDebug) + Machines.capacity() * sizeof(AnimationGraphMachineDebug)
			+ StateWeights.capacity() * sizeof(float) + Tasks.capacity() * sizeof(AnimationGraphTaskDebug)
			+ Events.capacity() * sizeof(AnimationGraphEventDebug) + m_Rules.capacity() * sizeof(WeightRule);
	}

	size_t AnimationGraphRecording::GetSlotBytes(const Ref<const AnimationGraphDefinition>& definition)
	{
		AnimationGraphSnapshot slot;
		slot.Prepare(definition);
		return slot.GetMemoryBytes();
	}

	uint32_t AnimationGraphRecording::GetCapacityFor(const Ref<const AnimationGraphDefinition>& definition, uint32_t capacity)
	{
		const size_t slotBytes = std::max<size_t>(GetSlotBytes(definition), 1);
		const size_t fitting = std::max<size_t>(c_MaxBytes / slotBytes, 1);
		return static_cast<uint32_t>(std::min<size_t>(std::clamp<uint32_t>(capacity, 1u, c_MaxCapacity), fitting));
	}

	AnimationGraphRecording::AnimationGraphRecording(const Ref<const AnimationGraphDefinition>& definition, uint32_t capacity)
		: m_Slots(GetCapacityFor(definition, capacity))
	{
		Restart(definition);
		m_Restarts = 0;
	}

	size_t AnimationGraphRecording::GetMemoryBytes() const
	{
		size_t bytes = sizeof(AnimationGraphRecording);
		for (const AnimationGraphSnapshot& slot : m_Slots)
			bytes += slot.GetMemoryBytes();
		return bytes;
	}

	void AnimationGraphRecording::Restart(const Ref<const AnimationGraphDefinition>& definition)
	{
		m_Definition = definition;
		for (AnimationGraphSnapshot& slot : m_Slots)
			slot.Prepare(definition);
		m_Next = 0;
		m_Count = 0;
		m_Recorded = 0;
		m_Restarts++;
	}

	bool AnimationGraphRecording::Add(const AnimationGraphSnapshot& snapshot)
	{
		if (!m_Definition || !snapshot.IsPreparedFor(*m_Definition))
			return false;
		// Slots and snapshots are sized alike for the definition: the copy reuses the slot's storage.
		m_Slots[m_Next].CopyFrom(snapshot);
		m_Next = (m_Next + 1) % static_cast<uint32_t>(m_Slots.size());
		m_Count = std::min<uint32_t>(m_Count + 1, static_cast<uint32_t>(m_Slots.size()));
		m_Recorded++;
		return true;
	}

	const AnimationGraphSnapshot& AnimationGraphRecording::Get(uint32_t index) const
	{
		ST_CORE_ASSERT(index < m_Count, "Animation graph recording: update {} of {}", index, m_Count);
		const uint32_t capacity = static_cast<uint32_t>(m_Slots.size());
		const uint32_t oldest = m_Count < capacity ? 0 : m_Next;
		return m_Slots[(oldest + std::min(index, m_Count - 1)) % capacity];
	}

}
