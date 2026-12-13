#pragma once

#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace Strata
{

	class Scene;

	// Fit to Room (lighting.fitProbe, lighting.addRoomProbe): the box of a reflection probe standing in a closed room, each face at
	// the far side of the wall, floor slab or ceiling it looks at, a margin short of it (DeveloperGuide "Reflections"). A box
	// drawn to the room's inner surfaces fades out on them (BlendDistance), so the sky lights the walls; a face in the middle of
	// a wall leaves what stands in the wall's thickness (a door, a doorway's jambs) half lit by the sky. Rays from the probe
	// toward each face of its box (along the box's axis and at slopes toward the face's edges, so a window or a doorway on the
	// axis does not hide the wall) find the inner surface each face looks at; a ray back from beyond the wall measures its
	// thickness there.
	namespace RoomFit
	{

		constexpr float c_MaxDistance = 50.0f;      // Meters a ray looks for a surface: a face with none is not a closed room
		constexpr float c_MaxThickness = 1.0f;      // Meters: a thicker wall (or a solid one) counts as this thick
		constexpr float c_AssumedThickness = 0.2f;  // Meters, when the back ray meets only something other than the wall
		constexpr float c_MinThickness = 0.02f;     // Meters: a thinner wall counts as this thick
		constexpr float c_BlendShare = 0.8f;        // BlendDistance: this share of the thinnest wall's half thickness...
		constexpr float c_MinBlendDistance = 0.01f; // ...and at least this (meters)
		constexpr float c_FaceMarginShare = 0.1f;   // A face lies this share of BlendDistance short of its wall's far side
		constexpr float c_MinClearance = 0.05f;     // Meters a surface must be from the probe: closer, the probe stands in it
		constexpr uint32_t c_FaceCount = 6;

		// A face of the box: 0 to 5 are +X, -X, +Y, -Y, +Z, -Z of the probe's axes.
		struct FaceFit
		{
			float Inner = 0.0f;     // Meters from the probe to the surface the face looks at, along the face's axis
			float Thickness = 0.0f; // Meters, of the wall there: 0 for a wall without a far side (a plane, a one-sided mesh)
			uint32_t Rays = 0;      // Rays that met that surface
		};

		struct BoxFit
		{
			glm::vec3 Center = glm::vec3(0.0f);           // World position of the box's center: where the probe goes
			glm::quat Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f); // The box's axes in the world (the probe's rotation)
			glm::vec3 HalfSize = glm::vec3(0.0f);         // World meters along the axes
			float BlendDistance = c_MinBlendDistance;
			std::array<FaceFit, c_FaceCount> Faces;
		};

		struct FitResult
		{
			std::optional<BoxFit> Box; // Null on failure
			std::string Error;         // Why there is no box
			bool Loading = false;      // A mesh a ray met was still loading (its bounds stood in): try again once it loaded
			bool MeshMissing = false;  // A mesh a ray met is missing or failed to load (its bounds stood in and will): fix it first
		};

		// The box of `probe` (an entity of `scene`, which needs no ReflectionProbe component yet) from where it stands, along its
		// world axes. Main thread (SceneRaycast).
		FitResult FitProbe(Scene& scene, Entity probe);

		// "+X", "-X", "+Y", "-Y", "+Z" or "-Z".
		const char* GetFaceName(uint32_t face);

	}

}
