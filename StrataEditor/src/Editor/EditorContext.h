#pragma once

#include "Editor/DocumentSaver.h"
#include "Editor/AnimationDebugger.h"
#include "Editor/AssetBounds.h"
#include "Editor/EditorNotifications.h"
#include "Editor/EditorGameWindow.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorViewport.h"
#include "Editor/MovementHint.h"
#include "Editor/PrefabSync.h"
#include "Editor/ProjectMigration.h"
#include "Editor/ProjectTemplates.h"
#include "Editor/RecentProjects.h"
#include "Editor/RotationHints.h"
#include "Editor/SceneEdit.h"
#include "Editor/ScriptBuild.h"
#include "Editor/ScriptSources.h"
#include "Editor/SimulatedInput.h"
#include "Editor/UndoStack.h"

#include <Strata/Animation/AnimationPreview.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/Crypto.h>
#include <Strata/Core/EngineServices.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/Timestep.h>
#include <Strata/Input/InputActionSet.h>
#include <Strata/Project/Project.h>
#include <Strata/Scene/AudioGroup.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneLoader.h>
#include <Strata/Scripting/ScriptEngine.h>
#include <Strata/Scripting/ScriptTypes.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Strata
{

	// Used by reference, pointer or owning pointer only: their headers stay out of every file that includes this one.
	class CommandJournal;
	class EditorPreferences;
	class BlenderBridge;
	class BlenderJobs;
	class BlenderPrograms;
	struct BlenderMachine;
	class ClipPlayback;
	class ExternalEditorLauncher;
	class GameExport;
	class GameGraphicsService;
	struct GameExportOptions;
	class InputSequence;
	class ModelClipEditQueue;
	class ProjectThumbnail;
	class SceneRecovery;
	class SettingsFileWriter;
	enum class SettingsFileState : uint8_t;
	struct RecoveryData;
	struct RecoverySaveToken;
	enum class DiscardOutcome : uint8_t;
	class ThumbnailCache;
	struct SceneWorkBudget;
	struct WorldCookCache;
	struct WorldSavedDocument;
	struct WorldSavePlan;
	class EditorWorld;
	class VFXPreview;
	class EditorNavMesh;
	class RoomHazeWatch;
	class BakedProbeFiles;

	enum class SceneState : uint8_t
	{
		Edit = 0,
		Play,
		Simulate
	};

	const char* SceneStateToString(SceneState state);

	// What the inspector panels show: the selected entities, or one asset (EditorContext::SetInspectedAsset).
	enum class InspectionTarget : uint8_t
	{
		Entities = 0,
		Asset
	};

	struct EditorContextSpecification
	{
		bool WatchAssetFiles = true;  // Hot reload of files changed outside the editor
		// Reload the script module when its file changes (e.g. rebuilt from an IDE). With it, modules run from a private copy;
		// without it they load in place, which on Windows keeps script.build from replacing a loaded module.
		bool HotReloadScripts = true;
		// The toolchain script.build uses: the engine's own, or in an installed Strata the installation's SDK with a toolchain
		// found on this machine (ScriptBuildSettings::Detect).
		ScriptBuildSettings ScriptBuild = ScriptBuildSettings::Detect();
		// Where builds that find their toolchain look (ScriptBuilder::SetToolchainEnvironment); empty: this machine. Tests
		// describe machines.
		std::function<Scope<ScriptToolchainEnvironment>()> ToolchainEnvironment;
		// Where the list of recently opened projects is kept (RecentProjects; the editor application passes the user's,
		// RecentProjects::GetDefaultFile). Empty: in memory only, as tests need. Read-only: read but never written.
		std::filesystem::path RecentProjectsFile;
		bool RecentProjectsReadOnly = false;
		// Where the user's preferences are kept (EditorPreferences, such as the external code editor; the editor application
		// passes EditorPreferences::GetDefaultFile). Empty: in memory only, and nothing is imported, as tests need.
		std::filesystem::path PreferencesFile;
		// 0.5.0's editor settings (ExternalEditor::GetDefaultSettingsFile), whose external editor is imported once while
		// PreferencesFile does not exist. Read only, never written.
		std::filesystem::path EditorSettingsFile;
		// Where project.samples and project.openSample find the samples (ProjectSamples); empty: next to the executable
		// (ProjectSamples::GetDefaultDirectory).
		std::filesystem::path SamplesDirectory;
		// Where games keep their players' data on this machine, a directory per game (SaveFiles::MakeGameDirectoryName):
		// project.rename says when the old name's players have saves there. The editor application passes the user's
		// (GetDefaultPlayerDataDirectory). Empty: not looked at, as tests need. Read only, never written.
		std::filesystem::path PlayerDataDirectory;
		// Where the presets the editor copies into projects are (the effect presets' documents and flipbooks in VFX/: vfx.create,
		// vfx.addPreset); empty: next to the executable (EditorContext::GetDefaultPresetsDirectory).
		std::filesystem::path PresetsDirectory;
		// Where Blenders are looked for and how they are asked (BlenderPrograms); null: on this machine. Tests describe another.
		Ref<const BlenderMachine> Blenders;
		// Strata's scripts for Blender; empty: next to the executable (EditorContext::GetDefaultBlenderScriptsDirectory).
		std::filesystem::path BlenderScriptsDirectory;
		// The Manual's pages; empty: next to the executable (EditorContext::GetDefaultManualDirectory).
		std::filesystem::path ManualDirectory;
		// Running scenes slow down instead of catching up when their fixed steps cannot keep up with real time
		// (Scene::SetTimeDilation). The editor turns it on for interactive and automation sessions; off by default, so that
		// tests and scripted runs step deterministically.
		bool TimeDilation = false;
		// Running scenes (Play and Simulate) draw what their fixed steps move between its last two poses (Scene::SetInterpolation,
		// as the project's Scene.Timing allows). The editor turns it on where it turns on time dilation; off by default, so
		// that tests and scripted runs draw what they simulate.
		bool Interpolation = false;
		// Opening a project imports what needs it in the background (ScanImports::InBackground): the project opens at once and
		// frames go on while textures compress, the assets arriving as their imports finish. The editor turns it on for
		// interactive and automation sessions; off by default, so that tests and scripted runs find every asset imported.
		bool ImportInBackground = false;
		// The settings sections the project's settings are validated with (project.open, project.settings, project.setSettings,
		// the export); null: the process's registry (SettingsRegistry::GetProcessRegistry). Tests pass a local one.
		const SettingsRegistry* Settings = nullptr;
	};

	// What became of the module of the last finished script build.
	struct ScriptBuildLoad
	{
		uint64_t BuildID = 0;
		bool Loaded = false; // The built module is the loaded one (loaded, reloaded, or already loaded and unchanged)
		bool Reloaded = false; // It replaced a loaded module (running scenes went through a hot reload)
		std::string Error;   // Why it could not be loaded
	};

	// A scene being opened for editing (EditorContext::BeginOpenScene), or the last one that was: identified by ID, so that
	// whoever started a load (scene.open) recognizes its own.
	struct EditorSceneLoadStatus
	{
		uint64_t ID = 0;                      // 0 before the first load
		AssetHandle Scene = UUID::Null();
		bool StartScene = false;              // The project's start scene, opened with the project (BeginOpenProject)
		bool Prefab = false;                  // A prefab opened in prefab edit mode (BeginEditPrefab): Scene is the prefab
		SceneLoadState State = SceneLoadState::Cancelled;
		float Progress = 0.0f;                // Of the scene and everything it uses (SceneLoadRequest::GetProgress)
		std::string Error;                    // Why it failed or was cancelled
		std::chrono::steady_clock::time_point Started;
		double Seconds = 0.0;                 // From the start until it finished

		bool IsFinished() const { return State == SceneLoadState::Ready || State == SceneLoadState::Failed || State == SceneLoadState::Cancelled; }
	};

	// The file of the script module the editor runs, as read back for shipping it (EditorContext::ReadRunningScriptModule).
	struct ScriptModuleFile
	{
		std::filesystem::path Path; // Empty when no module is loaded
		std::vector<uint8_t> Bytes;
	};

	// The editor's state independent of any UI: the open project and its assets, the edited scene, play mode, the
	// selection, the undo history and the viewport (editor camera, overlays, rendering). Every editor operation (UI,
	// automation, tests) goes through it. Without a project, an asset manager with only the built-in assets is active, so
	// built-in meshes and materials render. Main thread only.
	class EditorContext
	{
	public:
		explicit EditorContext(const EditorContextSpecification& specification = {});
		~EditorContext();

		EditorContext(const EditorContext&) = delete;
		EditorContext& operator=(const EditorContext&) = delete;

		//////////////////////////////////////////////////////////////////////////
		// Project
		//////////////////////////////////////////////////////////////////////////

		// Creates a project in `directory` from a template (ProjectTemplates) and opens it. Templates with content save their
		// scene as the start scene (ProjectTemplates::c_StartScenePath) and open it in the template's editor view. An
		// unknown template fails before anything is created.
		bool CreateProject(const std::filesystem::path& directory, const std::string& name, std::string_view templateId = ProjectTemplates::c_Empty,
			std::string* outError = nullptr);
		// Opens a project file, or the project in a directory, and starts opening its start scene in the background
		// (BeginOpenScene; GetSceneLoadStatus().StartScene): the project is open when this returns, with an empty edited scene
		// that the start scene replaces between frames once it and everything it uses are in. Closes the current project
		// first. Opened projects go to the front of the recent projects. A start scene that cannot be opened is logged as a
		// warning; the project stays open with the empty scene.
		bool BeginOpenProject(const std::filesystem::path& path, std::string* outError = nullptr);
		// BeginOpenProject, then waits for the start scene (WaitForSceneLoad): tools, tests, scripted and headless runs.
		bool OpenProject(const std::filesystem::path& path, std::string* outError = nullptr);
		// Saves the project's viewport state (editor camera and settings) to its intermediate directory, then closes it.
		void CloseProject();
		bool HasProject() const { return m_Project != nullptr; }
		const Ref<Project>& GetProject() const { return m_Project; }
		// Null without a project.
		EditorAssetManager* GetAssetManager() const { return m_AssetManager.get(); }
		// Changes whenever a project opens or closes. UI state kept per project compares it rather than the manager's address,
		// which the next project's manager may take over.
		uint64_t GetProjectGeneration() const { return m_ProjectGeneration; }
		// The project file is written in the background (SettingsFileWriter), never on the main thread: a change of the
		// project's settings (ProjectSettingsAction) queues a write of the project as it is then, and writes coalesce. A write
		// that fails keeps the change in memory and is reported (a notification, the project's fileState in project.info and
		// editor.status); the next change, or project.save, tries again. Nothing happens without a project.
		void SaveProjectFile();
		// Renames the open project (ProjectRename.h): what it is called now, at once, and its file with the next write, which
		// moves the file on disk first; the recent projects follow once it is there. False with the reason, changing nothing,
		// when another file has the new file's name.
		bool SetProjectIdentity(const ProjectIdentity& identity, std::string* outError = nullptr);
		// Whether the open project's file may be called this: nothing is there, or the project's own file (a name that differs
		// only in case where the file system tells no difference).
		bool IsProjectFileFree(const std::filesystem::path& projectFile) const;
		// Where the project file stands (Written without a project) and, while it is Unwritten, why its last write failed.
		SettingsFileState GetProjectFileState() const;
		std::string GetProjectFileError() const;
		// The project file's last write failed and none succeeded since: what changed is only in memory, and the commands that
		// release the project refuse to unless forced (CommandUtils::CheckUnsavedChanges).
		bool HasUnwrittenProjectSettings() const;
		// The project file's writer, for tests (SettingsFileWriter::SetTestHook); null without a project.
		SettingsFileWriter* GetProjectFileWriter() const { return m_ProjectFileWriter.get(); }
		// Applies the project's collision layers and fixed rate (Scene::ApplyProjectLayers, ApplyProjectTiming) to the edited
		// scene and the running one, as every change of the project's settings does (ProjectSettingsAction, its undo and redo
		// too): a new table reaches a running game at once, replacing what its scripts changed, a new rate from its next
		// update, and a change of another section changes nothing.
		void ApplyProjectLayers();
		// Whether the open project, saved by 0.5.0 or older (Project::GetFileVersion below 3), is being migrated: its scenes'
		// collision layers are read on a job, then become the project's (ProjectMigration), before its start scene opens.
		bool IsMigratingProject() const { return m_ProjectMigration != nullptr; }
		// What the open project's migration did ({collisionLayers: {scenes, conflicts, unreadable}}: the scenes whose layers
		// were taken, start scene first, and the disagreements and unreadable scenes the log warned of), or null when it needed
		// none or has not finished. The project file is written as version 3 in every case, so a project migrates once.
		const nlohmann::json& GetProjectMigrationResult() const { return m_ProjectMigrationResult; }
		// The settings sections the project's settings are validated with (EditorContextSpecification::Settings).
		const SettingsRegistry& GetSettingsRegistry() const;

		//////////////////////////////////////////////////////////////////////////
		// Scene
		//////////////////////////////////////////////////////////////////////////

		// Replaces the edited scene with a new one (stops play mode, clears selection and history): empty, or with a
		// template's content (ProjectTemplates; the editor camera then takes the template's view). A template that uses
		// assets of the project finds them, or makes them when the project lacks them (basic3d's ground material,
		// ProjectTemplates::c_GroundMaterialPath); without a project it uses built-in ones. False (nothing changed) for an
		// unknown template.
		bool NewScene(const std::string& name = "Untitled", std::string_view templateId = ProjectTemplates::c_Empty);
		// Starts opening a scene asset for editing (scene.open) without waiting for it: the file is read again (not a copy
		// loaded before) and prepared on the loading worker while everything it uses loads (SceneLoader); Update replaces the
		// edited scene between frames once all of it is in (GetSceneLoadStatus). Meanwhile the edited scene stays visible and
		// read-only: edits are refused (CommitEdit) and so is play mode. Starting another load cancels this one, and so do
		// NewScene and closing the project. The editor camera returns to where it was when the scene was last shown; a scene
		// shown for the first time is framed (SceneView::FrameScene), and framed again once meshes that were still
		// loading have loaded, unless the camera was moved meanwhile. False (nothing started) without a project or for a
		// handle that is not a scene asset of the project.
		bool BeginOpenScene(AssetHandle handle, std::string* outError = nullptr);
		// BeginOpenScene, then waits for the load (WaitForSceneLoad: tools and tests).
		bool OpenScene(AssetHandle handle, std::string* outError = nullptr);
		// Waits for the scene being opened (if any) and makes it the edited scene, finalizing what it uses on this thread;
		// for tools and tests, never in a frame. False when the load failed, was cancelled or took longer than `timeout` (it is
		// then cancelled); GetSceneLoadStatus says why.
		bool WaitForSceneLoad(std::chrono::milliseconds timeout = std::chrono::minutes(2));
		// A scene is being opened (BeginOpenScene), or a prefab in prefab edit mode (BeginEditPrefab), and has not replaced the
		// edited scene yet.
		bool IsSceneLoading() const { return m_SceneLoad != nullptr || m_PrefabLoad != nullptr || m_StartSceneAfterScan.IsValid(); }
		// The edited scene cannot change while a scene is being opened (edits of a running copy are allowed): false, with the
		// reason, then. Code that edits the scene outside SceneEditTransaction/CommitEdit (which rolls such edits back) checks it.
		bool CheckSceneEditable(std::string* outError = nullptr) const;
		// The scene load in progress (its progress as of the last Update), or the last one that finished.
		const EditorSceneLoadStatus& GetSceneLoadStatus() const { return m_SceneLoadStatus; }
		// Abandons the scene load in progress (its pins and unfinished loads go); the edited scene stays.
		void CancelSceneLoad();
		// Whether the open project's assets are being scanned in the background (EditorAssetManager::BeginScan, when projects
		// open with ImportInBackground): commands that need the whole registry wait for it (EditorCommandRegistry), and the
		// start scene opens once it ended (it counts as the scene being opened meanwhile).
		bool IsScanningAssets() const;
		std::optional<AssetScanProgress> GetAssetScanProgress() const;
		// The scan runs, the migration of a project saved by 0.5.0 or older runs (IsMigratingProject), or the start scene that
		// waited for them is still being opened: commands that need the whole registry (and every edit, which the start scene
		// or the migrated settings would replace) wait until the project is ready.
		bool IsWaitingForAssets() const;
		// Starts saving the edited scene to its asset in the background (DocumentSaver) and returns the save's ID, or 0 with
		// the reason (no project; a scene never saved needs BeginSaveSceneAs). The frame only takes a snapshot of the scene
		// (Scene::Copy with SerializedOnly) and the undo history's save point (after breaking a merge, so a drag that goes on
		// starts a new step); writing, scanning references and hashing run on a background job. When the save is published
		// (Update), that save point is marked saved (edits made meanwhile stay unsaved), the recovery journal starts again
		// from the written document with the edits made meanwhile, and the project's picture is made again; a failure posts a
		// notification. A save whose edited scene was replaced meanwhile writes its file and marks nothing.
		uint64_t BeginSaveScene(std::string* outError = nullptr);
		// The same as a new ".stscene" asset at a path relative to the asset directory, which is reserved at once: the scene
		// takes the file's name and the new asset's handle (so a following save writes it), and gets its previous handle and
		// name back when the save fails.
		uint64_t BeginSaveSceneAs(const std::string& relativePath, std::string* outError = nullptr);
		// BeginSaveScene, then waits for the save (tools, tests, a template's start scene): false with the reason when it
		// failed.
		bool SaveScene(std::string* outError = nullptr);
		bool SaveSceneAs(const std::string& relativePath, std::string* outError = nullptr);
		// Saves that have not ended (writing, waiting behind another or not published yet): the documents' (DocumentSaver), the
		// project file's (SaveProjectFile), the preferences file's and the clips' beside models (ModelClipEditQueue).
		bool HasSavesInFlight() const;
		// The save in flight that holds the edited scene as it is now (DocumentSaver::GetStatus tells how it ended; once it
		// is published the scene is unmodified, unless edited meanwhile), or 0 without one.
		uint64_t FindSaveOfCurrentState() const;
		std::vector<DocumentSaveStatus> GetSaveStatuses() const { return m_DocumentSaver.GetActiveStatuses(); }
		// The background saves of the project's documents: the edited scene's (above), and those of other editor parts.
		DocumentSaver& GetDocumentSaver() { return m_DocumentSaver; }
		const DocumentSaver& GetDocumentSaver() const { return m_DocumentSaver; }
		// The files of reflection probes that bakes made and replaced: what keeps them while a scene names them.
		BakedProbeFiles& GetBakedProbeFiles() { return *m_BakedProbes; }
		// The edits of the clips kept beside models, written in the background like the saves.
		ModelClipEditQueue& GetModelClipEdits() { return *m_ModelClipEdits; }
		AssetHandle GetSceneHandle() const { return m_SceneHandle; }
		bool IsSceneModified() const { return m_UndoStack.IsModified(); }

		const Ref<Scene>& GetEditScene() const { return m_EditScene; }

		//////////////////////////////////////////////////////////////////////////
		// Prefab edit mode
		//////////////////////////////////////////////////////////////////////////

		// Prefab edit mode (prefab.edit; Docs/Manual/Prefabs.md): a prefab of the project opened alone as the edited scene, its
		// entities with the prefab's own IDs where the prefab puts them, while the scene it was opened from is parked: loaded
		// but not updated, with its undo history, selection, recovery journal, views' cameras, 3D cursor and world set aside.
		// Edits, undo, saving (BeginSaveScene writes the prefab) and recovery work on the prefab as they work on a scene; play
		// mode is refused. Replacing the edited scene in any way (ResetScene) leaves the mode first, keeping the prefab's unsaved
		// changes as recovery data, then replaces the scene that was parked.
		//
		// Starts opening a prefab in prefab edit mode: its file is read into a scene on an I/O job, then prepared for the viewport
		// over frames, reported as a scene load (GetSceneLoadStatus with Prefab set; IsSceneLoading, CancelSceneLoad and
		// WaitForSceneLoad cover it), and Update makes it the edited scene once it is ready, parking the scene edited until then.
		// When a prefab is edited already, the new one replaces it (its unsaved changes kept as recovery data) and the parked
		// scene stays parked. Fails, changing nothing, without a project, while playing, for models (their content is their
		// import's) and for other assets.
		bool BeginEditPrefab(AssetHandle prefab, std::string* outError = nullptr);
		bool IsEditingPrefab() const { return m_ParkedScene != nullptr; }
		// The prefab edited in prefab edit mode; null otherwise.
		AssetHandle GetEditedPrefab() const { return IsEditingPrefab() ? m_SceneHandle : UUID::Null(); }
		// The scene parked behind the prefab and its asset (null when none is parked, or for a scene never saved), and whether it
		// has unsaved changes (it cannot change while it is parked).
		Ref<Scene> GetParkedScene() const;
		AssetHandle GetParkedSceneHandle() const;
		bool IsParkedSceneModified() const;
		// Whether the asset is a scene the editor holds open: the edited scene's (the prefab's in prefab edit mode) or the scene
		// parked behind the prefab. Deleting it is refused.
		bool IsOpenScene(AssetHandle handle) const;
		// The unsaved changes replacing the edited scene would discard: the edited scene's, and in prefab edit mode also the
		// parked scene's.
		bool HasUnsavedChanges() const { return IsSceneModified() || IsParkedSceneModified(); }
		// Leaves prefab edit mode (prefab.endEdit, the breadcrumb's Back): the prefab's scene goes (unsaved changes are kept as
		// recovery data and posted, as ResetScene keeps a scene's; *outDiscarded says whether there were any), and the parked
		// scene is edited again as it was left, history, selection and views included. Its instances of prefabs that changed
		// meanwhile then take the change except what they override (PrefabSync::Resume: one undo step per prefab).
		// False, with the reason, when no prefab is edited, or while a scene or prefab is being opened.
		bool EndEditPrefab(bool* outDiscarded = nullptr, std::string* outError = nullptr);
		// The animation preview of the edited scene: its animators show their skeleton's rest pose, or what animation.preview
		// asked of them, while it does not play, without changing the scene. Made with every edited scene (another edited
		// scene starts without requests); Update advances it.
		AnimationPreview& GetAnimationPreview();
		AnimationPreview* FindAnimationPreview() const { return m_AnimationPreview.get(); }
		// The clip played over and over on a character of the edited scene (clip.play).
		ClipPlayback& GetClipPlayback() { return *m_ClipPlayback; }
		const ClipPlayback& GetClipPlayback() const { return *m_ClipPlayback; }
		// The particle effect preview of the edited scene (VFXPreview): the selected effects play in the Scene views while it
		// is edited. Made with every edited scene; Update advances it while the scene is edited.
		VFXPreview* FindVFXPreview() const { return m_VFXPreview.get(); }
		// What assets draw around their origin (asset.info's bounds), cached per content stamp.
		AssetBounds& GetAssetBounds() { return m_AssetBounds; }
		// The animation graph debugger: the animator the graph editor debugs while the game runs, and the recordings of
		// animators' updates (animation.record), kept for review until the project closes. Update keeps it current.
		AnimationDebugger& GetAnimationDebugger() { return m_AnimationDebugger; }
		// Why the running game never shows a graph's steps to the side. Update keeps it current.
		MovementHint& GetMovementHint() { return m_MovementHint; }
		// The scene edits apply to: the running copy while playing, otherwise the edited scene.
		const Ref<Scene>& GetActiveScene() const { return m_RuntimeScene ? m_RuntimeScene : m_EditScene; }

		//////////////////////////////////////////////////////////////////////////
		// Play mode
		//////////////////////////////////////////////////////////////////////////

		// Runs a copy of the edited scene, with scripts, physics and audio. Changes made while playing are discarded by Stop,
		// which also restores the engine-wide volumes a game may have changed (AudioSystem::SetMasterVolume, SetGroupVolume).
		// The running game's requests are honored after each update (Update): a quit (Scene::RequestQuit) stops play mode and
		// logs the exit code; a scene load (Scene::RequestSceneLoad) replaces the running scene with that scene asset, or restarts
		// the running one for the null handle (a fresh copy of the edited scene when that is what runs). Stop returns to the edited
		// scene either way. Starting and stopping drop simulated input (Input::ClearSimulated, the input.* commands), so keys a
		// tool held never carry over into another session.
		bool Play(std::string* outError = nullptr);
		// Like Play, but only physics runs (no scripts or audio).
		bool Simulate(std::string* outError = nullptr);
		void Stop();
		SceneState GetSceneState() const { return m_SceneState; }
		bool IsPlaying() const { return m_SceneState != SceneState::Edit; }
		void SetPaused(bool paused);
		bool IsPaused() const;
		// The scene a running game asked for (Scene::RequestSceneLoad) while it loads (SwitchRuntimeScene), and its progress.
		bool IsRuntimeSceneLoading() const { return m_RuntimeSceneLoad != nullptr; }
		// The scene asset the game switched to (Scene::RequestSceneLoad); null while the copy of the edited scene runs.
		AssetHandle GetRuntimeSceneAsset() const { return m_RuntimeSceneAsset; }
		AssetHandle GetRuntimeSceneLoadTarget() const { return m_RuntimeSceneLoad ? m_RuntimeSceneLoad->Scene : UUID::Null(); }
		float GetRuntimeSceneLoadProgress() const { return m_RuntimeSceneLoad ? m_RuntimeSceneLoad->Request.GetProgress() : 1.0f; }
		// While paused, advances the simulation by `frames` fixed steps over the next updates, one per frame. Resuming
		// (SetPaused(false)) and stopping drop the steps that have not run; a scene switch the game asks for carries them over.
		void Step(uint32_t frames = 1);
		// Steps asked for with Step that have not run yet (0 unless paused).
		uint32_t GetPendingSteps() const;
		bool HasPendingSteps() const { return GetPendingSteps() > 0; }
		// Fixed steps the game ran since play mode started, across the scene switches it asked for (the running scene's
		// Scene::GetFixedStepCount, plus those of the scenes it replaced): what play.step counts in.
		uint64_t GetFixedStepCount() const;
		// What simulated input's taps count in (SimulatedInput): the fixed steps, plus each frame the running game updated
		// without a fixed step because its time scale is 0 (a pause menu), so that taps end then too. A paused game's input
		// frames stand still (Input::SetSuspended), so its taps still wait for the next step.
		uint64_t GetInputStepCount() const { return GetFixedStepCount() + m_FrozenInputFrames; }
		// Changes with every start of play or simulate mode: a command that waits across frames tells a new session from its own.
		uint64_t GetPlaySession() const { return m_PlaySession; }
		// GetFixedStepCount when the game was last resumed (SetPaused(false) of a paused game), which dropped the pending
		// steps: how many of them had run.
		uint64_t GetFixedStepCountAtResume() const { return m_FixedStepsAtResume; }
		// How often a paused game was resumed: a command that waits for steps tells from it that a resume dropped them, also
		// when the game was paused again in the same frame (several resumes in one frame see the same step count).
		uint64_t GetResumeCount() const { return m_ResumeCount; }
		// The input sequence (input.sequence) that steps the game, driven after the game's update every frame; play.step and
		// other sequences are refused while it runs. Returns its id, or 0 with the reason when it cannot start. The last one
		// stays readable (FindInputSequence) until the next starts.
		uint64_t StartInputSequence(Scope<InputSequence> sequence, std::string* outError = nullptr);
		const InputSequence* FindInputSequence(uint64_t id) const { return id == m_InputSequenceId ? m_InputSequence.get() : nullptr; }
		bool IsInputSequenceRunning() const;
		// GetFixedStepCount when play session `session` stopped (Stop, also for a quit or a crash); nullopt while it runs or
		// when a later session stopped since.
		std::optional<uint64_t> GetFixedStepCountAtStop(uint64_t session) const
		{
			return m_StoppedSession == session ? std::optional<uint64_t>(m_FixedStepsAtStop) : std::nullopt;
		}
		// Whether the viewport's game view feeds keyboard and mouse input to the running game (play mode through the
		// scene's camera with the viewport focused). Editor shortcuts that edit the scene stay off meanwhile, so keys meant
		// for the game never change it. Only play mode can have game input; stopping ends it.
		void SetGameInputActive(bool active);
		bool IsGameInputActive() const { return m_GameInputActive; }
		// The keys and mouse buttons the input.* commands hold in the running game. Input frames (Input::SetSuspended) stop
		// while the game is paused without a pending step, so simulated input given meanwhile reaches its next update.
		SimulatedInput& GetSimulatedInput() { return m_SimulatedInput; }
		const SimulatedInput& GetSimulatedInput() const { return m_SimulatedInput; }
		// Whether keyboard shortcuts that edit the scene or the project (undo, delete, duplicate, save) may act now.
		bool AcceptsEditShortcuts() const { return !m_GameInputActive; }
		// The game's shell while it plays here: its window requests are recorded, not applied (EditorGameWindow, the engine
		// service IGameWindow while the context lives), its save files go to <project>/.strata/Saves (IGameSaves; none without
		// a project). Starting and stopping play forget the window requests and give the cursor back (the game's cursor mode
		// returns to Normal).
		EditorGameWindow& GetGameWindow() { return m_GameWindow; }
		const EditorGameWindow& GetGameWindow() const { return m_GameWindow; }
		std::optional<std::filesystem::path> GetGameSaveDirectory() const;
		// The title the game shows (IGameTitle, scripts' Game::GetTitle): the project's, or its name without one; empty without
		// a project.
		std::string GetGameTitle() const;
		// The players' bindings that replace the project's, by qualified action name: while playing, those of the running game
		// (InputActions::GetPlayerBindings, saved or not); otherwise those of the players' bindings file in the save directory
		// (InputBindings.json, which a game's rebinding menu wrote with Input::SaveBindings while playing here), which the next
		// play session starts with, so edits of those actions' bindings do not reach it. Read again when play starts or stops,
		// the project or its actions change, or the bindings are reset; empty without a project.
		const InputPlayerBindings& GetPlayerBindings();
		// Deletes the players' bindings file (InputActions::DeleteSavedBindings) and, while playing, gives the running game the
		// project's bindings from its next input frame. False, changing nothing, without a project or when the file stays.
		bool ResetPlayerBindings(std::string* outError = nullptr);
		// The game's graphics options (the engine service IGameGraphics while the context lives): the project's Graphics
		// Quality, and while playing the players' choices over it, loaded from <project>/.strata/Saves/GraphicsOptions.json when
		// play starts and forgotten when it stops (the file stays).
		GameGraphicsService& GetGameGraphics() { return *m_GameGraphics; }
		// What the Game view and captures of the scene's camera draw with: the game's quality (outside play the project's).
		const RendererQualitySettings& GetGameQuality();
		// The players' graphics options that replace the project's, by field name: while playing, those of the running game
		// (saved or not); otherwise those of the players' file (GraphicsOptions.json, which a game's options menu wrote with
		// Graphics::Save while playing here), which the next play session starts with. Read again when play starts or stops, the
		// project changes, the running game's options change or the options are reset; empty without a project.
		const nlohmann::json& GetPlayerGraphicsOptions();
		// Why the players' file is ignored, or what of it is dropped, from the same read (empty when nothing is wrong).
		const std::string& GetPlayerGraphicsProblem();
		// Deletes the players' graphics options file and, while playing, drops the running game's choices (the project's
		// quality from its next frame). False, changing nothing, without a project or when the file stays.
		bool ResetPlayerGraphicsOptions(std::string* outError = nullptr);
		// editor.status' game.graphics: the preset and the value in effect, each field's source ("project", "player",
		// "commandLine", "recommended"), the players' options (GetPlayerGraphicsOptions), the players' file when it exists and its problem;
		// null without the renderer's section.
		nlohmann::json DescribeGameGraphics();

		//////////////////////////////////////////////////////////////////////////
		// Selection (entities of the active scene)
		//////////////////////////////////////////////////////////////////////////

		// In selection order (the last one is the primary selection).
		const std::vector<UUID>& GetSelection() const { return m_Selection; }
		// Changes whenever the selection does, so that results depending on it can be cached.
		uint64_t GetSelectionVersion() const { return m_SelectionVersion; }
		void SetSelection(std::vector<UUID> selection);
		void Select(UUID entity, bool additive = false);
		void Deselect(UUID entity);
		void ClearSelection();
		// Constant time, also for large selections.
		bool IsSelected(UUID entity) const;
		// The most recently selected entity that still exists.
		Entity GetPrimarySelection() const;
		// Drops selected entities that no longer exist in the active scene.
		void PruneSelection();
		// Whether an undo may change the scene now: not while a game must stop first or a scene is being opened.
		bool CheckUndo(std::string* outError) const;

		//////////////////////////////////////////////////////////////////////////
		// Inspection
		//////////////////////////////////////////////////////////////////////////

		// Shows an asset in the asset inspector instead of the selected entities, which stay selected (the viewport keeps
		// their outline and gizmo). Selecting an entity (Select, or SetSelection with entities) makes the entities the target
		// again, as does the null handle; an asset that is deleted, or the project closing, ends the inspection. Returns false
		// (changing nothing) for handles the active asset manager does not know.
		bool SetInspectedAsset(AssetHandle handle);
		// The null handle while the entities are inspected.
		AssetHandle GetInspectedAsset() const { return m_InspectedAsset; }
		InspectionTarget GetInspectionTarget() const { return m_InspectedAsset.IsValid() ? InspectionTarget::Asset : InspectionTarget::Entities; }
		// Changes whenever the target changes and whenever an asset is inspected (again), so panels can bring the inspector
		// that shows it to the front.
		uint64_t GetInspectionVersion() const { return m_InspectionVersion; }

		//////////////////////////////////////////////////////////////////////////
		// Undo
		//////////////////////////////////////////////////////////////////////////

		UndoStack& GetUndoStack() { return m_UndoStack; }
		// The Euler angles last typed or dragged for rotations, which the Inspector and entity.get read back as entered.
		RotationHints& GetRotationHints() { return m_RotationHints; }
		const RotationHints& GetRotationHints() const { return m_RotationHints; }
		// The prefab instances of the edited scene and their prefabs (updates after prefab changes, modified marks).
		PrefabSync& GetPrefabSync() { return m_PrefabSync; }
		// What the world cook read this session (world.cook, exports), for the open project. Cooks share it: one that runs
		// while its project closes fills the old project's cache, which the next project never sees.
		const Ref<WorldCookCache>& GetWorldCookCache();
		// The world the edited scene is the persistent scene of, streamed around the editor camera; null when it is none.
		EditorWorld* GetWorld() const { return m_World.get(); }
		// The navigation mesh of the scene shown, the Navigation overlay and the last bakes (navigation.* commands).
		EditorNavMesh& GetNavMesh() { return *m_NavMesh; }
		// The edited scene's closed rooms that outdoor haze or fog still fills, for the Problems panel and the Inspector (as they
		// were when it began, while playing).
		const RoomHazeWatch& GetRoomHaze() const { return *m_RoomHaze; }
		// Whether the save whose first request has this ID (BeginSaveScene) is the world's latest save, still writing (its World
		// document follows its cells).
		bool IsWorldSaveWriting(uint64_t save) const { return save != 0 && m_WorldSave.Request == save && !m_WorldSave.Ended; }
		// The documents that save wrote (scene.save's documents) once it ended; nullopt for another save.
		std::optional<std::vector<WorldSavedDocument>> GetWorldSaveDocuments(uint64_t save) const;
		// Why that save failed once it ended, when its cells were written but the World document was not (the scene stays
		// modified then); empty for a save that succeeded or another save.
		std::string GetWorldSaveError(uint64_t save) const;
		// Thumbnails of the open project's assets (Content Browser, Asset tab); null without a project or a GPU.
		ThumbnailCache* GetThumbnails() const { return m_Thumbnails.get(); }
		// The project's picture for the launcher, made after each scene save.
		const ProjectThumbnail& GetProjectThumbnail() const { return *m_ProjectThumbnail; }
		// Records an edit of the active scene. Edits of the running copy during play are not recorded: they are
		// discarded with it. Returns true when an undo step was recorded. While a scene is being opened (IsSceneLoading) the
		// edited scene is read-only: the edit is rolled back and nothing is recorded.
		// `overrides` says whether the touched instances' override lists are worked out again (UpdatePrefabOverrides) or the
		// edit left them current (PrefabOverrides::Propagate does).
		enum class OverrideUpkeep { Update, Current };
		bool CommitEdit(SceneEditTransaction& transaction, OverrideUpkeep overrides = OverrideUpkeep::Update);
		// Before an edit is recorded: the override lists (PrefabInstanceComponent::Overrides) of the prefab instances it
		// touched, worked out again against their prefabs as the sync knows them (PrefabSync::GetBaselinePart). Each touched
		// root is tracked, its list changed or not, so the steps of a continuous edit keep their entities and merge. An edit
		// that makes, destroys, moves or relinks entities of an instance works its whole list out; other edits only the
		// entries of the entities they changed (PrefabOverrides::UpdateOverrides). CommitEdit calls it; steps recorded
		// otherwise call it for their transaction.
		void UpdatePrefabOverrides(SceneEditTransaction& transaction);
		// How the override lists were kept since the editor started (tests): lists worked out whole, and entities whose entries
		// alone were worked out again.
		struct OverrideUpkeepStats
		{
			uint64_t WholeLists = 0;
			uint64_t Entities = 0;
		};
		const OverrideUpkeepStats& GetOverrideUpkeepStats() const { return m_OverrideUpkeep; }
		// Undo and redo of the history (UndoStack::Undo, Redo): false with nothing to do, while a scene is being opened, while
		// playing for a step that changes the edited scene (only steps that apply while playing, EditorAction::AppliesWhilePlaying,
		// such as a material's values, are taken back and redone in play), or when the step fails (the reason in outError).
		bool Undo(std::string* outError = nullptr);
		// Undo that forgets the step (UndoStack::DropLatest), a drag that was cancelled: false in the same cases.
		bool DropLatestStep(std::string* outError = nullptr);
		bool Redo(std::string* outError = nullptr);
		// Whether the play rule lets Undo and Redo apply a step now (the shortcuts, the Edit menu): there is one, and while playing
		// it applies while playing. A scene being opened (CheckSceneEditable) still makes Undo and Redo refuse.
		bool CanUndo() const;
		bool CanRedo() const;
		// Whether undoing until `position` steps are applied would run now (the Activity panel's Undo to here): the steps after
		// it can each be undone now.
		bool CanUndoTo(size_t position) const;
		// Why Undo (or Redo) waits for play to stop, naming the step, for the person and for agents; empty when it does not
		// wait (not playing, nothing to do, or the step applies while playing).
		std::string DescribeWaitForPlay(bool redo) const;

		//////////////////////////////////////////////////////////////////////////
		// Activity
		//////////////////////////////////////////////////////////////////////////

		// The activity journal: every command run in this editor (EditorCommandRegistry::Execute records them), by the
		// person, agents, scripts or the editor itself (editor.activity, the Activity panel).
		CommandJournal& GetJournal() { return *m_Journal; }
		const CommandJournal& GetJournal() const { return *m_Journal; }
		// Shared with pending commands, which complete their entries even when they are cancelled after the context went.
		const Ref<CommandJournal>& GetJournalRef() const { return m_Journal; }

		//////////////////////////////////////////////////////////////////////////
		// Recovery
		//////////////////////////////////////////////////////////////////////////

		// Autosave and crash recovery (SceneRecovery): the journal of the edited scene's unsaved changes, written in the
		// background into the project's ".strata/Recovery", and the recovery files found there when the project opened (a
		// crash, or changes discarded on purpose). Every replacement of the edited scene with unsaved changes writes them
		// there first, so nothing is lost even then.
		SceneRecovery& GetRecovery() { return *m_Recovery; }
		const SceneRecovery& GetRecovery() const { return *m_Recovery; }
		// What the person should hear about (the UI's toasts): failed or warning UI commands, script builds and crashes,
		// finished exports, recovery data on offer.
		EditorNotifications& GetNotifications() { return m_Notifications; }
		const EditorNotifications& GetNotifications() const { return m_Notifications; }
		// Tells the person that a save failed (a notification naming the asset, the console shown): the edited scene's, a
		// world's, and the background saves of asset edits (AssetEdit::SaveDocument).
		void NotifySaveFailed(const std::string& label, const std::string& error, AssetHandle asset);
		// Posts that the command running now moved `path` (an asset, or a folder with `assets` assets) to the project's trash,
		// when an agent or a command script runs it: the person did not see it go. It names who did it and that undo
		// restores it, as a warning when references to it were left missing (`force`). The person's own deletes post nothing.
		void NotifyAssetsTrashed(const std::string& path, bool folder, size_t assets, bool referencesLeft);
		// The file of a scene asset of the project (absolute) and its path relative to the asset directory; empty for the
		// null handle or without a project.
		std::pair<std::filesystem::path, std::string> GetSceneFile(AssetHandle scene) const;
		// Starts applying recovery data (SceneRecovery::Read, scene.recover): unless the edited scene is the data's scene without
		// unsaved changes, opens that scene in the background (BeginOpenScene; *outSceneLoad is the load's ID, to wait for in
		// GetSceneLoadStatus), or makes a new scene of its name for a scene never saved (*outSceneLoad 0: ApplyRecovery may
		// follow at once). Fails while playing, while a scene is being opened (a pending open would replace what is recovered)
		// and while the edited scene has unsaved changes that this would discard, unless `force`.
		bool BeginRecovery(const RecoveryData& data, bool force, uint64_t* outSceneLoad, std::string* outError = nullptr);
		// Turns the edited scene, which BeginRecovery made the data's scene as saved (or a new one), into what the recovered
		// edits left, as one undo step back to the state before it. The scene stays modified (unsaved). Fails when the edited
		// scene is not that scene any more (another replaced it, or is being opened). outApplied: the entities it touched.
		bool ApplyRecovery(const RecoveryData& data, size_t* outApplied = nullptr, std::string* outError = nullptr);

		//////////////////////////////////////////////////////////////////////////
		// Scripts
		//////////////////////////////////////////////////////////////////////////

		// The project's script engine (null without a project). Scenes the editor plays run their scripts through it. When
		// a project opens, its built module (Project::GetScriptModulePath) is loaded if it exists.
		const Ref<ScriptEngine>& GetScriptEngine() const { return m_ScriptEngine; }
		// Loads a script module file instead of the loaded one; running scenes keep their script state (hot reload).
		bool LoadScriptModule(const std::filesystem::path& path, std::string* outError = nullptr);
		// Loads the loaded module's file again, or the project's built module when none is loaded.
		bool ReloadScripts(std::string* outError = nullptr);
		// Starts building the project's scripts in the background (one build at a time). When the build succeeds, its
		// module is loaded, or reloaded if it changed; the outcome is GetLastScriptBuildLoad.
		bool BuildScripts(std::string* outError = nullptr);
		// Whether the open project has a script build, a CMakeLists.txt in its script directory, that BuildScripts can run
		// (false without a project). Looks at the file system.
		bool HasScriptBuild() const;
		// The toolchain script builds use: EditorContextSpecification::ScriptBuild or, where those are only preferences
		// (ScriptBuildSettings::FindToolchain), the toolchain a build found for them on this machine once one did.
		const ScriptBuildSettings& GetScriptBuildSettings() const;
		// EditorContextSpecification::ScriptBuild, what builds start from.
		const ScriptBuildSettings& GetScriptBuildPreferences() const { return m_Specification.ScriptBuild; }
		const ScriptBuilder& GetScriptBuilder() const { return m_ScriptBuilder; }
		// Ends a running script build (it finishes as failed, "cancelled"); a play waiting for it then fails.
		void CancelScriptBuild();
		const ScriptBuildLoad& GetLastScriptBuildLoad() const { return m_LastScriptBuildLoad; }
		// Whether a scene or prefab of the project attaches a script: the edited scene, or one of the project's saved scenes
		// and prefabs (their files are scanned on an I/O thread when the project opens; until the scan finished, only the
		// edited scene counts). Projects whose scenes use no script are not asked to build theirs.
		bool DoScenesUseScripts() const;
		// Why play mode has to build the scripts first, or nothing when it does not: the project's module is not loaded
		// although scenes use scripts (never built, or built by another engine), or its sources (code and CMake files in the
		// script directory, StampScriptSources) changed since it was built. While the module is the one the editor's last
		// successful build left, that compares the sources with what that build compiled, file by file (a build that changed
		// nothing in the module, a file the module does not compile, a deleted or renamed file); for a module built
		// elsewhere (an IDE, an earlier session) it asks whether a source is newer than the module file. Never for a module
		// loaded from elsewhere (script.load) or a project without a script build. Reads the script directory.
		std::optional<std::string> GetPlayBuildReason() const;
		// Starts the build play mode waits for (BuildScripts); GetPlayBuildID names it until ClearPlayBuild.
		bool StartPlayBuild(std::string* outError = nullptr);
		uint64_t GetPlayBuildID() const { return m_PlayBuildID; }
		void ClearPlayBuild() { m_PlayBuildID = 0; }
		// The person's preferences (preferences.get, preferences.set): the settings registry's user sections, validated with
		// GetSettingsRegistry and written in the background like the project file. A write that fails keeps the change in memory
		// and is reported (a notification); editor.quit refuses meanwhile unless forced.
		EditorPreferences& GetPreferences() { return *m_Preferences; }
		const EditorPreferences& GetPreferences() const { return *m_Preferences; }
		// The preferences file's last write failed and none succeeded since (EditorPreferences::HasUnwrittenPreferences).
		bool HasUnwrittenPreferences() const;
		// The person's code editor (script.open, script.setExternalEditor), kept in the preferences.
		ExternalEditorLauncher& GetExternalEditor() { return *m_ExternalEditor; }
		const ExternalEditorLauncher& GetExternalEditor() const { return *m_ExternalEditor; }
		// The person's Blender (blender.status, blender.setProgram), kept in the preferences, and the runs of Strata's scripts
		// in it. Closing the project cancels them.
		BlenderPrograms& GetBlenderPrograms() { return *m_BlenderPrograms; }
		const BlenderPrograms& GetBlenderPrograms() const { return *m_BlenderPrograms; }
		BlenderJobs& GetBlenderJobs() { return *m_BlenderJobs; }
		const BlenderJobs& GetBlenderJobs() const { return *m_BlenderJobs; }
		// The clips of the project's models on their way to that Blender and back.
		BlenderBridge& GetBlenderBridge() { return *m_BlenderBridge; }
		const BlenderBridge& GetBlenderBridge() const { return *m_BlenderBridge; }
		// Opens a source file at a line and column (0: unknown) in the external editor: a path relative to the project
		// directory, or absolute inside the project or the engine (whose SDK headers diagnostics name). Only code, CMake and
		// text files; an empty path opens the project's script directory. Fails (with the reason) for anything else or a
		// file that does not exist. On success outHow says what opened it.
		bool OpenScriptSource(const std::filesystem::path& file, uint32_t line, uint32_t column, std::string* outHow = nullptr, std::string* outError = nullptr);
		// Asks the UI to show the Problems panel (a play's build failed): the version changes with every request.
		void RequestProblemsPanel() { m_ProblemsPanelRequests++; }
		uint64_t GetProblemsPanelRequests() const { return m_ProblemsPanelRequests; }
		// The script crash that stopped play mode last; cleared when a module loads.
		const std::optional<ScriptFault>& GetLastScriptFault() const { return m_LastScriptFault; }
		// Reads the loaded module's file and checks that it is still the file that was loaded, so that exports ship the
		// scripts the editor runs. Fails while a script build runs (it may be writing the file) and when the file changed
		// since it was loaded (e.g. a build whose module could not be loaded). Without a loaded module it succeeds with an
		// empty path.
		bool ReadRunningScriptModule(ScriptModuleFile& outFile, std::string* outError = nullptr) const;

		//////////////////////////////////////////////////////////////////////////
		// Export
		//////////////////////////////////////////////////////////////////////////

		// Starts exporting the open project as a playable game in the background (GameExport::Start, which says what is
		// checked at once); Update advances it. One export at a time: fails while one runs. Closing the project or the editor
		// cancels it.
		bool StartGameExport(const GameExportOptions& options, std::string* outError = nullptr);
		// The running export, or the last one that finished (null before the first).
		const Ref<GameExport>& GetGameExport() const { return m_GameExport; }

		//////////////////////////////////////////////////////////////////////////
		// Viewport
		//////////////////////////////////////////////////////////////////////////

		// The editor camera, viewport settings and viewport rendering. Its state is saved per project in
		// "<project>/.strata/EditorViewport.json" when the project closes and restored when it opens.
		EditorViewport& GetViewport() { return m_Viewport; }
		const EditorViewport& GetViewport() const { return m_Viewport; }
		// The Scene view's 3D cursor (viewport.setCursor) of the edited scene: each scene keeps its own, saved with the viewport
		// state (EditorViewport::GetCursor).
		SceneCursor& GetSceneCursor() { return m_Viewport.GetCursor(); }
		const SceneCursor& GetSceneCursor() const { return m_Viewport.GetCursor(); }
		// The editor's actions and their chords in the active preset (Strata's own keys by default); the UI reads them through
		// UI/KeymapInput.
		EditorKeymap& GetKeymap() { return m_Keymap; }
		const EditorKeymap& GetKeymap() const { return m_Keymap; }

		// Once per frame: script hot reload and builds, asset hot reload and loading, a running export, then the scene update
		// (simulation while playing) and the running game's requests, then finished viewport picks. A script crash while
		// playing stops play mode.
		void Update(Timestep timestep);

		//////////////////////////////////////////////////////////////////////////
		// Editor services
		//////////////////////////////////////////////////////////////////////////

		// The projects opened most recently (editor.recentProjects, the launcher).
		RecentProjects& GetRecentProjects() { return m_RecentProjects; }
		// The directory of the samples the editor offers (EditorContextSpecification::SamplesDirectory).
		std::filesystem::path GetSamplesDirectory() const;
		// EditorContextSpecification::PlayerDataDirectory (empty: none), and the user's: the directory of the per-user data of
		// every application (Platform::FindUserDataDirectory's parent), nullopt when there is none.
		const std::filesystem::path& GetPlayerDataDirectory() const { return m_Specification.PlayerDataDirectory; }
		static std::optional<std::filesystem::path> GetDefaultPlayerDataDirectory();
		// The directory of the presets the editor copies into projects (EditorContextSpecification::PresetsDirectory).
		std::filesystem::path GetPresetsDirectory() const;
		// "Presets" next to the executable, where builds copy the repository's Presets/ and installations hold it.
		static std::filesystem::path GetDefaultPresetsDirectory();
		// The directory of Strata's scripts for Blender (EditorContextSpecification::BlenderScriptsDirectory).
		std::filesystem::path GetBlenderScriptsDirectory() const;
		// "Blender" next to the executable, where builds copy the repository's Blender/ and installations hold it.
		static std::filesystem::path GetDefaultBlenderScriptsDirectory();
		// The directory of the Manual's pages, index.html first (EditorContextSpecification::ManualDirectory).
		std::filesystem::path GetManualDirectory() const;
		// "Manual" next to the executable, where builds make the pages (CMake/StrataManual.cmake) and installations hold them.
		static std::filesystem::path GetDefaultManualDirectory();

		// Asks the editor to close after the current frame (editor.quit); the application layer polls the request.
		void RequestQuit() { m_QuitRequested = true; }
		bool IsQuitRequested() const { return m_QuitRequested; }

		// The CPU time of the editor's frames (EditorHost::GetLastFrameWorkTime: the application's, or a UI test's fake
		// host), recorded once per frame for the frame before by the EditorLayer; editor.wait reports statistics of the
		// frames it waited for. Contexts no EditorLayer drives (e.g. command tests) record nothing.
		void RecordFrameTime(double milliseconds)
		{
			m_LastFrameTime = milliseconds;
			m_RecordedFrameCount++;
		}
		uint64_t GetRecordedFrameCount() const { return m_RecordedFrameCount; }
		// The latest recorded frame's time in milliseconds (0 before the first).
		double GetLastFrameTime() const { return m_LastFrameTime; }

		// Extra sections of editor.status, reported by the parts of the editor that own the information (e.g.
		// "automation" by EditorAutomation). Providers run on the main thread whenever editor.status reports their section:
		// the full form when a client asks for the section (editor.status {sections}), the compact form in the default
		// answer (sections without one are left out of it, so keep it to the few values an agent checks every time). A
		// null provider removes the section; a section named like one of the built-in ones is not reported.
		using StatusProvider = std::function<nlohmann::json()>;
		struct StatusSection
		{
			StatusProvider Full;
			StatusProvider Compact; // Null: only reported when asked for
		};
		void SetStatusProvider(const std::string& section, StatusProvider provider, StatusProvider compactProvider = nullptr);
		// Imports of the open project that failed while nobody waited for them (editor.status: errors.importFailures).
		uint64_t GetImportFailureCount() const { return m_ImportFailureCount; }
		// The log's latest sequence number a client has read (log.read): editor.status counts errors logged after it as
		// unread.
		uint64_t GetLogReadSequence() const { return m_LogReadSequence; }
		void MarkLogRead(uint64_t sequence) { m_LogReadSequence = std::max(m_LogReadSequence, sequence); }
		// Whether a log entry (its sequence number) is an error a pill or toast of its own reports already, such as the one a
		// failed script build logs: the Console's unread errors leave those out.
		bool IsAnnouncedLogEntry(uint64_t sequence) const;
		const std::map<std::string, StatusSection>& GetStatusProviders() const { return m_StatusProviders; }
	private:
		bool OpenProjectInternal(const std::filesystem::path& path, bool created, std::string* outError);
		bool StartRuntime(SceneRuntimeMode mode, std::string* outError);
		void HandleRuntimeRequests();
		// Suspends input frames while the running game is paused without a step to run (see GetSimulatedInput).
		void UpdateInputSuspension();
		// Drops the simulated device's state and the commands' holds (play mode starts or stops).
		void ResetSimulatedInput();
		// Forgets the game's window requests and frees the cursor it may have locked (play mode starts or stops).
		void ResetGameShell();
		// Starts replacing the running scene with a scene asset (loaded while the running scene goes on, swapped in by
		// UpdateRuntimeSceneLoad), or restarts the running scene at once for the null handle when a copy of the edited scene
		// runs.
		bool SwitchRuntimeScene(AssetHandle scene, std::string* outError);
		// Advances the play-mode scene switch and swaps the loaded scene in once it is ready (Update).
		void UpdateRuntimeSceneLoad(SceneWorkBudget& budget);
		// Replaces the running scene with `next`, which continues the way play mode was going (paused, with its steps); what
		// the previous scene used goes a few frames later, unless `next` requested it by then or its load brought it in
		// (`loaded`).
		void ReplaceRuntimeScene(Ref<Scene> next, AssetHandle asset, std::span<const AssetHandle> loaded);
		// Advances the scene being opened and makes it the edited scene once it is ready (Update).
		void UpdateSceneLoad(SceneWorkBudget* budget = nullptr);
		// SceneLoadOptions::Prepare of the editor's scene loads (opened and switched to in play mode): the loaded scene's
		// render proxies (RenderScene::PrepareLoadedScene) and the pipelines of the active view, and while playing the Game
		// view's, while the editor renders; nothing without a GPU. `prefab`: prefab edit mode will show the scene.
		std::function<bool(Scene&, SceneWorkBudget&)> GetScenePreparation(bool prefab = false);
		// Makes a scene that was opened the edited one: the editor camera, the trim of what the previous scene used (sparing
		// what the load brought in, `loaded`).
		void FinishOpenScene(Ref<Scene> scene, AssetHandle handle, std::span<const AssetHandle> loaded);
		// Where the unsaved changes a scene replacement discards end up, for the notification that tells the person.
		enum class DiscardNotice : uint8_t
		{
			Recoverable = 0, // The project stays open: the changes are offered at once (Recover...)
			ProjectCloses,   // The project closes: they are offered when it opens again
			None             // The editor itself goes away: nobody to tell
		};
		// Replaces the edited scene. Unsaved changes of the scene that goes are written as recovery data first, and the
		// person hears that they were discarded and by whom (NotifyDiscardedChanges).
		void ResetScene(Ref<Scene> scene, AssetHandle handle, DiscardNotice notice = DiscardNotice::Recoverable);
		// The views' cameras for a scene that just became the edited one: where they were when it was last shown, or framed on
		// what it renders (and framed again once its loading meshes are in, UpdatePendingFrame).
		void RestoreOrFrameViews(AssetHandle handle);
		// Prefab edit mode (PrefabEditMode.cpp). The prefab load's I/O job reads the prefab's file into a scene.
		void StartPrefabRead();
		// Advances the prefab being opened and enters prefab edit mode once it is ready (UpdateSceneLoad).
		void UpdatePrefabLoad(SceneWorkBudget* budget);
		// Makes a prefab's scene the edited one: parks the edited scene, or drops a prefab edited already.
		void EnterPrefabEdit(Ref<Scene> scene, AssetHandle prefab);
		// Saving is refused while a prefab is being opened in prefab edit mode: the scene it parks would not hear of the save's end.
		bool CheckNoPrefabLoad(std::string* outError) const;
		// Whether the prefab edited in prefab edit mode can be written: it has entities, and no instance of a prefab or model,
		// which a prefab cannot store (prefabs do not nest yet); false with what to do otherwise.
		bool CheckPrefabWritable(std::string* outError) const;
		// Sets the edited scene aside (prefab edit mode starts, for `prefab`).
		void ParkEditedScene(AssetHandle prefab);
		// The edited prefab's scene goes: its unsaved changes are kept as recovery data and posted (`notice`), its view kept for
		// when it opens again. The edited scene is empty until another takes its place.
		void DropPrefabScene(DiscardNotice notice);
		// Leaves prefab edit mode: DropPrefabScene, then the parked scene is the edited one again, as it was left. Returns what the
		// prefab sync knew of it (PrefabSync::Resume), which callers that replace it drop.
		Scope<PrefabSync::ParkedState> RestoreParkedScene(DiscardNotice notice);
		// Posts that the unsaved changes of `sceneName` were discarded, naming who did it (the command running now: the
		// person, an agent, a command script) and where they are kept.
		void NotifyDiscardedChanges(const std::string& sceneName, DiscardOutcome outcome, const std::string& reason, DiscardNotice notice);
		// Gives a template's new scene its start scene file and the template's editor view (CreateProject).
		bool SaveTemplateStartScene(std::string_view templateId, std::string* outError);
		// The assets a template's scene uses in this project (NewScene).
		TemplateAssets GetTemplateAssets(std::string_view templateId);
		// Frames the scene again once the meshes that were loading when it was first framed have loaded (OpenScene).
		void UpdatePendingFrame();
		// Looks for rooms outdoor haze still fills; the first ones of a scene get a toast that leads to the Problems panel.
		void UpdateRoomHaze(Timestep timestep);
		// The edited scene's animation preview, with rest poses (m_EditScene must be the scene it serves).
		void CreateAnimationPreview();
		// Scenes moved (asset.move, renames): the recovery journal follows the edited scene to its new place, and recovery
		// entries of a scene that moved are read again. Looks only when the asset manager's metadata changed.
		void FollowSceneMoves();
		void OpenScriptEngine(bool created);
		// The open project's thumbnail cache (with a GPU), kept in its intermediate directory.
		void OpenThumbnails();
		// After the edited scene was saved: the project's picture for the launcher is made again.
		void OnSceneSaved();
		// Opens the project's start scene as the load with this ID (the one the project's opening announced).
		void OpenStartScene(AssetHandle startScene, uint64_t id);
		// Once the asset scan ended: what waited for the whole registry (the start scene, the script usage scan). The start
		// scene also waits for the project's migration.
		void FinishAssetScan();
		// Starts the migration of a project saved by 0.5.0 or older: the scan of its scenes' layers on an I/O job.
		void BeginProjectMigration();
		// Finishes the migration once its scan is done (with `wait`, waiting for it), on the main thread: the project's
		// collision layers, the project file written as version 3, the log.
		void UpdateProjectMigration(bool wait);
		// Takes the project's fixed rate and layers for a scene the editor adopts (edited or running) and warns, once per scene
		// asset and session, when its document stores other layers: the project's apply, and saving the scene drops the scene's.
		void AdoptProjectLayers(Scene& scene, AssetHandle handle);
		// What a save of the edited scene restores when it fails (BeginSaveSceneAs).
		struct SceneSaveRestore
		{
			AssetHandle Handle = UUID::Null();
			std::string Name;
			AssetHandle SourceAsset = UUID::Null();
		};
		// Takes the snapshot and submits the save of the edited scene as `handle` (a new asset: at `newPath`).
		uint64_t SubmitSceneSave(AssetHandle handle, const std::string& newPath, std::optional<SceneSaveRestore> restore, std::string* outError);
		// A save of the edited scene ended (DocumentSaver's completion).
		void OnSceneSaveEnded(const DocumentSaveStatus& status, AssetHandle handle, const RecoverySaveToken& token,
			const std::optional<SceneSaveRestore>& restore);
		// Takes the snapshot and submits the save of the edited world's changed documents (EditorWorld::BeginSave).
		uint64_t SubmitWorldSave(std::string* outError);
		// The world save's first request ended: the cells' outcome, then the World document's request. The scene is marked
		// saved, and the recovery journal follows it, only once every document is written: the World document too, when the
		// save changed it (it lists the new cells, whose entities a world that does not list them leaves out).
		void OnWorldSaveEnded(const DocumentSaveStatus& status, AssetHandle handle, const RecoverySaveToken& token, const WorldSavePlan& plan);
		// The world save's World document was written (or failed): the save ended. `token` is the recovery journal's while the
		// first request wrote everything (null when it failed: its token was released then), `baseHash` the persistent
		// scene's document hash for the journal.
		void OnWorldIndexSaved(const DocumentSaveStatus& status, uint64_t save, AssetHandle handle, const RecoverySaveToken* token, std::string baseHash);
		// Marks the edited world saved as of `savePoint` and lets the recovery journal follow the persistent scene's document.
		void MarkWorldSaved(const UndoStack::SavePoint& savePoint, AssetHandle handle, const RecoverySaveToken& token, std::string baseHash);
		// Blocks until the save ended (SaveScene, SaveSceneAs): false with the reason when it failed.
		bool WaitForSave(uint64_t id, std::string* outError);
		void CloseScriptEngine();
		// Fingerprints the loaded module's file after a load. `expected` is its digest from before the load (if known):
		// a file that changed while it was being loaded leaves the running version unknown.
		void RecordScriptModuleFile(const std::optional<Sha256Digest>& expected);
		void OnScriptBuildFinished();
		// Takes the location of the last script crash once its symbolization finished, and reports it.
		void UpdateScriptFaultLocation();
		// Scans the project's saved scenes and prefabs for scripts on an I/O thread (see DoScenesUseScripts).
		void StartScriptUsageScan();
		// Takes the finished scan's answer: a project whose scenes use scripts that are not built is told so once.
		void UpdateScriptUsageScan();
		// A write of the project file ended (its writer's completion): a failure is logged and posted.
		void OnProjectFileWritten(const std::string& error);
		// The same for the preferences file.
		void OnPreferencesWritten(const std::string& error);
		// Posts how the game export ended (EditorNotifications).
		void NotifyExportFinished(const GameExport& exporter);
		// Posts the imports that failed while nobody waited for them (EditorAssetManager::TakeImportFailures): one toast for
		// all of them, showing the latest.
		void NotifyImportFailures();
		// Stops play mode (and reports the fault) when the script module crashed. Returns true if it did.
		bool StopOnScriptFault();
		// Saves the viewport state and closes the project; with activateBuiltinAssets the built-in asset manager becomes active.
		void ReleaseProject(bool activateBuiltinAssets);
		// The entities become the inspection target (an entity was selected, the inspected asset went away).
		void InspectEntities();
		void ActivateBuiltinAssets();
		std::filesystem::path GetViewportStateFile() const;
	private:
		EditorContextSpecification m_Specification;
		Ref<Project> m_Project;
		Ref<EditorAssetManager> m_AssetManager;
		uint64_t m_ProjectGeneration = 0;

		Ref<Scene> m_EditScene;
		Scope<AnimationPreview> m_AnimationPreview; // Of m_EditScene: declared after it, so it goes first
		Scope<VFXPreview> m_VFXPreview;             // Likewise
		AssetBounds m_AssetBounds;
		AnimationDebugger m_AnimationDebugger;
		MovementHint m_MovementHint;
		uint64_t m_PlaySession = 0;
		uint64_t m_ReplacedFixedSteps = 0; // Fixed steps of the scenes a game switch replaced in this play session
		uint64_t m_FrozenInputFrames = 0;  // Frames of this play session the game updated at time scale 0 without a fixed step
		uint64_t m_FixedStepsAtResume = 0;
		uint64_t m_ResumeCount = 0;
		Scope<InputSequence> m_InputSequence;
		uint64_t m_InputSequenceId = 0;
		uint64_t m_FixedStepsAtStop = 0;
		uint64_t m_StoppedSession = 0;
		Ref<Scene> m_RuntimeScene;
		AssetHandle m_RuntimeSceneAsset = UUID::Null(); // The scene asset playing after a switch; null while a copy of the edited scene runs
		// The scene a play-mode switch loads while the running scene goes on.
		struct RuntimeSceneLoad
		{
			AssetHandle Scene = UUID::Null();
			SceneLoadRequest Request;
		};
		Scope<RuntimeSceneLoad> m_RuntimeSceneLoad;
		// The scene being opened for editing (BeginOpenScene).
		struct SceneLoad
		{
			SceneLoadRequest Request;
			// The journal entry of the command that started it (scene.open, project.open, scene.recover; 0 for none): the
			// replacement happens between frames, when no command runs, and is that command's work (who discarded unsaved
			// changes, the undo step of the prefab catch-up).
			uint64_t RequestedBy = 0;
		};
		Scope<SceneLoad> m_SceneLoad;
		EditorSceneLoadStatus m_SceneLoadStatus;
		uint64_t m_NextSceneLoadID = 1;
		AssetHandle m_SceneHandle = UUID::Null();
		uint64_t m_SceneMetadataVersion = UINT64_MAX; // The asset manager's metadata version FollowSceneMoves looked at last
		SceneState m_SceneState = SceneState::Edit;
		float m_MasterVolumeBeforePlay = 1.0f;
		std::array<float, c_AudioGroupCount> m_GroupVolumesBeforePlay = {};
		bool m_GameInputActive = false;
		SimulatedInput m_SimulatedInput;
		// The game's shell (see GetGameWindow): the services and, declared after them so that they end first, their providers.
		class ProjectGameSaves final : public IGameSaves
		{
		public:
			explicit ProjectGameSaves(const EditorContext& context)
				: m_Context(context)
			{
			}

			std::optional<std::filesystem::path> GetSaveDirectory() override { return m_Context.GetGameSaveDirectory(); }
		private:
			const EditorContext& m_Context;
		};
		class ProjectGameTitle final : public IGameTitle
		{
		public:
			explicit ProjectGameTitle(const EditorContext& context)
				: m_Context(context)
			{
			}

			std::string GetTitle() override { return m_Context.GetGameTitle(); }
		private:
			const EditorContext& m_Context;
		};
		// The open project's settings, the engine service IProjectSettings (none set without a project). It lives as long as
		// the context, like the game's services, so that providers of several contexts end in the reverse order of their start.
		class OpenProjectSettings final : public IProjectSettings
		{
		public:
			explicit OpenProjectSettings(const EditorContext& context)
				: m_Context(context)
			{
			}

			const nlohmann::json* FindSection(std::string_view id) const override { return GetValues().FindSection(id); }
			uint64_t GetVersion() const override { return GetValues().GetVersion(); }
		private:
			const ProjectSettingsValues& GetValues() const { return m_Context.m_Project ? m_Context.m_Project->GetSettings() : m_None; }
		private:
			const EditorContext& m_Context;
			ProjectSettingsValues m_None;
		};
		EditorGameWindow m_GameWindow;
		ProjectGameSaves m_GameSaves { *this };
		ProjectGameTitle m_GameTitle { *this };
		// GetPlayerBindings' answer, and what it was read for.
		InputPlayerBindings m_PlayerBindings;
		bool m_PlayerBindingsRead = false;
		bool m_PlayerBindingsPlaying = false;
		uint64_t m_PlayerBindingsProject = 0;  // m_ProjectGeneration, 0 without a project
		uint64_t m_PlayerBindingsSession = 0;  // m_PlaySession
		uint64_t m_PlayerBindingsActions = 0;  // InputActions::GetVersion
		uint64_t m_PlayerBindingsResets = 0;   // m_PlayerBindingsResetCount
		uint64_t m_PlayerBindingsResetCount = 0;
		OpenProjectSettings m_OpenProjectSettings { *this };
		// After the project's settings and the saves it reads.
		Scope<GameGraphicsService> m_GameGraphics;
		// GetPlayerGraphicsOptions' answer, and what it was read for.
		nlohmann::json m_PlayerGraphicsOptions = nlohmann::json::object();
		std::string m_PlayerGraphicsProblem;
		bool m_PlayerGraphicsRead = false;
		bool m_PlayerGraphicsPlaying = false;
		uint64_t m_PlayerGraphicsProject = 0;  // m_ProjectGeneration, 0 without a project
		uint64_t m_PlayerGraphicsSession = 0;  // m_PlaySession
		uint64_t m_PlayerGraphicsVersion = 0;  // m_GameGraphics->GetVersion()
		uint64_t m_PlayerGraphicsResets = 0;   // m_PlayerGraphicsResetCount
		uint64_t m_PlayerGraphicsResetCount = 0;
		Scope<EngineServices::ScopedProvider<IGameWindow>> m_GameWindowProvider;
		Scope<EngineServices::ScopedProvider<IGameSaves>> m_GameSavesProvider;
		Scope<EngineServices::ScopedProvider<IGameTitle>> m_GameTitleProvider;
		Scope<EngineServices::ScopedProvider<IProjectSettings>> m_ProjectSettingsProvider;
		Scope<EngineServices::ScopedProvider<IGameGraphics>> m_GameGraphicsProvider; // Ends first

		std::vector<UUID> m_Selection;
		std::unordered_set<UUID> m_SelectionSet; // The same entities, for IsSelected
		uint64_t m_SelectionVersion = 0;
		AssetHandle m_InspectedAsset = UUID::Null();
		uint64_t m_InspectionVersion = 0;
		Ref<CommandJournal> m_Journal;
		// Declared before the undo stack it observes, so the stack never outlives it.
		Scope<SceneRecovery> m_Recovery;
		Scope<BakedProbeFiles> m_BakedProbes; // Likewise
		UndoStack m_UndoStack;
		RotationHints m_RotationHints;
		PrefabSync m_PrefabSync;
		OverrideUpkeepStats m_OverrideUpkeep;
		Scope<ThumbnailCache> m_Thumbnails;
		Scope<ProjectThumbnail> m_ProjectThumbnail;

		Ref<ScriptEngine> m_ScriptEngine;
		ScriptBuilder m_ScriptBuilder;
		Ref<GameExport> m_GameExport;
		bool m_GameExportNotified = false; // Its outcome was posted (EditorNotifications, NotifyExportFinished)
		EditorNotifications m_Notifications;
		uint64_t m_BuildNotification = 0; // The running script build's "Building scripts" toast, which its outcome replaces
		ScriptBuildLoad m_LastScriptBuildLoad;
		std::optional<ScriptFault> m_LastScriptFault;
		uint64_t m_PlayBuildID = 0;
		// The sources the running build compiles (taken when it started), and those the last successful build compiled with
		// the module file it left (another write time or size: someone else built it since). See GetPlayBuildReason.
		struct BuiltScriptSources
		{
			ScriptSourceListing Sources;
			int64_t ModuleTime = 0;
			uint64_t ModuleSize = 0;
		};
		std::optional<ScriptSourceListing> m_BuildingScriptSources;
		uint64_t m_BuildingScriptSourcesID = 0;
		std::optional<BuiltScriptSources> m_BuiltScriptSources;
		uint64_t m_ProblemsPanelRequests = 0;
		bool m_ScriptFaultLocationPending = false; // m_LastScriptFault waits for its symbolization
		// Declared after the notifications its writer's completion posts to (the writer finishes when it goes), and before the
		// launcher that reads it.
		Scope<EditorPreferences> m_Preferences;
		Scope<ExternalEditorLauncher> m_ExternalEditor;
		Scope<BlenderPrograms> m_BlenderPrograms;
		Scope<BlenderJobs> m_BlenderJobs;
		Scope<BlenderBridge> m_BlenderBridge;
		// The scan of the project's scene and prefab files for scripts (see DoScenesUseScripts), shared with its I/O job.
		struct ScriptUsageScan
		{
			std::atomic<bool> Cancelled = false;
			std::atomic<bool> Done = false;
			bool UsesScripts = false; // Written by the job before Done
			std::string File;         // The first file found to attach scripts
		};
		Ref<ScriptUsageScan> m_ScriptUsageScan;
		bool m_SavedScenesUseScripts = false; // The finished scan's answer
		bool m_ScriptUsageReported = false;
		// The loaded module's file as it was loaded (see ReadRunningScriptModule), and the load it belongs to.
		std::optional<Sha256Digest> m_ScriptModuleDigest;
		uint64_t m_ScriptModuleLoadCount = 0;
		Ref<AssetManagerBase> m_BuiltinAssets; // Active while no project is open
		EditorViewport m_Viewport;
		EditorKeymap m_Keymap = EditorKeymap::CreateDefault();
		// A first view of a scene that was framed while some of its meshes were still loading.
		struct PendingFrame
		{
			AssetHandle Scene = UUID::Null();
			std::vector<AssetHandle> Meshes;
			EditorCamera FramedCamera;
			std::chrono::steady_clock::time_point Deadline;
			// The other views centered on view 1 (EditorViewport::CenterOnFirstView) with the cameras they got: those still
			// unchanged follow view 1's framing again.
			std::vector<std::pair<uint32_t, EditorCamera>> CenteredViews;
		};
		std::optional<PendingFrame> m_PendingFrame;
		RecentProjects m_RecentProjects;

		bool m_QuitRequested = false;
		uint64_t m_RecordedFrameCount = 0;
		double m_LastFrameTime = 0.0;
		std::map<std::string, StatusSection> m_StatusProviders;
		uint64_t m_ImportFailureCount = 0;
		uint64_t m_LogReadSequence = 0;
		std::deque<uint64_t> m_AnnouncedLogEntries; // The latest c_MaxAnnouncedLogEntries (IsAnnouncedLogEntry)
		// The project's start scene, opened once the background asset scan ended (null when none waits), and whether work
		// waits for the scan's end.
		AssetHandle m_StartSceneAfterScan = UUID::Null();
		uint64_t m_StartSceneAfterScanID = 0; // Its load, once it began
		bool m_AfterAssetScan = false;
		// The migration of a project saved by 0.5.0 or older, while its scan runs (the job writes only Scan; Cancel ends it
		// early when the project goes).
		struct PendingMigration
		{
			JobHandle Job;
			std::shared_ptr<std::atomic<bool>> Cancel;
			std::shared_ptr<ProjectMigration::SceneLayerScan> Scan;
		};
		Scope<PendingMigration> m_ProjectMigration;
		nlohmann::json m_ProjectMigrationResult;
		std::unordered_set<AssetHandle> m_StoredLayersWarned; // Scenes whose stored layers were warned of in this session
		// Declared after what its completions use (the undo stack, the recovery journal, the notifications); idle by the time
		// the context goes (ReleaseProject finishes every save).
		DocumentSaver m_DocumentSaver;
		Scope<ModelClipEditQueue> m_ModelClipEdits; // Likewise
		Scope<ClipPlayback> m_ClipPlayback;
		// The open project's file (SaveProjectFile); declared after the notifications its completion posts to, and finished by
		// ReleaseProject before the project goes.
		Scope<SettingsFileWriter> m_ProjectFileWriter;
		// Where the project file is on disk, which a rename leaves behind until its write moves the file.
		struct ProjectFileOnDisk;
		Ref<ProjectFileOnDisk> m_ProjectFileOnDisk;
		// The project as the recent projects list it.
		ProjectIdentity m_ListedProject;
		Ref<WorldCookCache> m_WorldCookCache;
		uint64_t m_WorldCookCacheGeneration = 0; // The project the cache belongs to (GetProjectGeneration)
		// Declared after the undo stack and the edited scene, which it observes and streams into: it goes first.
		Scope<EditorWorld> m_World;
		Scope<EditorNavMesh> m_NavMesh;
		Scope<RoomHazeWatch> m_RoomHaze;
		// The scenes whose hazy rooms a toast named in this session, and the last of them (a scene without a file has no handle).
		std::unordered_set<AssetHandle> m_RoomHazeTold;
		std::weak_ptr<Scene> m_RoomHazeToldScene;
		// The latest save of the world: its first request, whether it ended (with its World document) and what it wrote.
		struct WorldSaveState
		{
			uint64_t Request = 0;
			bool Ended = true;
			std::vector<WorldSavedDocument> Documents;
			std::string Error; // The World document's write failed (or could not be made)
		};
		WorldSaveState m_WorldSave;
		// Prefab edit mode (PrefabEditMode.h): the prefab being opened, and the scene parked while a prefab is edited. Declared
		// last, after the undo stack and the recovery journal the parked scene's history and world refer to: they go first.
		struct PrefabLoad;
		struct ParkedScene;
		Scope<PrefabLoad> m_PrefabLoad;
		Scope<ParkedScene> m_ParkedScene;
	};

}
