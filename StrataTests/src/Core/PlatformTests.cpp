#include <doctest/doctest.h>

#include "Strata/Core/CrashGuard.h"
#include "Strata/Core/DynamicLibrary.h"
#include "Strata/Core/FileLock.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Platform.h"
#include "Strata/Core/PlatformDetection.h"
#include "Strata/Core/Process.h"
#include "Strata/Core/Timer.h"
#include "TestHelpers.h"

#include <charconv>
#include <chrono>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#if defined(ST_PLATFORM_POSIX)
	#include <csignal>
	#include <pthread.h>
	#include <sys/stat.h>
	#include <unistd.h>
#elif defined(ST_PLATFORM_WINDOWS)
	#include <Windows.h>
#endif

using namespace Strata;

namespace
{
	ProcessSpecification HelperProcess(std::vector<std::string> arguments)
	{
		ProcessSpecification specification;
		specification.Executable = Tests::GetTestExecutablePath();
		specification.Arguments = std::move(arguments);
		return specification;
	}

	void WriteToNull(void*)
	{
		volatile int* pointer = nullptr;
		*pointer = 42;
	}

#if !defined(__aarch64__) && !defined(_M_ARM64)
	// Integer division by zero does not trap on ARM64 (it returns 0), so the tests that use this only exist elsewhere.
	void DivideByZero(void* userData)
	{
		volatile int divisor = *static_cast<int*>(userData);
		volatile int result = 100 / divisor;
		(void)result;
	}
#endif

#if defined(ST_PLATFORM_POSIX)
	// Whether a helper process printed this exact line (its own result, as opposed to words in other messages).
	bool HasOutputLine(const std::string& output, std::string_view line)
	{
		size_t start = 0;
		while (start <= output.size())
		{
			size_t end = output.find('\n', start);
			if (end == std::string::npos)
				end = output.size();
			std::string_view current(output.data() + start, end - start);
			if (!current.empty() && current.back() == '\r')
				current.remove_suffix(1);
			if (current == line)
				return true;
			start = end + 1;
		}
		return false;
	}
#endif

	int Recurse(int depth)
	{
		// The base case is unreachable in practice; it only keeps compilers from flagging infinite recursion.
		// The addition after the call prevents tail-call optimization from turning this into a loop.
		volatile int currentDepth = depth;
		volatile char padding[1024];
		padding[0] = static_cast<char>(currentDepth);
		if (currentDepth == INT_MAX)
			return 0;
		return Recurse(currentDepth + 1) + padding[0];
	}

	void OverflowStack(void*)
	{
		volatile int result = Recurse(0);
		(void)result;
	}

	void SetFlag(void* userData)
	{
		*static_cast<bool*>(userData) = true;
	}

	void NestedGuard(void* userData)
	{
		CrashInfo innerInfo;
		const bool innerSucceeded = CrashGuard::Invoke(WriteToNull, nullptr, &innerInfo);
		*static_cast<bool*>(userData) = !innerSucceeded;
	}

	void ThrowException(void*)
	{
		throw std::runtime_error("Thrown on purpose");
	}

	void NestedThrow(void* userData)
	{
		CrashInfo innerInfo;
		const bool innerSucceeded = CrashGuard::Invoke(ThrowException, nullptr, &innerInfo);
		*static_cast<bool*>(userData) = !innerSucceeded;
	}

	// Whether the kernel considers the calling thread to run on its alternate signal stack. After a contained fault it must
	// not: the next signal would then be delivered on the faulting stack, which a stack overflow has exhausted - macOS
	// ends the process with SIGILL then. (Windows has no alternate signal stack.)
	bool IsOnAlternateSignalStack()
	{
#if defined(ST_PLATFORM_POSIX)
		stack_t state = {};
		return sigaltstack(nullptr, &state) == 0 && (state.ss_flags & SS_ONSTACK) != 0;
#else
		return false;
#endif
	}

	struct RepeatedFaults
	{
		int Contained = 0;
		int OnAlternateStackAfterwards = 0;
	};

	// Access violations and stack overflows, alternating, three of each on the calling thread: an overflow after another
	// fault is what macOS could not deliver while the thread still counted as running on its alternate signal stack.
	RepeatedFaults FaultRepeatedly()
	{
		RepeatedFaults faults;
		for (int round = 0; round < 3; round++)
		{
			for (CrashGuard::GuardedFunction function : { WriteToNull, OverflowStack })
			{
				if (!CrashGuard::Invoke(function, nullptr))
					faults.Contained++;
				if (IsOnAlternateSignalStack())
					faults.OnAlternateStackAfterwards++;
			}
		}
		return faults;
	}

}

