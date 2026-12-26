#include "Panels/ProblemsPanel.h"

#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/RoomHaze.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <string_view>
#include <system_error>
#include <utility>

namespace Strata
{

	namespace
	{

		// The Line column, in text heights.
		constexpr float c_LineColumnInFontSizes = 4.0f;
		// The File column's share of the table's width.
		constexpr float c_FileColumnWeight = 0.4f;
		// Rows recorded in the item probe (for tests).
		constexpr size_t c_ProbedRows = 8;
		// Functions of the script SDK's internals start with it.
		constexpr std::string_view c_SDKInternalNamespace = "Strata::Detail::";

		// The file a compiler or the symbolizer named, found on disk: as given when absolute, else in the project, its
		// script directory or the build tree (compilers name files relative to where they ran).
		std::filesystem::path ResolveSource(const EditorContext& context, const std::string& file, const std::filesystem::path& buildDirectory)
		{
			if (file.empty() || !context.GetProject())
				return {};
			const std::filesystem::path path = FileSystem::FromUTF8(file);
			if (path.is_absolute())
				return FileSystem::IsRegularFile(path) ? path : std::filesystem::path();
			const Project& project = *context.GetProject();
			for (const std::filesystem::path& base : { project.GetProjectDirectory(), project.GetScriptSourceDirectory(), buildDirectory })
			{
				if (base.empty())
					continue;
				const std::filesystem::path candidate = (base / path).lexically_normal();
				if (FileSystem::IsRegularFile(candidate))
					return candidate;
			}
			return {};
		}

		// A file as the File column shows it: relative to the project directory when it lies there (what a person knows the
		// project's files by), else as the compiler or the symbolizer named it.
		std::string MakeShownFile(const EditorContext& context, const std::string& file, const std::filesystem::path& source)
		{
			if (source.empty() || !context.GetProject())
				return file;
			const std::filesystem::path& directory = context.GetProject()->GetProjectDirectory();
			std::filesystem::path relative = FileSystem::GetRelativePath(source, directory);
			if (relative.empty())
			{
				// The compiler may name the folder in another form than the project (a short 8.3 name, a link): compare where
				// both lead.
				std::error_code error;
				const std::filesystem::path resolvedSource = std::filesystem::weakly_canonical(source, error);
				const std::filesystem::path resolvedDirectory = error ? std::filesystem::path() : std::filesystem::weakly_canonical(directory, error);
				if (!error)
					relative = FileSystem::GetRelativePath(resolvedSource, resolvedDirectory);
			}
			return relative.empty() ? file : FileSystem::ToUTF8(relative);
		}

		std::string MakeFaultKey(const std::optional<ScriptFault>& fault)
		{
			if (!fault)
				return {};
			return fmt::format("{}|{}|{}|{}|{}", fault->ModuleName, fault->Method, fault->Entity.ToString(), fault->Description, fault->Symbolized);
		}

		const char* GetIcon(ProblemsPanel::RowKind kind)
		{
			switch (kind)
			{
				case ProblemsPanel::RowKind::Error:   return Icons::CircleX;
				case ProblemsPanel::RowKind::Warning: return Icons::TriangleAlert;
				case ProblemsPanel::RowKind::Crash:   return Icons::Bug;
				case ProblemsPanel::RowKind::Frame:   return Icons::CornerDownRight;
				case ProblemsPanel::RowKind::Hint:    return Icons::Haze;
			}
			return Icons::CircleAlert;
		}

		const ImVec4& GetColor(ProblemsPanel::RowKind kind, const UI::ThemeColors& colors)
		{
			switch (kind)
			{
				case ProblemsPanel::RowKind::Error:
				case ProblemsPanel::RowKind::Crash:   return colors.Error;
				case ProblemsPanel::RowKind::Warning: return colors.Warning;
				case ProblemsPanel::RowKind::Frame:   return colors.TextSecondary;
				case ProblemsPanel::RowKind::Hint:    return colors.Info;
			}
			return colors.Error;
		}

		nlohmann::json ToJson(const std::vector<UUID>& entities)
		{
			nlohmann::json array = nlohmann::json::array();
			for (const UUID entity : entities)
				array.push_back(UUIDToJson(entity));
			return array;
		}

	}

	void ProblemsPanel::OnUpdate(EditorPanelContext& context)
	{
		// Idle: two numbers and an empty string compared (a string of a few fields while a crash is shown).
		const uint64_t buildID = context.Context.GetScriptBuilder().GetLastResult().ID;
		const std::optional<ScriptFault>& fault = context.Context.GetLastScriptFault();
		if (m_Built && buildID == m_BuildID && context.Context.GetRoomHaze().GetVersion() == m_HazeVersion && (fault.has_value() == !m_FaultKey.empty()) && (!fault || MakeFaultKey(fault) == m_FaultKey))
			return;
		Rebuild(context);
	}

