// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Blend2D.cpp (the weights:
// CalculateBlendSpaceWeights). The triangulation is Strata's own (Esoterica's tools use delabella, which is not ported).
#include "stpch.h"
#include "Strata/Animation/Graph/BlendSpace2D.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Strata
{

	namespace
	{

		struct Point2
		{
			double X = 0.0;
			double Y = 0.0;
		};

		// Twice the signed area of (o, a, b): positive when they turn counter-clockwise.
		double Cross(const Point2& o, const Point2& a, const Point2& b)
		{
			return (a.X - o.X) * (b.Y - o.Y) - (a.Y - o.Y) * (b.X - o.X);
		}

		// Whether d lies strictly inside the circle through the counter-clockwise triangle (a, b, c).
		bool IsInCircumcircle(const Point2& a, const Point2& b, const Point2& c, const Point2& d)
		{
			const double adx = a.X - d.X;
			const double ady = a.Y - d.Y;
			const double bdx = b.X - d.X;
			const double bdy = b.Y - d.Y;
			const double cdx = c.X - d.X;
			const double cdy = c.Y - d.Y;
			const double determinant = (adx * adx + ady * ady) * (bdx * cdy - cdx * bdy) - (bdx * bdx + bdy * bdy) * (adx * cdy - cdx * ady)
				+ (cdx * cdx + cdy * cdy) * (adx * bdy - bdx * ady);
			return determinant > 0.0;
		}

		using Triangle = std::array<int32_t, 3>;
		using Edge = std::pair<int32_t, int32_t>;

		bool ContainsEdge(const std::vector<Edge>& edges, const Edge& edge)
		{
			return std::find(edges.begin(), edges.end(), edge) != edges.end();
		}

		// The edges used by one triangle only, in their triangle's (counter-clockwise) direction.
		std::vector<Edge> FindBoundaryEdges(const std::vector<Triangle>& triangles)
		{
			std::vector<Edge> edges;
			edges.reserve(triangles.size() * 3);
			for (const Triangle& triangle : triangles)
			{
				for (int corner = 0; corner < 3; corner++)
					edges.emplace_back(triangle[static_cast<size_t>(corner)], triangle[static_cast<size_t>((corner + 1) % 3)]);
			}
			std::vector<Edge> boundary;
			for (const Edge& edge : edges)
			{
				if (!ContainsEdge(edges, Edge(edge.second, edge.first)))
					boundary.push_back(edge);
			}
			return boundary;
		}

		// Bowyer-Watson: inserts the points one by one into a triangulation of a super triangle (points n to n + 2), each
		// replacing the triangles whose circumcircle holds it by a fan around it. The super triangle's triangles are left in.
		bool RunBowyerWatson(const std::vector<Point2>& points, uint32_t pointCount, std::vector<Triangle>& outTriangles)
		{
			const int32_t count = static_cast<int32_t>(pointCount);
			outTriangles.clear();
			outTriangles.push_back(Triangle { count, count + 1, count + 2 });
			std::vector<Triangle> kept;
			std::vector<Edge> cavity;
			for (int32_t point = 0; point < count; point++)
			{
				kept.clear();
				cavity.clear();
				for (const Triangle& triangle : outTriangles)
				{
					if (IsInCircumcircle(points[static_cast<size_t>(triangle[0])], points[static_cast<size_t>(triangle[1])], points[static_cast<size_t>(triangle[2])],
							points[static_cast<size_t>(point)]))
					{
						for (int corner = 0; corner < 3; corner++)
							cavity.emplace_back(triangle[static_cast<size_t>(corner)], triangle[static_cast<size_t>((corner + 1) % 3)]);
					}
					else
					{
						kept.push_back(triangle);
					}
				}
				bool added = false;
				for (const Edge& edge : cavity)
				{
					if (ContainsEdge(cavity, Edge(edge.second, edge.first)))
						continue;
					kept.push_back(Triangle { edge.first, edge.second, point });
					added = true;
				}
				// The triangle holding the point always holds it in its circumcircle; without a cavity the arithmetic failed.
				if (!added)
					return false;
				std::swap(outTriangles, kept);
			}
			return true;
		}

		std::string PointName(int32_t index)
		{
			return "point " + std::to_string(index);
		}

		// The points of a set without triangles ordered along their line, or false when they are not on one line.
		bool OrderAlongLine(const std::vector<Point2>& points, uint32_t count, double extent, std::vector<uint8_t>& outHull)
		{
			// The line through the two points farthest apart (the farthest from point 0, then the farthest from that one).
			auto farthestFrom = [&](uint32_t from)
			{
				uint32_t farthest = from;
				double distance = -1.0;
				for (uint32_t index = 0; index < count; index++)
				{
					const double dx = points[index].X - points[from].X;
					const double dy = points[index].Y - points[from].Y;
					if (dx * dx + dy * dy > distance)
					{
						distance = dx * dx + dy * dy;
						farthest = index;
					}
				}
				return farthest;
			};
			const uint32_t start = farthestFrom(0);
			const uint32_t end = farthestFrom(start);
			const Point2& a = points[start];
			const Point2& b = points[end];
			const double length = std::sqrt((b.X - a.X) * (b.X - a.X) + (b.Y - a.Y) * (b.Y - a.Y));
			if (!(length > 0.0))
				return false;
			for (uint32_t index = 0; index < count; index++)
			{
				if (std::abs(Cross(a, b, points[index])) / length > 1.0e-4 * extent)
					return false;
			}
			std::vector<std::pair<double, uint8_t>> ordered;
			for (uint32_t index = 0; index < count; index++)
				ordered.emplace_back((points[index].X - a.X) * (b.X - a.X) + (points[index].Y - a.Y) * (b.Y - a.Y), static_cast<uint8_t>(index));
			std::sort(ordered.begin(), ordered.end());
			outHull.clear();
			for (const auto& [projection, index] : ordered)
				outHull.push_back(index);
			return true;
		}

		bool IsInsideOrOnTriangle(const Point2& a, const Point2& b, const Point2& c, const Point2& p, double tolerance)
		{
			return Cross(a, b, p) >= -tolerance && Cross(b, c, p) >= -tolerance && Cross(c, a, p) >= -tolerance;
		}

		// Esoterica's Math::IsNearEqual with its default epsilon.
		constexpr float c_SimplifyEpsilon = 1.0e-6f;
		// A barycentric weight this close to 1 plays its source alone (Esoterica's CalculateBlendSpaceWeights).
		constexpr float c_SingleSourceEpsilon = 1.0e-4f;

		void Simplify(BlendSpaceWeights& result)
		{
			if (result.Sources[1] < 0)
				return;
			if (std::abs(result.Weight01 - 1.0f) <= c_SimplifyEpsilon)
			{
				// Fully in source 1: only the second blend is left.
				result.Sources = { result.Sources[1], result.Sources[2], -1 };
				result.Weight01 = result.Sources[1] >= 0 ? result.Weight12 : 0.0f;
				result.Weight12 = 0.0f;
			}
			else if (std::abs(result.Weight01) <= c_SimplifyEpsilon)
			{
				// Fully in source 0: source 1 has no share. (Esoterica keeps source 1 and drops source 0 when a third source
				// follows, which a triangle's weights never ask for: they always give source 1 at least half of the pair.)
				result.Sources = { result.Sources[0], result.Sources[2], -1 };
				result.Weight01 = result.Sources[1] >= 0 ? result.Weight12 : 0.0f;
				result.Weight12 = 0.0f;
			}
		}

	}

	void BlendSpaceWeights::GetSourceWeights(std::span<float> outWeights) const
	{
		std::fill(outWeights.begin(), outWeights.end(), 0.0f);
		const float shares[3] = { (1.0f - Weight01) * (1.0f - Weight12), Weight01 * (1.0f - Weight12), Weight12 };
		for (size_t slot = 0; slot < 3; slot++)
		{
			const int16_t source = Sources[slot];
			if (source >= 0 && static_cast<size_t>(source) < outWeights.size())
				outWeights[static_cast<size_t>(source)] += shares[slot];
		}
	}

	namespace BlendSpace2D
	{

		bool Triangulate(std::span<const glm::vec2> points, BlendSpaceTriangulation& outTriangulation, std::string& outError)
		{
			outTriangulation = BlendSpaceTriangulation();
			const uint32_t count = static_cast<uint32_t>(points.size());
			if (count == 0)
			{
				outError = "a blend space needs at least one point";
				return false;
			}
			if (count > BlendSpaceTriangulation::c_MaxPoints)
			{
				outError = "a blend space has at most " + std::to_string(BlendSpaceTriangulation::c_MaxPoints) + " points";
				return false;
			}
			glm::vec2 minimum(0.0f);
			glm::vec2 maximum(0.0f);
			for (uint32_t index = 0; index < count; index++)
			{
				if (!std::isfinite(points[index].x) || !std::isfinite(points[index].y))
				{
					outError = PointName(static_cast<int32_t>(index)) + " is not finite";
					return false;
				}
				minimum = index == 0 ? points[index] : glm::min(minimum, points[index]);
				maximum = index == 0 ? points[index] : glm::max(maximum, points[index]);
			}
			const double extent = std::max(static_cast<double>(maximum.x) - minimum.x, static_cast<double>(maximum.y) - minimum.y);
			const double duplicateTolerance = 1.0e-5 * extent;
			for (uint32_t a = 0; a < count; a++)
			{
				for (uint32_t b = a + 1; b < count; b++)
				{
					if (std::abs(static_cast<double>(points[a].x) - points[b].x) <= duplicateTolerance
						&& std::abs(static_cast<double>(points[a].y) - points[b].y) <= duplicateTolerance)
					{
						outError = PointName(static_cast<int32_t>(a)) + " and " + PointName(static_cast<int32_t>(b)) + " are at the same place";
						return false;
					}
				}
			}
			if (count == 1)
			{
				outTriangulation.Hull = { 0 };
				return true;
			}

			// The points, then a super triangle far around them (counter-clockwise).
			std::vector<Point2> working(count + 3);
			for (uint32_t index = 0; index < count; index++)
				working[index] = Point2 { points[index].x, points[index].y };
			const double centerX = (static_cast<double>(minimum.x) + maximum.x) * 0.5;
			const double centerY = (static_cast<double>(minimum.y) + maximum.y) * 0.5;
			const double reach = 1.0e4 * extent;
			working[count] = Point2 { centerX - 2.0 * reach, centerY - reach };
			working[count + 1] = Point2 { centerX + 2.0 * reach, centerY - reach };
			working[count + 2] = Point2 { centerX, centerY + 2.0 * reach };

			std::vector<Triangle> triangles;
			if (!RunBowyerWatson(working, count, triangles))
			{
				outError = "the points could not be triangulated";
				return false;
			}
			// Keep the triangles of the points alone, without slivers of points (nearly) on one line.
			const double areaTolerance = 1.0e-9 * extent * extent;
			std::erase_if(triangles, [&](const Triangle& triangle)
			{
				for (int32_t vertex : triangle)
				{
					if (vertex >= static_cast<int32_t>(count))
						return true;
				}
				return Cross(working[static_cast<size_t>(triangle[0])], working[static_cast<size_t>(triangle[1])], working[static_cast<size_t>(triangle[2])])
					<= areaTolerance;
			});

			if (triangles.empty())
			{
				if (!OrderAlongLine(working, count, extent, outTriangulation.Hull))
				{
					outError = "the points could not be triangulated";
					return false;
				}
				return true;
			}

			// The boundary as one counter-clockwise loop.
			const std::vector<Edge> boundary = FindBoundaryEdges(triangles);
			std::vector<int32_t> next(count, -1);
			for (const Edge& edge : boundary)
			{
				if (next[static_cast<size_t>(edge.first)] >= 0)
				{
					outError = PointName(edge.first) + " is too close to a line through other points to be triangulated";
					return false;
				}
				next[static_cast<size_t>(edge.first)] = edge.second;
			}
			std::vector<int32_t> loop;
			int32_t vertex = boundary.front().first;
			do
			{
				loop.push_back(vertex);
				vertex = next[static_cast<size_t>(vertex)];
			} while (vertex >= 0 && vertex != boundary.front().first && loop.size() <= boundary.size());
			if (vertex != boundary.front().first || loop.size() != boundary.size())
			{
				outError = "the points could not be triangulated";
				return false;
			}

			// Fill the dents the super triangle left along the hull (it is far, not infinitely far, away): a vertex where the
			// loop turns clockwise gets the triangle across its dent, until the loop is convex. Points on a straight stretch
			// of the hull stay on it.
			bool filled = true;
			while (filled)
			{
				filled = false;
				const size_t size = loop.size();
				for (size_t index = 0; index < size && !filled; index++)
				{
					const int32_t before = loop[(index + size - 1) % size];
					const int32_t at = loop[index];
					const int32_t after = loop[(index + 1) % size];
					const Point2& u = working[static_cast<size_t>(before)];
					const Point2& v = working[static_cast<size_t>(at)];
					const Point2& w = working[static_cast<size_t>(after)];
					if (Cross(u, v, w) >= -areaTolerance)
						continue;
					bool blocked = false;
					for (uint32_t other = 0; other < count && !blocked; other++)
					{
						const int32_t candidate = static_cast<int32_t>(other);
						if (candidate != before && candidate != at && candidate != after)
							blocked = IsInsideOrOnTriangle(u, w, v, working[other], areaTolerance);
					}
					if (blocked)
						continue;
					triangles.push_back(Triangle { before, after, at });
					loop.erase(loop.begin() + static_cast<std::ptrdiff_t>(index));
					filled = true;
				}
			}
			for (size_t index = 0; index < loop.size(); index++)
			{
				const size_t size = loop.size();
				if (Cross(working[static_cast<size_t>(loop[(index + size - 1) % size])], working[static_cast<size_t>(loop[index])],
						working[static_cast<size_t>(loop[(index + 1) % size])]) < -areaTolerance)
				{
					outError = "the points could not be triangulated";
					return false;
				}
			}

			std::vector<bool> used(count, false);
			for (const Triangle& triangle : triangles)
			{
				for (int32_t corner : triangle)
					used[static_cast<size_t>(corner)] = true;
			}
			for (uint32_t index = 0; index < count; index++)
			{
				if (!used[index])
				{
					outError = PointName(static_cast<int32_t>(index)) + " is too close to a line through other points to be triangulated";
					return false;
				}
			}

			for (const Triangle& triangle : triangles)
				outTriangulation.Triangles.push_back({ static_cast<uint8_t>(triangle[0]), static_cast<uint8_t>(triangle[1]), static_cast<uint8_t>(triangle[2]) });
			for (int32_t index : loop)
				outTriangulation.Hull.push_back(static_cast<uint8_t>(index));
			return true;
		}

		BlendSpaceWeights CalculateWeights(std::span<const glm::vec2> points, const BlendSpaceTriangulation& triangulation, glm::vec2 point)
		{
			BlendSpaceWeights result;
			if (!std::isfinite(point.x))
				point.x = 0.0f;
			if (!std::isfinite(point.y))
				point.y = 0.0f;
			result.Point = point;
			const auto at = [&](uint8_t index) { return Point2 { points[index].x, points[index].y }; };
			const Point2 p { point.x, point.y };

			// Inside a triangle: its barycentric weights.
			for (const std::array<uint8_t, 3>& triangle : triangulation.Triangles)
			{
				if (triangle[0] >= points.size() || triangle[1] >= points.size() || triangle[2] >= points.size())
					continue;
				const Point2 a = at(triangle[0]);
				const Point2 b = at(triangle[1]);
				const Point2 c = at(triangle[2]);
				const double area = Cross(a, b, c);
				if (!(area > 0.0))
					continue;
				double weights[3] = { Cross(b, c, p) / area, Cross(c, a, p) / area, Cross(a, b, p) / area };
				const double tolerance = 1.0e-6;
				if (weights[0] < -tolerance || weights[1] < -tolerance || weights[2] < -tolerance)
					continue;
				double sum = 0.0;
				for (double& weight : weights)
				{
					weight = std::max(weight, 0.0);
					sum += weight;
				}
				struct IndexWeight
				{
					int16_t Index;
					float Weight;
				};
				std::array<IndexWeight, 3> sorted = { IndexWeight { triangle[0], static_cast<float>(weights[0] / sum) },
					IndexWeight { triangle[1], static_cast<float>(weights[1] / sum) }, IndexWeight { triangle[2], static_cast<float>(weights[2] / sum) } };
				std::stable_sort(sorted.begin(), sorted.end(), [](const IndexWeight& x, const IndexWeight& y) { return x.Weight < y.Weight; });
				if (std::abs(sorted[2].Weight - 1.0f) <= c_SingleSourceEpsilon)
				{
					result.Sources = { sorted[2].Index, -1, -1 };
				}
				else
				{
					// The two smaller weights by their ratio, then the largest.
					result.Sources = { sorted[0].Index, sorted[1].Index, sorted[2].Index };
					result.Weight01 = sorted[1].Weight / (sorted[0].Weight + sorted[1].Weight);
					result.Weight12 = sorted[2].Weight;
				}
				Simplify(result);
				return result;
			}

			// Outside: the closest point of the hull.
			const std::vector<uint8_t>& hull = triangulation.Hull;
			if (hull.empty() || hull[0] >= points.size())
				return result;
			if (hull.size() == 1)
			{
				result.Sources = { hull[0], -1, -1 };
				result.Point = points[hull[0]];
				return result;
			}
			const size_t edgeCount = triangulation.IsHullClosed() ? hull.size() : hull.size() - 1;
			double closestDistance = -1.0;
			for (size_t edge = 0; edge < edgeCount; edge++)
			{
				const uint8_t start = hull[edge];
				const uint8_t end = hull[(edge + 1) % hull.size()];
				if (start >= points.size() || end >= points.size())
					continue;
				const Point2 a = at(start);
				const Point2 b = at(end);
				const double dx = b.X - a.X;
				const double dy = b.Y - a.Y;
				const double lengthSquared = dx * dx + dy * dy;
				const double t = lengthSquared > 0.0 ? std::clamp(((p.X - a.X) * dx + (p.Y - a.Y) * dy) / lengthSquared, 0.0, 1.0) : 0.0;
				const double closestX = a.X + dx * t;
				const double closestY = a.Y + dy * t;
				const double distance = (p.X - closestX) * (p.X - closestX) + (p.Y - closestY) * (p.Y - closestY);
				if (closestDistance < 0.0 || distance < closestDistance)
				{
					closestDistance = distance;
					result.Sources = { start, end, -1 };
					result.Weight01 = static_cast<float>(t);
					result.Weight12 = 0.0f;
					result.Point = glm::vec2(static_cast<float>(closestX), static_cast<float>(closestY));
				}
			}
			Simplify(result);
			return result;
		}

	}

}
