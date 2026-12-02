// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Blend2D.cpp (the weights:
// CalculateBlendSpaceWeights). The triangulation is Strata's own (Esoterica's tools use delabella, which is not ported).
#pragma once

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	// A 2D blend space's points triangulated once, when its graph is compiled: Delaunay triangles by Bowyer-Watson (with the
	// thin triangles along the hull that its super triangle can hide added back, so the triangles always cover the convex
	// hull) and the hull, along which points outside the triangles are projected.
	//
	// Triangles are counter-clockwise triples of point indices. Hull lists point indices counter-clockwise around the
	// triangles, points on its edges included, as a closed polygon (the last point joins the first). Points on one line make
	// no triangles: Hull is then the points in order along the line, an open polyline, and a single point is a Hull of one.
	struct BlendSpaceTriangulation
	{
		static constexpr uint32_t c_MaxPoints = 32;

		std::vector<std::array<uint8_t, 3>> Triangles;
		std::vector<uint8_t> Hull;

		bool IsHullClosed() const { return !Triangles.empty(); }
	};

	// What a point of a blend space blends (Esoterica's BlendSpaceResult): up to three sources, blended as two chained
	// blends: Sources[0] towards Sources[1] by Weight01, that result towards Sources[2] by Weight12 (-1: no such source).
	// Point is where the weights are for: the point itself, or its projection onto the hull when it lies outside.
	struct BlendSpaceWeights
	{
		std::array<int16_t, 3> Sources = { -1, -1, -1 };
		float Weight01 = 0.0f;
		float Weight12 = 0.0f;
		glm::vec2 Point = glm::vec2(0.0f);

		// Each source's share of the result (they sum to 1), written into `outWeights` (one per point, zeroed first).
		void GetSourceWeights(std::span<float> outWeights) const;
	};

	namespace BlendSpace2D
	{

		// Triangulates 1 to c_MaxPoints points. Refused (false, with the reason) for no points, too many, coordinates that are
		// not finite, two points at one place (within 1e-5 of the points' extent) and points the triangulation cannot place
		// (one too close to a line through others to make a triangle with them).
		bool Triangulate(std::span<const glm::vec2> points, BlendSpaceTriangulation& outTriangulation, std::string& outError);

		// The sources and weights a point blends: the barycentric weights of the triangle holding it (one source when a weight
		// is within 1e-4 of 1), or for a point outside every triangle the two ends of the hull edge closest to it, weighted by
		// where its projection falls. Coordinates that are not finite count as 0. `points` and `triangulation` are the ones
		// Triangulate succeeded on.
		BlendSpaceWeights CalculateWeights(std::span<const glm::vec2> points, const BlendSpaceTriangulation& triangulation, glm::vec2 point);

	}

}
