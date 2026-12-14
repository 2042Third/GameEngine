#include "Editor/Commands/ViewLayoutCommands.h"

#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/SceneView.h"
#include "Editor/ViewportRenderer.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

// viewport.getLayout and viewport.setLayout: which of the Scene view's four views show, and how.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		constexpr const char* c_LayoutError = "Parameter 'layout' must be \"single\", \"sideBySide\", \"stacked\" or \"quad\"";

		nlohmann::json LayoutSchema(std::string description)
		{
			return { { "type", "string" }, { "enum", { "single", "sideBySide", "stacked", "quad" } }, { "description", std::move(description) } };
		}

	}

	nlohmann::json DescribeSceneLayout(const EditorViewport& viewport)
	{
		nlohmann::json views = nlohmann::json::array();
		for (uint32_t slot = 1; slot <= EditorViewport::c_MaxViews; slot++)
		{
			const SceneView& view = viewport.GetView(slot);
			const EditorCamera& camera = view.GetCamera();
			views.push_back({
				{ "view", slot },
				{ "shown", viewport.IsViewShown(slot) },
				{ "size", { view.GetSize().x, view.GetSize().y } },
				{ "axis", SceneViewAxisToString(camera.GetAxis()) },
				{ "projection", CameraProjectionToString(camera.GetProjection()) },
				{ "locked", camera.IsRotationLocked() },
				{ "quality", ViewportQualityToString(view.GetSettings().Quality) } });
		}
		const std::optional<SceneLayout> maximizedFrom = viewport.GetMaximizedFrom();
		return {
			// A maximized view shows alone: the layout is the one it returns to.
			{ "layout", SceneLayoutToString(maximizedFrom.value_or(viewport.GetLayout())) },
			{ "maximized", maximizedFrom ? nlohmann::json(viewport.GetActiveViewSlot()) : nlohmann::json() },
			{ "layoutBeforeQuad", SceneLayoutToString(viewport.GetLayoutBeforeQuad()) },
			{ "activeView", viewport.GetActiveViewSlot() },
			{ "split", { viewport.GetSplit().x, viewport.GetSplit().y } },
			{ "views", std::move(views) }
		};
	}

	nlohmann::json ViewParameterSchema()
	{
		return IntegerSchema("The Scene view's view to work through (1 to 4, viewport.getLayout; default: the active view)", 1, EditorViewport::c_MaxViews);
	}

	uint32_t ReadViewParameter(const EditorContext& context, CommandArguments& arguments)
	{
		const uint32_t active = context.GetViewport().GetActiveViewSlot();
		return static_cast<uint32_t>(arguments.GetInt("view", active, 1, EditorViewport::c_MaxViews));
	}

	void MatchEnumCase(const nlohmann::json& schema, nlohmann::json& value)
	{
		if (!schema.is_object())
			return;
		// A parameter of several forms (one name or a list of them): each form matches what it can.
		for (const char* key : { "oneOf", "anyOf" })
		{
			if (const auto forms = schema.find(key); forms != schema.end() && forms->is_array())
			{
				for (const nlohmann::json& form : *forms)
					MatchEnumCase(form, value);
			}
		}
		if (value.is_array())
		{
			if (const auto items = schema.find("items"); items != schema.end())
			{
				for (nlohmann::json& item : value)
					MatchEnumCase(*items, item);
			}
			return;
		}
		if (value.is_string())
		{
			const auto values = schema.find("enum");
			if (values == schema.end() || !values->is_array())
				return;
			const std::string& given = value.get_ref<const std::string&>();
			for (const nlohmann::json& candidate : *values)
			{
				if (!candidate.is_string())
					continue;
				const std::string& name = candidate.get_ref<const std::string&>();
				const bool same = name.size() == given.size() && std::equal(name.begin(), name.end(), given.begin(), [](char a, char b)
				{
					return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
				});
				if (same)
				{
					value = name;
					return;
				}
			}
			return;
		}
		const auto properties = schema.find("properties");
		if (!value.is_object() || properties == schema.end() || !properties->is_object())
			return;
		for (auto& [name, member] : value.items())
		{
			if (const auto property = properties->find(name); property != properties->end())
				MatchEnumCase(*property, member);
		}
	}

	void RegisterViewLayoutCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "viewport.getLayout",
			"The Scene view's layout of its four views, as Blender's: layout (\"single\": view 1; \"sideBySide\": 1 left, 2 right; \"stacked\": 1 "
			"above 2; \"quad\": 2 Top upper left, 1 upper right, 3 Front lower left, 4 Right lower right), maximized (the view shown alone, Ctrl+Space, "
			"or null; layout is then the one it returns to), layoutBeforeQuad (what leaving quad returns to), activeView (the view the toolbar's chips "
			"and commands act on), split ([column, row] fractions of the image area) and views: each view's {view, shown, size (pixels, "
			"[0, 0] while not shown), axis, projection, locked, quality}.",
			ObjectSchema({}),
			[](EditorContext& context, const nlohmann::json&)
			{
				return EditorCommandResult::Ok(DescribeSceneLayout(context.GetViewport()));
			}, EditorCommandKind::Query, EditorCommandResults::Session });

		registry.Register({ "viewport.setLayout",
			"Changes the Scene view's layout (a view change: no undo step, the scene is unchanged) and returns it like viewport.getLayout. A view a "
			"layout shows after another layout (or none) showed it takes that layout's role, orthographic at view 1's target and distance (side by "
			"side: 2 Top; stacked: 2 Front; quad: 2 Top, 3 Front, 4 Right, their rotation locked); every other view keeps its camera. Applied in order: layout (ends "
			"a maximized view), maximized, activeView, split; invalid input changes nothing.",
			ObjectSchema({
				{ "layout", LayoutSchema("\"single\", \"sideBySide\", \"stacked\" or \"quad\" (case ignored)") },
				{ "maximized", IntegerSchema("Show this view (1 to 4, one the layout shows) alone, as Ctrl+Space does; 0 returns to the layout", 0,
					EditorViewport::c_MaxViews) },
				{ "activeView", IntegerSchema("The view (1 to 4, one that shows) the toolbar's chips and commands act on", 1, EditorViewport::c_MaxViews) },
				{ "split", { { "type", "array" }, { "items", { { "type", "number" } } }, { "minItems", 2 }, { "maxItems", 2 },
					{ "description", fmt::format("[column, row]: where the sub-views divide the image area, as fractions from {} to {}", EditorViewport::c_MinSplit,
						EditorViewport::c_MaxSplit) } } } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				EditorViewport& viewport = context.GetViewport();
				std::optional<SceneLayout> layout;
				if (arguments.Has("layout"))
				{
					layout = SceneLayoutFromString(arguments.GetString("layout"));
					if (!layout && arguments.IsValid())
						return EditorCommandResult::InvalidParameters(c_LayoutError);
				}
				// Flags beside plain values, not std::optional<int64_t>: GCC 14 at -O3 calls the optional's checked
				// payload maybe uninitialized (-Wmaybe-uninitialized), and CI builds with warnings as errors.
				const bool hasMaximized = arguments.Has("maximized");
				const int64_t maximized = hasMaximized ? arguments.GetInt("maximized", 0, 0, EditorViewport::c_MaxViews) : 0;
				const bool hasActiveView = arguments.Has("activeView");
				const int64_t activeView = hasActiveView ? arguments.GetInt("activeView", 1, 1, EditorViewport::c_MaxViews) : 0;
				std::optional<glm::vec2> split;
				if (arguments.Has("split"))
				{
					const nlohmann::json& value = parameters["split"];
					const bool numbers = value.is_array() && value.size() == 2 && value[0].is_number() && value[1].is_number();
					const glm::vec2 fractions = numbers ? glm::vec2(value[0].get<float>(), value[1].get<float>()) : glm::vec2(0.0f);
					if (!numbers || !(fractions.x >= EditorViewport::c_MinSplit && fractions.x <= EditorViewport::c_MaxSplit
						&& fractions.y >= EditorViewport::c_MinSplit && fractions.y <= EditorViewport::c_MaxSplit))
					{
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'split' must be [column, row], fractions from {} to {}",
							EditorViewport::c_MinSplit, EditorViewport::c_MaxSplit));
					}
					split = fractions;
				}
				if (!arguments.IsValid())
					return arguments.Fail();

				// What will show, checked before anything changes: the layout given, else the one a maximized view returns to.
				const SceneLayout base = layout.value_or(viewport.GetMaximizedFrom().value_or(viewport.GetLayout()));
				SceneViewSlots shown = EditorViewport::GetLayoutViews(base);
				if (hasMaximized && maximized > 0)
				{
					const uint32_t slot = static_cast<uint32_t>(maximized);
					if (base == SceneLayout::Single)
						return EditorCommandResult::Fail("The single layout shows one view already: there is no view to maximize");
					if (std::find(shown.begin(), shown.end(), slot) == shown.end())
						return EditorCommandResult::Fail(fmt::format("View {} does not show in the {} layout, so it cannot be maximized", slot, SceneLayoutToString(base)));
					shown = SceneViewSlots { slot };
				}
				else if (!layout && !hasMaximized)
				{
					shown = viewport.GetShownViews();
				}
				if (hasActiveView && std::find(shown.begin(), shown.end(), static_cast<uint32_t>(activeView)) == shown.end())
					return EditorCommandResult::Fail(fmt::format("View {} does not show, so it cannot be the active view", activeView));

				if (layout)
					viewport.SetLayout(*layout);
				if (hasMaximized)
				{
					if (viewport.GetMaximizedFrom())
						viewport.ToggleMaximized(viewport.GetActiveViewSlot());
					if (maximized > 0)
						viewport.ToggleMaximized(static_cast<uint32_t>(maximized));
				}
				if (hasActiveView)
					viewport.SetActiveView(static_cast<uint32_t>(activeView));
				if (split)
					viewport.SetSplit(*split);
				return EditorCommandResult::Ok(DescribeSceneLayout(viewport));
			}, EditorCommandKind::Session, EditorCommandResults::Session });
	}

}
