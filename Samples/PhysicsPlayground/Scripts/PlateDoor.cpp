// The Joints station's plate door: a pressure plate in front of a door that slides up on a slider joint. Any body on the
// plate (a ball shot onto it, a crate dragged over with E) opens the door with the slider's motor; once the plate has been
// empty for HoldOpen seconds the motor lowers it again.

#include "StrataScript/StrataScript.h"

#include <algorithm>
#include <cstdint>

using namespace Strata;

// On the plate's trigger (a static trigger box over the plate).
class PlateDoor : public Script
{
public:
	Entity Door;                // The door's slider joint
	float DoorSpeed = 1.2f;     // m/s, up and down
	float DoorForce = 2000.0f;  // N, the most the motor pushes with
	float HoldOpen = 1.0f;      // Seconds the door stays open after the plate is empty
	int32_t OnPlate = 0;        // Bodies on the plate: a field, so a hot reload keeps the count (every Enter has its Exit)
	bool Open = false;
	float DoorPosition = 0.0f;  // Meters the door is up (read every step)

	void OnTriggerEnter(const Collision&) override
	{
		OnPlate++;
	}

	void OnTriggerExit(const Collision&) override
	{
		OnPlate = std::max(OnPlate - 1, 0);
	}

	void OnFixedUpdate(float fixedDeltaTime) override
	{
		m_EmptyTime = OnPlate > 0 ? 0.0f : m_EmptyTime + fixedDeltaTime;
		const bool open = OnPlate > 0 || m_EmptyTime < HoldOpen;
		const Joint door = Door.GetJoint();
		DoorPosition = door.GetPosition();
		if (open != Open && door.SetMotor(open ? DoorSpeed : -DoorSpeed, DoorForce))
			Open = open;
	}
private:
	float m_EmptyTime = 1.0e6f; // Seconds the plate has been empty: closed at the start
};

ST_SCRIPT_CLASS(PlateDoor)
{
	ST_SCRIPT_FIELD(Door);
	ST_SCRIPT_FIELD(DoorSpeed);
	ST_SCRIPT_FIELD(DoorForce);
	ST_SCRIPT_FIELD(HoldOpen);
	ST_SCRIPT_FIELD(OnPlate);
	ST_SCRIPT_FIELD(Open);
	ST_SCRIPT_FIELD(DoorPosition);
}
