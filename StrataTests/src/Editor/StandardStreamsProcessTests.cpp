#include <doctest/doctest.h>

#include "CLI/CliApplication.h"
#include "TestHelpers.h"

#include <Strata/Core/Application.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Platform.h>
#include <Strata/Core/PlatformDetection.h>
#include <Strata/Core/Process.h>
#include <Strata/Core/Version.h>
#include <Strata/Renderer/GraphicsDevice.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#if !defined(ST_PLATFORM_WINDOWS)
	#include <csignal>
	#include <sys/types.h>
#endif

// What the editor and the runtime print, and the exit codes they end with, reach the processes that start them: on Windows
// they are GUI-subsystem programs, so that no console window opens with them, and keep the pipes their callers pass
// (Platform::ConnectStandardStreams). Console runs (scripted, headless, --version) print into the terminal that started
// them and quit in order on its Ctrl+C; Interactive runs (a person's window) leave the terminal alone and show fatal
// errors nobody would read in a dialog, whose text tests read from STRATA_ERROR_DIALOG_FILE instead. CTest runs this suite
// with the editor automation tests (StrataEditor.Automation), passing the executables' paths in STRATA_TEST_EDITOR_PATH,
// STRATA_TEST_RUNTIME_PATH and STRATA_TEST_CLI_PATH; run directly, the tests look next to the test executable.

using namespace Strata;

namespace
{

	constexpr std::chrono::milliseconds c_ProcessTimeout = std::chrono::milliseconds(60000);
	// What a headless editor without automation or --frames logs before its first frame (it then runs until it is stopped).
	constexpr const char* c_RunningMessage = "Running headless without automation or --frames";

	std::filesystem::path FindBuiltExecutable(const char* variable, const std::string& name)
	{
		if (const std::optional<std::string> path = Platform::GetEnvVar(variable); path && !path->empty())
			return FileSystem::FromUTF8(*path);
#if defined(ST_PLATFORM_WINDOWS)
		return Platform::GetExecutableDirectory() / FileSystem::FromUTF8(name + ".exe");
#else
		return Platform::GetExecutableDirectory() / FileSystem::FromUTF8(name);
#endif
	}

	Process::RunResult RunCaptured(const std::filesystem::path& program, const std::vector<std::string>& arguments)
	{
		REQUIRE_MESSAGE(FileSystem::IsRegularFile(program), FileSystem::ToUTF8(program), " is not built");
		ProcessSpecification specification;
		specification.Executable = program;
		specification.Arguments = arguments;
		specification.Output = ProcessOutputMode::CaptureSeparate;
		const Process::RunResult result = Process::Run(specification, c_ProcessTimeout);
		REQUIRE_MESSAGE(result.Started, result.Error);
		REQUIRE_FALSE(result.TimedOut);
		return result;
	}

#if defined(ST_PLATFORM_WINDOWS)
	// The subsystem field of a Windows executable's optional header (2: GUI, 3: console), nothing for a file that is not one.
	std::optional<uint16_t> ReadPESubsystem(const std::filesystem::path& file)
	{
		const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(file);
		if (!bytes || bytes->size() < 0x40 || (*bytes)[0] != 'M' || (*bytes)[1] != 'Z')
			return std::nullopt;
		const auto read32 = [&bytes](size_t offset)
		{
			return static_cast<uint32_t>((*bytes)[offset]) | static_cast<uint32_t>((*bytes)[offset + 1]) << 8 |
				static_cast<uint32_t>((*bytes)[offset + 2]) << 16 | static_cast<uint32_t>((*bytes)[offset + 3]) << 24;
		};
		// "PE\0\0", the 20-byte file header, then the optional header, whose subsystem is at offset 68 in PE32 and PE32+.
		const size_t header = read32(0x3C);
		const size_t subsystem = header + 4 + 20 + 68;
		if (subsystem + 2 > bytes->size() || read32(header) != 0x00004550)
			return std::nullopt;
		return static_cast<uint16_t>((*bytes)[subsystem] | (*bytes)[subsystem + 1] << 8);
	}
#endif

