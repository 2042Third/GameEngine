#include "UI/SaveSceneDialog.h"

#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "UI/EditorFonts.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <set>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr float c_WidthInFontSizes = 26.0f;
		constexpr const char* c_AssetRoot = "Assets";

		std::string GetFolderLabel(const std::string& folder)
		{
			return folder.empty() ? std::string(c_AssetRoot) : fmt::format("{}/{}", c_AssetRoot, folder);
		}

		std::string MakePath(const std::string& folder, const std::string& name)
		{
			return fmt::format("{}{}{}.stscene", folder, folder.empty() ? "" : "/", name);
		}

		bool IsTaken(const EditorAssetManager& assets, const std::string& path)
		{
			return FileSystem::Exists(assets.GetAssetDirectory() / FileSystem::FromUTF8(path));
		}

		// `name`, or the next of "Level 2", "Level 3" that no scene of the folder has.
		std::string FindFreeName(const EditorAssetManager& assets, const std::string& folder, const std::string& name)
		{
			constexpr uint32_t c_MostTries = 100;
			if (!IsTaken(assets, MakePath(folder, name)))
				return name;
			std::string stem = name;
			while (!stem.empty() && stem.back() >= '0' && stem.back() <= '9')
				stem.pop_back();
			// "Level2" is a name of its own; "Level 2" counts on.
			stem = stem.size() > 1 && stem.back() == ' ' ? stem.substr(0, stem.size() - 1) : name;
			for (uint32_t number = 2; number < c_MostTries; number++)
			{
				std::string candidate = fmt::format("{} {}", stem, number);
				if (!IsTaken(assets, MakePath(folder, candidate)))
					return candidate;
			}
			return name;
		}

		// The project's folders, those that hold scenes first: the others are mostly models' and textures'.
		std::vector<std::string> ListFolders(const EditorAssetManager& assets)
		{
			std::set<std::string> withScenes = { SaveSceneDialog::c_DefaultFolder };
			for (const AssetListing& listing : assets.ListAssets("", true))
			{
				if (listing.Type == AssetType::Scene)
					withScenes.insert(FileSystem::ToUTF8(FileSystem::FromUTF8(listing.Path).parent_path()));
			}
			std::vector<std::string> folders(withScenes.begin(), withScenes.end());
			if (!withScenes.contains(std::string()))
				folders.push_back(std::string());
			for (std::string& folder : assets.GetFolders())
			{
				if (!withScenes.contains(folder))
					folders.push_back(std::move(folder));
			}
			return folders;
		}

	}

	void SaveSceneDialog::Request(EditorContext& context, std::function<void(bool saved)> then)
	{
		const EditorAssetManager* assets = context.GetAssetManager();
		const Ref<Scene>& scene = context.GetEditScene();
		if (!assets || !scene)
			return;
		m_Scene = scene;
		m_Folder = c_DefaultFolder;
		// A copy goes beside the scene it is made of.
		if (const std::optional<AssetMetadata> metadata = assets->GetMetadata(context.GetSceneHandle()))
			m_Folder = FileSystem::ToUTF8(FileSystem::FromUTF8(metadata->Path).parent_path());
		m_Name = FindFreeName(*assets, m_Folder, scene->GetName());
		m_Folders = ListFolders(*assets);
		// Offered before it exists: saving makes it.
		if (std::find(m_Folders.begin(), m_Folders.end(), m_Folder) == m_Folders.end())
			m_Folders.push_back(m_Folder);
		m_CheckedPath.clear();
		m_ListOpen = false;
		m_FocusName = true;
		m_Then = std::move(then);
		m_OpenRequested = true;
	}

	std::string SaveSceneDialog::GetPath(const EditorContext& context, std::string& problem)
	{
		if (m_Name.empty())
		{
			problem = "Type a name for the scene.";
			return {};
		}
		if (m_Name.find_first_of("<>:\"/\\|?*") != std::string::npos || m_Name.front() == '.' || m_Name.front() == ' ' || m_Name.back() == '.' || m_Name.back() == ' ')
		{
			problem = "A name cannot hold any of < > : \" / \\ | ? *, nor begin or end with a dot or a space.";
			return {};
		}
		if (std::any_of(m_Name.begin(), m_Name.end(), [](char character) { return static_cast<unsigned char>(character) < 0x20 || character == 0x7F; }))
		{
			problem = "The name holds a character that cannot be seen, such as a tab: type it anew.";
			return {};
		}
		if (FileSystem::IsReservedDeviceName(m_Name))
		{
			problem = fmt::format("Windows keeps the name '{}' for a device: type another name.", m_Name);
			return {};
		}
		std::string path = MakePath(m_Folder, m_Name);
		const EditorAssetManager* assets = context.GetAssetManager();
		// Asked again when the name, the folder or the project's assets changed, not every frame: a drive that went away can hold
		// the question for a long time. A file that comes in between is refused by the save.
		if (assets && (path != m_CheckedPath || assets->GetChangeVersion() != m_CheckedVersion))
		{
			m_CheckedPath = path;
			m_CheckedVersion = assets->GetChangeVersion();
			m_Taken = IsTaken(*assets, path);
		}
		if (assets && m_Taken)
		{
			problem = fmt::format("There is a '{}' in {} already: type another name.", m_Name, GetFolderLabel(m_Folder));
			return {};
		}
		return path;
	}

	void SaveSceneDialog::DrawFolder(float width)
	{
		UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
		ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
		ImGui::TextUnformatted("Folder");
		ImGui::PopStyleColor();
		ImGui::PopFont();
		ImGui::SetNextItemWidth(width);
		const std::string label = GetFolderLabel(m_Folder);
		const bool open = ImGui::BeginCombo("##Folder", label.c_str());
		UI::ItemProbe::Record("SaveScene.Folder", true, 0, label);
		m_ListOpen = open;
		if (!open)
			return;
		ImGuiListClipper clipper;
		clipper.Begin(static_cast<int>(m_Folders.size()));
		while (clipper.Step())
		{
			for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; index++)
			{
				const std::string& folder = m_Folders[static_cast<size_t>(index)];
				ImGui::PushID(index);
				if (ImGui::Selectable(GetFolderLabel(folder).c_str(), folder == m_Folder))
					m_Folder = folder;
				ImGui::PopID();
				UI::ItemProbe::Record(fmt::format("SaveScene.Folder.{}", folder));
			}
		}
		ImGui::EndCombo();
	}

	void SaveSceneDialog::Close()
	{
		ImGui::CloseCurrentPopup();
		m_Open = false;
		m_Scene.reset();
		m_Then = nullptr;
		m_Folders.clear();
	}

	void SaveSceneDialog::Draw(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner)
	{
		if (m_OpenRequested)
		{
			UI::OpenModal(c_PopupName);
			m_OpenRequested = false;
		}
		bool open = true;
		m_Open = UI::BeginModal(c_PopupName, "Save Scene As", &open);
		if (!m_Open)
			return;
		if (!open || !context.HasProject() || context.IsPlaying() || m_Scene.lock() != context.GetEditScene())
		{
			Close();
			UI::EndModal();
			return;
		}

		const bool editing = ImGui::IsAnyItemActive();
		const float width = ImGui::GetFontSize() * c_WidthInFontSizes;
		const bool listWasOpen = m_ListOpen;
		// The name is what a person came to type: the field takes the keyboard, its text selected, again when Enter found a name
		// that cannot be.
		if (std::exchange(m_FocusName, false))
		{
			ImGui::SetKeyboardFocusHere();
			m_SelectName = true;
		}
		UI::TextField("SaveScene.Name", "Name", m_Name, "What the scene is called", width);
		// ImGui gives a field it knows its old cursor back instead: what is typed would go beside the name that cannot be.
		if (m_SelectName && ImGui::IsItemActivated())
		{
			if (ImGuiInputTextState* state = ImGui::GetInputTextState(ImGui::GetItemID()))
				state->SelectAll();
			m_SelectName = false;
		}
		const bool submitted = ImGui::IsItemDeactivated() && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
		ImGui::Spacing();
		DrawFolder(width);
		ImGui::Spacing();

		std::string problem;
		const std::string path = GetPath(context, problem);
		const std::string caption = problem.empty() ? fmt::format("Saves the scene as Assets/{}.", path) : problem;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
		ImGui::PushStyleColor(ImGuiCol_Text, problem.empty() ? colors.TextSecondary : colors.Warning);
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
		ImGui::TextUnformatted(caption.c_str());
		ImGui::PopTextWrapPos();
		ImGui::PopStyleColor();
		ImGui::PopFont();
		UI::ItemProbe::Record("SaveScene.Caption", problem.empty(), 0, caption);
		ImGui::Spacing();

		// Cancel, then the primary button at the right end, as the editor's other dialogs place them.
		const float buttons = UI::DialogButtonWidth("Cancel") + ImGui::GetStyle().ItemSpacing.x + UI::DialogButtonWidth("Save");
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(width - buttons, 0.0f));
		m_FocusName = submitted && !problem.empty();
		// Escape leaves the field or the open list first (ImGui closed the list before this frame), then closes the dialog.
		const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
		const bool cancelled = UI::DialogButton("SaveScene.Cancel", "Cancel") || (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !editing && !listWasOpen && focused);
		ImGui::SameLine();
		const bool confirmed = UI::DialogButton("SaveScene.Save", "Save", true, problem.empty()) || (submitted && problem.empty());
		if (cancelled)
		{
			Close();
		}
		else if (confirmed)
		{
			// The save writes in the background: a failure comes as a notification of its own.
			const std::function<void(bool saved)> then = std::move(m_Then);
			Close();
			runner.Run(context, commands, "scene.saveAs", { { "path", path } }, [then](const EditorCommandResult& result)
			{
				if (then)
					then(result.Success);
			}, CommandOrigin { CommandSource::UI });
		}
		UI::EndModal();
	}

}
