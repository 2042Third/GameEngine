#include "stpch.h"
#include "Strata/Navigation/NavigationComponents.h"

#include "Strata/Navigation/NavMeshBuilder.h"
#include "Strata/Reflection/ComponentRegistry.h"
#include "Strata/Reflection/PropertyOptions.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/StaticGeometry.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <optional>

namespace Strata
{

	namespace
	{

		PropertyOptions LayerMask(std::string tooltip)
		{
			PropertyOptions options = WithTooltip({}, std::move(tooltip));
			options.Flags = PropertyFlags::PhysicsLayerMask;
			return options;
		}

		// The bake's box, along the world's axes around the entity's position.
		bool SurfaceBoundsGizmo(const ComponentGizmoContext& context, ComponentGizmoShapes& outShapes)
		{
			const NavMeshSurfaceComponent& surface = *static_cast<const NavMeshSurfaceComponent*>(context.Component);
			const AABB bounds = surface.GetBakeBounds(glm::vec3(context.World[3]));
			if (!bounds.IsValid())
				return false;
			ComponentGizmoShape* shape = outShapes.Add(ComponentGizmoShape::Kind::Box);
			if (!shape)
				return false;
			shape->Transform = glm::mat4(1.0f);
			shape->Transform[3] = glm::vec4(bounds.GetCenter(), 1.0f);
			shape->HalfExtents = bounds.GetExtents();
			return true;
		}

		// An upright capsule of the agent's radius and height standing on its entity's position.
		bool AgentGizmo(const ComponentGizmoContext& context, ComponentGizmoShapes& outShapes)
		{
			const NavAgentComponent& agent = *static_cast<const NavAgentComponent*>(context.Component);
			const float height = std::abs(agent.Height);
			const float radius = std::min(std::abs(agent.Radius), height * 0.5f);
			ComponentGizmoShape* shape = nullptr;
			if (!std::isfinite(height) || !std::isfinite(radius) || !(shape = outShapes.Add(ComponentGizmoShape::Kind::Capsule)))
				return false;
			const glm::vec3 center = glm::vec3(context.World[3]) + glm::vec3(0.0f, height * 0.5f, 0.0f);
			shape->Transform = glm::translate(glm::mat4(1.0f), center);
			shape->Radius = radius;
			shape->HalfHeight = height * 0.5f - radius;
			return true;
		}

		// The door's box, as the bake marks its ground (before it is grown by the agent's radius).
		std::optional<NavDoorShape> MakeDoorShape(const NavDoorComponent& door, UUID id, const glm::mat4& world)
		{
			NavDoorShape shape;
			shape.ID = id;
			shape.World = world * glm::translate(glm::mat4(1.0f), door.Offset);
			shape.HalfExtents = glm::abs(door.Size) * 0.5f;
			for (int axis = 0; axis < 3; axis++)
			{
				if (!std::isfinite(shape.HalfExtents[axis]) || !std::isfinite(shape.World[3][axis]))
					return std::nullopt;
			}
			shape.HalfExtents = glm::min(shape.HalfExtents, glm::vec3(NavDoorComponent::c_MaxSize * 0.5f));
			return shape;
		}

