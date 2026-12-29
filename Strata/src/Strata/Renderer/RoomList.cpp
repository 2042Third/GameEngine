#include "stpch.h"
#include "Strata/Renderer/RoomList.h"

#include "Strata/Math/Frustum.h"
#include "Strata/Renderer/ReflectionProbeOrder.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Strata
{

	namespace
	{

		constexpr double c_NearestShare = 0.999;
		constexpr float c_Everywhere = 1.0e30f; // UVs no pixel lies past
		// A corner nearer the camera's plane than this has no place in the image (perspective; an orthographic view's w is 1).
		constexpr double c_MinCornerW = 0.05;

		// Adds a box's corners to the UVs `low` to `high`. False when one lies beside or behind the camera.
		bool ProjectBox(const ReflectionProbeBox& box, const glm::dmat4& viewProjection, glm::vec2& low, glm::vec2& high)
		{
			for (int corner = 0; corner < 8; corner++)
			{
				glm::dvec3 point = box.Center;
				for (int axis = 0; axis < 3; axis++)
					point += glm::dvec3(box.Axes[axis]) * static_cast<double>((corner >> axis & 1) != 0 ? box.Extents[axis] : -box.Extents[axis]);
				const glm::dvec4 clip = viewProjection * glm::dvec4(point, 1.0);
				if (!(clip.w > c_MinCornerW))
					return false;
				const glm::vec2 uv(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5);
				low = glm::min(low, uv);
				high = glm::max(high, uv);
			}
			return true;
		}

	}

	std::optional<ReflectionProbeBox> ReflectionProbeBox::Create(const ReflectionProbeComponent& probe, const glm::mat4& world)
	{
		ReflectionProbeBox box;
		for (int axis = 0; axis < 3; axis++)
		{
			const glm::vec3 column = glm::vec3(world[axis]);
			const float length = glm::length(column);
			if (!std::isfinite(length) || !(length > 1e-6f) || !std::isfinite(world[3][axis]))
				return std::nullopt;
			const float extent = probe.Extents[axis];
			box.Axes[axis] = column / length;
			box.Extents[axis] = (std::isfinite(extent) ? std::max(extent, ReflectionProbeComponent::c_MinExtent) : ReflectionProbeComponent::c_MinExtent) * length;
		}
		box.Center = glm::dvec3(glm::vec3(world[3]));
		return box;
	}

	void RoomList::Gather(Scene& scene, const glm::vec3& cameraPosition, const glm::mat4* viewProjection, bool others)
	{
		m_Candidates.clear();
		m_Rooms.clear();
		m_HasRooms = false;
		const glm::dvec3 camera(cameraPosition);
		const std::optional<Frustum> view = viewProjection ? std::optional<Frustum>(*viewProjection) : std::nullopt;
		for (auto [entity, probe, world] : scene.GetRegistry().view<ReflectionProbeComponent, WorldTransformComponent>().each())
		{
			if (!probe.Room || !world.ActiveInHierarchy)
				continue;
			const std::optional<ReflectionProbeBox> box = ReflectionProbeBox::Create(probe, world.Matrix);
			if (!box)
				continue;
			m_HasRooms = true;
			const bool inView = !view || view->IsSphereVisible(glm::vec3(box->Center), glm::length(box->Extents));
			if (!inView && !others)
				continue;
			m_Candidates.push_back(Candidate { *box, ReflectionProbeOrder::DistanceToBox(camera, box->Center, box->Axes, box->Extents), entity, inView });
		}
		std::sort(m_Candidates.begin(), m_Candidates.end(), [](const Candidate& a, const Candidate& b)
		{
			if (a.InView != b.InView)
				return a.InView;
			return a.Distance != b.Distance ? a.Distance < b.Distance : a.Entity < b.Entity;
		});
		if (m_Candidates.size() > RenderData::c_MaxRooms)
			m_Candidates.resize(RenderData::c_MaxRooms);
		m_ViewCount = static_cast<uint32_t>(std::count_if(m_Candidates.begin(), m_Candidates.end(), [](const Candidate& candidate) { return candidate.InView; }));
		// A little nearer than it is: the shaders' distances are rounded.
		m_NearestDistance = m_ViewCount == 0 ? std::numeric_limits<float>::max() : static_cast<float>(m_Candidates.front().Distance * c_NearestShare);
		glm::vec2 low(c_Everywhere);
		glm::vec2 high(-c_Everywhere);
		bool everywhere = !viewProjection;
		for (const Candidate& candidate : m_Candidates)
		{
			everywhere = everywhere || (candidate.InView && !ProjectBox(candidate.Box, glm::dmat4(*viewProjection), low, high));
			// A camera-relative point times a row: where it lies between the box's two faces along the row's axis, -1 to 1.
			const glm::dvec3 center = candidate.Box.Center - camera;
			RenderData::RoomData room;
			for (int axis = 0; axis < 3; axis++)
			{
				const glm::dvec3 row = glm::dvec3(candidate.Box.Axes[axis]) / static_cast<double>(candidate.Box.Extents[axis]);
				room.Rows[axis] = glm::vec4(glm::vec3(row), static_cast<float>(-glm::dot(row, center)));
			}
			m_Rooms.push_back(room);
		}
		m_ScreenBounds = everywhere ? glm::vec4(-c_Everywhere, -c_Everywhere, c_Everywhere, c_Everywhere) : glm::vec4(low, high);
	}

}
