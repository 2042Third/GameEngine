#include "Editor/RoomFit.h"

#include "Editor/SceneRaycast.h"

#include <Strata/Math/Ray.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace Strata
{

	namespace
	{

		// The rays toward a face: its axis tilted toward the face's edges by these slopes along each of the two other axes
		// (49 rays). The tilted rays find the wall where the axis itself leaves through a window or a doorway, or meets a
		// cupboard; at 0.3 a ray from the middle of a 4 m high room still meets a wall 6 m away above the floor, and the steeper
		// ones meet the floor or the ceiling instead (which face the probe along another axis: left out).
		constexpr float c_Slopes[] = { -0.45f, -0.3f, -0.15f, 0.0f, 0.15f, 0.3f, 0.45f };
		// A hit counts for a face only on a surface facing the probe along the face's axis (within about 26 degrees): rays
		// tilted toward the floor or a side wall meet those, which belong to other faces.
		constexpr float c_MinFacing = 0.9f;
		// A surface between this and c_MinFacing is a slope (a pitched roof) a face looks at; one turned further (a floor seen by a
		// wall's face) is merely beside the face, as the ground beside an open space.
		constexpr float c_MinSlopeFacing = 0.5f;
		// Hits within this many meters of each other along the axis are one surface (a wall), the most rays' surface the face's.
		constexpr float c_SurfaceTolerance = 0.05f;
		// How many other things the ray back from beyond a wall may pass before it gives up looking for the wall's far side.
		constexpr int c_MaxBackRayPasses = 4;

		struct Candidate
		{
			float Inner = 0.0f;
			bool OnTriangle = true;
			bool MeshMissing = false;
			bool BackFace = false;
			Entity Surface;
			glm::vec3 Point = glm::vec3(0.0f);
		};

		// The wall's thickness at `point` on its inner surface, measured by a ray back along -`axis` from c_MaxThickness beyond
		// it: the distance to the wall's far side where the ray meets the wall first; c_MaxThickness when it meets nothing within
		// (a thicker wall) or starts inside the wall (a solid thicker than that); 0 when the wall has no far side (a plane or a
		// one-sided mesh, whose inner surface the ray meets from behind); c_AssumedThickness when it meets only other things.
		float MeasureThickness(Scene& scene, const glm::vec3& point, const glm::vec3& axis, Entity wall, std::vector<Entity>& ignore)
		{
			const size_t probeEntries = ignore.size();
			const Ray back(point + axis * RoomFit::c_MaxThickness, -axis);
			float thickness = RoomFit::c_MaxThickness;
			for (int pass = 0; pass <= c_MaxBackRayPasses; pass++)
			{
				const std::optional<SceneRayHit> hit = SceneRaycast::Cast(scene, back, RoomFit::c_MaxThickness + 1.0e-3f, ignore);
				if (!hit)
				{
					thickness = ignore.size() > probeEntries ? RoomFit::c_AssumedThickness : RoomFit::c_MaxThickness;
					break;
				}
				if (hit->HitEntity == wall)
				{
					const float measured = RoomFit::c_MaxThickness - hit->Distance;
					if (measured > 1.0e-3f)
					{
						thickness = std::max(measured, RoomFit::c_MinThickness);
						break;
					}
					// The inner surface itself, from behind. Inside a solid a ray onward along `axis` meets the solid's far side
					// from within (its back); past a plane it meets nothing of it.
					const std::optional<SceneRayHit> onward = SceneRaycast::Cast(scene, Ray(back.Origin, axis), RoomFit::c_MaxDistance, ignore);
					thickness = onward && onward->HitEntity == wall && onward->BackFace ? RoomFit::c_MaxThickness : 0.0f;
					break;
				}
				ignore.push_back(hit->HitEntity);
				thickness = RoomFit::c_AssumedThickness;
			}
			ignore.resize(probeEntries);
			return thickness;
		}

		float Median(std::vector<float> values)
		{
			std::sort(values.begin(), values.end());
			const size_t middle = values.size() / 2;
			return values.size() % 2 == 1 ? values[middle] : 0.5f * (values[middle - 1] + values[middle]);
		}

		// The world direction a face looks along, for messages: "up", "down", or the nearest horizontal axis ("+X").
		std::string DescribeDirection(const glm::vec3& direction)
		{
			const glm::vec3 size = glm::abs(direction);
			if (size.y >= size.x && size.y >= size.z)
				return direction.y > 0.0f ? "up" : "down";
			if (size.x >= size.z)
				return direction.x > 0.0f ? "+X" : "-X";
			return direction.z > 0.0f ? "+Z" : "-Z";
		}

		// "its box's +X face (toward -Z)" when the box is turned, "its box's +X face" when the face looks along its own world axis.
		std::string DescribeFace(uint32_t face, const glm::vec3& direction)
		{
			const std::string world = DescribeDirection(direction);
			const std::string name = RoomFit::GetFaceName(face);
			const bool same = (world == "up" && name == "+Y") || (world == "down" && name == "-Y") || world == name;
			return same ? fmt::format("its box's {} face", name) : fmt::format("its box's {} face (toward {})", name, world);
		}

	}

	namespace RoomFit
	{

		const char* GetFaceName(uint32_t face)
		{
			constexpr const char* c_Names[c_FaceCount] = { "+X", "-X", "+Y", "-Y", "+Z", "-Z" };
			return face < c_FaceCount ? c_Names[face] : "?";
		}

		FitResult FitProbe(Scene& scene, Entity probe)
		{
			FitResult result;
			if (!probe || probe.GetScene() != &scene)
			{
				result.Error = "The probe is not an entity of the scene";
				return result;
			}
			const glm::mat4 world = scene.GetWorldTransform(probe);
			const glm::vec3 origin(world[3]);
			glm::vec3 axes[3];
			for (int axis = 0; axis < 3; axis++)
			{
				const glm::vec3 column(world[axis]);
				const float length = glm::length(column);
				if (!std::isfinite(length) || length <= 1.0e-6f)
				{
					result.Error = fmt::format("'{}' has a zero or infinite scale: its box has no axes", probe.GetName());
					return result;
				}
				axes[axis] = column / length;
			}
			if (!std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z))
			{
				result.Error = fmt::format("'{}' stands at no finite position", probe.GetName());
				return result;
			}

			// The probe and what it holds are no walls.
			std::vector<Entity> ignore = { probe };
			BoxFit box;
			std::vector<Candidate> candidates;
			Entity missingSurface;
			for (uint32_t face = 0; face < c_FaceCount; face++)
			{
				const int axisIndex = static_cast<int>(face / 2);
				const glm::vec3 axis = axes[axisIndex] * (face % 2 == 0 ? 1.0f : -1.0f);
				const glm::vec3& tangent = axes[(axisIndex + 1) % 3];
				const glm::vec3& bitangent = axes[(axisIndex + 2) % 3];
				candidates.clear();
				uint32_t slanted = 0; // Rays that met a surface turned away from the face's axis (a pitched roof, a slope)
				for (const float u : c_Slopes)
				{
					for (const float v : c_Slopes)
					{
						const Ray ray(origin, axis + tangent * u + bitangent * v);
						const std::optional<SceneRayHit> hit = SceneRaycast::Cast(scene, ray, c_MaxDistance, ignore);
						if (!hit)
							continue;
						const float facing = glm::dot(hit->Normal, -axis);
						if (facing < c_MinFacing)
						{
							if (facing >= c_MinSlopeFacing)
								slanted++;
							continue;
						}
						Candidate candidate;
						candidate.Inner = glm::dot(hit->Point - origin, axis);
						candidate.OnTriangle = hit->OnTriangle;
						candidate.MeshMissing = hit->MeshMissing;
						candidate.BackFace = hit->BackFace;
						candidate.Surface = hit->HitEntity;
						candidate.Point = hit->Point;
						candidates.push_back(candidate);
					}
				}
				const glm::vec3 worldDirection = glm::normalize(axis);
				if (candidates.empty())
				{
					if (slanted > 0)
					{
						result.Error = fmt::format("The surfaces toward {} of '{}' slope 26 to 60 degrees (a pitched roof or a slope), which Fit to "
							"Room cannot fit a box face to: size the probe's box yourself, or turn the probe to face them", DescribeFace(face, worldDirection),
							probe.GetName());
						return result;
					}
					result.Error = fmt::format("Not a closed room: nothing within {} m of '{}' toward {}. Fit to Room needs walls, a floor and a "
						"ceiling around the probe; for an open space, size the probe's box yourself (a probe added with Add Component > Reflection "
						"Probe is not fitted)", c_MaxDistance, probe.GetName(),
						DescribeFace(face, worldDirection));
					return result;
				}

				// The surface most rays met (the wall; openings and furniture take a few rays each), the nearer of two alike.
				std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return a.Inner < b.Inner; });
				size_t bestStart = 0;
				size_t bestCount = 0;
				for (size_t start = 0; start < candidates.size(); start++)
				{
					size_t end = start;
					while (end < candidates.size() && candidates[end].Inner <= candidates[start].Inner + c_SurfaceTolerance)
						end++;
					if (end - start > bestCount)
					{
						bestStart = start;
						bestCount = end - start;
					}
				}
				std::vector<float> inners;
				size_t backFaces = 0;
				for (size_t index = bestStart; index < bestStart + bestCount; index++)
				{
					inners.push_back(candidates[index].Inner);
					if (candidates[index].MeshMissing && !result.MeshMissing)
					{
						result.MeshMissing = true;
						missingSurface = candidates[index].Surface;
					}
					else if (!candidates[index].OnTriangle && !candidates[index].MeshMissing)
						result.Loading = true;
					backFaces += candidates[index].BackFace ? 1 : 0;
				}
				// Rays from inside a solid meet the backs of its faces: the probe stands in a wall, not in the room.
				if (2 * backFaces > bestCount)
				{
					const Entity surface = candidates[bestStart].Surface;
					result.Error = fmt::format("'{}' stands inside '{}' (the rays toward {} meet that from behind): move it into the room's open space",
						probe.GetName(), surface ? surface.GetName() : std::string("a mesh"), DescribeFace(face, worldDirection));
					return result;
				}
				FaceFit& fit = box.Faces[face];
				fit.Inner = Median(inners);
				fit.Rays = static_cast<uint32_t>(bestCount);
				if (fit.Inner < c_MinClearance)
				{
					result.Error = fmt::format("'{}' stands {:.3f} m from the surface toward {}: move it into the room's open space", probe.GetName(),
						fit.Inner, DescribeFace(face, worldDirection));
					return result;
				}
				// The wall's thickness where the face's rays met it (furniture, the floor and what the openings showed need none).
				std::vector<float> thicknesses;
				for (size_t index = bestStart; index < bestStart + bestCount; index++)
					thicknesses.push_back(MeasureThickness(scene, candidates[index].Point, axis, candidates[index].Surface, ignore));
				fit.Thickness = Median(thicknesses);
			}
			// A missing mesh first: fitting again cannot help until it is fixed.
			if (result.MeshMissing)
			{
				result.Error = fmt::format("The mesh of '{}' around the probe is missing or failed to load (the rays met its bounds, not its surface): "
					"fix or replace it, then fit again", missingSurface ? missingSurface.GetName() : std::string("an entity"));
				return result;
			}
			if (result.Loading)
			{
				result.Error = "A mesh around the probe is still loading (the rays met its bounds, not its surface): fit it again once it has loaded";
				return result;
			}

			// The blend: 80% of the thinnest wall's half thickness, the floor slab and the ceiling counted as walls (a thin slab with
			// the walls' blend would fade the floor to the sky), walls without a far side left out.
			float thinnest = c_MaxThickness;
			bool measured = false;
			for (const FaceFit& fit : box.Faces)
			{
				if (fit.Thickness > 0.0f)
				{
					thinnest = std::min(thinnest, fit.Thickness);
					measured = true;
				}
			}
			box.BlendDistance = measured ? std::max(c_MinBlendDistance, c_BlendShare * 0.5f * thinnest) : c_MinBlendDistance;
			// Each face at its wall's far side, a margin short of it: what lies in a wall's thickness (a door, a window's frame, a
			// doorway's jambs, lintel and threshold) takes the room's light, two rooms fitted through a doorway overlap there
			// instead of leaving the sky between them, and the outside of the walls lies beyond the face. A face whose wall has no
			// far side lies the blend beyond its surface, so the surface keeps the full weight.
			const float margin = c_FaceMarginShare * box.BlendDistance;
			glm::vec3 center = origin;
			for (int axisIndex = 0; axisIndex < 3; axisIndex++)
			{
				const FaceFit& positive = box.Faces[axisIndex * 2];
				const FaceFit& negative = box.Faces[axisIndex * 2 + 1];
				const float high = positive.Inner + std::max(positive.Thickness - margin, box.BlendDistance);
				const float low = negative.Inner + std::max(negative.Thickness - margin, box.BlendDistance);
				box.HalfSize[axisIndex] = 0.5f * (high + low);
				center += axes[axisIndex] * (0.5f * (high - low));
			}
			box.Center = center;
			box.Rotation = glm::normalize(glm::quat_cast(glm::mat3(axes[0], axes[1], axes[2])));
			result.Box = box;
			return result;
		}

	}

}
