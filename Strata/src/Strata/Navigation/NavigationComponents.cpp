#include "stpch.h"
#include "Strata/Navigation/NavigationComponents.h"

#include "Strata/Reflection/ComponentRegistry.h"
#include "Strata/Reflection/PropertyOptions.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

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
	}

}
