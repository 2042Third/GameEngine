#include "UI/ProjectDialogs.h"

#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/ProjectRename.h"
#include "Editor/ProjectTemplates.h"
#include "Editor/SettingsFileWriter.h"
#include "Editor/UndoStack.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/EditorShell.h"
#include "UI/FileDialogs.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/TextFormat.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Platform.h>
#include <Strata/Core/SaveFiles.h>
#include <Strata/Project/Project.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <system_error>
#include <utility>

namespace Strata
{

	namespace
	{

		// Template cards, in text heights.
		constexpr float c_TemplateCardWidthInFontSizes = 16.0f;
		constexpr float c_TemplateCardMinHeightInFontSizes = 7.0f;
		// The Open Sample dialog's content width, in text heights.
		constexpr float c_SampleDialogWidthInFontSizes = 32.0f;
		// Suggested names count up to here before giving up on a free one.
		constexpr int c_MaxNameSuffix = 999;
		constexpr const char* c_InvalidNameText = "leave out <>:\"/\\|?*, spaces or a dot at the end, and names such as CON.";

		const char* GetTemplateIcon(std::string_view id)
		{
			if (id == ProjectTemplates::c_Basic3D)
				return Icons::MountainSnow;
			if (id == ProjectTemplates::c_Empty)
				return Icons::Box;
			return Icons::LayoutTemplate;
		}

		// A name nothing in the location has taken: "My Project", "My Project 2", ...
		std::string MakeUniqueName(const std::filesystem::path& location, const std::string& base)
		{
			for (int number = 1; number <= c_MaxNameSuffix; number++)
			{
				std::string name = number == 1 ? base : fmt::format("{} {}", base, number);
				if (!FileSystem::Exists(location / FileSystem::FromUTF8(name)))
					return name;
			}
			return base;
		}

		bool IsEmptyDirectory(const std::filesystem::path& path)
		{
			std::error_code error;
			const bool empty = std::filesystem::is_directory(path, error) && std::filesystem::is_empty(path, error);
			return empty && !error;
		}

		// A label over a group of fields, like the text fields' own labels.
		void FieldLabel(std::string_view text)
		{
			UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
			ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
			ImGui::TextUnformatted(text.data(), text.data() + text.size());
			ImGui::PopStyleColor();
			ImGui::PopFont();
		}

		// What the dialog will do, or what keeps it from doing it, wrapped at the dialog's width.
		void Outcome(const std::string& text, const ImVec4& color, float width)
		{
			UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
			ImGui::PushStyleColor(ImGuiCol_Text, color);
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
			ImGui::TextUnformatted(text.c_str(), text.c_str() + text.size());
			ImGui::PopTextWrapPos();
			ImGui::PopStyleColor();
			ImGui::PopFont();
		}

		// A path in the outcome's font as lines of at most `width` that end after its separators: ImGui breaks lines at spaces, and
		// a word longer than a line anywhere.
		std::string BreakPath(const std::filesystem::path& path, float width)
		{
			const std::string text = UI::DisplayPath(path);
			UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
			std::string lines;
			size_t line = 0;
			size_t begin = 0;
			while (begin < text.size())
			{
				const size_t separator = text.find_first_of("/\\", begin);
				const size_t end = separator == std::string::npos ? text.size() : separator + 1;
				if (begin > line && ImGui::CalcTextSize(text.data() + line, text.data() + end).x > width)
				{
					lines.append(text, line, begin - line).append("\n");
					line = begin;
				}
				begin = end;
			}
			lines.append(text, line, std::string::npos);
			ImGui::PopFont();
			return lines;
		}

		// Cancel and the primary button at the right end of the dialog's width.
		void PlaceDialogButtons(float width, const char* cancel, const char* confirm)
		{
			const float buttons = UI::DialogButtonWidth(cancel) + ImGui::GetStyle().ItemSpacing.x + UI::DialogButtonWidth(confirm);
			ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(width - buttons, 0.0f));
		}

