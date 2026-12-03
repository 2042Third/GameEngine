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
	struct EditorPanelContext;

	// The Debugger panel's contents (Esoterica's graph debugger window), for the animator the graph editor debugs
	// (AnimationGraphEditorState::GetDebugTarget): what it shows (live, or a recorded update), the recorder (record and stop
	// through animation.record, step back and forward, a scrub slider over the recorded updates, back to live), the
	// parameters (live values set through animation.setParameter while the game plays; the recorded ones shown otherwise),
	// the update's pose tasks with their times, its events (entered, continued, exited) and a log of the events that entered
	// and exited, update by update. Widgets record probes: "AnimationGraph.Debugger.Record", ".Stop", ".StepBack",
	// ".StepForward", ".Live", ".Scrub", ".Parameter.<name>", ".Task.<index>", ".Event.<index>", ".Log.<index>".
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

		void Draw(EditorPanelContext& context, AnimationGraphEditorState& state);

		// The log, oldest first.
		size_t GetLogCount() const { return m_LogCount; }
		const LogEntry& GetLogEntry(size_t index) const { return m_Log[(m_LogStart + index) % c_LogCapacity]; }
	private:
		void DrawRecorder(EditorPanelContext& context, AnimationGraphEditorState& state, const AnimationGraphRecording* recording, bool live);
		void DrawParameters(EditorPanelContext& context, AnimationGraphEditorState& state, const AnimationGraphSnapshot& snapshot, bool editable);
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
		std::string m_IDText; // An ID parameter being typed
	};

}