TEST_SUITE("Core.Platform")
{
	TEST_CASE("Platform queries")
	{
		CHECK_FALSE(Platform::GetName().empty());
		const std::filesystem::path executable = Platform::GetExecutablePath();
		CHECK(FileSystem::Exists(executable));
		CHECK(Platform::GetExecutableDirectory() == executable.parent_path());
		CHECK(Platform::GetProcessID() != 0);

		REQUIRE(Platform::SetEnvVar("STRATA_TEST_VARIABLE", "value \xC3\xA9"));
		CHECK(Platform::GetEnvVar("STRATA_TEST_VARIABLE").value() == "value \xC3\xA9");
		CHECK_FALSE(Platform::GetEnvVar("STRATA_TEST_VARIABLE_THAT_DOES_NOT_EXIST").has_value());
	}

	TEST_CASE("Process memory reports current values and peaks at least as large")
	{
		const std::optional<ProcessMemoryInfo> memory = Platform::GetProcessMemory();
		REQUIRE(memory.has_value());
		CHECK(memory->PrivateBytes > 0);
		CHECK(memory->WorkingSet > 0);
		CHECK(memory->PeakPrivateBytes >= memory->PrivateBytes);
		CHECK(memory->PeakWorkingSet >= memory->WorkingSet);
	}

	TEST_CASE("Physical memory is reported, and holds what the process uses")
	{
		const std::optional<uint64_t> physical = Platform::GetPhysicalMemorySize();
		REQUIRE(physical.has_value());
		CHECK(*physical >= (1ull << 30)); // Every machine the engine supports has a gigabyte
		const std::optional<ProcessMemoryInfo> memory = Platform::GetProcessMemory();
		REQUIRE(memory.has_value());
		CHECK(*physical > memory->WorkingSet);
	}

	TEST_CASE("Process memory grows with a touched allocation and its peaks keep the growth")
	{
		constexpr size_t c_AllocationSize = 256 * 1024 * 1024;
		// Other threads of the test process may allocate or free a little meanwhile.
		constexpr uint64_t c_MinimumGrowth = c_AllocationSize / 2;

		const std::optional<ProcessMemoryInfo> before = Platform::GetProcessMemory();
		REQUIRE(before.has_value());
		std::optional<ProcessMemoryInfo> during;
		{
			// Pages from the system: the allocator may hand out memory it already holds (freed by earlier tests and kept for
			// reuse), which touching would not grow.
			Tests::FreshPages block(c_AllocationSize);
			REQUIRE(block.GetData());
			// Writes a nonzero byte to every page, through a volatile pointer so the stores cannot be optimized away:
			// untouched pages need no physical memory.
			volatile uint8_t* bytes = block.GetData();
			for (size_t offset = 0; offset < c_AllocationSize; offset += 4096)
				bytes[offset] = static_cast<uint8_t>((offset >> 12) | 1);
			during = Platform::GetProcessMemory();
		}
		REQUIRE(during.has_value());
		CHECK(during->PrivateBytes >= before->PrivateBytes + c_MinimumGrowth);
		CHECK(during->WorkingSet >= before->WorkingSet + c_MinimumGrowth);
		CHECK(during->PeakPrivateBytes >= during->PrivateBytes);
		CHECK(during->PeakWorkingSet >= during->WorkingSet);

		// The block is freed again; the peaks still cover it.
		const std::optional<ProcessMemoryInfo> after = Platform::GetProcessMemory();
		REQUIRE(after.has_value());
		CHECK(after->PeakPrivateBytes >= during->PrivateBytes);
		CHECK(after->PeakWorkingSet >= during->WorkingSet);
	}

	TEST_CASE("The process uptime counts from the process's creation")
	{
		// The engine's clock starts at its first use, after the process was created (loader, static initialization):
		// the uptime is at least as long (Linux records the creation in clock ticks of 10 ms).
		const double clock = Time::GetTime();
		const std::optional<double> uptime = Platform::GetProcessUptime();
		REQUIRE(uptime.has_value());
		CHECK(*uptime > 0.0);
		CHECK(*uptime >= clock - 0.02);
		CHECK(*uptime < 7.0 * 24.0 * 60.0 * 60.0);

		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		const std::optional<double> later = Platform::GetProcessUptime();
		REQUIRE(later.has_value());
		CHECK(*later - *uptime >= 0.04);
	}

	TEST_CASE("A process opts out of execution-speed throttling where the system throttles it")
	{
		// In a process of its own, which starts with the system's default (this one opted out at startup, like applications).
		const Process::RunResult result = Process::Run(HelperProcess({ "--strata-test-helper=execution-speed-throttling" }));
		REQUIRE_MESSAGE(result.Started, result.Error);
		CHECK(result.ExitCode == 0);
		INFO(result.Output);
#if defined(ST_PLATFORM_WINDOWS)
		// Some Windows versions accept the setting but cannot report it (Windows Server 2022, which CI runs, answers
		// GetProcessInformation for ProcessPowerThrottling with an error). Where the state can be read, it must change from
		// the default to disabled.
		if (result.Output.find("before=unknown") != std::string::npos)
			CHECK(result.Output.find("before=unknown requested=1 after=unknown") != std::string::npos);
		else
			CHECK(result.Output.find("before=default requested=1 after=disabled") != std::string::npos);
#else
		CHECK(result.Output.find("before=unknown requested=1 after=unknown") != std::string::npos);
#endif
	}

	TEST_CASE("The home directory is the user's own")
	{
		const std::optional<std::filesystem::path> home = Platform::FindHomeDirectory();
		REQUIRE(home.has_value());
		CHECK(home->is_absolute());
		CHECK(FileSystem::IsDirectory(*home));
	}

	TEST_CASE("Fallback fonts are font files of the system, at most one per group of scripts")
	{
		const std::vector<std::filesystem::path> files = Platform::FindFallbackFontFiles();
		// Han characters and kana, then Hangul where the first lacks it.
		CHECK(files.size() <= 2);
		for (const std::filesystem::path& file : files)
		{
			CAPTURE(FileSystem::ToUTF8(file));
			CHECK(file.is_absolute());
			CHECK(FileSystem::IsRegularFile(file));
			const std::string extension = FileSystem::ToUTF8(file.extension());
			CHECK((extension == ".ttc" || extension == ".ttf"));
		}
	}

	TEST_CASE("User data directory is created")
	{
		const std::filesystem::path directory = Platform::GetUserDataDirectory("StrataTests");
		CHECK(FileSystem::IsDirectory(directory));
	}

	TEST_CASE("The runtime directory is the user's, or the one STRATA_RUNTIME_DIR names")
	{
		// The tests run with STRATA_RUNTIME_DIR set to a private temporary directory (TestMain.cpp).
		const std::optional<std::string> configured = Platform::GetEnvVar("STRATA_RUNTIME_DIR");
		REQUIRE(configured.has_value());
		const std::filesystem::path runtime = Platform::GetUserRuntimeDirectory("StrataTests");
		CHECK(runtime == FileSystem::FromUTF8(*configured) / "StrataTests");
		CHECK(FileSystem::IsDirectory(runtime));
		CHECK(Platform::GetUserRuntimeDirectory("StrataTests") == runtime);

		// Without it, every user has a location (with a temporary-directory fallback on POSIX). Removed again afterwards.
		std::filesystem::path user;
		{
			const Tests::ScopedEnvironmentVariable noOverride("STRATA_RUNTIME_DIR", "");
			user = Platform::GetUserRuntimeDirectory("StrataTestsUser");
		}
		REQUIRE_FALSE(user.empty());
		CHECK(FileSystem::IsDirectory(user));
		CHECK(user != runtime);
		// Windows: <local application data>/StrataTestsUser/Runtime.
		CHECK(FileSystem::Remove(user.filename() == "Runtime" ? user.parent_path() : user));
	}

	TEST_CASE("Private directories are unique and only the user can modify them")
	{
		const std::filesystem::path runtime = Platform::GetUserRuntimeDirectory("StrataTests");
		REQUIRE_FALSE(runtime.empty());
		CHECK(FileSystem::IsDirectory(runtime));

		const std::filesystem::path first = Platform::CreatePrivateDirectory(runtime, "Private-");
		const std::filesystem::path second = Platform::CreatePrivateDirectory(runtime, "Private-");
		REQUIRE_FALSE(first.empty());
		REQUIRE_FALSE(second.empty());
		CHECK(first != second);
		CHECK(first.parent_path() == runtime);
		CHECK(FileSystem::ToUTF8(first.filename()).starts_with("Private-"));
		CHECK(FileSystem::IsDirectory(first));
		CHECK(FileSystem::IsDirectory(second));
#if defined(ST_PLATFORM_POSIX)
		for (const std::filesystem::path& directory : { runtime, first })
		{
			struct stat info = {};
			REQUIRE(lstat(directory.c_str(), &info) == 0);
			CHECK(S_ISDIR(info.st_mode));
			CHECK(info.st_uid == geteuid());
			CHECK((info.st_mode & (S_IWGRP | S_IWOTH)) == 0);
		}
		struct stat created = {};
		REQUIRE(stat(first.c_str(), &created) == 0);
		CHECK((created.st_mode & 0777) == 0700);
#endif
		CHECK(Platform::CreatePrivateDirectory(runtime / "Missing", "Private-").empty());

		CHECK(FileSystem::Remove(first));
		CHECK(FileSystem::Remove(second));
	}

#if defined(ST_PLATFORM_LINUX)
	TEST_CASE("Without a private per-user location the runtime directory falls back to the temporary directory")
	{
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("RuntimeFallback");
		const std::filesystem::path runtime = root / "Runtime";
		const std::filesystem::path cache = root / "Cache";
		const std::filesystem::path temporary = root / "Temp";
		const std::filesystem::path shared = root / "Shared";
		using std::filesystem::perms;
		std::error_code error;
		for (const std::filesystem::path& directory : { runtime, cache, temporary, shared })
			REQUIRE(FileSystem::CreateDirectories(directory));
		// Group-writable runtime and cache directories do not qualify (others could replace what is in them).
		std::filesystem::permissions(runtime, perms::owner_all | perms::group_all, std::filesystem::perm_options::replace, error);
		std::filesystem::permissions(cache, perms::owner_all | perms::group_all, std::filesystem::perm_options::replace, error);
		std::filesystem::permissions(temporary, perms::owner_all, std::filesystem::perm_options::replace, error);
		// A shared temporary directory without the sticky bit lets others rename entries: refused too.
		std::filesystem::permissions(shared, perms::all, std::filesystem::perm_options::replace, error);
		REQUIRE_FALSE(error);

		auto find = [&](const std::filesystem::path& temporaryDirectory)
		{
			const Process::RunResult result = Process::Run(HelperProcess({ "--strata-test-helper=runtime-directory", "StrataFallback", FileSystem::ToUTF8(runtime),
				FileSystem::ToUTF8(cache), FileSystem::ToUTF8(temporaryDirectory) }), std::chrono::milliseconds(30000));
			REQUIRE(result.ExitCode == 0);
			const size_t begin = result.Output.find('[');
			const size_t end = result.Output.rfind(']');
			REQUIRE((begin != std::string::npos && end != std::string::npos && end > begin));
			return result.Output.substr(begin + 1, end - begin - 1);
		};

		const std::filesystem::path expected = temporary / ("StrataFallback-" + std::to_string(geteuid()));
		CHECK(find(temporary) == FileSystem::ToUTF8(expected));
		struct stat info = {};
		REQUIRE(lstat(expected.c_str(), &info) == 0);
		CHECK(S_ISDIR(info.st_mode));
		CHECK((info.st_mode & 0777) == 0700);
		CHECK(find(shared).empty());
	}
#endif

	TEST_CASE("File locks are exclusive")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("FileLock");
		const std::filesystem::path path = directory / "Test.lock";
		Scope<FileLock> lock = FileLock::Create(path);
		REQUIRE(lock);
		CHECK(FileSystem::Exists(path));
		CHECK_FALSE(FileLock::Create(path));     // It exists already
		CHECK_FALSE(FileLock::TryAcquire(path)); // Held, also from within this process

		lock.reset();
		const Scope<FileLock> again = FileLock::TryAcquire(path);
		CHECK(again);
		CHECK_FALSE(FileLock::TryAcquire(directory / "Missing.lock"));

		// Create never replaces an existing file, locked or not.
		const std::filesystem::path existing = directory / "Existing.lock";
		REQUIRE(FileSystem::WriteText(existing, "Kept"));
		CHECK_FALSE(FileLock::Create(existing));
		CHECK(FileSystem::ReadText(existing) == std::optional<std::string>("Kept"));
		CHECK(FileLock::TryAcquire(existing));
		// No temporary files are left behind.
		size_t entries = 0;
		std::error_code error;
		for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
			entries++;
		CHECK_FALSE(error);
		CHECK(entries == 2);
	}

	TEST_CASE("File locks are released when their process ends")
	{
		const std::filesystem::path path = Tests::CreateTemporaryDirectory("FileLockProcess") / "Owner.lock";
		REQUIRE(FileLock::Create(path)); // Released right away; the child takes it

		Process holder;
		REQUIRE(holder.Start(HelperProcess({ "--strata-test-helper=hold-file-lock", FileSystem::ToUTF8(path) })));
		std::string output;
		REQUIRE(Tests::WaitUntil([&]()
		{
			output += holder.TakeOutput();
			return output.find("locked") != std::string::npos || !holder.IsRunning();
		}, std::chrono::milliseconds(30000)));
		REQUIRE(output.find("locked") != std::string::npos);
		CHECK_FALSE(FileLock::TryAcquire(path));

		// The holder ends without releasing anything (as in a crash): the system releases the lock.
		CHECK(holder.Terminate());
		CHECK(Tests::WaitUntil([&]() { return FileLock::TryAcquire(path) != nullptr; }, std::chrono::milliseconds(10000)));
	}

	TEST_CASE("DynamicLibrary loads, resolves symbols and unloads")
	{
		const std::filesystem::path libraryPath = Platform::GetExecutableDirectory() / STRATA_TEST_LIBRARY_NAME;
		DynamicLibrary library;
		REQUIRE_MESSAGE(library.Load(libraryPath), library.GetLastError());
		CHECK(library.IsLoaded());

		using AddFunction = int (*)(int, int);
		AddFunction add = library.GetFunction<AddFunction>("StrataTestLibrary_Add");
		REQUIRE(add != nullptr);
		CHECK(add(2, 3) == 5);
		CHECK(library.GetSymbol("DoesNotExist") == nullptr);

		DynamicLibrary moved = std::move(library);
		CHECK_FALSE(library.IsLoaded());
		CHECK(moved.IsLoaded());
		moved.Unload();
		CHECK_FALSE(moved.IsLoaded());
		CHECK(moved.GetSymbol("StrataTestLibrary_Add") == nullptr);
	}

	TEST_CASE("DynamicLibrary can forget a library without unloading it")
	{
		const std::filesystem::path libraryPath = Platform::GetExecutableDirectory() / STRATA_TEST_LIBRARY_NAME;
		DynamicLibrary library;
		REQUIRE_MESSAGE(library.Load(libraryPath), library.GetLastError());
		library.Release();
		CHECK_FALSE(library.IsLoaded());
		CHECK(library.GetPath().empty());
		CHECK(library.GetSymbol("StrataTestLibrary_Add") == nullptr);

		// The released library is still loaded in the process; loading it again works.
		DynamicLibrary again;
		REQUIRE_MESSAGE(again.Load(libraryPath), again.GetLastError());
		using AddFunction = int (*)(int, int);
		AddFunction add = again.GetFunction<AddFunction>("StrataTestLibrary_Add");
		REQUIRE(add != nullptr);
		CHECK(add(20, 22) == 42);
	}

	TEST_CASE("DynamicLibrary reports errors for missing files")
	{
		DynamicLibrary library;
		CHECK_FALSE(library.Load(Platform::GetExecutableDirectory() / "DoesNotExist.library"));
		CHECK_FALSE(library.GetLastError().empty());
		CHECK(DynamicLibrary::GetPlatformFileName("Game").find("Game") != std::string::npos);
	}

	TEST_CASE("DynamicLibrary refuses a library file cut short and leaves the loader to other threads")
	{
		// A build cut short while it was written or copied: its headers and none of the code they describe. The platform's
		// loader must not read past the end of the file (on Linux that read faults inside the loader and leaves it locked;
		// see PosixDynamicLibrary.cpp).
		const std::filesystem::path libraryPath = Platform::GetExecutableDirectory() / STRATA_TEST_LIBRARY_NAME;
		const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(libraryPath);
		REQUIRE(bytes.has_value());
		constexpr size_t c_CutSize = 4096;
		REQUIRE(bytes->size() > c_CutSize);
		const std::filesystem::path cut = Tests::CreateTemporaryDirectory("CutLibrary") / FileSystem::FromUTF8(DynamicLibrary::GetPlatformFileName("Cut"));
		REQUIRE(FileSystem::WriteBytes(cut, std::span<const uint8_t>(bytes->data(), c_CutSize)));
		DynamicLibrary library;
		CHECK_FALSE(library.Load(cut));
		CHECK_FALSE(library.GetLastError().empty());
		CHECK_FALSE(library.IsLoaded());

		// Another thread loads the whole library: nothing was left holding the loader. (The thread is detached so that a
		// loader left locked fails the check instead of hanging the test.)
		auto loaded = std::make_shared<std::promise<bool>>();
		std::future<bool> result = loaded->get_future();
		std::thread([loaded, libraryPath]()
		{
			DynamicLibrary other;
			loaded->set_value(other.Load(libraryPath));
		}).detach();
		REQUIRE(result.wait_for(std::chrono::seconds(60)) == std::future_status::ready);
		CHECK(result.get());
	}

	TEST_CASE("Process captures output and exit codes")
	{
		Process::RunResult echo = Process::Run(HelperProcess({ "--strata-test-helper=echo", "hello world", "\xC3\xA9t\xC3\xA9", "quote\"d" }));
		REQUIRE_MESSAGE(echo.Started, echo.Error);
		CHECK(echo.ExitCode == 0);
		CHECK(echo.Output.find("hello world \xC3\xA9t\xC3\xA9 quote\"d") != std::string::npos);

		Process::RunResult errorOutput = Process::Run(HelperProcess({ "--strata-test-helper=stderr" }));
		CHECK(errorOutput.Output.find("error-output") != std::string::npos);

		Process::RunResult exitCode = Process::Run(HelperProcess({ "--strata-test-helper=exit-code", "7" }));
		CHECK(exitCode.ExitCode == 7);
	}

	TEST_CASE("Process captures stdout and stderr separately on request")
	{
		ProcessSpecification specification = HelperProcess({ "--strata-test-helper=split-output" });
		specification.Output = ProcessOutputMode::CaptureSeparate;
		Process::RunResult separate = Process::Run(specification);
		REQUIRE_MESSAGE(separate.Started, separate.Error);
		CHECK(separate.ExitCode == 0);
		CHECK(separate.Output.find("to-stdout") != std::string::npos);
		CHECK(separate.Output.find("to-stderr") == std::string::npos);
		CHECK(separate.ErrorOutput.find("to-stderr") != std::string::npos);
		CHECK(separate.ErrorOutput.find("to-stdout") == std::string::npos);

		// Merged by default.
		Process::RunResult merged = Process::Run(HelperProcess({ "--strata-test-helper=split-output" }));
		CHECK(merged.Output.find("to-stdout") != std::string::npos);
		CHECK(merged.Output.find("to-stderr") != std::string::npos);
		CHECK(merged.ErrorOutput.empty());
	}

	TEST_CASE("Process pipes input to the child")
	{
		ProcessSpecification specification = HelperProcess({ "--strata-test-helper=cat" });
		specification.PipeInput = true;
		specification.Output = ProcessOutputMode::CaptureSeparate;
		Process process;
		REQUIRE_MESSAGE(process.Start(specification), process.GetLastError());

		// A conversation: the child answers each line while its input stays open.
		std::string output;
		auto waitForOutput = [&](size_t size)
		{
			return Tests::WaitUntil([&]()
			{
				output += process.TakeOutput();
				return output.size() >= size;
			}, std::chrono::milliseconds(10000));
		};
		REQUIRE(process.WriteInput("first line\n"));
		REQUIRE(waitForOutput(11));
		CHECK(output == "first line\n");

		// More than a pipe buffer holds: writing blocks until the child has read enough.
		const std::string large = std::string(1024 * 1024, 'x') + "\n";
		REQUIRE(process.WriteInput(large));
		process.CloseInput();
		CHECK(process.Wait(std::chrono::milliseconds(10000)) == 0);
		REQUIRE(waitForOutput(11 + large.size()));
		CHECK(output.size() == 11 + large.size());
		CHECK(output.substr(11) == large);
		CHECK_FALSE(process.WriteInput("after the input was closed\n"));
	}

	TEST_CASE("Writing to a child that has exited fails without ending this process")
	{
		ProcessSpecification specification = HelperProcess({ "--strata-test-helper=exit-code", "0" });
		specification.PipeInput = true;
		specification.Output = ProcessOutputMode::Discard;
		Process process;
		REQUIRE_MESSAGE(process.Start(specification), process.GetLastError());
		REQUIRE(process.Wait(std::chrono::milliseconds(10000)) == 0);
		// The child never read its input; with its end closed, the write fails (on POSIX without a fatal SIGPIPE).
		CHECK_FALSE(process.WriteInput(std::string(256 * 1024, 'x')));
		CHECK_FALSE(process.WriteInput("again"));
	}

	TEST_CASE("Piped input needs captured or discarded output")
	{
		ProcessSpecification specification = HelperProcess({ "--strata-test-helper=exit-code", "0" });
		specification.PipeInput = true;
		specification.Output = ProcessOutputMode::Inherit;
		Process process;
		CHECK_FALSE(process.Start(specification));
		CHECK(process.GetLastError().find("Piped input") != std::string::npos);

		// Without piped input, there is nothing to write to.
		Process plain;
		REQUIRE(plain.Start(HelperProcess({ "--strata-test-helper=exit-code", "0" })));
		CHECK_FALSE(plain.WriteInput("x"));
		plain.CloseInput();
		CHECK(plain.Wait(std::chrono::milliseconds(10000)) == 0);
	}

	TEST_CASE("Process honors the working directory")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ProcessCwd");
		ProcessSpecification specification = HelperProcess({ "--strata-test-helper=cwd" });
		specification.WorkingDirectory = directory;
		Process::RunResult result = Process::Run(specification);
		REQUIRE(result.Started);
		const std::string expected = FileSystem::ToUTF8(std::filesystem::canonical(directory));
		const std::string actual = FileSystem::ToUTF8(std::filesystem::canonical(FileSystem::FromUTF8(result.Output.substr(0, result.Output.find_last_not_of("\r\n") + 1))));
		CHECK(actual == expected);
	}

	TEST_CASE("Process gives the child environment variables of its own")
	{
		Tests::ScopedEnvironmentVariable inherited("STRATA_TEST_INHERITED", "from the parent");
		Tests::ScopedEnvironmentVariable replaced("STRATA_TEST_REPLACED", "from the parent");
		ProcessSpecification specification = HelperProcess({ "--strata-test-helper=print-environment", "STRATA_TEST_INHERITED", "STRATA_TEST_REPLACED",
			"STRATA_TEST_ADDED" });

		// The parent's environment as it is.
		Process::RunResult result = Process::Run(specification);
		REQUIRE(result.Started);
		CHECK(result.Output.find("STRATA_TEST_INHERITED=from the parent") != std::string::npos);
		CHECK(result.Output.find("STRATA_TEST_REPLACED=from the parent") != std::string::npos);
		CHECK(result.Output.find("STRATA_TEST_ADDED is not set") != std::string::npos);

		// Variables added and replaced for the child; the last value of a name counts, and the parent keeps its own.
		specification.Environment = { { "STRATA_TEST_ADDED", "first" }, { "STRATA_TEST_REPLACED", "a = b; \xC3\xA9t\xC3\xA9" },
			{ "STRATA_TEST_ADDED", "C:/With Space/\xE5\x90\x8D" } };
		result = Process::Run(specification);
		REQUIRE(result.Started);
		CHECK(result.Output.find("STRATA_TEST_INHERITED=from the parent") != std::string::npos);
		CHECK(result.Output.find("STRATA_TEST_REPLACED=a = b; \xC3\xA9t\xC3\xA9") != std::string::npos);
		CHECK(result.Output.find("STRATA_TEST_ADDED=C:/With Space/\xE5\x90\x8D") != std::string::npos);
		CHECK(Platform::GetEnvVar("STRATA_TEST_REPLACED") == "from the parent");
		CHECK_FALSE(Platform::GetEnvVar("STRATA_TEST_ADDED").has_value());

#if defined(ST_PLATFORM_WINDOWS)
		// Windows compares names without case.
		specification.Environment = { { "Strata_Test_Replaced", "other case" } };
		result = Process::Run(specification);
		REQUIRE(result.Started);
		CHECK(result.Output.find("STRATA_TEST_REPLACED=other case") != std::string::npos);
#endif

		// Names no variable can have start nothing.
		for (const std::string& name : { std::string(), std::string("A=B"), std::string("A\0B", 3) })
		{
			specification.Environment = { { name, "value" } };
			Process process;
			CHECK_FALSE(process.Start(specification));
			CHECK(process.GetLastError().find("environment variable") != std::string::npos);
		}
		specification.Environment = { { "STRATA_TEST_ADDED", std::string("a\0b", 3) } };
		Process process;
		CHECK_FALSE(process.Start(specification));
	}

	TEST_CASE("The system's program for an extension is a program, or nothing")
	{
		CHECK_FALSE(Platform::FindAssociatedProgram("").has_value());
		CHECK_FALSE(Platform::FindAssociatedProgram("txt").has_value());
		CHECK_FALSE(Platform::FindAssociatedProgram(".strata-no-program-opens-this").has_value());
		// Which program opens text files is the machine's business; when there is one, it is there.
		if (const std::optional<std::filesystem::path> program = Platform::FindAssociatedProgram(".txt"))
		{
			CHECK(program->is_absolute());
			CHECK(FileSystem::IsRegularFile(*program));
		}
		else
		{
			MESSAGE("No program opens .txt files here, so none was checked");
		}
	}

	TEST_CASE("Process timeouts terminate the child")
	{
		Process::RunResult result = Process::Run(HelperProcess({ "--strata-test-helper=sleep", "30000" }), std::chrono::milliseconds(200));
		CHECK(result.Started);
		CHECK(result.TimedOut);
	}

	TEST_CASE("Process can be started, polled and terminated")
	{
		Process process;
		REQUIRE(process.Start(HelperProcess({ "--strata-test-helper=sleep", "30000" })));
		CHECK(process.GetProcessID() != 0);
		CHECK(process.IsRunning());
		CHECK_FALSE(process.Wait(std::chrono::milliseconds(10)).has_value());
		CHECK(process.Terminate());
		CHECK_FALSE(process.IsRunning());
		CHECK(process.GetExitCode().has_value());
	}

	TEST_CASE("Captured output reports when it ended")
	{
		Process idle;
		CHECK(idle.IsOutputFinished()); // Nothing captured

		Process process;
		REQUIRE(process.Start(HelperProcess({ "--strata-test-helper=echo", "last words" })));
		REQUIRE(process.Wait(std::chrono::seconds(30)));
		// The output can end after the exit; then everything is there.
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (!process.IsOutputFinished() && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		REQUIRE(process.IsOutputFinished());
		CHECK(process.TakeOutput().find("last words") != std::string::npos);
	}

	TEST_CASE("Terminating a process tree ends the processes the child started")
	{
		// The child starts a grandchild that appends to a file every 10 ms; both stop once the stop file exists, which the
		// test writes when it ends (also when it fails), so nothing outlives it.
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ProcessTree");
		const std::filesystem::path stop = directory / "Stop";
		struct StopHelpers
		{
			std::filesystem::path File;
			~StopHelpers() { FileSystem::WriteText(File, "stop"); }
		} stopHelpers { stop };

		// Starts the tree and returns the grandchild's process id once it beats.
		auto startTree = [&](Process& process, const std::filesystem::path& beats) -> uint32_t
		{
			ProcessSpecification specification = HelperProcess({ "--strata-test-helper=spawn-heartbeat", FileSystem::ToUTF8(beats), FileSystem::ToUTF8(stop) });
			specification.TerminateTree = true;
			REQUIRE(process.Start(specification));
			const std::filesystem::path pidFile = FileSystem::FromUTF8(FileSystem::ToUTF8(beats) + ".pid");
			uint32_t grandchild = 0;
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			while ((grandchild == 0 || FileSystem::GetFileSize(beats).value_or(0) == 0) && std::chrono::steady_clock::now() < deadline)
			{
				// The helper ends the id with a line end, so a line end means the whole id is there.
				const std::string text = FileSystem::ReadText(pidFile).value_or(std::string());
				if (grandchild == 0 && !text.empty() && text.back() == '\n'
					&& std::from_chars(text.data(), text.data() + text.size(), grandchild).ec != std::errc())
					grandchild = 0;
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			}
			REQUIRE(grandchild != 0);
			REQUIRE(FileSystem::GetFileSize(beats).value_or(0) > 0);
			return grandchild;
		};
		// After a grace period for a beat in flight, a dead grandchild writes nothing more (a live one writes ~50 times).
		auto beatsStopped = [](const std::filesystem::path& beats)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
			const uint64_t size = FileSystem::GetFileSize(beats).value_or(0);
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
			return FileSystem::GetFileSize(beats).value_or(0) == size;
		};

		const std::filesystem::path terminated = directory / "Terminated.txt";
		Process process;
		// On Windows the whole job is gone when Terminate() or the destructor returns: ending it only starts the processes'
		// ends, and one finishing a write (a virus scanner can hold it for long) would still add a beat after the grace period.
		// On POSIX the group is only signalled (and an ended grandchild stays a zombie until reaped): the grace period is all
		// there is.
		[[maybe_unused]] const uint32_t terminatedGrandchild = startTree(process, terminated);
		CHECK(process.Terminate());
#if defined(ST_PLATFORM_WINDOWS)
		CHECK_FALSE(Platform::IsProcessAlive(terminatedGrandchild));
#endif
		CHECK_FALSE(process.IsRunning());
		CHECK(beatsStopped(terminated));

		// Destroying the Process object while the child runs ends the tree as well.
		const std::filesystem::path destroyed = directory / "Destroyed.txt";
		[[maybe_unused]] uint32_t destroyedGrandchild = 0;
		{
			Process scoped;
			destroyedGrandchild = startTree(scoped, destroyed);
		}
#if defined(ST_PLATFORM_WINDOWS)
		CHECK_FALSE(Platform::IsProcessAlive(destroyedGrandchild));
#endif
		CHECK(beatsStopped(destroyed));
	}

	TEST_CASE("Starting a missing executable fails cleanly")
	{
		ProcessSpecification specification;
		specification.Executable = Platform::GetExecutableDirectory() / "missing-executable-strata";
		Process process;
		CHECK_FALSE(process.Start(specification));
		CHECK_FALSE(process.GetLastError().empty());
	}

	TEST_CASE("CrashGuard runs normal functions")
	{
		bool flag = false;
		CHECK(CrashGuard::Invoke(SetFlag, &flag));
		CHECK(flag);
	}

	TEST_CASE("CrashGuard contains access violations")
	{
		CrashInfo info;
		CHECK_FALSE(CrashGuard::Invoke(WriteToNull, nullptr, &info));
		CHECK_FALSE(info.Description.empty());
		CHECK_FALSE(IsOnAlternateSignalStack());

		// The guard keeps working after a fault.
		bool flag = false;
		CHECK(CrashGuard::Invoke(SetFlag, &flag));
		CHECK(flag);
		CHECK_FALSE(CrashGuard::Invoke(WriteToNull, nullptr, &info));
		CHECK_FALSE(IsOnAlternateSignalStack());
	}

	TEST_CASE("CrashGuard contains integer division by zero")
	{
#if defined(__aarch64__) || defined(_M_ARM64)
		// ARM64 integer division by zero returns 0 instead of trapping.
		MESSAGE("Skipped: integer division does not trap on ARM64");
#else
		int divisor = 0;
		CrashInfo info;
		CHECK_FALSE(CrashGuard::Invoke(DivideByZero, &divisor, &info));
		CHECK_FALSE(info.Description.empty());
		CHECK_FALSE(IsOnAlternateSignalStack());
#endif
	}

	TEST_CASE("CrashGuard contains stack overflows repeatedly")
	{
		for (int attempt = 0; attempt < 2; attempt++)
		{
			CrashInfo info;
			CHECK_FALSE(CrashGuard::Invoke(OverflowStack, nullptr, &info));
			CHECK_FALSE(info.Description.empty());
			CHECK_FALSE(IsOnAlternateSignalStack());
		}

		// Also after other faults.
		const RepeatedFaults faults = FaultRepeatedly();
		CHECK(faults.Contained == 6);
		CHECK(faults.OnAlternateStackAfterwards == 0);
	}

	TEST_CASE("CrashGuard contains repeated faults on other threads")
	{
		// Each thread gets its own alternate signal stack (and on macOS its own recovery stack).
		for (int threadIndex = 0; threadIndex < 2; threadIndex++)
		{
			RepeatedFaults faults;
			std::thread thread([&faults]() { faults = FaultRepeatedly(); });
			thread.join();
			INFO("Thread ", threadIndex);
			CHECK(faults.Contained == 6);
			CHECK(faults.OnAlternateStackAfterwards == 0);
		}
	}

