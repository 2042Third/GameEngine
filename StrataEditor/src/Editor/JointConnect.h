#pragma once

#include <Strata/Scene/Entity.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	class Scene;

	// Which joints Connect makes between bodies (physics.connect, Blender's Object > Rigid Body > Connect), and why a set of
	// bodies makes none that physics would simulate: one plan for the command and for the menus that offer it, so a menu
	// item is disabled for exactly what the command refuses.
	namespace JointConnect
	{

		enum class Pattern : uint8_t
		{
			SelectedToActive = 0, // Each other body to the active one
			Chain                 // From the active body on, each body to the one before it, nearest first
		};

		struct Connection
		{
			Entity BodyA; // Invalid for the world
			Entity BodyB; // The joint goes under it
		};

		// The joints for `entities` (each once; `active` one of them): one body is held to the world; several follow the pattern
		// (a chain as Blender's Chain by Distance: from the active body, each next link the nearest of those left, ties in the
		// order given).
		std::vector<Connection> Plan(const Scene& scene, std::span<const Entity> entities, Entity active, Pattern pattern);

		// Why the connections would make no working joint, naming the entities: one of `entities` owns no body, a pair is one
		// body, or a pair has no dynamic body. Nullopt when every joint would be simulated.
		std::optional<std::string> Check(std::span<const Entity> entities, std::span<const Connection> connections);

	}

}
