#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Asset/MeshGeometry.h"
#include "Strata/Core/Base.h"
#include "Strata/Core/UUID.h"
#include "Strata/Math/AABB.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class Scene;

	// A solid shape of a scene that does not move while it plays (a static collider), in world space: what navigation bakes
	// its walkable surface from, without knowing the module that owns the shape.
	struct StaticGeometryShape
	{
		enum class Kind : uint8_t
		{
			Box,     // A box of half extents Size centered on World's origin
			Sphere,  // A sphere of radius Size.x at World's origin
			Capsule, // A capsule along World's Y axis: radius Size.x, half height of its cylinder Size.y
			Mesh     // Mesh's triangles placed by World
		};

		Kind Type = Kind::Box;
		// Shape space to world. Boxes and meshes: scale included. Spheres and capsules: rotation and translation only (their
		// Size is in world units, scaled as the owning module scales them).
		glm::mat4 World = glm::mat4(1.0f);
		glm::vec3 Size = glm::vec3(0.0f);
		Ref<const MeshGeometry> Mesh; // Kind::Mesh only: immutable, so that background jobs may read it
		AABB Bounds;                  // World space
		UUID Entity = UUID::Null();
		uint32_t Layer = 0;           // Collision layer (0-31)
	};

	// Appends the static, solid shapes of the scene's active entities whose bounds overlap `region` (every shape when the region
	// is not valid), and appends to outPending the mesh assets those shapes need that are still loading (requesting them,
	// never blocking). Main thread.
	using StaticGeometryGatherer = void (*)(Scene& scene, const AABB& region, std::vector<StaticGeometryShape>& outShapes,
		std::vector<AssetHandle>& outPending);

	// The gatherers of static geometry, one per module that owns solid shapes (Physics: static colliders), so that modules
	// which need the scene's solid geometry (navigation) read it without depending on those modules. Opened by
	// Engine::RegisterBuiltinModules; using it before fails ST_CORE_VERIFY. Registered at startup; thread-safe.
	class StaticGeometryRegistry
	{
	public:
		struct Entry
		{
			std::string Name;
			StaticGeometryGatherer Gather = nullptr;
		};

		static void BeginRegistration();
		// Refused (false, with an error) for an empty name, a null gatherer and a name that is registered already.
		static bool Register(std::string_view name, StaticGeometryGatherer gather);
		static std::vector<Entry> GetAll();
		// Every gatherer's shapes, in registration order (see StaticGeometryGatherer). Main thread.
		static void Gather(Scene& scene, const AABB& region, std::vector<StaticGeometryShape>& outShapes, std::vector<AssetHandle>& outPending);
	};

}
