#include "Editor/SceneQuery.h"

#include <Strata/Asset/Asset.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Math/Frustum.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Scene.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <tuple>
#include <utility>

namespace Strata
{

	namespace
	{

		// How far a ray without a limit reaches (the spatial index is queried with a finite segment).
		constexpr float c_MaxRayLength = 1.0e6f;
		// The half width of the prism around the ray the spatial index is asked for (boxes it touches are tested exactly).
		constexpr float c_QueryRadius = 1.0e-3f;
		// Features this much nearer on screen than another one win; closer ones go to the one nearer the camera.
		constexpr float c_PixelTie = 0.01f;
		// Two triangles sharing a side lie in one plane (the side is a diagonal inside a flat face) when their normals are this
		// close.
		constexpr float c_FlatCosine = 0.9999f;
		// A clipped polygon of a triangle has at most one corner more per plane.
		constexpr size_t c_MaxClipCorners = 3 + 6;
		// A surface hides a feature only when it lies this much nearer along the ray to it, relative to the distance and in
		// metres: the feature's own faces meet that ray at the feature itself.
		constexpr float c_OcclusionMargin = 1.0e-4f;
		// And by this many float steps of the coordinates involved (worlds reach 20 km, where a step is about 2 mm).
		constexpr float c_OcclusionSteps = 16.0f;

		using Planes = std::array<glm::vec4, 6>;

		// The meshes of a call's proxies, by mesh slot: each slot's asset looked up once (a box over thousands of one mesh's
		// instances asks once), and released when the call ends (MeshCacheScope). Its storage stays for the next call.
		class MeshCache
		{
		public:
			void Begin(AssetManagerBase* assets, const RenderScene& renderScene)
			{
				m_Assets = assets;
				m_RenderScene = &renderScene;
			}

			void End()
			{
				for (const uint32_t slot : m_Used)
					m_Meshes[slot] = Entry {};
				m_Used.clear();
				m_Assets = nullptr;
				m_RenderScene = nullptr;
			}

			// The proxy's mesh when it is loaded with its triangles on the CPU (null otherwise: its bounds stand in).
			const Mesh* Get(uint32_t proxy)
			{
				const uint32_t slot = m_RenderScene->GetMeshSlot(proxy);
				if (!m_Assets || slot == RenderScene::c_InvalidIndex)
					return nullptr;
				if (slot >= m_Meshes.size())
					m_Meshes.resize(static_cast<size_t>(slot) + 1);
				Entry& entry = m_Meshes[slot];
				if (!entry.Resolved)
				{
					entry.Resolved = true;
					m_Used.push_back(slot);
					Ref<Mesh> mesh = m_Assets->GetAsset<Mesh>(m_RenderScene->GetMeshHandle(slot));
					if (mesh && !mesh->GetPositions().empty() && !mesh->GetIndices().empty())
						entry.Loaded = std::move(mesh);
				}
				return entry.Loaded.get();
			}

			// Get, for who keeps the mesh past the call.
			Ref<const Mesh> Share(uint32_t proxy)
			{
				return Get(proxy) ? m_Meshes[m_RenderScene->GetMeshSlot(proxy)].Loaded : nullptr;
			}

			// Whether the proxy's mesh will never be hit on its triangles when Get returned null: no such mesh (or not a mesh), a
			// failed load, or a loaded mesh that keeps no triangles on the CPU. False while it is still loading (Get requested it).
			bool IsMissing(uint32_t proxy) const
			{
				const uint32_t slot = m_RenderScene->GetMeshSlot(proxy);
				if (!m_Assets || slot == RenderScene::c_InvalidIndex)
					return true;
				const AssetHandle handle = m_RenderScene->GetMeshHandle(slot);
				if (!m_Assets->IsHandleValid(handle))
					return true;
				const AssetState state = m_Assets->GetAssetState(handle);
				return state == AssetState::Ready || state == AssetState::Failed;
			}

		private:
			struct Entry
			{
				Ref<Mesh> Loaded;
				bool Resolved = false;
			};

			AssetManagerBase* m_Assets = nullptr;
			const RenderScene* m_RenderScene = nullptr;
			std::vector<Entry> m_Meshes;
			std::vector<uint32_t> m_Used;
		};

		struct MeshCacheScope
		{
			MeshCacheScope(MeshCache& cache, AssetManagerBase* assets, const RenderScene& renderScene)
				: Cache(cache)
			{
				Cache.Begin(assets, renderScene);
			}
			~MeshCacheScope() { Cache.End(); }
			MeshCacheScope(const MeshCacheScope&) = delete;
			MeshCacheScope& operator=(const MeshCacheScope&) = delete;

			MeshCache& Cache;
		};

		// Positions with the same bits are one vertex (meshes split vertices by normal and UV at hard edges and seams).
		struct PositionKey
		{
			uint32_t X = 0;
			uint32_t Y = 0;
			uint32_t Z = 0;

			bool operator==(const PositionKey&) const = default;
			bool operator<(const PositionKey& other) const { return std::tie(X, Y, Z) < std::tie(other.X, other.Y, other.Z); }
		};

		PositionKey MakePositionKey(const glm::vec3& position)
		{
			// +0 and -0 are one place.
			const glm::vec3 canonical = position + glm::vec3(0.0f);
			PositionKey key;
			std::memcpy(&key.X, &canonical.x, sizeof(float));
			std::memcpy(&key.Y, &canonical.y, sizeof(float));
			std::memcpy(&key.Z, &canonical.z, sizeof(float));
			return key;
		}

		// A feature within the pointer's radius, camera-relative (FindNearestFeature ranks them, then tests what hides them).
		struct FeatureCandidate
		{
			Entity FeatureEntity;
			SceneFeatureKind Kind = SceneFeatureKind::Vertex;
			glm::vec3 Point = glm::vec3(0.0f);
			glm::vec3 EdgeStart = glm::vec3(0.0f);
			glm::vec3 EdgeEnd = glm::vec3(0.0f);
			float PixelDistance = 0.0f;
			float Depth = 0.0f;
			bool Hidden = false; // Found behind a surface (AsSeen)
		};

		// A triangle corner of the mesh being welded: its local position's bits and its place in the corner list.
		struct WeldCorner
		{
			PositionKey Key;
			uint32_t Corner = 0;
		};

		// A side of a non-degenerate triangle between two welded vertices (From < To).
		struct TriangleSide
		{
			uint32_t From = 0;
			uint32_t To = 0;
			uint32_t Triangle = 0;
		};

		// What the queries reuse from call to call (main thread; each function its own, as FindNearestFeature casts rays).
		struct QueryScratch
		{
			std::vector<uint32_t> Proxies;
			std::vector<std::pair<float, uint32_t>> Entries;
			MeshCache Meshes;
		};

