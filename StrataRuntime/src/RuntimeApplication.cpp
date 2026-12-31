#include <Strata/Core/Application.h>
#include <Strata/Core/CommandLineOptions.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/FrameProfiler.h>
#include <Strata/Core/Layer.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Platform.h>
#include <Strata/Core/ProjectSettings.h>
#include <Strata/Core/SaveFiles.h>
#include <Strata/Core/Version.h>
#include <Strata/Engine/EntryPoint.h>
#include <Strata/Project/GameManifest.h>
#include <Strata/Project/ProjectModule.h>
#include <Strata/Renderer/GPUUploadQueue.h>
#include <Strata/Renderer/GraphicsDevice.h>
#include <Strata/Renderer/GraphicsModule.h>
#include <Strata/Renderer/ImageWriter.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/StagingPool.h>
#include <Strata/Runtime/FramePerfLog.h>
#include <Strata/Runtime/GameGraphicsService.h>
#include <Strata/Runtime/GamePresentation.h>
#include <Strata/Runtime/GameRenderer.h>
#include <Strata/Runtime/GameRuntime.h>
#include <Strata/Runtime/GameWindowService.h>

#if ST_WITH_AUDIO
	#include <Strata/Audio/AudioModule.h>
#endif

#include <algorithm>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>

namespace Strata
{

	// Exit codes: 1 when the game cannot start, 2 when its scripts crashed in a headless run.
	constexpr int c_ScriptCrashExitCode = 2;
	// Threads of the job system's background pool: a game's only background work is letting scenes go
	// (Scene::ReleaseInBackground); imports and compression, which the pool is sized for in tools, never run in games.
	constexpr uint32_t c_BackgroundThreadCount = 2;
	// Frames per second of a headless run (no vsync paces it): game time passes as in a window, and a dedicated server
	// does not keep a CPU core busy.
	constexpr uint32_t c_HeadlessFrameRate = 60;
	// The largest --asset-budget-mb (16 TB): beyond any device, and far from overflowing when converted to bytes.
	constexpr int64_t c_MaxAssetBudgetMB = 16ll << 20;
	// What a person learns when the game cannot start for want of its files.
	constexpr const char* c_GameFilesAdvice = "StrataRuntime plays games exported from Strata Editor (File > Export Game...): run the "
		"executable the export wrote, in its folder with the game's .stgame manifest and .stpak pack, or pass --game <file>.";

	struct RuntimeOptions
	{
		std::filesystem::path ManifestPath;
		std::filesystem::path ScreenshotPath; // Saves the window to this PNG on the run's last frame (MaxFrames, MaxSeconds)
		std::optional<uint64_t> MaxFrames;
		// --seconds: the run ends with the frame by which the game played this long (GameRuntime::GetPlayedSeconds)
		std::optional<uint64_t> MaxSeconds;
		std::optional<uint64_t> TextureBudget; // --asset-budget-mb: the GPU texture budget of the game's assets, in bytes
		std::filesystem::path PerfLogPath;     // --perf-log: a CSV row per frame (FramePerfLog)
		std::filesystem::path SaveDirectory;   // --save-directory: where the game keeps its save files (empty: the player's data)
		std::optional<RendererQualityPreset> Quality; // --quality: the Graphics Quality preset of this run (none: the project's or the recommended)
	};

	// Runs the game of a manifest and, with a window, renders it every frame. Startup failures end the process with exit
	// code 1; a game that quits ends it with the exit code it chose.
	class RuntimeLayer : public Layer
	{
	public:
		explicit RuntimeLayer(RuntimeOptions options)
			: Layer("RuntimeLayer"), m_Options(std::move(options))
		{
		}

