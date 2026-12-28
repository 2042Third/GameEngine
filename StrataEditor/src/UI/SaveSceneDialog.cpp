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
#include <spdlog/fmt/fmt.h>

#include <algorithm>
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

	}

	void SaveSceneDialog::Request(EditorContext& context, std::function<void(bool saved)> then)
	{
		const EditorAssetManager* assets = context.GetAssetManager();
		const Ref<Scene>& scene = context.GetEditScene();
		if (!assets || !scene)
			return;
		m_Scene = scene;
		m_Name = scene->GetName();
		m_Folder = c_DefaultFolder;
		// A copy goes beside the scene it is made of.
		if (const std::optional<AssetMetadata> metadata = assets->GetMetadata(context.GetSceneHandle()))
			m_Folder = FileSystem::ToUTF8(FileSystem::FromUTF8(metadata->Path).parent_path());
		std::replace(m_Folder.begin(), m_Folder.end(), '\\', '/');
		m_Folders = assets->GetFolders();
		m_Folders.insert(m_Folders.begin(), std::string());
		// Offered before it exists: saving makes it.
		if (std::find(m_Folders.begin(), m_Folders.end(), m_Folder) == m_Folders.end())
			m_Folders.push_back(m_Folder);
		m_Then = std::move(then);
		m_OpenRequested = true;
	}

	std::string SaveSceneDialog::GetPath(const EditorContext& context, std::string& problem) const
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
		std::string path = fmt::format("{}{}{}.stscene", m_Folder, m_Folder.empty() ? "" : "/", m_Name);
		const EditorAssetManager* assets = context.GetAssetManager();
		if (assets && FileSystem::Exists(assets->GetAssetDirectory() / FileSystem::FromUTF8(path)))
		{
			problem = fmt::format("There is a '{}' in {} already: type another name.", m_Name, GetFolderLabel(m_Folder));
			return {};
		}
		return path;
	}

	void SaveSceneDialog::DrawFolder(float width)
	{
		ImGui::TextUnformatted("Folder");
		ImGui::SetNextItemWidth(width);
		const std::string label = GetFolderLabel(m_Folder);
		const bool open = ImGui::BeginCombo("##Folder", label.c_str());
		UI::ItemProbe::Record("SaveScene.Folder", true, 0, label);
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
		// The name is what a person came to type: the field takes the keyboard, its text selected.
		if (ImGui::IsWindowAppearing())
			ImGui::SetKeyboardFocusHere();
		UI::TextField("SaveScene.Name", "Name", m_Name, "What the scene is called", width);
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
		// Escape leaves the field first, then closes the dialog.
		const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
		const bool cancelled = UI::DialogButton("SaveScene.Cancel", "Cancel") || (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !editing && focused);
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
