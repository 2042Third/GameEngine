#include "Editor/ProjectRename.h"

#include "Editor/EditorContext.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/SaveFiles.h>

#include <utility>

namespace Strata
{

	ProjectRenameAction::ProjectRenameAction(EditorContext& context, ProjectIdentity before, ProjectIdentity after)
		: m_Context(context), m_Name(fmt::format("Rename Project to {}", after.Name)), m_ProjectGeneration(context.GetProjectGeneration()),
		m_Before(std::move(before)), m_After(std::move(after))
	{
	}

	bool ProjectRenameAction::Execute(std::string* outError)
	{
		return Apply(m_After, outError);
	}

	bool ProjectRenameAction::Undo(std::string* outError)
	{
		return Apply(m_Before, outError);
	}

	bool ProjectRenameAction::Apply(const ProjectIdentity& identity, std::string* outError)
	{
		// The history goes when the project does (a scene opens with the next one); this guards a step kept elsewhere.
		if (!m_Context.HasProject() || m_Context.GetProjectGeneration() != m_ProjectGeneration)
		{
			if (outError)
				*outError = fmt::format("'{}' renamed a project that is no longer open", m_Name);
			return false;
		}
		return m_Context.SetProjectIdentity(identity, outError);
	}

	bool RenameProject(EditorContext& context, const std::string& name, std::string* outError)
	{
		if (!context.HasProject() || !Project::IsValidName(name))
		{
			if (outError)
				*outError = context.HasProject() ? fmt::format("'{}' is not a valid project name (it becomes a file name)", name) : std::string("No project is open");
			return false;
		}
		ProjectIdentity before = context.GetProject()->GetIdentity();
		ProjectIdentity after = context.GetProject()->MakeIdentity(name);
		if (before == after)
			return true;
		return context.GetUndoStack().Execute(CreateScope<ProjectRenameAction>(context, std::move(before), std::move(after)), outError);
	}

	std::optional<PlayerSaves> FindSavesLeftBehind(const EditorContext& context, const std::string& gameName, const std::string& newName)
	{
		const std::string directory = SaveFiles::MakeGameDirectoryName(gameName);
		if (context.GetPlayerDataDirectory().empty() || directory == SaveFiles::MakeGameDirectoryName(newName))
			return std::nullopt;
		PlayerSaves saves;
		saves.Directory = SaveDirectory::GetGameDirectory(context.GetPlayerDataDirectory(), gameName);
		// Where the file system ignores case, a change of case leaves the game its directory.
		if (FileSystem::IsSameFile(saves.Directory, SaveDirectory::GetGameDirectory(context.GetPlayerDataDirectory(), newName)))
			return std::nullopt;
		saves.Count = SaveFiles::List(saves.Directory).size();
		return saves.Count > 0 ? std::optional<PlayerSaves>(std::move(saves)) : std::nullopt;
	}

}