	void ProblemsPanel::Rebuild(EditorPanelContext& context)
	{
		const EditorContext& editor = context.Context;
		const ScriptBuildResult& build = editor.GetScriptBuilder().GetLastResult();
		const std::optional<ScriptFault>& fault = editor.GetLastScriptFault();
		m_Built = true;
		m_BuildID = build.ID;
		m_FaultKey = MakeFaultKey(fault);
		m_HazeVersion = editor.GetRoomHaze().GetVersion();
		m_Rows.clear();
		m_FileTexts.clear();
		m_FileTextsWidth = -1.0f;
		m_ErrorCount = 0;
		m_WarningCount = 0;
		// An error opening a row of the rows before says nothing about these.
		m_LastOpenError.clear();
		m_HasCrash = fault.has_value();

		// The function that crashed: where the crash happened once that is known, else the callback the engine called. The
		// crash row names it besides the callback when they differ (a function the callback called, inlined or not), since
		// the stack rows leave the location's own frame out: the crash row stands for it.
		std::string crashedIn;
		if (fault)
		{
			Row crash;
			crash.Kind = RowKind::Crash;
			const std::string where = fault->ClassName.empty() ? fault->Method : fault->ClassName + "::" + fault->Method;
			crashedIn = where;
			const std::string function = fault->Location ? fault->Location->Function : std::string();
			const std::string inFunction = function.empty() || function == where ? std::string() : fmt::format(" (in {})", function);
			if (!function.empty())
				crashedIn = function;
			crash.Text = fault->EntityName.empty() ? fmt::format("Crash in {}{}: {}", where, inFunction, fault->Description)
				: fmt::format("Crash in {} on '{}'{}: {}", where, fault->EntityName, inFunction, fault->Description);
			if (fault->Location)
			{
				crash.File = fault->Location->File;
				crash.Line = fault->Location->Line;
				crash.Source = ResolveSource(editor, crash.File, {});
				crash.ShownFile = MakeShownFile(editor, crash.File, crash.Source);
			}
			m_Rows.push_back(std::move(crash));
			// The stack's frames with a source: where the crash came from. Calls inlined at one address share it, so the
			// location's own frame is the one at its address with its line. The SDK's internals (Strata::Detail: the thunks
			// the engine calls scripts through) are no code a person acts on; script.status keeps them.
			const auto isLocation = [&](const ScriptCodeLocation& frame)
			{
				return fault->Location && frame.Address == fault->Location->Address && frame.File == fault->Location->File && frame.Line == fault->Location->Line;
			};
			for (const ScriptCodeLocation& frame : fault->Stack)
			{
				if (frame.File.empty() || isLocation(frame) || frame.Function.starts_with(c_SDKInternalNamespace))
					continue;
				Row row;
				row.Kind = RowKind::Frame;
				row.Text = frame.Function.empty() ? fmt::format("{}+0x{:X}", frame.Module, frame.ModuleOffset) : frame.Function;
				if (frame.Inlined)
					row.Text += " (inlined)";
				row.File = frame.File;
				row.Line = frame.Line;
				row.Source = ResolveSource(editor, row.File, {});
				row.ShownFile = MakeShownFile(editor, row.File, row.Source);
				m_Rows.push_back(std::move(row));
			}
		}

		for (const ScriptDiagnostic& diagnostic : build.Diagnostics)
		{
			Row row;
			row.Kind = diagnostic.Severity == "warning" ? RowKind::Warning : RowKind::Error;
			row.Text = diagnostic.Code.empty() ? diagnostic.Message : diagnostic.Code + ": " + diagnostic.Message;
			row.File = diagnostic.File;
			row.Line = diagnostic.Line;
			row.Column = diagnostic.Column;
			row.Source = ResolveSource(editor, row.File, build.BuildDirectory);
			row.ShownFile = MakeShownFile(editor, row.File, row.Source);
			(row.Kind == RowKind::Warning ? m_WarningCount : m_ErrorCount)++;
			m_Rows.push_back(std::move(row));
		}

		// Last what is no error: the scene works, its rooms only look wrong. A row for all of them, so that one press and one
		// undo step are enough.
		if (const std::string& haze = editor.GetRoomHaze().GetText(); !haze.empty())
		{
			Row row;
			row.Kind = RowKind::Hint;
			row.Text = haze;
			m_Rows.push_back(std::move(row));
		}

		// The crash first: it stopped the game. Then the last build, unless there was none to speak of.
		m_Summary.clear();
		if (fault)
		{
			m_Summary = fmt::format("The scripts crashed in {}{}.", crashedIn, fault->Symbolized || !fault->Location ? "" : " (finding where)");
			if (build.ID != 0)
				m_Summary += " ";
		}
		if (build.ID == 0)
		{
			if (!fault)
				m_Summary = "No script build in this session yet.";
		}
		else if (build.Cancelled)
		{
			m_Summary += fmt::format("Build {} cancelled.", build.ID);
		}
		else if (build.Success)
		{
			m_Summary += fmt::format("Build {} succeeded{}.", build.ID, m_WarningCount > 0 ? fmt::format(" with {} warning{}", m_WarningCount,
				m_WarningCount == 1 ? "" : "s") : std::string());
		}
		else
		{
			m_Summary += fmt::format("Build {} failed: {} error{}, {} warning{}.", build.ID, m_ErrorCount, m_ErrorCount == 1 ? "" : "s", m_WarningCount,
				m_WarningCount == 1 ? "" : "s");
		}
	}

