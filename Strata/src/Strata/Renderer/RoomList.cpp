#include "stpch.h"
#include "Strata/Renderer/RoomList.h"

#include "Strata/Renderer/ReflectionProbeOrder.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <algorithm>
#include <cmath>

namespace Strata
{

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

	namespace RoomList
	{

		RoomsInView Gather(Scene& scene, const glm::vec3& cameraPosition, const Frustum* view)
		{
			struct Candidate
			{
				ReflectionProbeBox Box;
				double Distance = 0.0; // From the camera to the box (0 inside it)
				entt::entity Entity = entt::null;
			};
			RoomsInView result;
			std::vector<Candidate> candidates;
			const glm::dvec3 camera(cameraPosition);
			for (auto [entity, probe, world] : scene.GetRegistry().view<ReflectionProbeComponent, WorldTransformComponent>().each())
			{
				if (!probe.Room || !world.ActiveInHierarchy)
					continue;
				const std::optional<ReflectionProbeBox> box = ReflectionProbeBox::Create(probe, world.Matrix);
				if (!box)
					continue;
				result.SceneHasRooms = true;
				if (view && !view->IsSphereVisible(glm::vec3(box->Center), glm::length(box->Extents)))
					continue;
				candidates.push_back(Candidate { *box, ReflectionProbeOrder::DistanceToBox(camera, box->Center, box->Axes, box->Extents), entity });
			}
			std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b)
			{
				return a.Distance != b.Distance ? a.Distance < b.Distance : a.Entity < b.Entity;
			});
			if (candidates.size() > RenderData::c_MaxRooms)
				candidates.resize(RenderData::c_MaxRooms);
			result.Rooms.reserve(candidates.size());
			for (const Candidate& candidate : candidates)
			{
				// A camera-relative point times a row: where it lies between the box's two faces along the row's axis, -1 to 1.
				const glm::dvec3 center = candidate.Box.Center - camera;
				RenderData::RoomData room;
				for (int axis = 0; axis < 3; axis++)
				{
					const glm::dvec3 row = glm::dvec3(candidate.Box.Axes[axis]) / static_cast<double>(candidate.Box.Extents[axis]);
					room.Rows[axis] = glm::vec4(glm::vec3(row), static_cast<float>(-glm::dot(row, center)));
				}
				result.Rooms.push_back(room);
			}
			return result;
		}

	}

}
