#include "stpch.h"
#include "Strata/Runtime/GameRuntime.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Profiling.h"
#include "Strata/Core/SettingsRegistry.h"
#include "Strata/Input/InputActions.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Runtime/GameGraphicsService.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/Scene/SceneWorkBudget.h"

#include <algorithm>
#include <thread>
#include <utility>

namespace Strata
{

	namespace
	{

		std::string DescribeBudget(uint64_t bytes)
		{
			return bytes == AssetResidencyBudgets::c_Unlimited ? std::string("unlimited") : fmt::format("{} MB", bytes >> 20);
		}

		// The longest timestep the scene simulates in one update without dropping a fixed step (GameRuntimeOptions::
		// KeepEveryFixedStep). The scene's accumulator holds at most one step between updates and an update runs up to its
		// scene's most steps per update (Scene::GetMaxFixedSteps), dropping the backlog only when more than one step is left
		// after them: a scaled timestep of at most that many steps never leaves more.
		Timestep LimitToFixedSteps(const Scene& scene, Timestep timestep)
		{
			const float timeScale = scene.GetTimeScale();
			// Paused or stopped time runs no steps (and stepping a paused scene runs one per update): nothing to limit.
			if (timeScale <= 0.0f || scene.IsPaused())
				return timestep;
			const float maxSteps = static_cast<float>(scene.GetMaxFixedSteps());
			const float limit = maxSteps * scene.GetFixedTimestep() / timeScale;
			return Timestep(std::min(static_cast<float>(timestep), limit));
		}

		// The game's title from the manifest it runs with, which outlives it.
		class ManifestTitle final : public IGameTitle
		{
		public:
			explicit ManifestTitle(const GameManifest& manifest)
				: m_Manifest(manifest)
			{
			}

			std::string GetTitle() override { return m_Manifest.GetDisplayTitle(); }
		private:
			const GameManifest& m_Manifest;
		};

	}