	bool ProblemsPanel::OpenRow(EditorPanelContext& context, size_t index)
	{
		m_LastOpenError.clear();
		if (index >= m_Rows.size())
			return false;
		const Row& row = m_Rows[index];
		if (row.Source.empty())
		{
			m_LastOpenError = row.File.empty() ? std::string("This entry names no source file") : fmt::format("There is no file '{}'", row.File);
			return false;
		}
		std::string how;
		if (!context.Context.OpenScriptSource(row.Source, row.Line, row.Column, &how, &m_LastOpenError))
		{
			ST_ERROR("Problems: {}", m_LastOpenError);
			return false;
		}
		return true;
	}

	void ProblemsPanel::OnImGuiRender(EditorPanelContext& context)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const bool building = context.Context.GetScriptBuilder().IsRunning();
		if (UI::ToolbarButton("Problems.Build", Icons::Hammer, "Build Scripts",
			KeymapInput::WithShortcut("Build the project's scripts", KeymapActions::c_BuildScripts), UI::ButtonStyle { .Enabled =
			context.Context.HasProject() && !building }))
		{
			context.Runner.Run(context.Context, context.Commands, "script.build", { { "wait", true } }, [](const EditorCommandResult&) {},
				CommandOrigin { CommandSource::UI });
		}
		ImGui::SameLine();
		ImGui::AlignTextToFramePadding();
		const ImVec4& summaryColor = m_ErrorCount > 0 || m_HasCrash ? colors.Error : colors.TextSecondary;
		ImGui::PushStyleColor(ImGuiCol_Text, summaryColor);
		ImGui::TextUnformatted(building ? "Building..." : m_Summary.c_str());
		ImGui::PopStyleColor();
		UI::ItemProbe::Record("Problems.Summary", true, UI::ToColorU32(summaryColor), m_Summary);
		UI::ItemProbe::Record("Problems.OpenError", true, 0, m_LastOpenError);
		if (!m_LastOpenError.empty())
		{
			ImGui::SameLine();
			ImGui::TextColored(colors.Warning, "%s", m_LastOpenError.c_str());
		}

