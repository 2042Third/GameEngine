#pragma once

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/UUID.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <string>

namespace Strata
{

	class Scene;
	struct PlanarReflectionComponent;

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
			// The reflection ends where the face is seen to end: the face is one plane (c_ExactHeight) and no other surface beside it, or
			// in the rectangle's corners a round face leaves, would take the reflection too. Such a mirror needs no fade at its edges.
			bool Framed = false;
			// Where what lies beside the face is rougher (the asphalt around a puddle): the largest MaxRoughness that leaves it out.
			std::optional<float> MaxRoughness;
		};

		struct Result
		{
			std::optional<Fit> Face; // Null on failure
			std::string Error;       // Why there is none
			bool Loading = false;    // The surface's mesh was still loading: try again
		};

		// The rectangle around a flat face of `surface` (an entity with a mesh renderer) for a plane that is a child of `parent` (null: at the
		// top level). It lies along the parent's axes, or along the face's edges where that is clearly tighter. Parts of the mesh at the same
		// height that do not touch the face (another floor of the same model) are left out. `component`: what the plane takes (its Thickness
		// and MaxRoughness).
		Result FitToSurface(Scene& scene, Entity surface, Entity parent, const FaceChoice& choice, const PlanarReflectionComponent& component);
		// Lays a plane as fitted. What the person set stays theirs: the fit decides BlendDistance only where it is the component's default
		// or 0 (a fit's), and MaxRoughness only where it is the default.
		void Apply(Entity entity, const Fit& fit);
		// An active plane that lies on the fitted face already and covers it, so that a second would show nothing new.
		Entity FindCovering(Scene& scene, Entity parent, const Fit& fit);

		// Whether a plane can be laid on what the entity draws: a mesh, not one that moves with its bones.
		bool IsSurface(Scene& scene, Entity entity);

		// The surface a plane at `center` that mirrors toward `normal` is meant for: of the drawn meshes (IsSurface) a line through the center
		// along the normal meets within c_SearchDistance, facing the way the plane does, the nearest. `halfX` and `halfZ`: where nothing lies at the
		// center (a frame, a pool's hole), the middles between it and the corners are tried.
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
			None,        // A surface in the plane shows it
			Loading,     // A mesh or a material there is still loading
			Missing,     // No surface within c_SearchDistance
			OffPlane,    // The nearest lies farther from the plane than its Thickness
			Tilted,      // It is turned from the plane by more than the 15 degrees that show the whole reflection
			Transparent, // Blended or glass: those do not take planes
			Unlit,
			TooRough,
			Fading       // It lies in the last quarter of the Thickness, where the reflection fades out
		};
		// Values only, so that a report may be kept while scenes come and go.
		struct SurfaceReport
		{
			SurfaceProblem Problem = SurfaceProblem::None;
			UUID Surface = UUID::Null();   // The one the report is about (null: Missing, or nothing was found out)
			std::string Name;              // Its entity's
			float Height = 0.0f;           // Meters above the plane
			float TiltDegrees = 0.0f;
			float Roughness = 0.0f;        // Of its material, its map's mean included
			bool RoughnessMapped = false;  // A texture decides the roughness from place to place
			float Metallic = 0.0f;
			float Reflectance = 0.0f;      // Of its material seen head-on (0 to 1)
			bool Rippling = false;         // Water: it is meant to reflect little from above
			bool SingleMaterial = false;   // The surface draws one material, so another can take its place whole
			// None: a surface that would show the reflection too goes on past an edge of the rectangle, where the reflection ends.
			bool Continues = false;
		};
		// What the surfaces in the plane of `entity` (which has a PlanarReflection) are to it, looked at in five places and just outside its
		// edges. Where some can show it there is no problem. Walks the triangles of the meshes there once.
		SurfaceReport JudgeSurface(Scene& scene, Entity entity);

		// The problem in words with what to do about it, empty for None and Loading.
		std::string Describe(const SurfaceReport& report);
		// What is worth knowing of a plane without a problem: that its surface goes on past it. Else empty.
		std::string DescribeEdge(const SurfaceReport& report);
		// The share of the light the surface reflects toward an eye that sees it under `cosine` of the angle to its normal (Schlick).
		float GetReflectance(const SurfaceReport& report, float cosine);
		// Why a plane without a problem shows little from there: the surface is no metal and is seen from the front. Else empty, as
		// for water, which is no failed mirror.
		std::string DescribeFaint(const SurfaceReport& report, float cosine);

	}

}
