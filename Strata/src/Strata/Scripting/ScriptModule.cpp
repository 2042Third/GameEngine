#include "stpch.h"
#include "Strata/Scripting/ScriptModule.h"

#include "Strata/Core/FileLock.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JobSystem.h"
#include "Strata/Core/Platform.h"
#include "Strata/Core/StringUtils.h"
#include "Strata/Core/Symbolizer.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scripting/ScriptHostAPI.h"
#include "Strata/Scripting/ScriptValue.h"
#include "Strata/Scripting/ScriptWatchdog.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <unordered_set>

namespace Strata
{

	static_assert(ST_SCRIPT_ABORT_EXCEPTION_CODE == c_CrashGuardAbortExceptionCode, "Modules report abort() with the code the crash guard contains");

	// The private directory module copies are loaded from (in Platform::GetUserRuntimeDirectory): one per process,
	// created on first use and removed with the last copy. Several processes of the user (editors, tests, games) have
	// their directories side by side; each holds a lock file in its own for as long as it runs, so directories left
	// behind by processes that ended without unloading (crashes, debugger stops) can be told apart and are removed by
	// later sessions - never a directory whose owner still runs.
	class ScriptModuleCopyDirectory
	{
	public:
		static Ref<ScriptModuleCopyDirectory> Acquire(std::string& outError);
		~ScriptModuleCopyDirectory();

		ScriptModuleCopyDirectory(const ScriptModuleCopyDirectory&) = delete;
		ScriptModuleCopyDirectory& operator=(const ScriptModuleCopyDirectory&) = delete;

		const std::filesystem::path& GetPath() const { return m_Path; }
	private:
		ScriptModuleCopyDirectory(std::filesystem::path path, Scope<FileLock> ownerLock)
			: m_Path(std::move(path)), m_OwnerLock(std::move(ownerLock))
		{
		}
	private:
		std::filesystem::path m_Path;
		Scope<FileLock> m_OwnerLock;
	};

	namespace
	{

		// Limits that reject corrupt class tables before they are trusted.
		constexpr uint32_t c_MaxScriptClasses = 1u << 16;
		constexpr uint32_t c_MaxScriptFields = 1u << 12;
		constexpr size_t c_MaxScriptNameSize = 1024;

		thread_local const ScriptCallSite* t_CurrentCall = nullptr;
		thread_local std::string t_PendingException;

		// Members the engine needs from each struct; a module built against this ABI version always has them.
		constexpr size_t c_RequiredModuleAPISize = offsetof(StrataScriptModuleAPI, Unload) + sizeof(StrataScriptModuleAPI::Unload);
		constexpr size_t c_RequiredClassDescSize = offsetof(StrataScriptClassDesc, OnReload) + sizeof(StrataScriptClassDesc::OnReload);
		constexpr size_t c_RequiredFieldDescSize = offsetof(StrataScriptFieldDesc, DefaultValue) + sizeof(StrataScriptFieldDesc::DefaultValue);

		constexpr std::string_view c_CopyDirectoryPrefix = "ScriptModules-";
		// In every copy directory, locked by the owning process while it runs.
		constexpr std::string_view c_OwnerLockName = "Owner.lock";

		// Libraries script modules run from (native handles). Loading a file that is already loaded yields the same
		// library, whose module state belongs to the module that loaded it first. Libraries abandoned after their unload
		// code crashed stay registered: they remain loaded until the process ends.
		struct LoadedLibraries
		{
			std::mutex Mutex;
			std::unordered_set<void*> Handles;
			// Files whose library crashed in its static initializers or destructors, i.e. inside the platform's loader. The
			// loader may still hold such a library, half initialized or half destroyed, and would hand it out again when
			// the file is loaded: these files are only loaded from copies for the rest of the process.
			std::vector<std::filesystem::path> AbandonedFiles;
		};

		// Intentionally never destroyed: an engine that is still active when the program ends (ScriptEngine::SetActive)
		// unloads its module from a static destructor, which may run after this object would have been destroyed.
		LoadedLibraries& GetLoadedLibraries()
		{
			static LoadedLibraries* s_Libraries = new LoadedLibraries();
			return *s_Libraries;
		}

		bool RegisterLibrary(void* handle)
		{
			LoadedLibraries& libraries = GetLoadedLibraries();
			std::scoped_lock<std::mutex> lock(libraries.Mutex);
			return libraries.Handles.insert(handle).second;
		}

		void UnregisterLibrary(void* handle)
		{
			LoadedLibraries& libraries = GetLoadedLibraries();
			std::scoped_lock<std::mutex> lock(libraries.Mutex);
			libraries.Handles.erase(handle);
		}

		// One spelling per file name (absolute, lexically normal); links to a file are recognized by IsAbandonedFile.
		std::filesystem::path NormalizeLibraryPath(const std::filesystem::path& path)
		{
			std::error_code error;
			const std::filesystem::path absolute = std::filesystem::absolute(path, error);
			return (error ? path : absolute).lexically_normal();
		}

		bool IsAbandonedFile(const std::filesystem::path& path)
		{
			const std::filesystem::path normalized = NormalizeLibraryPath(path);
			std::vector<std::filesystem::path> abandonedFiles;
			{
				LoadedLibraries& libraries = GetLoadedLibraries();
				std::scoped_lock<std::mutex> lock(libraries.Mutex);
				abandonedFiles = libraries.AbandonedFiles;
			}
			for (const std::filesystem::path& abandoned : abandonedFiles)
			{
				// Loaders know libraries by name and by file identity (another link to the same file yields the library too).
				std::error_code error;
				if (abandoned == normalized || std::filesystem::equivalent(abandoned, normalized, error))
					return true;
			}
			return false;
		}

		// After a crash in a library's static initializers or destructors (code the platform's loader runs) the loader
		// may be left in an undefined state - outside Windows the crash guard leaves it from the middle of its work. Only
		// a restart of the process cleans that up.
		void AbandonLibraryFile(const std::filesystem::path& path, const std::string& moduleName)
		{
			{
				const std::filesystem::path normalized = NormalizeLibraryPath(path);
				LoadedLibraries& libraries = GetLoadedLibraries();
				std::scoped_lock<std::mutex> lock(libraries.Mutex);
				if (std::find(libraries.AbandonedFiles.begin(), libraries.AbandonedFiles.end(), normalized) == libraries.AbandonedFiles.end())
					libraries.AbandonedFiles.push_back(normalized);
			}
			ST_CORE_ERROR("Script module '{}' crashed inside the platform's library loader, which may now be in an undefined state: restarting the "
				"application is recommended. Until then '{}' is only loaded from copies", moduleName, FileSystem::ToUTF8(path));
		}

