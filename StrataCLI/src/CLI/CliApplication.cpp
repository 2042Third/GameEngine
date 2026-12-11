#include "CLI/CliApplication.h"

#include "CLI/EditorLauncher.h"
#include "CLI/ImageOutput.h"
#include "CLI/McpServer.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Log.h"
#include "Strata/Core/Platform.h"
#include "Strata/Core/Version.h"
#include "Strata/Network/JsonRpc.h"
#include "Strata/Network/Socket.h"

#include <nlohmann/json.hpp>
#include <spdlog/sinks/stdout_sinks.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <istream>
#include <iterator>
#include <mutex>
#include <ostream>
#include <string_view>

namespace Strata::CLI
{

	namespace
	{

		constexpr std::chrono::milliseconds c_DefaultCallTimeout = std::chrono::milliseconds(30000);
		constexpr int64_t c_MaxIdleTimeoutSeconds = 7 * 24 * 60 * 60; // A week, as the editor accepts
		// The editor's --window-size and --ui-scale as it takes them (EditorApplication's CheckValues): the CLI checks them before
		// it starts the editor, whose output a launch discards.
		constexpr int64_t c_MinWindowWidth = 640;
		constexpr int64_t c_MinWindowHeight = 360;
		constexpr double c_MinUIScale = 0.5; // ImGuiLayer::c_MinScale
		constexpr double c_MaxUIScale = 4.0; // ImGuiLayer::c_MaxScale
		constexpr const char* c_EditorPortVariable = "STRATA_EDITOR_PORT";
		constexpr const char* c_EditorTokenVariable = "STRATA_EDITOR_TOKEN";

		struct OptionDefinition
		{
			std::string_view Name;
			bool TakesValue = false;
		};

		constexpr OptionDefinition c_Options[] = {
			{ "--project", true },
			{ "--editor", true },
			{ "--host", true },
			{ "--port", true },
			{ "--token", true },
			{ "--timeout", true },
			{ "--wait-timeout", true },
			{ "--save-image", true },
			{ "--idle-timeout", true },
			{ "--window-size", true },
			{ "--ui-scale", true },
			{ "--layout", true },
			{ "--stall-timeout", true },
			{ "--no-wait-scan", false },
			{ "--toolsets", true },
			{ "--headless", false },
			{ "--no-gpu", false },
			{ "--json", false },
			{ "--verbose", false },
			{ "--help", false },
			{ "-h", false },
			{ "--version", false }
		};

		std::optional<int64_t> ParseInteger(std::string_view text)
		{
			int64_t value = 0;
			const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
			if (text.empty() || error != std::errc() || end != text.data() + text.size())
				return std::nullopt;
			return value;
		}

		std::optional<uint16_t> ParsePort(std::string_view text)
		{
			const std::optional<int64_t> value = ParseInteger(text);
			if (!value || *value < 1 || *value > UINT16_MAX)
				return std::nullopt;
			return static_cast<uint16_t>(*value);
		}

		std::filesystem::path ToAbsolutePath(const std::string& utf8Path)
		{
			const std::filesystem::path path = FileSystem::FromUTF8(utf8Path);
			std::error_code error;
			std::filesystem::path absolute = std::filesystem::absolute(path, error);
			return (error ? path : absolute).lexically_normal();
		}

		std::string PrettyPrint(const nlohmann::json& value)
		{
			return value.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
		}

		int ReportCallFailure(const RpcResult& result, std::ostream& errorOutput)
		{
			const RpcError& error = result.GetError();
			nlohmann::json description = nlohmann::json { { "code", error.Code }, { "message", error.Message } };
			if (!error.Data.is_null())
				description["data"] = error.Data;
			errorOutput << PrettyPrint(description) << "\n";

			// A timeout is not a lost editor: the command may still be running, and starting another editor would be wrong.
			if (error.Code == JsonRpc::ErrorCode::Timeout)
				return ExitCode::Timeout;
			return error.Code == JsonRpc::ErrorCode::ConnectionClosed ? ExitCode::ConnectionFailure : ExitCode::RpcError;
		}

		int ReportUsageError(const std::string& message, std::ostream& errorOutput)
		{
			errorOutput << "error: " << message << "\n\nRun 'StrataCLI --help' for usage.\n";
			return ExitCode::UsageError;
		}

