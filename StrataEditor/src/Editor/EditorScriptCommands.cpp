#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/ExternalEditor.h"
#include "Editor/PlayerStrafe.h"
#include "Editor/ScriptEdit.h"
#include "Editor/ScriptProject.h"
#include "Editor/ScriptSources.h"

#include <Strata/Animation/AnimationController.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scripting/ScriptSystem.h>
#include <Strata/Scripting/ScriptingComponents.h>

#include <algorithm>
#include <limits>
#include <vector>

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		std::string JoinNames(const std::vector<std::string>& names)
		{
			std::string joined;
			for (const std::string& name : names)
				joined += (joined.empty() ? "" : ", ") + name;
			return joined;
		}

		nlohmann::json DescribeCodeLocation(const ScriptCodeLocation& location)
		{
			return {
				{ "file", location.File },
				{ "line", location.Line },
				{ "function", location.Function },
				{ "module", location.Module },
				{ "moduleOffset", fmt::format("0x{:X}", location.ModuleOffset) },
				{ "inlined", location.Inlined },
				{ "text", DescribeScriptCodeLocation(location) } };
		}

		nlohmann::json DescribeFault(const std::optional<ScriptFault>& fault)
		{
			if (!fault)
				return nullptr;
			nlohmann::json stack = nlohmann::json::array();
			for (const ScriptCodeLocation& frame : fault->Stack)
				stack.push_back(DescribeCodeLocation(frame));
			return {
				{ "module", fault->ModuleName },
				{ "class", fault->ClassName },
				{ "method", fault->Method },
				{ "entity", fault->Entity.IsValid() ? UUIDToJson(fault->Entity) : nlohmann::json(nullptr) },
				{ "entityName", fault->EntityName },
				{ "description", fault->Description },
				{ "location", fault->Location ? DescribeCodeLocation(*fault->Location) : nlohmann::json(nullptr) },
				{ "stack", std::move(stack) },
				{ "symbolized", fault->Symbolized } };
		}

		nlohmann::json DescribeDiagnostic(const ScriptDiagnostic& diagnostic)
		{
			return {
				{ "file", diagnostic.File },
				{ "line", diagnostic.Line },
				{ "column", diagnostic.Column },
				{ "severity", diagnostic.Severity },
				{ "code", diagnostic.Code },
				{ "message", diagnostic.Message } };
		}

		// What script builds say before a toolchain is found on this machine (ScriptBuildSettings::FindToolchain).
		constexpr const char* c_ToolchainNotDetected = "not detected yet: the first script build looks for one on this machine";

		nlohmann::json DescribeToolchain(const ScriptBuildSettings& settings)
		{
			// An installed editor's settings name the tools of the machine that made the package until a build has found this
			// machine's: those paths are not reported, they exist nowhere here.
			if (settings.FindToolchain)
			{
				return {
					{ "detected", false },
					{ "state", c_ToolchainNotDetected },
					{ "cmake", nullptr },
					{ "generator", nullptr },
					{ "platform", nullptr },
					{ "toolset", nullptr },
					{ "generatorInstance", nullptr },
					{ "cxxCompiler", nullptr },
					{ "makeProgram", nullptr },
					{ "configuration", settings.Configuration },
					{ "engineDirectory", FileSystem::ToUTF8(settings.EngineDirectory) } };
			}
			return {
				{ "detected", true },
				{ "cmake", FileSystem::ToUTF8(settings.CMake) },
				{ "generator", settings.Generator },
				{ "platform", settings.Platform },
				{ "toolset", settings.Toolset },
				{ "generatorInstance", settings.GeneratorInstance },
				{ "cxxCompiler", FileSystem::ToUTF8(settings.CXXCompiler) },
				{ "makeProgram", FileSystem::ToUTF8(settings.MakeProgram) },
				{ "configuration", settings.Configuration },
				{ "engineDirectory", FileSystem::ToUTF8(settings.EngineDirectory) } };
		}

		nlohmann::json DescribeBuild(const ScriptBuildResult& result, const ScriptBuildLoad& load)
		{
			nlohmann::json diagnostics = nlohmann::json::array();
			size_t errors = 0;
			size_t warnings = 0;
			for (const ScriptDiagnostic& diagnostic : result.Diagnostics)
			{
				diagnostics.push_back(DescribeDiagnostic(diagnostic));
				(diagnostic.Severity == "error" ? errors : warnings)++;
			}
			const bool loadKnown = load.BuildID == result.ID;
			return {
				{ "build", result.ID },
				{ "success", result.Success },
				{ "cancelled", result.Cancelled },
				{ "error", result.Error },
				{ "seconds", result.Seconds },
				{ "configured", result.Configured },
				{ "buildDirectory", FileSystem::ToUTF8(result.BuildDirectory) },
				{ "module", FileSystem::ToUTF8(result.Module) },
				{ "moduleChanged", result.ModuleChanged },
				{ "loaded", loadKnown && load.Loaded },
				{ "reloaded", loadKnown && load.Reloaded },
				{ "loadError", loadKnown ? load.Error : std::string() },
				{ "errorCount", errors },
				{ "warningCount", warnings },
				{ "diagnostics", std::move(diagnostics) },
				{ "toolchain", DescribeToolchain(result.Settings) },
				{ "log", result.LogTail } };
		}

		nlohmann::json DescribeScripts(EditorContext& context)
		{
			const Ref<Project>& project = context.GetProject();
			const Ref<ScriptEngine>& engine = context.GetScriptEngine();
			const ScriptBuilder& builder = context.GetScriptBuilder();

			nlohmann::json classes = nlohmann::json::array();
			if (engine)
			{
				for (const ScriptClassInfo& info : engine->GetClasses())
					classes.push_back(ScriptEdit::DescribeClass(info));
			}
			const ScriptBuildResult& last = builder.GetLastResult();
			nlohmann::json status = {
				{ "project", project != nullptr },
				{ "loaded", engine && engine->IsModuleLoaded() },
				{ "module", engine && engine->IsModuleLoaded() ? nlohmann::json(FileSystem::ToUTF8(engine->GetModulePath())) : nlohmann::json(nullptr) },
				{ "moduleName", engine ? engine->GetModuleName() : std::string() },
				{ "loadCount", engine ? engine->GetLoadCount() : 0 },
				{ "hotReload", engine && engine->IsHotReloadEnabled() },
				{ "classes", std::move(classes) },
				{ "fault", engine ? DescribeFault(engine->GetFault()) : nlohmann::json(nullptr) },
				{ "lastFault", DescribeFault(context.GetLastScriptFault()) },
				{ "build", {
					{ "running", builder.IsRunning() },
					{ "phase", ScriptBuildPhaseToString(builder.GetPhase()) },
					{ "current", builder.IsRunning() ? nlohmann::json(builder.GetCurrentID()) : nlohmann::json(nullptr) },
					{ "seconds", builder.GetElapsedSeconds() },
					{ "last", last.ID != 0 ? DescribeBuild(last, context.GetLastScriptBuildLoad()) : nlohmann::json(nullptr) } } } };
			if (project)
			{
				status["sourceDirectory"] = FileSystem::ToUTF8(project->GetScriptSourceDirectory());
				status["projectModule"] = FileSystem::ToUTF8(project->GetScriptModulePath());
				status["projectModuleBuilt"] = FileSystem::IsRegularFile(project->GetScriptModulePath());
				status["scenesUseScripts"] = context.DoScenesUseScripts();
				const std::optional<std::string> playBuild = context.GetPlayBuildReason();
				status["playBuildsFirst"] = playBuild ? nlohmann::json(*playBuild) : nlohmann::json(nullptr);
			}
			// The toolchain the next build uses. An installed editor's are only preferences until its first build found one on
			// this machine (ScriptBuildSettings::FindToolchain): "found" (0.9.0's name of "detected") is false until then.
			const ScriptBuildSettings& toolchain = context.GetScriptBuildSettings();
			status["toolchain"] = DescribeToolchain(toolchain);
			status["toolchain"]["found"] = !toolchain.FindToolchain;
			status["toolchain"]["searchesThisMachine"] = context.GetScriptBuildPreferences().FindToolchain;
			status["toolchain"]["description"] = toolchain.FindToolchain ? std::string() : builder.GetFoundToolchainDescription();
			const ExternalEditorLauncher& editor = context.GetExternalEditor();
			status["externalEditor"] = { { "command", editor.GetCommand() }, { "source", ExternalEditorSourceToString(editor.GetSource()) } };
			return status;
		}

		// The class of the loaded module, or the failure telling the agent what to do: without a module the editor's state
		// is the problem (Failed), an unknown class is a mistake in the request (InvalidParameters).
		const ScriptClassInfo* RequireClass(EditorContext& context, const std::string& className, EditorCommandResult& outFailure)
		{
			const Ref<ScriptEngine>& engine = context.GetScriptEngine();
			if (!engine || !engine->IsModuleLoaded())
			{
				outFailure = EditorCommandResult::Fail(
					"No script module is loaded, so script classes and fields cannot be checked: build the project's scripts first (script.build)");
				return nullptr;
			}
			if (const ScriptClassInfo* info = engine->FindClass(className))
				return info;
			std::string classes;
			for (const ScriptClassInfo& info : engine->GetClasses())
				classes += (classes.empty() ? "" : ", ") + info.Name;
			outFailure = EditorCommandResult::InvalidParameters(
				fmt::format("The script module has no class '{}' (classes: {})", className, classes.empty() ? std::string("none") : classes));
			return nullptr;
		}

		// The fields of one attached script: the live instance's values while it runs, else the stored overrides over the class
		// defaults. Without a loaded module the class is unknown, so only the stored overrides can be reported.
		nlohmann::json DescribeScriptEntry(const EditorContext& context, Entity entity, const ScriptEntry& entry, const ScriptSystem* system)
		{
			const Ref<ScriptEngine>& engine = context.GetScriptEngine();
			const ScriptClassInfo* info = engine && engine->IsModuleLoaded() ? engine->FindClass(entry.ClassName) : nullptr;
			const bool live = system && system->HasInstance(entity, entry.ClassName);
			nlohmann::json fields = nlohmann::json::object();
			if (info)
			{
				for (const ScriptFieldInfo& field : info->Fields)
				{
					std::optional<PropertyValue> value = live ? system->GetFieldValue(entity, entry.ClassName, field.Name) : std::nullopt;
					if (!value)
					{
						const ScriptFieldValue* stored = entry.FindField(field.Name);
						value = stored && stored->Type == field.Type ? stored->Value : field.DefaultValue;
					}
					fields[field.Name] = ScriptEdit::FieldValueToJson(*value, field.Type);
				}
			}
			else
			{
				for (const ScriptFieldValue& stored : entry.Fields)
					fields[stored.Name] = ScriptEdit::FieldValueToJson(stored.Value, stored.Type);
			}
			return { { "class", entry.ClassName }, { "live", live }, { "known", info != nullptr }, { "fields", std::move(fields) } };
		}

		// Ends a script edit: while playing the change applied to the running copy, which play.stop discards. Changing the live
		// scripts is what such an edit is for (trying a value in the running game), so no warning says so; the journal marks it
		// an edit of the running copy, which replays leave out.
		EditorCommandResult FinishScriptEdit(EditorContext& context, nlohmann::json value)
		{
			EditorCommandResult result = EditorCommandResult::Ok(std::move(value));
			result.RunningCopy = context.IsPlaying();
			return result;
		}

		nlohmann::json DescribeEntry(const ScriptEntry& entry)
		{
			nlohmann::json fields = nlohmann::json::object();
			for (const ScriptFieldValue& field : entry.Fields)
				fields[field.Name] = ScriptEdit::FieldValueToJson(field.Value, field.Type);
			return { { "class", entry.ClassName }, { "fields", std::move(fields) } };
		}

	}

	void RegisterScriptCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "script.status",
			"The project's scripts: the loaded module (path, load count, hot reload), its classes with their fields (name, type, default) and "
			"implemented callbacks, the current crash fault and the last one that stopped play mode, the running and last build (with "
			"compiler diagnostics and the toolchain it used), and the toolchain the next build uses (an installed editor finds one on this "
			"machine at its first build: until then toolchain.detected is false and its tools are null, \"not detected yet\"; toolchain.found "
			"is the same as detected, kept for older clients).",
			ObjectSchema({}),
			[](EditorContext& context, const nlohmann::json&)
			{
				return EditorCommandResult::Ok(DescribeScripts(context));
			}, EditorCommandKind::Query, EditorCommandResults::Session });

		registry.Register({ "script.list",
			"Lists the project's script sources, the files the script build compiles: the code and CMake files of its script directory "
			"(folders starting with '.' and build trees left out), sorted by path, each with the script classes it registers "
			"(ST_SCRIPT_CLASS) and its size. Use it to find the file that holds a class before changing it (script.open opens one in the "
			"person's code editor). Returns sourceDirectory, files [{path (relative to the script directory), projectPath (relative to the "
			"project), classes, bytes}] and truncated (more files than listed, or the folder could not be listed completely).",
			ObjectSchema({}),
			[](EditorContext& context, const nlohmann::json&)
			{
				if (!context.HasProject())
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				const Project& project = *context.GetProject();
				const std::filesystem::path directory = project.GetScriptSourceDirectory();
				const ScriptSourceListing listing = ListScriptSources(directory);
				nlohmann::json files = nlohmann::json::array();
				for (const ScriptSourceFile& file : listing.Files)
				{
					files.push_back({ { "path", file.Path },
						{ "projectPath", FileSystem::ToUTF8((directory / FileSystem::FromUTF8(file.Path)).lexically_relative(project.GetProjectDirectory())) },
						{ "classes", file.Classes }, { "bytes", file.Size } });
				}
				return EditorCommandResult::Ok({ { "sourceDirectory", FileSystem::ToUTF8(directory) }, { "files", std::move(files) },
					{ "truncated", listing.Truncated } });
			}, EditorCommandKind::Query });

		registry.Register({ "script.get",
			"The field values of the scripts attached to an entity. While the game plays they are the live instances' values (game state kept "
			"in fields, e.g. a score, as it is now; live: true); otherwise the values the scene stores (overrides, else the class defaults). "
			"known: false means the loaded module has no such class, so only stored overrides are listed. Optionally one class.",
			ObjectSchema({ { "entity", EntitySchema("Entity") }, { "class", StringSchema("Only this script class (default: every script of the entity)") } },
				{ "entity" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				Entity entity = arguments.GetEntity(scene, "entity");
				const std::string className = arguments.GetString("class", "");
				if (!arguments.IsValid())
					return arguments.Fail();
				const ScriptComponent* component = entity.TryGetComponent<ScriptComponent>();
				if (!className.empty() && (!component || !component->FindScript(className)))
					return EditorCommandResult::InvalidParameters(fmt::format("'{}' has no script {}", entity.GetName(), className));

				const ScriptSystem* system = scene.IsRunning() ? scene.GetSystem<ScriptSystem>() : nullptr;
				nlohmann::json scripts = nlohmann::json::array();
				if (component)
				{
					for (const ScriptEntry& entry : component->Scripts)
					{
						if (className.empty() || entry.ClassName == className)
							scripts.push_back(DescribeScriptEntry(context, entity, entry, system));
					}
				}
				return EditorCommandResult::Ok({ { "entity", UUIDToJson(entity.GetUUID()) }, { "scripts", std::move(scripts) } });
			}, EditorCommandKind::Query });

		registry.Register(MayDefer({ "script.build",
			"Builds the project's scripts (the CMakeLists.txt in its Scripts directory) with the engine's compiler and configuration, then loads "
			"the module, or hot-reloads it when it changed (playing scenes keep their script state and get OnReload). One build runs at a time; "
			"a second request fails while one runs. Fails with the first compiler errors; the result and script.status list all diagnostics "
			"(file, line, message) and the end of the build log.",
			ObjectSchema({ { "wait", BoolSchema("Return when the build finished, with its result (default true); false returns at once (poll script.status)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const bool wait = arguments.GetBool("wait", true);
				if (!arguments.IsValid())
					return arguments.Fail();
				std::string error;
				if (!context.BuildScripts(&error))
					return EditorCommandResult::Fail(error);
				const uint64_t id = context.GetScriptBuilder().GetCurrentID();
				if (!wait)
					return EditorCommandResult::Ok({ { "build", id }, { "running", true } });

				return EditorCommandResult::Defer([id](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					const ScriptBuilder& builder = context.GetScriptBuilder();
					if (builder.IsRunning() && builder.GetCurrentID() == id)
						return std::nullopt;
					const ScriptBuildResult& result = builder.GetLastResult();
					if (result.ID != id)
						return EditorCommandResult::Fail(fmt::format("The result of script build {} is no longer available (see script.status)", id));
					// The build's own notification told the person how it ended (EditorContext::OnScriptBuildFinished).
					const ScriptBuildLoad& load = context.GetLastScriptBuildLoad();
					EditorCommandResult failed;
					if (!result.Success)
						failed = EditorCommandResult::Fail(result.Error, result.Cancelled ? EditorCommandError::Cancelled : EditorCommandError::Failed);
					else if (load.BuildID == id && !load.Loaded)
						failed = EditorCommandResult::Fail(fmt::format("The scripts were built, but the module could not be loaded: {}", load.Error));
					else
						return EditorCommandResult::Ok(DescribeBuild(result, load));
					failed.Announced = true;
					return failed;
				});
			} }));

		registry.Register({ "script.reload",
			"Loads the script module's file again (hot reload: playing scenes keep their script state and get OnReload), or the project's built "
			"module when none is loaded. Also clears a crash fault.",
			ObjectSchema({}),
			[](EditorContext& context, const nlohmann::json&)
			{
				std::string error;
				if (!context.ReloadScripts(&error))
					return EditorCommandResult::Fail(error);
				const Ref<ScriptEngine>& engine = context.GetScriptEngine();
				return EditorCommandResult::Ok({ { "module", FileSystem::ToUTF8(engine->GetModulePath()) }, { "loadCount", engine->GetLoadCount() },
					{ "classes", engine->GetClasses().size() } });
			} });

		registry.Register({ "script.load",
			"Loads a script module file instead of the project's built one (e.g. a module built outside the editor). Playing scenes switch to it "
			"like on a hot reload. The project's own module is loaded again by script.build.",
			ObjectSchema({ { "path", StringSchema("Module file (.dll/.so/.dylib): absolute, or relative to the project directory") } }, { "path" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const std::string pathText = arguments.GetString("path");
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!context.HasProject())
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				std::filesystem::path path = FileSystem::FromUTF8(pathText);
				if (path.is_relative())
					path = context.GetProject()->GetProjectDirectory() / path;
				if (!FileSystem::IsRegularFile(path))
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'path': no file '{}'", FileSystem::ToUTF8(path)));
				std::string error;
				if (!context.LoadScriptModule(path, &error))
					return EditorCommandResult::Fail(error);
				const Ref<ScriptEngine>& engine = context.GetScriptEngine();
				return EditorCommandResult::Ok({ { "module", FileSystem::ToUTF8(engine->GetModulePath()) }, { "loadCount", engine->GetLoadCount() },
					{ "classes", engine->GetClasses().size() } });
			} });

		registry.Register({ "script.init",
			"Creates the project's script build if it is missing: the CMakeLists.txt in its Scripts directory (new projects have it already), "
			"the CMakePresets.json IDEs read (the engine's toolchain and STRATA_ENGINE_DIR, for IntelliSense; rewritten when Strata wrote it and "
			"the toolchain changed) and, with example, an example script (Spinner.cpp). Other existing files are kept. Returns the files written.",
			ObjectSchema({ { "example", BoolSchema("Also write the example script (default false)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const bool example = arguments.GetBool("example", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!context.HasProject())
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				std::vector<std::filesystem::path> created;
				std::string error;
				if (!CreateScriptProjectFiles(*context.GetProject(), example, &created, &error, &context.GetScriptBuildSettings()))
					return EditorCommandResult::Fail(error);
				nlohmann::json files = nlohmann::json::array();
				for (const std::filesystem::path& file : created)
					files.push_back(FileSystem::ToUTF8(file));
				return EditorCommandResult::Ok({ { "sourceDirectory", FileSystem::ToUTF8(context.GetProject()->GetScriptSourceDirectory()) }, { "created", std::move(files) } });
			} });

		registry.Register({ "script.create",
			"Writes a new script class into the project's script directory: a .cpp with the class (deriving from Script), its "
			"ST_SCRIPT_CLASS registration and, with the behaviour template (default), OnCreate, OnUpdate and an example field (Speed) or the "
			"fields given. The class name must be a C++ identifier that neither the project's scripts nor the SDK declare. Creates the "
			"script build first when the project has none (script.init). Build it with script.build before attaching it (script.add accepts "
			"classes of the loaded module only); afterwards play.start rebuilds sources that changed. Returns the file written (absolute and "
			"relative to the project) and the class.",
			ObjectSchema({
				{ "class", StringSchema("The class name, a C++ identifier, e.g. PlayerController") },
				{ "path", StringSchema("Where to write it, relative to the script directory and ending in .cpp (default: <class>.cpp); folders are "
					"created") },
				{ "template", { { "type", "string" }, { "enum", { "behaviour", "empty" } }, { "description", "behaviour (default): OnCreate, OnUpdate and "
					"fields; empty: only the class and its registration" } } },
				{ "fields", AnyObjectSchema(fmt::format("Fields to declare, by name, with their type: {} (case does not matter), e.g. "
					"{{\"Speed\": \"float\", \"Target\": \"entity\"}}", JoinNames(GetScriptFieldTypeNames()))) },
				{ "open", BoolSchema("Also open the new file in the external editor (default false)") } }, { "class" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const std::string className = arguments.GetString("class");
				const std::string pathText = arguments.GetString("path", "");
				const std::string templateName = arguments.GetString("template", "behaviour");
				const nlohmann::json* fieldsJson = arguments.FindObject("fields");
				const bool open = arguments.GetBool("open", false);
				if (arguments.IsValid() && templateName != "behaviour" && templateName != "empty")
					arguments.SetError(fmt::format("Parameter 'template' must be behaviour or empty, not '{}'", templateName));
				std::vector<ScriptFieldDeclaration> fields;
				const std::vector<std::string> typeNames = GetScriptFieldTypeNames();
				if (arguments.IsValid() && fieldsJson)
				{
					// Named references rather than a structured binding, which Apple Clang 15's lambdas cannot capture.
					for (const auto& item : fieldsJson->items())
					{
						const std::string& name = item.key();
						const nlohmann::json& type = item.value();
						const bool knownType = type.is_string() && std::any_of(typeNames.begin(), typeNames.end(),
							[&type](const std::string& known) { return StringUtils::EqualsIgnoreCase(known, type.get<std::string>()); });
						if (!IsValidScriptIdentifier(name))
							arguments.SetError(fmt::format("Field '{}' is not a C++ identifier", name));
						else if (!knownType)
							arguments.SetError(fmt::format("Field '{}' needs a type: {}", name, JoinNames(typeNames)));
						else if (std::any_of(fields.begin(), fields.end(), [&name](const ScriptFieldDeclaration& field) { return StringUtils::EqualsIgnoreCase(field.Name, name); }))
							arguments.SetError(fmt::format("Field '{}' is declared twice", name));
						else if (name == className)
							arguments.SetError(fmt::format("Field '{}' has the class's name", name));
						if (!arguments.IsValid())
							break;
						fields.push_back({ name, type.get<std::string>() });
					}
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!context.HasProject())
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				const Project& project = *context.GetProject();

				// The file: inside the script directory, a new .cpp.
				const std::filesystem::path scripts = project.GetScriptSourceDirectory();
				const std::filesystem::path relative = FileSystem::FromUTF8(pathText.empty() ? className + ".cpp" : pathText).lexically_normal();
				if (relative.is_absolute() || relative.has_root_name() || relative.empty() || *relative.begin() == ".." || relative.extension() != ".cpp")
				{
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'path' must be a relative path inside the script directory ending in "
						".cpp, not '{}'", pathText));
				}
				if (std::optional<std::string> problem = ValidateNewScriptClass(project, context.GetScriptBuildSettings().EngineDirectory, className))
					return EditorCommandResult::InvalidParameters(*problem);
				const std::filesystem::path file = scripts / relative;
				if (FileSystem::Exists(file))
					return EditorCommandResult::Fail(fmt::format("'{}' exists already; choose another path", FileSystem::ToUTF8(file)));

				// A project without a script build gets one, so that the new class builds.
				std::vector<std::filesystem::path> created;
				std::string error;
				if (!CreateScriptProjectFiles(project, false, &created, &error, &context.GetScriptBuildSettings()))
					return EditorCommandResult::Fail(error);
				const ScriptTemplate scriptTemplate = templateName == "empty" ? ScriptTemplate::Empty : ScriptTemplate::Behaviour;
				if (!FileSystem::CreateDirectories(file.parent_path()) || !FileSystem::WriteText(file, MakeScriptSource(className, scriptTemplate, fields)))
					return EditorCommandResult::Fail(fmt::format("Cannot write '{}'", FileSystem::ToUTF8(file)));
				ST_INFO("Created the script class {} in '{}'", className, FileSystem::ToUTF8(file));

				nlohmann::json result = { { "class", className }, { "file", FileSystem::ToUTF8(file) },
					{ "relativePath", FileSystem::ToUTF8(file.lexically_relative(project.GetProjectDirectory())) }, { "template", templateName } };
				nlohmann::json written = nlohmann::json::array();
				for (const std::filesystem::path& path : created)
					written.push_back(FileSystem::ToUTF8(path));
				result["createdBuildFiles"] = std::move(written);
				if (open)
				{
					std::string how;
					if (!context.OpenScriptSource(file, 1, 1, &how, &error))
						result["openError"] = error;
					else
						result["openedWith"] = how;
				}
				return EditorCommandResult::Ok(std::move(result));
			} });

		registry.Register({ "script.open",
			"Opens a script source in the person's code editor at a line (e.g. a compiler diagnostic or a crash location from script.status): "
			"the external editor command (script.setExternalEditor, or STRATA_EXTERNAL_EDITOR), else the system's default application for the "
			"file. Without file, the project's script directory opens. Only code, CMake and text files of the project or the engine. Returns "
			"what opened it.",
			ObjectSchema({
				{ "file", StringSchema("The file: relative to the project directory, or absolute (as diagnostics name them)") },
				{ "line", IntegerSchema("The line (default: the first)", 1, std::numeric_limits<int32_t>::max()) },
				{ "column", IntegerSchema("The column (default: the first)", 1, std::numeric_limits<int32_t>::max()) } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const std::string file = arguments.GetString("file", "");
				const int64_t line = arguments.GetInt("line", 1, 1, std::numeric_limits<int32_t>::max());
				const int64_t column = arguments.GetInt("column", 1, 1, std::numeric_limits<int32_t>::max());
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!context.HasProject())
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				std::string how;
				std::string error;
				if (!context.OpenScriptSource(FileSystem::FromUTF8(file), static_cast<uint32_t>(line), static_cast<uint32_t>(column), &how, &error))
					return EditorCommandResult::Fail(error);
				return EditorCommandResult::Ok({ { "file", file }, { "line", line }, { "column", column }, { "openedWith", how } });
			}, EditorCommandKind::Session });

		registry.Register({ "script.strafe",
			"What the game's player needs so that it moves to the side and back without turning, and clips that step there show (animgraph.useClip): a "
			"script that turns it by something else than its way, here while the input action Gameplay/Aim is held. Looks at the scripts on the "
			"character of the edited scene that plays the controller, and on what is above it. Returns strafes (a script of it reads the action), "
			"file (relative to the project; null when none was found), class and line (where the script turns the character), canUpdate (the file is "
			"the Third-Person sample's player of an earlier release, unchanged: script.updatePlayer), hasAimMap and hasAimAction (inputActions.setAction "
			"adds it), controls (its bindings), reach (how fast the character may move aside without its feet sliding, metres per second, by the "
			"clips in the graph; null when it is not known) and lines (C++ for the end of the script's OnUpdate).",
			ObjectSchema({ { "controller", AssetSchema("The animation graph controller the character plays: handle or path. Default: the sample's player script") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				if (!context.HasProject())
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				const AssetHandle controller = arguments.Has("controller") ? ResolveAsset(context, arguments, "controller", AssetType::AnimationController) : UUID::Null();
				if (!arguments.IsValid())
					return arguments.Fail();
				if (controller.IsValid() && !AssetManager::LoadAssetSync<AnimationController>(controller))
					return EditorCommandResult::Fail(fmt::format("Loading the controller failed: {}", context.GetAssetManager()->GetAssetError(controller)));
				const PlayerStrafe strafe = PlayerStrafe::Find(context, controller);
				const bool found = !strafe.File.empty();
				return EditorCommandResult::Ok({ { "strafes", strafe.Strafes }, { "file", found ? nlohmann::json(strafe.File) : nlohmann::json(nullptr) },
					{ "class", found ? nlohmann::json(strafe.Class) : nlohmann::json(nullptr) }, { "line", strafe.Line }, { "canUpdate", strafe.CanUpdate },
					{ "hasAimMap", strafe.HasAimMap }, { "hasAimAction", strafe.HasAimAction }, { "controls", strafe.AimControls },
					{ "reach", strafe.Reach > 0.0f ? FloatToJson(strafe.Reach) : nlohmann::json(nullptr) }, { "lines", PlayerStrafe::c_Lines } });
			}, EditorCommandKind::Query });

		registry.Register({ "script.updatePlayer",
			"Gives a project made from the Third-Person sample before its player strafed the sample's player script of today (ThirdPersonPlayer.h and "
			".cpp) and the input action Gameplay/Aim (the right mouse button, the left trigger). Only when the files are, line endings aside, those a "
			"release came with (script.strafe: canUpdate); a script somebody changed is refused and stays. One undo step; the old files also go to "
			"the project's trash. play.start builds the scripts. Returns files (relative to the project).",
			ObjectSchema({}),
			[](EditorContext& context, const nlohmann::json&)
			{
				const std::string directory = context.HasProject() ? FileSystem::ToUTF8(context.GetProject()->GetScriptSourceDirectory().lexically_relative(context.GetProject()->GetProjectDirectory()))
					: std::string();
				std::string error;
				if (!PlayerStrafe::Update(context, &error))
					return EditorCommandResult::Fail(error);
				return EditorCommandResult::Ok({ { "files", { directory + "/ThirdPersonPlayer.h", directory + "/ThirdPersonPlayer.cpp" } } });
			} });

		registry.Register({ "script.setExternalEditor",
			"Sets the person's code editor, which script.open, the Problems panel and crash reports use: a command template such as "
			"\"code -g {file}:{line}:{column}\" or \"\\\"C:/Program Files/.../devenv.exe\\\" /Edit {file}\" (whitespace separates arguments, double "
			"quotes group them; {file}, {line}, {column} and {directory} are filled in; without {file} the file goes last). The program runs "
			"directly, never through a shell: a path, or a name found in PATH (VS Code's code launcher starts Code.exe), not a .cmd or .bat; a "
			"program that is not there is refused. An empty command goes back to the default application. Kept in the person's preferences "
			"(the Editor.ExternalEditor section of preferences.get, not the project); STRATA_EXTERNAL_EDITOR overrides it. Returns the command in use and the program the person's command "
			"starts (program).",
			ObjectSchema({ { "command", StringSchema("The command template, or empty for none") } }, { "command" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const std::string command = arguments.GetString("command");
				if (!arguments.IsValid())
					return arguments.Fail();
				// The program must be there (a path, or a name in PATH): a command that cannot start would fail every later open.
				std::optional<std::filesystem::path> program;
				if (!command.empty())
				{
					std::string problem;
					program = ExternalEditor::ResolveProgram(command, &problem);
					if (!program)
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'command': {}", problem));
				}
				std::string error;
				if (!context.GetExternalEditor().SetUserCommand(command, &error))
					return EditorCommandResult::Fail(error);
				const ExternalEditorLauncher& editor = context.GetExternalEditor();
				return EditorCommandResult::Ok({ { "command", editor.GetCommand() }, { "source", ExternalEditorSourceToString(editor.GetSource()) },
					{ "userCommand", editor.GetUserCommand() }, { "program", program ? nlohmann::json(FileSystem::ToUTF8(*program)) : nlohmann::json(nullptr) } });
			}, EditorCommandKind::Session });

		registry.Register({ "script.add",
			"Attaches a script class of the loaded module to an entity, optionally overriding fields (undoable; while playing it changes the "
			"running copy only and the script starts at once). Needs a loaded module (script.build) to check the class and field types.",
			ObjectSchema({
				{ "entity", EntitySchema("Entity") },
				{ "class", StringSchema("Script class name as registered with ST_SCRIPT_CLASS (see script.status)") },
				{ "fields", AnyObjectSchema("Field overrides by name, e.g. {\"Speed\": 2.5, \"Target\": \"<entity id>\", \"Prefab\": \"Prefabs/Bullet.stprefab\"}") } },
				{ "entity", "class" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				Entity entity = arguments.GetEntity(scene, "entity");
				const std::string className = arguments.GetString("class");
				const nlohmann::json* fieldsJson = arguments.FindObject("fields");
				if (!arguments.IsValid())
					return arguments.Fail();

				EditorCommandResult failure;
				const ScriptClassInfo* info = RequireClass(context, className, failure);
				if (!info)
					return failure;
				std::string error;
				std::vector<ScriptFieldValue> fields;
				if (fieldsJson)
				{
					for (const auto& [name, valueJson] : fieldsJson->items())
					{
						const ScriptFieldInfo* field = info->FindField(name);
						if (!field)
							return EditorCommandResult::InvalidParameters(fmt::format("{} has no field '{}' (see script.status)", info->Name, name));
						std::optional<PropertyValue> value = ScriptEdit::FieldValueFromJson(valueJson, *field, scene, &error);
						if (!value)
							return EditorCommandResult::InvalidParameters(error);
						fields.push_back(ScriptFieldValue { field->Name, field->Type, std::move(*value) });
					}
				}
				if (!ScriptEdit::AddScript(context, entity, *info, fields, &error))
					return EditorCommandResult::Fail(error);
				return FinishScriptEdit(context, { { "entity", UUIDToJson(entity.GetUUID()) }, { "script", DescribeEntry(*entity.GetComponent<ScriptComponent>().FindScript(info->Name)) } });
			} });

		registry.Register({ "script.remove",
			"Detaches a script from an entity by class name (undoable; while playing it changes the running copy only and the script gets "
			"OnDestroy). Works without a loaded module.",
			ObjectSchema({ { "entity", EntitySchema("Entity") }, { "class", StringSchema("Script class name") } }, { "entity", "class" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				Entity entity = arguments.GetEntity(scene, "entity");
				const std::string className = arguments.GetString("class");
				if (!arguments.IsValid())
					return arguments.Fail();
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(error);
				// The entity has no such script: a mistake in the request.
				if (!ScriptEdit::RemoveScript(context, entity, className, &error))
					return EditorCommandResult::InvalidParameters(error);
				return FinishScriptEdit(context, { { "entity", UUIDToJson(entity.GetUUID()) }, { "class", className } });
			} });

		registry.Register({ "script.setField",
			"Overrides one field of a script attached to an entity, or resets it to the class default with value null (undoable; while playing it "
			"changes the running copy and the live script at once). The value must fit the field's type (see script.status): bool, integer, "
			"number, [x, y] / [x, y, z] / [x, y, z, w] arrays, quaternions as [x, y, z, w] or Euler degrees [pitch, yaw, roll], text, an entity "
			"ID, or an asset handle or path. Needs a loaded module (script.build) to check the field.",
			ObjectSchema({
				{ "entity", EntitySchema("Entity") },
				{ "class", StringSchema("Script class name") },
				{ "field", StringSchema("Field name") },
				{ "value", { { "description", "New value, or null to use the class default" } } } },
				{ "entity", "class", "field", "value" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				Entity entity = arguments.GetEntity(scene, "entity");
				const std::string className = arguments.GetString("class");
				const std::string fieldName = arguments.GetString("field");
				// Null is a value here (it resets the field), so presence is checked directly.
				const auto valueIt = parameters.find("value");
				if (valueIt == parameters.end())
					arguments.SetError("Missing parameter 'value' (null resets the field to the class default)");
				if (!arguments.IsValid())
					return arguments.Fail();

				EditorCommandResult failure;
				const ScriptClassInfo* info = RequireClass(context, className, failure);
				if (!info)
					return failure;
				const ScriptFieldInfo* field = info->FindField(fieldName);
				if (!field)
					return EditorCommandResult::InvalidParameters(fmt::format("{} has no field '{}' (see script.status)", info->Name, fieldName));

				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(error);
				const nlohmann::json& valueJson = *valueIt;
				std::optional<PropertyValue> value;
				if (!valueJson.is_null())
				{
					value = ScriptEdit::FieldValueFromJson(valueJson, *field, scene, &error);
					if (!value)
						return EditorCommandResult::InvalidParameters(error);
				}
				// SetField merges consecutive edits of a field (for inspector drags); every command is an undo step of its own.
				context.GetUndoStack().BreakMerge();
				const bool set = ScriptEdit::SetField(context, entity, info->Name, *field, value, &error);
				context.GetUndoStack().BreakMerge();
				// The entity has no such script: a mistake in the request.
				if (!set)
					return EditorCommandResult::InvalidParameters(error);
				return FinishScriptEdit(context, { { "entity", UUIDToJson(entity.GetUUID()) }, { "script", DescribeEntry(*entity.GetComponent<ScriptComponent>().FindScript(info->Name)) } });
			} });
	}

}
