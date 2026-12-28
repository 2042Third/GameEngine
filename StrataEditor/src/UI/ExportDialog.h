#pragma once

#include "UI/EditorPanelRegistry.h"

#include <Strata/Core/UUID.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	class GameExport;

	// File > Export Game... and the main toolbar's Export button: exports the open project as a playable game. The dialog
	// has the fields of project.export (the directory, with Browse; the window's width, height and fullscreen; whether to
	// copy the runtime and the script symbols; whether to prune unused assets), which start as the command's defaults except
	// that a person's game starts in fullscreen and goes without the scripts' debug symbols, says what leaving out the unused assets saves, and runs the command through
	// the command runner, so the editor keeps running while the export works on an I/O thread.
	// It also offers the project's loading scene (a project setting: picking one runs project.setExportSettings at once).
	// Meanwhile it shows the export's progress as a strata-band bar with its stage and a Cancel button; afterwards what was
	// written, with Open Folder, or why it failed. Exports that a command or an agent started show the same way while the
	// dialog is open (the toolbar's "Exporting" button opens it). Closing the dialog leaves an export running; opening it
	// again shows it. Drawn by EditorLayer. Main thread only.
	class ExportDialog
	{
	public:
		static constexpr const char* c_Popup = "Export Game";

		ExportDialog();

		// Opens the dialog at the next Draw. The directory starts as the last one used, else "<project folder> Build" next
		// to the project.
		void Open(EditorPanelContext& context);
		// Every frame, inside the ImGui frame.
		void Draw(EditorPanelContext& context);
		bool IsOpen() const { return m_Open; }
		// Whether an export this dialog started still runs.
		bool IsExporting() const { return m_Exporting; }

		// Whether Browse may open the system's folder picker (FileDialogs, which needs a window).
		void SetFolderPickerAvailable(bool available) { m_FolderPickerAvailable = available; }
	private:
		void DrawFields(EditorPanelContext& context, float width);
		// The scene the game plays while its start scene loads (ProjectExportSettings::LoadingScene): a choice of none and the
		// project's other scenes, listed only while it is open.
		void DrawLoadingScene(EditorPanelContext& context, float width);
		// The game's identity the export carries, with a link to the Game page of Project Settings where it is set.
		void DrawIdentity(EditorPanelContext& context, float width);
		void DrawProgress(EditorPanelContext& context, float width);
		void DrawOutcome(float width);
		void StartExport(EditorPanelContext& context);
		// What leaving out the unused assets saves, counted when the dialog opens and what it was counted from changed, and once
		// nothing is being imported or saved.
		void UpdateSavings(EditorPanelContext& context);
		// Follows the export the dialog did not start (shown while the dialog is open) and takes its outcome: one running, or
		// one that started while the dialog was showing, also when it ended between two of the dialog's frames.
		void WatchExports(EditorPanelContext& context);
		// Why the directory cannot receive the export (CheckExportDirectory), or empty. Checked when the text, or the project,
		// changed since the last check and when the dialog opens, not every frame: the check asks the file system, which can
		// block for a long time on a drive that went away.
		const std::string& GetDirectoryProblem(EditorPanelContext& context);
		// Why an export cannot start now, as the person fixes it, or empty.
		std::string GetProblem(EditorPanelContext& context);
		// Whether the open scene has changes its file does not: Export saves them first.
		bool NeedsSave(const EditorPanelContext& context) const;
		// Whether the scripts are built first, as Play builds them (EditorContext::GetPlayBuildReason, which looks at the source
		// files: asked when the dialog opens and once a build ended, not every frame).
		bool NeedsBuild(const EditorPanelContext& context);
	private:
		bool m_OpenRequested = false;
		bool m_Open = false;
		bool m_CloseRequested = false; // The dialog closes at the end of its frame (it led to Project Settings)
		bool m_FolderPickerAvailable = false;

		// The fields (UTF-8), initialized from GameExportOptions.
		std::string m_Directory;
		std::string m_SuggestedDirectory; // What Open last suggested for it
		int m_Width;
		int m_Height;
		bool m_Fullscreen;
		bool m_IncludeRuntime;
		bool m_IncludeScriptSymbols;
		bool m_Prune;

		// What the directory check found for the text m_CheckedDirectory, in the project m_CheckedProject.
		std::optional<std::string> m_CheckedDirectory;
		std::filesystem::path m_CheckedProject;
		std::string m_DirectoryProblem;

		// What pruning saves (FindExportSavings), as the dialog says it; a problem is why a pruned export would fail.
		struct SavingsSource
		{
			uint64_t Assets = 0;   // EditorAssetManager::GetChangeVersion
			uint64_t Settings = 0; // ProjectSettings::GetVersion
			UUID StartScene = UUID::Null();
			UUID LoadingScene = UUID::Null();
			std::vector<std::string> AlwaysInclude;
			bool Unsaved = false; // The scene has changes the count does not see

			bool operator==(const SavingsSource&) const = default;
		};
		std::optional<SavingsSource> m_SavingsOf;
		std::string m_Savings;
		bool m_SavingsAreProblem = false;

		// What NeedsBuild was found for.
		struct BuildSource
		{
			uint64_t LastBuild = 0;
			bool ModuleLoaded = false;
			bool ScenesUseScripts = false;

			bool operator==(const BuildSource&) const = default;
		};
		std::optional<BuildSource> m_NeedsBuildOf;
		bool m_NeedsBuild = false;
		bool m_ListOpen = false; // The loading scene's list was open in the last frame

		// The export this dialog runs or ran.
		std::weak_ptr<GameExport> m_Before; // The one before it, until its own starts
		bool m_Exporting = false;
		bool m_Finished = false;
		bool m_Succeeded = false;
		std::string m_Outcome; // What was written, or why not
		std::filesystem::path m_ExportedDirectory;
		// A running export that a command or an agent started, shown until it ends (EditorContext keeps it alive).
		std::weak_ptr<GameExport> m_Watched;
		// The export the context held when the dialog last looked, and whether the dialog was showing then: an export other
		// than it started since.
		std::weak_ptr<GameExport> m_LastSeen;
		bool m_WasShowing = false;
	};

}
