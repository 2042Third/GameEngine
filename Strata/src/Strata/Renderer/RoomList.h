#pragma once

#include "Strata/Math/Frustum.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/SceneRenderData.h"

#include <glm/glm.hpp>

#include <optional>
#include <vector>

namespace Strata
{

	class Scene;

	// A reflection probe's box in the world, which follows its entity: the axes of the world matrix, the extents scaled with
	// them.
	struct ReflectionProbeBox
	{
		glm::dvec3 Center = glm::dvec3(0.0);
		glm::vec3 Axes[3] = {};                 // Unit axes
		glm::vec3 Extents = glm::vec3(0.0f);    // Half extents along them (meters)

		// Null for an entity without a finite place and size (a zero scale, a value that is no number).
		static std::optional<ReflectionProbeBox> Create(const ReflectionProbeComponent& probe, const glm::mat4& world);
	};

	// The scene's rooms (ReflectionProbeComponent::Room): the boxes in which there is no outdoor haze and fog (Include/Rooms.slang,
	// DeveloperGuide "Rooms"). Taken from the components alone, whether or not a probe has a capture, has it loaded or is among
	// the frame's reflection probes, so a room is clear in its first frame.
	namespace RoomList
	{

		struct RoomsInView
		{
			// Camera-relative, nearest first (at most RenderData::c_MaxRooms: the nearest).
			std::vector<RenderData::RoomData> Rooms;
			// Whether the scene has an active room at all, listed or not.
			bool SceneHasRooms = false;
		};

		// The rooms a view's rays may cross: with `view` those outside it are left out, which only rays from the camera through
		// its image allow; rays that go elsewhere (a mirrored view's, a traced hit's) need every room (null).
		RoomsInView Gather(Scene& scene, const glm::vec3& cameraPosition, const Frustum* view);

	}

}
