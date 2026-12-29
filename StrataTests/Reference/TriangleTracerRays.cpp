#include "Renderer/TriangleTracer.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

// The tracer's rays: what takes its time. Compiled optimized in every configuration (StrataTests/Reference/CMakeLists.txt).
namespace Strata::Tests
{

	namespace
	{

		constexpr uint32_t c_LeafTriangles = 4;
		constexpr uint32_t c_MaxDepth = 48;
		// How far a path's next ray starts off the surface it leaves, along its normal (meters): above float's spacing of the
		// test scenes' coordinates (within 100 m: under 1e-5) and far below their thinnest gap (a centimeter).
		constexpr float c_SurfaceOffset = 2e-4f;

		// A 64-bit linear congruential generator (Knuth's MMIX constants); its top 24 bits make the floats, as
		// TraceCornellReference's.
		class PathRandom
		{
		public:
			explicit PathRandom(uint64_t seed)
				: m_State(seed * 6364136223846793005ull + 1442695040888963407ull)
			{
			}

			float Next()
			{
				m_State = m_State * 6364136223846793005ull + 1442695040888963407ull;
				return static_cast<float>((m_State >> 40) & 0xFFFFFFu) / 16777216.0f;
			}

		private:
			uint64_t m_State;
		};

		// A cosine-weighted direction around the unit `normal`.
		glm::vec3 SampleCosine(const glm::vec3& normal, PathRandom& random)
		{
			const float u1 = random.Next();
			const float u2 = random.Next();
			const float radius = std::sqrt(u1);
			const float angle = glm::two_pi<float>() * u2;
			const glm::vec3 helper = std::abs(normal.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
			const glm::vec3 tangent = glm::normalize(glm::cross(helper, normal));
			const glm::vec3 bitangent = glm::cross(normal, tangent);
			return glm::normalize(tangent * (radius * std::cos(angle)) + bitangent * (radius * std::sin(angle)) + normal * std::sqrt(std::max(0.0f, 1.0f - u1)));
		}

		// The distance along a ray to where it enters a box (0 from inside), or infinity when it misses it within `maximum`.
		float EnterBox(const glm::vec3& origin, const glm::vec3& inverse, const glm::vec3& minimum, const glm::vec3& maximum, float limit)
		{
			const glm::vec3 first = (minimum - origin) * inverse;
			const glm::vec3 second = (maximum - origin) * inverse;
			const glm::vec3 nearer = glm::min(first, second);
			const glm::vec3 farther = glm::max(first, second);
			const float enter = std::max({ nearer.x, nearer.y, nearer.z, 0.0f });
			const float leave = std::min({ farther.x, farther.y, farther.z, limit });
			return enter <= leave ? enter : std::numeric_limits<float>::infinity();
		}

		float Luminance(const glm::vec3& color)
		{
			return 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
		}

	}

	void TriangleTracer::BuildHierarchy()
	{
		m_Nodes.clear();
		m_Nodes.reserve(2 * m_Triangles.size() / c_LeafTriangles + 2);
		m_Nodes.emplace_back();
		BuildNode(0, 0, static_cast<uint32_t>(m_Triangles.size()), 0);
	}

