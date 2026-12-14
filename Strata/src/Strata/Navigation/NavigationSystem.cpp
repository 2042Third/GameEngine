#include "stpch.h"
#include "Strata/Navigation/NavigationSystem.h"

#include "Strata/Scene/Scene.h"

namespace Strata
{

	NavigationSystem::NavigationSystem(Scene& scene)
		: m_Scene(scene)
	{
		m_Scene.RegisterService<INavigationQueries>(*this);
	}

	NavigationSystem::~NavigationSystem()
	{
		m_Scene.UnregisterService<INavigationQueries>(*this);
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
