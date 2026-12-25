#include "UI/BlenderPage.h"

#include "Editor/Blender/BlenderProgram.h"
#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorPreferences.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/FileDialogs.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Platform.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		// The column of names ("Blender 5.3.1") before the programs' paths, in text heights.
		constexpr float c_NameWidthInFontSizes = 9.0f;
		constexpr const char* c_DownloadPage = "https://www.blender.org/download/";

		void Caption(const std::string& text, const ImVec4& color, float width)
		{
			UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
			ImGui::PushStyleColor(ImGuiCol_Text, color);
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
			ImGui::TextUnformatted(text.c_str(), text.c_str() + text.size());
			ImGui::PopTextWrapPos();
			ImGui::PopStyleColor();
			ImGui::PopFont();
		}

		// A problem of Blender::ResolveProgram as a sentence of its own: "There is no program '...'."
		std::string MakeSentence(std::string problem)
		{
			if (!problem.empty() && problem.front() >= 'a' && problem.front() <= 'z')
				problem.front() = static_cast<char>(problem.front() - 'a' + 'A');
			return problem + ".";
		}

		std::string GetTitle(const BlenderInstallation& installation)
		{
			return installation.Version ? "Blender " + Blender::ToString(*installation.Version) : std::string("Unknown version");
		}

	}

	BlenderPage::BlenderPage(EditorContext& context, bool filePicker)
		: m_FilePicker(filePicker), m_Program(context.GetBlenderPrograms().GetUserProgram()), m_PreferencesVersion(context.GetPreferences().GetVersion())
	{
	}

	void BlenderPage::Draw(EditorPanelContext& context, float width)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		BlenderPrograms& programs = context.Context.GetBlenderPrograms();
		// Whenever the page opens: one may have been installed since.
		if (!m_Searched)
			programs.Search();
		m_Searched = true;
		// Set elsewhere meanwhile (blender.setProgram, preferences.set): the field shows it, unless it is being typed in.
		if (const uint64_t version = context.Context.GetPreferences().GetVersion(); version != m_PreferencesVersion && !ImGui::IsAnyItemActive())
		{
			m_PreferencesVersion = version;
			m_Program = programs.GetUserProgram();
		}

		DrawProgram(context, width);
		ImGui::Spacing();
		DrawFound(context, width);

		ImGui::Spacing();
		// Choosing here would change nothing while the variable names one; DrawProgram says so.
		const bool overridden = programs.GetSource() == BlenderSource::Environment;
		const ImGuiStyle& style = ImGui::GetStyle();
		const char* browseLabel = "Browse...";
		const float buttons = UI::DialogButtonWidth(browseLabel) + UI::DialogButtonWidth("Apply") + 2.0f * style.ItemSpacing.x;
		ImGui::BeginDisabled(overridden);
		UI::TextField("Blender.Program", "Another Blender", m_Program, "Path of the program; empty for the newest one found", std::max(width - buttons, 1.0f));
		ImGui::EndDisabled();
		const bool submitted = ImGui::IsItemDeactivatedAfterEdit() && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
		ImGui::SameLine();
		if (UI::DialogButton("Blender.Browse", browseLabel, false, m_FilePicker && !overridden))
		{
#if defined(ST_PLATFORM_WINDOWS)
			const std::vector<FileDialogFilter> filters = { { "Programs", "exe" } };
#elif defined(ST_PLATFORM_MACOS)
			const std::vector<FileDialogFilter> filters = { { "Applications", "app" } };
#else
			const std::vector<FileDialogFilter> filters; // Programs have no extension
#endif
			const std::optional<BlenderInstallation> current = programs.GetProgram();
			if (const std::optional<std::filesystem::path> picked = FileDialogs::OpenFile(filters, current ? current->Program.parent_path() : std::filesystem::path()))
			{
				m_Program = FileSystem::ToUTF8(*picked);
				SetProgram(context, m_Program);
			}
		}
		ImGui::SameLine();
		const bool changed = !overridden && Blender::CleanProgram(m_Program) != programs.GetUserProgram();
		if (UI::DialogButton("Blender.Apply", "Apply", true, changed && !m_Change->Pending) || (submitted && changed && !m_Change->Pending))
			SetProgram(context, m_Program);

		if (m_Change->Pending)
			Caption("Asking it for its version...", colors.TextSecondary, width);
		else if (!m_Change->Error.empty())
		{
			Caption(m_Change->Error, colors.Error, width);
			UI::ItemProbe::Record("Blender.Error", true, 0, m_Change->Error);
		}

		ImGui::Spacing();
		bool takes = Blender::TakesEverySave(context.Context.GetPreferences());
		const bool clicked = ImGui::Checkbox("Every save in Blender reaches the project", &takes);
		UI::ItemProbe::Record("Blender.TakeEverySave", true, 0, takes ? "Checked" : "Unchecked");
		if (clicked)
		{
			RunEditorCommand(context.Context, context.Commands, "preferences.set",
				{ { "section", Blender::c_SettingsSection }, { "value", Blender::MakePreferences(programs.GetUserProgram(), takes) } });
		}
		Caption(takes ? "In the Blender windows that Strata opens: Ctrl+S there changes the clip here, also in a running game."
			: "A save waits in the character's Asset tab until you press Bring In.", colors.TextSecondary, width);
	}

	void BlenderPage::DrawProgram(EditorPanelContext& context, float width)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const BlenderPrograms& programs = context.Context.GetBlenderPrograms();
		const std::optional<BlenderInstallation> program = programs.GetProgram();
		const bool searching = programs.IsSearching() || !programs.HasSearched();
		const bool overridden = programs.GetSource() == BlenderSource::Environment;
		std::string title;
		if (program && program->Version)
			title = program->IsUsable() ? "Uses " + GetTitle(*program) : GetTitle(*program) + " cannot be used";
		else if (searching && (!program || program->Problem.empty()))
			title = program ? "Asking Blender for its version..." : "Looking for Blender...";
		else
			title = program ? "This program cannot be used" : "No Blender was found";
		UI::Heading(title);
		UI::ItemProbe::Record("Blender.Status", program && program->IsUsable(), 0, title);

		if (program)
		{
			const std::string path = FileSystem::ToUTF8(program->Program);
			UI::PushFont(UI::EditorFont::Mono, UI::TextSize::Caption);
			ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
			const std::string shown = UI::ElideStart(path, width);
			ImGui::TextUnformatted(shown.c_str());
			ImGui::PopStyleColor();
			ImGui::PopFont();
			UI::ItemTooltip(path);
			if (!program->Problem.empty())
			{
				Caption(program->Problem, colors.Error, width);
				UI::ItemProbe::Record("Blender.Problem", true, 0, program->Problem);
			}
			if (!program->Warning.empty())
				Caption(program->Warning, colors.Warning, width);
			if (overridden)
			{
				const std::string cause = fmt::format("The environment variable {} names this program. Remove it and restart Strata to choose one here.",
					Blender::c_EnvironmentVariable);
				Caption(cause, colors.Warning, width);
				UI::ItemProbe::Record("Blender.Environment", true, 0, cause);
			}
		}
		else if (!searching)
		{
			Caption(fmt::format("Blender is free. Strata needs version {}.{} or newer.", Blender::c_OldestVersion.Major, Blender::c_OldestVersion.Minor),
				colors.TextSecondary, width);
		}
		// Not while a good one may still be asked, nor where another would not be used.
		const bool offered = !searching && !overridden && (!program || !program->IsUsable());
		if (offered && UI::LinkButton("Blender.Download", "Download it from blender.org", nullptr, c_DownloadPage)
			&& !Platform::OpenWithDefaultApplication(c_DownloadPage))
		{
			ST_WARN("The system has no browser to open {} with", c_DownloadPage);
		}
	}

	void BlenderPage::DrawFound(EditorPanelContext& context, float width)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		BlenderPrograms& programs = context.Context.GetBlenderPrograms();
		const std::vector<BlenderInstallation>& found = programs.GetFound();
		const std::string userProgram = programs.GetUserProgram();

		const bool overridden = programs.GetSource() == BlenderSource::Environment;
		Caption(found.empty() || overridden ? "On this machine:" : "On this machine (click to use):", colors.TextSecondary, width);
		const float nameWidth = ImGui::GetFontSize() * c_NameWidthInFontSizes;
		// One line of the list: a name, then a path or a word, shortened at its start where it is too long.
		const auto drawRow = [&](std::string_view probe, const std::string& name, const std::string& detail, bool selected, bool works, const std::string& tooltip)
		{
			const bool usable = works && !overridden;
			ImGui::PushID(probe.data(), probe.data() + probe.size());
			const ImVec2 start = ImGui::GetCursorScreenPos();
			UI::PushSelectionColors(selected);
			ImGui::BeginDisabled(!usable || m_Change->Pending);
			const bool picked = ImGui::Selectable("##Row", selected, ImGuiSelectableFlags_NoAutoClosePopups, ImVec2(width, 0.0f));
			ImGui::EndDisabled();
			UI::PopSelectionColors();
			const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled);
			UI::ItemProbe::Record(probe, usable, 0, name + " " + detail);
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
			drawList->AddText(start, ImGui::GetColorU32(usable ? colors.Text : colors.TextDisabled), name.c_str());
			ImGui::PopFont();
			UI::PushFont(UI::EditorFont::Mono, UI::TextSize::Caption);
			const std::string shown = UI::ElideStart(detail, std::max(width - nameWidth, 0.0f));
			drawList->AddText(ImVec2(start.x + nameWidth, start.y), ImGui::GetColorU32(usable ? colors.TextSecondary : colors.TextDisabled), shown.c_str());
			ImGui::PopFont();
			if (hovered)
				UI::Tooltip(tooltip);
			ImGui::PopID();
			return picked;
		};

		std::optional<std::string> chosen;
		if (!found.empty() && drawRow("Blender.Newest", "Newest", "the newest of these, also one you install later", userProgram.empty() && !overridden, true,
			"Strata uses the newest Blender it finds on this machine"))
		{
			chosen = std::string();
		}
		const std::optional<BlenderInstallation> current = programs.GetProgram();
		for (size_t index = 0; index < found.size(); index++)
		{
			const BlenderInstallation& installation = found[index];
			const std::string path = FileSystem::ToUTF8(installation.Program);
			const std::string& note = installation.Problem.empty() ? installation.Warning : installation.Problem;
			const bool selected = (overridden || !userProgram.empty()) && current && current->Program == installation.Program;
			if (drawRow(UI::NumberedProbeKey("Blender.Found.", index), GetTitle(installation), path, selected, installation.IsUsable(), note.empty() ? path : path + "\n" + note))
				chosen = path;
		}
		if (found.empty())
			Caption(programs.IsSearching() || !programs.HasSearched() ? "Looking..." : "None. If yours is elsewhere, name it below.", colors.TextSecondary, width);
		if (UI::DialogButton("Blender.Search", "Search Again", false, !programs.IsSearching()))
			programs.Search();
		if (chosen && *chosen != userProgram)
			SetProgram(context, *chosen);
	}

	void BlenderPage::SetProgram(EditorPanelContext& context, const std::string& program)
	{
		m_Change = CreateRef<Change>();
		// Checked here first: the command's refusals are written for its callers.
		const std::string named = Blender::CleanProgram(program);
		const std::filesystem::path path = FileSystem::FromUTF8(named);
		std::string problem;
		if (!Blender::IsLastingProgram(path))
			problem = fmt::format("'{}' is only part of a path", named);
		else if (!named.empty())
			Blender::ResolveProgram(path, &problem);
		if (!problem.empty())
		{
			m_Change->Error = MakeSentence(std::move(problem)) + (m_FilePicker ? " Pick Blender with Browse..., or name the folder it is in."
				: " Name the program, or the folder it is in.");
			return;
		}
		m_Change->Pending = context.Runner.Run(context.Context, context.Commands, "blender.setProgram", { { "program", named } },
			[change = m_Change](const EditorCommandResult& result)
		{
			change->Pending = false;
			change->Error = result.Success || result.ErrorKind == EditorCommandError::Cancelled ? std::string() : result.Error;
		}, CommandOrigin { CommandSource::UI });
	}

}
