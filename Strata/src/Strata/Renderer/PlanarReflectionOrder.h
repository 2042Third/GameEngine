#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace Strata
{

	// What a planar reflection (PlanarReflectionComponent) is as geometry, the camera that sees its reflection, and which of a
	// scene's planes a renderer draws (SceneRendererPlanarReflections.cpp; DeveloperGuide "Planar reflections"). Each drawn plane
	// draws the scene once more, so the planes that show are few: the most important of those in view.
	//
	// World positions are in double: a plane 10 km from the origin mirrors to the millimeter.
	namespace PlanarReflectionOrder
	{

		// A flat rectangle that mirrors on the side its normal points to.
		struct Plane
		{
			glm::dvec3 Center = glm::dvec3(0.0);
			glm::vec3 HalfX = glm::vec3(0.5f, 0.0f, 0.0f); // From the center to the middle of an edge
			glm::vec3 HalfZ = glm::vec3(0.0f, 0.0f, 0.5f);
			glm::vec3 Normal = glm::vec3(0.0f, 1.0f, 0.0f); // Unit length
		};

		// Why a plane is drawn or not, for the Inspector and the statistics.
		enum class State : uint8_t
		{
			Drawn,
			Preparing,    // Would be drawn; its view's pipelines are still being compiled
			BehindMirror, // The camera is behind the plane, or in it
			OutsideView,  // No part of the rectangle is on screen
			TooSmall,     // It covers less than c_MinimumCoverage of the screen
			TooFar,       // Its nearest point is beyond the component's MaxDistance
			OverLimit,    // More important planes took the renderer's places (SceneRendererSpecification::MaxPlanarReflections)
			NoArea,       // Its size or the entity's scale is zero, or not finite
			Unsupported   // The device has no clip distances: what lies behind the mirror would show in it
		};
		constexpr uint32_t c_StateCount = 9;
		// "Drawn", "BehindMirror"...
		std::string_view StateToString(State state);

		// The view a plane is judged from: the camera's matrices, the view's rotation only (camera-relative).
		struct View
		{
			glm::dvec3 Position = glm::dvec3(0.0);
			glm::mat4 RelativeView = glm::mat4(1.0f);
			glm::mat4 Projection = glm::mat4(1.0f);
			bool Orthographic = false;
		};

		struct Visibility
		{
			State Result = State::OutsideView;
			float Coverage = 0.0f; // Share of the screen the visible part of the rectangle covers (0 to 1)
			float Fade = 0.0f;     // 1 up to c_FadeStart of MaxDistance, falling to 0 at it
			double Distance = 0.0; // From the camera to the rectangle's nearest point, in meters
			bool Whole = false;    // The screen's edges cut nothing off the rectangle
		};

		// Below this share of the screen (20 x 100 pixels at 1920x1080) a plane is not worth another view of the scene. One that is
		// drawn stays until it covers half as much, so that a plane at the limit does not come and go.
		constexpr float c_MinimumCoverage = 0.001f;
		constexpr float c_FadeStart = 0.8f;
		// A drawn plane counts as covering this much more against planes that are not, so that two of equal size do not trade places
		// at every step of the camera (each trade is a camera cut of the view that draws them).
		constexpr float c_KeepFactor = 1.25f;

		// The rectangle of a component of `size` meters (its local X and Z; it mirrors on its +Y side) with the entity's world
		// matrix. False where it has no area or is not finite.
		bool MakePlane(const glm::mat4& world, const glm::vec2& size, Plane& outPlane);

		// Signed distance of a point from the plane, positive on the mirroring side.
		double GetDistance(const Plane& plane, const glm::dvec3& point);

		// `held`: the renderer drew the plane in its latest frame.
		Visibility Evaluate(const Plane& plane, const View& view, float maxDistance, bool held);

		// A plane that passed Evaluate (Drawn), for the choice under the limit.
		struct Rank
		{
			int32_t Priority = 0;
			float Coverage = 0.0f;
			uint32_t Entity = 0;
			bool Held = false;
		};

		// Replaces `outSelected` by the indices of the planes drawn: at most `limit`, the higher Priority first, then the larger on
		// screen (drawn ones by c_KeepFactor), then the entity.
		void Select(std::span<const Rank> ranks, uint32_t limit, std::vector<uint32_t>& outSelected);

		// The camera whose picture, turned left to right, is what the plane shows: the given camera reflected in the plane, its
		// picture flipped so that the camera is a rigid one again. Triangles then keep their winding, and every part of the renderer
		// sees an ordinary camera. A point the reflection shows at (u, v) of the given camera's screen is at (1 - u, v) of this one's.
		struct MirroredCamera
		{
			glm::mat4 View = glm::mat4(1.0f);
			glm::mat4 Projection = glm::mat4(1.0f);
			glm::vec3 Position = glm::vec3(0.0f);
		};
		MirroredCamera MirrorCamera(const Plane& plane, const glm::mat4& view, const glm::mat4& projection, const glm::dvec3& position);

		// How far in front of the plane the mirrored view starts, in meters: positions far from the origin are rounded (to 1 mm at
		// 10 km), and a two-sided surface lying in the plane must not flicker into its own reflection.
		double GetClipOffset(const Plane& plane);

		// The size of the mirrored view for a viewport: `scale` of it each way, at least 16 texels and at most the viewport's.
		glm::uvec2 GetViewSize(const glm::uvec2& viewport, float scale);

	}

}
