#pragma once

#include <Strata/Core/UUID.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace Strata
{

	// The Euler angles (degrees) last typed or dragged for an entity's rotation property, kept by the editor as Unity's
	// Inspector keeps them, so the angles read back as they were entered while they still give the rotation. The rotation
	// alone cannot say which angles were meant: every rotation has two sets of them, and at a yaw of +-90 degrees only the
	// difference of pitch and roll is defined. Stale hints cost nothing: they are used only while they match. Main thread only.
	class RotationHints
	{
	public:
		// How far (degrees) the rotation the angles give may be from the one they describe and still read as them: more than a
		// float quaternion's rounding and a world matrix's decomposition, less than any rotation a person sets on purpose.
		static constexpr double c_MatchDegrees = 0.005;
		// Hints kept before all are dropped (an editor session edits far fewer rotations).
		static constexpr size_t c_MaxHints = 65536;

		void Record(UUID entity, std::string_view component, std::string_view property, const glm::vec3& angles);
		// The angles recorded for the property while they give `rotation` (Matches); nullopt otherwise.
		std::optional<glm::vec3> Find(UUID entity, std::string_view component, std::string_view property, const glm::quat& rotation) const;

		// Whether the angles give `rotation` within c_MatchDegrees (either sign of the quaternion).
		static bool Matches(const glm::vec3& angles, const glm::quat& rotation);
	private:
		static std::string MakeKey(UUID entity, std::string_view component, std::string_view property);
	private:
		std::unordered_map<std::string, glm::vec3> m_Angles;
	};

}
