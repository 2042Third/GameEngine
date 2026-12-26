#include "stpch.h"
#include "Strata/Scripting/ScriptHostAPI.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/EngineServices.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/SaveFiles.h"
#include "Strata/Core/SettingsRegistry.h"
#include "Strata/Core/StringUtils.h"
#include "Strata/Input/Input.h"
#include "Strata/Input/InputActions.h"
#include "Strata/Math/Math.h"
#include "Strata/Reflection/ComponentRegistry.h"
#include "Strata/Reflection/PropertyJson.h"
#include "Strata/Scene/ComponentAccess.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Prefab.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/Scripting/ScriptEngine.h"
#include "Strata/Scripting/ScriptModule.h"
#include "Strata/Scripting/ScriptSystem.h"
#include "Strata/Scripting/ScriptValue.h"
#include "Strata/Scripting/ScriptingComponents.h"

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <exception>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		// Contexts are ScriptSystem pointers. Only the owner thread registers them, and host functions check the thread
		// before looking at the set, so the set itself is only ever touched by that thread.
		std::unordered_set<const void*> s_Contexts;
		std::atomic<std::thread::id> s_OwnerThread;

		// Problems without a scene to report them to (an invalid context) are logged once per message.
		void ReportGlobalProblem(const std::string& message)
		{
			static std::mutex s_Mutex;
			static std::unordered_set<std::string> s_Reported;
			std::scoped_lock<std::mutex> lock(s_Mutex);
			if (s_Reported.size() < 256 && s_Reported.insert(message).second)
				Log::GetScriptLogger()->error("{}", message);
		}

		// Resolves a context to its scene's script system, or null (logging why) if the call is not allowed: invalid or
		// stale context, wrong thread, no script call in progress, or a crashed module.
		ScriptSystem* ResolveContext(StrataScriptContext* context, const char* function)
		{
			if (!context)
			{
				ReportGlobalProblem(fmt::format("{}: scripts can only use the engine from within their callbacks (no scene context)", function));
				return nullptr;
			}
			if (std::this_thread::get_id() != s_OwnerThread.load())
			{
				ReportGlobalProblem(fmt::format("{}: scripts can only use the engine from the main thread", function));
				return nullptr;
			}
			if (!s_Contexts.count(context))
			{
				ReportGlobalProblem(fmt::format("{}: invalid or expired scene context", function));
				return nullptr;
			}
			if (!ScriptModule::GetCurrentCall())
			{
				ReportGlobalProblem(fmt::format("{}: scripts can only use the engine while the engine is calling them", function));
				return nullptr;
			}

			ScriptSystem* system = reinterpret_cast<ScriptSystem*>(context);
			ScriptEngine* engine = system->GetEngine();
			// A module that crashed may still be running code further up the stack; it gets nothing from the engine.
			if (!engine || !engine->GetModule() || engine->GetModule()->IsFaulted())
				return nullptr;
			return system;
		}

		// Runs a host function body. Exceptions (only possible from allocation failures or third-party code) must not
		// unwind into the module, so they are logged and the function returns its failure value.
		template<typename Result, typename Body>
		Result HostCall(const char* function, Result failure, Body&& body) noexcept
		{
			try
			{
				return body();
			}
			catch (const std::exception& exception)
			{
				ReportGlobalProblem(fmt::format("{}: internal error: {}", function, exception.what()));
			}
			catch (...)
			{
				ReportGlobalProblem(fmt::format("{}: internal error", function));
			}
			return failure;
		}

		template<typename Body>
		void HostCallVoid(const char* function, Body&& body) noexcept
		{
			HostCall<bool>(function, false, [&]()
			{
				body();
				return true;
			});
		}

		Entity FindEntity(ScriptSystem& system, StrataScriptEntityID id)
		{
			return id != 0 ? system.GetScene().GetEntityByUUID(UUID(id)) : Entity();
		}

		// The entity a script names, reporting when it does not exist.
		Entity RequireEntity(ScriptSystem& system, StrataScriptEntityID id, const char* function)
		{
			Entity entity = FindEntity(system, id);
			if (!entity)
				system.ReportProblem(function, id == 0 ? std::string("the entity is null") : fmt::format("entity {} does not exist", UUID(id).ToString()));
			return entity;
		}

		uint64_t CopyText(std::string_view text, char* buffer, uint64_t capacity)
		{
			if (buffer && capacity > 0)
				std::memcpy(buffer, text.data(), static_cast<size_t>(std::min<uint64_t>(capacity, text.size())));
			return text.size();
		}

		uint32_t CopyEntityIDs(const std::vector<Entity>& entities, StrataScriptEntityID* buffer, uint32_t capacity)
		{
			if (buffer)
			{
				const size_t count = std::min<size_t>(capacity, entities.size());
				for (size_t index = 0; index < count; index++)
					buffer[index] = static_cast<uint64_t>(entities[index].GetUUID());
			}
			return static_cast<uint32_t>(entities.size());
		}

		uint32_t CopyEntityIDs(const std::vector<UUID>& ids, StrataScriptEntityID* buffer, uint32_t capacity)
		{
			if (buffer)
			{
				const size_t count = std::min<size_t>(capacity, ids.size());
				for (size_t index = 0; index < count; index++)
					buffer[index] = static_cast<uint64_t>(ids[index]);
			}
			return static_cast<uint32_t>(ids.size());
		}

		const ComponentInfo* RequireComponentInfo(ScriptSystem& system, const StrataScriptString& component, const char* function)
		{
			const std::string_view name = ScriptStringView(component);
			const ComponentInfo* info = ComponentRegistry::Find(name);
			if (!info)
				system.ReportProblem(function, fmt::format("there is no component named '{}'", name));
			return info;
		}

		bool IsFinite(const float* values, size_t count)
		{
			for (size_t index = 0; index < count; index++)
			{
				if (!std::isfinite(values[index]))
					return false;
			}
			return true;
		}

		void WriteVector3(const glm::vec3& value, float out[3])
		{
			out[0] = value.x;
			out[1] = value.y;
			out[2] = value.z;
		}

		// Reads a vector a script passes, reporting a missing or non-finite one (`what` names it in the message).
		std::optional<glm::vec3> ReadVector3(ScriptSystem& system, const float* values, const char* what, const char* function)
		{
			if (!values)
			{
				system.ReportProblem(function, fmt::format("the {} pointer is null", what));
				return std::nullopt;
			}
			if (!IsFinite(values, 3))
			{
				system.ReportProblem(function, fmt::format("the {} must be finite", what));
				return std::nullopt;
			}
			return glm::vec3(values[0], values[1], values[2]);
		}

		// Reads a rotation (x, y, z, w) a script passes and normalizes it, reporting a missing, non-finite or zero one.
		std::optional<glm::quat> ReadRotation(ScriptSystem& system, const float* values, const char* function)
		{
			if (!values)
			{
				system.ReportProblem(function, "the rotation pointer is null");
				return std::nullopt;
			}
			const glm::quat value(values[3], values[0], values[1], values[2]);
			const float length = glm::length(value);
			if (!IsFinite(values, 4) || !(length > 1e-6f))
			{
				system.ReportProblem(function, "the rotation must be a finite, non-zero quaternion");
				return std::nullopt;
			}
			return value / length;
		}

		void WriteTransform(const glm::vec3& translation, const glm::quat& rotation, const glm::vec3& scale, StrataScriptTransform& out)
		{
			for (int index = 0; index < 3; index++)
			{
				out.Translation[index] = translation[index];
				out.Scale[index] = scale[index];
			}
			out.Rotation[0] = rotation.x;
			out.Rotation[1] = rotation.y;
			out.Rotation[2] = rotation.z;
			out.Rotation[3] = rotation.w;
		}

		// Validates the parts of a script-provided transform that will be written; normalizes the rotation.
		bool ReadTransform(ScriptSystem& system, const StrataScriptTransform& transform, uint32_t parts, glm::vec3& translation, glm::quat& rotation, glm::vec3& scale,
			const char* function)
		{
			if ((parts & StrataScriptTransformPart_Translation) && !IsFinite(transform.Translation, 3))
			{
				system.ReportProblem(function, "the translation must be finite");
				return false;
			}
			if ((parts & StrataScriptTransformPart_Scale) && !IsFinite(transform.Scale, 3))
			{
				system.ReportProblem(function, "the scale must be finite");
				return false;
			}
			if (parts & StrataScriptTransformPart_Rotation)
			{
				const std::optional<glm::quat> value = ReadRotation(system, transform.Rotation, function);
				if (!value)
					return false;
				rotation = *value;
			}
			if (parts & StrataScriptTransformPart_Translation)
				translation = glm::vec3(transform.Translation[0], transform.Translation[1], transform.Translation[2]);
			if (parts & StrataScriptTransformPart_Scale)
				scale = glm::vec3(transform.Scale[0], transform.Scale[1], transform.Scale[2]);
			return true;
		}

		AssetManagerBase* RequireAssetManager(ScriptSystem& system, const char* function)
		{
			AssetManagerBase* manager = AssetManager::GetActive().get();
			if (!manager)
				system.ReportProblem(function, "no asset manager is active");
			return manager;
		}

		////////////////////////////////////////////////////////////////////////////////
		// Diagnostics
		////////////////////////////////////////////////////////////////////////////////

		void HostLog(uint32_t level, StrataScriptString message)
		{
			HostCallVoid("Log", [&]()
			{
				const std::string_view text = ScriptStringView(message);
				const Ref<spdlog::logger>& logger = Log::GetScriptLogger();
				switch (level)
				{
					case StrataScriptLogLevel_Trace: logger->trace("{}", text); break;
					case StrataScriptLogLevel_Info:  logger->info("{}", text); break;
					case StrataScriptLogLevel_Warn:  logger->warn("{}", text); break;
					default:                         logger->error("{}", text); break;
				}
			});
		}

		void HostReportException(StrataScriptString message)
		{
			HostCallVoid("ReportException", [&]() { ScriptModule::ReportException(ScriptStringView(message)); });
		}

		////////////////////////////////////////////////////////////////////////////////
		// Time
		////////////////////////////////////////////////////////////////////////////////

		float HostGetDeltaTime(StrataScriptContext* context)
		{
			return HostCall("GetDeltaTime", 0.0f, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetDeltaTime");
				return system ? system->GetDeltaTime() : 0.0f;
			});
		}

		float HostGetFixedDeltaTime(StrataScriptContext* context)
		{
			return HostCall("GetFixedDeltaTime", 0.0f, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetFixedDeltaTime");
				if (!system)
					return 0.0f;
				return system->GetScene().GetFixedTimestep();
			});
		}

		double HostGetElapsedTime(StrataScriptContext* context)
		{
			return HostCall("GetElapsedTime", 0.0, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetElapsedTime");
				return system ? system->GetScene().GetTime() : 0.0;
			});
		}

		uint64_t HostGetFrameIndex(StrataScriptContext* context)
		{
			return HostCall("GetFrameIndex", uint64_t(0), [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetFrameIndex");
				return system ? system->GetScene().GetFrameIndex() : uint64_t(0);
			});
		}

		float HostGetTimeScale(StrataScriptContext* context)
		{
			return HostCall("GetTimeScale", 1.0f, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetTimeScale");
				return system ? system->GetScene().GetTimeScale() : 1.0f;
			});
		}

		void HostSetTimeScale(StrataScriptContext* context, float timeScale)
		{
			HostCallVoid("SetTimeScale", [&]()
			{
				ScriptSystem* system = ResolveContext(context, "SetTimeScale");
				if (!system)
					return;
				if (!std::isfinite(timeScale) || timeScale < 0.0f)
				{
					system->ReportProblem("SetTimeScale", fmt::format("the time scale must be a finite, non-negative number (got {})", timeScale));
					return;
				}
				system->GetScene().SetTimeScale(timeScale);
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Entities
		////////////////////////////////////////////////////////////////////////////////

		StrataScriptEntityID HostCreateEntity(StrataScriptContext* context, StrataScriptString name, StrataScriptEntityID parent)
		{
			return HostCall("CreateEntity", StrataScriptEntityID(0), [&]() -> StrataScriptEntityID
			{
				ScriptSystem* system = ResolveContext(context, "CreateEntity");
				if (!system)
					return 0;
				Entity parentEntity;
				if (parent != 0 && !(parentEntity = RequireEntity(*system, parent, "CreateEntity")))
					return 0;
				const Entity entity = system->GetScene().CreateChildEntity(parentEntity, std::string(ScriptStringView(name)));
				if (!entity)
				{
					system->ReportProblem("CreateEntity", fmt::format("the scene already holds the maximum of {} entities", Scene::c_MaxEntities));
					return 0;
				}
				return static_cast<uint64_t>(entity.GetUUID());
			});
		}

		void HostDestroyEntity(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			HostCallVoid("DestroyEntity", [&]()
			{
				ScriptSystem* system = ResolveContext(context, "DestroyEntity");
				if (!system)
					return;
				if (const Entity target = RequireEntity(*system, entity, "DestroyEntity"))
					system->DestroyEntity(target);
			});
		}

		bool HostIsEntityValid(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return HostCall("IsEntityValid", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "IsEntityValid");
				return system && FindEntity(*system, entity).IsValid();
			});
		}

		StrataScriptEntityID HostFindEntityByName(StrataScriptContext* context, StrataScriptString name)
		{
			return HostCall("FindEntityByName", StrataScriptEntityID(0), [&]() -> StrataScriptEntityID
			{
				ScriptSystem* system = ResolveContext(context, "FindEntityByName");
				if (!system)
					return 0;
				const Entity entity = system->GetScene().FindEntityByName(ScriptStringView(name));
				return entity ? static_cast<uint64_t>(entity.GetUUID()) : 0;
			});
		}

		uint32_t HostFindEntitiesByTag(StrataScriptContext* context, StrataScriptString tag, StrataScriptEntityID* outEntities, uint32_t capacity)
		{
			return HostCall("FindEntitiesByTag", uint32_t(0), [&]() -> uint32_t
			{
				ScriptSystem* system = ResolveContext(context, "FindEntitiesByTag");
				if (!system)
					return 0;
				return CopyEntityIDs(system->GetScene().FindEntitiesByTag(ScriptStringView(tag)), outEntities, capacity);
			});
		}

		uint64_t HostGetEntityName(StrataScriptContext* context, StrataScriptEntityID entity, char* buffer, uint64_t capacity)
		{
			return HostCall("GetEntityName", uint64_t(0), [&]() -> uint64_t
			{
				ScriptSystem* system = ResolveContext(context, "GetEntityName");
				const Entity target = system ? RequireEntity(*system, entity, "GetEntityName") : Entity();
				return target ? CopyText(target.GetName(), buffer, capacity) : 0;
			});
		}

		bool HostSetEntityName(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString name)
		{
			return HostCall("SetEntityName", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "SetEntityName");
				Entity target = system ? RequireEntity(*system, entity, "SetEntityName") : Entity();
				if (!target)
					return false;
				target.GetComponent<NameComponent>().Name = std::string(ScriptStringView(name));
				target.MarkModified<NameComponent>();
				return true;
			});
		}

		uint64_t HostGetEntityTag(StrataScriptContext* context, StrataScriptEntityID entity, char* buffer, uint64_t capacity)
		{
			return HostCall("GetEntityTag", uint64_t(0), [&]() -> uint64_t
			{
				ScriptSystem* system = ResolveContext(context, "GetEntityTag");
				const Entity target = system ? RequireEntity(*system, entity, "GetEntityTag") : Entity();
				const TagComponent* tag = target.TryGetComponent<TagComponent>();
				return tag ? CopyText(tag->Tag, buffer, capacity) : 0;
			});
		}

		bool HostSetEntityTag(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString tag)
		{
			return HostCall("SetEntityTag", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "SetEntityTag");
				Entity target = system ? RequireEntity(*system, entity, "SetEntityTag") : Entity();
				if (!target)
					return false;

				const std::string_view text = ScriptStringView(tag);
				if (text.empty())
				{
					if (target.HasComponent<TagComponent>())
						target.RemoveComponent<TagComponent>();
					return true;
				}
				if (TagComponent* existing = target.TryGetComponent<TagComponent>())
				{
					existing->Tag = std::string(text);
					target.MarkModified<TagComponent>();
				}
				else
				{
					target.AddComponent<TagComponent>(std::string(text));
				}
				return true;
			});
		}

		bool HostIsEntityActive(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return HostCall("IsEntityActive", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "IsEntityActive");
				const Entity target = system ? RequireEntity(*system, entity, "IsEntityActive") : Entity();
				return target && target.IsActive();
			});
		}

		bool HostIsEntityActiveInHierarchy(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return HostCall("IsEntityActiveInHierarchy", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "IsEntityActiveInHierarchy");
				const Entity target = system ? RequireEntity(*system, entity, "IsEntityActiveInHierarchy") : Entity();
				return target && system->GetScene().IsActiveInHierarchy(target);
			});
		}

		bool HostSetEntityActive(StrataScriptContext* context, StrataScriptEntityID entity, bool active)
		{
			return HostCall("SetEntityActive", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "SetEntityActive");
				Entity target = system ? RequireEntity(*system, entity, "SetEntityActive") : Entity();
				if (!target)
					return false;
				target.SetActive(active);
				return true;
			});
		}

		StrataScriptEntityID HostGetParent(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return HostCall("GetParent", StrataScriptEntityID(0), [&]() -> StrataScriptEntityID
			{
				ScriptSystem* system = ResolveContext(context, "GetParent");
				const Entity target = system ? RequireEntity(*system, entity, "GetParent") : Entity();
				const Entity parent = target.GetParent();
				return parent ? static_cast<uint64_t>(parent.GetUUID()) : 0;
			});
		}

		bool HostSetParent(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptEntityID parent, bool keepWorldTransform)
		{
			return HostCall("SetParent", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "SetParent");
				const Entity target = system ? RequireEntity(*system, entity, "SetParent") : Entity();
				if (!target)
					return false;
				Entity parentEntity;
				if (parent != 0 && !(parentEntity = RequireEntity(*system, parent, "SetParent")))
					return false;
				if (!system->GetScene().SetParent(target, parentEntity, keepWorldTransform))
				{
					system->ReportProblem("SetParent", fmt::format("'{}' cannot become a child of '{}' (that would create a cycle)", target.GetName(), parentEntity.GetName()));
					return false;
				}
				return true;
			});
		}

		uint32_t HostGetChildren(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptEntityID* outChildren, uint32_t capacity)
		{
			return HostCall("GetChildren", uint32_t(0), [&]() -> uint32_t
			{
				ScriptSystem* system = ResolveContext(context, "GetChildren");
				const Entity target = system ? RequireEntity(*system, entity, "GetChildren") : Entity();
				return target ? CopyEntityIDs(target.GetChildren(), outChildren, capacity) : 0;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Components
		////////////////////////////////////////////////////////////////////////////////

		bool HostHasComponent(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString component)
		{
			return HostCall("HasComponent", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "HasComponent");
				const Entity target = system ? RequireEntity(*system, entity, "HasComponent") : Entity();
				const ComponentInfo* info = target ? RequireComponentInfo(*system, component, "HasComponent") : nullptr;
				return info && info->Has(system->GetScene().GetRegistry(), target.GetHandle());
			});
		}

		bool HostAddComponent(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString component)
		{
			return HostCall("AddComponent", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "AddComponent");
				const Entity target = system ? RequireEntity(*system, entity, "AddComponent") : Entity();
				const ComponentInfo* info = target ? RequireComponentInfo(*system, component, "AddComponent") : nullptr;
				if (!info)
					return false;
				std::string error;
				if (!ComponentAccess::AddComponent(target, *info, &error))
				{
					system->ReportProblem("AddComponent", error);
					return false;
				}
				return true;
			});
		}

		bool HostRemoveComponent(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString component)
		{
			return HostCall("RemoveComponent", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "RemoveComponent");
				const Entity target = system ? RequireEntity(*system, entity, "RemoveComponent") : Entity();
				const ComponentInfo* info = target ? RequireComponentInfo(*system, component, "RemoveComponent") : nullptr;
				if (!info)
					return false;
				std::string error;
				if (!ComponentAccess::RemoveComponent(target, *info, &error))
				{
					system->ReportProblem("RemoveComponent", error);
					return false;
				}
				return true;
			});
		}

		// The component and property a script names, reporting what is missing.
		struct PropertyTarget
		{
			Entity Target;
			const ComponentInfo* Component = nullptr;
			const PropertyInfo* Property = nullptr;
		};

		std::optional<PropertyTarget> ResolveProperty(ScriptSystem& system, StrataScriptEntityID entity, const StrataScriptString& component,
			const StrataScriptString& property, const char* function)
		{
			const Entity target = RequireEntity(system, entity, function);
			const ComponentInfo* info = target ? RequireComponentInfo(system, component, function) : nullptr;
			if (!info)
				return std::nullopt;

			const PropertyInfo* propertyInfo = info->FindProperty(ScriptStringView(property));
			if (!propertyInfo)
			{
				system.ReportProblem(function, fmt::format("component '{}' has no property '{}'", info->Name, ScriptStringView(property)));
				return std::nullopt;
			}
			if (!info->Has(system.GetScene().GetRegistry(), target.GetHandle()))
			{
				system.ReportProblem(function, fmt::format("entity '{}' has no {} component", target.GetName(), info->Name));
				return std::nullopt;
			}
			return PropertyTarget { target, info, propertyInfo };
		}

		bool HostGetProperty(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString component, StrataScriptString property,
			StrataScriptValue* outValue, char* stringBuffer, uint64_t stringCapacity)
		{
			return HostCall("GetProperty", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetProperty");
				if (!system || !outValue)
					return false;
				const std::optional<PropertyTarget> target = ResolveProperty(*system, entity, component, property, "GetProperty");
				if (!target)
					return false;

				const std::optional<PropertyValue> value = ComponentAccess::GetProperty(target->Target, *target->Component, *target->Property);
				if (!value)
					return false;

				StrataScriptValue result = PropertyValueToScriptValue(*value, target->Property->Type);
				if (result.Type == StrataScriptValueType_String)
				{
					// The text goes into the caller's buffer; the size tells it whether the buffer was large enough.
					const std::string& text = std::get<std::string>(*value);
					CopyText(text, stringBuffer, stringCapacity);
					result.As.String = StrataScriptString { stringBuffer, static_cast<uint64_t>(text.size()) };
				}
				*outValue = result;
				return result.Type != StrataScriptValueType_Empty;
			});
		}

		bool HostSetProperty(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString component, StrataScriptString property,
			const StrataScriptValue* value)
		{
			return HostCall("SetProperty", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "SetProperty");
				if (!system || !value)
					return false;
				const std::optional<PropertyTarget> target = ResolveProperty(*system, entity, component, property, "SetProperty");
				if (!target)
					return false;

				std::string error;
				const std::optional<PropertyValue> converted = ScriptValueToPropertyValue(*value, *target->Property, &error);
				if (!converted || !ComponentAccess::SetProperty(target->Target, *target->Component, *target->Property, *converted, &error))
				{
					system->ReportProblem("SetProperty", fmt::format("{}.{}: {}", target->Component->Name, target->Property->Name, error));
					return false;
				}
				return true;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Transform
		////////////////////////////////////////////////////////////////////////////////

		bool HostGetTransform(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptTransform* outTransform)
		{
			return HostCall("GetTransform", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetTransform");
				const Entity target = system && outTransform ? RequireEntity(*system, entity, "GetTransform") : Entity();
				if (!target)
					return false;
				const TransformComponent& transform = target.GetComponent<TransformComponent>();
				WriteTransform(transform.Translation, transform.Rotation, transform.Scale, *outTransform);
				return true;
			});
		}

		bool HostSetTransform(StrataScriptContext* context, StrataScriptEntityID entity, const StrataScriptTransform* transform, uint32_t parts)
		{
			return HostCall("SetTransform", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "SetTransform");
				Entity target = system && transform ? RequireEntity(*system, entity, "SetTransform") : Entity();
				if (!target)
					return false;

				TransformComponent& component = target.GetComponent<TransformComponent>();
				glm::vec3 translation = component.Translation;
				glm::quat rotation = component.Rotation;
				glm::vec3 scale = component.Scale;
				if (!ReadTransform(*system, *transform, parts, translation, rotation, scale, "SetTransform"))
					return false;
				component.Translation = translation;
				component.Rotation = rotation;
				component.Scale = scale;
				target.MarkModified<TransformComponent>();
				return true;
			});
		}

		bool HostGetWorldTransform(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptTransform* outTransform)
		{
			return HostCall("GetWorldTransform", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetWorldTransform");
				const Entity target = system && outTransform ? RequireEntity(*system, entity, "GetWorldTransform") : Entity();
				if (!target)
					return false;

				glm::vec3 translation, scale;
				glm::quat rotation;
				if (!Math::DecomposeTransform(system->GetScene().GetWorldTransform(target), translation, rotation, scale))
				{
					system->ReportProblem("GetWorldTransform", fmt::format("the world transform of '{}' is degenerate", target.GetName()));
					return false;
				}
				WriteTransform(translation, rotation, scale, *outTransform);
				return true;
			});
		}

		bool HostSetWorldTransform(StrataScriptContext* context, StrataScriptEntityID entity, const StrataScriptTransform* transform, uint32_t parts)
		{
			return HostCall("SetWorldTransform", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "SetWorldTransform");
				Entity target = system && transform ? RequireEntity(*system, entity, "SetWorldTransform") : Entity();
				if (!target)
					return false;

				Scene& scene = system->GetScene();
				glm::vec3 translation, scale;
				glm::quat rotation;
				if (!Math::DecomposeTransform(scene.GetWorldTransform(target), translation, rotation, scale))
				{
					translation = glm::vec3(0.0f);
					rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
					scale = glm::vec3(1.0f);
				}
				if (!ReadTransform(*system, *transform, parts, translation, rotation, scale, "SetWorldTransform"))
					return false;
				if (!scene.SetWorldTransform(target, Math::ComposeTransform(translation, rotation, scale)))
				{
					system->ReportProblem("SetWorldTransform", fmt::format("the world transform of '{}' cannot be represented under its parent", target.GetName()));
					return false;
				}
				target.MarkModified<TransformComponent>();
				return true;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Scene
		////////////////////////////////////////////////////////////////////////////////

		StrataScriptEntityID HostGetPrimaryCamera(StrataScriptContext* context)
		{
			return HostCall("GetPrimaryCamera", StrataScriptEntityID(0), [&]() -> StrataScriptEntityID
			{
				ScriptSystem* system = ResolveContext(context, "GetPrimaryCamera");
				if (!system)
					return 0;
				const Entity camera = system->GetScene().GetPrimaryCameraEntity();
				return camera ? static_cast<uint64_t>(camera.GetUUID()) : 0;
			});
		}

		uint32_t HostGetRootEntities(StrataScriptContext* context, StrataScriptEntityID* outEntities, uint32_t capacity)
		{
			return HostCall("GetRootEntities", uint32_t(0), [&]() -> uint32_t
			{
				ScriptSystem* system = ResolveContext(context, "GetRootEntities");
				return system ? CopyEntityIDs(system->GetScene().GetRootEntities(), outEntities, capacity) : 0;
			});
		}

		StrataScriptEntityID HostInstantiate(StrataScriptContext* context, StrataScriptAssetHandle asset, StrataScriptEntityID parent, const StrataScriptTransform* transform)
		{
			return HostCall("Instantiate", StrataScriptEntityID(0), [&]() -> StrataScriptEntityID
			{
				ScriptSystem* system = ResolveContext(context, "Instantiate");
				AssetManagerBase* manager = system ? RequireAssetManager(*system, "Instantiate") : nullptr;
				if (!manager)
					return 0;

				const AssetHandle handle(asset);
				const AssetType type = manager->GetAssetType(handle);
				if (type != AssetType::Prefab && type != AssetType::Model)
				{
					system->ReportProblem("Instantiate", asset == 0 ? std::string("the asset is null")
						: fmt::format("asset {} is not a prefab or model", handle.ToString()));
					return 0;
				}

				Entity parentEntity;
				if (parent != 0 && !(parentEntity = RequireEntity(*system, parent, "Instantiate")))
					return 0;

				glm::vec3 translation(0.0f), scale(1.0f);
				glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
				if (transform && !ReadTransform(*system, *transform, StrataScriptTransformPart_All, translation, rotation, scale, "Instantiate"))
					return 0;

				// Never waits for loading (script code runs on the main thread): an asset that is not loaded yet is requested and
				// the call fails, so scripts request assets early and instantiate them once they are loaded.
				const Ref<Asset> loaded = manager->GetAsset(handle, AssetPriority::High);
				if (!loaded)
				{
					if (manager->GetAssetState(handle) == AssetState::Failed)
						system->ReportProblem("Instantiate", fmt::format("asset {} failed to load: {}", handle.ToString(), manager->GetAssetError(handle)));
					else
						system->ReportProblem("Instantiate", fmt::format("asset {} is not loaded yet (its load was started); request assets early "
							"(Assets::RequestLoad) and instantiate them once Assets::IsLoaded is true", handle.ToString()));
					return 0;
				}
				if (loaded->GetType() != AssetType::Prefab && loaded->GetType() != AssetType::Model)
				{
					system->ReportProblem("Instantiate", fmt::format("asset {} is not a prefab or model", handle.ToString()));
					return 0;
				}

				std::string error;
				const std::vector<Entity> roots = std::static_pointer_cast<EntityTemplate>(loaded)->Instantiate(system->GetScene(), parentEntity, &error);
				if (roots.empty())
				{
					system->ReportProblem("Instantiate", error.empty() ? fmt::format("asset {} contains no entities", handle.ToString())
						: fmt::format("asset {} could not be instantiated: {}", handle.ToString(), error));
					return 0;
				}

				Entity root = roots.front();
				if (transform)
				{
					TransformComponent& rootTransform = root.GetComponent<TransformComponent>();
					rootTransform.Translation = translation;
					rootTransform.Rotation = rotation;
					rootTransform.Scale = scale;
					root.MarkModified<TransformComponent>();
				}

				// Scripts of the new entities exist when this returns, so the caller can configure them right away.
				system->CreatePendingInstances();
				return static_cast<uint64_t>(root.GetUUID());
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Assets
		////////////////////////////////////////////////////////////////////////////////

		StrataScriptAssetHandle HostFindAsset(StrataScriptContext* context, StrataScriptString path)
		{
			return HostCall("FindAsset", StrataScriptAssetHandle(0), [&]() -> StrataScriptAssetHandle
			{
				ScriptSystem* system = ResolveContext(context, "FindAsset");
				AssetManagerBase* manager = system ? RequireAssetManager(*system, "FindAsset") : nullptr;
				if (!manager)
					return 0;
				const AssetHandle handle = manager->FindAssetByPath(ScriptStringView(path));
				if (!handle.IsValid())
					system->ReportProblem("FindAsset", fmt::format("there is no asset at '{}'", ScriptStringView(path)));
				return static_cast<uint64_t>(handle);
			});
		}

		bool HostIsAssetLoaded(StrataScriptContext* context, StrataScriptAssetHandle asset)
		{
			return HostCall("IsAssetLoaded", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "IsAssetLoaded");
				AssetManagerBase* manager = system ? RequireAssetManager(*system, "IsAssetLoaded") : nullptr;
				return manager && manager->GetAssetState(AssetHandle(asset)) == AssetState::Ready;
			});
		}

		bool HostRequestAssetLoad(StrataScriptContext* context, StrataScriptAssetHandle asset)
		{
			return HostCall("RequestAssetLoad", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "RequestAssetLoad");
				AssetManagerBase* manager = system ? RequireAssetManager(*system, "RequestAssetLoad") : nullptr;
				if (!manager)
					return false;
				const AssetHandle handle(asset);
				// Pinned for the playing scene until ReleaseAsset or the end of play.
				if (!system->RequestAsset(*manager, handle))
				{
					system->ReportProblem("RequestAssetLoad", fmt::format("asset {} does not exist", handle.ToString()));
					return false;
				}
				return true;
			});
		}

		bool HostReleaseAsset(StrataScriptContext* context, StrataScriptAssetHandle asset)
		{
			return HostCall("ReleaseAsset", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "ReleaseAsset");
				// Releasing an asset the scene does not hold is no misuse (e.g. a script releasing twice): just false.
				return system && system->ReleaseAsset(AssetHandle(asset));
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Scripts
		////////////////////////////////////////////////////////////////////////////////

		StrataScriptInstance HostGetScriptInstance(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString className)
		{
			return HostCall("GetScriptInstance", StrataScriptInstance(nullptr), [&]() -> StrataScriptInstance
			{
				ScriptSystem* system = ResolveContext(context, "GetScriptInstance");
				const Entity target = system ? FindEntity(*system, entity) : Entity();
				return target ? system->GetInstanceHandle(target, ScriptStringView(className)) : nullptr;
			});
		}

		bool HostHasScript(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString className)
		{
			return HostCall("HasScript", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "HasScript");
				const Entity target = system ? FindEntity(*system, entity) : Entity();
				const ScriptComponent* component = target.TryGetComponent<ScriptComponent>();
				return component && component->FindScript(ScriptStringView(className));
			});
		}

		bool HostAddScript(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString className)
		{
			return HostCall("AddScript", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "AddScript");
				const Entity target = system ? RequireEntity(*system, entity, "AddScript") : Entity();
				if (!target)
					return false;
				std::string error;
				if (!system->AddScript(target, ScriptStringView(className), &error))
				{
					system->ReportProblem("AddScript", error);
					return false;
				}
				return true;
			});
		}

		bool HostRemoveScript(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString className)
		{
			return HostCall("RemoveScript", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "RemoveScript");
				const Entity target = system ? RequireEntity(*system, entity, "RemoveScript") : Entity();
				return target && system->RemoveScript(target, ScriptStringView(className));
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Input
		////////////////////////////////////////////////////////////////////////////////

		template<typename Query>
		bool QueryKey(StrataScriptContext* context, uint32_t key, const char* function, Query&& query)
		{
			return HostCall(function, false, [&]()
			{
				return ResolveContext(context, function) && key < c_MaxKeyCode && query(static_cast<KeyCode>(key));
			});
		}

		template<typename Query>
		bool QueryMouseButton(StrataScriptContext* context, uint32_t button, const char* function, Query&& query)
		{
			return HostCall(function, false, [&]()
			{
				return ResolveContext(context, function) && button < c_MaxMouseButtons && query(static_cast<MouseCode>(button));
			});
		}

		bool HostIsKeyDown(StrataScriptContext* context, uint32_t key)
		{
			return QueryKey(context, key, "IsKeyDown", [](KeyCode code) { return Input::IsKeyDown(code); });
		}

		bool HostIsKeyPressed(StrataScriptContext* context, uint32_t key)
		{
			return QueryKey(context, key, "IsKeyPressed", [](KeyCode code) { return Input::IsKeyPressed(code); });
		}

		bool HostIsKeyReleased(StrataScriptContext* context, uint32_t key)
		{
			return QueryKey(context, key, "IsKeyReleased", [](KeyCode code) { return Input::IsKeyReleased(code); });
		}

		bool HostIsMouseButtonDown(StrataScriptContext* context, uint32_t button)
		{
			return QueryMouseButton(context, button, "IsMouseButtonDown", [](MouseCode code) { return Input::IsMouseButtonDown(code); });
		}

		bool HostIsMouseButtonPressed(StrataScriptContext* context, uint32_t button)
		{
			return QueryMouseButton(context, button, "IsMouseButtonPressed", [](MouseCode code) { return Input::IsMouseButtonPressed(code); });
		}

		bool HostIsMouseButtonReleased(StrataScriptContext* context, uint32_t button)
		{
			return QueryMouseButton(context, button, "IsMouseButtonReleased", [](MouseCode code) { return Input::IsMouseButtonReleased(code); });
		}

		void WriteVector2(const glm::vec2& value, float out[2])
		{
			out[0] = value.x;
			out[1] = value.y;
		}

		template<typename Query>
		void QueryVector2(StrataScriptContext* context, float out[2], const char* function, Query&& query)
		{
			HostCallVoid(function, [&]()
			{
				if (!out)
					return;
				WriteVector2(ResolveContext(context, function) ? query() : glm::vec2(0.0f), out);
			});
		}

		void HostGetMousePosition(StrataScriptContext* context, float outPosition[2])
		{
			QueryVector2(context, outPosition, "GetMousePosition", []() { return Input::GetMousePosition(); });
		}

		void HostGetMouseDelta(StrataScriptContext* context, float outDelta[2])
		{
			QueryVector2(context, outDelta, "GetMouseDelta", []() { return Input::GetMouseDelta(); });
		}

		void HostGetScrollDelta(StrataScriptContext* context, float outDelta[2])
		{
			QueryVector2(context, outDelta, "GetScrollDelta", []() { return Input::GetScrollDelta(); });
		}

		bool HostIsGamepadConnected(StrataScriptContext* context, uint32_t gamepad)
		{
			return HostCall("IsGamepadConnected", false, [&]()
			{
				return ResolveContext(context, "IsGamepadConnected") && gamepad < c_MaxGamepads && Input::IsGamepadConnected(gamepad);
			});
		}

		template<typename Query>
		bool QueryGamepadButton(StrataScriptContext* context, uint32_t gamepad, uint32_t button, const char* function, Query&& query)
		{
			return HostCall(function, false, [&]()
			{
				return ResolveContext(context, function) && gamepad < c_MaxGamepads && button < c_GamepadButtonCount && query(gamepad, static_cast<GamepadButton>(button));
			});
		}

		bool HostIsGamepadButtonDown(StrataScriptContext* context, uint32_t gamepad, uint32_t button)
		{
			return QueryGamepadButton(context, gamepad, button, "IsGamepadButtonDown", [](uint32_t pad, GamepadButton code) { return Input::IsGamepadButtonDown(pad, code); });
		}

		bool HostIsGamepadButtonPressed(StrataScriptContext* context, uint32_t gamepad, uint32_t button)
		{
			return QueryGamepadButton(context, gamepad, button, "IsGamepadButtonPressed",
				[](uint32_t pad, GamepadButton code) { return Input::IsGamepadButtonPressed(pad, code); });
		}

		bool HostIsGamepadButtonReleased(StrataScriptContext* context, uint32_t gamepad, uint32_t button)
		{
			return QueryGamepadButton(context, gamepad, button, "IsGamepadButtonReleased",
				[](uint32_t pad, GamepadButton code) { return Input::IsGamepadButtonReleased(pad, code); });
		}

		float HostGetGamepadAxis(StrataScriptContext* context, uint32_t gamepad, uint32_t axis)
		{
			return HostCall("GetGamepadAxis", 0.0f, [&]()
			{
				if (!ResolveContext(context, "GetGamepadAxis") || gamepad >= c_MaxGamepads || axis >= c_GamepadAxisCount)
					return 0.0f;
				return Input::GetGamepadAxis(gamepad, static_cast<GamepadAxis>(axis));
			});
		}

		static_assert(StrataScriptCursorMode_Normal == static_cast<uint32_t>(CursorMode::Normal) && StrataScriptCursorMode_Hidden == static_cast<uint32_t>(CursorMode::Hidden)
			&& StrataScriptCursorMode_Locked == static_cast<uint32_t>(CursorMode::Locked), "The cursor modes are the ABI's");

		void HostSetCursorMode(StrataScriptContext* context, uint32_t mode)
		{
			HostCallVoid("SetCursorMode", [&]()
			{
				ScriptSystem* system = ResolveContext(context, "SetCursorMode");
				if (!system)
					return;
				if (mode > StrataScriptCursorMode_Locked)
				{
					system->ReportProblem("SetCursorMode", fmt::format("{} is no cursor mode (0 normal, 1 hidden, 2 locked)", mode));
					return;
				}
				Input::SetGameCursorMode(static_cast<CursorMode>(mode));
			});
		}

		uint32_t HostGetCursorMode(StrataScriptContext* context)
		{
			return HostCall("GetCursorMode", uint32_t(StrataScriptCursorMode_Normal), [&]() -> uint32_t
			{
				return ResolveContext(context, "GetCursorMode") ? static_cast<uint32_t>(Input::GetGameCursorMode()) : uint32_t(StrataScriptCursorMode_Normal);
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Physics
		////////////////////////////////////////////////////////////////////////////////

		// What scripts are told when a scene plays without a module's system: the engine has no such module (a game built
		// without it, or one that does not register it). Their calls fail with their failure values.
		constexpr const char* c_WithoutPhysics = "the scene plays without physics (the engine has no physics module)";
		constexpr const char* c_WithoutAudio = "the scene plays without audio (the engine has no audio module)";
		constexpr const char* c_WithoutAnimation = "the scene plays without animation (the engine has no animation module)";

		// The scene's physics services (Scene/SceneServices.h); null when the scene plays without physics.
		IBodyMotionQuery* GetBodyMotion(ScriptSystem& system)
		{
			return system.GetScene().GetService<IBodyMotionQuery>();
		}

		IBodyControl* RequireBodyControl(ScriptSystem& system, const char* function)
		{
			IBodyControl* control = system.GetScene().GetService<IBodyControl>();
			if (!control)
				system.ReportProblem(function, c_WithoutPhysics);
			return control;
		}

		// The scene's physics queries, reporting when the scene plays without physics. A scene with physics but no world yet
		// (no physics component so far) has them: its queries find nothing.
		IPhysicsQueries* RequirePhysicsQueries(ScriptSystem& system, const char* function)
		{
			IPhysicsQueries* queries = system.GetScene().GetService<IPhysicsQueries>();
			if (!queries)
				system.ReportProblem(function, c_WithoutPhysics);
			return queries;
		}

		// Whether the entity goes at the end of the frame (with one above it, too). The simulation lets it go at the next fixed
		// step, but its scripts still run in the frame's others: that they find no body then is no mistake of theirs.
		bool IsBeingDestroyed(const Scene& scene, Entity entity)
		{
			for (Entity current = entity; current.IsValid(); current = current.GetParent())
			{
				if (scene.IsPendingDestroy(current))
					return true;
			}
			return false;
		}

		// The entity a body function acts on, reporting why it cannot: the entity does not exist, has no body in the
		// simulation, or (dynamicOnly) its body is not dynamic.
		Entity RequireBody(ScriptSystem& system, StrataScriptEntityID id, bool dynamicOnly, const char* function)
		{
			const Entity entity = RequireEntity(system, id, function);
			if (!entity)
				return {};
			IBodyMotionQuery* motion = GetBodyMotion(system);
			if (!motion)
			{
				system.ReportProblem(function, c_WithoutPhysics);
				return {};
			}
			if (!motion->HasBody(entity))
			{
				if (!IsBeingDestroyed(system.GetScene(), entity))
				{
					system.ReportProblem(function, fmt::format("'{}' has no body in the physics simulation (bodies are active entities with a RigidBody "
						"component and colliders)", entity.GetName()));
				}
				return {};
			}
			// Colliders without a RigidBody component are static bodies of their own.
			if (dynamicOnly && !motion->IsDynamicBody(entity))
			{
				system.ReportProblem(function, fmt::format("'{}' is not a dynamic body (only dynamic bodies have velocities, forces and impulses "
					"applied to them)", entity.GetName()));
				return {};
			}
			return entity;
		}

		template<typename Query>
		bool GetBodyVector(StrataScriptContext* context, StrataScriptEntityID entity, float out[3], const char* function, Query&& query)
		{
			return HostCall(function, false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, function);
				if (!system)
					return false;
				if (!out)
				{
					system->ReportProblem(function, "the output pointer is null");
					return false;
				}
				const Entity body = RequireBody(*system, entity, false, function);
				if (!body)
					return false;
				WriteVector3(query(*GetBodyMotion(*system), body), out);
				return true;
			});
		}

		// A function changing a dynamic body by a vector: a velocity, force, impulse or torque.
		template<typename Change>
		bool ChangeBody(StrataScriptContext* context, StrataScriptEntityID entity, const float* vector, const char* vectorName, const char* function, Change&& change)
		{
			return HostCall(function, false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, function);
				const Entity body = system ? RequireBody(*system, entity, true, function) : Entity();
				const std::optional<glm::vec3> value = body ? ReadVector3(*system, vector, vectorName, function) : std::nullopt;
				IBodyControl* control = value ? RequireBodyControl(*system, function) : nullptr;
				return control && change(*control, body, *value);
			});
		}

		// A function changing a dynamic body by a vector acting at a world position: a force or impulse.
		template<typename Change>
		bool ChangeBodyAt(StrataScriptContext* context, StrataScriptEntityID entity, const float* vector, const char* vectorName, const float* position,
			const char* function, Change&& change)
		{
			return HostCall(function, false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, function);
				const Entity body = system ? RequireBody(*system, entity, true, function) : Entity();
				const std::optional<glm::vec3> value = body ? ReadVector3(*system, vector, vectorName, function) : std::nullopt;
				const std::optional<glm::vec3> point = value ? ReadVector3(*system, position, "position", function) : std::nullopt;
				IBodyControl* control = point ? RequireBodyControl(*system, function) : nullptr;
				return control && change(*control, body, *value, *point);
			});
		}

		bool HostGetLinearVelocity(StrataScriptContext* context, StrataScriptEntityID entity, float outVelocity[3])
		{
			return GetBodyVector(context, entity, outVelocity, "GetLinearVelocity", [](IBodyMotionQuery& motion, Entity body) { return motion.GetLinearVelocity(body); });
		}

		bool HostSetLinearVelocity(StrataScriptContext* context, StrataScriptEntityID entity, const float velocity[3])
		{
			return ChangeBody(context, entity, velocity, "velocity", "SetLinearVelocity",
				[](IBodyControl& control, Entity body, const glm::vec3& value) { return control.SetLinearVelocity(body, value); });
		}

		bool HostGetAngularVelocity(StrataScriptContext* context, StrataScriptEntityID entity, float outVelocity[3])
		{
			return GetBodyVector(context, entity, outVelocity, "GetAngularVelocity", [](IBodyMotionQuery& motion, Entity body) { return motion.GetAngularVelocity(body); });
		}

		bool HostSetAngularVelocity(StrataScriptContext* context, StrataScriptEntityID entity, const float velocity[3])
		{
			return ChangeBody(context, entity, velocity, "velocity", "SetAngularVelocity",
				[](IBodyControl& control, Entity body, const glm::vec3& value) { return control.SetAngularVelocity(body, value); });
		}

		bool HostAddForce(StrataScriptContext* context, StrataScriptEntityID entity, const float force[3])
		{
			return ChangeBody(context, entity, force, "force", "AddForce",
				[](IBodyControl& control, Entity body, const glm::vec3& value) { return control.AddForce(body, value); });
		}

		bool HostAddForceAtPosition(StrataScriptContext* context, StrataScriptEntityID entity, const float force[3], const float worldPosition[3])
		{
			return ChangeBodyAt(context, entity, force, "force", worldPosition, "AddForceAtPosition",
				[](IBodyControl& control, Entity body, const glm::vec3& value, const glm::vec3& position) { return control.AddForceAtPosition(body, value, position); });
		}

		bool HostAddImpulse(StrataScriptContext* context, StrataScriptEntityID entity, const float impulse[3])
		{
			return ChangeBody(context, entity, impulse, "impulse", "AddImpulse",
				[](IBodyControl& control, Entity body, const glm::vec3& value) { return control.AddImpulse(body, value); });
		}

		bool HostAddImpulseAtPosition(StrataScriptContext* context, StrataScriptEntityID entity, const float impulse[3], const float worldPosition[3])
		{
			return ChangeBodyAt(context, entity, impulse, "impulse", worldPosition, "AddImpulseAtPosition",
				[](IBodyControl& control, Entity body, const glm::vec3& value, const glm::vec3& position) { return control.AddImpulseAtPosition(body, value, position); });
		}

		bool HostAddTorque(StrataScriptContext* context, StrataScriptEntityID entity, const float torque[3])
		{
			return ChangeBody(context, entity, torque, "torque", "AddTorque",
				[](IBodyControl& control, Entity body, const glm::vec3& value) { return control.AddTorque(body, value); });
		}

		bool HostAddAngularImpulse(StrataScriptContext* context, StrataScriptEntityID entity, const float impulse[3])
		{
			return ChangeBody(context, entity, impulse, "impulse", "AddAngularImpulse",
				[](IBodyControl& control, Entity body, const glm::vec3& value) { return control.AddAngularImpulse(body, value); });
		}

		bool HostTeleport(StrataScriptContext* context, StrataScriptEntityID entity, const float position[3], const float rotation[4])
		{
			return HostCall("Teleport", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "Teleport");
				const Entity body = system ? RequireBody(*system, entity, false, "Teleport") : Entity();
				if (!body)
					return false;
				const std::optional<glm::vec3> worldPosition = ReadVector3(*system, position, "position", "Teleport");
				const std::optional<glm::quat> worldRotation = worldPosition ? ReadRotation(*system, rotation, "Teleport") : std::nullopt;
				IBodyControl* control = worldRotation ? RequireBodyControl(*system, "Teleport") : nullptr;
				if (!control)
					return false;
				if (!control->Teleport(body, *worldPosition, *worldRotation))
				{
					system->ReportProblem("Teleport", fmt::format("'{}' cannot be placed there (its parent is scaled to zero)", body.GetName()));
					return false;
				}
				return true;
			});
		}

		void WriteRaycastHit(const RaycastHit& hit, StrataScriptRaycastHit& out)
		{
			out = {};
			out.Entity = static_cast<uint64_t>(hit.EntityID);
			WriteVector3(hit.Point, out.Point);
			WriteVector3(hit.Normal, out.Normal);
			out.Distance = hit.Distance;
		}

		struct RayArguments
		{
			glm::vec3 Origin = glm::vec3(0.0f);
			glm::vec3 Direction = glm::vec3(0.0f);
			Entity Ignored;
		};

		// Validates a ray a script passes (a finite origin, a finite non-zero direction, a positive distance) and resolves the
		// entity to ignore (one that does not exist ignores nothing).
		std::optional<RayArguments> ReadRay(ScriptSystem& system, const float* origin, const float* direction, float maxDistance, StrataScriptEntityID ignoreEntity,
			const char* function)
		{
			RayArguments ray;
			const std::optional<glm::vec3> start = ReadVector3(system, origin, "origin", function);
			const std::optional<glm::vec3> heading = start ? ReadVector3(system, direction, "direction", function) : std::nullopt;
			if (!heading)
				return std::nullopt;
			if (!(glm::length(*heading) > 1e-12f))
			{
				system.ReportProblem(function, "the direction must not be zero");
				return std::nullopt;
			}
			if (!(maxDistance > 0.0f))
			{
				system.ReportProblem(function, "the maximum distance must be positive");
				return std::nullopt;
			}
			ray.Origin = *start;
			ray.Direction = *heading;
			ray.Ignored = FindEntity(system, ignoreEntity);
			return ray;
		}

		bool HostRaycast(StrataScriptContext* context, const float origin[3], const float direction[3], float maxDistance, uint32_t layerMask,
			StrataScriptEntityID ignoreEntity, bool includeTriggers, StrataScriptRaycastHit* outHit)
		{
			return HostCall("Raycast", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "Raycast");
				const std::optional<RayArguments> ray = system ? ReadRay(*system, origin, direction, maxDistance, ignoreEntity, "Raycast") : std::nullopt;
				IPhysicsQueries* physics = ray ? RequirePhysicsQueries(*system, "Raycast") : nullptr;
				if (!physics)
					return false;
				const std::optional<RaycastHit> hit = physics->Raycast(ray->Origin, ray->Direction, maxDistance, layerMask, ray->Ignored, includeTriggers);
				if (!hit)
					return false;
				if (outHit)
					WriteRaycastHit(*hit, *outHit);
				return true;
			});
		}

		uint32_t HostRaycastAll(StrataScriptContext* context, const float origin[3], const float direction[3], float maxDistance, uint32_t layerMask,
			StrataScriptEntityID ignoreEntity, bool includeTriggers, StrataScriptRaycastHit* outHits, uint32_t capacity)
		{
			return HostCall("RaycastAll", uint32_t(0), [&]() -> uint32_t
			{
				ScriptSystem* system = ResolveContext(context, "RaycastAll");
				const std::optional<RayArguments> ray = system ? ReadRay(*system, origin, direction, maxDistance, ignoreEntity, "RaycastAll") : std::nullopt;
				IPhysicsQueries* physics = ray ? RequirePhysicsQueries(*system, "RaycastAll") : nullptr;
				if (!physics)
					return 0;
				const std::vector<RaycastHit> hits = physics->RaycastAll(ray->Origin, ray->Direction, maxDistance, layerMask, ray->Ignored, includeTriggers);
				if (outHits)
				{
					const size_t count = std::min<size_t>(capacity, hits.size());
					for (size_t index = 0; index < count; index++)
						WriteRaycastHit(hits[index], outHits[index]);
				}
				return static_cast<uint32_t>(hits.size());
			});
		}

		uint32_t HostOverlapSphere(StrataScriptContext* context, const float center[3], float radius, uint32_t layerMask, bool includeTriggers,
			StrataScriptEntityID* outEntities, uint32_t capacity)
		{
			return HostCall("OverlapSphere", uint32_t(0), [&]() -> uint32_t
			{
				ScriptSystem* system = ResolveContext(context, "OverlapSphere");
				const std::optional<glm::vec3> position = system ? ReadVector3(*system, center, "center", "OverlapSphere") : std::nullopt;
				if (!position)
					return 0;
				if (!std::isfinite(radius) || !(radius > 0.0f))
				{
					system->ReportProblem("OverlapSphere", "the radius must be positive and finite");
					return 0;
				}
				IPhysicsQueries* physics = RequirePhysicsQueries(*system, "OverlapSphere");
				return physics ? CopyEntityIDs(physics->OverlapSphere(*position, radius, layerMask, includeTriggers), outEntities, capacity) : 0;
			});
		}

		uint32_t HostOverlapBox(StrataScriptContext* context, const float center[3], const float halfExtents[3], const float rotation[4], uint32_t layerMask,
			bool includeTriggers, StrataScriptEntityID* outEntities, uint32_t capacity)
		{
			return HostCall("OverlapBox", uint32_t(0), [&]() -> uint32_t
			{
				ScriptSystem* system = ResolveContext(context, "OverlapBox");
				const std::optional<glm::vec3> position = system ? ReadVector3(*system, center, "center", "OverlapBox") : std::nullopt;
				const std::optional<glm::vec3> size = position ? ReadVector3(*system, halfExtents, "half extents", "OverlapBox") : std::nullopt;
				const std::optional<glm::quat> orientation = size ? ReadRotation(*system, rotation, "OverlapBox") : std::nullopt;
				if (!orientation)
					return 0;
				if (glm::any(glm::lessThanEqual(*size, glm::vec3(0.0f))))
				{
					system->ReportProblem("OverlapBox", "the half extents must be positive");
					return 0;
				}
				IPhysicsQueries* physics = RequirePhysicsQueries(*system, "OverlapBox");
				return physics ? CopyEntityIDs(physics->OverlapBox(*position, *size, *orientation, layerMask, includeTriggers), outEntities, capacity) : 0;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Character controllers (with the physics functions: they move together when physics is left out of a build)
		////////////////////////////////////////////////////////////////////////////////

		// The scene's character controllers (ICharacterControl) and the entity a character function acts on, reporting why
		// there is none: the entity does not exist, the scene plays without physics, or the entity is no controller.
		Entity RequireCharacter(ScriptSystem& system, StrataScriptEntityID id, const char* function, ICharacterControl*& outCharacters)
		{
			const Entity entity = RequireEntity(system, id, function);
			if (!entity)
				return {};
			outCharacters = system.GetScene().GetService<ICharacterControl>();
			if (!outCharacters)
			{
				system.ReportProblem(function, c_WithoutPhysics);
				return {};
			}
			if (!outCharacters->HasCharacterController(entity))
			{
				if (!IsBeingDestroyed(system.GetScene(), entity))
				{
					system.ReportProblem(function, fmt::format("'{}' is no character controller (character controllers are active entities with an enabled "
						"CharacterController component and no RigidBody)", entity.GetName()));
				}
				return {};
			}
			return entity;
		}

		bool HostCharacterMove(StrataScriptContext* context, StrataScriptEntityID entity, const float velocity[3])
		{
			return HostCall("CharacterMove", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "CharacterMove");
				ICharacterControl* characters = nullptr;
				const Entity character = system ? RequireCharacter(*system, entity, "CharacterMove", characters) : Entity();
				const std::optional<glm::vec3> value = character ? ReadVector3(*system, velocity, "velocity", "CharacterMove") : std::nullopt;
				return value && characters->MoveCharacter(character, *value);
			});
		}

		bool HostCharacterJump(StrataScriptContext* context, StrataScriptEntityID entity, float speed)
		{
			return HostCall("CharacterJump", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "CharacterJump");
				ICharacterControl* characters = nullptr;
				const Entity character = system ? RequireCharacter(*system, entity, "CharacterJump", characters) : Entity();
				if (!character)
					return false;
				if (!std::isfinite(speed))
				{
					system->ReportProblem("CharacterJump", "the speed must be finite");
					return false;
				}
				return characters->JumpCharacter(character, speed);
			});
		}

		bool HostCharacterTeleport(StrataScriptContext* context, StrataScriptEntityID entity, const float position[3])
		{
			return HostCall("CharacterTeleport", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "CharacterTeleport");
				ICharacterControl* characters = nullptr;
				const Entity character = system ? RequireCharacter(*system, entity, "CharacterTeleport", characters) : Entity();
				const std::optional<glm::vec3> value = character ? ReadVector3(*system, position, "position", "CharacterTeleport") : std::nullopt;
				if (!value)
					return false;
				if (!characters->TeleportCharacter(character, *value))
				{
					system->ReportProblem("CharacterTeleport", fmt::format("'{}' cannot be placed there (its parent is scaled to zero)", character.GetName()));
					return false;
				}
				return true;
			});
		}

		bool HostCharacterGetState(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptCharacterState* outState)
		{
			return HostCall("CharacterGetState", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "CharacterGetState");
				if (!system)
					return false;
				if (!outState)
				{
					system->ReportProblem("CharacterGetState", "the output pointer is null");
					return false;
				}
				ICharacterControl* characters = nullptr;
				const Entity character = RequireCharacter(*system, entity, "CharacterGetState", characters);
				const std::optional<CharacterState> state = character ? characters->GetCharacterState(character) : std::nullopt;
				if (!state)
					return false;
				*outState = {};
				outState->GroundState = static_cast<uint32_t>(state->Ground);
				outState->GroundEntity = state->GroundEntity ? static_cast<uint64_t>(state->GroundEntity.GetUUID()) : 0;
				WriteVector3(state->GroundNormal, outState->GroundNormal);
				WriteVector3(state->GroundVelocity, outState->GroundVelocity);
				WriteVector3(state->Velocity, outState->Velocity);
				return true;
			});
		}

		static_assert(static_cast<uint32_t>(CharacterGroundState::OnGround) == StrataScriptGroundState_OnGround
			&& static_cast<uint32_t>(CharacterGroundState::OnSteepGround) == StrataScriptGroundState_OnSteepGround
			&& static_cast<uint32_t>(CharacterGroundState::NotSupported) == StrataScriptGroundState_NotSupported
			&& static_cast<uint32_t>(CharacterGroundState::InAir) == StrataScriptGroundState_InAir, "The ground states are the ABI's");

		////////////////////////////////////////////////////////////////////////////////
		// Audio
		////////////////////////////////////////////////////////////////////////////////

		// The scene's audio service (Scene/SceneServices.h), reporting when the scene plays without audio.
		IAudioPlayback* RequireAudio(ScriptSystem& system, const char* function)
		{
			IAudioPlayback* audio = system.GetScene().GetService<IAudioPlayback>();
			if (!audio)
				system.ReportProblem(function, c_WithoutAudio);
			return audio;
		}

		// The engine's audio output (an engine service: it works whether or not the scene plays audio), reporting when the
		// build has no audio module.
		IAudioOutput* RequireAudioOutput(ScriptSystem& system, const char* function)
		{
			IAudioOutput* output = EngineServices::Get<IAudioOutput>();
			if (!output)
				system.ReportProblem(function, "the engine has no audio output");
			return output;
		}

		// The entity whose AudioSource a function acts on, reporting why there is none.
		Entity RequireAudioSource(ScriptSystem& system, IAudioPlayback& audio, StrataScriptEntityID id, const char* function)
		{
			const Entity entity = RequireEntity(system, id, function);
			if (!entity)
				return {};
			if (!audio.HasSource(entity))
			{
				system.ReportProblem(function, fmt::format("'{}' has no AudioSource component", entity.GetName()));
				return {};
			}
			if (!system.GetScene().IsActiveInHierarchy(entity))
			{
				system.ReportProblem(function, fmt::format("'{}' is inactive, so its AudioSource is silent", entity.GetName()));
				return {};
			}
			return entity;
		}

		template<typename Result, typename Action>
		Result ControlSource(StrataScriptContext* context, StrataScriptEntityID entity, const char* function, Result failure, Action&& action)
		{
			return HostCall(function, failure, [&]() -> Result
			{
				ScriptSystem* system = ResolveContext(context, function);
				IAudioPlayback* audio = system ? RequireAudio(*system, function) : nullptr;
				const Entity source = audio ? RequireAudioSource(*system, *audio, entity, function) : Entity();
				return source ? action(*system, *audio, source) : failure;
			});
		}

		bool HostAudioPlay(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlSource(context, entity, "AudioPlay", false, [](ScriptSystem& system, IAudioPlayback& audio, Entity source)
			{
				if (audio.Play(source))
					return true;
				system.ReportProblem("AudioPlay", fmt::format("'{}' cannot play: its clip is missing or unusable, or there is no audio output",
					source.GetName()));
				return false;
			});
		}

		bool HostAudioPause(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlSource(context, entity, "AudioPause", false, [](ScriptSystem&, IAudioPlayback& audio, Entity source) { return audio.Pause(source); });
		}

		bool HostAudioStop(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlSource(context, entity, "AudioStop", false, [](ScriptSystem&, IAudioPlayback& audio, Entity source) { return audio.Stop(source); });
		}

		bool HostAudioIsPlaying(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlSource(context, entity, "AudioIsPlaying", false, [](ScriptSystem&, IAudioPlayback& audio, Entity source) { return audio.IsPlaying(source); });
		}

		bool HostAudioSeek(StrataScriptContext* context, StrataScriptEntityID entity, float seconds)
		{
			return ControlSource(context, entity, "AudioSeek", false, [seconds](ScriptSystem& system, IAudioPlayback& audio, Entity source)
			{
				if (!std::isfinite(seconds))
				{
					system.ReportProblem("AudioSeek", "the position must be finite");
					return false;
				}
				return audio.Seek(source, seconds);
			});
		}

		float HostAudioGetPlaybackPosition(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlSource(context, entity, "AudioGetPlaybackPosition", 0.0f,
				[](ScriptSystem&, IAudioPlayback& audio, Entity source) { return audio.GetPlaybackPosition(source); });
		}

		// Checks a one-shot's clip, volume and pitch, reporting what is wrong.
		bool ValidateOneShot(ScriptSystem& system, StrataScriptAssetHandle clip, float volume, float pitch, const char* function)
		{
			if (clip == 0)
			{
				system.ReportProblem(function, "the clip is null");
				return false;
			}
			AssetManagerBase* manager = RequireAssetManager(system, function);
			if (!manager)
				return false;
			if (manager->GetAssetType(AssetHandle(clip)) != AssetType::AudioClip)
			{
				system.ReportProblem(function, fmt::format("asset {} is not an audio clip", AssetHandle(clip).ToString()));
				return false;
			}
			if (!std::isfinite(volume) || volume < 0.0f)
			{
				system.ReportProblem(function, "the volume must be finite and not negative");
				return false;
			}
			if (!std::isfinite(pitch) || !(pitch > 0.0f))
			{
				system.ReportProblem(function, "the pitch must be finite and positive");
				return false;
			}
			return true;
		}

		bool HostAudioPlayOneShot(StrataScriptContext* context, StrataScriptAssetHandle clip, float volume, float pitch)
		{
			return HostCall("AudioPlayOneShot", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "AudioPlayOneShot");
				IAudioPlayback* audio = system ? RequireAudio(*system, "AudioPlayOneShot") : nullptr;
				if (!audio || !ValidateOneShot(*system, clip, volume, pitch, "AudioPlayOneShot"))
					return false;
				if (audio->PlayOneShot(AssetHandle(clip), volume, pitch))
					return true;
				system->ReportProblem("AudioPlayOneShot", fmt::format("clip {} cannot play (it failed to load, or there is no audio output)",
					AssetHandle(clip).ToString()));
				return false;
			});
		}

		bool HostAudioPlayOneShotAt(StrataScriptContext* context, StrataScriptAssetHandle clip, const float position[3], float volume, float pitch)
		{
			return HostCall("AudioPlayOneShotAt", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "AudioPlayOneShotAt");
				IAudioPlayback* audio = system ? RequireAudio(*system, "AudioPlayOneShotAt") : nullptr;
				if (!audio || !ValidateOneShot(*system, clip, volume, pitch, "AudioPlayOneShotAt"))
					return false;
				const std::optional<glm::vec3> worldPosition = ReadVector3(*system, position, "position", "AudioPlayOneShotAt");
				if (!worldPosition)
					return false;
				if (audio->PlayOneShotAt(AssetHandle(clip), *worldPosition, volume, pitch))
					return true;
				system->ReportProblem("AudioPlayOneShotAt", fmt::format("clip {} cannot play (it failed to load, or there is no audio output)",
					AssetHandle(clip).ToString()));
				return false;
			});
		}

		void HostAudioSetMasterVolume(StrataScriptContext* context, float volume)
		{
			HostCallVoid("AudioSetMasterVolume", [&]()
			{
				ScriptSystem* system = ResolveContext(context, "AudioSetMasterVolume");
				if (!system)
					return;
				if (!std::isfinite(volume))
				{
					system->ReportProblem("AudioSetMasterVolume", "the volume must be finite");
					return;
				}
				if (IAudioOutput* output = RequireAudioOutput(*system, "AudioSetMasterVolume"))
					output->SetMasterVolume(volume);
			});
		}

		float HostAudioGetMasterVolume(StrataScriptContext* context)
		{
			return HostCall("AudioGetMasterVolume", 0.0f, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "AudioGetMasterVolume");
				IAudioOutput* output = system ? RequireAudioOutput(*system, "AudioGetMasterVolume") : nullptr;
				return output ? output->GetMasterVolume() : 0.0f;
			});
		}

		static_assert(static_cast<uint32_t>(AudioGroup::Effects) == StrataScriptAudioGroup_Effects && static_cast<uint32_t>(AudioGroup::Music) == StrataScriptAudioGroup_Music
			&& c_AudioGroupCount == 2, "StrataScriptAudioGroup and AudioGroup must match");

		// The volume group a script names, reporting a value that is none.
		std::optional<AudioGroup> ReadAudioGroup(ScriptSystem& system, uint32_t group, const char* function)
		{
			if (group < c_AudioGroupCount)
				return static_cast<AudioGroup>(group);
			system.ReportProblem(function, fmt::format("{} is not a volume group", group));
			return std::nullopt;
		}

		void HostAudioSetGroupVolume(StrataScriptContext* context, uint32_t group, float volume)
		{
			HostCallVoid("AudioSetGroupVolume", [&]()
			{
				ScriptSystem* system = ResolveContext(context, "AudioSetGroupVolume");
				const std::optional<AudioGroup> audioGroup = system ? ReadAudioGroup(*system, group, "AudioSetGroupVolume") : std::nullopt;
				if (!audioGroup)
					return;
				if (!std::isfinite(volume))
				{
					system->ReportProblem("AudioSetGroupVolume", "the volume must be finite");
					return;
				}
				if (IAudioOutput* output = RequireAudioOutput(*system, "AudioSetGroupVolume"))
					output->SetGroupVolume(*audioGroup, volume);
			});
		}

		float HostAudioGetGroupVolume(StrataScriptContext* context, uint32_t group)
		{
			return HostCall("AudioGetGroupVolume", 0.0f, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "AudioGetGroupVolume");
				const std::optional<AudioGroup> audioGroup = system ? ReadAudioGroup(*system, group, "AudioGetGroupVolume") : std::nullopt;
				IAudioOutput* output = audioGroup ? RequireAudioOutput(*system, "AudioGetGroupVolume") : nullptr;
				return output ? output->GetGroupVolume(*audioGroup) : 0.0f;
			});
		}

		bool HostAudioPlayOneShotInGroup(StrataScriptContext* context, StrataScriptAssetHandle clip, const float position[3], float volume, float pitch, uint32_t group)
		{
			return HostCall("AudioPlayOneShotInGroup", false, [&]()
			{
				constexpr const char* function = "AudioPlayOneShotInGroup";
				ScriptSystem* system = ResolveContext(context, function);
				const std::optional<AudioGroup> audioGroup = system ? ReadAudioGroup(*system, group, function) : std::nullopt;
				IAudioPlayback* audio = audioGroup ? RequireAudio(*system, function) : nullptr;
				if (!audio || !ValidateOneShot(*system, clip, volume, pitch, function))
					return false;
				bool played = false;
				if (position)
				{
					const std::optional<glm::vec3> worldPosition = ReadVector3(*system, position, "position", function);
					if (!worldPosition)
						return false;
					played = audio->PlayOneShotAt(AssetHandle(clip), *worldPosition, volume, pitch, *audioGroup);
				}
				else
				{
					played = audio->PlayOneShot(AssetHandle(clip), volume, pitch, *audioGroup);
				}
				if (!played)
				{
					system->ReportProblem(function, fmt::format("clip {} cannot play (it failed to load, or there is no audio output)",
						AssetHandle(clip).ToString()));
				}
				return played;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Game flow
		////////////////////////////////////////////////////////////////////////////////

		void HostQuitGame(StrataScriptContext* context, int32_t exitCode)
		{
			HostCallVoid("QuitGame", [&]()
			{
				if (ScriptSystem* system = ResolveContext(context, "QuitGame"))
					system->GetScene().RequestQuit(exitCode);
			});
		}

		bool HostLoadScene(StrataScriptContext* context, StrataScriptAssetHandle scene)
		{
			return HostCall("LoadScene", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "LoadScene");
				if (!system)
					return false;
				// The null handle restarts the running scene, whatever it was loaded from.
				if (scene != 0)
				{
					AssetManagerBase* manager = RequireAssetManager(*system, "LoadScene");
					if (!manager)
						return false;
					if (manager->GetAssetType(AssetHandle(scene)) != AssetType::Scene)
					{
						system->ReportProblem("LoadScene", fmt::format("asset {} is not a scene", AssetHandle(scene).ToString()));
						return false;
					}
				}
				system->GetScene().RequestSceneLoad(UUID(scene));
				return true;
			});
		}

		uint64_t HostGetGameTitle(StrataScriptContext* context, char* buffer, uint64_t capacity)
		{
			return HostCall("GetGameTitle", uint64_t(0), [&]() -> uint64_t
			{
				ScriptSystem* system = ResolveContext(context, "GetGameTitle");
				// Without a program that names its game (a scene played by a tool) there is no title: an answer, not a mistake.
				IGameTitle* game = system ? EngineServices::Get<IGameTitle>() : nullptr;
				return game ? CopyText(game->GetTitle(), buffer, capacity) : 0;
			});
		}

		StrataScriptAssetHandle HostGetRunningScene(StrataScriptContext* context)
		{
			return HostCall("GetRunningScene", StrataScriptAssetHandle(0), [&]() -> StrataScriptAssetHandle
			{
				ScriptSystem* system = ResolveContext(context, "GetRunningScene");
				return system ? static_cast<uint64_t>(system->GetScene().GetSourceAsset()) : 0;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Scene streaming
		////////////////////////////////////////////////////////////////////////////////

		uint64_t HostLoadSceneAdditive(StrataScriptContext* context, StrataScriptAssetHandle scene)
		{
			return HostCall("LoadSceneAdditive", uint64_t(0), [&]() -> uint64_t
			{
				ScriptSystem* system = ResolveContext(context, "LoadSceneAdditive");
				AssetManagerBase* manager = system ? RequireAssetManager(*system, "LoadSceneAdditive") : nullptr;
				if (!manager)
					return 0;
				const AssetHandle handle(scene);
				if (manager->GetAssetType(handle) != AssetType::Scene)
				{
					system->ReportProblem("LoadSceneAdditive", scene == 0 ? std::string("the asset is null")
						: fmt::format("asset {} is not a scene", handle.ToString()));
					return 0;
				}
				std::string error;
				const SubSceneID id = system->GetScene().LoadSubScene(handle, {}, &error);
				if (id == 0)
					system->ReportProblem("LoadSceneAdditive", fmt::format("scene {} cannot be loaded: {}", handle.ToString(), error));
				return id;
			});
		}

		bool HostUnloadSubScene(StrataScriptContext* context, uint64_t subScene)
		{
			return HostCall("UnloadSubScene", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "UnloadSubScene");
				// Unloading what is gone (e.g. twice) is no misuse: just false.
				return system && system->GetScene().UnloadSubScene(subScene);
			});
		}

		bool HostIsSubSceneLoaded(StrataScriptContext* context, uint64_t subScene)
		{
			return HostCall("IsSubSceneLoaded", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "IsSubSceneLoaded");
				return system && system->GetScene().IsSubSceneLoaded(subScene);
			});
		}

		float HostGetSceneLoadProgress(StrataScriptContext* context)
		{
			return HostCall("GetSceneLoadProgress", -1.0f, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetSceneLoadProgress");
				const std::optional<float> progress = system ? system->GetScene().GetSceneLoadProgress() : std::nullopt;
				return progress.value_or(-1.0f);
			});
		}

		float HostGetAssetLoadProgress(StrataScriptContext* context, StrataScriptAssetHandle asset)
		{
			return HostCall("GetAssetLoadProgress", -1.0f, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetAssetLoadProgress");
				AssetManagerBase* manager = system ? RequireAssetManager(*system, "GetAssetLoadProgress") : nullptr;
				if (!manager)
					return -1.0f;
				const float progress = system->GetAssetLoadProgress(*manager, AssetHandle(asset));
				if (progress < 0.0f)
					system->ReportProblem("GetAssetLoadProgress", asset == 0 ? std::string("the asset is null")
						: fmt::format("asset {} does not exist", AssetHandle(asset).ToString()));
				return progress;
			});
		}

		uint32_t HostInstantiateMany(StrataScriptContext* context, StrataScriptAssetHandle asset, uint32_t count, const float* transforms,
			StrataScriptEntityID parent, StrataScriptEntityID* outEntities)
		{
			return HostCall("InstantiateMany", uint32_t(0), [&]() -> uint32_t
			{
				ScriptSystem* system = ResolveContext(context, "InstantiateMany");
				AssetManagerBase* manager = system ? RequireAssetManager(*system, "InstantiateMany") : nullptr;
				if (!manager || count == 0)
					return 0;
				if (!transforms || !outEntities)
				{
					system->ReportProblem("InstantiateMany", "the transforms or the entity array are null");
					return 0;
				}
				if (count > Scene::c_MaxEntities)
				{
					system->ReportProblem("InstantiateMany", fmt::format("{} instances are more than a scene holds", count));
					return 0;
				}

				const AssetHandle handle(asset);
				const AssetType type = manager->GetAssetType(handle);
				if (type != AssetType::Prefab && type != AssetType::Model)
				{
					system->ReportProblem("InstantiateMany", asset == 0 ? std::string("the asset is null")
						: fmt::format("asset {} is not a prefab or model", handle.ToString()));
					return 0;
				}
				Entity parentEntity;
				if (parent != 0 && !(parentEntity = RequireEntity(*system, parent, "InstantiateMany")))
					return 0;

				// Module memory is read once, into engine memory, before anything is created.
				std::vector<glm::mat4> matrices(count);
				for (uint32_t index = 0; index < count; index++)
				{
					const float* values = transforms + static_cast<size_t>(index) * 16;
					for (uint32_t element = 0; element < 16; element++)
					{
						if (!std::isfinite(values[element]))
						{
							system->ReportProblem("InstantiateMany", fmt::format("transform {} is not finite", index));
							return 0;
						}
					}
					matrices[index] = glm::make_mat4(values);
				}

				// Never waits for loading, as Instantiate.
				const Ref<Asset> loaded = manager->GetAsset(handle, AssetPriority::High);
				if (!loaded)
				{
					if (manager->GetAssetState(handle) == AssetState::Failed)
						system->ReportProblem("InstantiateMany", fmt::format("asset {} failed to load: {}", handle.ToString(), manager->GetAssetError(handle)));
					else
						system->ReportProblem("InstantiateMany", fmt::format("asset {} is not loaded yet (its load was started); request assets early "
							"(Assets::RequestLoad, Assets::GetLoadProgress) and instantiate them once they are loaded", handle.ToString()));
					return 0;
				}
				if (loaded->GetType() != AssetType::Prefab && loaded->GetType() != AssetType::Model)
				{
					system->ReportProblem("InstantiateMany", fmt::format("asset {} is not a prefab or model", handle.ToString()));
					return 0;
				}

				std::string error;
				const std::vector<Entity> roots = std::static_pointer_cast<EntityTemplate>(loaded)->InstantiateMany(system->GetScene(), matrices, parentEntity, &error);
				if (roots.size() != count)
				{
					system->ReportProblem("InstantiateMany", error.empty() ? fmt::format("asset {} contains no entities", handle.ToString())
						: fmt::format("asset {} could not be instantiated: {}", handle.ToString(), error));
					return 0;
				}
				for (uint32_t index = 0; index < count; index++)
					outEntities[index] = static_cast<uint64_t>(roots[index].GetUUID());
				// Scripts of the new entities exist when this returns, as for Instantiate.
				system->CreatePendingInstances();
				return count;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Animation
		////////////////////////////////////////////////////////////////////////////////

		// The scene's animator service (Scene/SceneServices.h), reporting when the scene plays without animation.
		IAnimatorControl* RequireAnimation(ScriptSystem& system, const char* function)
		{
			IAnimatorControl* animation = system.GetScene().GetService<IAnimatorControl>();
			if (!animation)
				system.ReportProblem(function, c_WithoutAnimation);
			return animation;
		}

		// The entity whose Animator a function acts on, reporting why there is none.
		Entity RequireAnimator(ScriptSystem& system, IAnimatorControl& animation, StrataScriptEntityID id, const char* function)
		{
			const Entity entity = RequireEntity(system, id, function);
			if (entity && !animation.HasAnimator(entity))
			{
				system.ReportProblem(function, fmt::format("'{}' has no Animator component", entity.GetName()));
				return {};
			}
			return entity;
		}

		template<typename Result, typename Action>
		Result ControlAnimator(StrataScriptContext* context, StrataScriptEntityID entity, const char* function, Result failure, Action&& action)
		{
			return HostCall(function, failure, [&]() -> Result
			{
				ScriptSystem* system = ResolveContext(context, function);
				IAnimatorControl* animation = system ? RequireAnimation(*system, function) : nullptr;
				const Entity animator = animation ? RequireAnimator(*system, *animation, entity, function) : Entity();
				return animator ? action(*system, *animation, animator) : failure;
			});
		}

		bool HostAnimatorPlay(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString state)
		{
			return ControlAnimator(context, entity, "AnimatorPlay", false, [&](ScriptSystem& system, IAnimatorControl& animation, Entity animator)
			{
				const std::string_view name = ScriptStringView(state);
				if (animation.Play(animator, name))
					return true;
				system.ReportProblem("AnimatorPlay", fmt::format("the animator of '{}' has no controller with a state '{}'", animator.GetName(), name));
				return false;
			});
		}

		bool HostAnimatorPlayClip(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptAssetHandle clip)
		{
			return ControlAnimator(context, entity, "AnimatorPlayClip", false, [&](ScriptSystem& system, IAnimatorControl& animation, Entity animator)
			{
				if (animation.PlayClip(animator, AssetHandle(clip)))
					return true;
				system.ReportProblem("AnimatorPlayClip", fmt::format("asset {} is not an animation clip", AssetHandle(clip).ToString()));
				return false;
			});
		}

		bool HostAnimatorCrossFade(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString state, float seconds)
		{
			return ControlAnimator(context, entity, "AnimatorCrossFade", false, [&](ScriptSystem& system, IAnimatorControl& animation, Entity animator)
			{
				const std::string_view name = ScriptStringView(state);
				if (!std::isfinite(seconds) || seconds < 0.0f)
				{
					system.ReportProblem("AnimatorCrossFade", "the duration must be finite and not negative");
					return false;
				}
				if (animation.CrossFade(animator, name, seconds))
					return true;
				system.ReportProblem("AnimatorCrossFade", fmt::format("the animator of '{}' has no controller with a state '{}'", animator.GetName(), name));
				return false;
			});
		}

		// Sets a parameter through `set`, reporting a parameter the animator's controller does not have with that type.
		template<typename Set>
		bool SetAnimatorParameter(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter, const char* function,
			const char* type, Set&& set)
		{
			return ControlAnimator(context, entity, function, false, [&](ScriptSystem& system, IAnimatorControl& animation, Entity animator)
			{
				const std::string_view name = ScriptStringView(parameter);
				if (set(animation, animator, name))
					return true;
				system.ReportProblem(function, fmt::format("the animator of '{}' has no {} parameter '{}' (or the value is not finite)", animator.GetName(), type, name));
				return false;
			});
		}

		bool HostAnimatorSetFloat(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter, float value)
		{
			return SetAnimatorParameter(context, entity, parameter, "AnimatorSetFloat", "float",
				[value](IAnimatorControl& animation, Entity animator, std::string_view name) { return animation.SetFloat(animator, name, value); });
		}

		bool HostAnimatorSetBool(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter, bool value)
		{
			return SetAnimatorParameter(context, entity, parameter, "AnimatorSetBool", "bool",
				[value](IAnimatorControl& animation, Entity animator, std::string_view name) { return animation.SetBool(animator, name, value); });
		}

		bool HostAnimatorSetTrigger(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter)
		{
			return SetAnimatorParameter(context, entity, parameter, "AnimatorSetTrigger", "trigger",
				[](IAnimatorControl& animation, Entity animator, std::string_view name) { return animation.SetTrigger(animator, name); });
		}

		bool HostAnimatorResetTrigger(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter)
		{
			return SetAnimatorParameter(context, entity, parameter, "AnimatorResetTrigger", "trigger",
				[](IAnimatorControl& animation, Entity animator, std::string_view name) { return animation.ResetTrigger(animator, name); });
		}

		bool HostAnimatorSetSpeed(StrataScriptContext* context, StrataScriptEntityID entity, float speed)
		{
			return ControlAnimator(context, entity, "AnimatorSetSpeed", false, [&](ScriptSystem& system, IAnimatorControl& animation, Entity animator)
			{
				if (animation.SetSpeed(animator, speed))
					return true;
				system.ReportProblem("AnimatorSetSpeed", "the speed must be finite and at most 100 in magnitude");
				return false;
			});
		}

		uint64_t HostAnimatorGetCurrentState(StrataScriptContext* context, StrataScriptEntityID entity, char* buffer, uint64_t capacity)
		{
			return ControlAnimator(context, entity, "AnimatorGetCurrentState", uint64_t(0), [&](ScriptSystem&, IAnimatorControl& animation, Entity animator)
			{
				const std::optional<std::string> state = animation.GetCurrentState(animator);
				return state ? CopyText(*state, buffer, capacity) : uint64_t(0);
			});
		}

		float HostAnimatorGetNormalizedTime(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlAnimator(context, entity, "AnimatorGetNormalizedTime", 0.0f,
				[](ScriptSystem&, IAnimatorControl& animation, Entity animator) { return animation.GetNormalizedTime(animator); });
		}

		bool HostAnimatorIsInTransition(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlAnimator(context, entity, "AnimatorIsInTransition", false,
				[](ScriptSystem&, IAnimatorControl& animation, Entity animator) { return animation.IsInTransition(animator); });
		}

		bool HostAnimatorGetJointTransform(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString joint, StrataScriptTransform* outTransform)
		{
			return ControlAnimator(context, entity, "AnimatorGetJointTransform", false, [&](ScriptSystem& system, IAnimatorControl& animation, Entity animator)
			{
				if (!outTransform)
					return false;
				const std::string_view name = ScriptStringView(joint);
				const std::optional<glm::mat4> transform = animation.GetJointTransform(animator, name);
				if (!transform)
				{
					system.ReportProblem("AnimatorGetJointTransform", fmt::format("the animator of '{}' has no pose with a joint '{}'", animator.GetName(), name));
					return false;
				}
				glm::vec3 translation, scale;
				glm::quat rotation;
				if (!Math::DecomposeTransform(*transform, translation, rotation, scale))
				{
					system.ReportProblem("AnimatorGetJointTransform", fmt::format("the transform of joint '{}' of '{}' is degenerate", name, animator.GetName()));
					return false;
				}
				WriteTransform(translation, rotation, scale, *outTransform);
				return true;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// The game's window and save files (engine services of the program running the game)
		////////////////////////////////////////////////////////////////////////////////

		IGameWindow* RequireGameWindow(ScriptSystem& system, const char* function)
		{
			IGameWindow* window = EngineServices::Get<IGameWindow>();
			if (!window)
				system.ReportProblem(function, "the program running the game has no window to change");
			return window;
		}

		static_assert(StrataScriptWindowMode_Windowed == static_cast<uint32_t>(GameWindowMode::Windowed)
			&& StrataScriptWindowMode_Fullscreen == static_cast<uint32_t>(GameWindowMode::Fullscreen)
			&& StrataScriptWindowMode_Borderless == static_cast<uint32_t>(GameWindowMode::Borderless), "The window modes are the ABI's");

		bool HostSetWindowMode(StrataScriptContext* context, uint32_t mode)
		{
			return HostCall("SetWindowMode", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "SetWindowMode");
				IGameWindow* window = system ? RequireGameWindow(*system, "SetWindowMode") : nullptr;
				if (!window)
					return false;
				if (mode > StrataScriptWindowMode_Borderless)
				{
					system->ReportProblem("SetWindowMode", fmt::format("{} is no window mode (0 windowed, 1 fullscreen, 2 borderless)", mode));
					return false;
				}
				return window->SetWindowMode(static_cast<GameWindowMode>(mode));
			});
		}

		bool HostSetResolution(StrataScriptContext* context, uint32_t width, uint32_t height)
		{
			return HostCall("SetResolution", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "SetResolution");
				IGameWindow* window = system ? RequireGameWindow(*system, "SetResolution") : nullptr;
				if (!window)
					return false;
				if (width == 0 || height == 0 || width > IGameWindow::c_MaxResolution || height > IGameWindow::c_MaxResolution)
				{
					system->ReportProblem("SetResolution", fmt::format("{}x{} is no resolution (1 to {} pixels per side)", width, height, IGameWindow::c_MaxResolution));
					return false;
				}
				return window->SetResolution(width, height);
			});
		}

		bool HostSetVSync(StrataScriptContext* context, bool enabled)
		{
			return HostCall("SetVSync", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "SetVSync");
				IGameWindow* window = system ? RequireGameWindow(*system, "SetVSync") : nullptr;
				return window && window->SetVSync(enabled);
			});
		}

		bool HostGetWindowSize(StrataScriptContext* context, uint32_t outSize[2])
		{
			return HostCall("GetWindowSize", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetWindowSize");
				if (!system)
					return false;
				if (!outSize)
				{
					system->ReportProblem("GetWindowSize", "the output pointer is null");
					return false;
				}
				IGameWindow* window = RequireGameWindow(*system, "GetWindowSize");
				if (!window)
					return false;
				const GameWindowState state = window->GetState();
				outSize[0] = state.Width;
				outSize[1] = state.Height;
				return true;
			});
		}

		bool HostIsGameFocused(StrataScriptContext* context)
		{
			return HostCall("IsGameFocused", true, [&]()
			{
				if (!ResolveContext(context, "IsGameFocused"))
					return true;
				// A program without a window service (a tool running the scene) has none to leave.
				IGameWindow* window = EngineServices::Get<IGameWindow>();
				return !window || window->GetState().Focused;
			});
		}

		// The game's save directory, reporting when the program running the game keeps no save files.
		std::optional<std::filesystem::path> RequireSaveDirectory(ScriptSystem& system, const char* function)
		{
			IGameSaves* saves = EngineServices::Get<IGameSaves>();
			std::optional<std::filesystem::path> directory = saves ? saves->GetSaveDirectory() : std::nullopt;
			if (!directory)
				system.ReportProblem(function, "the program running the game has no save directory (the editor keeps saves in its open project)");
			return directory;
		}

		bool HostWriteSaveFile(StrataScriptContext* context, StrataScriptString name, const void* data, uint64_t size)
		{
			return HostCall("WriteSaveFile", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "WriteSaveFile");
				if (!system)
					return false;
				if (!data && size > 0)
				{
					system->ReportProblem("WriteSaveFile", "the data pointer is null");
					return false;
				}
				const std::optional<std::filesystem::path> directory = RequireSaveDirectory(*system, "WriteSaveFile");
				if (!directory)
					return false;
				if (size > SaveFiles::c_MaxFileSize)
				{
					system->ReportProblem("WriteSaveFile", fmt::format("{} bytes are more than a save file may hold ({} bytes)", size, SaveFiles::c_MaxFileSize));
					return false;
				}
				std::string error;
				const std::span<const uint8_t> bytes(static_cast<const uint8_t*>(data), static_cast<size_t>(size));
				if (!SaveFiles::Write(*directory, ScriptStringView(name), bytes, &error))
				{
					system->ReportProblem("WriteSaveFile", error);
					return false;
				}
				return true;
			});
		}

		bool HostReadSaveFile(StrataScriptContext* context, StrataScriptString name, void* buffer, uint64_t capacity, uint64_t* outSize)
		{
			return HostCall("ReadSaveFile", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "ReadSaveFile");
				if (!system)
					return false;
				if (!outSize)
				{
					system->ReportProblem("ReadSaveFile", "the size pointer is null");
					return false;
				}
				const std::optional<std::filesystem::path> directory = RequireSaveDirectory(*system, "ReadSaveFile");
				if (!directory)
					return false;
				const std::string_view saveName = ScriptStringView(name);
				if (std::optional<std::string> problem = SaveFiles::ValidateName(saveName))
				{
					system->ReportProblem("ReadSaveFile", *problem);
					return false;
				}
				// A save that does not exist (yet) is an answer, not a mistake.
				if (!SaveFiles::Exists(*directory, saveName))
					return false;
				std::string error;
				const std::optional<std::vector<uint8_t>> bytes = SaveFiles::Read(*directory, saveName, &error);
				if (!bytes)
				{
					system->ReportProblem("ReadSaveFile", error);
					return false;
				}
				*outSize = bytes->size();
				if (buffer && capacity > 0)
					std::memcpy(buffer, bytes->data(), static_cast<size_t>(std::min<uint64_t>(capacity, bytes->size())));
				return true;
			});
		}

		bool HostDeleteSaveFile(StrataScriptContext* context, StrataScriptString name)
		{
			return HostCall("DeleteSaveFile", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "DeleteSaveFile");
				const std::optional<std::filesystem::path> directory = system ? RequireSaveDirectory(*system, "DeleteSaveFile") : std::nullopt;
				if (!directory)
					return false;
				const std::string_view saveName = ScriptStringView(name);
				if (std::optional<std::string> problem = SaveFiles::ValidateName(saveName))
				{
					system->ReportProblem("DeleteSaveFile", *problem);
					return false;
				}
				// Deleting what is not there leaves nothing to do; other failures are reported.
				if (!SaveFiles::Exists(*directory, saveName))
					return false;
				std::string error;
				if (!SaveFiles::Delete(*directory, saveName, &error))
				{
					system->ReportProblem("DeleteSaveFile", error);
					return false;
				}
				return true;
			});
		}

		uint64_t HostListSaveFiles(StrataScriptContext* context, char* buffer, uint64_t capacity)
		{
			return HostCall("ListSaveFiles", uint64_t(0), [&]() -> uint64_t
			{
				ScriptSystem* system = ResolveContext(context, "ListSaveFiles");
				const std::optional<std::filesystem::path> directory = system ? RequireSaveDirectory(*system, "ListSaveFiles") : std::nullopt;
				if (!directory)
					return 0;
				std::string text;
				for (const std::string& saveName : SaveFiles::List(*directory))
				{
					text += saveName;
					text += '\n';
				}
				return CopyText(text, buffer, capacity);
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Collision layers
		////////////////////////////////////////////////////////////////////////////////

		// The layer matrix is the scene's copy of the project's (Scene::GetPhysicsLayers); the physics system applies changes
		// before its next step (also when the scene plays without physics yet: a world created later starts with the matrix).
		bool HostPhysicsSetLayersCollide(StrataScriptContext* context, uint32_t layerA, uint32_t layerB, bool collide)
		{
			return HostCall("PhysicsSetLayersCollide", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "PhysicsSetLayersCollide");
				if (!system)
					return false;
				if (layerA >= c_PhysicsLayerCount || layerB >= c_PhysicsLayerCount)
				{
					system->ReportProblem("PhysicsSetLayersCollide",
						fmt::format("layers {} and {}: layers range from 0 to {}", layerA, layerB, c_PhysicsLayerCount - 1));
					return false;
				}
				system->GetScene().GetPhysicsLayers().SetCollide(layerA, layerB, collide);
				return true;
			});
		}

		bool HostPhysicsGetLayersCollide(StrataScriptContext* context, uint32_t layerA, uint32_t layerB)
		{
			return HostCall("PhysicsGetLayersCollide", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "PhysicsGetLayersCollide");
				return system && system->GetScene().GetPhysicsLayers().DoCollide(layerA, layerB);
			});
		}

		int32_t HostPhysicsGetLayerIndex(StrataScriptContext* context, StrataScriptString name)
		{
			return HostCall("PhysicsGetLayerIndex", int32_t(-1), [&]() -> int32_t
			{
				ScriptSystem* system = ResolveContext(context, "PhysicsGetLayerIndex");
				if (!system)
					return -1;
				// An unknown name is an answer (-1), not misuse: games look layers up that a project may not name.
				const std::optional<uint32_t> layer = system->GetScene().GetPhysicsLayers().FindLayer(ScriptStringView(name));
				return layer ? static_cast<int32_t>(*layer) : -1;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Game UI
		////////////////////////////////////////////////////////////////////////////////

		// The scene's game UI (Scene/SceneServices.h), reporting when the scene plays without it.
		IUIControl* RequireUI(ScriptSystem& system, const char* function)
		{
			IUIControl* ui = system.GetScene().GetService<IUIControl>();
			if (!ui)
				system.ReportProblem(function, "the scene plays without the game UI");
			return ui;
		}

		// Runs an element function of the game UI on an entity the script names; the service's reason is reported when it
		// fails.
		template<typename Result, typename Action>
		Result ControlUIElement(StrataScriptContext* context, StrataScriptEntityID entity, const char* function, Result failure, Action&& action)
		{
			return HostCall(function, failure, [&]() -> Result
			{
				ScriptSystem* system = ResolveContext(context, function);
				IUIControl* ui = system ? RequireUI(*system, function) : nullptr;
				const Entity element = ui ? RequireEntity(*system, entity, function) : Entity();
				if (!element)
					return failure;
				std::string error;
				std::optional<Result> result = action(*ui, element, error);
				if (!result)
				{
					system->ReportProblem(function, error);
					return failure;
				}
				return *result;
			});
		}

		uint64_t HostUIGetText(StrataScriptContext* context, StrataScriptEntityID entity, char* buffer, uint64_t capacity)
		{
			return ControlUIElement(context, entity, "UIGetText", uint64_t(0), [&](IUIControl& ui, Entity element, std::string& error) -> std::optional<uint64_t>
			{
				std::string text;
				if (!ui.GetText(element, text, &error))
					return std::nullopt;
				return CopyText(text, buffer, capacity);
			});
		}

		bool HostUISetText(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString text)
		{
			return ControlUIElement(context, entity, "UISetText", false, [&](IUIControl& ui, Entity element, std::string& error) -> std::optional<bool>
			{
				if (!ui.SetText(element, ScriptStringView(text), &error))
					return std::nullopt;
				return true;
			});
		}

		StrataScriptAssetHandle HostUIGetImage(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlUIElement(context, entity, "UIGetImage", StrataScriptAssetHandle(0), [&](IUIControl& ui, Entity element, std::string& error)
				-> std::optional<StrataScriptAssetHandle>
			{
				AssetHandle texture;
				if (!ui.GetImage(element, texture, &error))
					return std::nullopt;
				return static_cast<StrataScriptAssetHandle>(static_cast<uint64_t>(texture));
			});
		}

		bool HostUISetImage(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptAssetHandle texture)
		{
			return ControlUIElement(context, entity, "UISetImage", false, [&](IUIControl& ui, Entity element, std::string& error) -> std::optional<bool>
			{
				if (!ui.SetImage(element, AssetHandle(texture), &error))
					return std::nullopt;
				return true;
			});
		}

		bool HostUIGetColor(StrataScriptContext* context, StrataScriptEntityID entity, float outColor[4])
		{
			return ControlUIElement(context, entity, "UIGetColor", false, [&](IUIControl& ui, Entity element, std::string& error) -> std::optional<bool>
			{
				if (!outColor)
				{
					error = "the output pointer is null";
					return std::nullopt;
				}
				glm::vec4 color(0.0f);
				if (!ui.GetColor(element, color, &error))
					return std::nullopt;
				for (int index = 0; index < 4; index++)
					outColor[index] = color[index];
				return true;
			});
		}

		bool HostUISetColor(StrataScriptContext* context, StrataScriptEntityID entity, const float color[4])
		{
			return ControlUIElement(context, entity, "UISetColor", false, [&](IUIControl& ui, Entity element, std::string& error) -> std::optional<bool>
			{
				if (!color)
				{
					error = "the color pointer is null";
					return std::nullopt;
				}
				if (!ui.SetColor(element, glm::vec4(color[0], color[1], color[2], color[3]), &error))
					return std::nullopt;
				return true;
			});
		}

		bool HostUIIsInteractable(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlUIElement(context, entity, "UIIsInteractable", false, [&](IUIControl& ui, Entity element, std::string& error) -> std::optional<bool>
			{
				bool interactable = false;
				if (!ui.IsInteractable(element, interactable, &error))
					return std::nullopt;
				return interactable;
			});
		}

		bool HostUISetInteractable(StrataScriptContext* context, StrataScriptEntityID entity, bool interactable)
		{
			return ControlUIElement(context, entity, "UISetInteractable", false, [&](IUIControl& ui, Entity element, std::string& error) -> std::optional<bool>
			{
				if (!ui.SetInteractable(element, interactable, &error))
					return std::nullopt;
				return true;
			});
		}

		float HostUIGetValue(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlUIElement(context, entity, "UIGetValue", 0.0f, [&](IUIControl& ui, Entity element, std::string& error) -> std::optional<float>
			{
				float value = 0.0f;
				if (!ui.GetValue(element, value, &error))
					return std::nullopt;
				return value;
			});
		}

		bool HostUISetValue(StrataScriptContext* context, StrataScriptEntityID entity, float value)
		{
			return ControlUIElement(context, entity, "UISetValue", false, [&](IUIControl& ui, Entity element, std::string& error) -> std::optional<bool>
			{
				if (!ui.SetValue(element, value, &error))
					return std::nullopt;
				return true;
			});
		}

		StrataScriptEntityID HostUIGetFocus(StrataScriptContext* context)
		{
			return HostCall("UIGetFocus", StrataScriptEntityID(0), [&]() -> StrataScriptEntityID
			{
				ScriptSystem* system = ResolveContext(context, "UIGetFocus");
				IUIControl* ui = system ? RequireUI(*system, "UIGetFocus") : nullptr;
				const Entity focused = ui ? ui->GetFocus() : Entity();
				return focused ? static_cast<uint64_t>(focused.GetUUID()) : 0;
			});
		}

		bool HostUISetFocus(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return HostCall("UISetFocus", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "UISetFocus");
				IUIControl* ui = system ? RequireUI(*system, "UISetFocus") : nullptr;
				if (!ui)
					return false;
				// 0 clears the focus; other ids must name an entity.
				const Entity selectable = entity != 0 ? RequireEntity(*system, entity, "UISetFocus") : Entity();
				if (entity != 0 && !selectable)
					return false;
				std::string error;
				if (ui->SetFocus(selectable, &error))
					return true;
				system->ReportProblem("UISetFocus", error);
				return false;
			});
		}

		bool HostUIIsPointerOverUI(StrataScriptContext* context)
		{
			return HostCall("UIIsPointerOverUI", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "UIIsPointerOverUI");
				// A scene without the game UI has no UI under the pointer: an answer, not misuse.
				IUIControl* ui = system ? system->GetScene().GetService<IUIControl>() : nullptr;
				return ui && ui->IsPointerOverUI();
			});
		}

		template<typename Query>
		bool QueryUIAction(StrataScriptContext* context, uint32_t action, const char* function, Query&& query)
		{
			return HostCall(function, false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, function);
				if (!system)
					return false;
				if (action > StrataScriptUIAction_Right)
				{
					system->ReportProblem(function, fmt::format("{} is not a UI action (0 to {})", action, static_cast<uint32_t>(StrataScriptUIAction_Right)));
					return false;
				}
				IUIControl* ui = system->GetScene().GetService<IUIControl>();
				return ui && query(*ui);
			});
		}

		bool HostUIIsActionPressed(StrataScriptContext* context, uint32_t action)
		{
			return QueryUIAction(context, action, "UIIsActionPressed", [action](IUIControl& ui) { return ui.IsActionPressed(action); });
		}

		bool HostUIIsActionDown(StrataScriptContext* context, uint32_t action)
		{
			return QueryUIAction(context, action, "UIIsActionDown", [action](IUIControl& ui) { return ui.IsActionDown(action); });
		}

		float HostGetUnscaledDeltaTime(StrataScriptContext* context)
		{
			return HostCall("GetUnscaledDeltaTime", 0.0f, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetUnscaledDeltaTime");
				return system ? system->GetScene().GetUnscaledDeltaTime() : 0.0f;
			});
		}

		double HostGetRealTime(StrataScriptContext* context)
		{
			return HostCall("GetRealTime", 0.0, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetRealTime");
				return system ? system->GetScene().GetUnscaledTime() : 0.0;
			});
		}

		uint64_t HostGetTypedText(StrataScriptContext* context, char* buffer, uint64_t capacity)
		{
			return HostCall("GetTypedText", uint64_t(0), [&]() -> uint64_t
			{
				ScriptSystem* system = ResolveContext(context, "GetTypedText");
				return system ? CopyText(Input::GetTypedText(), buffer, capacity) : 0;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// World streaming
		////////////////////////////////////////////////////////////////////////////////

		constexpr const char* c_WithoutWorld = "the scene streams no world (it has no active World component naming a World asset)";

		// The scene's world streaming (IWorldStreaming, Scene/SceneServices.h), reporting when the scene streams no world.
		IWorldStreaming* RequireWorld(ScriptSystem& system, const char* function)
		{
			IWorldStreaming* world = system.GetScene().GetService<IWorldStreaming>();
			if (!world || !world->IsStreaming())
			{
				system.ReportProblem(function, c_WithoutWorld);
				return nullptr;
			}
			return world;
		}

		// A region a script passes: its center and radius, reporting a missing or non-finite center or a bad radius.
		std::optional<std::pair<glm::vec3, float>> ReadRegion(ScriptSystem& system, const float* position, float radius, const char* function)
		{
			const std::optional<glm::vec3> center = ReadVector3(system, position, "position", function);
			if (!center)
				return std::nullopt;
			if (!std::isfinite(radius) || radius < 0.0f)
			{
				system.ReportProblem(function, fmt::format("the radius ({}) must be a finite number of at least 0", radius));
				return std::nullopt;
			}
			return std::pair<glm::vec3, float> { *center, radius };
		}

		uint64_t HostWorldRequestCellsAround(StrataScriptContext* context, const float* position, float radius)
		{
			return HostCall("WorldRequestCellsAround", uint64_t(0), [&]() -> uint64_t
			{
				ScriptSystem* system = ResolveContext(context, "WorldRequestCellsAround");
				IWorldStreaming* world = system ? RequireWorld(*system, "WorldRequestCellsAround") : nullptr;
				const std::optional<std::pair<glm::vec3, float>> region = world ? ReadRegion(*system, position, radius, "WorldRequestCellsAround") : std::nullopt;
				return region ? world->RequestCellsAround(region->first, region->second) : 0;
			});
		}

		bool HostWorldReleaseCells(StrataScriptContext* context, uint64_t request)
		{
			return HostCall("WorldReleaseCells", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "WorldReleaseCells");
				IWorldStreaming* world = system ? RequireWorld(*system, "WorldReleaseCells") : nullptr;
				if (!world)
					return false;
				if (!world->ReleaseCells(request))
				{
					system->ReportProblem("WorldReleaseCells", fmt::format("request {} is not held (never made, or released already)", request));
					return false;
				}
				return true;
			});
		}

		bool HostWorldIsLoadedAround(StrataScriptContext* context, const float* position, float radius)
		{
			return HostCall("WorldIsLoadedAround", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "WorldIsLoadedAround");
				IWorldStreaming* world = system ? RequireWorld(*system, "WorldIsLoadedAround") : nullptr;
				const std::optional<std::pair<glm::vec3, float>> region = world ? ReadRegion(*system, position, radius, "WorldIsLoadedAround") : std::nullopt;
				return region && world->IsLoadedAround(region->first, region->second);
			});
		}

		bool HostWorldSetLayerEnabled(StrataScriptContext* context, StrataScriptString layer, bool enabled)
		{
			return HostCall("WorldSetLayerEnabled", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "WorldSetLayerEnabled");
				IWorldStreaming* world = system ? RequireWorld(*system, "WorldSetLayerEnabled") : nullptr;
				if (!world)
					return false;
				const std::string_view name = ScriptStringView(layer);
				if (!world->SetLayerEnabled(name, enabled))
				{
					system->ReportProblem("WorldSetLayerEnabled", fmt::format("the world has no layer named '{}'", name));
					return false;
				}
				return true;
			});
		}

		int32_t HostWorldIsLayerEnabled(StrataScriptContext* context, StrataScriptString layer)
		{
			return HostCall("WorldIsLayerEnabled", int32_t(-1), [&]() -> int32_t
			{
				ScriptSystem* system = ResolveContext(context, "WorldIsLayerEnabled");
				IWorldStreaming* world = system ? RequireWorld(*system, "WorldIsLayerEnabled") : nullptr;
				if (!world)
					return -1;
				// An unknown name is an answer (-1), not misuse, as for collision layers.
				const std::optional<bool> enabled = world->IsLayerEnabled(ScriptStringView(layer));
				return enabled ? (*enabled ? 1 : 0) : -1;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Input actions
		////////////////////////////////////////////////////////////////////////////////

		// The project's actions as of the current input frame (InputActions, which the program running the game updates after the
		// frame's input). Unknown and ambiguous names are misuse: ReportProblem logs each distinct message once, so a script that
		// asks for the same wrong name every frame is reported once per function.

		std::optional<InputActionState> ReadActionState(ScriptSystem& system, StrataScriptString action, const char* function)
		{
			std::string error;
			std::optional<InputActionState> state = InputActions::GetState(ScriptStringView(action), &error);
			if (!state)
				system.ReportProblem(function, error);
			return state;
		}

		template<typename Query>
		bool QueryAction(StrataScriptContext* context, StrataScriptString action, const char* function, Query&& query)
		{
			return HostCall(function, false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, function);
				const std::optional<InputActionState> state = system ? ReadActionState(*system, action, function) : std::nullopt;
				return state && query(*state);
			});
		}

		bool HostInputIsActionDown(StrataScriptContext* context, StrataScriptString action)
		{
			return QueryAction(context, action, "InputIsActionDown", [](const InputActionState& state) { return state.Down; });
		}

		bool HostInputIsActionPressed(StrataScriptContext* context, StrataScriptString action)
		{
			return QueryAction(context, action, "InputIsActionPressed", [](const InputActionState& state) { return state.Pressed; });
		}

		bool HostInputIsActionReleased(StrataScriptContext* context, StrataScriptString action)
		{
			return QueryAction(context, action, "InputIsActionReleased", [](const InputActionState& state) { return state.Released; });
		}

		bool HostInputGetActionValue(StrataScriptContext* context, StrataScriptString action, float outValue[2])
		{
			return HostCall("InputGetActionValue", false, [&]()
			{
				if (outValue)
					WriteVector2(glm::vec2(0.0f), outValue);
				ScriptSystem* system = ResolveContext(context, "InputGetActionValue");
				if (!system)
					return false;
				if (!outValue)
				{
					system->ReportProblem("InputGetActionValue", "the output pointer is null");
					return false;
				}
				const std::optional<InputActionState> state = ReadActionState(*system, action, "InputGetActionValue");
				if (!state)
					return false;
				WriteVector2(state->Value, outValue);
				return true;
			});
		}

		bool HostInputSetActionMapEnabled(StrataScriptContext* context, StrataScriptString map, bool enabled)
		{
			return HostCall("InputSetActionMapEnabled", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "InputSetActionMapEnabled");
				if (!system)
					return false;
				std::string error;
				if (!InputActions::SetMapEnabled(ScriptStringView(map), enabled, &error))
				{
					system->ReportProblem("InputSetActionMapEnabled", error);
					return false;
				}
				return true;
			});
		}

		int32_t HostInputIsActionMapEnabled(StrataScriptContext* context, StrataScriptString map)
		{
			return HostCall("InputIsActionMapEnabled", int32_t(-1), [&]() -> int32_t
			{
				if (!ResolveContext(context, "InputIsActionMapEnabled"))
					return -1;
				// An unknown map is an answer (-1), not misuse, as for world and collision layers.
				const std::optional<bool> enabled = InputActions::IsMapEnabled(ScriptStringView(map));
				return enabled ? (*enabled ? 1 : 0) : -1;
			});
		}

		uint64_t HostInputGetActionBindings(StrataScriptContext* context, StrataScriptString action, char* buffer, uint64_t capacity)
		{
			return HostCall("InputGetActionBindings", uint64_t(0), [&]() -> uint64_t
			{
				ScriptSystem* system = ResolveContext(context, "InputGetActionBindings");
				if (!system)
					return 0;
				std::string error;
				const std::optional<std::vector<InputBinding>> bindings = InputActions::GetBindings(ScriptStringView(action), &error);
				if (!bindings)
				{
					system->ReportProblem("InputGetActionBindings", error);
					return 0;
				}
				std::string text;
				for (const InputBinding& binding : *bindings)
				{
					text += binding.ToString();
					text += '\n';
				}
				return CopyText(text, buffer, capacity);
			});
		}

		// Bindings each followed by '\n', the last one's optional (what InputGetActionBindings copies reads back); empty text is
		// no binding. Nullopt, with the reason, for a text that is no binding.
		std::optional<std::vector<InputBinding>> ParseScriptBindings(std::string_view text, std::string& outError)
		{
			std::vector<InputBinding> bindings;
			size_t start = 0;
			while (start < text.size())
			{
				const size_t end = std::min(text.find('\n', start), text.size());
				const std::string_view line = text.substr(start, end - start);
				std::string problem;
				const std::optional<InputBinding> binding = InputBinding::Parse(line, &problem);
				if (!binding)
				{
					// Quoted up to the longest binding there is: the rest of a longer line says nothing more.
					const bool cut = line.size() > InputBinding::c_MaxTextBytes;
					outError = fmt::format("'{}{}' is no binding: {}", StringUtils::MakeValidUTF8(line.substr(0, InputBinding::c_MaxTextBytes)),
						cut ? "..." : "", problem);
					return std::nullopt;
				}
				bindings.push_back(*binding);
				start = end + 1;
			}
			return bindings;
		}

		bool HostInputSetActionBindings(StrataScriptContext* context, StrataScriptString action, StrataScriptString bindings)
		{
			return HostCall("InputSetActionBindings", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "InputSetActionBindings");
				if (!system)
					return false;
				if (bindings.Size > 0 && ScriptStringView(bindings).empty())
				{
					system->ReportProblem("InputSetActionBindings", "the bindings text is not readable (a null pointer, or too long)");
					return false;
				}
				std::string error;
				const std::optional<std::string> name = InputActions::GetQualifiedName(ScriptStringView(action), &error);
				const std::optional<std::vector<InputBinding>> parsed = name ? ParseScriptBindings(ScriptStringView(bindings), error) : std::nullopt;
				if (!parsed)
				{
					system->ReportProblem("InputSetActionBindings", name ? fmt::format("{}: {}", *name, error) : error);
					return false;
				}
				if (!InputActions::SetBindings(*name, *parsed, &error))
				{
					system->ReportProblem("InputSetActionBindings", error);
					return false;
				}
				return true;
			});
		}

		bool HostInputResetActionBindings(StrataScriptContext* context, StrataScriptString action)
		{
			return HostCall("InputResetActionBindings", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "InputResetActionBindings");
				if (!system)
					return false;
				// An empty name resets every action: a name that cannot be read must not become one.
				if (action.Size > 0 && ScriptStringView(action).empty())
				{
					system->ReportProblem("InputResetActionBindings", "the action name is not readable (a null pointer, or too long)");
					return false;
				}
				std::string error;
				if (!InputActions::ResetBindings(ScriptStringView(action), &error))
				{
					system->ReportProblem("InputResetActionBindings", error);
					return false;
				}
				return true;
			});
		}

		bool HostInputSaveBindings(StrataScriptContext* context)
		{
			return HostCall("InputSaveBindings", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "InputSaveBindings");
				if (!system)
					return false;
				std::string error;
				if (!InputActions::SaveBindings(&error))
				{
					system->ReportProblem("InputSaveBindings", error);
					return false;
				}
				return true;
			});
		}

		// The binding capture is InputActions' one capture, shared with the editor's Input Actions page: the scripts poll and
		// cancel only the capture they started, while it is still the one that runs (ScriptSystem::GetBindingCapture).
		bool OwnsBindingCapture(const ScriptSystem& system)
		{
			return system.GetBindingCapture() != 0 && system.GetBindingCapture() == InputActions::GetCaptureId();
		}

		bool HostInputBeginBindingCapture(StrataScriptContext* context, uint32_t devices)
		{
			return HostCall("InputBeginBindingCapture", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "InputBeginBindingCapture");
				if (!system)
					return false;
				constexpr uint32_t c_KnownDevices = StrataScriptInputDevices_Keyboard | StrataScriptInputDevices_Mouse | StrataScriptInputDevices_Gamepad;
				if (devices == 0 || (devices & ~c_KnownDevices) != 0)
				{
					system->ReportProblem("InputBeginBindingCapture", fmt::format("the devices {:#x} are not a combination of Keyboard (1), Mouse (2) and "
						"Gamepad (4)", devices));
					return false;
				}
				InputCaptureDevices captureDevices;
				captureDevices.Keyboard = (devices & StrataScriptInputDevices_Keyboard) != 0;
				captureDevices.Mouse = (devices & StrataScriptInputDevices_Mouse) != 0;
				captureDevices.Gamepad = (devices & StrataScriptInputDevices_Gamepad) != 0;
				if (!InputActions::BeginCapture(captureDevices))
					return false;
				system->SetBindingCapture(InputActions::GetCaptureId());
				return true;
			});
		}

		uint64_t HostInputPollBindingCapture(StrataScriptContext* context, char* buffer, uint64_t capacity)
		{
			return HostCall("InputPollBindingCapture", uint64_t(0), [&]() -> uint64_t
			{
				ScriptSystem* system = ResolveContext(context, "InputPollBindingCapture");
				if (!system || !OwnsBindingCapture(*system))
					return 0;
				const std::optional<std::string>& binding = InputActions::GetCapturedBinding();
				if (!binding)
					return 0;
				const uint64_t size = binding->size();
				// The text buffer protocol: a caller without room for it asks again with a larger buffer, so it stays until then.
				if (!buffer || capacity < size)
					return size;
				CopyText(*binding, buffer, capacity);
				InputActions::TakeCapturedBinding();
				system->SetBindingCapture(0);
				return size;
			});
		}

		bool HostInputCancelBindingCapture(StrataScriptContext* context)
		{
			return HostCall("InputCancelBindingCapture", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "InputCancelBindingCapture");
				if (!system)
					return false;
				const bool listening = OwnsBindingCapture(*system) && InputActions::IsCapturing();
				// Also a binding captured but not polled: the scripts gave up on it.
				if (OwnsBindingCapture(*system))
					InputActions::CancelCapture();
				system->SetBindingCapture(0);
				return listening;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// The game's graphics options (the engine service IGameGraphics of the program running the game)
		////////////////////////////////////////////////////////////////////////////////

		// The size of StrataScriptGraphicsOptionInfo's first version: the least a module may pass.
		constexpr uint64_t c_GraphicsOptionInfoFirstSize = offsetof(StrataScriptGraphicsOptionInfo, Source) + sizeof(uint32_t);

		static_assert(StrataScriptGraphicsOptionSource_Project == static_cast<uint32_t>(GameGraphicsSource::Project)
			&& StrataScriptGraphicsOptionSource_Player == static_cast<uint32_t>(GameGraphicsSource::Player)
			&& StrataScriptGraphicsOptionSource_CommandLine == static_cast<uint32_t>(GameGraphicsSource::CommandLine)
			&& StrataScriptGraphicsOptionSource_Recommended == static_cast<uint32_t>(GameGraphicsSource::Recommended),
			"The graphics options' sources are the ABI's");

		IGameGraphics* RequireGameGraphics(ScriptSystem& system, const char* function)
		{
			IGameGraphics* graphics = EngineServices::Get<IGameGraphics>();
			if (!graphics || !graphics->GetSection())
			{
				system.ReportProblem(function, "the program running the game has no graphics options");
				return nullptr;
			}
			return graphics;
		}

		// The section's fields scripts reach as options: Bool, Int, Float and Enum (Renderer.Quality has no other kind).
		bool IsGraphicsOption(const SettingsField& field)
		{
			return field.Type == SettingsFieldType::Bool || field.Type == SettingsFieldType::Int || field.Type == SettingsFieldType::Float
				|| field.Type == SettingsFieldType::Enum;
		}

		uint32_t CountGraphicsOptions(const SettingsSection& section)
		{
			return static_cast<uint32_t>(std::count_if(section.Fields.begin(), section.Fields.end(), IsGraphicsOption));
		}

		// The option of an index, in field order (null out of range).
		const SettingsField* GetGraphicsOption(const SettingsSection& section, uint32_t index)
		{
			uint32_t option = 0;
			for (const SettingsField& field : section.Fields)
			{
				if (!IsGraphicsOption(field))
					continue;
				if (option == index)
					return &field;
				option++;
			}
			return nullptr;
		}

		// The option of a name, ignoring case (null for an unknown one).
		const SettingsField* FindGraphicsOption(const SettingsSection& section, std::string_view name)
		{
			for (const SettingsField& field : section.Fields)
			{
				if (IsGraphicsOption(field) && StringUtils::EqualsIgnoreCase(field.Name, name))
					return &field;
			}
			return nullptr;
		}

		std::string ListChoices(const SettingsField& field)
		{
			std::string choices;
			for (const std::string& choice : field.Options)
				choices += (choices.empty() ? "" : ", ") + choice;
			return choices;
		}

		// The option a script names, reporting an unreadable or unknown name.
		const SettingsField* RequireGraphicsOption(ScriptSystem& system, const SettingsSection& section, StrataScriptString option, const char* function)
		{
			const std::string_view name = ScriptStringView(option);
			if (name.empty())
			{
				system.ReportProblem(function, "the option's name is empty or not readable (a null pointer, or too long)");
				return nullptr;
			}
			const SettingsField* field = FindGraphicsOption(section, name);
			if (!field)
				system.ReportProblem(function, fmt::format("there is no graphics option '{}'", StringUtils::MakeValidUTF8(name)));
			return field;
		}

		uint32_t HostGraphicsGetOptionCount(StrataScriptContext* context)
		{
			return HostCall("GraphicsGetOptionCount", uint32_t(0), [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GraphicsGetOptionCount");
				IGameGraphics* graphics = system ? RequireGameGraphics(*system, "GraphicsGetOptionCount") : nullptr;
				return graphics ? CountGraphicsOptions(*graphics->GetSection()) : uint32_t(0);
			});
		}

		bool HostGraphicsDescribeOption(StrataScriptContext* context, uint32_t index, StrataScriptGraphicsOptionInfo* outInfo)
		{
			return HostCall("GraphicsDescribeOption", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GraphicsDescribeOption");
				IGameGraphics* graphics = system ? RequireGameGraphics(*system, "GraphicsDescribeOption") : nullptr;
				if (!graphics)
					return false;
				if (!outInfo)
				{
					system->ReportProblem("GraphicsDescribeOption", "the info pointer is null");
					return false;
				}
				if (outInfo->StructSize < c_GraphicsOptionInfoFirstSize)
				{
					system->ReportProblem("GraphicsDescribeOption", fmt::format("the info's StructSize {} is smaller than its first version's {} bytes",
						outInfo->StructSize, c_GraphicsOptionInfoFirstSize));
					return false;
				}
				const SettingsField* field = GetGraphicsOption(*graphics->GetSection(), index);
				if (!field)
				{
					system->ReportProblem("GraphicsDescribeOption", fmt::format("there is no option {} (the game has {})", index,
						CountGraphicsOptions(*graphics->GetSection())));
					return false;
				}
				// The strings point into the frozen registry's section, which outlives every module call.
				StrataScriptGraphicsOptionInfo info = {};
				info.Name = StrataScriptString { field->Name.data(), field->Name.size() };
				info.Title = StrataScriptString { field->Title.data(), field->Title.size() };
				info.Description = StrataScriptString { field->Description.data(), field->Description.size() };
				switch (field->Type)
				{
					case SettingsFieldType::Bool:
						info.Type = StrataScriptGraphicsOptionType_Bool;
						break;
					case SettingsFieldType::Int:
						info.Type = StrataScriptGraphicsOptionType_Int;
						info.Min = field->Min;
						info.Max = field->Max;
						break;
					case SettingsFieldType::Float:
						info.Type = StrataScriptGraphicsOptionType_Float;
						info.Min = field->Min;
						info.Max = field->Max;
						break;
					default:
						info.Type = StrataScriptGraphicsOptionType_Choice;
						info.ChoiceCount = static_cast<uint32_t>(field->Options.size());
						break;
				}
				info.Source = static_cast<uint32_t>(graphics->GetSource(field->Name).value_or(GameGraphicsSource::Project));
				// The module's struct may be older (smaller, never below the first version) or newer (larger) than the engine's.
				const uint32_t filled = static_cast<uint32_t>(std::min<uint64_t>(outInfo->StructSize, sizeof(StrataScriptGraphicsOptionInfo)));
				info.StructSize = filled;
				std::memcpy(outInfo, &info, filled);
				return true;
			});
		}

		bool HostGraphicsGetOption(StrataScriptContext* context, StrataScriptString option, StrataScriptValue* outValue, char* stringBuffer,
			uint64_t stringCapacity)
		{
			return HostCall("GraphicsGetOption", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GraphicsGetOption");
				IGameGraphics* graphics = system ? RequireGameGraphics(*system, "GraphicsGetOption") : nullptr;
				if (!graphics)
					return false;
				if (!outValue)
				{
					system->ReportProblem("GraphicsGetOption", "the output pointer is null");
					return false;
				}
				const SettingsField* field = RequireGraphicsOption(*system, *graphics->GetSection(), option, "GraphicsGetOption");
				if (!field)
					return false;
				const nlohmann::json& effective = graphics->GetEffectiveValue();
				const auto member = effective.find(field->Name);
				if (member == effective.end())
					return false;
				StrataScriptValue result = {};
				if (field->Type == SettingsFieldType::Bool && member->is_boolean())
				{
					result.Type = StrataScriptValueType_Bool;
					result.As.Bool = member->get<bool>();
				}
				else if (field->Type == SettingsFieldType::Int && member->is_number_integer())
				{
					result.Type = StrataScriptValueType_Int;
					result.As.Int = member->get<int64_t>();
				}
				else if (field->Type == SettingsFieldType::Float && member->is_number())
				{
					result.Type = StrataScriptValueType_Float;
					result.As.Float = member->get<float>();
				}
				else if (field->Type == SettingsFieldType::Enum && member->is_string())
				{
					// The choice's name goes into the caller's buffer; the size tells it whether the buffer was large enough.
					const std::string& text = member->get_ref<const std::string&>();
					CopyText(text, stringBuffer, stringCapacity);
					result.Type = StrataScriptValueType_String;
					result.As.String = StrataScriptString { stringBuffer, static_cast<uint64_t>(text.size()) };
				}
				else
				{
					return false;
				}
				*outValue = result;
				return true;
			});
		}

		bool HostGraphicsSetOption(StrataScriptContext* context, StrataScriptString option, const StrataScriptValue* value)
		{
			return HostCall("GraphicsSetOption", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GraphicsSetOption");
				IGameGraphics* graphics = system ? RequireGameGraphics(*system, "GraphicsSetOption") : nullptr;
				if (!graphics)
					return false;
				if (!value)
				{
					system->ReportProblem("GraphicsSetOption", "the value pointer is null");
					return false;
				}
				const SettingsField* field = RequireGraphicsOption(*system, *graphics->GetSection(), option, "GraphicsSetOption");
				if (!field)
					return false;
				// The value in the field's stored form; a type the option does not take is refused before the section sees it.
				nlohmann::json stored;
				std::string refused;
				switch (field->Type)
				{
					case SettingsFieldType::Bool:
						if (value->Type == StrataScriptValueType_Bool)
							stored = value->As.Bool;
						else
							refused = fmt::format("'{}' takes a Bool", field->Name);
						break;
					case SettingsFieldType::Int:
						if (value->Type == StrataScriptValueType_Int)
							stored = value->As.Int;
						else
							refused = fmt::format("'{}' takes an Int", field->Name);
						break;
					case SettingsFieldType::Float:
						// A float as the decimal it was written as (0.6f as 0.6, not as the double 0.6000000238418579): what the
						// players' file, editor.status and the Graphics Quality page show.
						if (value->Type == StrataScriptValueType_Float && std::isfinite(value->As.Float))
							stored = FloatToJson(value->As.Float);
						else if (value->Type == StrataScriptValueType_Int)
							stored = static_cast<double>(value->As.Int);
						else
							refused = fmt::format("'{}' takes a finite Float or an Int", field->Name);
						break;
					default:
					{
						// Choices are named: a number is no choice, whatever its position (their order may change).
						const std::string_view name = value->Type == StrataScriptValueType_String ? ScriptStringView(value->As.String) : std::string_view();
						if (name.empty())
							refused = fmt::format("'{}' takes the name of a choice ({})", field->Name, ListChoices(*field));
						else
							stored = std::string(name);
						break;
					}
				}
				if (!refused.empty())
				{
					system->ReportProblem("GraphicsSetOption", refused);
					return false;
				}
				std::string error;
				if (!graphics->SetOption(field->Name, stored, &error))
				{
					system->ReportProblem("GraphicsSetOption", fmt::format("{}: {}", field->Name, StringUtils::MakeValidUTF8(error)));
					return false;
				}
				return true;
			});
		}

		uint64_t HostGraphicsGetOptionChoice(StrataScriptContext* context, uint32_t index, uint32_t choice, char* buffer, uint64_t capacity)
		{
			return HostCall("GraphicsGetOptionChoice", uint64_t(0), [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GraphicsGetOptionChoice");
				IGameGraphics* graphics = system ? RequireGameGraphics(*system, "GraphicsGetOptionChoice") : nullptr;
				if (!graphics)
					return uint64_t(0);
				const SettingsField* field = GetGraphicsOption(*graphics->GetSection(), index);
				if (!field || field->Type != SettingsFieldType::Enum)
				{
					system->ReportProblem("GraphicsGetOptionChoice", field ? fmt::format("'{}' has no choices", field->Name)
						: fmt::format("there is no option {}", index));
					return uint64_t(0);
				}
				if (choice >= field->Options.size())
				{
					system->ReportProblem("GraphicsGetOptionChoice", fmt::format("'{}' has no choice {} (it has {})", field->Name, choice, field->Options.size()));
					return uint64_t(0);
				}
				return CopyText(field->Options[choice], buffer, capacity);
			});
		}

		bool HostGraphicsResetOptions(StrataScriptContext* context, StrataScriptString option)
		{
			return HostCall("GraphicsResetOptions", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GraphicsResetOptions");
				IGameGraphics* graphics = system ? RequireGameGraphics(*system, "GraphicsResetOptions") : nullptr;
				if (!graphics)
					return false;
				// An empty name resets every option: a name that cannot be read must not become one.
				const std::string_view name = ScriptStringView(option);
				if (option.Size > 0 && name.empty())
				{
					system->ReportProblem("GraphicsResetOptions", "the option's name is not readable (a null pointer, or too long)");
					return false;
				}
				std::string error;
				if (!graphics->ResetOptions(name, &error))
				{
					system->ReportProblem("GraphicsResetOptions", StringUtils::MakeValidUTF8(error));
					return false;
				}
				return true;
			});
		}

		bool HostGraphicsSaveOptions(StrataScriptContext* context)
		{
			return HostCall("GraphicsSaveOptions", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GraphicsSaveOptions");
				IGameGraphics* graphics = system ? RequireGameGraphics(*system, "GraphicsSaveOptions") : nullptr;
				if (!graphics)
					return false;
				std::string error;
				if (!graphics->SaveOptions(&error))
				{
					system->ReportProblem("GraphicsSaveOptions", error);
					return false;
				}
				return true;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Interpolation (Scene::SetInterpolation)
		////////////////////////////////////////////////////////////////////////////////

		float HostGetStepAlpha(StrataScriptContext* context)
		{
			// Without a context: the latest pose, what a scene that does not interpolate draws.
			return HostCall("GetStepAlpha", 1.0f, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetStepAlpha");
				return system ? system->GetScene().GetStepAlpha() : 1.0f;
			});
		}

		bool HostGetDrawnTransform(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptTransform* outTransform)
		{
			return HostCall("GetDrawnTransform", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "GetDrawnTransform");
				const Entity target = system && outTransform ? RequireEntity(*system, entity, "GetDrawnTransform") : Entity();
				if (!target)
					return false;

				glm::vec3 translation, scale;
				glm::quat rotation;
				if (!Math::DecomposeTransform(system->GetScene().GetDrawnTransform(target), translation, rotation, scale))
				{
					system->ReportProblem("GetDrawnTransform", fmt::format("the drawn transform of '{}' is degenerate", target.GetName()));
					return false;
				}
				WriteTransform(translation, rotation, scale, *outTransform);
				return true;
			});
		}

		bool HostResetInterpolation(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return HostCall("ResetInterpolation", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "ResetInterpolation");
				const Entity target = system ? RequireEntity(*system, entity, "ResetInterpolation") : Entity();
				if (!target)
					return false;
				// Also for an entity that is not interpolated: nothing to reset is no misuse.
				system->GetScene().BreakInterpolation(target);
				return true;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Animation graph parameters (the types only graphs have)
		////////////////////////////////////////////////////////////////////////////////

		bool HostAnimatorSetVector(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter, const float value[3])
		{
			return ControlAnimator(context, entity, "AnimatorSetVector", false, [&](ScriptSystem& system, IAnimatorControl& animation, Entity animator)
			{
				const std::optional<glm::vec3> vector = ReadVector3(system, value, "value", "AnimatorSetVector");
				if (!vector)
					return false;
				const std::string_view name = ScriptStringView(parameter);
				if (animation.SetVector(animator, name, *vector))
					return true;
				system.ReportProblem("AnimatorSetVector", fmt::format("the animator of '{}' has no vector parameter '{}' (only animation graphs have them)",
					animator.GetName(), name));
				return false;
			});
		}

		bool HostAnimatorSetID(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter, StrataScriptString id)
		{
			return SetAnimatorParameter(context, entity, parameter, "AnimatorSetID", "id",
				[id](IAnimatorControl& animation, Entity animator, std::string_view name) { return animation.SetID(animator, name, ScriptStringView(id)); });
		}

		bool HostAnimatorSetTarget(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter, const float position[3],
			const float rotation[4])
		{
			return ControlAnimator(context, entity, "AnimatorSetTarget", false, [&](ScriptSystem& system, IAnimatorControl& animation, Entity animator)
			{
				const std::string_view name = ScriptStringView(parameter);
				bool set = false;
				if (!position)
				{
					set = animation.ClearTarget(animator, name);
				}
				else
				{
					const std::optional<glm::vec3> point = ReadVector3(system, position, "position", "AnimatorSetTarget");
					const std::optional<glm::quat> turn = rotation ? ReadRotation(system, rotation, "AnimatorSetTarget") : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
					if (!point || !turn)
						return false;
					set = animation.SetTarget(animator, name, *point, *turn);
				}
				if (!set)
					system.ReportProblem("AnimatorSetTarget", fmt::format("the animator of '{}' has no target parameter '{}' (only animation graphs have them)",
						animator.GetName(), name));
				return set;
			});
		}

		bool HostAnimatorSetJointTarget(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString parameter, StrataScriptString joint,
			const float offsetPosition[3], const float offsetRotation[4])
		{
			return ControlAnimator(context, entity, "AnimatorSetJointTarget", false, [&](ScriptSystem& system, IAnimatorControl& animation, Entity animator)
			{
				const std::optional<glm::vec3> offset = offsetPosition ? ReadVector3(system, offsetPosition, "offset", "AnimatorSetJointTarget") : glm::vec3(0.0f);
				const std::optional<glm::quat> turn = offsetRotation ? ReadRotation(system, offsetRotation, "AnimatorSetJointTarget") : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
				if (!offset || !turn)
					return false;
				const std::string_view name = ScriptStringView(parameter);
				const std::string_view jointName = ScriptStringView(joint);
				if (animation.SetJointTarget(animator, name, jointName, *offset, *turn))
					return true;
				system.ReportProblem("AnimatorSetJointTarget", fmt::format("the animator of '{}' has no target parameter '{}' (only animation graphs have them) "
					"or its skeleton has no joint '{}'", animator.GetName(), name, jointName));
				return false;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Physics joints and grabs
		////////////////////////////////////////////////////////////////////////////////

		IJointControl* RequireJointControl(ScriptSystem& system, const char* function)
		{
			IJointControl* joints = system.GetScene().GetService<IJointControl>();
			if (!joints)
				system.ReportProblem(function, c_WithoutPhysics);
			return joints;
		}

		// A physics joint a joint function acts on, with its state now.
		struct JointTarget
		{
			IJointControl* Joints = nullptr;
			Entity Joint;
			PhysicsJointReading Reading;
		};

		// The joint `id` names, reporting why there is none: the entity does not exist, the scene plays without physics, or the
		// entity is no physics joint.
		std::optional<JointTarget> RequireJoint(ScriptSystem& system, StrataScriptEntityID id, const char* function)
		{
			JointTarget target;
			target.Joint = RequireEntity(system, id, function);
			target.Joints = target.Joint ? RequireJointControl(system, function) : nullptr;
			if (!target.Joints)
				return std::nullopt;
			const std::optional<PhysicsJointReading> reading = target.Joints->GetJointState(target.Joint);
			if (!reading)
			{
				system.ReportProblem(function, fmt::format("'{}' is no physics joint (an entity with a FixedJoint, HingeJoint, SliderJoint, BallJoint, "
					"DistanceJoint, WheelJoint or MotorJoint component)", target.Joint.GetName()));
				return std::nullopt;
			}
			target.Reading = *reading;
			return target;
		}

		bool HostJointGetState(StrataScriptContext* context, StrataScriptEntityID joint, StrataScriptJointState* outState)
		{
			return HostCall("JointGetState", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "JointGetState");
				if (!system)
					return false;
				if (!outState)
				{
					system->ReportProblem("JointGetState", "the output pointer is null");
					return false;
				}
				const std::optional<JointTarget> target = RequireJoint(*system, joint, "JointGetState");
				if (!target)
					return false;
				const PhysicsJointReading& reading = target->Reading;
				*outState = {};
				outState->Type = static_cast<uint32_t>(reading.Type);
				outState->State = static_cast<uint32_t>(reading.State);
				outState->BodyA = reading.BodyA ? static_cast<uint64_t>(reading.BodyA.GetUUID()) : 0;
				outState->BodyB = reading.BodyB ? static_cast<uint64_t>(reading.BodyB.GetUUID()) : 0;
				outState->Value = reading.Value;
				outState->Speed = reading.Speed;
				WriteVector3(reading.Force, outState->Force);
				WriteVector3(reading.Torque, outState->Torque);
				return true;
			});
		}

		bool HostJointBreak(StrataScriptContext* context, StrataScriptEntityID joint)
		{
			return HostCall("JointBreak", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "JointBreak");
				const std::optional<JointTarget> target = system ? RequireJoint(*system, joint, "JointBreak") : std::nullopt;
				// A joint that is not Active (broken already, waiting, disabled) has nothing to break: an answer, not misuse.
				return target && target->Joints->BreakJoint(target->Joint);
			});
		}

		bool HostJointRepair(StrataScriptContext* context, StrataScriptEntityID joint)
		{
			return HostCall("JointRepair", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "JointRepair");
				const std::optional<JointTarget> target = system ? RequireJoint(*system, joint, "JointRepair") : std::nullopt;
				return target && target->Joints->RepairJoint(target->Joint);
			});
		}

		uint64_t HostPhysicsGrab(StrataScriptContext* context, StrataScriptEntityID entity, const float point[3], float maxForce, bool holdRotation)
		{
			return HostCall("PhysicsGrab", uint64_t(0), [&]() -> uint64_t
			{
				ScriptSystem* system = ResolveContext(context, "PhysicsGrab");
				const Entity target = system ? RequireEntity(*system, entity, "PhysicsGrab") : Entity();
				const std::optional<glm::vec3> worldPoint = target ? ReadVector3(*system, point, "point", "PhysicsGrab") : std::nullopt;
				if (!worldPoint)
					return 0;
				if (!std::isfinite(maxForce) || maxForce < 0.0f)
				{
					system->ReportProblem("PhysicsGrab", "the maximum force must be finite and at least 0 (0: a hundred times the body's weight)");
					return 0;
				}
				IJointControl* joints = RequireJointControl(*system, "PhysicsGrab");
				if (!joints)
					return 0;
				const PhysicsGrabID grab = joints->Grab(target, *worldPoint, maxForce, holdRotation);
				// An entity that owns no dynamic body (a wall, the floor, a kinematic platform, something switched off) is an answer, not
				// misuse: players press Use at whatever is under the cursor, and scripts cannot tell bodies apart before they try.
				if (grab == 0)
					return 0;
				// The target starts at the body's rotation, as the grab does: a move without a rotation keeps it.
				glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
				IBodyMotionQuery* motion = GetBodyMotion(*system);
				const Entity body = motion ? motion->GetSimulatingBody(target) : Entity();
				glm::vec3 translation(0.0f);
				glm::vec3 scale(1.0f);
				if (body && Math::DecomposeTransform(system->GetScene().GetWorldTransform(body), translation, rotation, scale))
					rotation = glm::normalize(rotation);
				else
					rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
				system->AddGrab(grab, rotation);
				return grab;
			});
		}

		bool HostPhysicsMoveGrab(StrataScriptContext* context, uint64_t grab, const float position[3], const float rotation[4])
		{
			return HostCall("PhysicsMoveGrab", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "PhysicsMoveGrab");
				const std::optional<glm::vec3> target = system ? ReadVector3(*system, position, "position", "PhysicsMoveGrab") : std::nullopt;
				if (!target)
					return false;
				std::optional<glm::quat> turn;
				if (rotation)
				{
					turn = ReadRotation(*system, rotation, "PhysicsMoveGrab");
					if (!turn)
						return false;
				}
				// Only the scripts' own grabs, and an ended one is an answer: the body went, or play or a reload let go.
				glm::quat* kept = system->FindGrabRotation(grab);
				IJointControl* joints = kept ? system->GetScene().GetService<IJointControl>() : nullptr;
				if (!joints)
					return false;
				if (turn)
					*kept = *turn;
				if (joints->MoveGrab(grab, *target, *kept))
					return true;
				system->RemoveGrab(grab);
				return false;
			});
		}

		bool HostPhysicsReleaseGrab(StrataScriptContext* context, uint64_t grab)
		{
			return HostCall("PhysicsReleaseGrab", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "PhysicsReleaseGrab");
				if (!system || !system->FindGrabRotation(grab))
					return false;
				system->RemoveGrab(grab);
				IJointControl* joints = system->GetScene().GetService<IJointControl>();
				return joints && joints->ReleaseGrab(grab);
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Particle effects
		////////////////////////////////////////////////////////////////////////////////

		constexpr const char* c_WithoutEffects = "the scene plays without effects (the engine has no VFX module)";

		IParticleControl* RequireParticleControl(ScriptSystem& system, const char* function)
		{
			IParticleControl* effects = system.GetScene().GetService<IParticleControl>();
			if (!effects)
				system.ReportProblem(function, c_WithoutEffects);
			return effects;
		}

		// Runs `action(effects, entity, error)` on the entity a Particle* function names, reporting why it cannot (the entity
		// does not exist, the scene plays without effects) and the reason the action leaves in `error`.
		template<typename Result, typename Action>
		Result ControlEffect(StrataScriptContext* context, StrataScriptEntityID entity, const char* function, Result failure, Action&& action)
		{
			return HostCall(function, failure, [&]() -> Result
			{
				ScriptSystem* system = ResolveContext(context, function);
				const Entity target = system ? RequireEntity(*system, entity, function) : Entity();
				IParticleControl* effects = target ? RequireParticleControl(*system, function) : nullptr;
				if (!effects)
					return failure;
				std::string error;
				const Result result = action(*effects, target, error);
				if (!error.empty())
					system->ReportProblem(function, error);
				return result;
			});
		}

		bool HostParticlePlay(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlEffect(context, entity, "ParticlePlay", false,
				[](IParticleControl& effects, Entity target, std::string& error) { return effects.Play(target, &error); });
		}

		bool HostParticleStop(StrataScriptContext* context, StrataScriptEntityID entity, bool clear)
		{
			return ControlEffect(context, entity, "ParticleStop", false,
				[clear](IParticleControl& effects, Entity target, std::string& error) { return effects.Stop(target, clear, &error); });
		}

		bool HostParticlePause(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlEffect(context, entity, "ParticlePause", false,
				[](IParticleControl& effects, Entity target, std::string& error) { return effects.Pause(target, &error); });
		}

		bool HostParticleRestart(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlEffect(context, entity, "ParticleRestart", false,
				[](IParticleControl& effects, Entity target, std::string& error) { return effects.Restart(target, &error); });
		}

		bool HostParticleEmit(StrataScriptContext* context, StrataScriptEntityID entity, uint32_t count, int32_t emitter)
		{
			return ControlEffect(context, entity, "ParticleEmit", false,
				[count, emitter](IParticleControl& effects, Entity target, std::string& error) { return effects.Emit(target, count, emitter, &error); });
		}

		bool HostParticleIsPlaying(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlEffect(context, entity, "ParticleIsPlaying", false,
				[](IParticleControl& effects, Entity target, std::string& error) { return effects.IsPlaying(target, &error); });
		}

		bool HostParticleIsAlive(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return ControlEffect(context, entity, "ParticleIsAlive", false,
				[](IParticleControl& effects, Entity target, std::string& error) { return effects.IsAlive(target, &error); });
		}

		bool HostParticleSetParameter(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptString name, const float value[4])
		{
			return ControlEffect(context, entity, "ParticleSetParameter", false, [&](IParticleControl& effects, Entity target, std::string& error)
			{
				if (!value)
				{
					error = "the value pointer is null";
					return false;
				}
				return effects.SetParameter(target, ScriptStringView(name), glm::vec4(value[0], value[1], value[2], value[3]), &error);
			});
		}

		bool HostParticleSetSimulationSpeed(StrataScriptContext* context, StrataScriptEntityID entity, float speed)
		{
			return ControlEffect(context, entity, "ParticleSetSimulationSpeed", false,
				[speed](IParticleControl& effects, Entity target, std::string& error) { return effects.SetSimulationSpeed(target, speed, &error); });
		}

		uint64_t HostEffectPlayAt(StrataScriptContext* context, StrataScriptAssetHandle effect, const float position[3], const float rotation[4], float scale)
		{
			return HostCall("EffectPlayAt", uint64_t(0), [&]() -> uint64_t
			{
				ScriptSystem* system = ResolveContext(context, "EffectPlayAt");
				const std::optional<glm::vec3> worldPosition = system ? ReadVector3(*system, position, "position", "EffectPlayAt") : std::nullopt;
				if (!worldPosition)
					return 0;
				const std::optional<glm::quat> worldRotation = rotation ? ReadRotation(*system, rotation, "EffectPlayAt") : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
				IParticleControl* effects = worldRotation ? RequireParticleControl(*system, "EffectPlayAt") : nullptr;
				if (!effects)
					return 0;
				std::string error;
				const EffectInstanceID instance = effects->PlayAt(AssetHandle(effect), *worldPosition, *worldRotation, scale, &error);
				// No reason: play has ended (a death effect in OnDestroy when play stops), which is no misuse.
				if (instance == 0 && !error.empty())
					system->ReportProblem("EffectPlayAt", error);
				return instance;
			});
		}

		bool HostEffectStop(StrataScriptContext* context, uint64_t effect, bool clear)
		{
			return HostCall("EffectStop", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "EffectStop");
				IParticleControl* effects = system ? RequireParticleControl(*system, "EffectStop") : nullptr;
				// An effect that ended (its particles gone, play stopped) is an answer, as for grabs: scripts drop the handle.
				if (!effects || !effects->IsInstanceAlive(effect))
					return false;
				std::string error;
				if (effects->StopInstance(effect, clear, &error))
					return true;
				system->ReportProblem("EffectStop", error);
				return false;
			});
		}

		bool HostEffectIsAlive(StrataScriptContext* context, uint64_t effect)
		{
			return HostCall("EffectIsAlive", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "EffectIsAlive");
				IParticleControl* effects = system ? RequireParticleControl(*system, "EffectIsAlive") : nullptr;
				return effects && effects->IsInstanceAlive(effect);
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// Navigation
		////////////////////////////////////////////////////////////////////////////////

		constexpr const char* c_WithoutNavigation = "the scene plays without navigation (the engine has no navigation module)";

		static_assert(static_cast<int32_t>(NavPathStatus::Complete) == StrataScriptNavPathStatus_Complete
			&& static_cast<int32_t>(NavPathStatus::Partial) == StrataScriptNavPathStatus_Partial
			&& static_cast<int32_t>(NavPathStatus::NoPath) == StrataScriptNavPathStatus_NoPath
			&& static_cast<int32_t>(NavPathStatus::NotReady) == StrataScriptNavPathStatus_NotReady
			&& static_cast<int32_t>(NavPathStatus::Invalid) == StrataScriptNavPathStatus_Invalid, "NavFindPath returns NavPathStatus as the ABI numbers it");

		// The corners of the path a navigation host function answers with (at most INavigationQueries::c_MaxPathPoints), kept
		// from call to call so that scripts asking every frame allocate nothing. Scripts run on the main thread.
		thread_local std::vector<glm::vec3> t_NavPathScratch;

		// The scene's navigation queries, reporting when the scene plays without navigation.
		INavigationQueries* RequireNavigation(ScriptSystem& system, const char* function)
		{
			INavigationQueries* navigation = system.GetScene().GetService<INavigationQueries>();
			if (!navigation)
				system.ReportProblem(function, c_WithoutNavigation);
			return navigation;
		}

		// NavFindPath and NavFindPathAndDoor (`function`).
		int32_t FindNavPath(const char* function, StrataScriptContext* context, const float from[3], const float to[3], uint32_t areaMask, float* outPoints,
			uint32_t capacity, uint32_t* outCount, StrataScriptEntityID* outDoor)
		{
			return HostCall(function, int32_t(StrataScriptNavPathStatus_Invalid), [&]() -> int32_t
			{
				if (outCount)
					*outCount = 0;
				if (outDoor)
					*outDoor = 0;
				ScriptSystem* system = ResolveContext(context, function);
				const std::optional<glm::vec3> start = system ? ReadVector3(*system, from, "start", function) : std::nullopt;
				const std::optional<glm::vec3> goal = start ? ReadVector3(*system, to, "goal", function) : std::nullopt;
				if (!goal)
					return StrataScriptNavPathStatus_Invalid;
				if (!outPoints && capacity > 0)
				{
					system->ReportProblem(function, "the points pointer is null but the capacity is not 0");
					return StrataScriptNavPathStatus_Invalid;
				}
				INavigationQueries* navigation = RequireNavigation(*system, function);
				if (!navigation)
					return StrataScriptNavPathStatus_Invalid;
				// Kept from call to call: scripts that ask every frame allocate nothing.
				std::vector<glm::vec3>& points = t_NavPathScratch;
				UUID door = UUID::Null();
				const NavPathStatus status = navigation->FindPath(*start, *goal, points, areaMask, &door);
				const uint32_t count = static_cast<uint32_t>(points.size());
				for (uint32_t index = 0; index < std::min(count, capacity); index++)
					WriteVector3(points[index], outPoints + size_t(index) * 3);
				if (outCount)
					*outCount = count;
				if (outDoor)
					*outDoor = static_cast<uint64_t>(door);
				return static_cast<int32_t>(status);
			});
		}

		int32_t HostNavFindPath(StrataScriptContext* context, const float from[3], const float to[3], uint32_t areaMask, float* outPoints, uint32_t capacity,
			uint32_t* outCount)
		{
			return FindNavPath("NavFindPath", context, from, to, areaMask, outPoints, capacity, outCount, nullptr);
		}

		int32_t HostNavFindPathAndDoor(StrataScriptContext* context, const float from[3], const float to[3], uint32_t areaMask, float* outPoints, uint32_t capacity,
			uint32_t* outCount, StrataScriptEntityID* outDoor)
		{
			return FindNavPath("NavFindPathAndDoor", context, from, to, areaMask, outPoints, capacity, outCount, outDoor);
		}

		bool HostNavFindClosestPoint(StrataScriptContext* context, const float position[3], float maxDistance, float outPoint[3])
		{
			return HostCall("NavFindClosestPoint", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "NavFindClosestPoint");
				const std::optional<glm::vec3> point = system ? ReadVector3(*system, position, "position", "NavFindClosestPoint") : std::nullopt;
				if (!point)
					return false;
				if (!std::isfinite(maxDistance) || maxDistance <= 0.0f)
				{
					system->ReportProblem("NavFindClosestPoint", fmt::format("the distance must be finite and above 0 (it is {})", maxDistance));
					return false;
				}
				if (!outPoint)
				{
					system->ReportProblem("NavFindClosestPoint", "the output pointer is null");
					return false;
				}
				INavigationQueries* navigation = RequireNavigation(*system, "NavFindClosestPoint");
				const std::optional<glm::vec3> closest = navigation ? navigation->FindClosestPoint(*point, maxDistance) : std::nullopt;
				if (!closest)
					return false;
				WriteVector3(*closest, outPoint);
				return true;
			});
		}

		bool HostNavRaycast(StrataScriptContext* context, const float from[3], const float to[3], float outPoint[3], float outNormal[3])
		{
			return HostCall("NavRaycast", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "NavRaycast");
				const std::optional<glm::vec3> start = system ? ReadVector3(*system, from, "start", "NavRaycast") : std::nullopt;
				const std::optional<glm::vec3> end = start ? ReadVector3(*system, to, "end", "NavRaycast") : std::nullopt;
				INavigationQueries* navigation = end ? RequireNavigation(*system, "NavRaycast") : nullptr;
				const std::optional<NavRaycastHit> hit = navigation ? navigation->Raycast(*start, *end) : std::nullopt;
				if (!hit)
					return false;
				if (outPoint)
					WriteVector3(hit->Position, outPoint);
				if (outNormal)
					WriteVector3(hit->Normal, outNormal);
				return true;
			});
		}

		bool HostNavGetRandomPoint(StrataScriptContext* context, const float center[3], float radius, uint32_t seed, float outPoint[3])
		{
			return HostCall("NavGetRandomPoint", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "NavGetRandomPoint");
				const std::optional<glm::vec3> point = system ? ReadVector3(*system, center, "center", "NavGetRandomPoint") : std::nullopt;
				if (!point)
					return false;
				if (!std::isfinite(radius) || radius < 0.0f)
				{
					system->ReportProblem("NavGetRandomPoint", fmt::format("the radius must be finite and not negative (it is {})", radius));
					return false;
				}
				if (!outPoint)
				{
					system->ReportProblem("NavGetRandomPoint", "the output pointer is null");
					return false;
				}
				INavigationQueries* navigation = RequireNavigation(*system, "NavGetRandomPoint");
				const std::optional<glm::vec3> random = navigation ? navigation->GetRandomPoint(*point, radius, seed) : std::nullopt;
				if (!random)
					return false;
				WriteVector3(*random, outPoint);
				return true;
			});
		}

		bool HostNavIsReadyAround(StrataScriptContext* context, const float position[3], float radius)
		{
			return HostCall("NavIsReadyAround", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "NavIsReadyAround");
				const std::optional<glm::vec3> point = system ? ReadVector3(*system, position, "position", "NavIsReadyAround") : std::nullopt;
				if (!point)
					return false;
				if (!std::isfinite(radius) || radius < 0.0f)
				{
					system->ReportProblem("NavIsReadyAround", fmt::format("the radius must be finite and not negative (it is {})", radius));
					return false;
				}
				INavigationQueries* navigation = RequireNavigation(*system, "NavIsReadyAround");
				return navigation && navigation->IsReadyAround(*point, radius);
			});
		}

		static_assert(static_cast<uint32_t>(NavAgentStatus::Idle) == StrataScriptNavAgentStatus_Idle
			&& static_cast<uint32_t>(NavAgentStatus::Pending) == StrataScriptNavAgentStatus_Pending
			&& static_cast<uint32_t>(NavAgentStatus::Moving) == StrataScriptNavAgentStatus_Moving
			&& static_cast<uint32_t>(NavAgentStatus::Arrived) == StrataScriptNavAgentStatus_Arrived
			&& static_cast<uint32_t>(NavAgentStatus::NoPath) == StrataScriptNavAgentStatus_NoPath
			&& static_cast<uint32_t>(NavAgentStatus::Stopped) == StrataScriptNavAgentStatus_Stopped
			&& static_cast<uint32_t>(NavAgentStatus::Waiting) == StrataScriptNavAgentStatus_Waiting, "NavAgentGetState numbers NavAgentStatus as the ABI does");

		// The scene's agents and the entity an agent function acts on, reporting why it cannot: the scene plays without
		// navigation, the entity does not exist or is no agent.
		struct AgentTarget
		{
			INavAgentControl* Agents = nullptr;
			Entity Agent;
		};

		std::optional<AgentTarget> RequireAgent(ScriptSystem& system, StrataScriptEntityID id, const char* function)
		{
			AgentTarget target;
			target.Agent = RequireEntity(system, id, function);
			if (!target.Agent)
				return std::nullopt;
			target.Agents = system.GetScene().GetService<INavAgentControl>();
			if (!target.Agents)
			{
				system.ReportProblem(function, c_WithoutNavigation);
				return std::nullopt;
			}
			if (!target.Agents->HasAgent(target.Agent))
			{
				system.ReportProblem(function, fmt::format("'{}' is no navigation agent (an active entity with an enabled NavAgent component)",
					target.Agent.GetName()));
				return std::nullopt;
			}
			return target;
		}

		bool HostNavAgentSetDestination(StrataScriptContext* context, StrataScriptEntityID entity, const float destination[3])
		{
			return HostCall("NavAgentSetDestination", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "NavAgentSetDestination");
				const std::optional<AgentTarget> target = system ? RequireAgent(*system, entity, "NavAgentSetDestination") : std::nullopt;
				const std::optional<glm::vec3> point = target ? ReadVector3(*system, destination, "destination", "NavAgentSetDestination") : std::nullopt;
				return point && target->Agents->SetDestination(target->Agent, *point);
			});
		}

		bool HostNavAgentStop(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return HostCall("NavAgentStop", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "NavAgentStop");
				const std::optional<AgentTarget> target = system ? RequireAgent(*system, entity, "NavAgentStop") : std::nullopt;
				return target && target->Agents->Stop(target->Agent);
			});
		}

		bool HostNavAgentResume(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return HostCall("NavAgentResume", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "NavAgentResume");
				const std::optional<AgentTarget> target = system ? RequireAgent(*system, entity, "NavAgentResume") : std::nullopt;
				return target && target->Agents->Resume(target->Agent);
			});
		}

		bool HostNavAgentWarp(StrataScriptContext* context, StrataScriptEntityID entity, const float position[3])
		{
			return HostCall("NavAgentWarp", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "NavAgentWarp");
				const std::optional<AgentTarget> target = system ? RequireAgent(*system, entity, "NavAgentWarp") : std::nullopt;
				const std::optional<glm::vec3> point = target ? ReadVector3(*system, position, "position", "NavAgentWarp") : std::nullopt;
				// No mesh near the point is an answer, not misuse.
				return point && target->Agents->Warp(target->Agent, *point);
			});
		}

		bool HostNavAgentGetState(StrataScriptContext* context, StrataScriptEntityID entity, StrataScriptNavAgentState* outState)
		{
			return HostCall("NavAgentGetState", false, [&]()
			{
				ScriptSystem* system = ResolveContext(context, "NavAgentGetState");
				if (!system)
					return false;
				if (!outState)
				{
					system->ReportProblem("NavAgentGetState", "the output pointer is null");
					return false;
				}
				const std::optional<AgentTarget> target = RequireAgent(*system, entity, "NavAgentGetState");
				const std::optional<NavAgentState> state = target ? target->Agents->GetState(target->Agent) : std::nullopt;
				if (!state)
					return false;
				*outState = {};
				outState->Status = static_cast<uint32_t>(state->Status);
				WriteVector3(state->Velocity, outState->Velocity);
				WriteVector3(state->DesiredVelocity, outState->DesiredVelocity);
				outState->RemainingDistance = state->RemainingDistance;
				outState->Flags = state->HasDestination ? static_cast<uint32_t>(StrataScriptNavAgentFlag_HasDestination) : 0u;
				return true;
			});
		}

		StrataScriptEntityID HostNavAgentGetDoor(StrataScriptContext* context, StrataScriptEntityID entity)
		{
			return HostCall("NavAgentGetDoor", StrataScriptEntityID(0), [&]() -> StrataScriptEntityID
			{
				ScriptSystem* system = ResolveContext(context, "NavAgentGetDoor");
				const std::optional<AgentTarget> target = system ? RequireAgent(*system, entity, "NavAgentGetDoor") : std::nullopt;
				const std::optional<NavAgentState> state = target ? target->Agents->GetState(target->Agent) : std::nullopt;
				return state ? static_cast<uint64_t>(state->Door) : 0;
			});
		}

		bool HostNavAgentGetPath(StrataScriptContext* context, StrataScriptEntityID entity, float* outPoints, uint32_t capacity, uint32_t* outCount)
		{
			return HostCall("NavAgentGetPath", false, [&]()
			{
				if (outCount)
					*outCount = 0;
				ScriptSystem* system = ResolveContext(context, "NavAgentGetPath");
				if (!system)
					return false;
				if (!outPoints && capacity > 0)
				{
					system->ReportProblem("NavAgentGetPath", "the points pointer is null but the capacity is not 0");
					return false;
				}
				const std::optional<AgentTarget> target = RequireAgent(*system, entity, "NavAgentGetPath");
				std::vector<glm::vec3>& corners = t_NavPathScratch;
				if (!target || !target->Agents->GetPath(target->Agent, corners))
					return false;
				const uint32_t count = static_cast<uint32_t>(corners.size());
				for (uint32_t index = 0; index < std::min(count, capacity); index++)
					WriteVector3(corners[index], outPoints + size_t(index) * 3);
				if (outCount)
					*outCount = count;
				return true;
			});
		}

		////////////////////////////////////////////////////////////////////////////////
		// The table
		////////////////////////////////////////////////////////////////////////////////

		// Every function of StrataScriptHostAPI in declaration order, each implemented by Host<Name> above. CreateHostAPI
		// builds the table from this list, giving every function a call counter (except in Dist builds), and the
		// static_assert below fails the build when the list and the struct disagree: a function appended to the ABI has
		// to be listed here, and the feature test (StrataTests/FeatureTest) then requires its scripts to call it.