	// Runs a program with its output sent to the null device, as a launcher that reads none of it does.
	int RunDiscarded(const std::filesystem::path& program, const std::vector<std::string>& arguments)
	{
		REQUIRE_MESSAGE(FileSystem::IsRegularFile(program), FileSystem::ToUTF8(program), " is not built");
		ProcessSpecification specification;
		specification.Executable = program;
		specification.Arguments = arguments;
		specification.Output = ProcessOutputMode::Discard;
		// Process::Run captures the output: this starts the process itself.
		Process process;
		REQUIRE_MESSAGE(process.Start(specification), process.GetLastError());
		const std::optional<int> exitCode = process.Wait(c_ProcessTimeout);
		if (!exitCode)
			process.Terminate();
		REQUIRE(exitCode);
		return *exitCode;
	}

#if defined(STRATA_TESTS_HAVE_RUNTIME)
	// The test helper's arguments that run the program with STRATA_ERROR_DIALOG_FILE naming the file, where the program then
	// writes what its error dialog would say instead of showing it. Only the child's environment says so, never this process's
	// (run-with-environment, which passes the child its own pipes, the null device or console).
	std::vector<std::string> WithDialogFile(const std::filesystem::path& dialog, const std::filesystem::path& program,
		const std::vector<std::string>& arguments)
	{
		REQUIRE_MESSAGE(FileSystem::IsRegularFile(program), FileSystem::ToUTF8(program), " is not built");
		std::vector<std::string> helper = { "--strata-test-helper=run-with-environment", "STRATA_ERROR_DIALOG_FILE=" + FileSystem::ToUTF8(dialog),
			"--", FileSystem::ToUTF8(program) };
		helper.insert(helper.end(), arguments.begin(), arguments.end());
		return helper;
	}
#endif

	// What the error dialog of a run said (STRATA_ERROR_DIALOG_FILE): its title, a line, then its message; nothing without one.
	std::optional<std::string> ReadDialog(const std::filesystem::path& file)
	{
		return FileSystem::IsRegularFile(file) ? FileSystem::ReadText(file) : std::nullopt;
	}

	bool Contains(const std::string& text, const std::string& part)
	{
		return text.find(part) != std::string::npos;
	}

	// What --version prints: the program, the engine's version and the commit of the build ("unknown" outside a checkout),
	// the whole first line, so that a bug report names the exact build.
	std::string GetVersionLine(const std::string& program)
	{
		return program + " " + c_EngineVersion + " (" + c_EngineCommit + ")";
	}

	// The first line of an output, without its line break (CRLF when the program writes text to a pipe on Windows).
	std::string GetFirstLine(const std::string& output)
	{
		std::string line = output.substr(0, output.find('\n'));
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		return line;
	}

}