		// A copy directory without an owner lock file is being created right now - or its owner ended before it got that
		// far. Only one this old is certainly abandoned.
		constexpr std::chrono::hours c_LocklessCopyDirectoryAge(1);

		// Removes everything in a copy directory except its owner lock file. False if something remains (a copy still in
		// use).
		bool RemoveCopiesExceptLock(const std::filesystem::path& directory)
		{
			const std::filesystem::path lockName = FileSystem::FromUTF8(c_OwnerLockName);
			std::vector<std::filesystem::path> entries;
			std::error_code error;
			for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
			{
				if (it->path().filename() != lockName)
					entries.push_back(it->path());
			}
			bool removed = !error;
			for (const std::filesystem::path& entry : entries)
				removed = FileSystem::Remove(entry) && removed;
			return removed;
		}

		// Removes a copy directory, its owner lock file last: one that cannot be removed completely keeps the lock file,
		// so later sessions recognize it as stale and try again. Call without holding the lock (Windows cannot delete a
		// file that is held open). Removal is best effort: another session may be removing the same directory.
		bool RemoveCopyDirectory(const std::filesystem::path& directory)
		{
			if (!RemoveCopiesExceptLock(directory))
				return false;
			return FileSystem::Remove(directory / FileSystem::FromUTF8(c_OwnerLockName)) && FileSystem::Remove(directory);
		}

		// Copy directories of processes that are gone: anyone can take their owner lock (it is released when its process
		// ends, however it ends). Lock-less ones are removed once they are old enough.
		void RemoveStaleCopyDirectories(const std::filesystem::path& parent)
		{
			std::vector<std::filesystem::path> candidates;
			std::error_code error;
			for (std::filesystem::directory_iterator it(parent, error), end; !error && it != end; it.increment(error))
			{
				if (FileSystem::ToUTF8(it->path().filename()).starts_with(c_CopyDirectoryPrefix))
					candidates.push_back(it->path());
			}

			const std::filesystem::file_time_type now = std::filesystem::file_time_type::clock::now();
			for (const std::filesystem::path& directory : candidates)
			{
				const std::filesystem::path lockPath = directory / FileSystem::FromUTF8(c_OwnerLockName);
				if (Scope<FileLock> ownerLock = FileLock::TryAcquire(lockPath))
				{
					// Holding the lock while the copies go keeps other sessions out; the lock file goes last.
					const bool copiesRemoved = RemoveCopiesExceptLock(directory);
					ownerLock.reset();
					if (copiesRemoved)
						RemoveCopyDirectory(directory);
					continue;
				}

				std::error_code checkError;
				if (std::filesystem::exists(lockPath, checkError) || checkError)
					continue; // Its owner runs
				const std::filesystem::file_time_type modified = std::filesystem::last_write_time(directory, checkError);
				if (!checkError && now - modified > c_LocklessCopyDirectoryAge)
					RemoveCopyDirectory(directory);
			}
		}

		bool ReadName(const StrataScriptString& text, std::string& out)
		{
			return ReadScriptString(text, out) && !out.empty() && out.size() <= c_MaxScriptNameSize;
		}

		// Marks a call into script code for the host API (GetCurrentCall) and the watchdog, and undoes both however the
		// call ends.
		class ScriptCallScope
		{
		public:
			ScriptCallScope(const ScriptCallSite& site, ScriptWatchdog* watchdog, const char* className)
				: m_Previous(t_CurrentCall)
			{
				if (watchdog)
				{
					watchdog->BeginCall(className, site.Method, site.Entity);
					m_Watchdog = watchdog; // Ends only a call that began
				}
				t_CurrentCall = &site;
				t_PendingException.clear();
			}

			~ScriptCallScope()
			{
				t_CurrentCall = m_Previous;
				if (m_Watchdog)
					m_Watchdog->EndCall();
			}

			ScriptCallScope(const ScriptCallScope&) = delete;
			ScriptCallScope& operator=(const ScriptCallScope&) = delete;
		private:
			const ScriptCallSite* m_Previous;
			ScriptWatchdog* m_Watchdog = nullptr;
		};

	}

	Ref<ScriptModuleCopyDirectory> ScriptModuleCopyDirectory::Acquire(std::string& outError)
	{
		static std::mutex s_Mutex;
		static std::weak_ptr<ScriptModuleCopyDirectory> s_Current;

		std::scoped_lock<std::mutex> lock(s_Mutex);
		if (Ref<ScriptModuleCopyDirectory> current = s_Current.lock())
			return current;

		const std::filesystem::path parent = Platform::GetUserRuntimeDirectory("Strata");
		if (parent.empty())
		{
			outError = "there is no per-user runtime directory that only this user can modify";
			return nullptr;
		}
		RemoveStaleCopyDirectories(parent);

		std::filesystem::path path = Platform::CreatePrivateDirectory(parent, c_CopyDirectoryPrefix);
		if (path.empty())
		{
			outError = fmt::format("cannot create a private directory in '{}'", FileSystem::ToUTF8(parent));
			return nullptr;
		}
		Scope<FileLock> ownerLock = FileLock::Create(path / FileSystem::FromUTF8(c_OwnerLockName));
		if (!ownerLock)
		{
			FileSystem::Remove(path);
			outError = fmt::format("cannot create the owner lock of '{}'", FileSystem::ToUTF8(path));
			return nullptr;
		}
		Ref<ScriptModuleCopyDirectory> directory(new ScriptModuleCopyDirectory(std::move(path), std::move(ownerLock)));
		s_Current = directory;
		return directory;
	}

