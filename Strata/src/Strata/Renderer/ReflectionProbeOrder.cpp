#include "stpch.h"
#include "Strata/Renderer/ReflectionProbeOrder.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace Strata::ReflectionProbeOrder
{

	bool IsStronger(const Rank& a, const Rank& b)
	{
		if (a.Priority != b.Priority)
			return a.Priority > b.Priority;
		if (a.Volume != b.Volume)
			return a.Volume < b.Volume;
		return a.Entity < b.Entity;
	}

	namespace
	{

		// The distance the keeping order compares: a held probe's less its margin.
		double GetKeepDistance(const Rank& rank)
		{
			if (!rank.Held)
				return rank.Distance;
			return std::max(rank.Distance - std::max(c_KeepMarginMeters, c_KeepMarginShare * rank.Distance), 0.0);
		}

	}

	bool IsKeptBefore(const Rank& a, const Rank& b)
	{
		// Boxes holding the camera (at distance 0) come first, then the nearer ones.
		const bool aInside = a.Distance <= 0.0;
		const bool bInside = b.Distance <= 0.0;
		if (aInside != bInside)
			return aInside;
		const double aDistance = GetKeepDistance(a);
		const double bDistance = GetKeepDistance(b);
		if (aDistance != bDistance)
			return aDistance < bDistance;
		return IsStronger(a, b);
	}

	double DistanceToBox(const glm::dvec3& point, const glm::dvec3& center, const glm::vec3 (&axes)[3], const glm::vec3& extents)
	{
		const glm::dvec3 offset = point - center;
		double squared = 0.0;
		for (int axis = 0; axis < 3; axis++)
		{
			const double along = std::abs(glm::dot(offset, glm::dvec3(axes[axis])));
			const double outside = std::max(along - static_cast<double>(extents[axis]), 0.0);
			squared += outside * outside;
		}
		return std::sqrt(squared);
	}

	std::vector<uint32_t> Select(std::span<const Rank> ranks, uint32_t slots)
	{
		std::vector<uint32_t> indices(ranks.size());
		std::iota(indices.begin(), indices.end(), 0u);
		if (indices.size() > slots)
		{
			std::nth_element(indices.begin(), indices.begin() + slots, indices.end(),
				[&ranks](uint32_t a, uint32_t b) { return IsKeptBefore(ranks[a], ranks[b]); });
			indices.resize(slots);
		}
		std::sort(indices.begin(), indices.end(), [&ranks](uint32_t a, uint32_t b) { return IsStronger(ranks[a], ranks[b]); });
		return indices;
	}

}
