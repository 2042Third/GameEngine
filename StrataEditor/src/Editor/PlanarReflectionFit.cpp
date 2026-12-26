#include "Editor/PlanarReflectionFit.h"

#include "Editor/SceneQuery.h"
#include "Editor/SceneRaycast.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Math/Ray.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/PlanarReflectionOrder.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/quaternion.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <vector>

namespace Strata
{

	namespace
	{

		// A triangle of the mesh as it stands in the world, relative to the surface entity's position (exact far from the origin).
		struct Triangle
		{
			std::array<glm::vec3, 3> Corners;
			std::array<uint32_t, 3> Vertices = {}; // Of the mesh's positions
			glm::vec3 Normal = glm::vec3(0.0f); // Unit length, out of the surface
			float Area = 0.0f;
		};

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		// The triangle's point nearest `point` (Ericson, Real-Time Collision Detection, 5.1.5: the regions of its corners, edges and face).
		glm::vec3 GetNearestPoint(const Triangle& triangle, const glm::vec3& point)
		{
			const glm::vec3& a = triangle.Corners[0];
			const glm::vec3& b = triangle.Corners[1];
			const glm::vec3& c = triangle.Corners[2];
			const glm::vec3 ab = b - a;
			const glm::vec3 ac = c - a;
			const float d1 = glm::dot(ab, point - a);
			const float d2 = glm::dot(ac, point - a);
			if (d1 <= 0.0f && d2 <= 0.0f)
				return a;
			const float d3 = glm::dot(ab, point - b);
			const float d4 = glm::dot(ac, point - b);
			if (d3 >= 0.0f && d4 <= d3)
				return b;
			const float vc = d1 * d4 - d3 * d2;
			if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
				return a + ab * (d1 / (d1 - d3));
			const float d5 = glm::dot(ab, point - c);
			const float d6 = glm::dot(ac, point - c);
			if (d6 >= 0.0f && d5 <= d6)
				return c;
			const float vb = d5 * d2 - d1 * d6;
			if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
				return a + ac * (d2 / (d2 - d6));
			const float va = d3 * d6 - d5 * d4;
			if (va <= 0.0f && d4 - d3 >= 0.0f && d5 - d6 >= 0.0f)
				return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
			const float sum = va + vb + vc;
			return sum > 0.0f ? a + ab * (vb / sum) + ac * (vc / sum) : a;
		}

		// Every triangle of the mesh's full detail that has an area.
		std::vector<Triangle> GatherTriangles(const Mesh& mesh, const glm::mat3& world)
		{
			std::vector<Triangle> triangles;
			const std::vector<glm::vec3>& positions = mesh.GetPositions();
			const std::vector<uint32_t>& indices = mesh.GetIndices();
			// Where the surface's outside is, also for a mirrored entity, whose triangles the renderer turns around.
			const float side = glm::determinant(world) < 0.0f ? -1.0f : 1.0f;
			triangles.reserve(mesh.GetTriangleCount());
			for (const Submesh& submesh : mesh.GetSubmeshes())
			{
				if (submesh.LODs.empty())
					continue;
				const MeshLOD& detail = submesh.LODs.front();
				for (uint32_t index = 0; index + 2 < detail.IndexCount; index += 3)
				{
					Triangle triangle;
					bool valid = true;
					for (uint32_t corner = 0; corner < 3; corner++)
					{
						const size_t at = static_cast<size_t>(detail.IndexOffset) + index + corner;
						const size_t vertex = at < indices.size() ? static_cast<size_t>(submesh.BaseVertex) + indices[at] : positions.size();
						valid = valid && vertex < positions.size();
						if (!valid)
							break;
						triangle.Corners[corner] = world * positions[vertex];
						triangle.Vertices[corner] = static_cast<uint32_t>(vertex);
					}
					if (!valid)
						continue;
					const glm::vec3 normal = glm::cross(triangle.Corners[1] - triangle.Corners[0], triangle.Corners[2] - triangle.Corners[0]);
					const float length = glm::length(normal);
					if (!std::isfinite(length) || length <= 1.0e-12f)
						continue;
					triangle.Normal = normal * (side / length);
					triangle.Area = 0.5f * length;
					triangles.push_back(triangle);
				}
			}
			return triangles;
		}