#if defined(ST_PLATFORM_WINDOWS)
	TEST_CASE("CrashGuard keeps every guarded thread the stack that containing an overflow takes")
	{
		// Without the guarantee, dispatching a stack overflow on a processor with AVX-512 overflows again and ends the process.
		// The test framework raises it on the thread that runs the tests only, so the check runs on a thread of its own.
		ULONG before = 0;
		ULONG after = 0;
		bool flag = false;
		std::thread thread([&]()
		{
			SetThreadStackGuarantee(&before); // 0 queries without changing it
			CrashGuard::Invoke(SetFlag, &flag);
			SetThreadStackGuarantee(&after);
		});
		thread.join();
		INFO("Guarantee before the first guarded call: ", before, " bytes");
		CHECK(flag);
		CHECK(after >= c_CrashGuardStackGuaranteeBytes);
	}
#endif

	TEST_CASE("CrashGuard supports nesting")
	{
		bool innerCaught = false;
		CHECK(CrashGuard::Invoke(NestedGuard, &innerCaught));
		CHECK(innerCaught);
		CHECK_FALSE(IsOnAlternateSignalStack());

		// A stack overflow is still contained after a fault in a nested guard.
		CHECK_FALSE(CrashGuard::Invoke(OverflowStack, nullptr));
		CHECK_FALSE(IsOnAlternateSignalStack());
	}

