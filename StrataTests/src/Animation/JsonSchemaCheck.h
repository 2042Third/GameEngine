#pragma once

#include <nlohmann/json.hpp>

#include <string>

namespace Strata::Tests
{

	// A small JSON Schema checker for the subset engine schemas use: type (a name or a list), enum, const, minimum,
	// maximum, minLength, maxLength, minItems, maxItems, items, properties, required, additionalProperties (a bool or a
	// schema), oneOf, anyOf, plus the annotations title, description and default.

	// Whether `schema` is a well-formed schema of that subset: known keywords only, valid type names, bounds of the right
	// kinds and in order, required names among the properties, defaults that the schema accepts. False with the reason
	// (and the path).
	bool CheckJsonSchema(const nlohmann::json& schema, std::string* outError = nullptr);

	// Whether `value` satisfies `schema`; false with the reason (and the path).
	bool ValidateJsonSchema(const nlohmann::json& schema, const nlohmann::json& value, std::string* outError = nullptr);

}