		// Flat pieces by their direction and their distance from the origin, coarsely: only to find where the largest face is.
		struct PlaneKey
		{
			glm::ivec4 Value = glm::ivec4(0);

			bool operator==(const PlaneKey& other) const { return Value == other.Value; }
		};
		struct PlaneKeyHash
		{
			size_t operator()(const PlaneKey& key) const
			{
				size_t hash = 0;
				for (int component = 0; component < 4; component++)
					hash = hash * 1000003u ^ std::hash<int>()(key.Value[component]);
				return hash;
			}
		};

		// The first triangle of the face the choice means; null where none qualifies.
		const Triangle* FindSeed(const std::vector<Triangle>& triangles, const PlanarReflectionFit::FaceChoice& choice, const glm::vec3& origin)
		{
			constexpr float c_LooksAlong = 0.5f; // The cosine of 60 degrees
			const auto qualifies = [&](const Triangle& triangle)
			{
				if (choice.Direction)
					return glm::dot(triangle.Normal, *choice.Direction) >= c_LooksAlong;
				return !choice.Viewer || glm::dot(triangle.Normal, *choice.Viewer - origin - triangle.Corners[0]) > 0.0f;
			};
			const Triangle* seed = nullptr;
			if (choice.Point)
			{
				const glm::vec3 point = *choice.Point - origin;
				float nearest = std::numeric_limits<float>::max();
				for (const Triangle& triangle : triangles)
				{
					if (!qualifies(triangle))
						continue;
					const glm::vec3 offset = GetNearestPoint(triangle, point) - point;
					const float distance = glm::dot(offset, offset);
					if (distance < nearest)
					{
						nearest = distance;
						seed = &triangle;
					}
				}
				return seed;
			}

			struct Piece
			{
				float Area = 0.0f;
				const Triangle* Largest = nullptr;
			};
			constexpr float c_DirectionSteps = 32.0f;
			std::unordered_map<PlaneKey, Piece, PlaneKeyHash> pieces;
			const Piece* best = nullptr;
			for (const Triangle& triangle : triangles)
			{
				if (!qualifies(triangle))
					continue;
				const float distance = glm::dot(triangle.Normal, triangle.Corners[0]);
				const glm::vec4 steps(glm::round(triangle.Normal * c_DirectionSteps), std::clamp(std::round(distance / PlanarReflectionFit::c_FlatHeight), -1.0e9f, 1.0e9f));
				Piece& piece = pieces[PlaneKey { glm::ivec4(steps) }];
				piece.Area += triangle.Area;
				if (!piece.Largest || triangle.Area > piece.Largest->Area)
					piece.Largest = &triangle;
				if (!best || piece.Area > best->Area)
					best = &piece;
			}
			return best ? best->Largest : nullptr;
		}

