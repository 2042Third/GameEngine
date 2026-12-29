#pragma once

#include "Strata/Asset/RuntimeAssetManager.h"
#include "Strata/Core/Base.h"
#include "Strata/Core/EngineServices.h"
#include "Strata/Core/ProjectSettings.h"
#include "Strata/Core/SaveFiles.h"
#include "Strata/Core/Timestep.h"
#include "Strata/Project/GameManifest.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Runtime/FramePerfLog.h"
#include "Strata/Runtime/RecommendedQuality.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneLoader.h"
#include "Strata/Scripting/ScriptEngine.h"
#include "Strata/Scripting/ScriptTypes.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>

namespace Strata
{

	class GameGraphicsService;
	struct SceneWorkBudget;

	struct GameRuntimeOptions
	{
		// Budgets for the game's asset manager instead of the defaults (AssetManagerBase::GetDefaultResidencyBudgets), in
		// effect before the start scene loads.
		std::optional<AssetResidencyBudgets> AssetBudgets;
		// Scenes slow down instead of catching up when their fixed steps cannot keep up with real time
		// (Scene::SetTimeDilation): for games driven by the wall clock. Off by default, so that tools and tests that drive
		// the runtime with chosen timesteps step deterministically.
		bool TimeDilation = false;
		// Draw what fixed steps move between its last two poses (Scene::SetInterpolation, as the project's Scene.Timing
		// allows): for games that render on the wall clock. Off by default, so that tools and tests that drive the runtime with
		// chosen timesteps draw what they simulate.
		bool Interpolation = false;
		// Each update's timestep is limited to what its scene's fixed steps simulate in one update (its scene's most steps per
		// update, Scene::GetMaxFixedSteps, at its time scale), so no step is dropped and the scene's clock, its scripts' frame
		// time and GetPlayedSeconds agree whatever the frame rate: for runs that end after a span of game time or a number of
		// frames (StrataRuntime --seconds, --frames), whose last frame must not depend on the machine. A longer frame then
		// plays less game time than it took. Off by default: a game follows the wall clock.
		bool KeepEveryFixedStep = false;
		// Where the game keeps its save files (scripts' Game::WriteSaveFile: the engine service IGameSaves while the runtime
		// lives); empty: the player's, <user data>/<game name>/Saves.
		std::filesystem::path SaveFilesDirectory;
		// Build each loaded scene's render proxies over frames before it starts (SceneLoadOptions::Prepare with
		// RenderScene::PrepareLoadedScene), for applications that render the game (StrataRuntime with a window): otherwise the
		// first frame that draws a scene builds all of them. Off for headless runs, where nothing draws them.
		bool PrepareRenderScenes = false;
		// With PrepareRenderScenes: called with the loaded scene every frame until it returns true too, for what the application's
		// renderer makes ready for its first frame (GameRenderer::PrepareScene). Empty: nothing.
		std::function<bool(Scene& scene)> PrepareRenderer;
		// The sections the manifest's settings are validated with (tests' local registries); null: the process's.
		const SettingsRegistry* Settings = nullptr;
		// StrataRuntime --quality: the session's Graphics Quality preset over the project's and the player's (never saved).
		std::optional<RendererQualityPreset> Quality;
		// The player's machine, for the quality recommended to those who chose none (GameGraphicsService::SetPlayerHardware):
		// StrataRuntime with a window. None by default, so that tools and tests draw the project's quality on every machine.
		std::optional<PlayerHardware> Hardware;
	};

	// Runs an exported game: opens its asset pack (the active asset manager while the runtime lives), loads its script
	// module (the active script engine while the runtime lives; no hot reload), loads scenes from the pack and simulates the
	// current one. Independent of windowing and rendering, so it also runs headless. Main thread only.
	//
	// Scenes load without stopping the game (SceneLoader): the scene and everything it uses load in the background while
	// frames go on, and the new scene replaces the running one between updates once all of it is in. While the start scene
	// loads, the manifest's loading scene plays (GameManifest::LoadingScene), or nothing (renderers clear the frame); a scene
	// switch keeps the running scene playing (scripts read the progress, Game::GetSceneLoadProgress).
	//
	// When the scripts crash, the module is disabled for the rest of the session (the scene keeps running without them):
	// the crash is logged once and reported by GetScriptFault, so the application can decide what to do.
	//
	// The game's project settings (the manifest's, version 5) are the engine service IProjectSettings while the runtime
	// lives; a section a registered module claims that its module refuses stops the game (Create fails naming it). Its
	// graphics options (GameGraphicsService: the project's Graphics Quality, the players' choices of GraphicsOptions.json in
	// the save directory and GameRuntimeOptions::Quality) are the engine service IGameGraphics from before its first script
	// call until it ends.
	class GameRuntime
	{
	public:
		// Loads the manifest, validates its settings, opens the asset pack and the script module next to it and starts loading
		// the start scene (and the loading scene, which plays meanwhile). Null (with an error) when any of that fails or the
		// manifest names scenes the pack does not have. The start scene's load can still fail later (GetStartError).
		static Scope<GameRuntime> Create(const std::filesystem::path& manifestPath, std::string* outError = nullptr, const GameRuntimeOptions& options = {});
		~GameRuntime();

