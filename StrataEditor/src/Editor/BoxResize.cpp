#include "Editor/BoxResize.h"

#include "Editor/EditorContext.h"
#include "Editor/SceneEdit.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Core/Log.h>
#include <Strata/Math/Math.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace Strata
{

	namespace
	{

		// Two members are turned alike (and share a box along their axes) when their rotations differ by less than this
		// (the cosine of half the angle between them: about a tenth of a degree).
		constexpr float c_SameRotationDot = 0.9999995f;
		// The off-diagonal share of a fitted matrix below which a child keeps its rotation exactly (only its scale changes).
		constexpr float c_FitTolerance = 1e-4f;
		// A size this close to the box's, relative to it, is the box's: a typed size equal to the measured one, which float
		// rounding of the measure leaves a few units in the last place off, puts the box back exactly.
		constexpr float c_SameSizeTolerance = 1e-6f;

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		bool IsFinite(const glm::mat4& matrix)
		{
			for (int column = 0; column < 4; column++)
			{
				if (!std::isfinite(matrix[column].x) || !std::isfinite(matrix[column].y) || !std::isfinite(matrix[column].z) || !std::isfinite(matrix[column].w))
					return false;
			}
			return true;
		}

		bool IsFinite(const TransformComponent& transform)
		{
			return IsFinite(transform.Translation) && IsFinite(transform.Scale) && std::isfinite(transform.Rotation.x) && std::isfinite(transform.Rotation.y)
				&& std::isfinite(transform.Rotation.z) && std::isfinite(transform.Rotation.w);
		}

		glm::vec3 Unit(int axis)
		{
			glm::vec3 unit(0.0f);
			unit[axis] = 1.0f;
			return unit;
		}

		// The coordinate along the axis of the plane that stays: the opposite face, or the center for Both.
		float GetPivot(const AABB& bounds, int axis, BoxResize::Side side)
		{
			switch (side)
			{
				case BoxResize::Side::Max:  return bounds.Min[axis];
				case BoxResize::Side::Min:  return bounds.Max[axis];
				case BoxResize::Side::Both: break;
			}
			return (bounds.Min[axis] + bounds.Max[axis]) * 0.5f;
		}

		// Whether a child is the mirror of its parent's surface: a planar reflection that draws nothing itself, laid along the axes of a
		// parent that draws a mesh (turned freely it would shear). It is as large as that surface, so it goes with it, whatever the other
		// children do.
		bool IsMirrorOfParent(Entity parent, Entity child)
		{
			if (!parent.HasComponent<MeshRendererComponent>() || !child.HasComponent<PlanarReflectionComponent>() || child.HasComponent<MeshRendererComponent>())
				return false;
			const glm::mat3 axes = glm::mat3_cast(child.GetComponent<TransformComponent>().Rotation);
			for (int column = 0; column < 3; column++)
			{
				const glm::vec3 along = glm::abs(axes[column]);
				if (std::max({ along.x, along.y, along.z }) < BoxResize::c_AlignedCosine)
					return false;
			}
			return true;
		}

		// The local transform whose matrix is `local` (under its parent), keeping the start rotation exactly when the matrix
		// only scales along the start's axes (a child kept in place under a parent resized along one of the child's axes, or
		// turned about it); otherwise the nearest translation, rotation and scale (the translation stays exact).
		std::optional<TransformComponent> Fit(const glm::mat4& local, const TransformComponent& start)
		{
			if (!IsFinite(local))
				return std::nullopt;
			const glm::mat3 linear(local);
			const glm::mat3 inStart = glm::transpose(glm::mat3_cast(start.Rotation)) * linear;
			float diagonal = 0.0f;
			float offDiagonal = 0.0f;
			for (int column = 0; column < 3; column++)
			{
				for (int row = 0; row < 3; row++)
				{
					if (column == row)
						diagonal = std::max(diagonal, std::abs(inStart[column][row]));
					else
						offDiagonal = std::max(offDiagonal, std::abs(inStart[column][row]));
				}
			}
			TransformComponent result = start;
			result.Translation = glm::vec3(local[3]);
			if (diagonal > 0.0f && offDiagonal <= c_FitTolerance * diagonal)
			{
				result.Scale = glm::vec3(inStart[0][0], inStart[1][1], inStart[2][2]);
				return IsFinite(result) ? std::optional<TransformComponent>(result) : std::nullopt;
			}
			if (!result.SetTransform(local) || !IsFinite(result))
				return std::nullopt;
			return result;
		}

	}

	namespace BoxResize
	{

		const char* SideToString(Side side)
		{
			switch (side)
			{
				case Side::Min:  return "min";
				case Side::Max:  return "max";
				case Side::Both: return "both";
			}
			return "max";
		}

		std::optional<Side> SideFromString(std::string_view name)
		{
			for (Side side : { Side::Min, Side::Max, Side::Both })
			{
				if (name == SideToString(side))
					return side;
			}
			return std::nullopt;
		}

		const char* SpaceToString(Space space)
		{
			return space == Space::World ? "world" : "local";
		}

		std::optional<Space> SpaceFromString(std::string_view name)
		{
			if (name == "local")
				return Space::Local;
			if (name == "world")
				return Space::World;
			return std::nullopt;
		}

		const char* ChildrenToString(Children children)
		{
			return children == Children::Follow ? "follow" : "keep";
		}

		std::optional<Children> ChildrenFromString(std::string_view name)
		{
			if (name == "keep")
				return Children::Keep;
			if (name == "follow")
				return Children::Follow;
			return std::nullopt;
		}

		const char* AxisToString(int axis)
		{
			switch (axis)
			{
				case 0: return "x";
				case 1: return "y";
				case 2: return "z";
				default: break;
			}
			return "x";
		}

		std::optional<int> AxisFromString(std::string_view name)
		{
			for (int axis = 0; axis < 3; axis++)
			{
				if (name == AxisToString(axis))
					return axis;
			}
			return std::nullopt;
		}

		AABB GetLocalBounds(const Scene& scene, Entity entity, bool* outPending)
		{
			if (outPending)
				*outPending = false;
			if (const MeshRendererComponent* renderer = entity.TryGetComponent<MeshRendererComponent>(); renderer && renderer->Mesh.IsValid())
			{
				if (AssetManagerBase* assets = scene.GetAssetManager())
				{
					// GetAsset never blocks: it requests the load, so a later call may know the mesh.
					if (const Ref<Mesh> mesh = assets->GetAsset<Mesh>(renderer->Mesh); mesh && mesh->GetBounds().IsValid())
						return mesh->GetBounds();
					if (const std::optional<AABB> recorded = assets->GetBounds(renderer->Mesh); recorded && recorded->IsValid())
						return *recorded;
					if (outPending)
						*outPending = true;
				}
			}
			AABB bounds;
			if (const BoxColliderComponent* box = entity.TryGetComponent<BoxColliderComponent>(); box && IsFinite(box->HalfExtents) && IsFinite(box->Offset))
				bounds.Expand(AABB(box->Offset - glm::abs(box->HalfExtents), box->Offset + glm::abs(box->HalfExtents)));
			if (const SphereColliderComponent* sphere = entity.TryGetComponent<SphereColliderComponent>(); sphere && std::isfinite(sphere->Radius) && IsFinite(sphere->Offset))
				bounds.Expand(AABB(sphere->Offset - glm::vec3(std::abs(sphere->Radius)), sphere->Offset + glm::vec3(std::abs(sphere->Radius))));
			if (const CapsuleColliderComponent* capsule = entity.TryGetComponent<CapsuleColliderComponent>();
				capsule && std::isfinite(capsule->Radius) && std::isfinite(capsule->HalfHeight) && IsFinite(capsule->Offset))
			{
				const float radius = std::abs(capsule->Radius);
				const glm::vec3 extent(radius, std::abs(capsule->HalfHeight) + radius, radius);
				bounds.Expand(AABB(capsule->Offset - extent, capsule->Offset + extent));
			}
			// A decal's box: shaping it resizes the box it projects through, measured as the renderer draws it (each side at least
			// DecalComponent::c_MinSize).
			if (const DecalComponent* decal = entity.TryGetComponent<DecalComponent>(); decal && IsFinite(decal->Size))
				bounds.Expand(AABB(-decal->GetBoxSize() * 0.5f, decal->GetBoxSize() * 0.5f));
			// A planar reflection's rectangle, which has no height.
			if (const PlanarReflectionComponent* plane = entity.TryGetComponent<PlanarReflectionComponent>(); plane && std::isfinite(plane->Size.x) && std::isfinite(plane->Size.y))
			{
				const glm::vec2 extent = glm::max(plane->Size, glm::vec2(0.0f)) * 0.5f;
				bounds.Expand(AABB(glm::vec3(-extent.x, 0.0f, -extent.y), glm::vec3(extent.x, 0.0f, extent.y)));
			}
			return bounds;
		}

		////////////////////////////////////////////////////////////////////////////////
		// Layout
		////////////////////////////////////////////////////////////////////////////////

		std::optional<Layout> Layout::Measure(const Scene& scene, std::span<const UUID> entities, const Options& options, std::string* outError,
			bool* outPending)
		{
			if (outPending)
				*outPending = false;
			auto fail = [outError](std::string message) -> std::optional<Layout>
			{
				if (outError)
					*outError = std::move(message);
				return std::nullopt;
			};

			std::vector<Entity> listed;
			std::unordered_set<UUID> seen;
			for (const UUID id : entities)
			{
				const Entity entity = scene.GetEntityByUUID(id);
				if (!entity)
					return fail(fmt::format("No entity {}", id.ToString()));
				if (seen.insert(id).second)
					listed.push_back(entity);
			}
			if (listed.empty())
				return fail("No entities to resize");

			// Following children move with their parents: resizing them too would apply the change twice.
			if (options.ChildrenMode == Children::Follow)
			{
				std::vector<Entity> topmost;
				for (Entity entity : listed)
				{
					bool hasListedAncestor = false;
					for (Entity other : listed)
						hasListedAncestor = hasListedAncestor || (other != entity && scene.IsDescendantOf(entity, other));
					if (!hasListedAncestor)
						topmost.push_back(entity);
				}
				listed = std::move(topmost);
			}

			Layout layout;
			layout.m_Options = options;
			layout.m_Space = options.BoxSpace;
			for (Entity entity : listed)
			{
				Member member;
				member.ID = entity.GetUUID();
				const Entity parent = entity.GetParent();
				member.Parent = parent ? parent.GetUUID() : UUID::Null();
				member.StartLocal = entity.GetComponent<TransformComponent>();
				member.StartWorld = scene.GetWorldTransform(entity);
				member.ParentWorld = parent ? scene.GetWorldTransform(parent) : glm::mat4(1.0f);
				member.Depth = scene.GetDepth(entity);
				bool pending = false;
				member.LocalBounds = GetLocalBounds(scene, entity, &pending);
				if (!IsFinite(member.StartWorld) || !IsFinite(member.ParentWorld))
					return fail(fmt::format("'{}' has a transform that is not finite", entity.GetName()));
				const bool ownBox = options.Individually || (listed.size() == 1 && options.BoxSpace == Space::Local);
				// A mesh whose size is not known yet would be measured wrong in any box: wait for it.
				if (pending || (ownBox && !member.LocalBounds.IsValid()))
				{
					if (outPending)
						*outPending = pending;
					return fail(pending ? fmt::format("The size of '{}' is not known yet: its mesh is still loading", entity.GetName())
						: fmt::format("'{}' has no size to resize: it draws no mesh and has no box, sphere or capsule collider, decal or planar reflection", entity.GetName()));
				}
				layout.m_Members.push_back(std::move(member));
			}
			// Parents before their children, so that a child's new place is computed under its parent's new transform.
			std::stable_sort(layout.m_Members.begin(), layout.m_Members.end(), [](const Member& a, const Member& b) { return a.Depth < b.Depth; });

			if (options.Individually || (layout.m_Members.size() == 1 && options.BoxSpace == Space::Local))
			{
				for (size_t index = 0; index < layout.m_Members.size(); index++)
				{
					Member& member = layout.m_Members[index];
					Box box;
					box.Local = true;
					box.Frame = member.StartWorld;
					box.Bounds = member.LocalBounds;
					box.Members.push_back(index);
					member.Box = layout.m_Boxes.size();
					layout.m_Boxes.push_back(std::move(box));
				}
				layout.m_Space = Space::Local;
			}
			else
			{
				// One box around them all: along the axes they share when every one is turned alike, else the world's.
				glm::quat shared(1.0f, 0.0f, 0.0f, 0.0f);
				bool alike = options.BoxSpace == Space::Local;
				for (size_t index = 0; index < layout.m_Members.size() && alike; index++)
				{
					glm::vec3 translation;
					glm::quat rotation;
					glm::vec3 scale;
					if (!Math::DecomposeTransform(layout.m_Members[index].StartWorld, translation, rotation, scale))
					{
						alike = false;
						break;
					}
					if (index == 0)
						shared = glm::normalize(rotation);
					else
						alike = std::abs(glm::dot(shared, glm::normalize(rotation))) > c_SameRotationDot;
				}
				layout.m_Space = alike ? Space::Local : Space::World;
				Box box;
				box.Local = false;
				box.Frame = alike ? glm::mat4_cast(shared) : glm::mat4(1.0f);
				const glm::mat3 toBox = glm::transpose(glm::mat3(box.Frame));
				for (size_t index = 0; index < layout.m_Members.size(); index++)
				{
					Member& member = layout.m_Members[index];
					member.Box = 0;
					box.Members.push_back(index);
					if (member.LocalBounds.IsValid())
					{
						const AABB& local = member.LocalBounds;
						for (int corner = 0; corner < 8; corner++)
						{
							const glm::vec3 point((corner & 1) ? local.Max.x : local.Min.x, (corner & 2) ? local.Max.y : local.Min.y, (corner & 4) ? local.Max.z : local.Min.z);
							box.Bounds.Expand(toBox * glm::vec3(member.StartWorld * glm::vec4(point, 1.0f)));
						}
					}
					else
					{
						box.Bounds.Expand(toBox * glm::vec3(member.StartWorld[3]));
					}
				}
				if (!box.Bounds.IsValid() || !IsFinite(box.Bounds.Min) || !IsFinite(box.Bounds.Max))
					return fail("The entities have no box to resize");
				layout.m_Boxes.push_back(std::move(box));
			}

			// Children of resized entities that are not resized themselves keep their place (Children::Keep), but for the mirrors of their
			// surfaces: those keep their local transforms, and so stretch with them.
			if (options.ChildrenMode == Children::Keep)
			{
				std::unordered_set<UUID> members;
				for (const Member& member : layout.m_Members)
					members.insert(member.ID);
				for (const Member& member : layout.m_Members)
				{
					const Entity entity = scene.GetEntityByUUID(member.ID);
					for (Entity child : entity.GetChildren())
					{
						if (members.contains(child.GetUUID()) || IsMirrorOfParent(entity, child))
							continue;
						layout.m_KeptChildren.push_back({ child.GetUUID(), member.ID, child.GetComponent<TransformComponent>(), scene.GetWorldTransform(child) });
					}
				}
			}
			return layout;
		}

		float Layout::GetSize(size_t box, int axis) const
		{
			const Box& measured = m_Boxes[box];
			const float extent = measured.Bounds.Max[axis] - measured.Bounds.Min[axis];
			return measured.Local ? extent * glm::length(glm::vec3(measured.Frame[axis])) : extent;
		}

		glm::vec3 Layout::GetAxis(size_t box, int axis) const
		{
			const glm::vec3 direction(m_Boxes[box].Frame[axis]);
			const float length = glm::length(direction);
			return length > 0.0f ? direction / length : Unit(axis);
		}

		AABB Layout::GetBounds(size_t box, const std::optional<BoxChange>& change) const
		{
			const Box& measured = m_Boxes[box];
			AABB bounds = measured.Bounds;
			if (!change || change->Axis < 0 || change->Axis > 2 || !std::isfinite(change->Size))
				return bounds;
			// The change of size in the box's own units (a local box's frame carries the entity's scale).
			const int axis = change->Axis;
			const float unit = measured.Local ? glm::length(glm::vec3(measured.Frame[axis])) : 1.0f;
			if (!(unit > 0.0f))
				return bounds;
			const float grown = (change->Size - GetSize(box, axis)) / unit;
			switch (change->MovedSide)
			{
				case Side::Min:  bounds.Min[axis] -= grown; break;
				case Side::Max:  bounds.Max[axis] += grown; break;
				case Side::Both:
					bounds.Min[axis] -= grown * 0.5f;
					bounds.Max[axis] += grown * 0.5f;
					break;
			}
			return bounds;
		}

		glm::vec3 Layout::GetFaceCenter(size_t box, int axis, Side side, const std::optional<BoxChange>& change) const
		{
			const AABB bounds = GetBounds(box, change);
			glm::vec3 point = bounds.GetCenter();
			if (side == Side::Min)
				point[axis] = bounds.Min[axis];
			else if (side == Side::Max)
				point[axis] = bounds.Max[axis];
			return glm::vec3(m_Boxes[box].Frame * glm::vec4(point, 1.0f));
		}

		std::array<glm::vec3, 8> Layout::GetCorners(size_t box, const std::optional<BoxChange>& change) const
		{
			const AABB bounds = GetBounds(box, change);
			std::array<glm::vec3, 8> corners;
			for (int corner = 0; corner < 8; corner++)
			{
				const glm::vec3 point((corner & 1) ? bounds.Max.x : bounds.Min.x, (corner & 2) ? bounds.Max.y : bounds.Min.y, (corner & 4) ? bounds.Max.z : bounds.Min.z);
				corners[corner] = glm::vec3(m_Boxes[box].Frame * glm::vec4(point, 1.0f));
			}
			return corners;
		}

		std::vector<UUID> Layout::GetEntities() const
		{
			std::vector<UUID> ids;
			ids.reserve(m_Members.size() + m_KeptChildren.size());
			for (const Member& member : m_Members)
				ids.push_back(member.ID);
			for (const KeptChild& child : m_KeptChildren)
				ids.push_back(child.ID);
			return ids;
		}

		std::vector<UUID> Layout::GetResizedEntities(int axis) const
		{
			std::vector<UUID> ids;
			for (const Member& member : m_Members)
			{
				if (IsAligned(member, m_Boxes[member.Box], axis, nullptr))
					ids.push_back(member.ID);
			}
			return ids;
		}

		std::vector<UUID> Layout::GetMovedEntities(int axis) const
		{
			std::vector<UUID> ids;
			for (const Member& member : m_Members)
			{
				if (!IsAligned(member, m_Boxes[member.Box], axis, nullptr))
					ids.push_back(member.ID);
			}
			return ids;
		}

		std::vector<UUID> Layout::GetKeptChildren() const
		{
			std::vector<UUID> ids;
			for (const KeptChild& child : m_KeptChildren)
				ids.push_back(child.ID);
			return ids;
		}

		std::vector<UUID> Layout::GetBoxEntities(size_t box) const
		{
			std::vector<UUID> ids;
			for (const size_t index : m_Boxes[box].Members)
				ids.push_back(m_Members[index].ID);
			return ids;
		}

		bool Layout::IsAligned(const Member& member, const Box& box, int axis, int* outOwnAxis) const
		{
			if (box.Local)
			{
				if (outOwnAxis)
					*outOwnAxis = axis;
				return true;
			}
			// Without a size of its own (an empty), an entity of a box of several only moves.
			if (!member.LocalBounds.IsValid())
				return false;
			// In a box of several, an entity changes size along one of its own axes only where that axis lies along the box's
			// and its axes are square to each other (no shear from its parents): scaling the axis then scales its shape exactly.
			const glm::vec3 boxAxis(box.Frame[axis]);
			glm::vec3 columns[3];
			for (int column = 0; column < 3; column++)
			{
				const glm::vec3 direction(member.StartWorld[column]);
				const float length = glm::length(direction);
				if (!(length > 0.0f))
					return false;
				columns[column] = direction / length;
			}
			for (int a = 0; a < 3; a++)
			{
				for (int b = a + 1; b < 3; b++)
				{
					if (std::abs(glm::dot(columns[a], columns[b])) > 1.0f - c_AlignedCosine)
						return false;
				}
			}
			for (int column = 0; column < 3; column++)
			{
				if (std::abs(glm::dot(columns[column], boxAxis)) > c_AlignedCosine)
				{
					if (outOwnAxis)
						*outOwnAxis = column;
					return true;
				}
			}
			return false;
		}

		float Layout::GetBoxTargetSize(size_t box, int axis, const Target& target) const
		{
			return target.Size ? *target.Size : GetSize(box, axis) + target.Delta;
		}

		float Layout::GetDraggedSize(int axis, Side side, float distance, const Snap& snap) const
		{
			const float size = GetSize(0, axis);
			const Side face = side == Side::Min ? Side::Min : Side::Max;
			const glm::vec3 start = GetFaceCenter(0, axis, face);
			const glm::vec3 outward = GetAxis(0, axis) * (face == Side::Max ? 1.0f : -1.0f);
			// Both faces move as far, so the size changes twice as much.
			const float faces = side == Side::Both ? 2.0f : 1.0f;
			if (snap.SurfacePoint && IsFinite(*snap.SurfacePoint))
			{
				distance = glm::dot(*snap.SurfacePoint - start, outward);
			}
			else if (snap.GridStep && *snap.GridStep > 0.0f && std::isfinite(*snap.GridStep))
			{
				const float step = *snap.GridStep;
				int worldAxis = -1;
				for (int candidate = 0; candidate < 3; candidate++)
				{
					if (std::abs(outward[candidate]) > c_AlignedCosine)
						worldAxis = candidate;
				}
				if (worldAxis >= 0)
				{
					// The face lands on the grid's absolute positions along the world axis it faces.
					const float sign = outward[worldAxis] > 0.0f ? 1.0f : -1.0f;
					const float position = start[worldAxis] + sign * distance;
					distance = sign * (std::round(position / step) * step - start[worldAxis]);
				}
				else
				{
					// A face turned off the world's axes has no grid positions: the size takes whole steps.
					const float snapped = std::max(std::round((size + faces * distance) / step), 1.0f) * step;
					return std::clamp(snapped, c_MinSize, c_MaxSize);
				}
			}
			const float result = size + faces * distance;
			return std::isfinite(result) ? std::clamp(result, c_MinSize, c_MaxSize) : size;
		}

		bool Layout::Compute(int axis, Side side, const Target& target, std::vector<Write>& outWrites, std::string* outError) const
		{
			auto fail = [outError](std::string message)
			{
				if (outError)
					*outError = std::move(message);
				return false;
			};
			outWrites.clear();
			if (axis < 0 || axis > 2)
				return fail("The axis must be x, y or z");

			std::vector<float> factors(m_Boxes.size(), 1.0f);
			bool atStart = true;
			for (size_t box = 0; box < m_Boxes.size(); box++)
			{
				const float size = GetSize(box, axis);
				const float wanted = GetBoxTargetSize(box, axis, target);
				if (!std::isfinite(size) || !(size > c_MinSize * 0.01f))
					return fail(fmt::format("The box has no size along {} to resize", AxisToString(axis)));
				if (!std::isfinite(wanted))
					return fail("The size must be a finite number");
				if (wanted < c_MinSize)
					return fail(fmt::format("The size along {} would be {:.4g} m; it must be at least {} m", AxisToString(axis), wanted, c_MinSize));
				if (wanted > c_MaxSize)
					return fail(fmt::format("The size along {} would be {:.4g} m; it must be at most {:g} m", AxisToString(axis), wanted, c_MaxSize));
				factors[box] = std::abs(wanted - size) <= size * c_SameSizeTolerance ? 1.0f : wanted / size;
				atStart = atStart && factors[box] == 1.0f;
			}

			// Back at the start everything is written exactly as it was (a drag back to its start records no step).
			if (atStart)
			{
				for (const Member& member : m_Members)
					outWrites.push_back({ member.ID, member.StartLocal });
				for (const KeptChild& child : m_KeptChildren)
					outWrites.push_back({ child.ID, child.StartLocal });
				return true;
			}

			std::unordered_map<UUID, glm::mat4> newWorlds;
			for (const Member& member : m_Members)
			{
				const Box& box = m_Boxes[member.Box];
				const float factor = factors[member.Box];
				const auto parentWorld = newWorlds.find(member.Parent);
				const bool parentChanged = parentWorld != newWorlds.end();
				TransformComponent local = member.StartLocal;
				glm::mat4 world(1.0f);
				if (box.Local)
				{
					// Scaled about the plane that stays, along the entity's own axis: local * T(p) * S(f) * T(-p), exact in its
					// local transform whatever its parents.
					const float pivot = GetPivot(box.Bounds, axis, side);
					local.Scale[axis] = member.StartLocal.Scale[axis] * factor;
					local.Translation = member.StartLocal.Translation + member.StartLocal.Rotation * (Unit(axis) * (member.StartLocal.Scale[axis] * pivot * (1.0f - factor)));
					world = member.ParentWorld * local.GetTransform();
				}
				else
				{
					// The box's stretch along its axis about the plane that stays, in the world.
					const glm::vec3 direction(box.Frame[axis]);
					const float pivot = GetPivot(box.Bounds, axis, side);
					const auto stretch = [&](const glm::vec3& point) { return point + direction * ((factor - 1.0f) * (glm::dot(point, direction) - pivot)); };
					const glm::vec3 origin(member.StartWorld[3]);
					int ownAxis = 0;
					if (IsAligned(member, box, axis, &ownAxis))
					{
						// Its shape stretches exactly when its own axis does: the same scale factor on that axis, its origin
						// stretched with the box.
						world = member.StartWorld;
						world[ownAxis] *= factor;
						world[3] = glm::vec4(stretch(origin), 1.0f);
						local.Scale[ownAxis] = member.StartLocal.Scale[ownAxis] * factor;
					}
					else
					{
						// Turned off the box's axes: it moves with the box's stretch of its center, keeping its shape.
						const glm::vec3 center = member.LocalBounds.IsValid() ? glm::vec3(member.StartWorld * glm::vec4(member.LocalBounds.GetCenter(), 1.0f)) : origin;
						world = member.StartWorld;
						world[3] = glm::vec4(origin + stretch(center) - center, 1.0f);
					}
					if (!parentChanged)
					{
						if (!(std::abs(glm::determinant(member.ParentWorld)) > Scene::c_MinInvertibleDeterminant))
							return fail("An entity cannot be resized: its parent's transform is singular");
						local.Translation = glm::vec3(glm::inverse(member.ParentWorld) * world[3]);
					}
				}
				if (parentChanged)
				{
					// Its parent was resized too: its place under the parent's new transform.
					if (!(std::abs(glm::determinant(parentWorld->second)) > Scene::c_MinInvertibleDeterminant))
						return fail("An entity cannot be resized: its parent's new transform is singular");
					// `world` is where it should be (a box of its own: its parent's start world times its new local transform).
					const std::optional<TransformComponent> fitted = Fit(glm::inverse(parentWorld->second) * world, local);
					if (!fitted)
						return fail("An entity's new transform cannot be represented");
					local = *fitted;
				}
				if (!IsFinite(local) || !IsFinite(world))
					return fail("The resized transform is not finite");
				newWorlds[member.ID] = world;
				outWrites.push_back({ member.ID, local });
			}

			for (const KeptChild& child : m_KeptChildren)
			{
				const glm::mat4& parentWorld = newWorlds.at(child.Parent);
				if (!(std::abs(glm::determinant(parentWorld)) > Scene::c_MinInvertibleDeterminant))
					return fail("A child cannot keep its place: its parent's new transform is singular");
				const std::optional<TransformComponent> fitted = Fit(glm::inverse(parentWorld) * child.StartWorld, child.StartLocal);
				if (!fitted)
					return fail("A child's place cannot be kept: its transform cannot be represented");
				outWrites.push_back({ child.ID, *fitted });
			}
			return true;
		}

		void Apply(Scene& scene, std::span<const Write> writes)
		{
			for (const Write& write : writes)
			{
				Entity entity = scene.GetEntityByUUID(write.ID);
				if (!entity)
					continue; // Deleted since the resize was measured (a running script)
				entity.GetComponent<TransformComponent>() = write.Local;
				// The registry's update signal tells systems (physics) about the change.
				entity.MarkModified<TransformComponent>();
			}
		}

	}

	////////////////////////////////////////////////////////////////////////////////
	// BoxResizeDrag
	////////////////////////////////////////////////////////////////////////////////

	std::optional<BoxResizeDrag> BoxResizeDrag::Begin(EditorContext& context, std::span<const UUID> entities, int axis, BoxResize::Side side,
		const BoxResize::Options& options, std::string* outError)
	{
		if (axis < 0 || axis > 2)
		{
			if (outError)
				*outError = "The axis must be x, y or z";
			return std::nullopt;
		}
		const Ref<Scene>& scene = context.GetActiveScene();
		BoxResize::Options measured = options;
		measured.Individually = false;
		std::optional<BoxResize::Layout> layout = BoxResize::Layout::Measure(*scene, entities, measured, outError);
		if (!layout)
			return std::nullopt;

		BoxResizeDrag drag;
		drag.m_Scene = scene;
		drag.m_Layout = std::move(*layout);
		drag.m_Axis = axis;
		drag.m_Side = side;
		drag.m_StartSize = drag.m_Layout.GetSize(0, axis);
		drag.m_Size = drag.m_StartSize;
		const std::vector<UUID> ids = drag.m_Layout.GetBoxEntities(0);
		if (ids.size() == 1)
		{
			const Entity entity = scene->GetEntityByUUID(ids.front());
			drag.m_Name = fmt::format("Resize {}", SceneEdit::QuoteName(entity ? entity.GetName() : std::string()));
		}
		else
		{
			drag.m_Name = fmt::format("Resize {} entities", ids.size());
		}
		// Unique per drag: consecutive drags never merge into one undo step.
		drag.m_MergeKey = fmt::format("BoxResizeDrag/{}", UUID().ToString());
		context.GetUndoStack().BreakMerge();
		if (context.IsPlaying())
		{
			ST_WARN("The scene is running ({}): resizing entities changes the running copy and is discarded by play.stop",
				SceneStateToString(context.GetSceneState()));
		}
		return drag;
	}

	bool BoxResizeDrag::Update(EditorContext& context, float size, std::string* outError)
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};
		if (std::string error; !context.CheckSceneEditable(&error))
			return fail(std::move(error));
		const Ref<Scene>& scene = context.GetActiveScene();
		if (m_Scene.lock() != scene)
			return fail("The scene changed during the resize");
		if (!std::isfinite(size))
			return fail("The size must be a finite number");

		const float clamped = std::clamp(size, BoxResize::c_MinSize, BoxResize::c_MaxSize);
		// The box has this size already (the mouse held still): nothing to write, and the scene's versions stay, so that what
		// is measured from them is not measured again.
		if (clamped == m_Size)
			return true;
		std::vector<BoxResize::Write> writes;
		if (!m_Layout.Compute(m_Axis, m_Side, BoxResize::Target { clamped, 0.0f }, writes, outError))
			return false;
		std::vector<UUID> ids;
		ids.reserve(writes.size());
		for (const BoxResize::Write& write : writes)
		{
			if (scene->GetEntityByUUID(write.ID))
				ids.push_back(write.ID);
		}
		SceneEditTransaction transaction(*scene, m_Name, ids, m_MergeKey);
		BoxResize::Apply(*scene, writes);
		context.CommitEdit(transaction);
		m_Size = clamped;
		return true;
	}

	void BoxResizeDrag::End(EditorContext& context)
	{
		context.GetUndoStack().BreakMerge();
	}

	bool BoxResizeDrag::Cancel(EditorContext& context, std::string* outError)
	{
		// Back at the start size the layout writes the start transforms exactly, into the drag's own step.
		const bool restored = Update(context, m_StartSize, outError);
		End(context);
		return restored;
	}

}
