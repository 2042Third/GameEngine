// The navigation queries (Navigation) and agents (NavAgent) of scripts on the feature scene's baked navigation mesh (its
// "Navigation Surface"): readiness, closest points, random points, paths with and without areas, walks along the mesh to its
// edge, and an agent sent, stopped, resumed and warped.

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

// On "Script Nav Agent", a Transform NavAgent beside "Script Navigation": sent to a point of the mesh 2.5 m away once the mesh
// is there, stopped and resumed on the way, arrived, then warped back to where it started. Each stage waits up to
// c_MaxWaitSteps fixed steps.
class NavAgentFeatures : public FeatureScript
{
public:
	static constexpr int32_t c_MaxWaitSteps = 120;

	int32_t Stage = 0;
	int32_t WaitSteps = 0;
	glm::vec3 Start = glm::vec3(0.0f);

	void OnCreate() override
	{
		Journal(*this, "NavAgentFeatures", "OnCreate");
	}

	void OnFixedUpdate(float) override
	{
		if (Completed)
			return;
		const NavAgent agent = GetEntity().GetNavAgent();
		WaitSteps++;
		if (Stage == 0 && Waited(Navigation::IsReadyAround(GetTransform().GetWorldPosition(), 3.0f), "the navigation mesh loads"))
		{
			Expect(agent.GetEntity() == GetEntity() && agent.GetStatus() == NavAgentStatus::Idle && !agent.HasDestination(), "an idle agent");
			const std::optional<glm::vec3> start = Navigation::FindClosestPoint(GetTransform().GetWorldPosition());
			Expect(start.has_value(), "the agent stands on the mesh");
			Start = start.value_or(GetTransform().GetWorldPosition());
			const std::optional<NavRaycastHit> wall = Navigation::Raycast(Start, Start + glm::vec3(2.5f, 0.0f, 0.0f));
			const glm::vec3 goal = wall ? wall->Position - glm::vec3(0.5f, 0.0f, 0.0f) : Start + glm::vec3(2.5f, 0.0f, 0.0f);
			Expect(agent.SetDestination(goal) && agent.HasDestination(), "SetDestination");
			Advance();
		}
		else if (Stage == 1 && Waited(agent.GetStatus() == NavAgentStatus::Moving, "the agent walks"))
		{
			Expect(!agent.GetPath().empty() && agent.GetRemainingDistance() > 0.0f, "GetPath, GetRemainingDistance");
			Expect(glm::length(agent.GetVelocity()) > 0.0f && glm::length(agent.GetDesiredVelocity()) > 0.0f, "GetVelocity, GetDesiredVelocity");
			Expect(agent.Stop() && agent.GetStatus() == NavAgentStatus::Stopped, "Stop");
			Expect(agent.Resume(), "Resume");
			Advance();
		}
		else if (Stage == 2 && Waited(agent.HasArrived(), "the agent arrives"))
		{
			Expect(agent.Warp(Start) && glm::distance(GetTransform().GetWorldPosition(), Start) < 0.3f, "Warp");
			Completed = true;
		}
	}
private:
	void Advance()
	{
		Stage++;
		WaitSteps = 0;
	}

	bool Waited(bool condition, const char* description)
	{
		if (condition)
			return true;
		if (WaitSteps >= c_MaxWaitSteps)
		{
			Expect(false, description);
			Completed = true;
		}
		return false;
	}
};

ST_SCRIPT_CLASS(NavAgentFeatures)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Completed);
	ST_SCRIPT_FIELD(Stage);
	ST_SCRIPT_FIELD(WaitSteps);
	ST_SCRIPT_FIELD(Start);
}
