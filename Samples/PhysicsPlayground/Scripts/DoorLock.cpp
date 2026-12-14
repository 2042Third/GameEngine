// The Joints station's door: a self-closing door on a hinge (its spring pulls it back to 0 degrees), which bodies push open
// (shoot a ball at it, or hold E on it). L locks and unlocks it: a lock waits until the door is closed, then holds it there
// by narrowing the hinge's limits to 0..0; unlocking gives the limits back. A HUD line (StatusText) says which it is.

#include "StrataScript/StrataScript.h"

#include <cmath>

using namespace Strata;

// On the door's hinge (the joint entity under the door).
class DoorLock : public Script
{
public:
	bool Locked = false;        // Asked for: L toggles it (and the regression test sets it)
	bool LockApplied = false;   // The hinge's limits hold the door shut
	float LockAngle = 3.0f;     // Degrees: the lock engages only this close to shut
	float OpenLower = -100.0f;  // The hinge's limits while unlocked
	float OpenUpper = 100.0f;
	float Angle = 0.0f;         // The door's angle, degrees (read every step)
	Entity StatusText;          // The HUD's door line

	void OnUpdate(float) override
	{
		if (Input::IsKeyPressed(Key::L))
			Locked = !Locked;
		const char* status = !Locked ? "Door: unlocked (L locks)" : LockApplied ? "Door: locked (L unlocks)" : "Door: locks once shut";
		if (StatusText.IsValid() && status != m_Status)
		{
			StatusText.GetUI().SetText(status);
			m_Status = status;
		}
	}

	void OnFixedUpdate(float) override
	{
		const Joint hinge = GetEntity().GetJoint();
		Angle = hinge.GetAngle();
		if (Locked && !LockApplied && std::abs(Angle) <= LockAngle && hinge.SetLimits(0.0f, 0.0f))
			LockApplied = true;
		else if (!Locked && LockApplied && hinge.SetLimits(OpenLower, OpenUpper))
			LockApplied = false;
	}
private:
	const char* m_Status = nullptr; // The line the HUD shows
};

ST_SCRIPT_CLASS(DoorLock)
{
	ST_SCRIPT_FIELD(Locked);
	ST_SCRIPT_FIELD(LockApplied);
	ST_SCRIPT_FIELD(LockAngle);
	ST_SCRIPT_FIELD(OpenLower);
	ST_SCRIPT_FIELD(OpenUpper);
	ST_SCRIPT_FIELD(Angle);
	ST_SCRIPT_FIELD(StatusText);
}