	Scope<GameRuntime> GameRuntime::Create(const std::filesystem::path& manifestPath, std::string* outError, const GameRuntimeOptions& options)
	{
		std::optional<GameManifest> manifest = GameManifest::Load(manifestPath, outError);
		if (!manifest)
			return nullptr;

		Scope<GameRuntime> runtime(new GameRuntime());
		runtime->m_Opened = std::chrono::steady_clock::now();
		runtime->m_Manifest = std::move(*manifest);
		// The export validated the settings, so a section its module refuses is a damaged install, and the game must not run
		// with settings it cannot read (bindings that do nothing, layers that collide wrongly). Sections no registered module
		// claims are not provided.
		if (runtime->m_Manifest.Settings)
		{
			const SettingsRegistry& registry = options.Settings ? *options.Settings : SettingsRegistry::GetProcessRegistry();
			const std::vector<SettingsProblem> problems = runtime->m_Manifest.Settings->Validate(registry);
			if (!problems.empty())
			{
				if (outError)
					*outError = fmt::format("The game's settings section '{}' is invalid: {}", problems.front().Section, problems.front().Message);
				return nullptr;
			}
			runtime->m_SettingsProvider = CreateScope<EngineServices::ScopedProvider<IProjectSettings>>(*runtime->m_Manifest.Settings);
		}
		const std::filesystem::path packPath = manifestPath.parent_path() / FileSystem::FromUTF8(runtime->m_Manifest.AssetPack);
		runtime->m_AssetManager = RuntimeAssetManager::Create(packPath, outError);
		if (!runtime->m_AssetManager)
			return nullptr;
		// Patches replace the game's assets before anything loads; one that is missing or broken stops the game, which
		// would otherwise run with assets the patch was meant to replace.
		for (const std::string& patch : runtime->m_Manifest.PatchPacks)
		{
			std::string error;
			if (!runtime->m_AssetManager->Mount(manifestPath.parent_path() / FileSystem::FromUTF8(patch), &error))
			{
				if (outError)
					*outError = fmt::format("Mounting the patch pack '{}' failed: {}", patch, error);
				return nullptr;
			}
		}
		if (options.AssetBudgets)
			runtime->m_AssetManager->SetResidencyBudgets(*options.AssetBudgets);
		runtime->m_TimeDilation = options.TimeDilation;
		runtime->m_Interpolation = options.Interpolation;
		runtime->m_KeepEveryFixedStep = options.KeepEveryFixedStep;
		if (options.PrepareRenderScenes)
		{
			runtime->m_LoadOptions.Prepare = [prepareRenderer = options.PrepareRenderer](Scene& scene, SceneWorkBudget& budget)
			{
				// The renderer is asked in every call, so that it gets ready while the rest of the scene does; its answer counts
				// once it is about the whole scene.
				const bool complete = RenderScene::PrepareLoadedScene(scene, budget);
				return (!prepareRenderer || prepareRenderer(scene)) && complete;
			};
		}
		// Every scene the game loads will run: its systems prepare it (physics' bodies, a world's first cells), so that its
		// first frame builds nothing.
		runtime->m_LoadOptions.PrepareSystems = true;
		const AssetResidencyBudgets budgets = runtime->m_AssetManager->GetResidencyBudgets();
		ST_CORE_INFO("Asset budgets: GPU textures {}, GPU buffers {}, CPU {}", DescribeBudget(budgets.GpuTextures), DescribeBudget(budgets.GpuBuffers),
			DescribeBudget(budgets.Cpu));
		AssetManager::SetActive(runtime->m_AssetManager);

		// Scenes use the script engine that is active when they start; a game without scripts runs none, whatever the
		// host had active.
		runtime->m_PreviousScriptEngine = ScriptEngine::GetActive();
		if (!runtime->m_Manifest.ScriptModule.empty())
		{
			runtime->m_ScriptEngine = CreateRef<ScriptEngine>();
			const std::filesystem::path modulePath = manifestPath.parent_path() / FileSystem::FromUTF8(runtime->m_Manifest.ScriptModule);
			std::string error;
			if (!runtime->m_ScriptEngine->LoadModule(modulePath, &error))
			{
				if (outError)
					*outError = fmt::format("Loading the game's script module failed: {}", error);
				return nullptr; // The destructor deactivates the asset manager
			}
		}
		ScriptEngine::SetActive(runtime->m_ScriptEngine);
		// The game's save files, from its first script call on (OnCreate may load a save).
		runtime->m_Saves = options.SaveFilesDirectory.empty() ? SaveDirectory::ForGame(runtime->m_Manifest.Name) : CreateScope<SaveDirectory>(options.SaveFilesDirectory);
		runtime->m_SavesProvider = CreateScope<EngineServices::ScopedProvider<IGameSaves>>(*runtime->m_Saves);
		runtime->m_Title = CreateScope<ManifestTitle>(runtime->m_Manifest);
		runtime->m_TitleProvider = CreateScope<EngineServices::ScopedProvider<IGameTitle>>(*runtime->m_Title);
		// The bindings the players chose in an earlier session (InputActions::SaveBindings), with the manifest's actions.
		InputActions::ResetSession();
		InputActions::LoadBindings();
		// The graphics options the players chose in an earlier session over the manifest's Graphics Quality (a version-4
		// manifest has none: the section's default; where it leaves the preset at that, what suits the player's machine), and the
		// command line's preset over both: from the first script call and the first frame on.
		runtime->m_Graphics = CreateScope<GameGraphicsService>(runtime->m_Manifest.Settings ? &*runtime->m_Manifest.Settings : nullptr,
			runtime->m_Saves.get(), options.Settings);
		runtime->m_Graphics->SetCommandLinePreset(options.Quality);
		runtime->m_Graphics->SetPlayerHardware(options.Hardware);
		runtime->m_Graphics->LoadPlayerOptions();
		runtime->m_GraphicsProvider = CreateScope<EngineServices::ScopedProvider<IGameGraphics>>(*runtime->m_Graphics);

		// The loading scene first, so that it plays while the start scene loads (both load in the background).
		const AssetHandle loadingScene = runtime->m_Manifest.LoadingScene;
		if (loadingScene.IsValid())
		{
			if (runtime->m_AssetManager->GetAssetType(loadingScene) != AssetType::Scene)
			{
				if (outError)
					*outError = fmt::format("The loading scene {} is not a scene of the game", loadingScene.ToString());
				return nullptr; // The destructor deactivates the asset manager and the script engine
			}
			runtime->m_LoadingSceneLoad = CreateScope<PendingScene>();
			runtime->m_LoadingSceneLoad->Scene = loadingScene;
			runtime->m_LoadingSceneLoad->Request = SceneLoader::LoadAsync(loadingScene, runtime->m_LoadOptions);
		}
		if (!runtime->LoadScene(runtime->m_Manifest.StartScene, outError))
			return nullptr;
		std::string scripts;
		if (runtime->m_ScriptEngine)
		{
			const size_t classes = runtime->m_ScriptEngine->GetClasses().size();
			scripts = fmt::format(", {} script {}", classes, classes == 1 ? "class" : "classes");
		}
		const size_t assets = runtime->m_AssetManager->GetAllMetadata().size();
		ST_CORE_INFO("Opened '{}' ({} {}{}); its start scene is loading", runtime->m_Manifest.Name, assets, assets == 1 ? "asset" : "assets", scripts);
		return runtime;
	}