	ScriptModuleCopyDirectory::~ScriptModuleCopyDirectory()
	{
		// The copies go while the lock still marks the directory as in use, the lock file last (once released: Windows
		// cannot delete it while it is held). A copy still in use (a library abandoned after a crash) keeps the lock file
		// in place, so a later session recognizes the directory as stale and removes it.
		const bool copiesRemoved = RemoveCopiesExceptLock(m_Path);
		m_OwnerLock.reset();
		if ((!copiesRemoved || !RemoveCopyDirectory(m_Path)) && FileSystem::Exists(m_Path))
			ST_CORE_WARN("Cannot remove the script module directory '{}'; it is removed by a later session", FileSystem::ToUTF8(m_Path));
	}

	template<typename Function>
	ScriptCallResult ScriptModule::Call(const ScriptCallSite& site, Function&& function)
	{
		if (m_Fault)
			return ScriptCallResult::Unavailable;

		struct Invocation
		{
			std::remove_reference_t<Function>* Body;
			uint32_t Result;
		};
		Invocation invocation { &function, StrataScriptResult_Ok };

		CrashInfo crash;
		bool completed = false;
		{
			const ScriptCallScope scope(site, m_Watchdog, site.Class ? site.Class->Name.c_str() : m_Name.c_str());
			completed = CrashGuard::Invoke([](void* data)
			{
				Invocation* call = static_cast<Invocation*>(data);
				call->Result = (*call->Body)();
			}, &invocation, &crash);
		}

		if (!completed)
		{
			RecordFault(site, crash);
			return ScriptCallResult::Faulted;
		}
		// A nested call (e.g. a script spawning a prefab whose script crashed in its constructor) faulted the module.
		if (m_Fault)
			return ScriptCallResult::Faulted;

		switch (invocation.Result)
		{
			case StrataScriptResult_Ok:
				return ScriptCallResult::Ok;
			case StrataScriptResult_Exception:
				m_LastException = t_PendingException.empty() ? std::string("Unknown exception") : std::move(t_PendingException);
				t_PendingException.clear();
				return ScriptCallResult::Exception;
			default:
				return ScriptCallResult::Rejected;
		}
	}

	bool ScriptModule::LoadLibraryGuarded(const std::filesystem::path& path, const std::filesystem::path& dependencyDirectory, const std::string& displayPath,
		std::string& outError)
	{
		struct LibraryLoad
		{
			DynamicLibrary* Library;
			const std::filesystem::path* Path;
			const std::filesystem::path* DependencyDirectory;
			bool Loaded;
		};
		LibraryLoad libraryLoad { &m_Library, &path, &dependencyDirectory, false };
		CrashInfo crash;
		if (!CrashGuard::Invoke([](void* data)
		{
			LibraryLoad* load = static_cast<LibraryLoad*>(data);
			load->Loaded = load->Library->Load(*load->Path, *load->DependencyDirectory);
		}, &libraryLoad, &crash))
		{
			RecordFault(ScriptCallSite { nullptr, "static initialization" }, crash);
			AbandonLibraryFile(path, m_Name);
			outError = fmt::format("Script module '{}' crashed while loading: {}", displayPath, crash.Description);
			return false;
		}
		if (!libraryLoad.Loaded)
		{
			outError = fmt::format("Cannot load script module '{}': {}", displayPath, m_Library.GetLastError());
			return false;
		}
		return true;
	}

