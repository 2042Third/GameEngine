#include "Editor/ViewportToolSettings.h"

#include "Editor/CommandUtils.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <tuple>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr std::pair<GameViewMode, const char*> c_GameViewModeNames[] = {
			{ GameViewMode::Free, "free" },
			{ GameViewMode::Aspect16x9, "16:9" },
			{ GameViewMode::Aspect16x10, "16:10" },
			{ GameViewMode::Aspect4x3, "4:3" },
			{ GameViewMode::Aspect21x9, "21:9" },
			{ GameViewMode::Fixed1920x1080, "1920x1080" },
			{ GameViewMode::Fixed1280x720, "1280x720" },
			{ GameViewMode::Custom, "custom" },
			{ GameViewMode::GameRequest, "game" } };

		// viewport.setSettings parameters and the saved keys they set (gameView has a mapping of its own).
		constexpr std::pair<const char*, const char*> c_ParameterNames[] = {
			{ "gizmo", "Gizmo" },
			{ "space", "Space" },
			{ "pivot", "Pivot" },
			{ "snap", "Snap" },
			{ "snapBase", "SnapBase" },
			{ "alignToSurface", "AlignToSurface" },
			{ "translateSnap", "TranslateSnap" },
			{ "rotateSnap", "RotateSnap" },
			{ "scaleSnap", "ScaleSnap" },
			{ "editPose", "EditPose" }
		};

		nlohmann::json SnapTargetsToJson(const SnapTargets& targets)
		{
			nlohmann::json names = nlohmann::json::array();
			for (const SnapTarget target : c_SnapTargetOrder)
			{
				if (targets.Has(target))
					names.push_back(SnapTargetToString(target));
			}
			return names;
		}

		// A list of target names: at least one, each once, at most one of Increment and Grid. Fails with what is wrong (after the
		// key's name).
		std::optional<SnapTargets> SnapTargetsFromJson(const nlohmann::json& json, std::string* outError)
		{
			const char* expected = "must be a list of \"Increment\", \"Grid\", \"Vertex\", \"Edge\", \"EdgeCenter\", \"Surface\" and \"Cursor\"";
			if (!json.is_array() || json.empty())
			{
				*outError = fmt::format("{} (at least one)", expected);
				return std::nullopt;
			}
			SnapTargets targets;
			targets.Set(SnapTarget::Increment, false);
			for (const nlohmann::json& name : json)
			{
				const std::optional<SnapTarget> target = name.is_string() ? SnapTargetFromString(name.get<std::string>()) : std::nullopt;
				if (!target)
				{
					*outError = fmt::format("{}: {} is none", expected, name.dump());
					return std::nullopt;
				}
				if (targets.Has(*target))
				{
					*outError = fmt::format("names \"{}\" twice", SnapTargetToString(*target));
					return std::nullopt;
				}
				const bool step = *target == SnapTarget::Increment || *target == SnapTarget::Grid;
				if (step && targets.GetStep())
				{
					*outError = "holds both \"Increment\" and \"Grid\": a move rounds to one step";
					return std::nullopt;
				}
				targets.Set(*target, true);
			}
			return targets;
		}

		constexpr std::pair<const char*, const char*> c_GameViewNames[] = {
			{ "mode", "Mode" },
			{ "width", "Width" },
			{ "height", "Height" }
		};

	}

	const char* GameViewModeToString(GameViewMode mode)
	{
		for (const auto& [value, name] : c_GameViewModeNames)
		{
			if (value == mode)
				return name;
		}
		return "free";
	}

	std::optional<GameViewMode> GameViewModeFromString(std::string_view text)
	{
		for (const auto& [value, name] : c_GameViewModeNames)
		{
			if (text == name)
				return value;
		}
		return std::nullopt;
	}

	const char* AnimationEditPoseToString(AnimationEditPose pose)
	{
		return pose == AnimationEditPose::ClipStart ? "clipStart" : "rest";
	}

	const char* GetEditPoseLabel(AnimationEditPose pose)
	{
		return pose == AnimationEditPose::ClipStart ? "First frame of the animation" : "Rest pose";
	}

	std::optional<AnimationEditPose> AnimationEditPoseFromString(std::string_view text)
	{
		if (text == "rest")
			return AnimationEditPose::Rest;
		if (text == "clipStart")
			return AnimationEditPose::ClipStart;
		return std::nullopt;
	}

	void ViewportToolSettings::WriteJson(nlohmann::json& settings) const
	{
		settings["Gizmo"] = GizmoOperationToString(Gizmo);
		settings["Space"] = GizmoSpaceToString(Space);
		settings["Pivot"] = TransformPivotToString(Pivot);
		settings["Snap"] = Snap;
		// Older editors read the step alone.
		settings["SnapTo"] = SnapTargetToString(SnapTo.GetStep().value_or(SnapTarget::Increment));
		settings["SnapTargets"] = SnapTargetsToJson(SnapTo);
		settings["SnapBase"] = SnapBaseToString(SnapWith);
		settings["AlignToSurface"] = AlignToSurface;
		settings["TranslateSnap"] = TranslateSnap;
		settings["RotateSnap"] = RotateSnap;
		settings["ScaleSnap"] = ScaleSnap;
		settings["GameView"] = { { "Mode", GameViewModeToString(GameView.Mode) }, { "Width", GameView.Width }, { "Height", GameView.Height } };
		settings["EditPose"] = AnimationEditPoseToString(EditPose);
	}

	bool ViewportToolSettings::ReadJson(const nlohmann::json& json, std::string* outError)
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};
		if (!json.is_object())
			return fail("the viewport settings must be an object");

		ViewportToolSettings result = *this;
		if (const auto it = json.find("Snap"); it != json.end())
		{
			if (!it->is_boolean())
				return fail("'Snap' must be true or false");
			result.Snap = it->get<bool>();
		}
		if (const auto it = json.find("SnapTo"); it != json.end())
		{
			const std::optional<SnapTarget> target = it->is_string() ? SnapTargetFromString(it->get<std::string>()) : std::nullopt;
			if (!target || (*target != SnapTarget::Increment && *target != SnapTarget::Grid))
				return fail("'SnapTo' must be \"Increment\" or \"Grid\"");
			result.SnapTo = { *target };
		}
		// The whole set wins over the step older editors write alone.
		if (const auto it = json.find("SnapTargets"); it != json.end())
		{
			std::string error;
			const std::optional<SnapTargets> targets = SnapTargetsFromJson(*it, &error);
			if (!targets)
				return fail("'SnapTargets' " + error);
			result.SnapTo = *targets;
		}
		if (const auto it = json.find("SnapBase"); it != json.end())
		{
			const std::optional<SnapBase> base = it->is_string() ? SnapBaseFromString(it->get<std::string>()) : std::nullopt;
			if (!base)
				return fail("'SnapBase' must be \"Closest\", \"Center\", \"Median\" or \"Active\"");
			result.SnapWith = *base;
		}
		if (const auto it = json.find("AlignToSurface"); it != json.end())
		{
			if (!it->is_boolean())
				return fail("'AlignToSurface' must be true or false");
			result.AlignToSurface = it->get<bool>();
		}
		if (const auto it = json.find("Gizmo"); it != json.end())
		{
			const std::optional<GizmoOperation> operation = it->is_string() ? GizmoOperationFromString(it->get<std::string>()) : std::nullopt;
			if (!operation)
				return fail("'Gizmo' must be \"None\", \"Translate\", \"Rotate\", \"Scale\", \"Resize\" or \"Measure\"");
			result.Gizmo = *operation;
		}
		if (const auto it = json.find("Space"); it != json.end())
		{
			const std::optional<GizmoSpace> space = it->is_string() ? GizmoSpaceFromString(it->get<std::string>()) : std::nullopt;
			if (!space)
				return fail("'Space' must be \"Local\" or \"World\"");
			result.Space = *space;
		}
		if (const auto it = json.find("Pivot"); it != json.end())
		{
			const std::optional<TransformPivot> pivot = it->is_string() ? TransformPivotFromString(it->get<std::string>()) : std::nullopt;
			if (!pivot)
				return fail("'Pivot' must be \"Median\", \"BoundingBoxCenter\", \"ActiveElement\", \"IndividualOrigins\" or \"Cursor\"");
			result.Pivot = *pivot;
		}
		if (const auto it = json.find("GameView"); it != json.end())
		{
			if (!it->is_object())
				return fail("'GameView' must be an object {Mode, Width, Height}");
			if (const auto mode = it->find("Mode"); mode != it->end())
			{
				const std::optional<GameViewMode> parsed = mode->is_string() ? GameViewModeFromString(mode->get<std::string>()) : std::nullopt;
				if (!parsed)
					return fail("'GameView.Mode' must be \"free\", \"16:9\", \"16:10\", \"4:3\", \"21:9\", \"1920x1080\", \"1280x720\", \"custom\" or \"game\"");
				result.GameView.Mode = *parsed;
			}
			for (const auto& [key, value] : { std::pair<const char*, uint32_t*> { "Width", &result.GameView.Width }, { "Height", &result.GameView.Height } })
			{
				if (const auto size = it->find(key); size != it->end())
				{
					if (!size->is_number_integer() || size->get<int64_t>() < GameViewSettings::c_MinSize || size->get<int64_t>() > GameViewSettings::c_MaxSize)
						return fail(fmt::format("'GameView.{}' must be an integer from {} to {}", key, GameViewSettings::c_MinSize, GameViewSettings::c_MaxSize));
					*value = static_cast<uint32_t>(size->get<int64_t>());
				}
			}
			for (const auto& [key, unused] : it->items())
			{
				if (key != "Mode" && key != "Width" && key != "Height")
					return fail(fmt::format("'GameView' has no '{}' (Mode, Width, Height)", key));
			}
		}
		if (const auto it = json.find("EditPose"); it != json.end())
		{
			const std::optional<AnimationEditPose> pose = it->is_string() ? AnimationEditPoseFromString(it->get<std::string>()) : std::nullopt;
			if (!pose)
				return fail("'EditPose' must be \"rest\" or \"clipStart\"");
			result.EditPose = *pose;
		}
		for (const auto& [key, value, maximum] : { std::tuple<const char*, float*, float> { "TranslateSnap", &result.TranslateSnap, c_MaxTranslateSnap },
			{ "RotateSnap", &result.RotateSnap, c_MaxRotateSnap }, { "ScaleSnap", &result.ScaleSnap, c_MaxScaleSnap } })
		{
			if (const auto it = json.find(key); it != json.end())
			{
				// Read as double: converting a number beyond the float range to float is undefined.
				const double number = it->is_number() ? it->get<double>() : -1.0;
				if (!std::isfinite(number) || !(number > 0.0) || number > maximum)
					return fail(fmt::format("'{}' must be a number above 0 and at most {}", key, maximum));
				*value = static_cast<float>(number);
			}
		}
		*this = result;
		return true;
	}

	void ViewportToolSettings::AddCommandSchema(nlohmann::json& properties)
	{
		properties["gizmo"] = { { "type", "string" }, { "enum", { "None", "Translate", "Rotate", "Scale", "Resize", "Measure" } },
			{ "description", "The Scene view's transform tool: no gizmo, the move, rotate or scale gizmo, \"Resize\", the Resize tool's face "
				"handles (a face moves while the opposite one stays, as entity.resize does), or \"Measure\", whose drags leave rulers "
				"(viewport.addRuler)" } };
		properties["space"] = { { "type", "string" }, { "enum", { "Local", "World" } }, { "description", "Space the gizmo works in" } };
		properties["pivot"] = { { "type", "string" }, { "enum", { "Median", "BoundingBoxCenter", "ActiveElement", "IndividualOrigins", "Cursor" } },
			{ "description", "What the gizmo and the modal transform turn and scale the selection around (the gizmo is drawn there): the mean of "
				"the selected entities' origins (the default), the center of the box around them, the primary entity's origin, or each "
				"entity's own origin (positions then stay when scaling), or the 3D cursor (viewport.setCursor)" } };
		properties["snap"] = CommandUtils::BoolSchema("Snap gizmo drags to the steps below (holding Ctrl inverts it)");
		nlohmann::json targetNames = nlohmann::json::array();
		for (const SnapTarget target : c_SnapTargetOrder)
			targetNames.push_back(SnapTargetToString(target));
		const nlohmann::json targetSchema = { { "type", "string" }, { "enum", targetNames } };
		properties["snapTo"] = { { "oneOf", nlohmann::json::array({ targetSchema,
				{ { "type", "array" }, { "items", targetSchema }, { "minItems", 1 }, { "uniqueItems", true } } }) },
			{ "description", "What snapped moves snap to (Blender's Snap To), one name or a list: a step, \"Increment\" (the default: moves by "
				"multiples of translateSnap) or \"Grid\" (the moved position on multiples of it along the axes it moves along), not both; and "
				"elements near the mouse, which win while one is within about a text height: \"Vertex\", \"Edge\" (its point nearest the mouse), "
				"\"EdgeCenter\", \"Surface\" (under the mouse) and \"Cursor\" (the shown 3D cursor). Gizmo moves, G, Shift+D and Resize faces "
				"snap; rotation and scale always snap in increments. viewport.getSettings returns the list" } };
		properties["snapBase"] = { { "type", "string" }, { "enum", { "Closest", "Center", "Median", "Active" } },
			{ "description", "What of the selection lands on an element target (Blender's Snap Base): \"Closest\" (the default) the selection's "
				"vertex or box corner nearest the target (on a surface it rests there: box centered over the point, lowest point on the "
				"surface), \"Center\" the pivot a move is measured from, \"Median\" the mean of the moved origins, \"Active\" the primary "
				"entity's origin" } };
		properties["alignToSurface"] = CommandUtils::BoolSchema("A move snapped onto a surface also turns the selection so that the primary "
			"entity's up axis (+Y) lies along the surface's normal (props on slopes)");
		properties["translateSnap"] = CommandUtils::NumberRangeSchema("Move snapping step in world units", 0.0, c_MaxTranslateSnap);
		properties["rotateSnap"] = CommandUtils::NumberRangeSchema("Rotation snapping step in degrees", 0.0, c_MaxRotateSnap);
		properties["scaleSnap"] = CommandUtils::NumberRangeSchema("Scale snapping step", 0.0, c_MaxScaleSnap);
		properties["gameView"] = CommandUtils::ObjectSchema({
			{ "mode", { { "type", "string" }, { "enum", { "free", "16:9", "16:10", "4:3", "21:9", "1920x1080", "1280x720", "custom", "game" } },
				{ "description", "The Game view's image: free fills the panel, an aspect ratio is the largest image of it inside the panel "
					"(letterboxed), a size renders at exactly those pixels scaled to fit, custom uses width and height, game the resolution the "
					"running game asked for (free without a request)" } } },
			{ "width", CommandUtils::IntegerSchema("Width of the custom size", GameViewSettings::c_MinSize, GameViewSettings::c_MaxSize) },
			{ "height", CommandUtils::IntegerSchema("Height of the custom size", GameViewSettings::c_MinSize, GameViewSettings::c_MaxSize) } });
		properties["editPose"] = { { "type", "string" }, { "enum", { "rest", "clipStart" } },
			{ "description", "What skinned characters of the edited scene show while it does not play: \"rest\" (the default) their "
				"skeleton's rest pose, \"clipStart\" the first frame of what they play on start (the controller's default state's clip, "
				"else the Animator's Clip; the rest pose without either). animation.preview requests win over both, and play mode is "
				"unchanged" } };
	}

	float ViewportToolSettings::GetSnapStep(GizmoOperation operation) const
	{
		switch (operation)
		{
			case GizmoOperation::Translate:
			case GizmoOperation::Resize:    return TranslateSnap;
			case GizmoOperation::Rotate:    return RotateSnap;
			case GizmoOperation::Scale:     return ScaleSnap;
			case GizmoOperation::None:
			case GizmoOperation::Measure:   break;
		}
		return 0.0f;
	}

	std::string ViewportToolSettings::GetSnapStepText(GizmoOperation operation) const
	{
		// At most three decimals, without trailing zeros.
		const auto format = [](float value)
		{
			std::string text = fmt::format("{:.3f}", value);
			while (!text.empty() && text.back() == '0')
				text.pop_back();
			if (!text.empty() && text.back() == '.')
				text.pop_back();
			return text;
		};
		switch (operation)
		{
			case GizmoOperation::Translate:
			{
				if (const std::optional<SnapTarget> step = SnapTo.GetStep())
					return fmt::format("{}{} m", *step == SnapTarget::Grid ? "Grid " : "", format(TranslateSnap));
				std::string names;
				for (const SnapTarget target : c_SnapTargetOrder)
				{
					if (SnapTo.Has(target))
						names += (names.empty() ? "" : ", ") + std::string(GetSnapTargetLabel(target));
				}
				return names;
			}
			case GizmoOperation::Rotate: return fmt::format("{}\xc2\xb0", format(RotateSnap));
			case GizmoOperation::Scale:  return format(ScaleSnap);
			// The Resize tool lands faces on the grid's absolute positions.
			case GizmoOperation::Resize: return fmt::format("Grid {} m", format(TranslateSnap));
			// The Measure tool's ends snap to vertices and edges with Ctrl, never to a step.
			case GizmoOperation::None:
			case GizmoOperation::Measure: break;
		}
		return std::string();
	}

	void ViewportToolSettings::DescribeForCommand(nlohmann::json& result) const
	{
		nlohmann::json values = nlohmann::json::object();
		WriteJson(values);
		for (const auto& [parameter, key] : c_ParameterNames)
			result[parameter] = values[key];
		result["snapTo"] = values["SnapTargets"];
		result["gameView"] = { { "mode", GameViewModeToString(GameView.Mode) }, { "width", GameView.Width }, { "height", GameView.Height } };
	}

	bool ViewportToolSettings::ApplyCommandParameters(const nlohmann::json& parameters, std::string* outError)
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};
		nlohmann::json changes = nlohmann::json::object();
		for (const auto& [parameter, key] : c_ParameterNames)
		{
			if (const auto it = parameters.find(parameter); it != parameters.end())
				changes[key] = *it;
		}
		// One target or a list of them: the saved set.
		if (const auto snapTo = parameters.find("snapTo"); snapTo != parameters.end())
			changes["SnapTargets"] = snapTo->is_string() ? nlohmann::json::array({ *snapTo }) : *snapTo;
		if (const auto gameView = parameters.find("gameView"); gameView != parameters.end())
		{
			if (!gameView->is_object())
				return fail("Parameter 'gameView' must be an object {mode, width, height}");
			nlohmann::json values = nlohmann::json::object();
			for (const auto& [name, value] : gameView->items())
			{
				const auto known = std::find_if(std::begin(c_GameViewNames), std::end(c_GameViewNames), [&name](const auto& names) { return name == names.first; });
				if (known == std::end(c_GameViewNames))
					return fail(fmt::format("Parameter 'gameView' has no '{}' (mode, width, height)", name));
				values[known->second] = value;
			}
			changes["GameView"] = std::move(values);
		}

		const GizmoOperation previous = Gizmo;
		std::string error;
		if (!ReadJson(changes, &error))
		{
			// The saved state names its values in PascalCase; the parameters are camelCase.
			for (const auto& [parameter, key] : c_ParameterNames)
			{
				const std::string quoted = fmt::format("'{}'", key);
				if (const size_t position = error.find(quoted); position != std::string::npos)
					error.replace(position, quoted.size(), fmt::format("Parameter '{}'", parameter));
			}
			if (const size_t position = error.find("'SnapTargets'"); position != std::string::npos)
				error.replace(position, std::string("'SnapTargets'").size(), "Parameter 'snapTo'");
			for (const auto& [parameter, key] : c_GameViewNames)
			{
				const std::string quoted = fmt::format("'GameView.{}'", key);
				if (const size_t position = error.find(quoted); position != std::string::npos)
					error.replace(position, quoted.size(), fmt::format("Parameter 'gameView.{}'", parameter));
			}
			return fail(std::move(error));
		}
		// However Resize was chosen (the toolbar, the tool menu, an agent), T goes back to the tool in use before it.
		if (Gizmo == GizmoOperation::Resize && previous != GizmoOperation::Resize)
			ResizeReturn = previous;
		return true;
	}

}
