#include "Reference/CornellReference.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace Strata::Tests
{

	namespace
	{

		struct CornellHit
		{
			float Distance = std::numeric_limits<float>::infinity();
			glm::vec3 Normal { 0.0f };
			glm::vec3 Albedo { 0.0f };
			float Emission = 0.0f;
		};

		// The distance along a ray to an axis-aligned box's nearer face from outside (infinity when it misses or starts inside), and
		// that face's normal.
		float IntersectBox(const glm::vec3& origin, const glm::vec3& direction, const glm::vec3& minimum, const glm::vec3& maximum, glm::vec3& normal)
		{
			float enter = -std::numeric_limits<float>::infinity();
			float leave = std::numeric_limits<float>::infinity();
			int axis = 0;
			for (int a = 0; a < 3; a++)
			{
				const float inverse = 1.0f / (std::abs(direction[a]) < 1e-12f ? 1e-12f : direction[a]);
				float t0 = (minimum[a] - origin[a]) * inverse;
				float t1 = (maximum[a] - origin[a]) * inverse;
				if (t0 > t1)
					std::swap(t0, t1);
				if (t0 > enter)
				{
					enter = t0;
					axis = a;
				}
				leave = std::min(leave, t1);
			}
			if (leave < enter || enter <= 1e-5f)
				return std::numeric_limits<float>::infinity();
			normal = glm::vec3(0.0f);
			normal[axis] = direction[axis] > 0.0f ? -1.0f : 1.0f;
			return enter;
		}

		CornellHit TraceCornell(const glm::vec3& origin, const glm::vec3& direction, const CornellProp* prop)
		{
			struct Box
			{
				glm::vec3 Minimum;
				glm::vec3 Maximum;
				glm::vec3 Albedo;
				float Emission;
			};
			const Box boxes[] = {
				{ { -2.95f, -0.2f, -2.95f }, { 2.95f, 0.0f, 2.75f }, c_CornellWhite, 0.0f },
				{ { -2.95f, 5.5f, -2.95f }, { 2.95f, 5.7f, 2.75f }, c_CornellWhite, 0.0f },
				{ { -2.75f, 0.0f, -2.95f }, { 2.75f, 5.5f, -2.75f }, c_CornellWhite, 0.0f },
				{ { -2.95f, 0.0f, -2.95f }, { -2.75f, 5.5f, 2.75f }, c_CornellRed, 0.0f },
				{ { 2.75f, 0.0f, -2.95f }, { 2.95f, 5.5f, 2.75f }, c_CornellGreen, 0.0f },
				{ { -0.65f, 5.2f, -0.525f }, { 0.65f, 5.5f, 0.525f }, glm::vec3(0.0f), c_CornellPanelLuminance },
			};
			CornellHit hit;
			glm::vec3 normal(0.0f);
			for (const Box& box : boxes)
			{
				const float distance = IntersectBox(origin, direction, box.Minimum, box.Maximum, normal);
				if (distance < hit.Distance)
					hit = { distance, normal, box.Albedo, box.Emission };
			}
			if (prop)
			{
				const float distance = IntersectBox(origin, direction, prop->Minimum, prop->Maximum, normal);
				if (distance < hit.Distance)
					hit = { distance, normal, prop->Albedo, 0.0f };
			}
			// The tall box, in its own frame (turned 18 degrees about +y around its center).
			const float cosine = std::cos(glm::radians(18.0f));
			const float sine = std::sin(glm::radians(18.0f));
			const auto toLocal = [&](const glm::vec3& v) { return glm::vec3(cosine * v.x - sine * v.z, v.y, sine * v.x + cosine * v.z); };
			const auto toWorld = [&](const glm::vec3& v) { return glm::vec3(cosine * v.x + sine * v.z, v.y, -sine * v.x + cosine * v.z); };
			const float boxDistance = IntersectBox(toLocal(origin - glm::vec3(-1.05f, 1.6f, -1.0f)), toLocal(direction), glm::vec3(-0.8f, -1.6f, -0.8f),
				glm::vec3(0.8f, 1.6f, 0.8f), normal);
			if (boxDistance < hit.Distance)
				hit = { boxDistance, toWorld(normal), c_CornellWhite, 0.0f };
			const glm::vec3 center(1.15f, 0.9f, -0.3f);
			constexpr float c_Radius = 0.9f;
			const glm::vec3 offset = origin - center;
			const float b = glm::dot(offset, direction);
			const float discriminant = b * b - (glm::dot(offset, offset) - c_Radius * c_Radius);
			if (discriminant > 0.0f)
			{
				const float root = std::sqrt(discriminant);
				const float distance = -b - root > 1e-5f ? -b - root : (-b + root > 1e-5f ? -b + root : std::numeric_limits<float>::infinity());
				if (distance < hit.Distance)
					hit = { distance, (origin + direction * distance - center) / c_Radius, c_CornellWhite, 0.0f };
			}
			return hit;
		}

		float Luminance(const glm::vec3& color)
		{
			return 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
		}

	}

	float TraceCornellReference(const glm::vec3& point, const glm::vec3& normal, uint32_t paths, uint64_t seed, const CornellProp* prop)
	{
		// A 64-bit linear congruential generator (Knuth's MMIX constants); its top 24 bits make the floats.
		uint64_t state = seed * 6364136223846793005ull + 1442695040888963407ull;
		const auto next = [&]()
		{
			state = state * 6364136223846793005ull + 1442695040888963407ull;
			return static_cast<float>((state >> 40) & 0xFFFFFFu) / 16777216.0f;
		};
		double sum = 0.0;
		for (uint32_t path = 0; path < paths; path++)
		{
			glm::vec3 origin = point + normal * 1e-4f;
			glm::vec3 surface = normal;
			glm::vec3 throughput(1.0f);
			for (uint32_t bounce = 0; bounce < 16; bounce++)
			{
				const float u1 = next();
				const float u2 = next();
				const float radius = std::sqrt(u1);
				const float angle = glm::two_pi<float>() * u2;
				const glm::vec3 helper = std::abs(surface.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
				const glm::vec3 tangent = glm::normalize(glm::cross(helper, surface));
				const glm::vec3 bitangent = glm::cross(surface, tangent);
				const glm::vec3 direction = glm::normalize(tangent * (radius * std::cos(angle)) + bitangent * (radius * std::sin(angle))
					+ surface * std::sqrt(std::max(0.0f, 1.0f - u1)));
				const CornellHit hit = TraceCornell(origin, direction, prop);
				if (!std::isfinite(hit.Distance) || glm::dot(hit.Normal, direction) >= 0.0f)
					break;
				if (hit.Emission > 0.0f)
				{
					sum += static_cast<double>(Luminance(throughput) * hit.Emission);
					break;
				}
				origin += direction * hit.Distance + hit.Normal * 1e-4f;
				surface = hit.Normal;
				throughput *= hit.Albedo;
			}
		}
		return static_cast<float>(sum / static_cast<double>(paths));
	}

}