		std::chrono::milliseconds GetCallTimeout(const CliArguments& arguments)
		{
			return arguments.TimeoutMilliseconds ? std::chrono::milliseconds(*arguments.TimeoutMilliseconds) : c_DefaultCallTimeout;
		}

		// Connects for a one-shot command, printing the reason on failure.
		bool ConnectForCommand(EditorConnection& connection, std::ostream& errorOutput)
		{
			if (connection.EnsureConnected())
				return true;
			errorOutput << "error: " << connection.GetLastError() << "\n";
			return false;
		}

		// The params argument of 'call': JSON text, "-" for JSON read from the input stream, or "@<file>" for a JSON file
		// (quoting JSON on a command line is error-prone, especially on Windows).
		std::optional<nlohmann::json> ReadParams(const std::string& argument, std::istream& input, std::string& error)
		{
			std::string text;
			std::string source = "params";
			if (argument == "-")
			{
				text.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
				source = "the params read from standard input";
			}
			else if (argument.starts_with('@'))
			{
				const std::filesystem::path file = ToAbsolutePath(argument.substr(1));
				std::optional<std::string> contents = FileSystem::ReadText(file);
				if (!contents)
				{
					error = fmt::format("cannot read the params file '{}'", FileSystem::ToUTF8(file));
					return std::nullopt;
				}
				text = std::move(*contents);
				source = fmt::format("the params file '{}'", FileSystem::ToUTF8(file));
			}
			else
			{
				text = argument;
			}

			// Windows tools (e.g. PowerShell 5's Set-Content and Out-File) like to write byte order marks.
			if (text.starts_with("\xEF\xBB\xBF"))
				text.erase(0, 3);
			else if (text.starts_with("\xFF\xFE") || text.starts_with("\xFE\xFF"))
			{
				error = fmt::format("{} is UTF-16 text; write it as UTF-8", source);
				return std::nullopt;
			}

			std::optional<nlohmann::json> parsed = JsonRpc::Parse(text);
			if (!parsed || (!parsed->is_object() && !parsed->is_array()))
			{
				error = fmt::format("{} must be a JSON object or array", source);
				return std::nullopt;
			}
			return parsed;
		}

		int RunCallCommand(const CliArguments& arguments, std::istream& input, std::ostream& output, std::ostream& errorOutput)
		{
			if (arguments.Positionals.empty() || arguments.Positionals.size() > 2)
				return ReportUsageError("'call' expects <method> [params-json | - | @file]", errorOutput);

			std::string error;
			nlohmann::json params = nlohmann::json::object();
			if (arguments.Positionals.size() == 2)
			{
				std::optional<nlohmann::json> parsed = ReadParams(arguments.Positionals[1], input, error);
				if (!parsed)
					return ReportUsageError(error, errorOutput);
				params = std::move(*parsed);
			}

			std::optional<EditorConnectionOptions> options = BuildConnectionOptions(arguments, error);
			if (!options)
				return ReportUsageError(error, errorOutput);

			EditorConnection connection(std::move(*options));
			if (!ConnectForCommand(connection, errorOutput))
				return ExitCode::ConnectionFailure;

			const RpcResult result = connection.Call(arguments.Positionals[0], params, GetCallTimeout(arguments));
			if (result.IsError())
				return ReportCallFailure(result, errorOutput);

			nlohmann::json value = result.GetValue();
			if (arguments.SaveImage)
			{
				if (!SaveResultImage(value, ToAbsolutePath(*arguments.SaveImage), error))
				{
					errorOutput << "error: " << error << "\n";
					return ExitCode::OutputError;
				}
			}
			output << PrettyPrint(value) << "\n";
			return ExitCode::Success;
		}

