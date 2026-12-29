#include <doctest/doctest.h>

#include "TestCrashReporter.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Platform.h>
#include <Strata/Core/PlatformDetection.h>
#include <Strata/Core/Symbolizer.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if !defined(ST_PLATFORM_WINDOWS)
	#include <pthread.h>
	#include <signal.h>
	#include <unistd.h>
#endif

// The tests run without doctest's POSIX signal handling (it would replace the script crash guard's handlers, see
// DOCTEST_CONFIG_NO_POSIX_SIGNALS), so a crash outside a guarded call would end the run without naming the test. This
// listener remembers the running test case, and a fatal signal handler prints it before the signal's default action
// ends the process. The handler is installed during static initialization, before any crash guard: the guard passes
// faults outside guarded calls on to it. On Windows doctest's own crash reporting names the test.
namespace
{

	// Written by the main thread when a test case starts, read by the signal handler; a torn read only garbles the
	// diagnostic.
	char s_CurrentTestCase[512] = {};

	void SetCurrentTestCase(const char* suite, const char* name)
	{
		size_t length = 0;
		auto append = [&length](const char* text)
		{
			const size_t available = sizeof(s_CurrentTestCase) - 1 - length;
			const size_t count = text ? std::min(std::strlen(text), available) : 0;
			std::memcpy(s_CurrentTestCase + length, text, count);
			length += count;
		};
		if (suite && *suite)
		{
			append(suite);
			append(" / ");
		}
		append(name);
		s_CurrentTestCase[length] = '\0';
	}

	enum class TraceMode
	{
		Off,
		Starts,
		Results
	};

	// STRATA_TEST_TRACE=1 also prints every test case as it starts (CI sets it): the last one printed before a process
	// dies names the culprit even when the crash bypasses the signal handler below. STRATA_TEST_TRACE=results prints how
	// each ended too, a line per event that reaches the reader whatever happens to the process afterwards
	// (Tools/SecondGPU.py reads them).
	TraceMode GetTraceMode()
	{
		const std::optional<std::string> value = Strata::Platform::GetEnvVar("STRATA_TEST_TRACE");
		if (value && *value == "1")
			return TraceMode::Starts;
		if (value && *value == "results")
			return TraceMode::Results;
		return TraceMode::Off;
	}

	void PrintCall(const std::string& function, const std::string& file, uint32_t line)
	{
		std::fprintf(stderr, "    %s", function.empty() ? "(unknown)" : function.c_str());
		if (!file.empty())
			std::fprintf(stderr, " (%s:%u)", file.c_str(), line);
		std::fprintf(stderr, "\n");
	}

	std::atomic<bool> s_HangWatched = false;
	std::atomic<bool> s_HangReported = false;

	// What every other thread of the process is doing, on the standard error stream.
	void PrintThreadStacks()
	{
		const std::vector<Strata::Symbolizer::ThreadStack> stacks = Strata::Symbolizer::CaptureThreadStacks();
		std::vector<Strata::Symbolizer::Frame> frames;
		// The bare addresses first: naming them reads the modules' symbols, which waits for ever if the hang is there.
		for (const Strata::Symbolizer::ThreadStack& stack : stacks)
		{
			std::fprintf(stderr, "[thread] %llu %s, at", static_cast<unsigned long long>(stack.ThreadID), stack.Name.c_str());
			for (size_t index = 0; index < stack.Addresses.size(); index++)
			{
				// A return address may be the first of the next line, or the next function: the call before it is meant.
				const Strata::Symbolizer::Frame& frame = frames.emplace_back(Strata::Symbolizer::Describe(stack.Addresses[index] - (index == 0 ? 0 : 1)));
				std::fprintf(stderr, " %s+0x%llx", Strata::FileSystem::ToUTF8(frame.ModulePath.filename()).c_str(),
					static_cast<unsigned long long>(frame.Address - frame.ModuleBase));
			}
			std::fprintf(stderr, "\n");
		}
		std::fflush(stderr);
		Strata::Symbolizer::Resolve(frames, {});
		size_t next = 0;
		for (const Strata::Symbolizer::ThreadStack& stack : stacks)
		{
			std::fprintf(stderr, "[thread] %llu %s\n", static_cast<unsigned long long>(stack.ThreadID), stack.Name.c_str());
			for (size_t index = 0; index < stack.Addresses.size(); index++)
			{
				const Strata::Symbolizer::Frame& frame = frames[next++];
				for (const Strata::Symbolizer::InlinedCall& call : frame.Inlined)
					PrintCall(call.Function, call.File, call.Line);
				PrintCall(frame.Function, frame.File, frame.Line);
			}
		}
		std::fflush(stderr);
	}

