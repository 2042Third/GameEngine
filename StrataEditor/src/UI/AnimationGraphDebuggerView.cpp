// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp,
// Code/Engine/Animation/Debug/DebugView_Animation.cpp
#include "UI/AnimationGraphDebuggerView.h"

#include "Editor/AnimationDebugger.h"
#include "Editor/EditorContext.h"
#include "UI/AnimationGraphEditor.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/Graph/AnimationGraphDefinition.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cstring>

namespace Strata
{

	namespace
	{

		const char* StageName(PoseTaskStage stage)
		{
			switch (stage)
			{
				case PoseTaskStage::Any: return "Any";
				case PoseTaskStage::PrePhysics: return "Pre-physics";
				case PoseTaskStage::PostPhysics: return "Post-physics";
			}
			return "Any";
		}

		ImVec4 StatusColor(AnimationEventDebugStatus status)
		{
			const UI::ThemeColors& colors = UI::GetThemeColors();
			switch (status)
			{
				case AnimationEventDebugStatus::Entered: return colors.Success;
				case AnimationEventDebugStatus::Continued: return colors.Text;
				case AnimationEventDebugStatus::Exited: return colors.TextSecondary;
			}
			return colors.Text;
		}

	}

	void AnimationGraphDebuggerView::Draw(EditorPanelContext& context, AnimationGraphEditorState& state)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		EditorContext& editor = context.Context;
		const UUID target = state.GetDebugTarget();
		const Entity entity = target != UUID::Null() ? editor.GetActiveScene()->GetEntityByUUID(target) : Entity();
		if (!entity)
		{
			UI::CenteredText("AnimationGraph.Debugger.Empty", editor.IsPlaying() ? "Select an animator that plays this graph to debug it"
				: "Play the scene and select an animator that plays this graph to debug it", colors.TextSecondary);
			return;
		}
		const Ref<AnimationGraphRecording> recording = editor.GetAnimationDebugger().FindRecording(target);
		const bool live = editor.IsPlaying() && state.GetReviewIndex() < 0;
		const AnimationGraphSnapshot* snapshot = state.GetDebugView().GetSnapshot();

		// Who is debugged, and what is shown of it.
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(entity.GetName().c_str());
		ImGui::SameLine();
		if (live)
			UI::Pill("AnimationGraph.Debugger.Mode", Icons::Radio, "Live", colors.Success, "The running game's latest update");
		else if (snapshot && recording)
			UI::Pill("AnimationGraph.Debugger.Mode", Icons::History, "Review", colors.Info, "An update of the recording");
		else
			UI::Pill("AnimationGraph.Debugger.Mode", Icons::Circle, "Nothing to show", colors.TextSecondary, "Play the scene, or record the animator");

		DrawRecorder(context, state, recording.get(), live);
		if (!snapshot)
			return;
		if (target != m_LogTarget)
		{
			m_LogTarget = target;
			m_LogStart = 0;
			m_LogCount = 0;
			m_LoggedUpdate = 0;
		}
		if (live)
			LogEvents(*snapshot);

