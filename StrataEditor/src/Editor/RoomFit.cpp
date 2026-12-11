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
		// Hits within this many meters of each other along the axis are one surface (a wall), the most rays' surface the face's.
		constexpr float c_SurfaceTolerance = 0.05f;
		// How many other things the ray back from beyond a wall may pass before it gives up looking for the wall's far side.
		constexpr int c_MaxBackRayPasses = 4;

		struct Candidate
		{
			float Inner = 0.0f;
			float Thickness = 0.0f;
			bool OnTriangle = true;
			bool BackFace = false;
			Entity Surface;
		};

		// The wall's thickness at `point` on its inner surface, measured by a ray back along -`axis` from c_MaxThickness beyond
		// it: the wall's far side where the ray meets the wall again first, else c_MaxThickness (nothing within: a wall thicker
		// than that, or the ray met the inner surface itself from behind), else c_AssumedThickness (only other things met).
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
					thickness = measured <= 1.0e-3f ? RoomFit::c_MaxThickness : std::max(measured, RoomFit::c_MinThickness);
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

		// The world direction a face looks along, named for messages ("up", "west (-X)").
		std::string DescribeDirection(const glm::vec3& direction)
		{
			const glm::vec3 size = glm::abs(direction);
			if (size.y >= size.x && size.y >= size.z)
				return direction.y > 0.0f ? "up" : "down";
			if (size.x >= size.z)
				return direction.x > 0.0f ? "+X" : "-X";
			return direction.z > 0.0f ? "+Z" : "-Z";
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
			for (uint32_t face = 0; face < c_FaceCount; face++)
			{
				const int axisIndex = static_cast<int>(face / 2);
				const glm::vec3 axis = axes[axisIndex] * (face % 2 == 0 ? 1.0f : -1.0f);
				const glm::vec3& tangent = axes[(axisIndex + 1) % 3];
				const glm::vec3& bitangent = axes[(axisIndex + 2) % 3];
				candidates.clear();
				for (const float u : c_Slopes)
				{
					for (const float v : c_Slopes)
					{
						const Ray ray(origin, axis + tangent * u + bitangent * v);
						const std::optional<SceneRayHit> hit = SceneRaycast::Cast(scene, ray, c_MaxDistance, ignore);
						if (!hit || glm::dot(hit->Normal, -axis) < c_MinFacing)
							continue;
						Candidate candidate;
						candidate.Inner = glm::dot(hit->Point - origin, axis);
						candidate.OnTriangle = hit->OnTriangle;
						candidate.BackFace = hit->BackFace;
						candidate.Surface = hit->HitEntity;
						candidate.Thickness = MeasureThickness(scene, hit->Point, axis, hit->HitEntity, ignore);
						candidates.push_back(candidate);
					}
				}
				const glm::vec3 worldDirection = glm::normalize(axis);
				if (candidates.empty())
				{
					result.Error = fmt::format("Not a closed room: nothing within {} m of '{}' toward its box's {} face ({}). Fit to Room needs walls, "
						"a floor and a ceiling around the probe", c_MaxDistance, probe.GetName(), GetFaceName(face), DescribeDirection(worldDirection));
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
				std::vector<float> thicknesses;
				size_t backFaces = 0;
				for (size_t index = bestStart; index < bestStart + bestCount; index++)
				{
					inners.push_back(candidates[index].Inner);
					thicknesses.push_back(candidates[index].Thickness);
					result.Loading = result.Loading || !candidates[index].OnTriangle;
					backFaces += candidates[index].BackFace ? 1 : 0;
				}
				// Rays from inside a solid meet the backs of its faces: the probe stands in a wall, not in the room.
				if (2 * backFaces > bestCount)
				{
					const Entity surface = candidates[bestStart].Surface;
					result.Error = fmt::format("'{}' stands inside '{}' (the rays toward its box's {} face meet that from behind): move it into the room's "
						"open space", probe.GetName(), surface ? surface.GetName() : std::string("a mesh"), GetFaceName(face));
					return result;
				}
				FaceFit& fit = box.Faces[face];
				fit.Inner = Median(inners);
				fit.Thickness = Median(thicknesses);
				fit.Rays = static_cast<uint32_t>(bestCount);
				if (fit.Inner < c_MinClearance)
				{
					result.Error = fmt::format("'{}' stands {:.3f} m from the surface toward its box's {} face ({}): move it into the room's open space",
						probe.GetName(), fit.Inner, GetFaceName(face), DescribeDirection(worldDirection));
					return result;
				}
			}
			if (result.Loading)
			{
				result.Error = "A mesh around the probe is still loading (the rays met its bounds, not its surface): fit it again once it has loaded";
				return result;
			}

			// Each face in its wall's middle: the box spans from the middle behind -axis to the middle behind +axis.
			float thinnest = c_MaxThickness;
			glm::vec3 center = origin;
			for (int axisIndex = 0; axisIndex < 3; axisIndex++)
			{
				const FaceFit& positive = box.Faces[axisIndex * 2];
				const FaceFit& negative = box.Faces[axisIndex * 2 + 1];
				const float high = positive.Inner + 0.5f * positive.Thickness;
				const float low = negative.Inner + 0.5f * negative.Thickness;
				box.HalfSize[axisIndex] = 0.5f * (high + low);
				center += axes[axisIndex] * (0.5f * (high - low));
				thinnest = std::min({ thinnest, positive.Thickness, negative.Thickness });
			}
			box.Center = center;
			box.Rotation = glm::normalize(glm::quat_cast(glm::mat3(axes[0], axes[1], axes[2])));
			// The room's surfaces lie half a wall inside the faces: a blend within that keeps their full weight, the floor slab and
			// the ceiling counted as walls (a thin slab with the walls' blend would fade the floor to the sky).
			box.BlendDistance = std::max(c_MinBlendDistance, c_BlendShare * 0.5f * thinnest);
			result.Box = box;
			return result;
		}

	}

}
