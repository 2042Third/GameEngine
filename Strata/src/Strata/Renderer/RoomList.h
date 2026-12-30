#pragma once

#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/SceneRenderData.h"

#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <span>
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
	// the frame's reflection probes, so a room is clear in its first frame. Keeps its storage from frame to frame: once warm, a
	// Gather allocates nothing.
	class RoomList
	{
	public:
		// Lists the rooms a view's rays may cross: with its projection times view those outside it are left out, which only rays
		// from the camera through its image allow; rays that go elsewhere (a mirrored view's, a path's) need every room (null). A view that
		// has rays of both kinds (traced reflections') lists the rooms outside it after its own, as far as they fit (`others`).
		void Gather(Scene& scene, const glm::vec3& cameraPosition, const glm::mat4* viewProjection, bool others = false);

		// Camera-relative, the view's (GetViewCount) and then the others, each nearest first (at most RenderData::c_MaxRooms: the nearest).
		std::span<const RenderData::RoomData> GetRooms() const { return m_Rooms; }
		// How many of them the view's rays may cross. The distance and the bounds below are these rooms'.
		uint32_t GetViewCount() const { return m_ViewCount; }
		// Whether the scene has an active room at all, listed or not.
		bool HasRooms() const { return m_HasRooms; }
		// No ray from the camera enters a listed room nearer than this (meters; 0 in a room, the largest float without one).
		float GetNearestDistance() const { return m_NearestDistance; }
		// The part of the image the listed rooms cover, as UVs (xy its top-left, zw its bottom-right; it may reach past the image):
		// rays through the rest cross none. All of the image and beyond when every ray counts or a room reaches the camera, and
		// empty (xy > zw) without a room.
		const glm::vec4& GetScreenBounds() const { return m_ScreenBounds; }
	private:
		struct Candidate
		{
			ReflectionProbeBox Box;
			double Distance = 0.0; // From the camera to the box (0 inside it)
			entt::entity Entity = entt::null;
			bool InView = true;
		};

		std::vector<Candidate> m_Candidates;
		std::vector<RenderData::RoomData> m_Rooms;
		uint32_t m_ViewCount = 0;
		float m_NearestDistance = 0.0f;
		glm::vec4 m_ScreenBounds = glm::vec4(0.0f);
		bool m_HasRooms = false;
	};

}