	Scope<ScriptModule> ScriptModule::Load(const std::filesystem::path& path, ScriptModuleLoadMode mode, ScriptWatchdog* watchdog, ScriptModuleLoadError* outError)
	{
		ST_PROFILE_FUNCTION();

		auto fail = [&](std::string message, bool retryable = false) -> Scope<ScriptModule>
		{
			if (outError)
			{
				outError->Message = std::move(message);
				outError->Retryable = retryable;
			}
			return nullptr;
		};

		const std::string displayPath = FileSystem::ToUTF8(path);
		if (!FileSystem::IsRegularFile(path))
			return fail(fmt::format("Script module '{}' does not exist", displayPath), true);

		Scope<ScriptModule> module(new ScriptModule());
		module->m_SourcePath = path;
		module->m_Name = FileSystem::ToUTF8(path.stem());
		module->m_Watchdog = watchdog;

		std::string error;
		bool loaded = false;
		if (mode == ScriptModuleLoadMode::InPlace && !IsAbandonedFile(path))
		{
			if (!module->LoadLibraryGuarded(path, {}, displayPath, error))
				return fail(std::move(error));
			if (RegisterLibrary(module->m_Library.GetNativeHandle()))
			{
				module->m_LoadedPath = path;
				loaded = true;
			}
			else
			{
				// The file is loaded already (a reload, another engine): this load only added a reference to that library,
				// whose module state is in use. Dropping the reference runs no module code; the module loads from a copy.
				module->m_Library.Unload();
			}
		}

		if (!loaded)
		{
			// A private copy, so the build can replace the original file while the module is in use.
			module->m_CopyDirectory = ScriptModuleCopyDirectory::Acquire(error);
			if (!module->m_CopyDirectory)
				return fail(fmt::format("Cannot load script module '{}' from a private copy: {}", displayPath, error));

			const std::filesystem::path copyPath = module->m_CopyDirectory->GetPath()
				/ FileSystem::FromUTF8(fmt::format("{}-{}{}", FileSystem::ToUTF8(path.stem()), UUID().ToString(), FileSystem::ToUTF8(path.extension())));
			if (!FileSystem::Copy(path, copyPath, false))
				return fail(fmt::format("Cannot copy script module '{}' (it may still be being written)", displayPath), true);
			module->m_LoadedPath = copyPath; // From now on the destructor removes the copy

			// The libraries the module depends on stay next to the original.
			if (!module->LoadLibraryGuarded(copyPath, path.parent_path(), displayPath, error))
				return fail(std::move(error));
			if (!RegisterLibrary(module->m_Library.GetNativeHandle()))
			{
				module->m_Library.Unload();
				return fail(fmt::format("Cannot load script module '{}': its private copy resolved to a library that is already loaded", displayPath));
			}
		}

		const auto getVersion = module->m_Library.GetFunction<StrataScriptGetABIVersionFunction>(ST_SCRIPT_GET_ABI_VERSION_SYMBOL);
		const auto load = module->m_Library.GetFunction<StrataScriptLoadFunction>(ST_SCRIPT_LOAD_SYMBOL);
		if (!getVersion || !load)
			return fail(fmt::format("'{}' is not a Strata script module: it does not export {} and {}", displayPath, ST_SCRIPT_GET_ABI_VERSION_SYMBOL, ST_SCRIPT_LOAD_SYMBOL));

		uint32_t moduleVersion = 0;
		const ScriptCallResult versionResult = module->Call({ nullptr, ST_SCRIPT_GET_ABI_VERSION_SYMBOL }, [&]()
		{
			moduleVersion = getVersion();
			return static_cast<uint32_t>(StrataScriptResult_Ok);
		});
		if (versionResult != ScriptCallResult::Ok)
			return fail(fmt::format("Script module '{}' crashed while reporting its ABI version: {}", displayPath, module->m_Fault ? module->m_Fault->Description : ""));
		if (moduleVersion != ST_SCRIPT_ABI_VERSION)
		{
			return fail(fmt::format("Script module '{}' was built against script ABI version {}, but this engine uses version {}; rebuild the module "
				"against this engine's StrataScriptCore", displayPath, moduleVersion, ST_SCRIPT_ABI_VERSION));
		}

		// StructSize tells the module how much it may write (a module of a newer SDK knows more members).
		StrataScriptModuleAPI api = {};
		api.StructSize = sizeof(StrataScriptModuleAPI);
		const ScriptCallResult loadResult = module->Call({ nullptr, ST_SCRIPT_LOAD_SYMBOL }, [&]()
		{
			return load(&GetScriptHostAPI(), ST_SCRIPT_ABI_VERSION, &api);
		});
		switch (loadResult)
		{
			case ScriptCallResult::Ok:
				break;
			case ScriptCallResult::Exception:
				return fail(fmt::format("Script module '{}' failed to initialize: {}", displayPath, module->m_LastException));
			case ScriptCallResult::Faulted:
			case ScriptCallResult::Unavailable:
				return fail(fmt::format("Script module '{}' crashed while initializing: {}", displayPath, module->m_Fault ? module->m_Fault->Description : ""));
			case ScriptCallResult::Rejected:
				return fail(fmt::format("Script module '{}' rejected the engine (script ABI version {})", displayPath, ST_SCRIPT_ABI_VERSION));
		}
		module->m_API = api;
		module->m_Initialized = true;

		// The description lives in module memory; reading it is guarded like any other module access.
		std::string name;
		std::vector<ScriptClassInfo> classes;
		std::vector<ClassFunctions> functions;
		std::string descriptionError;
		bool descriptionValid = false;
		const ScriptCallResult descriptionResult = module->Call({ nullptr, "module description" }, [&]()
		{
			std::string readName;
			std::vector<ScriptClassInfo> readClasses;
			std::vector<ClassFunctions> readFunctions;
			std::string readError;
			const bool valid = module->ReadModuleDescription(readName, readClasses, readFunctions, readError);
			// Moving engine objects cannot fault, so the outputs are either untouched or complete.
			name = std::move(readName);
			classes = std::move(readClasses);
			functions = std::move(readFunctions);
			descriptionError = std::move(readError);
			descriptionValid = valid;
			return static_cast<uint32_t>(StrataScriptResult_Ok);
		});
		if (descriptionResult != ScriptCallResult::Ok)
			return fail(fmt::format("Script module '{}' has an unreadable description: {}", displayPath, module->m_Fault ? module->m_Fault->Description : ""));
		if (!descriptionValid)
			return fail(fmt::format("Script module '{}' is invalid: {}", displayPath, descriptionError));

		if (!name.empty())
			module->m_Name = std::move(name);
		module->m_Classes = std::move(classes);
		module->m_Functions = std::move(functions);
		module->m_Ready = true;
		return module;
	}

	ScriptModule::~ScriptModule()
	{
		if (m_Initialized && !m_Fault && m_API.Unload)
		{
			const auto unload = m_API.Unload;
			Call({ nullptr, "Unload" }, [&]() { return unload(); });
		}

		if (m_Library.IsLoaded())
		{
			// Unloading runs the module's static destructors.
			void* library = m_Library.GetNativeHandle();
			CrashInfo crash;
			if (CrashGuard::Invoke([](void* data) { static_cast<DynamicLibrary*>(data)->Unload(); }, &m_Library, &crash))
			{
				UnregisterLibrary(library);
			}
			else
			{
				// The library stays registered: it remains loaded, so loading its file again would return it.
				ST_CORE_ERROR("Script module '{}' crashed while unloading ({}); it stays loaded", m_Name, crash.Description);
				m_Library.Release();
				AbandonLibraryFile(m_LoadedPath, m_Name);
			}
		}

		// The copy goes with the module (its directory with the last copy).
		if (m_CopyDirectory && !m_LoadedPath.empty() && FileSystem::Exists(m_LoadedPath) && !FileSystem::Remove(m_LoadedPath))
			ST_CORE_WARN("Cannot remove the script module copy '{}'; it is removed by a later session", FileSystem::ToUTF8(m_LoadedPath));
	}

	const ScriptClassInfo* ScriptModule::FindClass(std::string_view name) const
	{
		for (const ScriptClassInfo& info : m_Classes)
		{
			if (info.Name == name)
				return &info;
		}
		return nullptr;
	}

	struct ScriptModule::FaultSymbols
	{
		std::atomic<bool> Done = false;
		std::vector<ScriptCodeLocation> Stack; // Written by the job before Done
	};

	namespace
	{

		// The loader names a module as it was loaded, so the paths usually match as they are. (Comparing file identities can
		// fail for a mapped library, whose file the system may not open for attributes.)
		bool IsSameFile(const std::filesystem::path& a, const std::filesystem::path& b)
		{
			if (a.empty() || b.empty())
				return false;
			if (a.lexically_normal() == b.lexically_normal())
				return true;
			std::error_code error;
			const bool same = std::filesystem::equivalent(a, b, error);
			return !error && same;
		}

		// Code of the C runtime or of the SDK's entry points (the abort handler that reports abort() as a fault): frames a
		// person cannot act on, skipped when choosing where a fault happened.
		bool IsRuntimeFrame(const ScriptCodeLocation& frame)
		{
			const std::string file = StringUtils::ToLower(frame.File);
			return file.find("/crts/") != std::string::npos || file.find("\\crts\\") != std::string::npos || file.find("\\crt\\src\\") != std::string::npos
				|| file.ends_with("scriptmoduleentry.cpp");
		}

