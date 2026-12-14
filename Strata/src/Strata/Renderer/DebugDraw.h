#pragma once

#include "Strata/Math/AABB.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace Strata
{

	enum class DebugDrawDepth : uint8_t
	{
		Tested = 0, // Hidden behind scene geometry
		OnTop       // Always visible
	};

	// One end of a debug line.
	struct DebugLineVertex
	{
		glm::vec3 Position;
		uint32_t Color; // RGBA8 (red in the lowest byte), sRGB-encoded like any display color
	};
	static_assert(sizeof(DebugLineVertex) == 16, "DebugLineVertex is uploaded as is");

	// Immediate-mode debug shapes in world space: editor gizmos and gameplay debugging fill one during a frame, pass it to
	// SceneRenderer::Render (SceneRenderOptions::DebugShapes) and clear it for the next frame. Shapes are drawn as
	// one-pixel lines over the finished image, with exact display (sRGB-encoded) colors; triangles (Triangle) are filled
	// beneath the lines of their depth mode, blended by their colors' alpha (surfaces such as a navigation mesh). Not
	// thread-safe.
	class DebugDraw
	{
	public:
		void Line(const glm::vec3& from, const glm::vec3& to, const glm::vec4& color, DebugDrawDepth depth = DebugDrawDepth::Tested);
		// A line in a color packed once with PackColor (many lines of one color).
		void Line(const glm::vec3& from, const glm::vec3& to, uint32_t packedColor, DebugDrawDepth depth = DebugDrawDepth::Tested);
		// Axis-aligned box.
		void Box(const AABB& box, const glm::vec4& color, DebugDrawDepth depth = DebugDrawDepth::Tested);
		// Box of the given half extents around the origin of `transform` (which may rotate and scale it).
		void Box(const glm::mat4& transform, const glm::vec3& halfExtents, const glm::vec4& color, DebugDrawDepth depth = DebugDrawDepth::Tested);
		void Circle(const glm::vec3& center, const glm::vec3& normal, float radius, const glm::vec4& color, DebugDrawDepth depth = DebugDrawDepth::Tested,
			uint32_t segments = 32);
		// The part of a circle of `radius` around `center` in the plane normal to `normal`, from `startAngle` to `endAngle`
		// (radians, turning right-handed about the normal from `from`, which is projected into the plane; at most a full
		// turn), in segments of at most a full circle's 1/`segments`. Draws nothing for degenerate axes or an empty span.
		void Arc(const glm::vec3& center, const glm::vec3& normal, const glm::vec3& from, float radius, float startAngle, float endAngle,
			const glm::vec4& color, DebugDrawDepth depth = DebugDrawDepth::Tested, uint32_t segments = 32);
		// Three great circles around the axes.
		void Sphere(const glm::vec3& center, float radius, const glm::vec4& color, DebugDrawDepth depth = DebugDrawDepth::Tested, uint32_t segments = 32);
		// Line with a four-sided arrow head at `to` (a fifth of the length, at most headSize).
		void Arrow(const glm::vec3& from, const glm::vec3& to, const glm::vec4& color, DebugDrawDepth depth = DebugDrawDepth::Tested, float headSize = 0.25f);
		// Cone from the apex along the direction, with a circle at its base and four side lines. halfAngle in radians.
		void Cone(const glm::vec3& apex, const glm::vec3& direction, float length, float halfAngle, const glm::vec4& color,
			DebugDrawDepth depth = DebugDrawDepth::Tested, uint32_t segments = 32);
		// Capsule along the local Y axis of `transform`: two hemispheres of `radius` joined by a cylinder of 2 * halfHeight.
		void Capsule(const glm::mat4& transform, float radius, float halfHeight, const glm::vec4& color, DebugDrawDepth depth = DebugDrawDepth::Tested,
			uint32_t segments = 32);
		// Frustum of a view-projection (Strata clip space: reversed-Z, the near plane at depth 1). The projection must have
		// a finite far plane; returns false (drawing nothing) for degenerate or infinite ones.
		bool Frustum(const glm::mat4& viewProjection, const glm::vec4& color, DebugDrawDepth depth = DebugDrawDepth::Tested);
		// A filled triangle, seen from both sides; its color's alpha blends it over the image. Non-finite corners draw nothing.
		void Triangle(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, const glm::vec4& color, DebugDrawDepth depth = DebugDrawDepth::Tested);
		// The same in a color packed once with PackColor (many triangles of one color).
		void Triangle(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, uint32_t packedColor, DebugDrawDepth depth = DebugDrawDepth::Tested);

		void Clear();
		bool IsEmpty() const;
		// Line list (vertex pairs) of one depth mode.
		std::span<const DebugLineVertex> GetLines(DebugDrawDepth depth) const { return m_Lines[static_cast<size_t>(depth)]; }
		size_t GetLineCount() const;
		// Triangle list (vertex triples) of one depth mode.
		std::span<const DebugLineVertex> GetTriangles(DebugDrawDepth depth) const { return m_Triangles[static_cast<size_t>(depth)]; }
		size_t GetTriangleCount() const;

		// RGBA8 with red in the lowest byte; components are clamped to [0, 1] and non-finite ones become 0.
		static uint32_t PackColor(const glm::vec4& color);
	private:
		void AddLine(const glm::vec3& from, const glm::vec3& to, uint32_t color, DebugDrawDepth depth);
		// A full circle; its points come from tables of unit circles (no sine or cosine per segment).
		void AddCircle(const glm::vec3& center, const glm::vec3& axisU, const glm::vec3& axisV, float radius, uint32_t color, DebugDrawDepth depth,
			uint32_t segments);
	private:
		std::array<std::vector<DebugLineVertex>, 2> m_Lines;
		std::array<std::vector<DebugLineVertex>, 2> m_Triangles;
	};

}
