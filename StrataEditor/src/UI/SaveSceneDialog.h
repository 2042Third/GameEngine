#pragma once

#include <Strata/Scene/Scene.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Strata
{

	class EditorCommandRegistry;
	class EditorCommandRunner;
	class EditorContext;

	// File > Save Scene As..., and Save Scene for a scene that has no file yet: a name and a folder of the project's assets, then
	// scene.saveAs. The editor's own dialog and not the system's: scenes live in the asset directory, which the system's dialog
	// leaves (it opens where any program last was), and it holds the frame while it is open. Draw it every frame.
	class SaveSceneDialog
	{
	public:
		// `then` is told whether the scene was saved, once it is written; Cancel calls nothing. Needs an open project.
		void Request(EditorContext& context, std::function<void(bool saved)> then);
		void Draw(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner);
		bool IsOpen() const { return m_Open || m_OpenRequested; }

		static constexpr const char* c_PopupName = "Save Scene As##SaveSceneDialog";
		// Where a scene without a file goes unless the person says otherwise.
		static constexpr const char* c_DefaultFolder = "Scenes";
	private:
		// The folder the fields say: the chosen one, or the new one in it.
		std::string GetFolder() const;
		struct Problem
		{
			std::string Text; // Why the fields say no path, or empty
			bool Folder = false; // The new folder's name is what is wrong, else the scene's
		};
		// The path the fields say, relative to the asset directory, or empty.
		std::string GetPath(const EditorContext& context, Problem& problem);
		// Whether Enter confirmed the new folder's name.
		bool DrawFolder(float width);
		void DrawFolderList();
		void Close();
	private:
		bool m_Open = false;
		bool m_OpenRequested = false;
		WeakRef<Scene> m_Scene; // What is saved: another one opening meanwhile closes the dialog
		std::string m_Name;
		std::string m_Folder;   // Relative, empty for the asset directory itself
		std::vector<std::string> m_Folders;
		// A folder to make in m_Folder, named here while the field shows. The save makes it: Cancel leaves nothing behind.
		bool m_HasNewFolder = false;
		std::string m_NewFolder;
		bool m_NewFolderAsked = false;  // Something was typed or confirmed: only then is a missing name a mistake
		bool m_FocusNewFolder = false;  // As m_FocusName and m_SelectName, for its field
		bool m_SelectNewFolder = false;
		bool m_FocusName = false;  // The name takes the keyboard in the next frame
		bool m_SelectName = false; // Its text is selected once it has it
		bool m_ListOpen = false;   // The folders' list was open in the last frame
		// What the disk said of m_CheckedPath when the assets were at m_CheckedVersion (EditorAssetManager::GetChangeVersion).
		std::string m_CheckedPath;
		uint64_t m_CheckedVersion = 0;
		std::string m_CheckedFolder; // Its folder as it is spelled there (EditorAssetManager::FindFolderSpelling)
		bool m_FolderExists = false;
		bool m_FolderIsFile = false; // A file has the folder's name
		bool m_Taken = false;        // The folder has a scene of that name
		std::function<void(bool saved)> m_Then;
	};

}
