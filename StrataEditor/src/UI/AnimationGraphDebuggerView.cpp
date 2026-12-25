// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp,
// Code/Engine/Animation/Debug/DebugView_Animation.cpp
#include "UI/AnimationGraphDebuggerView.h"

#include "Editor/AnimationDebugger.h"
#include "Editor/EditorContext.h"
#include "UI/AnimationGraphEditor.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/FieldDrag.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationSystem.h>
#include <Strata/Animation/Graph/AnimationGraphDefinition.h>
#include <Strata/Animation/Graph/AnimationGraphInstance.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
#include <spdlog/fmt/fmt.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <string>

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

	AnimationGraphDebuggerView::AnimationGraphDebuggerView()
		: m_RecordTooltip(fmt::format("Record the animator's updates (the last {})", AnimationGraphRecording::c_DefaultCapacity))
	{
	}

	void AnimationGraphDebuggerView::Draw(EditorPanelContext& context, AnimationGraphEditorState& state)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		EditorContext& editor = context.Context;
		const UUID target = state.GetDebugTarget();
		const Entity entity = target != UUID::Null() ? editor.GetActiveScene()->GetEntityByUUID(target) : Entity();
		const AnimationDebugger::Recording* recorded = target != UUID::Null() ? editor.GetAnimationDebugger().FindRecordingEntry(target) : nullptr;
		if (!entity && !recorded)
		{
			DrawRecordings(context, state, false);
			UI::CenteredText("AnimationGraph.Debugger.Empty", editor.IsPlaying() ? "Select an animator that plays this graph to debug it"
				: "Play the scene and select an animator that plays this graph to debug it", colors.TextSecondary);
			return;
		}
		const Ref<AnimationGraphRecording> recording = recorded ? recorded->Updates : nullptr;
		const AnimationGraphSnapshot* snapshot = state.GetDebugView().GetSnapshot();
		// The running game's animator, while its latest update is shown (its parameters are edited live).
		const AnimationGraphInstance* liveInstance = nullptr;
		if (entity && editor.IsPlaying() && state.GetReviewIndex() < 0)
		{
			const AnimationSystem* system = editor.GetActiveScene()->GetSystem<AnimationSystem>();
			liveInstance = system ? system->FindGraphInstance(entity) : nullptr;
		}
		const bool live = liveInstance != nullptr;

		// Who is debugged (by the name recorded once the animator is gone), and what is shown of it.
		ImGui::AlignTextToFramePadding();
		if (entity)
			ImGui::TextUnformatted(entity.GetName().c_str());
		else
			ImGui::Text("%s (gone)", recorded->Name.c_str());
		ImGui::SameLine();
		if (live)
			UI::Pill("AnimationGraph.Debugger.Mode", Icons::Radio, "Live", colors.Success, "The running game's latest update");
		else if (snapshot && recording)
			UI::Pill("AnimationGraph.Debugger.Mode", Icons::History, "Review", colors.Info, "An update of the recording");
		else
			UI::Pill("AnimationGraph.Debugger.Mode", Icons::Circle, "Nothing to show", colors.TextSecondary, "Play the scene, or record the animator");

		// One line over the columns, so that a short panel keeps its rows in view.
		DrawRecordings(context, state, true);
		DrawRecorder(context, state, recording.get(), live, entity && editor.IsPlaying());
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
		// the pose tasks, the events and their log. The tasks' table has four columns: it gets the most room, in every session
		// (a width dragged lasts the session; saved widths would keep layouts saved before from these weights).
		if (!ImGui::BeginTable("##DebuggerColumns", 3, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_NoSavedSettings,
				ImVec2(0.0f, ImGui::GetContentRegionAvail().y)))
			return;
		ImGui::TableSetupColumn("Parameters", ImGuiTableColumnFlags_WidthStretch, 1.2f);
		ImGui::TableSetupColumn("Tasks", ImGuiTableColumnFlags_WidthStretch, 1.8f);
		ImGui::TableSetupColumn("Events", ImGuiTableColumnFlags_WidthStretch, 1.0f);
		ImGui::TableNextColumn();
		if (ImGui::BeginChild("##ParametersColumn"))
			DrawParameters(context, state, *snapshot, liveInstance);
		ImGui::EndChild();
		ImGui::TableNextColumn();
		if (ImGui::BeginChild("##TasksColumn"))
		{
			DrawRootMotion(*snapshot);
			DrawTasks(*snapshot);
		}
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

	void AnimationGraphDebuggerView::DrawRecorder(EditorPanelContext& context, AnimationGraphEditorState& state, const AnimationGraphRecording* recording, bool live,
		bool canRecord)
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
		else if (UI::IconButton("AnimationGraph.Debugger.Record", Icons::CircleDot, m_RecordTooltip.c_str(), canRecord))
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
		if (UI::IconButton("AnimationGraph.Debugger.Live", Icons::Radio, "Back to the running game's latest update", canRecord && !live))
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
			UI::Tooltip(fmt::format("Update {}, delta time {:.4f} s{}", reviewed.Update, reviewed.DeltaTime,
				recordingNow ? " (recording: the updates move as new ones come)" : ""));
		}
	}

	void AnimationGraphDebuggerView::DrawRecordings(EditorPanelContext& context, AnimationGraphEditorState& state, bool sameLine)
	{
		// The recordings of animators that played this controller: one not selected, or gone (spawned by the game, which
		// stopped), is reviewed by choosing it here.
		const AnimationDebugger& debugger = context.Context.GetAnimationDebugger();
		const AssetHandle controller = state.GetController();
		const AnimationDebugger::Recording* chosen = nullptr;
		size_t available = 0;
		for (const AnimationDebugger::Recording& entry : debugger.GetRecordings())
		{
			if (entry.Controller != controller)
				continue;
			available++;
			if (entry.Entity == state.GetDebugTarget())
				chosen = &entry;
		}
		if (available == 0)
			return;
		if (sameLine)
			ImGui::SameLine();
		ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
		if (ImGui::BeginCombo("##Recordings", chosen ? chosen->Name.c_str() : "Recordings"))
		{
			int id = 0;
			for (const AnimationDebugger::Recording& entry : debugger.GetRecordings())
			{
				if (entry.Controller != controller)
					continue;
				ImGui::PushID(id++);
				if (ImGui::Selectable(entry.Name.c_str(), &entry == chosen))
				{
					state.SetDebugTarget(entry.Entity);
					state.SetReviewIndex(-1);
				}
				ImGui::PopID();
			}
			ImGui::EndCombo();
		}
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
			UI::Tooltip("The recordings of animators that played this graph (kept until the project closes)");
		UI::ItemProbe::Record("AnimationGraph.Debugger.Recordings", true, 0, chosen ? std::string_view(chosen->Name) : std::string_view());
	}

	void AnimationGraphDebuggerView::DrawRootMotion(const AnimationGraphSnapshot& snapshot)
	{
		// Esoterica's root motion debugger in one line: where the update moved the character (why it drifts).
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const glm::vec3& move = snapshot.RootMotion.Translation;
		const float turn = glm::degrees(2.0f * std::acos(std::min(std::abs(snapshot.RootMotion.Rotation.w), 1.0f)));
		std::array<char, 96> text {};
		const auto result = fmt::format_to_n(text.data(), text.size() - 1, "Root motion ({:.3f}, {:.3f}, {:.3f}), turn {:.1f} deg", move.x, move.y, move.z, turn);
		const std::string_view line(text.data(), std::min<size_t>(static_cast<size_t>(result.size), text.size() - 1));
		ImGui::TextColored(colors.TextSecondary, "%.*s", static_cast<int>(line.size()), line.data());
		UI::ItemProbe::Record("AnimationGraph.Debugger.RootMotion", true, 0, line);
	}

	void AnimationGraphDebuggerView::SetParameter(EditorPanelContext& context, AnimationGraphEditorState& state, const std::string& name, nlohmann::json value)
	{
		RunEditorCommand(context.Context, context.Commands, "animation.setParameter",
			{ { "entity", UUIDToJson(state.GetDebugTarget()) }, { "parameter", name }, { "value", std::move(value) } });
	}

	void AnimationGraphDebuggerView::FinishEdit(EditorPanelContext& context, AnimationGraphEditorState& state, const AnimationParameterDefinition& parameter, size_t index)
	{
		// Drags send their value once, when they end (one command, one journal entry, per drag); the widget shows the value
		// being dragged until then.
		if (m_EditedParameter != index)
			return;
		if (ImGui::IsItemDeactivatedAfterEdit())
		{
			if (parameter.Type == GraphParameterType::Float)
				SetParameter(context, state, parameter.Name, m_EditedValue.Float);
			else
				SetParameter(context, state, parameter.Name, nlohmann::json::array({ m_EditedValue.Vector.x, m_EditedValue.Vector.y, m_EditedValue.Vector.z }));
			m_EditedParameter = c_NoParameter;
		}
		else if (!ImGui::IsItemActive())
			m_EditedParameter = c_NoParameter;
	}

	void AnimationGraphDebuggerView::DrawParameters(EditorPanelContext& context, AnimationGraphEditorState& state, const AnimationGraphSnapshot& snapshot,
		const AnimationGraphInstance* live)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const AnimationGraphDefinition& definition = *snapshot.Definition;
		const std::span<const AnimationParameterDefinition> parameters = definition.GetParameters();
		// Live: the game's current values, which a pause does not hold back (the snapshot's are those its latest update began
		// with); otherwise the reviewed update's.
		if (live && live->GetSharedDefinition() != snapshot.Definition)
			live = nullptr;
		const bool editable = live != nullptr;
		const std::span<const GraphParameterValue> values = live ? live->GetParameters() : std::span<const GraphParameterValue>(snapshot.Parameters);
		if (!editable)
		{
			m_EditedParameter = c_NoParameter;
			m_IDParameter = c_NoParameter;
		}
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
		// Names as wide as values: a check box or a number needs no more room than a parameter's name.
		ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 1.0f);
		ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 1.0f);
		ImGui::BeginDisabled(!editable);
		for (size_t index = 0; index < parameters.size() && index < values.size(); index++)
		{
			const AnimationParameterDefinition& parameter = parameters[index];
			GraphParameterValue value = m_EditedParameter == index ? m_EditedValue : values[index];
			const bool consumed = index < snapshot.ConsumedTriggers.size() && snapshot.ConsumedTriggers[index] != 0;
			ImGui::PushID(static_cast<int>(index));
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted(parameter.Name.c_str());
			ImGui::TableNextColumn();
			ImGui::SetNextItemWidth(consumed ? -ImGui::CalcTextSize("consumed").x - ImGui::GetStyle().ItemSpacing.x : -FLT_MIN);
			std::array<char, 64> text {};
			std::string_view shown;
			switch (parameter.Type)
			{
				case GraphParameterType::Float:
					if (ImGui::DragFloat("##Value", &value.Float, 0.01f))
					{
						m_EditedParameter = index;
						m_EditedValue = value;
					}
					// A cancelled drag sends nothing: the value the game has shows again.
					if (UI::FieldDrag::TrackLastItem(values[index].Float))
					{
						m_EditedParameter = c_NoParameter;
						value = values[index];
					}
					FinishEdit(context, state, parameter, index);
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
					// Ids keep no names at run time: the hash shows, a name typed sets it (Enter). Only the row being typed in
					// holds the text.
					m_IDScratch.clear();
					std::string* buffer = m_IDParameter == index ? &m_IDText : &m_IDScratch;
					if (ImGui::InputTextWithHint("##Value", text.data(), buffer, ImGuiInputTextFlags_EnterReturnsTrue))
					{
						SetParameter(context, state, parameter.Name, *buffer);
						m_IDText.clear();
						m_IDParameter = c_NoParameter;
					}
					else if (ImGui::IsItemActive() && m_IDParameter != index)
					{
						m_IDText = *buffer;
						m_IDParameter = index;
					}
					else if (!ImGui::IsItemActive() && m_IDParameter == index)
					{
						m_IDText.clear();
						m_IDParameter = c_NoParameter;
					}
					break;
				}
				case GraphParameterType::Vector:
				{
					const ImGuiID activeBefore = UI::FieldDrag::GetDrawnActiveItem();
					if (ImGui::DragFloat3("##Value", &value.Vector.x, 0.01f))
					{
						m_EditedParameter = index;
						m_EditedValue = value;
					}
					// Three fields: the row is the owner of a drag of any.
					if (UI::FieldDrag::Track(ImGui::GetID("##Value"), values[index].Vector, activeBefore))
					{
						m_EditedParameter = c_NoParameter;
						value = values[index];
					}
					FinishEdit(context, state, parameter, index);
					shown = FormatGraphValue(GraphValueType::Vector, value, text);
					break;
				}
				case GraphParameterType::Target:
					shown = FormatGraphValue(GraphValueType::Target, value, text);
					ImGui::TextUnformatted(shown.data(), shown.data() + shown.size());
					break;
			}
			// The probe is the value widget's; a trigger the update consumed (set as it began, reset by a transition or a
			// clip's reset in it) says so after it.
			std::array<char, 80> probe {};
			std::string_view probeText = shown;
			if (consumed)
			{
				const auto result = fmt::format_to_n(probe.data(), probe.size() - 1, "{}, consumed", shown);
				probeText = std::string_view(probe.data(), std::min<size_t>(static_cast<size_t>(result.size), probe.size() - 1));
			}
			UI::ItemProbe::Record(m_ParameterKeys[index], editable, 0, probeText);
			if (consumed)
			{
				ImGui::SameLine();
				ImGui::TextColored(colors.Info, "consumed");
				if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
					UI::Tooltip("Set as the update began; a transition or a clip's reset consumed it in the update");
			}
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
		// The stage and the time fit their widest values; the task and the node share the rest, the node's path shortened at its
		// start (its node's name stays) and whole in a tooltip.
		const float stageWidth = std::max({ ImGui::CalcTextSize(StageName(PoseTaskStage::PostPhysics)).x, ImGui::CalcTextSize(StageName(PoseTaskStage::PrePhysics)).x,
			ImGui::CalcTextSize("Not run").x });
		ImGui::TableSetupColumn("Task", ImGuiTableColumnFlags_WidthStretch, 1.0f);
		ImGui::TableSetupColumn("Node", ImGuiTableColumnFlags_WidthStretch, 1.5f);
		ImGui::TableSetupColumn("Stage", ImGuiTableColumnFlags_WidthFixed, stageWidth);
		ImGui::TableSetupColumn("\xC2\xB5s", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("000.0").x);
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
				if (known)
				{
					const std::string& path = definition.GetNode(task.Node).Path;
					const float width = ImGui::GetContentRegionAvail().x;
					if (ImGui::CalcTextSize(path.c_str()).x <= width)
					{
						ImGui::TextUnformatted(path.c_str());
						UI::ItemProbe::Record(UI::NumberedProbeKey("AnimationGraph.Debugger.Node.", static_cast<size_t>(row)), true, 0, path);
					}
					else
					{
						const std::string shown = UI::ElideStart(path, width);
						ImGui::TextUnformatted(shown.c_str());
						UI::ItemProbe::Record(UI::NumberedProbeKey("AnimationGraph.Debugger.Node.", static_cast<size_t>(row)), true, 0, shown);
						if (UI::IsTooltipDue() && ImGui::IsItemHovered())
							UI::Tooltip(path);
					}
				}
				ImGui::TableNextColumn();
				const char* stage = task.Complete ? StageName(task.ActualStage) : "Not run";
				// The cell, for tests that check the stage fits.
				const ImVec2 cell = ImGui::GetCursorScreenPos();
				UI::ItemProbe::RecordRect(UI::NumberedProbeKey("AnimationGraph.Debugger.Stage.", static_cast<size_t>(row)), cell,
					ImVec2(cell.x + ImGui::GetContentRegionAvail().x, cell.y + ImGui::GetTextLineHeight()), true, 0, stage);
				ImGui::TextUnformatted(stage);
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