		int RunListCommand(const CliArguments& arguments, std::ostream& output, std::ostream& errorOutput)
		{
			if (!arguments.Positionals.empty())
				return ReportUsageError("'list' takes no arguments", errorOutput);

			std::string error;
			std::optional<EditorConnectionOptions> options = BuildConnectionOptions(arguments, error);
			if (!options)
				return ReportUsageError(error, errorOutput);

			EditorConnection connection(std::move(*options));
			if (!ConnectForCommand(connection, errorOutput))
				return ExitCode::ConnectionFailure;

			const RpcResult result = connection.Call("rpc.listMethods", nlohmann::json::object(), GetCallTimeout(arguments));
			if (result.IsError())
				return ReportCallFailure(result, errorOutput);

			if (arguments.Json)
			{
				output << PrettyPrint(result.GetValue()) << "\n";
				return ExitCode::Success;
			}

			const nlohmann::json& value = result.GetValue();
			const auto methods = value.is_object() ? value.find("methods") : value.end();
			if (methods == value.end() || !methods->is_array())
			{
				errorOutput << "error: the editor returned a malformed method list\n";
				return ExitCode::RpcError;
			}

			std::vector<std::pair<std::string, std::string>> rows;
			size_t nameWidth = 0;
			for (const nlohmann::json& method : *methods)
			{
				const auto name = method.is_object() ? method.find("name") : method.end();
				if (name == method.end() || !name->is_string())
					continue;
				const auto description = method.find("description");
				rows.emplace_back(name->get<std::string>(), description != method.end() && description->is_string() ? description->get<std::string>() : std::string());
				nameWidth = std::max(nameWidth, rows.back().first.size());
			}

			for (const auto& [name, description] : rows)
				output << name << std::string(nameWidth - name.size() + 2, ' ') << description << "\n";
			return ExitCode::Success;
		}

		int RunStatusCommand(const CliArguments& arguments, std::ostream& output, std::ostream& errorOutput)
		{
			if (!arguments.Positionals.empty())
				return ReportUsageError("'status' takes no arguments", errorOutput);

			std::string error;
			std::optional<EditorConnectionOptions> options = BuildConnectionOptions(arguments, error);
			if (!options)
				return ReportUsageError(error, errorOutput);

			EditorConnection connection(std::move(*options));
			const bool connected = connection.EnsureConnected();

			nlohmann::json status = connection.DescribeStatus();
			nlohmann::json sessions = nlohmann::json::array();
			if (const std::optional<std::filesystem::path> sessionDirectory = connection.GetSessionDirectory())
			{
				for (const EditorSessionInfo& session : EditorSession::FindSessions(*sessionDirectory))
					sessions.push_back(DescribeSession(session));
			}
			status["knownSessions"] = std::move(sessions);

			output << PrettyPrint(status) << "\n";
			return connected ? ExitCode::Success : ExitCode::ConnectionFailure;
		}

		int RunLaunchCommand(const CliArguments& arguments, std::ostream& output, std::ostream& errorOutput)
		{
			if (!arguments.Positionals.empty())
				return ReportUsageError("'launch' takes no positional arguments", errorOutput);

			EditorLaunchSpecification specification;
			specification.EditorPath = ResolveEditorPath(arguments.Editor);
			if (arguments.Project)
				specification.ProjectDirectory = ToAbsolutePath(*arguments.Project);
			specification.Headless = arguments.Headless;
			specification.NoGpu = arguments.NoGpu;
			if (arguments.WindowSize && (arguments.Headless || arguments.NoGpu))
				return ReportUsageError("--window-size sizes the editor's window: it cannot be combined with --headless or --no-gpu", errorOutput);
			specification.WindowSize = arguments.WindowSize.value_or(std::string());
			specification.UIScale = arguments.UIScale;
			// A layout is the window's panels, so an editor without a window has none to keep. Agents told to always pass
			// --layout still get their editor: the option is ignored with a note on stderr (stdout stays the session).
			if (arguments.Layout && (arguments.Headless || arguments.NoGpu))
				errorOutput << "Note: --layout is ignored: an editor started with " << (arguments.NoGpu ? "--no-gpu" : "--headless")
							<< " has no window, so no panel layout\n";
			else if (arguments.Layout)
				specification.LayoutFile = ToAbsolutePath(*arguments.Layout);
			if (arguments.IdleTimeoutSeconds && *arguments.IdleTimeoutSeconds > 0)
				specification.IdleTimeout = std::chrono::seconds(*arguments.IdleTimeoutSeconds);
			if (arguments.WaitTimeoutMilliseconds)
				specification.WaitTimeout = std::chrono::milliseconds(*arguments.WaitTimeoutMilliseconds);
			if (arguments.StallTimeoutSeconds)
				specification.StallTimeout = std::chrono::seconds(*arguments.StallTimeoutSeconds);
			specification.WaitForProject = !arguments.NoWaitScan;
			// How far the project is, for the person waiting (stdout stays the session's description).
			specification.OnProgress = [&errorOutput](const EditorStartupProgress& progress)
			{
				errorOutput << progress.Message << "\n";
				errorOutput.flush();
			};

			const EditorLaunchResult result = LaunchEditor(specification);
			if (!result.Success)
			{
				errorOutput << "error: " << result.Error << "\n";
				return ExitCode::ConnectionFailure;
			}

			// The token stays in the private session file; printing it would expose it in logs and terminals.
			output << PrettyPrint(DescribeSession(result.Session)) << "\n";
			return ExitCode::Success;
		}