		// The frame a fault is reported at: the first of the module's frames that has a source file and is not runtime code,
		// else the first of the module's frames.
		std::optional<ScriptCodeLocation> ChooseFaultLocation(const std::vector<ScriptCodeLocation>& stack, const std::string& module)
		{
			const ScriptCodeLocation* first = nullptr;
			for (const ScriptCodeLocation& frame : stack)
			{
				if (frame.Module != module)
					continue;
				if (!first)
					first = &frame;
				if (!frame.File.empty() && !IsRuntimeFrame(frame))
					return frame;
			}
			return first ? std::optional<ScriptCodeLocation>(*first) : std::nullopt;
		}

	}

	std::optional<ScriptFault> ScriptModule::GetFault() const
	{
		if (!m_Fault)
			return std::nullopt;
		ScriptFault fault = *m_Fault;
		if (m_FaultSymbols && m_FaultSymbols->Done.load(std::memory_order_acquire))
		{
			fault.Stack = m_FaultSymbols->Stack;
			fault.Location = ChooseFaultLocation(fault.Stack, FileSystem::ToUTF8(m_LoadedPath.filename()));
			fault.Symbolized = true;
		}
		return fault;
	}

	void ScriptModule::RecordFault(const ScriptCallSite& site, const CrashInfo& crash)
	{
		ScriptFault fault;
		fault.ModuleName = m_Name;
		fault.ClassName = site.Class ? site.Class->Name : std::string();
		fault.Method = site.Method ? site.Method : "";
		fault.Entity = site.Entity;
		if (site.EntityScene && site.Entity.IsValid())
		{
			if (const Entity entity = site.EntityScene->GetEntityByUUID(site.Entity))
				fault.EntityName = entity.GetName();
		}
		fault.Description = crash.Description;

		// A module that crashes while it loads is reported by Load, which refuses it.
		if (m_Ready)
		{
			std::string location = fault.ClassName.empty() ? fault.Method : fmt::format("{}.{}", fault.ClassName, fault.Method);
			if (fault.Entity.IsValid())
				location += fmt::format(" on entity '{}' ({})", fault.EntityName, fault.Entity.ToString());
			ST_CORE_ERROR("Script module '{}' crashed in {}: {}. The module is disabled until it is reloaded.", m_Name, location, fault.Description);
		}

		if (m_Fault)
			return;

		// Where it happened, as far as the loader tells now (the module is still loaded): the module and the offset of every
		// frame. The module's own frames are then symbolized from its debug information on a job (DbgHelp reads its PDB).
		const std::string moduleFile = FileSystem::ToUTF8(m_LoadedPath.filename());
		std::vector<Symbolizer::Frame> moduleFrames;
		std::vector<size_t> moduleFrameIndices;
		for (size_t index = 0; index < crash.Stack.size(); index++)
		{
			const Symbolizer::Frame described = Symbolizer::Describe(crash.Stack[index]);
			ScriptCodeLocation location;
			location.Address = crash.Stack[index];
			location.Module = FileSystem::ToUTF8(described.ModulePath.filename());
			location.ModuleOffset = described.ModuleBase != 0 && location.Address >= described.ModuleBase ? location.Address - described.ModuleBase : 0;
			location.Function = described.Function;
			if (IsSameFile(described.ModulePath, m_LoadedPath))
			{
				location.Module = moduleFile;
				// Return addresses point after their call: the call itself is the instruction before.
				Symbolizer::Frame frame = described;
				frame.Address = index == 0 ? location.Address : location.Address - 1;
				// The module as built (a hot-reload copy may be gone by the time the job reads it), with its PDB beside it.
				frame.ModulePath = m_SourcePath;
				moduleFrames.push_back(std::move(frame));
				moduleFrameIndices.push_back(index);
			}
			fault.Stack.push_back(std::move(location));
		}
		fault.Location = ChooseFaultLocation(fault.Stack, moduleFile);

		Ref<FaultSymbols> symbols = CreateRef<FaultSymbols>();
		symbols->Stack = fault.Stack;
		m_FaultSymbols = symbols;
		m_Fault = std::move(fault);
		if (moduleFrames.empty())
		{
			symbols->Done.store(true, std::memory_order_release);
			return;
		}
		std::vector<std::filesystem::path> searchDirectories = { m_SourcePath.parent_path() };
		JobSystem::SubmitIO([symbols, frames = std::move(moduleFrames), indices = std::move(moduleFrameIndices), directories = std::move(searchDirectories)]() mutable
		{
			Symbolizer::Resolve(frames, directories);
			// Each frame of the module comes after the calls the compiler inlined at its address, innermost first, so the
			// stack starts with the line that ran (in an optimized build too) rather than the call of the function holding it.
			// GetFault reads the stack only once Done is set.
			std::vector<ScriptCodeLocation> stack;
			stack.reserve(symbols->Stack.size());
			size_t nextFrame = 0;
			for (size_t index = 0; index < symbols->Stack.size(); index++)
			{
				ScriptCodeLocation location = symbols->Stack[index];
				if (nextFrame < indices.size() && indices[nextFrame] == index)
				{
					const Symbolizer::Frame& frame = frames[nextFrame++];
					for (const Symbolizer::InlinedCall& call : frame.Inlined)
					{
						ScriptCodeLocation inlined = location;
						inlined.Function = call.Function;
						inlined.File = call.File;
						inlined.Line = call.Line;
						inlined.Inlined = true;
						stack.push_back(std::move(inlined));
					}
					if (!frame.Function.empty())
						location.Function = frame.Function;
					location.File = frame.File;
					location.Line = frame.Line;
				}
				stack.push_back(std::move(location));
			}
			symbols->Stack = std::move(stack);
			symbols->Done.store(true, std::memory_order_release);
		});
	}

	const ScriptModule::ClassFunctions* ScriptModule::GetFunctions(const ScriptCallSite& site) const
	{
		if (!site.Class || site.Class->Index >= m_Functions.size() || &m_Classes[site.Class->Index] != site.Class)
		{
			ST_CORE_ASSERT(false, "Script call site refers to a class of another module");
			return nullptr;
		}
		return &m_Functions[site.Class->Index];
	}

