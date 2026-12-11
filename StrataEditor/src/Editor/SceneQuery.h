#pragma once

#include "Editor/SceneRaycast.h"

#include <Strata/Math/Ray.h>
#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <vector>

namespace Strata
{

	class Mesh;
	class Scene;
	struct SceneCamera;

	// Leaves an entity out of a query when it returns true: what the person hid or locked for editing, what is being placed.
	// Empty: nothing is left out.
	using SceneQueryExclude = std::function<bool(Entity)>;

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
	// loads the queries do not wait for. Inactive mesh renderers are never found. Main thread; syncs the scene's render scene.
	namespace SceneQuery
	{

		// The nearest surface the ray meets within maxDistance of its origin (SceneRaycast::Cast, which also leaves out what
		// is being placed). nullopt when it meets none.
		std::optional<SceneRayHit> CastNearest(Scene& scene, const Ray& ray, float maxDistance = std::numeric_limits<float>::max(),
			const SceneQueryExclude& exclude = {});

		// Every entity the ray meets within maxDistance of its origin, nearest first: one hit per entity, its nearest surface
		// (CastNearest's hit is this list's first). Hits at one distance keep the render scene's proxy order.
		std::vector<SceneRayHit> CastAll(Scene& scene, const Ray& ray, float maxDistance = std::numeric_limits<float>::max(),
			const SceneQueryExclude& exclude = {});

		// The entities with a drawn surface inside a rectangle of a view, also those behind others (Select Through): the
		// candidates of the rectangle's sub-frustum, then an exact test of their triangles against it (a triangle that crosses
		// the rectangle counts, so does one that covers it whole); bounds while a mesh loads. Rotated, scaled and mirrored
		// meshes are tested in their world placement. Sorted by entity handle, each once. An empty or inverted rectangle, or a
		// view without a camera or size, finds nothing.
		std::vector<Entity> QueryFrustum(Scene& scene, const SceneQueryView& view, const SceneScreenRect& rect, const SceneQueryExclude& exclude = {});

		// The nearest vertex, edge or edge center (of the kinds in `kinds`) of the loaded meshes within `radiusPixels` of a
		// point of the view (pixels, top-left origin), whether in front or behind other surfaces: a vertex or edge center before
		// any edge (the edges at a vertex pass as near as it does), then the one nearest the point on screen, and of features
		// equally near (within a hundredth of a pixel) the one nearest the camera. Edges are a
		// triangle's sides but for the diagonals inside flat faces (two triangles of one plane sharing the side), so a cube has
		// its twelve. A point on an edge is where the edge passes nearest the pointer's ray. Features behind the camera's near
		// plane are not found. nullopt when none is near; meshes that are not loaded have none.
		std::optional<SceneFeature> FindNearestFeature(Scene& scene, const SceneQueryView& view, const glm::vec2& point, float radiusPixels,
			uint32_t kinds = SceneFeatureMask::All, const SceneQueryExclude& exclude = {});

		// The nearest triangle of a mesh placed at `world` that the ray hits nearer than `limit` (HitEntity left empty).
		std::optional<SceneRayHit> CastMesh(const Mesh& mesh, const glm::mat4& world, const Ray& ray, float limit);

	}

}
