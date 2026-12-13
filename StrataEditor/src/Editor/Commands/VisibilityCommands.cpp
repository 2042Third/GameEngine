#include "Editor/Commands/VisibilityCommands.h"

#include "Editor/CommandUtils.h"
#include "Editor/Commands/ViewLayoutCommands.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/SceneView.h"

#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <unordered_set>
#include <vector>

// viewport.hide, reveal, lock, localView and getHidden: what the Scene views leave out for editing, never the game.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		nlohmann::json IdsToJson(std::span<const UUID> ids)
		{
			nlohmann::json array = nlohmann::json::array();
			for (const UUID id : ids)
				array.push_back(UUIDToJson(id));
			return array;
		}

		std::vector<UUID> GetIds(std::span<const Entity> entities)
		{
			std::vector<UUID> ids;
			ids.reserve(entities.size());
			for (const Entity entity : entities)
				ids.push_back(entity.GetUUID());
			return ids;
		}

		// Every entity of the scene outside the kept entities, their ancestors and their descendants, as few as cover them
		// (an entity whose parent is not covered itself): what Shift+H hides.
		std::vector<UUID> FindAllBut(Scene& scene, std::span<const Entity> kept)
		{
			std::unordered_set<UUID> ancestors;
			for (const Entity entity : kept)
			{
				for (Entity parent = entity.GetParent(); parent; parent = parent.GetParent())
					ancestors.insert(parent.GetUUID());
			}
			const auto isKept = [&](Entity entity)
			{
				for (const Entity keep : kept)
				{
					if (entity == keep || scene.IsDescendantOf(entity, keep))
						return true;
				}
				return false;
			};
			std::vector<UUID> hidden;
			for (const UUID root : scene.GetRootEntities())
			{
				std::vector<Entity> stack;
				if (const Entity entity = scene.GetEntityByUUID(root))
					stack.push_back(entity);
				while (!stack.empty())
				{
					const Entity entity = stack.back();
					stack.pop_back();
					if (ancestors.contains(entity.GetUUID()))
					{
						// On the way to a kept entity: its other children go.
						for (const Entity child : entity.GetChildren())
							stack.push_back(child);
						continue;
					}
					if (!isKept(entity))
						hidden.push_back(entity.GetUUID());
				}
			}
			return hidden;
		}

		// Hidden entities, with their descendants, leave the selection (as Blender deselects what it hides).
		void DeselectHidden(EditorContext& context)
		{
			context.GetViewport().SyncVisibility(context);
			const EditorVisibility& visibility = context.GetViewport().GetVisibility();
			Scene& scene = *context.GetActiveScene();
			std::vector<UUID> selection = context.GetSelection();
			const auto hidden = [&](UUID id) { return visibility.IsHiddenInScene(scene.GetEntityByUUID(id)); };
			if (std::none_of(selection.begin(), selection.end(), hidden))
				return;
			std::erase_if(selection, hidden);
			context.SetSelection(std::move(selection));
		}

		nlohmann::json DescribeChange(EditorContext& context, const char* key, std::span<const UUID> changed)
		{
			nlohmann::json result = DescribeVisibility(context);
			result[key] = IdsToJson(changed);
			return result;
		}

	}

	nlohmann::json DescribeVisibility(EditorContext& context)
	{
		EditorViewport& viewport = context.GetViewport();
		viewport.SyncVisibility(context);
		const EditorVisibility& visibility = viewport.GetVisibility();
		nlohmann::json localViews = nlohmann::json::array();
		for (uint32_t slot = 1; slot <= EditorVisibility::c_Views; slot++)
		{
			if (visibility.IsLocalView(slot))
				localViews.push_back({ { "view", slot }, { "entities", IdsToJson(visibility.GetLocalView(slot)) } });
		}
		return {
			{ "hidden", IdsToJson(visibility.GetHidden()) },
			{ "locked", IdsToJson(visibility.GetLocked()) },
			{ "hiddenEntities", visibility.GetHiddenEntityCount() },
			{ "localViews", std::move(localViews) }
		};
	}

	void RegisterVisibilityCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "viewport.hide",
			"Hides entities, with their descendants, in every Scene view for editing (Blender's H; the Hierarchy's eye): the game, the Game view, "
			"play mode and exports still show them. Hidden entities are neither drawn, picked, box-selected, snapped to nor hit by placement and "
			"the 3D cursor in the Scene views; hidden lights still light. They leave the selection. Kept per scene in the project's editor state, "
			"never in the scene (no undo step). hidden false shows them again; unselected true hides everything else instead (Shift+H): every "
			"entity that is not one of them, one of their descendants or an ancestor. Returns {changed: [ids whose state changed], hidden, locked, "
			"hiddenEntities, localViews} as viewport.getHidden.",
			ObjectSchema({
				{ "entities", EntityArraySchema("The entities to hide or show (with unselected: the ones to keep shown)") },
				{ "hidden", BoolSchema("Hide (true, the default) or show again (false)") },
				{ "unselected", BoolSchema("Hide every entity but these, their descendants and their ancestors (default false)") } },
				{ "entities" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				const std::vector<Entity> entities = arguments.GetEntities(scene, "entities");
				const bool hidden = arguments.GetBool("hidden", true);
				const bool unselected = arguments.GetBool("unselected", false);
				if (unselected && !hidden)
					arguments.SetError("Parameter 'unselected' hides everything else: it needs 'hidden' true");
				if (!arguments.IsValid())
					return arguments.Fail();
				// The sets of the scene being edited now (one opened since the frame's Sync is not synced yet).
				context.GetViewport().SyncVisibility(context);
				EditorVisibility& visibility = context.GetViewport().GetVisibility();
				const std::vector<UUID> targets = unselected ? FindAllBut(scene, entities) : GetIds(entities);
				const std::vector<UUID> changed = visibility.SetHidden(targets, hidden);
				if (hidden)
					DeselectHidden(context);
				return EditorCommandResult::Ok(DescribeChange(context, "changed", changed));
			}, EditorCommandKind::Session });

		registry.Register({ "viewport.reveal",
			"Shows entities hidden for editing again (Blender's Alt+H): all of them, or the listed ones. No undo step. Returns {revealed: [ids], "
			"hidden, locked, hiddenEntities, localViews} as viewport.getHidden.",
			ObjectSchema({ { "entities", EntityArraySchema("Only these (default: every hidden entity)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				std::vector<Entity> entities;
				if (arguments.Has("entities"))
					entities = arguments.GetEntities(scene, "entities");
				if (!arguments.IsValid())
					return arguments.Fail();
				context.GetViewport().SyncVisibility(context);
				EditorVisibility& visibility = context.GetViewport().GetVisibility();
				const std::vector<UUID> revealed = arguments.Has("entities") ? visibility.SetHidden(GetIds(entities), false) : visibility.RevealAll();
				return EditorCommandResult::Ok(DescribeChange(context, "revealed", revealed));
			}, EditorCommandKind::Session });

		registry.Register({ "viewport.lock",
			"Locks entities, with their descendants, against picking in the Scene views (the Hierarchy's hand): still drawn, but a click goes "
			"through them to what is behind, and box selection skips them; the Hierarchy and the Inspector still select them. Kept per scene in "
			"the project's editor state (no undo step). locked false unlocks. Returns {changed: [ids], hidden, locked, hiddenEntities, localViews}.",
			ObjectSchema({
				{ "entities", EntityArraySchema("The entities to lock or unlock") },
				{ "locked", BoolSchema("Lock (true, the default) or unlock (false)") } },
				{ "entities" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				const std::vector<Entity> entities = arguments.GetEntities(scene, "entities");
				const bool locked = arguments.GetBool("locked", true);
				if (!arguments.IsValid())
					return arguments.Fail();
				context.GetViewport().SyncVisibility(context);
				const std::vector<UUID> changed = context.GetViewport().GetVisibility().SetLocked(GetIds(entities), locked);
				return EditorCommandResult::Ok(DescribeChange(context, "changed", changed));
			}, EditorCommandKind::Session });

		registry.Register({ "viewport.localView",
			"Shows only the given entities (with their descendants) in one view of the Scene view, framed (Blender's local view, numpad /); "
			"each view has its own. off true (without entities) leaves it, the view's camera returning to where it was before. Ends with the "
			"scene, or once none of its entities is left; what is made in a view in local view (duplicated, pasted, placed, created and "
			"selected) joins it. No undo step. Returns {view, entities (what the view isolates; empty: not in local view), hidden, locked, "
			"hiddenEntities, localViews}.",
			ObjectSchema({
				{ "view", ViewParameterSchema() },
				{ "entities", EntityArraySchema("The entities the view shows alone") },
				{ "off", BoolSchema("Leave the view's local view (default false)") },
				{ "frame", BoolSchema("Frame the entities in the view when it enters local view (default true)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				const uint32_t slot = ReadViewParameter(context, arguments);
				const bool off = arguments.GetBool("off", false);
				const bool frame = arguments.GetBool("frame", true);
				std::vector<Entity> entities;
				if (arguments.Has("entities"))
					entities = arguments.GetEntities(scene, "entities");
				if (!off && entities.empty() && arguments.IsValid())
					arguments.SetError("Parameter 'entities' is required unless 'off' is true");
				if (off && arguments.Has("entities") && arguments.IsValid())
					arguments.SetError("'entities' goes with off false only ('off' true leaves the local view)");
				if (!arguments.IsValid())
					return arguments.Fail();
				EditorViewport& viewport = context.GetViewport();
				viewport.SyncVisibility(context);
				EditorVisibility& visibility = viewport.GetVisibility();
				SceneView& view = viewport.GetView(slot);
				if (off)
				{
					// Only a view in local view returns to its camera (one stored for another scene was dropped when it ended).
					if (visibility.IsLocalView(slot))
					{
						visibility.SetLocalView(slot, {});
						if (std::optional<EditorCamera> camera = viewport.TakeLocalViewCamera(slot))
							view.GetCamera() = *camera;
					}
				}
				else
				{
					if (!visibility.IsLocalView(slot))
						viewport.SetLocalViewCamera(slot, view.GetCamera());
					visibility.SetLocalView(slot, GetIds(entities));
					if (frame)
						view.Focus(context, entities);
				}
				nlohmann::json result = DescribeVisibility(context);
				result["view"] = slot;
				result["entities"] = IdsToJson(visibility.GetLocalView(slot));
				return EditorCommandResult::Ok(std::move(result));
			}, EditorCommandKind::Session });

		registry.Register({ "viewport.getHidden",
			"What the Scene views leave out for editing: hidden (entities hidden themselves, viewport.hide), locked (viewport.lock), "
			"hiddenEntities (how many entities are hidden with their ancestors) and localViews ([{view, entities}] of the views in local view).",
			ObjectSchema({}),
			[](EditorContext& context, const nlohmann::json&)
			{
				return EditorCommandResult::Ok(DescribeVisibility(context));
			}, EditorCommandKind::Query, EditorCommandResults::Session });
	}

}