		GameRuntime(const GameRuntime&) = delete;
		GameRuntime& operator=(const GameRuntime&) = delete;

		const GameManifest& GetManifest() const { return m_Manifest; }
		const Ref<RuntimeAssetManager>& GetAssetManager() const { return m_AssetManager; }
		// The scene that plays: the game's, or the loading scene while the start scene loads; null while neither is in.
		const Ref<Scene>& GetScene() const { return m_Scene; }
		// The scene asset GetScene was loaded from (null while nothing plays).
		AssetHandle GetSceneHandle() const { return m_SceneHandle; }
		// Whether the loading scene plays (the start scene is still loading).
		bool IsShowingLoadingScene() const { return m_ShowingLoadingScene; }
		// The game's first scene started (it may have switched since).
		bool HasStarted() const { return m_Started; }
		// The game time played since the game's first scene started, in seconds: the fixed steps its scenes ran
		// (Scene::GetFixedStepCount, of the running scene and of those it replaced), each at its scene's fixed timestep. The
		// loading scene's steps do not count (how long the start takes depends on the machine), and nor does time the game
		// stops (pauses, time scale 0). What runs that end after a span of game time count in (StrataRuntime --seconds), with
		// GameRuntimeOptions::KeepEveryFixedStep: without it, a frame longer than its scene's most steps per update
		// (Scene::GetMaxFixedSteps) drops steps that the scene's clock and its scripts' frame time still count.
		double GetPlayedSeconds() const { return m_PlayedSeconds; }
		// Why the start scene could not be loaded: the game cannot start (StrataRuntime exits).
		const std::optional<std::string>& GetStartError() const { return m_StartError; }
		// The game's script engine (null for games without scripts).
		const Ref<ScriptEngine>& GetScriptEngine() const { return m_ScriptEngine; }
		// The crash that disabled the scripts, if they crashed.
		const std::optional<ScriptFault>& GetScriptFault() const { return m_ScriptFault; }
		// Where the game keeps its save files (see GameRuntimeOptions::SaveFilesDirectory).
		std::optional<std::filesystem::path> GetSaveDirectory() const { return m_Saves ? m_Saves->GetSaveDirectory() : std::nullopt; }
		// The game's graphics options (the engine service IGameGraphics while the runtime lives).
		GameGraphicsService& GetGraphics() { return *m_Graphics; }

		// Starts loading a scene of the pack: the running scene goes on until it and everything it uses are loaded, then
		// Update swaps it in (stopping the running scene, starting the new one's systems; the assets the new scene does not
		// use are released a few frames later, AssetManagerBase::ScheduleTrim). A load of another scene under way is
		// replaced; a load of the same scene goes on (asking for it again changes nothing). False, with nothing changed, for a
		// handle that is not a scene of the pack.
		bool LoadScene(AssetHandle scene, std::string* outError = nullptr);
		// A scene is loading to replace the running one (or to start the game).
		bool IsLoadingScene() const { return m_SceneLoad != nullptr; }
		// The scene asset loading, and the share of it and what it uses that is in (SceneLoadRequest::GetProgress).
		AssetHandle GetLoadingSceneAsset() const { return m_SceneLoad ? m_SceneLoad->Scene : UUID::Null(); }
		float GetSceneLoadProgress() const { return m_SceneLoad ? m_SceneLoad->Request.GetProgress() : 1.0f; }

		// Once per frame: finishes asset loads, advances the scene loads (swapping in a scene that is ready), advances the scene,
		// then honors its requests (Scene::RequestQuit, RequestSceneLoad): a quit ends the game (GetQuitRequest; further updates
		// do nothing), a scene load starts loading that scene of the pack (LoadScene), or the current one again for the null
		// handle (a failure is logged and the scene keeps running). The loading scene starting itself over loads again beside
		// the start scene's load, which goes on.
		void Update(Timestep timestep);
		// For tools and tests: waits for the start scene and starts it (or fails, GetStartError) without running any frame.
		// False when it failed or took longer than `timeout`.
		bool WaitForStart(std::chrono::milliseconds timeout = std::chrono::minutes(2));
		// The exit code the game ended with, once its scene asked to quit.
		std::optional<int32_t> GetQuitRequest() const { return m_QuitRequest; }