		// The seed's face: the triangles that lie in its plane and, seen from above, reach it over gaps of at most a cell of a grid over
		// them all (the joints of floorboards).
		std::vector<const Triangle*> GatherFace(const std::vector<Triangle>& triangles, const Triangle& seed, const glm::vec3& tangent, const glm::vec3& bitangent)
		{
			const float flat = std::cos(glm::radians(PlanarReflectionFit::c_FlatDegrees));
			const float height = glm::dot(seed.Normal, seed.Corners[0]);
			struct Flat
			{
				const Triangle* Source;
				glm::vec2 Low;
				glm::vec2 High;
			};
			std::vector<Flat> pieces;
			glm::vec2 low(std::numeric_limits<float>::max());
			glm::vec2 high(std::numeric_limits<float>::lowest());
			size_t seedPiece = 0;
			for (const Triangle& triangle : triangles)
			{
				if (glm::dot(triangle.Normal, seed.Normal) < flat)
					continue;
				Flat piece { &triangle, glm::vec2(std::numeric_limits<float>::max()), glm::vec2(std::numeric_limits<float>::lowest()) };
				bool inPlane = true;
				for (const glm::vec3& corner : triangle.Corners)
				{
					inPlane = inPlane && std::abs(glm::dot(seed.Normal, corner) - height) <= PlanarReflectionFit::c_FlatHeight;
					const glm::vec2 at(glm::dot(tangent, corner), glm::dot(bitangent, corner));
					piece.Low = glm::min(piece.Low, at);
					piece.High = glm::max(piece.High, at);
				}
				if (!inPlane && &triangle != &seed)
					continue;
				if (&triangle == &seed)
					seedPiece = pieces.size();
				low = glm::min(low, piece.Low);
				high = glm::max(high, piece.High);
				pieces.push_back(piece);
			}

			// How many pieces lie over each cell, by their boxes: marked at the boxes' corners and summed over both axes.
			constexpr int c_Cells = 256;
			constexpr int c_Stride = c_Cells + 1;
			const glm::vec2 cell = glm::max((high - low) / static_cast<float>(c_Cells), glm::vec2(0.01f));
			const auto toCell = [&](const glm::vec2& at) { return glm::clamp(glm::ivec2((at - low) / cell), glm::ivec2(0), glm::ivec2(c_Cells - 1)); };
			std::vector<int> covered(static_cast<size_t>(c_Stride) * c_Stride, 0);
			const auto at = [](int x, int y) { return static_cast<size_t>(y) * c_Stride + static_cast<size_t>(x); };
			for (const Flat& piece : pieces)
			{
				const glm::ivec2 from = toCell(piece.Low);
				const glm::ivec2 to = toCell(piece.High) + 1;
				covered[at(from.x, from.y)]++;
				covered[at(to.x, from.y)]--;
				covered[at(from.x, to.y)]--;
				covered[at(to.x, to.y)]++;
			}
			for (int y = 0; y < c_Stride; y++)
			{
				for (int x = 1; x < c_Stride; x++)
					covered[at(x, y)] += covered[at(x - 1, y)];
			}
			for (int y = 1; y < c_Stride; y++)
			{
				for (int x = 0; x < c_Stride; x++)
					covered[at(x, y)] += covered[at(x, y - 1)];
			}
			std::vector<uint8_t> reached(covered.size(), 0);
			std::vector<glm::ivec2> pending = { toCell(pieces[seedPiece].Low) };
			reached[at(pending.front().x, pending.front().y)] = 1;
			while (!pending.empty())
			{
				const glm::ivec2 from = pending.back();
				pending.pop_back();
				for (int y = std::max(from.y - 2, 0); y <= std::min(from.y + 2, c_Cells - 1); y++)
				{
					for (int x = std::max(from.x - 2, 0); x <= std::min(from.x + 2, c_Cells - 1); x++)
					{
						if (covered[at(x, y)] <= 0 || reached[at(x, y)])
							continue;
						reached[at(x, y)] = 1;
						pending.push_back({ x, y });
					}
				}
			}
			std::vector<const Triangle*> face;
			for (const Flat& piece : pieces)
			{
				const glm::ivec2 from = toCell(piece.Low);
				if (reached[at(from.x, from.y)])
					face.push_back(piece.Source);
			}
			return face;
		}

		float Cross(const glm::vec2& a, const glm::vec2& b)
		{
			return a.x * b.y - a.y * b.x;
		}

		// The corners of the points' convex hull, counter-clockwise (Andrew's monotone chain).
		std::vector<glm::vec2> GetHull(std::vector<glm::vec2> points)
		{
			std::sort(points.begin(), points.end(), [](const glm::vec2& a, const glm::vec2& b) { return a.x != b.x ? a.x < b.x : a.y < b.y; });
			points.erase(std::unique(points.begin(), points.end()), points.end());
			if (points.size() < 3)
				return points;
			std::vector<glm::vec2> hull(points.size() * 2);
			size_t count = 0;
			const auto add = [&](const glm::vec2& point, size_t kept)
			{
				while (count >= kept + 2 && Cross(hull[count - 1] - hull[count - 2], point - hull[count - 2]) <= 0.0f)
					count--;
				hull[count++] = point;
			};
			for (const glm::vec2& point : points)
				add(point, 0);
			const size_t lower = count - 1;
			for (size_t index = points.size() - 1; index-- > 0;)
				add(points[index], lower);
			hull.resize(count - 1);
			return hull;
		}