		struct FeatureScratch
		{
			std::vector<uint32_t> Proxies;
			MeshCache Meshes;
			std::vector<WeldCorner> Corners;
			std::vector<glm::vec3> CornerPositions; // Camera-relative, three per triangle
			std::vector<uint32_t> CornerVertices;   // Each corner's welded vertex
			std::vector<glm::vec3> Vertices;        // Camera-relative
			std::vector<glm::vec3> TriangleNormals;
			std::vector<TriangleSide> Sides;
			std::vector<FeatureCandidate> Candidates;
		};

		thread_local QueryScratch t_CastScratch;
		thread_local QueryScratch t_ListScratch;
		thread_local FeatureScratch t_FeatureScratch;

		// The scene's render scene, synced, and its asset manager.
		RenderScene& SyncRenderScene(Scene& scene, AssetManagerBase*& outAssets)
		{
			RenderScene& renderScene = RenderScene::Get(scene);
			outAssets = scene.GetAssetManager();
			renderScene.Sync(outAssets ? outAssets->shared_from_this() : nullptr);
			return renderScene;
		}

		// The proxy's entity when a query may find it: alive, active and not left out (its visibility bits first, then the
		// predicate).
		Entity GetCandidate(Scene& scene, const RenderScene& renderScene, uint32_t proxy, const SceneQueryFilter& filter)
		{
			const entt::entity handle = renderScene.GetEntity(proxy);
			if (handle == entt::null || (renderScene.GetProxyFlags(proxy) & RenderProxyFlags::Active) == 0)
				return Entity();
			if (filter.Visibility.IsActive() && filter.Visibility.Excludes(renderScene.GetProxyVisibility(proxy)))
				return Entity();
			const Entity entity(handle, &scene);
			if (filter.Exclude && filter.Exclude(entity))
				return Entity();
			return entity;
		}

		// The normal of the box face the point lies on (the axis it is closest to a face of).
		glm::vec3 GetBoxNormal(const AABB& box, const glm::vec3& point)
		{
			glm::vec3 normal(0.0f, 1.0f, 0.0f);
			float nearest = std::numeric_limits<float>::max();
			for (int axis = 0; axis < 3; axis++)
			{
				const float toMin = std::abs(point[axis] - box.Min[axis]);
				const float toMax = std::abs(point[axis] - box.Max[axis]);
				if (toMin < nearest)
				{
					nearest = toMin;
					normal = glm::vec3(0.0f);
					normal[axis] = -1.0f;
				}
				if (toMax < nearest)
				{
					nearest = toMax;
					normal = glm::vec3(0.0f);
					normal[axis] = 1.0f;
				}
			}
			return normal;
		}

