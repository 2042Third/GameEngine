#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/BlendGraphTestNodes.h"
#include "Animation/GraphTestHarness.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/Blend1DNode.h"
#include "Strata/Animation/Graph/Blend2DNode.h"
#include "Strata/Animation/Graph/BlendSpace2D.h"
#include "Strata/Animation/Graph/PoseNodeHelpers.h"
#include "Strata/Animation/Graph/SampledEvents.h"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	using Json = nlohmann::json;

	// A deterministic generator of its own (the standard distributions differ between standard libraries).
	class TestRandom
	{
	public:
		explicit TestRandom(uint32_t seed)
			: m_State(seed)
		{
		}

		float Next(float minimum, float maximum)
		{
			m_State = m_State * 1664525u + 1013904223u;
			const float unit = static_cast<float>(m_State >> 8) / static_cast<float>(1u << 24);
			return minimum + (maximum - minimum) * unit;
		}
	private:
		uint32_t m_State = 0;
	};

	double Cross(const glm::vec2& a, const glm::vec2& b, const glm::vec2& c)
	{
		return (static_cast<double>(b.x) - a.x) * (static_cast<double>(c.y) - a.y) - (static_cast<double>(b.y) - a.y) * (static_cast<double>(c.x) - a.x);
	}

	double HullArea(const std::vector<glm::vec2>& points, const BlendSpaceTriangulation& triangulation)
	{
		double area = 0.0;
		for (size_t index = 0; index < triangulation.Hull.size(); index++)
		{
			const glm::vec2& a = points[triangulation.Hull[index]];
			const glm::vec2& b = points[triangulation.Hull[(index + 1) % triangulation.Hull.size()]];
			area += static_cast<double>(a.x) * b.y - static_cast<double>(b.x) * a.y;
		}
		return area * 0.5;
	}

	// The checks every triangulation of points not all on a line passes: counter-clockwise triangles of positive area
	// covering the convex hull exactly once (their areas sum to the hull's, every inner edge is shared by two triangles in
	// opposite directions, the others are the hull's), and every point used.
	void CheckTriangulation(const std::vector<glm::vec2>& points, const BlendSpaceTriangulation& triangulation)
	{
		REQUIRE_FALSE(triangulation.Triangles.empty());
		REQUIRE(triangulation.IsHullClosed());
		std::vector<bool> used(points.size(), false);
		std::map<std::pair<uint8_t, uint8_t>, int> edges;
		double area = 0.0;
		for (const std::array<uint8_t, 3>& triangle : triangulation.Triangles)
		{
			for (const uint8_t vertex : triangle)
			{
				REQUIRE(vertex < points.size());
				used[vertex] = true;
			}
			const double twice = Cross(points[triangle[0]], points[triangle[1]], points[triangle[2]]);
			CHECK(twice > 0.0);
			area += twice * 0.5;
			for (int edge = 0; edge < 3; edge++)
				edges[{ triangle[edge], triangle[(edge + 1) % 3] }]++;
		}
		for (size_t point = 0; point < points.size(); point++)
		{
			CAPTURE(point);
			CHECK(used[point]);
		}

		// The hull: convex (no clockwise turn), counter-clockwise, and its edges are the triangles' unshared ones.
		const std::vector<uint8_t>& hull = triangulation.Hull;
		REQUIRE(hull.size() >= 3);
		std::map<std::pair<uint8_t, uint8_t>, int> hullEdges;
		for (size_t index = 0; index < hull.size(); index++)
		{
			const uint8_t a = hull[index];
			const uint8_t b = hull[(index + 1) % hull.size()];
			const uint8_t c = hull[(index + 2) % hull.size()];
			CHECK(Cross(points[a], points[b], points[c]) >= -1.0e-6);
			hullEdges[{ a, b }]++;
		}
		for (const auto& [edge, count] : edges)
		{
			CHECK(count == 1);
			const bool shared = edges.count({ edge.second, edge.first }) == 1;
			CHECK(shared != (hullEdges.count(edge) == 1));
		}
		for (const auto& [edge, count] : hullEdges)
		{
			CHECK(count == 1);
			CHECK(edges.count(edge) == 1);
		}
		CHECK(area == doctest::Approx(HullArea(points, triangulation)).epsilon(1.0e-5));
	}

	std::vector<float> SourceWeights(const BlendSpaceWeights& weights, size_t count)
	{
		std::vector<float> shares(count, 0.0f);
		weights.GetSourceWeights(shares);
		return shares;
	}

	glm::vec2 WeightedPoint(const std::vector<glm::vec2>& points, const std::vector<float>& shares)
	{
		glm::vec2 point(0.0f);
		for (size_t index = 0; index < points.size(); index++)
			point += points[index] * shares[index];
		return point;
	}

	float Sum(const std::vector<float>& shares)
	{
		float sum = 0.0f;
		for (const float share : shares)
			sum += share;
		return sum;
	}

	// The point of the hull closest to `point` (brute force over the hull's edges, or its vertex for one point).
	glm::vec2 ClosestOnHull(const std::vector<glm::vec2>& points, const BlendSpaceTriangulation& triangulation, const glm::vec2& point)
	{
		const std::vector<uint8_t>& hull = triangulation.Hull;
		if (hull.size() == 1)
			return points[hull[0]];
		const size_t edgeCount = triangulation.IsHullClosed() ? hull.size() : hull.size() - 1;
		glm::vec2 best = points[hull[0]];
		float bestDistance = std::numeric_limits<float>::max();
		for (size_t edge = 0; edge < edgeCount; edge++)
		{
			const glm::vec2 a = points[hull[edge]];
			const glm::vec2 b = points[hull[(edge + 1) % hull.size()]];
			const glm::vec2 ab = b - a;
			const float t = std::clamp(glm::dot(point - a, ab) / glm::dot(ab, ab), 0.0f, 1.0f);
			const glm::vec2 candidate = a + ab * t;
			const float distance = glm::length(point - candidate);
			if (distance < bestDistance)
			{
				bestDistance = distance;
				best = candidate;
			}
		}
		return best;
	}

	bool IsInsideHull(const std::vector<glm::vec2>& points, const BlendSpaceTriangulation& triangulation, const glm::vec2& point)
	{
		if (!triangulation.IsHullClosed())
			return false;
		const std::vector<uint8_t>& hull = triangulation.Hull;
		for (size_t index = 0; index < hull.size(); index++)
		{
			if (Cross(points[hull[index]], points[hull[(index + 1) % hull.size()]], point) < 0.0)
				return false;
		}
		return true;
	}

	// The weights of points inside the hull reproduce them (barycentric), of points outside their closest hull point; the
	// shares are in [0, 1] and sum to 1 everywhere.
	void CheckWeights(const std::vector<glm::vec2>& points, const BlendSpaceTriangulation& triangulation, const glm::vec2& point)
	{
		CAPTURE(point.x);
		CAPTURE(point.y);
		const BlendSpaceWeights weights = BlendSpace2D::CalculateWeights(points, triangulation, point);
		const std::vector<float> shares = SourceWeights(weights, points.size());
		CHECK(Sum(shares) == doctest::Approx(1.0f).epsilon(1.0e-5));
		for (const float share : shares)
		{
			CHECK(share >= 0.0f);
			CHECK(share <= 1.0f);
		}
		const glm::vec2 expected = IsInsideHull(points, triangulation, point) ? point : ClosestOnHull(points, triangulation, point);
		const glm::vec2 reproduced = WeightedPoint(points, shares);
		// One source stands for a weight within 1e-4 of 1, which moves the reproduced point by up to that share of an edge.
		CHECK(glm::length(reproduced - expected) < 2.0e-3f);
		CHECK(glm::length(weights.Point - expected) < 2.0e-3f);
	}

	BlendSpaceTriangulation TriangulateOrFail(const std::vector<glm::vec2>& points)
	{
		BlendSpaceTriangulation triangulation;
		std::string error;
		const bool triangulated = BlendSpace2D::Triangulate(points, triangulation, error);
		REQUIRE_MESSAGE(triangulated, error);
		return triangulation;
	}

	std::string TriangulationError(const std::vector<glm::vec2>& points)
	{
		BlendSpaceTriangulation triangulation;
		std::string error;
		if (BlendSpace2D::Triangulate(points, triangulation, error))
			return std::string();
		CHECK(triangulation.Triangles.empty());
		CHECK(triangulation.Hull.empty());
		return error;
	}

	Json PoseJson(std::string id, int variant, float duration, int markers, std::string event = std::string(), float move = 0.0f)
	{
		return NodeJson(std::move(id), "TestBlends.Pose", { { "Variant", variant }, { "Duration", duration }, { "Markers", markers }, { "Event", event }, { "Move", move } });
	}

	Json FloatParameterJson(std::string name, float value)
	{
		return { { "Name", std::move(name) }, { "Type", "Float" }, { "Default", value } };
	}

	// A Blend1D of the two poses A and B (values 0 and 1) driven by the Speed parameter.
	Json Blend1DGraph(Json a, Json b, float speed, Json values = JsonArray({ { { "Value", 0.0 } }, { { "Value", 1.0 } } }))
	{
		return GraphContentJson(
			JsonArray({ std::move(a), std::move(b), NodeJson("Speed", "FloatParameter", { { "Parameter", "Speed" } }),
				{ { "Id", "Blend" }, { "Type", "Blend1D" }, { "DynamicInputs", std::move(values) } } }),
			JsonArray({ LinkJson("Speed", "Blend", "Parameter"), LinkJson("A", "Blend", "Source0"), LinkJson("B", "Blend", "Source1"),
				LinkJson("Blend", "$Result", "Pose") }),
			JsonArray({ FloatParameterJson("Speed", speed) }));
	}

	// Steps of every kind (frames, long steps across loops, zero).
	const std::vector<float> c_Steps = { 1.0f / 60.0f, 0.1f, 0.37f, 0.0f, 1.0f / 30.0f, 2.3f, 0.016f, 0.61f, 1.0f / 144.0f, 0.9f };

}