		int RunMcpCommand(const CliArguments& arguments, std::istream& input, std::ostream& output, std::ostream& errorOutput)
		{
			if (!arguments.Positionals.empty())
				return ReportUsageError("'mcp' takes no positional arguments", errorOutput);

			std::string error;
			std::optional<EditorConnectionOptions> options = BuildConnectionOptions(arguments, error);
			if (!options)
				return ReportUsageError(error, errorOutput);

			McpServerSpecification specification;
			specification.Connection = std::move(*options);
			// Until the MCP client names itself (initialize's clientInfo).
			specification.Connection.ClientName = "StrataCLI mcp";
			specification.EditorPath = arguments.Editor;
			if (arguments.TimeoutMilliseconds)
				specification.CallTimeout = std::chrono::milliseconds(*arguments.TimeoutMilliseconds);
			if (arguments.WaitTimeoutMilliseconds)
				specification.LaunchTimeout = std::chrono::milliseconds(*arguments.WaitTimeoutMilliseconds);
			if (arguments.IdleTimeoutSeconds)
				specification.LaunchIdleTimeout = std::chrono::seconds(*arguments.IdleTimeoutSeconds);
			if (arguments.StallTimeoutSeconds)
				specification.LaunchStallTimeout = std::chrono::seconds(*arguments.StallTimeoutSeconds);
			if (arguments.Toolsets)
				specification.Toolsets = *arguments.Toolsets;

			std::mutex outputMutex;
			McpServer server(std::move(specification), [&output, &outputMutex](const std::string& message)
			{
				std::scoped_lock<std::mutex> lock(outputMutex);
				output << message << '\n';
				output.flush();
			});

			ST_INFO("StrataCLI {} serving MCP on stdin/stdout", c_EngineVersion);
			RunMcpServer(server, input);
			return ExitCode::Success;
		}

	}