		// Three columns that scroll on their own, so that a short panel (docked with the Console) shows each: the parameters,
		// the pose tasks, the events and their log.
		if (!ImGui::BeginTable("##DebuggerColumns", 3, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV, ImVec2(0.0f, ImGui::GetContentRegionAvail().y)))
			return;
		ImGui::TableNextColumn();
		if (ImGui::BeginChild("##ParametersColumn"))
			DrawParameters(context, state, *snapshot, live);
		ImGui::EndChild();
		ImGui::TableNextColumn();
		if (ImGui::BeginChild("##TasksColumn"))
			DrawTasks(*snapshot);
		ImGui::EndChild();
		ImGui::TableNextColumn();
		if (ImGui::BeginChild("##EventsColumn"))
		{
			DrawEvents(*snapshot);
			DrawLog();
		}
		ImGui::EndChild();
		ImGui::EndTable();
	}

	void AnimationGraphDebuggerView::DrawRecorder(EditorPanelContext& context, AnimationGraphEditorState& state, const AnimationGraphRecording* recording, bool live)
	{
		ImGui::SameLine();
		EditorContext& editor = context.Context;
		const nlohmann::json entity = UUIDToJson(state.GetDebugTarget());
		const bool playing = editor.IsPlaying();
		const bool recordingNow = recording && recording->IsActive() && playing;
		if (recordingNow)
		{
			if (UI::IconButton("AnimationGraph.Debugger.Stop", Icons::Square, "Stop recording (the recorded updates stay to be reviewed)"))
				RunEditorCommand(editor, context.Commands, "animation.record", { { "entity", entity }, { "action", "stop" } });
		}
		else if (UI::IconButton("AnimationGraph.Debugger.Record", Icons::CircleDot, "Record the animator's updates (the last 600)", playing))
		{
			if (!RunEditorCommand(editor, context.Commands, "animation.record", { { "entity", entity }, { "action", "start" } }).is_null())
				state.SetReviewIndex(-1);
		}

		const uint32_t count = recording ? recording->GetCount() : 0;
		const int32_t last = static_cast<int32_t>(count) - 1;
		// The update reviewed: the one chosen, else the newest (after the game stopped).
		const int32_t shown = state.GetReviewIndex() >= 0 ? std::min(state.GetReviewIndex(), last) : (live ? -1 : last);
		ImGui::SameLine();
		if (UI::IconButton("AnimationGraph.Debugger.StepBack", Icons::StepBack, "The update before", count > 0 && shown != 0))
			state.SetReviewIndex(shown < 0 ? last : shown - 1);
		ImGui::SameLine();
		if (UI::IconButton("AnimationGraph.Debugger.StepForward", Icons::StepForward, "The update after", count > 0 && shown >= 0 && shown < last))
			state.SetReviewIndex(shown + 1);
		ImGui::SameLine();
		if (UI::IconButton("AnimationGraph.Debugger.Live", Icons::Radio, "Back to the running game's latest update", playing && !live))
			state.SetReviewIndex(-1);

		ImGui::SameLine();
		if (count == 0)
		{
			ImGui::AlignTextToFramePadding();
			ImGui::TextDisabled(recordingNow ? "Recording..." : "No recorded updates");
			return;
		}
		// The timeline: one step per recorded update (Esoterica's recorder slider).
		int32_t index = shown >= 0 ? shown : last;
		ImGui::SetNextItemWidth(-FLT_MIN);
		const std::string label = fmt::format("Update {}/{}", index + 1, count);
		if (ImGui::SliderInt("##Scrub", &index, 0, last, label.c_str(), ImGuiSliderFlags_AlwaysClamp))
			state.SetReviewIndex(index);
		UI::ItemProbe::Record("AnimationGraph.Debugger.Scrub", true, 0, label);
		if (shown >= 0 && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
		{
			const AnimationGraphSnapshot& reviewed = recording->Get(static_cast<uint32_t>(shown));
			ImGui::SetTooltip("Update %llu, delta time %.4f s%s", static_cast<unsigned long long>(reviewed.Update), reviewed.DeltaTime,
				recordingNow ? " (recording: the updates move as new ones come)" : "");
		}
	}

	void AnimationGraphDebuggerView::SetParameter(EditorPanelContext& context, AnimationGraphEditorState& state, const std::string& name, nlohmann::json value)
	{
		RunEditorCommand(context.Context, context.Commands, "animation.setParameter",
			{ { "entity", UUIDToJson(state.GetDebugTarget()) }, { "parameter", name }, { "value", std::move(value) } });
	}

	void AnimationGraphDebuggerView::DrawParameters(EditorPanelContext& context, AnimationGraphEditorState& state, const AnimationGraphSnapshot& snapshot, bool editable)
	{
		const AnimationGraphDefinition& definition = *snapshot.Definition;
		const std::span<const AnimationParameterDefinition> parameters = definition.GetParameters();
		if (m_KeysDefinition != snapshot.Definition)
		{
			m_KeysDefinition = snapshot.Definition;
			m_ParameterKeys.clear();
			for (const AnimationParameterDefinition& parameter : parameters)
				m_ParameterKeys.push_back(fmt::format("AnimationGraph.Debugger.Parameter.{}", parameter.Name));
		}
		if (!UI::SectionHeader("AnimationGraph.Debugger.Parameters", "Parameters"))
			return;
		if (parameters.empty())
		{
			ImGui::TextDisabled("The graph has no parameters");
			return;
		}
		if (!ImGui::BeginTable("##DebugParameters", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
			return;
		ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 1.0f);
		ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 2.0f);
		ImGui::BeginDisabled(!editable);
		for (size_t index = 0; index < parameters.size() && index < snapshot.Parameters.size(); index++)
		{
			const AnimationParameterDefinition& parameter = parameters[index];
			GraphParameterValue value = snapshot.Parameters[index];
			ImGui::PushID(static_cast<int>(index));
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted(parameter.Name.c_str());
			ImGui::TableNextColumn();
			ImGui::SetNextItemWidth(-FLT_MIN);
			std::array<char, 64> text {};
			std::string_view shown;
			switch (parameter.Type)
			{
				case GraphParameterType::Float:
					if (ImGui::DragFloat("##Value", &value.Float, 0.01f))
						SetParameter(context, state, parameter.Name, value.Float);
					shown = FormatGraphValue(GraphValueType::Float, value, text);
					break;
				case GraphParameterType::Bool:
				case GraphParameterType::Trigger:
					if (ImGui::Checkbox("##Value", &value.Bool))
						SetParameter(context, state, parameter.Name, value.Bool);
					shown = FormatGraphValue(GraphValueType::Bool, value, text);
					break;
				case GraphParameterType::ID:
				{
					shown = FormatGraphValue(GraphValueType::ID, value, text);
					// Ids keep no names at run time: the hash shows, a name typed sets it (Enter).
					if (ImGui::InputTextWithHint("##Value", std::string(shown).c_str(), &m_IDText, ImGuiInputTextFlags_EnterReturnsTrue))
					{
						SetParameter(context, state, parameter.Name, m_IDText);
						m_IDText.clear();
					}
					break;
				}
				case GraphParameterType::Vector:
					if (ImGui::DragFloat3("##Value", &value.Vector.x, 0.01f))
						SetParameter(context, state, parameter.Name, nlohmann::json::array({ value.Vector.x, value.Vector.y, value.Vector.z }));
					shown = FormatGraphValue(GraphValueType::Vector, value, text);
					break;
				case GraphParameterType::Target:
					shown = FormatGraphValue(GraphValueType::Target, value, text);
					ImGui::TextUnformatted(shown.data(), shown.data() + shown.size());
					break;
			}
			UI::ItemProbe::Record(m_ParameterKeys[index], editable, 0, shown);
			ImGui::PopID();
		}
		ImGui::EndDisabled();
		ImGui::EndTable();
	}

	void AnimationGraphDebuggerView::DrawTasks(const AnimationGraphSnapshot& snapshot)
	{
		const std::span<const AnimationGraphTaskDebug> tasks = snapshot.GetTasks();
		const std::string summary = fmt::format("{} tasks, {:.1f} \xC2\xB5s", tasks.size(), snapshot.TaskMicroseconds);
		if (!UI::SectionHeader("AnimationGraph.Debugger.Tasks", "Pose tasks", ImGuiTreeNodeFlags_DefaultOpen, summary))
			return;
		if (tasks.empty())
		{
			ImGui::TextDisabled("The update recorded no pose tasks");
			return;
		}
		const AnimationGraphDefinition& definition = *snapshot.Definition;
		if (!ImGui::BeginTable("##DebugTasks", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
			return;
		ImGui::TableSetupColumn("Task", ImGuiTableColumnFlags_WidthStretch, 1.5f);
		ImGui::TableSetupColumn("Node", ImGuiTableColumnFlags_WidthStretch, 2.0f);
		ImGui::TableSetupColumn("Stage", ImGuiTableColumnFlags_WidthStretch, 1.0f);
		ImGui::TableSetupColumn("\xC2\xB5s", ImGuiTableColumnFlags_WidthStretch, 0.7f);
		ImGui::TableHeadersRow();
		ImGuiListClipper clipper;
		clipper.Begin(static_cast<int>(tasks.size()));
		while (clipper.Step())
		{
			for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
			{
				const AnimationGraphTaskDebug& task = tasks[static_cast<size_t>(row)];
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(task.Name);
				UI::ItemProbe::Record(UI::NumberedProbeKey("AnimationGraph.Debugger.Task.", static_cast<size_t>(row)), true, 0, task.Name);
				ImGui::TableNextColumn();
				const bool known = task.Node >= 0 && static_cast<size_t>(task.Node) < definition.GetNodes().size();
				ImGui::TextUnformatted(known ? definition.GetNode(task.Node).Path.c_str() : "");
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(task.Complete ? StageName(task.ActualStage) : "Not run");
				ImGui::TableNextColumn();
				ImGui::Text("%.1f", task.Microseconds);
			}
		}
		ImGui::EndTable();
	}

	void AnimationGraphDebuggerView::DrawEvents(const AnimationGraphSnapshot& snapshot)
	{
		const std::span<const AnimationGraphEventDebug> events = snapshot.GetEvents();
		const std::string summary = snapshot.DroppedEvents > 0 ? fmt::format("{} ({} dropped)", events.size(), snapshot.DroppedEvents) : fmt::format("{}", events.size());
		if (!UI::SectionHeader("AnimationGraph.Debugger.Events", "Events", ImGuiTreeNodeFlags_DefaultOpen, summary))
			return;
		if (events.empty())
		{
			ImGui::TextDisabled("No events in this update");
			return;
		}
		if (!ImGui::BeginTable("##DebugEvents", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
			return;
		ImGui::TableSetupColumn("Event", ImGuiTableColumnFlags_WidthStretch, 2.0f);
		ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthStretch, 1.0f);
		ImGui::TableSetupColumn("Weight", ImGuiTableColumnFlags_WidthStretch, 0.7f);
		ImGui::TableSetupColumn("Branch", ImGuiTableColumnFlags_WidthStretch, 1.0f);
		ImGui::TableHeadersRow();
		for (size_t index = 0; index < events.size(); index++)
		{
			const AnimationGraphEventDebug& event = events[index];
			const std::string_view name = event.GetName();
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(name.data(), name.data() + name.size());
			std::array<char, 80> text {};
			const auto result = fmt::format_to_n(text.data(), text.size() - 1, "{} {}", name, AnimationEventDebugStatusToString(event.Status));
			UI::ItemProbe::Record(UI::NumberedProbeKey("AnimationGraph.Debugger.Event.", index), true, 0,
				std::string_view(text.data(), std::min<size_t>(static_cast<size_t>(result.size), text.size() - 1)));
			ImGui::TableNextColumn();
			ImGui::TextColored(StatusColor(event.Status), "%s", AnimationEventDebugStatusToString(event.Status));
			ImGui::TableNextColumn();
			ImGui::Text("%.2f", event.Weight);
			ImGui::TableNextColumn();
			// Esoterica's debug view: events of an inactive branch (a state blending out) and ignored ones say so.
			ImGui::TextUnformatted(event.IsIgnored ? "Ignored" : event.IsFromActiveBranch ? "Active" : "Inactive");
		}
		ImGui::EndTable();
	}

	void AnimationGraphDebuggerView::LogEvents(const AnimationGraphSnapshot& snapshot)
	{
		if (snapshot.Update == m_LoggedUpdate)
			return;
		m_LoggedUpdate = snapshot.Update;
		for (const AnimationGraphEventDebug& event : snapshot.GetEvents())
		{
			if (event.Status == AnimationEventDebugStatus::Continued)
				continue;
			const size_t slot = (m_LogStart + m_LogCount) % c_LogCapacity;
			if (m_LogCount == c_LogCapacity)
				m_LogStart = (m_LogStart + 1) % c_LogCapacity;
			else
				m_LogCount++;
			LogEntry& entry = m_Log[slot];
			entry.Update = snapshot.Update;
			entry.Status = event.Status;
			entry.Name = event.Name;
		}
	}

	void AnimationGraphDebuggerView::DrawLog()
	{
		const std::string summary = fmt::format("{}", m_LogCount);
		if (!UI::SectionHeader("AnimationGraph.Debugger.Log", "Event log", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap, summary))
			return;
		if (UI::IconButton("AnimationGraph.Debugger.ClearLog", Icons::Trash2, "Clear the log", m_LogCount > 0))
		{
			m_LogStart = 0;
			m_LogCount = 0;
		}
		if (m_LogCount == 0)
		{
			ImGui::TextDisabled("Events that enter and exit while the game plays are listed here");
			return;
		}
		ImGuiListClipper clipper;
		clipper.Begin(static_cast<int>(m_LogCount));
		while (clipper.Step())
		{
			for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
			{
				const LogEntry& entry = GetLogEntry(static_cast<size_t>(row));
				std::array<char, 96> text {};
				const auto result = fmt::format_to_n(text.data(), text.size() - 1, "{} {} {}", entry.Update, AnimationEventDebugStatusToString(entry.Status),
					entry.Name.data());
				const std::string_view line(text.data(), std::min<size_t>(static_cast<size_t>(result.size), text.size() - 1));
				ImGui::TextColored(StatusColor(entry.Status), "%.*s", static_cast<int>(line.size()), line.data());
				UI::ItemProbe::Record(UI::NumberedProbeKey("AnimationGraph.Debugger.Log.", static_cast<size_t>(row)), true, 0, line);
			}
		}
	}

}
