#pragma once

#include "Strata/Reflection/ComponentGizmo.h"
#include "Strata/Scene/SceneServices.h"

namespace Strata
{

	// The editor gizmo of a joint component type (ComponentGizmoGroup::Joint): a marker at the joint's anchor and, where the
	// gizmo settings ask for the whole shape (the joint or one of its bodies listed), lines to the bodies' centers of mass in
	// two shades and the type's axes and limits (a hinge's axis, limit arc and needle; a slider's segment with end ticks; a
	// ball's cone and twist arc; a distance joint's segment with its length marks; a wheel's suspension, steering arc and
	// axle; a motor's target axes). While the scene's physics runs, they are drawn from the live frames, so a door's arc
	// turns with its frame and broken or waiting joints show in the warning color.
	ComponentGizmoFunction GetJointGizmo(PhysicsJointType type);

}
