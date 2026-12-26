#pragma once

#include "Strata/Navigation/NavAgentCrowd.h"
#include "Strata/Navigation/NavMeshQuery.h"
#include "Strata/Navigation/NavigationComponents.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/Scene/SceneSystem.h"

#include <entt/entt.hpp>

namespace Strata
{

	class Scene;

	// The "Navigation" scene system (Play mode): the running scene's navigation mesh, made from the NavMeshSurface's baked
	// NavMesh asset once it is loaded (and again when the asset is replaced: a bake in the editor), the queries on it
	// (INavigationQueries), and its agents (INavAgentControl), steered in its fixed steps after the scripts' and before
	// physics' (NavAgentCrowd). A scene without agents costs one check per step.
	class NavigationSystem : public SceneSystem, public INavigationQueries, public INavAgentControl
	{
	public:
		explicit NavigationSystem(Scene& scene);
		~NavigationSystem() override;

		void OnRuntimeStart() override;
		void OnRuntimeStop() override;
		void OnFixedUpdate(float timestep) override;

		NavPathStatus FindPath(const glm::vec3& from, const glm::vec3& to, std::vector<glm::vec3>& outPoints, uint32_t areaMask = ~0u, UUID* outDoor = nullptr) override;
		std::optional<glm::vec3> FindClosestPoint(const glm::vec3& position, float maxDistance) override;
		std::optional<NavRaycastHit> Raycast(const glm::vec3& from, const glm::vec3& to) override;
		std::optional<glm::vec3> GetRandomPoint(const glm::vec3& center, float radius, uint32_t seed) override;
		bool IsReadyAround(const glm::vec3& position, float radius) override;

		bool HasAgent(Entity entity) override;
		bool SetDestination(Entity entity, const glm::vec3& destination) override;
		bool Stop(Entity entity) override;
		bool Resume(Entity entity) override;
		bool Warp(Entity entity, const glm::vec3& position) override;
		std::optional<NavAgentState> GetState(Entity entity) override;
		bool GetPath(Entity entity, std::vector<glm::vec3>& outCorners) override;

		// The navigation mesh as of now (requesting its asset; null while it is not loaded or there is none).
		const NavMeshQuery* GetQuery();
		const NavAgentCrowd& GetCrowd() const { return m_Crowd; }
	private:
		// The step of a scene that has agents.
		void StepAgents(float timestep);
		// Agents wait without a mesh: the console says why once per play (no surface, or a surface never baked).
		void WarnWithoutMesh();

		Scene& m_Scene;
		// The scene's agents, looked up once: a scene without them costs a size check per step.
		const entt::storage_for_t<NavAgentComponent>* m_AgentStorage = nullptr;
		NavMeshQueryCache m_Query;
		NavAgentCrowd m_Crowd;
		bool m_WarnedWithoutMesh = false;
	};

}