	std::optional<CliArguments> ParseCliArguments(const std::vector<std::string>& arguments, std::string& error)
	{
		CliArguments result;
		bool optionsEnded = false;
		for (size_t index = 0; index < arguments.size(); index++)
		{
			const std::string& argument = arguments[index];
			const bool isOption = !optionsEnded && argument.size() > 1 && argument[0] == '-';
			if (!isOption)
			{
				if (result.Command.empty())
					result.Command = argument;
				else
					result.Positionals.push_back(argument);
				continue;
			}

			if (argument == "--")
			{
				optionsEnded = true;
				continue;
			}

			std::string name = argument;
			std::optional<std::string> inlineValue;
			if (const size_t equals = argument.find('='); equals != std::string::npos && argument.starts_with("--"))
			{
				name = argument.substr(0, equals);
				inlineValue = argument.substr(equals + 1);
			}

			const OptionDefinition* definition = nullptr;
			for (const OptionDefinition& option : c_Options)
			{
				if (option.Name == name)
					definition = &option;
			}
			if (!definition)
			{
				error = fmt::format("unknown option '{}'", name);
				return std::nullopt;
			}

			std::string value;
			if (definition->TakesValue)
			{
				if (inlineValue)
					value = *inlineValue;
				else if (index + 1 < arguments.size())
					value = arguments[++index];
				else
				{
					error = fmt::format("option '{}' requires a value", name);
					return std::nullopt;
				}
			}
			else if (inlineValue)
			{
				error = fmt::format("option '{}' does not take a value", name);
				return std::nullopt;
			}

			if (name == "--project")
				result.Project = value;
			else if (name == "--editor")
				result.Editor = value;
			else if (name == "--host")
				result.Host = value;
			else if (name == "--token")
				result.Token = value;
			else if (name == "--port")
			{
				result.Port = ParsePort(value);
				if (!result.Port)
				{
					error = fmt::format("'{}' is not a valid port (1-65535)", value);
					return std::nullopt;
				}
			}
			else if (name == "--timeout" || name == "--wait-timeout")
			{
				std::optional<int64_t> milliseconds = ParseInteger(value);
				if (!milliseconds || *milliseconds <= 0)
				{
					error = fmt::format("{} expects a positive number of milliseconds, got '{}'", name, value);
					return std::nullopt;
				}
				// Longer waits are clamped like every socket timeout, which keeps deadline arithmetic from overflowing.
				milliseconds = std::min(*milliseconds, static_cast<int64_t>(c_MaxSocketTimeout.count()));
				if (name == "--timeout")
					result.TimeoutMilliseconds = milliseconds;
				else
					result.WaitTimeoutMilliseconds = milliseconds;
			}
			else if (name == "--save-image")
				result.SaveImage = value;
			else if (name == "--window-size")
			{
				// <width>x<height>, at least 640x360 and each at most 65535, as the editor takes it (CommandLine::GetSizeOption).
				const size_t separator = value.find('x');
				const std::optional<int64_t> width = separator == std::string::npos ? std::nullopt : ParseInteger(std::string_view(value).substr(0, separator));
				const std::optional<int64_t> height = separator == std::string::npos ? std::nullopt : ParseInteger(std::string_view(value).substr(separator + 1));
				if (!width || !height || *width < c_MinWindowWidth || *height < c_MinWindowHeight || *width > UINT16_MAX || *height > UINT16_MAX)
				{
					error = fmt::format("--window-size expects the window's pixels as <width>x<height> (e.g. 1600x900), at least {} wide and {} high, "
						"got '{}'", c_MinWindowWidth, c_MinWindowHeight, value);
					return std::nullopt;
				}
				result.WindowSize = fmt::format("{}x{}", *width, *height);
			}
			else if (name == "--ui-scale")
			{
				// A number, read as JSON as the editor reads it (independent of the C locale).
				const nlohmann::json parsed = nlohmann::json::parse(value, nullptr, false);
				const double scale = parsed.is_number() ? parsed.get<double>() : 0.0;
				if (!std::isfinite(scale) || scale < c_MinUIScale || scale > c_MaxUIScale)
				{
					error = fmt::format("--ui-scale expects a factor from {} to {} (1 is 100%), got '{}'", c_MinUIScale, c_MaxUIScale, value);
					return std::nullopt;
				}
				result.UIScale = static_cast<float>(scale);
			}
			else if (name == "--layout")
			{
				if (value.empty())
				{
					error = "--layout expects the path of the editor's panel layout file (e.g. Layout.ini)";
					return std::nullopt;
				}
				result.Layout = value;
			}
			else if (name == "--idle-timeout")
			{
				const std::optional<int64_t> seconds = ParseInteger(value);
				if (!seconds || *seconds < 0 || *seconds > c_MaxIdleTimeoutSeconds)
				{
					error = fmt::format("--idle-timeout expects a number of seconds from 0 to {} (0: never), got '{}'", c_MaxIdleTimeoutSeconds, value);
					return std::nullopt;
				}
				result.IdleTimeoutSeconds = seconds;
			}
			else if (name == "--stall-timeout")
			{
				const std::optional<int64_t> seconds = ParseInteger(value);
				if (!seconds || *seconds <= 0 || *seconds > c_MaxIdleTimeoutSeconds)
				{
					error = fmt::format("--stall-timeout expects a number of seconds from 1 to {}, got '{}'", c_MaxIdleTimeoutSeconds, value);
					return std::nullopt;
				}
				result.StallTimeoutSeconds = seconds;
			}
			else if (name == "--no-wait-scan")
				result.NoWaitScan = true;
			else if (name == "--toolsets")
			{
				// A comma-separated list of toolset names, or "all".
				std::vector<std::string> toolsets;
				size_t start = 0;
				while (start <= value.size())
				{
					const size_t comma = value.find(',', start);
					const std::string toolset = value.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
					if (toolset.empty())
					{
						error = fmt::format("--toolsets expects toolset names separated by commas (e.g. core,scene) or all, got '{}'", value);
						return std::nullopt;
					}
					toolsets.push_back(toolset);
					if (comma == std::string::npos)
						break;
					start = comma + 1;
				}
				result.Toolsets = std::move(toolsets);
			}
			else if (name == "--headless")
				result.Headless = true;
			else if (name == "--no-gpu")
				result.NoGpu = true;
			else if (name == "--json")
				result.Json = true;
			else if (name == "--verbose")
				result.Verbose = true;
			else if (name == "--help" || name == "-h")
				result.Help = true;
			else if (name == "--version")
				result.Version = true;
		}
		return result;
	}

