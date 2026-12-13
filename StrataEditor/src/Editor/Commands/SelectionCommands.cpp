#include "Editor/Commands/ViewLayoutCommands.h"
#include "Editor/Commands/VisibilityCommands.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/SceneView.h"
#include "Editor/ViewportRenderer.h"
#include "Editor/ViewportSelection.h"

#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

// selection.box and selection.similar: selecting in the Scene view as a person does with a drag and Blender's Shift+G.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		nlohmann::json DescribeSelection(EditorContext& context, std::span<const UUID> found)
		{
			nlohmann::json foundJson = nlohmann::json::array();
			for (const UUID id : found)
				foundJson.push_back(UUIDToJson(id));
			nlohmann::json selection = nlohmann::json::array();
			for (const UUID id : context.GetSelection())
				selection.push_back(UUIDToJson(id));
			return { { "found", std::move(foundJson) }, { "selection", std::move(selection) } };
		}

		// A rectangle {x, y, width, height} of a view's image in pixels (top-left origin).
		std::optional<SceneScreenRect> ReadRect(const nlohmann::json& json, std::string& error)
		{
			if (!json.is_object())
			{
				error = "Parameter 'rect' must be an object {x, y, width, height}";
				return std::nullopt;
			}
			float values[4] = {};
			const char* names[4] = { "x", "y", "width", "height" };
			for (int index = 0; index < 4; index++)
			{
				const auto it = json.find(names[index]);
				if (it == json.end() || !it->is_number() || !std::isfinite(it->get<double>()))
				{
					error = fmt::format("Parameter 'rect' needs a finite number '{}'", names[index]);
					return std::nullopt;
				}
				values[index] = it->get<float>();
			}
			if (!(values[2] > 0.0f) || !(values[3] > 0.0f))
			{
				error = "Parameter 'rect' needs a width and a height above 0";
				return std::nullopt;
			}
			return SceneScreenRect { glm::vec2(values[0], values[1]), glm::vec2(values[0] + values[2], values[1] + values[3]) };
		}

		// What a deferred box selection holds while its readback runs.
		struct BoxJob
		{
			Scope<ViewportSelection::BoxReadback> Readback;
			BoxSelectMode Mode = BoxSelectMode::Replace;
		};

	}

	void RegisterSelectionCommands(EditorCommandRegistry& registry)
	{
		registry.Register(MayDefer({ "selection.box",
			"Selects what a rectangle of a Scene view shows, as a left drag there does (one that starts on no gizmo handle). rect {x, y, width, height} is in pixels of "
			"the view's image (top-left origin; viewport.capture's size, editor.status' view size). mode: replace (default: what it found becomes the "
			"selection, nothing found clears it), add (Shift+drag) or remove (Ctrl+drag). through false (the default) takes what the view's image shows "
			"in the rectangle, read back from its entity IDs (the view must have been drawn at its current size: an editor with a window); through "
			"true also takes what lies hidden behind other things (Blender's X-ray select, the view's Select Through), from the scene's triangles, and "
			"works without a window. Lights and cameras count by their origin, and only while the view draws their icons (Gizmos on). What is hidden for editing, outside the view's local view or locked "
			"(viewport.hide, viewport.localView, viewport.lock) is never taken. Returns {found: [ids the box took], selection: [the selection now]}.",
			ObjectSchema({
				{ "view", ViewParameterSchema() },
				{ "rect", { { "type", "object" }, { "description", "The rectangle in pixels of the view's image: {x, y, width, height}" },
					{ "properties", {
						{ "x", NumberSchema("Left edge") }, { "y", NumberSchema("Top edge") },
						{ "width", NumberSchema("Width, above 0") }, { "height", NumberSchema("Height, above 0") } } },
					{ "required", { "x", "y", "width", "height" } } } },
				{ "mode", { { "type", "string" }, { "enum", { "replace", "add", "remove" } }, { "description", "How the selection changes (default replace)" } } },
				{ "through", BoolSchema("Also take what lies hidden behind other things (default false)") } },
				{ "rect" }),
			[](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				CommandArguments arguments(parameters);
				const uint32_t slot = ReadViewParameter(context, arguments);
				const std::string modeName = arguments.GetString("mode", "replace");
				const bool through = arguments.GetBool("through", false);
				const std::optional<BoxSelectMode> mode = BoxSelectModeFromString(modeName);
				if (!mode && arguments.IsValid())
					arguments.SetError(fmt::format("Parameter 'mode' must be replace, add or remove, not '{}'", modeName));
				if (!arguments.IsValid())
					return arguments.Fail();
				std::string error;
				const std::optional<SceneScreenRect> rect = ReadRect(parameters["rect"], error);
				if (!rect)
					return EditorCommandResult::InvalidParameters(error);

				EditorViewport& viewport = context.GetViewport();
				viewport.SyncVisibility(context);
				SceneView& sceneView = viewport.GetView(slot);
				glm::uvec2 size = sceneView.GetSize();
				if (size.x == 0 || size.y == 0)
					size = glm::uvec2(SceneView::c_DefaultWidth, SceneView::c_DefaultHeight);
				const std::optional<ViewportView> view = ResolveSceneView(context, static_cast<float>(size.x) / static_cast<float>(size.y), slot);
				const float iconDistance = ViewportSelection::GetIconDistance(sceneView.GetSettings().ShowSceneGizmos);
				if (!view)
					return EditorCommandResult::Fail("The view has no camera to select through");
				if (through)
				{
					const SceneQueryView queryView { &view->Camera, glm::vec2(size) };
					const std::vector<UUID> found = ViewportSelection::FindThrough(*context.GetActiveScene(), queryView, *rect, viewport.GetVisibility(), slot,
						iconDistance);
					ViewportSelection::Apply(context, found, *mode);
					return EditorCommandResult::Ok(DescribeSelection(context, found));
				}
				ViewportRenderer* renderer = sceneView.FindRenderer();
				if (!renderer || renderer->GetSize() != sceneView.GetSize() || sceneView.GetSize().x == 0)
				{
					return EditorCommandResult::Fail(
						"The view's image has not been drawn at its size (a headless editor or a view that is not shown): use through true");
				}
				auto job = std::make_shared<BoxJob>();
				job->Mode = *mode;
				job->Readback = ViewportSelection::BoxReadback::Start(renderer->GetSceneRenderer(), renderer->GetRenderedScene().lock(), renderer->GetSize(),
					*rect, view->Camera, slot, iconDistance);
				if (!job->Readback)
					return EditorCommandResult::Fail("The view's entity IDs could not be read (no frame drawn yet, or the rectangle is outside the image)");
				return EditorCommandResult::Defer([job](EditorContext& pollContext) -> std::optional<EditorCommandResult>
				{
					bool failed = false;
					std::string pollError;
					const std::optional<std::vector<UUID>> found = job->Readback->Poll(pollContext, failed, &pollError);
					if (failed)
						return EditorCommandResult::Fail(fmt::format("Box selection failed: {}", pollError));
					if (!found)
						return std::nullopt;
					ViewportSelection::Apply(pollContext, *found, job->Mode);
					return EditorCommandResult::Ok(DescribeSelection(pollContext, *found));
				});
			}, EditorCommandKind::Session, EditorCommandResults::Session }));

		registry.Register({ "selection.similar",
			"Adds to the selection every entity like a selected one (Blender's Select Similar, Shift+G; by prefab it is Select Linked, Shift+L): "
			"prefab (every instance of the selected entities' prefabs, by their instance roots), mesh (mesh renderers of the same mesh), material (the "
			"same material override; renderers without one: the same mesh without one) or tag (the same tag). What the Scene view hides for editing or "
			"locks is left out. The primary selection stays the primary. Fails without a selection. Returns {found: [ids added], selection}.",
			ObjectSchema({ { "by", { { "type", "string" }, { "enum", { "prefab", "mesh", "material", "tag" } },
				{ "description", "What the entities share" } } } }, { "by" }),
			[](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				CommandArguments arguments(parameters);
				const std::string by = arguments.GetString("by");
				const std::optional<SimilarKind> kind = SimilarKindFromString(by);
				if (!kind && arguments.IsValid())
					arguments.SetError(fmt::format("Parameter 'by' must be prefab, mesh, material or tag, not '{}'", by));
				if (!arguments.IsValid())
					return arguments.Fail();
				const std::vector<UUID> before = context.GetSelection();
				if (before.empty())
					return EditorCommandResult::Fail("Nothing is selected: Select Similar starts from the selection");
				context.GetViewport().SyncVisibility(context);
				std::vector<UUID> selection = ViewportSelection::FindSimilar(*context.GetActiveScene(), before, *kind, context.GetViewport().GetVisibility());
				std::vector<UUID> added;
				for (const UUID id : selection)
				{
					if (std::find(before.begin(), before.end(), id) == before.end())
						added.push_back(id);
				}
				context.SetSelection(std::move(selection));
				return EditorCommandResult::Ok(DescribeSelection(context, added));
			}, EditorCommandKind::Session, EditorCommandResults::Session });
	}

}
