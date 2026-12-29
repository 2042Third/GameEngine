#include "Editor/GameExport.h"

#include "Editor/AssetEdit.h"
#include "Editor/DesktopEntry.h"
#include "Editor/EditorContext.h"
#include "Editor/GameIcon.h"
#include "Editor/PEResources.h"

#include <Strata/Asset/Asset.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Platform.h>
#include <Strata/Core/Profiling.h>
#include <Strata/Core/ProjectSettings.h>
#include <Strata/Core/SettingsRegistry.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Scene/Scene.h>
#include <Strata/World/WorldAsset.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <unordered_map>

namespace Strata
{

	namespace
	{

		constexpr const char* c_NoticesFile = "ThirdPartyNotices.md";

		// A name usable as a file name on every platform: letters, digits, spaces, '-' and '_'.
		std::string ToFileName(const std::string& name)
		{
			std::string result;
			for (char character : name)
			{
				// Letters beyond ASCII (bytes of their UTF-8 form) stay: a game called "Caf\xC3\xA9" exports as that.
				const unsigned char byte = static_cast<unsigned char>(character);
				result += byte >= 0x80 || std::isalnum(byte) || character == ' ' || character == '-' || character == '_' ? character : '_';
			}
			while (!result.empty() && (result.back() == ' ' || result.back() == '.'))
				result.pop_back();
			return result.empty() ? std::string("Game") : result;
		}

		// True if an entity snapshot ({"Entities": [...]}) attaches at least one script.
		bool UsesScripts(const nlohmann::json& snapshot)
		{
			const nlohmann::json* entities = JsonUtils::Find(snapshot, "Entities");
			if (!entities || !entities->is_array())
				return false;
			for (const nlohmann::json& entity : *entities)
			{
				const nlohmann::json* components = JsonUtils::Find(entity, "Components");
				const nlohmann::json* script = components ? JsonUtils::Find(*components, "Script") : nullptr;
				const nlohmann::json* scripts = script ? JsonUtils::Find(*script, "Scripts") : nullptr;
				if (scripts && scripts->is_array() && !scripts->empty())
					return true;
			}
			return false;
		}

		// The first scene or prefab the pack holds that attaches scripts (empty when none does). The saved files are read, as
		// the export packs them (loaded copies may be older), through the manager: under its file lock, so a save of the same
		// document meanwhile still replaces its file. Any thread.
		std::string FindAssetUsingScripts(EditorAssetManager& assets, const AssetPackBuildPlan& plan)
		{
			std::vector<uint8_t> bytes;
			for (const AssetPackSource& source : plan.Assets)
			{
				const AssetMetadata& metadata = source.Metadata;
				const char* documentKey = metadata.Type == AssetType::Scene ? "Scene" : metadata.Type == AssetType::Prefab ? "Prefab" : nullptr;
				if (!documentKey || metadata.IsSubAsset())
					continue;
				bytes.clear();
				const std::optional<std::string> text = assets.ReadStoredData(metadata.Handle, bytes) ? std::optional<std::string>(std::string(bytes.begin(), bytes.end()))
					: std::nullopt;
				const std::optional<nlohmann::json> document = text ? JsonUtils::Parse(*text) : std::nullopt;
				const nlohmann::json* content = document ? JsonUtils::Find(*document, documentKey) : nullptr;
				if (content && UsesScripts(*content))
					return metadata.Path;
			}
			return {};
		}

		// A file the export could not write, with what may be the cause on Windows: a path over its classic length limit.
		std::string DescribeWriteFailure(std::string_view what, const std::filesystem::path& path)
		{
			std::string message = fmt::format("Could not write {} '{}'", what, FileSystem::ToUTF8(path));
#if defined(ST_PLATFORM_WINDOWS)
			constexpr size_t c_ClassicMaxPath = 259;
			if (path.native().size() > c_ClassicMaxPath)
			{
				message += fmt::format(" (its path has {} characters: Windows refuses paths over {} unless long paths are enabled; choose a shorter "
					"directory)", path.native().size(), c_ClassicMaxPath);
			}
#endif
			return message;
		}

		// What a pack of the project holds: the scenes' assets, what Export.AlwaysInclude names, the loading scene and what the
		// settings name. Nothing, with the reason, when a setting names an asset the project lacks.
		std::optional<AssetPackBuildOptions> MakePackOptions(const Project& project, const EditorAssetManager& assets, const SettingsRegistry& registry,
			AssetHandle startScene, bool prune, std::string* outError)
		{
			AssetPackBuildOptions options;
			options.StartScene = startScene;
			options.Prune = prune;
			options.AlwaysInclude = project.GetConfig().Export.AlwaysInclude;
			if (const std::optional<AssetMetadata> loadingScene = assets.GetMetadata(project.GetConfig().Export.LoadingScene))
				options.AlwaysInclude.push_back(loadingScene->Path);
			// What the settings name is used by the game as the scenes' assets are: a pruned pack keeps it with what it uses
			// (built-in assets come with every game).
			for (const UUID handle : project.GetSettings().GetReferences(registry))
			{
				if (IsBuiltinAssetHandle(handle))
					continue;
				const std::optional<AssetMetadata> metadata = assets.GetMetadata(handle);
				if (!metadata)
				{
					if (outError)
					{
						*outError = fmt::format("The project's settings name the asset {}, which is not in the project: set them again (project.setSettings) "
							"before exporting", handle.ToString());
					}
					return std::nullopt;
				}
				options.AlwaysInclude.push_back(metadata->Path);
			}
			return options;
		}

	}