	void TriangleTracer::BuildNode(uint32_t node, uint32_t first, uint32_t count, uint32_t depth)
	{
		glm::vec3 minimum(std::numeric_limits<float>::max());
		glm::vec3 maximum(-std::numeric_limits<float>::max());
		glm::vec3 centerMinimum(std::numeric_limits<float>::max());
		glm::vec3 centerMaximum(-std::numeric_limits<float>::max());
		for (uint32_t index = first; index < first + count; index++)
		{
			const Triangle& triangle = m_Triangles[index];
			const glm::vec3 b = triangle.A + triangle.EdgeB;
			const glm::vec3 c = triangle.A + triangle.EdgeC;
			minimum = glm::min(minimum, glm::min(triangle.A, glm::min(b, c)));
			maximum = glm::max(maximum, glm::max(triangle.A, glm::max(b, c)));
			const glm::vec3 center = (triangle.A + b + c) / 3.0f;
			centerMinimum = glm::min(centerMinimum, center);
			centerMaximum = glm::max(centerMaximum, center);
		}
		m_Nodes[node].Minimum = minimum;
		m_Nodes[node].Maximum = maximum;
		const glm::vec3 extent = centerMaximum - centerMinimum;
		if (count <= c_LeafTriangles || depth >= c_MaxDepth || !(std::max({ extent.x, extent.y, extent.z }) > 0.0f))
		{
			m_Nodes[node].First = first;
			m_Nodes[node].Count = count;
			return;
		}
		// Split at the median of the triangles' centers along the widest axis of the centers.
		const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0 : (extent.y >= extent.z ? 1 : 2);
		const uint32_t half = count / 2;
		const auto centerOf = [axis](const Triangle& triangle) { return 3.0f * triangle.A[axis] + triangle.EdgeB[axis] + triangle.EdgeC[axis]; };
		std::nth_element(m_Triangles.begin() + first, m_Triangles.begin() + first + half, m_Triangles.begin() + first + count,
			[&](const Triangle& a, const Triangle& b) { return centerOf(a) < centerOf(b); });
		const uint32_t children = static_cast<uint32_t>(m_Nodes.size());
		m_Nodes.emplace_back();
		m_Nodes.emplace_back();
		m_Nodes[node].First = children;
		m_Nodes[node].Count = 0;
		BuildNode(children, first, half, depth + 1);
		BuildNode(children + 1, first + half, count - half, depth + 1);
	}

	std::optional<TraceHit> TriangleTracer::Intersect(const glm::vec3& origin, const glm::vec3& direction, float minimum, float maximum) const
	{
		const glm::vec3 inverse(1.0f / (direction.x != 0.0f ? direction.x : 1e-30f), 1.0f / (direction.y != 0.0f ? direction.y : 1e-30f),
			1.0f / (direction.z != 0.0f ? direction.z : 1e-30f));
		float nearest = maximum;
		const Triangle* hit = nullptr;
		uint32_t stack[2 * c_MaxDepth + 2];
		uint32_t depth = 0;
		stack[depth++] = 0;
		while (depth > 0)
		{
			const Node& node = m_Nodes[stack[--depth]];
			if (!std::isfinite(EnterBox(origin, inverse, node.Minimum, node.Maximum, nearest)))
				continue;
			if (node.Count == 0)
			{
				stack[depth++] = node.First;
				stack[depth++] = node.First + 1;
				continue;
			}
			for (uint32_t index = node.First; index < node.First + node.Count; index++)
			{
				// Moller and Trumbore's ray-triangle test, both sides.
				const Triangle& triangle = m_Triangles[index];
				const glm::vec3 p = glm::cross(direction, triangle.EdgeC);
				const float determinant = glm::dot(triangle.EdgeB, p);
				if (std::abs(determinant) < 1e-12f)
					continue;
				const float inverseDeterminant = 1.0f / determinant;
				const glm::vec3 offset = origin - triangle.A;
				const float u = glm::dot(offset, p) * inverseDeterminant;
				if (u < 0.0f || u > 1.0f)
					continue;
				const glm::vec3 q = glm::cross(offset, triangle.EdgeB);
				const float v = glm::dot(direction, q) * inverseDeterminant;
				if (v < 0.0f || u + v > 1.0f)
					continue;
				const float distance = glm::dot(triangle.EdgeC, q) * inverseDeterminant;
				if (distance > minimum && distance < nearest)
				{
					nearest = distance;
					hit = &triangle;
				}
			}
		}
		if (!hit)
			return std::nullopt;
		const Material& material = m_Materials[hit->Material];
		TraceHit result;
		result.Distance = nearest;
		result.FrontFace = glm::dot(hit->Normal, direction) < 0.0f;
		result.Normal = result.FrontFace ? hit->Normal : -hit->Normal;
		result.Albedo = material.Albedo;
		result.Emission = material.Emission;
		if (!result.FrontFace && !material.DoubleSided)
		{
			// A face met from behind absorbs, and sends nothing.
			result.Albedo = glm::vec3(0.0f);
			result.Emission = glm::vec3(0.0f);
		}
		return result;
	}

