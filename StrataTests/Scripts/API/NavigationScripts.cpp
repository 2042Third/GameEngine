// Scripts of the Scripting.Navigation tests (StrataTests/src/Scripting/ScriptNavigationTests.cpp): the navigation queries
// on a baked level, before any navigation mesh, misuse, and an engine that predates them.

#include "TestScripts.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

using namespace Strata;
using namespace ScriptTests;

namespace
{

	constexpr float c_NaN = std::numeric_limits<float>::quiet_NaN();

	// Whether a path crosses the line z = 16 (the level's wall) between x = 15.4 and 16.6 (its door).
	bool PassesDoor(const NavPath& path)
	{
		for (size_t index = 1; index < path.Points.size(); index++)
		{
			const glm::vec3 a = path.Points[index - 1];
			const glm::vec3 b = path.Points[index];
			if ((a.z - 16.0f) * (b.z - 16.0f) > 0.0f || a.z == b.z)
				continue;
			const float x = a.x + (b.x - a.x) * (16.0f - a.z) / (b.z - a.z);
			if (x > 15.4f && x < 16.6f)
				return true;
		}
		return false;
	}

}

// The queries on the walled level of Navigation/NavigationTestUtils.h (a floor of [2, 30] in X and Z, a wall at z = 16 with a
// door at x = 16, an island at [40, 50] x [2, 10]), whose navigation mesh the test loaded before play.
class NavigationQueries : public CheckingScript
{
public:
	bool Done = false;

	void OnUpdate(float) override
	{
		if (Done)
			return;
		Done = true;

		const glm::vec3 start(8.0f, 0.0f, 8.0f);
		Expect(Navigation::IsReadyAround(start) && Navigation::IsReadyAround(start, 0.0f), "the mesh is ready around the start");
		Expect(!Navigation::IsReadyAround(glm::vec3(200.0f, 0.0f, 200.0f), 1.0f), "but not far from every tile");

		const NavPath straight = Navigation::FindPath(start, glm::vec3(12.0f, 0.0f, 9.0f));
		Expect(straight.Status == NavPathStatus::Complete && straight.Points.size() == 2 && straight.IsUsable(), "a straight path");
		Expect(!straight.Points.empty() && Near(straight.Points.front(), start, 0.2f), "starts at the start");
		const NavPath around = Navigation::FindPath(start, glm::vec3(8.0f, 0.0f, 24.0f));
		Expect(around.Status == NavPathStatus::Complete && around.Points.size() >= 3 && PassesDoor(around), "a path through the door");
		const NavPath partial = Navigation::FindPath(start, glm::vec3(45.0f, 0.0f, 5.0f));
		Expect(partial.Status == NavPathStatus::Partial && partial.IsUsable() && partial.Points.back().x < 30.0f, "toward the island: partial");
		const NavPath off = Navigation::FindPath(start, glm::vec3(100.0f, 0.0f, 100.0f));
		Expect(off.Status == NavPathStatus::NoPath && off.Points.empty() && !off.IsUsable(), "off the mesh: no path");
		Expect(Navigation::FindPath(start, glm::vec3(12.0f, 0.0f, 9.0f), 0b10u).Status == NavPathStatus::NoPath, "an area mask without area 0");

		// The host function writes what fits and counts the whole path.
		const StrataScriptHostAPI* host = Detail::GetHost();
		StrataScriptContext* context = Detail::GetContext();
		const float from[3] = { start.x, start.y, start.z };
		const float to[3] = { 8.0f, 0.0f, 24.0f };
		uint32_t count = 0;
		Expect(host->NavFindPath(context, from, to, ~0u, nullptr, 0, &count) == StrataScriptNavPathStatus_Complete && count == around.Points.size(),
			"a count without points");
		float first[3] = { -1.0f, -1.0f, -1.0f };
		count = 0;
		Expect(host->NavFindPath(context, from, to, ~0u, first, 1, &count) == StrataScriptNavPathStatus_Complete && count == around.Points.size()
			&& Near(Detail::FromABIVector3(first), around.Points.front()), "one point written of many");
		Expect(host->NavFindPath(context, from, to, ~0u, nullptr, 0, nullptr) == StrataScriptNavPathStatus_Complete, "no count asked");

		const std::optional<glm::vec3> closest = Navigation::FindClosestPoint(glm::vec3(8.0f, 1.0f, 8.0f));
		Expect(closest && Near(closest->x, 8.0f, 0.01f) && Near(closest->z, 8.0f, 0.01f) && std::abs(closest->y) < 0.3f, "the closest point below");
		Expect(!Navigation::FindClosestPoint(glm::vec3(36.0f, 0.0f, 8.0f)), "nothing within 2 m of a point between the floor and the island");
		Expect(Navigation::FindClosestPoint(glm::vec3(36.0f, 0.0f, 8.0f), 7.0f).has_value(), "but within 7 m");
		// "Anywhere" is answered at once: the search never reaches beyond the mesh, however far it may go.
		const std::optional<glm::vec3> anywhere = Navigation::FindClosestPoint(glm::vec3(1.0e5f, 0.0f, 8.0f), 1.0e9f);
		Expect(anywhere && anywhere->x > 45.0f, "a point a hundred kilometers away finds the island's edge");
		Expect(Navigation::FindClosestPoint(glm::vec3(8.0f, 0.0f, 8.0f), std::numeric_limits<float>::max()).has_value(), "the largest distance");

		const std::optional<NavRaycastHit> wall = Navigation::Raycast(start, glm::vec3(8.0f, 0.0f, 24.0f));
		Expect(wall && wall->Position.z > 15.0f && wall->Position.z < 16.0f && Near(wall->Normal, glm::vec3(0.0f, 0.0f, -1.0f), 0.05f), "a walk meets the wall");
		Expect(!Navigation::Raycast(start, glm::vec3(12.0f, 0.0f, 9.0f)), "a clear walk");

		const std::optional<glm::vec3> random = Navigation::GetRandomPoint(start, 5.0f, 3u);
		const std::optional<glm::vec3> same = Navigation::GetRandomPoint(start, 5.0f, 3u);
		Expect(random && same && *random == *same, "a seed gives one random point");
		Expect(random && glm::distance(glm::vec2(random->x, random->z), glm::vec2(start.x, start.z)) <= 5.5f, "within the radius");

		CheckMisuse();
		CheckOlderEngine();
	}
private:
	void CheckMisuse()
	{
		const StrataScriptHostAPI* host = Detail::GetHost();
		StrataScriptContext* context = Detail::GetContext();
		const glm::vec3 start(8.0f, 0.0f, 8.0f);
		const float from[3] = { start.x, start.y, start.z };
		float out[3] = { 0.0f, 0.0f, 0.0f };
		uint32_t count = 7;

		Expect(Navigation::FindPath(glm::vec3(c_NaN), start).Status == NavPathStatus::Invalid, "a path from a point that is not finite");
		Expect(host->NavFindPath(context, from, nullptr, ~0u, nullptr, 0, &count) == StrataScriptNavPathStatus_Invalid && count == 0, "a null goal");
		Expect(host->NavFindPath(context, from, from, ~0u, nullptr, 4, nullptr) == StrataScriptNavPathStatus_Invalid, "room for points but no pointer");
		Expect(!Navigation::FindClosestPoint(start, 0.0f) && !Navigation::FindClosestPoint(start, c_NaN), "a distance that is not above 0");
		Expect(!host->NavFindClosestPoint(context, from, 2.0f, nullptr), "no closest point to write");
		Expect(!Navigation::Raycast(start, glm::vec3(c_NaN)), "a walk to a point that is not finite");
		Expect(!Navigation::GetRandomPoint(start, -1.0f, 0u) && !host->NavGetRandomPoint(context, from, 1.0f, 0u, nullptr), "a negative radius, no output");
		Expect(!Navigation::IsReadyAround(start, c_NaN) && !host->NavIsReadyAround(context, nullptr, 1.0f), "readiness of nonsense");
		Expect(!host->NavFindClosestPoint(context, nullptr, 2.0f, out) && !host->NavRaycast(context, nullptr, from, out, out), "null points");
	}

