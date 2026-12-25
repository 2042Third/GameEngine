#include "stpch.h"
#include "Strata/Core/Platform.h"

#include "Strata/Core/BoundedRead.h"
#include "Strata/Core/Crypto.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Log.h"

#include "Platform/Windows/WindowsFileSecurity.h"
#include "Platform/Windows/WindowsUtils.h"

#include <bcrypt.h>
#include <fcntl.h>
#include <io.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstdio>
#include <initializer_list>
#include <thread>

namespace Strata
{

	namespace
	{

		// Replacing a file fails while a reader has it open without delete sharing (e.g. a tool polling it).
		// That is transient, so the final rename of WritePrivateFile is retried for a moment.
		constexpr int c_ReplaceAttempts = 10;
		constexpr DWORD c_ReplaceRetryDelayMilliseconds = 20;
		// Temporary names are random; a name that already exists (planted by someone else) is skipped.
		constexpr int c_TemporaryNameAttempts = 8;

		std::string GetLastErrorMessage()
		{
			return WindowsUtils::GetErrorMessage(::GetLastError());
		}

		bool SetError(std::string* error, std::string message)
		{
			if (error)
				*error = std::move(message);
			return false;
		}

		enum class ObjectKind
		{
			File,
			Directory
		};

		// Opens a file or directory just to inspect it: the object itself, or with `followLink` the object a link or
		// junction leads to.
		HANDLE OpenForInspection(const std::filesystem::path& path, ObjectKind kind, bool followLink)
		{
			const DWORD flags = (followLink ? 0 : FILE_FLAG_OPEN_REPARSE_POINT) | (kind == ObjectKind::Directory ? FILE_FLAG_BACKUP_SEMANTICS : 0);
			return CreateFileW(path.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, flags, nullptr);
		}

		// Rejects symbolic links, junctions and other reparse points that redirect to another object. Reparse
		// points that hold the file's own data (e.g. OneDrive placeholders) are fine.
		bool CheckNotLink(HANDLE handle, const std::string& name, std::string* error)
		{
			const std::optional<bool> isLink = WindowsFileSecurity::IsNameSurrogate(handle);
			if (!isLink)
				return SetError(error, fmt::format("Cannot inspect '{}': {}", name, GetLastErrorMessage()));
			if (*isLink)
				return SetError(error, fmt::format("'{}' is a link or junction, which is not trusted", name));
			return true;
		}

