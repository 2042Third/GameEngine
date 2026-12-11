#include "Editor/RotationHints.h"

#include <Strata/Math/Math.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>

namespace Strata
{

	void RotationHints::Record(UUID entity, std::string_view component, std::string_view property, const glm::vec3& angles)
	{
		if (!std::isfinite(angles.x) || !std::isfinite(angles.y) || !std::isfinite(angles.z))
			return;
		std::string key = MakeKey(entity, component, property);
		if (m_Angles.size() >= c_MaxHints && !m_Angles.contains(key))
			m_Angles.clear();
		m_Angles[std::move(key)] = angles;
	}

	std::optional<glm::vec3> RotationHints::Find(UUID entity, std::string_view component, std::string_view property, const glm::quat& rotation) const
	{
		const auto found = m_Angles.find(MakeKey(entity, component, property));
		if (found == m_Angles.end() || !Matches(found->second, rotation))
			return std::nullopt;
		return found->second;
	}

	bool RotationHints::Matches(const glm::vec3& angles, const glm::quat& rotation)
	{
		const glm::quat given = Math::EulerDegreesToQuat(angles);
		const glm::dquat a(given.w, given.x, given.y, given.z);
		const glm::dquat b(rotation.w, rotation.x, rotation.y, rotation.z);
		const double lengths = glm::length(a) * glm::length(b);
		if (!std::isfinite(lengths) || lengths < 1e-30)
			return false;
		// The angle between two rotations is 2 * acos(|dot|) of their unit quaternions.
		const double cosine = std::min(1.0, std::abs(glm::dot(a, b)) / lengths);
		const double halfLimit = glm::radians(c_MatchDegrees) * 0.5;
		return cosine >= std::cos(halfLimit);
	}

	std::string RotationHints::MakeKey(UUID entity, std::string_view component, std::string_view property)
	{
		return fmt::format("{}/{}/{}", entity.ToString(), component, property);
	}

}
