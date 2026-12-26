#pragma once

#include "Editor/UndoStack.h"

#include <Strata/Project/Project.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace Strata
{

	class EditorContext;

	// Renaming the open project as one undo step (project.rename, Project Settings > Game > Rename): the project's name and its
	// file's, which the exported game and the directory of its players' saves take. The project's directory and its script
	// module keep their names. The project file is moved and written in the background (EditorContext::SetProjectIdentity); the
	// scene stays saved.
	class ProjectRenameAction final : public EditorAction
	{
	public:
		ProjectRenameAction(EditorContext& context, ProjectIdentity before, ProjectIdentity after);

		const std::string& GetName() const override { return m_Name; }
		bool Execute(std::string* outError) override;
		bool Undo(std::string* outError) override;
		bool ChangesScene() const override { return false; }
	private:
		bool Apply(const ProjectIdentity& identity, std::string* outError);
	private:
		EditorContext& m_Context;
		std::string m_Name;
		uint64_t m_ProjectGeneration; // The project the step renames (EditorContext::GetProjectGeneration)
		ProjectIdentity m_Before;
		ProjectIdentity m_After;
	};

	// Renames the open project; its own name records nothing. False with the reason, changing nothing: no project, a name no
	// project can have (Project::IsValidName), or another file that has the new project file's name.
	bool RenameProject(EditorContext& context, const std::string& name, std::string* outError);

	// The saves players of a game have on this machine.
	struct PlayerSaves
	{
		std::filesystem::path Directory;
		size_t Count = 0;
	};

	// The saves of players of a game called `gameName` that one called `newName` would not find (their directories differ);
	// nullopt when there are none, or nowhere to look (EditorContext::GetPlayerDataDirectory). Reads the directory: ask once,
	// not every frame.
	std::optional<PlayerSaves> FindSavesLeftBehind(const EditorContext& context, const std::string& gameName, const std::string& newName);

}
