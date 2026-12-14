#include "stpch.h"
#include "Strata/Navigation/NavigationSystem.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/Log.h"
#include "Strata/Navigation/NavMeshAsset.h"
#include "Strata/Navigation/NavMeshQuery.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Scene/Components.h"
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
		// The scene's surface: the active one of the lowest UUID.
		entt::registry& registry = m_Scene.GetRegistry();
		const NavMeshSurfaceComponent* surface = nullptr;
		UUID surfaceID = UUID::Null();
		uint32_t surfaces = 0;
		for (const auto [handle, component, id] : registry.view<NavMeshSurfaceComponent, IDComponent>().each())
		{
			if (!m_Scene.IsActiveInHierarchy(Entity(handle, &m_Scene)))
				continue;
			surfaces++;
			if (!surface || id.ID < surfaceID)
			{
				surface = &component;
				surfaceID = id.ID;
			}
		}
		if (surfaces > 1 && !m_WarnedSurfaces)
		{
			ST_CORE_WARN("Navigation: the scene '{}' has {} active NavMesh Surfaces; only the one of entity {} is used", m_Scene.GetName(), surfaces,
				surfaceID.ToString());
			m_WarnedSurfaces = true;
		}

		const AssetHandle handle = surface ? surface->NavMesh : AssetHandle::Null();
		if (handle != m_Handle)
		{
			m_Handle = handle;
			m_Query.reset();
			m_Built.reset();
		}
		AssetManagerBase* manager = m_Scene.GetAssetManager();
		if (!m_Handle.IsValid() || !manager)
		{
			m_Query.reset();
			return nullptr;
		}

		// Keeps the mesh made while its asset loads again (evicted and requested anew), and makes it again once replaced.
		const Ref<NavMeshAsset> asset = manager->GetAsset<NavMeshAsset>(m_Handle);
		if (!asset || asset == m_Built.lock())
			return m_Query.get();
		if (asset == m_Failed.lock())
			return nullptr;

		std::string error;
		Scope<NavMeshQuery> query = NavMeshQuery::Create(*asset, &error);
		if (!query)
		{
			ST_CORE_ERROR("Navigation: the navigation mesh {} of scene '{}' cannot be used: {}", m_Handle.ToString(), m_Scene.GetName(), error);
			m_Failed = asset;
			m_Query.reset();
			return nullptr;
		}
		m_Query = std::move(query);
		m_Built = asset;
		return m_Query.get();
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
