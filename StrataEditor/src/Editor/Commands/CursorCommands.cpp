#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/HierarchyView.h"
#include "Editor/SceneCursor.h"
#include "Editor/SceneEdit.h"
#include "Editor/ViewportToolSettings.h"

#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>

#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

// The Scene view's 3D cursor (Editor/SceneCursor): viewport.setCursor and viewport.getCursor, and entity.moveTo, which moves
// the selection to it.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		// The mean of the entities' origins in the world; nullopt for none.
		std::optional<glm::vec3> GetMeanOrigin(const Scene& scene, std::span<const UUID> ids)
		{
			glm::vec3 sum(0.0f);
			size_t count = 0;
			for (const UUID id : ids)
			{
				if (const Entity entity = scene.GetEntityByUUID(id))
				{
					sum += glm::vec3(scene.GetWorldTransform(entity)[3]);
					count++;
				}
			}
			if (count == 0)
				return std::nullopt;
			return sum / static_cast<float>(count);
		}

	}

	void RegisterCursorCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "viewport.setCursor",
			"Places the Scene view's 3D cursor, a point and orientation in the world where things go (as Blender's): give its position and "
			"rotation (Euler angles in degrees), or `at` the selection (the mean of the selected entities' origins), the active entity (the "
			"selection's primary one: its origin and rotation), the world's origin (rotation reset) or the grid (its position rounded to the "
			"nearest multiple of the view's move step, viewport.getSettings' translateSnap, along each world axis). Placing it shows it; `visible` false "
			"hides it. A view change: no undo step; each scene keeps its own cursor, saved with the editor's viewport state of the project and "
			"back when the scene opens again (a scene that never had one starts with it hidden at the origin). viewport.setSettings {pivot: "
			"\"Cursor\"} turns and scales the selection around it (and shows it). Returns the cursor {position, rotation, visible} like "
			"viewport.getCursor.",
			ObjectSchema({
				{ "position", Vec3Schema("Where the cursor goes, in the world [x, y, z]") },
				{ "rotation", Vec3Schema("The cursor's orientation as Euler angles in degrees [x, y, z]") },
				{ "at", [] {
					nlohmann::json schema = StringSchema("Instead of a position: \"selection\" (the selected entities' mean origin), \"active\" (the "
						"primary selected entity's origin and rotation), \"origin\" (the world's origin, rotation reset) or \"grid\" (its position "
						"rounded to the move step's grid)");
					schema["enum"] = { "selection", "active", "origin", "grid" };
					return schema;
				}() },
				{ "visible", BoolSchema("Whether the Scene view draws it (default: true when it is placed)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const std::string at = arguments.GetString("at", "");
				if (!arguments.IsValid())
					return arguments.Fail();
				const bool placed = parameters.contains("position") || parameters.contains("rotation") || !at.empty();
				if (!at.empty() && (parameters.contains("position") || parameters.contains("rotation")))
					return EditorCommandResult::InvalidParameters("Give 'at' or 'position' and 'rotation', not both");

				std::string error;
				SceneCursor base = context.GetSceneCursor();
				// Placing it shows it, unless 'visible' says otherwise.
				if (placed)
					base.Visible = true;
				std::optional<SceneCursor> cursor = SceneCursor::FromJson(parameters, base, &error);
				if (!cursor)
					return EditorCommandResult::InvalidParameters(error);
				const Scene& scene = *context.GetActiveScene();
				if (at == "selection")
				{
					const std::optional<glm::vec3> center = GetMeanOrigin(scene, context.GetSelection());
					if (!center)
						return EditorCommandResult::Fail("Nothing is selected to put the cursor at");
					cursor->Position = *center;
				}
				else if (at == "active")
				{
					const Entity primary = context.GetPrimarySelection();
					if (!primary)
						return EditorCommandResult::Fail("No entity is active (selected) to put the cursor at");
					TransformComponent world;
					world.SetTransform(scene.GetWorldTransform(primary));
					cursor->Position = world.Translation;
					cursor->Rotation = world.Rotation;
				}
				else if (at == "origin")
				{
					cursor->Position = glm::vec3(0.0f);
					cursor->Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
				}
				else if (at == "grid")
				{
					// Shift+S's Cursor to Grid: the grid the view snaps moves to (Grid snapping's positions).
					const float step = context.GetViewport().GetToolSettings().TranslateSnap;
					if (!(step > 0.0f))
						return EditorCommandResult::Fail("The move step is not positive: there is no grid to put the cursor on");
					const glm::vec3 rounded = glm::round(cursor->Position / step) * step;
					// A step far below the cursor's distance from the origin leaves the float range: no grid point there.
					if (!std::isfinite(rounded.x) || !std::isfinite(rounded.y) || !std::isfinite(rounded.z))
						return EditorCommandResult::Fail("The move step is too small for the cursor's position: no grid point is representable there");
					cursor->Position = rounded;
				}
				else if (!at.empty())
				{
					return EditorCommandResult::InvalidParameters("'at' must be \"selection\", \"active\", \"origin\" or \"grid\"");
				}
				context.GetSceneCursor() = *cursor;
				return EditorCommandResult::Ok(cursor->ToJson());
			}, EditorCommandKind::Session, EditorCommandResults::Session });

		registry.Register({ "viewport.getCursor",
			"The Scene view's 3D cursor: {position: [x, y, z], rotation: [x, y, z] (Euler angles in degrees), visible (placed and drawn)}.",
			ObjectSchema({}),
			[](EditorContext& context, const nlohmann::json&)
			{
				return EditorCommandResult::Ok(context.GetSceneCursor().ToJson());
			}, EditorCommandKind::Query, EditorCommandResults::Session });

		registry.Register({ "entity.moveTo",
			"Moves entities to a point of the world (Shift+S's Selection to Cursor, with the 3D cursor's position from viewport.getCursor): each "
			"entity's origin goes there, or with keepOffsets they move together so that the mean of their origins does; with grid instead of a "
			"position each origin goes to the nearest multiple of grid (meters) along the world's axes (Shift+S's Selection to Grid). Entities listed below "
			"another listed one move with it. Rotations and scales stay exactly. Fails without moving anything when an entity cannot move (its "
			"parent's transform is singular, a parent of zero scale). One undo step (while playing it changes the running copy only). Returns "
			"{moved: [ids], unchanged: [ids]} (unchanged: already there).",
			ObjectSchema({
				{ "entities", EntityArraySchema("The entities to move") },
				{ "position", Vec3Schema("Where they go, in the world [x, y, z] (or grid)") },
				{ "grid", [] {
					// Any step the view's move step can be (viewport.setSettings' translateSnap: above 0), so Shift+S's Selection to
					// Grid works whatever it is.
					nlohmann::json schema = NumberSchema("Instead of position: the grid's step in meters (above 0, at most 1000000); each origin goes to its "
						"nearest grid point");
					schema["exclusiveMinimum"] = 0.0;
					schema["maximum"] = 1000000.0;
					return schema;
				}() },
				{ "keepOffsets", BoolSchema("Move them together, keeping where they are relative to each other (default false: each to the point)") } },
				{ "entities" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				const std::vector<Entity> entities = arguments.GetEntities(scene, "entities");
				const bool keepOffsets = arguments.GetBool("keepOffsets", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				const auto positionIt = parameters.find("position");
				const auto gridIt = parameters.find("grid");
				if ((positionIt != parameters.end()) == (gridIt != parameters.end()))
					return EditorCommandResult::InvalidParameters("Give exactly one of 'position' and 'grid'");
				std::optional<float> grid;
				if (gridIt != parameters.end())
				{
					// Read as double: converting a number beyond the float range to float is undefined; a step that is 0 as a float
					// is none.
					const double step = gridIt->is_number() ? gridIt->get<double>() : -1.0;
					if (!std::isfinite(step) || !(step > 0.0) || step > 1000000.0 || !(static_cast<float>(step) > 0.0f))
						return EditorCommandResult::InvalidParameters("'grid' must be a step above 0 and at most 1000000 meters");
					if (keepOffsets)
						return EditorCommandResult::InvalidParameters("'keepOffsets' moves to a position: not with 'grid'");
					grid = static_cast<float>(gridIt->get<double>());
				}
				const std::optional<glm::vec3> position = positionIt != parameters.end() ? ReadVec3(*positionIt) : glm::vec3(0.0f);
				if (!position)
					return EditorCommandResult::InvalidParameters("'position' must be three finite numbers [x, y, z]");

				std::vector<UUID> ids;
				ids.reserve(entities.size());
				for (const Entity entity : entities)
					ids.push_back(entity.GetUUID());
				const std::vector<UUID> roots = HierarchyView::GetTopmostInHierarchyOrder(scene, ids);
				const glm::vec3 mean = GetMeanOrigin(scene, roots).value_or(*position);

				// Every new translation first, so that an entity that cannot move fails the command before anything moved. Only the
				// translation changes (the world offset taken into the parent's space): rotations and scales stay exactly.
				struct Move
				{
					Entity Target;
					glm::vec3 Translation { 0.0f };
				};
				std::vector<Move> moves;
				nlohmann::json moved = nlohmann::json::array();
				nlohmann::json unchanged = nlohmann::json::array();
				for (const UUID id : roots)
				{
					const Entity entity = scene.GetEntityByUUID(id);
					const glm::vec3 origin(scene.GetWorldTransform(entity)[3]);
					const glm::vec3 target = grid ? glm::round(origin / *grid) * *grid : *position;
					// A step far below the origin's distance from the world's origin leaves the float range: no grid point there.
					if (!std::isfinite(target.x) || !std::isfinite(target.y) || !std::isfinite(target.z))
					{
						return EditorCommandResult::Fail(fmt::format("'{}' cannot go to the grid: the step is too small for where it is",
							entity.GetName()));
					}
					const glm::vec3 offset = keepOffsets ? target - mean : target - origin;
					if (offset == glm::vec3(0.0f))
					{
						unchanged.push_back(UUIDToJson(id));
						continue;
					}
					glm::vec3 localOffset = offset;
					if (const Entity parent = entity.GetParent())
					{
						const glm::mat4 parentWorld = scene.GetWorldTransform(parent);
						if (!(std::abs(glm::determinant(parentWorld)) > Scene::c_MinInvertibleDeterminant))
							return EditorCommandResult::Fail(fmt::format("'{}' cannot move: its parent's transform is singular (a scale of zero)", entity.GetName()));
						localOffset = glm::vec3(glm::inverse(parentWorld) * glm::vec4(offset, 0.0f));
					}
					const glm::vec3 translation = entity.GetComponent<TransformComponent>().Translation + localOffset;
					if (!std::isfinite(translation.x) || !std::isfinite(translation.y) || !std::isfinite(translation.z))
						return EditorCommandResult::Fail(fmt::format("'{}' cannot move there: its position would not be finite", entity.GetName()));
					moves.push_back({ entity, translation });
					moved.push_back(UUIDToJson(id));
				}

				SceneEditTransaction transaction(scene, fmt::format("Move {}", SceneEdit::DescribeEntities(entities)), roots);
				for (Move& move : moves)
				{
					move.Target.GetComponent<TransformComponent>().Translation = move.Translation;
					move.Target.MarkModified<TransformComponent>();
				}
				return FinishEdit(context, transaction, { { "moved", std::move(moved) }, { "unchanged", std::move(unchanged) } });
			} });
	}

}