	ScriptCallResult ScriptModule::CreateInstance(const ScriptCallSite& site, StrataScriptContext* context, StrataScriptInstance* outInstance)
	{
		*outInstance = nullptr;
		const ClassFunctions* functions = GetFunctions(site);
		if (!functions)
			return ScriptCallResult::Rejected;

		StrataScriptInstance instance = nullptr;
		const auto create = functions->Create;
		const uint64_t entity = static_cast<uint64_t>(site.Entity);
		const ScriptCallResult result = Call(site, [&]() { return create(context, entity, &instance); });
		if (result == ScriptCallResult::Ok && !instance)
			return ScriptCallResult::Rejected;
		if (result == ScriptCallResult::Ok)
			*outInstance = instance;
		return result;
	}

	ScriptCallResult ScriptModule::DestroyInstance(const ScriptCallSite& site, StrataScriptInstance instance)
	{
		const ClassFunctions* functions = GetFunctions(site);
		if (!functions || !instance)
			return ScriptCallResult::Rejected;
		const auto destroy = functions->Destroy;
		return Call(site, [&]() { return destroy(instance); });
	}

	ScriptCallResult ScriptModule::GetField(const ScriptCallSite& site, StrataScriptInstance instance, uint32_t fieldIndex, PropertyValue& outValue)
	{
		const ClassFunctions* functions = GetFunctions(site);
		if (!functions || !instance || fieldIndex >= site.Class->Fields.size())
			return ScriptCallResult::Rejected;

		const auto getField = functions->GetField;
		const PropertyType type = site.Class->Fields[fieldIndex].Type;
		std::optional<PropertyValue> result;
		const ScriptCallResult callResult = Call(site, [&]()
		{
			StrataScriptValue value = {};
			const uint32_t status = getField(instance, fieldIndex, &value);
			if (status != StrataScriptResult_Ok)
				return status;
			// Copying a string out of module memory may fault; only a complete copy reaches `result`.
			std::optional<PropertyValue> converted = ScriptValueToFieldValue(value, type);
			result = std::move(converted);
			return status;
		});
		if (callResult != ScriptCallResult::Ok)
			return callResult;
		if (!result)
			return ScriptCallResult::Rejected;
		outValue = std::move(*result);
		return ScriptCallResult::Ok;
	}

	ScriptCallResult ScriptModule::SetField(const ScriptCallSite& site, StrataScriptInstance instance, uint32_t fieldIndex, const PropertyValue& value)
	{
		const ClassFunctions* functions = GetFunctions(site);
		if (!functions || !instance || fieldIndex >= site.Class->Fields.size())
			return ScriptCallResult::Rejected;

		const PropertyType type = site.Class->Fields[fieldIndex].Type;
		if (value.index() != GetPropertyValueIndex(type))
			return ScriptCallResult::Rejected;

		const StrataScriptValue scriptValue = FieldValueToScriptValue(value, type);
		const auto setField = functions->SetField;
		return Call(site, [&]() { return setField(instance, fieldIndex, &scriptValue); });
	}

	ScriptCallResult ScriptModule::InvokeCallback(const ScriptCallSite& site, StrataScriptInstance instance, ScriptCallback callback, float argument)
	{
		const ClassFunctions* functions = GetFunctions(site);
		if (!functions || !instance)
			return ScriptCallResult::Rejected;

		switch (callback)
		{
			case ScriptCallback::OnCreate:
			{
				const auto function = functions->OnCreate;
				return function ? Call(site, [&]() { return function(instance); }) : ScriptCallResult::Unavailable;
			}
			case ScriptCallback::OnUpdate:
			{
				const auto function = functions->OnUpdate;
				return function ? Call(site, [&]() { return function(instance, argument); }) : ScriptCallResult::Unavailable;
			}
			case ScriptCallback::OnFixedUpdate:
			{
				const auto function = functions->OnFixedUpdate;
				return function ? Call(site, [&]() { return function(instance, argument); }) : ScriptCallResult::Unavailable;
			}
			case ScriptCallback::OnLateUpdate:
			{
				const auto function = functions->OnLateUpdate;
				return function ? Call(site, [&]() { return function(instance, argument); }) : ScriptCallResult::Unavailable;
			}
			case ScriptCallback::OnDestroy:
			{
				const auto function = functions->OnDestroy;
				return function ? Call(site, [&]() { return function(instance); }) : ScriptCallResult::Unavailable;
			}
			case ScriptCallback::OnReload:
			{
				const auto function = functions->OnReload;
				return function ? Call(site, [&]() { return function(instance); }) : ScriptCallResult::Unavailable;
			}
			case ScriptCallback::OnCollisionEnter:
			case ScriptCallback::OnCollisionExit:
			case ScriptCallback::OnTriggerEnter:
			case ScriptCallback::OnTriggerExit:
				return ScriptCallResult::Rejected; // They take a contact (InvokeContactCallback)
			case ScriptCallback::OnAnimationEvent:
				return ScriptCallResult::Rejected; // It takes the event's name (InvokeAnimationEventCallback)
			case ScriptCallback::OnUIClick:
			case ScriptCallback::OnUIValueChanged:
			case ScriptCallback::OnUIFocusChanged:
			case ScriptCallback::OnUISubmit:
				return ScriptCallResult::Rejected; // They take the widget (InvokeUIEventCallback)
			case ScriptCallback::OnJointBreak:
				return ScriptCallResult::Rejected; // It takes the break (InvokeJointBreakCallback)
		}
		return ScriptCallResult::Rejected;
	}

