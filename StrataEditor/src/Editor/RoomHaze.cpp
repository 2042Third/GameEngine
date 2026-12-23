#include "Editor/RoomHaze.h"

#include "Editor/SceneRaycast.h"

#include <Strata/Math/Ray.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/RoomList.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <utility>

namespace Strata
{

	namespace
	{

		// The points on each face the rays go to: a 3 x 3 grid at these shares of the face's half sizes.
		constexpr float c_FacePoints[] = { -0.6f, 0.0f, 0.6f };
		// A face is closed when at least this many of its 9 rays meet something: a wide doorway and a window beside it leave more.
		constexpr uint32_t c_ClosedRays = 5;
		// A wall counts up to this far past the box, as a share of the way to its face and in meters: boxes drawn by hand end at
		// the walls' inner surfaces.
		constexpr float c_ReachShare = 1.05f;
		constexpr float c_ReachMeters = 0.1f;
		// The faces, the top first: outdoors nothing is above, which ends the look after one face.
		struct Face
		{
			int Axis;
			float Sign;
		};
		constexpr std::array<Face, 6> c_Faces = { Face { 1, 1.0f }, Face { 0, 1.0f }, Face { 0, -1.0f }, Face { 2, 1.0f }, Face { 2, -1.0f }, Face { 1, -1.0f } };
		// Frames until meshes that were loading are looked at again.
		constexpr uint32_t c_RetryFrames = 30;
		// The names a line lists before it counts the rest.
		constexpr size_t c_ListedNames = 3;

		bool IsCandidate(const ReflectionProbeComponent& probe, const WorldTransformComponent& world)
		{
			return !probe.Room && world.ActiveInHierarchy;
		}

	}

	namespace RoomHaze
	{

		OutdoorAir FindOutdoorAir(Scene& scene)
		{
			OutdoorAir air;
			// The sky light drawn: the first active one (SceneRenderer).
			for (auto [entity, sky, world] : scene.GetRegistry().view<SkyLightComponent, WorldTransformComponent>().each())
			{
				if (!world.ActiveInHierarchy)
					continue;
				air.Haze = sky.Source == SkyLightSource::Atmosphere && sky.AerialPerspective && sky.AerialPerspectiveScale > 0.0f;
				break;
			}
			const HeightFogComponent* fog = SceneRenderer::FindHeightFog(scene);
			air.Fog = fog && fog->Density > 0.0f && fog->MaxOpacity > 0.0f;
			return air;
		}

		Enclosure JudgeEnclosure(Scene& scene, Entity probe)
		{
			if (!probe || probe.GetScene() != &scene || !probe.HasComponent<ReflectionProbeComponent>())
				return Enclosure::Open;
			const std::optional<ReflectionProbeBox> box = ReflectionProbeBox::Create(probe.GetComponent<ReflectionProbeComponent>(), scene.GetWorldTransform(probe));
			if (!box)
				return Enclosure::Open;
			const glm::vec3 origin(box->Center);
			const Entity ignore[] = { probe };
			bool loading = false;
			for (const Face& face : c_Faces)
			{
				const int tangent = (face.Axis + 1) % 3;
				const int bitangent = (face.Axis + 2) % 3;
				uint32_t closed = 0;
				for (const float u : c_FacePoints)
				{
					for (const float v : c_FacePoints)
					{
						const glm::vec3 toFace = box->Axes[face.Axis] * (face.Sign * box->Extents[face.Axis]) + box->Axes[tangent] * (u * box->Extents[tangent])
							+ box->Axes[bitangent] * (v * box->Extents[bitangent]);
						const float reach = glm::length(toFace) * c_ReachShare + c_ReachMeters;
						const std::optional<SceneRayHit> hit = SceneRaycast::Cast(scene, Ray(origin, toFace), reach, ignore);
						if (!hit)
							continue;
						closed++;
						loading = loading || (!hit->OnTriangle && !hit->MeshMissing);
					}
				}
				// What still loads stands in with its bounds, which only ever close more than its triangles: open is open.
				if (closed < c_ClosedRays)
					return Enclosure::Open;
			}
			return loading ? Enclosure::Loading : Enclosure::Closed;
		}

