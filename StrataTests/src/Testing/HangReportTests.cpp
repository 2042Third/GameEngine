#include <doctest/doctest.h>

#include "TestCrashReporter.h"
#include "TestHelpers.h"

#include <Strata/Core/Platform.h>
#include <Strata/Core/PlatformDetection.h>
#include <Strata/Core/Process.h>
#include <Strata/Core/Symbolizer.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

// What a test run that hangs says of itself (STRATA_TEST_STACKS_AFTER, TestCrashReporter.cpp) and where it gets it
// (Symbolizer::CaptureThreadStacks).

using namespace Strata;

namespace
{

	std::atomic<bool> s_Waiting = false;
	std::atomic<bool> s_Release = false;

	// Its name is looked for in the stacks.
	void WaitInHangReportTest()
	{
		s_Waiting.store(true);
		while (!s_Release.load())
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}

	struct HeldThread
	{
		HeldThread()
			: Thread([]()
			{
				Platform::SetCurrentThreadName("Hang Report");
				WaitInHangReportTest();
			})
		{
			while (!s_Waiting.load())
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}

		~HeldThread()
		{
			s_Release.store(true);
			Thread.join();
			s_Waiting.store(false);
			s_Release.store(false);
		}

		std::thread Thread;
	};

	// Thread-local data that takes long to make, in a process that asks for it: with MSVC every new thread makes a program's thread-local
	// data before it runs anything of its own. Elsewhere only a thread that uses it does.
	const bool s_ThreadsBeginSlowly = Platform::GetEnvVar("STRATA_TEST_SLOW_THREADS").has_value();

	struct SlowThreadData
	{
		SlowThreadData()
		{
			if (s_ThreadsBeginSlowly)
				std::this_thread::sleep_for(std::chrono::milliseconds(300));
		}
	};

	[[maybe_unused]] thread_local SlowThreadData t_SlowThreadData;

	bool HasThreadStacks()
	{
#if defined(ST_PLATFORM_WINDOWS) && defined(_M_X64)
		return true;
#else
		return false;
#endif
	}

	std::vector<Symbolizer::Frame> Name(const std::vector<uint64_t>& addresses)
	{
		std::vector<Symbolizer::Frame> frames;
		for (const uint64_t address : addresses)
			frames.push_back(Symbolizer::Describe(frames.empty() ? address : address - 1)); // All but the first are return addresses
		Symbolizer::Resolve(frames, {});
		return frames;
	}

	bool HoldsTestFunction(const std::vector<Symbolizer::Frame>& frames)
	{
		const auto isTestFunction = [](const auto& call) { return call.Function.find("WaitInHangReportTest") != std::string::npos; };
		return std::any_of(frames.begin(), frames.end(), [&](const Symbolizer::Frame& frame)
		{
			return isTestFunction(frame) || std::any_of(frame.Inlined.begin(), frame.Inlined.end(), isTestFunction);
		});
	}

}

TEST_SUITE("Testing.HangReport")
{
	TEST_CASE("Every other thread's stack is read, and the threads go on")
	{
		if (!HasThreadStacks())
		{
			CHECK(Symbolizer::CaptureThreadStacks().empty());
			return;
		}
		HeldThread held;
		for (int round = 0; round < 3; round++)
		{
			const std::vector<Symbolizer::ThreadStack> stacks = Symbolizer::CaptureThreadStacks();
			const auto found = std::find_if(stacks.begin(), stacks.end(), [](const Symbolizer::ThreadStack& stack) { return stack.Name == "Hang Report"; });
			REQUIRE(found != stacks.end());
			CHECK(found->Addresses.size() >= 3);
			CHECK(HoldsTestFunction(Name(found->Addresses)));
		}
	}

	// Run by the next case. The process ends the thread that reports when it ends itself, so it stays until the report is out: naming the
	// addresses reads gigabytes of symbols, which a busy machine takes seconds for.
	TEST_CASE("waits longer than the run's limit" * doctest::skip())
	{
		HeldThread held;
		CHECK(Tests::WaitUntil([]() { return Tests::IsHangReported(); }, std::chrono::seconds(100)));
	}

	TEST_CASE("A run that is still going at its limit says which test case it is in and where its threads are")
	{
		ProcessSpecification specification;
		specification.Executable = Tests::GetTestExecutablePath();
		specification.Arguments = { "--test-suite=Testing.HangReport", "--test-case=waits longer*", "--no-skip" };
		specification.Environment = { { "STRATA_TEST_STACKS_AFTER", "1" } };
		specification.TerminateTree = true;
		const Process::RunResult result = Process::Run(specification, std::chrono::seconds(120));
		INFO(result.Output);
		CHECK(result.ExitCode == 0); // It reports and goes on
		CHECK(result.Output.find("[still running] after 1 s, in: Testing.HangReport / waits longer than the run's limit") != std::string::npos);
		if (HasThreadStacks())
		{
			CHECK(result.Output.find(" Hang Report") != std::string::npos);
			CHECK(result.Output.find("WaitInHangReportTest") != std::string::npos);
		}
	}

	// Run by the next case, alone.
	TEST_CASE("has its watcher from the first case on" * doctest::skip())
	{
		CHECK(Tests::IsHangWatched());
	}

	// A thread that begins only as a short run ends makes its thread-local data on a heap that is gone, which ended the run with an
	// access violation.
	TEST_CASE("A run begins once the thread that watches for a hang does, however slowly threads begin")
	{
		ProcessSpecification specification;
		specification.Executable = Tests::GetTestExecutablePath();
		specification.Arguments = { "--test-suite=Testing.HangReport", "--test-case=has its watcher*", "--no-skip" };
		specification.Environment = { { "STRATA_TEST_STACKS_AFTER", "600" }, { "STRATA_TEST_SLOW_THREADS", "1" } };
		specification.TerminateTree = true;
		const Process::RunResult result = Process::Run(specification, std::chrono::seconds(120));
		INFO(result.Output);
		CHECK(result.ExitCode == 0);
		CHECK(result.Output.find("1 passed") != std::string::npos);
	}
}