#define ST_SCRIPT_HOST_FUNCTIONS(X) \
	X(Log) \
	X(ReportException) \
	X(GetDeltaTime) \
	X(GetFixedDeltaTime) \
	X(GetElapsedTime) \
	X(GetFrameIndex) \
	X(GetTimeScale) \
	X(SetTimeScale) \
	X(CreateEntity) \
	X(DestroyEntity) \
	X(IsEntityValid) \
	X(FindEntityByName) \
	X(FindEntitiesByTag) \
	X(GetEntityName) \
	X(SetEntityName) \
	X(GetEntityTag) \
	X(SetEntityTag) \
	X(IsEntityActive) \
	X(IsEntityActiveInHierarchy) \
	X(SetEntityActive) \
	X(GetParent) \
	X(SetParent) \
	X(GetChildren) \
	X(HasComponent) \
	X(AddComponent) \
	X(RemoveComponent) \
	X(GetProperty) \
	X(SetProperty) \
	X(GetTransform) \
	X(SetTransform) \
	X(GetWorldTransform) \
	X(SetWorldTransform) \
	X(GetPrimaryCamera) \
	X(GetRootEntities) \
	X(Instantiate) \
	X(FindAsset) \
	X(IsAssetLoaded) \
	X(RequestAssetLoad) \
	X(GetScriptInstance) \
	X(HasScript) \
	X(AddScript) \
	X(RemoveScript) \
	X(IsKeyDown) \
	X(IsKeyPressed) \
	X(IsKeyReleased) \
	X(IsMouseButtonDown) \
	X(IsMouseButtonPressed) \
	X(IsMouseButtonReleased) \
	X(GetMousePosition) \
	X(GetMouseDelta) \
	X(GetScrollDelta) \
	X(GetLinearVelocity) \
	X(SetLinearVelocity) \
	X(GetAngularVelocity) \
	X(SetAngularVelocity) \
	X(AddForce) \
	X(AddForceAtPosition) \
	X(AddImpulse) \
	X(AddImpulseAtPosition) \
	X(AddTorque) \
	X(AddAngularImpulse) \
	X(Teleport) \
	X(Raycast) \
	X(RaycastAll) \
	X(OverlapSphere) \
	X(OverlapBox) \
	X(AudioPlay) \
	X(AudioPause) \
	X(AudioStop) \
	X(AudioIsPlaying) \
	X(AudioSeek) \
	X(AudioGetPlaybackPosition) \
	X(AudioPlayOneShot) \
	X(AudioPlayOneShotAt) \
	X(AudioSetMasterVolume) \
	X(AudioGetMasterVolume) \
	X(QuitGame) \
	X(LoadScene) \
	X(ReleaseAsset) \
	X(LoadSceneAdditive) \
	X(UnloadSubScene) \
	X(IsSubSceneLoaded) \
	X(GetSceneLoadProgress) \
	X(GetAssetLoadProgress) \
	X(InstantiateMany) \
	X(AnimatorPlay) \
	X(AnimatorPlayClip) \
	X(AnimatorCrossFade) \
	X(AnimatorSetFloat) \
	X(AnimatorSetBool) \
	X(AnimatorSetTrigger) \
	X(AnimatorResetTrigger) \
	X(AnimatorSetSpeed) \
	X(AnimatorGetCurrentState) \
	X(AnimatorGetNormalizedTime) \
	X(AnimatorIsInTransition) \
	X(AnimatorGetJointTransform) \
	X(CharacterMove) \
	X(CharacterJump) \
	X(CharacterTeleport) \
	X(CharacterGetState) \
	X(IsGamepadConnected) \
	X(IsGamepadButtonDown) \
	X(IsGamepadButtonPressed) \
	X(IsGamepadButtonReleased) \
	X(GetGamepadAxis) \
	X(SetCursorMode) \
	X(GetCursorMode) \
	X(SetWindowMode) \
	X(SetResolution) \
	X(SetVSync) \
	X(GetWindowSize) \
	X(WriteSaveFile) \
	X(ReadSaveFile) \
	X(DeleteSaveFile) \
	X(ListSaveFiles) \
	X(PhysicsSetLayersCollide) \
	X(PhysicsGetLayersCollide) \
	X(PhysicsGetLayerIndex) \
	X(UIGetText) \
	X(UISetText) \
	X(UIGetImage) \
	X(UISetImage) \
	X(UIGetColor) \
	X(UISetColor) \
	X(UIIsInteractable) \
	X(UISetInteractable) \
	X(UIGetValue) \
	X(UISetValue) \
	X(UIGetFocus) \
	X(UISetFocus) \
	X(UIIsPointerOverUI) \
	X(UIIsActionPressed) \
	X(UIIsActionDown) \
	X(GetUnscaledDeltaTime) \
	X(GetRealTime) \
	X(GetTypedText) \
	X(WorldRequestCellsAround) \
	X(WorldReleaseCells) \
	X(WorldIsLoadedAround) \
	X(WorldSetLayerEnabled) \
	X(WorldIsLayerEnabled) \
	X(InputIsActionDown) \
	X(InputIsActionPressed) \
	X(InputIsActionReleased) \
	X(InputGetActionValue) \
	X(InputSetActionMapEnabled) \
	X(InputIsActionMapEnabled) \
	X(InputGetActionBindings) \
	X(InputSetActionBindings) \
	X(InputResetActionBindings) \
	X(InputSaveBindings) \
	X(InputBeginBindingCapture) \
	X(InputPollBindingCapture) \
	X(InputCancelBindingCapture) \
	X(GraphicsGetOptionCount) \
	X(GraphicsDescribeOption) \
	X(GraphicsGetOption) \
	X(GraphicsSetOption) \
	X(GraphicsGetOptionChoice) \
	X(GraphicsResetOptions) \
	X(GraphicsSaveOptions) \
	X(GetStepAlpha) \
	X(GetDrawnTransform) \
	X(ResetInterpolation) \
	X(AnimatorSetVector) \
	X(AnimatorSetID) \
	X(AnimatorSetTarget) \
	X(AnimatorSetJointTarget) \
	X(JointGetState) \
	X(JointBreak) \
	X(JointRepair) \
	X(PhysicsGrab) \
	X(PhysicsMoveGrab) \
	X(PhysicsReleaseGrab) \
	X(ParticlePlay) \
	X(ParticleStop) \
	X(ParticlePause) \
	X(ParticleRestart) \
	X(ParticleEmit) \
	X(ParticleIsPlaying) \
	X(ParticleIsAlive) \
	X(ParticleSetParameter) \
	X(ParticleSetSimulationSpeed) \
	X(EffectPlayAt) \
	X(EffectStop) \
	X(EffectIsAlive) \
	X(NavFindPath) \
	X(NavFindClosestPoint) \
	X(NavRaycast) \
	X(NavGetRandomPoint) \
	X(NavIsReadyAround) \
	X(NavAgentSetDestination) \
	X(NavAgentStop) \
	X(NavAgentResume) \
	X(NavAgentWarp) \
	X(NavAgentGetState) \
	X(NavAgentGetPath) \
	X(GetGameTitle) \
	X(GetRunningScene) \
	X(NavFindPathAndDoor) \
	X(NavAgentGetDoor) \
	X(AudioSetGroupVolume) \
	X(AudioGetGroupVolume) \
	X(AudioPlayOneShotInGroup) \
	X(IsGameFocused)

		struct HostFunctionEntry
		{
			std::string_view Name;
			size_t Offset = 0;
			size_t Size = 0;
		};

