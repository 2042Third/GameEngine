#include "Scripting/ScriptTestUtils.h"

#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Platform.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scripting/ScriptModule.h"
#include "Strata/Scripting/ScriptingComponents.h"

namespace Strata::Tests
{

	std::filesystem::path GetTestScriptModule(std::string_view fileName)
	{
		return Platform::GetExecutableDirectory() / FileSystem::FromUTF8(fileName);
	}

	void WriteOutdatedModule(const std::filesystem::path& module)
	{
		REQUIRE(FileSystem::CreateDirectories(module.parent_path()));
		REQUIRE(FileSystem::Copy(GetTestScriptModule(STRATA_TEST_SCRIPTS_API), module));
		std::error_code error;
		std::filesystem::last_write_time(module, std::filesystem::file_time_type::clock::now() - std::chrono::hours(1), error);
		REQUIRE_FALSE(error);
	}

	ScopedScriptEngine::ScopedScriptEngine()
		: m_Engine(CreateRef<ScriptEngine>()), m_Previous(ScriptEngine::GetActive())
	{
		ScriptEngine::SetActive(m_Engine);
	}

	ScopedScriptEngine::ScopedScriptEngine(const std::filesystem::path& module, bool enableHotReload)
		: ScopedScriptEngine()
	{
		m_Engine->SetHotReloadEnabled(enableHotReload);
		std::string error;
		REQUIRE_MESSAGE(m_Engine->LoadModule(module, &error), error);
	}

	ScopedScriptEngine::~ScopedScriptEngine()
	{
		ScriptEngine::SetActive(m_Previous);
	}

	LiveInstanceCounter::LiveInstanceCounter(const ScriptEngine& engine)
	{
		REQUIRE(engine.GetModule());
		// Loading the file the module runs from returns the engine's library itself (with another reference).
		REQUIRE_MESSAGE(m_Library.Load(engine.GetModule()->GetLoadedPath()), m_Library.GetLastError());
		m_GetCount = m_Library.GetFunction<int64_t (*)()>("StrataTestScripts_GetLiveInstanceCount");
		REQUIRE(m_GetCount);
	}

	int64_t LiveInstanceCounter::Get() const
	{
		return m_GetCount();
	}

	ScriptSystem& GetScriptSystem(Scene& scene)
	{
		ScriptSystem* system = scene.GetSystem<ScriptSystem>();
		REQUIRE(system != nullptr);
		return *system;
	}

	ScriptEntry& AddScriptEntry(Entity entity, const std::string& className)
	{
		ScriptComponent& component = entity.HasComponent<ScriptComponent>() ? entity.GetComponent<ScriptComponent>() : entity.AddComponent<ScriptComponent>();
		ScriptEntry& entry = component.Scripts.emplace_back();
		entry.ClassName = className;
		return entry;
	}

	void AddFieldOverride(ScriptEntry& entry, const std::string& name, PropertyType type, PropertyValue value)
	{
		entry.Fields.push_back(ScriptFieldValue { name, type, std::move(value) });
	}

	Entity CreateLogEntity(Scene& scene)
	{
		Entity log = scene.CreateEntity("Log");
		log.AddComponent<TextComponent>().Text.clear();
		return log;
	}

	std::string GetLog(Scene& scene)
	{
		const Entity log = scene.FindEntityByName("Log");
		REQUIRE(log.IsValid());
		return log.GetComponent<TextComponent>().Text;
	}

	void ClearLog(Scene& scene)
	{
		Entity log = scene.FindEntityByName("Log");
		REQUIRE(log.IsValid());
		log.GetComponent<TextComponent>().Text.clear();
	}

	void CheckScriptChecks(const ScriptSystem& system, Entity entity, std::string_view className, int32_t minimumChecks)
	{
		const std::string failure = GetField<std::string>(system, entity, className, "Failure");
		const int32_t checks = GetField<int32_t>(system, entity, className, "Checks");
		INFO("Script ", std::string(className), " failed check: ", failure);
		CHECK(failure.empty());
		CHECK(checks >= minimumChecks);
	}

	void RunFrames(Scene& scene, int frames, float deltaTime)
	{
		for (int frame = 0; frame < frames; frame++)
			scene.OnUpdateRuntime(deltaTime);
	}

}
