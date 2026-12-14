#include "stpch.h"
#include "Strata/Navigation/NavigationComponents.h"

#include "Strata/Reflection/ComponentRegistry.h"
#include "Strata/Reflection/PropertyOptions.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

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
			.AssetProperty("NavMesh", &NavMeshSurfaceComponent::NavMesh, AssetType::NavMesh, { .Tooltip = "The baked navigation mesh (.stnavmesh); the first bake creates it" })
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
	}

}