#define ST_SCRIPT_HOST_FUNCTION_ENTRY(Name) HostFunctionEntry { #Name, offsetof(StrataScriptHostAPI, Name), sizeof(StrataScriptHostAPI::Name) },
		constexpr HostFunctionEntry c_HostFunctions[] = { ST_SCRIPT_HOST_FUNCTIONS(ST_SCRIPT_HOST_FUNCTION_ENTRY) };
#undef ST_SCRIPT_HOST_FUNCTION_ENTRY

		// True when c_HostFunctions covers the struct after its header exactly: every member, in order, without gaps.
		constexpr bool ListsEveryHostFunction()
		{
			size_t expectedOffset = offsetof(StrataScriptHostAPI, ABIVersion) + sizeof(StrataScriptHostAPI::ABIVersion);
			for (const HostFunctionEntry& entry : c_HostFunctions)
			{
				if (entry.Offset != expectedOffset)
					return false;
				expectedOffset += entry.Size;
			}
			return expectedOffset == sizeof(StrataScriptHostAPI);
		}

		static_assert(ListsEveryHostFunction(), "ST_SCRIPT_HOST_FUNCTIONS must list every member of StrataScriptHostAPI after ABIVersion, in declaration order");

		// Call counting is a development diagnostic. Dist builds (shipped games) put the implementations into the table
		// directly: no host call pays for an atomic increment there, nor for threads (e.g. logging) contending on counters.
