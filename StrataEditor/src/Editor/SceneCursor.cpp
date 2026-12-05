#include "Editor/SceneCursor.h"

#include <Strata/Math/Math.h>

#include <cmath>
#include <utility>

namespace Strata
{

	namespace
	{

		nlohmann::json ToArray(const glm::vec3& value)
		{
			return nlohmann::json::array({ value.x, value.y, value.z });
		}

		std::optional<glm::vec3> FromArray(const nlohmann::json& value)
		{
			if (!value.is_array() || value.size() != 3)
				return std::nullopt;
			glm::vec3 result(0.0f);
			for (int axis = 0; axis < 3; axis++)
			{
				const nlohmann::json& component = value[static_cast<size_t>(axis)];
				if (!component.is_number() || !std::isfinite(component.get<double>()))
					return std::nullopt;
				result[axis] = static_cast<float>(component.get<double>());
			}
			return result;
		}

	}

	nlohmann::json SceneCursor::ToJson() const
	{
		return { { "position", ToArray(Position) }, { "rotation", ToArray(Math::QuatToEulerDegrees(Rotation)) }, { "visible", Visible } };
	}

	std::optional<SceneCursor> SceneCursor::FromJson(const nlohmann::json& json, const SceneCursor& base, std::string* outError)
	{
		auto fail = [outError](std::string message) -> std::optional<SceneCursor>
		{
			if (outError)
				*outError = std::move(message);
			return std::nullopt;
		};
		if (!json.is_object())
			return fail("The cursor must be an object");
		SceneCursor cursor = base;
		if (const auto it = json.find("position"); it != json.end())
		{
			const std::optional<glm::vec3> position = FromArray(*it);
			if (!position)
				return fail("'position' must be three finite numbers [x, y, z]");
			cursor.Position = *position;
		}
		if (const auto it = json.find("rotation"); it != json.end())
		{
			const std::optional<glm::vec3> rotation = FromArray(*it);
			if (!rotation)
				return fail("'rotation' must be three finite numbers (Euler angles in degrees)");
			cursor.Rotation = glm::normalize(Math::EulerDegreesToQuat(*rotation));
		}
		if (const auto it = json.find("visible"); it != json.end())
		{
			if (!it->is_boolean())
				return fail("'visible' must be true or false");
			cursor.Visible = it->get<bool>();
		}
		return cursor;
	}

}
