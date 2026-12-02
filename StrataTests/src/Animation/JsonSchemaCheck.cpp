#include "Animation/JsonSchemaCheck.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <string_view>

namespace Strata::Tests
{

	namespace
	{

		constexpr std::array<std::string_view, 7> c_TypeNames = { "null", "boolean", "integer", "number", "string", "array", "object" };
		constexpr std::array<std::string_view, 18> c_Keywords = { "type", "enum", "const", "minimum", "maximum", "minLength", "maxLength", "minItems", "maxItems",
			"items", "properties", "required", "additionalProperties", "oneOf", "anyOf", "title", "description", "default" };

		bool Fail(std::string* outError, const std::string& path, const std::string& message)
		{
			if (outError)
				*outError = (path.empty() ? std::string("(root)") : path) + ": " + message;
			return false;
		}

		bool MatchesType(std::string_view type, const nlohmann::json& value)
		{
			if (type == "null")
				return value.is_null();
			if (type == "boolean")
				return value.is_boolean();
			if (type == "integer")
				return value.is_number_integer() || (value.is_number_float() && std::floor(value.get<double>()) == value.get<double>());
			if (type == "number")
				return value.is_number();
			if (type == "string")
				return value.is_string();
			if (type == "array")
				return value.is_array();
			if (type == "object")
				return value.is_object();
			return false;
		}

		bool CheckSchemaAt(const nlohmann::json& schema, const std::string& path, std::string* outError);

		bool CheckSchemaList(const nlohmann::json& list, const std::string& path, std::string* outError)
		{
			if (!list.is_array() || list.empty())
				return Fail(outError, path, "must be a non-empty array of schemas");
			for (size_t index = 0; index < list.size(); index++)
			{
				if (!CheckSchemaAt(list[index], path + "/" + std::to_string(index), outError))
					return false;
			}
			return true;
		}

		bool IsNonNegativeInteger(const nlohmann::json& value)
		{
			return value.is_number_integer() && value.get<int64_t>() >= 0;
		}

		bool CheckSchemaAt(const nlohmann::json& schema, const std::string& path, std::string* outError)
		{
			if (!schema.is_object())
				return Fail(outError, path, "a schema is an object");
			for (const auto& [key, value] : schema.items())
			{
				if (std::find(c_Keywords.begin(), c_Keywords.end(), key) == c_Keywords.end())
					return Fail(outError, path, "unknown keyword \"" + key + "\"");
			}
			if (const auto type = schema.find("type"); type != schema.end())
			{
				const nlohmann::json names = type->is_array() ? *type : nlohmann::json::array({ *type });
				if (names.empty())
					return Fail(outError, path + "/type", "lists no type");
				for (const nlohmann::json& name : names)
				{
					if (!name.is_string() || std::find(c_TypeNames.begin(), c_TypeNames.end(), name.get<std::string>()) == c_TypeNames.end())
						return Fail(outError, path + "/type", "unknown type " + name.dump());
				}
			}
			if (const auto values = schema.find("enum"); values != schema.end() && (!values->is_array() || values->empty()))
				return Fail(outError, path + "/enum", "must be a non-empty array");
			for (const char* bound : { "minimum", "maximum" })
			{
				if (const auto value = schema.find(bound); value != schema.end() && !value->is_number())
					return Fail(outError, path + "/" + bound, "must be a number");
			}
			if (schema.contains("minimum") && schema.contains("maximum") && schema["minimum"].get<double>() > schema["maximum"].get<double>())
				return Fail(outError, path, "minimum is above maximum");
			for (const char* bound : { "minLength", "maxLength", "minItems", "maxItems" })
			{
				if (const auto value = schema.find(bound); value != schema.end() && !IsNonNegativeInteger(*value))
					return Fail(outError, path + "/" + bound, "must be a non-negative integer");
			}
			if (schema.contains("minItems") && schema.contains("maxItems") && schema["minItems"].get<int64_t>() > schema["maxItems"].get<int64_t>())
				return Fail(outError, path, "minItems is above maxItems");
			if (const auto items = schema.find("items"); items != schema.end() && !CheckSchemaAt(*items, path + "/items", outError))
				return false;
			std::set<std::string> propertyNames;
			if (const auto properties = schema.find("properties"); properties != schema.end())
			{
				if (!properties->is_object())
					return Fail(outError, path + "/properties", "must be an object");
				for (const auto& [name, property] : properties->items())
				{
					propertyNames.insert(name);
					if (!CheckSchemaAt(property, path + "/properties/" + name, outError))
						return false;
				}
			}
			if (const auto required = schema.find("required"); required != schema.end())
			{
				if (!required->is_array())
					return Fail(outError, path + "/required", "must be an array");
				for (const nlohmann::json& name : *required)
				{
					if (!name.is_string() || !propertyNames.contains(name.get<std::string>()))
						return Fail(outError, path + "/required", "names " + name.dump() + ", which is no property");
				}
			}
			if (const auto additional = schema.find("additionalProperties"); additional != schema.end() && !additional->is_boolean()
				&& !CheckSchemaAt(*additional, path + "/additionalProperties", outError))
				return false;
			for (const char* list : { "oneOf", "anyOf" })
			{
				if (const auto schemas = schema.find(list); schemas != schema.end() && !CheckSchemaList(*schemas, path + "/" + list, outError))
					return false;
			}
			for (const char* text : { "title", "description" })
			{
				if (const auto value = schema.find(text); value != schema.end() && !value->is_string())
					return Fail(outError, path + "/" + text, "must be a string");
			}
			if (const auto value = schema.find("default"); value != schema.end())
			{
				std::string error;
				if (!ValidateJsonSchema(schema, *value, &error))
					return Fail(outError, path + "/default", "is refused by its own schema (" + error + ")");
			}
			return true;
		}

