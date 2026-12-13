#include "Editor/ViewportRuler.h"

#include <glm/gtc/constants.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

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
				if (!std::isfinite(result[axis]))
					return std::nullopt;
			}
			return result;
		}

		// Two decimals, and never "-0.00" for a run that rounds to nothing.
		std::string FormatMeters(float value)
		{
			if (std::abs(value) < 0.005f)
				value = 0.0f;
			return fmt::format("{:.2f}", value);
		}

	}

	float ViewportRuler::GetSlopeDegrees() const
	{
		const glm::vec3 delta = End - Start;
		const float horizontal = std::sqrt(delta.x * delta.x + delta.z * delta.z);
		if (!(horizontal > 0.0f) && !(std::abs(delta.y) > 0.0f))
			return 0.0f;
		return glm::degrees(std::atan2(std::abs(delta.y), horizontal));
	}

	std::string ViewportRuler::GetLengthText() const
	{
		return FormatMeters(GetLength()) + " m";
	}

	std::string ViewportRuler::GetDetailText() const
	{
		// The height as "rise" and the horizontal as "run", words that mean the same in every axis convention (a Blender user's
		// Z is Strata's Y); the run's parts along the world's X and Z after it.
		const glm::vec3 delta = End - Start;
		const float run = std::sqrt(delta.x * delta.x + delta.z * delta.z);
		return fmt::format("rise {}  run {} (x {}, z {})  slope {:.1f}\xc2\xb0", FormatMeters(delta.y), FormatMeters(run), FormatMeters(delta.x),
			FormatMeters(delta.z), GetSlopeDegrees());
	}

	nlohmann::json ViewportRuler::ToJson() const
	{
		return { { "start", ToArray(Start) }, { "end", ToArray(End) } };
	}

	std::optional<ViewportRuler> ViewportRuler::FromJson(const nlohmann::json& json, std::string* outError)
	{
		const auto fail = [outError](std::string error) -> std::optional<ViewportRuler>
		{
			if (outError)
				*outError = std::move(error);
			return std::nullopt;
		};
		if (!json.is_object())
			return fail("a ruler must be an object {start, end}");
		ViewportRuler ruler;
		for (const auto& [name, field] : { std::pair { "start", &ruler.Start }, std::pair { "end", &ruler.End } })
		{
			const auto it = json.find(name);
			if (it == json.end())
				return fail(fmt::format("a ruler needs '{}'", name));
			const std::optional<glm::vec3> value = FromArray(*it);
			if (!value)
				return fail(fmt::format("a ruler's '{}' must be three finite numbers [x, y, z]", name));
			*field = *value;
		}
		return ruler;
	}

	nlohmann::json ViewportRuler::Describe() const
	{
		nlohmann::json json = ToJson();
		json["length"] = GetLength();
		json["delta"] = ToArray(End - Start);
		json["slope"] = GetSlopeDegrees();
		return json;
	}

	nlohmann::json RulersToJson(const std::vector<ViewportRuler>& rulers)
	{
		nlohmann::json json = nlohmann::json::array();
		for (const ViewportRuler& ruler : rulers)
			json.push_back(ruler.ToJson());
		return json;
	}

	std::optional<std::vector<ViewportRuler>> RulersFromJson(const nlohmann::json& json, std::string* outError)
	{
		const auto fail = [outError](std::string error) -> std::optional<std::vector<ViewportRuler>>
		{
			if (outError)
				*outError = std::move(error);
			return std::nullopt;
		};
		if (!json.is_array())
			return fail("rulers must be an array");
		if (json.size() > ViewportRuler::c_MaxPerScene)
			return fail(fmt::format("at most {} rulers per scene", ViewportRuler::c_MaxPerScene));
		std::vector<ViewportRuler> rulers;
		rulers.reserve(json.size());
		for (const nlohmann::json& value : json)
		{
			std::string error;
			const std::optional<ViewportRuler> ruler = ViewportRuler::FromJson(value, &error);
			if (!ruler)
				return fail(std::move(error));
			rulers.push_back(*ruler);
		}
		return rulers;
	}

}
