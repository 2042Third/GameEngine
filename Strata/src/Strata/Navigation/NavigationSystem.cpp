#include "stpch.h"
#include "Strata/Navigation/NavigationSystem.h"

#include "Strata/Scene/Scene.h"

namespace Strata
{

	NavigationSystem::NavigationSystem(Scene& scene)
		: m_Scene(scene)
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
		if (!m_Crowd.HasWork(m_Scene))
			return;
		const NavMeshQuery* query = GetQuery();
		m_Crowd.Step(m_Scene, query, m_Query.GetGeneration(), timestep);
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
		return m_Crowd.Warp(m_Scene, GetQuery(), entity, position);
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
		GetQuery();
	}

	const NavMeshQuery* NavigationSystem::GetQuery()
	{
		return m_Query.Update(m_Scene);
	}

	NavPathStatus NavigationSystem::FindPath(const glm::vec3& from, const glm::vec3& to, std::vector<glm::vec3>& outPoints, uint32_t areaMask)
	{
		const NavMeshQuery* query = GetQuery();
		if (!query)
		{
			outPoints.clear();
			return NavPathStatus::NotReady;
		}
		return query->FindPath(from, to, outPoints, areaMask);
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