		bool DoorGizmo(const ComponentGizmoContext& context, ComponentGizmoShapes& outShapes)
		{
			const std::optional<NavDoorShape> door = MakeDoorShape(*static_cast<const NavDoorComponent*>(context.Component), UUID::Null(), context.World);
			ComponentGizmoShape* shape = door ? outShapes.Add(ComponentGizmoShape::Kind::Box) : nullptr;
			if (!shape)
				return false;
			// Its own colors, since a door's collider usually stands at the same place; shut, it is crossed out.
			const bool open = static_cast<const NavDoorComponent*>(context.Component)->Open;
			const ComponentGizmoShape::Shade shade = open ? ComponentGizmoShape::Shade::Open : ComponentGizmoShape::Shade::Shut;
			shape->Transform = door->World;
			shape->HalfExtents = door->HalfExtents;
			shape->Color = shade;
			if (open)
				return true;
			// Across its largest face: over the width, whichever horizontal axis that is.
			const glm::vec3& half = door->HalfExtents;
			const bool alongX = half.x * glm::length(glm::vec3(door->World[0])) >= half.z * glm::length(glm::vec3(door->World[2]));
			const glm::vec3 width = alongX ? glm::vec3(half.x, 0.0f, 0.0f) : glm::vec3(0.0f, 0.0f, half.z);
			const glm::vec3 height(0.0f, half.y, 0.0f);
			for (const float side : { -1.0f, 1.0f })
			{
				ComponentGizmoShape* line = outShapes.Add(ComponentGizmoShape::Kind::Segment);
				if (!line)
					break;
				line->Start = glm::vec3(door->World * glm::vec4(-width * side - height, 1.0f));
				line->End = glm::vec3(door->World * glm::vec4(width * side + height, 1.0f));
				line->Color = shade;
			}
			return true;
		}
	}

	float NavDoorComponent::GetWaitDistance() const
	{
		return std::isfinite(WaitDistance) ? std::clamp(WaitDistance, 0.0f, c_MaxWaitDistance) : 0.0f;
	}

	const NavDoorComponent* FindActiveNavDoor(Scene& scene, UUID door)
	{
		const Entity entity = scene.GetEntityByUUID(door);
		return entity && scene.IsActiveInHierarchy(entity) ? entity.TryGetComponent<NavDoorComponent>() : nullptr;
	}

	void GatherNavDoors(Scene& scene, const AABB& bounds, std::vector<NavDoorShape>& outDoors)
	{
		for (const auto [handle, component, id] : scene.GetRegistry().view<NavDoorComponent, IDComponent>().each())
		{
			const Entity entity(handle, &scene);
			if (!scene.IsActiveInHierarchy(entity))
				continue;
			std::optional<NavDoorShape> door = MakeDoorShape(component, id.ID, scene.GetWorldTransform(entity));
			if (door && (!bounds.IsValid() || GetNavDoorBounds(*door).Intersects(bounds)))
				outDoors.push_back(*door);
		}
	}

	std::optional<NavDoorShape> GetNavDoorShape(Scene& scene, Entity door)
	{
		const NavDoorComponent* component = door.TryGetComponent<NavDoorComponent>();
		return component ? MakeDoorShape(*component, door.GetUUID(), scene.GetWorldTransform(door)) : std::nullopt;
	}

	AABB GetNavDoorBounds(const NavDoorShape& door)
	{
		return AABB(-door.HalfExtents, door.HalfExtents).Transformed(door.World);
	}

	void LeaveOutNavDoors(Scene& scene, std::span<const NavDoorShape> doors, std::vector<StaticGeometryShape>& shapes)
	{
		if (doors.empty())
			return;
		// The nearest door at or above a shape's entity.
		const auto findDoor = [&](UUID id) -> const NavDoorShape*
		{
			for (Entity entity = scene.GetEntityByUUID(id); entity; entity = entity.GetParent())
			{
				const auto door = std::find_if(doors.begin(), doors.end(), [&entity](const NavDoorShape& entry) { return entry.ID == entity.GetUUID(); });
				if (door != doors.end())
					return &*door;
			}
			return nullptr;
		};
		std::erase_if(shapes, [&](const StaticGeometryShape& shape)
		{
			const NavDoorShape* door = findDoor(shape.Entity);
			if (!door)
				return false;
			// Measured in the door's space, with 5 cm to spare on each side.
			const glm::mat4 toDoor = glm::inverse(door->World);
			AABB bounds;
			switch (shape.Type)
			{
				case StaticGeometryShape::Kind::Box:
					bounds = AABB(-shape.Size, shape.Size).Transformed(toDoor * shape.World);
					break;
				case StaticGeometryShape::Kind::Sphere:
					bounds = AABB(glm::vec3(-shape.Size.x), glm::vec3(shape.Size.x)).Transformed(toDoor * shape.World);
					break;
				case StaticGeometryShape::Kind::Capsule:
				{
					const glm::vec3 extents(shape.Size.x, shape.Size.x + shape.Size.y, shape.Size.x);
					bounds = AABB(-extents, extents).Transformed(toDoor * shape.World);
					break;
				}
				case StaticGeometryShape::Kind::Mesh:
				{
					if (!shape.Mesh)
						return false;
					const glm::mat4 meshToDoor = toDoor * shape.World;
					for (const glm::vec3& position : shape.Mesh->Positions)
						bounds.Expand(glm::vec3(meshToDoor * glm::vec4(position, 1.0f)));
					break;
				}
			}
			const glm::vec3 scale(glm::length(glm::vec3(door->World[0])), glm::length(glm::vec3(door->World[1])), glm::length(glm::vec3(door->World[2])));
			const glm::vec3 reach = door->HalfExtents + 0.05f / scale;
			if (!bounds.IsValid())
				return false;
			// The box's thinnest horizontal side is how thick the door is: handles stick out there.
			const int thickness = door->HalfExtents.x * scale.x < door->HalfExtents.z * scale.z ? 0 : 2;
			for (int axis = 0; axis < 3; axis++)
			{
				const bool inside = axis == thickness ? bounds.Min[axis] <= reach[axis] && bounds.Max[axis] >= -reach[axis]
					: bounds.Min[axis] >= -reach[axis] && bounds.Max[axis] <= reach[axis];
				if (!inside)
					return false;
			}
			return true;
		});
	}

