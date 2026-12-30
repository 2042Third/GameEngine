#pragma once

#include "Strata/Asset/AssetImporter.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/AssetPackWriter.h"
#include "Strata/Asset/AssetRegistration.h"
#include "Strata/Core/AtomicFileWriter.h"
#include "Strata/Core/FileWatcher.h"
#include "Strata/Core/JobSystem.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Strata
{

	struct WrittenDocument;

	// How EditorAssetManager::Scan imports the assets whose cached import is missing or stale.
	enum class ScanImports : uint8_t
	{
		Wait = 0,    // In parallel before Scan returns (tools, tests, scripted editor runs)
		InBackground // As background jobs that Update applies: Scan returns once every asset is registered (the editor)
	};

	struct EditorAssetManagerSpecification
	{
		std::filesystem::path AssetDirectory; // Project asset root (absolute)
		std::filesystem::path CacheDirectory; // Imported data; derived, safe to delete (absolute)
		// Where MoveToTrash puts deleted assets (the editor's "<project>/.strata/Trash"; local data, never committed). Empty:
		// MoveToTrash fails, and only DeleteAsset deletes (tools).
		std::filesystem::path TrashDirectory;
		bool WatchFiles = true;               // Re-import and hot reload files changed on disk
	};

	// What EditorAssetManager::MoveToTrash moved, so that RestoreFromTrash puts it back: one asset (its file, its .meta and
	// its cached import) or a folder with everything in it (and the cached imports of its assets).
	struct TrashedAssets
	{
		std::string Path;                 // Where it was, relative to the asset directory ('/' separators)
		bool Folder = false;
		std::filesystem::path Entry;      // The trash folder that holds it ("<trash>/<UTC time>[-n]")
		std::vector<AssetHandle> Handles; // The source assets it held, by path
	};

	// A file or folder from outside the project that EditorAssetManager::ImportExternal copied in, and what became of it.
	struct ExternalImportItem
	{
		std::filesystem::path Source; // The file or folder outside the project
		std::string Path;             // Where it went, relative to the asset directory (the folder, for folder imports)
		bool Folder = false;
		// The source assets it brought: a file's own asset first, then the files it reads that are assets themselves (a model's
		// images); a folder's every asset.
		std::vector<AssetHandle> Assets;
		std::vector<std::string> Files; // Every file copied (with .meta files), relative to the asset directory
		std::string Error;              // Empty while it is fine
		bool RolledBack = false;        // Its failed files were removed again (no KeepOnFailure)
	};

	// A source asset as views of the asset directory list it (EditorAssetManager::ListAssets).
	struct AssetListing
	{
		AssetHandle Handle = UUID::Null();
		AssetType Type = AssetType::None;
		std::string Path;                  // Relative to the asset directory, '/' separators
		std::string Error;                 // Of its last import (empty when it succeeded or has not run)
		size_t WarningCount = 0;
		std::vector<AssetHandle> SubAssets;
		bool Importing = false;            // Its import is queued, running, or finished and not applied yet
	};

	// Where an import of external files is (EditorAssetManager::ImportExternal).
	enum class ExternalImportState : uint8_t
	{
		Copying = 0, // On an I/O job
		Importing,   // On the background threads, like re-imports
		Finished
	};

	struct ExternalImportRequest
	{
		std::vector<std::filesystem::path> Files;       // Absolute paths of files to copy and import
		std::vector<std::filesystem::path> Directories; // Absolute paths of folders to copy, keeping their tree, and import
		std::string TargetDirectory;                    // Relative to the asset directory ('/' separators, empty: the root)
		// Files of imports that failed stay in the project (asset.import keepOnFailure), with their errors; otherwise they are
		// removed with their .meta files.
		bool KeepOnFailure = false;
		// A file's .meta file comes along when it has one (as a folder's do), so that it keeps its handle and import settings:
		// files made to be copied into projects with fixed handles (the editor's effect presets' flipbooks). A handle the project
		// has is replaced by a new one, as for folders.
		bool KeepMetaFiles = false;
	};

	// An import of external files that EditorAssetManager::Update advances (main thread).
	class ExternalImport
	{
	public:
		ExternalImportState GetState() const { return m_State; }
		bool IsFinished() const { return m_State == ExternalImportState::Finished; }
		// Every item in the order requested (complete once copied).
		const std::vector<ExternalImportItem>& GetItems() const { return m_Items; }
		// Whether an item failed (its Error is set).
		bool HasFailures() const;
		// Why the import ended before its items were done (the project closed, or it was cancelled); empty otherwise.
		const std::string& GetError() const { return m_Error; }
		// The job copying the sources, once the copy started (an empty handle before): wait for it before changing or removing
		// the sources.
		const JobHandle& GetCopyJob() const { return m_CopyJob; }
		// The folders the copy created, relative, parents first (complete once copied; a failed item's roll-back may have
		// removed some again).
		const std::vector<std::string>& GetCreatedFolders() const { return m_CreatedFolders; }
	private:
		friend class EditorAssetManager;

		// What the copy job shares with the import (EditorAssetManager.cpp): the job never touches the manager.
		struct CopyTask;

		ExternalImportRequest m_Request;
		std::filesystem::path m_TargetDirectory; // Absolute
		std::string m_Error;
		ExternalImportState m_State = ExternalImportState::Copying;
		bool m_CopyStarted = false; // Its copy job was submitted (copies run one at a time)
		bool m_Cancelled = false;   // EditorAssetManager::CancelExternalImport while it copied
		JobHandle m_CopyJob;
		bool m_RemoveStarted = false;
		JobHandle m_RemoveJob;      // Takes back what a cancelled copy wrote (complete at once without a job system)
		std::vector<ExternalImportItem> m_Items;
		std::vector<std::string> m_CreatedFolders; // Folders the copy created, relative, parents first
		Ref<CopyTask> m_Task;
	};

	// What an asset pack built from the project holds, and in which order (EditorAssetManager::PlanAssetPack).
	struct AssetPackBuildOptions
	{
		// Packs are ordered by first use, so that loading a scene reads the file front to back: this scene's dependency
		// closure breadth first (AssetManagerBase::GetDependencyClosure), then the closure of every other scene by path,
		// then the remaining assets by path. Null: scenes by path.
		AssetHandle StartScene = UUID::Null();
		// Only what the scenes use (their closures) and what AlwaysInclude names, with what that uses. Scripts can find
		// assets by path, so a game that does must name them in AlwaysInclude (the project's Export.AlwaysInclude).
		bool Prune = false;
		// Assets ("Prefabs/Enemy.stprefab": the file's asset and its sub-assets) and folders ("Prefabs" or "Prefabs/": every
		// asset below) relative to the asset directory, with '/' separators. With Prune, an entry that names nothing fails.
		std::vector<std::string> AlwaysInclude;
	};

	struct AssetPackBuildPlan
	{
		std::vector<AssetPackSource> Assets;  // In pack order, with their dependencies and bounds
		std::vector<AssetMetadata> Excluded;  // Left out by Prune, by path
	};

	// Import state of a source asset (a file in the asset directory).
	struct AssetImportInfo
	{
		bool Imported = false; // False until the first import finished (or failed)
		std::string Error;     // Empty when the last import succeeded
		std::vector<std::string> Warnings;
		std::vector<AssetHandle> SubAssets;
	};

	// A change of an asset's import settings (SetImportSettingsInBackground), which can be taken back and made again.
	struct ImportSettingsChange
	{
		// What the .meta stored before (it may leave out settings the importer has defaults for) and stores since.
		nlohmann::json Before = nlohmann::json::object();
		nlohmann::json After = nlohmann::json::object();
		std::vector<std::string> Changed; // The names of the settings that differ

		bool IsEmpty() const { return Changed.empty(); }
	};

	// What came of taking a change of import settings back or making it again (EditorAssetManager::ApplyImportSettingsChange).
	enum class ImportSettingsRestore : uint8_t
	{
		Applied = 0,
		Blocked, // Not now: the .meta cannot be read or written, or is gone (the file watcher writes it again)
		Outdated // Never: the settings were changed since, the .meta names another asset or the asset left the project
	};

	// An import that failed while nobody waited for its outcome: one of the scan of a project, or of a file that changed on
	// disk. Callers that asked for an import (ReimportAsset, the background forms) get its error themselves; these the editor
	// tells the person about (EditorAssetManager::TakeImportFailures).
	struct AssetImportFailure
	{
		AssetHandle Asset = UUID::Null();
		std::string Path; // Relative to the asset directory, '/' separators
		std::string Error;
	};

	// The imports' memory estimates against their budget (EditorAssetManager::SetImportMemoryBudget), in bytes.
	struct ImportMemoryStats
	{
		uint64_t Admitted = 0; // The estimates of the imports admitted: running, or about to start
		uint64_t Budget = 0;
		uint64_t Queued = 0;   // The estimates of the imports that wait for room
		uint32_t Running = 0;  // Imports admitted
		uint32_t Waiting = 0;  // Imports that wait for room
	};

	// Asset manager of the editor. Every file with a known importer under the asset directory is an asset; its handle
	// and import settings live in a "<file>.meta" sidecar (commit it with the file). Imported data is cached per
	// handle in the cache directory and redone automatically when the source, its settings, the importer or another
	// file the import read (a model's external buffers and images) change.
	// Engine-native assets (materials, prefabs, scenes, fonts) are loaded straight from their source file.
	//
	// File operations keep handles stable: moving or renaming through MoveAsset keeps references intact. Files changed
	// outside the editor are picked up by the file watcher and hot reloaded. Main thread unless noted.
	//
	// Background work never holds the main thread. An import whose result would be out of date (its file changed, moved or
	// was deleted, its settings changed, it is imported again) or that is no longer wanted (Close) is cancelled, and the
	// manager goes on without waiting for it: a queued one never starts, a running one stops at its importer's next
	// cancellation check (ImportContext::Cancel) and stores nothing, because the cache files and the record of an import are
	// published together under the exclusive file lock, by an import that is still wanted when it holds the lock. Jobs only
	// use what they share with the manager (BackgroundWork), never the manager itself, so it may be gone while a cancelled
	// job still runs. Background work reads project files under the shared file lock, so moving or deleting a file never
	// fails because an import has it open.
	class EditorAssetManager final : public AssetManagerBase
	{
		// A copy's job prepares the files it copied for registration (PreparedSource).
		friend struct ExternalImport::CopyTask;
	public:
		explicit EditorAssetManager(const EditorAssetManagerSpecification& specification);
		// Close, then waits for the loads in flight (reads of single files).
		~EditorAssetManager() override;

		// Registers every asset, imports those whose cached data is missing or stale and starts watching the directory. Call
		// once after construction (BeginScan or Scan). Returns at once: a job walks the asset directory, reads every .meta
		// (writing those that are missing or need a new handle), checks every cached import against its record and finds what
		// documents reference, on the background threads, and removes cached data nothing uses; Update then inserts what it
		// prepared into the registry, a slice of about a millisecond per call (AssetRegistrationOptions), and applies the
		// current imports. No file is touched on the main thread. Imports whose cached data is stale run, with
		// ScanImports::InBackground, as background jobs (like re-imports after file changes) that Update applies; meanwhile a
		// load of such an asset waits for its import instead of failing (AssetManagerBase::IsAwaitingImport), its sub-assets
		// appear once it is applied, and HasPendingImports is true (also while the scan runs). With ScanImports::Wait they
		// import in parallel once the scan is applied, before the call of Update that finishes it returns.
		void BeginScan(ScanImports imports = ScanImports::InBackground);
		// BeginScan, then waits for the scan and inserts everything at once (tools, tests and scripted editor runs, which stay
		// deterministic). Called again once a scan ended, it registers the files added since that are not registered yet
		// (tools and tests that write files without a file watcher), on the calling thread.
		void Scan(ScanImports imports = ScanImports::Wait);
		bool IsScanning() const { return m_Scan != nullptr; }
		// Where the scan is; nothing when none runs.
		std::optional<AssetScanProgress> GetScanProgress() const;
		// How scans prepare and insert (tests pass a clock of their own). Before BeginScan.
		void SetRegistrationOptions(AssetRegistrationOptions options);

		// The memory imports may take together, in bytes, by their estimates (AssetImporter::EstimateImportMemory, read from
		// the source's first bytes): an import that does not fit beside those admitted waits until they finish, and one runs
		// alone even when it exceeds the budget by itself. A background import waits in order, without holding a thread; a
		// blocking one (Scan that waits, ReimportAsset) waits on its thread, and only while an admitted import runs (never for
		// one still queued for a thread, which may need the one it holds). Default: GetDefaultImportMemoryBudget, for the
		// manager's life (a project that opens again starts from it). A larger budget starts what waits and fits it at once.
		void SetImportMemoryBudget(uint64_t bytes);
		// A quarter of the machine's physical memory, clamped to 1-4 GiB (so that it binds on large machines too: 24
		// textures of 4096x4096 estimate about 8 GB).
		static uint64_t GetDefaultImportMemoryBudget();
		ImportMemoryStats GetImportMemoryStats() const;
		// Ends the manager's background work for good and returns at once, without waiting for any of it: stops the file
		// watcher and cancels every import and search of references (queued ones never start; running ones stop at their next
		// cancellation check on their own and store nothing). Nothing is imported in the background afterwards and results
		// that were not applied are dropped; loads keep working. The editor calls it when the project closes, the destructor
		// too. Imports cancelled before they stored their result run again when the project is next opened.
		void Close();

		// Applies file changes and finished background imports (hot reload), then finalizes loads.
		void Update() override;
		// Blocks until no background import or search is pending and applies the results: tools and tests (it waits for
		// every cook). Editors poll HasPendingImports or IsImportPending between frames instead.
		void WaitForImports();
		// Waits until a background import or search ends, at most `timeout` (not at all while none is pending), and applies
		// the results that finished as Update does, so that loads that waited for a first import go on. For code that waits
		// outside frames for loads while imports run in the background (EditorContext::WaitForSceneLoad), which would
		// otherwise wait for an import nothing applies; frames call Update.
		void WaitForImportProgress(std::chrono::milliseconds timeout);

		const std::filesystem::path& GetAssetDirectory() const { return m_Specification.AssetDirectory; }
		const std::filesystem::path& GetCacheDirectory() const { return m_Specification.CacheDirectory; }

		// Source file of an asset (sub-assets: their parent's file). Empty for unknown and built-in assets. Thread-safe.
		std::filesystem::path GetAbsolutePath(AssetHandle handle) const;
		// A function that reads a file of the project under the shared file lock, as imports read it (so that moving or
		// deleting it never fails because of the read): at most `maxBytes` from `offset` on (fewer at the file's end). For a
		// job, which may call it after the manager closed (it reads nothing then). Null when the file cannot be read.
		// Thread-safe.
		using ProjectFileReader = std::function<std::optional<std::vector<uint8_t>>(uint64_t offset, uint64_t maxBytes)>;
		ProjectFileReader MakeProjectFileReader(const std::filesystem::path& absolutePath) const;
	private:
		// What background jobs share with the manager: the directories, the file lock, the wanted jobs and their results
		// (EditorAssetManager.cpp). Jobs keep it alive and never touch the manager, which therefore never waits for them.
		struct BackgroundWork;
	public:
		// A companion of a source asset (AssetImporter::GetCompanionExtensions): a file beside it that belongs to it and is no
		// asset, such as the clips made for a model (ModelClipFile). Read and Write may run on any thread, also after the manager
		// closed (they fail then); the main thread passes what Write did to ApplyCompanionWrite.
		class CompanionFile
		{
		public:
			// The file's bytes; nothing when there is no such file. False when it could not be read.
			bool Read(std::optional<std::vector<uint8_t>>& outBytes, std::string* outError = nullptr) const;
			// Replaces the file (atomically; nothing: removes it) while it still holds `expected` and its source is still beside it:
			// another program or version control may have changed it. Fails without changing anything otherwise.
			bool Write(const std::optional<std::vector<uint8_t>>& bytes, const std::optional<std::vector<uint8_t>>& expected, std::string* outError = nullptr);
			const std::filesystem::path& GetPath() const { return m_Path; }
			AssetHandle GetSource() const { return m_Source; }
		private:
			friend class EditorAssetManager;
			Ref<BackgroundWork> m_Work;
			AssetHandle m_Source = UUID::Null();
			std::filesystem::path m_SourcePath;
			std::filesystem::path m_Path;
			uint64_t m_WrittenSize = 0; // Of what Write left, so that ApplyCompanionWrite touches no file
			int64_t m_WrittenTime = 0;
		};
		// Nothing when the asset is no source of the project or its importer has no such companion.
		std::optional<CompanionFile> GetCompanion(AssetHandle source, std::string_view extension) const;
		// Imports the source in the background after a companion was written (only what comes from companions, when nothing else
		// changed). The caller waits for the import (IsImportPending) and reports a failure. Main thread; touches no file.
		void ApplyCompanionWrite(const CompanionFile& file);
		// Write and ApplyCompanionWrite in one, on the main thread (tools, tests).
		bool WriteCompanion(AssetHandle source, std::string_view extension, const std::optional<std::vector<uint8_t>>& bytes,
			const std::optional<std::vector<uint8_t>>& expected, std::string* outError = nullptr);

		// Thread-safe. Accepts absolute paths inside the asset directory.
		AssetHandle FindAssetByAbsolutePath(const std::filesystem::path& path) const;
		// Import state of a source asset (sub-assets report their parent's).
		AssetImportInfo GetImportInfo(AssetHandle handle) const;
		// A fingerprint of an asset's stored form that lasts across sessions (unlike AssetSourceRevisions): its source file's
		// size and time, its import settings, its importer's version and whether its last import succeeded (sub-assets: their
		// file's). It changes whenever a re-import can change what is stored, so caches of derived data on disk (the editor's
		// thumbnails) know when theirs is stale. 0 for unknown and built-in assets. Thread-safe.
		uint64_t GetContentStamp(AssetHandle handle) const;
		nlohmann::json GetImportSettings(AssetHandle handle) const;
		// The importer of a source asset (sub-assets: their parent's); null for unknown and built-in assets. Thread-safe.
		const AssetImporter* GetImporter(AssetHandle handle) const;
		// Merges the given settings into the asset's settings, saves its .meta and re-imports it (blocking).
		bool SetImportSettings(AssetHandle handle, const nlohmann::json& settings, std::string* outError = nullptr);
		// Re-imports a source asset on the calling thread and hot reloads it (tools, tests, asset.import). A background import
		// of the asset is cancelled first, without waiting for it (its result would be out of date); other imports go on.
		bool ReimportAsset(AssetHandle handle, std::string* outError = nullptr);
		// Like SetImportSettings, but the import runs as a background job like a hot reload: returns once the .meta is saved
		// and the import is queued. Update applies the result and reloads what was loaded; IsImportPending tells when.
		// Settings that equal those of the cached import find it current, so nothing is imported again. An import of the
		// asset that is queued or running already is cancelled: this one replaces it.
		// outChange gets what changed in the .meta, for an undo step (ApplyImportSettingsChange).
		bool SetImportSettingsInBackground(AssetHandle handle, const nlohmann::json& settings, std::string* outError = nullptr,
			ImportSettingsChange* outChange = nullptr);
		// Takes a change of the settings back (undo) or makes it again: writes the .meta with the settings of that side and imports the
		// asset in the background, without a caller that waits for it (a failure is in TakeImportFailures). Anything but Applied changed
		// nothing and has its reason in outError: Outdated says what differs when the .meta is no longer as the change left it.
		ImportSettingsRestore ApplyImportSettingsChange(AssetHandle handle, const ImportSettingsChange& change, bool undo, std::string* outError = nullptr);
		// Like ReimportAsset, in the background (see SetImportSettingsInBackground). The import runs even when the cached one
		// is current. Engine documents (stored as their source) are reloaded at once instead.
		bool ReimportAssetInBackground(AssetHandle handle, std::string* outError = nullptr);
		// Whether an import of the source asset (for a sub-asset: of its parent) is queued or running, or finished without
		// Update having applied it yet. False for unknown assets.
		bool IsImportPending(AssetHandle handle) const;
		// Source assets whose import is queued or running, or finished and not applied yet (what Scan left to the
		// background, re-imports). Thread-safe.
		uint32_t GetPendingImportCount() const;
		// The imports that failed while nobody waited for them (AssetImportFailure) since the last call, oldest first: the latest
		// c_MaxImportFailures of them, and in outCount how many failed in all. Main thread, like the imports' results.
		std::vector<AssetImportFailure> TakeImportFailures(uint64_t* outCount = nullptr);
		bool HasImportFailures() const { return m_ImportFailureCount > 0; }
		static constexpr size_t c_MaxImportFailures = 64;

		// Copies an external file into the asset directory (relative target directory) and imports it on the calling thread:
		// tools and tests (asset.import uses ImportExternal). It is copied like ImportExternal copies files, with the files it
		// reads; a failed import keeps them (the asset reports its error). Returns the new handle, or null.
		AssetHandle ImportExternalFile(const std::filesystem::path& sourceFile, const std::string& targetDirectory, std::string* outError = nullptr);
		// Copies external files and folders into the asset directory without blocking a frame: the copy runs on an I/O job,
		// the imports on the background threads like re-imports, and Update advances them. A file goes into the target
		// directory (" (n)" appended when its name is taken). Files its importer reads besides it (AssetImporter::FindExternalFiles:
		// a glTF model's buffers and images) come along, keeping their layout below their nearest common folder, in a new
		// folder named after it; they may lie at most two folders above it. A folder goes there with its tree: its asset files,
		// their .meta files when they have them (handles that are taken get new ones) and the files models in it read inside
		// it. An item whose import fails is removed again (its files and .meta files; for a folder, the assets that failed)
		// unless KeepOnFailure; its error stays in the item. Copies run one at a time, in the order of the calls, and the file
		// watcher leaves the files of a copy alone until the import registers them complete. Fails at once (null) for a target
		// outside the asset directory and once closed. Closing ends it: a copy that has not finished removes what it copied.
		Ref<ExternalImport> ImportExternal(const ExternalImportRequest& request, std::string* outError = nullptr);
		// Cancels an import of external files that is still copying (ExternalImportState::Copying: its copy waits, runs, or
		// finished without the manager having registered what it wrote): a copy not started never runs, and what a started one
		// copied is taken back before the import finishes with an error (the file watcher leaving it alone until then). False
		// once the manager registered the copy (Importing: what it copied is the project's, removed like any asset) or the
		// import finished. Wait for its GetCopyJob before changing or removing the sources.
		bool CancelExternalImport(ExternalImport& import);
		// Imports of external files that have not finished (ImportExternal).
		uint32_t GetExternalImportCount() const { return static_cast<uint32_t>(m_ExternalImports.size()); }
		// Writes a new engine-native asset (".stmat", ".stprefab", ".stscene") at a relative path that must not exist (the folders
		// that do keep their spelling: FindFolderSpelling).
		// `references`: what the document references, when the caller has it (AssetDependencies::ScanDocument of the JSON it
		// serialized), so that saving a large document does not parse it once more; null: the data is scanned.
		AssetHandle CreateNativeAsset(const std::string& relativePath, std::span<const uint8_t> data, std::string* outError = nullptr,
			const std::vector<AssetHandle>* references = nullptr);
		// Overwrites an engine-native asset's file. With reload, loaded copies are replaced by the saved version.
		// `references` as for CreateNativeAsset.
		bool SaveNativeAsset(AssetHandle handle, std::span<const uint8_t> data, bool reload, std::string* outError = nullptr,
			const std::vector<AssetHandle>* references = nullptr);

		//////////////////////////////////////////////////////////////////////////
		// Documents written in the background (the editor's DocumentSaver)
		//////////////////////////////////////////////////////////////////////////

		// The file of a native asset a background job writes (ClaimDocumentWrite). While the claim lives the file watcher
		// leaves its path alone, so a save never triggers its own reference search or reload; it keeps what background jobs
		// share with the manager alive, so a write never depends on the manager (which may close meanwhile).
		class DocumentWriteClaim;
		// A folder's path (relative to the asset directory) with the folders that exist spelled as they are on the disk: where the file
		// system takes "levels" for "Levels", both are one folder, and an asset known by the other spelling would be registered a
		// second time once the folder is read again. Folders that do not exist keep the spelling given. Reads the disk: for a save or
		// an answer to what a person typed, never per frame.
		std::string FindFolderSpelling(std::string_view relativePath) const;
		// Reserves a path (relative to the asset directory) for a new engine-native asset (".stscene", ".stprefab", ".stmat")
		// that a background save writes, with `handle` (e.g. a world cell's derived handle) or, for the null handle, a new
		// one, which it returns. Until the save publishes the asset (PublishWrittenDocument) or the reservation is released,
		// nothing else may take the path or the handle. Folders that exist keep their spelling (FindFolderSpelling): GetReservedPath says
		// the path that was reserved. Null, with the reason, for a path outside the asset directory or in a
		// hidden folder, of another type, where a file or an asset is or that is reserved already, and for a handle that is
		// built in, taken or reserved.
		AssetHandle ReserveNativeAsset(const std::string& relativePath, AssetHandle handle = UUID::Null(), std::string* outError = nullptr);
		// Gives up a reservation whose save failed: the path and the handle are free again.
		void ReleaseNativeAssetReservation(AssetHandle handle);
		// The reserved path of a handle (empty when it is not reserved).
		std::string GetReservedPath(AssetHandle handle) const;
		// The handle reserved for a path (relative to the asset directory), or null when nothing is being written there.
		AssetHandle FindReservedAsset(std::string_view relativePath) const;
		// Claims the file of an engine-native asset of the project, or of a reserved one, for a background write. Null, with
		// the reason, for any other handle. Main thread.
		Ref<DocumentWriteClaim> ClaimDocumentWrite(AssetHandle handle, std::string* outError = nullptr);
		// Makes what a background write wrote (DocumentWriteClaim::Commit) the asset's state, without reading the disk: a
		// new asset is registered with its reserved handle; an existing one takes the file's size and time (so the file
		// watcher's report of the write is no news); both record the references the writer collected and get their stored
		// size. Loaded copies are reloaded when asked (WrittenDocument::Reload); otherwise an existing asset publishes a
		// content change (PublishStoredFormChange), so that what is derived from its file (thumbnails) follows it. Releases
		// the claim. Main thread.
		void PublishWrittenDocument(const WrittenDocument& written);
		// Moves or renames an asset (and its .meta) within the asset directory; the handle does not change. Never waits for
		// an import: an import of the asset that is queued or running is cancelled before the file moves and runs again at
		// the new place; other imports go on (the file watcher re-imports those that read the file as a dependency). Its own
		// path does nothing; a name that differs only in case renames it where the file system ignores case. Fails when
		// another file is at the destination, and while a background save writes the asset or a new one at the destination
		// (ClaimDocumentWrite, ReserveNativeAsset).
		bool MoveAsset(AssetHandle handle, const std::string& newRelativePath, std::string* outError = nullptr);
		// Deletes the source file, its .meta and cached data, and unregisters the asset and its sub-assets. Never waits for
		// an import: the asset's own import is cancelled before the files go and stores nothing; other imports go on. Tools;
		// the editor moves assets to the trash instead (MoveToTrash), which can be undone.
		bool DeleteAsset(AssetHandle handle, std::string* outError = nullptr);

		// Moves an asset's file (with its .meta and its cached import), or a folder with everything in it, from the asset
		// directory into a new folder of the trash directory, and unregisters the assets it held, so that RestoreFromTrash can
		// bring them back with the same handles. Imports of those assets are cancelled first (never waited for). Fails,
		// moving nothing, without a trash directory, for paths outside the asset directory, the asset directory itself, what
		// is neither an asset file nor a folder, and while a background save writes a document there.
		bool MoveToTrash(const std::string& relativePath, TrashedAssets& outTrashed, std::string* outError = nullptr);
		// Copies files that are no assets (scripts) into a folder of a new trash folder, before they are written over or deleted, so
		// that the person can still take them back by hand for as long as the trash keeps things.
		bool KeepInTrash(const std::string& folder, const std::vector<std::filesystem::path>& files, std::string* outError = nullptr);
		// Puts what MoveToTrash moved back where it was and registers its assets with their handles (imports cached with them
		// are current again, so nothing is imported anew), then removes the trash folder. Fails, restoring nothing, when
		// something else is at that place now or the trash folder is gone.
		bool RestoreFromTrash(const TrashedAssets& trashed, std::string* outError = nullptr);
		// Removes trash folders older than `maxAge` (on an I/O job; the editor calls it when a project opens).
		void PurgeTrash(std::chrono::hours maxAge);

		// Creates a folder (and its parents) in the asset directory. Fails for paths outside it, in hidden folders, and when
		// something exists there already.
		bool CreateFolder(const std::string& relativePath, std::string* outError = nullptr);
		// Removes an empty folder of the asset directory (the undo of CreateFolder). Fails when it holds anything.
		bool RemoveEmptyFolder(const std::string& relativePath, std::string* outError = nullptr);
		// Moves or renames a folder with everything in it (also files that are no assets, such as a model's buffers), keeping
		// every handle: the assets in it are registered at their new paths like MoveAsset does, imports of them that run are
		// cancelled and run again there, and models in it whose files moved with them are imported again. Its own path does
		// nothing, and a name that differs only in case renames it where the file system ignores case. Fails, moving nothing,
		// when something else is at the destination, it lies inside the folder or outside the asset directory, or a
		// background save writes a document in either folder.
		bool MoveFolder(const std::string& from, const std::string& to, std::string* outError = nullptr);

		//////////////////////////////////////////////////////////////////////////
		// Browsing (the Content Browser): folders, the assets in each, and what references an asset
		//////////////////////////////////////////////////////////////////////////

		// Changes whenever a source asset is added, removed, moved or imported (its error, warnings or sub-assets may differ),
		// an import starts or ends, and a folder is created, moved or removed, so that views of the asset directory rebuild
		// only then. Thread-safe.
		uint64_t GetChangeVersion() const { return m_ChangeVersion.load(std::memory_order_acquire); }
		// Every folder of the asset directory that is not hidden, sorted ('/' separators, the root left out). Folders made or
		// removed outside the editor come and go with the file watcher's reports (WatchFiles), empty ones too.
		std::vector<std::string> GetFolders() const;
		// Whether the folder exists in the index ("" is the asset directory).
		bool HasFolder(std::string_view relativePath) const;
		// The source assets directly in a folder ("" for the root), sorted by path.
		std::vector<AssetHandle> GetAssetsInFolder(std::string_view relativePath) const;
		// The source assets in a folder and every folder below it, sorted by path.
		std::vector<AssetHandle> GetAssetsBelowFolder(std::string_view relativePath) const;
		// The source assets directly in a folder (or, with `recursive`, also below it) with what a view shows of them, in one
		// look at the index, sorted by path: what the Content Browser lists when GetChangeVersion changed.
		std::vector<AssetListing> ListAssets(std::string_view relativePath, bool recursive) const;

		// The assets whose recorded dependencies (GetDependencies) name this asset: the scenes, prefabs, models and materials
		// that use it, and the meshes of models that use a material. Answered from an index kept with the recorded references
		// on the main thread (no document is read). Sorted by handle.
		std::vector<AssetHandle> GetReferencers(AssetHandle handle) const;

		// The import record of a source asset as the project's records store holds it (what the manager knows of its last
		// import, or what an asset stored as its source references, ImportRecordStore); nothing when it has none. Tools and tests.
		std::optional<nlohmann::json> GetImportRecord(AssetHandle handle) const;
		// Waits until every import record set so far is in the records file (tools, tests; the destructor does it). False, with
		// the reason, when a write failed.
		bool FlushImportRecords(std::string* outError = nullptr);

		// Whether background imports (hot reload, a scan's) are queued, running, or finished and not applied yet (Update
		// applies them), or a scan runs. Searches of what documents reference are no imports: HasPendingReferenceSearches.
		bool HasPendingImports() const;
		// Whether searches of what changed engine-native documents reference wait, run, or finished and are not applied yet. A
		// document's search starts once it has not changed for c_ReferenceSearchDelay (a file written over seconds is searched
		// once), and a newer one cancels it: one search per document at a time.
		bool HasPendingReferenceSearches() const;
		// The documents of those searches, sorted.
		std::vector<AssetHandle> GetPendingReferenceSearches() const;
		// How many searches started so far (tests).
		uint64_t GetReferenceSearchCount() const { return m_ReferenceSearches.load(std::memory_order_relaxed); }
		// What an engine-native document references now: its record when the file is unchanged, else found in the file (read
		// under the shared file lock). Nothing for other assets or an unreadable document. Any thread (an export's job scans
		// documents whose search has not run yet).
		std::optional<std::vector<AssetHandle>> FindDocumentReferences(AssetHandle document) const;
		// Records what FindDocumentReferences found (main thread).
		void RecordScannedReferences(AssetHandle document, std::span<const AssetHandle> references);
		static constexpr std::chrono::milliseconds c_ReferenceSearchDelay { 500 };

		// The assets a pack built now would hold (every project asset, not the built-in ones, or with Prune what the scenes
		// and AlwaysInclude need), in pack order, with their dependencies and bounds: a snapshot, which WriteAssetPack can
		// write on another thread. Main thread; finish imports first (WaitForImports, or until HasPendingImports is false).
		// Fails for AlwaysInclude entries that name no asset of the project (with Prune).
		bool PlanAssetPack(const AssetPackBuildOptions& options, AssetPackBuildPlan& outPlan, std::string* outError = nullptr) const;
		// Whether every entry of an AlwaysInclude list (AssetPackBuildOptions::AlwaysInclude) names an asset or a folder of
		// assets of the project, as a pruned PlanAssetPack checks them, without planning (which follows every scene's
		// dependencies). The error names the first entry that names nothing.
		bool CheckAlwaysInclude(const std::vector<std::string>& alwaysInclude, std::string* outError = nullptr) const;
		// How many plans PlanAssetPack made: planning walks the dependencies of every scene and asset, so code that plans on
		// the main thread does it once (tests count it).
		uint64_t GetPackPlanCount() const { return m_PackPlans.load(std::memory_order_relaxed); }
		// Writes a planned pack, reading each asset's stored form like loads do. Fails if an asset failed to import, and when
		// a document (scene, prefab, model, material) changed since the plan to reference what the plan did not record for
		// it (naming the document), so that a pack never disagrees with its plan. Any thread; the manager must outlive the
		// call.
		bool WriteAssetPack(const std::filesystem::path& packPath, const AssetPackBuildPlan& plan, const AssetPackWriteOptions& options = {},
			AssetPackWriteStats* outStats = nullptr, std::string* outError = nullptr);
		// Waits for every import (WaitForImports), plans and writes, blocking: tools and tests. The editor's export
		// (GameExport) instead polls HasPendingImports between frames, plans once none is pending and writes on an I/O
		// thread, so it never blocks a frame.
		bool BuildAssetPack(const std::filesystem::path& packPath, std::string* outError = nullptr, const AssetPackBuildOptions& options = {},
			AssetPackBuildPlan* outPlan = nullptr, AssetPackWriteStats* outStats = nullptr);

		static constexpr std::string_view c_MetaExtension = ".meta";
	protected:
		bool ReadAssetData(const AssetMetadata& metadata, std::vector<uint8_t>& outData, std::string* outError) override;
		// Assets of a source whose first import has not been applied (Scan in the background, a file added since).
		bool IsAwaitingImport(const AssetMetadata& metadata) const override;
		// Reads the range from the cache file or the source file, without reading the rest.
		bool ReadAssetRange(const AssetMetadata& metadata, uint64_t offset, uint64_t size, std::vector<uint8_t>& outData, std::string* outError) override;
	private:
		// A background job of the manager (an import, or a search of what a document references), shared with its closure.
		// Whoever no longer wants it cancels it (BackgroundWork::Cancel): a job checks the flag before it starts, its importer
		// at every cancellation check (the flag is its ImportContext::Cancel), and a cancelled job hands nothing over and
		// stores nothing.
		struct BackgroundJob
		{
			std::atomic<bool> Cancel = false;
			std::atomic<bool> Started = false; // It began to run (Close logs how many it stopped while they ran)
			bool Force = false;                // An import that runs even when the cached one is current (main thread)
			bool Search = false;               // A search of what a document references, not an import
			AssetHandle Asset = UUID::Null();  // Of a search: the document
		};

		struct SourceAsset
		{
			AssetHandle Handle = UUID::Null();
			AssetType Type = AssetType::None;
			std::string Path; // Relative to the asset directory, '/' separators
			const AssetImporter* Importer = nullptr;
			nlohmann::json Settings = nlohmann::json::object();
			// Of importers that keep part numbers, as the import applied last left them: the lists in use (null: none), a hash of them, and
			// what the .meta has: the same, or what it had when it could not be written (nothing: it could not be read either).
			nlohmann::json PartNumbers;
			uint64_t PartNumbersHash = 0;
			std::optional<nlohmann::json> MetaPartNumbers = nlohmann::json();
			AssetImportInfo Import;
			uint64_t SourceSize = 0; // File state the cached import (or registration) corresponds to
			int64_t SourceTime = 0;
			std::vector<std::string> Dependencies; // Other files the last import read (relative paths)
			uint64_t PathGeneration = 0;           // Incremented whenever the file moves
			// The wanted background import (queued, running, or finished and not applied yet); null without one. Only its
			// outcome is applied: one that replaced it cancelled it (StopImport).
			Ref<BackgroundJob> ImportJob;
			// A caller waits for the outcome of the next import applied (it asked for it): a failure is that caller's to report,
			// not an AssetImportFailure.
			bool ImportAwaited = false;
			// Of assets stored as-is: incremented whenever a search of what it references starts, so that only the latest
			// search's result is recorded (see QueueNativeReferences).
			uint64_t ReferencesGeneration = 0;
			// The search of what it references that runs (or ran last); a newer one cancels it: one per document at a time.
			Ref<BackgroundJob> SearchJob;
			// The content hashes of the stored forms (its own and its sub-assets') of the import applied last: a re-import reloads
			// only what differs from them. Empty before the first one.
			std::unordered_map<AssetHandle, uint64_t> StoredHashes;
			// Set by an import that stored its result (under the exclusive file lock) and replaced with a new one when a result is
			// applied: while it is set, an import that was cancelled after it stored left forms that assets may have been loaded
			// from meanwhile, so the next result applied reloads everything.
			Ref<std::atomic<bool>> StoredUnapplied = CreateRef<std::atomic<bool>>(false);
		};

		// Everything an import needs, copied so imports can run on any thread.
		struct ImportRequest
		{
			AssetHandle Handle = UUID::Null();
			std::string Path;
			const AssetImporter* Importer = nullptr;
			nlohmann::json Settings;
			bool Force = false; // Import even when the cached import is current (a requested re-import)
			// A forced import that is no answer to what the last one said: that one could not be kept after all, or this one replaces one
			// that was asked for.
			bool Retried = false;
			Ref<std::atomic<bool>> StoredUnapplied; // The source's (SourceAsset); null for a scan's, which nothing loaded yet
		};

		struct ImportOutcome
		{
			AssetHandle Handle = UUID::Null();
			Ref<BackgroundJob> Job; // Of a background import: applied only while it is still the source's ImportJob
			bool Cancelled = false; // Stopped by its cancellation flag: it stored nothing and is never applied
			bool Success = false;
			std::string Error;
			std::vector<std::string> Warnings;
			std::vector<std::string> CompanionWarnings; // See ImportResult
			nlohmann::json CompanionDetails = nlohmann::json::object();
			nlohmann::json PartNumbers; // In use from now on (see ImportResult), and what the .meta has now (see SourceAsset)
			std::optional<nlohmann::json> MetaPartNumbers = nlohmann::json();
			std::vector<ImportedSubAsset> SubAssets; // Data already written to the cache (Data is empty); with references and bounds
			std::vector<std::string> Dependencies;   // Relative paths
			std::vector<AssetHandle> References;     // What the asset itself references (see AssetDependencies)
			std::optional<AABB> Bounds;
			uint64_t SourceSize = 0;
			int64_t SourceTime = 0;
			bool FromCache = false; // The cached import was current: loaded assets already hold this data
			bool ReloadAll = false; // Also what is unchanged: the import was asked for, or see SourceAsset::StoredUnapplied
			// The sizes of the cache files (the asset's and each sub-asset's, in order), known to the job that wrote or checked
			// them: applying an outcome touches no file.
			uint64_t StoredSize = 0;
			std::vector<uint64_t> SubAssetStoredSizes;
			// Their content hashes; 0 where unknown (a record written before they were kept).
			uint64_t StoredHash = 0;
			std::vector<uint64_t> SubAssetStoredHashes;
		};

		// What an engine-native asset (stored as its source, never imported) references, from its cached record or a scan.
		struct NativeReferences
		{
			AssetHandle Handle = UUID::Null();
			std::vector<AssetHandle> References;
			bool Scanned = false; // Found (from the record or a scan)
			uint64_t Generation = 0; // The source's ReferencesGeneration when the search started
			// Of a background search: the record to write once Update applies the result (only while it is the latest search,
			// so a search that a save overtook never overwrites the save's record).
			std::optional<nlohmann::json> Record;
		};

		std::filesystem::path ToAbsolute(std::string_view relativePath) const;
		std::string ToRelative(const std::filesystem::path& absolutePath) const; // Empty when outside
		std::string SpellFoldersOf(const std::string& relativeFile) const;        // A file's path, its folders as FindFolderSpelling says
		std::filesystem::path GetCachePath(AssetHandle handle) const;

		// Reads or creates the .meta sidecar and registers the file. Returns null if the file has no importer, lies in a
		// hidden directory, or has an invalid .meta (which is never overwritten: it may hold a merge conflict). With
		// assignNewHandle the .meta's handle is replaced (duplicated .meta files).
		AssetHandle RegisterSourceFile(const std::filesystem::path& absolutePath, bool assignNewHandle = false);
		void UnregisterSource(AssetHandle handle, bool deleteCache);
		void SetDependencies(SourceAsset& source, std::vector<std::string> dependencies); // Requires m_SourceMutex
		// After a source moved from `from` with its companions: they are its dependencies where they are now. Requires m_SourceMutex.
		void MoveCompanionDependencies(SourceAsset& source, const std::string& from);
		// The manager wrote a companion itself: see m_AppliedCompanions. Main thread.
		void MarkCompanionApplied(const std::filesystem::path& path);
		std::vector<AssetHandle> GetDependents(const std::filesystem::path& absolutePath) const;
		bool WriteMetaFile(const SourceAsset& source) const;
		ImportRequest MakeImportRequest(const SourceAsset& source) const;
		// Registers what an import made. `reload`: loaded assets whose stored form it changed (all of them for a forced import)
		// take the new one; the others keep their objects.
		void ApplyImportOutcome(ImportOutcome outcome, bool reload);
		// Removes the cache files of sub-assets an import of `source` no longer produces, on an I/O job (no file is touched on the main
		// thread when an import is applied).
		void RemoveCacheFilesLater(AssetHandle source, std::vector<AssetHandle> handles);
		// Queues an import as a background job (JobPriority::Background; hot reload); with force, also when the cached import is
		// current. An import of the source that is queued or running read an earlier state: it is cancelled (StopImport) and
		// this one replaces it, forced if either is. `retried`: it only does over what was stopped (ImportRequest::Retried). Does
		// nothing once the manager is closed.
		void QueueImport(AssetHandle handle, bool force = false, bool retried = false);
		// Submits the job QueueImport made the source's ImportJob.
		void SubmitImport(const Ref<BackgroundJob>& job, const ImportRequest& request);
		// Cancels the source's background import, without waiting for it, and forgets it: a queued one never starts, a running
		// one stops at its next cancellation check and stores nothing. Returns it (null without one). Requires m_SourceMutex.
		Ref<BackgroundJob> StopImport(SourceAsset& source);
		// Why a document a background save writes (claimed or reserved) at `relativePath`, or below it when it is a folder,
		// cannot move or go to the trash now; empty when nothing there is being written. Requires m_SourceMutex.
		std::string FindDocumentWriteLocked(const std::string& relativePath) const;
		// Merges settings into those of the asset's .meta and saves it (neither an invalid .meta nor
		// one that names another asset is overwritten).
		bool WriteImportSettings(AssetHandle handle, const nlohmann::json& settings, std::string* outError, ImportSettingsChange* outChange = nullptr);
		// Engine documents are read from their source: a re-import only takes the file's current state and reloads it.
		void ReloadDirectSource(AssetHandle handle);
		// Queues the import of a source asset (with force, also when the cached import is current), or reloads an engine
		// document. Fails for assets that are no source of the project.
		bool QueueBackgroundImport(AssetHandle handle, bool force, std::string* outError);
		void ProcessFileChanges();
		// A folder the file watcher saw come or go: the folder index follows (and assets whose files went with a folder leave).
		void ProcessFolderChange(const std::filesystem::path& path, FileChangeType type);
		void ProcessCompletedImports();
		// A file of the asset directory as a scan's job prepared it, the scan's state shared with its job, and the main thread's.
		struct PreparedSource;
		struct ScanShared;
		struct ScanState;
		static void PrepareScan(BackgroundWork& work, ScanShared& shared, uint32_t batch, JobPriority priority);
		// Prepares files the editor put into the asset directory (a copy's job): handles of the project or taken twice are given
		// anew (written into the .meta), cached imports are checked and documents' references found. Any thread.
		static void PrepareAddedFiles(BackgroundWork& work, std::vector<PreparedSource>& sources, const std::atomic<bool>* cancel);
		// Registers prepared sources from `next` on, in batches, until `slice` runs out: applies their current imports and
		// references, and lists the imported ones whose cache is stale. Returns the next index. Touches no file. Main thread.
		size_t InsertPrepared(std::vector<PreparedSource>& sources, size_t next, RegistrationSlice& slice, std::vector<ImportRequest>& outStale,
			uint32_t& outFailed);
		// Inserts what the scan's job prepared (once it finished), within a slice of time unless `unlimited`, and finishes the
		// scan once everything is in.
		void AdvanceScan(bool unlimited);
		void FinishScan();
		// Scan once a scan ended: the files that are not registered yet.
		void RegisterNewFiles(ScanImports imports);

		// Records what an engine-native asset references (BackgroundWork::FindNativeReferences) with the base (main thread).
		void ApplyNativeReferences(const NativeReferences& references);
		// Records the references of a source asset stored as-is that the editor has just written: `references` when the
		// caller knows them, else found in `data` (its new contents). Does nothing for imported assets. Main thread.
		void RefreshNativeReferences(AssetHandle handle, std::span<const uint8_t> data, const std::vector<AssetHandle>* references);
		// Finds the references of a source asset stored as-is that was added or changed on disk on an I/O job (reading the
		// file, and parsing it unless its record is current, takes long for large scenes); Update records them unless a later
		// search started meanwhile. Does nothing for imported assets. Main thread.
		void QueueNativeReferences(AssetHandle handle);
		// Cancels the source's search of what it references (and makes a result of it out of date). Requires m_SourceMutex.
		void StopReferenceSearch(SourceAsset& source);
		// Starts the searches whose documents have not changed for c_ReferenceSearchDelay (all: every one that waits).
		void StartDueReferenceSearches(bool all);
		// The stored form's file of an asset (the cache file, or the source of assets stored as-is): calls `read` with it under
		// the shared file lock, again at its new place when it moved meanwhile. False when the asset is unknown, its import
		// failed or `read` fails (outError says which).
		bool ReadStoredFile(const AssetMetadata& metadata, const std::function<bool(const std::filesystem::path& path)>& read, std::string* outError);

		// SetAssetReferences, keeping the index of referencers (GetReferencers) current. Main thread.
		void RecordReferences(AssetHandle handle, std::span<const AssetHandle> references, std::optional<AABB> bounds);
		// Drops what an asset that is unregistered references from the index of referencers.
		void ForgetReferences(AssetHandle handle);
		// The folder index: a source asset's place (path) is added or removed. Requires m_SourceMutex.
		void AddToFolderIndex(AssetHandle handle, const std::string& path);
		void RemoveFromFolderIndex(AssetHandle handle, const std::string& path);
		// Adds a folder and its parents to the index. Requires m_SourceMutex.
		void AddFolderLocked(const std::string& relativePath);
		// Walks the folders below an absolute directory into the index. Requires m_SourceMutex.
		void IndexFoldersBelowLocked(const std::filesystem::path& directory);
		void MarkChanged() { m_ChangeVersion.fetch_add(1, std::memory_order_acq_rel); }
		// Registers a file that the editor put into the asset directory (a restore, a copy) and takes its import from the cache
		// when it is current there, else queues it. Returns its handle (null when it is no asset).
		AssetHandle RegisterAddedFile(const std::filesystem::path& absolutePath, bool queueImport);
		// Submits the copy job of an import of external files. False (outError says why) when the job cannot be queued.
		bool StartExternalCopy(ExternalImport& import, std::string* outError);
		// Starts the copy of the first import that waits for one, unless a copy runs; an import whose copy cannot start ends
		// with the error.
		void StartNextExternalCopy();
		// Advances the imports of external files (ImportExternal): starts waiting copies, registers what a finished copy
		// brought, and ends imports whose assets are imported.
		void UpdateExternalImports();
		void FinishExternalImport(ExternalImport& import);
		// Removes what an item copied (it was never the user's project: permanently), unregistering its assets.
		void RollBackExternalFiles(const std::vector<std::string>& files, const std::vector<AssetHandle>& assets);
	private:
		EditorAssetManagerSpecification m_Specification;
		FileWatcher m_Watcher;

		mutable std::mutex m_SourceMutex;
		std::unordered_map<AssetHandle, SourceAsset> m_Sources;      // Top-level assets
		std::unordered_map<std::string, AssetHandle> m_SourcesByPath; // Relative path -> handle
		// The state (size and time) in which ApplyCompanionWrite or a move left the companions it imported, by relative path: the
		// file watcher's report of the same write is no news.
		std::unordered_map<std::string, std::pair<uint64_t, int64_t>> m_AppliedCompanions;
		std::unordered_map<std::string, std::vector<AssetHandle>> m_DependentsByPath; // Dependency key -> importing sources
		uint32_t m_SourcesImporting = 0;                              // Sources with an ImportJob; guarded by m_SourceMutex

		// The file lock, the background jobs and their results, shared with the jobs. Lock order: m_SourceMutex before the
		// work's file lock and before its job lock.
		Ref<BackgroundWork> m_Work;
		bool m_Closed = false; // Close was called: no background work starts (main thread)

		// Failures of imports nobody waited for, not taken yet (TakeImportFailures): the latest ones, and how many (main thread).
		std::deque<AssetImportFailure> m_ImportFailures;
		uint64_t m_ImportFailureCount = 0;

		mutable std::atomic<uint64_t> m_PackPlans = 0; // PlanAssetPack calls (GetPackPlanCount)

		// Folder index (GetFolders, GetAssetsInFolder); guarded by m_SourceMutex.
		std::set<std::string> m_Folders; // Every indexed folder, relative, without the root
		std::unordered_map<std::string, std::unordered_set<AssetHandle>> m_SourcesByFolder; // Folder ("" root) -> sources directly in it
		std::atomic<uint64_t> m_ChangeVersion = 1;

		// What every asset references as recorded, and the inverse (GetReferencers); guarded by m_ReferenceMutex.
		mutable std::mutex m_ReferenceMutex;
		std::unordered_map<AssetHandle, std::vector<AssetHandle>> m_RecordedReferences;
		std::unordered_map<AssetHandle, std::unordered_set<AssetHandle>> m_Referencers;

		std::vector<Ref<ExternalImport>> m_ExternalImports; // Not finished (main thread)

		// Searches of what documents reference that wait for their document to settle, by when they start (main thread), and
		// how many started.
		std::unordered_map<AssetHandle, std::chrono::steady_clock::time_point> m_SearchesDue;
		std::atomic<uint64_t> m_ReferenceSearches = 0;

		// The scan in progress (BeginScan), and whether one ran (main thread).
		Scope<ScanState> m_Scan;
		bool m_Scanned = false;
		AssetRegistrationOptions m_RegistrationOptions;

		// New native assets reserved for background saves (ReserveNativeAsset); guarded by m_SourceMutex.
		struct Reservation
		{
			std::string Path;
			AssetType Type = AssetType::None;
		};
		std::unordered_map<AssetHandle, Reservation> m_Reservations;
		std::unordered_map<std::string, AssetHandle> m_ReservedPaths;
	};

	class EditorAssetManager::DocumentWriteClaim
	{
	public:
		~DocumentWriteClaim();

		DocumentWriteClaim(const DocumentWriteClaim&) = delete;
		DocumentWriteClaim& operator=(const DocumentWriteClaim&) = delete;

		AssetHandle GetAsset() const { return m_Asset; }
		AssetType GetType() const { return m_Type; }
		const std::string& GetPath() const { return m_Path; } // Relative to the asset directory
		const std::filesystem::path& GetAbsolutePath() const { return m_AbsolutePath; }
		// A reserved asset that the write creates (with its .meta).
		bool IsNewAsset() const { return m_New; }

		// On the writing job, once the document's bytes are written: replaces the asset's file with the finished temporary file
		// (a new asset gets its .meta first, and is refused when a file is at its place by now: nothing is overwritten) under
		// the manager's exclusive file lock, then writes its import record (the file's size and time, `contentHash`: FNV-1a
		// of its bytes, and `references`). Fills outWritten for PublishWrittenDocument, but for its Claim, which is the
		// caller's to set. False, with the reason, when the file could not be replaced (the asset is then as it was).
		bool Commit(AtomicFileWriter& file, uint64_t contentHash, std::vector<AssetHandle> references, WrittenDocument& outWritten,
			std::string* outError = nullptr);
		// The watcher sees the path again (the claim's destructor does it too).
		void Release();
	private:
		friend class EditorAssetManager;
		DocumentWriteClaim() = default;

		Ref<BackgroundWork> m_Work;
		AssetHandle m_Asset = UUID::Null();
		AssetType m_Type = AssetType::None;
		std::string m_Path;
		std::filesystem::path m_AbsolutePath;
		bool m_New = false;
		std::string m_MetaText; // New assets: the .meta to write
		bool m_Released = false;
	};

	using DocumentWriteClaim = EditorAssetManager::DocumentWriteClaim;

	// What a background write of a native asset wrote (DocumentWriteClaim::Commit), for EditorAssetManager::PublishWrittenDocument.
	struct WrittenDocument
	{
		Ref<DocumentWriteClaim> Claim;
		uint64_t Size = 0;
		int64_t Time = 0;
		std::vector<AssetHandle> References;
		bool Reload = false; // Loaded copies take the written version
	};

}
