// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp,
// Code/EngineTools/Animation/ToolsGraph/Animation_ToolsGraph_UserContext.h, Code/Engine/Animation/Debug/DebugView_Animation.cpp
#include "Editor/AnimationDebugger.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationSystem.h>
#include <Strata/Animation/Graph/AnimationGraphDefinition.h>
#include <Strata/Animation/Graph/AnimationGraphInstance.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>

namespace Strata
{

	namespace
	{

		// A smaller number is drawn as 0: the speeds of a character are never quite 0 to its side.
		constexpr float c_DrawnAsZero = 0.0005f;

		const char* StageToString(PoseTaskStage stage)
		{
			switch (stage)
			{
				case PoseTaskStage::Any: return "Any";
				case PoseTaskStage::PrePhysics: return "PrePhysics";
				case PoseTaskStage::PostPhysics: return "PostPhysics";
			}
			return "Any";
		}

		std::string_view Write(std::span<char> buffer, std::string_view text)
		{
			if (buffer.empty())
				return {};
			const size_t length = std::min(text.size(), buffer.size() - 1);
			std::copy_n(text.data(), length, buffer.data());
			buffer[length] = '\0';
			return std::string_view(buffer.data(), length);
		}

		template<typename... Arguments>
		std::string_view Format(std::span<char> buffer, fmt::format_string<Arguments...> format, Arguments&&... arguments)
		{
			if (buffer.empty())
				return {};
			const auto result = fmt::format_to_n(buffer.data(), buffer.size() - 1, format, std::forward<Arguments>(arguments)...);
			const size_t length = std::min(static_cast<size_t>(result.size), buffer.size() - 1);
			buffer[length] = '\0';
			return std::string_view(buffer.data(), length);
		}

	}

	nlohmann::json DescribeGraphValue(GraphParameterType type, const GraphParameterValue& value)
	{
		switch (type)
		{
			case GraphParameterType::Float: return value.Float;
			case GraphParameterType::Bool:
			case GraphParameterType::Trigger: return value.Bool;
			case GraphParameterType::ID: return value.ID == c_NoAnimationID ? nlohmann::json(nullptr) : nlohmann::json(fmt::format("#{:016X}", value.ID));
			case GraphParameterType::Vector: return nlohmann::json::array({ value.Vector.x, value.Vector.y, value.Vector.z });
			case GraphParameterType::Target:
			{
				if (!value.Target.IsSet())
					return nullptr;
				const glm::vec3& position = value.Target.Transform.Translation;
				nlohmann::json target = { { "position", { position.x, position.y, position.z } } };
				if (value.Target.TargetKind == AnimationTarget::Kind::Joint)
					target["joint"] = fmt::format("{:016X}", value.Target.Joint);
				return target;
			}
		}
		return nullptr;
	}

	std::optional<AnimationID> ParseGraphIDHash(std::string_view text)
	{
		if (text.size() != 17 || text[0] != '#')
			return std::nullopt;
		AnimationID id = 0;
		for (const char digit : text.substr(1))
		{
			uint64_t value = 0;
			if (digit >= '0' && digit <= '9')
				value = static_cast<uint64_t>(digit - '0');
			else if (digit >= 'A' && digit <= 'F')
				value = static_cast<uint64_t>(digit - 'A' + 10);
			else if (digit >= 'a' && digit <= 'f')
				value = static_cast<uint64_t>(digit - 'a' + 10);
			else
				return std::nullopt;
			id = (id << 4) | value;
		}
		return id;
	}

	std::optional<GraphParameterType> GetValueParameterType(GraphValueType type)
	{
		switch (type)
		{
			case GraphValueType::Bool: return GraphParameterType::Bool;
			case GraphValueType::ID: return GraphParameterType::ID;
			case GraphValueType::Float: return GraphParameterType::Float;
			case GraphValueType::Vector: return GraphParameterType::Vector;
			case GraphValueType::Target: return GraphParameterType::Target;
			default: return std::nullopt;
		}
	}