		void OnAttach() override
		{
			// The other budgets keep their defaults, which depend on the graphics device (initialized by now).
			GameRuntimeOptions runtimeOptions;
			// A game runs on the wall clock; runs that end by themselves (--frames, --seconds: checks, screenshots) keep every
			// step, also on frames too long for the scene's most steps per update (Scene::GetMaxFixedSteps), so their last
			// frame shows the same game time on every machine.
			const bool endsByItself = m_Options.MaxFrames || m_Options.MaxSeconds;
			runtimeOptions.TimeDilation = !endsByItself;
			runtimeOptions.KeepEveryFixedStep = endsByItself;
			runtimeOptions.SaveFilesDirectory = m_Options.SaveDirectory;
			// The run's Graphics Quality preset over the project's and the players' (their saved choices stay as they are).
			runtimeOptions.Quality = m_Options.Quality;
			// Headless runs (servers, CI) have no window to render to; with one, scenes have their render proxies built before
			// they start, so the frame that shows one does not build them all.
			const bool renders = Application::Get().GetWindow() && Renderer::IsInitialized();
			runtimeOptions.PrepareRenderScenes = renders;
			// Nor compile what draws it. Not in runs of a number of frames: which of them shows the scene first must not depend on
			// what the graphics driver has compiled already.
			if (!m_Options.MaxFrames)
				runtimeOptions.PrepareRenderer = [this](Scene& scene) { return !m_Renderer || m_Renderer->PrepareScene(scene); };
			// Players who chose no quality start with what suits their machine.
			if (renders)
			{
				runtimeOptions.Hardware = FindPlayerHardware(Renderer::GetGraphicsDevice().GetInfo(), *Application::Get().GetWindow(), endsByItself,
					m_Options.Quality.has_value());
			}
			// What the fixed steps move is drawn between their poses where frames show the wall clock: not in runs that end
			// by themselves (their last frame must not depend on the machine) nor in headless ones, which draw nothing.
			runtimeOptions.Interpolation = !endsByItself && renders;
			if (m_Options.TextureBudget)
			{
				runtimeOptions.AssetBudgets = AssetManagerBase::GetDefaultResidencyBudgets();
				runtimeOptions.AssetBudgets->GpuTextures = *m_Options.TextureBudget;
			}
			// The game's display options (scripts' Game::SetWindowMode, SetResolution, SetVSync) change this window, or nothing
			// in a headless run; from the game's first script call on.
			m_WindowService = CreateScope<GameWindowService>(Application::Get().GetWindow());
			m_WindowProvider = CreateScope<EngineServices::ScopedProvider<IGameWindow>>(*m_WindowService);
			std::string error;
			m_Runtime = GameRuntime::Create(m_Options.ManifestPath, &error, runtimeOptions);
			if (!m_Runtime)
			{
				ReportStartFailure(error);
				return;
			}
			// The renderer follows the game's graphics options (IGameGraphics), --quality among them. A run that ends by itself waits for
			// pipelines: its last frame must not depend on what the graphics driver has stored.
			if (renders)
				m_Renderer = CreateScope<GameRenderer>(endsByItself);
			// The game's pacing (vsync, uncapped), which loading caps (GameRuntime::GetFrameRateCap).
			m_GamePacing = Application::Get().GetMaxFrameRate();
			if (!m_Options.PerfLogPath.empty())
				StartPerfLog();
		}

		// A game that cannot start ends the process with exit code 1, and a person who started it learns why (a dialog where
		// nothing else would show it: Application::ReportFatalError).
		void ReportStartFailure(const std::string& error)
		{
			Application& application = Application::Get();
			Application::ReportFatalError(application.GetSpecification().Name, fmt::format("Cannot start the game '{}': {}",
				FileSystem::ToUTF8(m_Options.ManifestPath), error), "Its files may be incomplete or damaged: export the game again, or "
				"download or unpack it again.");
			application.SetExitCode(1);
			application.Close();
		}

		void OnDetach() override
		{
			StopPerfLog();
			m_Renderer.reset();
			m_Runtime.reset();
			m_WindowProvider.reset();
			m_WindowService.reset();
		}

