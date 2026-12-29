#include "Editor/RoomHaze.h"

#include "Editor/ProbeBake.h"

#include <Strata/Core/JobSystem.h>
#include <Strata/Core/Profiling.h>
#include <Strata/Math/Ray.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <unordered_set>
#include <utility>

namespace Strata
{

	namespace
	{

		// The points on each face the rays go to: a 3 x 3 grid at these shares of the face's half sizes.
		constexpr float c_FacePoints[] = { -0.6f, 0.0f, 0.6f };
		// A face is closed when at least this many of its 9 rays meet something: a wide doorway and a window beside it leave more.
		constexpr uint32_t c_FaceRays = 9;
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
		// The names a line lists before it counts the rest.
		constexpr size_t c_ListedNames = 3;

		bool IsCandidate(const ReflectionProbeComponent& probe, const WorldTransformComponent& world)
		{
			return !probe.Room && world.ActiveInHierarchy;
		}

		// What the watch looks at: in clear air only what lacks its light by place, so that most scenes have nothing to judge.
		bool IsWatched(const ReflectionProbeComponent& probe, const WorldTransformComponent& world, const RoomHaze::OutdoorAir& air)
		{
			return IsCandidate(probe, world) && (!air.IsClear() || ProbeBake::IsLitByMiddle(probe));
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

		std::optional<Surroundings> GatherSurroundings(Scene& scene, Entity probe)
		{
			if (!probe || probe.GetScene() != &scene || !probe.HasComponent<ReflectionProbeComponent>())
				return std::nullopt;
			const std::optional<ReflectionProbeBox> box = ReflectionProbeBox::Create(probe.GetComponent<ReflectionProbeComponent>(), scene.GetWorldTransform(probe));
			if (!box)
				return std::nullopt;
			// The probe and what it holds are no walls.
			SceneQueryFilter filter;
			filter.Exclude = [probe](Entity entity)
			{
				while (entity && entity != probe)
					entity = entity.GetParent();
				return static_cast<bool>(entity);
			};
			Surroundings surroundings;
			surroundings.Box = *box;
			surroundings.Surfaces = SceneQuery::CollectSurfaces(scene, glm::vec3(box->Center), glm::length(box->Extents) * c_ReachShare + c_ReachMeters, filter);
			return surroundings;
		}

		Judgement JudgeEnclosure(const Surroundings& surroundings, const std::atomic<bool>* cancel)
		{
			ST_PROFILE_FUNCTION();
			const ReflectionProbeBox& box = surroundings.Box;
			// A few triangles that close the way are found before a dense mesh is asked.
			std::vector<const SceneSurface*> surfaces;
			for (const SceneSurface& surface : surroundings.Surfaces)
			{
				if (!surface.Missing)
					surfaces.push_back(&surface);
			}
			const auto getCost = [](const SceneSurface* surface) { return surface->Triangles ? surface->Triangles->GetIndices().size() : size_t { 0 }; };
			std::stable_sort(surfaces.begin(), surfaces.end(), [&getCost](const SceneSurface* a, const SceneSurface* b) { return getCost(a) < getCost(b); });

			Judgement judgement;
			bool loading = false;
			for (const Face& face : c_Faces)
			{
				const int tangent = (face.Axis + 1) % 3;
				const int bitangent = (face.Axis + 2) % 3;
				uint32_t closed = 0;
				uint32_t undecided = 0; // Only the bounds of meshes still loading were met
				// Until the face is told either way.
				for (uint32_t index = 0; index < c_FaceRays && closed < c_ClosedRays && index - closed - undecided <= c_FaceRays - c_ClosedRays; index++)
				{
					if (cancel && cancel->load(std::memory_order_relaxed))
						return {};
					const glm::vec3 toFace = box.Axes[face.Axis] * (face.Sign * box.Extents[face.Axis])
						+ box.Axes[tangent] * (c_FacePoints[index / 3] * box.Extents[tangent]) + box.Axes[bitangent] * (c_FacePoints[index % 3] * box.Extents[bitangent]);
					const Ray ray(glm::vec3(box.Center), toFace);
					const float reach = glm::length(toFace) * c_ReachShare + c_ReachMeters;
					judgement.Rays++;
					bool met = false;
					bool metLoading = false;
					for (const SceneSurface* surface : surfaces)
					{
						const std::optional<float> entry = IntersectRayAABB(ray, surface->Bounds);
						if (!entry || *entry > reach)
							continue;
						if (!surface->Triangles)
							metLoading = true;
						else if (SceneQuery::CastMesh(*surface->Triangles, surface->World, ray, reach))
						{
							met = true;
							break;
						}
					}
					if (met)
						closed++;
					else if (metLoading)
						undecided++;
				}
				if (closed >= c_ClosedRays)
					continue;
				if (closed + undecided < c_ClosedRays)
					return { Enclosure::Open, judgement.Rays };
				loading = true;
			}
			judgement.Result = loading ? Enclosure::Loading : Enclosure::Closed;
			return judgement;
		}

		Enclosure JudgeEnclosure(Scene& scene, Entity probe)
		{
			const std::optional<Surroundings> surroundings = GatherSurroundings(scene, probe);
			return surroundings ? JudgeEnclosure(*surroundings).Result : Enclosure::Open;
		}

		// The probe a background thread judges, which reads it by address: it lives until its job is done.
		struct Search::Judging
		{
			UUID Probe;
			Surroundings Around;
			Judgement Judged;
			std::atomic<bool> Cancel = false;
			JobHandle Job;
		};

		Search::Search(Scene& scene)
		{
			if (FindOutdoorAir(scene).IsClear())
				return;
			for (auto [entity, probe, world] : scene.GetRegistry().view<ReflectionProbeComponent, WorldTransformComponent>().each())
			{
				if (IsCandidate(probe, world))
					m_Pending.push_back(Entity(entity, &scene).GetUUID());
			}
		}

		Search::~Search()
		{
			if (!m_Judging)
				return;
			m_Judging->Cancel.store(true, std::memory_order_relaxed);
			m_Judging->Job.Wait();
		}

		bool Search::Update(Scene& scene)
		{
			if (m_Judging)
			{
				if (!m_Judging->Job.IsComplete())
					return false;
				const Scope<Judging> judging = std::move(m_Judging);
				if (judging->Judged.Result == Enclosure::Closed)
					m_Rooms.push_back(judging->Probe);
				m_Undecided = m_Undecided || judging->Judged.Result == Enclosure::Loading;
			}
			while (!m_Pending.empty())
			{
				const UUID id = m_Pending.back();
				m_Pending.pop_back();
				std::optional<Surroundings> around = GatherSurroundings(scene, scene.GetEntityByUUID(id));
				if (!around)
					continue; // No box
				m_Judging = CreateScope<Judging>();
				m_Judging->Probe = id;
				m_Judging->Around = std::move(*around);
				// Somebody waits for the answer, unlike for the watch's.
				m_Judging->Job = JobSystem::Submit([judging = m_Judging.get()]() { judging->Judged = JudgeEnclosure(judging->Around, &judging->Cancel); });
				return false;
			}
			return true;
		}

		std::string Describe(const OutdoorAir& air, const std::vector<std::string>& rooms)
		{
			if (rooms.empty() || air.IsClear())
				return {};
			const bool both = air.Haze && air.Fog;
			const std::string subject = both ? "Outdoor haze and fog still fill" : (air.Haze ? "Outdoor haze still fills" : "Outdoor fog still fills");
			if (rooms.size() == 1)
				return fmt::format("{} {}", subject, rooms.front());
			// Names tell the rooms apart, or they say nothing: Create > Room Probe called every one "Room Probe".
			if (std::unordered_set<std::string>(rooms.begin(), rooms.end()).size() < rooms.size())
				return fmt::format("{} {} rooms", subject, rooms.size());
			std::string names;
			for (size_t index = 0; index < std::min(rooms.size(), c_ListedNames); index++)
				names += (index == 0 ? "" : ", ") + rooms[index];
			if (rooms.size() > c_ListedNames)
				names += fmt::format(" and {} more", rooms.size() - c_ListedNames);
			return fmt::format("{} {} rooms: {}", subject, rooms.size(), names);
		}

	}

