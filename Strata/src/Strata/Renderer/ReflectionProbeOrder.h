#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace Strata
{

	// Which reflection probes in view a renderer keeps, and in which order it shades with them (SceneRendererReflectionProbes.cpp,
	// DeveloperGuide "Reflections"). Two orders:
	// - shading: where boxes overlap the first two in the list blend, the stronger first: the higher Priority, then the smaller
	//   box (the more specific place), then the entity;
	// - keeping: when more probes are in view than the renderer has slots, the boxes that contain the camera are kept first,
	//   then the nearest boxes (those kept before counting as a little nearer), then by the shading order. In a building of
	//   fitted rooms the room the viewer stands in, and those around it, keep their probes; by priority alone the viewer's room
	//   could drop out and jump to the sky's light.
	// With no more probes in view than slots every one is kept and the list is in the shading order alone, as before the
	// keeping order existed, so such a view's image is unchanged.
	namespace ReflectionProbeOrder
	{

		// A probe in view, as the orders see it.
		struct Rank
		{
			int32_t Priority = 0;
			double Volume = 0.0;   // Of its box (the product of its half extents)
			uint32_t Entity = 0;
			double Distance = 0.0; // From the camera to its box (0 inside it)
			bool Held = false;     // The renderer holds a cube slot for its capture (it was kept before)
		};

		// Hysteresis of the keeping order: a probe the renderer holds a slot for counts as nearer by the larger of these, so the
		// 16th and 17th nearest do not trade places (a conversion, the sky's light meanwhile) at every step of the camera.
		constexpr double c_KeepMarginMeters = 2.0;
		constexpr double c_KeepMarginShare = 0.25; // Of its distance

		// Shading order: whether `a` blends over `b`.
		bool IsStronger(const Rank& a, const Rank& b);
		// Keeping order: whether `a` is kept before `b` under the cap (containing the camera, nearer with the hysteresis of held
		// probes, then IsStronger).
		bool IsKeptBefore(const Rank& a, const Rank& b);

		// Meters from `point` to a box (`center`, unit `axes`, half `extents` along them); 0 inside or on it.
		double DistanceToBox(const glm::dvec3& point, const glm::dvec3& center, const glm::vec3 (&axes)[3], const glm::vec3& extents);

		// The indices of the ranks kept (at most `slots`, by IsKeptBefore), in the shading order.
		std::vector<uint32_t> Select(std::span<const Rank> ranks, uint32_t slots);

	}

}