TEST_SUITE("EndToEnd.StandardStreams")
{
	TEST_CASE("The editor prints to the pipes it is given and ends with its exit code")
	{
		const std::filesystem::path editor = FindBuiltExecutable("STRATA_TEST_EDITOR_PATH", "StrataEditor");
		const Process::RunResult version = RunCaptured(editor, { "--version" });
		CHECK(version.ExitCode == 0);
		CHECK(GetFirstLine(version.Output) == GetVersionLine("Strata Editor"));
		CHECK(version.ErrorOutput.empty());

		// A command line it does not understand: the usage on stderr, exit code 3.
		const Process::RunResult usage = RunCaptured(editor, { "--frames", "abc" });
		CHECK(usage.ExitCode == 3);
		CHECK(usage.ErrorOutput.find("Usage: StrataEditor [options]") != std::string::npos);
		CHECK(usage.Output.empty());
	}

#if defined(STRATA_TESTS_HAVE_RUNTIME)
	TEST_CASE("The runtime logs to the pipes it is given and ends with its exit code")
	{
		const std::filesystem::path runtime = FindBuiltExecutable("STRATA_TEST_RUNTIME_PATH", "StrataRuntime");
		const std::filesystem::path missing = Tests::CreateTemporaryDirectory("StandardStreams") / "Missing.stgame";
		const Process::RunResult result = RunCaptured(runtime, { "--game", FileSystem::ToUTF8(missing), "--headless" });
		CHECK(result.ExitCode == 1);
		CHECK((result.Output + result.ErrorOutput).find("No game to run") != std::string::npos);
		CHECK((result.Output + result.ErrorOutput).find(std::string("Strata ") + c_EngineVersion) != std::string::npos);
	}

	TEST_CASE("The runtime prints its version and the build's commit and exits 0, before it looks for a game")
	{
		const std::filesystem::path runtime = FindBuiltExecutable("STRATA_TEST_RUNTIME_PATH", "StrataRuntime");
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("StandardStreams");
		const std::filesystem::path dialog = directory / "Dialog.txt";
		const std::filesystem::path helper = Tests::GetTestExecutablePath();

		// Alone, and with a game that does not exist or an option it does not know: the version is answered first, as the
		// editor answers it, with no game, log or window (a release's packaged runtime is checked this way).
		for (const std::vector<std::string>& arguments : { std::vector<std::string> { "--version" },
				 std::vector<std::string> { "--version", "--game", FileSystem::ToUTF8(directory / "Missing.stgame") },
				 std::vector<std::string> { "--version", "--bogus" } })
		{
			CAPTURE(arguments.back());
			const Process::RunResult version = RunCaptured(helper, WithDialogFile(dialog, runtime, arguments));
			CHECK(version.ExitCode == 0);
			CHECK(GetFirstLine(version.Output) == GetVersionLine("Strata Runtime"));
			CHECK(version.ErrorOutput.empty());
			CHECK_FALSE(ReadDialog(dialog));
		}
		// A launcher that discards the output gets the exit code alone, and no dialog.
		CHECK(RunDiscarded(helper, WithDialogFile(dialog, runtime, { "--version" })) == 0);
		CHECK_FALSE(ReadDialog(dialog));

		// The usage lists it.
		const Process::RunResult help = RunCaptured(runtime, { "--help" });
		CHECK(help.ExitCode == 0);
		CHECK(Contains(help.Output, "--version"));
	}

	TEST_CASE("A game that cannot start shows a person why, and never stops a tool with a dialog")
	{
		const std::filesystem::path runtime = FindBuiltExecutable("STRATA_TEST_RUNTIME_PATH", "StrataRuntime");
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("StandardStreams");
		const std::filesystem::path missing = directory / "Missing.stgame";
		const std::filesystem::path dialog = directory / "Dialog.txt";
		const std::filesystem::path helper = Tests::GetTestExecutablePath();

		// A person's run whose output nobody reads (a launcher, the desktop): the dialog says what is wrong, what to do and
		// where the log is.
		CHECK(RunDiscarded(helper, WithDialogFile(dialog, runtime, { "--game", FileSystem::ToUTF8(missing) })) == 1);
		const std::optional<std::string> shown = ReadDialog(dialog);
		REQUIRE(shown);
		CHECK(shown->rfind("Strata Game\n", 0) == 0);
		CHECK(Contains(*shown, "No game to run: "));
		CHECK(Contains(*shown, "StrataRuntime plays games exported from Strata Editor"));
		CHECK(Contains(*shown, "The log has the details: "));
		CHECK(Contains(*shown, "Game.log"));
		REQUIRE(FileSystem::Remove(dialog));

		// Whoever reads the output gets the error there: no dialog. Nor in a headless run (a server, CI), whatever its output.
		CHECK(RunCaptured(helper, WithDialogFile(dialog, runtime, { "--game", FileSystem::ToUTF8(missing) })).ExitCode == 1);
		CHECK_FALSE(ReadDialog(dialog));
		CHECK(RunDiscarded(helper, WithDialogFile(dialog, runtime, { "--game", FileSystem::ToUTF8(missing), "--headless" })) == 1);
		CHECK_FALSE(ReadDialog(dialog));
	}
#endif

#if !defined(ST_PLATFORM_WINDOWS)
	TEST_CASE("SIGINT and SIGTERM end a headless editor in order")
	{
		const std::filesystem::path editor = FindBuiltExecutable("STRATA_TEST_EDITOR_PATH", "StrataEditor");
		REQUIRE_MESSAGE(FileSystem::IsRegularFile(editor), FileSystem::ToUTF8(editor), " is not built");
		for (const int stopSignal : { SIGINT, SIGTERM })
		{
			CAPTURE(stopSignal);
			ProcessSpecification specification;
			specification.Executable = editor;
			// Without automation or --frames it runs until it is stopped.
			specification.Arguments = { "--no-gpu", "--no-automation" };
			Process process;
			REQUIRE_MESSAGE(process.Start(specification), process.GetLastError());
			std::string output;
			const auto deadline = std::chrono::steady_clock::now() + c_ProcessTimeout;
			while (!Contains(output, c_RunningMessage) && process.IsRunning() && std::chrono::steady_clock::now() < deadline)
			{
				output += process.TakeOutput();
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
			}
			REQUIRE_MESSAGE(Contains(output, c_RunningMessage), output);
			REQUIRE(kill(static_cast<pid_t>(process.GetProcessID()), stopSignal) == 0);
			const std::optional<int> exitCode = process.Wait(c_ProcessTimeout);
			if (!exitCode)
				process.Terminate();
			REQUIRE(exitCode);
			const auto outputDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (!process.IsOutputFinished() && std::chrono::steady_clock::now() < outputDeadline)
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			output += process.TakeOutput();
			CHECK(*exitCode == Application::c_InterruptedExitCode);
			CHECK_MESSAGE(Contains(output, "Interrupted (Ctrl+C or a request to terminate): closing"), output);
		}
	}
#endif

#if defined(ST_PLATFORM_WINDOWS)
	TEST_CASE("On Windows the editor and the runtime are windowed programs, the CLI a console program")
	{
		// A console program opens a console window when started from the desktop, as every exported game (a renamed runtime)
		// would.
		CHECK(ReadPESubsystem(FindBuiltExecutable("STRATA_TEST_EDITOR_PATH", "StrataEditor")) == uint16_t(2));
#if defined(STRATA_TESTS_HAVE_RUNTIME)
		CHECK(ReadPESubsystem(FindBuiltExecutable("STRATA_TEST_RUNTIME_PATH", "StrataRuntime")) == uint16_t(2));
#endif
		CHECK(ReadPESubsystem(FindBuiltExecutable("STRATA_TEST_CLI_PATH", "StrataCLI")) == uint16_t(3));
		CHECK(ReadPESubsystem(Platform::GetExecutablePath()) == uint16_t(3));
		CHECK_FALSE(ReadPESubsystem(Platform::GetExecutableDirectory() / "no-such-file.exe"));
	}

	TEST_CASE("On Windows the editor prints into the terminal it was started from")
	{
		// The test executable as a helper with a console of its own (hidden: Process starts it without a window) starts the
		// editor as a terminal does and reports what the console shows.
		const std::filesystem::path editor = FindBuiltExecutable("STRATA_TEST_EDITOR_PATH", "StrataEditor");
		const Process::RunResult version = RunCaptured(Tests::GetTestExecutablePath(), { "--strata-test-helper=console-output",
			FileSystem::ToUTF8(editor), "--version" });
		INFO(version.ErrorOutput);
		CHECK(version.ExitCode == 0);
		CHECK(Contains(version.Output, GetVersionLine("Strata Editor")));

		const Process::RunResult usage = RunCaptured(Tests::GetTestExecutablePath(), { "--strata-test-helper=console-output",
			FileSystem::ToUTF8(editor), "--frames", "abc" });
		INFO(usage.ErrorOutput);
		CHECK(usage.ExitCode == 3);
		CHECK(usage.Output.find("Usage: StrataEditor [options]") != std::string::npos);
	}

	TEST_CASE("On Windows Ctrl+C in the terminal ends a headless editor in order")
	{
		// Without automation or --frames it runs until it is stopped; once it says so, Ctrl+C is pressed in its terminal.
		// Killed by the console, it would end with STATUS_CONTROL_C_EXIT before it shut down.
		const std::filesystem::path editor = FindBuiltExecutable("STRATA_TEST_EDITOR_PATH", "StrataEditor");
		const Process::RunResult run = RunCaptured(Tests::GetTestExecutablePath(), { "--strata-test-helper=console-output", "--interrupt-when",
			c_RunningMessage, FileSystem::ToUTF8(editor), "--no-gpu", "--no-automation" });
		INFO(run.Output);
		INFO(run.ErrorOutput);
		CHECK(run.ExitCode == Application::c_InterruptedExitCode);
		CHECK(Contains(run.Output, "Interrupted (Ctrl+C or a request to terminate): closing"));
	}

#if defined(STRATA_TESTS_HAVE_RUNTIME)
	TEST_CASE("On Windows a game played in a window leaves the terminal alone, and a headless one prints into it")
	{
		const std::filesystem::path runtime = FindBuiltExecutable("STRATA_TEST_RUNTIME_PATH", "StrataRuntime");
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("StandardStreams");
		const std::filesystem::path missing = directory / "Missing.stgame";
		const std::filesystem::path dialog = directory / "Dialog.txt";
		const std::filesystem::path helper = Tests::GetTestExecutablePath();
		// The helper's console stands for the terminal: the environment reaches the program through it.
		const auto inConsole = [&](const std::vector<std::string>& arguments)
		{
			REQUIRE_MESSAGE(FileSystem::IsRegularFile(runtime), FileSystem::ToUTF8(runtime), " is not built");
			std::vector<std::string> command = { "--strata-test-helper=console-output", FileSystem::ToUTF8(runtime) };
			command.insert(command.end(), arguments.begin(), arguments.end());
			return RunCaptured(helper, WithDialogFile(dialog, helper, command));
		};

		// A person's window: nothing in the terminal (whose Ctrl+C and closing would end it, and whose prompt the log would run
		// into), so the person learns in a dialog why the game cannot start.
		const Process::RunResult windowed = inConsole({ "--game", FileSystem::ToUTF8(missing) });
		INFO(windowed.ErrorOutput);
		CHECK(windowed.ExitCode == 1);
		CHECK_FALSE(Contains(windowed.Output, "No game to run"));
		CHECK_FALSE(Contains(windowed.Output, std::string("Strata ") + c_EngineVersion));
		const std::optional<std::string> shown = ReadDialog(dialog);
		REQUIRE(shown);
		CHECK(Contains(*shown, "No game to run: "));
		REQUIRE(FileSystem::Remove(dialog));

		// A headless run prints into the terminal and shows no dialog.
		const Process::RunResult headless = inConsole({ "--game", FileSystem::ToUTF8(missing), "--headless" });
		INFO(headless.ErrorOutput);
		CHECK(headless.ExitCode == 1);
		CHECK(Contains(headless.Output, "No game to run"));
		CHECK_FALSE(ReadDialog(dialog));

		// --version is a Console run: it prints into the terminal (an Interactive run would leave it alone).
		const Process::RunResult version = inConsole({ "--version" });
		INFO(version.ErrorOutput);
		CHECK(version.ExitCode == 0);
		CHECK(Contains(version.Output, GetVersionLine("Strata Runtime")));
		CHECK_FALSE(ReadDialog(dialog));
	}
#endif
#endif
}