		// The frames per second an application that renders the game caps itself at (Application::SetMaxFrameRate):
		// c_LoadingFrameRate while no scene plays (renderers clear the frame), so that loading leaves the CPU to the loading
		// threads instead of clearing hundreds of frames a second; `pacing`, the game's own (0: uncapped), once one plays.
		static constexpr uint32_t c_LoadingFrameRate = 60;
		uint32_t GetFrameRateCap(uint32_t pacing) const { return m_Scene ? pacing : c_LoadingFrameRate; }

		// The perf log's columns of the running scene's world streaming and physics capacity (FramePerfLog column groups):
		// WorldCellsWanted, WorldCellsLoading, WorldCellsLoaded, WorldCellsUnloading (IWorldStreaming), PhysicsBodies,
		// PhysicsBodiesWaiting (at the growth limit), PhysicsBodiesPending (for a mesh or a valid transform) and PhysicsMaxBodies
		// (IPhysicsCapacity); empty while no scene plays or its systems offer no such service. The group reads this runtime: it
		// must not outlive it.
		FramePerfColumnGroup MakePerfLogColumns() const;
	private:
		GameRuntime() = default;

		// A scene loading for the game (the next scene, or the loading scene).
		struct PendingScene
		{
			AssetHandle Scene = UUID::Null();
			SceneLoadRequest Request;
		};

		// Advances the loading scene's and the next scene's loads, whose preparation draws from `budget` (null: each makes its
		// own); starts what is ready.
		void UpdateSceneLoads(SceneWorkBudget* budget = nullptr);
		// Loads the playing loading scene again, to start it over (unless that load is under way already).
		void RestartLoadingScene();
		// Stops the running scene and starts `scene` (of asset `handle`) in its place; what the previous scene used goes a few
		// frames later, unless the new one requested it by then or its load brought it in (`loaded`).
		void StartScene(Ref<Scene> scene, AssetHandle handle, std::span<const AssetHandle> loaded);
		// Records (and logs once) a crash of the script module.
		void CheckScriptFault();
		void HandleSceneRequests();
	private:
		GameManifest m_Manifest;
		// Provides m_Manifest.Settings (version 5 manifests); ends before the manifest.
		Scope<EngineServices::ScopedProvider<IProjectSettings>> m_SettingsProvider;
		Ref<RuntimeAssetManager> m_AssetManager;
		Ref<Scene> m_Scene;
		AssetHandle m_SceneHandle = UUID::Null();
		bool m_ShowingLoadingScene = false;
		bool m_Started = false;
		double m_PlayedSeconds = 0.0; // GetPlayedSeconds
		// When the game began opening: its start is logged with the time it took ("Started '<game>' in N s").
		std::chrono::steady_clock::time_point m_Opened;
		std::optional<std::string> m_StartError;
		Scope<PendingScene> m_SceneLoad;
		Scope<PendingScene> m_LoadingSceneLoad;
		bool m_TimeDilation = false; // GameRuntimeOptions::TimeDilation, for every scene the game plays
		bool m_Interpolation = false; // GameRuntimeOptions::Interpolation, likewise
		bool m_KeepEveryFixedStep = false; // GameRuntimeOptions::KeepEveryFixedStep
		SceneLoadOptions m_LoadOptions; // Of every scene the game loads (GameRuntimeOptions::PrepareRenderScenes)
		std::optional<int32_t> m_QuitRequest;
		Ref<ScriptEngine> m_ScriptEngine;
		Ref<ScriptEngine> m_PreviousScriptEngine; // Active before this runtime; restored when it ends
		std::optional<ScriptFault> m_ScriptFault;
		Scope<SaveDirectory> m_Saves;
		Scope<EngineServices::ScopedProvider<IGameSaves>> m_SavesProvider; // After m_Saves: ends first
		// The game's title, IGameTitle: the manifest's.
		Scope<IGameTitle> m_Title;
		Scope<EngineServices::ScopedProvider<IGameTitle>> m_TitleProvider; // After m_Title: ends first
		// After m_Manifest and m_Saves, whose settings and directory it reads; the provider after it, so it ends first.
		Scope<GameGraphicsService> m_Graphics;
		Scope<EngineServices::ScopedProvider<IGameGraphics>> m_GraphicsProvider;
	};

}