	GameRuntime::~GameRuntime()
	{
		// Loads under way stop before the asset manager goes.
		m_SceneLoad.reset();
		m_LoadingSceneLoad.reset();
		if (m_Scene && m_Scene->IsRunning())
			m_Scene->OnRuntimeStop();
		m_Scene.reset();
		if (ScriptEngine::GetActive() == m_ScriptEngine)
			ScriptEngine::SetActive(m_PreviousScriptEngine);
		m_ScriptEngine.reset();
		if (m_AssetManager && AssetManager::GetActive() == m_AssetManager)
			AssetManager::SetActive(nullptr);
		// The game's players' bindings, map enables and simulated actions end with it, and so do its graphics options (after
		// the scene stopped: its scripts' last calls may use them).
		InputActions::ResetSession();
		m_GraphicsProvider.reset();
		m_Graphics.reset();
	}

	bool GameRuntime::LoadScene(AssetHandle scene, std::string* outError)
	{
		if (m_AssetManager->GetAssetType(scene) != AssetType::Scene)
		{
			if (outError)
				*outError = fmt::format("{} is not a scene of the game", scene.ToString());
			return false;
		}
		// Asking again for the scene that is loading keeps its load: scripts ask in every update while their condition holds
		// (the running scene goes on meanwhile), and starting over would read it anew each time and never switch.
		if (m_SceneLoad && m_SceneLoad->Scene == scene)
			return true;
		// A request for another scene replaces the one under way: its pins and the loads only it needed go. The new load
		// starts first, so that what both use keeps loading (Cancel leaves assets others pin alone).
		Scope<PendingScene> next = CreateScope<PendingScene>();
		next->Scene = scene;
		next->Request = SceneLoader::LoadAsync(scene, m_LoadOptions);
		m_SceneLoad = std::move(next);
		if (m_Scene)
			m_Scene->SetSceneLoadProgress(0.0f);
		return true;
	}

	void GameRuntime::RestartLoadingScene()
	{
		if (m_LoadingSceneLoad && m_LoadingSceneLoad->Scene == m_SceneHandle)
			return;
		Scope<PendingScene> next = CreateScope<PendingScene>();
		next->Scene = m_SceneHandle;
		next->Request = SceneLoader::LoadAsync(m_SceneHandle, m_LoadOptions);
		m_LoadingSceneLoad = std::move(next);
	}

	void GameRuntime::StartScene(Ref<Scene> scene, AssetHandle handle, std::span<const AssetHandle> loaded)
	{
		// The scene that goes stops here and is destroyed off the frame (a million entities take tens of milliseconds).
		Scene::ReleaseInBackground(std::move(m_Scene));
		m_Scene = std::move(scene);
		m_SceneHandle = handle;
		m_Scene->SetTimeDilation(m_TimeDilation);
		m_Scene->SetInterpolation(m_Interpolation);
		m_Scene->OnRuntimeStart(SceneRuntimeMode::Play);
		// What the previous scene used, this one's load did not bring in and this one does not request in its first frames is
		// released then.
		m_AssetManager->ScheduleTrim(AssetResidency::c_SceneSwitchTrimFrames, AssetResidency::c_SceneSwitchTrimFrames, loaded);
		CheckScriptFault();
	}