		bool ValidateAt(const nlohmann::json& schema, const nlohmann::json& value, const std::string& path, std::string* outError)
		{
			if (const auto type = schema.find("type"); type != schema.end())
			{
				const nlohmann::json names = type->is_array() ? *type : nlohmann::json::array({ *type });
				const bool matches = std::any_of(names.begin(), names.end(), [&value](const nlohmann::json& name) { return MatchesType(name.get<std::string>(), value); });
				if (!matches)
					return Fail(outError, path, value.dump() + " is not of type " + type->dump());
			}
			if (const auto values = schema.find("enum"); values != schema.end() && std::find(values->begin(), values->end(), value) == values->end())
				return Fail(outError, path, value.dump() + " is not one of " + values->dump());
			if (const auto constant = schema.find("const"); constant != schema.end() && *constant != value)
				return Fail(outError, path, value.dump() + " is not " + constant->dump());
			if (value.is_number())
			{
				if (const auto minimum = schema.find("minimum"); minimum != schema.end() && value.get<double>() < minimum->get<double>())
					return Fail(outError, path, value.dump() + " is below " + minimum->dump());
				if (const auto maximum = schema.find("maximum"); maximum != schema.end() && value.get<double>() > maximum->get<double>())
					return Fail(outError, path, value.dump() + " is above " + maximum->dump());
			}
			if (value.is_string())
			{
				const size_t length = value.get<std::string>().size();
				if (const auto minimum = schema.find("minLength"); minimum != schema.end() && length < minimum->get<size_t>())
					return Fail(outError, path, "the string is too short");
				if (const auto maximum = schema.find("maxLength"); maximum != schema.end() && length > maximum->get<size_t>())
					return Fail(outError, path, "the string is too long");
			}
			if (value.is_array())
			{
				if (const auto minimum = schema.find("minItems"); minimum != schema.end() && value.size() < minimum->get<size_t>())
					return Fail(outError, path, "too few items");
				if (const auto maximum = schema.find("maxItems"); maximum != schema.end() && value.size() > maximum->get<size_t>())
					return Fail(outError, path, "too many items");
				if (const auto items = schema.find("items"); items != schema.end())
				{
					for (size_t index = 0; index < value.size(); index++)
					{
						if (!ValidateAt(*items, value[index], path + "/" + std::to_string(index), outError))
							return false;
					}
				}
			}
			if (value.is_object())
			{
				const auto properties = schema.find("properties");
				for (const auto& [key, item] : value.items())
				{
					if (properties != schema.end() && properties->contains(key))
					{
						if (!ValidateAt((*properties)[key], item, path + "/" + key, outError))
							return false;
						continue;
					}
					const auto additional = schema.find("additionalProperties");
					if (additional == schema.end())
						continue;
					if (additional->is_boolean())
					{
						if (!additional->get<bool>())
							return Fail(outError, path, "has the unknown member \"" + key + "\"");
					}
					else if (!ValidateAt(*additional, item, path + "/" + key, outError))
					{
						return false;
					}
				}
				if (const auto required = schema.find("required"); required != schema.end())
				{
					for (const nlohmann::json& name : *required)
					{
						if (!value.contains(name.get<std::string>()))
							return Fail(outError, path, "lacks the required member " + name.dump());
					}
				}
			}
			if (const auto oneOf = schema.find("oneOf"); oneOf != schema.end())
			{
				size_t matches = 0;
				for (const nlohmann::json& option : *oneOf)
					matches += ValidateAt(option, value, path, nullptr) ? 1 : 0;
				if (matches != 1)
					return Fail(outError, path, "matches " + std::to_string(matches) + " of the oneOf schemas, not 1");
			}
			if (const auto anyOf = schema.find("anyOf"); anyOf != schema.end())
			{
				const bool any = std::any_of(anyOf->begin(), anyOf->end(), [&](const nlohmann::json& option) { return ValidateAt(option, value, path, nullptr); });
				if (!any)
					return Fail(outError, path, "matches none of the anyOf schemas");
			}
			return true;
		}

	}

	bool CheckJsonSchema(const nlohmann::json& schema, std::string* outError)
	{
		return CheckSchemaAt(schema, {}, outError);
	}

	bool ValidateJsonSchema(const nlohmann::json& schema, const nlohmann::json& value, std::string* outError)
	{
		return ValidateAt(schema, value, {}, outError);
	}

}