		// A rectangle around points of a plane: its first side's direction, its middle and its sizes along the direction and across it.
		struct Bounds
		{
			glm::vec2 Along = glm::vec2(1.0f, 0.0f);
			glm::vec2 Center = glm::vec2(0.0f);
			glm::vec2 Size = glm::vec2(0.0f);
		};
		Bounds GetBounds(const std::vector<glm::vec2>& points, const glm::vec2& along)
		{
			const glm::vec2 across(-along.y, along.x);
			glm::vec2 low(std::numeric_limits<float>::max());
			glm::vec2 high(std::numeric_limits<float>::lowest());
			for (const glm::vec2& point : points)
			{
				const glm::vec2 at(glm::dot(point, along), glm::dot(point, across));
				low = glm::min(low, at);
				high = glm::max(high, at);
			}
			const glm::vec2 middle = 0.5f * (low + high);
			return { along, along * middle.x + across * middle.y, high - low };
		}
		// Along the axes, or along an edge of the hull where that takes a twentieth off the area (a panel modeled at an angle).
		Bounds GetTightBounds(const std::vector<glm::vec2>& points)
		{
			const std::vector<glm::vec2> hull = GetHull(points);
			Bounds best = GetBounds(hull, glm::vec2(1.0f, 0.0f));
			constexpr float c_ClearlyTighter = 0.95f;
			float area = best.Size.x * best.Size.y * c_ClearlyTighter;
			for (size_t index = 0; index < hull.size(); index++)
			{
				const glm::vec2 edge = hull[(index + 1) % hull.size()] - hull[index];
				const float length = glm::length(edge);
				if (length <= 1.0e-6f)
					continue;
				// The same rectangle has four such directions: the one nearest the first axis.
				glm::vec2 along = edge / length;
				if (std::abs(along.x) < std::abs(along.y))
					along = glm::vec2(-along.y, along.x);
				if (along.x < 0.0f)
					along = -along;
				const Bounds bounds = GetBounds(hull, along);
				if (bounds.Size.x * bounds.Size.y < area)
				{
					area = bounds.Size.x * bounds.Size.y;
					best = bounds;
				}
			}
			return best;
		}

		// The axis of the space that lies most in the plane of `normal`, laid into it (the first of two alike, X before Z before Y).
		glm::vec3 GetTangent(const glm::vec3& normal)
		{
			int best = 0;
			float least = 2.0f;
			for (const int axis : { 0, 2, 1 })
			{
				if (std::abs(normal[axis]) < least - 1.0e-4f)
				{
					least = std::abs(normal[axis]);
					best = axis;
				}
			}
			glm::vec3 tangent(0.0f);
			tangent[best] = 1.0f;
			return glm::normalize(tangent - normal * glm::dot(normal, tangent));
		}

		// A mesh renderer's materials: its override, else its submeshes'. A submesh without one draws the default material.
		std::vector<AssetHandle> GetMaterials(const MeshRendererComponent& renderer, const Mesh& mesh)
		{
			if (renderer.Material.IsValid())
				return { renderer.Material };
			std::vector<AssetHandle> materials;
			for (const Submesh& submesh : mesh.GetSubmeshes())
			{
				const AssetHandle material = submesh.Material.IsValid() ? submesh.Material : BuiltinAssets::DefaultMaterial;
				if (std::find(materials.begin(), materials.end(), material) == materials.end())
					materials.push_back(material);
			}
			return materials;
		}

	}

	namespace PlanarReflectionFit
	{

