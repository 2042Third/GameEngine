#include "Editor/SceneQuery.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Math/Frustum.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Scene.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <unordered_map>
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

		using Planes = std::array<glm::vec4, 6>;

		// The scene's render scene, synced, and its asset manager.
		RenderScene& SyncRenderScene(Scene& scene, AssetManagerBase*& outAssets)
		{
			RenderScene& renderScene = RenderScene::Get(scene);
			outAssets = scene.GetAssetManager();
			renderScene.Sync(outAssets ? outAssets->shared_from_this() : nullptr);
			return renderScene;
		}

		// The proxy's entity when a query may find it: alive, active and not left out.
		Entity GetCandidate(Scene& scene, const RenderScene& renderScene, uint32_t proxy, const SceneQueryExclude& exclude)
		{
			const entt::entity handle = renderScene.GetEntity(proxy);
			if (handle == entt::null || (renderScene.GetProxyFlags(proxy) & RenderProxyFlags::Active) == 0)
				return Entity();
			const Entity entity(handle, &scene);
			if (exclude && exclude(entity))
				return Entity();
			return entity;
		}

		// The proxy's mesh when it is loaded with its triangles on the CPU (null otherwise: its bounds stand in).
		Ref<Mesh> GetLoadedMesh(AssetManagerBase* assets, const RenderScene& renderScene, uint32_t proxy)
		{
			const uint32_t slot = renderScene.GetMeshSlot(proxy);
			if (!assets || slot == RenderScene::c_InvalidIndex)
				return nullptr;
			Ref<Mesh> mesh = assets->GetAsset<Mesh>(renderScene.GetMeshHandle(slot));
			if (!mesh || mesh->GetPositions().empty() || mesh->GetIndices().empty())
				return nullptr;
			return mesh;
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

		// The nearest hit of one proxy (its triangles, or its bounds while its mesh loads) nearer than `limit`.
		std::optional<SceneRayHit> CastProxy(Scene& scene, const RenderScene& renderScene, AssetManagerBase* assets, uint32_t proxy, const Ray& ray,
			float entry, float limit)
		{
			const Entity entity(renderScene.GetEntity(proxy), &scene);
			if (const Ref<Mesh> mesh = GetLoadedMesh(assets, renderScene, proxy))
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
			return SceneRayHit { entity, point, GetBoxNormal(bounds, point), entry, false };
		}

		// The camera's rotation-only view times its projection, and the rectangle's pick matrix in front of them: the view's
		// clip space with the rectangle stretched over the whole of it, camera-relative.
		glm::mat4 GetRelativeRectViewProjection(const SceneQueryView& view, const SceneScreenRect& rect)
		{
			const SceneCamera& camera = *view.Camera;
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
			return pick * camera.Projection * glm::mat4(glm::mat3(camera.View));
		}

		// The rectangle's sub-frustum in world space (inward planes): from the camera-relative ones, the camera's position put
		// back in double so that views far from the origin keep their precision.
		Planes GetRectPlanes(const SceneQueryView& view, const SceneScreenRect& rect)
		{
			const Frustum relative(GetRelativeRectViewProjection(view, rect));
			const glm::dvec3 position(view.Camera->Position);
			Planes planes = relative.GetPlanes();
			for (glm::vec4& plane : planes)
				plane.w = static_cast<float>(static_cast<double>(plane.w) - glm::dot(glm::dvec3(glm::vec3(plane)), position));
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

		// Calls `visit(a, b, c, keys)` with every triangle of the mesh's first levels of detail in world space whose submesh's
		// bounds reach the planes (and with the local corners' bits as weld keys); `visit` returns false to stop.
		template<typename Visit>
		void ForEachTriangle(const Mesh& mesh, const glm::mat4& world, const Planes& planes, Visit&& visit)
		{
			const std::vector<glm::vec3>& positions = mesh.GetPositions();
			const std::vector<uint32_t>& indices = mesh.GetIndices();
			for (const Submesh& submesh : mesh.GetSubmeshes())
			{
				if (submesh.LODs.empty() || (submesh.Bounds.IsValid() && !IsBoxTouching(submesh.Bounds.Transformed(world), planes)))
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
					const std::array<glm::vec3, 3> local = { positions[corners[0]], positions[corners[1]], positions[corners[2]] };
					if (!visit(glm::vec3(world * glm::vec4(local[0], 1.0f)), glm::vec3(world * glm::vec4(local[1], 1.0f)),
						glm::vec3(world * glm::vec4(local[2], 1.0f)), local))
						return;
				}
			}
		}

		// Positions with the same bits are one vertex (meshes split vertices by normal and UV at hard edges and seams).
		struct PositionKey
		{
			uint32_t X = 0;
			uint32_t Y = 0;
			uint32_t Z = 0;

			bool operator==(const PositionKey&) const = default;
		};

		struct PositionKeyHash
		{
			size_t operator()(const PositionKey& key) const
			{
				return std::hash<uint64_t>()((static_cast<uint64_t>(key.X) * 73856093u) ^ (static_cast<uint64_t>(key.Y) * 19349663u)
					^ (static_cast<uint64_t>(key.Z) * 83492791u));
			}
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

		// Where a world point shows in a view: its pixel (top-left origin) and its depth along the view, or nullopt outside the
		// view's depth range (behind the near plane, beyond the far one).
		struct Projected
		{
			glm::vec2 Pixel = glm::vec2(0.0f);
			float Depth = 0.0f;
		};

		std::optional<Projected> Project(const SceneQueryView& view, const glm::mat4& relativeViewProjection, const glm::vec3& forward, const glm::vec3& point)
		{
			const glm::vec3 relative(glm::dvec3(point) - glm::dvec3(view.Camera->Position));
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

		struct EdgeEntry
		{
			uint32_t Triangles = 0;
			glm::vec3 Normal = glm::vec3(0.0f); // Of its first triangle
			bool Flat = false;                   // Shared by two triangles of one plane
			glm::vec3 Start = glm::vec3(0.0f);
			glm::vec3 End = glm::vec3(0.0f);
		};

		struct EdgeKeyHash
		{
			size_t operator()(const std::pair<uint32_t, uint32_t>& key) const
			{
				return std::hash<uint64_t>()((static_cast<uint64_t>(key.first) << 32) | key.second);
			}
		};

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
					if (glm::dot(normal, ray.Direction) > 0.0f)
						normal = -normal;
					best = SceneRayHit { Entity(), point, normal, distance, true };
				}
			}
			return best;
		}

		std::optional<SceneRayHit> CastNearest(Scene& scene, const Ray& ray, float maxDistance, const SceneQueryExclude& exclude)
		{
			AssetManagerBase* assets = nullptr;
			RenderScene& renderScene = SyncRenderScene(scene, assets);
			if (!(maxDistance > 0.0f))
				return std::nullopt;
			const float length = std::min(maxDistance, c_MaxRayLength);
			std::vector<uint32_t> proxies;
			QueryRay(renderScene, ray, length, proxies);

			// The candidates the ray enters, nearest first: a box nearer than the best hit so far may hold a nearer surface.
			std::vector<std::pair<float, uint32_t>> candidates;
			for (const uint32_t proxy : proxies)
			{
				if (!GetCandidate(scene, renderScene, proxy, exclude))
					continue;
				if (const std::optional<float> entry = IntersectRayAABB(ray, renderScene.GetWorldBounds(proxy)); entry && *entry <= length)
					candidates.emplace_back(*entry, proxy);
			}
			std::sort(candidates.begin(), candidates.end());

			std::optional<SceneRayHit> best;
			for (const auto& [entry, proxy] : candidates)
			{
				if (best && entry >= best->Distance)
					break;
				if (std::optional<SceneRayHit> hit = CastProxy(scene, renderScene, assets, proxy, ray, entry, best ? best->Distance : length))
					best = hit;
			}
			return best;
		}

		std::vector<SceneRayHit> CastAll(Scene& scene, const Ray& ray, float maxDistance, const SceneQueryExclude& exclude)
		{
			AssetManagerBase* assets = nullptr;
			RenderScene& renderScene = SyncRenderScene(scene, assets);
			std::vector<SceneRayHit> hits;
			if (!(maxDistance > 0.0f))
				return hits;
			const float length = std::min(maxDistance, c_MaxRayLength);
			std::vector<uint32_t> proxies;
			QueryRay(renderScene, ray, length, proxies);
			// Each proxy once, in proxy order, so that hits at one distance keep one order.
			std::sort(proxies.begin(), proxies.end());
			proxies.erase(std::unique(proxies.begin(), proxies.end()), proxies.end());
			for (const uint32_t proxy : proxies)
			{
				if (!GetCandidate(scene, renderScene, proxy, exclude))
					continue;
				const std::optional<float> entry = IntersectRayAABB(ray, renderScene.GetWorldBounds(proxy));
				if (!entry || *entry > length)
					continue;
				if (std::optional<SceneRayHit> hit = CastProxy(scene, renderScene, assets, proxy, ray, *entry, length))
					hits.push_back(*hit);
			}
			std::stable_sort(hits.begin(), hits.end(), [](const SceneRayHit& a, const SceneRayHit& b) { return a.Distance < b.Distance; });
			return hits;
		}

		std::vector<Entity> QueryFrustum(Scene& scene, const SceneQueryView& view, const SceneScreenRect& rect, const SceneQueryExclude& exclude)
		{
			std::vector<Entity> found;
			if (!IsValidView(view) || !(rect.Max.x > rect.Min.x) || !(rect.Max.y > rect.Min.y))
				return found;
			AssetManagerBase* assets = nullptr;
			RenderScene& renderScene = SyncRenderScene(scene, assets);
			const Planes planes = GetRectPlanes(view, rect);
			std::vector<uint32_t> proxies;
			renderScene.GetSpatialIndex().QueryPlanes(planes, proxies);
			for (const uint32_t proxy : proxies)
			{
				const Entity entity = GetCandidate(scene, renderScene, proxy, exclude);
				if (!entity)
					continue;
				const Ref<Mesh> mesh = GetLoadedMesh(assets, renderScene, proxy);
				if (!mesh)
				{
					// Loading (or no mesh known): its bounds stand in, which the index found reaching the rectangle.
					if (renderScene.GetMeshSlot(proxy) != RenderScene::c_InvalidIndex && IsBoxTouching(renderScene.GetWorldBounds(proxy), planes))
						found.push_back(entity);
					continue;
				}
				const glm::mat4 world = renderScene.GetWorldTransform(proxy);
				if (IsBoxInside(renderScene.GetWorldBounds(proxy), planes))
				{
					found.push_back(entity);
					continue;
				}
				bool inside = false;
				ForEachTriangle(*mesh, world, planes, [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, const std::array<glm::vec3, 3>&)
				{
					inside = IsTriangleInside(a, b, c, planes);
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
			const SceneQueryExclude& exclude)
		{
			if (!IsValidView(view) || !(radiusPixels > 0.0f) || !std::isfinite(radiusPixels) || (kinds & SceneFeatureMask::All) == 0 || !std::isfinite(point.x)
				|| !std::isfinite(point.y))
				return std::nullopt;
			AssetManagerBase* assets = nullptr;
			RenderScene& renderScene = SyncRenderScene(scene, assets);
			const SceneScreenRect rect { point - glm::vec2(radiusPixels), point + glm::vec2(radiusPixels) };
			const Planes planes = GetRectPlanes(view, rect);
			const SceneCamera& camera = *view.Camera;
			const glm::mat4 relativeViewProjection = camera.Projection * glm::mat4(glm::mat3(camera.View));
			const glm::mat3 rotation(camera.View);
			const glm::vec3 forward = -glm::vec3(rotation[0][2], rotation[1][2], rotation[2][2]);
			// The pointer's ray, camera-relative through the rotation-only view (EditorPlacement::MakeViewRay's construction).
			const glm::vec2 ndc(point.x / view.ViewportSize.x * 2.0f - 1.0f, 1.0f - point.y / view.ViewportSize.y * 2.0f);
			const Ray relativeRay = Ray::FromNDC(ndc, glm::inverse(relativeViewProjection));
			const Ray ray(camera.Position + relativeRay.Origin, relativeRay.Direction);

			std::optional<SceneFeature> best;
			const auto offer = [&](const Entity& entity, SceneFeatureKind kind, const glm::vec3& position, const glm::vec3& start, const glm::vec3& end)
			{
				if ((kinds & (1u << static_cast<uint32_t>(kind))) == 0)
					return;
				const std::optional<Projected> projected = Project(view, relativeViewProjection, forward, position);
				if (!projected)
					return;
				const float distance = glm::length(projected->Pixel - point);
				if (!(distance <= radiusPixels))
					return;
				if (best)
				{
					// Points (vertices, edge centers) before edges: an edge passes as near as its ends do, and the pointer aims at the
					// point. Then the nearest on screen, then the nearest to the camera.
					const bool isPoint = kind != SceneFeatureKind::Edge;
					const bool bestPoint = best->Kind != SceneFeatureKind::Edge;
					if (isPoint != bestPoint)
					{
						if (bestPoint)
							return;
					}
					else if (distance > best->PixelDistance + c_PixelTie || (distance >= best->PixelDistance - c_PixelTie && projected->Depth >= best->Depth))
						return;
				}
				best = SceneFeature { entity, kind, position, start, end, distance, projected->Depth };
			};

			std::vector<uint32_t> proxies;
			renderScene.GetSpatialIndex().QueryPlanes(planes, proxies);
			std::sort(proxies.begin(), proxies.end());
			proxies.erase(std::unique(proxies.begin(), proxies.end()), proxies.end());
			std::unordered_map<PositionKey, uint32_t, PositionKeyHash> vertexIds;
			std::vector<glm::vec3> vertices;
			// The sides in the order the triangles name them (so that equal features are found in one order), and each side's
			// place in the list by its welded corners.
			std::unordered_map<std::pair<uint32_t, uint32_t>, uint32_t, EdgeKeyHash> edgeIds;
			std::vector<EdgeEntry> edges;
			for (const uint32_t proxy : proxies)
			{
				const Entity entity = GetCandidate(scene, renderScene, proxy, exclude);
				if (!entity)
					continue;
				const Ref<Mesh> mesh = GetLoadedMesh(assets, renderScene, proxy);
				if (!mesh)
					continue;
				vertexIds.clear();
				vertices.clear();
				edgeIds.clear();
				edges.clear();
				const glm::mat4 world = renderScene.GetWorldTransform(proxy);
				ForEachTriangle(*mesh, world, planes, [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, const std::array<glm::vec3, 3>& local)
				{
					if (IsTriangleOutside(a, b, c, planes))
						return true;
					const std::array<glm::vec3, 3> corners = { a, b, c };
					std::array<uint32_t, 3> ids = {};
					for (size_t corner = 0; corner < 3; corner++)
					{
						const auto [it, added] = vertexIds.emplace(MakePositionKey(local[corner]), static_cast<uint32_t>(vertices.size()));
						if (added)
							vertices.push_back(corners[corner]);
						ids[corner] = it->second;
					}
					// Degenerate triangles add no sides (they would make every side they touch look open).
					if (ids[0] == ids[1] || ids[1] == ids[2] || ids[0] == ids[2])
						return true;
					const glm::vec3 cross = glm::cross(b - a, c - a);
					const float area = glm::length(cross);
					const glm::vec3 normal = area > 0.0f ? cross / area : glm::vec3(0.0f);
					for (size_t side = 0; side < 3; side++)
					{
						const uint32_t from = ids[side];
						const uint32_t to = ids[(side + 1) % 3];
						const auto [edgeId, newEdge] = edgeIds.emplace(std::make_pair(std::min(from, to), std::max(from, to)), static_cast<uint32_t>(edges.size()));
						if (newEdge)
							edges.emplace_back();
						EdgeEntry& edge = edges[edgeId->second];
						if (edge.Triangles == 0)
						{
							edge.Normal = normal;
							edge.Start = vertices[from];
							edge.End = vertices[to];
						}
						edge.Triangles++;
						// A second triangle of the same plane makes the side a diagonal of a flat face; a third makes it a real edge.
						edge.Flat = edge.Triangles == 2 && glm::dot(edge.Normal, normal) > c_FlatCosine;
					}
					return true;
				});
				for (const glm::vec3& vertex : vertices)
					offer(entity, SceneFeatureKind::Vertex, vertex, vertex, vertex);
				for (const EdgeEntry& edge : edges)
				{
					if (edge.Flat)
						continue;
					offer(entity, SceneFeatureKind::EdgeCenter, (edge.Start + edge.End) * 0.5f, edge.Start, edge.End);
					offer(entity, SceneFeatureKind::Edge, GetSegmentPointNearestRay(edge.Start, edge.End, ray), edge.Start, edge.End);
				}
			}
			return best;
		}

	}

}
