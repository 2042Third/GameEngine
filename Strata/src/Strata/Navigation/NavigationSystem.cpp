#include "stpch.h"
#include "Strata/Navigation/NavigationSystem.h"

#include "Strata/Core/Log.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Scene/Scene.h"

namespace Strata
{

	NavigationSystem::NavigationSystem(Scene& scene)
		: m_Scene(scene), m_AgentStorage(&scene.GetRegistry().storage<NavAgentComponent>())
	{
		m_Scene.RegisterService<INavigationQueries>(*this);
		m_Scene.RegisterService<INavAgentControl>(*this);
	}

	NavigationSystem::~NavigationSystem()
	{
		m_Scene.UnregisterService<INavAgentControl>(*this);
		m_Scene.UnregisterService<INavigationQueries>(*this);
	}

	void NavigationSystem::OnRuntimeStop()
	{
		m_Crowd.Clear();
	}

	void NavigationSystem::OnFixedUpdate(float timestep)
	{
		// The crowd's agents of the last step may have left the scene with their components: it forgets them in its step.
		if (m_AgentStorage->empty() && m_Crowd.GetAgentCount() == 0)
			return;
		StepAgents(timestep);
	}

	void NavigationSystem::StepAgents(float timestep)
	{
		GetQuery();
		const Ref<const NavMeshQuery> query = m_Query.GetShared();
		m_Crowd.Step(m_Scene, query, m_Query.GetGeneration(), timestep);
		if (!query && m_Crowd.GetAgentCount() > 0 && !m_WarnedWithoutMesh)
			WarnWithoutMesh();
	}

	void NavigationSystem::WarnWithoutMesh()
	{
		// Once per play, for what the person can fix: a loading mesh is waited for, and one Detour refused was reported.
		const Entity surface = FindNavMeshSurface(m_Scene);
		if (!surface)
			ST_CORE_WARN("Navigation: the scene '{}' has NavAgents but no active NavMesh Surface, so they do not move: add one (Create > Navigation > "
				"Surface) and bake it", m_Scene.GetName());
		else if (!surface.GetComponent<NavMeshSurfaceComponent>().NavMesh.IsValid())
			ST_CORE_WARN("Navigation: the NavMesh Surface '{}' of scene '{}' is not baked, so its NavAgents do not move: select it and click Bake",
				surface.GetName(), m_Scene.GetName());
		else
			return;
		m_WarnedWithoutMesh = true;
	}

	bool NavigationSystem::HasAgent(Entity entity)
	{
		return m_Crowd.HasAgent(m_Scene, entity);
	}

	bool NavigationSystem::SetDestination(Entity entity, const glm::vec3& destination)
	{
		return m_Crowd.SetDestination(m_Scene, entity, destination);
	}

	bool NavigationSystem::Stop(Entity entity)
	{
		return m_Crowd.Stop(m_Scene, entity);
	}

	bool NavigationSystem::Resume(Entity entity)
	{
		return m_Crowd.Resume(m_Scene, entity);
	}

	bool NavigationSystem::Warp(Entity entity, const glm::vec3& position)
	{
		GetQuery();
		return m_Crowd.Warp(m_Scene, m_Query.GetShared(), m_Query.GetGeneration(), entity, position);
	}

	std::optional<NavAgentState> NavigationSystem::GetState(Entity entity)
	{
		return m_Crowd.GetState(m_Scene, entity);
	}

	bool NavigationSystem::GetPath(Entity entity, std::vector<glm::vec3>& outCorners)
	{
		return m_Crowd.GetPath(m_Scene, entity, outCorners);
	}

	void NavigationSystem::OnRuntimeStart()
	{
		// Requests the navigation mesh, so that it is there by the time scripts ask.
		m_WarnedWithoutMesh = false;
		GetQuery();
	}

	const NavMeshQuery* NavigationSystem::GetQuery()
	{
		return m_Query.Update(m_Scene);
	}

	NavPathStatus NavigationSystem::FindPath(const glm::vec3& from, const glm::vec3& to, std::vector<glm::vec3>& outPoints, uint32_t areaMask, UUID* outDoor)
	{
		if (outDoor)
			*outDoor = UUID::Null();
		const NavMeshQuery* query = GetQuery();
		if (!query)
		{
			outPoints.clear();
			return NavPathStatus::NotReady;
		}
		return query->FindPath(from, to, outPoints, areaMask, outDoor);
	}

	std::optional<glm::vec3> NavigationSystem::FindClosestPoint(const glm::vec3& position, float maxDistance)
	{
		const NavMeshQuery* query = GetQuery();
		return query ? query->FindClosestPoint(position, maxDistance) : std::nullopt;
	}

	std::optional<NavRaycastHit> NavigationSystem::Raycast(const glm::vec3& from, const glm::vec3& to)
	{
		const NavMeshQuery* query = GetQuery();
		if (!query)
			return NavRaycastHit { from, glm::vec3(0.0f), 0.0f };
		return query->Raycast(from, to);
	}

	std::optional<glm::vec3> NavigationSystem::GetRandomPoint(const glm::vec3& center, float radius, uint32_t seed)
	{
		const NavMeshQuery* query = GetQuery();
		return query ? query->GetRandomPoint(center, radius, seed) : std::nullopt;
	}

	bool NavigationSystem::IsReadyAround(const glm::vec3& position, float radius)
	{
		const NavMeshQuery* query = GetQuery();
		return query && query->IsReadyAround(position, radius);
	}

}
