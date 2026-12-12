#include "Editor/SceneRaycast.h"
#include "Editor/SceneQuery.h"

#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <unordered_set>
#include <vector>

namespace Strata
{

	namespace SceneRaycast
	{

		std::optional<SceneRayHit> Cast(Scene& scene, const Ray& ray, float maxDistance, std::span<const Entity> ignore, const SceneQueryFilter& filter)
		{
			std::unordered_set<entt::entity> ignored;
			std::vector<Entity> pending(ignore.begin(), ignore.end());
			while (!pending.empty())
			{
				const Entity entity = pending.back();
				pending.pop_back();
				if (!entity || entity.GetScene() != &scene || !ignored.insert(entity.GetHandle()).second)
					continue;
				for (const Entity child : entity.GetChildren())
					pending.push_back(child);
			}

			// What is being placed and what the caller's filter leaves out are both left out.
			if (ignored.empty())
				return SceneQuery::CastNearest(scene, ray, maxDistance, filter);
			const SceneQueryExclude& exclude = filter.Exclude;
			SceneQueryFilter combined { filter.Visibility, [&ignored, &exclude](Entity entity)
			{
				return ignored.contains(entity.GetHandle()) || (exclude && exclude(entity));
			} };
			return SceneQuery::CastNearest(scene, ray, maxDistance, combined);
		}

	}

}
