#include "stpch.h"
#include "Strata/Core/Process.h"

#include "Platform/Windows/WindowsUtils.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		// Quotes one argument following the CommandLineToArgvW / MSVC CRT parsing rules.
		std::wstring QuoteArgument(const std::wstring& argument)
		{
			if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring::npos)
				return argument;

			std::wstring result = L"\"";
			for (auto it = argument.begin();; ++it)
			{
				size_t backslashCount = 0;
				while (it != argument.end() && *it == L'\\')
				{
					++it;
					++backslashCount;
				}

				if (it == argument.end())
				{
					result.append(backslashCount * 2, L'\\');
					break;
				}

				if (*it == L'"')
				{
					result.append(backslashCount * 2 + 1, L'\\');
					result.push_back(L'"');
				}
				else
				{
					result.append(backslashCount, L'\\');
					result.push_back(*it);
				}
			}
			result.push_back(L'"');
			return result;
		}

		bool IsSameVariable(std::wstring_view a, std::wstring_view b)
		{
			return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
		}

		// This process's environment with the variables set in it, as CreateProcessW takes it: "NAME=value" strings, each ended by
		// a null character, and one more at the end. Nothing (with the reason) for names no variable can have.
		std::optional<std::wstring> MakeEnvironmentBlock(const std::vector<std::pair<std::string, std::string>>& variables, std::string& error)
		{
			std::vector<std::pair<std::wstring, std::wstring>> added; // Name, "NAME=value"
			for (const auto& [name, value] : variables)
			{
				if (name.empty() || name.find_first_of(std::string_view("=\0", 2)) != std::string::npos || value.find('\0') != std::string::npos)
				{
					error = fmt::format("'{}' cannot be the name of an environment variable, or its value holds a null character", name);
					return std::nullopt;
				}
				std::wstring wideName = WindowsUtils::Utf8ToWide(name);
				std::erase_if(added, [&wideName](const auto& entry) { return IsSameVariable(entry.first, wideName); });
				std::wstring entry = wideName + L'=' + WindowsUtils::Utf8ToWide(value);
				added.emplace_back(std::move(wideName), std::move(entry));
			}
			std::vector<std::wstring> entries;
			wchar_t* const inherited = GetEnvironmentStringsW();
			if (!inherited)
			{
				error = "Reading the environment failed: " + WindowsUtils::GetErrorMessage(::GetLastError());
				return std::nullopt;
			}
			for (const wchar_t* entry = inherited; *entry != L'\0'; entry += std::wcslen(entry) + 1)
			{
				// Names begin with '=' where cmd.exe keeps a drive's current directory ("=C:=C:\...").
				const std::wstring_view text(entry);
				const std::wstring_view name = text.substr(0, text.find(L'=', 1));
				if (std::none_of(added.begin(), added.end(), [name](const auto& variable) { return IsSameVariable(variable.first, name); }))
					entries.emplace_back(text);
			}
			FreeEnvironmentStringsW(inherited);
			for (auto& [name, entry] : added)
				entries.push_back(std::move(entry));
			// The system expects the block sorted by name, without case.
			std::stable_sort(entries.begin(), entries.end(), [](const std::wstring& a, const std::wstring& b)
			{
				const std::wstring_view first = std::wstring_view(a).substr(0, a.find(L'=', 1));
				const std::wstring_view second = std::wstring_view(b).substr(0, b.find(L'=', 1));
				return CompareStringOrdinal(first.data(), static_cast<int>(first.size()), second.data(), static_cast<int>(second.size()), TRUE) == CSTR_LESS_THAN;
			});
			std::wstring block;
			for (const std::wstring& entry : entries)
			{
				block += entry;
				block += L'\0';
			}
			block += L'\0';
			return block;
		}

		// Start owns the pipe ends it creates through scoped handles, so every early return closes them.
		using WindowsUtils::ScopedHandle;

		bool OpenNullDevice(ScopedHandle& handle, DWORD access, SECURITY_ATTRIBUTES* security, std::string& error)
		{
			handle.Reset(CreateFileW(L"NUL", access, FILE_SHARE_READ | FILE_SHARE_WRITE, security, OPEN_EXISTING, 0, nullptr));
			if (handle.IsValid())
				return true;
			error = "Opening the null device failed: " + WindowsUtils::GetErrorMessage(::GetLastError());
			handle.Release();
			return false;
		}

		// Whether a standard handle of this process was passed to it as something other than a console: a pipe, a file or the
		// null device (the test Platform::ConnectStandardStreams makes).
		bool IsRedirectedStandardHandle(DWORD id)
		{
			const HANDLE handle = GetStdHandle(id);
			DWORD mode = 0;
			return handle != nullptr && handle != INVALID_HANDLE_VALUE && !GetConsoleMode(handle, &mode);
		}

		// An inheritable copy of this process's standard handle for a child, or the null device when it has none.
		bool DuplicateStandardHandle(DWORD id, ScopedHandle& copy, DWORD nullAccess, SECURITY_ATTRIBUTES* security, std::string& error)
		{
			const HANDLE handle = GetStdHandle(id);
			if (handle == nullptr || handle == INVALID_HANDLE_VALUE)
				return OpenNullDevice(copy, nullAccess, security, error);
			HANDLE duplicate = nullptr;
			if (!DuplicateHandle(GetCurrentProcess(), handle, GetCurrentProcess(), &duplicate, 0, TRUE, DUPLICATE_SAME_ACCESS))
			{
				error = "DuplicateHandle failed: " + WindowsUtils::GetErrorMessage(::GetLastError());
				return false;
			}
			copy.Reset(duplicate);
			return true;
		}

		// A pipe whose parent end (read or write) is not inherited by the child.
		bool CreateChildPipe(ScopedHandle& readEnd, ScopedHandle& writeEnd, bool parentReads, SECURITY_ATTRIBUTES* security, std::string& error)
		{
			if (!CreatePipe(readEnd.Receive(), writeEnd.Receive(), security, 0))
			{
				error = "CreatePipe failed: " + WindowsUtils::GetErrorMessage(::GetLastError());
				return false;
			}
			SetHandleInformation(parentReads ? readEnd.Get() : writeEnd.Get(), HANDLE_FLAG_INHERIT, 0);
			return true;
		}

		// A job that ends its processes when its last handle closes. Processes that explicitly ask to break away may: shared
		// servers (e.g. the compiler's PDB server, used by other builds as well) must outlive the build that started them.
		HANDLE CreateProcessTreeJob(std::string& outError)
		{
			HANDLE job = CreateJobObjectW(nullptr, nullptr);
			if (!job)
			{
				outError = "CreateJobObject failed: " + WindowsUtils::GetErrorMessage(::GetLastError());
				return nullptr;
			}
			JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
			limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_BREAKAWAY_OK;
			if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
			{
				outError = "SetInformationJobObject failed: " + WindowsUtils::GetErrorMessage(::GetLastError());
				CloseHandle(job);
				return nullptr;
			}
			return job;
		}

		// Opens the processes of a job (to wait for them), each checked to be in it: a listed id may be reused once its process
		// has ended.
		std::vector<HANDLE> OpenJobProcesses(HANDLE job)
		{
			std::vector<HANDLE> processes;
			std::vector<ULONG_PTR> storage;
			DWORD capacity = 64;
			for (int attempt = 0; attempt < 4; ++attempt)
			{
				// The list's header and its ids, in ULONG_PTR units so that the buffer is aligned for the structure.
				storage.assign(2 + capacity, 0);
				auto* list = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(storage.data());
				const DWORD bytes = static_cast<DWORD>(offsetof(JOBOBJECT_BASIC_PROCESS_ID_LIST, ProcessIdList) + capacity * sizeof(ULONG_PTR));
				const bool listed = QueryInformationJobObject(job, JobObjectBasicProcessIdList, list, bytes, nullptr) != FALSE;
				if (!listed && ::GetLastError() != ERROR_MORE_DATA)
					return processes;
				if (!listed || list->NumberOfProcessIdsInList < list->NumberOfAssignedProcesses)
				{
					capacity = std::max(capacity * 2, list->NumberOfAssignedProcesses + 16);
					continue;
				}
				for (DWORD i = 0; i < list->NumberOfProcessIdsInList; ++i)
				{
					HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(list->ProcessIdList[i]));
					if (!process)
						continue; // Already gone
					BOOL inJob = FALSE;
					if (IsProcessInJob(process, job, &inJob) && inJob)
						processes.push_back(process);
					else
						CloseHandle(process);
				}
				return processes;
			}
			return processes;
		}

		// Ends every process of a tree's job and waits, at most the timeout, until each is gone. Ending a job (TerminateJobObject,
		// or closing a JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE job's last handle) only starts the processes' ends: one finishing an
		// I/O request, e.g. a file write a virus scanner holds, runs on for a while and still completes that write.
		bool EndJobProcesses(HANDLE job, std::chrono::milliseconds timeout)
		{
			const std::vector<HANDLE> processes = OpenJobProcesses(job);
			const bool terminated = TerminateJobObject(job, 1) != FALSE;
			const auto deadline = std::chrono::steady_clock::now() + timeout;
			for (HANDLE process : processes)
			{
				if (terminated)
				{
					const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
					WaitForSingleObject(process, static_cast<DWORD>(std::max<int64_t>(remaining.count(), 0)));
				}
				CloseHandle(process);
			}
			return terminated;
		}

	}

	Process::~Process()
	{
		Close();
	}

	bool Process::Start(const ProcessSpecification& specification)
	{
		Close();
		m_LastError.clear();
		m_ExitCode.reset();
		{
			std::scoped_lock<std::mutex> lock(m_OutputMutex);
			m_Output.clear();
			m_ErrorOutput.clear();
		}

		const bool redirectHandles = specification.Output != ProcessOutputMode::Inherit;
		// Windows gives a console program its parent's standard handles by itself, but a windowed (GUI-subsystem) one only
		// handles passed explicitly. Inherited output that is no console (a pipe, a file, the null device) is therefore passed
		// as a shell passes a redirection, so that the child shares it whatever its subsystem; console output is left to the
		// console, which a windowed program attaches to (Platform::ConnectStandardStreams), as from a terminal.
		const bool passStandardHandles = !redirectHandles && (IsRedirectedStandardHandle(STD_OUTPUT_HANDLE) || IsRedirectedStandardHandle(STD_ERROR_HANDLE));
		if (specification.PipeInput && !redirectHandles)
		{
			m_LastError = "Piped input needs captured or discarded output";
			return false;
		}

		std::wstring commandLine = QuoteArgument(specification.Executable.wstring());
		for (const std::string& argument : specification.Arguments)
		{
			commandLine += L' ';
			commandLine += QuoteArgument(WindowsUtils::Utf8ToWide(argument));
		}

		std::wstring environment; // Empty: the child inherits this process's
		if (!specification.Environment.empty())
		{
			std::optional<std::wstring> block = MakeEnvironmentBlock(specification.Environment, m_LastError);
			if (!block)
				return false;
			environment = std::move(*block);
		}

		SECURITY_ATTRIBUTES security = {};
		security.nLength = sizeof(security);
		security.bInheritHandle = TRUE;

		// The child's ends are closed once it has started (it holds its own copies); the parent's ends are kept.
		ScopedHandle outputRead;
		ScopedHandle outputWrite;
		ScopedHandle errorRead;
		ScopedHandle errorWrite;
		ScopedHandle inputRead;
		ScopedHandle inputWrite;

		const bool captureOutput = specification.Output == ProcessOutputMode::Capture || specification.Output == ProcessOutputMode::CaptureSeparate;
		if (captureOutput && !CreateChildPipe(outputRead, outputWrite, true, &security, m_LastError))
			return false;
		if (specification.Output == ProcessOutputMode::CaptureSeparate && !CreateChildPipe(errorRead, errorWrite, true, &security, m_LastError))
			return false;
		if (specification.Output == ProcessOutputMode::Discard && !OpenNullDevice(outputWrite, GENERIC_WRITE, &security, m_LastError))
			return false;
		if (passStandardHandles && (!DuplicateStandardHandle(STD_INPUT_HANDLE, inputRead, GENERIC_READ, &security, m_LastError)
			|| !DuplicateStandardHandle(STD_OUTPUT_HANDLE, outputWrite, GENERIC_WRITE, &security, m_LastError)
			|| !DuplicateStandardHandle(STD_ERROR_HANDLE, errorWrite, GENERIC_WRITE, &security, m_LastError)))
			return false;
		if (redirectHandles)
		{
			if (specification.PipeInput)
			{
				if (!CreateChildPipe(inputRead, inputWrite, false, &security, m_LastError))
					return false;
			}
			else if (!OpenNullDevice(inputRead, GENERIC_READ, &security, m_LastError))
			{
				return false;
			}
		}

		STARTUPINFOEXW startupInfo = {};
		startupInfo.StartupInfo.cb = sizeof(startupInfo);
		std::vector<uint8_t> attributeStorage;
		// The attribute list refers to this array until it is deleted, after CreateProcessW.
		std::vector<HANDLE> inheritedHandles;
		DWORD creationFlags = CREATE_UNICODE_ENVIRONMENT;
		// A console program with inherited output must keep a console, otherwise its output is lost.
		if (specification.HideWindow && redirectHandles)
			creationFlags |= CREATE_NO_WINDOW;
		if (specification.Detached)
			creationFlags |= CREATE_NEW_PROCESS_GROUP;

		// A process tree starts suspended, so that it is in its job before it can start processes of its own.
		ScopedHandle job;
		if (specification.TerminateTree)
		{
			job.Reset(CreateProcessTreeJob(m_LastError));
			if (!job.IsValid())
				return false;
			creationFlags |= CREATE_SUSPENDED;
		}

		if (redirectHandles || passStandardHandles)
		{
			// Inherit only the handles meant for the child, never other inheritable handles of this process.
			inheritedHandles = { inputRead.Get(), outputWrite.Get() };
			if (errorWrite.IsValid())
				inheritedHandles.push_back(errorWrite.Get());

			SIZE_T attributeSize = 0;
			InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeSize);
			attributeStorage.resize(attributeSize);
			auto* attributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeStorage.data());
			if (!InitializeProcThreadAttributeList(attributeList, 1, 0, &attributeSize))
			{
				m_LastError = "InitializeProcThreadAttributeList failed: " + WindowsUtils::GetErrorMessage(::GetLastError());
				return false;
			}
			if (!UpdateProcThreadAttribute(attributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inheritedHandles.data(), inheritedHandles.size() * sizeof(HANDLE), nullptr, nullptr))
			{
				m_LastError = "UpdateProcThreadAttribute failed: " + WindowsUtils::GetErrorMessage(::GetLastError());
				DeleteProcThreadAttributeList(attributeList);
				return false;
			}

			startupInfo.lpAttributeList = attributeList;
			startupInfo.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
			startupInfo.StartupInfo.hStdInput = inputRead.Get();
			startupInfo.StartupInfo.hStdOutput = outputWrite.Get();
			startupInfo.StartupInfo.hStdError = errorWrite.IsValid() ? errorWrite.Get() : outputWrite.Get();
			creationFlags |= EXTENDED_STARTUPINFO_PRESENT;
		}

		const std::wstring workingDirectory = specification.WorkingDirectory.wstring();
		PROCESS_INFORMATION processInfo = {};
		const BOOL created = CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, redirectHandles || passStandardHandles ? TRUE : FALSE,
			creationFlags, environment.empty() ? nullptr : environment.data(), workingDirectory.empty() ? nullptr : workingDirectory.c_str(), &startupInfo.StartupInfo, &processInfo);
		const DWORD createError = ::GetLastError();

		if (startupInfo.lpAttributeList)
			DeleteProcThreadAttributeList(startupInfo.lpAttributeList);

		if (!created)
		{
			m_LastError = fmt::format("Failed to start '{}': {}", WindowsUtils::WideToUtf8(specification.Executable.wstring()), WindowsUtils::GetErrorMessage(createError));
			return false;
		}

		if (job.IsValid())
		{
			if (!AssignProcessToJobObject(job.Get(), processInfo.hProcess) || ResumeThread(processInfo.hThread) == static_cast<DWORD>(-1))
			{
				m_LastError = "Could not start the process in its job: " + WindowsUtils::GetErrorMessage(::GetLastError());
				TerminateProcess(processInfo.hProcess, 1);
				CloseHandle(processInfo.hThread);
				CloseHandle(processInfo.hProcess);
				return false;
			}
		}

		CloseHandle(processInfo.hThread);
		m_JobHandle = job.Release();
		m_ProcessHandle = processInfo.hProcess;
		m_ProcessID = processInfo.dwProcessId;
		m_OutputRead = outputRead.Release();
		m_ErrorRead = errorRead.Release();
		m_InputWrite = inputWrite.Release();
		StartOutputReaders();
		return true;
	}

	void Process::StartOutputReaders()
	{
		m_StopReading = false;
		auto startReader = [this](void* pipe, std::string& target, std::atomic<bool>& finished, std::thread& thread)
		{
			if (!pipe)
				return;
			finished = false;
			thread = std::thread([this, pipe, &target, &finished]()
			{
				char buffer[4096];
				while (!m_StopReading.load())
				{
					DWORD bytesRead = 0;
					if (!ReadFile(static_cast<HANDLE>(pipe), buffer, sizeof(buffer), &bytesRead, nullptr) || bytesRead == 0)
						break; // Broken pipe: every writer has exited, or the read was cancelled

					std::scoped_lock<std::mutex> lock(m_OutputMutex);
					target.append(buffer, bytesRead);
				}
				finished = true;
			});
		};
		startReader(m_OutputRead, m_Output, m_ReaderFinished, m_OutputThread);
		startReader(m_ErrorRead, m_ErrorOutput, m_ErrorReaderFinished, m_ErrorThread);
	}

	void Process::StopOutputReaders(std::chrono::milliseconds gracePeriod)
	{
		const auto deadline = std::chrono::steady_clock::now() + gracePeriod;
		auto stopReader = [this, deadline](std::thread& thread, std::atomic<bool>& finished)
		{
			if (!thread.joinable())
				return;

			while (!finished.load() && std::chrono::steady_clock::now() < deadline)
				std::this_thread::sleep_for(std::chrono::milliseconds(2));

			// A grandchild may still hold the pipe open: cancel the blocking read. A cancellation that arrives while the
			// reader is between checking the flag and entering ReadFile has nothing to cancel, so it is repeated until
			// the reader has seen the flag and finished.
			if (!finished.load())
			{
				m_StopReading = true;
				while (!finished.load())
				{
					CancelSynchronousIo(thread.native_handle());
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
			}
			thread.join();
		};
		stopReader(m_OutputThread, m_ReaderFinished);
		stopReader(m_ErrorThread, m_ErrorReaderFinished);
	}

	bool Process::IsRunning()
	{
		return m_ProcessHandle && !Wait(std::chrono::milliseconds(0)).has_value();
	}

	std::optional<int> Process::Wait(std::optional<std::chrono::milliseconds> timeout)
	{
		if (m_ExitCode)
			return m_ExitCode;
		if (!m_ProcessHandle)
			return std::nullopt;

		const DWORD waitMilliseconds = timeout ? static_cast<DWORD>(timeout->count()) : INFINITE;
		if (WaitForSingleObject(static_cast<HANDLE>(m_ProcessHandle), waitMilliseconds) != WAIT_OBJECT_0)
			return std::nullopt;

		DWORD exitCode = 0;
		GetExitCodeProcess(static_cast<HANDLE>(m_ProcessHandle), &exitCode);
		m_ExitCode = static_cast<int>(exitCode);
		return m_ExitCode;
	}

	bool Process::Terminate()
	{
		if (!m_ProcessHandle || m_ExitCode)
			return false;

		// A process tree ends as a whole: its job holds the child and every process the child started, all gone on return.
		if (m_JobHandle)
		{
			if (!EndJobProcesses(static_cast<HANDLE>(m_JobHandle), std::chrono::milliseconds(5000)))
				return false;
		}
		else if (!TerminateProcess(static_cast<HANDLE>(m_ProcessHandle), 1))
			return false;

		Wait(std::chrono::milliseconds(5000));
		return true;
	}

	bool Process::WriteInput(std::string_view data)
	{
		if (!m_InputWrite)
			return false;

		while (!data.empty())
		{
			const DWORD chunk = static_cast<DWORD>(std::min<size_t>(data.size(), 64 * 1024));
			DWORD written = 0;
			// Fails with ERROR_NO_DATA / ERROR_BROKEN_PIPE once the child has closed its end.
			if (!WriteFile(static_cast<HANDLE>(m_InputWrite), data.data(), chunk, &written, nullptr))
				return false;
			data.remove_prefix(written);
		}
		return true;
	}

	void Process::CloseInput()
	{
		if (!m_InputWrite)
			return;
		CloseHandle(static_cast<HANDLE>(m_InputWrite));
		m_InputWrite = nullptr;
	}

	std::string Process::TakeOutput()
	{
		std::scoped_lock<std::mutex> lock(m_OutputMutex);
		return std::exchange(m_Output, std::string());
	}

	std::string Process::TakeErrorOutput()
	{
		std::scoped_lock<std::mutex> lock(m_OutputMutex);
		return std::exchange(m_ErrorOutput, std::string());
	}

	void Process::Close()
	{
		CloseInput();
		StopOutputReaders(std::chrono::milliseconds(0));
		for (void** pipe : { &m_OutputRead, &m_ErrorRead })
		{
			if (*pipe)
			{
				CloseHandle(static_cast<HANDLE>(*pipe));
				*pipe = nullptr;
			}
		}
		if (m_ProcessHandle)
		{
			CloseHandle(static_cast<HANDLE>(m_ProcessHandle));
			m_ProcessHandle = nullptr;
		}
		// Closing the job's last handle would end the processes still in it (JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE) but return
		// while they still run; ending them first means none of them writes anything once Close returns.
		if (m_JobHandle)
		{
			EndJobProcesses(static_cast<HANDLE>(m_JobHandle), std::chrono::milliseconds(5000));
			CloseHandle(static_cast<HANDLE>(m_JobHandle));
			m_JobHandle = nullptr;
		}
		m_ProcessID = 0;
	}

	Process::RunResult Process::Run(ProcessSpecification specification, std::optional<std::chrono::milliseconds> timeout)
	{
		if (specification.Output != ProcessOutputMode::CaptureSeparate)
			specification.Output = ProcessOutputMode::Capture;
		specification.PipeInput = false;

		RunResult result;
		Process process;
		if (!process.Start(specification))
		{
			result.Error = process.GetLastError();
			return result;
		}
		result.Started = true;

		std::optional<int> exitCode = process.Wait(timeout);
		if (!exitCode)
		{
			result.TimedOut = true;
			process.Terminate();
			exitCode = process.Wait(std::chrono::milliseconds(5000));
		}

		process.StopOutputReaders(std::chrono::milliseconds(2000));
		result.ExitCode = exitCode.value_or(-1);
		result.Output = process.TakeOutput();
		result.ErrorOutput = process.TakeErrorOutput();
		return result;
	}

}