TEST_SUITE("Animation.Graph.Blend1D")
{
	TEST_CASE("A Blend1D parameterization sorts its sources by value and selects the two that bracket a value")
	{
		BlendParameterization parameterization;
		// Out of order, with two sources at one value (the earlier input first).
		const std::vector<float> values = { 2.0f, -1.0f, 0.5f, 2.0f };
		REQUIRE(BlendParameterization::Create(values, parameterization));
		CHECK(parameterization.Min == -1.0f);
		CHECK(parameterization.Max == 2.0f);
		REQUIRE(parameterization.RangeCount == 3);
		CHECK(parameterization.Ranges[0].Source0 == 1);
		CHECK(parameterization.Ranges[0].Source1 == 2);
		CHECK(parameterization.Ranges[1].Source0 == 2);
		CHECK(parameterization.Ranges[1].Source1 == 0);
		CHECK(parameterization.Ranges[2].Source0 == 0);
		CHECK(parameterization.Ranges[2].Source1 == 3);

		BlendParameterization::Selection selection = parameterization.Evaluate(-0.25f);
		CHECK(selection.Source0 == 1);
		CHECK(selection.Source1 == 2);
		CHECK(selection.Weight == doctest::Approx(0.5f));
		selection = parameterization.Evaluate(1.25f);
		CHECK(selection.Source0 == 2);
		CHECK(selection.Source1 == 0);
		CHECK(selection.Weight == doctest::Approx(0.5f));
		// At a source's value, past the ends and for values that are not numbers: one source.
		selection = parameterization.Evaluate(0.5f);
		CHECK(selection.Source1 == -1);
		CHECK((selection.Source0 == 2));
		selection = parameterization.Evaluate(-5.0f);
		CHECK(selection.Source0 == 1);
		CHECK(selection.Source1 == -1);
		selection = parameterization.Evaluate(50.0f);
		CHECK(selection.Source1 == -1);
		CHECK((selection.Source0 == 0 || selection.Source0 == 3));
		selection = parameterization.Evaluate(std::numeric_limits<float>::quiet_NaN());
		CHECK(selection.Source0 == 1);
		CHECK(selection.Source1 == -1);

		// Refused: one source, more than 16, values that are not finite.
		CHECK_FALSE(BlendParameterization::Create(std::vector<float> { 1.0f }, parameterization));
		CHECK(parameterization.RangeCount == 0);
		CHECK_FALSE(BlendParameterization::Create(std::vector<float>(17, 1.0f), parameterization));
		CHECK_FALSE(BlendParameterization::Create(std::vector<float> { 0.0f, std::numeric_limits<float>::infinity() }, parameterization));
		CHECK(BlendParameterization::Create(std::vector<float>(16, 1.0f), parameterization));
	}

	TEST_CASE("Time advances through a loop and wraps, or stops at the end")
	{
		CHECK(PoseNodeHelpers::AdvancePercentage(0.9f, 0.2f, true) == doctest::Approx(0.1f));
		CHECK(PoseNodeHelpers::AdvancePercentage(0.9f, 2.25f, true) == doctest::Approx(0.15f));
		CHECK(PoseNodeHelpers::AdvancePercentage(0.9f, 0.2f, false) == 1.0f);
		CHECK(PoseNodeHelpers::AdvancePercentage(0.5f, -1.0f, false) == 0.0f);
		CHECK(PoseNodeHelpers::AdvancePercentage(0.5f, std::numeric_limits<float>::quiet_NaN(), true) == 0.0f);
		// A sum just below 0 wraps to below 1, never to 1 itself (the fraction of -1e-9 rounds to 1).
		const float wrapped = PoseNodeHelpers::AdvancePercentage(0.0f, -1.0e-9f, true);
		CHECK(wrapped >= 0.0f);
		CHECK(wrapped < 1.0f);
		CHECK(PoseNodeHelpers::AdvancePercentage(0.25f, -0.5f, true) == doctest::Approx(0.75f));
	}

	TEST_CASE("Blend1D keeps sources of 2 and 4 sync markers in phase while its weight changes")
	{
		struct Case
		{
			int MarkersA;
			float DurationA;
			int MarkersB;
			float DurationB;
		};
		for (const Case& test : { Case { 2, 1.0f, 2, 1.7f }, Case { 2, 1.0f, 4, 3.0f }, Case { 4, 2.2f, 4, 0.9f }, Case { 4, 1.3f, 2, 0.4f } })
		{
			CAPTURE(test.MarkersA);
			CAPTURE(test.MarkersB);
			GraphTestHarness harness(Blend1DGraph(PoseJson("A", 0, test.DurationA, test.MarkersA), PoseJson("B", 1, test.DurationB, test.MarkersB), 0.3f),
				CreateArmSkeleton(), GetBlendTestNodeRegistry());
			const PoseNode& a = FindGraphNode<PoseNode>(harness, "A");
			const PoseNode& b = FindGraphNode<PoseNode>(harness, "B");
			const Blend1DNode& blend = FindGraphNode<Blend1DNode>(harness, "Blend");
			const int lcm = SyncTrack::LeastCommonMultiple(test.MarkersA, test.MarkersB);
			float speed = 0.3f;
			for (int round = 0; round < 3; round++)
			{
				for (const float step : c_Steps)
				{
					CAPTURE(step);
					CAPTURE(speed);
					harness.SetFloat("Speed", speed);
					harness.Update(step);
					// Both at the same place of the same kind of event (the feet in step).
					const SyncTrackTime timeA = a.GetSyncTrack().GetTime(a.GetCurrentTime());
					const SyncTrackTime timeB = b.GetSyncTrack().GetTime(b.GetCurrentTime());
					CHECK(a.GetSyncTrack().GetEventID(timeA.EventIndex) == b.GetSyncTrack().GetEventID(timeB.EventIndex));
					CHECK(timeA.PercentageThrough == doctest::Approx(timeB.PercentageThrough).epsilon(1.0e-3));
					CHECK(blend.GetSyncTrack().GetEventCount() == lcm);
					CHECK(blend.GetDuration()
						== doctest::Approx(SyncTrack::CalculateDurationSynchronized(test.DurationA, test.DurationB, test.MarkersA, test.MarkersB, lcm, speed)));
					// The pose: variant 0's shoulder is at 0, variant 1's at 2 along X.
					CHECK(harness.GetPose()[0].Translation.x == doctest::Approx(2.0f * speed));
					// Inside (0, 1): both sources play (at a source's own value only that one updates, as Esoterica's).
					speed = 0.05f + std::fmod(speed + 0.12f, 0.9f);
				}
			}
		}
	}

	TEST_CASE("Blend1D keeps clips with 2 and 4 sync markers in phase and weights their events")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		const AnimationID left = MakeAnimationID("L");
		const AnimationID right = MakeAnimationID("R");
		// A walk of two steps in 1.2 seconds and a run of four in 1.6 (its markers out of order), each with a foot event.
		const Ref<TestSyncClipSource> walk = CreateRef<TestSyncClipSource>(CreateWaveClip(1.2f, 1.0f, "Walk"),
			std::vector<SyncTrack::EventMarker> { { 0.0f, left }, { 0.5f, right } }, std::vector<TestSyncClipSource::Event> { { "WalkStep", 0.25f } });
		const Ref<TestSyncClipSource> run = CreateRef<TestSyncClipSource>(CreateWaveClip(1.6f, 4.0f, "Run"),
			std::vector<SyncTrack::EventMarker> { { 0.5f, left }, { 0.0f, left }, { 0.25f, right }, { 0.75f, right } },
			std::vector<TestSyncClipSource::Event> { { "RunStep", 0.1f }, { "RunStep", 0.35f }, { "RunStep", 0.6f }, { "RunStep", 0.85f } });
		const Json content = GraphContentJson(
			JsonArray({ NodeJson("Walk", "Clip", { { "Clip", "00000000000000A1" } }), NodeJson("Run", "Clip", { { "Clip", "00000000000000A2" } }),
				NodeJson("Speed", "FloatParameter", { { "Parameter", "Speed" } }),
				{ { "Id", "Blend" }, { "Type", "Blend1D" }, { "DynamicInputs", JsonArray({ { { "Value", 1.5 } }, { { "Value", 4.0 } } }) } } }),
			JsonArray({ LinkJson("Speed", "Blend", "Parameter"), LinkJson("Walk", "Blend", "Source0"), LinkJson("Run", "Blend", "Source1"),
				LinkJson("Blend", "$Result", "Pose") }),
			JsonArray({ FloatParameterJson("Speed", 2.5f) }));
		const Ref<const AnimationGraphDefinition> definition = GraphTestHarness::Compile(content, GetBlendTestNodeRegistry());
		std::vector<Ref<Asset>> resources;
		for (const AnimationGraphResource& resource : definition->GetResources())
			resources.push_back(static_cast<uint64_t>(resource.Handle) == 0xA1 ? Ref<Asset>(walk) : Ref<Asset>(run));
		GraphTestHarness harness(definition, skeleton, resources);
		const PoseNode& walkNode = FindGraphNode<PoseNode>(harness, "Walk");
		const PoseNode& runNode = FindGraphNode<PoseNode>(harness, "Run");
		float walkEvents = 0.0f;
		float runEvents = 0.0f;
		for (int round = 0; round < 4; round++)
		{
			for (const float step : c_Steps)
			{
				CAPTURE(step);
				harness.Update(step);
				const SyncTrackTime walkTime = walkNode.GetSyncTrack().GetTime(walkNode.GetCurrentTime());
				const SyncTrackTime runTime = runNode.GetSyncTrack().GetTime(runNode.GetCurrentTime());
				CHECK(walkNode.GetSyncTrack().GetEventID(walkTime.EventIndex) == runNode.GetSyncTrack().GetEventID(runTime.EventIndex));
				CHECK(walkTime.PercentageThrough == doctest::Approx(runTime.PercentageThrough).epsilon(1.0e-3));
				for (const SampledEvent& event : harness.GetInstance().GetSampledEvents().GetEvents())
				{
					CHECK(event.Weight == doctest::Approx(event.Name == "WalkStep" ? 0.6f : 0.4f));
					(event.Name == "WalkStep" ? walkEvents : runEvents) += 1.0f;
				}
			}
		}
		// Two walk steps per four run steps, as their sync tracks say.
		CHECK(walkEvents > 0.0f);
		CHECK(runEvents == doctest::Approx(2.0f * walkEvents).epsilon(0.1));
	}

	TEST_CASE("Blend1D plays one source alone at its value, a source without a pose as the rest pose, and weights events")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		{
			GraphTestHarness harness(Blend1DGraph(PoseJson("A", 0, 1.0f, 2), PoseJson("B", 1, 2.0f, 4), 1.0f), skeleton, GetBlendTestNodeRegistry());
			harness.Update(0.1f);
			const Blend1DNode& blend = FindGraphNode<Blend1DNode>(harness, "Blend");
			CHECK(blend.GetSelection().Source0 == 1);
			CHECK(blend.GetSelection().Source1 == -1);
			CHECK(blend.GetDuration() == doctest::Approx(2.0f));
			CHECK(blend.GetSyncTrack().GetEventCount() == 4);
			CHECK(harness.GetPose()[0].Translation.x == 2.0f);
			// One source plays with no blend task.
			CHECK(harness.GetInstance().GetTaskList().GetCount() == 1);
		}
		{
			// Source A registers no pose: it stands as the rest pose (shoulder at 0).
			GraphTestHarness harness(Blend1DGraph(PoseJson("A", -1, 1.0f, 0, "Left"), PoseJson("B", 1, 1.0f, 0, "Right"), 0.25f), skeleton, GetBlendTestNodeRegistry());
			harness.Update(0.1f);
			CHECK(harness.GetPose()[0].Translation.x == doctest::Approx(0.5f));
			const std::span<const SampledEvent> events = harness.GetInstance().GetSampledEvents().GetEvents();
			REQUIRE(events.size() == 2);
			for (const SampledEvent& event : events)
				CHECK(event.Weight == doctest::Approx(event.Name == "Left" ? 0.75f : 0.25f));
		}
	}

	TEST_CASE("Blend1D loops through its blended track by the time step when nothing synchronizes it")
	{
		GraphTestHarness harness(Blend1DGraph(PoseJson("A", 0, 1.0f, 2), PoseJson("B", 1, 1.0f, 2), 0.5f), CreateArmSkeleton(), GetBlendTestNodeRegistry());
		const Blend1DNode& blend = FindGraphNode<Blend1DNode>(harness, "Blend");
		float expected = 0.0f;
		for (int update = 0; update < 25; update++)
		{
			harness.Update(0.15f);
			expected = std::fmod(expected + 0.15f, 1.0f);
			CHECK(blend.GetCurrentTime() >= 0.0f);
			CHECK(blend.GetCurrentTime() < 1.0f);
			CHECK(blend.GetCurrentTime() == doctest::Approx(expected).epsilon(1.0e-3));
		}
	}

	TEST_CASE("VelocityBlend places its clips at their average root speeds and blends them by the speed asked for")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton();
		// Run: 4 units in 1 second; Walk: 3 units in 2 seconds (1.5 per second). Run comes first: the sources are sorted.
		const Ref<AnimationClip> run = CreateWaveClip(1.0f, 4.0f, "Run");
		const Ref<AnimationClip> walk = CreateWaveClip(2.0f, 3.0f, "Walk");
		const std::vector<Ref<Asset>> resources { run, walk };
		struct Case
		{
			float Speed;
			int16_t Source0;
			int16_t Source1;
			float Weight;
		};
		for (const Case& test : { Case { 2.75f, 1, 0, 0.5f }, Case { 1.0f, 1, -1, 0.0f }, Case { 9.0f, 0, -1, 0.0f } })
		{
			CAPTURE(test.Speed);
			const Json content = GraphContentJson(
				JsonArray({ NodeJson("Run", "Clip", { { "Clip", "00000000000000C4" } }), NodeJson("Walk", "Clip", { { "Clip", "00000000000000C2" } }),
					NodeJson("Speed", "FloatParameter", { { "Parameter", "Speed" } }), { { "Id", "Blend" }, { "Type", "VelocityBlend" }, { "DynamicInputs", 2 } } }),
				JsonArray({ LinkJson("Speed", "Blend", "Parameter"), LinkJson("Run", "Blend", "Source0"), LinkJson("Walk", "Blend", "Source1"),
					LinkJson("Blend", "$Result", "Pose") }),
				JsonArray({ FloatParameterJson("Speed", test.Speed) }));
			GraphTestHarness harness(GraphTestHarness::Compile(content, GetBlendTestNodeRegistry()), skeleton, resources);
			harness.Update(0.1f);
			const VelocityBlendNode& blend = FindGraphNode<VelocityBlendNode>(harness, "Blend");
			CHECK(blend.GetParameterization().Min == doctest::Approx(1.5f));
			CHECK(blend.GetParameterization().Max == doctest::Approx(4.0f));
			CHECK(blend.GetSelection().Source0 == test.Source0);
			CHECK(blend.GetSelection().Source1 == test.Source1);
			CHECK(blend.GetSelection().Weight == doctest::Approx(test.Weight));
		}

		// Its sources must play one clip.
		const Json content = GraphContentJson(
			JsonArray({ PoseJson("A", 0, 1.0f, 0), NodeJson("Walk", "Clip", { { "Clip", "00000000000000C2" } }), NodeJson("Speed", "FloatParameter", { { "Parameter", "Speed" } }),
				{ { "Id", "Blend" }, { "Type", "VelocityBlend" }, { "DynamicInputs", 2 } } }),
			JsonArray({ LinkJson("Speed", "Blend", "Parameter"), LinkJson("A", "Blend", "Source0"), LinkJson("Walk", "Blend", "Source1"),
				LinkJson("Blend", "$Result", "Pose") }),
			JsonArray({ FloatParameterJson("Speed", 1.0f) }));
		CHECK(GraphTestHarness::GetProblem(content, GetBlendTestNodeRegistry()).find("Source0 must play one clip") != std::string::npos);
	}
}