	const char* GameExportStateToString(GameExportState state)
	{
		switch (state)
		{
			case GameExportState::WaitingForImports: return "WaitingForImports";
			case GameExportState::CookingWorlds:     return "CookingWorlds";
			case GameExportState::Packing:           return "Packing";
			case GameExportState::Copying:           return "Copying";
			case GameExportState::Succeeded:         return "Succeeded";
			case GameExportState::Failed:            return "Failed";
			case GameExportState::Cancelled:         return "Cancelled";
		}
		return "Unknown";
	}

	std::string GetExecutableFileName(const std::string& name)
	{
#if defined(ST_PLATFORM_WINDOWS)
		return name + ".exe";
#else
		return name;
#endif
	}

	std::optional<GameExportSavings> FindExportSavings(const EditorContext& context, std::string* outError)
	{
		ST_PROFILE_FUNCTION();
		const EditorAssetManager* assets = context.GetAssetManager();
		if (!assets || !context.GetProject())
		{
			if (outError)
				*outError = "No project is open";
			return std::nullopt;
		}
		const Project& project = *context.GetProject();
		const std::optional<AssetPackBuildOptions> options = MakePackOptions(project, *assets, context.GetSettingsRegistry(), project.GetConfig().StartScene, true, outError);
		AssetPackBuildPlan plan;
		if (!options || !assets->PlanAssetPack(*options, plan, outError))
			return std::nullopt;
		GameExportSavings savings;
		savings.UnusedAssets = plan.Excluded.size();
		savings.Assets = plan.Assets.size() + plan.Excluded.size();
		for (const AssetPackSource& source : plan.Assets)
			savings.Bytes += source.Metadata.StoredSize;
		for (const AssetMetadata& unused : plan.Excluded)
			savings.UnusedBytes += unused.StoredSize;
		savings.Bytes += savings.UnusedBytes;
		return savings;
	}

	std::optional<std::string> CheckExportDirectory(const std::filesystem::path& directory, const std::filesystem::path& projectDirectory)
	{
		const std::string text = FileSystem::ToUTF8(directory);
		if (text.empty())
			return "Choose the directory to export the game to";
		// "\\server\share", "//server" and the "\\?\" and "\\.\" device namespaces all start with two separators. Refused on
		// every system alike (POSIX leaves the meaning of two leading slashes to the system). The native string, as given:
		// libstdc++'s generic form, which `text` is, collapses the two slashes into one.
		const std::filesystem::path::string_type& native = directory.native();
		auto isSeparator = [](std::filesystem::path::value_type character) { return character == '/' || character == '\\'; };
		if (native.size() >= 2 && isSeparator(native[0]) && isSeparator(native[1]))
			return fmt::format("'{}' is a network or device path: export to a folder on a local drive", text);
		if (!directory.is_absolute())
			return fmt::format("The export directory must be an absolute path, such as {} (got '{}')",
				FileSystem::ToUTF8(projectDirectory.parent_path() / (FileSystem::ToUTF8(projectDirectory.filename()) + " Build")), text);
		// Windows opens devices for these names in any folder and with any extension.
		for (const std::filesystem::path& part : directory.relative_path())
		{
			std::string name = StringUtils::ToLower(FileSystem::ToUTF8(part));
			name = name.substr(0, name.find('.'));
			const bool numbered = name.size() == 4 && (name.starts_with("com") || name.starts_with("lpt")) && name[3] >= '0' && name[3] <= '9';
			if (name == "con" || name == "prn" || name == "aux" || name == "nul" || name == "conin$" || name == "conout$" || numbered)
				return fmt::format("'{}' in '{}' is a reserved device name on Windows: choose another folder name", FileSystem::ToUTF8(part), text);
		}
		if (FileSystem::IsInside(directory, projectDirectory))
		{
			return fmt::format("'{}' lies inside the project directory '{}': export outside the project (the export would become part of the "
				"project)", text, FileSystem::ToUTF8(projectDirectory));
		}
		std::error_code error;
		const std::filesystem::file_status status = std::filesystem::status(directory, error);
		if (!error && std::filesystem::exists(status) && !std::filesystem::is_directory(status))
			return fmt::format("'{}' is a file, not a directory: choose a directory to export into", text);
		return std::nullopt;
	}

	std::optional<std::string> GameExport::Check(const EditorContext& context, const GameExportOptions& options)
	{
		if (!context.GetAssetManager())
			return "No project is open";
		if (context.IsPlaying())
			return "Stop playing before exporting";
		// A save in flight of the scene as it is now counts as saved: the export plans once it is written, and fails if it fails.
		if (context.IsSceneModified() && context.FindSaveOfCurrentState() == 0)
		{
			return context.IsEditingPrefab() ? "The prefab being edited has unsaved changes; save it first (the export uses the saved files)"
				: "The open scene has unsaved changes; save it first (the export uses the saved files)";
		}
		if (context.IsParkedSceneModified())
		{
			return fmt::format("The scene '{}', parked behind the prefab edited in prefab edit mode, has unsaved changes; go back (prefab.endEdit) "
				"and save it first (the export uses the saved files)", context.GetParkedScene()->GetName());
		}
		return CheckExportDirectory(options.Directory, context.GetProject()->GetProjectDirectory());
	}