		void OnUpdate(Timestep timestep) override
		{
			if (!m_Runtime)
				return;
			m_Runtime->Update(timestep);
			// A start scene that cannot be loaded leaves nothing to play.
			if (const std::optional<std::string> startError = m_Runtime->GetStartError())
			{
				ReportStartFailure(*startError);
				m_Runtime.reset();
				return;
			}
			// A headless run (a server, CI) has nobody to show a broken game to: a script crash ends it with exit code 2. A
			// windowed game keeps running without its scripts; the crash is in the log.
			if (m_Runtime->GetScriptFault() && Application::Get().GetSpecification().Headless)
			{
				ST_CRITICAL("Stopping the headless game after a script crash");
				Application::Get().SetExitCode(c_ScriptCrashExitCode);
				Application::Get().Close();
				m_Runtime.reset();
				return;
			}
			// The game asked to end (Scene::RequestQuit): the process exits with its code.
			if (const std::optional<int32_t> exitCode = m_Runtime->GetQuitRequest())
			{
				Application::Get().SetExitCode(*exitCode);
				Application::Get().Close();
				return;
			}
			// Window changes the game asked for during its update. The frame is drawn as the window is now: the first picture of a
			// scene whose scripts apply the player's display options has them, and no stall for a new swapchain follows it.
			if (m_WindowService->ApplyRequests())
			{
				if (GraphicsModule* graphics = Application::Get().GetModules().Find<GraphicsModule>())
					graphics->FollowWindow();
			}
			if (m_Renderer)
			{
				// Frames of minimized windows are skipped by the application; this frame has a back buffer, which the GPU waits
				// for only from here on (after the frame's asset uploads, which the update above submitted).
				GraphicsDevice& device = Renderer::GetGraphicsDevice();
				Renderer::PrepareBackBuffer();
				// Until the first scene (or the loading scene) plays, the frame is cleared, at most 60 times a second: the
				// loading threads get the CPU instead of hundreds of cleared frames.
				Application::Get().SetMaxFrameRate(m_Runtime->GetFrameRateCap(m_GamePacing));
				if (nvrhi::IFramebuffer* backBuffer = device.GetBackBufferFramebuffer())
				{
					if (m_Runtime->GetScene())
						m_Renderer->Render(m_Runtime->GetScene(), backBuffer, device.GetBackBufferSize());
					else
						m_Renderer->RenderEmpty(backBuffer, device.GetBackBufferSize());
				}
			}
			// The run's last frame: the last of --frames (the application closes after it), or the first by which the game
			// played --seconds of game time, however many frames that took.
			Application& application = Application::Get();
			const bool lastOfFrames = m_Options.MaxFrames && application.GetFrameCount() + 1 == *m_Options.MaxFrames;
			const bool playedEnough = m_Options.MaxSeconds && m_Runtime->GetPlayedSeconds() >= static_cast<double>(*m_Options.MaxSeconds);
			if (playedEnough)
			{
				ST_INFO("The game played {:.3f} s of game time in {} frames: stopping", m_Runtime->GetPlayedSeconds(), application.GetFrameCount() + 1);
				application.Close();
			}
			if (lastOfFrames || playedEnough)
				RequestScreenshot();
		}