	std::string_view FormatGraphValue(GraphValueType type, const GraphParameterValue& value, std::span<char> buffer)
	{
		switch (type)
		{
			case GraphValueType::Bool: return Write(buffer, value.Bool ? "true" : "false");
			case GraphValueType::ID: return value.ID == c_NoAnimationID ? Write(buffer, "none") : Format(buffer, "#{:08X}", static_cast<uint32_t>(value.ID >> 32));
			case GraphValueType::Float: return Format(buffer, "{:.3g}", std::abs(value.Float) < c_DrawnAsZero ? 0.0f : value.Float);
			case GraphValueType::Vector: return Format(buffer, "({:.2g}, {:.2g}, {:.2g})", value.Vector.x, value.Vector.y, value.Vector.z);
			case GraphValueType::Target:
			{
				if (!value.Target.IsSet())
					return Write(buffer, "unset");
				const glm::vec3& position = value.Target.Transform.Translation;
				return Format(buffer, "({:.2g}, {:.2g}, {:.2g})", position.x, position.y, position.z);
			}
			default: return Write(buffer, "");
		}
	}

	////////////////////////////////////////////////////////////////////////////////
	// AnimationGraphDebugView
	////////////////////////////////////////////////////////////////////////////////

	void AnimationGraphDebugView::Show(const AnimationGraphSnapshot* snapshot)
	{
		m_Snapshot = snapshot && snapshot->Definition ? snapshot : nullptr;
		if (m_Snapshot && m_Snapshot->Definition != m_Indexed)
			Index(m_Snapshot->Definition);
	}

	void AnimationGraphDebugView::Index(const Ref<const AnimationGraphDefinition>& definition)
	{
		m_Indexed = definition;
		m_Nodes.clear();
		m_Machines.clear();
		m_States.clear();
		m_Transitions.clear();
		const std::span<const AnimationNodeDefinition> nodes = definition->GetNodes();
		for (size_t index = 0; index < nodes.size(); index++)
			m_Nodes.emplace(nodes[index].Id, static_cast<GraphNodeIndex>(index));
		const std::span<const AnimationStateMachineDefinition> machines = definition->GetStateMachines();
		m_States.resize(machines.size());
		m_Transitions.resize(machines.size());
		for (size_t machine = 0; machine < machines.size(); machine++)
		{
			if (machines[machine].Node >= 0 && static_cast<size_t>(machines[machine].Node) < nodes.size())
				m_Machines.emplace(nodes[static_cast<size_t>(machines[machine].Node)].Id, static_cast<uint32_t>(machine));
			for (size_t state = 0; state < machines[machine].States.size(); state++)
				m_States[machine].emplace(machines[machine].States[state].Id, static_cast<uint32_t>(state));
			for (size_t transition = 0; transition < machines[machine].Transitions.size(); transition++)
				m_Transitions[machine].emplace(machines[machine].Transitions[transition].Id, static_cast<uint32_t>(transition));
		}
	}

	GraphNodeIndex AnimationGraphDebugView::FindNodeIndex(std::string_view id) const
	{
		if (!m_Snapshot)
			return c_NoGraphNode;
		const auto it = m_Nodes.find(id);
		return it != m_Nodes.end() && static_cast<size_t>(it->second) < m_Snapshot->Nodes.size() ? it->second : c_NoGraphNode;
	}

	const AnimationGraphNodeDebug* AnimationGraphDebugView::FindNode(std::string_view id) const
	{
		const GraphNodeIndex index = FindNodeIndex(id);
		return index != c_NoGraphNode ? &m_Snapshot->Nodes[static_cast<size_t>(index)] : nullptr;
	}

	int32_t AnimationGraphDebugView::FindMachine(std::string_view machine) const
	{
		if (!m_Snapshot)
			return -1;
		const auto it = m_Machines.find(machine);
		return it != m_Machines.end() && it->second < m_Snapshot->Machines.size() ? static_cast<int32_t>(it->second) : -1;
	}

	std::optional<AnimationGraphDebugView::StateInfo> AnimationGraphDebugView::FindState(std::string_view machine, std::string_view state) const
	{
		const int32_t machineIndex = FindMachine(machine);
		if (machineIndex < 0)
			return std::nullopt;
		const auto it = m_States[static_cast<size_t>(machineIndex)].find(state);
		if (it == m_States[static_cast<size_t>(machineIndex)].end())
			return std::nullopt;
		const AnimationGraphMachineDebug& debug = m_Snapshot->Machines[static_cast<size_t>(machineIndex)];
		const std::span<const float> weights = m_Snapshot->GetStateWeights(debug);
		StateInfo info;
		info.Active = debug.ActiveState == static_cast<int32_t>(it->second);
		info.Weight = it->second < weights.size() ? weights[it->second] : 0.0f;
		if (info.Active)
		{
			info.Elapsed = debug.ActiveStateElapsed;
			info.NormalizedTime = debug.ActiveStateNormalizedTime;
		}
		return info;
	}