	Ref<GameExport> GameExport::Start(EditorContext& context, const GameExportOptions& options, std::string* outError)
	{
		auto fail = [outError](std::string message) -> Ref<GameExport>
		{
			if (outError)
				*outError = std::move(message);
			return nullptr;
		};

		if (std::optional<std::string> problem = Check(context, options))
			return fail(std::move(*problem));
		EditorAssetManager* assets = context.GetAssetManager();
		const uint64_t awaitedSave = context.IsSceneModified() ? context.FindSaveOfCurrentState() : 0;
		const Project& project = *context.GetProject();

		AssetHandle startScene = project.GetConfig().StartScene;
		if (!startScene.IsValid())
			startScene = context.IsEditingPrefab() ? context.GetParkedSceneHandle() : context.GetSceneHandle();
		if (!startScene.IsValid() || assets->GetAssetType(startScene) != AssetType::Scene)
			return fail("The project has no start scene: save the scene and set it with project.setStartScene");

		std::filesystem::path runtime = options.RuntimeExecutable;
		if (options.IncludeRuntime)
		{
			if (runtime.empty())
				runtime = Platform::GetExecutableDirectory() / GetExecutableFileName("StrataRuntime");
			if (!FileSystem::IsRegularFile(runtime))
				return fail(fmt::format("The runtime executable '{}' is missing (build the StrataRuntime target)", FileSystem::ToUTF8(runtime)));
			if (!FileSystem::IsRegularFile(runtime.parent_path() / c_NoticesFile))
				return fail(fmt::format("'{}' is missing next to the runtime; games must ship the third-party notices", c_NoticesFile));
		}

		// The game runs the scripts the editor runs: the loaded module, exactly as it was loaded. Without one, the I/O job
		// checks that no packed scene or prefab uses scripts (reading them could take frames).
		ScriptModuleFile scriptModule;
		std::string scriptError;
		if (!context.ReadRunningScriptModule(scriptModule, &scriptError))
			return fail(scriptError);

		// The scene the game plays while its start scene loads (optional); a pruned pack keeps it with what it uses.
		const AssetHandle loadingScene = project.GetConfig().Export.LoadingScene;
		std::optional<AssetMetadata> loadingSceneMetadata;
		if (loadingScene.IsValid())
		{
			loadingSceneMetadata = assets->GetMetadata(loadingScene);
			if (!loadingSceneMetadata || loadingSceneMetadata->Type != AssetType::Scene)
			{
				return fail(fmt::format("The project's loading scene {} is not a scene asset of the project; set another or none with "
					"project.setExportSettings", loadingScene.ToString()));
			}
			// The game would start the scene twice: as the loading scene, and again once it loaded as the start scene.
			if (loadingScene == startScene)
			{
				return fail(fmt::format("The project's loading scene is its start scene '{}': the loading scene plays while the start scene loads, so "
					"set another or none with project.setExportSettings", loadingSceneMetadata->Path));
			}
		}

		// The project's settings travel in the manifest (games read no project file). A section a registered module claims must
		// be valid, or the game would refuse to start; sections no module of this build claims go as they are stored.
		const SettingsRegistry& registry = context.GetSettingsRegistry();
		ProjectSettingsValues settings = project.GetSettings();
		if (const std::vector<SettingsProblem> problems = settings.Validate(registry); !problems.empty())
		{
			return fail(fmt::format("The project's settings section '{}' is invalid ({}): set it again or reset it before exporting",
				problems.front().Section, problems.front().Message));
		}

		// The game's icon is made from its texture's image, which need not be in the pack: the export writes it next to the
		// manifest. A texture that can no longer be the icon (moved into a model, another format) fails now.
		std::filesystem::path iconSource;
		const ProjectGameInfo& game = project.GetConfig().Game;
		// A game without a title shows the project's name, which the runtime checks as a title.
		const std::string title = game.Title.empty() ? project.GetConfig().Name : game.Title;
		if (std::optional<std::string> problem = ProjectGameInfo::ValidateText(title))
			return fail(fmt::format("The game's title '{}' cannot be used: {}; set one with project.setGameInfo", StringUtils::MakeValidUTF8(title), *problem));
		if (game.Icon.IsValid())
		{
			std::string iconError;
			std::optional<std::filesystem::path> source = GameIcon::FindSource(*assets, game.Icon, &iconError);
			if (!source)
				return fail(fmt::format("The game's icon cannot be used: {}; set another or none with project.setGameInfo", iconError));
			iconSource = std::move(*source);
		}

		std::string packError;
		std::optional<AssetPackBuildOptions> planned = MakePackOptions(project, *assets, registry, startScene, options.Prune, &packError);
		if (!planned)
			return fail(std::move(packError));
		AssetPackBuildOptions packOptions = std::move(*planned);
		if (options.Prune)
		{
			// What AlwaysInclude names is checked now, without planning: the plan that is packed is made once, when imports
			// are done.
			std::string includeError;
			if (!assets->CheckAlwaysInclude(packOptions.AlwaysInclude, &includeError))
				return fail(includeError);
		}

		if (!FileSystem::CreateDirectories(options.Directory))
			return fail(fmt::format("Could not create the export directory '{}': check that it lies on a writable drive", FileSystem::ToUTF8(options.Directory)));

		Ref<GameExport> exporter(new GameExport());
		exporter->m_Options = options;
		exporter->m_Assets = std::static_pointer_cast<EditorAssetManager>(assets->shared_from_this());
		exporter->m_WorldCookCache = context.GetWorldCookCache();
		exporter->m_Saver = &context.GetDocumentSaver();
		exporter->m_AwaitedSave = awaitedSave;
		exporter->m_PackOptions = std::move(packOptions);
		exporter->m_FileName = ToFileName(project.GetConfig().Name);
		exporter->m_Runtime = runtime;
		exporter->m_ScriptModulePath = scriptModule.Path;
		exporter->m_ScriptModuleBytes = std::move(scriptModule.Bytes);
		exporter->m_IconSource = iconSource;
		// The name keys the game's save and log directories; the title is what it shows.
		exporter->m_Manifest.Name = project.GetConfig().Name;
		exporter->m_Manifest.Title = title;
		exporter->m_Manifest.Version = game.Version;
		exporter->m_Manifest.Company = game.Company;
		exporter->m_Manifest.Copyright = game.Copyright;
		if (!iconSource.empty())
			exporter->m_Manifest.Icon = exporter->m_FileName + ".png";
		exporter->m_Manifest.AssetPack = exporter->m_FileName + ".stpak";
		exporter->m_Manifest.StartScene = startScene;
		exporter->m_Manifest.LoadingScene = loadingScene;
		if (!scriptModule.Path.empty())
			exporter->m_Manifest.ScriptModule = FileSystem::ToUTF8(scriptModule.Path.filename());
		exporter->m_Manifest.WindowWidth = options.WindowWidth;
		exporter->m_Manifest.WindowHeight = options.WindowHeight;
		exporter->m_Manifest.Fullscreen = options.Fullscreen;
		exporter->m_Manifest.Settings = std::move(settings);
		exporter->m_StartTime = std::chrono::steady_clock::now();
		exporter->m_Shared = CreateRef<Shared>();
		ST_INFO("Exporting '{}' to {}", project.GetConfig().Name, FileSystem::ToUTF8(options.Directory));
		return exporter;
	}

