#include "Editor/BoxResize.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/SceneEdit.h"

#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <cmath>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// entity.resize: shaping entities from one side (Editor/BoxResize), as the Scene view's Resize tool and the Inspector's
// Dimensions do.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		nlohmann::json EnumSchema(std::string description, std::initializer_list<const char*> values)
		{
			nlohmann::json schema = StringSchema(std::move(description));
			schema["enum"] = nlohmann::json::array();
			for (const char* value : values)
				schema["enum"].push_back(value);
			return schema;
		}

		nlohmann::json ToJson(const std::vector<UUID>& ids)
		{
			nlohmann::json array = nlohmann::json::array();
			for (const UUID id : ids)
				array.push_back(UUIDToJson(id));
			return array;
		}

		// An optional number parameter; an error for anything but a finite number.
		std::optional<float> ReadNumber(const nlohmann::json& parameters, const char* name, std::string& error)
		{
			const auto it = parameters.find(name);
			if (it == parameters.end() || it->is_null())
				return std::nullopt;
			if (!it->is_number() || !std::isfinite(it->get<double>()))
			{
				error = fmt::format("'{}' must be a finite number", name);
				return std::nullopt;
			}
			return static_cast<float>(it->get<double>());
		}

	}

	void RegisterResizeCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "entity.resize",
			"Resizes entities from one side along one of their axes: the face on `side` moves and the opposite face stays where it "
			"is (both: the center stays), as a level designer drags a face of a box. Sizes are in meters in the world, measured from what the "
			"entities draw (their mesh's bounds, else their box, sphere or capsule colliders). One entity resizes in its own axes "
			"(space local), whatever its rotation, scale and parents; several resize as one box around them, along the axes they share "
			"when they are all turned alike, else along the world's (the result's space says which): those whose own axis lies along the "
			"box's stretch, the others only move, so nothing shears; with individually each gets a box of its own and the size. "
			"Children keep their place in the world (children: keep, the default; their rotation is kept exactly where their axes allow) "
			"or stretch with their parent (follow); a Planar Reflection laid on its parent always stretches with it. Give the new size or the change of size (delta, negative shrinks); no size goes "
			"below 1 mm or above 1000 km. Fails without changing anything when an entity has nothing to measure (no mesh or collider, a mesh still "
			"loading). One undo step (while playing it changes the running copy only). Returns {space, boxes: [{entities, before, after}], "
			"resized, moved, keptChildren}.",
			ObjectSchema({
				{ "entities", EntityArraySchema("The entities to resize") },
				{ "axis", EnumSchema("The axis of the box to resize along: its own X, Y or Z (space local), or the world's", { "x", "y", "z" }) },
				{ "side", EnumSchema("Which face moves: the one at the axis's minimum or maximum (the other stays), or both (the center stays); "
					"default max", { "min", "max", "both" }) },
				{ "size", NumberRangeSchema("The box's new size along the axis, in meters (0.001 to 1000000)", BoxResize::c_MinSize, BoxResize::c_MaxSize) },
				{ "delta", NumberSchema("How much the size changes, in meters: positive grows, negative shrinks (instead of size); the result must lie "
					"within size's range") },
				{ "space", EnumSchema("The axes of the box: local (the entities' own, the default) or world", { "local", "world" }) },
				{ "children", EnumSchema("What children of resized entities do: keep their place in the world (the default) or follow, "
					"stretched with their parent", { "keep", "follow" }) },
				{ "individually", BoolSchema("Each entity resizes in a box of its own and gets the size (default false: one box around them)") } },
				{ "entities", "axis" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				const std::vector<Entity> entities = arguments.GetEntities(scene, "entities");
				const std::optional<int> axis = BoxResize::AxisFromString(arguments.GetString("axis"));
				const std::optional<BoxResize::Side> side = BoxResize::SideFromString(arguments.GetString("side", "max"));
				const std::optional<BoxResize::Space> space = BoxResize::SpaceFromString(arguments.GetString("space", "local"));
				const std::optional<BoxResize::Children> children = BoxResize::ChildrenFromString(arguments.GetString("children", "keep"));
				const bool individually = arguments.GetBool("individually", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!axis)
					return EditorCommandResult::InvalidParameters("'axis' must be \"x\", \"y\" or \"z\"");
				if (!side)
					return EditorCommandResult::InvalidParameters("'side' must be \"min\", \"max\" or \"both\"");
				if (!space)
					return EditorCommandResult::InvalidParameters("'space' must be \"local\" or \"world\"");
				if (!children)
					return EditorCommandResult::InvalidParameters("'children' must be \"keep\" or \"follow\"");
				std::string error;
				const std::optional<float> size = ReadNumber(parameters, "size", error);
				const std::optional<float> delta = ReadNumber(parameters, "delta", error);
				if (!error.empty())
					return EditorCommandResult::InvalidParameters(error);
				if (size.has_value() == delta.has_value())
					return EditorCommandResult::InvalidParameters("Give exactly one of 'size' and 'delta'");
				if (size && (*size < BoxResize::c_MinSize || *size > BoxResize::c_MaxSize))
					return EditorCommandResult::InvalidParameters(fmt::format("'size' must be from {} m to {:g} m", BoxResize::c_MinSize, BoxResize::c_MaxSize));

				BoxResize::Options options;
				options.BoxSpace = *space;
				options.ChildrenMode = *children;
				options.Individually = individually;
				std::vector<UUID> ids;
				ids.reserve(entities.size());
				for (const Entity entity : entities)
					ids.push_back(entity.GetUUID());
				const std::optional<BoxResize::Layout> layout = BoxResize::Layout::Measure(scene, ids, options, &error);
				if (!layout)
					return EditorCommandResult::Fail(error);
				std::vector<BoxResize::Write> writes;
				if (!layout->Compute(*axis, *side, BoxResize::Target { size, delta.value_or(0.0f) }, writes, &error))
					return EditorCommandResult::Fail(error);

				// What each box measures before and after, for the result.
				nlohmann::json boxes = nlohmann::json::array();
				for (size_t box = 0; box < layout->GetBoxCount(); box++)
				{
					const float before = layout->GetSize(box, *axis);
					boxes.push_back({ { "entities", ToJson(layout->GetBoxEntities(box)) }, { "before", before }, { "after", size ? *size : before + *delta } });
				}

				SceneEditTransaction transaction(scene, fmt::format("Resize {}", SceneEdit::DescribeEntities(entities)), layout->GetEntities());
				BoxResize::Apply(scene, writes);
				return FinishEdit(context, transaction, {
					{ "space", BoxResize::SpaceToString(layout->GetSpace()) },
					{ "boxes", std::move(boxes) },
					{ "resized", ToJson(layout->GetResizedEntities(*axis)) },
					{ "moved", ToJson(layout->GetMovedEntities(*axis)) },
					{ "keptChildren", ToJson(layout->GetKeptChildren()) } });
			} });
	}

}