#if !defined(ST_DIST)
		constexpr size_t c_HostFunctionCount = std::size(c_HostFunctions);

		constexpr size_t GetHostFunctionIndex(size_t offset)
		{
			for (size_t index = 0; index < c_HostFunctionCount; index++)
			{
				if (c_HostFunctions[index].Offset == offset)
					return index;
			}
			return c_HostFunctionCount;
		}

		// Relaxed counters: Log may be called from any thread, and readers only need eventually consistent totals.
		std::array<std::atomic<uint64_t>, c_HostFunctionCount> s_HostCallCounts = {};

		// The table entry of a host function: counts the call, then forwards to the implementation.
		template<size_t Index, auto Function>
		struct CountedHostFunction;

		template<size_t Index, typename Result, typename... Arguments, Result (*Function)(Arguments...)>
		struct CountedHostFunction<Index, Function>
		{
			static_assert(Index < c_HostFunctionCount, "Host function missing from ST_SCRIPT_HOST_FUNCTIONS");

			static Result Call(Arguments... arguments)
			{
				s_HostCallCounts[Index].fetch_add(1, std::memory_order_relaxed);
				return Function(arguments...);
			}
		};
#endif

		StrataScriptHostAPI CreateHostAPI()
		{
			StrataScriptHostAPI api = {};
			api.StructSize = sizeof(StrataScriptHostAPI);
			api.ABIVersion = ST_SCRIPT_ABI_VERSION;
#if defined(ST_DIST)
	#define ST_SCRIPT_ASSIGN_HOST_FUNCTION(Name) api.Name = &Host##Name;
#else
	#define ST_SCRIPT_ASSIGN_HOST_FUNCTION(Name) api.Name = &CountedHostFunction<GetHostFunctionIndex(offsetof(StrataScriptHostAPI, Name)), &Host##Name>::Call;
#endif
			ST_SCRIPT_HOST_FUNCTIONS(ST_SCRIPT_ASSIGN_HOST_FUNCTION)
#undef ST_SCRIPT_ASSIGN_HOST_FUNCTION
			return api;
		}