	GameExport::~GameExport()
	{
		// The I/O job reads from the asset manager this export keeps: it ends first.
		if (m_Shared)
			m_Shared->Cancel = true;
		if (m_DocumentScanJob.IsValid())
			m_DocumentScanJob.Wait();
		if (m_Job.IsValid())
			m_Job.Wait();
	}

	void GameExport::Update()
	{
		if (m_Collected)
			return;
		if (m_Shared->State == GameExportState::WaitingForImports)
		{
			if (m_Shared->Cancel)
			{
				{
					std::scoped_lock<std::mutex> lock(m_Shared->Mutex);
					m_Shared->Ended = true;
					m_Shared->Outcome = GameExportState::Cancelled;
					m_Shared->Error = "The export was cancelled";
				}
				Collect();
				return;
			}
			// Finished imports are applied by the asset manager's update, which runs every frame.
			if (m_Assets->HasPendingImports() || (m_Saver && m_Saver->IsBusy()))
				return;
			if (m_AwaitedSave != 0)
			{
				// Kept statuses outlast the saves an export waits for, unless dozens more ended meanwhile: then it is unknown.
				const std::optional<DocumentSaveStatus> save = m_Saver->GetStatus(m_AwaitedSave);
				if (!save || save->State != DocumentSaveState::Done)
				{
					{
						std::scoped_lock<std::mutex> lock(m_Shared->Mutex);
						m_Shared->Ended = true;
						m_Shared->Outcome = GameExportState::Failed;
						m_Shared->Error = fmt::format("The scene's save failed, so the export would hold the file from before it ({})",
							save ? save->Error : std::string("its outcome is no longer known"));
					}
					Collect();
					return;
				}
				m_AwaitedSave = 0;
			}
			// Searches of what documents reference are no imports: those that have not run yet are done here, by a job.
			if (!m_DocumentsScanned && !m_DocumentScan)
			{
				std::vector<AssetHandle> documents = m_Assets->GetPendingReferenceSearches();
				if (documents.empty())
				{
					m_DocumentsScanned = true;
				}
				else
				{
					m_DocumentScan = CreateRef<DocumentScan>();
					m_DocumentScan->Documents = std::move(documents);
					m_DocumentScanJob = JobSystem::SubmitIO([scan = m_DocumentScan, assets = m_Assets, shared = m_Shared]()
					{
						scan->References.resize(scan->Documents.size());
						for (size_t index = 0; index < scan->Documents.size() && !shared->Cancel; index++)
							scan->References[index] = assets->FindDocumentReferences(scan->Documents[index]);
						scan->Done.store(true, std::memory_order_release);
					});
				}
			}
			if (m_DocumentScan)
			{
				if (!m_DocumentScan->Done.load(std::memory_order_acquire))
					return;
				for (size_t index = 0; index < m_DocumentScan->Documents.size(); index++)
				{
					if (m_DocumentScan->References[index])
						m_Assets->RecordScannedReferences(m_DocumentScan->Documents[index], *m_DocumentScan->References[index]);
				}
				m_DocumentScan.reset();
				m_DocumentsScanned = true;
			}
			if (BeginCooking())
				return;
			Begin();
		}
		if (m_Shared->State == GameExportState::CookingWorlds)
		{
			if (m_Shared->Cancel)
			{
				m_Cooks.clear();
				{
					std::scoped_lock<std::mutex> lock(m_Shared->Mutex);
					m_Shared->Ended = true;
					m_Shared->Outcome = GameExportState::Cancelled;
					m_Shared->Error = "The export was cancelled";
				}
				Collect();
				return;
			}
			for (const Scope<WorldCook>& cook : m_Cooks)
			{
				if (!cook->Poll())
					return;
			}
			// A world's save writes its World document after its cells: the cooked documents wait for it. A cook whose world's
			// document was written meanwhile starts again from it, as its own document would undo that write (the cells a save
			// listed); it reads only the cells whose files changed since.
			if (m_Saver && m_Saver->IsBusy())
				return;
			bool restarted = false;
			for (Scope<WorldCook>& cook : m_Cooks)
			{
				if (!cook->Succeeded() || cook->IsSourceCurrent())
					continue;
				const AssetHandle world = cook->GetWorld();
				std::string error;
				cook = WorldCook::Start(m_Assets, world, m_WorldCookCache, &error);
				if (!cook)
				{
					m_Cooks.clear();
					{
						std::scoped_lock<std::mutex> lock(m_Shared->Mutex);
						m_Shared->Ended = true;
						m_Shared->Outcome = GameExportState::Failed;
						m_Shared->Error = fmt::format("The world {} cannot be cooked: {}", world.ToString(), error);
					}
					Collect();
					return;
				}
				restarted = true;
			}
			if (restarted)
				return;
			if (FinishCooking())
				Begin();
		}
		Collect();
	}

