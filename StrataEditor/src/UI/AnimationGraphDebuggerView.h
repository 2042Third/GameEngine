// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp
// (DrawDebuggerWindow, DrawRecorderUI), Code/Engine/Animation/Debug/DebugView_Animation.cpp (DrawGraphActiveTasksDebugView,
// DrawSampledGraphEventsView)
#pragma once

#include <Strata/Animation/Graph/AnimationGraphDebug.h>
#include <Strata/Core/Base.h>
#include <Strata/Core/UUID.h>

#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Strata
{

	class AnimationGraphDefinition;
	class AnimationGraphEditorState;
	class AnimationGraphInstance;
	struct AnimationParameterDefinition;
	struct EditorPanelContext;

	// The Debugger panel's contents (Esoterica's graph debugger window), for the animator the graph editor debugs
	// (AnimationGraphEditorState::GetDebugTarget): what it shows (live, or a recorded update), the recorder (record and stop
	// through animation.record, step back and forward, a scrub slider over the recorded updates, back to live), a choice of
	// the recordings of animators that played the graph (also gone ones the game spawned), the update's root motion, the
	// parameters (live: the game's current values, set through animation.setParameter, drags when they end; otherwise the
	// values the reviewed update began with; triggers it consumed marked), the update's pose tasks with their times, its
	// events (entered, continued, exited) and a log of the events that entered and exited, update by update. Widgets record
	// probes: "AnimationGraph.Debugger.Record", ".Stop", ".StepBack", ".StepForward", ".Live", ".Scrub", ".Recordings",
	// ".RootMotion", ".Parameter.<name>" (its value, ", consumed" after a consumed trigger's), ".Task.<index>",
	// ".Event.<index>", ".Log.<index>".
	class AnimationGraphDebuggerView
	{
	public:
		// Entries the event log keeps (the oldest go).
		static constexpr size_t c_LogCapacity = 256;

		struct LogEntry
		{
			uint64_t Update = 0;
			AnimationEventDebugStatus Status = AnimationEventDebugStatus::Entered;
			std::array<char, AnimationGraphEventDebug::c_MaxNameLength + 1> Name {};
		};

		AnimationGraphDebuggerView();

		void Draw(EditorPanelContext& context, AnimationGraphEditorState& state);

		// The log, oldest first.
		size_t GetLogCount() const { return m_LogCount; }
		const LogEntry& GetLogEntry(size_t index) const { return m_Log[(m_LogStart + index) % c_LogCapacity]; }
	private:
		static constexpr size_t c_NoParameter = ~size_t(0);

		// `canRecord`: the animator runs in the game (recording starts, live can be shown).
		void DrawRecorder(EditorPanelContext& context, AnimationGraphEditorState& state, const AnimationGraphRecording* recording, bool live, bool canRecord);
		// `sameLine`: after what the line shows already.
		void DrawRecordings(EditorPanelContext& context, AnimationGraphEditorState& state, bool sameLine);
		void DrawRootMotion(const AnimationGraphSnapshot& snapshot);
		// `live`: the running game's instance, whose current values are shown and edited (null: the snapshot's, read only).
		void DrawParameters(EditorPanelContext& context, AnimationGraphEditorState& state, const AnimationGraphSnapshot& snapshot, const AnimationGraphInstance* live);
		void FinishEdit(EditorPanelContext& context, AnimationGraphEditorState& state, const AnimationParameterDefinition& parameter, size_t index);
		void DrawTasks(const AnimationGraphSnapshot& snapshot);
		void DrawEvents(const AnimationGraphSnapshot& snapshot);
		void DrawLog();
		void LogEvents(const AnimationGraphSnapshot& snapshot);
		void SetParameter(EditorPanelContext& context, AnimationGraphEditorState& state, const std::string& name, nlohmann::json value);
	private:
		std::array<LogEntry, c_LogCapacity> m_Log {};
		size_t m_LogStart = 0;
		size_t m_LogCount = 0;
		UUID m_LogTarget = UUID::Null();
		uint64_t m_LoggedUpdate = 0;
		// Probe keys per parameter, made once per definition.
		Ref<const AnimationGraphDefinition> m_KeysDefinition;
		std::vector<std::string> m_ParameterKeys;
		std::string m_RecordTooltip;
		// A Float or Vector parameter being dragged, with its value (sent when the drag ends).
		size_t m_EditedParameter = c_NoParameter;
		GraphParameterValue m_EditedValue;
		// An ID parameter being typed in, with its text (other rows show an empty field).
		size_t m_IDParameter = c_NoParameter;
		std::string m_IDText;
		std::string m_IDScratch;
	};

}