		Result FitToSurface(Scene& scene, Entity surface, Entity parent, const FaceChoice& choice)
		{
			Result result;
			const MeshRendererComponent* renderer = surface ? surface.TryGetComponent<MeshRendererComponent>() : nullptr;
			if (!renderer || !renderer->Mesh.IsValid())
			{
				result.Error = fmt::format("'{}' has no Mesh Renderer with a mesh, so there is no surface to fit to", surface ? surface.GetName() : std::string("The entity"));
				return result;
			}
			const std::string& name = surface.GetName();
			AssetManagerBase* manager = scene.GetAssetManager();
			const Ref<Mesh> mesh = manager ? manager->GetAsset<Mesh>(renderer->Mesh) : nullptr;
			if (!mesh)
			{
				if (!manager || manager->GetAssetState(renderer->Mesh) == AssetState::Failed || !manager->IsHandleValid(renderer->Mesh))
				{
					result.Error = fmt::format("The mesh of '{}' is missing or could not be loaded", name);
					return result;
				}
				result.Loading = true;
				result.Error = fmt::format("The mesh of '{}' is still loading", name);
				return result;
			}
			if (mesh->IsSkinned())
			{
				result.Error = fmt::format("'{}' moves with its bones: a planar reflection is for flat surfaces that keep their shape", name);
				return result;
			}
			const glm::mat4 world = scene.GetWorldTransform(surface);
			const glm::vec3 origin(world[3]);
			const float volume = glm::determinant(glm::mat3(world));
			if (!IsFinite(origin) || !std::isfinite(volume) || volume == 0.0f)
			{
				result.Error = fmt::format("'{}' has a scale of zero, or a transform that is not finite: it has no surface to fit to", name);
				return result;
			}

			const std::vector<Triangle> triangles = GatherTriangles(*mesh, glm::mat3(world));
			const Triangle* seed = FindSeed(triangles, choice, origin);
			// Nothing turned the way that was asked for: a one-sided panel seen from behind still has its one face.
			if (!seed && !choice.Direction)
				seed = FindSeed(triangles, { choice.Point, std::nullopt, std::nullopt }, origin);
			if (!seed)
			{
				result.Error = triangles.empty() ? fmt::format("The mesh of '{}' has no triangles to fit to", name)
					: fmt::format("No face of '{}' looks that way", name);
				return result;
			}
			const glm::vec3 seedTangent = GetTangent(seed->Normal);
			const std::vector<const Triangle*> face = GatherFace(triangles, *seed, seedTangent, glm::cross(seedTangent, seed->Normal));

			// The face's direction, by the areas; its first triangle's where they all agree, which is exact.
			glm::vec3 normal(0.0f);
			float leastAgreement = 1.0f;
			for (const Triangle* triangle : face)
			{
				normal += triangle->Normal * triangle->Area;
				leastAgreement = std::min(leastAgreement, glm::dot(triangle->Normal, seed->Normal));
			}
			normal = leastAgreement > 1.0f - 1.0e-6f ? seed->Normal : glm::normalize(normal);

			// Everything from here in the parent's space, where the plane's transform is written: a parent that is stretched or turned
			// still gets a rectangle in the face's plane.
			const glm::mat4 parentWorld = parent ? scene.GetWorldTransform(parent) : glm::mat4(1.0f);
			const glm::mat3 toWorld(parentWorld);
			const float parentVolume = glm::determinant(toWorld);
			if (!IsFinite(glm::vec3(parentWorld[3])) || !std::isfinite(parentVolume) || parentVolume == 0.0f)
			{
				result.Error = fmt::format("'{}' has a scale of zero, or a transform that is not finite: nothing can be placed under it", parent.GetName());
				return result;
			}
			// Under the surface itself the mesh's own positions are the parent's: exact, whatever its scale.
			const glm::mat3 toParent = glm::inverse(toWorld);
			const bool own = parent == surface;
			const glm::mat3 meshToParent = own ? glm::mat3(1.0f) : toParent * glm::mat3(world);
			const glm::vec3 meshOffset = own ? glm::vec3(0.0f) : toParent * (origin - glm::vec3(parentWorld[3]));
			glm::vec3 up = glm::normalize(glm::transpose(toWorld) * normal);
			// An axis the face lies square to is meant exactly.
			for (int axis = 0; axis < 3; axis++)
			{
				if (std::abs(up[axis]) > 1.0f - 1.0e-6f)
				{
					const float sign = up[axis] > 0.0f ? 1.0f : -1.0f;
					up = glm::vec3(0.0f);
					up[axis] = sign;
				}
			}
			const glm::vec3 right = GetTangent(up);
			const glm::vec3 back = glm::cross(right, up);
			std::vector<glm::vec2> points;
			points.reserve(face.size() * 3);
			float lowest = std::numeric_limits<float>::max();
			float highest = std::numeric_limits<float>::lowest();
			float weightedHeight = 0.0f;
			float area = 0.0f;
			for (const Triangle* triangle : face)
			{
				for (const uint32_t vertex : triangle->Vertices)
				{
					const glm::vec3 position = meshToParent * mesh->GetPositions()[vertex] + meshOffset;
					const float height = glm::dot(up, position);
					lowest = std::min(lowest, height);
					highest = std::max(highest, height);
					weightedHeight += height * triangle->Area / 3.0f;
					points.push_back({ glm::dot(right, position), glm::dot(back, position) });
				}
				area += triangle->Area;
			}
			// What a unit along the plane's normal is in the world, to measure how flat the face is in meters.
			const float unit = std::abs(glm::dot(toWorld * up, normal));
			Fit fit;
			fit.Exact = (highest - lowest) * unit <= c_ExactHeight;
			const float height = fit.Exact ? 0.5f * (lowest + highest) : weightedHeight / area;

			const Bounds bounds = GetTightBounds(points);
			const glm::vec3 axisX = right * bounds.Along.x + back * bounds.Along.y;
			const glm::vec3 axisZ = glm::cross(axisX, up);
			fit.Local.Translation = right * bounds.Center.x + back * bounds.Center.y + up * height;
			fit.Local.Rotation = glm::normalize(glm::quat_cast(glm::mat3(axisX, up, axisZ)));
			fit.Local.Scale = glm::vec3(1.0f);
			fit.Size = glm::max(bounds.Size, glm::vec2(PlanarReflectionComponent::c_MinSize));
			fit.Center = glm::vec3(parentWorld * glm::vec4(fit.Local.Translation, 1.0f));
			fit.Normal = normal;
			fit.WorldSize = fit.Size * glm::vec2(glm::length(toWorld * axisX), glm::length(toWorld * axisZ));
			if (!IsFinite(fit.Local.Translation) || !std::isfinite(fit.Size.x) || !std::isfinite(fit.Size.y))
			{
				result.Error = fmt::format("The surface of '{}' has no finite size", name);
				return result;
			}
			result.Face = fit;
			return result;
		}

