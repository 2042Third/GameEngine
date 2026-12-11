#include <doctest/doctest.h>

#include "Strata/Core/BackgroundLogSink.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Log.h"
#include "Strata/Core/LogFiles.h"
#include "Strata/Core/Process.h"
#include "TestHelpers.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/base_sink.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace Strata;

namespace
{

	// An inner sink standing in for a console or a file: it records the messages it writes and, while its gate is closed,
	// blocks every write (a console the person scrolls, a pipe whose reader is busy).
	class GatedSink final : public spdlog::sinks::base_sink<std::mutex>
	{
	public:
		void Close()
		{
			std::scoped_lock<std::mutex> lock(m_GateMutex);
			m_Open = false;
		}

		void Open()
		{
			{
				std::scoped_lock<std::mutex> lock(m_GateMutex);
				m_Open = true;
			}
			m_Gate.notify_all();
		}

		std::vector<std::string> GetWritten() const
		{
			std::scoped_lock<std::mutex> lock(m_GateMutex);
			return m_Written;
		}

		size_t GetFlushCount() const
		{
			std::scoped_lock<std::mutex> lock(m_GateMutex);
			return m_Flushes;
		}
	protected:
		void sink_it_(const spdlog::details::log_msg& message) override
		{
			std::unique_lock<std::mutex> lock(m_GateMutex);
			m_Gate.wait(lock, [this]() { return m_Open; });
			m_Written.emplace_back(message.payload.data(), message.payload.size());
		}

		void flush_() override
		{
			std::scoped_lock<std::mutex> lock(m_GateMutex);
			m_Flushes++;
		}
	private:
		mutable std::mutex m_GateMutex;
		std::condition_variable m_Gate;
		bool m_Open = true;
		std::vector<std::string> m_Written;
		size_t m_Flushes = 0;
	};

	// An inner sink whose every write takes a while (a slow console), recording what it wrote.
	class SlowSink final : public spdlog::sinks::base_sink<std::mutex>
	{
	public:
		explicit SlowSink(std::chrono::microseconds writeTime)
			: m_WriteTime(writeTime)
		{
		}

		std::vector<std::string> GetWritten() const
		{
			std::scoped_lock<std::mutex> lock(m_RecordMutex);
			return m_Written;
		}

		bool HasWritten(const std::string& text) const
		{
			std::scoped_lock<std::mutex> lock(m_RecordMutex);
			return std::find(m_Written.begin(), m_Written.end(), text) != m_Written.end();
		}
	protected:
		void sink_it_(const spdlog::details::log_msg& message) override
		{
			// Busy, as a console write is (sleeping would take at least a scheduler tick).
			const auto end = std::chrono::steady_clock::now() + m_WriteTime;
			while (std::chrono::steady_clock::now() < end)
				std::this_thread::yield();
			std::scoped_lock<std::mutex> lock(m_RecordMutex);
			m_Written.emplace_back(message.payload.data(), message.payload.size());
		}

		void flush_() override {}
	private:
		const std::chrono::microseconds m_WriteTime;
		mutable std::mutex m_RecordMutex;
		std::vector<std::string> m_Written;
	};

	// A sink that holds the thread writing one given message until it is released.
	class HoldingSink final : public spdlog::sinks::base_sink<std::mutex>
	{
	public:
		explicit HoldingSink(std::string held)
			: m_Held(std::move(held))
		{
		}

		void Release()
		{
			{
				std::scoped_lock<std::mutex> lock(m_HoldMutex);
				m_Released = true;
			}
			m_Hold.notify_all();
		}

		bool IsHolding() const
		{
			std::scoped_lock<std::mutex> lock(m_HoldMutex);
			return m_Holding;
		}

		std::vector<std::string> GetWritten() const
		{
			std::scoped_lock<std::mutex> lock(m_HoldMutex);
			return m_Written;
		}
	protected:
		void sink_it_(const spdlog::details::log_msg& message) override
		{
			std::string text(message.payload.data(), message.payload.size());
			std::unique_lock<std::mutex> lock(m_HoldMutex);
			if (text == m_Held)
			{
				m_Holding = true;
				m_Hold.wait(lock, [this]() { return m_Released; });
				m_Holding = false;
			}
			m_Written.push_back(std::move(text));
		}

		void flush_() override {}
	private:
		const std::string m_Held;
		mutable std::mutex m_HoldMutex;
		std::condition_variable m_Hold;
		bool m_Holding = false;
		bool m_Released = false;
		std::vector<std::string> m_Written;
	};