	std::optional<AnimationGraphDebugView::TransitionInfo> AnimationGraphDebugView::FindTransition(std::string_view machine, std::string_view transition) const
	{
		const int32_t machineIndex = FindMachine(machine);
		if (machineIndex < 0)
			return std::nullopt;
		const auto it = m_Transitions[static_cast<size_t>(machineIndex)].find(transition);
		if (it == m_Transitions[static_cast<size_t>(machineIndex)].end())
			return std::nullopt;
		const AnimationGraphMachineDebug& debug = m_Snapshot->Machines[static_cast<size_t>(machineIndex)];
		for (uint32_t index = 0; index < debug.TransitionCount; index++)
		{
			const AnimationGraphTransitionDebug& entry = debug.Transitions[index];
			if (entry.Transition == static_cast<int32_t>(it->second))
				return TransitionInfo { entry.Progress, entry.Weight, entry.Duration };
		}
		return std::nullopt;
	}

	////////////////////////////////////////////////////////////////////////////////
	// AnimationDebugger
	////////////////////////////////////////////////////////////////////////////////

	void AnimationDebugger::SetTarget(UUID entity)
	{
		m_Target = entity;
		m_TargetFrame = m_Frame;
	}

	void AnimationDebugger::Update(Scene* runtimeScene)
	{
		m_Frame++;
		// Set during the previous frame's drawing, or let go.
		if (m_Target != UUID::Null() && m_TargetFrame + 1 < m_Frame)
			m_Target = UUID::Null();

		AnimationSystem* system = runtimeScene ? runtimeScene->GetSystem<AnimationSystem>() : nullptr;
		if (m_DebuggedScene != runtimeScene)
		{
			// The scene debugged before is gone (play stopped or replaced it): nothing to undo there.
			m_DebuggedScene = runtimeScene;
			m_Debugged = UUID::Null();
		}
		if (!system)
			return;
		if (m_Debugged != m_Target && m_Debugged != UUID::Null())
		{
			if (const Entity previous = runtimeScene->GetEntityByUUID(m_Debugged))
				system->SetGraphDebugging(previous, false);
			m_Debugged = UUID::Null();
		}
		if (m_Target == UUID::Null())
			return;
		const Entity target = runtimeScene->GetEntityByUUID(m_Target);
		// Until the animation system knows the animator (it is made when the game starts), asked again every frame.
		if (target && (system->IsGraphDebugging(target) || system->SetGraphDebugging(target, true)))
			m_Debugged = m_Target;
	}

	Ref<AnimationGraphRecording> AnimationDebugger::StartRecording(Scene& scene, Entity animator, uint32_t capacity, std::string& outError)
	{
		AnimationSystem* system = scene.GetSystem<AnimationSystem>();
		if (!system)
		{
			outError = "The scene runs no animation system";
			return nullptr;
		}
		const AnimationGraphInstance* instance = system->FindGraphInstance(animator);
		if (!instance)
		{
			outError = fmt::format("'{}' plays no animation graph (its Animator has no graph controller, is inactive, or its graph is still loading)",
				animator.GetName());
			return nullptr;
		}

		// Room for it: the animator's earlier recording goes, then stopped ones, the oldest first. Recordings under way stay.
		const Ref<const AnimationGraphDefinition>& definition = instance->GetSharedDefinition();
		const size_t bytes = AnimationGraphRecording::GetCapacityFor(definition, capacity) * AnimationGraphRecording::GetSlotBytes(definition);
		const UUID id = animator.GetUUID();
		std::vector<Recording> kept = m_Recordings;
		std::erase_if(kept, [id](const Recording& entry) { return entry.Entity == id; });
		const auto used = [&kept]()
		{
			size_t total = 0;
			for (const Recording& entry : kept)
				total += entry.Updates->GetMemoryBytes();
			return total;
		};
		while (!kept.empty() && (kept.size() >= c_MaxRecordings || used() + bytes > c_MaxBytes))
		{
			const auto stopped = std::find_if(kept.begin(), kept.end(), [](const Recording& entry) { return !entry.Updates->IsActive(); });
			if (stopped == kept.end())
			{
				outError = fmt::format("{} animators are being recorded ({} MiB): stop one (animation.record with action stop) before recording '{}'",
					kept.size(), used() >> 20, animator.GetName());
				return nullptr;
			}
			kept.erase(stopped);
		}
		static_assert(AnimationGraphRecording::c_MaxBytes <= c_MaxBytes, "One recording always fits once the others are dropped");

		Ref<AnimationGraphRecording> updates = system->StartGraphRecording(animator, capacity);
		if (!updates)
		{
			outError = fmt::format("'{}' plays no animation graph (its Animator has no graph controller, is inactive, or its graph is still loading)",
				animator.GetName());
			return nullptr;
		}
		m_Recordings = std::move(kept);
		Recording& entry = m_Recordings.emplace_back();
		entry.Entity = id;
		entry.Name = animator.GetName();
		entry.Controller = animator.HasComponent<AnimatorComponent>() ? animator.GetComponent<AnimatorComponent>().Controller : UUID::Null();
		entry.Updates = std::move(updates);
		return entry.Updates;
	}