	struct RoomHazeWatch::Judging
	{
		UUID Probe;
		uint64_t Look = 0;
		RoomHaze::Surroundings Around;
		RoomHaze::Judgement Judged;
		std::atomic<bool> Cancel = false;
		JobHandle Job;
	};

	RoomHazeWatch::RoomHazeWatch() = default;

	RoomHazeWatch::~RoomHazeWatch()
	{
		if (!m_Judging)
			return;
		m_Judging->Cancel.store(true, std::memory_order_relaxed);
		m_Judging->Job.Wait();
	}

	void RoomHazeWatch::Update(const Ref<Scene>& scene, uint64_t editVersion, Timestep timestep)
	{
		SceneKey key;
		key.EditVersion = editVersion;
		key.Meshes = scene->GetRegistry().view<MeshRendererComponent>().size();
		key.Probes = scene->GetRegistry().view<ReflectionProbeComponent>().size();
		key.Air = RoomHaze::FindOutdoorAir(*scene);
		const bool otherScene = m_Scene.lock() != scene;
		if (otherScene || key != m_Key)
		{
			// What is known of a scene says nothing about the next one; what an edit settles shows at once.
			std::vector<UUID> closed = otherScene ? std::vector<UUID>() : m_Closed;
			std::erase_if(closed, [&scene, &key](UUID id)
			{
				const Entity probe = scene->GetEntityByUUID(id);
				return !probe || !probe.HasComponent<ReflectionProbeComponent>()
					|| !IsWatched(probe.GetComponent<ReflectionProbeComponent>(), probe.GetComponent<WorldTransformComponent>(), key.Air);
			});
			bool watched = false;
			for (auto [entity, probe, world] : scene->GetRegistry().view<ReflectionProbeComponent, WorldTransformComponent>().each())
				watched = watched || IsWatched(probe, world, key.Air);
			m_Scene = scene;
			m_Key = key;
			m_Pending.clear();
			m_Loading.clear();
			m_Found.clear();
			if (m_Judging)
				m_Judging->Cancel.store(true, std::memory_order_relaxed);
			m_Looking = watched || !key.Air.IsClear();
			m_Rest = c_RestSeconds;
			Show(*scene, std::move(closed));
		}
		if (!FinishJudging() || !m_Looking)
			return;
		if (m_Rest > 0.0f)
		{
			m_Rest -= timestep.GetSeconds();
			if (m_Rest > 0.0f)
				return;
			BeginLook(*scene);
		}
		while (!m_Pending.empty())
		{
			const UUID id = m_Pending.back();
			m_Pending.pop_back();
			std::optional<RoomHaze::Surroundings> around = RoomHaze::GatherSurroundings(*scene, scene->GetEntityByUUID(id));
			if (!around)
				continue; // No box
			m_Judging = CreateScope<Judging>();
			m_Judging->Probe = id;
			m_Judging->Look = m_LookCount;
			m_Judging->Around = std::move(*around);
			m_Judging->Job = JobSystem::Submit([judging = m_Judging.get()]() { judging->Judged = RoomHaze::JudgeEnclosure(judging->Around, &judging->Cancel); },
				JobPriority::Background);
			return;
		}
		m_Looking = !m_Loading.empty();
		m_Rest = m_Looking ? c_RestSeconds : 0.0f;
		Show(*scene, m_Found);
	}

