#include <Strata/Asset/AssetImporter.h>
#include <Strata/Audio/AudioModule.h>
#include <Strata/Core/Application.h>
#include <Strata/Core/CommandLineOptions.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Platform.h>
#include <Strata/Core/SettingsRegistry.h>
#include <Strata/Core/Timer.h>
#include <Strata/Core/Version.h>
#include <Strata/Core/Window.h>
#include <Strata/Engine/EntryPoint.h>
#include <Strata/ImGui/ImGuiLayer.h>
#include <Strata/ImGui/ImGuiModule.h>
#include <Strata/Network/EditorSession.h>
#include <Strata/Project/ProjectModule.h>
#include <Strata/Renderer/GraphicsDevice.h>
#include <Strata/Renderer/GraphicsModule.h>
#include <Strata/Renderer/ImageReader.h>
#include <Strata/Renderer/Renderer.h>

#include "Editor/EditorLogFile.h"
#include "Editor/EditorPreferences.h"
#include "Editor/ExternalEditor.h"
#include "EditorHost.h"
#include "EditorIcon.h"
#include "EditorLayer.h"
#include "UI/EditorFonts.h"
#include "UI/Theme.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Strata
{

	constexpr uint32_t c_HeadlessFrameRate = 60;
	constexpr int64_t c_MaxIdleTimeoutSeconds = 7 * 24 * 60 * 60; // A week
	// The smallest window --window-size asks for: the size the editor's panels are laid out for, which every desktop can make
	// (Windows makes no window narrower than its title bar, about 176 pixels). StrataCLI launch checks the same.
	constexpr uint32_t c_MinWindowWidth = 640;
	constexpr uint32_t c_MinWindowHeight = 360;

	namespace
	{

		// The window icon at every size of c_EditorIconSizes, and the strata mark at 256 pixels for systems that show the
		// program's icon larger than a window's (macOS's Dock takes the largest image), decoded from its PNG: well under a
		// millisecond, and 252 KiB of raw pixels fewer in the executable.
		void SetEditorWindowIcon(Window& window)
		{
			const auto sizes = GetEditorWindowIcon();
			std::vector<WindowIconImage> images(sizes.begin(), sizes.end());
			std::string error;
			const std::optional<ReadbackImage> large = ImageReader::DecodeRGBA8(EmbeddedFiles::GetStrataMark256Png(), &error);
			if (large)
				images.push_back({ large->Width, large->Height, large->Pixels });
			else
				ST_ERROR("The editor's 256-pixel icon does not decode: {}", error);
			window.SetIcon(images);
		}

		// Every option the editor understands (its usage, and what CommandLineOptions::FindUnknownArgument accepts).
		constexpr CommandLineOption c_Arguments[] = {
			{ "--project", "<directory or .stproj>", "Open this project" },
			{ "--commands", "<script.json>", "Run a command script at startup (a JSON array of {command, parameters, expect, bind})" },
			{ "--quit-after-commands", nullptr, "Close once the command script finished" },
			{ "--frames", "<count>", "Stop after this many frames" },
			{ "--screenshot", "<file.png>", "Save the last frame (with --frames or --quit-after-commands)" },
			{ "--headless", nullptr, "Run without a window (rendering stays available for captures)" },
			{ "--no-gpu", nullptr, "Run without a graphics device (implies --headless)" },
			{ "--no-ray-tracing", nullptr, "Draw as on a graphics card without ray tracing" },
			{ "--no-clip-distances", nullptr, "Draw as on a graphics card without clip distances: no planar reflections" },
			{ "--windowed", nullptr, "Open a 1600x900 window instead of a maximized one" },
			{ "--window-size", "<width>x<height>", "Open a window of exactly this many pixels (at least 640x360) instead of a maximized one" },
			{ "--ui-scale", "<factor>", "Draw the UI at this scale instead of the display's (1 is 100%)" },
			{ "--layout", "<file.ini>", "Keep the panel layout in this file" },
			{ "--no-automation", nullptr, "Do not serve automation (StrataCLI, MCP)" },
			{ "--automation-port", "<port>", "Serve automation on this port (0, the default, picks a free one)" },
			{ "--idle-timeout", "<seconds>", "Close after this long without an automation client (0: never)" },
			{ "--imgui-demo", nullptr, "Offer ImGui's demo window in the Help menu" },
			{ "--version", nullptr, "Print the version and the build's commit and exit" },
			{ "--help", nullptr, "Print this help and exit" } };

		std::string GetUsage()
		{
			return CommandLineOptions::FormatUsage("StrataEditor", c_Arguments);
		}

		// The --ui-scale factor, parsed as a JSON number (independent of the C locale, unlike strtof); nullopt when it is not a
		// number within ImGuiLayer's range.
		std::optional<float> ParseUIScale(const std::string& value)
		{
			const nlohmann::json parsed = nlohmann::json::parse(value, nullptr, false);
			const double scale = parsed.is_number() ? parsed.get<double>() : 0.0;
			if (!std::isfinite(scale) || scale < ImGuiLayer::c_MinScale || scale > ImGuiLayer::c_MaxScale)
				return std::nullopt;
			return static_cast<float>(scale);
		}

		// What is wrong with the values of the options that take numbers (FindUnknownArgument made sure they have values).
		std::optional<std::string> CheckValues(const CommandLine& commandLine)
		{
			if (commandLine.HasFlag("--frames"))
			{
				const std::optional<int64_t> frames = commandLine.GetIntOption("--frames");
				if (!frames || *frames <= 0)
					return std::string("--frames expects a positive number of frames");
			}
			if (commandLine.HasFlag("--automation-port"))
			{
				const std::optional<int64_t> port = commandLine.GetIntOption("--automation-port");
				if (!port || *port < 0 || *port > UINT16_MAX)
					return std::string("--automation-port expects a port number from 0 to 65535 (0 picks a free port)");
			}
			if (commandLine.HasFlag("--idle-timeout"))
			{
				const std::optional<int64_t> seconds = commandLine.GetIntOption("--idle-timeout");
				if (!seconds || *seconds < 0 || *seconds > c_MaxIdleTimeoutSeconds)
					return fmt::format("--idle-timeout expects a number of seconds from 0 to {} (0: never)", c_MaxIdleTimeoutSeconds);
			}
			if (commandLine.HasFlag("--ui-scale") && !ParseUIScale(commandLine.GetOption("--ui-scale").value_or(std::string())))
				return fmt::format("--ui-scale expects a factor from {} to {} (1 is 100%)", ImGuiLayer::c_MinScale, ImGuiLayer::c_MaxScale);
			if (commandLine.HasFlag("--window-size"))
			{
				const std::optional<std::pair<uint32_t, uint32_t>> size = commandLine.GetSizeOption("--window-size");
				if (!size || size->first < c_MinWindowWidth || size->second < c_MinWindowHeight)
				{
					return fmt::format("--window-size expects the window's pixels as <width>x<height> (e.g. 1600x900), at least {} wide and {} high, "
						"each at most {}", c_MinWindowWidth, c_MinWindowHeight, CommandLine::c_MaxSizeOption);
				}
				if (commandLine.HasFlag("--headless") || commandLine.HasFlag("--no-gpu"))
					return std::string("--window-size sizes the editor's window: it cannot be combined with --headless or --no-gpu, which open none");
			}
			return std::nullopt;
		}

	}

	// The editor layer's view of the application.
	class ApplicationEditorHost final : public EditorHost
	{
	public:
		explicit ApplicationEditorHost(Application& application)
			: m_Application(application)
		{
		}

		bool IsRunning() const override { return m_Application.IsRunning(); }
		void Close() override { m_Application.Close(); }
		void SetExitCode(int exitCode) override { m_Application.SetExitCode(exitCode); }
		uint64_t GetFrameCount() const override { return m_Application.GetFrameCount(); }
		double GetTime() const override { return Time::GetTime(); }
		std::optional<double> GetProcessUptime() const override { return Platform::GetProcessUptime(); }
		bool HasGraphicsDevice() const override { return GetDevice() != nullptr; }

		std::optional<GraphicsDeviceInfo> GetGraphicsDeviceInfo() const override
		{
			const GraphicsDevice* device = GetDevice();
			return device ? std::optional<GraphicsDeviceInfo>(device->GetInfo()) : std::nullopt;
		}

		bool HasWindow() const override { return m_Application.GetWindow() != nullptr; }

		void SetWindowTitle(const std::string& title) override
		{
			if (Window* window = m_Application.GetWindow())
				window->SetTitle(title);
		}

		glm::uvec2 GetWindowSize() const override
		{
			const Window* window = m_Application.GetWindow();
			return window ? glm::uvec2(window->GetWidth(), window->GetHeight()) : glm::uvec2(0);
		}

		bool IsWindowFocused() const override
		{
			const Window* window = m_Application.GetWindow();
			return window && window->IsFocused();
		}

		float GetUIScale() const override
		{
			const ImGuiModule* imgui = m_Application.GetModules().Find<ImGuiModule>();
			const ImGuiLayer* layer = imgui ? imgui->GetLayer() : nullptr;
			return layer ? layer->GetUIScale() : 1.0f;
		}

		float GetDisplayUIScale() const override
		{
			const ImGuiModule* imgui = m_Application.GetModules().Find<ImGuiModule>();
			const ImGuiLayer* layer = imgui ? imgui->GetLayer() : nullptr;
			return layer ? layer->GetDisplayUIScale() : 1.0f;
		}

		void SetUIScaleFactor(float factor) override
		{
			// The layer's override (--ui-scale) wins over the factor.
			const ImGuiModule* imgui = m_Application.GetModules().Find<ImGuiModule>();
			if (ImGuiLayer* layer = imgui ? imgui->GetLayer() : nullptr)
				layer->SetContentScaleFactor(factor);
		}

		void SetMaxFrameRate(uint32_t framesPerSecond) override { m_Application.SetMaxFrameRate(framesPerSecond); }
		uint32_t GetMaxFrameRate() const override { return m_Application.GetMaxFrameRate(); }
		double GetLastFrameWorkTime() const override { return m_Application.GetLastFrameWorkTime(); }
		bool OpenWithDefaultApplication(const std::filesystem::path& file) override { return Platform::OpenWithDefaultApplication(FileSystem::ToUTF8(file)); }

		void RequestScreenshot(std::function<void(const ReadbackImage&)> callback) override
		{
			if (GraphicsModule* graphics = m_Application.GetModules().Find<GraphicsModule>())
			{
				graphics->RequestBackBufferCapture(std::move(callback));
				return;
			}
			// Nothing will ever be rendered: the answer is an empty image, on the next frame as a capture's would be.
			m_Application.SubmitToMainThread([callback = std::move(callback)]() { callback(ReadbackImage()); });
		}

		void RequestWindowReadback(const glm::uvec4& region, WindowReadbackCallback callback) override
		{
			if (GraphicsModule* graphics = m_Application.GetModules().Find<GraphicsModule>())
			{
				graphics->RequestBackBufferReadback(TextureReadbackRegion { region.x, region.y, region.z, region.w }, std::move(callback));
				return;
			}
			m_Application.SubmitToMainThread([callback = std::move(callback)]() { callback(ReadbackImage(), "this editor runs without a graphics device"); });
		}
	private:
		GraphicsDevice* GetDevice() const
		{
			const GraphicsModule* graphics = m_Application.GetModules().Find<GraphicsModule>();
			return graphics ? graphics->GetDevice() : nullptr;
		}
	private:
		Application& m_Application;
	};

	class EditorApplication : public Application
	{
	public:
		EditorApplication(const ApplicationSpecification& specification, const EditorOptions& options)
			: Application(specification)
		{
			if (Window* window = GetWindow())
				SetEditorWindowIcon(*window);
			if (!IsRunning())
				return;
			if (!HasRequestedPixels(specification))
				return;
			// The editor's look: the Bedrock theme at the UI scale, and its own fonts (ImGui's built-in font is never used).
			const ImGuiModule* imguiModule = GetModules().Find<ImGuiModule>();
			if (ImGuiLayer* imgui = imguiModule ? imguiModule->GetLayer() : nullptr)
			{
				if (options.UIScale)
					imgui->SetContentScaleOverride(*options.UIScale);
				imgui->SetStyleCallback(UI::ApplyTheme);
				if (UI::EditorFonts::Load())
					UI::EditorFonts::BeginLoadingFallback();
				else
					ST_ERROR("The editor's fonts are unavailable; the UI uses ImGui's default font");
			}
			// The layer owns its host; the application outlives its layers.
			PushLayer(new EditorLayer(options, CreateScope<ApplicationEditorHost>(*this)));
		}
	private:
		// --window-size promises a window of exactly that many pixels, so that its pictures have that size: a window the system
		// made another size (Windows shrinks one larger than the display to fit it; a display whose scale is 2, a Retina one,
		// makes only even sizes) ends the start, as a failure, instead of giving pictures of another size. False then, the
		// application closing with exit code 1.
		bool HasRequestedPixels(const ApplicationSpecification& specification)
		{
			const Window* window = GetWindow();
			if (!window || !specification.Window.SizeInPixels)
				return true;
			const glm::uvec2 requested(specification.Window.Width, specification.Window.Height);
			const glm::uvec2 pixels = window->GetFramebufferSize();
			const glm::uvec2 windowSize(window->GetWidth(), window->GetHeight());
			const WindowPixelsMatch match = MatchWindowPixels(requested, pixels, windowSize);
			if (match == WindowPixelsMatch::Exact)
				return true;
			if (match == WindowPixelsMatch::NearestOfScale)
			{
				const double scale = static_cast<double>(pixels.x) / static_cast<double>(windowSize.x);
				ReportFatalError(specification.Name, fmt::format("{} cannot start: the display's scale ({:.3g} pixels to a point) makes no window of {} x {} "
					"pixels (--window-size); the nearest it makes is {} x {}.", specification.Name, scale, requested.x, requested.y, pixels.x, pixels.y),
					fmt::format("Ask for {}x{}, or another size the display's scale makes, or leave out --window-size.", pixels.x, pixels.y));
			}
			else
			{
				ReportFatalError(specification.Name, fmt::format("{} cannot start: the display cannot hold a window of {} x {} pixels (--window-size), "
					"the system made it {} x {}.", specification.Name, requested.x, requested.y, pixels.x, pixels.y),
					"Ask for a window that fits on the display, or leave out --window-size.");
			}
			SetExitCode(1);
			Close();
			return false;
		}
	};

	ProgramRun GetProgramRun(const CommandLine& commandLine)
	{
		// What it prints is the point: information, a usage error, and the log of runs that tools and command scripts drive
		// (they end by themselves or through automation), among them --window-size's pictures of a fixed size: a start that
		// fails there (a window the display cannot hold) ends at once with its reason in the output, never in a dialog that
		// waits for a person while the tool waits for the editor (StrataCLI launch discards the output). A person's window
		// leaves the terminal it was started from alone.
		if (commandLine.HasFlag("--help") || commandLine.HasFlag("-h") || commandLine.HasFlag("--version"))
			return ProgramRun::Console;
		if (CommandLineOptions::FindUnknownArgument(commandLine, c_Arguments) || CheckValues(commandLine))
			return ProgramRun::Console;
		for (const char* scripted : { "--headless", "--no-gpu", "--frames", "--commands", "--quit-after-commands", "--window-size" })
		{
			if (commandLine.HasFlag(scripted))
				return ProgramRun::Console;
		}
		return ProgramRun::Interactive;
	}

	std::optional<ApplicationLaunch> CreateApplication(const CommandLine& commandLine)
	{
		// Answered before anything starts: no log file, window or automation session.
		if (commandLine.HasFlag("--help") || commandLine.HasFlag("-h"))
		{
			std::fputs(GetUsage().c_str(), stdout);
			Application::SetStartupExitCode(0);
			return std::nullopt;
		}
		if (commandLine.HasFlag("--version"))
		{
			std::printf("Strata Editor %s (%s)\n", c_EngineVersion, c_EngineCommit);
			Application::SetStartupExitCode(0);
			return std::nullopt;
		}
		std::optional<std::string> problem = CommandLineOptions::FindUnknownArgument(commandLine, c_Arguments);
		if (!problem)
			problem = CheckValues(commandLine);
		if (problem)
		{
			std::fprintf(stderr, "%s\n\n%s", problem->c_str(), GetUsage().c_str());
			Application::SetStartupExitCode(CommandLineOptions::c_UsageExitCode);
			return std::nullopt;
		}

		const std::filesystem::path userData = Platform::GetUserDataDirectory("Strata");

		// The session directory is made private before the log goes into it (ChooseEditorLogFile).
		const EditorLogFile logFile = ChooseEditorLogFile(userData);
		LogSpecification logSpecification;
		logSpecification.LogFile = logFile.File;
		Log::Init(logSpecification);
		ST_INFO("Strata Editor {} ({})", c_EngineVersion, Platform::GetName());
		if (!logFile.Problem.empty())
			ST_WARN("{}", logFile.Problem);

		EditorOptions options;
		options.ShowImGuiDemo = commandLine.HasFlag("--imgui-demo");
		if (std::optional<std::string> project = commandLine.GetOption("--project"))
			options.ProjectPath = FileSystem::FromUTF8(*project);
		if (std::optional<std::string> screenshot = commandLine.GetOption("--screenshot"))
			options.ScreenshotPath = FileSystem::FromUTF8(*screenshot);
		if (std::optional<std::string> commands = commandLine.GetOption("--commands"))
			options.CommandScript = FileSystem::FromUTF8(*commands);
		// Scripted runs whose length is unknown (script builds) end when their command script has finished.
		options.QuitAfterCommands = commandLine.HasFlag("--quit-after-commands");
		// The projects a person or an agent opens go to the user's recent projects (a private session's, STRATA_SESSION_DIR,
		// its own, as the preferences below); scripted runs only read them.
		options.RecentProjectsFile = RecentProjects::GetDefaultFile().value_or(std::filesystem::path());
		options.RecentProjectsReadOnly = !options.CommandScript.empty() || commandLine.GetIntOption("--frames").has_value();
		// The person's preferences, such as the code editor for script sources; 0.5.0's settings file is only imported from.
		options.PreferencesFile = EditorPreferences::GetDefaultFile().value_or(std::filesystem::path());
		options.EditorSettingsFile = ExternalEditor::GetDefaultSettingsFile().value_or(std::filesystem::path());
		// Only read: project.rename says when players of the old name have saves on this machine.
		options.PlayerDataDirectory = EditorContext::GetDefaultPlayerDataDirectory().value_or(std::filesystem::path());

		// Automation (StrataCLI, MCP): on by default, on a free loopback port unless --automation-port picks one. The values
		// of the options were checked before anything started (CheckValues).
		options.EnableAutomation = !commandLine.HasFlag("--no-automation");
		if (const std::optional<int64_t> port = commandLine.GetIntOption("--automation-port"))
			options.AutomationPort = static_cast<uint16_t>(*port);
		// Editors started by tools close themselves once no client has been connected for this long.
		if (const std::optional<int64_t> seconds = commandLine.GetIntOption("--idle-timeout"))
			options.IdleTimeout = std::chrono::seconds(*seconds);
		// A fixed UI scale instead of the display's (e.g. 1 to check the UI at 100% on a 150% display).
		if (const std::optional<std::string> scale = commandLine.GetOption("--ui-scale"))
			options.UIScale = ParseUIScale(*scale);

		ApplicationSpecification specification;
		specification.Name = "Strata Editor";
		specification.CommandLineArgs = commandLine;
		// --no-gpu: automation that needs no rendering (export, asset processing) on machines without a GPU.
		const bool graphics = !commandLine.HasFlag("--no-gpu");
		specification.Headless = commandLine.HasFlag("--headless") || !graphics;
		// Without a window there is no vsync: a headless editor waiting for automation would otherwise spin a CPU core,
		// and playing scenes advance about as they would in a 60 Hz game.
		if (specification.Headless)
			specification.MaxFrameRate = c_HeadlessFrameRate;
		// The modules: the device (offscreen when headless, for captures and thumbnails), sound (mixed without a device when
		// headless), the UI in a window, the project.
		if (graphics)
		{
			// Kept like the preferences: a private session's with it, and a scripted run (a fixed number of frames) keeps none.
			std::filesystem::path pipelines;
			if (const std::optional<std::filesystem::path> session = EditorSession::GetSessionDirectoryOverride())
				pipelines = *session / "Pipelines.cache";
			else if (!options.RecentProjectsReadOnly)
				pipelines = userData / "Pipelines.cache";
			specification.Modules.push_back(GraphicsModule::Factory({ .RayTracing = !commandLine.HasFlag("--no-ray-tracing"),
				.ClipDistances = !commandLine.HasFlag("--no-clip-distances"), .PipelineCachePath = std::move(pipelines) }));
		}
		specification.Modules.push_back(AudioModule::Factory({ .NullDevice = specification.Headless }));
		if (!specification.Headless)
		{
			// The panel layout: --layout picks the file; otherwise the user's, except in scripted runs (a fixed number of
			// frames), which never overwrite it.
			ImGuiModuleSpecification imgui;
			if (std::optional<std::string> layout = commandLine.GetOption("--layout"))
				imgui.LayoutFile = FileSystem::FromUTF8(*layout);
			else if (!commandLine.GetIntOption("--frames"))
				imgui.LayoutFile = userData / "EditorLayout.ini";
			specification.Modules.push_back(ImGuiModule::Factory(std::move(imgui)));
		}
		specification.Modules.push_back(ProjectModule::Factory());
		specification.Window.Title = "Strata Editor";
		specification.Window.Width = 1600;
		specification.Window.Height = 900;
		specification.Window.Maximized = !commandLine.HasFlag("--windowed");
		// A window of exactly that many pixels, whatever the display's scale: screenshots of the editor that compare across
		// machines and displays (editor.screenshot).
		if (const std::optional<std::pair<uint32_t, uint32_t>> size = commandLine.GetSizeOption("--window-size"))
		{
			specification.Window.Width = size->first;
			specification.Window.Height = size->second;
			specification.Window.SizeInPixels = true;
			specification.Window.Maximized = false;
		}
		if (const std::optional<int64_t> frames = commandLine.GetIntOption("--frames"))
			specification.MaxFrames = static_cast<uint64_t>(*frames);
		options.MaxFrames = specification.MaxFrames;
		options.Headless = specification.Headless;
		// The project opens at once and its assets are scanned in the background, so that the automation session is published
		// within the startup (StrataCLI launch waits for the scan and the start scene); a person's window shows the start scene
		// loading. Scripted runs start with it open.
		options.OpenStartSceneInBackground = !options.MaxFrames && options.CommandScript.empty();

		// The editor imports assets: the composition root registers the modules with the asset pipeline.
		ApplicationLaunch launch;
		launch.Registration.AssetPipeline = RegisterAssetPipeline;
		// The editor's preference sections, beside the modules' settings sections.
		launch.Registration.Extra.push_back([]() { EditorPreferences::RegisterSections(SettingsRegistry::GetProcessRegistry()); });
		launch.Create = [specification, options]() -> Scope<Application> { return CreateScope<EditorApplication>(specification, options); };
		return launch;
	}

}