	size_t AnimationDebugger::GetMemoryBytes() const
	{
		size_t bytes = 0;
		for (const Recording& entry : m_Recordings)
			bytes += entry.Updates->GetMemoryBytes();
		return bytes;
	}

	const AnimationDebugger::Recording* AnimationDebugger::FindRecordingEntry(UUID entity) const
	{
		for (const Recording& entry : m_Recordings)
		{
			if (entry.Entity == entity)
				return &entry;
		}
		return nullptr;
	}

	Ref<AnimationGraphRecording> AnimationDebugger::StopRecording(Scene& scene, Entity animator)
	{
		AnimationSystem* system = scene.GetSystem<AnimationSystem>();
		return system ? system->StopGraphRecording(animator) : nullptr;
	}

	Ref<AnimationGraphRecording> AnimationDebugger::FindRecording(UUID entity) const
	{
		const Recording* entry = FindRecordingEntry(entity);
		return entry ? entry->Updates : nullptr;
	}

	void AnimationDebugger::Clear()
	{
		m_Recordings.clear();
		m_Target = UUID::Null();
		m_Debugged = UUID::Null();
		m_DebuggedScene = nullptr;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Descriptions
	////////////////////////////////////////////////////////////////////////////////

	nlohmann::json DescribeGraphSnapshot(const AnimationGraphSnapshot& snapshot)
	{
		nlohmann::json result = { { "update", snapshot.Update }, { "deltaTime", snapshot.DeltaTime }, { "posed", snapshot.Posed } };
		if (!snapshot.Definition)
			return result;
		const AnimationGraphDefinition& definition = *snapshot.Definition;

		const auto describeTransform = [](const AnimationTransform& transform)
		{
			return nlohmann::json { { "translation", { transform.Translation.x, transform.Translation.y, transform.Translation.z } },
				{ "rotation", { transform.Rotation.x, transform.Rotation.y, transform.Rotation.z, transform.Rotation.w } } };
		};
		result["rootMotion"] = describeTransform(snapshot.RootMotion);
		result["worldTransform"] = describeTransform(snapshot.WorldTransform);

		// The parameters as the update began; the triggers it consumed are set there and listed.
		nlohmann::json parameters = nlohmann::json::object();
		nlohmann::json consumed = nlohmann::json::array();
		for (size_t index = 0; index < definition.GetParameters().size() && index < snapshot.Parameters.size(); index++)
		{
			const AnimationParameterDefinition& parameter = definition.GetParameters()[index];
			parameters[parameter.Name] = DescribeGraphValue(parameter.Type, snapshot.Parameters[index]);
			if (index < snapshot.ConsumedTriggers.size() && snapshot.ConsumedTriggers[index] != 0)
				consumed.push_back(parameter.Name);
		}
		result["parameters"] = std::move(parameters);
		result["consumedTriggers"] = std::move(consumed);

		// The nodes the update ran, in the definition's order (inputs before the nodes that read them).
		nlohmann::json nodes = nlohmann::json::array();
		for (size_t index = 0; index < snapshot.Nodes.size(); index++)
		{
			const AnimationGraphNodeDebug& debug = snapshot.Nodes[index];
			if (!debug.Active)
				continue;
			const AnimationNodeDefinition& node = definition.GetNode(static_cast<GraphNodeIndex>(index));
			nlohmann::json entry = { { "id", node.Id }, { "path", node.Path }, { "type", node.Descriptor ? node.Descriptor->Name : std::string() } };
			const GraphValueType output = node.Descriptor ? node.Descriptor->Output : GraphValueType::Unknown;
			if (output == GraphValueType::Pose || output == GraphValueType::Layer)
				entry["weight"] = debug.Weight;
			if (output == GraphValueType::Pose)
			{
				entry["time"] = debug.CurrentTime;
				entry["duration"] = debug.Duration;
				entry["syncTime"] = { { "event", debug.SyncTime.EventIndex }, { "percent", debug.SyncTime.PercentageThrough } };
			}
			if (debug.HasValue)
			{
				if (const std::optional<GraphParameterType> type = GetValueParameterType(output))
					entry["value"] = DescribeGraphValue(*type, debug.Value);
			}
			nodes.push_back(std::move(entry));
		}
		result["nodes"] = std::move(nodes);

		nlohmann::json machines = nlohmann::json::array();
		for (size_t index = 0; index < snapshot.Machines.size() && index < definition.GetStateMachines().size(); index++)
		{
			const AnimationGraphMachineDebug& debug = snapshot.Machines[index];
			const AnimationStateMachineDefinition& machine = definition.GetStateMachines()[index];
			if (debug.ActiveState < 0 || static_cast<size_t>(debug.ActiveState) >= machine.States.size())
				continue;
			nlohmann::json weights = nlohmann::json::object();
			const std::span<const float> stateWeights = snapshot.GetStateWeights(debug);
			for (size_t state = 0; state < stateWeights.size() && state < machine.States.size(); state++)
			{
				if (stateWeights[state] > 0.0f)
					weights[machine.States[state].Name] = stateWeights[state];
			}
			nlohmann::json transitions = nlohmann::json::array();
			for (uint32_t transition = 0; transition < debug.TransitionCount; transition++)
			{
				const AnimationGraphTransitionDebug& entry = debug.Transitions[transition];
				const bool known = entry.Target >= 0 && static_cast<size_t>(entry.Target) < machine.States.size();
				transitions.push_back({ { "to", known ? machine.States[static_cast<size_t>(entry.Target)].Name : std::string() },
					{ "forced", entry.Transition < 0 }, { "progress", entry.Progress }, { "weight", entry.Weight }, { "duration", entry.Duration } });
			}
			const std::string& path = machine.Node >= 0 ? definition.GetNode(machine.Node).Path : std::string();
			machines.push_back({ { "node", path }, { "state", machine.States[static_cast<size_t>(debug.ActiveState)].Name },
				{ "elapsed", debug.ActiveStateElapsed }, { "normalizedTime", debug.ActiveStateNormalizedTime }, { "stateWeights", std::move(weights) },
				{ "transitions", std::move(transitions) } });
		}
		result["stateMachines"] = std::move(machines);

		nlohmann::json tasks = nlohmann::json::array();
		for (const AnimationGraphTaskDebug& task : snapshot.GetTasks())
		{
			const bool known = task.Node >= 0 && static_cast<size_t>(task.Node) < definition.GetNodes().size();
			tasks.push_back({ { "name", task.Name }, { "node", known ? definition.GetNode(task.Node).Path : std::string() },
				{ "stage", StageToString(task.Complete ? task.ActualStage : task.Stage) }, { "complete", task.Complete },
				{ "microseconds", task.Microseconds } });
		}
		result["tasks"] = std::move(tasks);
		result["taskMicroseconds"] = snapshot.TaskMicroseconds;

		nlohmann::json events = nlohmann::json::array();
		for (const AnimationGraphEventDebug& event : snapshot.GetEvents())
		{
			events.push_back({ { "name", std::string(event.GetName()) }, { "status", AnimationEventDebugStatusToString(event.Status) },
				{ "graphEvent", event.IsGraphEvent }, { "weight", event.Weight }, { "activeBranch", event.IsFromActiveBranch }, { "ignored", event.IsIgnored } });
		}
		result["events"] = std::move(events);
		result["droppedEvents"] = snapshot.DroppedEvents;
		return result;
	}

}