#undef ST_SCRIPT_HOST_FUNCTIONS

	}

	const StrataScriptHostAPI& GetScriptHostAPI()
	{
		static const StrataScriptHostAPI s_HostAPI = CreateHostAPI();
		return s_HostAPI;
	}

	std::vector<ScriptHostFunctionCalls> GetScriptHostCallCounts()
	{
#if defined(ST_DIST)
		return {};
#else
		std::vector<ScriptHostFunctionCalls> calls;
		calls.reserve(c_HostFunctionCount);
		for (size_t index = 0; index < c_HostFunctionCount; index++)
			calls.push_back({ c_HostFunctions[index].Name, s_HostCallCounts[index].load(std::memory_order_relaxed) });
		return calls;
#endif
	}

	void ResetScriptHostCallCounts()
	{
#if !defined(ST_DIST)
		for (std::atomic<uint64_t>& count : s_HostCallCounts)
			count.store(0, std::memory_order_relaxed);
#endif
	}

	StrataScriptContext* RegisterScriptContext(ScriptSystem& system)
	{
		// The owner thread can only change hands while no context is alive.
		ST_CORE_VERIFY(s_Contexts.empty() || s_OwnerThread.load() == std::this_thread::get_id(), "Scenes playing scripts must all run on the same thread");
		s_OwnerThread.store(std::this_thread::get_id());
		s_Contexts.insert(&system);
		return reinterpret_cast<StrataScriptContext*>(&system);
	}

	void UnregisterScriptContext(ScriptSystem& system)
	{
		s_Contexts.erase(&system);
	}

}