// A desktop, not a GPU: the editor opens its window before it looks for a graphics device, and windows need a machine like
// the other GPU tests' (CI's runners skip them).
TEST_SUITE("GPU.Startup")
{
	TEST_CASE("An editor without a usable graphics device tells the person what to install")
	{
		const std::filesystem::path editor = FindBuiltExecutable("STRATA_TEST_EDITOR_PATH", "StrataEditor");
		REQUIRE_MESSAGE(FileSystem::IsRegularFile(editor), FileSystem::ToUTF8(editor), " is not built");
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("NoGraphicsDevice");
		const std::filesystem::path dialog = directory / "Dialog.txt";
		// The Vulkan loader finds no driver (VK_DRIVER_FILES, and VK_ICD_FILENAMES for older loaders), as on a machine without
		// one. Only the editor's environment says so (a helper sets it), never this process's, whose tests use the GPU.
		const std::string noDriver = FileSystem::ToUTF8(directory / "NoDriver.json");

		// A person's window (no --frames, --commands or --headless) whose output nobody reads.
		CHECK(RunDiscarded(Tests::GetTestExecutablePath(), { "--strata-test-helper=run-with-environment", "VK_DRIVER_FILES=" + noDriver,
			"VK_ICD_FILENAMES=" + noDriver, "STRATA_ERROR_DIALOG_FILE=" + FileSystem::ToUTF8(dialog), "--", FileSystem::ToUTF8(editor), "--windowed",
			"--layout", FileSystem::ToUTF8(directory / "Layout.ini") }) == 1);
		const std::optional<std::string> shown = ReadDialog(dialog);
		REQUIRE(shown);
		CHECK(shown->rfind("Strata Editor\n", 0) == 0);
		CHECK(Contains(*shown, "Strata Editor cannot start: no usable graphics device was found (it needs Vulkan 1.2 or later)."));
		CHECK(Contains(*shown, GraphicsDevice::GetDriverInstallAdvice()));
		CHECK(Contains(*shown, "The log has the details: "));
		CHECK(Contains(*shown, "StrataEditor.log"));
	}

#if defined(ST_PLATFORM_WINDOWS)
	TEST_CASE("An editor whose window cannot have the pixels --window-size asks for does not start")
	{
		// Windows makes no window larger than the display (X11 and Wayland may make one, which is why this runs on Windows only):
		// the editor would take pictures of another size than asked for, so it ends its start with the sizes asked for and made.
		const std::filesystem::path editor = FindBuiltExecutable("STRATA_TEST_EDITOR_PATH", "StrataEditor");
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("WindowTooLarge");
		const Process::RunResult run = RunCaptured(editor, { "--window-size", "65535x65535", "--no-automation", "--frames", "1",
			"--layout", FileSystem::ToUTF8(directory / "Layout.ini") });
		const std::string output = run.Output + run.ErrorOutput;
		INFO(output);
		CHECK(run.ExitCode == 1);
		CHECK(Contains(output, "Strata Editor cannot start: the display cannot hold a window of 65535 x 65535 pixels (--window-size), the system made it "));
	}

	TEST_CASE("StrataCLI launch of an editor whose window cannot have the pixels asked for fails at once, without a dialog")
	{
		// The launch sends the editor's output to the null device, as the desktop does for a person's window: a dialog there
		// would wait for a person while the CLI waits for a session that never comes. A --window-size run is a tool's
		// (GetProgramRun): it ends at once, and the CLI says so with the exit code. Were a dialog shown, its text would go to
		// the file instead; only the CLI's environment (a helper sets it) says so, and where its sessions go.
		const std::filesystem::path editor = FindBuiltExecutable("STRATA_TEST_EDITOR_PATH", "StrataEditor");
		const std::filesystem::path cli = FindBuiltExecutable("STRATA_TEST_CLI_PATH", "StrataCLI");
		REQUIRE_MESSAGE(FileSystem::IsRegularFile(editor), FileSystem::ToUTF8(editor), " is not built");
		REQUIRE_MESSAGE(FileSystem::IsRegularFile(cli), FileSystem::ToUTF8(cli), " is not built");
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("LaunchWindowTooLarge");
		const std::filesystem::path dialog = directory / "Dialog.txt";
		const std::chrono::milliseconds waitTimeout(45000);
		const auto start = std::chrono::steady_clock::now();
		const Process::RunResult run = RunCaptured(Tests::GetTestExecutablePath(), { "--strata-test-helper=run-with-environment",
			"STRATA_ERROR_DIALOG_FILE=" + FileSystem::ToUTF8(dialog), "STRATA_SESSION_DIR=" + FileSystem::ToUTF8(directory / "Sessions"), "--",
			FileSystem::ToUTF8(cli), "launch", "--window-size", "65535x65535", "--wait-timeout", std::to_string(waitTimeout.count()),
			"--editor", FileSystem::ToUTF8(editor) });
		const auto elapsed = std::chrono::steady_clock::now() - start;
		const std::string output = run.Output + run.ErrorOutput;
		INFO(output);
		CHECK(run.ExitCode == CLI::ExitCode::ConnectionFailure);
		CHECK(Contains(run.ErrorOutput, "exited before its session became available (exit code 1: the editor's log"));
		// The log the editor wrote: the one in the session directory it inherited, not the user's.
		const std::filesystem::path log = directory / "Sessions" / "StrataEditor.log";
		CHECK(Contains(run.ErrorOutput, FileSystem::ToUTF8(log)));
		CHECK(FileSystem::IsRegularFile(log));
		CHECK_FALSE(ReadDialog(dialog));
		// It did not wait for the session's timeout.
		CHECK(elapsed < waitTimeout);
	}
#endif
}