	NavMeshBuildSettings NavMeshSurfaceComponent::GetBuildSettings() const
	{
		NavMeshBuildSettings settings;
		settings.AgentRadius = AgentRadius;
		settings.AgentHeight = AgentHeight;
		settings.MaxClimb = MaxClimb;
		settings.MaxSlope = MaxSlope;
		settings.CellSize = CellSize;
		settings.CellHeight = CellHeight;
		settings.TileSize = TileSize;
		settings.MinRegionArea = MinRegionArea;
		settings.DetailSampleDistance = DetailSampleDistance;
		settings.DetailMaxError = DetailMaxError;
		settings.IncludeLayers = IncludeLayers;
		return settings.Sanitized();
	}

	AABB NavMeshSurfaceComponent::GetBakeBounds(const glm::vec3& position) const
	{
		if (!UseBounds)
			return AABB();
		const glm::vec3 half = glm::abs(BoundsSize) * 0.5f;
		if (!std::isfinite(half.x) || !std::isfinite(half.y) || !std::isfinite(half.z) || !std::isfinite(position.x) || !std::isfinite(position.y) ||
			!std::isfinite(position.z) || half.x <= 0.0f || half.y <= 0.0f || half.z <= 0.0f)
			return AABB();
		return AABB(position - half, position + half);
	}

	Entity FindNavMeshSurface(Scene& scene, uint32_t* outSurfaces)
	{
		Entity surface;
		UUID surfaceID = UUID::Null();
		uint32_t surfaces = 0;
		for (const auto [handle, component, id] : scene.GetRegistry().view<NavMeshSurfaceComponent, IDComponent>().each())
		{
			const Entity entity(handle, &scene);
			if (!scene.IsActiveInHierarchy(entity))
				continue;
			surfaces++;
			if (!surface || id.ID < surfaceID)
			{
				surface = entity;
				surfaceID = id.ID;
			}
		}
		if (outSurfaces)
			*outSurfaces = surfaces;
		return surface;
	}