#if defined(ST_PLATFORM_POSIX)
	TEST_CASE("CrashGuard leaves the signal mask as it was")
	{
		// The guard does not save the mask on every call; after a fault the delivered signal must be unblocked again.
		sigset_t before;
		REQUIRE(pthread_sigmask(SIG_BLOCK, nullptr, &before) == 0);
		for (int attempt = 0; attempt < 2; attempt++)
		{
			CrashInfo info;
			CHECK_FALSE(CrashGuard::Invoke(WriteToNull, nullptr, &info));
#if !defined(__aarch64__) && !defined(_M_ARM64)
			int divisor = 0;
			CHECK_FALSE(CrashGuard::Invoke(DivideByZero, &divisor, &info));
#endif
			sigset_t after;
			REQUIRE(pthread_sigmask(SIG_BLOCK, nullptr, &after) == 0);
			for (int signal = 1; signal < NSIG; signal++)
			{
				INFO("Signal ", signal);
				CHECK(sigismember(&after, signal) == sigismember(&before, signal));
			}
			CHECK_FALSE(IsOnAlternateSignalStack());
		}
	}

	TEST_CASE("Faults outside guarded calls go to the handler installed before the guard, every time")
	{
		const Process::RunResult result = Process::Run(HelperProcess({ "--strata-test-helper=signal-chaining" }), std::chrono::milliseconds(60000));
		INFO("Output: ", result.Output);
		REQUIRE(result.Started);
		CHECK_FALSE(result.TimedOut);
		CHECK(result.ExitCode == 0);
	}

	TEST_CASE("Signals another process sends during a guarded call are not contained")
	{
		const Process::RunResult result = Process::Run(HelperProcess({ "--strata-test-helper=external-signal" }), std::chrono::milliseconds(60000));
		INFO("Output: ", result.Output);
		REQUIRE(result.Started);
		CHECK_FALSE(result.TimedOut);
		CHECK(result.ExitCode == 128 + SIGFPE);
		CHECK_FALSE(HasOutputLine(result.Output, "contained"));
	}

	TEST_CASE("abort() in guarded code is reported and ends the process")
	{
		// It cannot be contained safely (the C library may hold allocator locks), so it must neither be swallowed nor hang.
		const Process::RunResult result = Process::Run(HelperProcess({ "--strata-test-helper=guarded-abort" }), std::chrono::milliseconds(60000));
		INFO("Output: ", result.Output);
		REQUIRE(result.Started);
		CHECK_FALSE(result.TimedOut);
		CHECK(result.ExitCode == 128 + SIGABRT);
		CHECK(result.Output.find("called abort()") != std::string::npos);
		CHECK_FALSE(HasOutputLine(result.Output, "contained"));
	}