	void RoomHazeWatch::BeginLook(Scene& scene)
	{
		m_LookCount++;
		if (!m_Loading.empty())
		{
			m_Pending = std::exchange(m_Loading, {});
			return;
		}
		for (auto [entity, probe, world] : scene.GetRegistry().view<ReflectionProbeComponent, WorldTransformComponent>().each())
		{
			if (IsWatched(probe, world, m_Key.Air))
				m_Pending.push_back(Entity(entity, &scene).GetUUID());
		}
	}

	bool RoomHazeWatch::FinishJudging()
	{
		if (!m_Judging)
			return true;
		if (!m_Judging->Job.IsComplete())
			return false;
		const Scope<Judging> judging = std::move(m_Judging);
		if (judging->Cancel.load(std::memory_order_relaxed) || judging->Look != m_LookCount)
			return true; // Of the scene as it was
		if (judging->Judged.Result == RoomHaze::Enclosure::Closed)
			m_Found.push_back(judging->Probe);
		else if (judging->Judged.Result == RoomHaze::Enclosure::Loading)
			m_Loading.push_back(judging->Probe);
		return true;
	}

	void RoomHazeWatch::Show(Scene& scene, std::vector<UUID> closed)
	{
		m_Closed = std::move(closed);
		std::vector<UUID> probes = m_Key.Air.IsClear() ? std::vector<UUID>() : m_Closed;
		std::vector<std::string> names;
		for (const UUID id : probes)
		{
			if (const Entity probe = scene.GetEntityByUUID(id))
				names.push_back(probe.GetName());
		}
		std::string text = RoomHaze::Describe(m_Key.Air, names);
		if (probes == m_Probes && text == m_Text)
			return;
		m_Probes = std::move(probes);
		m_Text = std::move(text);
		m_Version++;
	}

	bool RoomHazeWatch::IsClosedRoom(UUID probe) const
	{
		return std::find(m_Closed.begin(), m_Closed.end(), probe) != m_Closed.end();
	}

	bool RoomHazeWatch::Contains(UUID probe) const
	{
		return std::find(m_Probes.begin(), m_Probes.end(), probe) != m_Probes.end();
	}

}