	void GameRuntime::UpdateSceneLoads(SceneWorkBudget* budget)
	{
		if (!m_LoadingSceneLoad && !m_SceneLoad)
			return;
		ST_PROFILE_STAGE("Scene.Load");

		// The loading scene plays until the game's first scene is in (a failed one is only reported: the frame stays clear).
		if (m_LoadingSceneLoad)
		{
			SceneLoadRequest& request = m_LoadingSceneLoad->Request;
			request.Update(budget);
			if (request.GetState() == SceneLoadState::Ready)
			{
				StartScene(request.TakeScene(), m_LoadingSceneLoad->Scene, request.GetAssets());
				m_ShowingLoadingScene = true;
				m_LoadingSceneLoad.reset();
			}
			else if (request.IsFinished())
			{
				ST_CORE_ERROR("'{}' shows no loading scene: {}", m_Manifest.Name, request.GetError());
				m_LoadingSceneLoad.reset();
			}
		}

		if (!m_SceneLoad)
			return;
		SceneLoadRequest& request = m_SceneLoad->Request;
		request.Update(budget);
		if (m_Scene)
			m_Scene->SetSceneLoadProgress(request.GetProgress());
		if (!request.IsFinished())
			return;
		if (request.GetState() == SceneLoadState::Ready)
		{
			const bool first = !m_Started;
			StartScene(request.TakeScene(), m_SceneLoad->Scene, request.GetAssets());
			m_Started = true;
			m_ShowingLoadingScene = false;
			// Its pins go once the scene that uses the assets requests them itself (from its first frame on).
			m_SceneLoad.reset();
			m_LoadingSceneLoad.reset();
			if (first)
				ST_CORE_INFO("Started '{}' in {:.2f} s", m_Manifest.Name, std::chrono::duration<double>(std::chrono::steady_clock::now() - m_Opened).count());
			return;
		}
		const std::string error = request.GetError();
		m_SceneLoad.reset();
		if (m_Scene)
			m_Scene->SetSceneLoadProgress(std::nullopt);
		if (!m_Started)
		{
			m_StartError = fmt::format("Loading the start scene failed: {}", error);
			ST_CORE_ERROR("'{}' cannot start: {}", m_Manifest.Name, *m_StartError);
			return;
		}
		ST_CORE_ERROR("'{}' cannot switch scenes: {}", m_Manifest.Name, error);
	}