TEST_SUITE("Animation.Graph.Blend2D")
{
	TEST_CASE("The triangulation refuses no points, too many, points that are not finite and points at one place")
	{
		CHECK(TriangulationError({}).find("at least one") != std::string::npos);
		std::vector<glm::vec2> many;
		for (int index = 0; index < 33; index++)
			many.push_back(glm::vec2(static_cast<float>(index % 6), static_cast<float>(index / 6)));
		CHECK_FALSE(TriangulationError(many).empty());
		many.pop_back();
		CHECK(TriangulationError(many).empty());
		CHECK_FALSE(TriangulationError({ glm::vec2(0.0f), glm::vec2(std::numeric_limits<float>::quiet_NaN(), 1.0f), glm::vec2(1.0f, 0.0f) }).empty());
		CHECK_FALSE(TriangulationError({ glm::vec2(0.0f), glm::vec2(std::numeric_limits<float>::infinity(), 1.0f), glm::vec2(1.0f, 0.0f) }).empty());
		// Duplicates, exact and within 1e-5 of the extent, with and without other points around them.
		CHECK(TriangulationError({ glm::vec2(0.0f), glm::vec2(1.0f, 0.0f), glm::vec2(0.0f, 1.0f), glm::vec2(1.0f, 0.0f) }).find("same place") != std::string::npos);
		CHECK_FALSE(TriangulationError({ glm::vec2(0.0f), glm::vec2(0.0f) }).empty());
		CHECK_FALSE(TriangulationError({ glm::vec2(0.0f), glm::vec2(10.0f, 0.0f), glm::vec2(0.0f, 10.0f), glm::vec2(10.0f, 0.00001f) }).empty());
	}

	TEST_CASE("One, two and three points, and points on one line, blend along the points")
	{
		{
			const std::vector<glm::vec2> points = { glm::vec2(3.0f, 4.0f) };
			const BlendSpaceTriangulation triangulation = TriangulateOrFail(points);
			CHECK(triangulation.Triangles.empty());
			CHECK(triangulation.Hull == std::vector<uint8_t> { 0 });
			for (const glm::vec2 point : { glm::vec2(3.0f, 4.0f), glm::vec2(-10.0f, 2.0f) })
			{
				const BlendSpaceWeights weights = BlendSpace2D::CalculateWeights(points, triangulation, point);
				CHECK(weights.Sources == std::array<int16_t, 3> { 0, -1, -1 });
				CheckWeights(points, triangulation, point);
			}
		}
		{
			const std::vector<glm::vec2> points = { glm::vec2(1.0f, 0.0f), glm::vec2(-1.0f, 0.0f) };
			const BlendSpaceTriangulation triangulation = TriangulateOrFail(points);
			CHECK(triangulation.Triangles.empty());
			CHECK(triangulation.Hull.size() == 2);
			const BlendSpaceWeights middle = BlendSpace2D::CalculateWeights(points, triangulation, glm::vec2(0.5f, 3.0f));
			const std::vector<float> shares = SourceWeights(middle, points.size());
			CHECK(shares[0] == doctest::Approx(0.75f));
			CHECK(shares[1] == doctest::Approx(0.25f));
			for (const glm::vec2 point : { glm::vec2(0.0f), glm::vec2(5.0f, 1.0f), glm::vec2(-5.0f, -1.0f), glm::vec2(-1.0f, 0.0f) })
				CheckWeights(points, triangulation, point);
		}
		{
			// Three points in any winding make one counter-clockwise triangle.
			const std::vector<glm::vec2> points = { glm::vec2(0.0f), glm::vec2(0.0f, 1.0f), glm::vec2(1.0f, 0.0f) };
			const BlendSpaceTriangulation triangulation = TriangulateOrFail(points);
			REQUIRE(triangulation.Triangles.size() == 1);
			CheckTriangulation(points, triangulation);
			for (const glm::vec2 point : { glm::vec2(0.25f, 0.25f), glm::vec2(0.0f), glm::vec2(1.0f, 1.0f), glm::vec2(-1.0f, -1.0f), glm::vec2(0.5f, -2.0f),
					 glm::vec2(0.0f, 0.5f) })
				CheckWeights(points, triangulation, point);
			const BlendSpaceWeights weights = BlendSpace2D::CalculateWeights(points, triangulation, glm::vec2(0.2f, 0.3f));
			const std::vector<float> shares = SourceWeights(weights, points.size());
			CHECK(shares[0] == doctest::Approx(0.5f));
			CHECK(shares[1] == doctest::Approx(0.3f));
			CHECK(shares[2] == doctest::Approx(0.2f));
		}
		{
			// Collinear points, out of order: an open hull in order along the line.
			const std::vector<glm::vec2> points = { glm::vec2(0.0f), glm::vec2(4.0f, 2.0f), glm::vec2(2.0f, 1.0f), glm::vec2(-2.0f, -1.0f) };
			const BlendSpaceTriangulation triangulation = TriangulateOrFail(points);
			CHECK(triangulation.Triangles.empty());
			const bool forward = triangulation.Hull == std::vector<uint8_t> { 3, 0, 2, 1 };
			const bool backward = triangulation.Hull == std::vector<uint8_t> { 1, 2, 0, 3 };
			CHECK((forward || backward));
			for (const glm::vec2 point : { glm::vec2(1.0f, 0.5f), glm::vec2(3.0f, 0.0f), glm::vec2(10.0f, 5.0f), glm::vec2(-9.0f, 0.0f), glm::vec2(2.0f, 1.0f) })
				CheckWeights(points, triangulation, point);
			const std::vector<float> shares = SourceWeights(BlendSpace2D::CalculateWeights(points, triangulation, glm::vec2(1.0f, 0.5f)), points.size());
			CHECK(shares[0] == doctest::Approx(0.5f));
			CHECK(shares[2] == doctest::Approx(0.5f));
		}
		{
			// A point within 1e-4 of the extent from the others' line counts as on it; a little farther, it makes thin triangles.
			const std::vector<glm::vec2> almost = { glm::vec2(0.0f), glm::vec2(1.0f, 0.0f), glm::vec2(2.0f, 0.0f), glm::vec2(3.0f, 0.00001f) };
			const BlendSpaceTriangulation line = TriangulateOrFail(almost);
			CHECK(line.Triangles.empty());
			CHECK(line.Hull.size() == 4);
			const std::vector<glm::vec2> thin = { glm::vec2(0.0f), glm::vec2(1.0f, 0.0f), glm::vec2(2.0f, 0.0f), glm::vec2(3.0f, 0.01f) };
			CheckTriangulation(thin, TriangulateOrFail(thin));
		}
	}

	TEST_CASE("Grids, points on the hull's edges and scattered points are triangulated whole, and every point blends")
	{
		std::vector<std::vector<glm::vec2>> sets;
		sets.push_back({ glm::vec2(-1.0f, -1.0f), glm::vec2(1.0f, -1.0f), glm::vec2(1.0f, 1.0f), glm::vec2(-1.0f, 1.0f), glm::vec2(0.0f) });
		// A 3 by 3 grid (the middles of the hull's edges lie on it: cocircular and collinear points at once).
		std::vector<glm::vec2> grid;
		for (int y = -1; y <= 1; y++)
		{
			for (int x = -1; x <= 1; x++)
				grid.push_back(glm::vec2(static_cast<float>(x), static_cast<float>(y)));
		}
		sets.push_back(grid);
		// A locomotion space: idle in the middle, walk and run rings, strafes.
		sets.push_back({ glm::vec2(0.0f), glm::vec2(0.0f, 1.5f), glm::vec2(0.0f, 4.0f), glm::vec2(0.0f, -1.5f), glm::vec2(0.0f, -3.5f), glm::vec2(1.5f, 0.0f),
			glm::vec2(-1.5f, 0.0f), glm::vec2(3.5f, 0.0f), glm::vec2(-3.5f, 0.0f), glm::vec2(1.0f, 1.0f), glm::vec2(-1.0f, 1.0f) });
		// A 4 by 8 grid: 32 points, the most a blend space takes.
		std::vector<glm::vec2> large;
		for (int y = 0; y < 4; y++)
		{
			for (int x = 0; x < 8; x++)
				large.push_back(glm::vec2(static_cast<float>(x) * 0.5f, static_cast<float>(y) * 2.0f));
		}
		sets.push_back(large);
		TestRandom random(1234u);
		for (int set = 0; set < 40; set++)
		{
			const int count = 3 + set % 20;
			std::vector<glm::vec2> points;
			const float scale = set % 3 == 0 ? 1000.0f : set % 3 == 1 ? 0.01f : 5.0f;
			while (static_cast<int>(points.size()) < count)
				points.push_back(glm::vec2(random.Next(-scale, scale), random.Next(-scale, scale)));
			sets.push_back(points);
		}

		for (size_t set = 0; set < sets.size(); set++)
		{
			CAPTURE(set);
			const std::vector<glm::vec2>& points = sets[set];
			BlendSpaceTriangulation triangulation;
			std::string error;
			if (!BlendSpace2D::Triangulate(points, triangulation, error))
			{
				// Random points may fall too close to a line through others; only those are refused.
				CHECK(set >= 4);
				CHECK(error.find("too close") != std::string::npos);
				continue;
			}
			CheckTriangulation(points, triangulation);
			glm::vec2 minimum = points[0];
			glm::vec2 maximum = points[0];
			for (const glm::vec2& point : points)
			{
				minimum = glm::min(minimum, point);
				maximum = glm::max(maximum, point);
			}
			const glm::vec2 extent = maximum - minimum;
			for (const glm::vec2& point : points)
				CheckWeights(points, triangulation, point);
			for (int sample = 0; sample < 60; sample++)
			{
				const glm::vec2 point(random.Next(minimum.x - extent.x, maximum.x + extent.x), random.Next(minimum.y - extent.y, maximum.y + extent.y));
				CheckWeights(points, triangulation, point);
			}
		}
	}

	TEST_CASE("Points outside the triangles are projected onto the hull, and coordinates that are not finite count as 0")
	{
		const std::vector<glm::vec2> points = { glm::vec2(0.0f), glm::vec2(2.0f, 0.0f), glm::vec2(2.0f, 2.0f), glm::vec2(0.0f, 2.0f) };
		const BlendSpaceTriangulation triangulation = TriangulateOrFail(points);
		BlendSpaceWeights weights = BlendSpace2D::CalculateWeights(points, triangulation, glm::vec2(1.5f, -4.0f));
		CHECK(weights.Point.x == doctest::Approx(1.5f));
		CHECK(weights.Point.y == doctest::Approx(0.0f).epsilon(1.0e-6));
		std::vector<float> shares = SourceWeights(weights, points.size());
		CHECK(shares[0] == doctest::Approx(0.25f));
		CHECK(shares[1] == doctest::Approx(0.75f));
		// Past a corner: the corner alone.
		weights = BlendSpace2D::CalculateWeights(points, triangulation, glm::vec2(5.0f, 7.0f));
		shares = SourceWeights(weights, points.size());
		CHECK(shares[2] == doctest::Approx(1.0f));
		weights = BlendSpace2D::CalculateWeights(points, triangulation, glm::vec2(std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()));
		shares = SourceWeights(weights, points.size());
		CHECK(shares[0] == doctest::Approx(1.0f));
	}

	TEST_CASE("Blend2D blends the three sources of the triangle its point is in")
	{
		// A at the origin and C above it pose variant 0 (shoulder at 0), B to the right variant 1 (shoulder at 2).
		const Json sources = JsonArray({ { { "X", 0.0 }, { "Y", 0.0 } }, { { "X", 1.0 }, { "Y", 0.0 } }, { { "X", 0.0 }, { "Y", 1.0 } } });
		const Json content = GraphContentJson(
			JsonArray({ PoseJson("A", 0, 1.0f, 2, "A"), PoseJson("B", 1, 2.0f, 4, "B"), PoseJson("C", 0, 1.5f, 2, "C"),
				NodeJson("X", "FloatParameter", { { "Parameter", "X" } }), NodeJson("Y", "FloatParameter", { { "Parameter", "Y" } }),
				{ { "Id", "Blend" }, { "Type", "Blend2D" }, { "DynamicInputs", sources } } }),
			JsonArray({ LinkJson("X", "Blend", "X"), LinkJson("Y", "Blend", "Y"), LinkJson("A", "Blend", "Source0"), LinkJson("B", "Blend", "Source1"),
				LinkJson("C", "Blend", "Source2"), LinkJson("Blend", "$Result", "Pose") }),
			JsonArray({ FloatParameterJson("X", 0.25f), FloatParameterJson("Y", 0.25f) }));
		GraphTestHarness harness(content, CreateArmSkeleton(), GetBlendTestNodeRegistry());
		const Blend2DNode& blend = FindGraphNode<Blend2DNode>(harness, "Blend");
		const PoseNode& a = FindGraphNode<PoseNode>(harness, "A");
		const PoseNode& b = FindGraphNode<PoseNode>(harness, "B");
		const PoseNode& c = FindGraphNode<PoseNode>(harness, "C");
		for (int update = 0; update < 12; update++)
		{
			harness.Update(0.13f);
			const std::vector<float> shares = SourceWeights(blend.GetWeights(), 3);
			CHECK(shares[0] == doctest::Approx(0.5f));
			CHECK(shares[1] == doctest::Approx(0.25f));
			CHECK(shares[2] == doctest::Approx(0.25f));
			CHECK(harness.GetPose()[0].Translation.x == doctest::Approx(0.5f));
			// The three sources stay in phase.
			const SyncTrackTime timeA = a.GetSyncTrack().GetTime(a.GetCurrentTime());
			for (const PoseNode* source : { &b, &c })
			{
				const SyncTrackTime time = source->GetSyncTrack().GetTime(source->GetCurrentTime());
				CHECK(source->GetSyncTrack().GetEventID(time.EventIndex) == a.GetSyncTrack().GetEventID(timeA.EventIndex));
				CHECK(time.PercentageThrough == doctest::Approx(timeA.PercentageThrough).epsilon(1.0e-3));
			}
			// Events weighted by the shares.
			float total = 0.0f;
			for (const SampledEvent& event : harness.GetInstance().GetSampledEvents().GetEvents())
			{
				total += event.Weight;
				CHECK(event.Weight == doctest::Approx(event.Name == "A" ? 0.5f : 0.25f));
			}
			CHECK(total == doctest::Approx(1.0f));
		}

		// Outside the triangle: projected onto its nearest edge (B to C).
		harness.SetFloat("X", 2.0f);
		harness.SetFloat("Y", 2.0f);
		harness.Update(0.1f);
		const std::vector<float> shares = SourceWeights(blend.GetWeights(), 3);
		CHECK(shares[0] == doctest::Approx(0.0f));
		CHECK(shares[1] == doctest::Approx(0.5f));
		CHECK(shares[2] == doctest::Approx(0.5f));
		CHECK(harness.GetPose()[0].Translation.x == doctest::Approx(1.0f));
		// At a source: that source alone, no blend task.
		harness.SetFloat("X", 1.0f);
		harness.SetFloat("Y", 0.0f);
		harness.Update(0.1f);
		CHECK(harness.GetPose()[0].Translation.x == 2.0f);
		CHECK(harness.GetInstance().GetTaskList().GetCount() == 1);
	}

	TEST_CASE("A Blend2D that keeps the pace of the steps lets a source without sync markers play at its own speed")
	{
		// Standing (no markers, 3 s) at the origin, two walks of 1 and 2 s with 4 markers at (1, 0) and (0, 1).
		const Json sources = JsonArray({ { { "X", 0.0 }, { "Y", 0.0 } }, { { "X", 1.0 }, { "Y", 0.0 } }, { { "X", 0.0 }, { "Y", 1.0 } } });
		const auto makeContent = [&](bool keepsPace)
		{
			return GraphContentJson(
				JsonArray({ PoseJson("Stand", 0, 3.0f, 0, "Stand"), PoseJson("Walk", 1, 1.0f, 4, "Walk"), PoseJson("Slow", 0, 2.0f, 4, "Slow"),
					NodeJson("X", "FloatParameter", { { "Parameter", "X" } }), NodeJson("Y", "FloatParameter", { { "Parameter", "Y" } }),
					{ { "Id", "Blend" }, { "Type", "Blend2D" }, { "Properties", { { "KeepStepPace", keepsPace } } }, { "DynamicInputs", sources } } }),
				JsonArray({ LinkJson("X", "Blend", "X"), LinkJson("Y", "Blend", "Y"), LinkJson("Stand", "Blend", "Source0"), LinkJson("Walk", "Blend", "Source1"),
					LinkJson("Slow", "Blend", "Source2"), LinkJson("Blend", "$Result", "Pose") }),
				JsonArray({ FloatParameterJson("X", 0.25f), FloatParameterJson("Y", 0.0f) }));
		};
		constexpr float c_Step = 0.1f;
		GraphTestHarness slowed(makeContent(false), CreateArmSkeleton(), GetBlendTestNodeRegistry());
		slowed.Update(c_Step);
		// Three quarters of the standing one's whole cycle for each step of four: 3 s * 4 * 0.75 + 1 s * 0.25.
		CHECK(FindGraphNode<Blend2DNode>(slowed, "Blend").GetDuration() == doctest::Approx(9.25f));

		GraphTestHarness harness(makeContent(true), CreateArmSkeleton(), GetBlendTestNodeRegistry());
		const Blend2DNode& blend = FindGraphNode<Blend2DNode>(harness, "Blend");
		const PoseNode& stand = FindGraphNode<PoseNode>(harness, "Stand");
		const PoseNode& walk = FindGraphNode<PoseNode>(harness, "Walk");
		const PoseNode& slow = FindGraphNode<PoseNode>(harness, "Slow");
		const auto advance = [&](const PoseNode& source)
		{
			const float before = source.GetCurrentTime();
			harness.Update(c_Step);
			const float moved = source.GetCurrentTime() - before;
			return moved < 0.0f ? moved + 1.0f : moved;
		};
		harness.Update(c_Step);
		// The walk at its own pace, whatever its share, and standing at its own; the pose is blended as ever.
		for (const float share : { 0.25f, 0.6f, 0.05f })
		{
			CAPTURE(share);
			harness.SetFloat("X", share);
			CHECK(advance(walk) == doctest::Approx(c_Step));
			CHECK(blend.GetDuration() == doctest::Approx(1.0f));
			CHECK(harness.GetPose()[0].Translation.x == doctest::Approx(2.0f * share));
			CHECK(advance(stand) == doctest::Approx(c_Step / 3.0f));
		}
		// Two walks blend their durations by their shares alone, and stay in step.
		harness.SetFloat("X", 0.3f);
		harness.SetFloat("Y", 0.1f);
		CHECK(advance(walk) == doctest::Approx(c_Step / 1.25f));
		CHECK(blend.GetDuration() == doctest::Approx(1.25f));
		CHECK(slow.GetCurrentTime() == doctest::Approx(walk.GetCurrentTime()));
		CHECK(advance(stand) == doctest::Approx(c_Step / 3.0f));
		// Standing alone goes on from where it is, and a source without markers beside it needs no steps.
		harness.SetFloat("X", 0.0f);
		harness.SetFloat("Y", 0.0f);
		CHECK(advance(stand) == doctest::Approx(c_Step / 3.0f));
		CHECK(blend.GetDuration() == doctest::Approx(3.0f));
	}

	TEST_CASE("A Blend2D source without a pose stands as the rest pose, with the same share as its events")
	{
		// A and C pose variant 1 (shoulder at 2), B registers no pose: the rest pose (shoulder at 0) takes its share.
		const Json sources = JsonArray({ { { "X", 0.0 }, { "Y", 0.0 } }, { { "X", 1.0 }, { "Y", 0.0 } }, { { "X", 0.0 }, { "Y", 1.0 } } });
		const Json content = GraphContentJson(
			JsonArray({ PoseJson("A", 1, 1.0f, 0, "A"), PoseJson("B", -1, 1.0f, 0, "B"), PoseJson("C", 1, 1.0f, 0, "C"),
				NodeJson("X", "FloatParameter", { { "Parameter", "X" } }), NodeJson("Y", "FloatParameter", { { "Parameter", "Y" } }),
				{ { "Id", "Blend" }, { "Type", "Blend2D" }, { "DynamicInputs", sources } } }),
			JsonArray({ LinkJson("X", "Blend", "X"), LinkJson("Y", "Blend", "Y"), LinkJson("A", "Blend", "Source0"), LinkJson("B", "Blend", "Source1"),
				LinkJson("C", "Blend", "Source2"), LinkJson("Blend", "$Result", "Pose") }),
			JsonArray({ FloatParameterJson("X", 0.25f), FloatParameterJson("Y", 0.25f) }));
		GraphTestHarness harness(content, CreateArmSkeleton(), GetBlendTestNodeRegistry());
		harness.Update(0.1f);
		CHECK(harness.GetPose()[0].Translation.x == doctest::Approx(0.5f * 2.0f + 0.25f * 0.0f + 0.25f * 2.0f));
		for (const SampledEvent& event : harness.GetInstance().GetSampledEvents().GetEvents())
			CHECK(event.Weight == doctest::Approx(event.Name == "A" ? 0.5f : 0.25f));
	}

	TEST_CASE("A Blend2D whose points cannot be triangulated does not compile")
	{
		const Json sources = JsonArray({ { { "X", 0.0 }, { "Y", 0.0 } }, { { "X", 1.0 }, { "Y", 0.0 } }, { { "X", 0.0 }, { "Y", 0.0 } } });
		const Json content = GraphContentJson(
			JsonArray({ PoseJson("A", 0, 1.0f, 0), PoseJson("B", 1, 1.0f, 0), PoseJson("C", 0, 1.0f, 0), NodeJson("X", "FloatParameter", { { "Parameter", "X" } }),
				{ { "Id", "Blend" }, { "Type", "Blend2D" }, { "DynamicInputs", sources } } }),
			JsonArray({ LinkJson("X", "Blend", "X"), LinkJson("X", "Blend", "Y"), LinkJson("A", "Blend", "Source0"), LinkJson("B", "Blend", "Source1"),
				LinkJson("C", "Blend", "Source2"), LinkJson("Blend", "$Result", "Pose") }),
			JsonArray({ FloatParameterJson("X", 0.0f) }));
		const std::string problem = GraphTestHarness::GetProblem(content, GetBlendTestNodeRegistry());
		CHECK(problem.find("cannot be triangulated") != std::string::npos);
		CHECK(problem.find("same place") != std::string::npos);
	}
}