		std::vector<Entity> FindHazyRooms(Scene& scene, bool& outLoading)
		{
			outLoading = false;
			std::vector<Entity> rooms;
			if (FindOutdoorAir(scene).IsClear())
				return rooms;
			// The rays bring the scene's caches up to date: no view of its registry is walked meanwhile.
			std::vector<Entity> candidates;
			for (auto [entity, probe, world] : scene.GetRegistry().view<ReflectionProbeComponent, WorldTransformComponent>().each())
			{
				if (IsCandidate(probe, world))
					candidates.push_back(Entity(entity, &scene));
			}
			for (const Entity candidate : candidates)
			{
				const Enclosure enclosure = JudgeEnclosure(scene, candidate);
				if (enclosure == Enclosure::Closed)
					rooms.push_back(candidate);
				outLoading = outLoading || enclosure == Enclosure::Loading;
			}
			return rooms;
		}

		std::string Describe(const OutdoorAir& air, const std::vector<std::string>& rooms)
		{
			if (rooms.empty() || air.IsClear())
				return {};
			const bool both = air.Haze && air.Fog;
			const std::string subject = both ? "Outdoor haze and fog still fill" : (air.Haze ? "Outdoor haze still fills" : "Outdoor fog still fills");
			if (rooms.size() == 1)
				return fmt::format("{} {}", subject, rooms.front());
			std::string names;
			for (size_t index = 0; index < std::min(rooms.size(), c_ListedNames); index++)
				names += (index == 0 ? "" : ", ") + rooms[index];
			if (rooms.size() > c_ListedNames)
				names += fmt::format(" and {} more", rooms.size() - c_ListedNames);
			return fmt::format("{} {} rooms: {}", subject, rooms.size(), names);
		}

	}

	void RoomHazeWatch::Update(Scene& scene, uint64_t editVersion)
	{
		SceneKey key;
		key.Source = &scene;
		key.EditVersion = editVersion;
		key.Meshes = scene.GetRegistry().view<MeshRendererComponent>().size();
		key.Probes = scene.GetRegistry().view<ReflectionProbeComponent>().size();
		key.Air = RoomHaze::FindOutdoorAir(scene);
		if (key != m_Key || m_Version == 0)
		{
			m_Key = key;
			m_Version = std::max<uint64_t>(m_Version, 1);
			m_Pending.clear();
			m_Loading.clear();
			m_Found.clear();
			m_Looking = true;
			if (!key.Air.IsClear())
			{
				for (auto [entity, probe, world] : scene.GetRegistry().view<ReflectionProbeComponent, WorldTransformComponent>().each())
				{
					if (IsCandidate(probe, world))
						m_Pending.push_back(Entity(entity, &scene).GetUUID());
				}
				std::reverse(m_Pending.begin(), m_Pending.end());
			}
		}
		if (m_Pending.empty() && !m_Loading.empty() && --m_FramesToRetry == 0)
		{
			m_Pending = std::exchange(m_Loading, {});
			m_Looking = true;
		}
		if (!m_Looking)
			return;
		if (!m_Pending.empty())
		{
			const UUID id = m_Pending.back();
			m_Pending.pop_back();
			const RoomHaze::Enclosure enclosure = RoomHaze::JudgeEnclosure(scene, scene.GetEntityByUUID(id));
			if (enclosure == RoomHaze::Enclosure::Closed)
				m_Found.push_back(id);
			else if (enclosure == RoomHaze::Enclosure::Loading)
				m_Loading.push_back(id);
			if (!m_Pending.empty())
				return;
		}
		m_Looking = false;
		m_FramesToRetry = c_RetryFrames;
		if (m_Found != m_Probes || m_Key.Air != m_Air)
		{
			m_Probes = m_Found;
			m_Air = m_Key.Air;
			m_Version++;
		}
	}

	bool RoomHazeWatch::Contains(UUID probe) const
	{
		return std::find(m_Probes.begin(), m_Probes.end(), probe) != m_Probes.end();
	}

	std::string RoomHazeWatch::Describe(Scene& scene) const
	{
		std::vector<std::string> names;
		for (const UUID id : m_Probes)
		{
			if (const Entity probe = scene.GetEntityByUUID(id))
				names.push_back(probe.GetName());
		}
		return RoomHaze::Describe(m_Air, names);
	}

}
