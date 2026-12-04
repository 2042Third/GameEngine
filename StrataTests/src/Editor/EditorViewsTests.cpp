#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/SceneView.h"
#include "Editor/ViewportToolSettings.h"
#include "TestHelpers.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/UUID.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Scene/Components.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;

namespace
{

	// A cube at `position`, so that framing has something to fit.
	void AddCube(Scene& scene, const glm::vec3& position)
	{
		Entity cube = scene.CreateEntity("Cube");
		cube.GetComponent<TransformComponent>().Translation = position;
		cube.MarkModified<TransformComponent>();
		cube.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
	}

	nlohmann::json StateHeader()
	{
		return { { "Format", "EditorViewport" }, { "Version", 1 } };
	}

}

TEST_SUITE("Editor.Views")
{
	TEST_CASE("Each view has its own camera and settings, and the viewport's camera and settings are the active view's")
	{
		EditorViewport viewport;
		CHECK(viewport.GetActiveViewSlot() == 1);
		CHECK(&viewport.GetCamera() == &viewport.GetView(1).GetCamera());
		CHECK(&viewport.GetSettings() == &viewport.GetView(1).GetSettings());
		// The extra views cost what Medium costs; the first draws at the project's quality.
		CHECK(viewport.GetView(1).GetSettings().Quality == ViewportQuality::Project);
		for (uint32_t slot = 2; slot <= EditorViewport::c_MaxViews; slot++)
		{
			CAPTURE(slot);
			CHECK(viewport.GetView(slot).GetSlot() == slot);
			CHECK(viewport.GetView(slot).GetSettings().Quality == ViewportQuality::Medium);
		}

		// A view the layout does not show cannot become active.
		CHECK_FALSE(viewport.SetActiveView(2));
		CHECK_FALSE(viewport.SetActiveView(0));
		CHECK_FALSE(viewport.SetActiveView(5));
		CHECK(viewport.GetActiveViewSlot() == 1);

		viewport.SetLayout(SceneLayout::SideBySide);
		REQUIRE(viewport.SetActiveView(2));
		CHECK(&viewport.GetCamera() == &viewport.GetView(2).GetCamera());
		viewport.GetSettings().ShowGrid = false;
		viewport.GetCamera().SetOrientation(10.0f, -20.0f);
		CHECK_FALSE(viewport.GetView(2).GetSettings().ShowGrid);
		CHECK(viewport.GetView(1).GetSettings().ShowGrid);
		CHECK(viewport.GetView(1).GetCamera().GetYaw() != doctest::Approx(10.0f));

		// Each view keeps a camera per scene.
		const AssetHandle first = UUID();
		const AssetHandle second = UUID();
		viewport.StoreSceneCamera(first);
		const EditorCamera secondViewInFirst = viewport.GetView(2).GetCamera();
		viewport.GetView(2).GetCamera().SetOrientation(80.0f, -5.0f);
		viewport.GetView(1).GetCamera().SetOrientation(-40.0f, -15.0f);
		std::vector<uint32_t> unframed;
		CHECK_FALSE(viewport.RestoreSceneCamera(second, &unframed));
		CHECK(unframed == std::vector<uint32_t> { 2 }); // The prepared view that never saw the scene
		CHECK(viewport.RestoreSceneCamera(first));
		CHECK(viewport.GetView(2).GetCamera() == secondViewInFirst);

		// Leaving the layout keeps the views' cameras; the active view becomes one that shows.
		viewport.SetLayout(SceneLayout::Single);
		CHECK(viewport.GetActiveViewSlot() == 1);
		CHECK(viewport.GetView(2).GetCamera() == secondViewInFirst);
		CHECK_FALSE(viewport.GetView(2).GetSettings().ShowGrid);

		viewport.ResetState();
		CHECK(viewport.GetView(2).GetSettings().ShowGrid);
		CHECK_FALSE(viewport.GetView(2).IsPrepared());
		CHECK_FALSE(viewport.GetView(2).HasSceneCamera(first));
		CHECK(viewport.GetView(2).GetSettings().Quality == ViewportQuality::Medium);
	}

	TEST_CASE("Layouts show their views with Blender's axes, Quad returns to where it came from and a view maximizes alone")
	{
		EditorContext context(EditorContextSpecification { false });
		AddCube(*context.GetEditScene(), glm::vec3(4.0f, 0.5f, -2.0f));
		EditorViewport& viewport = context.GetViewport();
		CHECK(viewport.GetShownViews() == SceneViewSlots { 1 });

		// View 1 works on something away from the origin.
		viewport.GetView(1).GetCamera().SetTarget(glm::vec3(4.0f, 0.5f, -2.0f));
		viewport.GetView(1).GetCamera().SetDistance(6.0f);
		const EditorCamera& first = viewport.GetView(1).GetCamera();

		uint64_t version = viewport.GetLayoutVersion();
		viewport.SetLayout(SceneLayout::SideBySide);
		CHECK(viewport.GetLayoutVersion() > version);
		CHECK(viewport.GetShownViews() == SceneViewSlots { 1, 2 });
		// A view shown for the first time takes its layout's axis, orthographic, at view 1's target and distance: it shows what
		// view 1 works on, never the whole level.
		const SceneView& second = viewport.GetView(2);
		CHECK(second.GetPreparedLayout() == SceneLayout::SideBySide);
		CHECK(second.GetCamera().GetAxis() == SceneViewAxis::Top);
		CHECK(second.GetCamera().IsOrthographic());
		CHECK_FALSE(second.GetCamera().IsRotationLocked());
		CHECK(second.GetCamera().GetTarget() == first.GetTarget());
		CHECK(second.GetCamera().GetDistance() == first.GetDistance());
		CHECK_FALSE(viewport.GetView(3).IsPrepared());

		// Quad gives every view its role, whichever layouts came before: 2 Top, 3 Front, 4 Right, all locked.
		const auto checkQuadRoles = [&viewport, &first]()
		{
			const SceneViewAxis axes[] = { SceneViewAxis::Top, SceneViewAxis::Front, SceneViewAxis::Right };
			for (uint32_t slot = 2; slot <= 4; slot++)
			{
				CAPTURE(slot);
				const EditorCamera& camera = viewport.GetView(slot).GetCamera();
				CHECK(camera.GetAxis() == axes[slot - 2]);
				CHECK(camera.IsRotationLocked());
				CHECK(camera.IsOrthographic());
				CHECK(camera.GetTarget() == first.GetTarget());
			}
			CHECK(viewport.GetView(1).GetCamera().GetAxis() == SceneViewAxis::Free);
		};
		viewport.SetLayout(SceneLayout::Quad);
		CHECK(viewport.GetShownViews() == SceneViewSlots { 1, 2, 3, 4 });
		CHECK(viewport.GetLayoutBeforeQuad() == SceneLayout::SideBySide);
		checkQuadRoles();

		// Blender's quad: Top upper left, the perspective view upper right, Front lower left, Right lower right, the gap
		// between them.
		const SceneViewRects rects = viewport.ComputeViewRects(glm::vec2(10.0f, 20.0f), glm::vec2(1000.0f, 600.0f), 4.0f);
		REQUIRE(rects.size() == 4);
		CHECK(rects[0].Slot == 1);
		CHECK(rects[0].Min == glm::vec2(512.0f, 20.0f));
		CHECK(rects[0].Size == glm::vec2(498.0f, 298.0f));
		CHECK(rects[1].Slot == 2);
		CHECK(rects[1].Min == glm::vec2(10.0f, 20.0f));
		CHECK(rects[1].Size == glm::vec2(498.0f, 298.0f));
		CHECK(rects[2].Slot == 3);
		CHECK(rects[2].Min == glm::vec2(10.0f, 322.0f));
		CHECK(rects[3].Slot == 4);
		CHECK(rects[3].Min == glm::vec2(512.0f, 322.0f));
		CHECK(rects[3].Size == glm::vec2(498.0f, 298.0f));

		// The split stays within its bounds; a non-number keeps the middle.
		viewport.SetSplit(glm::vec2(0.0f, 2.0f));
		CHECK(viewport.GetSplit() == glm::vec2(EditorViewport::c_MinSplit, EditorViewport::c_MaxSplit));
		viewport.SetSplit(glm::vec2(std::nanf(""), 0.25f));
		CHECK(viewport.GetSplit() == glm::vec2(0.5f, 0.25f));
		viewport.SetSplit(glm::vec2(0.5f));

		// Maximizing shows one view alone, and the next toggle returns to the layout.
		REQUIRE(viewport.SetActiveView(3));
		version = viewport.GetLayoutVersion();
		REQUIRE(viewport.ToggleMaximized(3));
		CHECK(viewport.GetLayoutVersion() > version);
		CHECK(viewport.GetShownViews() == SceneViewSlots { 3 });
		CHECK(viewport.GetMaximizedFrom() == SceneLayout::Quad);
		const SceneViewRects alone = viewport.ComputeViewRects(glm::vec2(0.0f), glm::vec2(800.0f, 600.0f), 4.0f);
		REQUIRE(alone.size() == 1);
		CHECK(alone[0].Slot == 3);
		CHECK(alone[0].Size == glm::vec2(800.0f, 600.0f));
		REQUIRE(viewport.ToggleMaximized(3));
		CHECK(viewport.GetLayout() == SceneLayout::Quad);
		CHECK_FALSE(viewport.GetMaximizedFrom());
		CHECK(viewport.GetActiveViewSlot() == 3);

		// Nothing to maximize in Single, nor a view the layout hides.
		viewport.SetLayout(viewport.GetLayoutBeforeQuad());
		CHECK(viewport.GetLayout() == SceneLayout::SideBySide);
		CHECK(viewport.GetActiveViewSlot() == 1); // 3 no longer shows
		CHECK_FALSE(viewport.ToggleMaximized(4));
		viewport.SetLayout(SceneLayout::Single);
		CHECK_FALSE(viewport.ToggleMaximized(1));

		// Stacked: view 2 under view 1, now looking from the front, unlocked.
		viewport.SetLayout(SceneLayout::Stacked);
		const SceneViewRects stacked = viewport.ComputeViewRects(glm::vec2(0.0f), glm::vec2(800.0f, 600.0f), 4.0f);
		REQUIRE(stacked.size() == 2);
		CHECK(stacked[0].Size == glm::vec2(800.0f, 298.0f));
		CHECK(stacked[1].Min == glm::vec2(0.0f, 302.0f));
		CHECK(viewport.GetView(2).GetCamera().GetAxis() == SceneViewAxis::Front);
		CHECK_FALSE(viewport.GetView(2).GetCamera().IsRotationLocked());

		// Stacked, then Quad: still Top, Front and Right, never two Front views.
		viewport.SetLayout(SceneLayout::Quad);
		checkQuadRoles();
		// Quad, Single and Quad again: the quad's views as the person left them.
		viewport.GetView(2).GetCamera().SetDistance(123.0f);
		const EditorCamera zoomedTop = viewport.GetView(2).GetCamera();
		viewport.SetLayout(SceneLayout::Single);
		viewport.SetLayout(SceneLayout::Quad);
		CHECK(viewport.GetView(2).GetCamera() == zoomedTop);
		// A view's role survives being maximized and restored.
		REQUIRE(viewport.ToggleMaximized(2));
		REQUIRE(viewport.ToggleMaximized(2));
		CHECK(viewport.GetView(2).GetCamera() == zoomedTop);
		viewport.SetLayout(SceneLayout::Single);

		// A split near an edge leaves every view its minimum, gaps aside; an area too small for two halves.
		viewport.SetLayout(SceneLayout::Quad);
		viewport.SetSplit(glm::vec2(0.95f, 0.05f));
		for (const SceneViewRect& rect : viewport.ComputeViewRects(glm::vec2(0.0f), glm::vec2(1000.0f, 600.0f), 4.0f, 100.0f))
		{
			CAPTURE(rect.Slot);
			CHECK(rect.Size.x >= 100.0f);
			CHECK(rect.Size.y >= 100.0f);
		}
		const SceneViewRects cramped = viewport.ComputeViewRects(glm::vec2(0.0f), glm::vec2(150.0f, 600.0f), 4.0f, 100.0f);
		REQUIRE(cramped.size() == 4);
		CHECK(cramped[0].Size.x == 73.0f);
		CHECK(cramped[1].Size.x == 73.0f);
		viewport.SetSplit(glm::vec2(0.5f));

		// Layout names, case ignored.
		CHECK(SceneLayoutFromString("QUAD") == SceneLayout::Quad);
		CHECK(SceneLayoutFromString("sidebyside") == SceneLayout::SideBySide);
		CHECK_FALSE(SceneLayoutFromString("triple"));
		CHECK(std::string(SceneLayoutToString(SceneLayout::SideBySide)) == "sideBySide");
		CHECK(std::string(GetSceneLayoutName(SceneLayout::SideBySide)) == "Side by Side");
	}

	TEST_CASE("The views, the layout and the split round trip, and a file from before the views loads with their defaults")
	{
		EditorContext context(EditorContextSpecification { false });
		AddCube(*context.GetEditScene(), glm::vec3(0.0f, 0.5f, 0.0f));
		EditorViewport& viewport = context.GetViewport();
		viewport.SetLayout(SceneLayout::Quad);
		viewport.GetView(3).GetSettings().ShowStats = true;
		viewport.GetView(4).GetSettings().Quality = ViewportQuality::Low;
		viewport.SetSplit(glm::vec2(0.3f, 0.6f));
		REQUIRE(viewport.SetActiveView(4));
		REQUIRE(viewport.ToggleMaximized(4));
		const nlohmann::json saved = viewport.ToJson();
		CHECK(saved["Layout"] == "single");
		CHECK(saved["Maximized"] == "quad");
		CHECK(saved["ActiveView"] == 4);
		CHECK(saved["Views"].size() == 3);

		EditorViewport loaded;
		std::string error;
		REQUIRE_MESSAGE(loaded.FromJson(saved, &error), error);
		CHECK(loaded.ToJson() == saved);
		CHECK(loaded.GetShownViews() == SceneViewSlots { 4 });
		CHECK(loaded.GetView(3).GetSettings().ShowStats);
		CHECK(loaded.GetView(4).GetSettings().Quality == ViewportQuality::Low);
		CHECK(loaded.GetView(4).GetCamera() == viewport.GetView(4).GetCamera());
		REQUIRE(loaded.ToggleMaximized(4));
		CHECK(loaded.GetLayout() == SceneLayout::Quad);
		CHECK(loaded.GetSplit() == glm::vec2(0.3f, 0.6f));

		// A file from before the views: one view, its settings flat; the others keep their defaults.
		const nlohmann::json old = { { "Strata", StateHeader() }, { "Settings", { { "ShowGrid", false }, { "Quality", "high" } } } };
		REQUIRE_MESSAGE(loaded.FromJson(old, &error), error);
		CHECK(loaded.GetLayout() == SceneLayout::Single);
		CHECK(loaded.GetActiveViewSlot() == 1);
		CHECK_FALSE(loaded.GetView(1).GetSettings().ShowGrid);
		CHECK(loaded.GetView(1).GetSettings().Quality == ViewportQuality::High);
		CHECK(loaded.GetView(3).GetSettings().Quality == ViewportQuality::Medium);
		CHECK_FALSE(loaded.GetView(3).GetSettings().ShowStats);
		CHECK_FALSE(loaded.GetView(3).IsPrepared());
		CHECK(loaded.GetSplit() == glm::vec2(0.5f));
		// Older editors read what they know: the flat settings and the first view's camera, where they always were.
		CHECK(saved["Settings"]["ShowGrid"] == true);
		CHECK(saved.contains("Camera"));

		// Names of layouts are read without regard to case.
		nlohmann::json upper = saved;
		upper["Maximized"] = "QUAD";
		REQUIRE_MESSAGE(loaded.FromJson(upper, &error), error);
		CHECK(loaded.GetMaximizedFrom() == SceneLayout::Quad);

		// Every invalid part fails the whole file, changing nothing.
		const nlohmann::json before = loaded.ToJson();
		const auto damage = [&saved](const char* key, nlohmann::json value)
		{
			nlohmann::json damaged = saved;
			damaged[key] = std::move(value);
			return damaged;
		};
		nlohmann::json twice = saved;
		twice["Views"][1]["View"] = 2;
		nlohmann::json badView = saved;
		badView["Views"][0]["Settings"]["Quality"] = "extreme";
		nlohmann::json badRole = saved;
		badRole["Views"][0]["PreparedFor"] = "triple";
		nlohmann::json singleRole = saved;
		singleRole["Views"][0]["PreparedFor"] = "single";
		for (const nlohmann::json& damaged : { damage("Layout", "triple"), damage("Layout", 3), damage("ActiveView", 5), damage("ActiveView", 0),
			damage("Split", { 0.5 }), damage("Split", { 0.0, 0.5 }), damage("Maximized", "single"), damage("Views", { { { "View", 5 } } }),
			damage("Views", { { { "View", 1 } } }), damage("Views", 2), twice, badView, badRole, singleRole })
		{
			CAPTURE(damaged.dump());
			CHECK_FALSE(loaded.FromJson(damaged, &error));
			CHECK_FALSE(error.empty());
			CHECK(loaded.ToJson() == before);
		}
		// A maximized view needs the single layout it shows in.
		nlohmann::json maximizedQuad = saved;
		maximizedQuad["Layout"] = "quad";
		CHECK_FALSE(loaded.FromJson(maximizedQuad, &error));
		CHECK(loaded.ToJson() == before);
	}

	TEST_CASE("The layout and every view persist with the project")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ViewsProject");
		const std::filesystem::path other = Tests::CreateTemporaryDirectory("ViewsOtherProject");
		EditorCamera savedFront;
		{
			EditorContext context(EditorContextSpecification { false });
			EditorCommandRegistry commands;
			Tests::RunCommandToCompletion(context, commands, "project.create", { { "directory", FileSystem::ToUTF8(other / "Other") }, { "name", "Other" } });
			Tests::RunCommandToCompletion(context, commands, "project.create",
				{ { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Game" }, { "template", "basic3d" } });
			EditorViewport& viewport = context.GetViewport();
			viewport.SetLayout(SceneLayout::Quad);
			viewport.GetView(3).GetCamera().SetDistance(42.0f);
			savedFront = viewport.GetView(3).GetCamera();
			REQUIRE(viewport.SetActiveView(3));

			// Another project starts from one view.
			Tests::RunCommandToCompletion(context, commands, "project.open", { { "path", FileSystem::ToUTF8(other / "Other") } });
			CHECK(viewport.GetLayout() == SceneLayout::Single);
			CHECK(viewport.GetActiveViewSlot() == 1);
			CHECK_FALSE(viewport.GetView(3).IsPrepared());
		}
		{
			EditorContext context(EditorContextSpecification { false });
			EditorCommandRegistry commands;
			Tests::RunCommandToCompletion(context, commands, "project.open", { { "path", FileSystem::ToUTF8(directory / "Game") } });
			const EditorViewport& viewport = context.GetViewport();
			CHECK(viewport.GetLayout() == SceneLayout::Quad);
			CHECK(viewport.GetActiveViewSlot() == 3);
			// The scene that opens takes each view's camera of it.
			CHECK(viewport.GetView(3).GetCamera() == savedFront);
			CHECK(viewport.GetView(4).GetCamera().GetAxis() == SceneViewAxis::Right);
		}
	}

	TEST_CASE("viewport.setLayout changes the layout, the maximized and active view and the split; invalid input changes nothing")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ViewsLayoutCommands");
		EditorContext context(EditorContextSpecification { false });
		EditorCommandRegistry commands;
		Tests::RunCommandToCompletion(context, commands, "project.create",
			{ { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Game" }, { "template", "basic3d" } });
		EditorViewport& viewport = context.GetViewport();

		nlohmann::json layout = Tests::RunCommandToCompletion(context, commands, "viewport.getLayout");
		CHECK(layout["layout"] == "single");
		CHECK(layout["maximized"].is_null());
		CHECK(layout["activeView"] == 1);
		REQUIRE(layout["views"].size() == EditorViewport::c_MaxViews);
		CHECK(layout["views"][0]["shown"] == true);
		CHECK(layout["views"][1]["shown"] == false);

		// Case is ignored; quad prepares Blender's views.
		layout = Tests::RunCommandToCompletion(context, commands, "viewport.setLayout", { { "layout", "QUAD" }, { "activeView", 3 } });
		CHECK(viewport.GetLayout() == SceneLayout::Quad);
		CHECK(layout["layout"] == "quad");
		CHECK(layout["activeView"] == 3);
		CHECK(layout["views"][1]["axis"] == "top");
		CHECK(layout["views"][1]["projection"] == "orthographic");
		CHECK(layout["views"][3]["locked"] == true);
		CHECK(layout["layoutBeforeQuad"] == "single");

		layout = Tests::RunCommandToCompletion(context, commands, "viewport.setLayout", { { "maximized", 4 }, { "split", { 0.3, 0.7 } } });
		CHECK(viewport.GetShownViews() == SceneViewSlots { 4 });
		CHECK(layout["layout"] == "quad");
		CHECK(layout["maximized"] == 4);
		CHECK(layout["activeView"] == 4);
		CHECK(viewport.GetSplit() == glm::vec2(0.3f, 0.7f));

		// Invalid input: an error, and the layout as it was.
		const nlohmann::json before = Tests::RunCommandToCompletion(context, commands, "viewport.getLayout");
		const std::vector<nlohmann::json> invalid = {
			{ { "layout", "triple" } },
			{ { "layout", 3 } },
			{ { "maximized", 5 } },
			{ { "maximized", -1 } },
			{ { "activeView", 0 } },
			{ { "split", { 0.5 } } },
			{ { "split", { 0.01, 0.5 } } },
			{ { "split", "middle" } },
			// Valid parts first, an invalid one after: nothing applies.
			{ { "layout", "single" }, { "split", { 0.5, 2.0 } } },
			// A view the layout does not show.
			{ { "layout", "sideBySide" }, { "maximized", 3 } },
			{ { "layout", "single" }, { "maximized", 1 } },
			{ { "layout", "stacked" }, { "activeView", 4 } },
			{ { "activeView", 2 } }, // View 4 is maximized: only it shows
		};
		for (const nlohmann::json& parameters : invalid)
		{
			CAPTURE(parameters.dump());
			const EditorCommandResult result = commands.Execute(context, "viewport.setLayout", parameters);
			CHECK_FALSE(result.Success);
			CHECK_FALSE(result.Error.empty());
			CHECK(Tests::RunCommandToCompletion(context, commands, "viewport.getLayout") == before);
		}

		// 0 returns to the layout; a layout given ends a maximized view.
		layout = Tests::RunCommandToCompletion(context, commands, "viewport.setLayout", { { "maximized", 0 } });
		CHECK(layout["maximized"].is_null());
		CHECK(viewport.GetShownViews().size() == 4);
		Tests::RunCommandToCompletion(context, commands, "viewport.setLayout", { { "maximized", 2 } });
		layout = Tests::RunCommandToCompletion(context, commands, "viewport.setLayout", { { "layout", "stacked" } });
		CHECK(layout["maximized"].is_null());
		CHECK(viewport.GetShownViews() == SceneViewSlots { 1, 2 });
		CHECK(layout["views"][1]["shown"] == true);
	}

	TEST_CASE("Commands work through the view they name, the active one by default, and their answers name it")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ViewsCommands");
		EditorContext context(EditorContextSpecification { false });
		EditorCommandRegistry commands;
		Tests::RunCommandToCompletion(context, commands, "project.create",
			{ { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Game" }, { "template", "basic3d" } });
		EditorViewport& viewport = context.GetViewport();
		Tests::RunCommandToCompletion(context, commands, "viewport.setLayout", { { "layout", "quad" } });
		const auto fails = [&](std::string_view name, const nlohmann::json& parameters)
		{
			CAPTURE(std::string(name));
			CAPTURE(parameters.dump());
			const EditorCommandResult result = Tests::CompleteCommand(context, commands.Execute(context, name, parameters));
			CHECK_FALSE(result.Success);
			CHECK_FALSE(result.Error.empty());
		};

		// Cameras: each view's own.
		nlohmann::json camera = Tests::RunCommandToCompletion(context, commands, "camera.get", { { "view", 2 } });
		CHECK(camera["view"] == 2);
		CHECK(camera["axis"] == "top");
		CHECK(Tests::RunCommandToCompletion(context, commands, "camera.get")["view"] == 1);
		const EditorCamera first = viewport.GetView(1).GetCamera();
		camera = Tests::RunCommandToCompletion(context, commands, "camera.set", { { "view", 3 }, { "distance", 33.0 } });
		CHECK(camera["view"] == 3);
		CHECK(viewport.GetView(3).GetCamera().GetDistance() == doctest::Approx(33.0f));
		CHECK(viewport.GetView(1).GetCamera() == first);
		CHECK(Tests::RunCommandToCompletion(context, commands, "camera.focus", { { "view", 4 } })["view"] == 4);
		REQUIRE(viewport.SetActiveView(4));
		CHECK(Tests::RunCommandToCompletion(context, commands, "camera.get")["view"] == 4);
		const EditorCamera third = viewport.GetView(3).GetCamera();
		for (const nlohmann::json& view : { nlohmann::json(0), nlohmann::json(5), nlohmann::json("2") })
			fails("camera.set", { { "view", view }, { "distance", 5.0 } });
		CHECK(viewport.GetView(3).GetCamera() == third);
		CHECK(viewport.GetView(1).GetCamera() == first);

		// Settings: each view's own; enum values in any case.
		nlohmann::json settings = Tests::RunCommandToCompletion(context, commands, "viewport.getSettings", { { "view", 2 } });
		CHECK(settings["view"] == 2);
		CHECK(settings["quality"] == "medium");
		settings = Tests::RunCommandToCompletion(context, commands, "viewport.setSettings",
			{ { "view", 2 }, { "grid", false }, { "quality", "High" }, { "debugView", "LOD" }, { "gizmo", "rotate" } });
		CHECK(settings["view"] == 2);
		CHECK(settings["quality"] == "high");
		CHECK(settings["debugView"] == "lod");
		CHECK(viewport.GetView(2).GetSettings().Quality == ViewportQuality::High);
		CHECK_FALSE(viewport.GetView(2).GetSettings().ShowGrid);
		CHECK(viewport.GetView(1).GetSettings().ShowGrid);
		CHECK(viewport.GetView(1).GetSettings().DebugView == ViewportDebugView::None);
		CHECK(viewport.GetToolSettings().Gizmo == GizmoOperation::Rotate);
		CHECK(Tests::RunCommandToCompletion(context, commands, "viewport.getSettings")["view"] == 4);
		const nlohmann::json before = Tests::RunCommandToCompletion(context, commands, "viewport.getSettings", { { "view", 2 } });
		fails("viewport.setSettings", { { "view", 2 }, { "grid", true }, { "quality", "extreme" } });
		fails("viewport.setSettings", { { "view", 9 }, { "grid", true } });
		CHECK(Tests::RunCommandToCompletion(context, commands, "viewport.getSettings", { { "view", 2 } }) == before);

		// A pixel cast through view 2 (Top) goes down; a ray names no view.
		nlohmann::json ray = Tests::RunCommandToCompletion(context, commands, "scene.raycast",
			{ { "viewport", { { "x", 50 }, { "y", 50 }, { "width", 100 }, { "height", 100 } } }, { "view", 2 } });
		CHECK(ray["view"] == 2);
		CHECK(ray["ray"]["direction"][1].get<float>() == doctest::Approx(-1.0f));
		ray = Tests::RunCommandToCompletion(context, commands, "scene.raycast", { { "origin", { 0, 10, 0 } }, { "direction", { 0, -1, 0 } } });
		CHECK(ray["view"].is_null());
		fails("scene.raycast", { { "origin", { 0, 10, 0 } }, { "direction", { 0, -1, 0 } }, { "view", 2 } });

		// A placement through view 3 (Front) names it.
		const nlohmann::json placed = Tests::RunCommandToCompletion(context, commands, "asset.place", { { "asset", UUIDToJson(BuiltinAssets::CubeMesh) },
			{ "viewport", { { "x", 50 }, { "y", 50 }, { "width", 100 }, { "height", 100 } } }, { "view", 3 } });
		CHECK(placed["view"] == 3);
		fails("asset.place", { { "asset", UUIDToJson(BuiltinAssets::CubeMesh) }, { "point", { 0, 0, 0 } }, { "view", 3 } });

		// editor.status' sceneLayout and editor.perf's views.
		const nlohmann::json status = Tests::RunCommandToCompletion(context, commands, "editor.status", { { "sections", { "sceneLayout" } } });
		CHECK(status["sceneLayout"]["layout"] == "quad");
		CHECK(status["sceneLayout"]["activeView"] == 4);
		CHECK(Tests::RunCommandToCompletion(context, commands, "editor.perf")["viewRenderStats"].is_array());
	}

	TEST_CASE("What a view's quality holds is the sum of the quality rows' memory at the view's size")
	{
		const glm::uvec2 size(1920, 1080);
		for (const RendererQualityPreset preset : { RendererQualityPreset::Low, RendererQualityPreset::Medium, RendererQualityPreset::High,
			RendererQualityPreset::Ultra })
		{
			CAPTURE(RendererQuality::PresetToString(preset));
			const RendererQualitySettings settings = RendererQuality::GetPreset(preset);
			uint64_t expected = 0;
			for (const RendererQuality::RowTraits& row : RendererQuality::GetRowTraits())
				expected += row.MemoryBytes ? row.MemoryBytes(settings, size) : 0;
			CHECK(GetQualityMemoryBytes(settings, size) == expected);
		}
		// Medium, the extra views' default, holds far less than High (no GI, smaller shadow maps).
		const uint64_t medium = GetQualityMemoryBytes(RendererQuality::GetPreset(RendererQualityPreset::Medium), size);
		const uint64_t high = GetQualityMemoryBytes(RendererQuality::GetPreset(RendererQualityPreset::High), size);
		CHECK(medium > 0);
		CHECK(high > 2 * medium);
	}
}
