#pragma once

#include "Strata/Scene/StaticGeometry.h"

namespace Strata
{

	// The physics module's StaticGeometryGatherer ("Colliders"): the colliders of static bodies, shaped as the physics world
	// shapes them. A collider belongs to the nearest entity up its hierarchy with a RigidBody (or is a static body of its own
	// without one); colliders of dynamic and kinematic bodies, triggers, character controllers and inactive entities are left
	// out. Mesh colliders give their mesh's triangles (the Mesh Renderer's mesh when unset); meshes still loading are requested
	// and reported pending. Shapes are appended in entity UUID order, so the same scene gives the same list.
	void GatherStaticColliders(Scene& scene, const AABB& region, std::vector<StaticGeometryShape>& outShapes, std::vector<AssetHandle>& outPending);

}
