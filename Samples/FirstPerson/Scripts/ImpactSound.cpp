// A sound where its body hits something hard enough: a crate or a barrel landing after a throw or a fall. On a dynamic
// body (an entity with a RigidBody); the speed is the body's own towards what it hit, as of the fixed step before the
// contact began, so bodies that only rest on each other stay quiet.

#include "StrataScript/StrataScript.h"

#include <algorithm>

using namespace Strata;

class ImpactSound : public Script
{
public:
	AssetHandle Sound;
	float MinSpeed = 1.5f;           // Meters per second into the contact below which nothing plays
	float FullSpeed = 6.0f;          // The speed of a hit at full volume
	float Volume = 0.8f;
	float MinInterval = 0.12f;       // Seconds between two sounds of the body (a bounce, a slide)
	int32_t Impacts = 0;             // Sounds played (the regression test reads it)

	void OnCreate() override
	{
		if (Sound)
			Assets::RequestLoad(Sound);
	}

	void OnFixedUpdate(float) override
	{
		m_Velocity = GetEntity().GetRigidBody().GetLinearVelocity();
	}

	void OnCollisionEnter(const Collision& collision) override
	{
		// The normal points from this body towards the other: the speed along it is how hard this body ran into it.
		const float speed = glm::dot(m_Velocity, collision.Normal);
		const double now = Time::GetElapsedTime();
		if (speed < MinSpeed || now - m_LastImpact < static_cast<double>(MinInterval))
			return;
		m_LastImpact = now;
		Impacts++;
		if (Sound)
			Audio::PlayOneShotAt(Sound, collision.Point, Volume * std::clamp(speed / std::max(FullSpeed, MinSpeed), 0.0f, 1.0f));
	}
private:
	glm::vec3 m_Velocity = glm::vec3(0.0f);
	double m_LastImpact = -1.0e9;
};

ST_SCRIPT_CLASS(ImpactSound)
{
	ST_SCRIPT_FIELD(Sound);
	ST_SCRIPT_FIELD(MinSpeed);
	ST_SCRIPT_FIELD(FullSpeed);
	ST_SCRIPT_FIELD(Volume);
	ST_SCRIPT_FIELD(MinInterval);
	ST_SCRIPT_FIELD(Impacts);
}