	ScriptCallResult ScriptModule::InvokeContactCallback(const ScriptCallSite& site, StrataScriptInstance instance, ScriptCallback callback,
		const StrataScriptCollision& contact)
	{
		const ClassFunctions* functions = GetFunctions(site);
		if (!functions || !instance)
			return ScriptCallResult::Rejected;

		decltype(ClassFunctions::OnCollisionEnter) function = nullptr;
		switch (callback)
		{
			case ScriptCallback::OnCollisionEnter: function = functions->OnCollisionEnter; break;
			case ScriptCallback::OnCollisionExit:  function = functions->OnCollisionExit; break;
			case ScriptCallback::OnTriggerEnter:   function = functions->OnTriggerEnter; break;
			case ScriptCallback::OnTriggerExit:    function = functions->OnTriggerExit; break;
			case ScriptCallback::OnCreate:
			case ScriptCallback::OnUpdate:
			case ScriptCallback::OnFixedUpdate:
			case ScriptCallback::OnLateUpdate:
			case ScriptCallback::OnDestroy:
			case ScriptCallback::OnReload:
			case ScriptCallback::OnAnimationEvent:
			case ScriptCallback::OnUIClick:
			case ScriptCallback::OnUIValueChanged:
			case ScriptCallback::OnUIFocusChanged:
			case ScriptCallback::OnUISubmit:
			case ScriptCallback::OnJointBreak:
				return ScriptCallResult::Rejected; // Not contact callbacks (InvokeCallback, InvokeAnimationEventCallback, InvokeUIEventCallback,
				                                   // InvokeJointBreakCallback)
		}
		return function ? Call(site, [&]() { return function(instance, &contact); }) : ScriptCallResult::Unavailable;
	}

	ScriptCallResult ScriptModule::InvokeAnimationEventCallback(const ScriptCallSite& site, StrataScriptInstance instance, std::string_view name)
	{
		const ClassFunctions* functions = GetFunctions(site);
		if (!functions || !instance)
			return ScriptCallResult::Rejected;
		const auto function = functions->OnAnimationEvent;
		if (!function)
			return ScriptCallResult::Unavailable;
		const StrataScriptString text = { name.data(), name.size() };
		return Call(site, [&]() { return function(instance, text); });
	}

	ScriptCallResult ScriptModule::InvokeUIEventCallback(const ScriptCallSite& site, StrataScriptInstance instance, ScriptCallback callback, uint64_t widget,
		float value, bool focused)
	{
		const ClassFunctions* functions = GetFunctions(site);
		if (!functions || !instance)
			return ScriptCallResult::Rejected;
		switch (callback)
		{
			case ScriptCallback::OnUIClick:
			{
				const auto function = functions->OnUIClick;
				return function ? Call(site, [&]() { return function(instance, widget); }) : ScriptCallResult::Unavailable;
			}
			case ScriptCallback::OnUIValueChanged:
			{
				const auto function = functions->OnUIValueChanged;
				return function ? Call(site, [&]() { return function(instance, widget, value); }) : ScriptCallResult::Unavailable;
			}
			case ScriptCallback::OnUIFocusChanged:
			{
				const auto function = functions->OnUIFocusChanged;
				return function ? Call(site, [&]() { return function(instance, widget, focused); }) : ScriptCallResult::Unavailable;
			}
			case ScriptCallback::OnUISubmit:
			{
				const auto function = functions->OnUISubmit;
				return function ? Call(site, [&]() { return function(instance, widget); }) : ScriptCallResult::Unavailable;
			}
			case ScriptCallback::OnCreate:
			case ScriptCallback::OnUpdate:
			case ScriptCallback::OnFixedUpdate:
			case ScriptCallback::OnLateUpdate:
			case ScriptCallback::OnDestroy:
			case ScriptCallback::OnReload:
			case ScriptCallback::OnCollisionEnter:
			case ScriptCallback::OnCollisionExit:
			case ScriptCallback::OnTriggerEnter:
			case ScriptCallback::OnTriggerExit:
			case ScriptCallback::OnAnimationEvent:
			case ScriptCallback::OnJointBreak:
				return ScriptCallResult::Rejected; // Not UI callbacks
		}
		return ScriptCallResult::Rejected;
	}

	ScriptCallResult ScriptModule::InvokeJointBreakCallback(const ScriptCallSite& site, StrataScriptInstance instance, const StrataScriptJointBreak& jointBreak)
	{
		const ClassFunctions* functions = GetFunctions(site);
		if (!functions || !instance)
			return ScriptCallResult::Rejected;
		const auto function = functions->OnJointBreak;
		return function ? Call(site, [&]() { return function(instance, &jointBreak); }) : ScriptCallResult::Unavailable;
	}