	void RegisterNavigationComponents()
	{
		ComponentRegistry::Register<NavMeshSurfaceComponent>("NavMeshSurface")
			.DisplayName("NavMesh Surface")
			.Category("Navigation")
			.Description("Where characters can walk: the navigation mesh baked from the scene's static colliders (Bake in the Inspector, or "
				"navigation.bake), which scripts find paths on. One per scene")
			.AssetProperty("NavMesh", &NavMeshSurfaceComponent::NavMesh, AssetType::NavMesh, WithTooltip({}, "The baked navigation mesh (.stnavmesh); the first bake creates it"))
			.Property("AgentRadius", &NavMeshSurfaceComponent::AgentRadius,
				WithTooltip(Range(0.05f, 5.0f, 0.01f), "Meters walls are kept from the walkable surface's edge: the widest character's radius"))
			.Property("AgentHeight", &NavMeshSurfaceComponent::AgentHeight, WithTooltip(Range(0.1f, 10.0f, 0.01f), "Meters: the lowest overhang a character passes under"))
			.Property("MaxClimb", &NavMeshSurfaceComponent::MaxClimb,
				WithTooltip(Range(0.0f, 5.0f, 0.01f), "Meters: the highest step a character walks up (its controller's Step Height)"))
			.Property("MaxSlope", &NavMeshSurfaceComponent::MaxSlope,
				WithTooltip(Range(0.0f, 89.0f, 0.1f), "Degrees: the steepest ground a character walks (its controller's Max Slope)"))
			.Property("CellSize", &NavMeshSurfaceComponent::CellSize,
				WithTooltip(Range(0.02f, 1.0f, 0.005f), "Meters: the voxels' width. Half the radius keeps narrow doors open; smaller bakes slower"))
			.Property("CellHeight", &NavMeshSurfaceComponent::CellHeight, WithTooltip(Range(0.01f, 1.0f, 0.005f), "Meters: the voxels' height"))
			.Property("TileSize", &NavMeshSurfaceComponent::TileSize, WithTooltip(Range(4.0f, 256.0f, 1.0f), "Meters: the side of a tile, the unit a bake rebuilds"))
			.Property("MinRegionArea", &NavMeshSurfaceComponent::MinRegionArea,
				WithTooltip(Range(0.0f, 100.0f, 0.1f), "Square meters: walkable islands smaller than this are dropped (tabletops)"))
			.Property("DetailSampleDistance", &NavMeshSurfaceComponent::DetailSampleDistance,
				WithTooltip(Range(0.0f, 16.0f, 0.05f), "Meters between the height samples of stairs and ramps; 0: none"))
			.Property("DetailMaxError", &NavMeshSurfaceComponent::DetailMaxError,
				WithTooltip(Range(0.0f, 16.0f, 0.01f), "Meters the surface's heights may differ from the ground's"))
			.Property("IncludeLayers", &NavMeshSurfaceComponent::IncludeLayers, LayerMask("The collision layers whose static colliders count"))
			.Property("UseBounds", &NavMeshSurfaceComponent::UseBounds, WithTooltip({}, "Bakes only inside a box around the entity; otherwise every static collider counts"))
			.Property("BoundsSize", &NavMeshSurfaceComponent::BoundsSize, WithTooltip(Range(0.1f, c_Unbounded, 0.1f), "Meters: the size of the box, along the world's axes"))
			.Gizmo(ComponentGizmoGroup::Collider, SurfaceBoundsGizmo);
		ComponentRegistry::SetInactiveReason<NavMeshSurfaceComponent>("BoundsSize", [](const NavMeshSurfaceComponent& surface)
		{
			return surface.UseBounds ? std::string() : std::string("Use Bounds is off: every static collider counts");
		});

		ComponentRegistry::Register<NavAgentComponent>("NavAgent")
			.DisplayName("Nav Agent")
			.Category("Navigation")
			.Description("A character that walks the scene's navigation mesh (its NavMesh Surface's bake) to a destination scripts give "
				"(NavAgent::SetDestination) or after a Target entity, around walls and the other agents")
			.Property("Enabled", &NavAgentComponent::Enabled, WithTooltip({}, "A disabled agent is out of the crowd and moves nothing"))
			.EnumProperty("Movement", &NavAgentComponent::Movement, { { "Auto", 0, "Auto" }, { "CharacterController", 1, "Character Controller" }, { "Transform", 2, "Transform" }, { "Manual", 3, "Manual" } },
				WithTooltip({}, "How it moves: its Character Controller (physics walks it), its position along the mesh, or nothing (scripts read the "
					"desired velocity). Auto: the Character Controller when the entity has one"))
			.Property("Radius", &NavAgentComponent::Radius, WithTooltip(Range(0.05f, 5.0f, 0.01f), "Meters of room it keeps from other agents"))
			.Property("Height", &NavAgentComponent::Height, WithTooltip(Range(0.1f, 10.0f, 0.01f), "Meters"))
			.Property("MaxSpeed", &NavAgentComponent::MaxSpeed, WithTooltip(Range(0.0f, 100.0f, 0.05f), "Meters per second"))
			.Property("Acceleration", &NavAgentComponent::Acceleration, WithTooltip(Range(0.0f, 1000.0f, 0.1f), "Meters per second squared"))
			.Property("StoppingDistance", &NavAgentComponent::StoppingDistance,
				WithTooltip(Range(0.0f, 100.0f, 0.01f), "Meters from its destination at which it has arrived"))
			.Property("AutoRotate", &NavAgentComponent::AutoRotate, WithTooltip({}, "Turns the entity toward where it walks (about the world's up axis)"))
			.Property("TurnSpeed", &NavAgentComponent::TurnSpeed, WithTooltip(Range(0.0f, 3600.0f, 1.0f), "Degrees per second"))
			.EntityProperty("Target", &NavAgentComponent::Target, WithTooltip({}, "An entity it follows; empty: it walks to the destination scripts give"))
			.Property("RepathDistance", &NavAgentComponent::RepathDistance,
				WithTooltip(Range(0.01f, 100.0f, 0.01f), "Meters the target moves before the agent plans its path anew"))
			.EnumProperty("Avoidance", &NavAgentComponent::Avoidance, { { "None", 0, "None" }, { "Low", 1, "Low" }, { "Medium", 2, "Medium" }, { "High", 3, "High" } },
				WithTooltip({}, "How carefully it steers around the agents near it (High costs the most)"))
			.Property("SeparationWeight", &NavAgentComponent::SeparationWeight,
				WithTooltip(Range(0.0f, 20.0f, 0.1f), "How hard it keeps apart from agents close to it; 0: not at all"))
			.Gizmo(ComponentGizmoGroup::Collider, AgentGizmo);
		ComponentRegistry::SetInactiveReason<NavAgentComponent>("TurnSpeed", [](const NavAgentComponent& agent)
		{
			return agent.AutoRotate ? std::string() : std::string("Auto Rotate is off");
		});
		ComponentRegistry::SetInactiveReason<NavAgentComponent>("RepathDistance", [](const NavAgentComponent& agent)
		{
			return agent.Target.IsValid() ? std::string() : std::string("No Target: scripts give the destination");
		});

		ComponentRegistry::Register<NavDoorComponent>("NavDoor")
			.DisplayName("Nav Door")
			.Category("Navigation")
			.Description("A door navigation agents know: the next bake marks the ground its box stands on, and while Open is off agents go round "
				"it, or wait in front of it and walk on once it opens. The door's script sets Open. The door's own colliders do not count as walls")
			.Property("Open", &NavDoorComponent::Open,
				WithTooltip({}, "Whether agents may walk through. The game sets it as the door opens and shuts; it takes effect at once, without a bake"))
			.Property("Size", &NavDoorComponent::Size,
				WithTooltip(Range(NavDoorComponent::c_MinSize, NavDoorComponent::c_MaxSize, 0.01f), "The shut door along the entity's axes, as wide as its doorway: meters, times "
					"the entity's Scale. Bake again after a change"))
			.Property("Offset", &NavDoorComponent::Offset,
				WithTooltip(Range(-c_Unbounded, c_Unbounded, 0.01f), "From the entity's origin to the middle of the door: meters, times the entity's Scale. Bake again after a change"))
			.Property("WaitDistance", &NavDoorComponent::WaitDistance,
				WithTooltip(Range(0.0f, NavDoorComponent::c_MaxWaitDistance, 0.05f), "Meters agents that wait keep from the door: the door's width for one that swings toward them"))
			.Gizmo(ComponentGizmoGroup::Collider, DoorGizmo);
	}

}
