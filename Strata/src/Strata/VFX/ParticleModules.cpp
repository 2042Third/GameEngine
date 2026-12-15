#include "stpch.h"
#include "Strata/VFX/ParticleModules.h"

#include "Strata/Core/Assert.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Reflection/PropertyJson.h"

#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace Strata
{

	namespace
	{
		constexpr float c_DegreesToRadians = 3.14159265358979323846f / 180.0f;

		void Fail(std::string* outError, std::string message)
		{
			if (outError)
				*outError = std::move(message);
		}

		bool IsPascalCase(std::string_view name)
		{
			if (name.empty() || name.size() > ParticleModuleRegistry::c_MaxNameLength || name[0] < 'A' || name[0] > 'Z')
				return false;
			return std::all_of(name.begin(), name.end(), [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); });
		}

		float ClampTo(const ParticleFieldDescriptor& field, float value)
		{
			return field.Max > field.Min ? std::clamp(value, field.Min, field.Max) : value;
		}

		bool ReadFinite(const nlohmann::json& json, float& outValue)
		{
			if (!json.is_number())
				return false;
			const double value = json.get<double>();
			if (!std::isfinite(value) || std::abs(value) > 3.0e38)
				return false;
			outValue = static_cast<float>(value);
			return true;
		}

		// Whether a Float or vector field's numbers are finite (other types: true; values and colors check their own when
		// they are read).
		bool IsFinite(const ParticleFieldValue& value)
		{
			if (const float* number = std::get_if<float>(&value))
				return std::isfinite(*number);
			if (const glm::vec2* vector2 = std::get_if<glm::vec2>(&value))
				return std::isfinite(vector2->x) && std::isfinite(vector2->y);
			if (const glm::vec3* vector3 = std::get_if<glm::vec3>(&value))
				return std::isfinite(vector3->x) && std::isfinite(vector3->y) && std::isfinite(vector3->z);
			return true;
		}

		// The variant alternative a field type holds.
		size_t GetAlternative(ParticleFieldType type)
		{
			switch (type)
			{
				case ParticleFieldType::Bool:    return 0;
				case ParticleFieldType::Int:     return 1;
				case ParticleFieldType::Float:   return 2;
				case ParticleFieldType::Vector2: return 3;
				case ParticleFieldType::Vector3: return 4;
				case ParticleFieldType::Enum:
				case ParticleFieldType::Emitter: return 5;
				case ParticleFieldType::Asset:   return 6;
				case ParticleFieldType::Value:   return 7;
				case ParticleFieldType::Color:   return 8;
				case ParticleFieldType::List:    return 9;
			}
			return 0;
		}

		std::optional<ParticleFieldValue> ReadField(const ParticleFieldDescriptor& field, const nlohmann::json& json, std::vector<std::string>* outWarnings,
			std::string* outError);

		// The fields of an object (a module's or a list item's) in the descriptors' order: left out ones take their defaults;
		// keys no field has are warnings with outWarnings, else errors. `skip` names keys the caller reads itself.
		bool ReadFields(std::span<const ParticleFieldDescriptor> descriptors, const nlohmann::json& object, std::span<const std::string_view> skip,
			std::vector<ParticleFieldValue>& outFields, std::vector<std::string>* outWarnings, std::string* outError)
		{
			outFields.clear();
			for (const ParticleFieldDescriptor& descriptor : descriptors)
				outFields.push_back(descriptor.Default);
			for (const auto& [key, value] : object.items())
			{
				if (std::find(skip.begin(), skip.end(), key) != skip.end())
					continue;
				const auto found = std::find_if(descriptors.begin(), descriptors.end(), [&key](const ParticleFieldDescriptor& descriptor) { return descriptor.Name == key; });
				if (found == descriptors.end())
				{
					if (!outWarnings)
					{
						Fail(outError, fmt::format("there is no field \"{}\"", key));
						return false;
					}
					outWarnings->push_back(fmt::format("the field \"{}\" is unknown and was ignored", key));
					continue;
				}
				std::string error;
				std::optional<ParticleFieldValue> read = ReadField(*found, value, outWarnings, &error);
				if (!read)
				{
					Fail(outError, fmt::format("\"{}\": {}", key, error));
					return false;
				}
				outFields[static_cast<size_t>(found - descriptors.begin())] = std::move(*read);
			}
			return true;
		}

		std::optional<ParticleFieldValue> ReadField(const ParticleFieldDescriptor& field, const nlohmann::json& json, std::vector<std::string>* outWarnings,
			std::string* outError)
		{
			switch (field.Type)
			{
				case ParticleFieldType::Bool:
					if (!json.is_boolean())
						break;
					return ParticleFieldValue(json.get<bool>());
				case ParticleFieldType::Int:
				{
					float value = 0.0f;
					if (!ReadFinite(json, value) || std::floor(json.get<double>()) != json.get<double>())
						break;
					const double clamped = field.Max > field.Min ? std::clamp(json.get<double>(), double(field.Min), double(field.Max)) : json.get<double>();
					if (std::abs(clamped) > 9.0e15)
						break;
					return ParticleFieldValue(static_cast<int64_t>(clamped));
				}
				case ParticleFieldType::Float:
				{
					float value = 0.0f;
					if (!ReadFinite(json, value))
						break;
					return ParticleFieldValue(ClampTo(field, value));
				}
				case ParticleFieldType::Vector2:
				case ParticleFieldType::Vector3:
				{
					const size_t size = field.Type == ParticleFieldType::Vector2 ? 2 : 3;
					if (!json.is_array() || json.size() != size)
						break;
					float components[3] = {};
					bool valid = true;
					for (size_t index = 0; valid && index < size; index++)
						valid = ReadFinite(json[index], components[index]);
					if (!valid)
						break;
					for (float& component : components)
						component = ClampTo(field, component);
					if (size == 2)
						return ParticleFieldValue(glm::vec2(components[0], components[1]));
					return ParticleFieldValue(glm::vec3(components[0], components[1], components[2]));
				}
				case ParticleFieldType::Enum:
				{
					if (!json.is_string())
						break;
					const std::string& text = json.get_ref<const std::string&>();
					if (std::find(field.Options.begin(), field.Options.end(), text) == field.Options.end())
					{
						std::string options;
						for (const std::string& option : field.Options)
							options += (options.empty() ? "\"" : ", \"") + option + "\"";
						Fail(outError, fmt::format("\"{}\" is not one of {}", text, options));
						return std::nullopt;
					}
					return ParticleFieldValue(text);
				}
				case ParticleFieldType::Emitter:
					if (!json.is_string())
						break;
					return ParticleFieldValue(json.get<std::string>());
				case ParticleFieldType::Asset:
				{
					const std::optional<UUID> handle = UUIDFromJson(json);
					if (!handle)
						break;
					return ParticleFieldValue(AssetHandle(*handle));
				}
				case ParticleFieldType::Value:
				{
					std::optional<ParticleValue> value = ParticleValueJson::ValueFromJson(json, field.Min, field.Max, outError);
					if (!value)
						return std::nullopt;
					return ParticleFieldValue(std::move(*value));
				}
				case ParticleFieldType::Color:
				{
					std::optional<ParticleColorValue> value = ParticleValueJson::ColorFromJson(json, outError);
					if (!value)
						return std::nullopt;
					return ParticleFieldValue(std::move(*value));
				}
				case ParticleFieldType::List:
				{
					if (!json.is_array())
						break;
					if (json.size() > field.MaxItems)
					{
						Fail(outError, fmt::format("at most {} items ({} given)", field.MaxItems, json.size()));
						return std::nullopt;
					}
					std::vector<ParticleListItem> items;
					for (const nlohmann::json& entry : json)
					{
						if (!entry.is_object())
						{
							Fail(outError, "the items must be objects");
							return std::nullopt;
						}
						ParticleListItem item;
						std::string error;
						if (!ReadFields(field.Items, entry, {}, item.Fields, outWarnings, &error))
						{
							Fail(outError, fmt::format("item {}: {}", items.size(), error));
							return std::nullopt;
						}
						items.push_back(std::move(item));
					}
					return ParticleFieldValue(std::move(items));
				}
			}
			static constexpr const char* c_Expected[] = { "true or false", "an integer", "a finite number", "[x, y] of finite numbers",
				"[x, y, z] of finite numbers", "an option's name", "an asset handle", "an emitter's name", "a value", "a color", "an array of objects" };
			Fail(outError, fmt::format("expected {}", c_Expected[static_cast<size_t>(field.Type)]));
			return std::nullopt;
		}

		nlohmann::json WriteField(const ParticleFieldDescriptor& field, const ParticleFieldValue& value)
		{
			switch (field.Type)
			{
				case ParticleFieldType::Bool:    return std::get<bool>(value);
				case ParticleFieldType::Int:     return std::get<int64_t>(value);
				case ParticleFieldType::Float:   return FloatToJson(std::get<float>(value));
				case ParticleFieldType::Vector2:
				{
					const glm::vec2 vector = std::get<glm::vec2>(value);
					return nlohmann::json::array({ FloatToJson(vector.x), FloatToJson(vector.y) });
				}
				case ParticleFieldType::Vector3:
				{
					const glm::vec3 vector = std::get<glm::vec3>(value);
					return nlohmann::json::array({ FloatToJson(vector.x), FloatToJson(vector.y), FloatToJson(vector.z) });
				}
				case ParticleFieldType::Enum:
				case ParticleFieldType::Emitter: return std::get<std::string>(value);
				case ParticleFieldType::Asset:   return UUIDToJson(std::get<AssetHandle>(value));
				case ParticleFieldType::Value:   return ParticleValueJson::ValueToJson(std::get<ParticleValue>(value));
				case ParticleFieldType::Color:   return ParticleValueJson::ColorToJson(std::get<ParticleColorValue>(value));
				case ParticleFieldType::List:
				{
					nlohmann::json items = nlohmann::json::array();
					for (const ParticleListItem& item : std::get<std::vector<ParticleListItem>>(value))
					{
						nlohmann::json object = nlohmann::json::object();
						for (size_t index = 0; index < field.Items.size() && index < item.Fields.size(); index++)
							object[field.Items[index].Name] = WriteField(field.Items[index], item.Fields[index]);
						items.push_back(std::move(object));
					}
					return items;
				}
			}
			return nullptr;
		}

		nlohmann::json FieldSchema(const ParticleFieldDescriptor& field)
		{
			nlohmann::json schema;
			auto addRange = [&](nlohmann::json& target)
			{
				if (field.Max > field.Min)
				{
					target["minimum"] = FloatToJson(field.Min);
					target["maximum"] = FloatToJson(field.Max);
				}
			};
			switch (field.Type)
			{
				case ParticleFieldType::Bool:
					schema["type"] = "boolean";
					break;
				case ParticleFieldType::Int:
					schema["type"] = "integer";
					addRange(schema);
					break;
				case ParticleFieldType::Float:
					schema["type"] = "number";
					addRange(schema);
					break;
				case ParticleFieldType::Vector2:
				case ParticleFieldType::Vector3:
				{
					const int size = field.Type == ParticleFieldType::Vector2 ? 2 : 3;
					nlohmann::json items = { { "type", "number" } };
					addRange(items);
					schema = { { "type", "array" }, { "items", std::move(items) }, { "minItems", size }, { "maxItems", size } };
					break;
				}
				case ParticleFieldType::Enum:
					schema["enum"] = field.Options;
					break;
				case ParticleFieldType::Asset:
					schema["type"] = "string";
					schema["x-assetType"] = AssetTypeToString(field.AssetFilter);
					break;
				case ParticleFieldType::Emitter:
					schema["type"] = "string";
					break;
				case ParticleFieldType::Value:
				{
					nlohmann::json number = { { "type", "number" } };
					addRange(number);
					const nlohmann::json curve = { { "type", "array" }, { "maxItems", FloatCurve::c_MaxPoints },
						{ "items", { { "type", "array" }, { "minItems", 2 }, { "maxItems", 5 } } } };
					nlohmann::json object = { { "type", "object" }, { "additionalProperties", false },
						{ "properties", { { "Constant", number }, { "Range", { { "type", "array" }, { "items", number }, { "minItems", 2 }, { "maxItems", 2 } } },
							{ "Curve", curve }, { "CurveRange", { { "type", "array" }, { "items", curve }, { "minItems", 2 }, { "maxItems", 2 } } },
							{ "Parameter", { { "type", "string" } } } } } };
					schema["oneOf"] = nlohmann::json::array({ number, std::move(object) });
					break;
				}
				case ParticleFieldType::Color:
				{
					const nlohmann::json color = { { "type", "array" }, { "items", { { "type", "number" } } }, { "minItems", 3 }, { "maxItems", 4 } };
					const nlohmann::json gradient = { { "type", "object" }, { "additionalProperties", false },
						{ "properties", { { "Colors", { { "type", "array" } } }, { "Alphas", { { "type", "array" } } } } } };
					nlohmann::json object = { { "type", "object" }, { "additionalProperties", false },
						{ "properties", { { "Color", color }, { "Gradient", gradient }, { "RandomFromGradient", gradient },
							{ "Temperature", { { "description", "A value in kelvin (800 to 12000): a number, {\"Range\": [a, b]} or {\"Curve\": [[t, K], ...]}" } } },
							{ "Parameter", { { "type", "string" } } } } } };
					schema["oneOf"] = nlohmann::json::array({ color, std::move(object) });
					break;
				}
				case ParticleFieldType::List:
				{
					nlohmann::json properties = nlohmann::json::object();
					for (const ParticleFieldDescriptor& item : field.Items)
						properties[item.Name] = FieldSchema(item);
					schema = { { "type", "array" }, { "maxItems", field.MaxItems },
						{ "items", { { "type", "object" }, { "additionalProperties", false }, { "properties", std::move(properties) } } } };
					break;
				}
			}
			std::string description = field.Description;
			if (!field.Unit.empty())
				description += fmt::format(" ({})", field.Unit);
			schema["description"] = description;
			schema["default"] = WriteField(field, field.Default);
			return schema;
		}

		bool CheckDescriptor(const ParticleFieldDescriptor& field, bool inList, std::string* outError)
		{
			if (!IsPascalCase(field.Name))
			{
				Fail(outError, fmt::format("the field name '{}' is not PascalCase", field.Name));
				return false;
			}
			if (field.Default.index() != GetAlternative(field.Type))
			{
				Fail(outError, fmt::format("the field '{}' has a default of another type", field.Name));
				return false;
			}
			if (field.Type == ParticleFieldType::Enum
				&& (field.Options.empty() || std::find(field.Options.begin(), field.Options.end(), std::get<std::string>(field.Default)) == field.Options.end()))
			{
				Fail(outError, fmt::format("the enum field '{}' has no options or a default that is none of them", field.Name));
				return false;
			}
			if (field.Type == ParticleFieldType::List)
			{
				if (inList || field.Items.empty() || field.MaxItems == 0)
				{
					Fail(outError, fmt::format("the list field '{}' has no items, no item limit or is inside a list", field.Name));
					return false;
				}
				for (size_t index = 0; index < field.Items.size(); index++)
				{
					for (size_t other = 0; other < index; other++)
					{
						if (field.Items[other].Name == field.Items[index].Name)
						{
							Fail(outError, fmt::format("the list field '{}' has two items '{}'", field.Name, field.Items[index].Name));
							return false;
						}
					}
					if (!CheckDescriptor(field.Items[index], true, outError))
						return false;
				}
			}
			return true;
		}

		const ParticleFieldValue& FindValue(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name)
		{
			const int32_t index = descriptor.FindField(name);
			ST_CORE_VERIFY(index >= 0 && static_cast<size_t>(index) < fields.size(), "The particle module '{}' has no field '{}'", descriptor.Type, name);
			return fields[static_cast<size_t>(index)];
		}

	}

	const char* ParticleFieldTypeToString(ParticleFieldType type)
	{
		switch (type)
		{
			case ParticleFieldType::Bool:    return "Bool";
			case ParticleFieldType::Int:     return "Int";
			case ParticleFieldType::Float:   return "Float";
			case ParticleFieldType::Vector2: return "Vector2";
			case ParticleFieldType::Vector3: return "Vector3";
			case ParticleFieldType::Enum:    return "Enum";
			case ParticleFieldType::Asset:   return "Asset";
			case ParticleFieldType::Emitter: return "Emitter";
			case ParticleFieldType::Value:   return "Value";
			case ParticleFieldType::Color:   return "Color";
			case ParticleFieldType::List:    return "List";
		}
		return "Float";
	}

	int32_t ParticleModuleDescriptor::FindField(std::string_view name) const
	{
		for (size_t index = 0; index < Fields.size(); index++)
		{
			if (Fields[index].Name == name)
				return static_cast<int32_t>(index);
		}
		return -1;
	}

	////////////////////////////////////////////////////////////////////////////////
	// ParticleModuleRegistry
	////////////////////////////////////////////////////////////////////////////////

	ParticleModuleRegistry& ParticleModuleRegistry::GetProcessRegistry()
	{
		static ParticleModuleRegistry s_Registry;
		return s_Registry;
	}

	bool ParticleModuleRegistry::Register(ParticleModuleDescriptor descriptor, std::string* outError)
	{
		auto fail = [&](std::string message)
		{
			Fail(outError, fmt::format("Particle module '{}': {}", descriptor.Type, message));
			return false;
		};
		if (m_Frozen)
			return fail("the registry is frozen (module types register while the engine's modules register)");
		if (!IsPascalCase(descriptor.Type))
			return fail("the type is not a PascalCase name");
		if (m_ByType.contains(descriptor.Type))
			return fail("the type is taken");
		if (!descriptor.Bake)
			return fail("it has no bake function");
		for (size_t index = 0; index < descriptor.Fields.size(); index++)
		{
			const ParticleFieldDescriptor& field = descriptor.Fields[index];
			if (field.Name == "Type" || field.Name == "Enabled")
				return fail(fmt::format("the field name '{}' is the module object's own", field.Name));
			if (descriptor.FindField(field.Name) != static_cast<int32_t>(index))
				return fail(fmt::format("two fields are named '{}'", field.Name));
			std::string error;
			if (!CheckDescriptor(field, false, &error))
				return fail(error);
		}
		m_Descriptors.push_back(std::make_unique<ParticleModuleDescriptor>(std::move(descriptor)));
		const ParticleModuleDescriptor* stored = m_Descriptors.back().get();
		m_Ordered.push_back(stored);
		m_ByType.emplace(stored->Type, stored);
		return true;
	}

	const ParticleModuleDescriptor* ParticleModuleRegistry::Find(std::string_view type) const
	{
		const auto found = m_ByType.find(std::string(type));
		return found != m_ByType.end() ? found->second : nullptr;
	}

	int32_t ParticleModuleRegistry::GetOrder(std::string_view type) const
	{
		for (size_t index = 0; index < m_Ordered.size(); index++)
		{
			if (m_Ordered[index]->Type == type)
				return static_cast<int32_t>(index);
		}
		return -1;
	}

	std::optional<ParticleModuleData> ParticleModuleRegistry::MakeDefault(std::string_view type) const
	{
		const ParticleModuleDescriptor* descriptor = Find(type);
		if (!descriptor)
			return std::nullopt;
		ParticleModuleData module;
		module.Type = descriptor->Type;
		for (const ParticleFieldDescriptor& field : descriptor->Fields)
			module.Fields.push_back(field.Default);
		return module;
	}

	nlohmann::json ParticleModuleRegistry::ModuleToJson(const ParticleModuleData& module) const
	{
		nlohmann::json object = nlohmann::json::object();
		const ParticleModuleDescriptor* descriptor = Find(module.Type);
		if (!descriptor)
			return object;
		if (!descriptor->Section)
		{
			object["Type"] = module.Type;
			object["Enabled"] = module.Enabled;
		}
		for (size_t index = 0; index < descriptor->Fields.size() && index < module.Fields.size(); index++)
			object[descriptor->Fields[index].Name] = WriteField(descriptor->Fields[index], module.Fields[index]);
		return object;
	}

	std::optional<ParticleModuleData> ParticleModuleRegistry::ModuleFromJson(const nlohmann::json& object, std::string_view sectionType,
		std::vector<std::string>* outWarnings, std::string* outError) const
	{
		if (!object.is_object())
		{
			Fail(outError, "a module must be an object");
			return std::nullopt;
		}
		ParticleModuleData module;
		const ParticleModuleDescriptor* descriptor = nullptr;
		if (!sectionType.empty())
		{
			descriptor = Find(sectionType);
			if (!descriptor || !descriptor->Section)
			{
				Fail(outError, fmt::format("there is no section \"{}\"", sectionType));
				return std::nullopt;
			}
		}
		else
		{
			const nlohmann::json* type = JsonUtils::Find(object, "Type");
			if (!type || !type->is_string())
			{
				Fail(outError, "a module needs its \"Type\"");
				return std::nullopt;
			}
			descriptor = Find(type->get_ref<const std::string&>());
			if (!descriptor || descriptor->Section)
			{
				std::string types;
				for (const ParticleModuleDescriptor* candidate : m_Ordered)
				{
					if (!candidate->Section)
						types += (types.empty() ? "" : ", ") + candidate->Type;
				}
				Fail(outError, fmt::format("there is no module type \"{}\" (one of {})", type->get_ref<const std::string&>(), types));
				return std::nullopt;
			}
			if (const nlohmann::json* enabled = JsonUtils::Find(object, "Enabled"))
			{
				if (!enabled->is_boolean())
				{
					Fail(outError, fmt::format("{}: \"Enabled\" must be true or false", descriptor->Type));
					return std::nullopt;
				}
				module.Enabled = enabled->get<bool>();
			}
		}
		module.Type = descriptor->Type;
		static constexpr std::string_view c_ModuleKeys[] = { "Type", "Enabled" };
		const std::span<const std::string_view> skip = descriptor->Section ? std::span<const std::string_view>() : std::span<const std::string_view>(c_ModuleKeys);
		std::vector<std::string> warnings;
		std::string error;
		if (!ReadFields(descriptor->Fields, object, skip, module.Fields, outWarnings ? &warnings : nullptr, &error))
		{
			Fail(outError, fmt::format("{}: {}", descriptor->Type, error));
			return std::nullopt;
		}
		if (outWarnings)
		{
			for (std::string& warning : warnings)
				outWarnings->push_back(fmt::format("{}: {}", descriptor->Type, warning));
		}
		return module;
	}

	std::optional<ParticleFieldValue> ParticleModuleRegistry::FieldFromJson(const ParticleFieldDescriptor& field, const nlohmann::json& json, std::string* outError)
	{
		return ReadField(field, json, nullptr, outError);
	}

	bool ParticleModuleRegistry::CheckFields(const ParticleModuleData& module, std::string* outError) const
	{
		const ParticleModuleDescriptor* descriptor = Find(module.Type);
		if (!descriptor)
		{
			Fail(outError, fmt::format("\"{}\" is no module type of the registry", module.Type));
			return false;
		}
		if (module.Fields.size() != descriptor->Fields.size())
		{
			Fail(outError, fmt::format("{} has {} fields, not {}", module.Type, module.Fields.size(), descriptor->Fields.size()));
			return false;
		}
		for (size_t index = 0; index < descriptor->Fields.size(); index++)
		{
			const ParticleFieldDescriptor& field = descriptor->Fields[index];
			const ParticleFieldValue& value = module.Fields[index];
			if (value.index() != GetAlternative(field.Type))
			{
				Fail(outError, fmt::format("{}.{} holds no {}", module.Type, field.Name, ParticleFieldTypeToString(field.Type)));
				return false;
			}
			if (!IsFinite(value))
			{
				Fail(outError, fmt::format("{}.{} is not finite", module.Type, field.Name));
				return false;
			}
			if (field.Type != ParticleFieldType::List)
				continue;
			const std::vector<ParticleListItem>& items = std::get<std::vector<ParticleListItem>>(value);
			if (items.size() > field.MaxItems)
			{
				Fail(outError, fmt::format("{}.{} has {} items (at most {})", module.Type, field.Name, items.size(), field.MaxItems));
				return false;
			}
			for (const ParticleListItem& item : items)
			{
				bool valid = item.Fields.size() == field.Items.size();
				for (size_t itemField = 0; valid && itemField < field.Items.size(); itemField++)
					valid = item.Fields[itemField].index() == GetAlternative(field.Items[itemField].Type) && IsFinite(item.Fields[itemField]);
				if (!valid)
				{
					Fail(outError, fmt::format("{}.{}: an item does not hold its {} fields, finite", module.Type, field.Name, field.Items.size()));
					return false;
				}
			}
		}
		return true;
	}

	nlohmann::json ParticleModuleRegistry::FieldToJson(const ParticleFieldDescriptor& field, const ParticleFieldValue& value)
	{
		if (value.index() != GetAlternative(field.Type))
			return nullptr;
		return WriteField(field, value);
	}

	nlohmann::json ParticleModuleRegistry::GetModuleSchema(const ParticleModuleDescriptor& descriptor) const
	{
		nlohmann::json properties = nlohmann::json::object();
		if (!descriptor.Section)
		{
			properties["Type"] = { { "const", descriptor.Type } };
			properties["Enabled"] = { { "type", "boolean" }, { "default", true } };
		}
		for (const ParticleFieldDescriptor& field : descriptor.Fields)
			properties[field.Name] = FieldSchema(field);
		nlohmann::json schema = { { "type", "object" }, { "description", descriptor.Description }, { "properties", std::move(properties) },
			{ "additionalProperties", false } };
		if (!descriptor.Section)
			schema["required"] = nlohmann::json::array({ "Type" });
		return schema;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Typed reads
	////////////////////////////////////////////////////////////////////////////////

	bool ParticleFields::GetBool(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name)
	{
		return std::get<bool>(FindValue(fields, descriptor, name));
	}

	int64_t ParticleFields::GetInt(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name)
	{
		return std::get<int64_t>(FindValue(fields, descriptor, name));
	}

	float ParticleFields::GetFloat(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name)
	{
		return std::get<float>(FindValue(fields, descriptor, name));
	}

	glm::vec2 ParticleFields::GetVector2(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name)
	{
		return std::get<glm::vec2>(FindValue(fields, descriptor, name));
	}

	glm::vec3 ParticleFields::GetVector3(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name)
	{
		return std::get<glm::vec3>(FindValue(fields, descriptor, name));
	}

	uint32_t ParticleFields::GetEnum(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name)
	{
		const std::string& text = std::get<std::string>(FindValue(fields, descriptor, name));
		const ParticleFieldDescriptor& field = descriptor.Fields[static_cast<size_t>(descriptor.FindField(name))];
		const auto found = std::find(field.Options.begin(), field.Options.end(), text);
		return found != field.Options.end() ? static_cast<uint32_t>(found - field.Options.begin()) : 0;
	}

	const std::string& ParticleFields::GetText(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name)
	{
		return std::get<std::string>(FindValue(fields, descriptor, name));
	}

	AssetHandle ParticleFields::GetAsset(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name)
	{
		return std::get<AssetHandle>(FindValue(fields, descriptor, name));
	}

	const ParticleValue& ParticleFields::GetValue(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name)
	{
		return std::get<ParticleValue>(FindValue(fields, descriptor, name));
	}

	const ParticleColorValue& ParticleFields::GetColor(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name)
	{
		return std::get<ParticleColorValue>(FindValue(fields, descriptor, name));
	}

	const std::vector<ParticleListItem>& ParticleFields::GetList(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor,
		std::string_view name)
	{
		return std::get<std::vector<ParticleListItem>>(FindValue(fields, descriptor, name));
	}

	////////////////////////////////////////////////////////////////////////////////
	// The built-in modules
	////////////////////////////////////////////////////////////////////////////////

	namespace
	{

		ParticleFieldDescriptor MakeField(std::string name, ParticleFieldType type, ParticleFieldValue value, std::string description, std::string unit = {},
			float min = 0.0f, float max = 0.0f)
		{
			ParticleFieldDescriptor field;
			field.Name = std::move(name);
			field.Type = type;
			field.Default = std::move(value);
			field.Description = std::move(description);
			field.Unit = std::move(unit);
			field.Min = min;
			field.Max = max;
			return field;
		}

		ParticleFieldDescriptor BoolField(std::string name, bool value, std::string description)
		{
			return MakeField(std::move(name), ParticleFieldType::Bool, value, std::move(description));
		}

		ParticleFieldDescriptor IntField(std::string name, int64_t value, float min, float max, std::string description, std::string unit = {})
		{
			return MakeField(std::move(name), ParticleFieldType::Int, value, std::move(description), std::move(unit), min, max);
		}

		ParticleFieldDescriptor FloatField(std::string name, float value, float min, float max, std::string description, std::string unit = {})
		{
			return MakeField(std::move(name), ParticleFieldType::Float, value, std::move(description), std::move(unit), min, max);
		}

		ParticleFieldDescriptor Vector2Field(std::string name, glm::vec2 value, float min, float max, std::string description, std::string unit = {})
		{
			return MakeField(std::move(name), ParticleFieldType::Vector2, value, std::move(description), std::move(unit), min, max);
		}

		ParticleFieldDescriptor Vector3Field(std::string name, glm::vec3 value, float min, float max, std::string description, std::string unit = {})
		{
			return MakeField(std::move(name), ParticleFieldType::Vector3, value, std::move(description), std::move(unit), min, max);
		}

		ParticleFieldDescriptor EnumField(std::string name, std::vector<std::string> options, std::string value, std::string description)
		{
			ParticleFieldDescriptor field = MakeField(std::move(name), ParticleFieldType::Enum, std::move(value), std::move(description));
			field.Options = std::move(options);
			return field;
		}

		ParticleFieldDescriptor ValueField(std::string name, ParticleValue value, float min, float max, std::string description, std::string unit = {})
		{
			return MakeField(std::move(name), ParticleFieldType::Value, std::move(value), std::move(description), std::move(unit), min, max);
		}

		ParticleFieldDescriptor ColorField(std::string name, glm::vec4 value, std::string description)
		{
			return MakeField(std::move(name), ParticleFieldType::Color, ParticleColorValue::Constant(value), std::move(description), "linear RGBA");
		}

		ParticleFieldDescriptor AssetField(std::string name, AssetType type, std::string description)
		{
			ParticleFieldDescriptor field = MakeField(std::move(name), ParticleFieldType::Asset, AssetHandle(UUID::Null()), std::move(description));
			field.AssetFilter = type;
			return field;
		}

		ParticleFieldDescriptor ListField(std::string name, uint32_t maxItems, std::vector<ParticleFieldDescriptor> items, std::string description)
		{
			ParticleFieldDescriptor field = MakeField(std::move(name), ParticleFieldType::List, std::vector<ParticleListItem>(), std::move(description));
			field.MaxItems = maxItems;
			field.Items = std::move(items);
			return field;
		}

		const std::vector<std::string> c_Spaces = { "World", "Local" };

		glm::vec4 ToGPUQuaternion(const glm::vec3& eulerDegrees)
		{
			const glm::quat rotation(eulerDegrees * c_DegreesToRadians);
			return glm::vec4(rotation.x, rotation.y, rotation.z, rotation.w);
		}

		// Shorthands of the bakes: fields read by name from the module being baked.
		struct Reader
		{
			const ParticleModuleDescriptor& Descriptor;
			std::span<const ParticleFieldValue> Fields;
			const ParticleModuleBakeContext& Context;
			std::string* Error;
			bool Valid = true;

			bool Bool(std::string_view name) const { return ParticleFields::GetBool(Fields, Descriptor, name); }
			int64_t Int(std::string_view name) const { return ParticleFields::GetInt(Fields, Descriptor, name); }
			float Float(std::string_view name) const { return ParticleFields::GetFloat(Fields, Descriptor, name); }
			glm::vec2 Vector2(std::string_view name) const { return ParticleFields::GetVector2(Fields, Descriptor, name); }
			glm::vec3 Vector3(std::string_view name) const { return ParticleFields::GetVector3(Fields, Descriptor, name); }
			uint32_t Enum(std::string_view name) const { return ParticleFields::GetEnum(Fields, Descriptor, name); }
			// A value into its GPU form (times scale); a failure is kept in Valid and Error.
			ParticleGPU::GPUValue Value(std::string_view name, float scale = 1.0f)
			{
				ParticleGPU::GPUValue value;
				std::string error;
				if (Valid && !Context.Tables.BakeValue(ParticleFields::GetValue(Fields, Descriptor, name), scale, value, &error))
				{
					Valid = false;
					Fail(Error, fmt::format("{}.{}: {}", Descriptor.Type, name, error));
				}
				return value;
			}
			// A value the simulation integrates (ParticleTableBuilder::BakeIntegratedValue).
			ParticleGPU::GPUValue IntegratedValue(std::string_view name, float scale = 1.0f)
			{
				ParticleGPU::GPUValue value;
				std::string error;
				if (Valid && !Context.Tables.BakeIntegratedValue(ParticleFields::GetValue(Fields, Descriptor, name), scale, value, &error))
				{
					Valid = false;
					Fail(Error, fmt::format("{}.{}: {}", Descriptor.Type, name, error));
				}
				return value;
			}
			ParticleGPU::GPUColorValue Color(std::string_view name)
			{
				ParticleGPU::GPUColorValue value;
				std::string error;
				if (Valid && !Context.Tables.BakeColor(ParticleFields::GetColor(Fields, Descriptor, name), value, &error))
				{
					Valid = false;
					Fail(Error, fmt::format("{}.{}: {}", Descriptor.Type, name, error));
				}
				return value;
			}
		};

		using BakeFunction = std::function<bool(Reader& read, ParticleGPU::GPUEmitterParams& params)>;

		ParticleModuleDescriptor MakeModule(std::string type, std::string displayName, std::string description, bool section, uint32_t flag,
			std::vector<ParticleFieldDescriptor> fields)
		{
			ParticleModuleDescriptor descriptor;
			descriptor.Type = std::move(type);
			descriptor.DisplayName = std::move(displayName);
			descriptor.Description = std::move(description);
			descriptor.Section = section;
			descriptor.GPUFlag = flag;
			descriptor.Fields = std::move(fields);
			return descriptor;
		}

		// Registers the descriptor with a bake that runs `bake` with a Reader over its fields and sets its GPU flag. The Reader
		// needs the registered descriptor (field lookups by name), found by type when the bake runs.
		void Add(ParticleModuleRegistry& registry, ParticleModuleDescriptor descriptor, BakeFunction bake)
		{
			const std::string type = descriptor.Type;
			descriptor.Bake = [type, bake = std::move(bake), &registry](const ParticleModuleBakeContext& context, std::span<const ParticleFieldValue> values,
				ParticleGPU::GPUEmitterParams& params, std::string* outError) -> bool
			{
				const ParticleModuleDescriptor* self = registry.Find(type);
				if (!self || values.size() != self->Fields.size())
				{
					Fail(outError, fmt::format("{}: the module's fields do not match its type", type));
					return false;
				}
				Reader read { *self, values, context, outError };
				if (!bake(read, params) || !read.Valid)
					return false;
				params.ModuleFlags |= self->GPUFlag;
				return true;
			};
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			ST_CORE_VERIFY(registered, "{}", error);
		}

	}

	void RegisterBuiltinParticleModules(ParticleModuleRegistry& registry)
	{
		using namespace ParticleGPU;
		const ParticleValue zero = ParticleValue::Constant(0.0f);
		const ParticleValue one = ParticleValue::Constant(1.0f);

		Add(registry, MakeModule("Simulation", "Simulation", "How the emitter's time runs: a cycle's duration, looping, prewarm, a start delay, the space its "
			"particles live in and its speed. Every emitter has it.", true, 0, {
				FloatField("Duration", 5.0f, 0.05f, 3600.0f, "The length of a cycle: spawn rates and bursts repeat over it, curves over the cycle span it", "s"),
				BoolField("Looping", true, "Whether cycles repeat; a one-shot spawns over one cycle and then lives out its particles"),
				BoolField("Prewarm", false, "Looping emitters start as if a cycle had already run (a fire burning from the first frame)"),
				FloatField("StartDelay", 0.0f, 0.0f, 3600.0f, "Time before it starts spawning once played", "s"),
				EnumField("Space", c_Spaces, "World", "World: particles stay where they spawned when the effect moves. Local: they move with the effect"),
				FloatField("Speed", 1.0f, 0.0f, 100.0f, "Multiplies how fast the emitter runs (the component's SimulationSpeed multiplies it too)"),
			}), [](Reader& read, GPUEmitterParams& params)
			{
				params.Simulation.Duration = read.Float("Duration");
				params.Simulation.Speed = read.Float("Speed");
				params.Simulation.Space = read.Enum("Space");
				params.Simulation.Flags |= (read.Bool("Looping") ? c_SimulationLooping : 0u) | (read.Bool("Prewarm") ? c_SimulationPrewarm : 0u);
				return true;
			});

		std::vector<ParticleFieldDescriptor> burstFields = {
			FloatField("Time", 0.0f, 0.0f, 3600.0f, "When in the cycle the first burst fires", "s"),
			ValueField("Count", ParticleValue::Constant(30.0f), 0.0f, 100000.0f, "Particles per burst (a range or curve picks per burst; curves over the cycle)"),
			IntField("Cycles", 1, 0.0f, 100000.0f, "How many times it fires per cycle (0: every Interval until the cycle ends)"),
			FloatField("Interval", 1.0f, 0.01f, 3600.0f, "Time between its repeats", "s"),
			FloatField("Probability", 1.0f, 0.0f, 1.0f, "The chance each burst fires"),
		};
		Add(registry, MakeModule("Spawn", "Spawn", "How many particles spawn: a rate over the cycle, a rate per meter the emitter moves (trails of a moving "
			"effect) and bursts.", false, 0, {
				ValueField("Rate", ParticleValue::Constant(10.0f), 0.0f, 1000000.0f, "Particles per second (curves: over the cycle)", "1/s"),
				ValueField("RateOverDistance", zero, 0.0f, 100000.0f, "Particles per meter the emitter moves", "1/m"),
				ListField("Bursts", c_MaxBursts, std::move(burstFields), "Particles spawned at once at times of the cycle"),
			}), [](Reader&, GPUEmitterParams&)
			{
				// Spawning is counted on the CPU (ParticleWorld) from the asset's spawn settings: nothing reaches the GPU's parameters.
				return true;
			});

		Add(registry, MakeModule("Shape", "Shape", "Where particles spawn and which way they start moving: a point, sphere, hemisphere, cone, box, circle "
			"or edge, placed in the effect's frame.", false, c_ModuleShape, {
				EnumField("Shape", { "Point", "Sphere", "Hemisphere", "Cone", "Box", "Circle", "Edge" }, "Cone",
					"The shape (cones and hemispheres open along +Y, circles lie in XZ, edges run along X)"),
				EnumField("EmitFrom", { "Volume", "Surface", "Base" }, "Volume", "Spawn inside the shape, on its surface, or (cones) on their base disc"),
				Vector3Field("Position", glm::vec3(0.0f), -10000.0f, 10000.0f, "The shape's center in the effect's frame", "m"),
				Vector3Field("Rotation", glm::vec3(0.0f), -360.0f, 360.0f, "The shape's rotation, Euler angles", "deg"),
				Vector3Field("Scale", glm::vec3(1.0f), 0.0f, 10000.0f, "The shape's scale (a box's size)"),
				FloatField("Radius", 0.5f, 0.0f, 10000.0f, "Sphere, hemisphere, circle and cone base radius", "m"),
				FloatField("Angle", 25.0f, 0.0f, 90.0f, "A cone's half angle", "deg"),
				FloatField("Arc", 360.0f, 0.0f, 360.0f, "The part of a circle (or cone base) spawned on", "deg"),
				FloatField("Length", 1.0f, 0.0f, 10000.0f, "A cone's height, an edge's length", "m"),
				FloatField("RadiusThickness", 1.0f, 0.0f, 1.0f, "The share of the radius spawned in, from the surface inward (1: the whole volume)"),
				FloatField("RandomizeDirection", 0.0f, 0.0f, 1.0f, "Blends the shape's direction toward a random one"),
				FloatField("Spherize", 0.0f, 0.0f, 1.0f, "Blends the shape's direction toward pointing away from its center"),
			}), [](Reader& read, GPUEmitterParams& params)
			{
				GPUShape& shape = params.Shape;
				shape.Shape = read.Enum("Shape");
				const uint32_t from = read.Enum("EmitFrom");
				shape.Flags = (from == 1 ? c_ShapeFromSurface : 0u) | (from == 2 ? c_ShapeConeFromBase : 0u);
				shape.Position = read.Vector3("Position");
				shape.Rotation = ToGPUQuaternion(read.Vector3("Rotation"));
				shape.Scale = read.Vector3("Scale");
				shape.Radius = read.Float("Radius");
				shape.Angle = read.Float("Angle") * c_DegreesToRadians;
				shape.Arc = read.Float("Arc") * c_DegreesToRadians;
				shape.Length = read.Float("Length");
				shape.RadiusThickness = read.Float("RadiusThickness");
				shape.RandomizeDirection = read.Float("RandomizeDirection");
				shape.Spherize = read.Float("Spherize");
				return true;
			});

		Add(registry, MakeModule("Initial", "Initial", "What a particle starts with: lifetime, speed along the shape's direction, size, rotation, spin, color "
			"and mass. Values with curves follow the emitter's cycle.", false, 0, {
				ValueField("Lifetime", ParticleValue::Range(1.0f, 2.0f), 0.001f, 3600.0f, "How long it lives", "s"),
				ValueField("Speed", one, -10000.0f, 10000.0f, "Along the shape's direction", "m/s"),
				ValueField("Size", ParticleValue::Constant(0.1f), 0.0f, 10000.0f, "Its width (and height unless SeparateAxes)", "m"),
				BoolField("SeparateAxes", false, "Whether SizeY sets its height"),
				ValueField("SizeY", ParticleValue::Constant(0.1f), 0.0f, 10000.0f, "Its height with SeparateAxes", "m"),
				ValueField("Rotation", zero, -36000.0f, 36000.0f, "Its angle on screen", "deg"),
				ValueField("AngularVelocity", zero, -36000.0f, 36000.0f, "Its spin", "deg/s"),
				ColorField("Color", glm::vec4(1.0f), "Its color (linear) and alpha; ColorOverLife multiplies it"),
				ValueField("Mass", one, 0.001f, 10000.0f, "For drag by size and inherited velocity", "kg"),
			}), [](Reader& read, GPUEmitterParams& params)
			{
				GPUInitial& initial = params.Initial;
				initial.Lifetime = read.Value("Lifetime");
				initial.Speed = read.Value("Speed");
				initial.Size = read.Value("Size");
				initial.SizeY = read.Value("SizeY");
				initial.Rotation = read.Value("Rotation", c_DegreesToRadians);
				initial.AngularVelocity = read.Value("AngularVelocity", c_DegreesToRadians);
				initial.Mass = read.Value("Mass");
				initial.Color = read.Color("Color");
				initial.Flags = read.Bool("SeparateAxes") ? c_InitialSeparateAxes : 0u;
				return true;
			});

		Add(registry, MakeModule("Velocity", "Velocity", "Velocity over a particle's life: linear (world or local), orbiting the effect's axes, away from its "
			"center, a share of the emitter's own velocity, and a speed limit.", false, c_ModuleVelocity, {
				ValueField("LinearX", zero, -10000.0f, 10000.0f, "Added velocity along X over life", "m/s"),
				ValueField("LinearY", zero, -10000.0f, 10000.0f, "Added velocity along Y over life", "m/s"),
				ValueField("LinearZ", zero, -10000.0f, 10000.0f, "Added velocity along Z over life", "m/s"),
				EnumField("Space", c_Spaces, "Local", "The space of the linear velocity"),
				ValueField("OrbitalX", zero, -36000.0f, 36000.0f, "Orbit around the effect's X axis", "deg/s"),
				ValueField("OrbitalY", zero, -36000.0f, 36000.0f, "Orbit around the effect's Y axis", "deg/s"),
				ValueField("OrbitalZ", zero, -36000.0f, 36000.0f, "Orbit around the effect's Z axis", "deg/s"),
				ValueField("Radial", zero, -10000.0f, 10000.0f, "Away from the effect's center (negative: toward it)", "m/s"),
				FloatField("InheritVelocity", 0.0f, 0.0f, 2.0f, "The share of the emitter's velocity particles take at spawn"),
				BoolField("LimitSpeed", false, "Whether SpeedLimit slows faster particles"),
				ValueField("SpeedLimit", ParticleValue::Constant(10.0f), 0.0f, 100000.0f, "The speed above which particles are slowed", "m/s"),
				FloatField("Dampen", 0.5f, 0.0f, 1.0f, "The share of the speed over the limit removed per step"),
			}), [](Reader& read, GPUEmitterParams& params)
			{
				GPUVelocity& velocity = params.Velocity;
				velocity.LinearX = read.Value("LinearX");
				velocity.LinearY = read.Value("LinearY");
				velocity.LinearZ = read.Value("LinearZ");
				velocity.Space = read.Enum("Space");
				velocity.OrbitalX = read.Value("OrbitalX", c_DegreesToRadians);
				velocity.OrbitalY = read.Value("OrbitalY", c_DegreesToRadians);
				velocity.OrbitalZ = read.Value("OrbitalZ", c_DegreesToRadians);
				velocity.Radial = read.Value("Radial");
				velocity.InheritVelocity = read.Float("InheritVelocity");
				velocity.SpeedLimit = read.Value("SpeedLimit");
				velocity.Dampen = read.Float("Dampen");
				velocity.Flags = read.Bool("LimitSpeed") ? c_VelocityLimit : 0u;
				return true;
			});

		Add(registry, MakeModule("Forces", "Forces", "Gravity (a multiple of the scene's; negative rises like flames), a constant force and drag.", false,
			c_ModuleForces, {
				ValueField("Gravity", one, -100.0f, 100.0f, "Multiplies the scene's gravity (negative: particles rise)"),
				Vector3Field("Force", glm::vec3(0.0f), -100000.0f, 100000.0f, "A constant acceleration (wind)", "m/s^2"),
				EnumField("Space", c_Spaces, "World", "The space of Force"),
				ValueField("Drag", zero, 0.0f, 1000.0f, "The share of the velocity lost per second", "1/s"),
				BoolField("DragBySize", false, "Whether larger, lighter particles (size squared over mass) drag more"),
			}), [](Reader& read, GPUEmitterParams& params)
			{
				GPUForces& forces = params.Forces;
				forces.GravityMultiplier = read.Value("Gravity");
				forces.Force = read.Vector3("Force");
				forces.Space = read.Enum("Space");
				forces.Drag = read.Value("Drag");
				forces.Flags = read.Bool("DragBySize") ? c_ForcesDragBySize : 0u;
				return true;
			});

		Add(registry, MakeModule("Noise", "Noise", "Curl noise turbulence: swirling motion that never compresses (smoke, embers, magic).", false, c_ModuleNoise, {
				ValueField("Strength", one, 0.0f, 10000.0f, "The noise's acceleration (curves: over life)", "m/s^2"),
				FloatField("Frequency", 1.0f, 0.001f, 1000.0f, "The noise's detail: swirls per meter", "1/m"),
				IntField("Octaves", 1, 1.0f, 4.0f, "Layers of finer noise"),
				FloatField("ScrollSpeed", 0.0f, -1000.0f, 1000.0f, "How fast the noise field moves through time"),
				FloatField("PositionAmount", 0.0f, 0.0f, 1.0f, "The share applied to positions directly rather than as a force"),
				EnumField("Quality", { "Low", "High" }, "High", "Low: cheaper 2D noise per axis pair. High: full 3D curl noise"),
			}), [](Reader& read, GPUEmitterParams& params)
			{
				GPUNoise& noise = params.Noise;
				noise.Strength = read.Value("Strength");
				noise.Frequency = read.Float("Frequency");
				noise.Octaves = static_cast<uint32_t>(read.Int("Octaves"));
				noise.ScrollSpeed = read.Float("ScrollSpeed");
				noise.PositionAmount = read.Float("PositionAmount");
				noise.Quality = read.Enum("Quality");
				return true;
			});

		std::vector<ParticleFieldDescriptor> planeFields = {
			Vector3Field("Normal", glm::vec3(0.0f, 1.0f, 0.0f), -1.0f, 1.0f, "The side particles stay on (normalized)"),
			FloatField("Height", 0.0f, -100000.0f, 100000.0f, "The plane's distance from the origin along its normal", "m"),
			EnumField("Space", c_Spaces, "Local", "World: a fixed plane (a floor). Local: moves with the effect"),
		};
		Add(registry, MakeModule("Collision", "Collision", "Particles bounce off planes and off the scene's colliders (spheres, capsules, boxes) near the "
			"effect. Particles never push bodies.", false, c_ModuleCollision, {
				ListField("Planes", c_MaxCollisionPlanes, std::move(planeFields), "Planes particles stay above"),
				BoolField("Colliders", true, "Whether the scene's colliders near the effect stop particles"),
				IntField("LayerMask", 0xFFFFFFFFll, 0.0f, 4294967295.0f, "The collision layers it collides with (bit i: layer i)"),
				FloatField("RadiusScale", 1.0f, 0.0f, 10.0f, "A particle's collision radius: its size times this, halved"),
				ValueField("Bounce", ParticleValue::Constant(0.5f), 0.0f, 2.0f, "The share of the speed into the surface kept, reversed"),
				FloatField("Friction", 0.0f, 0.0f, 1.0f, "The share of the speed along the surface lost per collision"),
				FloatField("LifetimeLoss", 0.0f, 0.0f, 1.0f, "The share of its lifetime a particle loses per collision"),
				FloatField("KillBelowSpeed", 0.0f, 0.0f, 10000.0f, "Particles slower than this after a collision die", "m/s"),
				BoolField("KillOnCollision", false, "Whether particles die on their first collision"),
			}), [](Reader& read, GPUEmitterParams& params)
			{
				GPUCollision& collision = params.Collision;
				const std::vector<ParticleListItem>& planes = ParticleFields::GetList(read.Fields, read.Descriptor, "Planes");
				collision.PlaneCount = static_cast<uint32_t>(planes.size());
				for (size_t index = 0; index < planes.size(); index++)
				{
					const glm::vec3 normal = std::get<glm::vec3>(planes[index].Fields[0]);
					const float length = glm::length(normal);
					if (!(length > 1.0e-4f))
					{
						Fail(read.Error, fmt::format("Collision.Planes item {}: the normal is zero", index));
						return false;
					}
					collision.Planes[index] = glm::vec4(normal / length, -std::get<float>(planes[index].Fields[1]));
					if (std::get<std::string>(planes[index].Fields[2]) == "World")
						collision.PlaneWorldMask |= 1u << index;
				}
				collision.Flags = (planes.empty() ? 0u : c_CollisionPlanes) | (read.Bool("Colliders") ? c_CollisionPrimitives : 0u)
					| (read.Bool("KillOnCollision") ? c_CollisionKill : 0u);
				// The field's float bound rounds up to 2^32: every layer.
				collision.LayerMask = static_cast<uint32_t>(std::min<int64_t>(read.Int("LayerMask"), 0xFFFFFFFFll));
				collision.RadiusScale = read.Float("RadiusScale");
				collision.Bounce = read.Value("Bounce");
				collision.Friction = read.Float("Friction");
				collision.LifetimeLoss = read.Float("LifetimeLoss");
				collision.KillBelowSpeed = read.Float("KillBelowSpeed");
				return true;
			});

		Add(registry, MakeModule("ColorOverLife", "Color over Life", "Color and alpha over a particle's life, times its initial color: gradients, or a "
			"blackbody temperature in kelvin (flames cool from 1900 K to 1200 K).", false, c_ModuleColorOverLife, {
				ColorField("Color", glm::vec4(1.0f), "Over the normalized age"),
				ValueField("Alpha", one, 0.0f, 1.0f, "Over the normalized age, times the color's alpha"),
			}), [](Reader& read, GPUEmitterParams& params)
			{
				params.ColorOverLife.Color = read.Color("Color");
				params.ColorOverLife.Alpha = read.Value("Alpha");
				return true;
			});

		Add(registry, MakeModule("SizeOverLife", "Size over Life", "Size over a particle's life, times its initial size.", false, c_ModuleSizeOverLife, {
				ValueField("Size", one, 0.0f, 10000.0f, "Multiplies the initial size, over the normalized age"),
				BoolField("SeparateAxes", false, "Whether SizeY scales its height"),
				ValueField("SizeY", one, 0.0f, 10000.0f, "Multiplies the initial height with SeparateAxes"),
			}), [](Reader& read, GPUEmitterParams& params)
			{
				params.SizeOverLife.Size = read.Value("Size");
				params.SizeOverLife.SizeY = read.Value("SizeY");
				params.SizeOverLife.Flags = read.Bool("SeparateAxes") ? c_SizeSeparateAxes : 0u;
				return true;
			});

		Add(registry, MakeModule("RotationOverLife", "Rotation over Life", "Spin over a particle's life, added to its initial spin.", false,
			c_ModuleRotationOverLife, {
				ValueField("AngularVelocity", ParticleValue::Constant(45.0f), -36000.0f, 36000.0f, "Over the normalized age", "deg/s"),
			}), [](Reader& read, GPUEmitterParams& params)
			{
				params.RotationOverLife.AngularVelocity = read.IntegratedValue("AngularVelocity", c_DegreesToRadians);
				return true;
			});

		Add(registry, MakeModule("Flipbook", "Flipbook", "Plays the frames of a texture laid out in a grid (left to right, top to bottom): over life, at a "
			"frame rate or by speed, optionally blending frames.", false, c_ModuleFlipbook, {
				IntField("Columns", 4, 1.0f, 64.0f, "Frames across the texture (give the texture the same Flipbook Columns, so its mips are made per frame)"),
				IntField("Rows", 4, 1.0f, 64.0f, "Frames down the texture (give the texture the same Flipbook Rows)"),
				EnumField("Mode", { "OverLife", "FramesPerSecond", "BySpeed" }, "OverLife", "How frames advance"),
				FloatField("Cycles", 1.0f, 0.0f, 1000.0f, "OverLife: how many times the frames play over a life"),
				FloatField("FramesPerSecond", 30.0f, 0.0f, 240.0f, "FramesPerSecond: the frame rate, looping", "1/s"),
				Vector2Field("SpeedRange", glm::vec2(0.0f, 1.0f), 0.0f, 100000.0f, "BySpeed: the speeds of the first and last frames", "m/s"),
				ValueField("StartFrame", zero, 0.0f, 4096.0f, "The frame it starts on (a range: a random start)"),
				BoolField("Blend", true, "Whether frames blend into the next (smoother at low frame counts)"),
			}), [](Reader& read, GPUEmitterParams& params)
			{
				GPUFlipbook& flipbook = params.Flipbook;
				flipbook.Columns = static_cast<uint32_t>(read.Int("Columns"));
				flipbook.Rows = static_cast<uint32_t>(read.Int("Rows"));
				flipbook.Mode = read.Enum("Mode");
				flipbook.Cycles = read.Float("Cycles");
				flipbook.FramesPerSecond = read.Float("FramesPerSecond");
				const glm::vec2 speeds = read.Vector2("SpeedRange");
				flipbook.SpeedMin = speeds.x;
				flipbook.SpeedMax = speeds.y;
				flipbook.StartFrame = read.Value("StartFrame");
				flipbook.Flags = read.Bool("Blend") ? c_FlipbookBlend : 0u;
				return true;
			});

		std::vector<ParticleFieldDescriptor> subEmitterFields = {
			EnumField("Trigger", { "Birth", "Death" }, "Death", "When the child spawns: as the parent spawns, or as it dies"),
			MakeField("Emitter", ParticleFieldType::Emitter, std::string(), "The child: the name of another emitter of this effect"),
			IntField("Count", 1, 1.0f, 1000.0f, "Children per event"),
			FloatField("Probability", 1.0f, 0.0f, 1.0f, "The chance each event spawns its children"),
			FloatField("InheritVelocity", 0.0f, 0.0f, 2.0f, "The share of the parent's velocity children take"),
			BoolField("InheritColor", false, "Whether children take the parent's color"),
			BoolField("InheritSize", false, "Whether children take the parent's size"),
			BoolField("InheritRotation", false, "Whether children take the parent's rotation"),
		};
		Add(registry, MakeModule("SubEmitters", "Sub Emitters", "Spawns particles of another emitter of the effect where this emitter's particles are born or "
			"die (embers from flames, splashes from rain). The child emitter spawns only from these events.", false, c_ModuleSubEmitters, {
				ListField("Entries", c_MaxSubEmitters, std::move(subEmitterFields), "The children and when they spawn"),
			}), [](Reader& read, GPUEmitterParams& params)
			{
				const std::vector<ParticleListItem>& entries = ParticleFields::GetList(read.Fields, read.Descriptor, "Entries");
				params.SubEmitters.Count = static_cast<uint32_t>(entries.size());
				for (size_t index = 0; index < entries.size(); index++)
				{
					const std::vector<ParticleFieldValue>& fields = entries[index].Fields;
					const std::string& name = std::get<std::string>(fields[1]);
					const std::optional<uint32_t> emitter = read.Context.FindEmitter ? read.Context.FindEmitter(name) : std::nullopt;
					if (!emitter)
					{
						Fail(read.Error, fmt::format("SubEmitters.Entries item {}: there is no emitter \"{}\"", index, name));
						return false;
					}
					GPUSubEmitter& entry = params.SubEmitters.Entries[index];
					entry.Trigger = std::get<std::string>(fields[0]) == "Birth" ? static_cast<uint32_t>(SubEmitterTrigger::Birth)
						: static_cast<uint32_t>(SubEmitterTrigger::Death);
					entry.Emitter = *emitter;
					entry.Count = static_cast<uint32_t>(std::get<int64_t>(fields[2]));
					entry.Probability = std::get<float>(fields[3]);
					entry.InheritVelocity = std::get<float>(fields[4]);
					entry.Flags = (std::get<bool>(fields[5]) ? c_InheritColor : 0u) | (std::get<bool>(fields[6]) ? c_InheritSize : 0u)
						| (std::get<bool>(fields[7]) ? c_InheritRotation : 0u);
				}
				return true;
			});

		Add(registry, MakeModule("Light", "Light", "A point light the effect gives off while this emitter spawns (a fire, a muzzle flash, an explosion "
			"lighting the walls around it): one per effect instance, its intensity over the cycle with a flicker, fading in and out with "
			"the spawning. It lights the scene as a point light does, and may cast shadows.", false, 0, {
				Vector3Field("Color", glm::vec3(1.0f, 0.55f, 0.25f), 0.0f, 1.0f, "The light's color", "linear RGB"),
				ValueField("Intensity", ParticleValue::Constant(600.0f), 0.0f, 1.0e7f, "Its luminous intensity (curves: over the cycle)", "cd"),
				FloatField("Range", 12.0f, 0.01f, 10000.0f, "How far it reaches", "m"),
				Vector3Field("Offset", glm::vec3(0.0f, 1.2f, 0.0f), -10000.0f, 10000.0f, "Where it is, from the effect's origin: it turns and scales with "
					"the entity, as Range and Source Radius scale", "m"),
				FloatField("SourceRadius", 0.25f, 0.0f, 2.0f, "The size of its source: wider highlights and softer shadows", "m"),
				FloatField("Flicker", 0.3f, 0.0f, 1.0f, "How much the intensity flickers: up to this share above and below it (0.3: 30% either "
					"way; 0: steady)"),
				FloatField("FlickerRate", 6.0f, 0.0f, 120.0f, "How often the flicker changes, per second of the effect's time", "1/s"),
				FloatField("FadeIn", 0.25f, 0.0f, 60.0f, "Time to full intensity once the emitter starts spawning", "s"),
				FloatField("FadeOut", 0.5f, 0.0f, 60.0f, "Time to darkness once it stops spawning", "s"),
				BoolField("CastShadows", false, "Whether it casts shadows (through the local lights' shadow slots, as a point light does)"),
				FloatField("ShadowBias", 1.0f, 0.0f, 10.0f, "Its shadows' depth bias (as PointLight's)"),
				FloatField("ShadowNormalBias", 1.5f, 0.0f, 10.0f, "Its shadows' normal bias (as PointLight's)"),
				FloatField("ShadowFilterRadius", 1.5f, 0.0f, 8.0f, "Its shadows' filter radius in texels (as PointLight's)"),
			}), [](Reader&, GPUEmitterParams&)
			{
				// The light is evaluated on the CPU (ParticleWorld) from the asset's light settings: nothing reaches the GPU's parameters.
				return true;
			});

		Add(registry, MakeModule("Renderer", "Renderer", "How the emitter's particles draw: quads facing the camera, stretched by velocity, flat or upright; "
			"a texture; blending from alpha (0) to additive (1); unlit emission in nits or lit by the scene. Every emitter has it.", true, 0, {
				EnumField("Mode", { "Billboard", "Stretched", "Horizontal", "Vertical" }, "Billboard",
					"Billboard: faces the camera. Stretched: along its screen velocity. Horizontal: flat. Vertical: upright"),
				AssetField("Texture", AssetType::Texture, "Base color and alpha (a flipbook's grid of frames); none: the Shape"),
				EnumField("Shape", { "Dot", "Puff" }, "Dot",
					"Without a texture. Dot: a soft round dot. Puff: a soft puff whose edge and density break up with noise of each particle's own, "
					"turning with its rotation and churning over its life (smoke, dust, flames)"),
				AssetField("NormalMap", AssetType::Texture, "Lit particles' normals (else a sphere's)"),
				FloatField("Blend", 0.0f, 0.0f, 1.0f, "0: alpha blending (smoke). 1: additive (sparks, flames). Between: both"),
				EnumField("Lighting", { "Unlit", "Lit" }, "Unlit", "Unlit: emission only. Lit: the scene's light on Albedo, plus emission"),
				Vector3Field("Albedo", glm::vec3(0.5f), 0.0f, 1.0f, "Lit particles' diffuse reflectance (wood smoke 0.6, soot 0.1)", "linear RGB"),
				FloatField("Emission", 1000.0f, 0.0f, 10000000.0f, "Luminance of the particle's color and texture (flames about 15,000, sparks 50,000)", "nits"),
				BoolField("RollOffEmission", true, "Whether emission far brighter than the frame's exposure rolls off, as an eye adapts to a fire at "
					"night: above Emission Headroom it eases toward 2 stops more, so flames keep their color and detail at dusk while the scene keeps "
					"its exposure. Off: the emission in nits whatever the exposure (it may burn white)"),
				FloatField("EmissionHeadroom", 3.0f, 0.5f, 10.0f, "How far above the frame's middle gray a particle's emission shows before it rolls "
					"off (with Roll Off Emission): more keeps more glare", "stops"),
				FloatField("AmbientScale", 1.0f, 0.0f, 10.0f, "Multiplies the ambient light lit particles take (indoors without GI: below 1)"),
				FloatField("SoftDistance", 0.3f, 0.0f, 100.0f, "The fade where particles meet the scene's surfaces (0: hard cuts)", "m"),
				FloatField("Curvature", 0.5f, 0.0f, 1.0f, "Lit particles' normals: 0 flat, 1 a sphere"),
				Vector2Field("CameraFade", glm::vec2(0.3f, 1.0f), 0.0f, 10000.0f, "Distances from the camera where particles are invisible and whole", "m"),
				FloatField("MinScreenSize", 0.0f, 0.0f, 1.0f, "The smallest size on screen, a share of the view's height"),
				FloatField("MaxScreenSize", 0.5f, 0.0f, 1.0f, "The largest size on screen, a share of the view's height"),
				Vector2Field("Pivot", glm::vec2(0.0f), -10.0f, 10.0f, "Offset of the quad's center, in sizes"),
				IntField("SortBias", 0, -1000.0f, 1000.0f, "Higher draws in front among particles at equal depths"),
				FloatField("StretchSeconds", 0.0f, 0.0f, 10.0f, "Stretched: the length per speed (0: the camera's shutter, else 1/48 s)", "s"),
			}), [](Reader& read, GPUEmitterParams& params)
			{
				GPURenderer& renderer = params.Renderer;
				renderer.Mode = read.Enum("Mode");
				renderer.Lighting = read.Enum("Lighting");
				renderer.Flags = static_cast<uint64_t>(ParticleFields::GetAsset(read.Fields, read.Descriptor, "NormalMap")) != 0 ? c_RendererNormalMap : 0u;
				if (read.Enum("Shape") == 1)
					renderer.Flags |= c_RendererPuff;
				renderer.SortBias = static_cast<int32_t>(read.Int("SortBias"));
				renderer.Albedo = read.Vector3("Albedo");
				renderer.Blend = read.Float("Blend");
				renderer.Emission = read.Float("Emission");
				renderer.EmissionHeadroom = read.Bool("RollOffEmission") ? read.Float("EmissionHeadroom") : 0.0f;
				renderer.AmbientScale = read.Float("AmbientScale");
				renderer.SoftDistance = read.Float("SoftDistance");
				renderer.Curvature = read.Float("Curvature");
				renderer.CameraFade = read.Vector2("CameraFade");
				renderer.ScreenSize = glm::vec2(read.Float("MinScreenSize"), read.Float("MaxScreenSize"));
				renderer.Pivot = read.Vector2("Pivot");
				renderer.StretchSeconds = read.Float("StretchSeconds");
				return true;
			});
	}

}
