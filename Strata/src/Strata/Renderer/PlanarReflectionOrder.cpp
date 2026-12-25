#include "stpch.h"
#include "Strata/Renderer/PlanarReflectionOrder.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>

namespace Strata::PlanarReflectionOrder
{

	namespace
	{

		constexpr float c_MinimumArea = 1e-8f; // Square meters of a quarter of the rectangle

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		// The nearest point of the parallelogram to a point relative to its center, as the distance. Exact for a rectangle; for a
		// sheared one an upper bound (the point its coordinates clamp to).
		double GetNearestDistance(const Plane& plane, const glm::dvec3& relative)
		{
			const glm::dvec3 halfX(plane.HalfX);
			const glm::dvec3 halfZ(plane.HalfZ);
			const double xx = glm::dot(halfX, halfX);
			const double zz = glm::dot(halfZ, halfZ);
			const double xz = glm::dot(halfX, halfZ);
			const double determinant = xx * zz - xz * xz;
			const double x = glm::dot(relative, halfX);
			const double z = glm::dot(relative, halfZ);
			const double u = determinant > 0.0 ? std::clamp((x * zz - z * xz) / determinant, -1.0, 1.0) : 0.0;
			const double v = determinant > 0.0 ? std::clamp((z * xx - x * xz) / determinant, -1.0, 1.0) : 0.0;
			return glm::length(relative - halfX * u - halfZ * v);
		}

		// A convex polygon in clip space. Each of the six planes it is clipped to adds a corner to the rectangle's four at most.
		struct ClipPolygon
		{
			std::array<glm::dvec4, 10> Corners = {};
			size_t Count = 0;

			void Add(const glm::dvec4& corner)
			{
				// Twice a plane's crossings are two: more come only of rounding, where they lie on corners already taken.
				if (Count < Corners.size())
					Corners[Count++] = corner;
			}
		};

		// The share of the screen the polygon covers, clipped to the view (Sutherland-Hodgman); `outWhole`: nothing was cut off.
		double GetCoverage(ClipPolygon polygon, bool& outWhole)
		{
			// In front of the camera, right of the left edge, left of the right one, above the bottom, below the top, beyond the near
			// plane (reversed-Z: z <= w).
			constexpr std::array<glm::dvec4, 6> c_Planes = { glm::dvec4(0.0, 0.0, 0.0, 1.0), glm::dvec4(1.0, 0.0, 0.0, 1.0), glm::dvec4(-1.0, 0.0, 0.0, 1.0),
				glm::dvec4(0.0, 1.0, 0.0, 1.0), glm::dvec4(0.0, -1.0, 0.0, 1.0), glm::dvec4(0.0, 0.0, -1.0, 1.0) };
			outWhole = true;
			for (size_t index = 0; index < c_Planes.size(); index++)
			{
				// Strictly in front of the camera: the division below needs w > 0.
				const double bias = index == 0 ? -1e-9 : 0.0;
				ClipPolygon clipped;
				for (size_t corner = 0; corner < polygon.Count; corner++)
				{
					const glm::dvec4& from = polygon.Corners[corner];
					const glm::dvec4& to = polygon.Corners[(corner + 1) % polygon.Count];
					const double fromDistance = glm::dot(c_Planes[index], from) + bias;
					const double toDistance = glm::dot(c_Planes[index], to) + bias;
					if (fromDistance >= 0.0)
						clipped.Add(from);
					else
						outWhole = false;
					if ((fromDistance >= 0.0) != (toDistance >= 0.0))
						clipped.Add(from + (to - from) * (fromDistance / (fromDistance - toDistance)));
				}
				polygon = clipped;
				if (polygon.Count < 3)
					return 0.0;
			}
			double area = 0.0;
			for (size_t corner = 0; corner < polygon.Count; corner++)
			{
				const glm::dvec4& from = polygon.Corners[corner];
				const glm::dvec4& to = polygon.Corners[(corner + 1) % polygon.Count];
				area += from.x / from.w * (to.y / to.w) - to.x / to.w * (from.y / from.w);
			}
			// Twice the polygon's area, of a screen of 2 x 2.
			return std::clamp(std::abs(area) / 8.0, 0.0, 1.0);
		}

	}

	std::string_view StateToString(State state)
	{
		switch (state)
		{
			case State::Drawn:        return "Drawn";
			case State::Preparing:    return "Preparing";
			case State::BehindMirror: return "BehindMirror";
			case State::OutsideView:  return "OutsideView";
			case State::TooSmall:     return "TooSmall";
			case State::TooFar:       return "TooFar";
			case State::OverLimit:    return "OverLimit";
			case State::NoArea:       return "NoArea";
			case State::Unsupported:  return "Unsupported";
		}
		return "Unknown";
	}

	bool MakePlane(const glm::mat4& world, const glm::vec2& size, Plane& outPlane)
	{
		Plane plane;
		plane.Center = glm::dvec3(world[3]);
		plane.HalfX = glm::vec3(world[0]) * (size.x * 0.5f);
		plane.HalfZ = glm::vec3(world[2]) * (size.y * 0.5f);
		const glm::vec3 normal = glm::cross(plane.HalfZ, plane.HalfX);
		const float area = glm::length(normal);
		if (!IsFinite(glm::vec3(world[3])) || !IsFinite(normal) || !std::isfinite(area) || size.x <= 0.0f || size.y <= 0.0f || area < c_MinimumArea)
			return false;
		// It mirrors on the side of the entity's +Y, also where a negative scale turned the axes' handedness.
		plane.Normal = normal / area;
		if (glm::dot(plane.Normal, glm::vec3(world[1])) < 0.0f)
			plane.Normal = -plane.Normal;
		outPlane = plane;
		return true;
	}