	// STRATA_TEST_STACKS_AFTER=<seconds>: a run that is still going so long after it began writes the test case it is in and the stacks
	// of its threads, once, and goes on. CI sets it a little below CTest's limit, so that a run which hangs says where before it is
	// ended. The thread is let go: it must also see a process that hangs as it ends. The run waits until it has begun: a short run on a busy
	// machine could end before, and a thread that starts then makes its thread-local data (doctest has some) on a heap that is gone,
	// which ends the process with an access violation.
	void WatchForHang()
	{
		const std::optional<std::string> value = Strata::Platform::GetEnvVar("STRATA_TEST_STACKS_AFTER");
		if (!value)
			return;
		uint32_t seconds = 0;
		const auto [end, error] = std::from_chars(value->data(), value->data() + value->size(), seconds);
		if (error != std::errc() || end != value->data() + value->size() || seconds == 0)
		{
			std::fprintf(stderr, "STRATA_TEST_STACKS_AFTER must be a number of seconds above 0, not '%s'\n", value->c_str());
			return;
		}
		std::thread([limit = std::chrono::seconds(seconds)]()
		{
			s_HangWatched.store(true);
			std::this_thread::sleep_for(limit);
			std::fprintf(stderr, "[still running] after %lld s, in: %s\n", static_cast<long long>(limit.count()), s_CurrentTestCase);
			std::fflush(stderr);
			PrintThreadStacks();
			// What doctest had to say so far waits in the buffer of a stream that is no terminal. Last: a stopped thread may hold it.
			std::fflush(stdout);
			s_HangReported.store(true);
		}).detach();
		while (!s_HangWatched.load())
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}

	std::string JoinLines(std::string text)
	{
		std::replace(text.begin(), text.end(), '\r', ' ');
		std::replace(text.begin(), text.end(), '\n', ' ');
		return text;
	}

	struct CurrentTestCaseListener final : doctest::IReporter
	{
		explicit CurrentTestCaseListener(const doctest::ContextOptions&)
			: m_Trace(GetTraceMode())
		{
		}

		void report_query(const doctest::QueryData&) override {}
		void test_run_start() override { WatchForHang(); }
		void test_run_end(const doctest::TestRunStats&) override {}
		void test_case_start(const doctest::TestCaseData& data) override
		{
			SetCurrentTestCase(data.m_test_suite, data.m_name);
			if (m_Trace != TraceMode::Off)
				PrintTrace("test case", s_CurrentTestCase);
		}
		void test_case_reenter(const doctest::TestCaseData&) override {}
		void test_case_end(const doctest::CurrentTestCaseStats& stats) override
		{
			if (m_Trace != TraceMode::Results)
				return;
			char seconds[32] = {};
			std::snprintf(seconds, sizeof(seconds), "%.2f", stats.seconds);
			PrintTrace(stats.testCaseSuccess ? "passed" : "failed", seconds);
		}
		void test_case_exception(const doctest::TestCaseException& exception) override
		{
			if (m_Trace == TraceMode::Results)
				PrintTrace("failure", JoinLines(std::string("exception: ") + exception.error_string.c_str() + FormatUnwoundContexts()));
		}
		void subcase_start(const doctest::SubcaseSignature&) override {}
		void subcase_end() override {}
		void log_assert(const doctest::AssertData& data) override
		{
			if (m_Trace != TraceMode::Results || !data.m_failed || (data.m_at & doctest::assertType::is_warn))
				return;
			const std::string outcome = data.m_threw ? std::string(" threw ") + data.m_exception.c_str() : std::string(" is ") + data.m_decomp.c_str();
			PrintTrace("failure", JoinLines(std::string(data.m_file) + ":" + std::to_string(data.m_line) + ": " + data.m_expr + outcome + FormatContexts()));
		}
		void log_message(const doctest::MessageData& data) override
		{
			if (m_Trace != TraceMode::Results)
				return;
			const std::string text = JoinLines(data.m_string.c_str());
			// "skipped: <what the device lacks>" is what a test says that cannot run there.
			if (text.starts_with("skipped: "))
				PrintTrace("skipped", text.substr(std::strlen("skipped: ")));
			else if (!(data.m_severity & doctest::assertType::is_warn))
				PrintTrace("failure", std::string(data.m_file) + ":" + std::to_string(data.m_line) + ": " + text + JoinLines(FormatContexts()));
		}
		void test_case_skipped(const doctest::TestCaseData&) override {}
	private:
		static void PrintTrace(const char* event, const std::string& text)
		{
			std::fprintf(stderr, "[%s] %s\n", event, text.c_str());
			std::fflush(stderr);
		}

