#include "Editor/BoxResize.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/SceneCursor.h"
#include "Editor/SceneEdit.h"
#include "Editor/TransformEdit.h"

#include <Strata/Math/Math.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneSerializer.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// entity.array: copies of entities laid out in a row or around a point, as the Entity menu's Array dialog makes them.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		// At most this many copies in one array: rows of a level's posts, planks and columns, not a scatter.
		constexpr int64_t c_MaxArrayCount = 1000;

		nlohmann::json EnumSchema(std::string description, std::initializer_list<const char*> values)
		{
			nlohmann::json schema = StringSchema(std::move(description));
			schema["enum"] = nlohmann::json::array();
			for (const char* value : values)
				schema["enum"].push_back(value);
			return schema;
		}

		// The entities in their order, without repeats and without those below another listed one (they are copied with it).
		std::vector<Entity> RemoveNested(const std::vector<Entity>& entities)
		{
			std::unordered_set<UUID> listed;
			for (const Entity entity : entities)
				listed.insert(entity.GetUUID());
			std::unordered_set<UUID> seen;
			std::vector<Entity> result;
			for (const Entity entity : entities)
			{
				if (!seen.insert(entity.GetUUID()).second)
					continue;
				bool nested = false;
				for (Entity ancestor = entity.GetParent(); ancestor && !nested; ancestor = ancestor.GetParent())
					nested = listed.contains(ancestor.GetUUID());
				if (!nested)
					result.push_back(entity);
			}
			return result;
		}

		// An optional [x, y, z] parameter: nullopt when absent; an error for anything but three finite numbers.
		std::optional<glm::vec3> ReadOptionalVec3(const nlohmann::json& parameters, const char* name, std::string& error)
		{
			const auto it = parameters.find(name);
			if (it == parameters.end() || it->is_null())
				return std::nullopt;
			const std::optional<glm::vec3> value = ReadVec3(*it);
			if (!value && error.empty())
				error = fmt::format("'{}' must be three finite numbers [x, y, z]", name);
			return value;
		}

		std::optional<float> ReadOptionalNumber(const nlohmann::json& parameters, const char* name, std::string& error)
		{
			const auto it = parameters.find(name);
			if (it == parameters.end() || it->is_null())
				return std::nullopt;
			if (!it->is_number() || !std::isfinite(it->get<double>()))
			{
				if (error.empty())
					error = fmt::format("'{}' must be a finite number", name);
				return std::nullopt;
			}
			return static_cast<float>(it->get<double>());
		}

	}

	void RegisterArrayCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "entity.array",
			"Makes `count` copies of entities (with their descendants) laid out in a row, around a point, or both, in one undo step (while "
			"playing it changes the running copy only): copy n is moved n times the step and turned n times the rotation. The step is an "
			"offset in the world, or a gap between the copies' bounds along one of their axes (gap 0: each copy touches the one before, "
			"whatever their rotation; the bounds are what the entities draw: their mesh's bounds, else their colliders). The rotation turns "
			"about the first entity's origin (around: origin) or the 3D cursor (around: cursor; a ring of columns). Prefab instances stay "
			"instances of their prefab, references between the copied entities point within each copy, and each copy goes right after its "
			"original's earlier copies under the same parent, named as entity.duplicate names them ('Post (1)'). Fails without a change for "
			"an entity with nothing to measure when a gap is given, for a step that goes nowhere (a zero offset and no turn), or when the "
			"scene would be full. Returns {id (the first copy), entities (every copy's roots, copy by copy), count}.",
			ObjectSchema({
				{ "entities", EntityArraySchema("The entities to copy; those below another listed one are copied with it") },
				{ "count", IntegerSchema("How many copies to make (the originals stay where they are)", 1, c_MaxArrayCount) },
				{ "offset", Vec3Schema("The step from one copy to the next in the world, in meters [x, y, z] (instead of gap)") },
				{ "gap", NumberSchema("Instead of offset: the space between the copies' bounds along axis, in meters (0: touching; negative: "
					"overlapping, by less than their size)") },
				{ "axis", EnumSchema("The axis a gap lies along: the entities' own X, Y or Z (space local), or the world's (Y is up); default x", { "x", "y", "z" }) },
				{ "space", EnumSchema("The axes of a gap's bounds: local (the entities' own, the default) or world", { "local", "world" }) },
				{ "rotation", Vec3Schema("The turn from one copy to the next, Euler angles in degrees [x, y, z] (as transforms give them)") },
				{ "around", EnumSchema("What the rotation turns about: the first entity's origin (the default) or the 3D cursor", { "origin", "cursor" }) } },
				{ "entities", "count" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				const std::vector<Entity> originals = RemoveNested(arguments.GetEntities(scene, "entities"));
				const int64_t count = arguments.GetInt("count", 0, 1, c_MaxArrayCount);
				const std::optional<int> axis = BoxResize::AxisFromString(arguments.GetString("axis", "x"));
				const std::optional<BoxResize::Space> space = BoxResize::SpaceFromString(arguments.GetString("space", "local"));
				const std::string around = arguments.GetString("around", "origin");
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!arguments.Has("count"))
					return EditorCommandResult::InvalidParameters("Missing parameter 'count'");
				if (!axis)
					return EditorCommandResult::InvalidParameters("'axis' must be \"x\", \"y\" or \"z\"");
				if (!space)
					return EditorCommandResult::InvalidParameters("'space' must be \"local\" or \"world\"");
				if (around != "origin" && around != "cursor")
					return EditorCommandResult::InvalidParameters("'around' must be \"origin\" or \"cursor\"");
				std::string error;
				const std::optional<glm::vec3> offset = ReadOptionalVec3(parameters, "offset", error);
				const std::optional<float> gap = ReadOptionalNumber(parameters, "gap", error);
				const std::optional<glm::vec3> rotation = ReadOptionalVec3(parameters, "rotation", error);
				if (!error.empty())
					return EditorCommandResult::InvalidParameters(error);
				if (offset && gap)
					return EditorCommandResult::InvalidParameters("Give 'offset' or 'gap', not both");
				// A zero offset, and a turn that comes back to where it started (0 or 360 degrees), step nowhere.
				const glm::quat turn = rotation ? Math::EulerDegreesToQuat(*rotation) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
				const bool moves = gap.has_value() || (offset && *offset != glm::vec3(0.0f));
				const bool turns = std::abs(turn.w) < 1.0f - 1e-7f;
				if (!moves && !turns)
					return EditorCommandResult::InvalidParameters("Give an 'offset', a 'gap' or a 'rotation' that is not zero: copies without one would all lie on the originals");

				size_t entityCount = 0;
				for (const Entity original : originals)
					entityCount += SceneEdit::CollectSubtree(scene, original.GetUUID()).size();
				if (scene.GetEntityCount() + entityCount * static_cast<size_t>(count) > Scene::c_MaxEntities)
					return EditorCommandResult::Fail(fmt::format("The scene is full: it holds at most {} entities", Scene::c_MaxEntities));

				// The step: the offset, or the bounds' size along the axis and the gap (measured as entity.resize measures them).
				glm::vec3 step = offset.value_or(glm::vec3(0.0f));
				if (gap)
				{
					std::vector<UUID> ids;
					ids.reserve(originals.size());
					for (const Entity original : originals)
						ids.push_back(original.GetUUID());
					BoxResize::Options options;
					options.BoxSpace = *space;
					const std::optional<BoxResize::Layout> layout = BoxResize::Layout::Measure(scene, ids, options, &error);
					if (!layout)
						return EditorCommandResult::Fail(fmt::format("Nothing to measure the gap from: {}", error));
					const float size = layout->GetSize(0, *axis);
					if (!(size + *gap > 0.0f))
						return EditorCommandResult::InvalidParameters(fmt::format("'gap' must leave the copies apart: more than -{:g} m, their size along the axis", size));
					step = layout->GetAxis(0, *axis) * (size + *gap);
				}
				const glm::vec3 pivot = around == "cursor" ? context.GetSceneCursor().Position : glm::vec3(scene.GetWorldTransform(originals.front())[3]);

				// Where every copy goes, before anything is made: a copy whose transform cannot be represented under its parent (a parent of
				// zero scale) fails the command without a change.
				struct Original
				{
					Entity Source;
					UUID Parent;
					glm::mat4 ParentWorld = glm::mat4(1.0f);
					glm::mat4 World = glm::mat4(1.0f);
				};
				std::vector<Original> sources;
				sources.reserve(originals.size());
				for (const Entity original : originals)
				{
					const Entity parent = original.GetParent();
					sources.push_back({ original, parent ? parent.GetUUID() : UUID::Null(), parent ? scene.GetWorldTransform(parent) : glm::mat4(1.0f),
						scene.GetWorldTransform(original) });
				}
				std::vector<TransformComponent> locals; // Copy by copy, original by original
				locals.reserve(sources.size() * static_cast<size_t>(count));
				glm::quat turned(1.0f, 0.0f, 0.0f, 0.0f);
				for (int64_t copy = 1; copy <= count; copy++)
				{
					turned = glm::normalize(turn * turned);
					const glm::mat4 move = glm::translate(glm::mat4(1.0f), step * static_cast<float>(copy) + pivot) * glm::mat4_cast(turned)
						* glm::translate(glm::mat4(1.0f), -pivot);
					for (const Original& source : sources)
					{
						const std::optional<TransformComponent> local = TransformEdit::WorldToLocal(source.ParentWorld, move * source.World);
						if (!local)
							return EditorCommandResult::Fail(fmt::format("'{}' cannot be copied there: its transform cannot be represented under its parent",
								source.Source.GetName()));
						locals.push_back(*local);
					}
				}

				SceneEditTransaction transaction(scene, fmt::format("Array {}", SceneEdit::DescribeEntities(originals)), {});
				EntityInstantiationOptions options;
				options.GenerateNewUUIDs = true;
				options.ReportUnknownComponents = false; // Entities of this scene: their unknown components are no news
				const nlohmann::json data = SceneSerializer::SerializeEntities(scene, originals);
				std::vector<Entity> copies; // Copy by copy, original by original
				copies.reserve(locals.size());
				for (int64_t copy = 1; copy <= count; copy++)
				{
					const std::vector<Entity> made = SceneSerializer::DeserializeEntities(scene, data, options, &error);
					for (const Entity entity : made)
						transaction.TrackCreated(entity.GetUUID());
					if (!error.empty() || made.size() != originals.size())
						return RollBackEdit(transaction, fmt::format("Copying failed: {}", error.empty() ? std::string("the copies do not match") : error), EditorCommandError::Failed);
					copies.insert(copies.end(), made.begin(), made.end());
				}

				// Each original's copies right after it, in order: in a sibling list, an original at position p with r originals of the
				// list before it moves r * count further, and its n-th copy goes n after that (as entity.duplicate places one copy).
				std::unordered_map<UUID, std::vector<std::pair<size_t, size_t>>> lists; // Parent -> (original's position, index into sources)
				std::vector<UUID> parents;
				for (size_t index = 0; index < sources.size(); index++)
				{
					auto [list, added] = lists.try_emplace(sources[index].Parent);
					if (added)
						parents.push_back(sources[index].Parent);
					list->second.emplace_back(scene.GetSiblingIndex(sources[index].Source), index);
				}
				std::vector<Scene::EntityPlacement> placements;
				placements.reserve(copies.size());
				const size_t copiesPerOriginal = static_cast<size_t>(count);
				for (const UUID parentId : parents)
				{
					std::vector<std::pair<size_t, size_t>>& positions = lists.at(parentId);
					std::sort(positions.begin(), positions.end());
					for (size_t rank = 0; rank < positions.size(); rank++)
					{
						for (size_t copy = 0; copy < copiesPerOriginal; copy++)
						{
							const Entity made = copies[copy * sources.size() + positions[rank].second];
							placements.push_back({ made.GetUUID(), parentId, positions[rank].first + rank * copiesPerOriginal + copy + 1 });
						}
					}
				}
				if (!scene.PlaceEntities(placements))
					return RollBackEdit(transaction, "Placing the copies failed", EditorCommandError::Failed);
				SceneEdit::NameNumbers numbers;
				nlohmann::json ids = nlohmann::json::array();
				for (size_t index = 0; index < copies.size(); index++)
				{
					Entity made = copies[index];
					TransformComponent& transform = made.GetComponent<TransformComponent>();
					transform.Translation = locals[index].Translation;
					transform.Rotation = locals[index].Rotation;
					transform.Scale = locals[index].Scale;
					made.MarkModified<TransformComponent>();
					SceneEdit::MakeNameUnique(scene, made, &numbers);
					ids.push_back(UUIDToJson(made.GetUUID()));
				}
				return FinishEdit(context, transaction, { { "id", ids.front() }, { "entities", std::move(ids) }, { "count", count } });
			} });
	}

}