		std::optional<NearSurface> FindSurface(Scene& scene, const glm::vec3& center, const glm::vec3& normal, const glm::vec3& halfX, const glm::vec3& halfZ)
		{
			const std::array<glm::vec3, 5> places = { center, center + 0.5f * (halfX + halfZ), center + 0.5f * (halfX - halfZ), center - 0.5f * (halfX + halfZ),
				center - 0.5f * (halfX - halfZ) };
			for (const glm::vec3& place : places)
			{
				std::optional<NearSurface> nearest;
				for (const SceneRayHit& hit : SceneQuery::CastAll(scene, Ray(place + normal * c_SearchDistance, -normal), 2.0f * c_SearchDistance))
				{
					const float height = c_SearchDistance - hit.Distance;
					// A surface's back is another's face: from inside a solid the ray meets it from behind.
					if (hit.BackFace || (nearest && std::abs(nearest->Height) <= std::abs(height)))
						continue;
					nearest = NearSurface { hit.HitEntity, hit.Point, hit.Normal, height };
				}
				if (nearest)
					return nearest;
			}
			return std::nullopt;
		}

		SurfaceReport JudgeSurface(Scene& scene, Entity entity)
		{
			SurfaceReport report;
			const PlanarReflectionComponent* component = entity ? entity.TryGetComponent<PlanarReflectionComponent>() : nullptr;
			PlanarReflectionOrder::Plane plane;
			AssetManagerBase* manager = scene.GetAssetManager();
			if (!component || !manager || !PlanarReflectionOrder::MakePlane(scene.GetWorldTransform(entity), component->Size, plane))
				return report; // The state says that it has no area

			// The share of Thickness and the tilt up to which the whole reflection shows (Include/PlanarSurfaces.slang).
			constexpr float c_WholeThickness = 0.75f;
			constexpr float c_WholeTiltDegrees = 15.0f;
			const glm::vec3 center(plane.Center);
			std::optional<SurfaceReport> worst;
			const auto note = [&worst](const SurfaceReport& found)
			{
				if (!worst || found.Problem > worst->Problem)
					worst = found;
			};
			bool loading = false;
			const float reach = std::max(component->Thickness * c_WholeThickness, 1.0e-3f);
			const float above = reach + 0.01f;
			for (const glm::vec2 place : { glm::vec2(0.0f), glm::vec2(0.5f, 0.5f), glm::vec2(0.5f, -0.5f), glm::vec2(-0.5f, 0.5f), glm::vec2(-0.5f, -0.5f) })
			{
				const glm::vec3 at = center + plane.HalfX * place.x + plane.HalfZ * place.y;
				for (const SceneRayHit& hit : SceneQuery::CastAll(scene, Ray(at + plane.Normal * above, -plane.Normal), above + reach))
				{
					const MeshRendererComponent* renderer = hit.HitEntity.TryGetComponent<MeshRendererComponent>();
					if (hit.BackFace || hit.MeshMissing || !renderer)
						continue;
					const Ref<Mesh> mesh = hit.OnTriangle ? manager->GetAsset<Mesh>(renderer->Mesh) : nullptr;
					if (!mesh)
					{
						loading = true;
						continue;
					}
					SurfaceReport found;
					found.Surface = hit.HitEntity;
					found.TiltDegrees = glm::degrees(std::acos(std::clamp(glm::dot(hit.Normal, plane.Normal), -1.0f, 1.0f)));
					if (found.TiltDegrees > c_WholeTiltDegrees)
					{
						found.Problem = SurfaceProblem::Tilted;
						note(found);
						continue;
					}
					// One material that takes the reflection is enough: which of them the ray met is not known.
					const std::vector<AssetHandle> materials = GetMaterials(*renderer, *mesh);
					found.SingleMaterial = materials.size() == 1;
					for (const AssetHandle handle : materials)
					{
						const Ref<Material> material = manager->GetAsset<Material>(handle);
						if (!material)
						{
							loading = loading || manager->GetAssetState(handle) != AssetState::Failed;
							continue;
						}
						const MaterialProperties& properties = material->GetProperties();
						found.Roughness = properties.Roughness;
						if (properties.AlphaMode == MaterialAlphaMode::Blend || properties.Transmission > 0.0f)
							found.Problem = SurfaceProblem::Transparent;
						else if (properties.Unlit)
							found.Problem = SurfaceProblem::Unlit;
						else if (properties.Roughness >= component->MaxRoughness && properties.Roughness > 0.0f && !properties.RoughnessMap.IsValid())
							found.Problem = SurfaceProblem::TooRough;
						else
							return report;
						note(found);
					}
				}
			}
			if (loading)
			{
				report.Problem = SurfaceProblem::Loading;
				return report;
			}
			if (worst)
				return *worst;
			const std::optional<NearSurface> nearest = FindSurface(scene, center, plane.Normal, plane.HalfX, plane.HalfZ);
			report.Problem = nearest ? SurfaceProblem::OffPlane : SurfaceProblem::Missing;
			if (nearest)
			{
				report.Surface = nearest->Surface;
				report.Height = nearest->Height;
			}
			return report;
		}