		// What the test logged around the failure (INFO, CAPTURE).
		static std::string FormatContexts()
		{
			std::ostringstream stream;
			const doctest::IContextScope* const* contexts = get_active_contexts();
			for (int index = 0; index < get_num_active_contexts(); index++)
			{
				stream << (index == 0 ? "; logged: " : ", ");
				contexts[index]->stringify(&stream);
			}
			return stream.str();
		}

		// The same after an exception, which has destroyed the scopes: doctest kept their texts.
		static std::string FormatUnwoundContexts()
		{
			std::string text;
			const doctest::String* contexts = get_stringified_contexts();
			for (int index = get_num_stringified_contexts(); index > 0; index--)
				text += (text.empty() ? "; logged: " : ", ") + std::string(contexts[index - 1].c_str());
			return text;
		}

		TraceMode m_Trace = TraceMode::Off;
	};

#if !defined(ST_PLATFORM_WINDOWS)
	void WriteToStandardError(const char* text)
	{
		// Async-signal-safe output; a failed write leaves nothing else to do.
		if (write(STDERR_FILENO, text, std::strlen(text)) < 0)
			return;
	}

	void ReportFatalSignal(int signal)
	{
		WriteToStandardError("\nFatal signal ");
		char number[16] = {};
		int value = signal;
		int length = 0;
		do
		{
			number[length++] = static_cast<char>('0' + value % 10);
			value /= 10;
		} while (value > 0 && length < 15);
		for (int index = 0; index < length / 2; index++)
			std::swap(number[index], number[length - 1 - index]);
		WriteToStandardError(number);
		WriteToStandardError(" in test case: ");
		WriteToStandardError(s_CurrentTestCase[0] ? s_CurrentTestCase : "(none)");
		WriteToStandardError("\n");
		// End the process with the signal's default action. The crash guard calls this handler directly for faults outside
		// guarded calls (SA_RESETHAND only applies when the kernel invokes it), so restore the default action and unblock
		// the signal explicitly; raising it again would otherwise come back to the guard.
		struct sigaction defaultAction = {};
		defaultAction.sa_handler = SIG_DFL;
		sigemptyset(&defaultAction.sa_mask);
		sigaction(signal, &defaultAction, nullptr);
		sigset_t unblock;
		sigemptyset(&unblock);
		sigaddset(&unblock, signal);
		pthread_sigmask(SIG_UNBLOCK, &unblock, nullptr);
		raise(signal);
	}

	bool InstallFatalSignalReporter()
	{
		struct sigaction action = {};
		action.sa_handler = ReportFatalSignal;
		sigemptyset(&action.sa_mask);
		action.sa_flags = SA_RESETHAND | SA_NODEFER | SA_ONSTACK;
		for (int signal : { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGTRAP, SIGABRT })
			sigaction(signal, &action, nullptr);
		return true;
	}

	[[maybe_unused]] const bool s_FatalSignalReporterInstalled = InstallFatalSignalReporter();
#endif

}

namespace Strata::Tests
{

	bool IsHangWatched()
	{
		return s_HangWatched.load();
	}

	bool IsHangReported()
	{
		return s_HangReported.load();
	}

}

REGISTER_LISTENER("current-test-case", 1, CurrentTestCaseListener);
