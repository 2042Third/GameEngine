// The navigation queries of scripts (Navigation) on the feature scene's baked navigation mesh (its "Navigation Surface"):
// readiness, closest points, random points, paths with and without areas, and walks along the mesh to its edge.

#include "FeatureScript.h"

#include <optional>

using namespace Strata;
using namespace FeatureTest;

// On "Script Navigation", above the ground. The game runtime streams the navigation mesh in, so the script waits until the
// mesh is ready around it, up to c_MaxWaitFrames frames, then checks the queries once.
class NavigationFeatures : public FeatureScript
{
public:
	static constexpr int32_t c_MaxWaitFrames = 150;

	int32_t WaitFrames = 0;

	void OnCreate() override
	{
		Journal(*this, "NavigationFeatures", "OnCreate");
	}

	void OnUpdate(float) override
	{
		if (Completed)
			return;

		const glm::vec3 position = GetTransform().GetWorldPosition();
		if (!Navigation::IsReadyAround(position, 5.0f))
		{
			WaitFrames++;
			if (WaitFrames >= c_MaxWaitFrames)
			{
				Expect(false, "IsReadyAround: the navigation mesh loads");
				Completed = true;
			}
			return;
		}

		const std::optional<glm::vec3> start = Navigation::FindClosestPoint(position, 5.0f);
		Expect(start && glm::distance(glm::vec2(start->x, start->z), glm::vec2(position.x, position.z)) < 5.0f, "FindClosestPoint");
		Expect(!Navigation::FindClosestPoint(position + glm::vec3(0.0f, 50.0f, 0.0f), 2.0f), "FindClosestPoint: nothing far above the mesh");
		if (!start)
		{
			Completed = true;
			return;
		}

		const std::optional<glm::vec3> goal = Navigation::GetRandomPoint(*start, 6.0f, 7u);
		const std::optional<glm::vec3> again = Navigation::GetRandomPoint(*start, 6.0f, 7u);
		Expect(goal && again && *goal == *again, "GetRandomPoint: the same seed gives the same point");
		if (goal)
		{
			const NavPath path = Navigation::FindPath(*start, *goal);
			Expect(path.Status == NavPathStatus::Complete && path.IsUsable() && path.Points.size() >= 2, "FindPath reaches a random point");
			Expect(!path.Points.empty() && glm::distance(path.Points.front(), *start) < 0.5f && glm::distance(path.Points.back(), *goal) < 0.5f,
				"FindPath: the path runs from the start to the goal");
			const NavPath noAreas = Navigation::FindPath(*start, *goal, 0u);
			Expect(noAreas.Status == NavPathStatus::NoPath && !noAreas.IsUsable(), "FindPath: an area mask without the mesh's areas");
		}
		const NavPath offMesh = Navigation::FindPath(*start, *start + glm::vec3(0.0f, 0.0f, 100.0f));
		Expect(offMesh.Status == NavPathStatus::NoPath && offMesh.Points.empty(), "FindPath: a goal off the mesh");

		// The ground ends at x = 10 (the surface's bounds at 20): a walk east meets the mesh's edge before.
		const std::optional<NavRaycastHit> hit = Navigation::Raycast(*start, *start + glm::vec3(40.0f, 0.0f, 0.0f));
		Expect(hit && hit->Position.x < 10.5f && hit->Normal.y == 0.0f, "Raycast meets the edge of the mesh");
		Completed = true;
	}
};

ST_SCRIPT_CLASS(NavigationFeatures)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Completed);
	ST_SCRIPT_FIELD(WaitFrames);
}
