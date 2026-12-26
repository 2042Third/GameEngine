#pragma once

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <string>

namespace Strata
{

	class Mesh;
	class Scene;

	// Fit to Surface (lighting.addPlanarReflection, lighting.fitPlanarReflection): the rectangle of a planar reflection laid on a flat
	// face of a mesh, as large as the face, and what keeps the surface under a plane from showing it (DeveloperGuide "Planar
	// reflections in the editor"). Main thread.
	namespace PlanarReflectionFit
	{

		// Triangles belong to one face while their normals lie within this angle of the face's first and their corners within this
		// height of it (world meters): less than a plane's default Thickness shows whole, so one plane serves an uneven floor.
		constexpr float c_FlatDegrees = 10.0f;
		constexpr float c_FlatHeight = 0.025f;
		// A face whose corners lie within this of one plane ends where it is seen to end, so its reflection needs no fade at the edges.
		constexpr float c_ExactHeight = 0.002f;
		// How far from a plane the surface it was meant for is looked for, in meters.
		constexpr float c_SearchDistance = 1.0f;

		// Which of a mesh's flat faces. Without any of them: the largest.
		struct FaceChoice
		{
			std::optional<glm::vec3> Point;     // The face nearest this world position...
			std::optional<glm::vec3> Direction; // ...or the largest, of those that look within 60 degrees of this world direction...
			std::optional<glm::vec3> Viewer;    // ...or, without a direction, of those turned toward this world position
		};

		struct Fit
		{
			TransformComponent Local; // Of the plane's entity, under the parent it was fitted for (its scale is 1)
			glm::vec2 Size = glm::vec2(0.0f); // PlanarReflectionComponent::Size, in the parent's units
			bool Exact = false;               // The face is one plane (c_ExactHeight)
			glm::vec3 Center = glm::vec3(0.0f); // In the world
			glm::vec3 Normal = glm::vec3(0.0f, 1.0f, 0.0f);
			glm::vec2 WorldSize = glm::vec2(0.0f); // Meters
		};

		struct Result
		{
			std::optional<Fit> Face; // Null on failure
			std::string Error;       // Why there is none
			bool Loading = false;    // The surface's mesh was still loading: try again
		};

		// The rectangle around a flat face of `surface` (an entity with a mesh renderer) for a plane that is a child of `parent` (null: at the
		// top level). It lies along the parent's axes, or along the face's edges where that is clearly tighter. Parts of the mesh at the same
		// height that do not touch the face (another floor of the same model) are left out.
		Result FitToSurface(Scene& scene, Entity surface, Entity parent, const FaceChoice& choice);

		// The surface a plane at `center` that mirrors toward `normal` is meant for: of the drawn meshes a line through the center along
		// the normal meets within c_SearchDistance, facing the way the plane does, the nearest. `halfX` and `halfZ`: where nothing lies at the center
		// (a frame, a pool's hole), the middles between it and the corners are tried.
		struct NearSurface
		{
			Entity Surface;
			glm::vec3 Point = glm::vec3(0.0f);
			glm::vec3 Normal = glm::vec3(0.0f, 1.0f, 0.0f);
			float Height = 0.0f; // Meters above the plane (negative: below)
		};
		std::optional<NearSurface> FindSurface(Scene& scene, const glm::vec3& center, const glm::vec3& normal, const glm::vec3& halfX, const glm::vec3& halfZ);

		enum class SurfaceProblem : uint8_t
		{
			None,        // A surface in the plane can show it (or nothing is known against it: a roughness map decides)
			Loading,     // A mesh or a material there is still loading
			Missing,     // No surface within c_SearchDistance
			OffPlane,    // The nearest lies farther from the plane than its Thickness shows
			Tilted,      // It is turned from the plane by more than the 15 degrees that show the whole reflection
			Transparent, // Blended or glass: those do not take planes
			Unlit,
			TooRough
		};
		struct SurfaceReport
		{
			SurfaceProblem Problem = SurfaceProblem::None;
			Entity Surface;             // The one the report is about (null: Missing)
			float Height = 0.0f;        // OffPlane: meters above the plane
			float TiltDegrees = 0.0f;   // Tilted
			float Roughness = 0.0f;     // TooRough
			bool SingleMaterial = false; // The surface draws one material, so another can take its place whole
		};
		// What the surfaces in the plane of `entity` (which has a PlanarReflection) are to it, looked at in five places. Where some
		// can show it there is no problem.
		SurfaceReport JudgeSurface(Scene& scene, Entity entity);

		// The problem in words with what to do about it, empty for None and Loading.
		std::string Describe(const SurfaceReport& report);

	}

}