		const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV
			| ImGuiTableFlags_NoSavedSettings;
		if (!ImGui::BeginTable("Problems", 3, flags, ImVec2(0.0f, std::max(ImGui::GetContentRegionAvail().y, ImGui::GetFrameHeight() * 3.0f))))
			return;
		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableSetupColumn("Problem", ImGuiTableColumnFlags_WidthStretch, 1.0f - c_FileColumnWeight);
		ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch, c_FileColumnWeight);
		ImGui::TableSetupColumn("Line", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * c_LineColumnInFontSizes);
		ImGui::TableHeadersRow();

		// The hint, the last row, is a button high: the clipper counts with rows of one height, so it is drawn after them.
		const int hints = !m_Rows.empty() && m_Rows.back().Kind == RowKind::Hint ? 1 : 0;
		const int lines = static_cast<int>(m_Rows.size()) - hints;
		const bool playing = context.Context.IsPlaying();
		std::optional<size_t> open;
		bool keepHazeOut = false;
		const auto drawRows = [&](int begin, int end)
		{
			for (int line = begin; line < end; line++)
			{
				const size_t index = static_cast<size_t>(line);
				const Row& row = m_Rows[index];
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::PushID(line);
				// A frame of the crash's stack goes under the crash, its icon included (indenting after the icon would move the
				// text back onto it).
				if (row.Kind == RowKind::Frame)
					ImGui::Indent(ImGui::GetFontSize());
				// A hint's text lines up with its button's.
				if (row.Kind == RowKind::Hint)
					ImGui::AlignTextToFramePadding();
				ImGui::PushStyleColor(ImGuiCol_Text, GetColor(row.Kind, colors));
				ImGui::TextUnformatted(GetIcon(row.Kind));
				if (index < c_ProbedRows)
					UI::ItemProbe::Record(UI::NumberedProbeKey("Problems.Icon.", index));
				ImGui::PopStyleColor();
				ImGui::SameLine();
				// An unlabeled row with the text drawn after it: messages may hold "##" (token pasting), which a label would cut.
				ImGui::Selectable("##Row", false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_AllowOverlap);
				// The first rows only: the probe keeps a fixed set of keys.
				if (index < c_ProbedRows)
					UI::ItemProbe::Record(UI::NumberedProbeKey("Problems.Row.", index), !row.Source.empty(), 0, row.Text);
				if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
					open = index;
				if (UI::IsTooltipDue())
				{
					// The file as the File column shows it (relative to the project when it is the project's), wrapped like the
					// message: neither runs off the screen.
					const std::string where = row.ShownFile.empty() ? std::string() : (row.Line > 0 ? fmt::format("{}({})", row.ShownFile, row.Line) : row.ShownFile);
					if (UI::BeginTooltip())
					{
						ImGui::TextUnformatted(row.Text.c_str(), row.Text.c_str() + row.Text.size());
						if (!where.empty())
							ImGui::TextUnformatted(where.c_str(), where.c_str() + where.size());
						ImGui::TextUnformatted(row.Kind == RowKind::Hint ? "The haze and fog of the weather outside are drawn inside too: a closed room looks "
							"foggy or washed out. Keep It Out turns on Room on its reflection probe. Double-click to select the probes"
							: row.Source.empty() ? (row.File.empty() ? "No source file" : "The file is not on this machine")
							: "Double-click to open it in the external editor");
						UI::EndTooltip();
					}
				}
				ImGui::SameLine(0.0f, 0.0f);
				ImGui::TextUnformatted(row.Text.c_str());
				if (index < c_ProbedRows)
					UI::ItemProbe::Record(UI::NumberedProbeKey("Problems.Text.", index));
				if (row.Kind == RowKind::Frame)
					ImGui::Unindent(ImGui::GetFontSize());
				ImGui::PopID();
				ImGui::TableSetColumnIndex(1);
				if (row.Kind == RowKind::Hint)
				{
					if (UI::ToolbarButton("Problems.KeepHazeOut", Icons::Haze, "Keep It Out", playing ? "Stop playing to change the edited scene"
						: "Turn on Room for these probes: the haze and fog outside stop at their boxes' faces (one undo step). Bake them again afterwards",
						UI::ButtonStyle { .Enabled = !playing, .Primary = true }))
						keepHazeOut = true;
					continue;
				}
				const float fileWidth = ImGui::GetContentRegionAvail().x;
				if (fileWidth != m_FileTextsWidth || m_FileTexts.size() != m_Rows.size())
				{
					m_FileTexts.clear();
					for (const Row& each : m_Rows)
						m_FileTexts.push_back(UI::ElideStart(each.ShownFile, fileWidth));
					m_FileTextsWidth = fileWidth;
				}
				ImGui::TextUnformatted(m_FileTexts[index].c_str());
				if (index < c_ProbedRows)
					UI::ItemProbe::Record(UI::NumberedProbeKey("Problems.File.", index), true, 0, m_FileTexts[index]);
				ImGui::TableSetColumnIndex(2);
				if (row.Line > 0)
					ImGui::Text("%u", row.Line);
			}
		};
		ImGuiListClipper clipper;
		clipper.Begin(lines);
		while (clipper.Step())
			drawRows(clipper.DisplayStart, clipper.DisplayEnd);
		drawRows(lines, lines + hints);
		ImGui::EndTable();
		// After the table: both change the rows.
		const std::vector<UUID>& hazyRooms = context.Context.GetRoomHaze().GetProbes();
		if (keepHazeOut)
			EditorActions::KeepHazeOut(context.Context, context.Commands, hazyRooms);
		else if (open && m_Rows[*open].Kind == RowKind::Hint)
			RunEditorCommand(context.Context, context.Commands, "selection.set", { { "entities", ToJson(hazyRooms) } });
		else if (open)
			OpenRow(context, *open);
	}

}