	// A logger as Log::Init makes them: the background sink, and a flush on warnings and errors.
	spdlog::logger MakeLogger(const std::shared_ptr<BackgroundLogSink>& sink)
	{
		spdlog::logger logger("Test", sink);
		logger.set_level(spdlog::level::trace);
		logger.flush_on(spdlog::level::warn);
		return logger;
	}

	constexpr std::chrono::seconds c_Timeout(30);

	// A thread that logs "busy <n>" a little faster than the slow sink writes, so the writer never finds the queue empty,
	// until it is stopped (when it goes out of scope at the latest) or for `limit`.
	class BusyLogger
	{
	public:
		BusyLogger(spdlog::logger& logger, std::chrono::microseconds interval, std::chrono::seconds limit)
		{
			m_Thread = std::thread([this, &logger, interval, limit]()
			{
				// Each message `interval` after the previous one: a thread that kept to a fixed schedule would log in bursts to
				// catch up after the machine held it up, outrunning a writer held up as well, and the queue would grow with the
				// machine's load.
				const auto start = std::chrono::steady_clock::now();
				auto due = start;
				for (uint64_t index = 0; !m_StopRequested && std::chrono::steady_clock::now() < start + limit; index++)
				{
					while (std::chrono::steady_clock::now() < due)
						std::this_thread::yield();
					logger.info("busy {}", index);
					m_Logged++;
					due = std::chrono::steady_clock::now() + interval;
				}
				m_Logging = false;
			});
		}

		~BusyLogger()
		{
			Stop();
		}

		BusyLogger(const BusyLogger&) = delete;
		BusyLogger& operator=(const BusyLogger&) = delete;

		void Stop()
		{
			m_StopRequested = true;
			if (m_Thread.joinable())
				m_Thread.join();
		}

		bool IsLogging() const { return m_Logging; }
		uint64_t GetLogged() const { return m_Logged; }
	private:
		std::atomic<bool> m_StopRequested = false;
		std::atomic<bool> m_Logging = true;
		std::atomic<uint64_t> m_Logged = 0;
		std::thread m_Thread;
	};

}