		std::string Describe(const SurfaceReport& report)
		{
			const std::string name = report.Surface ? report.Surface.GetName() : std::string();
			switch (report.Problem)
			{
				case SurfaceProblem::None:
				case SurfaceProblem::Loading:
					return {};
				case SurfaceProblem::Missing:
					return "No surface lies in it, so nothing shows it: put it on a floor, a wall or water, its green axis pointing out of the surface, then Fit to Surface";
				case SurfaceProblem::OffPlane:
					return fmt::format("Nothing lies in its plane, so nothing shows it: the nearest surface, '{}', is {:.2f} m {}. Fit to Surface puts it there", name,
						std::abs(report.Height), report.Height > 0.0f ? "in front of it" : "behind it");
				case SurfaceProblem::Tilted:
					return fmt::format("'{}' is turned {:.0f} degrees from it, too far to show it: Fit to Surface lays it flat", name, report.TiltDegrees);
				case SurfaceProblem::Transparent:
					return fmt::format("The material of '{}' is transparent. Clear water and glass do not show planes yet: use an opaque material (dark and smooth "
						"for water)", name);
				case SurfaceProblem::Unlit:
					return fmt::format("The material of '{}' is unlit, so it reflects nothing: turn Unlit off", name);
				case SurfaceProblem::TooRough:
					return fmt::format("'{}' is too rough to mirror (roughness {:.2g}): lower its Roughness, or raise Max Roughness for a blurred reflection", name,
						report.Roughness);
			}
			return {};
		}

	}

}