		void OnEvent(Event& event) override
		{
			if (event.GetEventType() == EventType::WindowLostFocus && m_WindowService)
				m_WindowService->OnFocusLost();
		}
	private:
		// Every frame from the first one on gets a row: what the frame left is captured when the frame profiler records it
		// (after the frame's work time is measured, so capturing it costs the frame nothing), and the row is written once
		// the frame's GPU times arrived, a few frames later, so that its CPU and GPU columns describe the same frame.
		void StartPerfLog()
		{
			std::string error;
			// The running scene's world streaming and physics capacity follow the built-in columns; empty once the runtime is
			// gone (a game that failed or crashed ends with a frame or two still recorded).
			FramePerfColumnGroup columns = m_Runtime->MakePerfLogColumns();
			columns.Write = [this, write = std::move(columns.Write), count = columns.Names.size()](FramePerfRow& row)
			{
				if (m_Runtime)
				{
					write(row);
					return;
				}
				for (size_t column = 0; column < count; column++)
					row.AddEmpty();
			};
			FramePerfLogSpecification specification;
			specification.Columns.push_back(std::move(columns));
			// What the game's renderer drew, after them (empty in headless runs, which render nothing).
			specification.Columns.push_back(GameRenderer::MakePerfLogColumns(m_Renderer.get()));
			// What the renderer and its device hold and have counted: long runs watch them for growth (Tools/Soak.py).
			specification.Columns.push_back(GameRenderer::MakeDevicePerfLogColumns());
			// How often the game changed its window: beside Renderer.SwapchainCreations, whether that frame was drawn as the window was
			// then (StrataRuntime.ThirdPersonOptionsFrame).
			specification.Columns.push_back({ { "Window.Changes" }, [this](FramePerfRow& row)
			{
				if (m_WindowService)
					row.Add(static_cast<double>(m_WindowService->GetChangeCount()), 0);
				else
					row.AddEmpty();
			} });
			m_PerfLog = FramePerfLog::Create(m_Options.PerfLogPath, FrameProfiler::Get(), specification, &error);
			if (!m_PerfLog)
			{
				ST_CRITICAL("Cannot write the perf log: {}", error);
				Application::Get().SetExitCode(1);
				Application::Get().Close();
				return;
			}
			m_PerfLogListener = FrameProfiler::Get().AddFrameListener([this](const FrameSample& frame)
			{
				const std::optional<AssetManagerStats> assets = m_Runtime ? std::optional<AssetManagerStats>(m_Runtime->GetAssetManager()->GetStats()) : std::nullopt;
				const GPUUploadQueueStats* uploads = Renderer::IsInitialized() ? &Renderer::GetUploadQueue().GetStats() : nullptr;
				std::optional<FramePerfDeviceMemory> device;
				if (Renderer::IsInitialized())
				{
					const StagingPool& staging = Renderer::GetStagingPool();
					device = FramePerfDeviceMemory { Renderer::GetGraphicsDevice().GetMemoryBudget().Usage, staging.GetIdleBytes() + staging.GetPendingBytes() };
				}
				m_PerfLog->CaptureFrame(frame, assets ? &*assets : nullptr, uploads, device ? &*device : nullptr);
			});
			m_PerfLogRowListener = FrameProfiler::Get().AddFrameListener([this](const FrameSample& frame)
			{
				if (!m_PerfLog->WriteFrame(frame))
					Application::Get().SetExitCode(1); // A requested log that is incomplete fails the run, so CI notices
			}, FrameListenerTiming::WithGPU);
			ST_INFO("Writing a perf log of every frame to {}", FileSystem::ToUTF8(m_Options.PerfLogPath));
		}

		void StopPerfLog()
		{
			if (!m_PerfLog)
				return;
			// The last frames' rows, whose GPU times will not come any more.
			FrameProfiler::Get().FlushGPUListeners();
			FrameProfiler::Get().RemoveFrameListener(m_PerfLogListener);
			FrameProfiler::Get().RemoveFrameListener(m_PerfLogRowListener);
			std::string error;
			if (m_PerfLog->Close(&error))
			{
				ST_INFO("Wrote the perf log of {} frames to {}", m_PerfLog->GetRowCount(), FileSystem::ToUTF8(m_PerfLog->GetPath()));
			}
			else
			{
				ST_ERROR("The perf log is incomplete: {}", error);
				Application::Get().SetExitCode(1);
			}
			m_PerfLog.reset();
		}