		// Whether an existing file or directory only the current user can modify: of the expected kind, not a link or
		// junction (with `followLink`, the object it leads to is checked instead), owned and protected as
		// WindowsFileSecurity::CheckOwnerAndAccess requires.
		bool CheckPrivateObject(const std::filesystem::path& path, ObjectKind kind, bool followLink, std::string* error)
		{
			const std::string name = FileSystem::ToUTF8(path);
			HANDLE handle = OpenForInspection(path, kind, followLink);
			if (handle == INVALID_HANDLE_VALUE)
				return SetError(error, fmt::format("Cannot open '{}': {}", name, GetLastErrorMessage()));
			const WindowsUtils::ScopedHandle handleGuard(handle);
			if (!WindowsFileSecurity::CheckVolumeKeepsPermissions(handle, name, error))
				return false;

			BY_HANDLE_FILE_INFORMATION information = {};
			if (!GetFileInformationByHandle(handle, &information))
				return SetError(error, fmt::format("Cannot inspect '{}': {}", name, GetLastErrorMessage()));
			const bool isDirectory = (information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
			if (kind == ObjectKind::Directory && !isDirectory)
				return SetError(error, fmt::format("'{}' is not a directory", name));
			if (kind == ObjectKind::File && isDirectory)
				return SetError(error, fmt::format("'{}' is not a regular file", name));
			if (!CheckNotLink(handle, name, error))
				return false;
			return WindowsFileSecurity::CheckHandleOwnerAndAccess(handle, name, error);
		}

		// Opens path once and does every check and the read through that handle, so the file cannot be swapped in
		// between. Delete sharing lets writers replace the file atomically while it is being read.
		std::optional<std::string> ReadThroughOneHandle(const std::filesystem::path& path, size_t maxSize, bool requireTrusted, std::string* error)
		{
			const std::string name = FileSystem::ToUTF8(path);
			const DWORD access = GENERIC_READ | (requireTrusted ? READ_CONTROL : 0);
			HANDLE file = CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
			if (file == INVALID_HANDLE_VALUE)
			{
				SetError(error, fmt::format("Cannot open '{}': {}", name, GetLastErrorMessage()));
				return std::nullopt;
			}
			const WindowsUtils::ScopedHandle fileGuard(file);

			BY_HANDLE_FILE_INFORMATION information = {};
			if (GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, &information) || (information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
			{
				SetError(error, fmt::format("'{}' is not a regular file", name));
				return std::nullopt;
			}
			// The volume first: on one that keeps no permissions (exFAT) the link check's own queries may fail with a message that
			// does not say why.
			if (requireTrusted && !WindowsFileSecurity::CheckVolumeKeepsPermissions(file, name, error))
				return std::nullopt;
			if (!CheckNotLink(file, name, error))
				return std::nullopt;
			if (requireTrusted && !WindowsFileSecurity::CheckHandleOwnerAndAccess(file, name, error))
				return std::nullopt;

			const uint64_t size = (static_cast<uint64_t>(information.nFileSizeHigh) << 32) | information.nFileSizeLow;
			if (size > maxSize)
			{
				SetError(error, fmt::format("'{}' is larger than {} bytes", name, maxSize));
				return std::nullopt;
			}

			DWORD readError = ERROR_SUCCESS;
			auto readChunk = [file, &readError](std::span<char> buffer) -> std::optional<size_t>
			{
				const DWORD chunk = static_cast<DWORD>(std::min<size_t>(buffer.size(), 1u << 30));
				DWORD bytesRead = 0;
				if (!ReadFile(file, buffer.data(), chunk, &bytesRead, nullptr))
				{
					readError = ::GetLastError();
					return std::nullopt;
				}
				return static_cast<size_t>(bytesRead);
			};

			std::string contents;
			const BoundedReadStatus status = BoundedRead::ReadAll(readChunk, static_cast<size_t>(size), maxSize, contents);
			if (status == BoundedReadStatus::Failed)
			{
				SetError(error, fmt::format("Failed to read '{}': {}", name, WindowsUtils::GetErrorMessage(readError)));
				return std::nullopt;
			}
			if (status == BoundedReadStatus::TooLarge)
			{
				SetError(error, fmt::format("'{}' is larger than {} bytes", name, maxSize));
				return std::nullopt;
			}
			return contents;
		}

		std::string MakeRandomSuffix()
		{
			std::array<uint8_t, 8> bytes = {};
			if (!Platform::GenerateSecureRandom(bytes))
				return {};
			return Crypto::ToHex(bytes);
		}

		// `directory` inside `base` for GetUserRuntimeDirectory: a private directory (Platform::EnsurePrivateDirectory) in
		// a base that only the current user can modify. The base may be a link or junction (say to a relocated folder);
		// a missing one is created, an existing one is only checked. Empty if the location does not qualify.
		std::filesystem::path PrepareRuntimeDirectory(const std::filesystem::path& base, const std::filesystem::path& directory)
		{
			if (!base.is_absolute() || !FileSystem::CreateDirectories(base) || !CheckPrivateObject(base, ObjectKind::Directory, true, nullptr))
				return {};
			if (!Platform::EnsurePrivateDirectory(directory))
				return {};
			return directory;
		}

	}

	std::string_view Platform::GetName()
	{
		return "Windows";
	}

	std::filesystem::path Platform::GetExecutablePath()
	{
		std::wstring buffer(MAX_PATH, L'\0');
		while (true)
		{
			const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
			if (length == 0)
				return {};
			if (length < buffer.size())
			{
				buffer.resize(length);
				return std::filesystem::path(buffer);
			}
			buffer.resize(buffer.size() * 2);
		}
	}

	std::filesystem::path Platform::GetExecutableDirectory()
	{
		return GetExecutablePath().parent_path();
	}

	std::filesystem::path Platform::GetUserDataDirectory(std::string_view applicationName)
	{
		if (std::optional<std::filesystem::path> directory = FindUserDataDirectory(applicationName))
			return *directory;

		std::error_code error;
		std::filesystem::path directory = std::filesystem::temp_directory_path(error) / FileSystem::FromUTF8(applicationName);
		FileSystem::CreateDirectories(directory);
		return directory;
	}

	std::optional<std::filesystem::path> Platform::FindUserDataDirectory(std::string_view applicationName)
	{
		PWSTR knownFolder = nullptr;
		if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &knownFolder)))
		{
			if (knownFolder)
				CoTaskMemFree(knownFolder);
			return std::nullopt;
		}