	bool GameExport::BeginCooking()
	{
		// Every world of the project, as cooks read only cells whose files changed since its index: a world cooked already
		// costs a look at its cells' stamps.
		for (const AssetMetadata& metadata : m_Assets->GetAllMetadata())
		{
			if (metadata.Type != AssetType::World || metadata.IsSubAsset())
				continue;
			std::string error;
			Scope<WorldCook> cook = WorldCook::Start(m_Assets, metadata.Handle, m_WorldCookCache, &error);
			if (!cook)
			{
				std::scoped_lock<std::mutex> lock(m_Shared->Mutex);
				m_Shared->Ended = true;
				m_Shared->Outcome = GameExportState::Failed;
				m_Shared->Error = fmt::format("The world '{}' cannot be cooked: {}", metadata.Path, error);
				m_Shared->State = GameExportState::CookingWorlds;
				return true;
			}
			m_Cooks.push_back(std::move(cook));
		}
		if (m_Cooks.empty())
			return false;
		m_Shared->State = GameExportState::CookingWorlds;
		return true;
	}

	bool GameExport::FinishCooking()
	{
		auto fail = [this](std::string message)
		{
			std::scoped_lock<std::mutex> lock(m_Shared->Mutex);
			m_Shared->Ended = true;
			m_Shared->Outcome = GameExportState::Failed;
			m_Shared->Error = std::move(message);
			return false;
		};
		for (const Scope<WorldCook>& cook : m_Cooks)
		{
			const std::optional<AssetMetadata> metadata = m_Assets->GetMetadata(cook->GetWorld());
			const std::string path = metadata ? metadata->Path : cook->GetWorld().ToString();
			if (!cook->Succeeded())
				return fail(fmt::format("The world '{}' cannot be cooked: {}", path, cook->GetError()));
			// The index is derived data, like an import's result: written into the document without an undo step, and only
			// when it changed. The file is read and written in the frame (the forms without a context): this runs once the
			// DocumentSaver is idle (IsBusy is checked in the same call), so no save in flight holds a newer document.
			std::vector<uint8_t> before;
			std::string error;
			if (!AssetEdit::ReadDocument(*m_Assets, cook->GetWorld(), before, &error))
				return fail(fmt::format("The world '{}' cannot be read: {}", path, error));
			const std::string text = JsonUtils::Dump(WorldAsset::ToDocument(cook->GetCookedData()), 1, '\t') + "\n";
			const std::vector<uint8_t> after(text.begin(), text.end());
			if (before != after && !AssetEdit::ApplyDocument(*m_Assets, cook->GetWorld(), after, &error))
				return fail(fmt::format("The cooked index of the world '{}' cannot be written: {}", path, error));
			if (const AssetHandle persistent = cook->GetCookedData().PersistentScene; persistent.IsValid())
			{
				uint32_t& capacity = m_WorldCapacities[persistent];
				capacity = std::max(capacity, cook->GetReport().RecommendedMaxBodies);
			}
		}
		m_Cooks.clear();
		return true;
	}