		// Saves this frame, the run's last, when a screenshot was asked for.
		void RequestScreenshot()
		{
			if (m_Options.ScreenshotPath.empty())
				return;
			Application& application = Application::Get();
			// CheckOptions refused a screenshot without a window, so the game renders with the Graphics module.
			GraphicsModule* graphics = application.GetModules().Find<GraphicsModule>();
			if (!graphics)
			{
				ST_ERROR("Screenshot failed: the game renders nothing");
				application.SetExitCode(1);
				return;
			}
			// This frame is already rendered: a game that shows the missing-camera message, or a cleared frame because nothing
			// plays yet, cannot be what a screenshot is for (the loading scene can).
			const bool showingMessage = m_Renderer && m_Renderer->IsShowingMessage();
			const bool loading = !m_Runtime->GetScene();
			graphics->RequestBackBufferCapture([path = m_Options.ScreenshotPath, showingMessage, loading](const ReadbackImage& image)
			{
				// A requested screenshot that cannot be made, or shows no game, fails the run, so scripted runs (CI) notice.
				std::string error;
				if (!ImageWriter::SavePNG(image, path, true, &error))
				{
					ST_ERROR("Screenshot failed: {}", error);
					Application::Get().SetExitCode(1);
					return;
				}
				ST_INFO("Saved screenshot to {}", FileSystem::ToUTF8(path));
				if (showingMessage)
				{
					ST_ERROR("The screenshot shows the missing-camera message instead of the game");
					Application::Get().SetExitCode(1);
				}
				if (loading)
				{
					ST_ERROR("The screenshot shows a cleared frame: the game's start scene is still loading (more --frames give it time)");
					Application::Get().SetExitCode(1);
				}
			});
		}
	private:
		RuntimeOptions m_Options;
		Scope<GameWindowService> m_WindowService;
		Scope<EngineServices::ScopedProvider<IGameWindow>> m_WindowProvider; // After the service: ends first
		Scope<GameRuntime> m_Runtime;
		Scope<GameRenderer> m_Renderer;
		Scope<FramePerfLog> m_PerfLog;
		uint32_t m_PerfLogListener = 0;    // Captures each frame's numbers when it ends
		uint32_t m_PerfLogRowListener = 0; // Writes its row once its GPU times arrived
		uint32_t m_GamePacing = 0;
	};

	class RuntimeApplication : public Application
	{
	public:
		RuntimeApplication(const ApplicationSpecification& specification, RuntimeOptions options)
			: Application(specification)
		{
			if (IsRunning())
				PushLayer(new RuntimeLayer(std::move(options)));
		}
	};

	namespace
	{

		// Every option the runtime understands (its usage, and what CommandLineOptions::FindUnknownArgument accepts).
		constexpr CommandLineOption c_Arguments[] = {
			{ "--game", "<file.stgame>", "Play this game (default: the one .stgame manifest next to the executable)" },
			{ "--headless", nullptr, "Run the game without a window or graphics, like a dedicated server (60 frames per second)" },
			{ "--windowed", nullptr, "Open a window even when the game asks for fullscreen" },
			{ "--resolution", "<width>x<height>", "Open a window of exactly this many pixels" },
			{ "--frames", "<count>", "Stop after this many frames (every fixed step runs: checks, screenshots)" },
			{ "--seconds", "<count>", "Stop once the game played this many seconds of game time, in fixed steps from its start "
				"(every fixed step runs: checks, screenshots)" },
			{ "--screenshot", "<file.png>", "Save the last frame (with --frames or --seconds, and a window)" },
			{ "--asset-budget-mb", "<megabytes>", "The GPU texture budget of the game's assets" },
			{ "--perf-log", "<file.csv>", "Write a row of frame timings per frame" },
			{ "--save-directory", "<folder>", "Keep the game's save files in this folder (default: the player's data)" },
			{ "--quality", "<low|medium|high|ultra>", "Draw with this Graphics Quality preset for this run (default: the project's, or "
				"the one that suits the graphics card where the project keeps High, with the players' saved options over it); nothing is saved" },
			{ "--no-ray-tracing", nullptr, "Draw as on a graphics card without ray tracing" },
			{ "--no-clip-distances", nullptr, "Draw as on a graphics card without clip distances: no planar reflections" },
			{ "--version", nullptr, "Print the engine's version and the build's commit and exit" },
			{ "--help", nullptr, "Print this help and exit" } };

		// --quality's value: a named preset, any case (Custom is the project's values, never a run's).
		std::optional<RendererQualityPreset> ParseQuality(const std::string& name)
		{
			const std::optional<RendererQualityPreset> preset = RendererQuality::PresetFromString(name, true);
			if (!preset || *preset == RendererQualityPreset::Custom)
				return std::nullopt;
			return preset;
		}