	bool GameRuntime::WaitForStart(std::chrono::milliseconds timeout)
	{
		const auto deadline = std::chrono::steady_clock::now() + timeout;
		while (!m_Started && !m_StartError && std::chrono::steady_clock::now() < deadline)
		{
			const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
			m_AssetManager->WaitForPendingLoads(std::max(left, std::chrono::milliseconds(1)));
			UpdateSceneLoads();
			// What it is prepared with compiles on other threads for up to seconds: they get the processor.
			if (!m_Started && m_SceneLoad && m_SceneLoad->Request.GetState() == SceneLoadState::Preparing)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return m_Started;
	}

	void GameRuntime::Update(Timestep timestep)
	{
		if (m_QuitRequest)
			return;
		m_AssetManager->Update();
		// One budget for the frame's loading work: the scene loads' preparation and the running scene's sub-scenes draw from it.
		SceneWorkBudget budget = SceneWorkBudget::ForFrame(m_Scene ? m_Scene->GetSettings() : SceneSettings());
		UpdateSceneLoads(&budget);
		if (!m_Scene)
			return;
		// The steps this update runs, each simulating the timestep the scene reads as the update begins.
		const uint64_t stepsBefore = m_Scene->GetFixedStepCount();
		const double fixedTimestep = m_Scene->GetFixedTimestep();
		m_Scene->OnUpdateRuntime(m_KeepEveryFixedStep ? LimitToFixedSteps(*m_Scene, timestep) : timestep, &budget);
		if (m_Started)
			m_PlayedSeconds += static_cast<double>(m_Scene->GetFixedStepCount() - stepsBefore) * fixedTimestep;
		CheckScriptFault();
		HandleSceneRequests();
	}

	void GameRuntime::CheckScriptFault()
	{
		if (!m_ScriptEngine)
			return;
		if (!m_ScriptFault)
		{
			m_ScriptFault = m_ScriptEngine->GetFault();
			if (m_ScriptFault)
				ST_CORE_ERROR("The scripts of '{}' crashed and stay disabled for the rest of the session: {}", m_Manifest.Name, m_ScriptFault->Description);
		}
		// The crash's location comes from symbolization on a job, a moment later (the module ships with its PDB outside Dist).
		if (m_ScriptFault && !m_ScriptFault->Symbolized)
		{
			std::optional<ScriptFault> current = m_ScriptEngine->GetFault();
			if (current && current->Symbolized)
			{
				m_ScriptFault = std::move(current);
				if (m_ScriptFault->Location)
					ST_CORE_ERROR("The script crash happened at {}", DescribeScriptCodeLocation(*m_ScriptFault->Location));
			}
		}
	}

	void GameRuntime::HandleSceneRequests()
	{
		if (const std::optional<int32_t> exitCode = m_Scene->GetQuitRequest())
		{
			m_QuitRequest = exitCode;
			ST_CORE_INFO("'{}' quit with exit code {}", m_Manifest.Name, *exitCode);
			return;
		}

		const std::optional<UUID> request = m_Scene->TakeSceneLoadRequest();
		if (!request)
			return;
		const AssetHandle scene = request->IsValid() ? *request : m_SceneHandle;
		// The loading scene starting itself over loads again on its own: the start scene's load goes on.
		if (m_ShowingLoadingScene && scene == m_SceneHandle)
		{
			RestartLoadingScene();
			return;
		}
		std::string error;
		if (!LoadScene(scene, &error))
			ST_CORE_ERROR("'{}' cannot switch scenes: {}", m_Manifest.Name, error);
		// While the start scene loads, the loading scene may ask for another scene: that one is then the game's start.
	}

	FramePerfColumnGroup GameRuntime::MakePerfLogColumns() const
	{
		FramePerfColumnGroup group;
		group.Names = { "WorldCellsWanted", "WorldCellsLoading", "WorldCellsLoaded", "WorldCellsUnloading", "PhysicsBodies", "PhysicsBodiesWaiting",
			"PhysicsBodiesPending", "PhysicsMaxBodies", "PhysicsStepMs", "PhysicsLibraryMs", "PhysicsAwakeBodies", "PhysicsSleepingBodies", "PhysicsContacts",
			"PhysicsRecycledContacts", "PhysicsMaxBodySpeed" };
		group.Write = [this](FramePerfRow& row)
		{
			const IWorldStreaming* streaming = m_Scene ? m_Scene->GetService<IWorldStreaming>() : nullptr;
			if (streaming)
			{
				const WorldStreamingStats stats = streaming->GetStats();
				row.Add(stats.CellsWanted, 0);
				row.Add(stats.CellsLoading, 0);
				row.Add(stats.CellsLoaded, 0);
				row.Add(stats.CellsUnloading, 0);
			}
			else
			{
				for (int column = 0; column < 4; column++)
					row.AddEmpty();
			}
			const IPhysicsCapacity* capacity = m_Scene ? m_Scene->GetService<IPhysicsCapacity>() : nullptr;
			if (capacity)
			{
				const PhysicsCapacityInfo info = capacity->GetCapacityInfo();
				row.Add(info.Bodies, 0);
				row.Add(info.WaitingForSlot, 0);
				row.Add(info.PendingOther, 0);
				row.Add(info.MaxBodies, 0);
			}
			else
			{
				for (int column = 0; column < 4; column++)
					row.AddEmpty();
			}
			// What the last physics step did (IPhysicsDiagnostics). The log turns box3d's counters on for the scene it logs (they
			// are read only when asked for, see PhysicsWorld::SetDetailedStats), so the contact columns are filled from the
			// scene's next step on.
			IPhysicsDiagnostics* diagnostics = m_Scene ? m_Scene->GetService<IPhysicsDiagnostics>() : nullptr;
			if (diagnostics)
				diagnostics->SetDetailedStats(true);
			const PhysicsStepInfo step = diagnostics ? diagnostics->GetStepInfo() : PhysicsStepInfo();
			if (step.HasWorld)
			{
				row.Add(step.StepMs, 3);
				row.Add(step.LibraryMs, 3);
				row.Add(step.AwakeBodies, 0);
				row.Add(step.SleepingBodies, 0);
				if (step.DetailedStats)
				{
					row.Add(step.Contacts, 0);
					row.Add(step.RecycledContacts, 0);
				}
				else
				{
					row.AddEmpty();
					row.AddEmpty();
				}
				row.Add(step.MaxBodySpeed, 3);
			}
			else
			{
				for (int column = 0; column < 7; column++)
					row.AddEmpty();
			}
		};
		return group;
	}

}