		// The name is what a person types first: its field, drawn next, takes the keyboard with its text selected when the dialog
		// appears.
		void FocusNameField()
		{
			if (ImGui::IsWindowAppearing())
				ImGui::SetKeyboardFocusHere();
		}

		// Runs a command that finishes at once; the error of a failure goes to outError.
		bool RunNow(EditorPanelContext& context, std::string_view name, const nlohmann::json& parameters, nlohmann::json* outValue, std::string& outError)
		{
			EditorCommandResult result = context.Commands.Execute(context.Context, name, parameters, CommandOrigin { CommandSource::UI });
			if (result.IsPending())
			{
				ST_ASSERT(false, "{} finishes over several frames: run it through the EditorCommandRunner", name);
				outError = fmt::format("{} cannot be run from this dialog", name);
				return false;
			}
			if (!result.Success)
			{
				outError = result.Error;
				return false;
			}
			if (outValue)
				*outValue = std::move(result.Value);
			return true;
		}

		bool IsEnterPressed()
		{
			return ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
		}

	}

	ProjectDialogs::~ProjectDialogs()
	{
		RemoveSettingsHandler();
	}

	std::filesystem::path ProjectDialogs::GetDefaultLocation()
	{
		if (const std::optional<std::filesystem::path> home = Platform::FindHomeDirectory())
			return *home / c_DefaultLocationName;
		return Platform::GetUserDataDirectory("Strata") / "Projects";
	}

	std::filesystem::path ProjectDialogs::GetLocation() const
	{
		if (!m_RememberedLocation.empty())
			return m_RememberedLocation;
		return m_DefaultLocation.empty() ? GetDefaultLocation() : m_DefaultLocation;
	}

	void ProjectDialogs::SetLocation(const std::filesystem::path& location)
	{
		if (location == m_RememberedLocation)
			return;
		m_RememberedLocation = location;
		if (ImGui::GetCurrentContext())
			ImGui::MarkIniSettingsDirty();
	}

	void ProjectDialogs::OpenNewProject(EditorPanelContext& context, const std::string& templateId)
	{
		m_Templates.clear();
		nlohmann::json value;
		std::string error;
		if (RunNow(context, "project.templates", nlohmann::json::object(), &value, error) && value.contains("templates"))
		{
			for (const nlohmann::json& entry : value["templates"])
				m_Templates.push_back({ entry.value("id", ""), entry.value("name", ""), entry.value("description", "") });
		}
		else
		{
			ST_ERROR("The project templates are unavailable: {}", error);
		}
		// People start from the lit template, so it comes first and is chosen.
		std::stable_partition(m_Templates.begin(), m_Templates.end(), [](const TemplateCard& card) { return card.Id == ProjectTemplates::c_Basic3D; });
		const bool known = std::any_of(m_Templates.begin(), m_Templates.end(), [&templateId](const TemplateCard& card) { return card.Id == templateId; });
		m_TemplateId = known ? templateId : (m_Templates.empty() ? std::string() : m_Templates.front().Id);

		const std::filesystem::path location = GetLocation();
		m_LocationText = UI::DisplayPath(location);
		m_Name = MakeUniqueName(location, c_DefaultProjectName);
		m_Error.clear();
		m_CheckedName.clear();
		m_CheckedLocation.clear();
		NoteAnswer(context.Context);
		m_Dialog = Dialog::NewProject;
		m_OpenRequested = true;
	}

	bool ProjectDialogs::OpenSample(EditorPanelContext& context, const std::string& sampleId, std::string* outError)
	{
		nlohmann::json value;
		std::string error;
		if (!RunNow(context, "project.samples", nlohmann::json::object(), &value, error))
		{
			if (outError)
				*outError = error;
			return false;
		}
		const nlohmann::json& samples = value["samples"];
		const auto sample = std::find_if(samples.begin(), samples.end(), [&sampleId](const nlohmann::json& entry) { return entry.value("id", "") == sampleId; });
		if (sample == samples.end())
		{
			if (outError)
				*outError = fmt::format("There is no sample '{}'", sampleId);
			return false;
		}
		m_SampleId = sampleId;
		m_SampleName = sample->value("name", sampleId);
		m_SampleDescription = sample->value("description", "");

		const std::filesystem::path location = GetLocation();
		m_LocationText = UI::DisplayPath(location);
		// A name of the person's own to start from: the game they make of the sample is not the sample.
		const std::string suggestion = "My " + m_SampleName;
		m_Name = MakeUniqueName(location, Project::IsValidName(suggestion) ? suggestion : "My " + sampleId);
		m_Error.clear();
		m_CheckedName.clear();
		m_CheckedLocation.clear();
		NoteAnswer(context.Context);
		m_Dialog = Dialog::OpenSample;
		m_OpenRequested = true;
		return true;
	}

	void ProjectDialogs::NoteAnswer(EditorContext& context)
	{
		// The dialogs open once the person has answered (EditorShell::RequestDiscardChanges), so what the scene holds now is
		// what they answered about.
		m_AnsweredVersion = context.GetUndoStack().GetVersion();
		m_AnsweredWrites = GetProjectFileWrites(context);
		m_Answered = false;
	}

	uint64_t ProjectDialogs::GetProjectFileWrites(const EditorContext& context)
	{
		return context.GetProjectFileWriter() ? context.GetProjectFileWriter()->GetWriteCount() : 0;
	}

	bool ProjectDialogs::MayReplaceScene(EditorPanelContext& context)
	{
		EditorContext& editor = context.Context;
		// The dialogs create or open a project, which releases the open one: its unwritten settings (the project file's last
		// write failed) are asked about too, for the failure the person saw.
		// A prefab opened in prefab edit mode since (an agent's) is never answered for: the person is asked about it and the scene
		// parked behind it (RequestReleaseProject leaves the mode first).
		const bool answered = !editor.IsEditingPrefab() && (!editor.HasUnsavedChanges() || editor.GetUndoStack().GetVersion() == m_AnsweredVersion)
			&& (!editor.HasUnwrittenProjectSettings() || GetProjectFileWrites(editor) == m_AnsweredWrites);
		// A save in flight (an agent's scene.save while the dialog is open) is never lost: the project waits for it, as the
		// commands that replace the scene do, so that they run at once once it is written.
		if (!context.Shell)
			return !editor.HasSavesInFlight();
		if (answered && !editor.HasSavesInFlight())
			return true;
		// The scene changed since the answer, or a save writes: the person decides about these changes too (after the saving
		// dialog), over the dialog (DrawDiscardQuestion). The answer may come in a later frame; the dialog submits once it came.
		EditorContext* answeredContext = &editor;
		context.Shell->RequestReleaseProject([this, answeredContext]()
		{
			m_AnsweredVersion = answeredContext->GetUndoStack().GetVersion();
			m_AnsweredWrites = GetProjectFileWrites(*answeredContext);
			m_Answered = true;
		});
		return false;
	}

	void ProjectDialogs::Draw(EditorPanelContext& context)
	{
		if (m_OpenRequested)
		{
			UI::OpenModal(m_Dialog == Dialog::NewProject ? c_NewProjectPopup : m_Dialog == Dialog::OpenSample ? c_OpenSamplePopup : c_RenameProjectPopup);
			m_OpenRequested = false;
		}
		if (m_Dialog == Dialog::NewProject)
			DrawNewProject(context);
		else if (m_Dialog == Dialog::OpenSample)
			DrawOpenSample(context);
		else if (m_Dialog == Dialog::RenameProject)
			DrawRenameProject(context);
	}

	void ProjectDialogs::DrawNewProject(EditorPanelContext& context)
	{
		bool open = true;
		if (!UI::BeginModal(c_NewProjectPopup, "New Project", &open))
		{
			m_Dialog = Dialog::None;
			return;
		}
		// Escape leaves a field first, then closes the dialog.
		const bool editing = ImGui::IsAnyItemActive();
		const ImGuiStyle& style = ImGui::GetStyle();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float fontSize = ImGui::GetFontSize();
		// As tall as the longest description needs.
		ImVec2 cardSize(std::round(fontSize * c_TemplateCardWidthInFontSizes), std::round(fontSize * c_TemplateCardMinHeightInFontSizes));
		for (const TemplateCard& card : m_Templates)
			cardSize.y = std::max(cardSize.y, UI::GetCardHeight(cardSize.x, true, card.Name, card.Description));
		const float cardCount = static_cast<float>(std::max<size_t>(m_Templates.size(), 2));
		const float width = cardSize.x * cardCount + style.ItemSpacing.x * (cardCount - 1.0f);

		FieldLabel("Template");
		for (size_t index = 0; index < m_Templates.size(); index++)
		{
			const TemplateCard& card = m_Templates[index];
			if (index > 0)
				ImGui::SameLine();
			const std::string id = "NewProject.Template." + card.Id;
			if (UI::Card(id.c_str(), GetTemplateIcon(card.Id), card.Name, card.Description, cardSize, card.Id == m_TemplateId))
				m_TemplateId = card.Id;
		}
		ImGui::Spacing();

		FocusNameField();
		UI::TextField("NewProject.Name", "Name", m_Name, "Project name", width);
		bool submit = ImGui::IsItemDeactivated() && IsEnterPressed();
		submit |= DrawLocationField(width);

		std::string problem;
		const std::filesystem::path target = GetTarget(m_Name, problem);
		ImGui::Spacing();
		if (!m_Error.empty())
			Outcome(m_Error, colors.Error, width);
		else if (!problem.empty())
			Outcome(problem, colors.Warning, width);
		else
			Outcome("Creates " + UI::DisplayPath(target), colors.TextSecondary, width);
		ImGui::Spacing();

		PlaceDialogButtons(width, "Cancel", "Create");
		// Escape belongs to the question over the dialog while that shows.
		const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
		if (UI::DialogButton("NewProject.Cancel", "Cancel") || (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !editing && focused))
			open = false;
		ImGui::SameLine();
		submit |= UI::DialogButton("NewProject.Create", "Create", true, problem.empty());
		submit |= std::exchange(m_Answered, false);
		if (submit && problem.empty() && open && MayReplaceScene(context))
		{
			// The person has answered the question about the unsaved changes the scene has (MayReplaceScene).
			nlohmann::json parameters = { { "directory", FileSystem::ToUTF8(target) }, { "name", m_Name }, { "force", true } };
			if (!m_TemplateId.empty())
				parameters["template"] = m_TemplateId;
			std::string error;
			if (RunNow(context, "project.create", parameters, nullptr, error))
			{
				SetLocation(target.parent_path());
				open = false;
			}
			else
			{
				m_Error = error;
			}
		}
		if (context.Shell)
			context.Shell->DrawDiscardQuestion();
		if (!open)
		{
			ImGui::CloseCurrentPopup();
			m_Dialog = Dialog::None;
		}
		UI::EndModal();
	}

	void ProjectDialogs::DrawOpenSample(EditorPanelContext& context)
	{
		bool open = true;
		if (!UI::BeginModal(c_OpenSamplePopup, "Open Sample", &open))
		{
			m_Dialog = Dialog::None;
			return;
		}
		const bool editing = ImGui::IsAnyItemActive();
		const ImGuiStyle& style = ImGui::GetStyle();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float width = ImGui::GetFontSize() * c_SampleDialogWidthInFontSizes;

		// The sample: its icon, name and what it is.
		const ImVec2 start = ImGui::GetCursorPos();
		UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Display);
		ImGui::PushStyleColor(ImGuiCol_Text, colors.Accent);
		ImGui::TextUnformatted(Icons::Gamepad2);
		ImGui::PopStyleColor();
		const float iconWidth = ImGui::GetItemRectSize().x;
		ImGui::PopFont();
		ImGui::SetCursorPos(ImVec2(start.x + iconWidth + style.ItemSpacing.x * 2.0f, start.y));
		ImGui::BeginGroup();
		UI::Heading(m_SampleName, UI::TextSize::Title);
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
		ImGui::PushTextWrapPos(start.x + width);
		ImGui::TextUnformatted(m_SampleDescription.c_str(), m_SampleDescription.c_str() + m_SampleDescription.size());
		ImGui::PopTextWrapPos();
		ImGui::PopStyleColor();
		ImGui::EndGroup();
		ImGui::Spacing();
		ImGui::Spacing();

		FocusNameField();
		UI::TextField("OpenSample.Name", "Name", m_Name, "What your copy is called", width);
		bool submit = ImGui::IsItemDeactivated() && IsEnterPressed();
		submit |= DrawLocationField(width);

		std::string problem;
		const std::filesystem::path target = GetTarget(m_Name, problem);
		ImGui::Spacing();
		if (!m_Error.empty())
		{
			Outcome(m_Error, colors.Error, width);
		}
		else if (!problem.empty())
		{
			Outcome(problem, colors.Warning, width);
		}
		else
		{
			const std::string text = fmt::format("Copies the sample to {} and opens the copy; the sample itself stays as it is. The game you export from it and "
				"its players' saves take the name too. {} builds its scripts the first time, which takes a while.", UI::DisplayPath(target), KeymapInput::WithShortcut("Play", KeymapActions::c_Play));
			Outcome(text, colors.TextSecondary, width);
			UI::ItemProbe::Record("OpenSample.Outcome", true, 0, text);
		}
		ImGui::Spacing();

		PlaceDialogButtons(width, "Cancel", "Copy and Open");
		const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
		if (UI::DialogButton("OpenSample.Cancel", "Cancel") || (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !editing && focused))
			open = false;
		ImGui::SameLine();
		submit |= UI::DialogButton("OpenSample.Open", "Copy and Open", true, problem.empty());
		submit |= std::exchange(m_Answered, false);
		if (submit && problem.empty() && open && MayReplaceScene(context))
		{
			// The copy opens at once (a failure answers at once and stays in the dialog); its start scene loads over the next frames.
			// Like New Project: the person has answered the question about the scene's unsaved changes.
			std::string error = StartEditorCommand(context.Runner, context.Context, context.Commands, "project.openSample",
				{ { "sample", m_SampleId }, { "directory", FileSystem::ToUTF8(target) }, { "name", m_Name }, { "force", true } });
			if (error.empty())
			{
				SetLocation(target.parent_path());
				open = false;
			}
			else
			{
				m_Error = std::move(error);
			}
		}
		if (context.Shell)
			context.Shell->DrawDiscardQuestion();
		if (!open)
		{
			ImGui::CloseCurrentPopup();
			m_Dialog = Dialog::None;
		}
		UI::EndModal();
	}

	void ProjectDialogs::OpenRenameProject(EditorContext& context)
	{
		m_Name = context.GetProject()->GetConfig().Name;
		m_CheckedName.clear();
		m_Error.clear();
		m_RenameProblem.clear();
		m_RenameWarning.clear();
		m_RenamedProject = context.GetProjectGeneration();
		m_Dialog = Dialog::RenameProject;
		m_OpenRequested = true;
	}

	void ProjectDialogs::DrawRenameProject(EditorPanelContext& context)
	{
		EditorContext& editor = context.Context;
		bool open = editor.HasProject() && editor.GetProjectGeneration() == m_RenamedProject;
		if (!UI::BeginModal(c_RenameProjectPopup, "Rename Project", &open))
		{
			m_Dialog = Dialog::None;
			return;
		}
		const bool editing = ImGui::IsAnyItemActive();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float width = ImGui::GetFontSize() * c_SampleDialogWidthInFontSizes;

		FocusNameField();
		UI::TextField("RenameProject.Name", "Name", m_Name, "Project name", width);
		bool submit = ImGui::IsItemDeactivated() && IsEnterPressed();
		// Null once the project went (it closes with the frame).
		const Ref<Project> project = editor.GetProject();
		if (project && m_Name != m_CheckedName)
		{
			m_CheckedName = m_Name;
			m_Error.clear();
			m_RenameProblem.clear();
			m_RenameWarning.clear();
			const std::string& current = project->GetConfig().Name;
			const ProjectIdentity identity = project->MakeIdentity(m_Name);
			if (m_Name.empty())
				m_RenameProblem = "Enter a name.";
			else if (!Project::IsValidName(m_Name))
				m_RenameProblem = std::string("The name becomes file names: ") + c_InvalidNameText;
			else if (!editor.IsProjectFileFree(identity.File))
				m_RenameProblem = fmt::format("The project's folder already holds a \"{}\": choose another name.", FileSystem::ToUTF8(identity.File.filename()));
			else if (const std::optional<PlayerSaves> saves = FindSavesLeftBehind(editor, current, m_Name))
			{
				m_RenameWarning = fmt::format("The game exported as \"{}\" has {} on this computer, beside its players' options and controls, in\n{}\n"
					"The renamed game does not find them. To keep them, rename that folder to \"{}\" as well.", current,
					saves->Count == 1 ? std::string("1 save") : fmt::format("{} saves", saves->Count), BreakPath(saves->Directory.parent_path(), width),
					SaveFiles::MakeGameDirectoryName(m_Name));
			}
		}
		ImGui::Spacing();
		if (!m_Error.empty())
			Outcome(m_Error, colors.Error, width);
		else if (!m_RenameProblem.empty())
		{
			Outcome(m_RenameProblem, colors.Warning, width);
			UI::ItemProbe::Record("RenameProject.Problem", true, ImGui::GetColorU32(colors.Warning), m_RenameProblem);
		}
		else
			Outcome(fmt::format("Renames the project file; the game you export and the folder of its players' saves take the name too. The project's folder "
				"and its script module keep theirs{}.", project && !project->GetConfig().Game.Title.empty()
				? fmt::format(", and the game's title stays \"{}\"", project->GetConfig().Game.Title) : std::string()), colors.TextSecondary, width);
		if (!m_RenameWarning.empty())
		{
			ImGui::Spacing();
			Outcome(m_RenameWarning, colors.Warning, width);
			UI::ItemProbe::Record("RenameProject.Saves", true, ImGui::GetColorU32(colors.Warning), m_RenameWarning);
		}
		ImGui::Spacing();

		PlaceDialogButtons(width, "Cancel", "Rename");
		if (UI::DialogButton("RenameProject.Cancel", "Cancel") || (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !editing))
			open = false;
		ImGui::SameLine();
		submit |= UI::DialogButton("RenameProject.Rename", "Rename", true, m_RenameProblem.empty());
		if (submit && m_RenameProblem.empty() && open)
		{
			std::string error;
			if (RunNow(context, "project.rename", { { "name", m_Name } }, nullptr, error))
				open = false;
			else
				m_Error = std::move(error);
		}
		if (!open)
		{
			ImGui::CloseCurrentPopup();
			m_Dialog = Dialog::None;
		}
		UI::EndModal();
	}

	bool ProjectDialogs::DrawLocationField(float width)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const char* browseLabel = "Browse...";
		const float browseWidth = UI::DialogButtonWidth(browseLabel);
		UI::TextField("ProjectDialogs.Location", "Location", m_LocationText, "Folder the project goes into", std::max(width - browseWidth - style.ItemSpacing.x, 1.0f));
		const bool entered = ImGui::IsItemDeactivated() && IsEnterPressed();
		ImGui::SameLine();
		if (UI::DialogButton("ProjectDialogs.Browse", browseLabel, false, m_FolderPickerAvailable))
		{
			if (const std::optional<std::filesystem::path> folder = FileDialogs::PickFolder(FileSystem::FromUTF8(m_LocationText)))
				m_LocationText = UI::DisplayPath(*folder);
		}
		return entered;
	}

	std::filesystem::path ProjectDialogs::GetTarget(const std::string& folderName, std::string& outProblem)
	{
		if (folderName == m_CheckedName && m_LocationText == m_CheckedLocation)
		{
			outProblem = m_CheckedProblem;
			return m_CheckedTarget;
		}
		m_CheckedName = folderName;
		m_CheckedLocation = m_LocationText;
		m_Error.clear();

		const std::filesystem::path location = FileSystem::FromUTF8(m_LocationText);
		std::string problem;
		std::filesystem::path target;
		if (m_LocationText.empty())
			problem = "Choose the folder the project goes into.";
		else if (!location.is_absolute())
			problem = "The location must be a full path.";
		else if (FileSystem::Exists(location) && !FileSystem::IsDirectory(location))
			problem = "The location is a file, not a folder.";
		else if (folderName.empty())
			problem = "Enter a name.";
		else if (!Project::IsValidName(folderName))
			problem = std::string("The name becomes a folder and a file name: ") + c_InvalidNameText;
		else
		{
			target = location / FileSystem::FromUTF8(folderName);
			if (FileSystem::Exists(target) && !IsEmptyDirectory(target))
				problem = fmt::format("\"{}\" already exists in this location: choose another name.", folderName);
		}
		m_CheckedTarget = problem.empty() ? target : std::filesystem::path();
		m_CheckedProblem = problem;
		outProblem = problem;
		return m_CheckedTarget;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Settings (imgui.ini)
	////////////////////////////////////////////////////////////////////////////////

	void ProjectDialogs::InstallSettingsHandler()
	{
		ImGuiContext* context = ImGui::GetCurrentContext();
		if (!context)
			return;
		ImGui::RemoveSettingsHandler(c_SettingsName);
		ImGuiSettingsHandler handler;
		handler.TypeName = c_SettingsName;
		handler.TypeHash = ImHashStr(c_SettingsName);
		handler.ReadOpenFn = &ProjectDialogs::SettingsReadOpen;
		handler.ReadLineFn = &ProjectDialogs::SettingsReadLine;
		handler.WriteAllFn = &ProjectDialogs::SettingsWriteAll;
		handler.UserData = this;
		ImGui::AddSettingsHandler(&handler);
		m_SettingsContext = context;
	}

	void ProjectDialogs::RemoveSettingsHandler()
	{
		// Only this handler, and only while its context is current (it may be gone already).
		if (m_SettingsContext && ImGui::GetCurrentContext() == m_SettingsContext)
		{
			const ImGuiSettingsHandler* handler = ImGui::FindSettingsHandler(c_SettingsName);
			if (handler && handler->UserData == this)
				ImGui::RemoveSettingsHandler(c_SettingsName);
		}
		m_SettingsContext = nullptr;
	}

	void* ProjectDialogs::SettingsReadOpen(ImGuiContext*, ImGuiSettingsHandler* handler, const char* name)
	{
		return std::strcmp(name, "Settings") == 0 ? handler->UserData : nullptr;
	}

	void ProjectDialogs::SettingsReadLine(ImGuiContext*, ImGuiSettingsHandler*, void* entry, const char* line)
	{
		constexpr std::string_view key = "ProjectLocation=";
		const std::string_view text(line);
		if (text.substr(0, key.size()) != key)
			return;
		const std::filesystem::path location = FileSystem::FromUTF8(text.substr(key.size()));
		if (location.is_absolute())
			static_cast<ProjectDialogs*>(entry)->m_RememberedLocation = location;
	}

	void ProjectDialogs::SettingsWriteAll(ImGuiContext*, ImGuiSettingsHandler* handler, ImGuiTextBuffer* buffer)
	{
		const ProjectDialogs& dialogs = *static_cast<const ProjectDialogs*>(handler->UserData);
		if (dialogs.m_RememberedLocation.empty())
			return;
		// One line per setting: a location with a line break cannot be kept.
		const std::string location = FileSystem::ToUTF8(dialogs.m_RememberedLocation);
		if (location.find_first_of("\r\n") != std::string::npos)
			return;
		buffer->appendf("[%s][Settings]\nProjectLocation=%s\n\n", c_SettingsName, location.c_str());
	}

}