		// The usage under the executable's name (an exported game is the runtime renamed after it).
		std::string GetUsage()
		{
			const std::string program = FileSystem::ToUTF8(Platform::GetExecutablePath().stem());
			return CommandLineOptions::FormatUsage(program.empty() ? std::string("StrataRuntime") : program, c_Arguments);
		}

		bool AsksForHelp(const CommandLine& commandLine)
		{
			return commandLine.HasFlag("--help") || commandLine.HasFlag("-h");
		}

		bool AsksForVersion(const CommandLine& commandLine)
		{
			return commandLine.HasFlag("--version");
		}

		// What is wrong with the values of the command line's options, before anything starts.
		std::optional<std::string> CheckOptions(const CommandLine& commandLine)
		{
			if ((commandLine.HasFlag("--resolution") || commandLine.GetOption("--resolution")) && !commandLine.GetSizeOption("--resolution"))
				return fmt::format("--resolution needs the pixels of the window as <width>x<height>, each from 1 to {}", CommandLine::c_MaxSizeOption);
			if (commandLine.HasFlag("--asset-budget-mb") || commandLine.GetOption("--asset-budget-mb"))
			{
				const std::optional<int64_t> megabytes = commandLine.GetIntOption("--asset-budget-mb");
				if (!megabytes || *megabytes <= 0 || *megabytes > c_MaxAssetBudgetMB)
					return fmt::format("--asset-budget-mb needs a whole number of megabytes from 1 to {}", c_MaxAssetBudgetMB);
			}
			// A run meant to end by itself must not run forever because its frame count or game time was mistyped.
			const std::optional<int64_t> frames = commandLine.GetIntOption("--frames");
			if ((commandLine.HasFlag("--frames") || commandLine.GetOption("--frames")) && (!frames || *frames <= 0))
				return std::string("--frames needs a positive whole number of frames");
			const std::optional<int64_t> seconds = commandLine.GetIntOption("--seconds");
			if ((commandLine.HasFlag("--seconds") || commandLine.GetOption("--seconds")) && (!seconds || *seconds <= 0))
				return std::string("--seconds needs a positive whole number of seconds");
			// The screenshot is taken on the last frame, so it needs a run that ends by itself and a window.
			if (commandLine.GetOption("--screenshot") && ((!frames && !seconds) || commandLine.HasFlag("--headless")))
				return std::string("--screenshot needs --frames <count> or --seconds <count>, and a window (not --headless)");
			if (commandLine.HasFlag("--perf-log") && commandLine.GetOption("--perf-log").value_or(std::string()).empty())
				return std::string("--perf-log needs the path of the CSV file to write");
			if (commandLine.HasFlag("--save-directory") && commandLine.GetOption("--save-directory").value_or(std::string()).empty())
				return std::string("--save-directory needs the folder to keep the game's save files in");
			if (commandLine.HasFlag("--quality") || commandLine.GetOption("--quality"))
			{
				if (!ParseQuality(commandLine.GetOption("--quality").value_or(std::string())))
					return std::string("--quality needs one of low, medium, high or ultra");
				if (commandLine.HasFlag("--headless"))
					return std::string("--quality needs a window: a headless run draws nothing");
			}
			return CommandLineOptions::FindUnknownArgument(commandLine, c_Arguments);
		}

	}

	ProgramRun GetProgramRun(const CommandLine& commandLine)
	{
		// Runs that end by themselves (servers, checks, screenshots, perf logs) and command lines with a mistake print into
		// the terminal that started them; a person playing in a window leaves it alone.
		if (AsksForHelp(commandLine) || AsksForVersion(commandLine) || commandLine.HasFlag("--headless") || commandLine.HasFlag("--frames")
			|| commandLine.HasFlag("--seconds") || CheckOptions(commandLine))
			return ProgramRun::Console;
		return ProgramRun::Interactive;
	}

