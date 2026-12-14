// The Joints station's lever and gate: the lever springs back upright on its hinge; pulled past OpenAngle (hold E on it and
// drag it), it toggles the gate, a sliding door on a slider joint whose motor carries it open or shut. The lever has to come
// back below RearmAngle before the next pull counts (hysteresis), so one pull is one toggle.

#include "StrataScript/StrataScript.h"

#include <cmath>

using namespace Strata;

// On the lever's hinge (the joint entity under the lever's handle).
class LeverGate : public Script
{
public:
	Entity Gate;               // The gate's slider joint
	float OpenAngle = 30.0f;   // Degrees either way that count as a pull
	float RearmAngle = 10.0f;
	float GateSpeed = 1.5f;    // m/s
	float GateForce = 2000.0f; // N, the most the motor pushes with
	bool GateOpen = false;
	bool Armed = true;
	float LeverAngle = 0.0f;   // Degrees (read every step)
	float GatePosition = 0.0f; // Meters along the slider (read every step)

	void OnFixedUpdate(float) override
	{
		const Joint lever = GetEntity().GetJoint();
		const Joint gate = Gate.GetJoint();
		LeverAngle = lever.GetAngle();
		GatePosition = gate.GetPosition();
		if (Armed && std::abs(LeverAngle) >= OpenAngle)
		{
			Armed = false;
			if (gate.SetMotor(GateOpen ? -GateSpeed : GateSpeed, GateForce))
				GateOpen = !GateOpen;
		}
		else if (!Armed && std::abs(LeverAngle) <= RearmAngle)
		{
			Armed = true;
		}
	}
};

ST_SCRIPT_CLASS(LeverGate)
{
	ST_SCRIPT_FIELD(Gate);
	ST_SCRIPT_FIELD(OpenAngle);
	ST_SCRIPT_FIELD(RearmAngle);
	ST_SCRIPT_FIELD(GateSpeed);
	ST_SCRIPT_FIELD(GateForce);
	ST_SCRIPT_FIELD(GateOpen);
	ST_SCRIPT_FIELD(Armed);
	ST_SCRIPT_FIELD(LeverAngle);
	ST_SCRIPT_FIELD(GatePosition);
}
