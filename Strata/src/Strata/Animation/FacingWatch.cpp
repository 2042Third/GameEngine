#include "stpch.h"
#include "Strata/Animation/FacingWatch.h"

#include <cmath>

namespace Strata
{

	namespace
	{

		constexpr float c_WalkingSpeed = 0.5f;    // Metres per second
		constexpr float c_WalkedTime = 4.0f;      // Seconds of walking before it says anything
		constexpr float c_LongestTurn = 1.0f;     // Seconds aside that may still be a turn
		constexpr float c_AsideCosine = 0.906f;   // 25 degrees off its facing
		constexpr float c_AnotherWayCosine = 0.5f; // 60 degrees off the first way

	}

	void FacingWatch::Update(const glm::vec3& localVelocity, const glm::vec3& worldVelocity, float deltaTime)
	{
		const float speed = glm::length(glm::vec2(localVelocity.x, localVelocity.z));
		if (!(speed >= c_WalkingSpeed) || !std::isfinite(speed) || !(deltaTime > 0.0f))
			return;
		if (localVelocity.z < speed * c_AsideCosine)
		{
			m_Aside += deltaTime;
			m_Strafed = m_Strafed || m_Aside >= c_LongestTurn;
			return;
		}
		m_Aside = 0.0f;
		m_Walked += deltaTime;
		const glm::vec2 way = glm::vec2(worldVelocity.x, worldVelocity.z) / speed;
		if (m_FirstWay == glm::vec2(0.0f))
			m_FirstWay = way;
		m_ChangedWay = m_ChangedWay || glm::dot(way, m_FirstWay) < c_AnotherWayCosine;
	}

	bool FacingWatch::AlwaysFacesItsWay() const
	{
		return !m_Strafed && m_ChangedWay && m_Walked >= c_WalkedTime;
	}

}