TEST_SUITE("Core.Log")
{
	TEST_CASE("Log calls return while the console or file they go to is blocked, and the messages follow in order")
	{
		const auto inner = std::make_shared<GatedSink>();
		const auto sink = std::make_shared<BackgroundLogSink>(std::vector<spdlog::sink_ptr> { inner });
		spdlog::logger logger = MakeLogger(sink);

		// With the inner sink blocked, the calls still return: they only queue (were they written by the calling thread,
		// the first would wait for the gate).
		inner->Close();
		std::future<void> logged = std::async(std::launch::async, [&logger]()
		{
			for (int index = 0; index < 5; index++)
				logger.info("message {}", index);
		});
		const bool returned = logged.wait_for(c_Timeout) == std::future_status::ready;
		// Opened before anything can end the test: the future's destructor waits for calls that wait for the gate.
		inner->Open();
		REQUIRE(returned);

		logger.flush();
		const std::vector<std::string> written = inner->GetWritten();
		REQUIRE(written.size() == 5);
		for (size_t index = 0; index < written.size(); index++)
			CHECK(written[index] == "message " + std::to_string(index));
		CHECK(inner->GetFlushCount() >= 1);
	}

	TEST_CASE("Warnings and errors are written when the call that logs them returns")
	{
		const auto inner = std::make_shared<GatedSink>();
		const auto sink = std::make_shared<BackgroundLogSink>(std::vector<spdlog::sink_ptr> { inner });
		spdlog::logger logger = MakeLogger(sink);

		logger.info("before");
		logger.warn("warning");
		// The flush the warning triggers waited for the writer: the warning and everything before it are written.
		std::vector<std::string> written = inner->GetWritten();
		REQUIRE(written.size() == 2);
		CHECK(written[0] == "before");
		CHECK(written[1] == "warning");

		logger.error("error");
		written = inner->GetWritten();
		REQUIRE(written.size() == 3);
		CHECK(written[2] == "error");
	}

	TEST_CASE("Nothing is queued after Stop: a message logged meanwhile is written by its thread, after those before Stop")
	{
		// The writer is held writing "early" while Stop is called. Had "late" been queued, Stop would have waited for it too
		// (and for whatever else other threads logged before the writer got to the end of the queue).
		const auto inner = std::make_shared<HoldingSink>("early");
		const auto sink = std::make_shared<BackgroundLogSink>(std::vector<spdlog::sink_ptr> { inner });
		spdlog::logger logger = MakeLogger(sink);
		logger.info("early");
		REQUIRE(Tests::WaitUntil([&inner]() { return inner->IsHolding(); }, c_Timeout));

		std::future<void> stopped = std::async(std::launch::async, [&sink]() { sink->Stop(); });
		REQUIRE(Tests::WaitUntil([&sink]() { return sink->IsStopping(); }, c_Timeout));
		std::future<void> late = std::async(std::launch::async, [&logger]() { logger.info("late"); });
		// Its thread waits for the writer to write what was logged before Stop (a queued message would return at once).
		CHECK(late.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout);
		CHECK(stopped.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout);

		inner->Release();
		REQUIRE(stopped.wait_for(c_Timeout) == std::future_status::ready);
		REQUIRE(late.wait_for(c_Timeout) == std::future_status::ready);
		CHECK_FALSE(sink->IsRunning());
		CHECK(inner->GetWritten() == std::vector<std::string> { "early", "late" });
	}

	TEST_CASE("A warning and Stop wait for what was logged before them, not for what another thread keeps logging")
	{
		// The writer takes 100 microseconds a line and another thread logs a line every 75: the queue is never empty. A
		// warning (which flushes) and Stop returned only once the writer found the queue empty, so they waited for as long
		// as the other thread logged, holding whatever lock the warning's thread held.
		const auto inner = std::make_shared<SlowSink>(std::chrono::microseconds(100));
		const auto sink = std::make_shared<BackgroundLogSink>(std::vector<spdlog::sink_ptr> { inner });
		spdlog::logger logger = MakeLogger(sink);
		BusyLogger busy(logger, std::chrono::microseconds(75), std::chrono::seconds(20));
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		REQUIRE(busy.IsLogging());

		struct Outcome
		{
			bool Written = false;      // The warning was written when the call returned
			bool OtherLogging = false; // The other thread was still logging then
		};
		std::future<Outcome> warned = std::async(std::launch::async, [&logger, &inner, &busy]()
		{
			logger.warn("warning");
			return Outcome { inner->HasWritten("warning"), busy.IsLogging() };
		});
		REQUIRE(warned.wait_for(c_Timeout) == std::future_status::ready);
		const Outcome warning = warned.get();
		CHECK(warning.Written);
		CHECK(warning.OtherLogging);

		std::future<bool> stopped = std::async(std::launch::async, [&sink, &busy]()
		{
			sink->Stop();
			return busy.IsLogging();
		});
		REQUIRE(stopped.wait_for(c_Timeout) == std::future_status::ready);
		CHECK(stopped.get());
		CHECK_FALSE(sink->IsRunning());

		// Nothing lost and nothing out of order: the queue's messages, then those the thread wrote itself after Stop.
		busy.Stop();
		const std::vector<std::string> written = inner->GetWritten();
		uint64_t next = 0;
		size_t warnings = 0;
		size_t unexpected = 0;
		for (const std::string& message : written)
		{
			if (message == "busy " + std::to_string(next))
				next++;
			else if (message == "warning")
				warnings++;
			else
				unexpected++;
		}
		CHECK(next == busy.GetLogged());
		CHECK(warnings == 1);
		CHECK(unexpected == 0);
	}

	TEST_CASE("Stopping the writer writes what is queued, and later messages are written by the thread that logs")
	{
		const auto inner = std::make_shared<GatedSink>();
		const auto sink = std::make_shared<BackgroundLogSink>(std::vector<spdlog::sink_ptr> { inner });
		spdlog::logger logger = MakeLogger(sink);
		CHECK(sink->IsRunning());

		for (int index = 0; index < 1000; index++)
			logger.trace("queued {}", index);
		sink->Stop();
		CHECK_FALSE(sink->IsRunning());
		std::vector<std::string> written = inner->GetWritten();
		REQUIRE(written.size() == 1000);
		CHECK(written.front() == "queued 0");
		CHECK(written.back() == "queued 999");

		// Stopped (as at process exit): written at once, without a flush.
		logger.info("after");
		written = inner->GetWritten();
		REQUIRE(written.size() == 1001);
		CHECK(written.back() == "after");
		sink->Stop(); // Idempotent
	}

	TEST_CASE("A full queue makes the thread that logs wait until the writer has room")
	{
		const auto inner = std::make_shared<GatedSink>();
		const auto sink = std::make_shared<BackgroundLogSink>(std::vector<spdlog::sink_ptr> { inner });
		spdlog::logger logger = MakeLogger(sink);

		// The writer takes what is queued when it wakes (at most the bound) and blocks writing it; the queue then fills up to
		// its bound again, and the call after that waits for room: at most twice the bound of calls return.
		inner->Close();
		constexpr size_t c_Bound = BackgroundLogSink::c_MaxQueuedMessages;
		constexpr size_t c_Count = 2 * c_Bound + 1;
		std::atomic<size_t> returned = 0;
		std::future<void> logged = std::async(std::launch::async, [&logger, &returned]()
		{
			for (size_t index = 0; index < c_Count; index++)
			{
				logger.trace("bulk {}", index);
				returned++;
			}
		});
		// Until the calls stop returning (for a quarter of a second, past the bound) or all of them returned.
		const auto deadline = std::chrono::steady_clock::now() + c_Timeout;
		size_t settled = returned;
		auto settledSince = std::chrono::steady_clock::now();
		while (std::chrono::steady_clock::now() < deadline)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
			const size_t now = returned;
			if (now != settled)
			{
				settled = now;
				settledSince = std::chrono::steady_clock::now();
			}
			if (settled == c_Count || (settled > c_Bound && std::chrono::steady_clock::now() - settledSince > std::chrono::milliseconds(250)))
				break;
		}
		// Opened before anything can end the test: the future's destructor waits for the calls.
		inner->Open();
		CHECK(settled > c_Bound);
		CHECK(settled <= 2 * c_Bound);

		REQUIRE(logged.wait_for(c_Timeout) == std::future_status::ready);
		logger.flush();
		const std::vector<std::string> written = inner->GetWritten();
		REQUIRE(written.size() == c_Count);
		CHECK(written.back() == "bulk " + std::to_string(c_Count - 1));
	}

	TEST_CASE("A bounded flush waits at most its time for a blocked console, and writes everything once it can")
	{
		// What a console's control handler does before Windows ends the process (a second Ctrl+C): the writer gets a moment
		// to write the last lines, and the handler is not held beyond it by a console that does not take them.
		const auto inner = std::make_shared<GatedSink>();
		const auto sink = std::make_shared<BackgroundLogSink>(std::vector<spdlog::sink_ptr> { inner });
		spdlog::logger logger = MakeLogger(sink);

		inner->Close();
		logger.info("last line");
		const auto start = std::chrono::steady_clock::now();
		const bool flushed = sink->FlushFor(std::chrono::milliseconds(50));
		const auto waited = std::chrono::steady_clock::now() - start;
		inner->Open();
		CHECK_FALSE(flushed);
		CHECK(waited >= std::chrono::milliseconds(40));
		CHECK(waited < c_Timeout);

		CHECK(sink->FlushFor(c_Timeout));
		CHECK(inner->GetWritten() == std::vector<std::string> { "last line" });
		CHECK(inner->GetFlushCount() >= 1);

		// Stopped: nothing is left for the writer.
		sink->Stop();
		CHECK(sink->FlushFor(std::chrono::milliseconds(0)));
		// The process's logs: the test runner's writes its console.
		CHECK(Log::FlushFor(c_Timeout));
	}

	TEST_CASE("Lines logged after the log's exit handler ran are written by the thread that logs them")
	{
		// A static object logging from its destructor after main shut the log down initializes it again; a writer started
		// then would never be stopped, and the process would end with its queue (TestMain.cpp, "log-after-exit").
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("LateLog");
		ProcessSpecification specification;
		specification.Executable = Tests::GetTestExecutablePath();
		specification.Arguments = { "--strata-test-helper=log-after-exit", FileSystem::ToUTF8(directory) };
		const Process::RunResult result = Process::Run(specification, std::chrono::milliseconds(60000));
		INFO("Output: ", result.Output);
		REQUIRE(result.Started);
		CHECK_FALSE(result.TimedOut);
		CHECK(result.ExitCode == 0);
		CHECK(result.Output.find("late log: written by the thread that logs") != std::string::npos);
		const std::optional<std::string> mainLog = FileSystem::ReadText(directory / "Main.log");
		REQUIRE(mainLog);
		CHECK(mainLog->find("Logged in main") != std::string::npos);
		const std::optional<std::string> lateLog = FileSystem::ReadText(directory / "Late.log");
		REQUIRE(lateLog);
		CHECK(lateLog->find("Logged after exit") != std::string::npos);
	}

	TEST_CASE("A run keeps the previous run's log as <name>.1.log instead of truncating it")
	{
		// Through a run of the program (Log::Init in "log-after-exit"): its Main.log was the previous run's.
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("KeptLog");
		REQUIRE(FileSystem::WriteText(directory / "Main.log", "The previous run's crash\n"));
		REQUIRE(FileSystem::WriteText(directory / "Main.1.log", "An older run\n"));
		ProcessSpecification specification;
		specification.Executable = Tests::GetTestExecutablePath();
		specification.Arguments = { "--strata-test-helper=log-after-exit", FileSystem::ToUTF8(directory) };
		const Process::RunResult result = Process::Run(specification, std::chrono::milliseconds(60000));
		INFO("Output: ", result.Output);
		REQUIRE(result.Started);
		CHECK(result.ExitCode == 0);
		const std::optional<std::string> mainLog = FileSystem::ReadText(directory / "Main.log");
		REQUIRE(mainLog);
		CHECK(mainLog->find("Logged in main") != std::string::npos);
		CHECK(mainLog->find("The previous run's crash") == std::string::npos);
		CHECK(FileSystem::ReadText(directory / "Main.1.log") == "The previous run's crash\n");

		// The names, and a file that does not exist yet starts afresh.
		CHECK(LogFiles::GetPreviousFile(directory / "StrataEditor.log") == directory / "StrataEditor.1.log");
		CHECK(LogFiles::GetPreviousFile(directory / "Game") == directory / "Game.1");
		CHECK(LogFiles::KeepPrevious(directory / "New.log"));
		CHECK_FALSE(FileSystem::Exists(directory / "New.1.log"));
#if defined(_WIN32)
		// A log another process still has open (Windows refuses to move it) is appended to, never truncated.
		{
			std::ofstream open(directory / "Open.log", std::ios::binary);
			open << "Another editor's lines\n";
			open.flush();
			CHECK_FALSE(LogFiles::KeepPrevious(directory / "Open.log"));
		}
		CHECK(FileSystem::ReadText(directory / "Open.log") == "Another editor's lines\n");
#endif
	}

	TEST_CASE("A log file whose name the code page cannot hold leaves the run without a file log, never ends it")
	{
		// On Windows the file sink takes a narrow name, which path::string() cannot make of Han characters on a Western code
		// page: it threw, and the program ended before it logged anything (a session directory can be any folder).
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("UnmappableLog");
		ProcessSpecification specification;
		specification.Executable = Tests::GetTestExecutablePath();
		specification.Arguments = { "--strata-test-helper=log-unmappable-name", FileSystem::ToUTF8(directory) };
		const Process::RunResult result = Process::Run(specification, std::chrono::milliseconds(60000));
		INFO("Output: ", result.Output);
		REQUIRE(result.Started);
		CHECK(result.ExitCode == 0);
		CHECK(result.Output.find("went on") != std::string::npos);
		// Where the code page holds the name (UTF-8, or not Windows), the log is written there.
		const std::filesystem::path logFile = directory / FileSystem::FromUTF8("\xE6\x97\xA5\xE5\xBF\x97") / "Main.log";
		if (FileSystem::Exists(logFile))
			CHECK(FileSystem::ReadText(logFile).value_or(std::string()).find("Logged after the log file") != std::string::npos);
		else
			CHECK(result.Output.find("failed to open log file") != std::string::npos);
	}

	TEST_CASE("The engine's loggers write the console and the log file through the background writer")
	{
		// Log::Init (the test runner logs to the console): the console and the file sinks sit behind a BackgroundLogSink, so
		// that a log call on the frame's thread never waits for them.
		for (const Ref<spdlog::logger>& logger : { Log::GetCoreLogger(), Log::GetClientLogger(), Log::GetScriptLogger() })
		{
			const std::vector<spdlog::sink_ptr>& sinks = logger->sinks();
			const bool background = std::any_of(sinks.begin(), sinks.end(), [](const spdlog::sink_ptr& sink)
			{
				return std::dynamic_pointer_cast<BackgroundLogSink>(sink) != nullptr;
			});
			CHECK(background);
		}
	}
}