	// GameGraphicsService::AsksForRays for the game of a manifest, whose saves lie where GameRuntime will look for them.
	static bool AsksForRays(const GameManifest& manifest, const CommandLine& commandLine)
	{
		const std::optional<std::string> directory = commandLine.GetOption("--save-directory");
		const Scope<SaveDirectory> saves = directory && !directory->empty() ? CreateScope<SaveDirectory>(FileSystem::FromUTF8(*directory))
			: SaveDirectory::ForGame(manifest.Name);
		const std::optional<std::string> quality = commandLine.GetOption("--quality");
		return GameGraphicsService::AsksForRays(manifest.Settings.value_or(ProjectSettingsValues()), *saves, quality ? ParseQuality(*quality) : std::nullopt);
	}

	// Where the game keeps what the graphics driver compiled for its next start: in the player's data folder, or in the folder that
	// takes the saves' place. Runs that end by themselves keep none unless they name one, so that no check depends on what an
	// earlier one left; with a number of frames never, as they prepare nothing either.
	static std::filesystem::path GetPipelineCachePath(const GamePresentation& presentation, const CommandLine& commandLine)
	{
		constexpr const char* c_FileName = "Pipelines.cache";
		if (commandLine.HasFlag("--frames"))
			return {};
		if (const std::optional<std::string> directory = commandLine.GetOption("--save-directory"); directory && !directory->empty())
			return FileSystem::FromUTF8(*directory) / c_FileName;
		if (commandLine.HasFlag("--seconds"))
			return {};
		return Platform::GetUserDataDirectory(presentation.DataDirectoryName) / c_FileName;
	}

