#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/ViewportRuler.h"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

// The Scene view's rulers (Editor/ViewportRuler): viewport.addRuler, viewport.getRulers and viewport.clearRulers, which the
// Measure tool and its menu run.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		nlohmann::json DescribeRulers(const EditorViewport& viewport)
		{
			nlohmann::json rulers = nlohmann::json::array();
			for (const ViewportRuler& ruler : viewport.GetRulers())
				rulers.push_back(ruler.Describe());
			return { { "rulers", std::move(rulers) } };
		}

	}

	void RegisterRulerCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "viewport.addRuler",
			"Adds a ruler to the Scene view: a line from `start` to `end` (world points [x, y, z]) drawn with its length in meters "
			"(\"4.00 m\"), its run along each world axis and its slope, as the Measure tool's drag leaves one (for jump gaps, door "
			"heights, corridor widths; scene.raycast finds surface points to measure between). A view change: no undo step, never "
			"drawn in the Game view or in the game's captures; each scene keeps its own until they are cleared (at most 64: a further "
			"one replaces the oldest), saved with the editor's viewport state of the project. Returns {index, ruler: {start, end, "
			"length, delta: [dx, dy, dz], slope (degrees from the horizontal)}, count}.",
			ObjectSchema({
				{ "start", Vec3Schema("Where the ruler starts, in the world [x, y, z]") },
				{ "end", Vec3Schema("Where it ends, in the world [x, y, z]") } },
				{ "start", "end" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				ViewportRuler ruler;
				for (const auto& [name, field] : { std::pair { "start", &ruler.Start }, std::pair { "end", &ruler.End } })
				{
					const auto it = parameters.find(name);
					if (it == parameters.end())
						return EditorCommandResult::InvalidParameters(fmt::format("Missing parameter '{}'", name));
					const std::optional<glm::vec3> point = ReadVec3(*it);
					if (!point)
						return EditorCommandResult::InvalidParameters(fmt::format("'{}' must be three finite numbers [x, y, z]", name));
					*field = *point;
				}
				if (!std::isfinite(ruler.GetLength()))
					return EditorCommandResult::InvalidParameters("The ruler's length is not finite: its ends are too far apart");
				EditorViewport& viewport = context.GetViewport();
				viewport.AddRuler(ruler);
				return EditorCommandResult::Ok({ { "index", viewport.GetRulers().size() - 1 }, { "ruler", ruler.Describe() },
					{ "count", viewport.GetRulers().size() } });
			}, EditorCommandKind::Session, EditorCommandResults::Session });

		registry.Register({ "viewport.getRulers",
			"The edited scene's rulers in the Scene view, oldest first: {rulers: [{start, end, length (meters), delta: [dx, dy, dz], "
			"slope (degrees from the horizontal)}]}. viewport.addRuler adds one, viewport.clearRulers removes them.",
			ObjectSchema({}),
			[](EditorContext& context, const nlohmann::json&)
			{
				return EditorCommandResult::Ok(DescribeRulers(context.GetViewport()));
			}, EditorCommandKind::Query, EditorCommandResults::Session });

		registry.Register({ "viewport.clearRulers",
			"Removes the edited scene's rulers from the Scene view: all of them, or with `index` the one at that place of "
			"viewport.getRulers' list (the later ones move up). A view change: no undo step. Returns the rulers left like "
			"viewport.getRulers.",
			ObjectSchema({ { "index", IntegerSchema("The ruler to remove (0 is the oldest); all of them when absent", 0,
				static_cast<int64_t>(ViewportRuler::c_MaxPerScene) - 1) } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const int64_t index = arguments.GetInt("index", -1, 0, static_cast<int64_t>(ViewportRuler::c_MaxPerScene) - 1);
				if (!arguments.IsValid())
					return arguments.Fail();
				EditorViewport& viewport = context.GetViewport();
				if (index < 0)
					viewport.ClearRulers();
				else if (!viewport.RemoveRuler(static_cast<size_t>(index)))
					return EditorCommandResult::InvalidParameters(fmt::format("There is no ruler {}: the scene has {}", index, viewport.GetRulers().size()));
				return EditorCommandResult::Ok(DescribeRulers(viewport));
			}, EditorCommandKind::Session, EditorCommandResults::Session });
	}

}
