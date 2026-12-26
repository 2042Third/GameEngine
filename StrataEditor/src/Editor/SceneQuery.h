#pragma once

#include "Editor/SceneRaycast.h"

#include <Strata/Core/Base.h>
#include <Strata/Math/AABB.h>
#include <Strata/Math/Ray.h>
#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>

#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace Strata
{

	class Mesh;
	class Scene;
	struct SceneCamera;

	// A rectangle of a view in pixels, origin at the top left (ImGui's and the entity-ID texture's), Min inclusive.
	struct SceneScreenRect
	{
		glm::vec2 Min = glm::vec2(0.0f);
		glm::vec2 Max = glm::vec2(0.0f);
	};

	// A view as the queries project with it: its camera and its size in pixels.
	struct SceneQueryView
	{
		const SceneCamera* Camera = nullptr;
		glm::vec2 ViewportSize = glm::vec2(0.0f);
	};

	// What a feature snap found (SceneQuery::FindNearestFeature).
	enum class SceneFeatureKind : uint8_t
	{
		Vertex = 0,
		Edge,       // The point of an edge nearest the pointer's ray
		EdgeCenter  // An edge's midpoint
	};

	// Which kinds FindNearestFeature looks for (bits of 1 << SceneFeatureKind).
	namespace SceneFeatureMask
	{
		constexpr uint32_t Vertex = 1u << static_cast<uint32_t>(SceneFeatureKind::Vertex);
		constexpr uint32_t Edge = 1u << static_cast<uint32_t>(SceneFeatureKind::Edge);
		constexpr uint32_t EdgeCenter = 1u << static_cast<uint32_t>(SceneFeatureKind::EdgeCenter);
		constexpr uint32_t All = Vertex | Edge | EdgeCenter;
	}

	// Whether FindNearestFeature finds what the view's surfaces hide.
	enum class SceneFeatureOcclusion : uint8_t
	{
		AsSeen = 0, // Only features nothing (that the filter keeps) lies in front of, as Blender snaps without X-ray
		Through     // Also those behind surfaces (X-ray, select through)
	};

	struct SceneFeature
	{
		Entity FeatureEntity;
		SceneFeatureKind Kind = SceneFeatureKind::Vertex;
		glm::vec3 Point = glm::vec3(0.0f);       // World position snapped to
		glm::vec3 EdgeStart = glm::vec3(0.0f);   // Edges and edge centers: the edge's ends in world space
		glm::vec3 EdgeEnd = glm::vec3(0.0f);
		float PixelDistance = 0.0f;              // From the pointer, on screen
		float Depth = 0.0f;                      // Along the view's forward axis from the camera
	};

	// Queries over what a scene draws, for the editor's picking, selection and snapping (no ImGui): the render scene's spatial
	// index finds the candidates (proxies whose bounds the query's volume reaches), the loaded meshes' triangles decide
	// (positions and indices stay on the CPU, at the first level of detail, as SceneRaycast hits them), and a mesh that is
	// not loaded yet stands in with its bounds. Meshes come from the scene's asset manager (Scene::GetAssetManager), whose
	// loads the queries do not wait for. They find mesh renderers only (lights, cameras and empties have no surface: their
	// callers test those by their origins). Inactive mesh renderers are never found, nor what the filter leaves out
	// (SceneQueryFilter: the view's hidden entities and local view, and a predicate). Skinned meshes answer in their bind
	// pose, not the pose drawn. Views are camera-relative, so worlds far from the origin keep their precision. Main thread;
	// syncs the scene's render scene. Their scratch is reused, so CastNearest and FindNearestFeature, which run per frame,
	// allocate nothing once warm.
	// What a query's answer depends on besides its own parameters: the render scene's instances, visibility bits and mesh
	// slots, the loaded assets, and the scene's transforms (activity too) and hierarchy. Equal states give equal answers, so
	// callers that ask the same question again can keep the last answer (SceneQuery::GetState).
	struct SceneQueryState
	{
		const void* Scene = nullptr;
		uint64_t Instances = 0;
		uint64_t Visibility = 0;
		uint64_t Slots = 0;
		uint64_t Assets = 0;
		uint64_t Transforms = 0;
		uint64_t Hierarchy = 0;

		bool operator==(const SceneQueryState&) const = default;
	};

	// A mesh a scene draws, as rays on any thread meet it (SceneQuery::CollectSurfaces, CastMesh). Holds its mesh: let it go on
	// the main thread.
	struct SceneSurface
	{
		Ref<const Mesh> Triangles; // Null while it is loading, or Missing: its bounds stand in
		glm::mat4 World = glm::mat4(1.0f);
		AABB Bounds;               // In the world
		bool Missing = false;      // It never will have triangles (SceneRayHit::MeshMissing)
	};

	// A surface near one of several points of a plane, turned to the plane's side (SceneQuery::FindFronts).
	struct SceneFront
	{
		uint32_t Point = 0;                       // The point it was found at (its index)
		uint32_t Submesh = 0;                     // Of the entity's mesh, where OnTriangle
		Entity FrontEntity;                       // The mesh renderer's
		float Height = 0.0f;                      // Meters from the point along the normal (negative: behind it)
		glm::vec3 Normal = glm::vec3(0.0f, 1.0f, 0.0f); // Of the triangle, in the world, unit length
		bool OnTriangle = false;                  // As SceneRayHit's: false: its bounds, the mesh not loaded (Height is where the line enters them)
		bool MeshMissing = false;
	};

	namespace SceneQuery
	{

		// The scene's state as the queries see it (syncs its render scene, as they do).
		SceneQueryState GetState(Scene& scene);

		// The nearest surface the ray meets within maxDistance of its origin (SceneRaycast::Cast, which also leaves out what
		// is being placed). nullopt when it meets none.
		std::optional<SceneRayHit> CastNearest(Scene& scene, const Ray& ray, float maxDistance = std::numeric_limits<float>::max(),
			const SceneQueryFilter& filter = {});

		// Every entity the ray meets within maxDistance of its origin, nearest first: one hit per entity, its nearest surface
		// (CastNearest's hit is this list's first). Hits at one distance keep the render scene's proxy order.
		std::vector<SceneRayHit> CastAll(Scene& scene, const Ray& ray, float maxDistance = std::numeric_limits<float>::max(),
			const SceneQueryFilter& filter = {});

		// At each point, of every entity whose surface a line through it along `normal` meets within `reach` meters either way, facing
		// the way the normal does: the place nearest the point. For looking at one flat surface in many places: a mesh is walked once
		// for all the points, where CastAll walks it once a ray. Ordered by point, then by distance from it.
		std::vector<SceneFront> FindFronts(Scene& scene, std::span<const glm::vec3> points, const glm::vec3& normal, float reach,
			const SceneQueryFilter& filter = {});

		// The entities with a drawn surface inside a rectangle of a view, also those behind others (box selection with Select
		// Through): the candidates of the rectangle's sub-frustum, then an exact test of their triangles against it (a triangle
		// that crosses the rectangle counts, so does one that covers it whole); bounds while a mesh loads. Rotated, scaled and
		// mirrored meshes are tested in their world placement. Sorted by entity handle, each once. An empty or inverted
		// rectangle, or a view without a camera or size, finds nothing.
		std::vector<Entity> QueryFrustum(Scene& scene, const SceneQueryView& view, const SceneScreenRect& rect, const SceneQueryFilter& filter = {});

		// The nearest vertex, edge or edge center (of the kinds in `kinds`) of the loaded meshes within `radiusPixels` of a
		// point of the view (pixels, top-left origin; callers scale the radius with the editor's UI scale, as they size
		// everything else): a vertex or edge center before any edge (the edges at a vertex pass as near as it does), then the
		// one nearest the point on screen, and of features equally near (within a hundredth of a pixel) the one nearest the
		// camera. AsSeen (the default) takes the best feature that no surface the filter keeps lies in front of (a ray from the
		// camera; the filter's predicate also keeps what is being moved from hiding what it snaps to), trying at most
		// c_MaxOcclusionTests of them; Through takes the best whatever lies in front. Edges are a triangle's sides but for the
		// diagonals inside flat faces (two triangles of one plane sharing the side), so a cube has its twelve. A point on an
		// edge is where the edge passes nearest the pointer's ray. Features behind the camera's near plane are not found.
		// nullopt when none is near; meshes that are not loaded have none.
		std::optional<SceneFeature> FindNearestFeature(Scene& scene, const SceneQueryView& view, const glm::vec2& point, float radiusPixels,
			uint32_t kinds = SceneFeatureMask::All, const SceneQueryFilter& filter = {}, SceneFeatureOcclusion occlusion = SceneFeatureOcclusion::AsSeen);

		// How many hidden features FindNearestFeature passes over (AsSeen) before it gives up, so that a dense mesh behind a
		// wall costs a bounded number of rays.
		constexpr uint32_t c_MaxOcclusionTests = 32;

		// The drawn meshes whose bounds come within `radius` of a point, for rays cast elsewhere: a ray that starts there and is no
		// longer than that meets what the scene draws in one of them.
		std::vector<SceneSurface> CollectSurfaces(Scene& scene, const glm::vec3& center, float radius, const SceneQueryFilter& filter = {});

		// The nearest triangle of a mesh placed at `world` that the ray hits nearer than `limit` (HitEntity left empty). Any thread.
		std::optional<SceneRayHit> CastMesh(const Mesh& mesh, const glm::mat4& world, const Ray& ray, float limit);

	}

}