#endif

#if defined(ST_PLATFORM_LINUX)
	TEST_CASE("Thread cancellation passes through guarded calls")
	{
		// glibc ends a thread (pthread_exit, pthread_cancel) by unwinding it with an exception that must not be swallowed.
		const Process::RunResult result = Process::Run(HelperProcess({ "--strata-test-helper=guarded-thread-exit" }), std::chrono::milliseconds(60000));
		INFO("Output: ", result.Output);
		REQUIRE(result.Started);
		CHECK(result.ExitCode == 0);
		CHECK(result.Output.find("exited") != std::string::npos);
	}
#endif

	TEST_CASE("CrashGuard contains C++ exceptions")
	{
		CrashInfo info;
		CHECK_FALSE(CrashGuard::Invoke(ThrowException, nullptr, &info));
		CHECK(info.Description.find("C++ exception") != std::string::npos);

		bool innerCaught = false;
		CHECK(CrashGuard::Invoke(NestedThrow, &innerCaught));
		CHECK(innerCaught);

		// The guard keeps working: later faults are still contained.
		CHECK_FALSE(CrashGuard::Invoke(WriteToNull, nullptr, &info));
		bool flag = false;
		CHECK(CrashGuard::Invoke(SetFlag, &flag));
		CHECK(flag);
	}
}