	std::optional<EditorConnectionOptions> BuildConnectionOptions(const CliArguments& arguments, std::string& error)
	{
		EditorConnectionOptions options;
		if (arguments.Host)
			options.Host = *arguments.Host;

		if (arguments.Port)
		{
			options.Port = arguments.Port;
			options.Token = arguments.Token ? *arguments.Token : Platform::GetEnvVar(c_EditorTokenVariable).value_or(std::string());
		}
		else if (const std::optional<std::string> environmentPort = Platform::GetEnvVar(c_EditorPortVariable); environmentPort && !environmentPort->empty())
		{
			options.Port = ParsePort(*environmentPort);
			if (!options.Port)
			{
				error = fmt::format("{} ('{}') is not a valid port", c_EditorPortVariable, *environmentPort);
				return std::nullopt;
			}
			options.Token = arguments.Token ? *arguments.Token : Platform::GetEnvVar(c_EditorTokenVariable).value_or(std::string());
		}
		else if (arguments.Token)
		{
			error = "--token requires --port (discovered editor sessions provide their own token)";
			return std::nullopt;
		}
		else if (arguments.Host)
		{
			error = "--host requires --port (discovered editor sessions are reached at the loopback address they record)";
			return std::nullopt;
		}

		// An explicit endpoint has no session file to take the token from, and the editor accepts no connection
		// without one.
		if (options.Port && options.Token.empty())
		{
			error = fmt::format("An explicit editor endpoint needs its session token: set {} (or pass --token)", c_EditorTokenVariable);
			return std::nullopt;
		}

		if (arguments.Project)
			options.ProjectDirectory = ToAbsolutePath(*arguments.Project);
		// The editor shows who is connected and journals which client ran each command.
		options.ClientName = "StrataCLI";
		return options;
	}

	std::string GetUsageText()
	{
		return fmt::format(
			"StrataCLI {} - command-line client for the Strata editor automation API\n"
			"\n"
			"Usage:\n"
			"  StrataCLI call <method> [params] [connection options] [--timeout <ms>] [--save-image <file>]\n"
			"  StrataCLI list [connection options] [--json]\n"
			"  StrataCLI status [connection options]\n"
			"  StrataCLI launch [--project <dir>] [--headless | --no-gpu | --window-size <w>x<h>] [--ui-scale <factor>]\n"
			"                   [--layout <file.ini>] [--idle-timeout <s>] [--editor <path>] [--wait-timeout <ms>]\n"
			"                   [--stall-timeout <s>] [--no-wait-scan]\n"
			"  StrataCLI mcp [connection options] [--editor <path>] [--timeout <ms>] [--idle-timeout <s>] [--stall-timeout <s>]\n"
			"                [--toolsets <name,...> | all]\n"
			"  StrataCLI --help | --version\n"
			"\n"
			"Commands:\n"
			"  call     Call an editor method and print its JSON result. params is a JSON object, '-' to read it\n"
			"           from standard input, or @<file> to read it from a file. Commands that take frames answer\n"
			"           when they finish; --timeout (default 30000 ms) bounds the wait. --save-image writes an image\n"
			"           result ({{\"Image\": {{\"MimeType\", \"Data\"}}}}) to a file and prints its path instead of the data\n"
			"  list     List the editor's methods and their descriptions (--json: with parameter schemas)\n"
			"  status   Show whether an editor is reachable, and the known editor sessions\n"
			"  launch   Start an editor (for a project, if given) and wait until it accepts connections (at most\n"
			"           --wait-timeout, default 60000 ms), then until the project is ready: its assets scanned and its\n"
			"           start scene open, printing the progress to stderr, for as long as it progresses (it fails when\n"
			"           nothing progressed for --stall-timeout seconds, default 60). --no-wait-scan returns once it\n"
			"           accepts connections. It keeps running until 'call editor.quit', or until no client has been\n"
			"           connected for --idle-timeout seconds. --headless runs without a window, --no-gpu also without\n"
			"           a graphics device; --window-size opens a window of exactly that many pixels (at least\n"
			"           640x360) and --ui-scale draws the UI at that scale (1 is 100%) instead of the display's:\n"
			"           with both, screenshots of the editor compare across machines. --layout keeps the panel\n"
			"           layout in that file (default: EditorLayout.ini in STRATA_SESSION_DIR when it is set, else\n"
			"           the user's layout; ignored with a note by --headless and --no-gpu, which have no panels)\n"
			"  mcp      Serve the Model Context Protocol on stdin/stdout (for AI agents). Editors it starts close\n"
			"           themselves after --idle-timeout seconds without a client (default 600, 0: never). Only the\n"
			"           commands of --toolsets are tools (default core: about 30; all: every command); the tools\n"
			"           strata_describe and strata_toolsets show and enable the others, strata_call runs any\n"
			"\n"
			"Connection options, in discovery order:\n"
			"  --port <n>                Explicit endpoint (else STRATA_EDITOR_PORT), authenticated with the\n"
			"                            STRATA_EDITOR_TOKEN environment variable (preferred) or --token <t>\n"
			"  --project <dir>           The editor that has this project open (<dir>/.strata/EditorSession.json)\n"
			"  (none)                    The newest running editor session that accepts a connection\n"
			"  --host <address>          Host of the explicit endpoint (default 127.0.0.1; requires --port)\n"
			"Once connected (mcp), reconnects only reach the same editor (also after it opened another project)\n"
			"or, after it restarts, an editor with the same project.\n"
			"Avoid --token where possible: command lines are visible to other processes.\n"
			"\n"
			"Other options:\n"
			"  --verbose                 Log diagnostics to stderr\n"
			"\n"
			"Environment:\n"
			"  STRATA_EDITOR_PORT, STRATA_EDITOR_TOKEN  Explicit editor endpoint\n"
			"  STRATA_EDITOR_PATH  Editor executable for launch/mcp (default: StrataEditor next to StrataCLI)\n"
			"  STRATA_SESSION_DIR  Private directory of editor session files (default: %LOCALAPPDATA%\\Strata\\Sessions,\n"
			"                      ~/.local/share/Strata/Sessions or ~/Library/Application Support/Strata/Sessions);\n"
			"                      editors started with it set keep their recent projects, preferences and log\n"
			"                      (StrataEditor.log, the run before as StrataEditor.1.log) there\n"
			"\n"
			"Exit codes: 0 success; 1 the editor answered with an error; 2 no editor reachable or the connection\n"
			"            was lost; 3 invalid command line; 4 no answer within --timeout (the command may still be\n"
			"            running in the editor: do not start another one); 5 --save-image could not save the image.\n"
			"Errors of a call (1, and 2 or 4 once the call was sent) are printed to stderr as JSON\n"
			"{{\"code\", \"message\", \"data\"}}; other problems as \"error: <message>\".\n",
			c_EngineVersion);
	}

