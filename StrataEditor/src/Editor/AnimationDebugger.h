// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp (the
// debugger's target and its recorder), Code/EngineTools/Animation/ToolsGraph/Animation_ToolsGraph_UserContext.h (debug
// information found by the document's ids)
#pragma once

#include <Strata/Animation/Graph/AnimationGraphDebug.h>
#include <Strata/Animation/Graph/AnimationGraphTypes.h>
#include <Strata/Animation/Graph/GraphContext.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>
#include <Strata/Core/UUID.h>

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class AnimationGraphDefinition;
	class Entity;
	class Scene;

	// A graph parameter's (or a value node's) value as JSON: a number, a bool, an id (its hash as "#" and 16 hex digits: ids keep
	// no names at run time; animation.preview and animation.setParameter take the same text back), a vector [x, y, z], or a
	// target (null while unset).
	nlohmann::json DescribeGraphValue(GraphParameterType type, const GraphParameterValue& value);
	// An id's hash as DescribeGraphValue writes it ("#" and 16 hex digits, either case); nothing for other text.
	std::optional<AnimationID> ParseGraphIDHash(std::string_view text);
	// The parameter type that holds a value node's output (Bool for Bool, and so on); nothing for outputs that are no values.
	std::optional<GraphParameterType> GetValueParameterType(GraphValueType type);
	// A value node's value as short text for a canvas ("0.25", "true", "(1, 2, 3)", "#3F2A..." for ids), written into
	// `buffer` (cut to fit). Returns the text.
	std::string_view FormatGraphValue(GraphValueType type, const GraphParameterValue& value, std::span<char> buffer);

	// What the graph editor shows of one update of a graph animator (a live snapshot or a recorded one), found by the
	// document's ids: a node's debug information by its id, a state or transition by the id of its machine's node and its
	// own. The indexes are built once per definition; showing another update of it copies nothing. Main thread.
	class AnimationGraphDebugView
	{
	public:
		struct StateInfo
		{
			bool Active = false; // The machine's active state
			float Weight = 0.0f; // Its share of the machine's pose
			float Elapsed = 0.0f;           // Seconds in the state (the active one)
			double NormalizedTime = 0.0;    // The active state's
		};

		struct TransitionInfo
		{
			float Progress = 0.0f;
			float Weight = 0.0f;
			float Duration = 0.0f;
		};

		// Shows a snapshot (null: nothing, the views draw no debug information). It must stay valid while the frame draws.
		void Show(const AnimationGraphSnapshot* snapshot);
		bool IsShown() const { return m_Snapshot != nullptr; }
		const AnimationGraphSnapshot* GetSnapshot() const { return m_Snapshot; }

		// A node's debug information by its document id (null when nothing is shown or the graph has no such node: the
		// document changed since the graph was made, or the root does not reach it).
		const AnimationGraphNodeDebug* FindNode(std::string_view id) const;
		GraphNodeIndex FindNodeIndex(std::string_view id) const;
		// A state machine's state or transition under way, by the machine node's document id and the state's or transition's.
		std::optional<StateInfo> FindState(std::string_view machine, std::string_view state) const;
		std::optional<TransitionInfo> FindTransition(std::string_view machine, std::string_view transition) const;
		// The machine's index in the snapshot by its node's document id (-1 when there is none).
		int32_t FindMachine(std::string_view machine) const;
	private:
		void Index(const Ref<const AnimationGraphDefinition>& definition);
	private:
		const AnimationGraphSnapshot* m_Snapshot = nullptr;
		Ref<const AnimationGraphDefinition> m_Indexed;
		std::map<std::string, GraphNodeIndex, std::less<>> m_Nodes;
		std::map<std::string, uint32_t, std::less<>> m_Machines;
		std::vector<std::map<std::string, uint32_t, std::less<>>> m_States;      // Per machine
		std::vector<std::map<std::string, uint32_t, std::less<>>> m_Transitions; // Per machine
	};

	// The editor's animation graph debugger (Esoterica's graph debugger): the animator the graph editor debugs, kept debugged
	// in the running scene while a view shows it (AnimationSystem::SetGraphDebugging), and the recordings of animators'
	// updates (animation.record, the Debugger panel), kept by entity so that they can be reviewed after play stops. Main
	// thread.
	class AnimationDebugger
	{
	public:
		// The recordings kept: each holds up to AnimationGraphRecording::c_MaxCapacity snapshots and c_MaxBytes.
		static constexpr size_t c_MaxRecordings = 8;
		// The memory all recordings kept may take together. A new recording drops stopped ones (the oldest first) to fit;
		// recordings under way are never dropped: when they leave no room, a new one is refused.
		static constexpr size_t c_MaxBytes = size_t(256) << 20;

		// A recording kept, with what it recorded: the animator, its name and its controller when the recording started (the
		// animator may be gone since: one a script spawned, after play stopped).
		struct Recording
		{
			UUID Entity = UUID::Null();
			std::string Name;
			AssetHandle Controller = UUID::Null();
			Ref<AnimationGraphRecording> Updates;
		};

		// The animator the graph editor shows (Null: none). Views set it every frame they show it: one not set again for a
		// frame is let go, so animators of closed views are not snapshotted.
		void SetTarget(UUID entity);
		UUID GetTarget() const { return m_Target; }
		// Once per frame, after the running scene's update (EditorContext::Update; null while nothing runs): the target is
		// debugged in it, the previous one no longer.
		void Update(Scene* runtimeScene);

		// Starts recording an animator of the running scene (a new recording replaces its earlier one). Null with the reason
		// for animators without a running graph, and when recordings under way leave no room (c_MaxRecordings, c_MaxBytes).
		Ref<AnimationGraphRecording> StartRecording(Scene& scene, Entity animator, uint32_t capacity, std::string& outError);
		// Stops it; the recording stays (FindRecording). Null when it was not recording.
		Ref<AnimationGraphRecording> StopRecording(Scene& scene, Entity animator);
		// An animator's latest recording of this session (null for none), found by its entity's id: also once the entity is
		// gone.
		Ref<AnimationGraphRecording> FindRecording(UUID entity) const;
		const Recording* FindRecordingEntry(UUID entity) const;
		// The recordings kept, oldest first.
		std::span<const Recording> GetRecordings() const { return m_Recordings; }
		// The memory the recordings kept take.
		size_t GetMemoryBytes() const;
		// Drops every recording (another project).
		void Clear();
	private:
		UUID m_Target = UUID::Null();
		uint64_t m_Frame = 0;
		uint64_t m_TargetFrame = 0;
		Scene* m_DebuggedScene = nullptr;
		UUID m_Debugged = UUID::Null();
		std::vector<Recording> m_Recordings; // Oldest first
	};

	// An update of a graph animator for agents (animation.debug): parameters, the active nodes with their weights, times
	// and values, the state machines, the tasks with their times and the events.
	nlohmann::json DescribeGraphSnapshot(const AnimationGraphSnapshot& snapshot);

}
