#pragma once

#include <glm/glm.hpp>

#include <cstdint>

namespace Strata::Tests
{

	// The owner's Cornell box's panel and colors (BuildCornellBox).
	constexpr float c_CornellPanelLuminance = 5000.0f;
	const glm::vec3 c_CornellWhite(0.73f, 0.71f, 0.68f);
	const glm::vec3 c_CornellRed(0.63f, 0.065f, 0.05f);
	const glm::vec3 c_CornellGreen(0.14f, 0.45f, 0.091f);

	// A box added to the room (axis-aligned, Lambertian): the closed room's prop.
	struct CornellProp
	{
		glm::vec3 Minimum { 0.0f };
		glm::vec3 Maximum { 0.0f };
		glm::vec3 Albedo { 0.0f };
	};

	// A reference for the owner's Cornell box (BuildCornellBox's geometry, change both): the luminance a white Lambertian surface
	// shows at a point, E / pi, with every bounce, by path tracing the analytic scene (its boxes, the tall box turned 18
	// degrees, the sphere, and a prop when given; faces hit from behind absorb). Cosine-weighted paths of up to 16 bounces from a fixed seed: 20,000
	// paths hold a point within about 2%.
	float TraceCornellReference(const glm::vec3& point, const glm::vec3& normal, uint32_t paths, uint64_t seed, const CornellProp* prop = nullptr);

}