	void InitializeCliLogging(bool verbose)
	{
		LogSpecification specification;
		specification.ConsoleOutput = false; // The console sink writes to stdout
		specification.Level = verbose ? LogLevel::Trace : LogLevel::Warn;
		Log::Init(specification);

		auto stderrSink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
		stderrSink->set_pattern("[%T] [%l] %n: %v");
		Log::GetCoreLogger()->sinks().push_back(stderrSink);
		Log::GetClientLogger()->sinks().push_back(stderrSink);
		Log::GetScriptLogger()->sinks().push_back(stderrSink);
	}

	int RunCli(const std::vector<std::string>& arguments, std::istream& input, std::ostream& output, std::ostream& errorOutput)
	{
		std::string error;
		const std::optional<CliArguments> parsed = ParseCliArguments(arguments, error);
		if (!parsed)
			return ReportUsageError(error, errorOutput);

		const CliArguments& cliArguments = *parsed;
		if (cliArguments.Version)
		{
			output << "StrataCLI " << c_EngineVersion << "\n";
			return ExitCode::Success;
		}
		if (cliArguments.Help || cliArguments.Command == "help")
		{
			output << GetUsageText();
			return ExitCode::Success;
		}
		if (cliArguments.Command.empty())
		{
			errorOutput << GetUsageText();
			return ExitCode::UsageError;
		}

		if (cliArguments.Command == "call")
			return RunCallCommand(cliArguments, input, output, errorOutput);
		if (cliArguments.Command == "list")
			return RunListCommand(cliArguments, output, errorOutput);
		if (cliArguments.Command == "status")
			return RunStatusCommand(cliArguments, output, errorOutput);
		if (cliArguments.Command == "launch")
			return RunLaunchCommand(cliArguments, output, errorOutput);
		if (cliArguments.Command == "mcp")
			return RunMcpCommand(cliArguments, input, output, errorOutput);
		return ReportUsageError(fmt::format("unknown command '{}'", cliArguments.Command), errorOutput);
	}

}
