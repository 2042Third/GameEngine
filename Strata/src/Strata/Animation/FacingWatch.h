#pragma once

#include <glm/glm.hpp>

namespace Strata
{

	// Watches whether a moving character always turns to where it walks: its clips to the side and back can then never show,
	// which is what editors tell whoever added some.
	class FacingWatch
	{
	public:
		// A stretch of game time: the velocity over the ground in the character's space (it faces +z), and in the world's
		// (metres per second).
		void Update(const glm::vec3& localVelocity, const glm::vec3& worldVelocity, float deltaTime);
		// It walked for a few seconds, in clearly different directions, and always ahead: turning to a new direction takes it a
		// moment, a longer stretch to the side or back is no turn.
		bool AlwaysFacesItsWay() const;
		// It moved to the side or back for longer than a turn takes.
		bool HasStrafed() const { return m_Strafed; }
	private:
		glm::vec2 m_FirstWay = glm::vec2(0.0f); // Of the world: where it first walked
		float m_Walked = 0.0f;                  // Seconds
		float m_Aside = 0.0f;                   // Seconds without a break
		bool m_ChangedWay = false;
		bool m_Strafed = false;
	};

}