	void GameExport::Begin()
	{
		AssetPackBuildPlan plan;
		std::string error;
		if (!m_Assets->PlanAssetPack(m_PackOptions, plan, &error))
		{
			std::scoped_lock<std::mutex> lock(m_Shared->Mutex);
			m_Shared->Ended = true;
			m_Shared->Outcome = GameExportState::Failed;
			m_Shared->Error = std::move(error);
			return;
		}

		// Progress in bytes: the stored forms the pack writer reads (as it weighs them), then the files the export copies.
		uint64_t packBytes = 0;
		for (const AssetPackSource& source : plan.Assets)
			packBytes += std::max<uint64_t>(source.Metadata.StoredSize, 1);
		uint64_t copyBytes = m_ScriptModuleBytes.size();
		if (m_Options.IncludeRuntime)
			copyBytes += FileSystem::GetFileSize(m_Runtime).value_or(0);
		m_AssetCount = static_cast<uint32_t>(plan.Assets.size());
		m_Shared->TotalBytes = std::max<uint64_t>(packBytes + copyBytes, 1);
		m_Shared->State = GameExportState::Packing;

		// Everything the job uses is its own (or, for the asset manager, kept alive by this export until the job ended).
		struct JobData
		{
			AssetPackBuildPlan Plan;
			GameExportOptions Options;
			GameManifest Manifest;
			std::string FileName;
			std::filesystem::path Runtime;
			std::filesystem::path ScriptModulePath;
			std::vector<uint8_t> ScriptModuleBytes;
			std::filesystem::path IconSource;
			uint64_t PackBytes = 0;
			std::unordered_map<AssetHandle, uint32_t> WorldCapacities;
		};
		Ref<JobData> data = CreateRef<JobData>(JobData { std::move(plan), m_Options, m_Manifest, m_FileName, m_Runtime, m_ScriptModulePath,
			std::move(m_ScriptModuleBytes), m_IconSource, packBytes, m_WorldCapacities });
		Ref<Shared> shared = m_Shared;
		EditorAssetManager* assets = m_Assets.get();

		auto job = [data, shared, assets]()
		{
			auto end = [&shared](GameExportState outcome, std::string error, GameExportResult result = {})
			{
				std::scoped_lock<std::mutex> lock(shared->Mutex);
				shared->Ended = true;
				shared->Outcome = outcome;
				shared->Error = std::move(error);
				shared->Result = std::move(result);
			};
			auto cancelled = [&shared]() { return shared->Cancel.load(); };

			try
			{
				const GameExportOptions& options = data->Options;
				if (data->ScriptModulePath.empty())
				{
					const std::string user = FindAssetUsingScripts(*assets, data->Plan);
					if (!user.empty())
					{
						return end(GameExportState::Failed, fmt::format("'{}' uses scripts, and the project's are not built: build them first "
							"(Scripts > Build Scripts; script.build), or load the module they were built into (script.reload)", user));
					}
				}
				GameExportResult result;
				// The icon first: an image that does not decode fails the export before the pack is written.
				std::optional<GameIcon::Images> icon;
				std::optional<std::vector<uint8_t>> iconPNG;
				if (!data->IconSource.empty())
				{
					std::string iconError;
					icon = GameIcon::ConvertFile(data->IconSource, &iconError);
					if (icon)
						iconPNG = GameIcon::EncodePNG(icon->GetLargest(), &iconError);
					if (!iconPNG)
						return end(GameExportState::Failed, fmt::format("{} (set another icon or none with project.setGameInfo)", iconError));
					result.Warnings = icon->Warnings;
				}
#if defined(ST_PLATFORM_WINDOWS)
				// A Windows game shows its version and icon in Explorer, the taskbar and its window from its executable's
				// resources: the runtime is stamped in memory (Editor/PEResources) and written once at the end. Stamped before the
				// pack is written, so that a runtime the stamp refuses (signed, or laid out otherwise) fails the export before it
				// writes anything, rather than after the pack, next to an executable of an earlier export.
				std::optional<std::vector<uint8_t>> executable;
				if (options.IncludeRuntime)
				{
					const std::optional<std::vector<uint8_t>> runtime = FileSystem::ReadBytes(data->Runtime);
					if (!runtime)
						return end(GameExportState::Failed, fmt::format("Could not read the runtime '{}'", FileSystem::ToUTF8(data->Runtime)));
					PEResources::GameVersionInfo version;
					version.Title = data->Manifest.GetDisplayTitle();
					version.Version = data->Manifest.Version;
					version.Company = data->Manifest.Company;
					version.Copyright = data->Manifest.Copyright;
					version.InternalName = data->Manifest.Name;
					version.OriginalFilename = GetExecutableFileName(data->FileName);
					std::string stampError;
					executable = PEResources::StampGame(*runtime, version, icon ? &*icon : nullptr, &stampError);
					if (!executable)
					{
						return end(GameExportState::Failed, fmt::format("Could not write the game's version and icon into the runtime '{}': {}",
							FileSystem::ToUTF8(data->Runtime), stampError));
					}
				}
#endif
				result.AssetPack = options.Directory / FileSystem::FromUTF8(data->Manifest.AssetPack);
				AssetPackWriteOptions writeOptions;
				writeOptions.CookDocuments = options.CookDocuments;
				writeOptions.Cancel = &shared->Cancel;
				writeOptions.Progress = [&shared](uint64_t done, uint64_t) { shared->DoneBytes = done; };
				// A world's game never starts with less physics room than its cook found it needs: the packed persistent scene gets
				// the cooked capacity when it saved less (0, automatic, counts its own bodies only).
				if (!data->WorldCapacities.empty())
				{
					writeOptions.AdjustSceneSettings = [capacities = data->WorldCapacities](AssetHandle scene, SceneSettings& settings)
					{
						const auto found = capacities.find(scene);
						if (found != capacities.end() && settings.PhysicsCapacity.MaxBodies < found->second)
							settings.PhysicsCapacity.MaxBodies = found->second;
					};
				}
				std::string error;
				if (!assets->WriteAssetPack(result.AssetPack, data->Plan, writeOptions, &result.Pack, &error))
				{
					if (cancelled())
						end(GameExportState::Cancelled, "The export was cancelled");
					else
						end(GameExportState::Failed, fmt::format("Building the asset pack failed: {}", error));
					return;
				}
				result.AssetCount = data->Plan.Assets.size();
				result.ExcludedAssets = data->Plan.Excluded;
				shared->DoneBytes = data->PackBytes;
				shared->State = GameExportState::Copying;

				if (!data->ScriptModulePath.empty())
				{
					result.ScriptModule = options.Directory / data->ScriptModulePath.filename();
					if (!FileSystem::WriteBytes(result.ScriptModule, data->ScriptModuleBytes))
						return end(GameExportState::Failed, DescribeWriteFailure("the script module", result.ScriptModule));
					std::filesystem::path symbols = data->ScriptModulePath;
					symbols.replace_extension(".pdb");
					if (options.IncludeScriptSymbols && FileSystem::IsRegularFile(symbols) && !FileSystem::Copy(symbols, options.Directory / symbols.filename(), true))
						return end(GameExportState::Failed, fmt::format("Could not copy the script module's symbols '{}'", FileSystem::ToUTF8(symbols)));
					shared->DoneBytes += data->ScriptModuleBytes.size();
				}
				if (cancelled())
					return end(GameExportState::Cancelled, "The export was cancelled");

				if (iconPNG)
				{
					result.Icon = options.Directory / FileSystem::FromUTF8(data->Manifest.Icon);
					if (!FileSystem::WriteBytes(result.Icon, *iconPNG))
						return end(GameExportState::Failed, DescribeWriteFailure("the game's icon", result.Icon));
				}
				result.Manifest = options.Directory / FileSystem::FromUTF8(data->FileName + std::string(GameManifest::c_FileExtension));
				std::string manifestError;
				if (!data->Manifest.Save(result.Manifest, &manifestError))
					return end(GameExportState::Failed, DescribeWriteFailure("the game manifest", result.Manifest));

				if (options.IncludeRuntime)
				{
					result.Executable = options.Directory / FileSystem::FromUTF8(GetExecutableFileName(data->FileName));
#if defined(ST_PLATFORM_WINDOWS)
					// The runtime stamped before the pack (above).
					if (!FileSystem::WriteBytes(result.Executable, *executable))
					{
						return end(GameExportState::Failed, fmt::format("{} (is the game running from there? close it first)",
							DescribeWriteFailure("the game's executable", result.Executable)));
					}
#else
					if (!FileSystem::Copy(data->Runtime, result.Executable, true))
					{
						return end(GameExportState::Failed, fmt::format("{} from '{}' (is the game running from there? close it first)",
							DescribeWriteFailure("the runtime", result.Executable), FileSystem::ToUTF8(data->Runtime)));
					}
#endif
					if (!FileSystem::Copy(data->Runtime.parent_path() / c_NoticesFile, options.Directory / c_NoticesFile, true))
						return end(GameExportState::Failed, fmt::format("Could not copy '{}'", c_NoticesFile));
#if !defined(ST_PLATFORM_WINDOWS)
					std::error_code permissionError;
					std::filesystem::permissions(result.Executable, std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec
						| std::filesystem::perms::others_exec, std::filesystem::perm_options::add, permissionError);
#endif
#if defined(ST_PLATFORM_LINUX)
					// Linux desktops list applications by their desktop entries: one next to the game, for a person to install. Its
					// window class is the runtime's application id (GamePresentation: the executable's name).
					DesktopEntry entry;
					entry.Name = data->Manifest.GetDisplayTitle();
					entry.Executable = result.Executable;
					entry.Icon = result.Icon;
					entry.WindowClass = FileSystem::ToUTF8(result.Executable.stem());
					std::string entryError;
					if (const std::optional<std::string> text = entry.ToText(&entryError))
					{
						result.DesktopEntryFile = options.Directory / FileSystem::FromUTF8(data->FileName + ".desktop");
						if (!FileSystem::WriteText(result.DesktopEntryFile, *text))
							return end(GameExportState::Failed, DescribeWriteFailure("the desktop entry", result.DesktopEntryFile));
					}
					else
					{
						result.Warnings.push_back(fmt::format("No desktop entry was written: {}", entryError));
					}
#endif
				}
				shared->DoneBytes = shared->TotalBytes.load();
				end(GameExportState::Succeeded, {}, std::move(result));
			}
			catch (const std::exception& exception)
			{
				end(GameExportState::Failed, fmt::format("The export failed: {}", exception.what()));
			}
		};

		try
		{
			m_Job = JobSystem::SubmitIO(std::move(job), JobPriority::Normal);
		}
		catch (const std::exception& exception)
		{
			std::scoped_lock<std::mutex> lock(m_Shared->Mutex);
			m_Shared->Ended = true;
			m_Shared->Outcome = GameExportState::Failed;
			m_Shared->Error = fmt::format("Could not start the export: {}", exception.what());
		}
	}