	bool ScriptModule::ReadModuleDescription(std::string& outName, std::vector<ScriptClassInfo>& outClasses, std::vector<ClassFunctions>& outFunctions,
		std::string& outError) const
	{
		const StrataScriptModuleAPI& api = m_API;
		if (api.StructSize < c_RequiredModuleAPISize || api.ABIVersion != ST_SCRIPT_ABI_VERSION)
		{
			outError = "the module description does not match this ABI version";
			return false;
		}
		// The name is optional (the file name stands in for it).
		if (!ReadScriptString(api.Name, outName) || outName.size() > c_MaxScriptNameSize)
		{
			outError = "the module has an invalid name";
			return false;
		}
		if (api.ClassCount > c_MaxScriptClasses || (api.ClassCount > 0 && !api.Classes))
		{
			outError = fmt::format("invalid class list ({} classes)", api.ClassCount);
			return false;
		}

		std::unordered_set<std::string> classNames;
		for (uint32_t classIndex = 0; classIndex < api.ClassCount; classIndex++)
		{
			const StrataScriptClassDesc* descriptor = api.Classes[classIndex];
			if (!descriptor || descriptor->StructSize < c_RequiredClassDescSize)
			{
				outError = fmt::format("class {} has an invalid descriptor", classIndex);
				return false;
			}

			ScriptClassInfo& info = outClasses.emplace_back();
			info.Index = classIndex;
			if (!ReadName(descriptor->Name, info.Name))
			{
				outError = fmt::format("class {} has an invalid name", classIndex);
				return false;
			}
			if (!classNames.insert(info.Name).second)
			{
				outError = fmt::format("class '{}' is registered twice", info.Name);
				return false;
			}
			// The functions are copied now: the descriptor is never read again, so later calls cannot be redirected by (or
			// fault on) module memory read outside the guard.
			ClassFunctions functions;
			functions.Create = descriptor->Create;
			functions.Destroy = descriptor->Destroy;
			functions.GetField = descriptor->GetField;
			functions.SetField = descriptor->SetField;
			functions.OnCreate = descriptor->OnCreate;
			functions.OnUpdate = descriptor->OnUpdate;
			functions.OnFixedUpdate = descriptor->OnFixedUpdate;
			functions.OnLateUpdate = descriptor->OnLateUpdate;
			functions.OnDestroy = descriptor->OnDestroy;
			functions.OnReload = descriptor->OnReload;
			// Callbacks appended to the descriptor exist only when the module's descriptor is large enough to hold them.
			if (ST_SCRIPT_HAS_MEMBER(StrataScriptClassDesc, descriptor, OnCollisionEnter))
				functions.OnCollisionEnter = descriptor->OnCollisionEnter;
			if (ST_SCRIPT_HAS_MEMBER(StrataScriptClassDesc, descriptor, OnCollisionExit))
				functions.OnCollisionExit = descriptor->OnCollisionExit;
			if (ST_SCRIPT_HAS_MEMBER(StrataScriptClassDesc, descriptor, OnTriggerEnter))
				functions.OnTriggerEnter = descriptor->OnTriggerEnter;
			if (ST_SCRIPT_HAS_MEMBER(StrataScriptClassDesc, descriptor, OnTriggerExit))
				functions.OnTriggerExit = descriptor->OnTriggerExit;
			if (ST_SCRIPT_HAS_MEMBER(StrataScriptClassDesc, descriptor, OnAnimationEvent))
				functions.OnAnimationEvent = descriptor->OnAnimationEvent;
			if (ST_SCRIPT_HAS_MEMBER(StrataScriptClassDesc, descriptor, OnUIClick))
				functions.OnUIClick = descriptor->OnUIClick;
			if (ST_SCRIPT_HAS_MEMBER(StrataScriptClassDesc, descriptor, OnUIValueChanged))
				functions.OnUIValueChanged = descriptor->OnUIValueChanged;
			if (ST_SCRIPT_HAS_MEMBER(StrataScriptClassDesc, descriptor, OnUIFocusChanged))
				functions.OnUIFocusChanged = descriptor->OnUIFocusChanged;
			if (ST_SCRIPT_HAS_MEMBER(StrataScriptClassDesc, descriptor, OnUISubmit))
				functions.OnUISubmit = descriptor->OnUISubmit;
			if (ST_SCRIPT_HAS_MEMBER(StrataScriptClassDesc, descriptor, OnJointBreak))
				functions.OnJointBreak = descriptor->OnJointBreak;
			if (!functions.Create || !functions.Destroy || !functions.GetField || !functions.SetField)
			{
				outError = fmt::format("class '{}' lacks its lifetime or field functions", info.Name);
				return false;
			}

			const std::pair<ScriptCallback, bool> callbacks[] = {
				{ ScriptCallback::OnCreate, functions.OnCreate != nullptr },
				{ ScriptCallback::OnUpdate, functions.OnUpdate != nullptr },
				{ ScriptCallback::OnFixedUpdate, functions.OnFixedUpdate != nullptr },
				{ ScriptCallback::OnLateUpdate, functions.OnLateUpdate != nullptr },
				{ ScriptCallback::OnDestroy, functions.OnDestroy != nullptr },
				{ ScriptCallback::OnReload, functions.OnReload != nullptr },
				{ ScriptCallback::OnCollisionEnter, functions.OnCollisionEnter != nullptr },
				{ ScriptCallback::OnCollisionExit, functions.OnCollisionExit != nullptr },
				{ ScriptCallback::OnTriggerEnter, functions.OnTriggerEnter != nullptr },
				{ ScriptCallback::OnTriggerExit, functions.OnTriggerExit != nullptr },
				{ ScriptCallback::OnAnimationEvent, functions.OnAnimationEvent != nullptr },
				{ ScriptCallback::OnUIClick, functions.OnUIClick != nullptr },
				{ ScriptCallback::OnUIValueChanged, functions.OnUIValueChanged != nullptr },
				{ ScriptCallback::OnUIFocusChanged, functions.OnUIFocusChanged != nullptr },
				{ ScriptCallback::OnUISubmit, functions.OnUISubmit != nullptr },
				{ ScriptCallback::OnJointBreak, functions.OnJointBreak != nullptr }
			};
			for (const auto& [callback, implemented] : callbacks)
			{
				if (implemented)
					info.Callbacks |= 1u << static_cast<uint32_t>(callback);
			}

			if (descriptor->FieldCount > c_MaxScriptFields || (descriptor->FieldCount > 0 && !descriptor->Fields))
			{
				outError = fmt::format("class '{}' has an invalid field list", info.Name);
				return false;
			}

			std::unordered_set<std::string> fieldNames;
			for (uint32_t fieldIndex = 0; fieldIndex < descriptor->FieldCount; fieldIndex++)
			{
				const StrataScriptFieldDesc* fieldDescriptor = descriptor->Fields[fieldIndex];
				if (!fieldDescriptor || fieldDescriptor->StructSize < c_RequiredFieldDescSize)
				{
					outError = fmt::format("field {} of class '{}' has an invalid descriptor", fieldIndex, info.Name);
					return false;
				}

				ScriptFieldInfo& field = info.Fields.emplace_back();
				if (!ReadName(fieldDescriptor->Name, field.Name))
				{
					outError = fmt::format("field {} of class '{}' has an invalid name", fieldIndex, info.Name);
					return false;
				}
				if (!fieldNames.insert(field.Name).second)
				{
					outError = fmt::format("class '{}' declares field '{}' twice", info.Name, field.Name);
					return false;
				}

				const std::optional<PropertyType> type = ScriptFieldTypeToPropertyType(fieldDescriptor->Type);
				if (!type)
				{
					outError = fmt::format("field '{}.{}' has an unsupported type ({})", info.Name, field.Name, fieldDescriptor->Type);
					return false;
				}
				field.Type = *type;

				std::optional<PropertyValue> defaultValue = ScriptValueToFieldValue(fieldDescriptor->DefaultValue, field.Type);
				if (!defaultValue)
				{
					outError = fmt::format("field '{}.{}' has a default value of the wrong type", info.Name, field.Name);
					return false;
				}
				field.DefaultValue = std::move(*defaultValue);
			}

			outFunctions.push_back(functions);
		}
		return true;
	}

	void ScriptModule::ReportException(std::string_view message)
	{
		t_PendingException.assign(message.data(), message.size());
	}

	const ScriptCallSite* ScriptModule::GetCurrentCall()
	{
		return t_CurrentCall;
	}

}