		// The proxies whose boxes a thin prism along the ray reaches within `length` (the spatial index's inward planes).
		void QueryRay(const RenderScene& renderScene, const Ray& ray, float length, std::vector<uint32_t>& outProxies)
		{
			const glm::vec3& direction = ray.Direction;
			const glm::vec3 helper = std::abs(direction.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
			const glm::vec3 u = glm::normalize(glm::cross(direction, helper));
			const glm::vec3 v = glm::cross(direction, u);
			const glm::vec3& origin = ray.Origin;
			const glm::vec4 planes[] = {
				glm::vec4(u, -glm::dot(u, origin) + c_QueryRadius),
				glm::vec4(-u, glm::dot(u, origin) + c_QueryRadius),
				glm::vec4(v, -glm::dot(v, origin) + c_QueryRadius),
				glm::vec4(-v, glm::dot(v, origin) + c_QueryRadius),
				glm::vec4(direction, -glm::dot(direction, origin)),
				glm::vec4(-direction, glm::dot(direction, origin) + length) };
			renderScene.GetSpatialIndex().QueryPlanes(planes, outProxies);
		}

		// The nearest hit of one proxy (its triangles, or its bounds while its mesh loads or when it never will: MeshMissing)
		// nearer than `limit`.
		std::optional<SceneRayHit> CastProxy(Scene& scene, const RenderScene& renderScene, MeshCache& meshes, uint32_t proxy, const Ray& ray, float entry,
			float limit)
		{
			const Entity entity(renderScene.GetEntity(proxy), &scene);
			if (const Mesh* mesh = meshes.Get(proxy))
			{
				std::optional<SceneRayHit> hit = SceneQuery::CastMesh(*mesh, renderScene.GetWorldTransform(proxy), ray, limit);
				if (hit)
					hit->HitEntity = entity;
				return hit;
			}
			if (renderScene.GetMeshSlot(proxy) == RenderScene::c_InvalidIndex || entry > limit)
				return std::nullopt;
			const AABB& bounds = renderScene.GetWorldBounds(proxy);
			const glm::vec3 point = ray.GetPoint(entry);
			SceneRayHit hit { entity, point, GetBoxNormal(bounds, point), entry, false };
			hit.MeshMissing = meshes.IsMissing(proxy);
			return hit;
		}

		// The camera's rotation-only view times its projection: its clip space, camera-relative.
		glm::mat4 GetRelativeViewProjection(const SceneCamera& camera)
		{
			return camera.Projection * glm::mat4(glm::mat3(camera.View));
		}

		// The rectangle's sub-frustum, camera-relative (inward planes): the view's clip space with the rectangle stretched over
		// the whole of it by a pick matrix in front.
		Planes GetRelativeRectPlanes(const SceneQueryView& view, const SceneScreenRect& rect)
		{
			const glm::vec2 ndcMin(rect.Min.x / view.ViewportSize.x * 2.0f - 1.0f, 1.0f - rect.Max.y / view.ViewportSize.y * 2.0f);
			const glm::vec2 ndcMax(rect.Max.x / view.ViewportSize.x * 2.0f - 1.0f, 1.0f - rect.Min.y / view.ViewportSize.y * 2.0f);
			const glm::vec2 center = (ndcMin + ndcMax) * 0.5f;
			const glm::vec2 scale = 2.0f / (ndcMax - ndcMin);
			// x' = scale * (x - center * w), and likewise y, in clip space (glm is column-major: [column][row]).
			glm::mat4 pick(1.0f);
			pick[0][0] = scale.x;
			pick[1][1] = scale.y;
			pick[3][0] = -scale.x * center.x;
			pick[3][1] = -scale.y * center.y;
			return Frustum(pick * GetRelativeViewProjection(*view.Camera)).GetPlanes();
		}

		// Camera-relative planes in world space (for the spatial index): the camera's position put back in double.
		Planes ToWorldPlanes(const Planes& relative, const glm::vec3& cameraPosition)
		{
			const glm::dvec3 position(cameraPosition);
			Planes planes = relative;
			for (glm::vec4& plane : planes)
				plane.w = static_cast<float>(static_cast<double>(plane.w) - glm::dot(glm::dvec3(glm::vec3(plane)), position));
			return planes;
		}

		// A proxy's placement relative to the camera (its translation less the camera's position, in double).
		glm::mat4 GetRelativeWorld(const glm::mat4& world, const glm::vec3& cameraPosition)
		{
			glm::mat4 relative = world;
			relative[3] = glm::vec4(glm::vec3(glm::dvec3(glm::vec3(world[3])) - glm::dvec3(cameraPosition)), 1.0f);
			return relative;
		}

		// Camera-relative planes in a mesh's local space: a plane p tests a local point x as dot(p, relativeWorld * x), which
		// is dot(transpose(relativeWorld) * p, x). Scaled, not normalized: the tests compare with 0 and clipping interpolates by
		// ratios, so neither changes, and a mirrored placement keeps every side's sign. Triangles are then tested on the mesh's
		// own positions, and only those that pass are placed.
		Planes ToLocalPlanes(const Planes& relative, const glm::mat4& relativeWorld)
		{
			const glm::mat4 transposed = glm::transpose(relativeWorld);
			Planes planes;
			for (size_t index = 0; index < planes.size(); index++)
				planes[index] = transposed * relative[index];
			return planes;
		}

		bool IsValidView(const SceneQueryView& view)
		{
			return view.Camera && view.ViewportSize.x >= 1.0f && view.ViewportSize.y >= 1.0f && std::isfinite(view.ViewportSize.x)
				&& std::isfinite(view.ViewportSize.y);
		}

		float GetPlaneDistance(const glm::vec4& plane, const glm::vec3& point)
		{
			return glm::dot(glm::vec3(plane), point) + plane.w;
		}

		// Whether the box lies wholly inside the planes (its corner least along each normal inside them all).
		bool IsBoxInside(const AABB& box, const Planes& planes)
		{
			for (const glm::vec4& plane : planes)
			{
				const glm::vec3 negative(plane.x >= 0.0f ? box.Min.x : box.Max.x, plane.y >= 0.0f ? box.Min.y : box.Max.y,
					plane.z >= 0.0f ? box.Min.z : box.Max.z);
				if (GetPlaneDistance(plane, negative) < 0.0f)
					return false;
			}
			return true;
		}

		// Whether any of the box lies inside the planes (its corner furthest along each normal inside them all): conservative.
		bool IsBoxTouching(const AABB& box, const Planes& planes)
		{
			for (const glm::vec4& plane : planes)
			{
				const glm::vec3 positive(plane.x >= 0.0f ? box.Max.x : box.Min.x, plane.y >= 0.0f ? box.Max.y : box.Min.y,
					plane.z >= 0.0f ? box.Max.z : box.Min.z);
				if (GetPlaneDistance(plane, positive) < 0.0f)
					return false;
			}
			return true;
		}

		// Whether every corner lies outside one of the planes: the triangle cannot reach the volume.
		bool IsTriangleOutside(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, const Planes& planes)
		{
			for (const glm::vec4& plane : planes)
			{
				if (GetPlaneDistance(plane, a) < 0.0f && GetPlaneDistance(plane, b) < 0.0f && GetPlaneDistance(plane, c) < 0.0f)
					return true;
			}
			return false;
		}

		// Whether any part of the triangle lies inside the planes: a corner inside them all, else what is left after clipping
		// it by each plane in turn (Sutherland-Hodgman).
		bool IsTriangleInside(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, const Planes& planes)
		{
			if (IsTriangleOutside(a, b, c, planes))
				return false;
			const auto inside = [&planes](const glm::vec3& point)
			{
				return std::all_of(planes.begin(), planes.end(), [&point](const glm::vec4& plane) { return GetPlaneDistance(plane, point) >= 0.0f; });
			};
			if (inside(a) || inside(b) || inside(c))
				return true;
			std::array<glm::vec3, c_MaxClipCorners> polygon = { a, b, c };
			std::array<glm::vec3, c_MaxClipCorners> clipped = {};
			size_t count = 3;
			for (const glm::vec4& plane : planes)
			{
				size_t kept = 0;
				for (size_t index = 0; index < count; index++)
				{
					const glm::vec3& current = polygon[index];
					const glm::vec3& next = polygon[(index + 1) % count];
					const float currentDistance = GetPlaneDistance(plane, current);
					const float nextDistance = GetPlaneDistance(plane, next);
					if (currentDistance >= 0.0f && kept < clipped.size())
						clipped[kept++] = current;
					if ((currentDistance >= 0.0f) != (nextDistance >= 0.0f) && kept < clipped.size())
					{
						const float t = currentDistance / (currentDistance - nextDistance);
						clipped[kept++] = current + (next - current) * t;
					}
				}
				if (kept == 0)
					return false;
				polygon = clipped;
				count = kept;
			}
			return true;
		}

		// Calls `visit(corners)` with the local corners of every triangle of the mesh's first levels of detail whose submesh's
		// bounds reach the planes (in the mesh's local space, ToLocalPlanes); `visit` returns false to stop.
		template<typename Visit>
		void ForEachTriangle(const Mesh& mesh, const Planes& localPlanes, Visit&& visit)
		{
			const std::vector<glm::vec3>& positions = mesh.GetPositions();
			const std::vector<uint32_t>& indices = mesh.GetIndices();
			for (const Submesh& submesh : mesh.GetSubmeshes())
			{
				if (submesh.LODs.empty() || (submesh.Bounds.IsValid() && !IsBoxTouching(submesh.Bounds, localPlanes)))
					continue;
				const MeshLOD& lod = submesh.LODs.front();
				if (static_cast<uint64_t>(lod.IndexOffset) + lod.IndexCount > indices.size())
					continue;
				for (uint32_t index = lod.IndexOffset; index + 2 < lod.IndexOffset + lod.IndexCount; index += 3)
				{
					std::array<uint64_t, 3> corners = {};
					bool valid = true;
					for (uint32_t corner = 0; corner < 3; corner++)
					{
						corners[corner] = static_cast<uint64_t>(submesh.BaseVertex) + indices[index + corner];
						valid = valid && corners[corner] < positions.size();
					}
					if (!valid)
						continue;
					if (!visit(std::array<glm::vec3, 3> { positions[corners[0]], positions[corners[1]], positions[corners[2]] }))
						return;
				}
			}
		}

		// Where a camera-relative point shows in a view: its pixel (top-left origin) and its depth along the view, or nullopt
		// outside the view's depth range (behind the near plane, beyond the far one).
		struct Projected
		{
			glm::vec2 Pixel = glm::vec2(0.0f);
			float Depth = 0.0f;
		};

		std::optional<Projected> Project(const SceneQueryView& view, const glm::mat4& relativeViewProjection, const glm::vec3& forward, const glm::vec3& relative)
		{
			const glm::vec4 clip = relativeViewProjection * glm::vec4(relative, 1.0f);
			if (!(clip.w > 0.0f))
				return std::nullopt;
			const glm::vec3 ndc = glm::vec3(clip) / clip.w;
			if (!(ndc.z >= 0.0f && ndc.z <= 1.0f))
				return std::nullopt;
			const glm::vec2 pixel((ndc.x * 0.5f + 0.5f) * view.ViewportSize.x, (0.5f - ndc.y * 0.5f) * view.ViewportSize.y);
			return Projected { pixel, glm::dot(relative, forward) };
		}

		// The point of segment [a, b] nearest the ray's line.
		glm::vec3 GetSegmentPointNearestRay(const glm::vec3& a, const glm::vec3& b, const Ray& ray)
		{
			const glm::vec3 edge = b - a;
			const glm::vec3 offset = a - ray.Origin;
			const float edgeLength2 = glm::dot(edge, edge);
			if (!(edgeLength2 > 0.0f))
				return a;
			const float along = glm::dot(edge, ray.Direction);
			const float denominator = edgeLength2 - along * along; // |edge|^2 |direction|^2 - (edge . direction)^2
			float t = 0.0f;
			if (denominator > 1e-12f * edgeLength2)
				t = (along * glm::dot(ray.Direction, offset) - glm::dot(edge, offset)) / denominator;
			else
				t = -glm::dot(edge, offset) / edgeLength2; // Parallel: any point; the one nearest the ray's origin
			return a + edge * std::clamp(t, 0.0f, 1.0f);
		}

		// Whether `candidate` ranks before `best`: points (vertices, edge centers) before edges (an edge passes as near as its
		// ends do, and the pointer aims at the point), then the nearest on screen, then the nearest to the camera.
		bool RanksBefore(const FeatureCandidate& candidate, const FeatureCandidate& best)
		{
			const bool isPoint = candidate.Kind != SceneFeatureKind::Edge;
			const bool bestPoint = best.Kind != SceneFeatureKind::Edge;
			if (isPoint != bestPoint)
				return isPoint;
			if (candidate.PixelDistance > best.PixelDistance + c_PixelTie)
				return false;
			return candidate.PixelDistance < best.PixelDistance - c_PixelTie || candidate.Depth < best.Depth;
		}

		// Whether nothing the filter keeps lies in front of a camera-relative point: a ray from the camera (along the view in
		// an orthographic one) to it meets no surface nearer than the margin.
		bool IsSeen(Scene& scene, const SceneCamera& camera, const glm::vec3& forward, const glm::vec3& relative, const SceneQueryFilter& filter)
		{
			glm::vec3 origin(0.0f);
			glm::vec3 direction = forward;
			float distance = 0.0f;
			if (camera.Orthographic)
			{
				distance = glm::dot(relative, forward);
				origin = relative - forward * distance;
			}
			else
			{
				distance = glm::length(relative);
				if (!(distance > 0.0f))
					return true;
				direction = relative / distance;
			}
			const glm::vec3 magnitude = glm::abs(camera.Position) + glm::abs(relative);
			const float steps = std::max({ magnitude.x, magnitude.y, magnitude.z }) * std::numeric_limits<float>::epsilon() * c_OcclusionSteps;
			const float reach = distance - (distance * c_OcclusionMargin + c_OcclusionMargin + steps);
			if (!(reach > 0.0f))
				return true;
			const Ray ray(glm::vec3(glm::dvec3(origin) + glm::dvec3(camera.Position)), direction);
			return !SceneQuery::CastNearest(scene, ray, reach, filter);
		}

		// A plane's own axes: positions relative to its first point as (along U, along V, height along Normal), which is exact far from
		// the world's origin.
		struct PlaneFrame
		{
			glm::dvec3 Origin = glm::dvec3(0.0);
			glm::mat3 FromWorld = glm::mat3(1.0f); // Rows U, V, Normal: a right-handed frame

			PlaneFrame(const glm::vec3& origin, const glm::vec3& normal)
				: Origin(origin)
			{
				const glm::vec3 helper = std::abs(normal.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
				const glm::vec3 u = glm::normalize(glm::cross(helper, normal));
				FromWorld = glm::transpose(glm::mat3(u, glm::cross(normal, u), normal));
			}

			glm::vec3 ToFrame(const glm::vec3& position) const { return FromWorld * glm::vec3(glm::dvec3(position) - Origin); }
		};

		// Which of at most 64 points lie in a range along an axis, by cells between the first and the last: a triangle of a dense mesh, which
		// nearly always has none, is told so without a look at each.
		class PointsAlong
		{
		public:
			PointsAlong(std::span<const glm::vec3> points, int axis, float low, float high)
				: m_Low(low), m_CellsPerMeter(static_cast<float>(c_Cells) / std::max(high - low, 1.0e-6f))
			{
				for (size_t index = 0; index < points.size(); index++)
					m_UpTo[GetCell(points[index][axis]) + 1] |= uint64_t(1) << index;
				for (size_t cell = 1; cell < m_UpTo.size(); cell++)
					m_UpTo[cell] |= m_UpTo[cell - 1];
			}

			// The points of the cells the range reaches: all that lie in it, and perhaps others beside it.
			uint64_t Find(float from, float to) const { return m_UpTo[GetCell(to) + 1] & ~m_UpTo[GetCell(from)]; }
		private:
			size_t GetCell(float value) const
			{
				return static_cast<size_t>(std::clamp((value - m_Low) * m_CellsPerMeter, 0.0f, static_cast<float>(c_Cells - 1)));
			}
		private:
			static constexpr size_t c_Cells = 256;

			float m_Low;
			float m_CellsPerMeter;
			std::array<uint64_t, c_Cells + 1> m_UpTo = {}; // The points in the cells before each
		};

		// The fronts of one mesh at the points (in the frame; at most 64), one at most each: written into `best`, which is as long as the points.
		void FindMeshFronts(const Mesh& mesh, const glm::mat4& world, const PlaneFrame& frame, std::span<const glm::vec3> points, float reach,
			std::span<std::optional<SceneFront>> best)
		{
			glm::vec2 low(std::numeric_limits<float>::max());
			glm::vec2 high(std::numeric_limits<float>::lowest());
			for (const glm::vec3& point : points)
			{
				low = glm::min(low, glm::vec2(point));
				high = glm::max(high, glm::vec2(point));
			}
			const PointsAlong alongU(points, 0, low.x, high.x);
			const PointsAlong alongV(points, 1, low.y, high.y);
			const glm::mat3 linear = frame.FromWorld * glm::mat3(world);
			const glm::vec3 offset = frame.ToFrame(glm::vec3(world[3]));
			// The renderer turns a mirrored entity's triangles around.
			const float side = glm::determinant(linear) < 0.0f ? -1.0f : 1.0f;
			const std::vector<glm::vec3>& positions = mesh.GetPositions();
			const std::vector<uint32_t>& indices = mesh.GetIndices();
			const std::vector<Submesh>& submeshes = mesh.GetSubmeshes();
			// A vertex belongs to six triangles of a dense surface: each is brought into the frame once.
			std::vector<glm::vec3> placed(positions.size());
			std::transform(positions.begin(), positions.end(), placed.begin(), [&](const glm::vec3& position) { return linear * position + offset; });
			for (size_t index = 0; index < submeshes.size(); index++)
			{
				const Submesh& submesh = submeshes[index];
				if (submesh.LODs.empty())
					continue;
				const MeshLOD& lod = submesh.LODs.front();
				if (static_cast<uint64_t>(lod.IndexOffset) + lod.IndexCount > indices.size())
					continue;
				for (uint32_t first = lod.IndexOffset; first + 2 < lod.IndexOffset + lod.IndexCount; first += 3)
				{
					const uint64_t vertexA = static_cast<uint64_t>(submesh.BaseVertex) + indices[first];
					const uint64_t vertexB = static_cast<uint64_t>(submesh.BaseVertex) + indices[first + 1];
					const uint64_t vertexC = static_cast<uint64_t>(submesh.BaseVertex) + indices[first + 2];
					if (vertexA >= positions.size() || vertexB >= positions.size() || vertexC >= positions.size())
						continue;
					const glm::vec3& a = placed[vertexA];
					const glm::vec3& b = placed[vertexB];
					const glm::vec3& c = placed[vertexC];
					const glm::vec3 least = glm::min(a, glm::min(b, c));
					const glm::vec3 most = glm::max(a, glm::max(b, c));
					// Written so that a corner that is no number leaves the triangle out.
					if (!(least.z <= reach && most.z >= -reach && least.x <= high.x && least.y <= high.y && most.x >= low.x && most.y >= low.y))
						continue;
					uint64_t candidates = alongU.Find(least.x, most.x) & alongV.Find(least.y, most.y);
					if (candidates == 0)
						continue;
					const glm::vec3 normal = glm::cross(b - a, c - a) * side;
					if (!(normal.z > 0.0f)) // Its back, seen from its edge, or no area
						continue;
					const float area = normal.z * side; // Twice the triangle's as seen along the normal, by its winding
					constexpr float c_EdgeTolerance = 1.0e-5f; // A point on the side of two triangles belongs to both
					for (; candidates != 0; candidates &= candidates - 1)
					{
						const size_t at = static_cast<size_t>(std::countr_zero(candidates));
						const glm::vec2 point(points[at]);
						if (point.x < least.x || point.x > most.x || point.y < least.y || point.y > most.y)
							continue;
						const float shareB = ((point.x - a.x) * (c.y - a.y) - (point.y - a.y) * (c.x - a.x)) / area;
						const float shareC = ((b.x - a.x) * (point.y - a.y) - (b.y - a.y) * (point.x - a.x)) / area;
						if (shareB < -c_EdgeTolerance || shareC < -c_EdgeTolerance || shareB + shareC > 1.0f + c_EdgeTolerance)
							continue;
						const float height = a.z + (b.z - a.z) * shareB + (c.z - a.z) * shareC - points[at].z;
						if (std::abs(height) > reach || (best[at] && std::abs(best[at]->Height) <= std::abs(height)))
							continue;
						SceneFront front;
						front.Submesh = static_cast<uint32_t>(index);
						front.Height = height;
						front.Normal = glm::normalize(glm::transpose(frame.FromWorld) * normal);
						front.OnTriangle = true;
						best[at] = front;
					}
				}
			}
		}

		glm::vec3 ToWorldPoint(const glm::vec3& relative, const glm::vec3& cameraPosition)
		{
			return glm::vec3(glm::dvec3(relative) + glm::dvec3(cameraPosition));
		}

	}

	namespace SceneQuery
	{

		std::optional<SceneRayHit> CastMesh(const Mesh& mesh, const glm::mat4& world, const Ray& ray, float limit)
		{
			const glm::mat4 inverse = glm::inverse(world);
			const glm::vec3 localOrigin(inverse * glm::vec4(ray.Origin, 1.0f));
			const glm::vec3 localDirection(inverse * glm::vec4(ray.Direction, 0.0f));
			if (!(glm::length(localDirection) > 0.0f) || !std::isfinite(localOrigin.x))
				return std::nullopt;
			const Ray local(localOrigin, localDirection);
			const std::vector<glm::vec3>& positions = mesh.GetPositions();
			const std::vector<uint32_t>& indices = mesh.GetIndices();

			std::optional<SceneRayHit> best;
			for (const Submesh& submesh : mesh.GetSubmeshes())
			{
				if (submesh.LODs.empty() || (submesh.Bounds.IsValid() && !IntersectRayAABB(local, submesh.Bounds)))
					continue;
				const MeshLOD& lod = submesh.LODs.front();
				if (static_cast<uint64_t>(lod.IndexOffset) + lod.IndexCount > indices.size())
					continue;
				for (uint32_t index = lod.IndexOffset; index + 2 < lod.IndexOffset + lod.IndexCount; index += 3)
				{
					const uint64_t a = static_cast<uint64_t>(submesh.BaseVertex) + indices[index];
					const uint64_t b = static_cast<uint64_t>(submesh.BaseVertex) + indices[index + 1];
					const uint64_t c = static_cast<uint64_t>(submesh.BaseVertex) + indices[index + 2];
					if (a >= positions.size() || b >= positions.size() || c >= positions.size())
						continue;
					const std::optional<float> t = IntersectRayTriangle(local, positions[a], positions[b], positions[c]);
					if (!t)
						continue;
					const glm::vec3 point(world * glm::vec4(local.GetPoint(*t), 1.0f));
					const float distance = glm::dot(point - ray.Origin, ray.Direction);
					if (distance < 0.0f || distance >= limit || (best && distance >= best->Distance))
						continue;
					glm::vec3 normal = glm::transpose(glm::mat3(inverse)) * glm::cross(positions[b] - positions[a], positions[c] - positions[a]);
					normal = glm::length(normal) > 0.0f ? glm::normalize(normal) : -ray.Direction;
					const bool backFace = glm::dot(normal, ray.Direction) > 0.0f;
					if (backFace)
						normal = -normal;
					best = SceneRayHit { Entity(), point, normal, distance, true, backFace };
				}
			}
			return best;
		}

		SceneQueryState GetState(Scene& scene)
		{
			AssetManagerBase* assets = nullptr;
			const RenderScene& renderScene = SyncRenderScene(scene, assets);
			SceneQueryState state;
			state.Scene = &scene;
			state.Instances = renderScene.GetInstanceVersion();
			state.Visibility = renderScene.GetVisibilityVersion();
			state.Slots = renderScene.GetSlotsVersion();
			state.Assets = assets ? assets->GetContentVersion() : 0;
			state.Transforms = scene.GetTransformsVersion();
			state.Hierarchy = scene.GetHierarchyVersion();
			return state;
		}

		std::optional<SceneRayHit> CastNearest(Scene& scene, const Ray& ray, float maxDistance, const SceneQueryFilter& filter)
		{
			AssetManagerBase* assets = nullptr;
			RenderScene& renderScene = SyncRenderScene(scene, assets);
			if (!(maxDistance > 0.0f))
				return std::nullopt;
			const float length = std::min(maxDistance, c_MaxRayLength);
			QueryScratch& scratch = t_CastScratch;
			scratch.Proxies.clear();
			QueryRay(renderScene, ray, length, scratch.Proxies);

			// The candidates the ray enters, nearest first: a box nearer than the best hit so far may hold a nearer surface. The
			// cheap box test comes before the filter (whose predicate may look entities up).
			scratch.Entries.clear();
			for (const uint32_t proxy : scratch.Proxies)
			{
				const std::optional<float> entry = IntersectRayAABB(ray, renderScene.GetWorldBounds(proxy));
				if (entry && *entry <= length && GetCandidate(scene, renderScene, proxy, filter))
					scratch.Entries.emplace_back(*entry, proxy);
			}
			std::sort(scratch.Entries.begin(), scratch.Entries.end());

			MeshCacheScope meshes(scratch.Meshes, assets, renderScene);
			std::optional<SceneRayHit> best;
			for (const auto& [entry, proxy] : scratch.Entries)
			{
				if (best && entry >= best->Distance)
					break;
				if (std::optional<SceneRayHit> hit = CastProxy(scene, renderScene, meshes.Cache, proxy, ray, entry, best ? best->Distance : length))
					best = hit;
			}
			return best;
		}

		std::vector<SceneRayHit> CastAll(Scene& scene, const Ray& ray, float maxDistance, const SceneQueryFilter& filter)
		{
			AssetManagerBase* assets = nullptr;
			RenderScene& renderScene = SyncRenderScene(scene, assets);
			std::vector<SceneRayHit> hits;
			if (!(maxDistance > 0.0f))
				return hits;
			const float length = std::min(maxDistance, c_MaxRayLength);
			QueryScratch& scratch = t_ListScratch;
			scratch.Proxies.clear();
			QueryRay(renderScene, ray, length, scratch.Proxies);
			// Each proxy once, in proxy order, so that hits at one distance keep one order.
			std::sort(scratch.Proxies.begin(), scratch.Proxies.end());
			scratch.Proxies.erase(std::unique(scratch.Proxies.begin(), scratch.Proxies.end()), scratch.Proxies.end());
			MeshCacheScope meshes(scratch.Meshes, assets, renderScene);
			for (const uint32_t proxy : scratch.Proxies)
			{
				const std::optional<float> entry = IntersectRayAABB(ray, renderScene.GetWorldBounds(proxy));
				if (!entry || *entry > length || !GetCandidate(scene, renderScene, proxy, filter))
					continue;
				if (std::optional<SceneRayHit> hit = CastProxy(scene, renderScene, meshes.Cache, proxy, ray, *entry, length))
					hits.push_back(*hit);
			}
			std::stable_sort(hits.begin(), hits.end(), [](const SceneRayHit& a, const SceneRayHit& b) { return a.Distance < b.Distance; });
			return hits;
		}

		std::vector<SceneFront> FindFronts(Scene& scene, std::span<const glm::vec3> points, const glm::vec3& normal, float reach, const SceneQueryFilter& filter)
		{
			std::vector<SceneFront> fronts;
			const float length = glm::length(normal);
			const auto isFinite = [](const glm::vec3& point) { return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z); };
			if (points.empty() || !(reach > 0.0f) || !std::isfinite(reach) || !std::isfinite(length) || !(length > 0.0f) || !std::all_of(points.begin(), points.end(), isFinite))
				return fronts;
			const glm::vec3 up = normal / length;
			AssetManagerBase* assets = nullptr;
			RenderScene& renderScene = SyncRenderScene(scene, assets);
			QueryScratch& scratch = t_ListScratch;
			scratch.Proxies.clear();
			const PlaneFrame frame(points.front(), up);
			std::vector<glm::vec3> places;
			places.reserve(points.size());
			for (const glm::vec3& point : points)
			{
				QueryRay(renderScene, Ray(point + up * reach, -up), 2.0f * reach, scratch.Proxies);
				places.push_back(frame.ToFrame(point));
			}
			std::sort(scratch.Proxies.begin(), scratch.Proxies.end());
			scratch.Proxies.erase(std::unique(scratch.Proxies.begin(), scratch.Proxies.end()), scratch.Proxies.end());
			MeshCacheScope meshes(scratch.Meshes, assets, renderScene);
			std::vector<std::optional<SceneFront>> best;
			for (const uint32_t proxy : scratch.Proxies)
			{
				const Entity entity = GetCandidate(scene, renderScene, proxy, filter);
				if (!entity || renderScene.GetMeshSlot(proxy) == RenderScene::c_InvalidIndex)
					continue;
				best.assign(points.size(), std::nullopt);
				if (const Mesh* mesh = meshes.Cache.Get(proxy))
				{
					constexpr size_t c_PointsPerWalk = 64;
					for (size_t first = 0; first < places.size(); first += c_PointsPerWalk)
					{
						const size_t count = std::min(places.size() - first, c_PointsPerWalk);
						FindMeshFronts(*mesh, renderScene.GetWorldTransform(proxy), frame, std::span(places).subspan(first, count), reach, std::span(best).subspan(first, count));
						for (size_t index = first; index < first + count; index++)
						{
							if (best[index])
								best[index]->Point = static_cast<uint32_t>(index);
						}
					}
				}
				else
				{
					for (size_t index = 0; index < points.size(); index++)
					{
						const Ray ray(points[index] + up * reach, -up);
						const std::optional<float> entry = IntersectRayAABB(ray, renderScene.GetWorldBounds(proxy));
						if (!entry || *entry > 2.0f * reach)
							continue;
						SceneFront front;
						front.Point = static_cast<uint32_t>(index);
						front.Height = reach - *entry;
						front.Normal = GetBoxNormal(renderScene.GetWorldBounds(proxy), ray.GetPoint(*entry));
						front.MeshMissing = meshes.Cache.IsMissing(proxy);
						best[index] = front;
					}
				}
				for (std::optional<SceneFront>& front : best)
				{
					if (!front)
						continue;
					front->FrontEntity = entity;
					fronts.push_back(*front);
				}
			}
			std::stable_sort(fronts.begin(), fronts.end(), [](const SceneFront& a, const SceneFront& b)
				{ return a.Point != b.Point ? a.Point < b.Point : std::abs(a.Height) < std::abs(b.Height); });
			return fronts;
		}

		std::vector<SceneSurface> CollectSurfaces(Scene& scene, const glm::vec3& center, float radius, const SceneQueryFilter& filter)
		{
			std::vector<SceneSurface> surfaces;
			if (!(radius > 0.0f) || !std::isfinite(radius))
				return surfaces;
			AssetManagerBase* assets = nullptr;
			RenderScene& renderScene = SyncRenderScene(scene, assets);
			QueryScratch& scratch = t_ListScratch;
			scratch.Proxies.clear();
			renderScene.GetSpatialIndex().QuerySphere(center, radius, scratch.Proxies);
			std::sort(scratch.Proxies.begin(), scratch.Proxies.end());
			scratch.Proxies.erase(std::unique(scratch.Proxies.begin(), scratch.Proxies.end()), scratch.Proxies.end());
			MeshCacheScope meshes(scratch.Meshes, assets, renderScene);
			for (const uint32_t proxy : scratch.Proxies)
			{
				if (renderScene.GetMeshSlot(proxy) == RenderScene::c_InvalidIndex || !GetCandidate(scene, renderScene, proxy, filter))
					continue;
				SceneSurface surface { meshes.Cache.Share(proxy), renderScene.GetWorldTransform(proxy), renderScene.GetWorldBounds(proxy), false };
				surface.Missing = !surface.Triangles && meshes.Cache.IsMissing(proxy);
				surfaces.push_back(std::move(surface));
			}
			return surfaces;
		}

		std::vector<Entity> QueryFrustum(Scene& scene, const SceneQueryView& view, const SceneScreenRect& rect, const SceneQueryFilter& filter)
		{
			std::vector<Entity> found;
			if (!IsValidView(view) || !(rect.Max.x > rect.Min.x) || !(rect.Max.y > rect.Min.y))
				return found;
			AssetManagerBase* assets = nullptr;
			RenderScene& renderScene = SyncRenderScene(scene, assets);
			const glm::vec3 cameraPosition = view.Camera->Position;
			const Planes relativePlanes = GetRelativeRectPlanes(view, rect);
			const Planes planes = ToWorldPlanes(relativePlanes, cameraPosition);
			QueryScratch& scratch = t_ListScratch;
			scratch.Proxies.clear();
			renderScene.GetSpatialIndex().QueryPlanes(planes, scratch.Proxies);
			MeshCacheScope meshes(scratch.Meshes, assets, renderScene);
			for (const uint32_t proxy : scratch.Proxies)
			{
				if (renderScene.GetMeshSlot(proxy) == RenderScene::c_InvalidIndex)
					continue;
				const Entity entity = GetCandidate(scene, renderScene, proxy, filter);
				if (!entity)
					continue;
				// Cheapest first: a box wholly inside needs neither its mesh nor its triangles.
				const AABB& bounds = renderScene.GetWorldBounds(proxy);
				if (IsBoxInside(bounds, planes))
				{
					found.push_back(entity);
					continue;
				}
				const Mesh* mesh = meshes.Cache.Get(proxy);
				if (!mesh)
				{
					// Loading: its bounds stand in, which the index found reaching the rectangle.
					if (IsBoxTouching(bounds, planes))
						found.push_back(entity);
					continue;
				}
				const Planes localPlanes = ToLocalPlanes(relativePlanes, GetRelativeWorld(renderScene.GetWorldTransform(proxy), cameraPosition));
				bool inside = false;
				ForEachTriangle(*mesh, localPlanes, [&](const std::array<glm::vec3, 3>& corners)
				{
					inside = IsTriangleInside(corners[0], corners[1], corners[2], localPlanes);
					return !inside;
				});
				if (inside)
					found.push_back(entity);
			}
			std::sort(found.begin(), found.end(), [](const Entity& a, const Entity& b) { return a.GetHandle() < b.GetHandle(); });
			found.erase(std::unique(found.begin(), found.end(), [](const Entity& a, const Entity& b) { return a.GetHandle() == b.GetHandle(); }), found.end());
			return found;
		}

		std::optional<SceneFeature> FindNearestFeature(Scene& scene, const SceneQueryView& view, const glm::vec2& point, float radiusPixels, uint32_t kinds,
			const SceneQueryFilter& filter, SceneFeatureOcclusion occlusion)
		{
			if (!IsValidView(view) || !(radiusPixels > 0.0f) || !std::isfinite(radiusPixels) || (kinds & SceneFeatureMask::All) == 0 || !std::isfinite(point.x)
				|| !std::isfinite(point.y))
				return std::nullopt;
			AssetManagerBase* assets = nullptr;
			RenderScene& renderScene = SyncRenderScene(scene, assets);
			const SceneCamera& camera = *view.Camera;
			const SceneScreenRect rect { point - glm::vec2(radiusPixels), point + glm::vec2(radiusPixels) };
			const Planes relativePlanes = GetRelativeRectPlanes(view, rect);
			const glm::mat4 relativeViewProjection = GetRelativeViewProjection(camera);
			const glm::mat3 rotation(camera.View);
			const glm::vec3 forward = -glm::vec3(rotation[0][2], rotation[1][2], rotation[2][2]);
			// The pointer's ray, camera-relative through the rotation-only view (EditorPlacement::MakeViewRay's construction).
			const glm::vec2 ndc(point.x / view.ViewportSize.x * 2.0f - 1.0f, 1.0f - point.y / view.ViewportSize.y * 2.0f);
			const Ray relativeRay = Ray::FromNDC(ndc, glm::inverse(relativeViewProjection));

			FeatureScratch& scratch = t_FeatureScratch;
			scratch.Candidates.clear();
			const auto offer = [&](const Entity& entity, SceneFeatureKind kind, const glm::vec3& position, const glm::vec3& start, const glm::vec3& end)
			{
				if ((kinds & (1u << static_cast<uint32_t>(kind))) == 0)
					return;
				const std::optional<Projected> projected = Project(view, relativeViewProjection, forward, position);
				if (!projected)
					return;
				const float distance = glm::length(projected->Pixel - point);
				if (distance <= radiusPixels)
					scratch.Candidates.push_back(FeatureCandidate { entity, kind, position, start, end, distance, projected->Depth, false });
			};

			scratch.Proxies.clear();
			renderScene.GetSpatialIndex().QueryPlanes(ToWorldPlanes(relativePlanes, camera.Position), scratch.Proxies);
			std::sort(scratch.Proxies.begin(), scratch.Proxies.end());
			scratch.Proxies.erase(std::unique(scratch.Proxies.begin(), scratch.Proxies.end()), scratch.Proxies.end());
			MeshCacheScope meshes(scratch.Meshes, assets, renderScene);
			for (const uint32_t proxy : scratch.Proxies)
			{
				const Entity entity = GetCandidate(scene, renderScene, proxy, filter);
				if (!entity)
					continue;
				const Mesh* mesh = meshes.Cache.Get(proxy);
				if (!mesh)
					continue;
				const glm::mat4 relativeWorld = GetRelativeWorld(renderScene.GetWorldTransform(proxy), camera.Position);
				const Planes localPlanes = ToLocalPlanes(relativePlanes, relativeWorld);
				// The triangles that reach the pointer's square, their corners placed (camera-relative) and keyed by their local
				// positions' bits.
				scratch.Corners.clear();
				scratch.CornerPositions.clear();
				ForEachTriangle(*mesh, localPlanes, [&](const std::array<glm::vec3, 3>& corners)
				{
					if (IsTriangleOutside(corners[0], corners[1], corners[2], localPlanes))
						return true;
					for (const glm::vec3& corner : corners)
					{
						scratch.Corners.push_back(WeldCorner { MakePositionKey(corner), static_cast<uint32_t>(scratch.CornerPositions.size()) });
						scratch.CornerPositions.push_back(glm::vec3(relativeWorld * glm::vec4(corner, 1.0f)));
					}
					return true;
				});
				if (scratch.Corners.empty())
					continue;

				// Welded: corners of one position are one vertex.
				std::sort(scratch.Corners.begin(), scratch.Corners.end(), [](const WeldCorner& a, const WeldCorner& b)
				{
					return a.Key < b.Key || (a.Key == b.Key && a.Corner < b.Corner);
				});
				scratch.CornerVertices.resize(scratch.CornerPositions.size());
				scratch.Vertices.clear();
				for (size_t index = 0; index < scratch.Corners.size(); index++)
				{
					const WeldCorner& corner = scratch.Corners[index];
					if (index == 0 || !(corner.Key == scratch.Corners[index - 1].Key))
						scratch.Vertices.push_back(scratch.CornerPositions[corner.Corner]);
					scratch.CornerVertices[corner.Corner] = static_cast<uint32_t>(scratch.Vertices.size() - 1);
				}

				// The sides of the triangles between welded vertices; degenerate triangles add none (they would make every side
				// they touch look open).
				scratch.Sides.clear();
				scratch.TriangleNormals.clear();
				for (size_t first = 0; first + 2 < scratch.CornerPositions.size(); first += 3)
				{
					const std::array<uint32_t, 3> ids = { scratch.CornerVertices[first], scratch.CornerVertices[first + 1], scratch.CornerVertices[first + 2] };
					if (ids[0] == ids[1] || ids[1] == ids[2] || ids[0] == ids[2])
						continue;
					const glm::vec3& a = scratch.CornerPositions[first];
					const glm::vec3 cross = glm::cross(scratch.CornerPositions[first + 1] - a, scratch.CornerPositions[first + 2] - a);
					const float area = glm::length(cross);
					const uint32_t triangle = static_cast<uint32_t>(scratch.TriangleNormals.size());
					scratch.TriangleNormals.push_back(area > 0.0f ? cross / area : glm::vec3(0.0f));
					for (size_t side = 0; side < 3; side++)
					{
						const uint32_t from = ids[side];
						const uint32_t to = ids[(side + 1) % 3];
						scratch.Sides.push_back(TriangleSide { std::min(from, to), std::max(from, to), triangle });
					}
				}
				std::sort(scratch.Sides.begin(), scratch.Sides.end(), [](const TriangleSide& a, const TriangleSide& b)
				{
					return std::tie(a.From, a.To, a.Triangle) < std::tie(b.From, b.To, b.Triangle);
				});

				for (const glm::vec3& vertex : scratch.Vertices)
					offer(entity, SceneFeatureKind::Vertex, vertex, vertex, vertex);
				for (size_t first = 0; first < scratch.Sides.size();)
				{
					size_t last = first + 1;
					while (last < scratch.Sides.size() && scratch.Sides[last].From == scratch.Sides[first].From && scratch.Sides[last].To == scratch.Sides[first].To)
						last++;
					// Two triangles of one plane make the side a diagonal of a flat face; a third makes it a real edge.
					const bool flat = last - first == 2
						&& glm::dot(scratch.TriangleNormals[scratch.Sides[first].Triangle], scratch.TriangleNormals[scratch.Sides[first + 1].Triangle]) > c_FlatCosine;
					if (!flat)
					{
						const glm::vec3& start = scratch.Vertices[scratch.Sides[first].From];
						const glm::vec3& end = scratch.Vertices[scratch.Sides[first].To];
						offer(entity, SceneFeatureKind::EdgeCenter, (start + end) * 0.5f, start, end);
						offer(entity, SceneFeatureKind::Edge, GetSegmentPointNearestRay(start, end, relativeRay), start, end);
					}
					first = last;
				}
			}

			// The best feature; AsSeen, the best that nothing in front hides (the next one when it is hidden).
			for (uint32_t tested = 0; tested < c_MaxOcclusionTests; tested++)
			{
				FeatureCandidate* best = nullptr;
				for (FeatureCandidate& candidate : scratch.Candidates)
				{
					if (!candidate.Hidden && (!best || RanksBefore(candidate, *best)))
						best = &candidate;
				}
				if (!best)
					return std::nullopt;
				if (occlusion == SceneFeatureOcclusion::Through || IsSeen(scene, camera, forward, best->Point, filter))
				{
					return SceneFeature { best->FeatureEntity, best->Kind, ToWorldPoint(best->Point, camera.Position), ToWorldPoint(best->EdgeStart, camera.Position),
						ToWorldPoint(best->EdgeEnd, camera.Position), best->PixelDistance, best->Depth };
				}
				best->Hidden = true;
			}
			return std::nullopt;
		}

	}

}