	void GameExport::Collect()
	{
		{
			std::scoped_lock<std::mutex> lock(m_Shared->Mutex);
			if (!m_Shared->Ended)
				return;
			m_Result = std::move(m_Shared->Result);
			m_Error = m_Shared->Error;
			m_Shared->State = m_Shared->Outcome;
		}
		// The job ended: wait for its handle too, so that nothing of it runs any more.
		if (m_Job.IsValid())
			m_Job.Wait();
		m_Job = {};
		m_Collected = true;
		m_Assets.reset();
		m_Result.Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_StartTime).count();

		const GameExportState state = m_Shared->State;
		if (state == GameExportState::Succeeded)
		{
			ST_INFO("Exported '{}' to {} ({} assets, {:.1f} MB pack, {:.1f} s)", m_Manifest.Name, FileSystem::ToUTF8(m_Options.Directory), m_Result.AssetCount,
				static_cast<double>(m_Result.Pack.FileSize) / (1024.0 * 1024.0), m_Result.Seconds);
			for (const std::string& warning : m_Result.Warnings)
				ST_WARN("Exporting '{}': {}", m_Manifest.Name, warning);
		}
		else if (state == GameExportState::Failed)
		{
			ST_ERROR("Exporting '{}' failed: {}", m_Manifest.Name, m_Error);
		}
		else
		{
			ST_INFO("Exporting '{}' was cancelled", m_Manifest.Name);
		}
	}

	void GameExport::Cancel()
	{
		if (!m_Collected)
			m_Shared->Cancel = true;
	}

	void GameExport::Wait()
	{
		if (m_Collected)
			return;
		// A scan of documents stops at its next document once cancelled.
		if (m_DocumentScanJob.IsValid())
			m_DocumentScanJob.Wait();
		if (m_Job.IsValid())
			m_Job.Wait();
		else if ((m_Shared->State == GameExportState::WaitingForImports || m_Shared->State == GameExportState::CookingWorlds) && m_Shared->Cancel)
		{
			m_Cooks.clear();
			std::scoped_lock<std::mutex> lock(m_Shared->Mutex);
			m_Shared->Ended = true;
			m_Shared->Outcome = GameExportState::Cancelled;
			m_Shared->Error = "The export was cancelled";
		}
		Collect();
	}

	GameExportState GameExport::GetState() const
	{
		return m_Shared->State;
	}

	bool GameExport::IsFinished() const
	{
		return m_Collected;
	}

	float GameExport::GetProgress() const
	{
		if (m_Collected)
			return m_Shared->State == GameExportState::Succeeded ? 1.0f : 0.0f;
		const double done = static_cast<double>(m_Shared->DoneBytes.load());
		const double total = static_cast<double>(m_Shared->TotalBytes.load());
		return static_cast<float>(std::clamp(done / total, 0.0, 1.0));
	}

	std::string GameExport::GetStage() const
	{
		auto megabytes = [](uint64_t bytes) { return static_cast<double>(bytes) / (1024.0 * 1024.0); };
		switch (m_Shared->State.load())
		{
			case GameExportState::WaitingForImports:
				return "Waiting for asset imports to finish";
			case GameExportState::CookingWorlds:
				return fmt::format("Cooking {} {}", m_Cooks.size(), m_Cooks.size() == 1 ? "world" : "worlds");
			case GameExportState::Packing:
				return fmt::format("Packing {} {} ({:.0f} of {:.0f} MB)", m_AssetCount, m_AssetCount == 1 ? "asset" : "assets",
					megabytes(std::min(m_Shared->DoneBytes.load(), m_Shared->TotalBytes.load())), megabytes(m_Shared->TotalBytes.load()));
			case GameExportState::Copying:
				return "Writing the script module, the manifest and the runtime";
			case GameExportState::Succeeded:
				return fmt::format("Exported {} {} to {}", m_Result.AssetCount, m_Result.AssetCount == 1 ? "asset" : "assets", FileSystem::ToUTF8(m_Options.Directory));
			case GameExportState::Failed:
				return m_Error;
			case GameExportState::Cancelled:
				return "Cancelled";
		}
		return {};
	}

}
