#pragma once

#include "Strata/Core/Base.h"
#include "Strata/Core/CrashGuard.h"
#include "Strata/Core/DynamicLibrary.h"
#include "Strata/Core/UUID.h"
#include "Strata/Reflection/Property.h"
#include "Strata/Scripting/ScriptTypes.h"

#include "StrataScript/ScriptABI.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class Scene;
	class ScriptModuleCopyDirectory;
	class ScriptWatchdog;

	// How ScriptModule::Load loads the module's library.
	enum class ScriptModuleLoadMode : uint8_t
	{
		// From the file itself (shipped games). A file that is already loaded, or whose library crashed while it loaded or
		// unloaded earlier in this process (see ScriptModule), is loaded from a copy instead.
		InPlace,
		// From a private copy, so the build can replace the file while the module runs (hot reload).
		Copy
	};

	enum class ScriptCallResult : uint8_t
	{
		Ok,
		Exception,  // The script threw (message in GetLastExceptionMessage); the module itself is fine
		Rejected,   // The module rejected the call, e.g. a field value of the wrong type
		Faulted,    // Script code crashed during the call; the module is now faulted
		Unavailable // Nothing was called: the module is faulted or the class does not implement the callback
	};

	// Identifies a call into script code for diagnostics (fault reports, warnings, the watchdog).
	struct ScriptCallSite
	{
		const ScriptClassInfo* Class = nullptr; // Null for module-level calls
		const char* Method = "";
		UUID Entity = UUID::Null();
		const Scene* EntityScene = nullptr;     // Resolves the entity's name in reports
	};

	struct ScriptModuleLoadError
	{
		std::string Message;
		bool Retryable = false; // The file was missing or busy (e.g. still being written); trying again later may work
	};

	// One loaded script module (engine-internal; see ScriptEngine). It runs from its file, or from a private copy of it
	// (ScriptModuleLoadMode) so the build can overwrite the original while the copy is in use. Copies live in a directory
	// only the user can modify (Platform::GetUserRuntimeDirectory), one per process, and are removed on unload.
	//
	// Every call into module code - including loading and unloading the library - runs under CrashGuard. A crash marks
	// the module faulted: it is never called again, its instances are abandoned (their memory is leaked) and only the
	// library itself is unloaded, also guarded. A crash the guard catches in the library's static initializers or
	// destructors (the Windows loader contains those itself) happened inside the platform's loader, which may keep the
	// half-initialized or half-destroyed library: the file is then only loaded from copies for the rest of the process,
	// and an error recommends a restart. Main thread only.
	class ScriptModule
	{
	public:
		static Scope<ScriptModule> Load(const std::filesystem::path& path, ScriptModuleLoadMode mode, ScriptWatchdog* watchdog,
			ScriptModuleLoadError* outError = nullptr);
		~ScriptModule();

		ScriptModule(const ScriptModule&) = delete;
		ScriptModule& operator=(const ScriptModule&) = delete;

		const std::filesystem::path& GetSourcePath() const { return m_SourcePath; }
		// The file the library was loaded from: the source file, or the private copy.
		const std::filesystem::path& GetLoadedPath() const { return m_LoadedPath; }
		bool IsLoadedFromCopy() const { return m_CopyDirectory != nullptr; }
		const std::string& GetName() const { return m_Name; }

		const std::vector<ScriptClassInfo>& GetClasses() const { return m_Classes; }
		const ScriptClassInfo* FindClass(std::string_view name) const;

		bool IsFaulted() const { return m_Fault.has_value(); }
		// The crash, with its location and stack once symbolization (a job started at the fault) finished: until then
		// Location may hold only the module and its offset, and Symbolized is false.
		std::optional<ScriptFault> GetFault() const;
		// Message of the most recent call that returned ScriptCallResult::Exception.
		const std::string& GetLastExceptionMessage() const { return m_LastException; }

		void SetWatchdog(ScriptWatchdog* watchdog) { m_Watchdog = watchdog; }

		// Calls into script code. site.Class selects the class; site.Method is filled in by these functions when empty.
		ScriptCallResult CreateInstance(const ScriptCallSite& site, StrataScriptContext* context, StrataScriptInstance* outInstance);
		ScriptCallResult DestroyInstance(const ScriptCallSite& site, StrataScriptInstance instance);
		ScriptCallResult GetField(const ScriptCallSite& site, StrataScriptInstance instance, uint32_t fieldIndex, PropertyValue& outValue);
		ScriptCallResult SetField(const ScriptCallSite& site, StrataScriptInstance instance, uint32_t fieldIndex, const PropertyValue& value);
		// `argument` is the delta time of the update callbacks (ignored by the others). Contact callbacks are rejected here.
		ScriptCallResult InvokeCallback(const ScriptCallSite& site, StrataScriptInstance instance, ScriptCallback callback, float argument);
		// The contact callbacks (OnCollisionEnter/Exit, OnTriggerEnter/Exit) with the contact they report.
		ScriptCallResult InvokeContactCallback(const ScriptCallSite& site, StrataScriptInstance instance, ScriptCallback callback, const StrataScriptCollision& contact);
		// OnAnimationEvent with the event's name (engine memory the module reads during the call).
		ScriptCallResult InvokeAnimationEventCallback(const ScriptCallSite& site, StrataScriptInstance instance, std::string_view name);
		// The game UI's callbacks (OnUIClick, OnUIValueChanged, OnUIFocusChanged, OnUISubmit) with the widget's id, the value
		// (OnUIValueChanged) and whether it gained the focus (OnUIFocusChanged).
		ScriptCallResult InvokeUIEventCallback(const ScriptCallSite& site, StrataScriptInstance instance, ScriptCallback callback, uint64_t widget,
			float value, bool focused);
		// OnJointBreak with the break it reports.
		ScriptCallResult InvokeJointBreakCallback(const ScriptCallSite& site, StrataScriptInstance instance, const StrataScriptJointBreak& jointBreak);

		// Script host API support: the exception message a module reports for its current call, and the innermost call
		// into script code running on this thread (null outside script code).
		static void ReportException(std::string_view message);
		static const ScriptCallSite* GetCurrentCall();
	private:
		ScriptModule() = default;

		// Loads the library under the crash guard (loading runs the module's static initializers); see DynamicLibrary::Load
		// for `dependencyDirectory`. On failure `outError` is the complete message.
		bool LoadLibraryGuarded(const std::filesystem::path& path, const std::filesystem::path& dependencyDirectory, const std::string& displayPath,
			std::string& outError);
		// The functions of a script class, copied out of the module's descriptor while the description is read (guarded):
		// calls never read module memory outside the guard.
		struct ClassFunctions
		{
			decltype(StrataScriptClassDesc::Create) Create = nullptr;
			decltype(StrataScriptClassDesc::Destroy) Destroy = nullptr;
			decltype(StrataScriptClassDesc::GetField) GetField = nullptr;
			decltype(StrataScriptClassDesc::SetField) SetField = nullptr;
			decltype(StrataScriptClassDesc::OnCreate) OnCreate = nullptr;
			decltype(StrataScriptClassDesc::OnUpdate) OnUpdate = nullptr;
			decltype(StrataScriptClassDesc::OnFixedUpdate) OnFixedUpdate = nullptr;
			decltype(StrataScriptClassDesc::OnLateUpdate) OnLateUpdate = nullptr;
			decltype(StrataScriptClassDesc::OnDestroy) OnDestroy = nullptr;
			decltype(StrataScriptClassDesc::OnReload) OnReload = nullptr;
			// Appended to the descriptor later: null when the module's descriptor is too small to hold them.
			decltype(StrataScriptClassDesc::OnCollisionEnter) OnCollisionEnter = nullptr;
			decltype(StrataScriptClassDesc::OnCollisionExit) OnCollisionExit = nullptr;
			decltype(StrataScriptClassDesc::OnTriggerEnter) OnTriggerEnter = nullptr;
			decltype(StrataScriptClassDesc::OnTriggerExit) OnTriggerExit = nullptr;
			decltype(StrataScriptClassDesc::OnAnimationEvent) OnAnimationEvent = nullptr;
			decltype(StrataScriptClassDesc::OnUIClick) OnUIClick = nullptr;
			decltype(StrataScriptClassDesc::OnUIValueChanged) OnUIValueChanged = nullptr;
			decltype(StrataScriptClassDesc::OnUIFocusChanged) OnUIFocusChanged = nullptr;
			decltype(StrataScriptClassDesc::OnUISubmit) OnUISubmit = nullptr;
			decltype(StrataScriptClassDesc::OnJointBreak) OnJointBreak = nullptr;
		};

		template<typename Function>
		ScriptCallResult Call(const ScriptCallSite& site, Function&& function);
		void RecordFault(const ScriptCallSite& site, const CrashInfo& crash);
		const ClassFunctions* GetFunctions(const ScriptCallSite& site) const;
		// Validates the module description and builds the class metadata. Reads module memory: call guarded.
		bool ReadModuleDescription(std::string& outName, std::vector<ScriptClassInfo>& outClasses, std::vector<ClassFunctions>& outFunctions,
			std::string& outError) const;
	private:
		std::filesystem::path m_SourcePath;
		std::filesystem::path m_LoadedPath;
		Ref<ScriptModuleCopyDirectory> m_CopyDirectory; // Holds the copy the module runs from (null when it runs in place)
		std::string m_Name;
		DynamicLibrary m_Library;
		StrataScriptModuleAPI m_API = {};
		bool m_Initialized = false; // StrataScript_Load succeeded; Unload is due
		bool m_Ready = false;       // Validated and in use (crashes before that are reported as load failures)
		std::vector<ScriptClassInfo> m_Classes;
		std::vector<ClassFunctions> m_Functions; // Per class index
		std::optional<ScriptFault> m_Fault;
		// The symbolization of m_Fault's stack, shared with its job (see GetFault).
		struct FaultSymbols;
		Ref<FaultSymbols> m_FaultSymbols;
		std::string m_LastException;
		ScriptWatchdog* m_Watchdog = nullptr;
	};

}
