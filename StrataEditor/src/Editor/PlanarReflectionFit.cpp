#include "Editor/PlanarReflectionFit.h"

#include "Editor/SceneQuery.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/MaterialData.h>
#include <Strata/Renderer/MaterialRipples.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/PlanarReflectionOrder.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/Texture.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <span>
#include <unordered_map>
#include <utility>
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
			uint32_t Submesh = 0;
			glm::vec3 Normal = glm::vec3(0.0f); // Unit length, out of the surface
			float Area = 0.0f;
		};

		// What the fit keeps of a triangle of the face.
		struct FaceTriangle
		{
			std::array<uint32_t, 3> Vertices = {};
			uint32_t Submesh = 0;
			glm::vec3 Normal = glm::vec3(0.0f);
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

		// Calls `visit` with every triangle of the mesh's full detail that has an area. A mesh may have millions: nothing is kept.
		template<typename Visit>
		void ForEachTriangle(const Mesh& mesh, const glm::mat3& world, Visit&& visit)
		{
			const std::vector<glm::vec3>& positions = mesh.GetPositions();
			const std::vector<uint32_t>& indices = mesh.GetIndices();
			const std::vector<Submesh>& submeshes = mesh.GetSubmeshes();
			// Where the surface's outside is, also for a mirrored entity, whose triangles the renderer turns around.
			const float side = glm::determinant(world) < 0.0f ? -1.0f : 1.0f;
			for (size_t part = 0; part < submeshes.size(); part++)
			{
				const Submesh& submesh = submeshes[part];
				if (submesh.LODs.empty())
					continue;
				const MeshLOD& detail = submesh.LODs.front();
				for (uint32_t index = 0; index + 2 < detail.IndexCount; index += 3)
				{
					Triangle triangle;
					triangle.Submesh = static_cast<uint32_t>(part);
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
					visit(triangle);
				}
			}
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
		std::optional<Triangle> FindSeed(const Mesh& mesh, const glm::mat3& world, const PlanarReflectionFit::FaceChoice& choice, const glm::vec3& origin)
		{
			constexpr float c_LooksAlong = 0.5f; // The cosine of 60 degrees
			const auto qualifies = [&](const Triangle& triangle)
			{
				if (choice.Direction)
					return glm::dot(triangle.Normal, *choice.Direction) >= c_LooksAlong;
				return !choice.Viewer || glm::dot(triangle.Normal, *choice.Viewer - origin - triangle.Corners[0]) > 0.0f;
			};
			if (choice.Point)
			{
				const glm::vec3 point = *choice.Point - origin;
				std::optional<Triangle> seed;
				float nearest = std::numeric_limits<float>::max();
				ForEachTriangle(mesh, world, [&](const Triangle& triangle)
				{
					if (!qualifies(triangle))
						return;
					const glm::vec3 offset = GetNearestPoint(triangle, point) - point;
					const float distance = glm::dot(offset, offset);
					if (distance < nearest)
					{
						nearest = distance;
						seed = triangle;
					}
				});
				return seed;
			}

			struct Piece
			{
				float Area = 0.0f;
				Triangle Largest;
			};
			constexpr float c_DirectionSteps = 32.0f;
			std::unordered_map<PlaneKey, Piece, PlaneKeyHash> pieces;
			const Piece* best = nullptr;
			// Neighbors mostly lie in one piece: it is looked up once for a run of them.
			PlaneKey lastKey;
			Piece* last = nullptr;
			ForEachTriangle(mesh, world, [&](const Triangle& triangle)
			{
				if (!qualifies(triangle))
					return;
				const float distance = glm::dot(triangle.Normal, triangle.Corners[0]);
				const glm::vec4 steps(glm::round(triangle.Normal * c_DirectionSteps), std::clamp(std::round(distance / PlanarReflectionFit::c_FlatHeight), -1.0e9f, 1.0e9f));
				const PlaneKey key { glm::ivec4(steps) };
				if (!last || !(key == lastKey))
				{
					last = &pieces[key];
					lastKey = key;
				}
				Piece& piece = *last;
				piece.Area += triangle.Area;
				if (triangle.Area > piece.Largest.Area)
					piece.Largest = triangle;
				if (!best || piece.Area > best->Area)
					best = &piece;
			});
			return best ? std::optional<Triangle>(best->Largest) : std::nullopt;
		}

		// The seed's face: the triangles that lie in its plane and, seen from above, reach it over gaps of at most a cell of a grid over
		// them all (the joints of floorboards).
		std::vector<FaceTriangle> GatherFace(const Mesh& mesh, const glm::mat3& world, const Triangle& seed, const glm::vec3& tangent, const glm::vec3& bitangent)
		{
			const float flat = std::cos(glm::radians(PlanarReflectionFit::c_FlatDegrees));
			const float height = glm::dot(seed.Normal, seed.Corners[0]);
			struct Flat
			{
				FaceTriangle Source;
				glm::vec2 Low;
				glm::vec2 High;
			};
			std::vector<Flat> pieces;
			pieces.reserve(mesh.GetIndices().size() / 3); // Memory is only taken where it is written, and a dense floor is most of its mesh
			glm::vec2 low(std::numeric_limits<float>::max());
			glm::vec2 high(std::numeric_limits<float>::lowest());
			size_t seedPiece = 0;
			ForEachTriangle(mesh, world, [&](const Triangle& triangle)
			{
				if (glm::dot(triangle.Normal, seed.Normal) < flat)
					return;
				Flat piece { { triangle.Vertices, triangle.Submesh, triangle.Normal, triangle.Area }, glm::vec2(std::numeric_limits<float>::max()), glm::vec2(std::numeric_limits<float>::lowest()) };
				bool inPlane = true;
				for (const glm::vec3& corner : triangle.Corners)
				{
					inPlane = inPlane && std::abs(glm::dot(seed.Normal, corner) - height) <= PlanarReflectionFit::c_FlatHeight;
					const glm::vec2 at(glm::dot(tangent, corner), glm::dot(bitangent, corner));
					piece.Low = glm::min(piece.Low, at);
					piece.High = glm::max(piece.High, at);
				}
				const bool isSeed = triangle.Vertices == seed.Vertices && triangle.Submesh == seed.Submesh;
				if (!inPlane && !isSeed)
					return;
				if (isSeed)
					seedPiece = pieces.size();
				low = glm::min(low, piece.Low);
				high = glm::max(high, piece.High);
				pieces.push_back(piece);
			});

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
			std::vector<FaceTriangle> face;
			face.reserve(pieces.size());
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

		// Drops points that lie inside the octagon of the outermost ones, which no hull has as a corner (Akl and Toussaint): a dense
		// floor's hull is then sorted out of its rim alone.
		std::vector<glm::vec2> KeepRim(const std::vector<glm::vec2>& points)
		{
			if (points.size() <= 64)
				return points;
			// The outermost along +X, X + Y, +Y, Y - X and their opposites: counter-clockwise around the points.
			std::array<glm::vec2, 8> outermost;
			outermost.fill(points.front());
			const auto getSum = [](const glm::vec2& point) { return point.x + point.y; };
			const auto getDifference = [](const glm::vec2& point) { return point.y - point.x; };
			glm::vec2 low = points.front();
			glm::vec2 high = points.front();
			glm::vec2 lowDiagonal(getSum(low), getDifference(low));
			glm::vec2 highDiagonal = lowDiagonal;
			for (const glm::vec2& point : points)
			{
				const glm::vec2 diagonal(getSum(point), getDifference(point));
				if (point.x > high.x)
				{
					high.x = point.x;
					outermost[0] = point;
				}
				if (diagonal.x > highDiagonal.x)
				{
					highDiagonal.x = diagonal.x;
					outermost[1] = point;
				}
				if (point.y > high.y)
				{
					high.y = point.y;
					outermost[2] = point;
				}
				if (diagonal.y > highDiagonal.y)
				{
					highDiagonal.y = diagonal.y;
					outermost[3] = point;
				}
				if (point.x < low.x)
				{
					low.x = point.x;
					outermost[4] = point;
				}
				if (diagonal.x < lowDiagonal.x)
				{
					lowDiagonal.x = diagonal.x;
					outermost[5] = point;
				}
				if (point.y < low.y)
				{
					low.y = point.y;
					outermost[6] = point;
				}
				if (diagonal.y < lowDiagonal.y)
				{
					lowDiagonal.y = diagonal.y;
					outermost[7] = point;
				}
			}
			std::vector<glm::vec2> rim;
			for (const glm::vec2& point : points)
			{
				bool inside = true;
				for (size_t index = 0; index < outermost.size() && inside; index++)
				{
					const glm::vec2& from = outermost[index];
					const glm::vec2& to = outermost[(index + 1) % outermost.size()];
					inside = from == to || Cross(to - from, point - from) > 0.0f;
				}
				if (!inside)
					rim.push_back(point);
			}
			return rim;
		}

		// The corners of the points' convex hull, counter-clockwise (Andrew's monotone chain).
		std::vector<glm::vec2> GetHull(const std::vector<glm::vec2>& all)
		{
			std::vector<glm::vec2> points = KeepRim(all);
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

		// What a material is to a plane. Maps count by their mean, as their smallest level has it.
		struct MaterialLook
		{
			bool Loading = false;
			bool Takes = false; // It is opaque and lit: only its roughness can keep a reflection from it
			PlanarReflectionFit::SurfaceProblem Problem = PlanarReflectionFit::SurfaceProblem::None; // Why it does not take any
			float Roughness = 0.0f;
			bool RoughnessMapped = false;
			float Metallic = 0.0f;
			float Reflectance = 0.0f;
			bool Rippling = false;
		};

		// The mean of a map's channel times the factor: the factor alone where there is no such map. Null while the map loads.
		std::optional<float> GetMappedValue(AssetManagerBase& manager, AssetHandle map, MaterialChannel channel, float factor)
		{
			if (!map.IsValid() || !manager.IsHandleValid(map))
				return factor;
			if (const Ref<Texture> texture = manager.GetAsset<Texture>(map))
				return factor * texture->GetLinearMean()[static_cast<int>(channel)];
			return manager.GetAssetState(map) == AssetState::Failed ? std::optional<float>(factor) : std::nullopt;
		}

		MaterialLook LookAt(AssetManagerBase& manager, AssetHandle handle)
		{
			MaterialLook look;
			Ref<Material> material = manager.GetAsset<Material>(handle);
			if (!material && manager.IsHandleValid(handle) && manager.GetAssetState(handle) != AssetState::Failed)
			{
				look.Loading = true;
				return look;
			}
			// The renderer draws the default material in the place of one that is not there.
			if (!material)
				material = manager.GetAsset<Material>(BuiltinAssets::DefaultMaterial);
			const MaterialProperties properties = material ? material->GetProperties() : MaterialProperties();
			if (properties.AlphaMode == MaterialAlphaMode::Blend || properties.Transmission > 0.0f)
				look.Problem = PlanarReflectionFit::SurfaceProblem::Transparent;
			else if (properties.Unlit)
				look.Problem = PlanarReflectionFit::SurfaceProblem::Unlit;
			look.Takes = look.Problem == PlanarReflectionFit::SurfaceProblem::None;
			const std::optional<float> roughness = GetMappedValue(manager, properties.RoughnessMap, properties.RoughnessChannel, properties.Roughness);
			const std::optional<float> metallic = GetMappedValue(manager, properties.MetallicMap, properties.MetallicChannel, properties.Metallic);
			look.Loading = look.Takes && (!roughness || !metallic);
			look.Roughness = std::clamp(roughness.value_or(properties.Roughness), 0.0f, 1.0f);
			look.RoughnessMapped = properties.RoughnessMap.IsValid();
			look.Metallic = std::clamp(metallic.value_or(properties.Metallic), 0.0f, 1.0f);
			const float albedo = glm::dot(glm::vec3(properties.BaseColor), glm::vec3(0.2126f, 0.7152f, 0.0722f));
			look.Reflectance = std::clamp(glm::mix(MaterialGPU::GetDielectricF0(properties), albedo, look.Metallic), 0.0f, 1.0f);
			look.Rippling = MaterialRipples::HasRipples(properties);
			return look;
		}

		AssetHandle GetDrawnMaterial(const MeshRendererComponent& renderer, const Mesh& mesh, uint32_t submesh)
		{
			if (renderer.Material.IsValid())
				return renderer.Material;
			const AssetHandle material = submesh < mesh.GetSubmeshes().size() ? mesh.GetSubmeshes()[submesh].Material : UUID::Null();
			return material.IsValid() ? material : BuiltinAssets::DefaultMaterial;
		}

		// How a surface takes a plane (Include/PlanarSurfaces.slang): whole up to this share of Thickness and this tilt, none from a tilt of
		// c_NoTiltDegrees, whole up to this share of MaxRoughness.
		constexpr float c_WholeThickness = 0.75f;
		constexpr float c_WholeTiltDegrees = 15.0f;
		constexpr float c_NoTiltDegrees = 20.0f;
		constexpr float c_WholeRoughness = 0.7f;
		// How far past the edges of a rectangle its surroundings are looked at: the joint of two tiles is narrower than the second.
		constexpr std::array<float, 2> c_BesideMeters = { 0.03f, 0.1f };

		float GetTiltDegrees(const glm::vec3& normal, const glm::vec3& planeNormal)
		{
			return glm::degrees(std::acos(std::clamp(glm::dot(normal, planeNormal), -1.0f, 1.0f)));
		}

		glm::vec3 GetPlace(const PlanarReflectionOrder::Plane& plane, const glm::vec2& place)
		{
			return glm::vec3(plane.Center + glm::dvec3(plane.HalfX * place.x + plane.HalfZ * place.y));
		}

		// Places just outside the rectangle's edges, `perEdge` along each at every distance of c_BesideMeters.
		void AddPlacesBeside(const PlanarReflectionOrder::Plane& plane, int perEdge, std::vector<glm::vec3>& outPlaces)
		{
			const glm::vec2 lengths(glm::length(plane.HalfX), glm::length(plane.HalfZ));
			for (int index = 0; index < perEdge; index++)
			{
				const float along = (static_cast<float>(index) + 0.5f) / static_cast<float>(perEdge) * 2.0f - 1.0f;
				for (const float meters : c_BesideMeters)
				{
					for (const float side : { -1.0f, 1.0f })
					{
						outPlaces.push_back(GetPlace(plane, glm::vec2(side * (1.0f + meters / lengths.x), along)));
						outPlaces.push_back(GetPlace(plane, glm::vec2(along, side * (1.0f + meters / lengths.y))));
					}
				}
			}
		}

		// The rectangle of a fit under its parent, in the world.
		bool GetPlane(Scene& scene, Entity parent, const PlanarReflectionFit::Fit& fit, PlanarReflectionOrder::Plane& outPlane)
		{
			const glm::mat4 local = glm::translate(glm::mat4(1.0f), fit.Local.Translation) * glm::mat4_cast(fit.Local.Rotation);
			return PlanarReflectionOrder::MakePlane(parent ? scene.GetWorldTransform(parent) * local : local, fit.Size, outPlane);
		}

		// The middles of the cells of a grid over the rectangle that the face's triangles (their corners in the rectangle, 0 to 1) leave
		// free, spread over them: what a round or a broken face has beside it within the rectangle.
		std::vector<glm::vec2> FindFreePlaces(const std::vector<std::array<glm::vec2, 3>>& triangles)
		{
			constexpr int c_Cells = 24;
			constexpr size_t c_Places = 24;
			std::array<bool, static_cast<size_t>(c_Cells) * c_Cells> covered = {};
			const auto getMiddle = [](int x, int y) { return (glm::vec2(x, y) + 0.5f) / static_cast<float>(c_Cells); };
			for (const std::array<glm::vec2, 3>& triangle : triangles)
			{
				const glm::vec2 low = glm::min(triangle[0], glm::min(triangle[1], triangle[2])) * static_cast<float>(c_Cells);
				const glm::vec2 high = glm::max(triangle[0], glm::max(triangle[1], triangle[2])) * static_cast<float>(c_Cells);
				const float area = Cross(triangle[1] - triangle[0], triangle[2] - triangle[0]);
				if (area == 0.0f)
					continue;
				for (int y = std::max(static_cast<int>(low.y), 0); y <= std::min(static_cast<int>(high.y), c_Cells - 1); y++)
				{
					for (int x = std::max(static_cast<int>(low.x), 0); x <= std::min(static_cast<int>(high.x), c_Cells - 1); x++)
					{
						const glm::vec2 offset = getMiddle(x, y) - triangle[0];
						const float shareB = Cross(offset, triangle[2] - triangle[0]) / area;
						const float shareC = Cross(triangle[1] - triangle[0], offset) / area;
						if (shareB >= -1.0e-4f && shareC >= -1.0e-4f && shareB + shareC <= 1.0f + 1.0e-4f)
							covered[static_cast<size_t>(y) * c_Cells + static_cast<size_t>(x)] = true;
					}
				}
			}
			std::vector<glm::vec2> places;
			for (int y = 0; y < c_Cells; y++)
			{
				for (int x = 0; x < c_Cells; x++)
				{
					if (!covered[static_cast<size_t>(y) * c_Cells + static_cast<size_t>(x)])
						places.push_back(getMiddle(x, y));
				}
			}
			if (places.size() > c_Places)
			{
				for (size_t index = 0; index < c_Places; index++)
					places[index] = places[index * places.size() / c_Places];
				places.resize(c_Places);
			}
			return places;
		}

		// Of what lies within `thickness` of the plane at each of the places from `first` on the uppermost: the one that is seen. Another puddle's
		// disc runs on under the ground there.
		std::vector<const SceneFront*> GetUppermost(std::span<const SceneFront> fronts, size_t first, float thickness)
		{
			std::vector<const SceneFront*> uppermost;
			for (const SceneFront& front : fronts)
			{
				if (front.Point < first || !front.OnTriangle || std::abs(front.Height) >= thickness)
					continue;
				if (uppermost.empty() || uppermost.back()->Point != front.Point)
					uppermost.push_back(&front);
				else if (front.Height > uppermost.back()->Height)
					uppermost.back() = &front;
			}
			return uppermost;
		}

		// What else lies in the rectangle's plane, beside the face and in the places it leaves free, and would take the reflection: the
		// lowest roughness there. Null: nothing.
		std::optional<float> FindRoughnessBeside(Scene& scene, AssetManagerBase& manager, const PlanarReflectionOrder::Plane& plane, const std::vector<glm::vec2>& freePlaces,
			float thickness, float roughest)
		{
			constexpr int c_PerEdge = 4;
			std::vector<glm::vec3> places;
			for (const glm::vec2& place : freePlaces)
				places.push_back(GetPlace(plane, place * 2.0f - 1.0f));
			AddPlacesBeside(plane, c_PerEdge, places);
			std::optional<float> lowest;
			const std::vector<SceneFront> fronts = SceneQuery::FindFronts(scene, places, plane.Normal, thickness);
			for (const SceneFront* front : GetUppermost(fronts, 0, thickness))
			{
				const MeshRendererComponent* renderer = front->FrontEntity.TryGetComponent<MeshRendererComponent>();
				const Ref<Mesh> mesh = renderer ? manager.GetAsset<Mesh>(renderer->Mesh) : nullptr;
				if (!mesh || GetTiltDegrees(front->Normal, plane.Normal) >= c_NoTiltDegrees)
					continue;
				const MaterialLook look = LookAt(manager, GetDrawnMaterial(*renderer, *mesh, front->Submesh));
				if (look.Takes && !look.Loading && look.Roughness < roughest)
					lowest = std::min(lowest.value_or(1.0f), look.Roughness);
			}
			return lowest;
		}

	}

	namespace PlanarReflectionFit
	{

		Result FitToSurface(Scene& scene, Entity surface, Entity parent, const FaceChoice& choice, const PlanarReflectionComponent& component)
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

			const glm::mat3 toWorldAxes(world);
			std::optional<Triangle> seed = FindSeed(*mesh, toWorldAxes, choice, origin);
			// Nothing turned the way that was asked for: a one-sided panel seen from behind still has its one face.
			if (!seed && !choice.Direction)
				seed = FindSeed(*mesh, toWorldAxes, { choice.Point, std::nullopt, std::nullopt }, origin);
			if (!seed)
			{
				bool any = false;
				ForEachTriangle(*mesh, toWorldAxes, [&any](const Triangle&) { any = true; });
				result.Error = any ? fmt::format("No face of '{}' looks that way", name) : fmt::format("The mesh of '{}' has no triangles to fit to", name);
				return result;
			}
			const glm::vec3 seedTangent = GetTangent(seed->Normal);
			const std::vector<FaceTriangle> face = GatherFace(*mesh, toWorldAxes, *seed, seedTangent, glm::cross(seedTangent, seed->Normal));

			// The roughest of the face's materials that take a reflection: what the plane has to show.
			float ownRoughness = 0.0f;
			std::vector<uint32_t> submeshes;
			for (const FaceTriangle& triangle : face)
			{
				if (std::find(submeshes.begin(), submeshes.end(), triangle.Submesh) == submeshes.end())
					submeshes.push_back(triangle.Submesh);
			}
			for (const uint32_t submesh : submeshes)
			{
				const MaterialLook look = LookAt(*manager, GetDrawnMaterial(*renderer, *mesh, submesh));
				if (look.Loading)
				{
					result.Loading = true;
					result.Error = fmt::format("The material of '{}' is still loading", name);
					return result;
				}
				if (look.Takes)
					ownRoughness = std::max(ownRoughness, look.Roughness);
			}

			// The face's direction, by the areas; its first triangle's where they all agree, which is exact.
			glm::vec3 normal(0.0f);
			float leastAgreement = 1.0f;
			for (const FaceTriangle& triangle : face)
			{
				normal += triangle.Normal * triangle.Area;
				leastAgreement = std::min(leastAgreement, glm::dot(triangle.Normal, seed->Normal));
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
			for (const FaceTriangle& triangle : face)
			{
				for (const uint32_t vertex : triangle.Vertices)
				{
					const glm::vec3 position = meshToParent * mesh->GetPositions()[vertex] + meshOffset;
					const float height = glm::dot(up, position);
					lowest = std::min(lowest, height);
					highest = std::max(highest, height);
					weightedHeight += height * triangle.Area / 3.0f;
					points.push_back({ glm::dot(right, position), glm::dot(back, position) });
				}
				area += triangle.Area;
			}
			// What a unit along the plane's normal is in the world, to measure how flat the face is in meters.
			const float unit = std::abs(glm::dot(toWorld * up, normal));
			Fit fit;
			const bool exact = (highest - lowest) * unit <= c_ExactHeight;
			const float height = exact ? 0.5f * (lowest + highest) : weightedHeight / area;

			const Bounds bounds = GetTightBounds(points);
			const glm::vec3 axisX = right * bounds.Along.x + back * bounds.Along.y;
			const glm::vec3 axisZ = glm::cross(axisX, up);
			fit.Local.Translation = right * bounds.Center.x + back * bounds.Center.y + up * height;
			fit.Local.Rotation = glm::normalize(glm::quat_cast(glm::mat3(axisX, up, axisZ)));
			fit.Local.Scale = glm::vec3(1.0f);
			fit.Size = glm::max(bounds.Size, glm::vec2(PlanarReflectionComponent::c_MinSize));
			if (!IsFinite(fit.Local.Translation) || !std::isfinite(fit.Size.x) || !std::isfinite(fit.Size.y))
			{
				result.Error = fmt::format("The surface of '{}' has no finite size", name);
				return result;
			}

			// Whether the reflection ends where the face does. What lies beside it counts as the component's default takes it, or as this one does
			// if it takes more, so that a second fit decides the same after the first has lowered MaxRoughness.
			PlanarReflectionOrder::Plane plane;
			if (GetPlane(scene, parent, fit, plane))
			{
				const glm::vec2 across(-bounds.Along.y, bounds.Along.x);
				const auto toRectangle = [&](const glm::vec2& point)
				{
					const glm::vec2 offset = point - bounds.Center;
					return glm::vec2(glm::dot(offset, bounds.Along), glm::dot(offset, across)) / fit.Size + 0.5f;
				};
				std::vector<std::array<glm::vec2, 3>> corners;
				corners.reserve(face.size());
				for (size_t index = 0; index + 2 < points.size(); index += 3)
					corners.push_back({ toRectangle(points[index]), toRectangle(points[index + 1]), toRectangle(points[index + 2]) });
				const float most = PlanarReflectionComponent().MaxRoughness;
				// The same material beside a face that is still too rough: both will be made smooth together.
				constexpr float c_SameRoughness = 0.02f;
				const std::optional<float> beside = FindRoughnessBeside(scene, *manager, plane, FindFreePlaces(corners), std::max(component.Thickness, c_FlatHeight),
					std::max(std::max(component.MaxRoughness, most), ownRoughness + c_SameRoughness));
				fit.Framed = exact && !beside;
				// The lowest that still shows the whole reflection on the face, to two decimals.
				constexpr float c_LeastMaxRoughness = 0.1f;
				const float needed = std::max(std::ceil(ownRoughness / c_WholeRoughness * 100.0f) / 100.0f, c_LeastMaxRoughness);
				if (beside && needed < most && *beside >= needed)
					fit.MaxRoughness = needed;
			}
			result.Face = fit;
			return result;
		}

		void Apply(Entity entity, const Fit& fit)
		{
			entity.GetComponent<TransformComponent>() = fit.Local;
			entity.MarkModified<TransformComponent>();
			const PlanarReflectionComponent defaults;
			PlanarReflectionComponent& component = entity.GetComponent<PlanarReflectionComponent>();
			component.Size = fit.Size;
			// A fade at the edge of a framed mirror would show the probes' light along it; without one a reflection that ends on a floor that
			// goes on would end at a line.
			if (component.BlendDistance == defaults.BlendDistance || component.BlendDistance == 0.0f)
				component.BlendDistance = fit.Framed ? 0.0f : defaults.BlendDistance;
			if (fit.MaxRoughness && component.MaxRoughness == defaults.MaxRoughness)
				component.MaxRoughness = *fit.MaxRoughness;
			entity.MarkModified<PlanarReflectionComponent>();
		}

		Entity FindCovering(Scene& scene, Entity parent, const Fit& fit)
		{
			constexpr float c_SameDegrees = 5.0f;
			constexpr float c_Inset = 0.9f; // Of the rectangle: what is as good as covered
			PlanarReflectionOrder::Plane wanted;
			if (!GetPlane(scene, parent, fit, wanted))
				return Entity();
			for (auto [handle, component] : scene.GetRegistry().view<PlanarReflectionComponent>().each())
			{
				const Entity entity(handle, &scene);
				PlanarReflectionOrder::Plane plane;
				if (!scene.IsActiveInHierarchy(entity) || !PlanarReflectionOrder::MakePlane(scene.GetWorldTransform(entity), component.Size, plane)
					|| GetTiltDegrees(plane.Normal, wanted.Normal) > c_SameDegrees)
					continue;
				bool covers = true;
				for (const glm::vec2 place : { glm::vec2(-1.0f, -1.0f), glm::vec2(1.0f, -1.0f), glm::vec2(1.0f, 1.0f), glm::vec2(-1.0f, 1.0f) })
				{
					const glm::dvec3 at = wanted.Center + glm::dvec3((wanted.HalfX * place.x + wanted.HalfZ * place.y) * c_Inset);
					const glm::vec3 offset(at - plane.Center);
					covers = covers && std::abs(PlanarReflectionOrder::GetDistance(plane, at)) <= c_FlatHeight
						&& std::abs(glm::dot(offset, plane.HalfX)) <= glm::dot(plane.HalfX, plane.HalfX) && std::abs(glm::dot(offset, plane.HalfZ)) <= glm::dot(plane.HalfZ, plane.HalfZ);
				}
				if (covers)
					return entity;
			}
			return Entity();
		}

		bool IsSurface(Scene& scene, Entity entity)
		{
			const MeshRendererComponent* renderer = entity ? entity.TryGetComponent<MeshRendererComponent>() : nullptr;
			AssetManagerBase* manager = scene.GetAssetManager();
			if (!renderer || !renderer->Mesh.IsValid() || !manager)
				return false;
			const Ref<Mesh> mesh = manager->GetAsset<Mesh>(renderer->Mesh);
			return mesh ? !mesh->IsSkinned() : manager->IsHandleValid(renderer->Mesh) && manager->GetAssetState(renderer->Mesh) != AssetState::Failed;
		}

		std::optional<NearSurface> FindSurface(Scene& scene, const glm::vec3& center, const glm::vec3& normal, const glm::vec3& halfX, const glm::vec3& halfZ)
		{
			const std::array<glm::vec3, 5> places = { center, center + 0.5f * (halfX + halfZ), center + 0.5f * (halfX - halfZ), center - 0.5f * (halfX + halfZ),
				center - 0.5f * (halfX - halfZ) };
			for (const SceneFront& front : SceneQuery::FindFronts(scene, places, normal, c_SearchDistance))
			{
				if (!front.MeshMissing && IsSurface(scene, front.FrontEntity))
					return NearSurface { front.FrontEntity, places[front.Point] + normal * front.Height, front.Normal, front.Height };
			}
			return std::nullopt;
		}

		SurfaceReport JudgeSurface(Scene& scene, Entity entity)
		{
			const PlanarReflectionComponent* component = entity ? entity.TryGetComponent<PlanarReflectionComponent>() : nullptr;
			PlanarReflectionOrder::Plane plane;
			AssetManagerBase* manager = scene.GetAssetManager();
			if (!component || !manager || !PlanarReflectionOrder::MakePlane(scene.GetWorldTransform(entity), component->Size, plane))
				return {}; // The state says that it has no area

			std::vector<glm::vec3> places;
			for (const glm::vec2 place : { glm::vec2(0.0f), glm::vec2(0.5f, 0.5f), glm::vec2(0.5f, -0.5f), glm::vec2(-0.5f, 0.5f), glm::vec2(-0.5f, -0.5f) })
				places.push_back(GetPlace(plane, place));
			const size_t inside = places.size();
			constexpr int c_PerEdge = 2;
			AddPlacesBeside(plane, c_PerEdge, places);

			// Of what lies in the plane the first that shows the reflection, else the one nearest to showing it: SurfaceProblem's order.
			std::optional<SurfaceReport> shown;
			std::optional<SurfaceReport> worst;
			std::optional<SurfaceReport> beside; // The nearest that lies beyond the Thickness
			bool loading = false;
			const std::vector<SceneFront> fronts = SceneQuery::FindFronts(scene, places, plane.Normal, std::max(c_SearchDistance, component->Thickness));
			for (const SceneFront& front : fronts)
			{
				const MeshRendererComponent* renderer = front.FrontEntity.TryGetComponent<MeshRendererComponent>();
				if (front.MeshMissing || !renderer || front.Point >= inside)
					continue;
				const Ref<Mesh> mesh = front.OnTriangle ? manager->GetAsset<Mesh>(renderer->Mesh) : nullptr;
				if (!mesh)
				{
					// Its bounds stand in: they reach the plane where they are entered above its lower side.
					loading = loading || front.Height >= -component->Thickness;
					continue;
				}
				SurfaceReport found;
				found.Surface = front.FrontEntity.GetUUID();
				found.Name = front.FrontEntity.GetName();
				found.Height = front.Height;
				found.TiltDegrees = GetTiltDegrees(front.Normal, plane.Normal);
				if (std::abs(front.Height) >= component->Thickness)
				{
					if (!beside && !mesh->IsSkinned())
					{
						found.Problem = SurfaceProblem::OffPlane;
						beside = found;
					}
					continue;
				}
				const MaterialLook look = LookAt(*manager, GetDrawnMaterial(*renderer, *mesh, front.Submesh));
				found.Roughness = look.Roughness;
				found.RoughnessMapped = look.RoughnessMapped;
				found.Metallic = look.Metallic;
				found.Reflectance = look.Reflectance;
				found.Rippling = look.Rippling;
				found.SingleMaterial = GetMaterials(*renderer, *mesh).size() == 1;
				if (found.TiltDegrees > c_WholeTiltDegrees)
				{
					found.Problem = SurfaceProblem::Tilted;
				}
				else if (look.Loading)
				{
					loading = true;
					continue;
				}
				else if (!look.Takes)
				{
					found.Problem = look.Problem;
				}
				else if (look.Roughness >= component->MaxRoughness)
				{
					found.Problem = SurfaceProblem::TooRough;
				}
				else if (std::abs(front.Height) > component->Thickness * c_WholeThickness)
				{
					found.Problem = SurfaceProblem::Fading;
				}
				else
				{
					if (!shown)
						shown = found;
					continue;
				}
				if (!worst || found.Problem > worst->Problem)
					worst = found;
			}
			if (shown)
			{
				for (const SceneFront* front : GetUppermost(fronts, inside, component->Thickness))
				{
					const MeshRendererComponent* renderer = front->FrontEntity.TryGetComponent<MeshRendererComponent>();
					const Ref<Mesh> mesh = renderer ? manager->GetAsset<Mesh>(renderer->Mesh) : nullptr;
					if (!mesh || GetTiltDegrees(front->Normal, plane.Normal) > c_WholeTiltDegrees)
						continue;
					const MaterialLook look = LookAt(*manager, GetDrawnMaterial(*renderer, *mesh, front->Submesh));
					shown->Continues = shown->Continues || (look.Takes && !look.Loading && look.Roughness < component->MaxRoughness);
				}
				return *shown;
			}
			SurfaceReport report;
			if (loading)
				report.Problem = SurfaceProblem::Loading;
			else if (worst)
				report = *worst;
			else if (beside)
				report = *beside;
			else
				report.Problem = SurfaceProblem::Missing;
			return report;
		}

		std::string Describe(const SurfaceReport& report)
		{
			const std::string& name = report.Name;
			switch (report.Problem)
			{
				case SurfaceProblem::None:
				case SurfaceProblem::Loading:
					return {};
				case SurfaceProblem::Missing:
					return "No surface lies here to show the reflection: move it onto a floor, a wall or water, its green axis pointing out of the surface, then Fit to Surface";
				case SurfaceProblem::OffPlane:
					return fmt::format("Nothing lies in its plane, so nothing shows it: the nearest surface, '{}', is {:.2f} m {}. Fit to Surface puts it there", name,
						std::abs(report.Height), report.Height > 0.0f ? "in front of it" : "behind it");
				case SurfaceProblem::Tilted:
					return fmt::format("'{}' is turned {:.0f} degrees from it, so it shows little or nothing: Fit to Surface lays it flat", name, report.TiltDegrees);
				case SurfaceProblem::Transparent:
					return fmt::format("The material of '{}' is transparent. Clear water and glass do not show planes yet: use an opaque material (dark and smooth "
						"for water)", name);
				case SurfaceProblem::Unlit:
					return fmt::format("The material of '{}' is unlit, so it reflects nothing: turn Unlit off", name);
				case SurfaceProblem::TooRough:
					if (report.RoughnessMapped)
					{
						return fmt::format("'{}' is too rough to mirror (roughness {:.2g} on average, by its Roughness Map): lower the material's Roughness, which "
							"multiplies the map, or raise Max Roughness for a blurred reflection", name, report.Roughness);
					}
					return fmt::format("'{}' is too rough to mirror (roughness {:.2g}): lower its Roughness, or raise Max Roughness for a blurred reflection", name,
						report.Roughness);
				case SurfaceProblem::Fading:
					return fmt::format("'{}' lies {:.3f} m {}, at the end of its Thickness, where the reflection fades out: Fit to Surface, or raise Thickness", name,
						std::abs(report.Height), report.Height > 0.0f ? "in front of it" : "behind it");
			}
			return {};
		}

		std::string DescribeEdge(const SurfaceReport& report)
		{
			if (report.Problem != SurfaceProblem::None || !report.Continues)
				return {};
			return "The surface goes on beyond it, without the reflection: enlarge it with the Resize tool, or let it end at a wall or where the material changes";
		}

		float GetReflectance(const SurfaceReport& report, float cosine)
		{
			return report.Reflectance + (1.0f - report.Reflectance) * std::pow(1.0f - std::clamp(cosine, 0.0f, 1.0f), 5.0f);
		}

		std::string DescribeFaint(const SurfaceReport& report, float cosine)
		{
			constexpr float c_Faint = 0.08f; // Twice what glass, water and paint reflect head-on
			const float reflectance = GetReflectance(report, cosine);
			if (report.Problem != SurfaceProblem::None || !report.Surface.IsValid() || report.Rippling || report.Metallic >= 0.5f || reflectance >= c_Faint)
				return {};
			return fmt::format("'{}' is not metallic, so from here it reflects only {:.0f}% of the light: more at a low angle, as floors and water do. A mirror needs Metallic 1",
				report.Name, 100.0f * reflectance);
		}

	}

}