	double GetDistance(const Plane& plane, const glm::dvec3& point)
	{
		return glm::dot(glm::dvec3(plane.Normal), point - plane.Center);
	}

	Visibility Evaluate(const Plane& plane, const View& view, float maxDistance, bool held)
	{
		Visibility result;
		const glm::dvec3 relative = view.Position - plane.Center;
		result.Distance = GetNearestDistance(plane, relative);
		// Behind the plane, or so near to it that the mirrored camera is this one. An orthographic camera stands nowhere: it looks at
		// the front or the back.
		const glm::dvec3 forward = -glm::dvec3(view.RelativeView[0][2], view.RelativeView[1][2], view.RelativeView[2][2]);
		const bool behind = view.Orthographic ? glm::dot(forward, glm::dvec3(plane.Normal)) > -1e-6 : GetDistance(plane, view.Position) <= GetClipOffset(plane);
		if (behind)
		{
			result.Result = State::BehindMirror;
			return result;
		}

		const glm::dmat4 viewProjection = glm::dmat4(view.Projection) * glm::dmat4(view.RelativeView);
		ClipPolygon corners;
		for (const glm::dvec2 corner : { glm::dvec2(-1.0, -1.0), glm::dvec2(1.0, -1.0), glm::dvec2(1.0, 1.0), glm::dvec2(-1.0, 1.0) })
			corners.Add(viewProjection * glm::dvec4(glm::dvec3(plane.HalfX) * corner.x + glm::dvec3(plane.HalfZ) * corner.y - relative, 1.0));
		result.Coverage = static_cast<float>(GetCoverage(corners, result.Whole));
		if (result.Coverage <= 0.0f)
		{
			result.Result = State::OutsideView;
			return result;
		}
		// A MaxDistance of 0 or less (or not a number) shows the plane from nowhere, an infinite one from everywhere.
		if (maxDistance == std::numeric_limits<float>::infinity())
			result.Fade = 1.0f;
		else
			result.Fade = maxDistance > 0.0f ? static_cast<float>(std::clamp((maxDistance - result.Distance) / (maxDistance * (1.0 - c_FadeStart)), 0.0, 1.0)) : 0.0f;
		if (result.Fade <= 0.0f)
			result.Result = State::TooFar;
		else if (result.Coverage < (held ? c_MinimumCoverage * 0.5f : c_MinimumCoverage))
			result.Result = State::TooSmall;
		else
			result.Result = State::Drawn;
		return result;
	}

	void Select(std::span<const Rank> ranks, uint32_t limit, std::vector<uint32_t>& outSelected)
	{
		outSelected.resize(ranks.size());
		std::iota(outSelected.begin(), outSelected.end(), 0u);
		std::sort(outSelected.begin(), outSelected.end(), [&ranks](uint32_t a, uint32_t b)
		{
			const Rank& first = ranks[a];
			const Rank& second = ranks[b];
			if (first.Priority != second.Priority)
				return first.Priority > second.Priority;
			const float firstCoverage = first.Coverage * (first.Held ? c_KeepFactor : 1.0f);
			const float secondCoverage = second.Coverage * (second.Held ? c_KeepFactor : 1.0f);
			if (firstCoverage != secondCoverage)
				return firstCoverage > secondCoverage;
			return first.Entity < second.Entity;
		});
		if (outSelected.size() > limit)
			outSelected.resize(limit);
	}

	MirroredCamera MirrorCamera(const Plane& plane, const glm::mat4& view, const glm::mat4& projection, const glm::dvec3& position)
	{
		const glm::dvec3 normal = glm::normalize(glm::dvec3(plane.Normal));
		// The reflection about the plane's direction: I - 2 n n^T.
		const glm::dmat3 reflection = glm::dmat3(1.0) - 2.0 * glm::outerProduct(normal, normal);
		// The flip of the picture, which makes the reflected camera's axes right-handed again.
		const glm::dmat3 flip = glm::dmat3(glm::dvec3(-1.0, 0.0, 0.0), glm::dvec3(0.0, 1.0, 0.0), glm::dvec3(0.0, 0.0, 1.0));
		const glm::dmat3 rotation = flip * glm::dmat3(glm::mat3(view)) * reflection;
		const glm::dvec3 mirrored = position - 2.0 * glm::dot(normal, position - plane.Center) * normal;

		MirroredCamera camera;
		camera.Position = glm::vec3(mirrored);
		camera.View = glm::mat4(glm::dmat4(rotation) * glm::translate(glm::dmat4(1.0), -glm::dvec3(camera.Position)));
		// The picture flipped back in clip space: only an off-center projection changes by it.
		const glm::mat4 clipFlip = glm::scale(glm::mat4(1.0f), glm::vec3(-1.0f, 1.0f, 1.0f));
		camera.Projection = clipFlip * projection * clipFlip;
		return camera;
	}

	double GetClipOffset(const Plane& plane)
	{
		const glm::dvec3 reach = glm::abs(plane.Center) + glm::dvec3(glm::abs(plane.HalfX) + glm::abs(plane.HalfZ));
		const double largest = std::max({ reach.x, reach.y, reach.z });
		return 0.001 + 2.0 * largest * static_cast<double>(std::numeric_limits<float>::epsilon());
	}

	glm::uvec2 GetViewSize(const glm::uvec2& viewport, float scale)
	{
		constexpr float c_MinimumSize = 16.0f;
		const float used = std::isfinite(scale) ? std::clamp(scale, 0.0f, 1.0f) : 1.0f;
		const glm::vec2 full = glm::max(glm::vec2(viewport), glm::vec2(1.0f));
		return glm::uvec2(glm::clamp(glm::ceil(full * used), glm::min(glm::vec2(c_MinimumSize), full), full));
	}

}
