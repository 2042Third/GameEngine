#include "Editor/EditorNavDoors.h"

#include "Editor/BoxResize.h"
#include "Editor/EditorContext.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Navigation/NavMeshBuilder.h>
#include <Strata/Navigation/NavigationComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		// How far (m) a door's outline may be from the baked one: rounding, not a move.
		constexpr float c_SamePlace = 0.01f;

		bool IsSamePlace(const NavBakedDoor& baked, const NavBakedDoor& now)
		{
			for (size_t corner = 0; corner < baked.Outline.size(); corner++)
			{
				if (glm::distance(baked.Outline[corner], now.Outline[corner]) > c_SamePlace)
					return false;
			}
			return std::abs(baked.MinHeight - now.MinHeight) <= c_SamePlace && std::abs(baked.MaxHeight - now.MaxHeight) <= c_SamePlace;
		}

		AABB GetSurfaceBounds(Scene& scene, Entity surface)
		{
			return surface.GetComponent<NavMeshSurfaceComponent>().GetBakeBounds(glm::vec3(scene.GetWorldTransform(surface)[3]));
		}

		NavDoorState FromGround(NavDoorGround ground, bool open)
		{
			switch (ground)
			{
				case NavDoorGround::Marked:      return open ? NavDoorState::Open : NavDoorState::Shut;
				case NavDoorGround::Beside:      return NavDoorState::Beside;
				case NavDoorGround::TooMany:     return NavDoorState::TooMany;
				case NavDoorGround::OtherHeight: return NavDoorState::OtherHeight;
				case NavDoorGround::Blocked:     return NavDoorState::Blocked;
				case NavDoorGround::None:        return NavDoorState::NoGround;
			}
			return NavDoorState::NoGround;
		}

		std::string DescribeNoGround(const NavMeshBuildSettings& settings)
		{
			return fmt::format("place the box in the doorway, and make the doorway wider than two Agent Radii ({:.2f} m)", 2.0f * settings.AgentRadius);
		}

		// What a door does or needs, for its Inspector.
		std::string DescribeState(NavDoorState state, const NavMeshBuildSettings& settings)
		{
			switch (state)
			{
				case NavDoorState::Shut:        return "Shut: agents go round it, or wait in front of it";
				case NavDoorState::Open:        return "Open: agents walk through";
				case NavDoorState::Inactive:    return "Inactive: agents take no notice of it";
				case NavDoorState::NoSurface:   return "Not used yet: this scene has no NavMesh Surface for agents (Create > Navigation > Surface)";
				case NavDoorState::NotBaked:    return "Not baked yet: the bake marks the doorway";
				case NavDoorState::Loading:     return "Loading the navigation mesh...";
				case NavDoorState::Failed:      return "The navigation mesh could not be loaded: bake again";
				case NavDoorState::NoSize:      return "The box has no size: give it a width and a height (Fit takes the door's)";
				case NavDoorState::OutOfBounds: return "Outside the bounds of the NavMesh Surface, where agents do not walk";
				case NavDoorState::New:         return "Not in the navigation mesh yet, so agents take no notice of it: bake again";
				case NavDoorState::Changed:     return "Moved or resized since the bake: bake again";
				case NavDoorState::Beside:      return "Agents pass beside this door when it is shut: make its box as wide as the doorway, then bake again";
				case NavDoorState::Blocked:
					return "Something static stands in this doorway (a collider without a Rigid Body), so it was baked as a wall and agents never pass. Move it "
						"or give it a Rigid Body that is not static; if it is the door's own, make the box as large as it (Fit). Then bake again";
				case NavDoorState::OtherHeight: return "The floor is not under this box, so agents take no notice of the door: bring the box down to the floor, then bake again";
				case NavDoorState::NoGround:    return "There is no walkable ground under this box: " + DescribeNoGround(settings) + ". Then bake again";
				case NavDoorState::TooMany:
					return fmt::format("Too many doors are close together: a tile of the navigation mesh holds {}, so agents take this one for open. Make the "
						"surface's Tile Size smaller, then bake again", c_NavMaxDoorsPerTile);
			}
			return {};
		}

		// Whether a bake alone changes the state.
		bool IsBakeDue(NavDoorState state)
		{
			return state == NavDoorState::NotBaked || state == NavDoorState::Failed || state == NavDoorState::New || state == NavDoorState::Changed;
		}

		NavDoorState FindState(const EditorContext& context, Scene& scene, Entity door)
		{
			if (!scene.IsActiveInHierarchy(door))
				return NavDoorState::Inactive;
			const Entity surface = FindNavMeshSurface(scene);
			if (!surface)
				return NavDoorState::NoSurface;
			const AssetHandle handle = surface.GetComponent<NavMeshSurfaceComponent>().NavMesh;
			if (!handle.IsValid())
				return NavDoorState::NotBaked;
			// A request a frame, as everything used.
			AssetManagerBase* manager = scene.GetAssetManager();
			const Ref<NavMeshAsset> navMesh = manager ? manager->GetAsset<NavMeshAsset>(handle) : nullptr;
			if (!navMesh)
			{
				// An asset the project does not have (deleted outside the editor) never loads.
				const bool failed = manager && (manager->GetAssetState(handle) == AssetState::Failed || !manager->GetMetadata(handle));
				return failed ? NavDoorState::Failed : NavDoorState::Loading;
			}

			const NavBakedDoor* baked = navMesh->FindDoor(door.GetUUID());
			const bool open = door.GetComponent<NavDoorComponent>().Open;
			// Playing, the door swings: what counts is where the bake found it.
			if (!context.IsPlaying())
			{
				const std::optional<NavDoorShape> shape = GetNavDoorShape(scene, door);
				const std::optional<NavDoorFootprint> footprint = shape ? MakeNavDoorFootprint(*shape, navMesh->Settings) : std::nullopt;
				if (!footprint)
					return NavDoorState::NoSize;
				if (const AABB bounds = GetSurfaceBounds(scene, surface); bounds.IsValid() && !GetNavDoorBounds(*shape).Intersects(bounds))
					return NavDoorState::OutOfBounds;
				if (baked && !IsSamePlace(*baked, MakeNavBakedDoor(*footprint)))
					return NavDoorState::Changed;
			}
			return baked ? FromGround(baked->Ground, open) : NavDoorState::New;
		}

		// What the active entities below one show, in the space `toDoor` leads to: each by its own mesh or colliders, else by those
		// below it.
		AABB FindBoundsBelow(const Scene& scene, Entity entity, const glm::mat4& toDoor, bool& outPending)
		{
			AABB bounds;
			for (const Entity child : entity.GetChildren())
			{
				if (!scene.IsActiveInHierarchy(child))
					continue;
				bool pending = false;
				AABB shown = BoxResize::GetLocalBounds(scene, child, &pending);
				outPending = outPending || pending;
				shown = shown.IsValid() ? shown.Transformed(toDoor * scene.GetWorldTransform(child)) : FindBoundsBelow(scene, child, toDoor, outPending);
				if (shown.IsValid())
					bounds.Expand(shown);
			}
			return bounds;
		}

	}

	const char* NavDoorStateToString(NavDoorState state)
	{
		switch (state)
		{
			case NavDoorState::Shut:        return "shut";
			case NavDoorState::Open:        return "open";
			case NavDoorState::Inactive:    return "inactive";
			case NavDoorState::NoSurface:   return "noSurface";
			case NavDoorState::NotBaked:    return "notBaked";
			case NavDoorState::Loading:     return "loading";
			case NavDoorState::Failed:      return "failed";
			case NavDoorState::NoSize:      return "noSize";
			case NavDoorState::OutOfBounds: return "outOfBounds";
			case NavDoorState::New:         return "new";
			case NavDoorState::Changed:     return "changed";
			case NavDoorState::Beside:      return "beside";
			case NavDoorState::Blocked:     return "blocked";
			case NavDoorState::OtherHeight: return "otherHeight";
			case NavDoorState::NoGround:    return "noGround";
			case NavDoorState::TooMany:     return "tooMany";
		}
		return "shut";
	}

	NavDoorReport DescribeNavDoor(const EditorContext& context, Scene& scene, Entity door)
	{
		NavDoorReport report;
		report.State = FindState(context, scene, door);
		const Entity surface = FindNavMeshSurface(scene);
		report.Text = DescribeState(report.State, surface ? surface.GetComponent<NavMeshSurfaceComponent>().GetBuildSettings() : NavMeshBuildSettings());
		report.NeedsBake = IsBakeDue(report.State);
		switch (report.State)
		{
			case NavDoorState::Shut:
			case NavDoorState::Open:
			case NavDoorState::Inactive:
			case NavDoorState::Loading:
				break;
			case NavDoorState::NoSurface:
				// A prefab never has the surface; a level without agents needs none.
				if (context.IsEditingPrefab())
					report.Text = "Agents use it in scenes with a baked NavMesh Surface";
				else
					report.Problem = !scene.GetRegistry().view<NavAgentComponent>().empty();
				break;
			case NavDoorState::NotBaked:
			case NavDoorState::Failed:
			case NavDoorState::NoSize:
			case NavDoorState::OutOfBounds:
			case NavDoorState::New:
			case NavDoorState::Changed:
			case NavDoorState::Beside:
			case NavDoorState::Blocked:
			case NavDoorState::OtherHeight:
			case NavDoorState::NoGround:
			case NavDoorState::TooMany:
				report.Problem = true;
				break;
		}
		return report;
	}

	uint32_t CountChangedNavDoors(Scene& scene, Entity surface, const NavMeshAsset& navMesh)
	{
		std::vector<NavDoorShape> doors;
		GatherNavDoors(scene, GetSurfaceBounds(scene, surface), doors);
		return static_cast<uint32_t>(std::count_if(doors.begin(), doors.end(), [&navMesh](const NavDoorShape& shape)
		{
			const std::optional<NavDoorFootprint> footprint = MakeNavDoorFootprint(shape, navMesh.Settings);
			const NavBakedDoor* baked = navMesh.FindDoor(shape.ID);
			return footprint && (!baked || !IsSamePlace(*baked, MakeNavBakedDoor(*footprint)));
		}));
	}

	std::vector<std::string> DescribeBakedDoors(const NavMeshAsset& navMesh, std::span<const BakedDoorName> doors)
	{
		constexpr size_t c_MaxNamed = 5;
		std::vector<std::string> warnings;
		for (const NavDoorState state : { NavDoorState::Beside, NavDoorState::Blocked, NavDoorState::OtherHeight, NavDoorState::NoGround, NavDoorState::NoSize })
		{
			std::vector<const std::string*> names;
			for (const BakedDoorName& door : doors)
			{
				const NavBakedDoor* baked = navMesh.FindDoor(door.ID);
				if ((baked ? FromGround(baked->Ground, false) : NavDoorState::NoSize) == state)
					names.push_back(&door.Name);
			}
			if (names.empty())
				continue;
			// 'A', 'B' and 'C'; past c_MaxNamed: 'A', 'B', 'C', 'D', 'E' and 3 more
			std::string list;
			for (size_t index = 0; index < std::min(names.size(), c_MaxNamed); index++)
			{
				const bool last = index > 0 && index + 1 == names.size();
				list += fmt::format("{}'{}'", index == 0 ? "" : last ? " and " : ", ", *names[index]);
			}
			if (names.size() > c_MaxNamed)
				list += fmt::format(" and {} more", names.size() - c_MaxNamed);
			const bool one = names.size() == 1;
			const char* doorWord = one ? "Nav Door" : "Nav Doors";
			switch (state)
			{
				case NavDoorState::Beside:
					warnings.push_back(fmt::format("Agents pass beside the {} {} when shut: make {} as wide as the doorway (Fit in the door's Inspector)", doorWord, list,
						one ? "its box" : "each box"));
					break;
				case NavDoorState::Blocked:
					warnings.push_back(fmt::format("Something static stands in the {} of the {} {} and was baked as a wall: move it, or give it a Rigid Body that is "
						"not static; if it is the door's own, make the box as large as it (Fit)",
						one ? "doorway" : "doorways", doorWord, list));
					break;
				case NavDoorState::OtherHeight:
					warnings.push_back(fmt::format("Agents take no notice of the {} {}: the floor is not under {}. Bring {} down to the floor", doorWord, list,
						one ? "its box" : "their boxes", one ? "it" : "them"));
					break;
				case NavDoorState::NoGround:
					warnings.push_back(fmt::format("There is no walkable ground under the {} {}: {}", doorWord, list, DescribeNoGround(navMesh.Settings)));
					break;
				default:
					warnings.push_back(fmt::format("The {} of the {} {} {} no size, so agents take no notice of {}", one ? "box" : "boxes", doorWord, list, one ? "has" : "have",
						one ? "it" : "them"));
					break;
			}
		}
		return warnings;
	}

	bool FitNavDoor(const Scene& scene, Entity door, std::string* outError)
	{
		const auto fail = [outError](std::string reason)
		{
			if (outError)
				*outError = std::move(reason);
			return false;
		};
		bool pending = false;
		AABB bounds = BoxResize::GetLocalBounds(scene, door, &pending);
		if (!bounds.IsValid() && !pending)
			bounds = FindBoundsBelow(scene, door, glm::inverse(scene.GetWorldTransform(door)), pending);
		if (pending)
			return fail(fmt::format("The mesh of '{}' is still loading: try again in a moment", door.GetName()));
		if (!bounds.IsValid())
			return fail(fmt::format("'{}' and the entities below it have no mesh and no collider to fit the box to", door.GetName()));
		const glm::vec3 center = bounds.GetCenter();
		const glm::vec3 size = bounds.GetSize();
		// Scaled to nothing, the entity has no space to measure in.
		if (!std::isfinite(center.x + center.y + center.z) || !std::isfinite(size.x + size.y + size.z))
			return fail(fmt::format("'{}' is scaled to nothing", door.GetName()));
		NavDoorComponent& component = door.GetComponent<NavDoorComponent>();
		component.Size = glm::clamp(size, glm::vec3(NavDoorComponent::c_MinSize), glm::vec3(NavDoorComponent::c_MaxSize));
		component.Offset = center;
		return true;
	}

}