	bool TriangleTracer::IsOccluded(const glm::vec3& origin, const glm::vec3& direction) const
	{
		return Intersect(origin, direction).has_value();
	}

	glm::vec3 TriangleTracer::GetSky(const glm::vec3& direction) const
	{
		if (m_Sky == SkyKind::Constant)
			return m_SkyColor;
		// IBL/ProceduralSky.comp's gradient (without the sun's disk): the horizon's haze gives way to the zenith within about 15
		// degrees, and below the horizon the ground takes over within a few.
		const float height = std::clamp(direction.y, -1.0f, 1.0f);
		if (height >= 0.0f)
			return glm::mix(m_Horizon, m_Zenith, 1.0f - std::pow(1.0f - height, 8.0f));
		return glm::mix(m_Horizon, m_Ground, 1.0f - std::pow(1.0f + height, 16.0f));
	}

	glm::vec3 TriangleTracer::Trace(const TracePoint& point, uint32_t bounces, uint32_t paths, uint64_t seed) const
	{
		PathRandom random(seed);
		const glm::vec3 normal = glm::normalize(point.Normal);
		const bool sun = Luminance(m_SunIlluminance) > 0.0f;
		const glm::vec3 towardSun = -m_SunDirection;
		glm::dvec3 sum(0.0);
		for (uint32_t path = 0; path < paths; path++)
		{
			glm::vec3 origin = point.Point + normal * c_SurfaceOffset;
			glm::vec3 surface = normal;
			glm::vec3 throughput(1.0f);
			for (uint32_t bounce = 0; bounce < bounces; bounce++)
			{
				const glm::vec3 direction = SampleCosine(surface, random);
				const std::optional<TraceHit> hit = Intersect(origin, direction);
				if (!hit)
				{
					sum += glm::dvec3(throughput * GetSky(direction));
					break;
				}
				const glm::vec3 position = origin + direction * hit->Distance + hit->Normal * c_SurfaceOffset;
				// What the surface sends back toward the path: its emission and the sun's light it reflects (next event).
				glm::vec3 radiance = hit->Emission;
				if (sun)
				{
					const float cosine = glm::dot(hit->Normal, towardSun);
					if (cosine > 0.0f && !IsOccluded(position, towardSun))
						radiance += hit->Albedo * m_SunIlluminance * (cosine / glm::pi<float>());
				}
				sum += glm::dvec3(throughput * radiance);
				throughput *= hit->Albedo;
				if (!(std::max({ throughput.r, throughput.g, throughput.b }) > 1e-5f))
					break;
				origin = position;
				surface = hit->Normal;
			}
		}
		return glm::vec3(sum / static_cast<double>(std::max(paths, 1u)));
	}

	bool TriangleTracer::IsSunlit(const TracePoint& point) const
	{
		const glm::vec3 towardSun = -m_SunDirection;
		const glm::vec3 normal = glm::normalize(point.Normal);
		if (!(Luminance(m_SunIlluminance) > 0.0f) || glm::dot(normal, towardSun) <= 0.0f)
			return false;
		return !IsOccluded(point.Point + normal * c_SurfaceOffset, towardSun);
	}

	std::optional<TraceHit> TriangleTracer::FindSurface(const TracePoint& point, float tolerance) const
	{
		const glm::vec3 normal = glm::normalize(point.Normal);
		std::optional<TraceHit> hit = Intersect(point.Point + normal * tolerance, -normal, 1e-6f, 2.0f * tolerance);
		if (!hit || !hit->FrontFace)
			return std::nullopt;
		return hit;
	}

}