		std::filesystem::path directory = std::filesystem::path(knownFolder) / FileSystem::FromUTF8(applicationName);
		CoTaskMemFree(knownFolder);
		if (!FileSystem::CreateDirectories(directory))
			return std::nullopt;
		return directory;
	}

	std::optional<std::filesystem::path> Platform::FindHomeDirectory()
	{
		// The path must be freed even when the call fails.
		PWSTR knownFolder = nullptr;
		const HRESULT result = SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &knownFolder);
		std::filesystem::path profile = SUCCEEDED(result) && knownFolder ? std::filesystem::path(knownFolder) : std::filesystem::path();
		CoTaskMemFree(knownFolder);
		if (profile.empty() || !profile.is_absolute())
			return std::nullopt;
		return profile;
	}

	std::vector<std::filesystem::path> Platform::FindFallbackFontFiles()
	{
		// The path must be freed even when the call fails.
		PWSTR knownFolder = nullptr;
		const HRESULT result = SHGetKnownFolderPath(FOLDERID_Fonts, 0, nullptr, &knownFolder);
		const std::filesystem::path fonts = SUCCEEDED(result) && knownFolder ? std::filesystem::path(knownFolder) : std::filesystem::path();
		CoTaskMemFree(knownFolder);
		std::vector<std::filesystem::path> files;
		if (fonts.empty())
			return files;
		// The first of the candidates that exists.
		const auto addFirst = [&files, &fonts](std::initializer_list<const wchar_t*> candidates)
		{
			for (const wchar_t* name : candidates)
			{
				if (FileSystem::IsRegularFile(fonts / name))
				{
					files.push_back(fonts / name);
					return;
				}
			}
		};
		// Han characters and kana (Simplified Chinese first, which covers the most), then Hangul, which those fonts lack.
		addFirst({ L"msyh.ttc", L"msjh.ttc", L"YuGothM.ttc", L"meiryo.ttc", L"simsun.ttc" });
		addFirst({ L"malgun.ttf", L"gulim.ttc" });
		return files;
	}

	std::filesystem::path Platform::GetUserRuntimeDirectory(std::string_view applicationName)
	{
		// An explicit location (tests, sandboxes) replaces the default; it must pass the same checks.
		if (const std::optional<std::string> configured = GetEnvVar("STRATA_RUNTIME_DIR"); configured && !configured->empty())
		{
			const std::filesystem::path base = FileSystem::FromUTF8(*configured);
			return PrepareRuntimeDirectory(base, base / FileSystem::FromUTF8(applicationName));
		}

		// Local application data, which only the user (and administrators) can access. The path must be freed even when
		// the call fails.
		PWSTR knownFolder = nullptr;
		const HRESULT result = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &knownFolder);
		const std::filesystem::path localAppData = SUCCEEDED(result) ? std::filesystem::path(knownFolder) : std::filesystem::path();
		CoTaskMemFree(knownFolder);
		if (localAppData.empty())
			return {};

		const std::filesystem::path base = localAppData / FileSystem::FromUTF8(applicationName);
		return PrepareRuntimeDirectory(base, base / "Runtime");
	}

	std::filesystem::path Platform::CreatePrivateDirectory(const std::filesystem::path& parent, std::string_view prefix)
	{
		WindowsFileSecurity::OwnerOnlySecurity security;
		std::string securityError;
		if (!security.Initialize(WindowsFileSecurity::OwnerOnlyObject::Directory, securityError))
			return {};

		// Names are random; one that already exists (planted by someone else) is skipped, never reused.
		for (int attempt = 0; attempt < c_TemporaryNameAttempts; attempt++)
		{
			const std::string suffix = MakeRandomSuffix();
			if (suffix.empty())
				return {};
			const std::filesystem::path path = parent / FileSystem::FromUTF8(fmt::format("{}{}", prefix, suffix));
			if (CreateDirectoryW(path.c_str(), security.GetAttributes()))
				return path;
			if (::GetLastError() != ERROR_ALREADY_EXISTS)
				return {};
		}
		return {};
	}

	bool Platform::IsDebuggerAttached()
	{
		return IsDebuggerPresent() != FALSE;
	}

	void Platform::SetCurrentThreadName(std::string_view name)
	{
		const std::wstring wideName = WindowsUtils::Utf8ToWide(name);
		SetThreadDescription(GetCurrentThread(), wideName.c_str());
	}

	namespace
	{

		// The calling thread's high-resolution waitable timer for SleepUntil: made on the thread's first wait, closed when the
		// thread ends. Null where the system cannot make one (before Windows 10 1803).
		class ThreadWaitTimer
		{
		public:
			ThreadWaitTimer()
				: m_Handle(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS))
			{
			}

			~ThreadWaitTimer()
			{
				if (m_Handle)
					CloseHandle(m_Handle);
			}

			ThreadWaitTimer(const ThreadWaitTimer&) = delete;
			ThreadWaitTimer& operator=(const ThreadWaitTimer&) = delete;

			HANDLE Get() const { return m_Handle; }
		private:
			HANDLE m_Handle = nullptr;
		};

		thread_local ThreadWaitTimer t_FrameTimer;

	}

	void Platform::SleepUntil(std::chrono::steady_clock::time_point deadline)
	{
		const auto now = std::chrono::steady_clock::now();
		if (deadline <= now)
			return;
		if (const HANDLE timer = t_FrameTimer.Get())
		{
			// A due time relative to now, in 100-nanosecond intervals (negative: relative).
			const int64_t intervals = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count() / 100;
			LARGE_INTEGER due = {};
			due.QuadPart = -std::max<int64_t>(intervals, 1);
			if (SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0) && WaitForSingleObject(timer, INFINITE) == WAIT_OBJECT_0)
				return;
		}
		std::this_thread::sleep_until(deadline);
	}

	bool Platform::SetCurrentThreadPriority(ThreadPriority priority)
	{
		const int value = priority == ThreadPriority::BelowNormal ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_NORMAL;
		return SetThreadPriority(GetCurrentThread(), value) != FALSE;
	}

	ThreadPriority Platform::GetCurrentThreadPriority()
	{
		const int value = GetThreadPriority(GetCurrentThread());
		return value != THREAD_PRIORITY_ERROR_RETURN && value < THREAD_PRIORITY_NORMAL ? ThreadPriority::BelowNormal : ThreadPriority::Normal;
	}

	bool Platform::DisableExecutionSpeedThrottling()
	{
		// The mechanism is named in ControlMask; leaving it out of StateMask turns it off.
		PROCESS_POWER_THROTTLING_STATE state = {};
		state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
		state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
		state.StateMask = 0;
		return SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state)) != FALSE;
	}

	std::optional<bool> Platform::IsExecutionSpeedThrottlingDisabled()
	{
		PROCESS_POWER_THROTTLING_STATE state = {};
		state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
		if (!GetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state)))
			return std::nullopt;
		// Controlled by the process and turned off; without control the system decides.
		return (state.ControlMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0 && (state.StateMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) == 0;
	}

	uint32_t Platform::GetProcessID()
	{
		return static_cast<uint32_t>(::GetCurrentProcessId());
	}

	std::optional<std::string> Platform::GetEnvVar(std::string_view name)
	{
		const std::wstring wideName = WindowsUtils::Utf8ToWide(name);
		const DWORD length = GetEnvironmentVariableW(wideName.c_str(), nullptr, 0);
		if (length == 0)
			return std::nullopt;

		std::wstring value(length, L'\0');
		const DWORD written = GetEnvironmentVariableW(wideName.c_str(), value.data(), length);
		value.resize(written);
		return WindowsUtils::WideToUtf8(value);
	}

	bool Platform::SetEnvVar(std::string_view name, std::string_view value)
	{
		const std::wstring wideName = WindowsUtils::Utf8ToWide(name);
		const std::wstring wideValue = WindowsUtils::Utf8ToWide(value);
		return SetEnvironmentVariableW(wideName.c_str(), wideValue.c_str()) != FALSE;
	}

	bool Platform::OpenWithDefaultApplication(const std::string& pathOrUrl)
	{
		const std::wstring target = WindowsUtils::Utf8ToWide(pathOrUrl);
		const HINSTANCE result = ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		return reinterpret_cast<INT_PTR>(result) > 32;
	}

	bool Platform::ShowInFileManager(const std::filesystem::path& path)
	{
		if (path.empty())
			return false;
		std::error_code error;
		const std::filesystem::path absolute = std::filesystem::absolute(path, error).lexically_normal();
		if (error || !std::filesystem::is_directory(absolute.parent_path(), error))
			return false;
		// SHOpenFolderAndSelectItems only ever opens the item's folder. A file that is gone leaves the folder to show.
		const std::filesystem::path shown = std::filesystem::exists(absolute, error) ? absolute : absolute.parent_path();
		const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
		bool opened = false;
		if (PIDLIST_ABSOLUTE item = ILCreateFromPathW(shown.c_str()))
		{
			opened = SUCCEEDED(SHOpenFolderAndSelectItems(item, 0, nullptr, 0));
			ILFree(item);
		}
		if (SUCCEEDED(initialized))
			CoUninitialize();
		return opened;
	}

	bool Platform::BringProcessToFront(uint32_t processId)
	{
		struct Search
		{
			DWORD Process = 0;
			HWND Window = nullptr;
			int64_t Area = 0;
		} search;
		search.Process = static_cast<DWORD>(processId);
		EnumWindows([](HWND window, LPARAM parameter) -> BOOL
		{
			Search& found = *reinterpret_cast<Search*>(parameter);
			DWORD owner = 0;
			GetWindowThreadProcessId(window, &owner);
			if (owner != found.Process || !IsWindowVisible(window) || GetWindow(window, GW_OWNER))
				return TRUE;
			// A minimized window is as large as it will be again.
			WINDOWPLACEMENT placement = {};
			placement.length = sizeof(placement);
			if (!GetWindowPlacement(window, &placement))
				return TRUE;
			const RECT& area = placement.rcNormalPosition;
			const int64_t size = static_cast<int64_t>(area.right - area.left) * (area.bottom - area.top);
			if (size > found.Area)
			{
				found.Window = window;
				found.Area = size;
			}
			return TRUE;
		}, reinterpret_cast<LPARAM>(&search));
		if (!search.Window)
			return false;
		if (IsIconic(search.Window))
			ShowWindow(search.Window, SW_RESTORE);
		return SetForegroundWindow(search.Window) != FALSE;
	}

	std::optional<std::filesystem::path> Platform::FindProgram(std::string_view program, std::vector<std::filesystem::path>* outSearched)
	{
		if (outSearched)
			outSearched->clear();
		if (program.empty())
			return std::nullopt;
		const std::filesystem::path name = FileSystem::FromUTF8(program);
		const auto isFile = [](const std::filesystem::path& candidate)
		{
			std::error_code error;
			return std::filesystem::is_regular_file(candidate, error);
		};
		// A path: started as it is, or with ".exe" when it names no extension (CreateProcess adds that).
		if (program.find_first_of("\\/:") != std::string_view::npos)
		{
			if (isFile(name))
				return name;
			if (!name.has_extension())
			{
				std::filesystem::path withExe = name;
				withExe += L".exe";
				if (isFile(withExe))
					return withExe;
			}
			return std::nullopt;
		}

		// A bare name: the directories of PATH in order, each with the name as it is when it has an extension, then with every
		// extension of PATHEXT (what a command prompt runs).
		std::vector<std::wstring> extensions;
		const std::wstring pathExt = WindowsUtils::Utf8ToWide(GetEnvVar("PATHEXT").value_or(".COM;.EXE;.BAT;.CMD"));
		for (size_t start = 0; start <= pathExt.size();)
		{
			const size_t end = std::min(pathExt.find(L';', start), pathExt.size());
			if (end > start)
				extensions.push_back(pathExt.substr(start, end - start));
			start = end + 1;
		}
		const std::wstring path = WindowsUtils::Utf8ToWide(GetEnvVar("PATH").value_or(std::string()));
		for (size_t start = 0; start <= path.size();)
		{
			const size_t end = std::min(path.find(L';', start), path.size());
			std::wstring directory = path.substr(start, end - start);
			start = end + 1;
			// Entries may be quoted; an empty one would be the current directory, which is never searched.
			if (directory.size() >= 2 && directory.front() == L'"' && directory.back() == L'"')
				directory = directory.substr(1, directory.size() - 2);
			if (directory.empty() || !std::filesystem::path(directory).is_absolute())
				continue;
			if (outSearched)
				outSearched->emplace_back(directory);
			const std::filesystem::path base = std::filesystem::path(directory) / name;
			if (name.has_extension() && isFile(base))
				return base;
			for (const std::wstring& extension : extensions)
			{
				std::filesystem::path candidate = base;
				candidate += extension;
				if (isFile(candidate))
					return candidate;
			}
		}
		return std::nullopt;
	}

	std::optional<std::filesystem::path> Platform::FindAssociatedProgram(std::string_view extension)
	{
		const std::wstring association = WindowsUtils::Utf8ToWide(std::string(extension));
		if (association.size() < 2 || association.front() != L'.')
			return std::nullopt;
		// "Unknown" (the dialog that asks what to open a file with) is no program for it.
		constexpr ASSOCF c_Flags = ASSOCF_NOTRUNCATE | ASSOCF_INIT_IGNOREUNKNOWN;
		DWORD length = 0;
		if (AssocQueryStringW(c_Flags, ASSOCSTR_EXECUTABLE, association.c_str(), nullptr, nullptr, &length) != S_FALSE || length < 2)
			return std::nullopt;
		std::wstring program(length, L'\0');
		if (FAILED(AssocQueryStringW(c_Flags, ASSOCSTR_EXECUTABLE, association.c_str(), nullptr, program.data(), &length)) || length < 2)
			return std::nullopt;
		program.resize(length - 1); // The length counts the null character
		std::filesystem::path path(program);
		std::error_code error;
		if (!path.is_absolute() || !std::filesystem::is_regular_file(path, error))
			return std::nullopt;
		return path;
	}

	std::optional<uint64_t> Platform::GetPhysicalMemorySize()
	{
		MEMORYSTATUSEX status = {};
		status.dwLength = sizeof(status);
		if (!GlobalMemoryStatusEx(&status) || status.ullTotalPhys == 0)
			return std::nullopt;
		return static_cast<uint64_t>(status.ullTotalPhys);
	}

	std::optional<ProcessMemoryInfo> Platform::GetProcessMemory()
	{
		// The kernel32 export: the psapi.dll entry point needs an import library and only forwards to it.
		PROCESS_MEMORY_COUNTERS_EX counters = {};
		counters.cb = sizeof(counters);
		if (!K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)))
			return std::nullopt;

		// PrivateUsage is the commit charge (also reported as PagefileUsage), whose peak is PeakPagefileUsage. Peaks are
		// clamped to the current values, so callers can rely on that order whatever the system's bookkeeping does.
		ProcessMemoryInfo memory;
		memory.PrivateBytes = static_cast<uint64_t>(counters.PrivateUsage);
		memory.WorkingSet = static_cast<uint64_t>(counters.WorkingSetSize);
		memory.PeakPrivateBytes = std::max(static_cast<uint64_t>(counters.PeakPagefileUsage), memory.PrivateBytes);
		memory.PeakWorkingSet = std::max(static_cast<uint64_t>(counters.PeakWorkingSetSize), memory.WorkingSet);
		return memory;
	}

	bool Platform::IsProcessAlive(uint32_t processId)
	{
		if (processId == 0)
			return false;

		HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, static_cast<DWORD>(processId));
		if (!process)
			return ::GetLastError() == ERROR_ACCESS_DENIED; // It exists but belongs to a more privileged account

		// The process object (and its id) outlives the process while handles to it are open, so check for exit.
		const bool alive = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
		CloseHandle(process);
		return alive;
	}

	std::optional<uint64_t> Platform::GetProcessStartTime(uint32_t processId)
	{
		if (processId == 0)
			return std::nullopt;

		HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(processId));
		if (!process)
			return std::nullopt;
		const WindowsUtils::ScopedHandle processGuard(process);

		FILETIME creation = {};
		FILETIME exit = {};
		FILETIME kernel = {};
		FILETIME user = {};
		if (!GetProcessTimes(process, &creation, &exit, &kernel, &user))
			return std::nullopt;
		return (static_cast<uint64_t>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime;
	}

	std::optional<double> Platform::GetProcessAge(uint32_t processId)
	{
		const std::optional<uint64_t> created = GetProcessStartTime(processId);
		if (!created)
			return std::nullopt;
		// Both in 100 ns intervals of the system time.
		FILETIME now = {};
		GetSystemTimePreciseAsFileTime(&now);
		const uint64_t current = (static_cast<uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
		if (current < *created)
			return std::nullopt;
		return static_cast<double>(current - *created) * 1e-7;
	}

	std::optional<double> Platform::GetProcessUptime()
	{
		return GetProcessAge(GetProcessID());
	}

	bool Platform::GenerateSecureRandom(std::span<uint8_t> buffer)
	{
		size_t offset = 0;
		while (offset < buffer.size())
		{
			const ULONG chunk = static_cast<ULONG>(std::min<size_t>(buffer.size() - offset, ULONG_MAX));
			if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, buffer.data() + offset, chunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
				return false;
			offset += chunk;
		}
		return true;
	}

	bool Platform::WritePrivateFile(const std::filesystem::path& path, std::string_view contents, std::string* error)
	{
		std::error_code directoryError;
		if (path.has_parent_path())
			std::filesystem::create_directories(path.parent_path(), directoryError);

		WindowsFileSecurity::OwnerOnlySecurity security;
		std::string securityError;
		if (!security.Initialize(WindowsFileSecurity::OwnerOnlyObject::File, securityError))
			return SetError(error, securityError);

		// CREATE_NEW never opens an existing file or link, so the data only ever lands in a file created here. The
		// random name keeps other accounts from blocking the write by creating the file first.
		std::filesystem::path temporaryPath;
		HANDLE file = INVALID_HANDLE_VALUE;
		for (int attempt = 0; attempt < c_TemporaryNameAttempts && file == INVALID_HANDLE_VALUE; attempt++)
		{
			const std::string suffix = MakeRandomSuffix();
			if (suffix.empty())
				return SetError(error, "The system random number generator failed");
			temporaryPath = path;
			temporaryPath += FileSystem::FromUTF8(".tmp-" + suffix);
			file = CreateFileW(temporaryPath.c_str(), GENERIC_WRITE, 0, security.GetAttributes(), CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (file == INVALID_HANDLE_VALUE && ::GetLastError() != ERROR_FILE_EXISTS && ::GetLastError() != ERROR_ALREADY_EXISTS)
				break;
		}
		if (file == INVALID_HANDLE_VALUE)
			return SetError(error, fmt::format("Failed to create '{}': {}", FileSystem::ToUTF8(temporaryPath), GetLastErrorMessage()));

		bool written = true;
		size_t offset = 0;
		while (offset < contents.size())
		{
			const DWORD chunk = static_cast<DWORD>(std::min<size_t>(contents.size() - offset, 1u << 30));
			DWORD bytesWritten = 0;
			if (!WriteFile(file, contents.data() + offset, chunk, &bytesWritten, nullptr) || bytesWritten == 0)
			{
				written = false;
				break;
			}
			offset += bytesWritten;
		}
		const std::string writeError = written ? std::string() : GetLastErrorMessage();
		CloseHandle(file);
		if (!written)
		{
			DeleteFileW(temporaryPath.c_str());
			return SetError(error, fmt::format("Failed to write '{}': {}", FileSystem::ToUTF8(temporaryPath), writeError));
		}

		DWORD moveError = ERROR_SUCCESS;
		for (int attempt = 0; attempt < c_ReplaceAttempts; attempt++)
		{
			if (attempt > 0)
				Sleep(c_ReplaceRetryDelayMilliseconds);
			if (MoveFileExW(temporaryPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
				return true;
			moveError = ::GetLastError();
			if (moveError != ERROR_ACCESS_DENIED && moveError != ERROR_SHARING_VIOLATION)
				break;
		}

		DeleteFileW(temporaryPath.c_str());
		return SetError(error, fmt::format("Failed to replace '{}': {}", FileSystem::ToUTF8(path), WindowsUtils::GetErrorMessage(moveError)));
	}

	bool Platform::EnsurePrivateDirectory(const std::filesystem::path& path, std::string* error)
	{
		// "a/b/" names the same directory as "a/b", which must be created here (not as one of the parents).
		const std::filesystem::path directory = FileSystem::RemoveTrailingSeparators(path);
		const std::string name = FileSystem::ToUTF8(directory);
		// Missing parents get the access rules they inherit; the directory itself is owner-only from the start.
		if (directory.has_parent_path() && !FileSystem::CreateDirectories(directory.parent_path()))
			return SetError(error, fmt::format("Failed to create the directory '{}'", FileSystem::ToUTF8(directory.parent_path())));

		WindowsFileSecurity::OwnerOnlySecurity security;
		std::string securityError;
		if (!security.Initialize(WindowsFileSecurity::OwnerOnlyObject::Directory, securityError))
			return SetError(error, securityError);
		if (!CreateDirectoryW(directory.c_str(), security.GetAttributes()) && ::GetLastError() != ERROR_ALREADY_EXISTS)
			return SetError(error, fmt::format("Failed to create the directory '{}': {}", name, GetLastErrorMessage()));
		return CheckPrivateObject(directory, ObjectKind::Directory, false, error);
	}

	bool Platform::IsTrustedFile(const std::filesystem::path& path, std::string* error)
	{
		return CheckPrivateObject(path, ObjectKind::File, false, error);
	}

	std::optional<std::string> Platform::ReadRegularFile(const std::filesystem::path& path, size_t maxSize, std::string* error)
	{
		return ReadThroughOneHandle(path, maxSize, false, error);
	}

	std::optional<std::string> Platform::ReadTrustedFile(const std::filesystem::path& path, size_t maxSize, std::string* error)
	{
		return ReadThroughOneHandle(path, maxSize, true, error);
	}

	bool Platform::RenameNoReplace(const std::filesystem::path& from, const std::filesystem::path& to)
	{
		// Without MOVEFILE_REPLACE_EXISTING the move fails if the destination exists.
		return MoveFileExW(from.c_str(), to.c_str(), 0) != FALSE;
	}

	void Platform::SetBinaryStandardStreams()
	{
		_setmode(_fileno(stdin), _O_BINARY);
		_setmode(_fileno(stdout), _O_BINARY);
	}

	namespace
	{

		// What ConnectStandardStreams found and did (main thread, before other threads exist).
		ProgramRun s_ProgramRun = ProgramRun::Interactive;
		bool s_ErrorOutputRead = false;
		// Requests to stop (InstallInterruptHandler); read by the main loop, written by the console's handler thread.
		std::atomic<uint32_t> s_InterruptRequests = 0;
		// Windows ends a process whose console closes once its handler returns, at the latest after 5 seconds: the main loop
		// gets that long to finish in order (it ends the process itself sooner).
		constexpr DWORD c_ConsoleCloseGraceMilliseconds = 4500;
		// Before Windows ends the process without its exit handlers (the default handler of a second Ctrl+C, the end of a
		// console close's grace), the log gets this long to write what it has queued for the console and the file: the lines
		// that tell what the program was doing when it was ended (Log::FlushFor).
		constexpr std::chrono::milliseconds c_LogDrainTime(250);

		BOOL WINAPI OnConsoleControl(DWORD type)
		{
			switch (type)
			{
				case CTRL_C_EVENT:
				case CTRL_BREAK_EVENT:
					// The first request is honored by the main loop; a second one goes to the default handler, which ends the
					// process (a program that does not quit when asked).
					if (s_InterruptRequests.fetch_add(1) == 0)
						return TRUE;
					Log::FlushFor(c_LogDrainTime);
					return FALSE;
				case CTRL_CLOSE_EVENT:
					s_InterruptRequests.fetch_add(1);
					Sleep(c_ConsoleCloseGraceMilliseconds - static_cast<DWORD>(c_LogDrainTime.count()));
					// The main loop has not ended the process in time: Windows will once this returns.
					Log::FlushFor(c_LogDrainTime);
					return TRUE;
				default:
					return FALSE;
			}
		}

	}

	void Platform::ConnectStandardStreams(ProgramRun run)
	{
		s_ProgramRun = run;
		// A stream the parent passed is anything but a console: a pipe, a file or the null device. Those are kept, never
		// replaced, so that whoever reads them (CTest, StrataCLI, CI) gets the output and the program's exit code as before.
		const auto isPassed = [](DWORD id)
		{
			const HANDLE handle = GetStdHandle(id);
			DWORD mode = 0;
			return handle != nullptr && handle != INVALID_HANDLE_VALUE && !GetConsoleMode(handle, &mode);
		};
		const bool outputPassed = isPassed(STD_OUTPUT_HANDLE);
		const bool errorPassed = isPassed(STD_ERROR_HANDLE);
		// Someone reads a pipe or a file; nobody reads the null device (a character device that is no console).
		s_ErrorOutputRead = errorPassed && GetFileType(GetStdHandle(STD_ERROR_HANDLE)) != FILE_TYPE_CHAR;
		// An Interactive run leaves the terminal alone: attached to its console, the terminal's Ctrl+C and closing it would
		// end the program, and the log would run into the shell's prompt (shells do not wait for windowed programs).
		if ((outputPassed && errorPassed) || run != ProgramRun::Console)
			return;
		// Started from a terminal: print into it. Started from Explorer, there is no console to attach to.
		if (!AttachConsole(ATTACH_PARENT_PROCESS))
			return;
		// The Win32 handle for code that writes to it (the log's console sink reads GetStdHandle), and the C runtime's stream.
		const auto connect = [](DWORD id, FILE* stream)
		{
			const HANDLE console = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
				0, nullptr);
			if (console == INVALID_HANDLE_VALUE)
				return false;
			SetStdHandle(id, console);
			// A stream that cannot be reopened prints nowhere, as when started from the desktop: there is nothing else to try.
			FILE* reopened = nullptr;
			return freopen_s(&reopened, "CONOUT$", "w", stream) == 0;
		};
		if (!outputPassed)
			connect(STD_OUTPUT_HANDLE, stdout);
		if (!errorPassed)
			s_ErrorOutputRead = connect(STD_ERROR_HANDLE, stderr);
	}

	bool Platform::ShouldShowErrorDialogs()
	{
		return s_ProgramRun == ProgramRun::Interactive && !s_ErrorOutputRead;
	}

	bool Platform::ShowErrorDialog(std::string_view title, std::string_view message)
	{
		const std::wstring wideTitle = WindowsUtils::Utf8ToWide(title);
		const std::wstring wideMessage = WindowsUtils::Utf8ToWide(message);
		// No owner: the program may have no window yet, or one that is about to close. MB_SETFOREGROUND brings it in front of
		// the window a person started the program from.
		return MessageBoxW(nullptr, wideMessage.c_str(), wideTitle.c_str(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND) != 0;
	}

	void Platform::InstallInterruptHandler()
	{
		// A process without a console gets no console events: the handler then never runs.
		SetConsoleCtrlHandler(OnConsoleControl, TRUE);
	}

	bool Platform::IsInterruptRequested()
	{
		return s_InterruptRequests.load() > 0;
	}

}
