#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/Base.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/Scene/SceneSystem.h"

#include <memory>

namespace Strata
{

	class NavMeshAsset;
	class NavMeshQuery;
	class Scene;

	// The "Navigation" scene system (Play mode): the running scene's navigation mesh, made from the NavMeshSurface's baked
	// NavMesh asset once it is loaded (and again when the asset is replaced: a bake in the editor), and the queries on it
	// (INavigationQueries). It costs nothing per frame: queries look the surface up.
	class NavigationSystem : public SceneSystem, public INavigationQueries
	{
	public:
		explicit NavigationSystem(Scene& scene);
		~NavigationSystem() override;

		void OnRuntimeStart() override;

		NavPathStatus FindPath(const glm::vec3& from, const glm::vec3& to, std::vector<glm::vec3>& outPoints, uint32_t areaMask = ~0u) override;
		std::optional<glm::vec3> FindClosestPoint(const glm::vec3& position, float maxDistance) override;
		std::optional<NavRaycastHit> Raycast(const glm::vec3& from, const glm::vec3& to) override;
		std::optional<glm::vec3> GetRandomPoint(const glm::vec3& center, float radius, uint32_t seed) override;
		bool IsReadyAround(const glm::vec3& position, float radius) override;

		// The navigation mesh as of now (requesting its asset; null while it is not loaded or there is none).
		const NavMeshQuery* GetQuery();
	private:
		Scene& m_Scene;
		Scope<NavMeshQuery> m_Query;
		AssetHandle m_Handle = AssetHandle::Null();
		std::weak_ptr<const NavMeshAsset> m_Built;  // The asset object m_Query was made of: a replaced one is made again
		std::weak_ptr<const NavMeshAsset> m_Failed; // An asset object Detour refused, reported once
		bool m_WarnedSurfaces = false;
	};

}