	// An engine without the navigation functions: every query answers nothing.
	void CheckOlderEngine()
	{
		StrataScriptHostAPI older = *Detail::GetHost();
		older.StructSize = static_cast<uint32_t>(offsetof(StrataScriptHostAPI, NavFindPath));
		ScopedHost scoped(&older);
		const glm::vec3 start(8.0f, 0.0f, 8.0f);
		const NavPath path = Navigation::FindPath(start, glm::vec3(12.0f, 0.0f, 9.0f));
		Expect(path.Status == NavPathStatus::Invalid && path.Points.empty(), "an older engine finds no path");
		Expect(!Navigation::FindClosestPoint(start) && !Navigation::Raycast(start, glm::vec3(8.0f, 0.0f, 24.0f)) && !Navigation::GetRandomPoint(start, 5.0f, 1u)
			&& !Navigation::IsReadyAround(start), "nor anything else");
	}
};

ST_SCRIPT_CLASS(NavigationQueries)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Done);
}

// In a scene whose surface has no navigation mesh yet: paths are not ready, and the other queries answer nothing, without
// complaint.
class NavigationNotReady : public CheckingScript
{
public:
	bool Done = false;

	void OnUpdate(float) override
	{
		if (Done)
			return;
		Done = true;

		const glm::vec3 start(8.0f, 0.0f, 8.0f);
		const NavPath path = Navigation::FindPath(start, glm::vec3(12.0f, 0.0f, 9.0f));
		Expect(path.Status == NavPathStatus::NotReady && path.Points.empty() && !path.IsUsable(), "paths are not ready");
		Expect(!Navigation::IsReadyAround(start), "nor is the mesh");
		Expect(!Navigation::FindClosestPoint(start) && !Navigation::GetRandomPoint(start, 5.0f, 1u), "and nothing else answers");
		const std::optional<NavRaycastHit> wall = Navigation::Raycast(start, glm::vec3(8.0f, 0.0f, 24.0f));
		Expect(wall && wall->Position == start && wall->Normal == glm::vec3(0.0f), "a walk stops where it starts");
	}
};

ST_SCRIPT_CLASS(NavigationNotReady)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Done);
}