	std::optional<ApplicationLaunch> CreateApplication(const CommandLine& commandLine)
	{
		// Answered before anything starts (no log file, no window, no game looked for), like the editor: the usage, the version,
		// and the problem with a command line the runtime does not understand, which ends with c_UsageExitCode. A Console run
		// (GetProgramRun): the terminal that started it shows them.
		if (AsksForHelp(commandLine))
		{
			std::fputs(GetUsage().c_str(), stdout);
			Application::SetStartupExitCode(0);
			return std::nullopt;
		}
		if (AsksForVersion(commandLine))
		{
			// The engine's version and commit, also under an exported game's name: what a bug report about the game needs.
			std::printf("Strata Runtime %s (%s)\n", c_EngineVersion, c_EngineCommit);
			Application::SetStartupExitCode(0);
			return std::nullopt;
		}
		if (const std::optional<std::string> problem = CheckOptions(commandLine))
		{
			std::fprintf(stderr, "%s\n\n%s", problem->c_str(), GetUsage().c_str());
			Application::SetStartupExitCode(CommandLineOptions::c_UsageExitCode);
			return std::nullopt;
		}

		RuntimeOptions options;
		if (std::optional<std::string> game = commandLine.GetOption("--game"))
			options.ManifestPath = FileSystem::FromUTF8(*game);
		else
			options.ManifestPath = GameManifest::FindForExecutable(Platform::GetExecutablePath());

		// The manifest names the game, which also names its data directory (logs, saves), and says what it shows: its title,
		// version and icon (GamePresentation).
		std::string error;
		std::optional<GameManifest> manifest = options.ManifestPath.empty() ? std::nullopt : GameManifest::Load(options.ManifestPath, &error);
		GameManifest unnamed;
		unnamed.Name = "Strata Game";
		unnamed.Version.clear();
		const GamePresentation presentation = GamePresentation::Make(manifest ? *manifest : unnamed, options.ManifestPath, Platform::GetExecutablePath());

		LogSpecification logSpecification;
		logSpecification.LogFile = Platform::GetUserDataDirectory(presentation.DataDirectoryName) / "Logs" / "Game.log";
		Log::Init(logSpecification);
		ST_INFO("{}", presentation.Banner);
		if (!manifest)
		{
			Application::ReportFatalError(presentation.Title, fmt::format("No game to run: {}", options.ManifestPath.empty()
				? std::string("no single .stgame manifest next to the executable (pass --game <file>)") : error), c_GameFilesAdvice);
			return std::nullopt;
		}

		// The options' values were checked above (CheckOptions).
		ApplicationSpecification specification;
		// The title names the game in dialogs (Application::ReportFatalError) and to the graphics driver.
		specification.Name = presentation.Title;
		specification.CommandLineArgs = commandLine;
		// Headless runs the simulation only, like a dedicated server: no window and no GPU, sound mixed without a device.
		// Games have no ImGui.
		specification.Headless = commandLine.HasFlag("--headless");
		if (specification.Headless)
		{
			specification.MaxFrameRate = c_HeadlessFrameRate;
		}
		else
		{
			GraphicsModuleSpecification graphics { .RayTracing = !commandLine.HasFlag("--no-ray-tracing"),
				.ClipDistances = !commandLine.HasFlag("--no-clip-distances"), .PipelineCachePath = GetPipelineCachePath(presentation, commandLine) };
			// Ray tracing takes GPU memory even unused: a game starts with it when its project or its player asks for it.
			if (graphics.RayTracing && !AsksForRays(*manifest, commandLine))
			{
				graphics.RayTracing = false;
				graphics.RayTracingOffReason = "Ray tracing was not started, since nothing in the game asked for it: a graphics option that does takes "
					"effect at the game's next start";
			}
			specification.Modules.push_back(GraphicsModule::Factory(std::move(graphics)));
		}
#if ST_WITH_AUDIO
		specification.Modules.push_back(AudioModule::Factory({ .NullDevice = specification.Headless }));
#endif
		specification.Modules.push_back(ProjectModule::Factory());
		specification.Jobs.BackgroundThreadCount = c_BackgroundThreadCount;
		presentation.ApplyTo(specification.Window);
		specification.Window.Width = manifest->WindowWidth;
		specification.Window.Height = manifest->WindowHeight;
		specification.Window.Fullscreen = manifest->Fullscreen && !commandLine.HasFlag("--windowed");
		specification.Window.VSync = manifest->VSync;
		if (const std::optional<std::pair<uint32_t, uint32_t>> resolution = commandLine.GetSizeOption("--resolution"))
		{
			// A window of exactly that many pixels, whatever the display's scale: perf logs and screenshots that compare
			// across machines and displays.
			specification.Window.Width = resolution->first;
			specification.Window.Height = resolution->second;
			specification.Window.SizeInPixels = true;
			specification.Window.Fullscreen = false;
		}
		if (std::optional<int64_t> frames = commandLine.GetIntOption("--frames"); frames && *frames > 0)
			specification.MaxFrames = static_cast<uint64_t>(*frames);
		options.MaxFrames = specification.MaxFrames;
		// The layer ends a run of game time (the application only counts frames); with --frames too, whichever comes first.
		if (std::optional<int64_t> seconds = commandLine.GetIntOption("--seconds"); seconds && *seconds > 0)
			options.MaxSeconds = static_cast<uint64_t>(*seconds);
		// Megabytes of GPU texture memory the game's assets may keep resident (1 MB = 1048576 bytes).
		if (const std::optional<int64_t> megabytes = commandLine.GetIntOption("--asset-budget-mb"))
			options.TextureBudget = static_cast<uint64_t>(*megabytes) << 20;
		if (std::optional<std::string> screenshot = commandLine.GetOption("--screenshot"))
			options.ScreenshotPath = FileSystem::FromUTF8(*screenshot);
		if (std::optional<std::string> perfLog = commandLine.GetOption("--perf-log"))
			options.PerfLogPath = FileSystem::FromUTF8(*perfLog);
		if (std::optional<std::string> quality = commandLine.GetOption("--quality"))
			options.Quality = ParseQuality(*quality);
		if (std::optional<std::string> saves = commandLine.GetOption("--save-directory"))
		{
			// Saves somewhere else than the player's data directory: tests and tools that must not touch it.
			options.SaveDirectory = FileSystem::FromUTF8(*saves);
			ST_INFO("Keeping the game's save files in {}", FileSystem::ToUTF8(options.SaveDirectory));
		}

		// Games read cooked asset packs and never name the asset pipeline: the composition root registers the engine's
		// modules without it, and the importers are not linked into the runtime.
		ApplicationLaunch launch;
		launch.Create = [specification, options = std::move(options)]() -> Scope<Application>
		{
			return CreateScope<RuntimeApplication>(specification, options);
		};
		return launch;
	}

}
